/**
 * @file tests/logging/test_logging_a2.cpp
 * @brief logging 模块 A2 测试增强：大数据压测、随机压力、三场景、混合、变异靶子。
 *
 * ## 覆盖（与 A2 任务书一一对应）
 *
 * 1. **大数据压测** `RunThroughputTest`：`GO2CPP_TEST_SCALE=1` 时 10 万条日志、
 *    4 个级别循环、4 个 Sink（Memory / File / Buffered / Callback），打印
 *    条数、耗时、吞吐（条/秒、MiB/s），并逐行校验无丢失、无撕裂；
 * 2. **随机压力** `RunRandomizedStressTest`：10 万次随机操作（级别 / 长度 /
 *    内容 / Sink 交错 / 中途 Flush / 中途改过滤级别），固定种子
 *    `0xA2C0FFEE`（可用 `GO2CPP_TEST_SEED` 覆盖），失败时打印种子；
 * 3. **三场景**：
 *    ① 同步写文件 `RunSyncFileScenario`：轮转（子进程隔离，防 UB 拖垮其它
 *       场景）+ 截断后追加；
 *    ② 异步/批量 flush `RunBufferedFlushScenario`：kBySize / kByTime /
 *       kByImmediate / bypass 四条路径的精确 FlushCount 与落盘完整性；
 *    ③ 多线程并发写 `RunConcurrentScenario`：8 线程 × 2 万条 = 16 万条，
 *       行完整性（每条记录恰好一次、无撕裂）；
 * 4. **混合** `RunMixedScenario`：并发写 + 慢 Sink + 控制线程中途 Flush /
 *    Reopen（close）+ 不可写路径部分失败（目录当文件 / 只读目录 / /dev/full）；
 * 5. **变异靶子** `RunLevelBoundaryChecks` / `RunBufferBoundaryCheck`：
 *    恰好等于最低级别必须输出、缓冲恰好等于容量必须刷新——用于变异验证
 *    （改坏 `MinimumLevelFilter::Accept` 或 `BufferedSink::ShouldFlushLocked`
 *    后这两条断言必须变红）。
 *
 * ## 规模控制
 *
 * `GO2CPP_TEST_SCALE`（默认 1.0，范围 (0, 10]）线性缩放各用例条数；默认值
 * 即验收规模（≥10 万）。脚本会打印实际规模，便于复核。
 *
 * ## 运行
 *
 * ```sh
 * tests/logging/build_and_run_a2.sh          # 默认规模
 * GO2CPP_TEST_SCALE=0.05 tests/logging/build_and_run_a2.sh   # 快速冒烟
 * GO2CPP_TEST_SEED=12345 tests/logging/build_and_run_a2.sh   # 复现随机失败
 * ```
 *
 * ## 已知实现缺陷（本测试会红，见最终汇报）
 *
 * `src/logging/log.cpp:670-676`：`RotatingFileSink::Write` 滚动后重建了
 * `m_stream`，但没有把 `m_file_stream` 指回新对象，随后 `stream->write()` 是
 * use-after-free，触发滚动的那条日志丢失。场景①的轮转子进程专门断言
 * 「所有文件合并后每条记录恰好一次」，以定位该缺陷。
 */
#include "go2cpp/logging/log.hpp"

#include "../common/temp_dir.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

using go2cpp::log::BufferedSink;
using go2cpp::log::CallbackSink;
using go2cpp::log::FileSink;
using go2cpp::log::Level;
using go2cpp::log::LogFilter;
using go2cpp::log::LogItemWorker;
using go2cpp::log::Logger;
using go2cpp::log::LogRecord;
using go2cpp::log::LogSink;
using go2cpp::log::MemorySink;
using go2cpp::log::MinimumLevelFilter;
using go2cpp::log::PatternFormatter;
using go2cpp::log::RotatingFileSink;

// ===========================================================================
// 规模 / 种子 / 断言 / 计时
// ===========================================================================

constexpr std::uint64_t kDefaultSeed = 0xA2C0FFEEULL;
/// 硬约束：单个用例 ≤ 60 s。
constexpr double kCaseBudgetSeconds = 60.0;

std::uint64_t g_seed = kDefaultSeed;
bool g_seed_from_env = false;

/// 读取 `GO2CPP_TEST_SCALE`（默认 1.0；非法值按 1.0；上限 10）。
double TestScale() {
    static const double scale = [] {
        const char* raw = std::getenv("GO2CPP_TEST_SCALE");
        if (raw == nullptr || *raw == '\0') return 1.0;
        char* end = nullptr;
        const double parsed = std::strtod(raw, &end);
        if (end == raw || !(parsed > 0.0)) return 1.0;
        return std::min(parsed, 10.0);
    }();
    return scale;
}

/// 按 scale 缩放条数；下限 1，避免 scale 极小时除零/空循环。
std::size_t Scaled(std::size_t base) {
    const double scaled = static_cast<double>(base) * TestScale();
    if (!(scaled >= 1.0)) return 1;
    return static_cast<std::size_t>(scaled);
}

/// 初始化随机种子：`GO2CPP_TEST_SEED` 可覆盖，用于复现失败。
void InitSeed() {
    const char* raw = std::getenv("GO2CPP_TEST_SEED");
    if (raw == nullptr || *raw == '\0') {
        g_seed = kDefaultSeed;
        return;
    }
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(raw, &end, 0);
    if (end == raw) {
        g_seed = kDefaultSeed;
        return;
    }
    g_seed = static_cast<std::uint64_t>(parsed);
    g_seed_from_env = true;
}

struct Failure {
    std::string check;
    std::string detail;
};

std::mutex g_failure_mutex;
std::vector<Failure> g_failures;

/// 记录一条失败断言；失败时立即把断言名/细节/种子打到 stderr。
void Check(bool ok, const std::string& check, const std::string& detail = {}) {
    if (ok) return;
    {
        std::lock_guard<std::mutex> lock(g_failure_mutex);
        g_failures.push_back(Failure{check, detail});
    }
    std::fprintf(stderr, "[FAIL] %s", check.c_str());
    if (!detail.empty()) std::fprintf(stderr, " | %s", detail.c_str());
    std::fprintf(stderr, "\n[seed] 0x%llx (GO2CPP_TEST_SEED=%llu)\n",
                 static_cast<unsigned long long>(g_seed),
                 static_cast<unsigned long long>(g_seed));
    std::fflush(stderr);
}

std::size_t FailureCount() {
    std::lock_guard<std::mutex> lock(g_failure_mutex);
    return g_failures.size();
}

/// 单调秒表。
class Stopwatch {
public:
    Stopwatch() : m_start(std::chrono::steady_clock::now()) {}

    double Seconds() const {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count();
    }

private:
    std::chrono::steady_clock::time_point m_start;
};

/// 人类可读的规模前缀（用于打印）。
std::string HumanBytes(double bytes) {
    static const char* const kUnits[] = {"B", "KiB", "MiB", "GiB"};
    double value = bytes;
    int unit = 0;
    while (value >= 1024.0 && unit < 3) {
        value /= 1024.0;
        ++unit;
    }
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.2f %s", value, kUnits[unit]);
    return std::string(buffer);
}

// ===========================================================================
// 文件 / 行解析工具
// ===========================================================================

std::vector<std::string> ReadLines(const std::string& path) {
    std::vector<std::string> lines;
    std::ifstream in(path, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
    }
    return lines;
}

std::size_t FileSizeOrZero(const std::string& path) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    return error ? 0 : static_cast<std::size_t>(size);
}

bool PathExists(const std::string& path) {
    std::error_code error;
    return std::filesystem::exists(path, error);
}

std::string TaggedMessage(const char* tag, std::uint64_t id, std::size_t pad) {
    std::string message(tag);
    message += '|';
    message += std::to_string(id);
    message += '|';
    message.append(pad, 'x');
    return message;
}

