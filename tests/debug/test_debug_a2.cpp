/**
 * @file test_debug_a2.cpp
 * @brief debug 模块 A2 测试增强：大数据压测 / 固定种子随机 / 三场景 / 混合压力。
 *
 * ## 本文件补什么
 * tests/debug 下已有用例偏「功能正确性」，缺少：
 * 1. **大数据量压测**：≥10 万次事件记录、≥10 万次诊断快照 dump、
 *    ≥10 万次 timer debug 调用，并打印次数与耗时（这些数字是验收证据，
 *    不是装饰）；
 * 2. **固定种子随机测试**：≥10 万次随机事件类型/长度/交错决策，失败时
 *    打印种子与决策序号（换机器也能复现）；
 * 3. **三场景**：① DebugServer 启停 + 真实客户端连接；② 诊断 dump 快照
 *    一致性（text/JSON 同源、一致性探针、并发 dump）；③ timer/scheduler
 *    调试视图（DumpTimer / DebugScheduler / BuildViewJson）；
 * 4. **混合压力**：并发事件上报 + 慢消费者 + 中途 Stop + 部分失败。
 *
 * ## 规模控制
 * 所有规模走 `GO2CPP_TEST_SCALE`（整数百分比，默认 100 = 全量，最小 1）。
 * 默认规模下单模块目标 < 15s，硬约束 < 60s（入口有耗时断言）。
 *
 * ## 为什么能抓住「快照字段被改坏」
 * `a2_run_scenario_consistency()` 把**同一份** `DumpScheduler` 的 text 与
 * JSON 交叉比对：`processor_count` / `runqueue.local_total` /
 * `metrics.task_runs` 任一序列化分支被改（例如 text 里 +1），两者立刻不等，
 * 断言变红。`a2_run_scenario_timer_view()` 则把 `DumpTimer` 的
 * `active` / `armed_total` 与 `TimerService::DebugSnapshot()` 的原值逐一
 * 对齐，改实现里的任一字段都会红。
 *
 * ## 为什么能抓住「事件计数被改坏」
 * `a2_run_big_data()` 在**非采样**事件码上记录 10 万条，再读
 * `EventRing::TotalCountAll()` 的增量；把 `Record()` 里的累计计数删掉或
 * 改成都加 2，都会让「增量 == 写入次数」这条断言失败（OFF 构建则断言
 * 计数恒 0 的禁用契约，同样不是空转）。
 *
 * ## 编译开关
 * 本文件在 `GO2CPP_DEBUG_DUMP=OFF` 的默认构建中也会编译并运行：事件环
 * 相关段按 OFF 契约断言（`enabled=false`、计数 0、`Start()` 返回
 * `debug-dump-disabled`），并显式打印 SKIP 原因，不会静默跳过。
 */

#include "../common/temp_dir.hpp"
#include "go2cpp/concurrency/core/timer.hpp"
#include "go2cpp/debug.hpp"
#include "go2cpp/json.hpp"
#include "test_support.hpp"

#if defined(__linux__)
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

using go2cpp::core::kTimerSourceCount;
using go2cpp::core::Timer;
using go2cpp::core::TimerService;
using go2cpp::core::TimerSource;
using go2cpp::core::TimerSourceScope;
using go2cpp::debug::BeginConsistency;
using go2cpp::debug::BuildViewJson;
using go2cpp::debug::ConsistencyStamp;
using go2cpp::debug::DebugServer;
using go2cpp::debug::DebugScheduler;
using go2cpp::debug::DumpEvents;
using go2cpp::debug::DumpPayload;
using go2cpp::debug::DumpRuntimeInfo;
using go2cpp::debug::DumpScheduler;
using go2cpp::debug::DumpTimer;
using go2cpp::debug::EndConsistency;
using go2cpp::debug::EventRing;
using go2cpp::debug::IsKnownViewName;
using go2cpp::debug::SchedEventCode;

/// 固定随机种子：失败报告里必须打印它，保证「换个机器也能复现」。
constexpr std::uint64_t kRandomSeed = 0xDB6A2026A2ULL;

/// 非采样事件码（见 debug_event_ring.cpp 的 IsSchedHotEventCode）：只有这些
/// 码的 Record() 一定会累加 TotalCountAll()，计数断言才可精确。
constexpr SchedEventCode kNonSampledCodes[] = {
    SchedEventCode::kTimerArm,      SchedEventCode::kTimerFire,
    SchedEventCode::kTimerCancel,   SchedEventCode::kTimerReschedule,
    SchedEventCode::kTimerCallback, SchedEventCode::kPCWait,
    SchedEventCode::kPCNotify,      SchedEventCode::kIoWait,
    SchedEventCode::kGCreated,     SchedEventCode::kChannelSendOk,
};
constexpr std::size_t kNonSampledCodeCount =
    sizeof(kNonSampledCodes) / sizeof(kNonSampledCodes[0]);

// ---------------------------------------------------------------------------
// 通用工具
// ---------------------------------------------------------------------------

/// 带上下文的断言：失败时打印 seed / 序号 / 参数，便于从 CI 日志直接复现。
bool a2_check(bool condition, const char* expression, const char* file,
              int line, const std::string& detail = std::string()) {
    if (condition) return true;
    go2cpp_tests::g_failures.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(go2cpp_tests::g_output_mutex);
    std::cerr << file << ':' << line << ": check failed: " << expression;
    if (!detail.empty()) std::cerr << " | " << detail;
    std::cerr << '\n';
    return false;
}

