/**
 * @file p0b_sleep_nanos_concurrent_test.cpp
 * @brief P0-3 回归：并发调用 SleepNanos 时**每一次**睡眠都必须落在
 *        [1 ms, 50 ms]，并且不得挂死。
 *
 * ## 为什么是这个形状
 * 旧实现把可等待定时器做成进程级静态单例：8 个线程同时 `SleepNanos(1ms)`
 * 时共用一个句柄，`SetWaitableTimer` 对同一句柄是「重置到期时间」语义，
 * 后来者会推迟先到者的到期，先到者只能等到别人下一次到期；一旦
 * `SetWaitableTimer` 失败，旧代码仍进入 `WaitForSingleObject(INFINITE)`，
 * 该线程永久挂住。因此本测试同时覆盖两条：
 * 1. 并发正确性：8 线程 × 100 次，每次实测耗时都必须在 [1 ms, 50 ms]；
 * 2. 不挂死：看门狗线程 30 s 未被置位就以退出码 4 结束并打印 HANG
 *    （挂住的进程不会自己失败，必须由外部计时器兜底）。
 *
 * ## 运行
 * Linux：
 *   g++ -std=c++17 -O2 -pthread -I include \
 *       tests/bench/p0b_sleep_nanos_concurrent_test.cpp \
 *       src/platform/steady_clock.cpp -o /tmp/sleep_concurrent_test
 *   /tmp/sleep_concurrent_test
 * Windows（MinGW 交叉编译后在本机执行）：
 *   x86_64-w64-mingw32-g++-posix --sysroot "$HOME/mingw-root" -std=c++17 \
 *       -O2 -static -I include tests/bench/p0b_sleep_nanos_concurrent_test.cpp \
 *       src/platform/steady_clock.cpp -o sleep_concurrent_test.exe
 *
 * ## 退出码
 * - 0：全部调用落在 [1 ms, 50 ms]；
 * - 1：存在越界调用（打印前 10 条明细与汇总）；
 * - 4：看门狗判定挂死。
 */
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <thread>
#include <vector>

#include "go2cpp/platform/steady_clock.hpp"

namespace {

constexpr int kThreadCount = 8;                 ///< 并发线程数
constexpr int kIterations = 100;                ///< 每线程调用次数
constexpr std::int64_t kSleepNs = 1'000'000;    ///< 每次请求睡 1 ms
constexpr std::int64_t kMinNs = 1'000'000;      ///< 实测下界 1 ms
constexpr std::int64_t kMaxNs = 50'000'000;     ///< 实测上界 50 ms
constexpr int kWatchdogMs = 30'000;             ///< 挂死判定阈值

std::atomic<bool> g_finished{false};            ///< 工作线程全部完成
std::atomic<int> g_violations{0};               ///< 全局越界计数
std::atomic<int> g_reported{0};                 ///< 已打印的越界明细条数

/// @brief 单线程统计；只由所属工作线程写入，join 后主线程读取（无竞争）。
struct WorkerStats {
    std::int64_t min_ns = std::numeric_limits<std::int64_t>::max();
    std::int64_t max_ns = 0;
    std::int64_t total_ns = 0;
    int violations = 0;
};

/// @brief 看门狗：超时未完成即判挂死，打印 HANG 并以退出码 4 结束进程。
/// @note 不能依赖被测实现自己返回——旧实现正是在 INFINITE 等待里永久挂住。
void Watchdog() {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(kWatchdogMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (g_finished.load(std::memory_order_acquire)) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (g_finished.load(std::memory_order_acquire)) return;
    std::fprintf(stderr,
                 "HANG: %d 线程 x %d 次 SleepNanos(1ms) 超过 %d ms 未完成\n",
                 kThreadCount, kIterations, kWatchdogMs);
    std::fflush(stderr);
    std::_Exit(4);
}

/// @brief 一个工作线程：重复「计时 → SleepNanos(1ms) → 校验区间」。
/// @param index [in] 线程序号，只用于打印定位。
/// @param stats [out] 该线程的统计；非空，线程独占。
void Worker(int index, WorkerStats* stats) {
    for (int i = 0; i < kIterations; ++i) {
        const auto started = std::chrono::steady_clock::now();
        go2cpp::platform::SleepNanos(kSleepNs);
        const std::int64_t elapsed_ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - started).count();

        if (elapsed_ns < stats->min_ns) stats->min_ns = elapsed_ns;
        if (elapsed_ns > stats->max_ns) stats->max_ns = elapsed_ns;
        stats->total_ns += elapsed_ns;

        if (elapsed_ns < kMinNs || elapsed_ns > kMaxNs) {
            ++stats->violations;
            g_violations.fetch_add(1, std::memory_order_relaxed);
            // 只打印前 10 条明细，避免旧实现大面积越界时刷屏。
            if (g_reported.fetch_add(1, std::memory_order_relaxed) < 10) {
                std::fprintf(stderr,
                             "VIOLATION thread=%d iter=%d elapsed=%.3f ms "
                             "(要求 [1, 50] ms)\n",
                             index, i, static_cast<double>(elapsed_ns) / 1e6);
            }
        }
    }
}

}  // namespace

int main() {
    std::thread watchdog(Watchdog);

    WorkerStats stats[kThreadCount];
    std::vector<std::thread> workers;
    workers.reserve(kThreadCount);
    const auto wall_started = std::chrono::steady_clock::now();
    for (int index = 0; index < kThreadCount; ++index) {
        workers.emplace_back(Worker, index, &stats[index]);
    }
    for (auto& worker : workers) worker.join();
    const std::int64_t wall_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - wall_started).count();

    g_finished.store(true, std::memory_order_release);
    watchdog.join();

    std::int64_t global_min = std::numeric_limits<std::int64_t>::max();
    std::int64_t global_max = 0;
    std::int64_t global_total = 0;
    int total_violations = 0;
    for (int index = 0; index < kThreadCount; ++index) {
        const WorkerStats& s = stats[index];
        const double average_ms =
            static_cast<double>(s.total_ns) / kIterations / 1e6;
        std::printf("thread %d: min=%.3f ms avg=%.3f ms max=%.3f ms violations=%d\n",
                    index, static_cast<double>(s.min_ns) / 1e6, average_ms,
                    static_cast<double>(s.max_ns) / 1e6, s.violations);
        if (s.min_ns < global_min) global_min = s.min_ns;
        if (s.max_ns > global_max) global_max = s.max_ns;
        global_total += s.total_ns;
        total_violations += s.violations;
    }

    const int calls = kThreadCount * kIterations;
    std::printf("\nthreads=%d iterations=%d calls=%d sleep=%.3f ms\n",
                kThreadCount, kIterations, calls,
                static_cast<double>(kSleepNs) / 1e6);
    std::printf("min=%.3f ms avg=%.3f ms max=%.3f ms\n",
                static_cast<double>(global_min) / 1e6,
                static_cast<double>(global_total) / calls / 1e6,
                static_cast<double>(global_max) / 1e6);
    std::printf("wall=%.1f ms (全部并发时理论下限约 %.0f ms，串行排队约 %.0f ms)\n",
                static_cast<double>(wall_ns) / 1e6,
                static_cast<double>(kIterations) * 1.0,
                static_cast<double>(calls) * 1.0);
    std::printf("violations=%d\n", total_violations);

    if (total_violations != 0) {
        std::printf("RESULT: FAIL\n");
        return 1;
    }
    std::printf("RESULT: PASS\n");
    return 0;
}