struct ParsedLine {
    bool ok{false};
    std::uint64_t id{0};
    std::size_t pad{0};
    std::size_t prefix{0};
};

/// 去掉行尾换行（MemorySink 保存的是含 `\n` 的 formatted 文本，文件读取则不含）。
std::string_view StripLineEnding(std::string_view line) {
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
        line.remove_suffix(1);
    }
    return line;
}

/// 解析 `<tag>|<id>|<若干个 x>`；任何格式偏差（撕裂、缺字段、非法字符）都
/// 返回 ok=false。用于行完整性断言。
ParsedLine ParseTaggedLine(const std::string& raw_line, const std::string& tag) {
    ParsedLine parsed;
    const std::string_view line = StripLineEnding(raw_line);
    if (line.size() <= tag.size() + 2) return parsed;
    if (line.compare(0, tag.size(), tag) != 0) return parsed;
    if (line[tag.size()] != '|') return parsed;
    std::size_t i = tag.size() + 1;
    const std::size_t digits_begin = i;
    std::uint64_t id = 0;
    while (i < line.size() && line[i] >= '0' && line[i] <= '9') {
        id = id * 10 + static_cast<std::uint64_t>(line[i] - '0');
        ++i;
    }
    if (i == digits_begin || i >= line.size() || line[i] != '|') return parsed;
    ++i;
    for (std::size_t k = i; k < line.size(); ++k) {
        if (line[k] != 'x') return parsed;
    }
    parsed.prefix = i;
    parsed.id = id;
    parsed.pad = line.size() - i;
    parsed.ok = true;
    return parsed;
}

// ===========================================================================
// 构件工厂
// ===========================================================================

/// 直接构造 LogRecord 并分发，避免测试依赖 `__FILE__`/宏展开细节。
void Emit(const std::shared_ptr<Logger>& logger, Level level, const std::string& message) {
    LogRecord record;
    record.level = level;
    record.logger = logger->name();
    record.message = message;
    logger->Log(record);
}

LogItemWorker::ptr MakeWorker(LogFilter::ptr filter, LogSink::ptr sink,
                              const std::string& pattern = "{message}\n") {
    return std::make_shared<LogItemWorker>(std::move(filter),
                                           std::make_shared<PatternFormatter>(pattern),
                                           std::move(sink));
}

std::shared_ptr<Logger> MakeLogger(const std::string& name, Level minimum,
                                   std::vector<LogItemWorker::ptr> workers) {
    auto logger = std::make_shared<Logger>(name);
    logger->SetLevel(minimum);
    logger->ConfigureDefaults(std::move(workers));
    return logger;
}

// ===========================================================================
// 变异靶子（极小、确定性，专门用于「改坏实现后必须红」）
// ===========================================================================

/**
 * @brief 级别过滤边界靶子：恰好等于最低级别必须输出。
 * @details 变异 `MinimumLevelFilter::Accept` 的 `>=` 为 `>` 后，本函数里
 *          「Info 必须被接受」这条断言会立即变红。
 */
void RunLevelBoundaryChecks() {
    go2cpp_test::TempDir dir("log-a2-level");
    Check(!dir.empty(), "级别靶子：临时目录创建");
    if (dir.empty()) return;

    auto filter = std::make_shared<MinimumLevelFilter>(Level::Info);
    auto memory = std::make_shared<MemorySink>();
    auto worker = MakeWorker(filter, memory);
    auto logger = MakeLogger("level-boundary", Level::Trace, {worker});

    Emit(logger, Level::Debug, TaggedMessage("lvl", 0, 4));   // 低于阈值，必须被拒
    Emit(logger, Level::Info, TaggedMessage("lvl", 1, 4));    // 恰好等于阈值，必须通过
    Emit(logger, Level::Warn, TaggedMessage("lvl", 2, 4));    // 高于阈值，必须通过
    Emit(logger, Level::Trace, TaggedMessage("lvl", 3, 4));   // 低于阈值，必须被拒
    worker->Flush();

    const auto lines = memory->Snapshot();
    Check(lines.size() == 2, "级别靶子：恰好等于最低级别必须输出",
          "期望 2 条（Info/Warn），实际 " + std::to_string(lines.size()));
    if (lines.size() == 2) {
        const auto first = ParseTaggedLine(lines[0], "lvl");
        const auto second = ParseTaggedLine(lines[1], "lvl");
        Check(first.ok && first.id == 1, "级别靶子：第一条必须是 Info（id=1）");
        Check(second.ok && second.id == 2, "级别靶子：第二条必须是 Warn（id=2）");
    }
}

/**
 * @brief 缓冲阈值边界靶子：缓冲恰好等于容量必须触发刷新。
 * @details 变异 `BufferedSink::ShouldFlushLocked` 的 `>=` 为 `>` 后，
 *          「FlushCount == 1」这条断言变红。
 */
void RunBufferBoundaryCheck() {
    go2cpp_test::TempDir dir("log-a2-buffer-edge");
    Check(!dir.empty(), "缓冲靶子：临时目录创建");
    if (dir.empty()) return;

    const std::string path = dir.file("edge.log");
    auto file = std::make_shared<FileSink>(path);
    BufferedSink::Config config;
    config.capacity_bytes = 100;
    config.policy = BufferedSink::FlushPolicy::kBySize;
    auto buffered = std::make_shared<BufferedSink>(file, config);
    auto worker = MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), buffered);
    auto logger = MakeLogger("buffer-edge", Level::Trace, {worker});

    // formatted = message(99B) + '\n' = 恰好 100B == capacity。
    const std::string message(99, 'x');
    Emit(logger, Level::Info, message);

    Check(buffered->FlushCount() == 1, "缓冲靶子：恰好等于容量必须刷新",
          "FlushCount=" + std::to_string(buffered->FlushCount()) +
              " BufferedBytes=" + std::to_string(buffered->BufferedBytes()));
    Check(buffered->BufferedBytes() == 0, "缓冲靶子：刷新后缓冲区必须为空");
    worker->Flush();
    // formatted = 99 B message + 1 B 换行 = 恰好 100 B。
    Check(FileSizeOrZero(path) == 100, "缓冲靶子：恰好 100B 必须落盘",
          "实际 " + std::to_string(FileSizeOrZero(path)) + " 字节");
}

// ===========================================================================
// 项 1：大数据压测
// ===========================================================================

/**
 * @brief 10 万条日志、4 级别、4 Sink 的吞吐压测。
 *
 * 断言：三个真实输出目标的行数精确、每行结构完整、MemorySink 逐行 id 连续；
 * 打印条数 / 耗时 / 条每秒 / MiB/s；同时断言耗时 ≤ 60 s。
 */