#define A2_CHECK(condition) \
    a2_check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define A2_CHECK_CTX(condition, detail) \
    a2_check(static_cast<bool>(condition), #condition, __FILE__, __LINE__, (detail))

/// 统一日志（带 [a2] 前缀；走全局输出锁，避免多线程交错）。
void a2_log(const std::string& line) {
    std::lock_guard<std::mutex> lock(go2cpp_tests::g_output_mutex);
    std::cout << "[a2] " << line << '\n';
}

std::string a2_hex(std::uint64_t value) {
    char buffer[24]{};
    std::snprintf(buffer, sizeof(buffer), "0x%llX",
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

/// 读取 `GO2CPP_TEST_SCALE`（百分比，默认 100，范围 1..1000）。
int a2_scale_percent() {
    const char* raw = std::getenv("GO2CPP_TEST_SCALE");
    if (raw == nullptr || *raw == '\0') return 100;
    char* end = nullptr;
    const long parsed = std::strtol(raw, &end, 10);
    if (end == raw || *end != '\0') return 100;
    if (parsed < 1) return 1;
    if (parsed > 1000) return 1000;
    return static_cast<int>(parsed);
}

/// 按 scale 缩放规模；非零基准至少 1，避免 0 次「假通过」。
std::size_t a2_scaled(std::size_t base) {
    if (base == 0) return 0;
    const std::size_t scaled =
        base * static_cast<std::size_t>(a2_scale_percent()) / 100U;
    return std::max<std::size_t>(scaled, 1U);
}

/// 取 text dump 里 `key=value` 的无符号整数；找不到或非数字返回 false。
bool a2_field_u64(const std::string& text, const std::string& key,
                  std::uint64_t* out) {
    const std::string marker = key + "=";
    std::size_t position = 0;
    while ((position = text.find(marker, position)) != std::string::npos) {
        if (position == 0 || text[position - 1] == '\n') {
            const std::size_t begin = position + marker.size();
            std::size_t end = begin;
            while (end < text.size() && text[end] >= '0' && text[end] <= '9') {
                ++end;
            }
            if (end == begin) return false;
            if (out != nullptr) {
                *out = std::stoull(text.substr(begin, end - begin));
            }
            return true;
        }
        position += marker.size();
    }
    return false;
}

/// 取 text dump 里 `key=<非空行>` 的原文（到行尾）。
bool a2_field_text(const std::string& text, const std::string& key,
                   std::string* out) {
    const std::string marker = key + "=";
    std::size_t position = 0;
    while ((position = text.find(marker, position)) != std::string::npos) {
        if (position == 0 || text[position - 1] == '\n') {
            const std::size_t begin = position + marker.size();
            std::size_t end = text.find('\n', begin);
            if (end == std::string::npos) end = text.size();
            if (out != nullptr) *out = text.substr(begin, end - begin);
            return true;
        }
        position += marker.size();
    }
    return false;
}

bool a2_json_schema(const std::string& json, const std::string& schema) {
    try {
        const auto view = go2cpp::ParseJsonView(json);
        if (!view.ok()) return false;
        const auto root = view.document().Root();
        return root.Find("schema").AsText() == schema;
    } catch (...) {
        return false;
    }
}

/// 打印「次数 + 耗时 + 吞吐」，作为压测的数字证据。
void a2_print_throughput(const char* tag, std::size_t count,
                         std::chrono::steady_clock::time_point begin) {
    const double elapsed_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    const double per_sec =
        elapsed_ms > 0.0 ? (static_cast<double>(count) * 1000.0 / elapsed_ms)
                         : 0.0;
    char buffer[256]{};
    std::snprintf(buffer, sizeof(buffer),
                  "%-10s n=%zu elapsed_ms=%.2f ops_per_sec=%.0f", tag, count,
                  elapsed_ms, per_sec);
    a2_log(buffer);
}

/// 构造一个带超时上界的 Unix socket 客户端。
#if defined(__linux__)
int a2_connect_unix(const std::string& path) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.size() >= sizeof(address.sun_path)) {
        ::close(fd);
        return -1;
    }
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1U);
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&address),
                  sizeof(address)) != 0) {
        ::close(fd);
        return -1;
    }
    timeval timeout{};
    timeout.tv_sec = 3;
    timeout.tv_usec = 0;
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                       sizeof(timeout));
    (void)::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout,
                       sizeof(timeout));
    return fd;
}

/// 发一条命令并读完整响应（服务端一条命令后关连接）。
std::string a2_send_command(const std::string& path,
                            const std::string& command) {
    const int fd = a2_connect_unix(path);
    if (fd < 0) return {};
    const std::string line = command + "\n";
    std::size_t sent = 0;
    while (sent < line.size()) {
        const ssize_t written =
            ::send(fd, line.data() + sent, line.size() - sent, MSG_NOSIGNAL);
        if (written <= 0) {
            ::close(fd);
            return {};
        }
        sent += static_cast<std::size_t>(written);
    }
    std::string raw;
    char buffer[4096];
    for (;;) {
        const ssize_t received = ::recv(fd, buffer, sizeof(buffer), 0);
        if (received <= 0) break;
        raw.append(buffer, static_cast<std::size_t>(received));
        if (raw.size() > (8U << 20)) break;  // 防御：单响应上限 8MiB
    }
    ::close(fd);
    return raw;
}

/// 解析一帧 `GO2CPP-DEBUG/1 <kind> <bytes>\n<payload>`。
bool a2_read_frame(int fd, std::string* kind, std::string* payload) {
    std::string header;
    char ch = 0;
    for (;;) {
        const ssize_t received = ::recv(fd, &ch, 1, 0);
        if (received <= 0) return false;
        if (ch == '\n') break;
        header.push_back(ch);
        if (header.size() > 512U) return false;
    }
    const std::string prefix = "GO2CPP-DEBUG/1 ";
    if (header.compare(0, prefix.size(), prefix) != 0) return false;
    const std::string rest = header.substr(prefix.size());
    const std::size_t space = rest.find(' ');
    if (space == std::string::npos) return false;
    *kind = rest.substr(0, space);
    const std::string tail = rest.substr(space + 1);
    if (*kind == "ERR") {
        *payload = tail;
        return true;
    }
    std::size_t bytes = 0;
    try {
        bytes = static_cast<std::size_t>(std::stoull(tail));
    } catch (...) {
        return false;
    }
    if (bytes > (8U << 20)) return false;
    payload->assign(bytes, '\0');
    std::size_t offset = 0;
    while (offset < bytes) {
        const ssize_t received =
            ::recv(fd, &(*payload)[offset], bytes - offset, 0);
        if (received <= 0) return false;
        offset += static_cast<std::size_t>(received);
    }
    return true;
}
#endif  // __linux__

