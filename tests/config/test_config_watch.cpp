/**
 * @file tests/config/test_config_watch.cpp
 * @brief 配置热更新（`go2cpp/config/watch.hpp`）的场景/压测/随机测试。
 *
 * ## 覆盖
 *
 * 1. **单次修改即生效**：写文件后版本 +1、快照字段完整；
 * 2. **1e4 次连续变更**：每次写入后等待版本前进，验证 10000 次全部生效、
 *    `failed_reloads() == 0`，并统计总耗时与平均延迟；
 * 3. **原子替换**：写 `.tmp` 再 `rename` 覆盖，验证 `IN_MOVED_TO` 路径生效；
 * 4. **非法配置**：loader 拒绝时旧配置保留、失败计数 +1；恢复合法内容后
 *    继续热更新；validator 拒绝路径同样覆盖；
 * 5. **删除 / 重建**：文件删除后旧配置继续服务，重建后自动恢复更新；
 * 6. **并发无锁读**：4 个读者线程持续 `Load()`，写者发布 2000 次配置，
 *    校验 `a + b == sum` 不变量，统计读次数与撕裂次数（必须为 0）；
 * 7. **轮询回退**：`prefer_inotify=false` 时走轮询分支，50 次变更全部生效；
 * 8. **读侧基准**：单线程 1e6 次 `Load()` 与 4 读 1 写并发下的读延迟；
 * 9. **Stop 语义**：停止后文件变化不再触发重载，析构不悬挂。
 *
 * ## 运行
 * ```sh
 * g++ -std=c++17 -O2 -Iinclude tests/config/test_config_watch.cpp -pthread \
 *     -o /tmp/test_config_watch
 * /tmp/test_config_watch
 * ```
 * 本测试只依赖头文件与标准库，不需要额外链接库。
 */
#include "go2cpp/config/watch.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#if defined(_WIN32)
#include <process.h>  // _getpid
#endif
#if defined(_WIN32)
#include <direct.h>  // _mkdir
#include <stdlib.h>  // _mktemp_s
#endif
#include <fstream>
#include <iterator>
#include <random>
#include <string_view>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../common/temp_dir.hpp"

namespace {

using go2cpp::config::ConfigStore;
using go2cpp::config::ConfigWatcher;
using go2cpp::config::FileWatchOptions;
using Clock = std::chrono::steady_clock;

/// 是否走 inotify：只有 Linux 有；其余平台 FileWatcher 退回 stat 轮询。
constexpr bool kHasInotify =
#if defined(__linux__)
    true;
#else
    false;
#endif

int g_failures = 0;

void Check(bool condition, const char* expression, const char* file, int line) {
    if (condition) {
        return;
    }
    ++g_failures;
    std::fprintf(stderr, "[config-watch] FAILED %s:%d: %s\n", file, line,
                 expression);
}

#define CHECK(condition) Check((condition), #condition, __FILE__, __LINE__)


/// 测试配置：`a + b == sum` 是跨字段一致性不变量。
struct Settings {
    std::uint64_t generation{0};
    std::string name;
    std::int64_t a{0};
    std::int64_t b{0};
    std::int64_t sum{0};
};

/// 解析 INI 风格的简单配置；非法内容返回 nullptr。
std::shared_ptr<const Settings> ParseSettingsText(std::string_view text,
                                                  std::string* error) {
    Settings settings;
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const std::size_t end = text.find('\n', begin);
        std::string_view line = text.substr(
            begin, end == std::string_view::npos ? text.size() - begin
                                                 : end - begin);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        const std::size_t first = line.find_first_not_of(" \t");
        if (first != std::string_view::npos && line[first] != '#' &&
            line[first] != ';') {
            const std::string_view trimmed = line.substr(first);
            try {
                if (trimmed.rfind("generation=", 0) == 0) {
                    settings.generation =
                        std::stoull(std::string(trimmed.substr(11)));
                } else if (trimmed.rfind("name=", 0) == 0) {
                    settings.name = std::string(trimmed.substr(5));
                } else if (trimmed.rfind("a=", 0) == 0) {
                    settings.a = std::stoll(std::string(trimmed.substr(2)));
                } else if (trimmed.rfind("b=", 0) == 0) {
                    settings.b = std::stoll(std::string(trimmed.substr(2)));
                } else if (trimmed.rfind("sum=", 0) == 0) {
                    settings.sum = std::stoll(std::string(trimmed.substr(4)));
                }
            } catch (const std::exception&) {
                if (error != nullptr) {
                    *error = "配置字段不是合法整数";
                }
                return nullptr;
            }
        }
        if (end == std::string_view::npos) {
            break;
        }
        begin = end + 1;
    }
    if (settings.generation == 0) {
        if (error != nullptr) {
            *error = "缺少合法 generation";
        }
        return nullptr;
    }
    return std::make_shared<Settings>(settings);
}