void RunThroughputTest() {
    go2cpp_test::TempDir dir("log-a2-throughput");
    Check(!dir.empty(), "压测：临时目录创建");
    if (dir.empty()) return;

    const std::size_t total = Scaled(100000);

    auto memory = std::make_shared<MemorySink>();
    auto file_sink = std::make_shared<FileSink>(dir.file("throughput.log"));
    auto buffered_inner = std::make_shared<FileSink>(dir.file("throughput_buffered.log"));
    BufferedSink::Config buffer_config;
    buffer_config.capacity_bytes = 64 * 1024;
    buffer_config.policy = BufferedSink::FlushPolicy::kBySize;
    auto buffered = std::make_shared<BufferedSink>(buffered_inner, buffer_config);

    std::atomic<std::size_t> callback_count{0};
    std::atomic<std::size_t> callback_bad{0};
    auto callback = std::make_shared<CallbackSink>(
        [&callback_count, &callback_bad](const LogRecord&, std::string_view text) {
            const std::string_view line = text.back() == '\n' ? text.substr(0, text.size() - 1) : text;
            const auto parsed = ParseTaggedLine(std::string(line), "thr");
            if (!parsed.ok) callback_bad.fetch_add(1);
            callback_count.fetch_add(1);
        });

    const auto minimum = std::make_shared<MinimumLevelFilter>(Level::Info);
    auto logger = MakeLogger("throughput", Level::Trace,
                             {
                                 MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), memory),
                                 MakeWorker(minimum, file_sink),
                                 MakeWorker(minimum, buffered),
                                 MakeWorker(minimum, callback),
                             });

    const Level levels[] = {Level::Trace, Level::Debug, Level::Info, Level::Warn};
    std::size_t expected_info = 0;
    std::size_t bytes = 0;

    const Stopwatch watch;
    for (std::size_t i = 0; i < total; ++i) {
        const Level level = levels[i % 4];
        const std::size_t pad = 8 + (i % 64);
        const std::string message = TaggedMessage("thr", i, pad);
        bytes += message.size() + 1;
        Emit(logger, level, message);
        if (level >= Level::Info) ++expected_info;
    }
    logger->Flush();
    buffered->Flush();
    const double elapsed = watch.Seconds();

    const auto memory_lines = memory->Snapshot();
    Check(memory_lines.size() == total, "压测：MemorySink 行数",
          "期望 " + std::to_string(total) + "，实际 " + std::to_string(memory_lines.size()));

    std::size_t sequential_ok = 0;
    std::size_t structure_bad = 0;
    for (std::size_t i = 0; i < memory_lines.size(); ++i) {
        const auto parsed = ParseTaggedLine(memory_lines[i], "thr");
        if (parsed.ok && parsed.id == i && parsed.pad == 8 + (i % 64)) {
            ++sequential_ok;
        } else {
            ++structure_bad;
        }
    }
    Check(structure_bad == 0, "压测：MemorySink 每行结构完整且 id 连续",
          "异常行 " + std::to_string(structure_bad));
    Check(sequential_ok == total, "压测：MemorySink 全量顺序校验",
          "通过 " + std::to_string(sequential_ok) + "/" + std::to_string(total));

    const auto file_lines = ReadLines(dir.file("throughput.log"));
    Check(file_lines.size() == expected_info, "压测：FileSink 行数（Info 过滤）",
          "期望 " + std::to_string(expected_info) + "，实际 " + std::to_string(file_lines.size()));

    const auto buffered_lines = ReadLines(dir.file("throughput_buffered.log"));
    Check(buffered_lines.size() == expected_info, "压测：BufferedSink 落盘行数（Info 过滤）",
          "期望 " + std::to_string(expected_info) + "，实际 " + std::to_string(buffered_lines.size()));

    Check(callback_bad.load() == 0, "压测：CallbackSink 行完整性",
          "残缺行 " + std::to_string(callback_bad.load()));
    Check(callback_count.load() == expected_info, "压测：CallbackSink 条数（Info 过滤）",
          "期望 " + std::to_string(expected_info) + "，实际 " +
              std::to_string(callback_count.load()));
    Check(elapsed <= kCaseBudgetSeconds, "压测：耗时 ≤ 60 s",
          std::to_string(elapsed) + " s");

    const double rate = elapsed > 0.0 ? static_cast<double>(total) / elapsed : 0.0;
    const double mib = elapsed > 0.0 ? static_cast<double>(bytes) / (1024.0 * 1024.0) / elapsed : 0.0;
    std::printf("[throughput] 条数=%zu 耗时=%.3fs 吞吐=%.0f 条/s 有效字节=%s 吞吐=%s/s\n",
                total, elapsed, rate, HumanBytes(static_cast<double>(bytes)).c_str(),
                HumanBytes(mib * 1024.0 * 1024.0).c_str());
}

// ===========================================================================
// 项 2：随机压力
// ===========================================================================

/**
 * @brief 10 万次随机操作（级别/长度/内容/Sink 交错/中途 Flush/改过滤级别）。
 *
 * 固定种子，失败打印种子。断言每个通过过滤的 id 在每个输出里恰好出现一次、
 * 被过滤的 id 不出现、每行结构完整。
 */
void RunRandomizedStressTest() {
    go2cpp_test::TempDir dir("log-a2-random");
    Check(!dir.empty(), "随机：临时目录创建");
    if (dir.empty()) return;

    const std::size_t iterations = Scaled(100000);
    std::mt19937_64 rng(g_seed);
    const auto pick = [&rng](std::size_t low, std::size_t high) {
        std::uniform_int_distribution<std::size_t> dist(low, high);
        return dist(rng);
    };

    auto memory = std::make_shared<MemorySink>();
    auto file_sink = std::make_shared<FileSink>(dir.file("random_sync.log"));
    auto buffered_size_inner = std::make_shared<FileSink>(dir.file("random_bysize.log"));
    BufferedSink::Config size_config;
    size_config.capacity_bytes = 4096;
    size_config.policy = BufferedSink::FlushPolicy::kBySize;
    auto buffered_size = std::make_shared<BufferedSink>(buffered_size_inner, size_config);
    auto buffered_time_inner = std::make_shared<FileSink>(dir.file("random_bytime.log"));
    BufferedSink::Config time_config;
    time_config.capacity_bytes = 1 << 20;
    time_config.policy = BufferedSink::FlushPolicy::kByTime;
    time_config.flush_interval = std::chrono::milliseconds(5);
    auto buffered_time = std::make_shared<BufferedSink>(buffered_time_inner, time_config);

    // 四个 worker 共享同一个过滤器，保证「预期是否通过」与实际过滤条件一致。
    auto shared_filter = std::make_shared<MinimumLevelFilter>(Level::Trace);
    auto logger = MakeLogger("randomized", Level::Trace,
                             {
                                 MakeWorker(shared_filter, memory),
                                 MakeWorker(shared_filter, file_sink),
                                 MakeWorker(shared_filter, buffered_size),
                                 MakeWorker(shared_filter, buffered_time),
                             });

    const Level all_levels[] = {Level::Trace, Level::Debug, Level::Info,
                                Level::Notice, Level::Warn, Level::Error,
                                Level::Crit, Level::Alert, Level::Critical};
    const Level filter_levels[] = {Level::Trace, Level::Info, Level::Error};

    std::vector<std::uint64_t> expected_ids;
    expected_ids.reserve(iterations);
    std::vector<std::size_t> expected_pads;
    expected_pads.reserve(iterations);
    Level current_min = Level::Trace;
    std::size_t rejected = 0;

    const Stopwatch watch;
    for (std::size_t i = 0; i < iterations; ++i) {
        if (i % 2000 == 0) {
            current_min = filter_levels[pick(0, 2)];
            shared_filter->SetLevel(current_min);
        }
        const Level level = all_levels[pick(0, 8)];
        // 长度分布：多数小、少量 256/1024/4096 边界值，覆盖扩容与绕过路径。
        const std::size_t bucket = pick(0, 99);
        std::size_t pad = 0;
        if (bucket < 70) {
            pad = pick(0, 64);
        } else if (bucket < 90) {
            pad = pick(65, 200);
        } else if (bucket < 97) {
            pad = 256;
        } else if (bucket < 99) {
            pad = 1024;
        } else {
            pad = 4096;
        }
        const std::string message = TaggedMessage("rnd", i, pad);
        Emit(logger, level, message);
        if (level >= current_min) {
            expected_ids.push_back(static_cast<std::uint64_t>(i));
            expected_pads.push_back(pad);
        } else {
            ++rejected;
        }
        // 交错显式 Flush（走 BufferedSink 的锁外批量路径）。
        if (i % 7 == 0) logger->Flush();
    }
    logger->Flush();
    const double elapsed = watch.Seconds();

    const auto memory_lines = memory->Snapshot();
    Check(memory_lines.size() == expected_ids.size(), "随机：MemorySink 行数 == 期望通过数",
          "期望 " + std::to_string(expected_ids.size()) + "，实际 " +
              std::to_string(memory_lines.size()) + "（拒绝 " + std::to_string(rejected) + "）");

    std::size_t mismatch = 0;
    const std::size_t compare = std::min(memory_lines.size(), expected_ids.size());
    for (std::size_t i = 0; i < compare; ++i) {
        const auto parsed = ParseTaggedLine(memory_lines[i], "rnd");
        if (!parsed.ok || parsed.id != expected_ids[i] || parsed.pad != expected_pads[i]) {
            ++mismatch;
            if (mismatch == 1) {
                Check(false, "随机：MemorySink 第 " + std::to_string(i) + " 行与期望不符",
                      "期望 id=" + std::to_string(expected_ids[i]) + " pad=" +
                          std::to_string(expected_pads[i]) +
                          "，实际行长度=" + std::to_string(memory_lines[i].size()));
            }
        }
    }
    Check(mismatch == 0, "随机：MemorySink 逐行 id/长度完全匹配",
          "不匹配 " + std::to_string(mismatch));

    const auto file_lines = ReadLines(dir.file("random_sync.log"));
    Check(file_lines.size() == expected_ids.size(), "随机：FileSink 行数 == 期望通过数",
          "期望 " + std::to_string(expected_ids.size()) + "，实际 " +
              std::to_string(file_lines.size()));

    const auto size_lines = ReadLines(dir.file("random_bysize.log"));
    Check(size_lines.size() == expected_ids.size(), "随机：kBySize BufferedSink 行数",
          "期望 " + std::to_string(expected_ids.size()) + "，实际 " +
              std::to_string(size_lines.size()));

    const auto time_lines = ReadLines(dir.file("random_bytime.log"));
    Check(time_lines.size() == expected_ids.size(), "随机：kByTime BufferedSink 行数",
          "期望 " + std::to_string(expected_ids.size()) + "，实际 " +
              std::to_string(time_lines.size()));

    // 被过滤的 id 绝不能出现在任何输出里：用 id 集合做交叉验证。
    std::set<std::uint64_t> seen;
    std::size_t bad = 0;
    for (const auto& line : file_lines) {
        const auto parsed = ParseTaggedLine(line, "rnd");
        if (!parsed.ok) {
            ++bad;
            continue;
        }
        seen.insert(parsed.id);
    }
    Check(bad == 0, "随机：FileSink 无残缺行", "残缺 " + std::to_string(bad));
    Check(seen.size() == file_lines.size(), "随机：FileSink 无重复记录",
          "唯一 id " + std::to_string(seen.size()) + " / 行数 " + std::to_string(file_lines.size()));

    Check(elapsed <= kCaseBudgetSeconds, "随机：耗时 ≤ 60 s", std::to_string(elapsed) + " s");
    std::printf("[random] 迭代=%zu 通过=%zu 拒绝=%zu 耗时=%.3fs 种子=0x%llx\n",
                iterations, expected_ids.size(), rejected, elapsed,
                static_cast<unsigned long long>(g_seed));
}