// ---------------------------------------------------------------------------
// 1) 大数据压测：≥10 万次事件 / 诊断快照 / timer debug
// ---------------------------------------------------------------------------
void a2_run_big_data() {
    const auto begin = Clock::now();
    const bool ring_enabled = EventRing::Enabled();

    // ---- 1a. 事件记录：只用非采样事件码，增量必须精确 ----
    {
        const std::size_t iterations = a2_scaled(100000);
        const std::uint64_t before = EventRing::TotalCountAll();
        const auto tick = Clock::now();
        for (std::size_t index = 0; index < iterations; ++index) {
            EventRing::Record(kNonSampledCodes[index % kNonSampledCodeCount],
                              static_cast<std::uint64_t>(index) + 1U,
                              static_cast<std::uint64_t>(index) * 2U);
        }
        const std::uint64_t after = EventRing::TotalCountAll();
        a2_print_throughput("events", iterations, tick);
        if (ring_enabled) {
            A2_CHECK_CTX(after - before == iterations,
                         "events=" + std::to_string(iterations) +
                             " delta=" + std::to_string(after - before) +
                             "（事件计数被改坏？）");
            A2_CHECK(!EventRing::Snapshot(0).empty());
        } else {
            A2_CHECK_CTX(after == before,
                         "OFF 构建事件计数必须恒 0，实际 delta=" +
                             std::to_string(after - before));
        }
    }

    // ---- 1b. 诊断快照：DumpScheduler / DumpEvents / DumpRuntimeInfo ----
    go2cpp::SchedulerConfig config;
    config.processor_count = 2;
    config.max_workers = 2;
    config.min_workers = 2;
    go2cpp::Scheduler scheduler(config);
    scheduler.start();
    auto task = scheduler.spawn([] {});
    A2_CHECK(task != nullptr);
    if (task != nullptr) A2_CHECK(task->wait());
    {
        const std::size_t iterations = a2_scaled(100000);
        std::size_t schemas_ok = 0;
        std::size_t json_ok = 0;
        const auto tick = Clock::now();
        for (std::size_t index = 0; index < iterations; ++index) {
            switch (index % 4U) {
                case 0:
                case 1: {
                    const DumpPayload payload = DumpScheduler(scheduler, {});
                    if (payload.available &&
                        payload.text.find("schema=go2cpp.dump.scheduler/1") !=
                            std::string::npos) {
                        ++schemas_ok;
                    }
                    // JSON 解析只在 index 为 64 的倍数时做（成本可控），
                    // 放在这个分支里才能保证该条件真的可达。
                    if (index % 64U == 0U) {
                        if (a2_json_schema(payload.json,
                                           "go2cpp.dump.scheduler/1")) {
                            ++json_ok;
                        }
                    }
                    break;
                }
                case 2: {
                    const DumpPayload payload = DumpEvents(8);
                    if (payload.available &&
                        payload.text.find("schema=go2cpp.dump.events/1") !=
                            std::string::npos) {
                        ++schemas_ok;
                    }
                    break;
                }
                default: {
                    const DumpPayload payload = DumpRuntimeInfo();
                    if (payload.available &&
                        payload.text.find("schema=go2cpp.dump.runtime/1") !=
                            std::string::npos) {
                        ++schemas_ok;
                    }
                    break;
                }
            }
        }
        a2_print_throughput("snapshots", iterations, tick);
        A2_CHECK_CTX(schemas_ok == iterations,
                     "schemas_ok=" + std::to_string(schemas_ok) +
                         " iterations=" + std::to_string(iterations));
        A2_CHECK(json_ok > 0);
    }

    // ---- 1c. timer debug：DebugSnapshot + DumpTimer ----
    {
        TimerService service;
        constexpr std::size_t kActiveTimers = 64;
        std::vector<Timer> handles;
        handles.reserve(kActiveTimers);
        const auto base = Clock::now() + std::chrono::hours(1);
        for (std::size_t index = 0; index < kActiveTimers; ++index) {
            TimerSourceScope scope(index % 2U == 0U ? TimerSource::kUser
                                                   : TimerSource::kChannel);
            handles.push_back(
                service.Schedule(base + std::chrono::seconds(index + 1), [] {}));
        }
        const auto snapshot_before = service.DebugSnapshot();
        A2_CHECK_CTX(snapshot_before.active == kActiveTimers,
                     "active=" + std::to_string(snapshot_before.active));

        const std::size_t snapshot_iterations = a2_scaled(100000);
        const auto tick_snapshot = Clock::now();
        std::uint64_t last_seq = 0;
        std::size_t active_ok = 0;
        for (std::size_t index = 0; index < snapshot_iterations; ++index) {
            const auto snapshot = service.DebugSnapshot();
            if (snapshot.active == kActiveTimers) ++active_ok;
            if (snapshot.seq <= last_seq) {
                A2_CHECK_CTX(false, "dump_seq 非单调：prev=" +
                                        std::to_string(last_seq) + " now=" +
                                        std::to_string(snapshot.seq));
                break;
            }
            last_seq = snapshot.seq;
        }
        a2_print_throughput("timer_snap", snapshot_iterations, tick_snapshot);
        A2_CHECK_CTX(active_ok == snapshot_iterations,
                     "active_ok=" + std::to_string(active_ok));

        const std::size_t dump_iterations = a2_scaled(25000);
        const auto tick_dump = Clock::now();
        std::size_t dump_ok = 0;
        for (std::size_t index = 0; index < dump_iterations; ++index) {
            const DumpPayload payload = DumpTimer(service);
            std::uint64_t active = 0;
            std::uint64_t armed = 0;
            if (payload.available &&
                a2_field_u64(payload.text, "active", &active) &&
                a2_field_u64(payload.text, "armed_total", &armed) &&
                active == kActiveTimers && armed == kActiveTimers &&
                payload.text.find("schema=go2cpp.dump.timer/1") !=
                    std::string::npos) {
                ++dump_ok;
            }
            if (index % 5000U == 0U) {
                A2_CHECK(a2_json_schema(payload.json, "go2cpp.dump.timer/1"));
            }
        }
        a2_print_throughput("timer_dumps", dump_iterations, tick_dump);
        A2_CHECK_CTX(dump_ok == dump_iterations,
                     "dump_ok=" + std::to_string(dump_ok) +
                         " iterations=" + std::to_string(dump_iterations));
        A2_CHECK(!EventRing::Snapshot(0).empty() || !ring_enabled);
    }

    scheduler.shutdown();
    a2_print_throughput("bigdata_total", 1, begin);
}