/// 从文件读取并复用 `ParseSettingsText`（10 万随机键/值走同一条解析路径）。
std::shared_ptr<const Settings> LoadSettings(const std::string& path,
                                             std::string* error) {
    // 与 `WriteSettingsAtomic` 的 rename 覆盖存在竞态：轮询线程刚看到变更，
    // 重载线程打开文件的瞬间文件可能正被替换（Windows 上表现为共享冲突）。
    // 这不是配置非法，短重试跨过即可；连续 20 次（约 20 ms）仍打不开才算
    // 真失败。打开成功但内容非法时立即返回，不重试。
    for (int attempt = 0; attempt < 20; ++attempt) {
        std::ifstream input(path);
        if (!input) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        const std::string text((std::istreambuf_iterator<char>(input)),
                               std::istreambuf_iterator<char>());
        return ParseSettingsText(text, error);
    }
    if (error != nullptr) {
        *error = "无法打开配置文件: " + path;
    }
    return nullptr;
}

/// 覆盖写配置；返回是否全部写入成功。
bool WriteSettings(const std::string& path, std::uint64_t generation,
                   const std::string& name = "cfg") {
    std::ofstream output(path, std::ios::trunc);
    if (!output) {
        return false;
    }
    output << "generation=" << generation << "\n"
           << "name=" << name << "-" << generation << "\n"
           << "a=" << generation << "\n"
           << "b=" << generation * 2 << "\n"
           << "sum=" << generation * 3 << "\n";
    // 没有 inotify 的平台（Windows/macOS）靠 stat 轮询：判据是 (size,
    // mtime, inode)。Windows 的 st_ino 恒为 0、st_mtime 只有秒级精度，
    // 同一秒内写同样长度的内容完全测不到。加一行随 generation 变长的
    // padding 让 size 每次都不同，轮询才能稳定观察到变更（Linux 走
    // inotify，padding 不影响语义：解析器忽略未知键）。
    output << "pad="
           << std::string(static_cast<std::size_t>(generation % 97), 'x')
           << "\n";
    output.flush();
    return output.good();
}

/// 原子替换：先写 `.tmp` 再 rename，覆盖编辑器/Vim 的常见保存方式。
bool WriteSettingsAtomic(const std::string& path, std::uint64_t generation) {
    const std::string temporary = path + ".tmp";
    std::error_code error;
    // Windows 上 rename 覆盖会和 watcher 里 `std::ifstream` 的打开竞争
    // （ifstream 不带 FILE_SHARE_DELETE，Win32 MoveFileEx 会失败）。重试
    // 足够多次即可跨过读窗口；Linux 上第一次就成功，重试不改变语义。
    for (int attempt = 0; attempt < 100; ++attempt) {
        if (!WriteSettings(temporary, generation)) {
            return false;
        }
        error.clear();
        std::filesystem::rename(temporary, path, error);
        if (!error) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

bool WaitForVersion(const ConfigWatcher<Settings>& watcher,
                    std::uint64_t target,
                    std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        if (watcher.version() >= target) {
            return true;
        }
        std::this_thread::yield();
    }
    return false;
}

bool WaitForFailedReloads(const ConfigWatcher<Settings>& watcher,
                          std::uint64_t target,
                          std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        if (watcher.failed_reloads() >= target) {
            return true;
        }
        std::this_thread::yield();
    }
    return false;
}

bool WaitForGeneration(const ConfigWatcher<Settings>& watcher,
                       std::uint64_t generation,
                       std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        const auto snapshot = watcher.Load();
        if (snapshot && snapshot->generation == generation) {
            return true;
        }
        std::this_thread::yield();
    }
    return false;
}

void Announce(const char* name) {
    std::cout << "[test] " << name << std::endl;
}

// ---------------------------------------------------------------------------
// 场景 1：单次修改即生效 + 快照语义
// ---------------------------------------------------------------------------
void ScenarioBasicReload() {
    Announce("single change reloads atomically");
    go2cpp_test::TempDir temp("basic");
    const std::string path = temp.file("app.ini");
    CHECK(WriteSettings(path, 1));

    ConfigWatcher<Settings>::Options options;
    options.debounce = std::chrono::milliseconds(0);
    ConfigWatcher<Settings> watcher(path, &LoadSettings, options);
    std::string error;
    CHECK(watcher.Start(&error));
    if (!watcher.running()) {
        std::fprintf(stderr, "[config-watch] Start 失败: %s\n", error.c_str());
    }
    CHECK(watcher.version() == 1);

    {
        auto snapshot = watcher.Load();
        CHECK(static_cast<bool>(snapshot));
        if (!snapshot) {
            // Load 失败（目录不可写时 Start 可能"成功"但快照为空）时不能继续
            // 解引用：CHECK 是非致命的，旧代码会在下一行解引用空 shared_ptr
            // 直接 0xC0000005（Windows 本机运行验证的首因之一）。
            return;
        }
        CHECK(snapshot->generation == 1);
        CHECK(snapshot->name == "cfg-1");
        CHECK(snapshot->a + snapshot->b == snapshot->sum);
        auto shared = watcher.LoadShared();
        CHECK(static_cast<bool>(shared));
    }
    CHECK(watcher.reloads() == 1);
    CHECK(watcher.failed_reloads() == 0);
    CHECK(watcher.last_error().empty());

    CHECK(WriteSettings(path, 2));
    CHECK(WaitForVersion(watcher, 2, std::chrono::seconds(5)));
    CHECK(watcher.version() == 2);
    auto snapshot = watcher.Load();
    CHECK(static_cast<bool>(snapshot));
    CHECK(snapshot->generation == 2);
    CHECK(snapshot->name == "cfg-2");
    CHECK(watcher.reloads() == 2);
    CHECK(watcher.failed_reloads() == 0);

    // 拷贝/移动语义：同一槽位增加引用，写者不会覆盖正在读的数据。
    auto copy = snapshot;
    auto moved = std::move(copy);
    CHECK(static_cast<bool>(moved));
    CHECK(moved->generation == 2);
    CHECK(snapshot->generation == 2);

    watcher.Stop();
    CHECK(!watcher.running());
}