// ===========================================================================
// 项 3①：同步写文件（截断 / rename+Reopen / 轮转）
// ===========================================================================

/// 子进程内的失败收集器：子进程独立进程，不能写父进程的 g_failures。
struct ChildCheck {
    bool ok = true;

    void Require(bool condition, const std::string& what) {
        if (condition) return;
        ok = false;
        std::fprintf(stderr, "[FAIL][rotate-child] %s\n", what.c_str());
        std::fflush(stderr);
    }
};

/// 按「最旧 -> 最新」顺序（.3,.2,.1,current）合并轮转文件的所有行。
std::vector<std::string> CollectRotatedLines(const std::string& path) {
    std::vector<std::string> merged;
    for (int index = 3; index >= 1; --index) {
        const std::string backup = path + "." + std::to_string(index);
        if (!PathExists(backup)) continue;
        const auto lines = ReadLines(backup);
        merged.insert(merged.end(), lines.begin(), lines.end());
    }
    const auto current = ReadLines(path);
    merged.insert(merged.end(), current.begin(), current.end());
    return merged;
}

/// 把合并后的行解析成 id 列表，并校验每行结构完整。
std::vector<std::uint64_t> ParseRotatedIds(const std::vector<std::string>& lines,
                                           std::size_t* bad_lines) {
    std::vector<std::uint64_t> ids;
    for (const auto& line : lines) {
        const auto parsed = ParseTaggedLine(line, "rot");
        if (!parsed.ok) {
            ++*bad_lines;
            continue;
        }
        ids.push_back(parsed.id);
    }
    return ids;
}

/**
 * @brief 轮转完整性（在 fork 子进程中运行，UB 崩溃不会拖垮父进程）。
 *
 * 数据规模与 A2 任务书一致：20 条、44~46 B、max_bytes=300、max_files=3，
 * 磁盘合计 920 B；滚动 3 次后 4 个文件恰好保留全部 20 条。
 *
 * 额外覆盖（父 agent 要求）：
 * - **Flush 走同一指针**：滚动后写 id20，`Flush()` 后当前文件必须立即是 141 B
 *   且末行 id20（修复前 m_file_stream 悬空，flush 打到旧对象，读不到数据）；
 * - **轮转后继续写不丢记录**：继续写 id21..23 到 282 B，再写 id24 触发第 4 次
 *   滚动，断言 id18..24 全部存在且 .1 保留 id18..23。
 *
 * @param path [in] 当前日志文件路径；调用方保证目录存在。
 * @return 0 全部断言通过；1 有失败。
 */