// ---------------------------------------------------------------------------
// 2) 固定种子随机：≥10 万次随机事件/长度/交错
// ---------------------------------------------------------------------------
void a2_run_random() {
    const std::size_t iterations = a2_scaled(100000);
    std::mt19937_64 rng(kRandomSeed);
    const auto begin = Clock::now();
    const bool ring_enabled = EventRing::Enabled();

    go2cpp::SchedulerConfig config;
    config.processor_count = 1;
    config.max_workers = 1;
    config.min_workers = 1;
    go2cpp::Scheduler scheduler(config);
    scheduler.start();
    auto task = scheduler.spawn([] {});
    if (task != nullptr) (void)task->wait();

    TimerService service;
    constexpr std::size_t kActiveTimers = 16;
    std::vector<Timer> handles;
    handles.reserve(kActiveTimers);
    const auto base = Clock::now() + std::chrono::hours(1);
    for (std::size_t index = 0; index < kActiveTimers; ++index) {
        TimerSourceScope scope(index % 2U == 0U ? TimerSource::kUser
                                               : TimerSource::kSleep);
        handles.push_back(
            service.Schedule(base + std::chrono::seconds(index + 1), [] {}));
    }

    std::size_t records = 0;
    std::size_t reads = 0;
    std::size_t ring_empty = 0;
    std::size_t dump_events = 0;
    std::size_t timer_calls = 0;
    std::size_t interleaved = 0;
    std::size_t escape_calls = 0;
    std::size_t json_checks = 0;
    std::uint64_t last_total = EventRing::TotalCountAll();
    const std::size_t limit_choices[] = {0, 1, 3, 17, 64, 300};

    for (std::size_t index = 0; index < iterations; ++index) {
        const std::uint64_t decision = rng();
        const auto detail = [&]() {
            return "seed=" + a2_hex(kRandomSeed) +
                   " index=" + std::to_string(index) +
                   " decision=" + a2_hex(decision);
        };

        const std::uint64_t op = decision % 100U;
        if (op < 50U) {
            // 随机事件码 + 随机 gid/arg2（交错写）。
            const std::size_t code_index =
                static_cast<std::size_t>((decision >> 8) %
                                         kNonSampledCodeCount);
            EventRing::Record(kNonSampledCodes[code_index],
                              (decision >> 16) % 4096U + 1U, decision >> 32);
            ++records;
        } else if (op < 70U) {
            // 随机长度（0/1/3/17/64/300，含超过单线程环容量的请求）。
            const std::size_t limit =
                limit_choices[(decision >> 8) % (sizeof(limit_choices) /
                                                 sizeof(limit_choices[0]))];
            const DumpPayload payload = DumpEvents(limit);
            if (!payload.available ||
                payload.text.find("schema=go2cpp.dump.events/1") ==
                    std::string::npos) {
                A2_CHECK_CTX(false, detail() + " DumpEvents 错误");
            }
            std::uint64_t event_count = 0;
            if (a2_field_u64(payload.text, "event_count", &event_count) &&
                limit != 0U && event_count > limit) {
                A2_CHECK_CTX(false, detail() + " event_count=" +
                                        std::to_string(event_count) +
                                        " > limit=" + std::to_string(limit));
            }
            ++dump_events;
        } else if (op < 85U) {
            // 随机游标 + 随机批量读取，验证严格「之后」与顺序。
            // OFF 构建事件环为空：仍计入「决策数」，避免空跑被当成通过。
            const auto all = EventRing::Snapshot(0);
            if (all.empty()) {
                ++ring_empty;
            } else {
                const auto& pivot = all[(decision >> 8) % all.size()];
                const std::uint64_t batch = 1U + ((decision >> 16) % 40U);
                const auto tail = EventRing::ReadSince(
                    go2cpp::debug::CursorOf(pivot),
                    static_cast<std::size_t>(batch));
                if (tail.size() > batch) {
                    A2_CHECK_CTX(false,
                                 detail() + " ReadSince 超过批量上限");
                }
                for (std::size_t i = 0; i < tail.size(); ++i) {
                    if (!go2cpp::debug::EventCursorLess(
                            go2cpp::debug::CursorOf(pivot),
                            go2cpp::debug::CursorOf(tail[i]))) {
                        A2_CHECK_CTX(
                            false,
                            detail() + " ReadSince 返回了游标之前的事件");
                        break;
                    }
                    if (i > 0 && go2cpp::debug::EventCursorLess(
                                     go2cpp::debug::CursorOf(tail[i]),
                                     go2cpp::debug::CursorOf(tail[i - 1]))) {
                        A2_CHECK_CTX(false,
                                     detail() + " ReadSince 结果乱序");
                        break;
                    }
                }
                ++reads;
            }
        } else if (op < 95U) {
            const auto snapshot = service.DebugSnapshot();
            if (snapshot.active != kActiveTimers) {
                A2_CHECK_CTX(false, detail() + " timer.active=" +
                                        std::to_string(snapshot.active));
            }
            ++timer_calls;
        } else {
            const DumpPayload payload = DumpTimer(service);
            std::uint64_t active = 0;
            if (!payload.available ||
                !a2_field_u64(payload.text, "active", &active) ||
                active != kActiveTimers) {
                A2_CHECK_CTX(false, detail() + " DumpTimer.active 不符");
            }
            ++timer_calls;
        }

        // 随机「交错」：每 32 次决策做一次转义 fuzz（长度也随机）。
        if (index % 32U == 0U) {
            const std::size_t length =
                static_cast<std::size_t>((decision >> 24) % 48U);
            std::string raw;
            raw.reserve(length);
            for (std::size_t i = 0; i < length; ++i) {
                static const char kChars[] = {'\n', '\r', '\\', '=', ' ',
                                              'a',  '0',  '\t', '"', '{'};
                raw.push_back(kChars[(decision >> (i % 40)) % 10U]);
            }
            const std::string escaped = go2cpp::debug::DumpEscape(raw);
            if (escaped.find('\n') != std::string::npos ||
                escaped.find('\r') != std::string::npos) {
                A2_CHECK_CTX(false, detail() +
                                        " DumpEscape 输出仍含裸换行/回车");
            }
            const std::string json = go2cpp::debug::JsonEscape(raw);
            bool quote_escaped = true;
            for (std::size_t i = 0; i < json.size(); ++i) {
                if (json[i] == '"' && (i == 0 || json[i - 1] != '\\')) {
                    quote_escaped = false;
                    break;
                }
            }
            if (json.find('\n') != std::string::npos ||
                json.find('\r') != std::string::npos || !quote_escaped) {
                A2_CHECK_CTX(false, detail() +
                                        " JsonEscape 输出仍含裸换行/引号");
            }
            ++escape_calls;
        }

        const std::uint64_t total = EventRing::TotalCountAll();
        if (ring_enabled && total < last_total) {
            A2_CHECK_CTX(false, detail() + " 事件累计数回退 prev=" +
                                    std::to_string(last_total) + " now=" +
                                    std::to_string(total));
        }
        last_total = total;

        // 随机 JSON 校验（每 97 次一次，控制解析成本）。
        if (index % 97U == 0U) {
            if (!a2_json_schema(DumpScheduler(scheduler, {}).json,
                                "go2cpp.dump.scheduler/1")) {
                A2_CHECK_CTX(false, detail() + " scheduler JSON 无效");
            }
            ++json_checks;
        }
        interleaved += 1;
    }

    a2_print_throughput("random", iterations, begin);
    a2_log("random seed=" + a2_hex(kRandomSeed) +
           " records=" + std::to_string(records) +
           " reads=" + std::to_string(reads) +
           " ring_empty=" + std::to_string(ring_empty) +
           " dump_events=" + std::to_string(dump_events) +
           " timer_calls=" + std::to_string(timer_calls) +
           " escape_calls=" + std::to_string(escape_calls) +
           " json_checks=" + std::to_string(json_checks));
    A2_CHECK_CTX(interleaved == iterations, "interleaved 决策数不足");
    A2_CHECK(records + reads + ring_empty + dump_events + timer_calls >=
             iterations);

    scheduler.shutdown();
}