// ---------------------------------------------------------------------------
// 场景 2：1e4 次连续变更
// ---------------------------------------------------------------------------
void ScenarioTenThousandChanges() {
    Announce("10000 sequential changes");
    go2cpp_test::TempDir temp("tenk");
    const std::string path = temp.file("app.ini");
    CHECK(WriteSettings(path, 1));

    ConfigWatcher<Settings>::Options options;
    options.debounce = std::chrono::milliseconds(0);
    // 轮询平台把周期压到 1 ms（受系统 timer 粒度限制实际约 15 ms），
    // 保证每次变更都能在 5 s 超时内被观察到。
    options.watch.poll_interval = kHasInotify ? std::chrono::milliseconds(100)
                                              : std::chrono::milliseconds(1);
    ConfigWatcher<Settings> watcher(path, &LoadSettings, options);
    CHECK(watcher.Start());

    // 非 Linux 没有 inotify，只能按 poll_interval 轮询；Windows 的条件变量
    // 等待粒度约 15 ms，1e4 次逐次等待要 ~150 s 墙钟，会撞上隔离环境的
    // CPU/墙钟配额。降到 500 次，仍然覆盖「连续变更 + 版本严格递增」。
    constexpr std::uint64_t kChanges =
#if defined(__linux__)
        10000;
#else
        500;
#endif
    const auto start = Clock::now();
    std::uint64_t completed = 0;
    // 初始文件是 generation=1（版本 1）。从 generation=2 开始写：没有
    // inotify 的平台靠内容指纹轮询，重写同一个 generation 不产生事件
    // （Linux 的 inotify 会报 IN_CLOSE_WRITE，Windows 的 stat 轮询不会）。
    for (std::uint64_t i = 2; i <= kChanges + 1; ++i) {
        if (!WriteSettingsAtomic(path, i)) {
            CHECK(false);
            break;
        }
        // 第 (i-1) 次变更生效后版本应为 i。
        if (!WaitForVersion(watcher, i, std::chrono::seconds(5))) {
            std::fprintf(stderr,
                         "[config-watch] 第 %llu 次变更超时（version=%llu）\n",
                         static_cast<unsigned long long>(i - 1),
                         static_cast<unsigned long long>(watcher.version()));
            CHECK(false);
            break;
        }
        completed = i - 1;
    }
    const auto end = Clock::now();
    const double seconds = std::chrono::duration<double>(end - start).count();

    CHECK(completed == kChanges);
    CHECK(watcher.version() == kChanges + 1);
    CHECK(watcher.reloads() == kChanges + 1);
    CHECK(watcher.failed_reloads() == 0);
    CHECK(watcher.last_error().empty());
    const auto snapshot = watcher.Load();
    CHECK(static_cast<bool>(snapshot));
    CHECK(snapshot && snapshot->generation == kChanges + 1);
    std::printf(
        "[bench] changes=%llu total=%.3fs avg=%.1fus inotify=%d events=%llu\n",
        static_cast<unsigned long long>(kChanges), seconds,
        seconds * 1e6 / static_cast<double>(kChanges),
        watcher.uses_inotify() ? 1 : 0,
        static_cast<unsigned long long>(watcher.change_events()));
    watcher.Stop();
}

// ---------------------------------------------------------------------------
// 场景 3：原子替换（tmp + rename）
// ---------------------------------------------------------------------------
void ScenarioAtomicReplace() {
    Announce("atomic replace via rename");
    go2cpp_test::TempDir temp("rename");
    const std::string path = temp.file("app.ini");
    CHECK(WriteSettingsAtomic(path, 1));

    ConfigWatcher<Settings>::Options options;
    options.debounce = std::chrono::milliseconds(0);
    ConfigWatcher<Settings> watcher(path, &LoadSettings, options);
    CHECK(watcher.Start());
    CHECK(watcher.version() == 1);

    for (std::uint64_t i = 2; i <= 20; ++i) {
        CHECK(WriteSettingsAtomic(path, i));
        CHECK(WaitForVersion(watcher, i, std::chrono::seconds(5)));
    }
    CHECK(watcher.failed_reloads() == 0);
    const auto snapshot = watcher.Load();
    CHECK(static_cast<bool>(snapshot));
    CHECK(snapshot && snapshot->generation == 20);
    watcher.Stop();
}