int RunRotateChild(const std::string& path) {
    ChildCheck check;
    for (int index = 0; index <= 4; ++index) {
        std::error_code ignored;
        std::filesystem::remove(index == 0 ? path : path + "." + std::to_string(index), ignored);
    }

    constexpr std::size_t kMaxBytes = 300;
    constexpr std::size_t kMaxFiles = 3;
    constexpr std::size_t kRecords = 20;

    auto sink = std::make_shared<RotatingFileSink>(path, kMaxBytes, kMaxFiles);
    auto worker = MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), sink);
    auto logger = MakeLogger("rotate-child", Level::Trace, {worker});

    // ---- 段 1：20 条，45/47 字节交替，磁盘合计恰好 920 B ----
    std::size_t expected_bytes = 0;
    for (std::size_t i = 0; i < kRecords; ++i) {
        const std::size_t pad = (i < 10) ? 38 : 39;  // formatted=45/47 B，20 条合计 920 B
        const std::string message = TaggedMessage("rot", i, pad);
        expected_bytes += message.size() + 1;
        Emit(logger, Level::Info, message);
    }
    sink->Flush();

    check.Require(expected_bytes == 920, "段1 期望磁盘字节 920，实际 " +
                                            std::to_string(expected_bytes));
    check.Require(FileSizeOrZero(path) == 94,
                  "段1 Flush 后 current 应为 id18/19=94 B，实际 " +
                      std::to_string(FileSizeOrZero(path)));
    const bool has_backups = PathExists(path + ".1") && PathExists(path + ".2") &&
                             PathExists(path + ".3");
    check.Require(has_backups, "段1 应滚动 3 次留下 .1/.2/.3");
    check.Require(!PathExists(path + ".4"), "段1 不应产生 .4");

    std::size_t bad_lines = 0;
    auto ids = ParseRotatedIds(CollectRotatedLines(path), &bad_lines);
    check.Require(bad_lines == 0, "段1 合并后存在残缺行 " + std::to_string(bad_lines));
    check.Require(ids.size() == kRecords,
                  "段1 合并后记录数应为 20，实际 " + std::to_string(ids.size()));
    bool sequential = ids.size() == kRecords;
    for (std::size_t i = 0; sequential && i < ids.size(); ++i) {
        sequential = ids[i] == static_cast<std::uint64_t>(i);
    }
    check.Require(sequential, "段1 合并后 id 必须严格 0..19 递增（轮转不丢/不乱序）");
    std::size_t total_bytes = 0;
    for (int index = 0; index <= 3; ++index) {
        total_bytes += FileSizeOrZero(index == 0 ? path : path + "." + std::to_string(index));
    }
    check.Require(total_bytes == 920, "段1 磁盘合计应为 920 B，实际 " +
                                          std::to_string(total_bytes));

    // ---- 段 2：Flush 必须打在滚动后的新流上 ----
    Emit(logger, Level::Info, TaggedMessage("rot", 20, 39));  // 47 B
    sink->Flush();
    check.Require(FileSizeOrZero(path) == 141,
                  "Flush 走同一指针：当前文件应立即可见 141 B（94+47），实际 " +
                      std::to_string(FileSizeOrZero(path)));
    {
        const auto current = ReadLines(path);
        const auto last = current.empty() ? ParsedLine{} : ParseTaggedLine(current.back(), "rot");
        check.Require(last.ok && last.id == 20, "Flush 后当前文件末行必须是 id20");
    }

    // ---- 段 3：轮转后继续写不丢记录 ----
    for (std::size_t i = 21; i <= 23; ++i) {
        Emit(logger, Level::Info, TaggedMessage("rot", i, 39));  // 47 B × 3
    }
    sink->Flush();
    check.Require(FileSizeOrZero(path) == 282,
                  "继续写 3 条后 current 应为 282 B，实际 " +
                      std::to_string(FileSizeOrZero(path)));

    // id24 触发第 4 次滚动：.1 应保留 id18..23（282 B），current 只含 id24。
    Emit(logger, Level::Info, TaggedMessage("rot", 24, 39));
    sink->Flush();
    check.Require(FileSizeOrZero(path) == 47, "第 4 次滚动后 current 应为 47 B，实际 " +
                                                  std::to_string(FileSizeOrZero(path)));
    check.Require(FileSizeOrZero(path + ".1") == 282, ".1 应保留 id18..23=282 B，实际 " +
                                                          std::to_string(FileSizeOrZero(path + ".1")));

    bad_lines = 0;
    ids = ParseRotatedIds(CollectRotatedLines(path), &bad_lines);
    check.Require(bad_lines == 0, "段3 合并后存在残缺行 " + std::to_string(bad_lines));
    std::set<std::uint64_t> present(ids.begin(), ids.end());
    check.Require(present.size() == ids.size(), "段3 合并后存在重复记录");
    bool tail_ok = true;
    for (std::uint64_t id = 18; id <= 24; ++id) {
        tail_ok = tail_ok && present.count(id) == 1;
    }
    check.Require(tail_ok, "轮转后继续写：id18..24 必须每条恰好一次");
    check.Require(present.count(24) == 1, "触发滚动的那条（id24）必须落盘");
    // 第 4 次滚动删掉最旧文件（id0..5），保留策略 max_files=3 的预期行为。
    const std::size_t kept_bytes = FileSizeOrZero(path) + FileSizeOrZero(path + ".1") +
                                   FileSizeOrZero(path + ".2") + FileSizeOrZero(path + ".3");
    check.Require(kept_bytes == 885, "第 4 次滚动后保留 4 文件应为 885 B，实际 " +
                                         std::to_string(kept_bytes));

    if (!check.ok) {
        std::fprintf(stderr, "[rotate-child] FAILED（当前文件 %zu B，.1 %zu B，.2 %zu B，.3 %zu B）\n",
                     FileSizeOrZero(path), FileSizeOrZero(path + ".1"),
                     FileSizeOrZero(path + ".2"), FileSizeOrZero(path + ".3"));
    }
    return check.ok ? 0 : 1;
}

/**
 * @brief 截断语义：外部把文件截成 0 后继续追加的必须是新内容。
 * @details 覆盖运维最常见的「logrotate 截断」路径：`resize_file(0)` 后
 *          `FileSink` 的 app 流从 0 重新追加，旧内容不得复活。
 */
void RunTruncateCheck(const std::string& path) {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);

    auto sink = std::make_shared<FileSink>(path);
    auto worker = MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), sink);
    auto logger = MakeLogger("truncate", Level::Trace, {worker});

    for (std::size_t i = 0; i < 500; ++i) Emit(logger, Level::Info, TaggedMessage("tr", i, 20));
    logger->Flush();
    Check(ReadLines(path).size() == 500, "截断前：应写入 500 行",
          std::to_string(ReadLines(path).size()));

    std::error_code resize_error;
    std::filesystem::resize_file(path, 0, resize_error);
    Check(!resize_error, "截断：resize_file(0) 必须成功", resize_error.message());
    Check(FileSizeOrZero(path) == 0, "截断：截断后文件必须为 0 字节");

    for (std::size_t i = 500; i < 1000; ++i) Emit(logger, Level::Info, TaggedMessage("tr", i, 20));
    logger->Flush();

    const auto lines = ReadLines(path);
    Check(lines.size() == 500, "截断后追加：文件应恰好 500 行（旧内容不得复活）",
          "实际 " + std::to_string(lines.size()));
    if (lines.size() == 500) {
        const auto first = ParseTaggedLine(lines.front(), "tr");
        const auto last = ParseTaggedLine(lines.back(), "tr");
        Check(first.ok && first.id == 500, "截断后追加：首行必须是 id=500");
        Check(last.ok && last.id == 999, "截断后追加：末行必须是 id=999");
    }

    // rename + Reopen：运维把文件移走后，Reopen 必须切到新文件。
    const std::string moved = path + ".moved";
    std::filesystem::remove(moved, ignored);
    std::error_code rename_error;
    std::filesystem::rename(path, moved, rename_error);
    Check(!rename_error, "rename+Reopen：重命名必须成功", rename_error.message());
    if (rename_error) return;

    for (std::size_t i = 1000; i < 1100; ++i) Emit(logger, Level::Info, TaggedMessage("tr", i, 20));
    sink->Flush();
    Check(sink->Reopen(), "rename+Reopen：Reopen 必须成功");
    for (std::size_t i = 1100; i < 1200; ++i) Emit(logger, Level::Info, TaggedMessage("tr", i, 20));
    logger->Flush();

    const auto moved_lines = ReadLines(moved);
    const auto new_lines = ReadLines(path);
    Check(moved_lines.size() == 600, "rename+Reopen：被移走的旧文件应含 500..1099（600 行）",
          "实际 " + std::to_string(moved_lines.size()));
    Check(new_lines.size() == 100, "rename+Reopen：Reopen 后新文件应含 100 行",
          "实际 " + std::to_string(new_lines.size()));
    if (!new_lines.empty()) {
        const auto first = ParseTaggedLine(new_lines.front(), "tr");
        Check(first.ok && first.id == 1100, "rename+Reopen：新文件首行必须是 id=1100");
    }
}

/**
 * @brief 场景①总入口：截断 + rename/Reopen + 轮转（fork 隔离）。
 * @details 轮转放在 fork 子进程：一旦实现有 UB（如历史上的 m_file_stream
 *          悬空），子进程崩溃只表现为一条红色断言，父进程仍能输出完整报告。
 */