// ---------------------------------------------------------------------------
// 3a) 场景一：DebugServer 启停 + 客户端连接
// ---------------------------------------------------------------------------
void a2_run_scenario_server() {
    DebugServer& server = DebugServer::Instance();
    go2cpp::SchedulerConfig config;
    config.processor_count = 1;
    config.max_workers = 1;
    config.min_workers = 1;
    go2cpp::Scheduler scheduler(config);
    scheduler.start();
    auto task = scheduler.spawn([] {});
    if (task != nullptr) (void)task->wait();

    TimerService service;
    std::vector<Timer> handles;
    handles.push_back(
        service.Schedule(Clock::now() + std::chrono::hours(1), [] {}));

    A2_CHECK(go2cpp::debug::RegisterScheduler("a2_scheduler", scheduler));
    A2_CHECK(go2cpp::debug::RegisterTimer("a2_timer", service));
    A2_CHECK(go2cpp::debug::RegisterEventRing("a2_events"));
    const auto components = server.Components();
    A2_CHECK(std::find(components.begin(), components.end(),
                       "a2_scheduler") != components.end());

    // ---- 进程内协议（与事件环开关无关，任何构建都必须可用） ----
    {
        const std::string ping = server.HandleCommand("PING");
        A2_CHECK_CTX(ping.find("OK") != std::string::npos &&
                         ping.find("pong") != std::string::npos,
                     "PING 响应=" + ping);
        const std::string list = server.HandleCommand("LIST");
        A2_CHECK(list.find("a2_scheduler\tavailable") != std::string::npos);
        const std::string dump = server.HandleCommand("DUMP a2_timer");
        A2_CHECK(dump.find("schema=go2cpp.dump.timer/1") != std::string::npos);
        const std::string json = server.HandleCommand("JSON a2_scheduler");
        A2_CHECK(json.find("\"schema\":\"go2cpp.dump.scheduler/1\"") !=
                 std::string::npos);
        const std::string all = server.HandleCommand("DUMP ALL");
        A2_CHECK(all.find("schema=go2cpp.dump.all/1") != std::string::npos);
        const std::string missing = server.HandleCommand("DUMP a2_nope");
        A2_CHECK_CTX(missing.find("unknown-component") != std::string::npos,
                     "响应=" + missing);
        const std::string bad = server.HandleCommand("BOGUS");
        A2_CHECK_CTX(bad.find("bad-command") != std::string::npos,
                     "响应=" + bad);
        const std::string empty = server.HandleCommand("");
        A2_CHECK(empty.find("bad-command") != std::string::npos);

        const DumpPayload one = server.Dump("a2_scheduler");
        A2_CHECK(one.available);
        const DumpPayload many = server.Dump("");
        A2_CHECK(many.available &&
                 many.text.find("schema=go2cpp.dump.all/1") != std::string::npos);
        std::uint64_t component_count = 0;
        A2_CHECK(a2_field_u64(many.text, "component_count", &component_count));
        A2_CHECK(component_count >= 3U);
        const DumpPayload unknown = server.Dump("a2_nope");
        A2_CHECK(!unknown.available &&
                 unknown.reason == "unknown-component");
    }

    // ---- 真实 socket：启停 + 客户端连接（ON 构建） ----
#if defined(__linux__)
    go2cpp_test::TempDir socket_dir("debug_a2");
    const std::string path = socket_dir.file("server.sock");
    if (EventRing::Enabled()) {
        A2_CHECK(server.Start(path));
        A2_CHECK(server.running());
        A2_CHECK(server.path() == path);
        // 重复 Start 幂等（已运行时返回 true，不重复绑定）。
        A2_CHECK(server.Start(path));
        A2_CHECK(server.running());

        const std::string ping = a2_send_command(path, "PING");
        A2_CHECK_CTX(ping.find("OK") != std::string::npos &&
                         ping.find("pong") != std::string::npos,
                     "socket PING 响应=" + ping);
        const std::string all = a2_send_command(path, "DUMP ALL");
        A2_CHECK(all.find("schema=go2cpp.dump.all/1") != std::string::npos);
        const std::string timer = a2_send_command(path, "JSON a2_timer");
        A2_CHECK(timer.find("\"schema\":\"go2cpp.dump.timer/1\"") !=
                 std::string::npos);
        const std::string events = a2_send_command(path, "EVENTS 4");
        A2_CHECK(events.find("schema=go2cpp.dump.events/1") !=
                 std::string::npos);
        const std::string status = a2_send_command(path, "STATUS");
        A2_CHECK(status.find("protocol=GO2CPP-DEBUG/1") != std::string::npos);

        server.Stop();
        A2_CHECK(!server.running());
        A2_CHECK_CTX(::access(path.c_str(), F_OK) != 0,
                     "Stop 后 socket 文件仍存在：" + path);
        A2_CHECK_CTX(a2_send_command(path, "PING").empty(),
                     "Stop 后仍能连上并拿到响应");

        // 重启：同一路径可再次监听，说明启停没有残留状态。
        A2_CHECK(server.Start(path));
        A2_CHECK(server.running());
        const std::string again = a2_send_command(path, "PING");
        A2_CHECK(again.find("pong") != std::string::npos);
        server.Stop();
        A2_CHECK(!server.running());
        A2_CHECK(::access(path.c_str(), F_OK) != 0);
    } else {
        A2_CHECK(!server.Start(path));
        A2_CHECK(!server.running());
        A2_CHECK(server.last_error() == "debug-dump-disabled");
        a2_log("SKIP socket 场景：GO2CPP_DEBUG_DUMP=OFF（Start() 按契约返回 "
               "debug-dump-disabled；进程内 dump 已在上方验证）");
    }
#else
    A2_CHECK(!server.Start());
    a2_log("SKIP socket 场景：非 Linux 平台不提供 AF_UNIX DebugServer");
#endif

    A2_CHECK(server.Unregister("a2_scheduler"));
    A2_CHECK(server.Unregister("a2_timer"));
    A2_CHECK(server.Unregister("a2_events"));
    A2_CHECK(!server.Unregister("a2_events"));
    scheduler.shutdown();
}