// ---------------------------------------------------------------------------
// 场景 4：非法配置保留旧值 + 恢复
// ---------------------------------------------------------------------------
void ScenarioInvalidConfigKeepsOldValue() {
    Announce("invalid config keeps previous snapshot");
    go2cpp_test::TempDir temp("invalid");
    const std::string path = temp.file("app.ini");
    CHECK(WriteSettings(path, 7));

    ConfigWatcher<Settings>::Options options;
    options.debounce = std::chrono::milliseconds(0);
    ConfigWatcher<Settings> watcher(path, &LoadSettings, options);
    // validator：拒绝 name 以 "bad" 开头的新配置，覆盖校验失败分支。
    watcher.SetValidator([](const Settings& settings, std::string* error) {
        if (settings.name.rfind("bad", 0) == 0) {
            if (error != nullptr) {
                *error = "name 不允许以 bad 开头";
            }
            return false;
        }
        return true;
    });
    CHECK(watcher.Start());
    CHECK(watcher.version() == 1);

    // loader 失败：文件内容缺 generation。
    {
        std::ofstream output(path, std::ios::trunc);
        output << "not-a-config\n";
    }
    CHECK(WaitForFailedReloads(watcher, 1, std::chrono::seconds(5)));
    CHECK(watcher.version() == 1);
    CHECK(!watcher.last_error().empty());
    {
        auto snapshot = watcher.Load();
        CHECK(static_cast<bool>(snapshot));
        CHECK(snapshot && snapshot->generation == 7);
    }

    // validator 失败：loader 成功但内容被拒绝。
    CHECK(WriteSettings(path, 8, "bad-name"));
    CHECK(WaitForFailedReloads(watcher, 2, std::chrono::seconds(5)));
    CHECK(watcher.version() == 1);
    CHECK(watcher.last_error().find("bad") != std::string::npos);

    // 恢复合法内容后继续热更新。
    CHECK(WriteSettings(path, 9, "good-name"));
    CHECK(WaitForVersion(watcher, 2, std::chrono::seconds(5)));
    CHECK(watcher.version() == 2);
    CHECK(watcher.failed_reloads() == 2);
    const auto snapshot = watcher.Load();
    CHECK(static_cast<bool>(snapshot));
    CHECK(snapshot && snapshot->generation == 9);
    CHECK(snapshot && snapshot->name == "good-name-9");
    watcher.Stop();
}

// ---------------------------------------------------------------------------
// 场景 5：删除 / 重建
// ---------------------------------------------------------------------------
void ScenarioDeleteAndRecreate() {
    Announce("delete keeps old value, recreate reloads");
    go2cpp_test::TempDir temp("delete");
    const std::string path = temp.file("app.ini");
    CHECK(WriteSettings(path, 3));

    ConfigWatcher<Settings>::Options options;
    options.debounce = std::chrono::milliseconds(0);
    ConfigWatcher<Settings> watcher(path, &LoadSettings, options);
    CHECK(watcher.Start());
    CHECK(watcher.version() == 1);

    std::error_code error;
    CHECK(std::filesystem::remove(path, error));
    CHECK(WaitForFailedReloads(watcher, 1, std::chrono::seconds(5)));
    {
        auto snapshot = watcher.Load();
        CHECK(static_cast<bool>(snapshot));
        CHECK(snapshot && snapshot->generation == 3);
    }

    CHECK(WriteSettings(path, 4));
    CHECK(WaitForVersion(watcher, 2, std::chrono::seconds(5)));
    const auto snapshot = watcher.Load();
    CHECK(static_cast<bool>(snapshot));
    CHECK(snapshot && snapshot->generation == 4);
    watcher.Stop();
}

// ---------------------------------------------------------------------------
// 场景 6：并发无锁读（跨字段一致性）
// ---------------------------------------------------------------------------
void ScenarioConcurrentReaders() {
    Announce("4 readers x 2000 published configs, no torn reads");
    go2cpp_test::TempDir temp("concurrent");
    const std::string path = temp.file("app.ini");
    CHECK(WriteSettings(path, 1));

    ConfigWatcher<Settings>::Options options;
    options.debounce = std::chrono::milliseconds(0);
    ConfigWatcher<Settings> watcher(path, &LoadSettings, options);
    CHECK(watcher.Start());

    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> reads{0};
    std::atomic<std::uint64_t> torn{0};
    std::vector<std::thread> readers;
    for (int index = 0; index < 4; ++index) {
        readers.emplace_back([&watcher, &stop, &reads, &torn]() {
            std::uint64_t local_reads = 0;
            std::uint64_t local_torn = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                const auto snapshot = watcher.Load();
                if (!snapshot) {
                    continue;
                }
                if (snapshot->a + snapshot->b != snapshot->sum) {
                    ++local_torn;
                }
                ++local_reads;
            }
            reads.fetch_add(local_reads, std::memory_order_relaxed);
            torn.fetch_add(local_torn, std::memory_order_relaxed);
        });
    }

    constexpr std::uint64_t kChanges = 2000;
    const auto start = Clock::now();
    for (std::uint64_t i = 2; i <= kChanges; ++i) {
        // 原子替换：读者永远看到完整文件，不会因半截内容产生失败重载。
        CHECK(WriteSettingsAtomic(path, i));
    }
    // 这是等待预算，不是吞吐门禁：4 个读者线程 + 2000 次发布在负载下
    // 实测过 33s（历史 flaky），20s 会误报。放宽到 60s；若 watcher 真丢
    // 事件，下面的 generation / failed_reloads 断言仍会红。
    CHECK(WaitForGeneration(watcher, kChanges, std::chrono::seconds(60)));
    const auto end = Clock::now();
    stop.store(true, std::memory_order_relaxed);
    for (auto& reader : readers) {
        reader.join();
    }
    const double seconds = std::chrono::duration<double>(end - start).count();
    CHECK(torn.load() == 0);
    CHECK(reads.load() > 0);
    CHECK(watcher.failed_reloads() == 0);
    const auto snapshot = watcher.Load();
    CHECK(static_cast<bool>(snapshot));
    CHECK(snapshot && snapshot->generation == kChanges);
    std::printf(
        "[bench] concurrent reads=%llu torn=%llu publish=%.3fs "
        "reads_per_publish=%.1f\n",
        static_cast<unsigned long long>(reads.load()),
        static_cast<unsigned long long>(torn.load()), seconds,
        static_cast<double>(reads.load()) / static_cast<double>(kChanges));
    watcher.Stop();
}