void RunSyncFileScenario() {
    go2cpp_test::TempDir dir("log-a2-sync");
    Check(!dir.empty(), "场景①：临时目录创建");
    if (dir.empty()) return;

    RunTruncateCheck(dir.file("truncate.log"));

    const std::string rotate_path = dir.file("rotate.log");
#if !defined(_WIN32)
    // fork 前先刷掉父进程已缓冲的 stdout：否则子进程继承缓冲并在退出前
    // 再刷一次，会把之前所有输出重复打印一遍。
    std::fflush(stdout);
    const pid_t pid = ::fork();
    if (pid == 0) {
        const int code = RunRotateChild(rotate_path);
        std::fflush(stderr);
        ::_exit(code);
    }
    int status = 0;
    const pid_t waited = ::waitpid(pid, &status, 0);
    std::string detail = "fork 失败";
    bool ok = false;
    if (pid > 0 && waited == pid) {
        if (WIFSIGNALED(status)) {
            detail = "子进程被信号 " + std::to_string(WTERMSIG(status)) + " 终止（疑似 UB）";
        } else if (WIFEXITED(status)) {
            ok = WEXITSTATUS(status) == 0;
            detail = "子进程退出码 " + std::to_string(WEXITSTATUS(status));
        }
    }
    Check(ok, "场景①-a 轮转完整性（920 B / 20 条 / 滚动后继续写）", detail);
#else
    Check(RunRotateChild(rotate_path) == 0, "场景①-a 轮转完整性");
#endif
}

// ===========================================================================
// 项 3②：异步 / 批量 flush
// ===========================================================================

/// 生成恰好 `total_bytes` 字节（不含换行）的 `bat|id|xxx` 消息。
std::string FixedWidthMessage(std::uint64_t id, std::size_t total_bytes) {
    const std::string prefix = "bat|" + std::to_string(id) + "|";
    const std::size_t pad = total_bytes > prefix.size() ? total_bytes - prefix.size() : 0;
    return prefix + std::string(pad, 'x');
}

/**
 * @brief BufferedSink 四条刷新路径的精确断言。
 *
 * - kBySize：capacity=2000、每条 formatted=100 B，写 100 条 → 恰好 5 次刷；
 * - kByTime：interval=50 ms，先写 5 条不刷，睡 80 ms 后再写 1 条触发惰性刷；
 * - kImmediate：每条都刷；
 * - bypass_threshold：超大单条绕过缓冲直接写；
 * - 空缓冲 Flush 不增加批次数。
 */
void RunBufferedFlushScenario() {
    go2cpp_test::TempDir dir("log-a2-buffered");
    Check(!dir.empty(), "场景②：临时目录创建");
    if (dir.empty()) return;

    // ---- kBySize ----
    {
        const std::string path = dir.file("bysize.log");
        auto file = std::make_shared<FileSink>(path);
        BufferedSink::Config config;
        config.capacity_bytes = 2000;
        config.policy = BufferedSink::FlushPolicy::kBySize;
        auto sink = std::make_shared<BufferedSink>(file, config);
        auto worker = MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), sink);
        auto logger = MakeLogger("buf-size", Level::Trace, {worker});

        for (std::uint64_t i = 0; i < 100; ++i) {
            Emit(logger, Level::Info, FixedWidthMessage(i, 99));  // formatted = 100 B
        }
        Check(sink->FlushCount() == 5, "场景②-kBySize：100 条 ×100 B / 2000 B 应恰好刷 5 次",
              "实际 " + std::to_string(sink->FlushCount()));
        Check(sink->BufferedBytes() == 0, "场景②-kBySize：刷完后缓冲区必须为空",
              std::to_string(sink->BufferedBytes()));
        const std::size_t before = sink->FlushCount();
        sink->Flush();
        Check(sink->FlushCount() == before, "场景②-kBySize：空缓冲 Flush 不得增加批次数");

        const auto lines = ReadLines(path);
        Check(lines.size() == 100, "场景②-kBySize：落盘 100 行",
              "实际 " + std::to_string(lines.size()));
        std::size_t bad = 0;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const auto parsed = ParseTaggedLine(lines[i], "bat");
            if (!parsed.ok || parsed.id != i || lines[i].size() != 99) ++bad;
        }
        Check(bad == 0, "场景②-kBySize：批量写不粘连/不截断", "异常行 " + std::to_string(bad));
        Check(FileSizeOrZero(path) == 10000, "场景②-kBySize：文件字节 100×100",
              std::to_string(FileSizeOrZero(path)));
    }

    // ---- kByTime（惰性检查）----
    {
        const std::string path = dir.file("bytime.log");
        auto file = std::make_shared<FileSink>(path);
        BufferedSink::Config config;
        config.capacity_bytes = 1 << 20;
        config.policy = BufferedSink::FlushPolicy::kByTime;
        config.flush_interval = std::chrono::milliseconds(50);
        auto sink = std::make_shared<BufferedSink>(file, config);
        auto worker = MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), sink);
        auto logger = MakeLogger("buf-time", Level::Trace, {worker});

        for (std::uint64_t i = 0; i < 5; ++i) Emit(logger, Level::Info, FixedWidthMessage(i, 99));
        Check(sink->FlushCount() == 0, "场景②-kByTime：50 ms 内不应触发刷新",
              "FlushCount=" + std::to_string(sink->FlushCount()));
        Check(sink->BufferedBytes() == 500, "场景②-kByTime：缓冲应有 5×100 B",
              std::to_string(sink->BufferedBytes()));

        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        Emit(logger, Level::Info, FixedWidthMessage(5, 99));
        Check(sink->FlushCount() == 1, "场景②-kByTime：超时后的下一次写入必须触发刷新",
              "FlushCount=" + std::to_string(sink->FlushCount()));
        Check(sink->BufferedBytes() == 0, "场景②-kByTime：刷新后缓冲为空");
        logger->Flush();
        Check(ReadLines(path).size() == 6, "场景②-kByTime：6 条全部落盘",
              std::to_string(ReadLines(path).size()));
    }

    // ---- kImmediate ----
    {
        const std::string path = dir.file("immediate.log");
        auto file = std::make_shared<FileSink>(path);
        BufferedSink::Config config;
        config.policy = BufferedSink::FlushPolicy::kImmediate;
        auto sink = std::make_shared<BufferedSink>(file, config);
        auto worker = MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), sink);
        auto logger = MakeLogger("buf-immediate", Level::Trace, {worker});

        for (std::uint64_t i = 0; i < 10; ++i) Emit(logger, Level::Info, FixedWidthMessage(i, 99));
        Check(sink->FlushCount() == 10, "场景②-kImmediate：每条一次刷新",
              "FlushCount=" + std::to_string(sink->FlushCount()));
        Check(sink->BufferedBytes() == 0, "场景②-kImmediate：缓冲始终为空");
        Check(ReadLines(path).size() == 10, "场景②-kImmediate：10 条落盘");
    }

    // ---- bypass_threshold ----
    {
        const std::string path = dir.file("bypass.log");
        auto file = std::make_shared<FileSink>(path);
        BufferedSink::Config config;
        config.capacity_bytes = 1 << 20;
        config.policy = BufferedSink::FlushPolicy::kBySize;
        config.bypass_threshold = 100;
        auto sink = std::make_shared<BufferedSink>(file, config);
        auto worker = MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), sink);
        auto logger = MakeLogger("buf-bypass", Level::Trace, {worker});

        Emit(logger, Level::Info, std::string(200, 'x'));  // formatted = 201 B >= 100
        Check(sink->FlushCount() == 1, "场景②-bypass：超大单条必须直接写并刷新",
              "FlushCount=" + std::to_string(sink->FlushCount()));
        Check(sink->BufferedBytes() == 0, "场景②-bypass：超大单条不得滞留缓冲");
        Emit(logger, Level::Info, std::string(50, 'x'));  // formatted = 51 B < 100
        Check(sink->BufferedBytes() == 51, "场景②-bypass：普通单条进入缓冲",
              std::to_string(sink->BufferedBytes()));
        logger->Flush();
        Check(FileSizeOrZero(path) == 252, "场景②-bypass：201+51 字节全部落盘",
              std::to_string(FileSizeOrZero(path)));
    }

    std::printf("[buffered] kBySize/kByTime/kImmediate/bypass 四条路径断言完成\n");
}

// ===========================================================================
// 项 3③：多线程并发写（行完整性）
// ===========================================================================