// ---------------------------------------------------------------------------
// 3b) 场景二：诊断 dump 快照一致性
// ---------------------------------------------------------------------------
void a2_run_scenario_consistency() {
    go2cpp::SchedulerConfig config;
    config.processor_count = 2;
    config.max_workers = 2;
    config.min_workers = 2;
    config.collect_metrics = true;
    go2cpp::Scheduler scheduler(config);
    scheduler.start();
    std::vector<std::shared_ptr<go2cpp::Task>> tasks;
    for (int index = 0; index < 24; ++index) {
        tasks.push_back(scheduler.spawn([] {
            for (int spin = 0; spin < 8; ++spin) {
                std::this_thread::yield();
            }
        }));
    }
    for (auto& task : tasks) {
        if (task != nullptr) A2_CHECK(task->wait());
    }

    const bool ring_enabled = EventRing::Enabled();

    // ---- 同一份 dump 的 text 与 JSON 必须同源 ----
    {
        const DumpPayload payload = DumpScheduler(scheduler, {});
        A2_CHECK(payload.available);
        A2_CHECK(payload.text.find("consistent=per_call") != std::string::npos);

        std::uint64_t text_processor_count = 0;
        std::uint64_t text_local_total = 0;
        std::uint64_t text_task_runs = 0;
        std::uint64_t seq_start = 0;
        std::uint64_t seq_end = 0;
        std::string supported;
        A2_CHECK(a2_field_u64(payload.text, "processor_count",
                              &text_processor_count));
        A2_CHECK(a2_field_u64(payload.text, "runqueue.local_total",
                              &text_local_total));
        A2_CHECK(a2_field_u64(payload.text, "metrics.task_runs",
                              &text_task_runs));
        A2_CHECK(a2_field_u64(payload.text, "seq_at_start", &seq_start));
        A2_CHECK(a2_field_u64(payload.text, "seq_at_end", &seq_end));
        A2_CHECK(a2_field_text(payload.text, "event_seq_supported", &supported));
        A2_CHECK_CTX(text_processor_count == 2U,
                     "processor_count=" + std::to_string(text_processor_count));
        A2_CHECK_CTX(text_local_total <= text_processor_count * 256U,
                     "local_total=" + std::to_string(text_local_total));
        A2_CHECK_CTX(seq_start <= seq_end,
                     "seq_start=" + std::to_string(seq_start) + " seq_end=" +
                         std::to_string(seq_end));
        A2_CHECK_CTX(supported == (ring_enabled ? "true" : "false"),
                     "event_seq_supported=" + supported);

        const auto view = go2cpp::ParseJsonView(payload.json);
        A2_CHECK(view.ok());
        if (view.ok()) {
            const auto root = view.document().Root();
            const std::int64_t json_processor_count =
                root.Find("processor_count").As<std::int64_t>();
            const std::int64_t json_local_total =
                root.Find("runqueue").Find("local_total").As<std::int64_t>();
            const std::int64_t json_task_runs =
                root.Find("metrics").Find("task_runs").As<std::int64_t>();
            A2_CHECK_CTX(json_processor_count ==
                             static_cast<std::int64_t>(text_processor_count),
                         "text/JSON processor_count 不一致");
            A2_CHECK_CTX(json_local_total ==
                             static_cast<std::int64_t>(text_local_total),
                         "text/JSON runqueue.local_total 不一致");
            A2_CHECK_CTX(json_task_runs ==
                             static_cast<std::int64_t>(text_task_runs),
                         "text/JSON metrics.task_runs 不一致");
            A2_CHECK(root.Find("processors").Size() == 2U);
        }

        const DumpPayload events = DumpEvents(0);
        std::string enabled;
        A2_CHECK(a2_field_text(events.text, "enabled", &enabled));
        A2_CHECK_CTX(enabled == (ring_enabled ? "true" : "false"),
                     "events.enabled=" + enabled);
        std::uint64_t capacity = 0;
        A2_CHECK(a2_field_u64(events.text, "capacity", &capacity));
        A2_CHECK_CTX(capacity == go2cpp::debug::EventRing::kCapacity,
                     "capacity=" + std::to_string(capacity));
        A2_CHECK(a2_json_schema(events.json, "go2cpp.dump.events/1"));
    }

    // ---- 一致性探针：窗口内写事件 → changed_during_dump 必须为 true ----
    {
        ConsistencyStamp stamp = BeginConsistency();
        if (ring_enabled) {
            EventRing::Record(SchedEventCode::kTimerArm, 7001, 42);
        }
        EndConsistency(stamp);
        A2_CHECK_CTX(stamp.supported == ring_enabled,
                     "stamp.supported=" + std::to_string(stamp.supported));
        if (ring_enabled) {
            A2_CHECK_CTX(stamp.Changed(), "写事件后 Changed() 仍为 false");
            A2_CHECK_CTX(stamp.seq_end > stamp.seq_start,
                         "seq_start=" + std::to_string(stamp.seq_start) +
                             " seq_end=" + std::to_string(stamp.seq_end));
        } else {
            A2_CHECK_CTX(stamp.seq_start == 0 && stamp.seq_end == 0,
                         "OFF 构建 seq 必须恒 0");
            A2_CHECK(!stamp.Changed());
        }
    }

    // ---- 并发 dump：4 线程各 500 次，快照字段必须始终成立 ----
    {
        const std::size_t threads = a2_scaled(4);
        const std::size_t per_thread = a2_scaled(500);
        std::atomic<std::size_t> failures{0};
        std::atomic<std::size_t> dumps{0};
        std::vector<std::thread> workers;
        workers.reserve(threads);
        for (std::size_t index = 0; index < threads; ++index) {
            workers.emplace_back([&] {
                for (std::size_t round = 0; round < per_thread; ++round) {
                    const DumpPayload payload = DumpScheduler(scheduler, {});
                    std::uint64_t processor_count = 0;
                    if (!payload.available ||
                        !a2_field_u64(payload.text, "processor_count",
                                      &processor_count) ||
                        processor_count != 2U) {
                        failures.fetch_add(1, std::memory_order_relaxed);
                    }
                    dumps.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }
        for (auto& worker : workers) worker.join();
        A2_CHECK_CTX(failures.load() == 0,
                     "并发 dump failures=" + std::to_string(failures.load()) +
                         " dumps=" + std::to_string(dumps.load()));
        A2_CHECK(dumps.load() == threads * per_thread);
    }

    // ---- 视图名契约 ----
    A2_CHECK(IsKnownViewName("gmp"));
    A2_CHECK(IsKnownViewName("timer"));
    A2_CHECK(!IsKnownViewName("a2-no-such-view"));
    const std::string unknown = BuildViewJson("a2-no-such-view", 0);
    A2_CHECK(unknown.find("go2cpp.dump.view.error/1") != std::string::npos);
    const std::string missing_gid = BuildViewJson("timeline", 0);
    A2_CHECK(missing_gid.find("missing-gid") != std::string::npos);

    scheduler.shutdown();
}

// ---------------------------------------------------------------------------
// 3c) 场景三：timer / scheduler 调试视图
// ---------------------------------------------------------------------------
void a2_run_scenario_timer_view() {
    const bool ring_enabled = EventRing::Enabled();
    TimerService service;
    constexpr std::size_t kActiveTimers = 128;
    std::vector<Timer> handles;
    handles.reserve(kActiveTimers);
    const auto base = Clock::now() + std::chrono::hours(1);
    for (std::size_t index = 0; index < kActiveTimers; ++index) {
        TimerSourceScope scope(index % 2U == 0U ? TimerSource::kUser
                                               : TimerSource::kChannel);
        handles.push_back(
            service.Schedule(base + std::chrono::seconds(index + 1), [] {}));
    }

    const auto snapshot = service.DebugSnapshot();
    A2_CHECK_CTX(snapshot.active == kActiveTimers,
                 "active=" + std::to_string(snapshot.active));
    std::size_t source_active = 0;
    for (const auto& stats : snapshot.sources) source_active += stats.active;
    A2_CHECK_CTX(source_active == snapshot.active,
                 "sources.active 求和=" + std::to_string(source_active) +
                     " active=" + std::to_string(snapshot.active));
    A2_CHECK(snapshot.running);
    A2_CHECK(snapshot.next_deadline.has_value());
    A2_CHECK(snapshot.thread_joinable);

    // ---- DumpTimer text/JSON 必须与 DebugSnapshot 原值一致 ----
    {
        const DumpPayload payload = DumpTimer(service);
        A2_CHECK(payload.available);
        A2_CHECK(payload.text.find("schema=go2cpp.dump.timer/1") !=
                 std::string::npos);
        std::uint64_t active = 0;
        std::uint64_t armed_total = 0;
        std::uint64_t source_count = 0;
        std::uint64_t source_user_active = 0;
        std::uint64_t source_channel_active = 0;
        std::uint64_t next_deadline_ns = 0;
        std::uint64_t next_deadline_in_ns = 0;
        std::string event_ring_supported;
        A2_CHECK(a2_field_u64(payload.text, "active", &active));
        A2_CHECK(a2_field_u64(payload.text, "armed_total", &armed_total));
        A2_CHECK(a2_field_u64(payload.text, "source.count", &source_count));
        A2_CHECK(a2_field_u64(payload.text, "source.kUser.active",
                              &source_user_active));
        A2_CHECK(a2_field_u64(payload.text, "source.kChannel.active",
                              &source_channel_active));
        A2_CHECK(a2_field_u64(payload.text, "next_deadline_ns",
                              &next_deadline_ns));
        A2_CHECK(a2_field_u64(payload.text, "next_deadline_in_ns",
                              &next_deadline_in_ns));
        A2_CHECK(a2_field_text(payload.text, "event_ring_supported",
                               &event_ring_supported));
        A2_CHECK_CTX(active == snapshot.active,
                     "text active=" + std::to_string(active) + " snapshot=" +
                         std::to_string(snapshot.active));
        A2_CHECK_CTX(armed_total == snapshot.armed_total,
                     "text armed_total=" + std::to_string(armed_total) +
                         " snapshot=" + std::to_string(snapshot.armed_total));
        A2_CHECK_CTX(source_count == kTimerSourceCount,
                     "source.count=" + std::to_string(source_count));
        A2_CHECK_CTX(source_user_active + source_channel_active ==
                         kActiveTimers,
                     "kUser+kChannel active=" +
                         std::to_string(source_user_active +
                                        source_channel_active));
        A2_CHECK_CTX(next_deadline_ns > 0, "next_deadline_ns=0");
        A2_CHECK_CTX(next_deadline_in_ns > 0, "next_deadline_in_ns=0");
        A2_CHECK_CTX(event_ring_supported == (ring_enabled ? "true" : "false"),
                     "event_ring_supported=" + event_ring_supported);

        const auto view = go2cpp::ParseJsonView(payload.json);
        A2_CHECK(view.ok());
        if (view.ok()) {
            const auto root = view.document().Root();
            A2_CHECK_CTX(root.Find("active").As<std::int64_t>() ==
                             static_cast<std::int64_t>(active),
                         "JSON active 与 text 不一致");
            A2_CHECK_CTX(root.Find("armed_total").As<std::int64_t>() ==
                             static_cast<std::int64_t>(armed_total),
                         "JSON armed_total 与 text 不一致");
            A2_CHECK_CTX(root.Find("sources").Find("kUser").Find("active")
                                 .As<std::int64_t>() ==
                             static_cast<std::int64_t>(source_user_active),
                         "JSON sources.kUser.active 与 text 不一致");
        }
    }

    // ---- dump_seq 严格单调 ----
    {
        std::uint64_t previous = 0;
        bool monotonic = true;
        for (int round = 0; round < 512; ++round) {
            const auto current = service.DebugSnapshot();
            if (current.seq <= previous) {
                monotonic = false;
                break;
            }
            previous = current.seq;
        }
        A2_CHECK_CTX(monotonic, "dump_seq 非严格单调");
    }

    // ---- 取消一半：active 必须立刻下降；stats.cancelled 增加 ----
    {
        const auto before = service.DebugSnapshot();
        for (std::size_t index = 0; index < handles.size(); index += 2U) {
            handles[index].Cancel();
        }
        const auto after = service.DebugSnapshot();
        A2_CHECK_CTX(after.active == kActiveTimers / 2U,
                     "取消后 active=" + std::to_string(after.active));
        A2_CHECK_CTX(after.cancelled > before.cancelled,
                     "cancelled=" + std::to_string(after.cancelled) +
                         " before=" + std::to_string(before.cancelled));
        const DumpPayload payload = DumpTimer(service);
        std::uint64_t text_active = 0;
        A2_CHECK(a2_field_u64(payload.text, "active", &text_active));
        A2_CHECK_CTX(text_active == after.active,
                     "取消后 text active=" + std::to_string(text_active));
    }

    // ---- BuildViewJson：timer / gmp / sched ----
    {
        const DumpPayload timer_payload = DumpTimer(service);
        const std::string timer_view =
            BuildViewJson("timer", 0, std::string(), timer_payload.json);
        A2_CHECK(a2_json_schema(timer_view, "go2cpp.dump.view.timer/1"));
        A2_CHECK(timer_view.find("\"ok\":true") != std::string::npos);

        go2cpp::SchedulerConfig config;
        config.processor_count = 2;
        config.max_workers = 2;
        config.min_workers = 2;
        go2cpp::Scheduler scheduler(config);
        scheduler.start();
        auto task = scheduler.spawn([] {});
        if (task != nullptr) (void)task->wait();
        const DumpPayload scheduler_payload = DumpScheduler(scheduler, {});

        const std::string gmp_view = BuildViewJson(
            "gmp", 0, scheduler_payload.json, timer_payload.json);
        A2_CHECK(a2_json_schema(gmp_view, "go2cpp.dump.view.gmp/1"));

        const std::string sched_view =
            BuildViewJson("sched", 0, scheduler_payload.json);
        A2_CHECK(a2_json_schema(sched_view, "go2cpp.dump.view.sched/1"));

        // DebugScheduler 的人类可读视图与 JSON 视图（同源快照）。
        DebugScheduler proxy(scheduler);
        const std::string text = proxy.DumpText({});
        A2_CHECK(text.find("processors=2 workers=2") != std::string::npos);
        A2_CHECK(text.find("per-call consistent") != std::string::npos);
        const std::string json = proxy.Dump(go2cpp::debug::DumpFormat::kJson, {});
        A2_CHECK(json.find("go2cpp.debug.scheduler/1") != std::string::npos ||
                 json.find("\"processors\"") != std::string::npos);
        scheduler.shutdown();
    }

    a2_log("timerview active=" + std::to_string(kActiveTimers) +
           " dumps=512+ cancels=" + std::to_string(kActiveTimers / 2U));
}

// ---------------------------------------------------------------------------
// 4) 混合：并发事件上报 + 慢消费者 + 中途 Stop + 部分失败
// ---------------------------------------------------------------------------
void a2_run_scenario_mixed() {
    DebugServer& server = DebugServer::Instance();
    go2cpp::SchedulerConfig config;
    config.processor_count = 1;
    config.max_workers = 1;
    config.min_workers = 1;
    go2cpp::Scheduler scheduler(config);
    scheduler.start();
    TimerService service;
    std::vector<Timer> handles;
    handles.push_back(
        service.Schedule(Clock::now() + std::chrono::hours(1), [] {}));

    A2_CHECK(go2cpp::debug::RegisterScheduler("mix_scheduler", scheduler));
    A2_CHECK(go2cpp::debug::RegisterTimer("mix_timer", service));
    A2_CHECK(go2cpp::debug::RegisterEventRing("mix_events"));

#if defined(__linux__)
    go2cpp_test::TempDir mix_socket_dir("debug_a2_mix");
    const std::string path = mix_socket_dir.file("mix.sock");
#else
    const std::string path = "go2cpp-debug-a2-mix-unused.sock";
#endif
    const bool ring_enabled = EventRing::Enabled();
    for (;;) {
        if (ring_enabled) {
            A2_CHECK(server.Start(path));
            A2_CHECK(server.running());
        } else {
            A2_CHECK(!server.Start(path));
            A2_CHECK(!server.running());
            a2_log("SKIP 混合 socket 段：GO2CPP_DEBUG_DUMP=OFF；"
                   "仍验证并发进程内上报 + 部分失败");
        }

        std::atomic<bool> stop_producers{false};
        std::atomic<std::size_t> producer_ops{0};
        std::atomic<std::size_t> inproc_failures{0};
        std::atomic<std::size_t> records{0};
        const std::size_t producer_threads = a2_scaled(4);
        const std::size_t max_ops_per_thread = a2_scaled(200000);
        std::vector<std::thread> producers;
        producers.reserve(producer_threads);
        for (std::size_t index = 0; index < producer_threads; ++index) {
            producers.emplace_back([&, index] {
                std::mt19937_64 rng(kRandomSeed + index * 7919U + 1U);
                for (std::size_t op = 0;
                     op < max_ops_per_thread &&
                     !stop_producers.load(std::memory_order_acquire);
                     ++op) {
                    const std::uint64_t value = rng();
                    EventRing::Record(
                        kNonSampledCodes[(index + op) % kNonSampledCodeCount],
                        value % 4096U + 1U, value >> 32);
                    records.fetch_add(1, std::memory_order_relaxed);
                    if (op % 512U == 0U) {
                        const std::string ping = server.HandleCommand("PING");
                        if (ping.find("pong") == std::string::npos) {
                            inproc_failures.fetch_add(1,
                                                      std::memory_order_relaxed);
                        }
                        const DumpPayload dump = DumpEvents(4);
                        if (!dump.available ||
                            dump.text.find("schema=go2cpp.dump.events/1") ==
                                std::string::npos) {
                            inproc_failures.fetch_add(1,
                                                      std::memory_order_relaxed);
                        }
                    }
                    producer_ops.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }

        // 慢消费者：订阅后每帧间隔 20ms 才读下一帧，故意制造背压。
        std::atomic<std::size_t> push_frames{0};
        std::atomic<std::size_t> subscribe_failures{0};
        std::atomic<bool> consumer_stop{false};
        std::atomic<bool> consumer_done{false};
        std::string last_push_payload;
        std::thread consumer([&] {
#if defined(__linux__)
            const int fd = a2_connect_unix(path);
            if (fd < 0) {
                subscribe_failures.fetch_add(1, std::memory_order_relaxed);
                consumer_done.store(true, std::memory_order_release);
                return;
            }
            timeval timeout{};
            timeout.tv_sec = 0;
            timeout.tv_usec = 300 * 1000;
            (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                               sizeof(timeout));
            const std::string command = "SUBSCRIBE events 5 32\n";
            if (::send(fd, command.data(), command.size(), MSG_NOSIGNAL) !=
                static_cast<ssize_t>(command.size())) {
                subscribe_failures.fetch_add(1, std::memory_order_relaxed);
                ::close(fd);
                consumer_done.store(true, std::memory_order_release);
                return;
            }
            std::string kind;
            std::string payload;
            if (!a2_read_frame(fd, &kind, &payload) || kind != "OK") {
                subscribe_failures.fetch_add(1, std::memory_order_relaxed);
                ::close(fd);
                consumer_done.store(true, std::memory_order_release);
                return;
            }
            while (!consumer_stop.load(std::memory_order_acquire)) {
                if (!a2_read_frame(fd, &kind, &payload)) break;
                if (kind == "PUSH") {
                    push_frames.fetch_add(1, std::memory_order_relaxed);
                    last_push_payload = payload;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            ::close(fd);
#endif
            consumer_done.store(true, std::memory_order_release);
        });

        // 让生产者/消费者真正并行起来，然后从主线程**中途 Stop**。
        const auto wait_deadline = Clock::now() + std::chrono::seconds(5);
        while (producer_ops.load() < 1000U && Clock::now() < wait_deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        A2_CHECK_CTX(producer_ops.load() > 0U,
                     "生产者在 Stop 前没有产出任何操作");
        A2_CHECK_CTX(records.load() > 0U, "没有记录任何事件");

        if (ring_enabled) {
            server.Stop();
            A2_CHECK(!server.running());
#if defined(__linux__)
            A2_CHECK_CTX(::access(path.c_str(), F_OK) != 0,
                         "Stop 后 socket 文件仍存在");
            A2_CHECK_CTX(a2_send_command(path, "PING").empty(),
                         "Stop 后仍能建立连接");
            A2_CHECK_CTX(a2_connect_unix(path) < 0,
                         "Stop 后 connect 仍成功");
#endif
        }

        stop_producers.store(true, std::memory_order_release);
        consumer_stop.store(true, std::memory_order_release);
        for (auto& producer : producers) producer.join();
        consumer.join();

        A2_CHECK_CTX(consumer_done.load(), "慢消费者线程未正常退出");
        A2_CHECK_CTX(inproc_failures.load() == 0U,
                     "并发期间进程内命令失败 " +
                         std::to_string(inproc_failures.load()) + " 次");
        A2_CHECK_CTX(records.load() >= producer_ops.load(),
                     "事件计数不足 records=" + std::to_string(records.load()) +
                         " ops=" + std::to_string(producer_ops.load()));

        if (ring_enabled) {
            A2_CHECK_CTX(subscribe_failures.load() == 0U,
                         "订阅失败 " +
                             std::to_string(subscribe_failures.load()) + " 次");
            A2_CHECK_CTX(push_frames.load() > 0U, "慢消费者没有收到任何 PUSH 帧");
            A2_CHECK_CTX(last_push_payload.find("schema=") !=
                             std::string::npos,
                         "PUSH payload 缺少 schema");
            std::uint64_t dropped_total = 0;
            std::uint64_t dropped_backpressure = 0;
            A2_CHECK_CTX(a2_field_u64(last_push_payload, "dropped_total",
                                      &dropped_total),
                         "PUSH 缺少 dropped_total 字段");
            A2_CHECK_CTX(a2_field_u64(last_push_payload,
                                      "dropped_backpressure",
                                      &dropped_backpressure),
                         "PUSH 缺少 dropped_backpressure 字段");
            A2_CHECK_CTX(dropped_total >= dropped_backpressure,
                         "dropped_total < dropped_backpressure");
            a2_log("mixed push_frames=" + std::to_string(push_frames.load()) +
                   " dropped_total=" + std::to_string(dropped_total) +
                   " dropped_backpressure=" +
                   std::to_string(dropped_backpressure) +
                   " records=" + std::to_string(records.load()));

            // 中途 Stop 后可以干净重启：没有残留监听 fd / socket 文件。
            A2_CHECK(server.Start(path));
            A2_CHECK(server.running());
            const std::string ping = a2_send_command(path, "PING");
            A2_CHECK(ping.find("pong") != std::string::npos);
            server.Stop();
            A2_CHECK(!server.running());
        }

        A2_CHECK_CTX(producer_ops.load() > 0U, "生产者没有执行任何操作");
        break;
    }

    // ---- 部分失败：坏输入/坏组件/坏 JSON/坏注册必须被拒绝而不是崩溃 ----
    {
        A2_CHECK(!server.Register("", "empty name", [] {
                     return DumpPayload{};
                 }));
        A2_CHECK(!server.Register("a2_bad_provider", "null", nullptr));
        A2_CHECK(!server.Unregister("a2_never_registered"));
        const DumpPayload unavailable = server.Dump("a2_never_registered");
        A2_CHECK(!unavailable.available &&
                 unavailable.reason == "unknown-component");

        const std::string bad_component =
            server.HandleCommand("DUMP a2_never_registered");
        A2_CHECK(bad_component.find("unknown-component") != std::string::npos);
        const std::string bad_json = server.HandleJsonCommand("not a json");
        A2_CHECK(bad_json.find("\"ok\":false") != std::string::npos);
        const std::string bad_subscribe =
            server.HandleCommand("SUBSCRIBE nope 1 1");
        A2_CHECK(bad_subscribe.find("bad-command") != std::string::npos ||
                 bad_subscribe.find("ERR") != std::string::npos);

        // provider 抛异常必须被隔离成 unavailable，不能把服务打崩。
        A2_CHECK(server.Register("a2_thrower", "throws", [] {
            throw std::runtime_error("a2-provider-throw");
            return DumpPayload{};
        }));
        const DumpPayload thrown = server.Dump("a2_thrower");
        A2_CHECK_CTX(!thrown.available &&
                         thrown.reason == "provider-exception",
                     "reason=" + thrown.reason);
        A2_CHECK(server.Unregister("a2_thrower"));
    }

    A2_CHECK(server.Unregister("mix_scheduler"));
    A2_CHECK(server.Unregister("mix_timer"));
    A2_CHECK(server.Unregister("mix_events"));
    scheduler.shutdown();
}

}  // namespace

void run_debug_a2_tests() {
    const auto begin = Clock::now();
    a2_log("debug A2 开始（scale=" + std::to_string(a2_scale_percent()) +
           "% ring=" + (go2cpp::debug::EventRing::Enabled() ? "ON" : "OFF") +
           "）");

    a2_run_big_data();
    a2_run_random();
    a2_run_scenario_server();
    a2_run_scenario_consistency();
    a2_run_scenario_timer_view();
    a2_run_scenario_mixed();

    const double elapsed_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    char buffer[128]{};
    std::snprintf(buffer, sizeof(buffer), "debug A2 用时 %.2f ms", elapsed_ms);
    a2_log(buffer);
    A2_CHECK_CTX(elapsed_ms < 60000.0, "单用例超过 60s 硬约束");
}