// ---------------------------------------------------------------------------
// 场景 7：轮询回退
// ---------------------------------------------------------------------------
void ScenarioPollingFallback() {
    Announce("polling fallback (prefer_inotify=false)");
    go2cpp_test::TempDir temp("polling");
    const std::string path = temp.file("app.ini");
    CHECK(WriteSettings(path, 1));

    ConfigWatcher<Settings>::Options options;
    options.debounce = std::chrono::milliseconds(0);
    options.watch.prefer_inotify = false;
    options.watch.poll_interval = std::chrono::milliseconds(1);
    ConfigWatcher<Settings> watcher(path, &LoadSettings, options);
    CHECK(watcher.Start());
    CHECK(!watcher.uses_inotify());

    for (std::uint64_t i = 2; i <= 51; ++i) {
        // 轮询模式用原子替换：inode 变化可以被可靠检测（同尺寸原地覆盖
        // 在文件系统时间戳粒度内可能漏检，见头文件边界说明）。
        CHECK(WriteSettingsAtomic(path, i));
        CHECK(WaitForVersion(watcher, i, std::chrono::seconds(5)));
    }
    CHECK(watcher.failed_reloads() == 0);
    const auto snapshot = watcher.Load();
    CHECK(static_cast<bool>(snapshot));
    CHECK(snapshot && snapshot->generation == 51);
    watcher.Stop();
}

// ---------------------------------------------------------------------------
// 场景 8：读侧基准（无锁 Load）
// ---------------------------------------------------------------------------
void ScenarioReadBenchmark() {
    Announce("benchmark: 1e6 lock-free snapshots");
    auto initial = std::make_shared<Settings>();
    initial->generation = 1;
    initial->a = 1;
    initial->b = 2;
    initial->sum = 3;
    ConfigStore<Settings> store(std::move(initial));

    constexpr std::uint64_t kReads = 1000000;
    std::uint64_t checksum = 0;
    const auto start = Clock::now();
    for (std::uint64_t i = 0; i < kReads; ++i) {
        const auto snapshot = store.Load();
        if (snapshot) {
            checksum += snapshot->generation;
        }
    }
    const auto end = Clock::now();
    const double seconds = std::chrono::duration<double>(end - start).count();
    CHECK(checksum == kReads);
    std::printf("[bench] store.load reads=%llu total=%.3fs ns_per_read=%.2f\n",
                static_cast<unsigned long long>(kReads), seconds,
                seconds * 1e9 / static_cast<double>(kReads));

    // 并发：4 读者持续 Load，写者发布 1e4 个新版本。
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> reads{0};
    std::atomic<std::uint64_t> torn{0};
    std::vector<std::thread> readers;
    for (int index = 0; index < 4; ++index) {
        readers.emplace_back([&store, &stop, &reads, &torn]() {
            std::uint64_t local_reads = 0;
            std::uint64_t local_torn = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                const auto snapshot = store.Load();
                if (!snapshot) {
                    continue;
                }
                if (snapshot->a + snapshot->b != snapshot->sum) {
                    ++local_torn;
                }
                ++local_reads;
            }
            reads.fetch_add(local_reads, std::memory_order_relaxed);
            torn.fetch_add(local_torn, std::memory_order_relaxed);
        });
    }
    constexpr std::uint64_t kPublishes = 10000;
    const auto publish_start = Clock::now();
    for (std::uint64_t i = 2; i <= kPublishes; ++i) {
        auto value = std::make_shared<Settings>();
        value->generation = i;
        value->a = static_cast<std::int64_t>(i);
        value->b = static_cast<std::int64_t>(i * 2);
        value->sum = static_cast<std::int64_t>(i * 3);
        store.Store(std::move(value));
    }
    const auto publish_end = Clock::now();
    stop.store(true, std::memory_order_relaxed);
    for (auto& reader : readers) {
        reader.join();
    }
    const double publish_seconds =
        std::chrono::duration<double>(publish_end - publish_start).count();
    CHECK(torn.load() == 0);
    CHECK(store.version() == kPublishes);
    std::printf(
        "[bench] store.store publishes=%llu total=%.3fs avg=%.1fus "
        "reads=%llu torn=%llu\n",
        static_cast<unsigned long long>(kPublishes), publish_seconds,
        publish_seconds * 1e6 / static_cast<double>(kPublishes),
        static_cast<unsigned long long>(reads.load()),
        static_cast<unsigned long long>(torn.load()));
}