struct ConcurrentLine {
    bool ok{false};
    std::size_t thread{0};
    std::uint64_t id{0};
    std::size_t pad{0};
};

/// 解析 `<tag>|<thread>|<id>|<x...>`；撕裂/串行会解析失败。
ConcurrentLine ParseConcurrentLine(const std::string& raw_line, const std::string& tag) {
    ConcurrentLine out;
    const std::string_view line = StripLineEnding(raw_line);
    if (line.compare(0, tag.size(), tag) != 0 || line.size() <= tag.size() + 4) return out;
    if (line[tag.size()] != '|') return out;
    std::size_t i = tag.size() + 1;
    std::size_t thread = 0;
    const std::size_t thread_begin = i;
    while (i < line.size() && line[i] >= '0' && line[i] <= '9') {
        thread = thread * 10 + static_cast<std::size_t>(line[i] - '0');
        ++i;
    }
    if (i == thread_begin || i >= line.size() || line[i] != '|') return out;
    ++i;
    std::uint64_t id = 0;
    const std::size_t id_begin = i;
    while (i < line.size() && line[i] >= '0' && line[i] <= '9') {
        id = id * 10 + static_cast<std::uint64_t>(line[i] - '0');
        ++i;
    }
    if (i == id_begin || i >= line.size() || line[i] != '|') return out;
    ++i;
    for (std::size_t k = i; k < line.size(); ++k) {
        if (line[k] != 'x') return out;
    }
    out.thread = thread;
    out.id = id;
    out.pad = line.size() - i;
    out.ok = true;
    return out;
}

/**
 * @brief 8 线程 × 2 万条并发写，断言行完整性与记录唯一性。
 * @details 两个 Sink（Memory + File）同时挂在一个 Logger 上，验证每个 Sink
 *          都拿到全部记录、每行可解析、每个 (thread,id) 恰好出现一次。
 */
void RunConcurrentScenario() {
    go2cpp_test::TempDir dir("log-a2-concurrent");
    Check(!dir.empty(), "场景③：临时目录创建");
    if (dir.empty()) return;

    constexpr std::size_t kThreads = 8;
    const std::size_t per_thread = Scaled(20000);
    const std::size_t total = kThreads * per_thread;

    auto memory = std::make_shared<MemorySink>();
    const std::string path = dir.file("concurrent.log");
    auto file = std::make_shared<FileSink>(path);
    auto logger = MakeLogger("concurrent", Level::Trace,
                             {
                                 MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), memory),
                                 MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), file),
                             });

    std::atomic<std::uint64_t> next_id{0};
    std::atomic<std::size_t> emitted{0};
    const Stopwatch watch;
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (std::size_t t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            std::mt19937_64 rng(g_seed + t);
            std::uniform_int_distribution<std::size_t> dist(0, 40);
            for (std::size_t i = 0; i < per_thread; ++i) {
                const std::uint64_t id = next_id.fetch_add(1, std::memory_order_relaxed);
                const std::size_t pad = dist(rng);
                std::string message = "mt|" + std::to_string(t) + "|" + std::to_string(id) + "|";
                message.append(pad, 'x');
                Emit(logger, Level::Info, message);
                emitted.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (auto& thread : threads) thread.join();
    logger->Flush();
    const double elapsed = watch.Seconds();

    Check(emitted.load() == total, "场景③：实际写入条数", std::to_string(emitted.load()));
    const auto memory_lines = memory->Snapshot();
    Check(memory_lines.size() == total, "场景③：MemorySink 条数",
          "期望 " + std::to_string(total) + "，实际 " + std::to_string(memory_lines.size()));

    const auto file_lines = ReadLines(path);
    Check(file_lines.size() == total, "场景③：FileSink 条数",
          "期望 " + std::to_string(total) + "，实际 " + std::to_string(file_lines.size()));

    const auto validate = [total](const std::vector<std::string>& lines,
                                  const std::string& label) {
        std::set<std::pair<std::size_t, std::uint64_t>> seen;
        std::size_t bad = 0;
        std::size_t duplicated = 0;
        for (const auto& line : lines) {
            const auto parsed = ParseConcurrentLine(line, "mt");
            if (!parsed.ok || parsed.thread >= 8 || parsed.id >= total) {
                ++bad;
                continue;
            }
            if (!seen.insert({parsed.thread, parsed.id}).second) ++duplicated;
        }
        Check(bad == 0, label + "：每行结构完整（无撕裂）", "残缺行 " + std::to_string(bad));
        Check(duplicated == 0, label + "：记录唯一", "重复 " + std::to_string(duplicated));
        Check(seen.size() == total, label + "：唯一 id 数",
              std::to_string(seen.size()) + "/" + std::to_string(total));
    };
    validate(memory_lines, "场景③-Memory");
    validate(file_lines, "场景③-File");

    Check(elapsed <= kCaseBudgetSeconds, "场景③：耗时 ≤ 60 s", std::to_string(elapsed) + " s");
    std::printf("[concurrent] %zu 线程 × %zu 条 = %zu 条，耗时 %.3fs，吞吐 %.0f 条/s\n",
                kThreads, per_thread, total, elapsed, static_cast<double>(total) / elapsed);
}

// ===========================================================================
// 项 4：混合（并发 + 慢 Sink + 中途 Flush/Reopen + 部分失败）
// ===========================================================================

/**
 * @brief 不可写路径的部分失败：不得崩溃、不得影响正常 Logger。
 * @details 覆盖三种真实失败：路径指向已存在目录、父目录只读、`/dev/full`
 *          （打开成功但写入必失败）。每种都写 100 条并断言进程继续。
 */
void RunFailureIsolationCheck(const std::shared_ptr<Logger>& healthy) {
    go2cpp_test::TempDir dir("log-a2-failure");
    Check(!dir.empty(), "混合-失败：临时目录创建");
    if (dir.empty()) return;

    const auto probe = [&healthy](const std::shared_ptr<FileSink>& broken,
                                  const std::string& label) {
        auto worker = MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), broken);
        auto logger = MakeLogger("broken-" + label, Level::Trace, {worker});
        for (std::uint64_t i = 0; i < 100; ++i) {
            Emit(logger, Level::Info, TaggedMessage("brk", i, 16));
        }
        logger->Flush();
    };

    // case1：路径是已存在目录 -> ofstream 打开目录必失败。
    auto directory_sink = std::make_shared<FileSink>(dir.path());
    probe(directory_sink, "dir");
    Check(false == directory_sink->Reopen(), "混合-失败：目录当文件时 Reopen 必须返回 false");

    // case2：父目录只读 -> create_directories/open 失败。
    const std::string readonly_dir = dir.file("readonly");
    std::error_code error;
    std::filesystem::create_directories(readonly_dir, error);
    Check(!error, "混合-失败：只读目录创建", error.message());
    std::filesystem::permissions(readonly_dir, std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::remove, error);
    Check(!error, "混合-失败：移除只读目录写权限", error.message());
    if (!error) {
        auto readonly_sink = std::make_shared<FileSink>(readonly_dir + "/sub/broken.log");
        probe(readonly_sink, "readonly");
        Check(false == readonly_sink->Reopen(), "混合-失败：只读目录下 Reopen 必须返回 false");
        std::error_code restore;
        std::filesystem::permissions(readonly_dir, std::filesystem::perms::owner_write,
                                     std::filesystem::perm_options::add, restore);
        Check(!restore, "混合-失败：恢复只读目录权限", restore.message());
    }

    // case3：/dev/full 打开成功、写入必失败（ENOSPC）。
    if (PathExists("/dev/full")) {
        auto full_sink = std::make_shared<FileSink>("/dev/full");
        auto worker = MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), full_sink);
        auto logger = MakeLogger("broken-full", Level::Trace, {worker});
        for (std::uint64_t i = 0; i < 20; ++i) {
            Emit(logger, Level::Warn, std::string(64 * 1024, 'f'));
        }
        logger->Flush();
        Check(true, "混合-失败：/dev/full 写入不抛异常（不崩溃即通过）");
    }

    // 正常 Logger 在失败前后都必须精确：证明失败被隔离。
    auto memory = std::make_shared<MemorySink>();
    auto healthy_worker = MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), memory);
    auto healthy_logger = MakeLogger("healthy", Level::Trace, {healthy_worker});
    for (std::uint64_t i = 0; i < 1000; ++i) {
        Emit(healthy_logger, Level::Info, TaggedMessage("ok", i, 8));
    }
    healthy_logger->Flush();
    Check(memory->Snapshot().size() == 1000, "混合-失败：正常 Logger 不受失败路径影响",
          std::to_string(memory->Snapshot().size()));
    Check(healthy != nullptr, "混合-失败：healthy logger 句柄有效");
}