// ---------------------------------------------------------------------------
// 场景 9：Stop 语义
// ---------------------------------------------------------------------------
void ScenarioStop() {
    Announce("stop prevents further reloads");
    go2cpp_test::TempDir temp("stop");
    const std::string path = temp.file("app.ini");
    CHECK(WriteSettings(path, 1));

    ConfigWatcher<Settings>::Options options;
    options.debounce = std::chrono::milliseconds(0);
    ConfigWatcher<Settings> watcher(path, &LoadSettings, options);
    CHECK(watcher.Start());
    CHECK(watcher.version() == 1);
    watcher.Stop();
    CHECK(!watcher.running());

    CHECK(WriteSettings(path, 2));
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK(watcher.version() == 1);
    // 停止后仍可手动重载（用于运维触发的「立即重新读取」）。
    CHECK(watcher.ReloadNow());
    CHECK(watcher.version() == 2);
    const auto snapshot = watcher.Load();
    CHECK(static_cast<bool>(snapshot));
    CHECK(snapshot && snapshot->generation == 2);
}

// ---------------------------------------------------------------------------
// 场景 9：④ 混合 —— 3 个 watcher 并发 + 慢 loader + 中途删除 + 恢复
// ---------------------------------------------------------------------------
std::atomic<int> g_mixed_slow_loads{0};
std::atomic<std::int64_t> g_mixed_slow_ns{0};

/// @brief 慢加载器：每次读取 2ms（模拟慢磁盘/NFS），并累计真实耗时。
std::shared_ptr<const Settings> SlowLoadSettings(const std::string& path,
                                                 std::string* error) {
    const auto begin = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    const auto value = LoadSettings(path, error);
    g_mixed_slow_ns.fetch_add(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - begin)
            .count(),
        std::memory_order_relaxed);
    g_mixed_slow_loads.fetch_add(1, std::memory_order_relaxed);
    return value;
}

/// 混合场景写者的代际间隔：无 inotify 的平台（Windows/macOS）只能 stat 轮询，
/// 一次轮询会跨过多个 generation；若仍按 2ms 写，19 代只剩 3-4 次 reload，
/// `slow_loads/reloads >= 10` 断言必然失败（不是实现丢事件，而是写入节奏
/// 超出观测能力）。放到 poll_interval（10ms；Windows 实际 tick 15.6ms）之上，
/// 让每次变更都能被观察到；inotify 平台保持 2ms 原节奏。
constexpr std::chrono::milliseconds kMixedWritePace =
#if defined(__linux__)
    std::chrono::milliseconds(2);
#else
    std::chrono::milliseconds(25);
#endif

void ScenarioMixedWatchers() {
    Announce("mixed: 3 concurrent watchers + slow loader + delete + recovery");
    go2cpp_test::TempDir ta("mixed-a");
    go2cpp_test::TempDir tb("mixed-b");
    go2cpp_test::TempDir tc("mixed-c");
    const std::string pa = ta.file("app.ini");
    const std::string pb = tb.file("app.ini");
    const std::string pc = tc.file("app.ini");
    CHECK(WriteSettings(pa, 1));
    CHECK(WriteSettings(pb, 1));
    CHECK(WriteSettings(pc, 1));

    ConfigWatcher<Settings>::Options options;
    options.debounce = std::chrono::milliseconds(0);
    options.watch.poll_interval = std::chrono::milliseconds(10);
    ConfigWatcher<Settings> wa(pa, &LoadSettings, options);
    ConfigWatcher<Settings> wb(pb, &SlowLoadSettings, options);
    ConfigWatcher<Settings> wc(pc, &LoadSettings, options);
    CHECK(wa.Start());
    CHECK(wb.Start());
    CHECK(wc.Start());
    CHECK(wa.version() == 1);
    CHECK(wb.version() == 1);
    CHECK(wc.version() == 1);

    // 3 个写者并发：a/b 各写 19 代；c 写到第 6 代后把文件 rename 走（断连）。
    constexpr int kGenerations = 20;
    std::atomic<int> writes_ok{0};
    std::atomic<bool> deleted{false};
    auto writer = [&writes_ok](const std::string& path) {
        for (int generation = 2; generation <= kGenerations; ++generation) {
            if (WriteSettingsAtomic(path,
                                    static_cast<std::uint64_t>(generation))) {
                writes_ok.fetch_add(1, std::memory_order_relaxed);
            }
            std::this_thread::sleep_for(kMixedWritePace);
        }
    };
    std::thread writer_a(writer, pa);
    std::thread writer_b(writer, pb);
    std::thread breaker([&deleted, &pc] {
        for (int generation = 2; generation <= 6; ++generation) {
            (void)WriteSettingsAtomic(pc, static_cast<std::uint64_t>(generation));
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
        std::error_code error;
        std::filesystem::rename(pc, pc + ".gone", error);
        deleted.store(!error, std::memory_order_release);
    });
    writer_a.join();
    writer_b.join();
    breaker.join();
    CHECK(deleted.load());
    CHECK(writes_ok.load() == 2 * (kGenerations - 1));

    // 其余两个 watcher 不被断连影响，正常追到最新版本。
    CHECK(WaitForGeneration(wa, kGenerations, std::chrono::seconds(10)));
    CHECK(WaitForGeneration(wb, kGenerations, std::chrono::seconds(10)));
    CHECK(wa.failed_reloads() == 0);
    CHECK(wb.failed_reloads() == 0);

    // 慢消费者证据：至少 10 次加载，累计耗时下界 >= 1.5ms/次（sleep 2ms）。
    const int slow_loads = g_mixed_slow_loads.load();
    std::printf("[mixed] slow_loads=%d wb_reloads=%llu wb_changes=%llu\n",
                slow_loads,
                static_cast<unsigned long long>(wb.reloads()),
                static_cast<unsigned long long>(wb.change_events()));
    const std::int64_t slow_ns = g_mixed_slow_ns.load();
    CHECK(slow_loads >= 10);
    CHECK(slow_ns >= static_cast<std::int64_t>(slow_loads) * 1500000LL);
    CHECK(wb.reloads() >= 10);

    // 失败者（c）：文件消失必须产生明确失败，旧快照仍可读且未撕裂。
    CHECK(WaitForFailedReloads(wc, 1, std::chrono::seconds(10)));
    CHECK(!wc.last_error().empty());
    const auto stale = wc.Load();
    CHECK(static_cast<bool>(stale));
    CHECK(stale && stale->a + stale->b == stale->sum);

    // 恢复：写回新文件；目录级监听应自动捕获，否则走运维 ReloadNow。
    // 注意 version() 是成功 reload 的次数（不是 generation）。
    const std::uint64_t version_before_recovery = wc.version();
    CHECK(WriteSettingsAtomic(pc, 99));
    bool recovered_auto = false;
    const auto recovery_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < recovery_deadline) {
        const auto snapshot = wc.Load();
        if (snapshot && snapshot->generation == 99) {
            recovered_auto = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!recovered_auto) {
        CHECK(wc.ReloadNow());
    }
    const auto recovered = wc.Load();
    CHECK(recovered && recovered->generation == 99);
    CHECK(recovered && recovered->name == "cfg-99");
    CHECK(wc.version() > version_before_recovery);

    // 3 个 watcher 都必须能干净停止（无残留线程/无泄漏）。
    wa.Stop();
    wb.Stop();
    wc.Stop();
    CHECK(!wa.running());
    CHECK(!wb.running());
    CHECK(!wc.running());
}

// ---------------------------------------------------------------------------
// 场景 11：② 10 万随机配置键/值（固定种子，覆盖解析 + 热更新）
// ---------------------------------------------------------------------------
void ScenarioRandomKeysValues100k() {
    Announce("random 100k config keys/values (fixed seed)");
    std::mt19937_64 rng(0x20261128c0ffeeULL);
    constexpr int kIterations = 100000;
    int parsed_ok = 0;
    int rejected = 0;
    int unexpected = 0;
    int roundtrip_bad = 0;
    const auto start = Clock::now();
    for (int i = 0; i < kIterations; ++i) {
        const std::uint64_t generation = 1 + rng() % 4000000000ULL;
        const std::int64_t a =
            static_cast<std::int64_t>(rng() % 2000000001ULL) - 1000000000;
        const std::int64_t b =
            static_cast<std::int64_t>(rng() % 2000000001ULL) - 1000000000;
        const std::string name =
            "cfg-" + std::to_string(rng() % 1000) +
            ((i % 11 == 0) ? " with space" : "");
        std::int64_t expected_a = a;
        std::string expected_name = name;
        std::string text;
        text += "generation=" + std::to_string(generation) + "\n";
        if (i % 3 == 0) {
            text += "# 注释行 generation=9 a=1\n";
        }
        if (i % 5 == 0) {
            text += "; 另一个注释 sum=0\n";
        }
        text += "name=" + name + "\n";
        text += "a=" + std::to_string(a) + "\n";
        text += "b=" + std::to_string(b) + "\n";
        text += "sum=" + std::to_string(a + b) + "\n";
        // 随机未知键：解析器必须静默忽略（真实配置里存在他人追加的键）。
        text += "unknown.key_" + std::to_string(rng() % 64) + "=" +
                std::to_string(rng()) + "\n";
        if (i % 7 == 0) {
            // 重复键：后者覆盖前者。
            expected_a = a + 1;
            text += "a=" + std::to_string(expected_a) + "\n";
            text += "sum=" + std::to_string(expected_a + b) + "\n";
        }
        if (i % 4 == 0) {
            // CRLF 行尾。
            std::string crlf;
            for (const char ch : text) {
                if (ch == '\n') {
                    crlf += "\r\n";
                } else {
                    crlf += ch;
                }
            }
            text = std::move(crlf);
        }
        const bool expect_invalid = (i % 9 == 0);
        if (expect_invalid) {
            if (i % 2 == 0) {
                text += "b=not-a-number\n";
            } else {
                text += "generation=0\n";
            }
        }
        std::string error;
        const auto settings = ParseSettingsText(text, &error);
        if (expect_invalid) {
            if (settings) {
                ++unexpected;
            } else if (error.empty()) {
                ++unexpected;
            } else {
                ++rejected;
            }
            continue;
        }
        if (!settings) {
            ++unexpected;
            continue;
        }
        ++parsed_ok;
        if (settings->generation != generation || settings->a != expected_a ||
            settings->b != b || settings->sum != expected_a + b ||
            settings->name != expected_name) {
            ++roundtrip_bad;
        }
    }
    const double seconds =
        std::chrono::duration<double>(Clock::now() - start).count();
    CHECK(parsed_ok + rejected == kIterations);
    CHECK(unexpected == 0);
    CHECK(roundtrip_bad == 0);
    std::printf(
        "[config-random] iterations=%d parsed=%d rejected=%d unexpected=%d "
        "roundtrip_bad=%d (%.3fs)\n",
        kIterations, parsed_ok, rejected, unexpected, roundtrip_bad, seconds);
}

// ---------------------------------------------------------------------------
// 场景 12：随机热更新序列（固定种子；合法/非法交替 + 慢轮询）
// ---------------------------------------------------------------------------
void ScenarioRandomHotReloadSequence() {
    Announce("random hot-reload sequence (200 changes, fixed seed)");
    go2cpp_test::TempDir temp("random-reload");
    const std::string path = temp.file("app.ini");
    CHECK(WriteSettings(path, 1));

    ConfigWatcher<Settings>::Options options;
    options.debounce = std::chrono::milliseconds(0);
    options.watch.poll_interval = std::chrono::milliseconds(2);
    ConfigWatcher<Settings> watcher(path, &LoadSettings, options);
    CHECK(watcher.Start());
    CHECK(watcher.version() == 1);

    auto write_values = [](const std::string& file, std::uint64_t generation,
                           std::int64_t a, std::int64_t b,
                           const std::string& name) {
        const std::string tmp = file + ".tmp";
        {
            std::ofstream out(tmp, std::ios::trunc);
            if (!out.good()) {
                return false;
            }
            out << "generation=" << generation << "\nname=" << name << "\na=" << a
                << "\nb=" << b << "\nsum=" << (a + b) << "\n";
        }
        std::error_code ec;
        std::filesystem::rename(tmp, file, ec);
        return !ec;
    };
    auto wait_generation = [](ConfigWatcher<Settings>& w, std::uint64_t gen,
                              std::chrono::milliseconds timeout) {
        const auto deadline = Clock::now() + timeout;
        while (Clock::now() < deadline) {
            const auto snapshot = w.Load();
            if (snapshot && snapshot->generation == gen) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    };

    std::mt19937_64 rng(0x20261128b32ULL);
    constexpr int kChanges = 200;
    int applied = 0;
    int rejected = 0;
    std::uint64_t generation = 1;
    for (int i = 0; i < kChanges; ++i) {
        if (i % 10 == 9) {
            // 传输中被截断/写坏的配置：watcher 必须报失败并保留旧快照。
            const int failures = watcher.failed_reloads();
            const std::string bad = path + ".bad";
            {
                std::ofstream out(bad, std::ios::trunc);
                CHECK(out.good());
                out << "generation=0\nname=broken\na=1\nsum=2\n";
            }
            std::error_code ec;
            std::filesystem::rename(bad, path, ec);
            CHECK(!ec);
            CHECK(WaitForFailedReloads(watcher, failures + 1,
                                       std::chrono::seconds(5)));
            const auto stale = watcher.Load();
            CHECK(stale && stale->generation == generation);
            CHECK(stale && stale->a + stale->b == stale->sum);
            ++rejected;
            continue;
        }
        generation += 1 + rng() % 5;
        const std::int64_t a =
            static_cast<std::int64_t>(rng() % 2001) - 1000;
        const std::int64_t b =
            static_cast<std::int64_t>(rng() % 2001) - 1000;
        const std::string name = "gen-" + std::to_string(generation);
        CHECK(write_values(path, generation, a, b, name));
        CHECK(wait_generation(watcher, generation, std::chrono::seconds(5)));
        const auto snapshot = watcher.Load();
        CHECK(snapshot && snapshot->a == a && snapshot->b == b);
        CHECK(snapshot && snapshot->sum == a + b);
        CHECK(snapshot && snapshot->name == name);
        ++applied;
    }
    watcher.Stop();
    CHECK(!watcher.running());
    CHECK(watcher.failed_reloads() == static_cast<std::uint64_t>(rejected));
    std::printf("[config-reload] changes=%d applied=%d rejected=%d final=%llu\n",
                kChanges, applied, rejected,
                static_cast<unsigned long long>(generation));
}

}  // namespace

int main() {
    const auto start = Clock::now();
    ScenarioBasicReload();
    ScenarioTenThousandChanges();
    ScenarioAtomicReplace();
    ScenarioInvalidConfigKeepsOldValue();
    ScenarioDeleteAndRecreate();
    ScenarioConcurrentReaders();
    ScenarioPollingFallback();
    ScenarioReadBenchmark();
    ScenarioStop();
    ScenarioMixedWatchers();
    ScenarioRandomKeysValues100k();
    ScenarioRandomHotReloadSequence();
    const double seconds =
        std::chrono::duration<double>(Clock::now() - start).count();
    if (g_failures == 0) {
        std::printf("[config-watch] PASS (%.2fs)\n", seconds);
        return 0;
    }
    std::printf("[config-watch] FAIL (%d checks, %.2fs)\n", g_failures, seconds);
    return 1;
}