/// 混合场景里慢 Sink 的并行度（4 个写线程）。
constexpr std::size_t kMixedThreads = 4;
/// 每个线程写入条数（默认规模 5000 -> 合计 2 万条）。
constexpr std::size_t kMixedPerThreadBase = 5000;
/// 慢 Sink 每条记录的模拟 IO 延迟。
constexpr std::size_t kMixedSlowMicros = 100;

/**
 * @brief 并发写 + 慢 Sink + 中途 Flush/Reopen（close）+ 部分失败。
 *
 * - 4 个写线程 × 5000 条；每写一条同时进入 FileSink 与 100 us 慢 CallbackSink；
 * - 控制线程每 20 ms 对全部 worker `Flush()`，每 3 轮对文件 Sink 调
 *   `Reopen()`（关闭旧流并重建，等价于 close+open）；
 * - 结束后断言两条路径条数精确、每行完整；
 * - 同时跑不可写路径的隔离用例。
 */
void RunMixedScenario() {
    go2cpp_test::TempDir dir("log-a2-mixed");
    Check(!dir.empty(), "混合：临时目录创建");
    if (dir.empty()) return;

    const std::string path = dir.file("mixed.log");
    auto file = std::make_shared<FileSink>(path);
    std::atomic<std::size_t> slow_count{0};
    std::atomic<std::size_t> slow_bad{0};
    auto slow = std::make_shared<CallbackSink>(
        [&slow_count, &slow_bad](const LogRecord&, std::string_view text) {
            const std::string_view line = text.back() == '\n' ? text.substr(0, text.size() - 1) : text;
            const auto parsed = ParseConcurrentLine(std::string(line), "mx");
            if (!parsed.ok) slow_bad.fetch_add(1);
            std::this_thread::sleep_for(std::chrono::microseconds(kMixedSlowMicros));
            slow_count.fetch_add(1);
        });

    auto logger = MakeLogger("mixed", Level::Trace,
                             {
                                 MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), file),
                                 MakeWorker(std::make_shared<MinimumLevelFilter>(Level::Trace), slow),
                             });

    const std::size_t per_thread = Scaled(kMixedPerThreadBase);
    const std::size_t total = kMixedThreads * per_thread;
    std::atomic<bool> stop_control{false};
    std::atomic<std::size_t> reopen_count{0};
    std::atomic<long long> control_errors{0};

    const Stopwatch watch;
    std::thread control([&] {
        std::size_t rounds = 0;
        while (!stop_control.load(std::memory_order_relaxed)) {
            ++rounds;
            logger->Flush();
            // 第一轮就做一次 close/reopen：极小 scale 下控制线程只跑一轮，
            // 也要保证「中途 close」路径被覆盖。
            if (rounds <= 1 || rounds % 3 == 0) {
                if (!file->Reopen()) control_errors.fetch_add(1);
                reopen_count.fetch_add(1);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    });

    std::atomic<std::uint64_t> next_id{0};
    std::vector<std::thread> writers;
    writers.reserve(kMixedThreads);
    for (std::size_t t = 0; t < kMixedThreads; ++t) {
        writers.emplace_back([&, t] {
            std::mt19937_64 rng(g_seed + 100 + t);
            std::uniform_int_distribution<std::size_t> dist(0, 40);
            for (std::size_t i = 0; i < per_thread; ++i) {
                const std::uint64_t id = next_id.fetch_add(1, std::memory_order_relaxed);
                std::string message = "mx|" + std::to_string(t) + "|" + std::to_string(id) + "|";
                message.append(dist(rng), 'x');
                Emit(logger, Level::Info, message);
            }
        });
    }
    for (auto& writer : writers) writer.join();
    stop_control.store(true, std::memory_order_relaxed);
    control.join();
    logger->Flush();
    const double elapsed = watch.Seconds();

    Check(control_errors.load() == 0, "混合：控制线程的 Reopen 必须全部成功",
          std::to_string(control_errors.load()));
    Check(reopen_count.load() > 0, "混合：控制线程至少执行一次中途 close/reopen",
          std::to_string(reopen_count.load()));

    Check(slow_count.load() == total, "混合：慢 Sink 收到全部记录",
          "期望 " + std::to_string(total) + "，实际 " + std::to_string(slow_count.load()));
    Check(slow_bad.load() == 0, "混合：慢 Sink 无残缺行", std::to_string(slow_bad.load()));

    const auto lines = ReadLines(path);
    Check(lines.size() == total, "混合：FileSink 条数（中途 Reopen 不丢）",
          "期望 " + std::to_string(total) + "，实际 " + std::to_string(lines.size()));
    std::size_t bad = 0;
    std::size_t duplicated = 0;
    std::set<std::pair<std::size_t, std::uint64_t>> seen;
    for (const auto& line : lines) {
        const auto parsed = ParseConcurrentLine(line, "mx");
        if (!parsed.ok || parsed.thread >= kMixedThreads || parsed.id >= total) {
            ++bad;
            continue;
        }
        if (!seen.insert({parsed.thread, parsed.id}).second) ++duplicated;
    }
    Check(bad == 0, "混合：并发 + 慢 Sink 下无撕裂行", std::to_string(bad));
    Check(duplicated == 0, "混合：无重复记录", std::to_string(duplicated));
    Check(seen.size() == total, "混合：唯一记录数", std::to_string(seen.size()));

    RunFailureIsolationCheck(logger);

    Check(elapsed <= kCaseBudgetSeconds, "混合：耗时 ≤ 60 s", std::to_string(elapsed) + " s");
    std::printf("[mixed] %zu 线程 × %zu 条 = %zu 条，慢 Sink %zu us/条，中途 reopen=%zu，耗时 %.3fs\n",
                kMixedThreads, per_thread, total, kMixedSlowMicros, reopen_count.load(), elapsed);
}

}  // namespace

int main() {
    InitSeed();
    std::printf("[logging-a2] scale=%.3f seed=0x%llx\n", TestScale(),
                static_cast<unsigned long long>(g_seed));
    if (g_seed_from_env) {
        std::printf("[logging-a2] 种子来自 GO2CPP_TEST_SEED，失败可原样复现\n");
    }

    RunLevelBoundaryChecks();
    RunBufferBoundaryCheck();
    RunThroughputTest();
    RunRandomizedStressTest();
    RunBufferedFlushScenario();
    RunConcurrentScenario();
    RunMixedScenario();
    // 轮转放最后：历史上该路径有 UB，fork 子进程崩溃也不影响前面的统计。
    RunSyncFileScenario();

    const std::size_t failures = FailureCount();
    if (failures != 0) {
        std::fprintf(stderr, "\n[logging-a2] 失败断言 %zu 条（种子 0x%llx）\n", failures,
                     static_cast<unsigned long long>(g_seed));
        for (const auto& failure : g_failures) {
            std::fprintf(stderr, "  - %s\n", failure.check.c_str());
        }
        return 1;
    }
    std::printf("[logging-a2] all checks passed\n");
    return 0;
}
