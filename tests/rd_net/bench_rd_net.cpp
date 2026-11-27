/**
 * @file bench_rd_net.cpp
 * @brief rd::net::EventLoop 独立基准：Post 投递吞吐 + 跨线程唤醒延迟。
 * 场景 1：Run 前 Post N 个回调再 Run 到全部执行（ns/event）；场景 2：loop 阻塞在
 * poll 时另一线程 Post，测 Post→回调耗时（p50/p99 µs，n 轮）。不注册 ctest
 * （bench 需独占机器）；argv[1] 事件数、argv[2] 轮数、argv[3] 唤醒轮数。
 * 背景：五维报告 §2 判 rd_net「弱：无独立 bench」。
 */
#include "go2cpp/rd_net/event_loop.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
namespace {
using Clock = std::chrono::steady_clock;
using rd::net::EventLoop;
/// @brief 防止编译器把整个基准优化掉的累加落地。
volatile std::uint64_t g_sink = 0;
double Min(const std::vector<double>& values) {
    return *std::min_element(values.begin(), values.end());
}
double Median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}
/// @brief 最近秩百分位（p=0.99 时取第 ceil(p*n) 个样本的近似值）。
double Percentile(std::vector<double> values, double p) {
    std::sort(values.begin(), values.end());
    const std::size_t index =
        std::min(values.size() - 1, static_cast<std::size_t>(p * values.size()));
    return values[index];
}
/// @brief 样本 CV（总体标准差 / 均值 × 100%）；少于 2 个样本返回 0。
double Cv(const std::vector<double>& values) {
    if (values.size() < 2) {
        return 0.0;
    }
    double sum = 0.0;
    for (const double value : values) {
        sum += value;
    }
    const double mean = sum / static_cast<double>(values.size());
    if (mean == 0.0) {
        return 0.0;
    }
    double squared = 0.0;
    for (const double value : values) {
        const double delta = value - mean;
        squared += delta * delta;
    }
    return std::sqrt(squared / static_cast<double>(values.size())) / mean * 100.0;
}
/// @brief 投递吞吐共享状态（lambda 只捕获指针，避免 std::function 堆分配）。
struct PostState {
    EventLoop* loop = nullptr;
    std::size_t events = 0;
    std::uint64_t executed = 0;
};
/// @brief 一轮：Post N 个回调（未 Run），再 Run 到全部执行完；返回 ns/event。
double RunPostRound(std::size_t events, std::uint64_t* bad) {
    auto created = EventLoop::Create();
    if (!created.ok()) {
        ++*bad;
        return 0.0;
    }
    auto loop = std::move(created.value());
    PostState state{loop.get(), events, 0};
    const auto start = Clock::now();
    for (std::size_t i = 0; i < events; ++i) {
        loop->Post([&state] {
            if (++state.executed == state.events) {
                state.loop->Stop();  // 最后一个回调关停，Run 在本 tick 后返回。
            }
        });
    }
    loop->Run();
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now() - start);
    g_sink = g_sink + state.executed;
    if (state.executed != events) {
        ++*bad;
    }
    return static_cast<double>(elapsed.count()) / static_cast<double>(events);
}

/// @brief 唤醒延迟共享状态（一轮只有一个在途回调，round 由主线程顺序置位）。
struct LatencyProbe {
    std::mutex mutex;
    std::condition_variable cv;
    std::size_t completed = 0;
    std::size_t round = 0;
    std::atomic<long long> posted_ns{0};
    std::vector<double> samples_us;
};

long long NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               Clock::now().time_since_epoch())
        .count();
}

/// @brief 一轮唤醒：主线程 sleep 200 µs 让 loop 进入 poll 后 Post，等待回调执行。
bool RunWakeupRound(EventLoop* loop, LatencyProbe* probe, std::size_t round) {
    std::this_thread::sleep_for(std::chrono::microseconds(200));
    probe->round = round;
    probe->posted_ns.store(NowNs(), std::memory_order_relaxed);
    loop->Post([probe] {
        const long long elapsed_ns =
            NowNs() - probe->posted_ns.load(std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(probe->mutex);
        probe->samples_us[probe->round] = static_cast<double>(elapsed_ns) / 1000.0;
        ++probe->completed;
        probe->cv.notify_one();
    });
    std::unique_lock<std::mutex> lock(probe->mutex);
    return probe->cv.wait_for(lock, std::chrono::seconds(5),
                              [probe, round] { return probe->completed > round; });
}

/// @brief 场景 2：runner 线程 Run，主线程逐轮 Post 并统计 p50/p99。
void BenchWakeupLatency(EventLoop* loop, std::size_t warmup, std::size_t rounds,
                        std::uint64_t* bad) {
    LatencyProbe probe;
    probe.samples_us.assign(warmup + rounds, 0.0);
    std::thread runner([loop] { loop->Run(); });
    std::size_t failed = 0;
    for (std::size_t r = 0; r < warmup + rounds; ++r) {
        if (!RunWakeupRound(loop, &probe, r)) {
            ++failed;
            break;
        }
    }
    loop->Stop();
    runner.join();
    *bad += failed;
    if (probe.completed != warmup + rounds) {
        std::printf("rd-cross-thread-wakeup  failed after %zu/%zu rounds  bad=%llu\n",
                    probe.completed, warmup + rounds,
                    static_cast<unsigned long long>(failed));
        return;
    }
    const std::vector<double> samples(probe.samples_us.begin() + warmup,
                                      probe.samples_us.end());
    std::printf("rd-cross-thread-wakeup  p50 %8.2f  p99 %8.2f  us  bad=0\n",
                Median(samples), Percentile(samples, 0.99));
    std::printf("  # n=%zu  min %.2f  CV %.1f%%\n", samples.size(), Min(samples),
                Cv(samples));
    std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
    const std::size_t events =
        argc > 1 ? static_cast<std::size_t>(std::strtoull(argv[1], nullptr, 10)) : 200000;
    const int reps = argc > 2 ? std::atoi(argv[2]) : 5;
    const std::size_t wake_rounds =
        argc > 3 ? static_cast<std::size_t>(std::strtoull(argv[3], nullptr, 10)) : 1000;
    if (events == 0 || reps <= 0 || wake_rounds == 0) {
        std::fprintf(stderr, "usage: %s [events=200000] [reps=5] [wake-rounds=1000]\n",
                     argv[0]);
        return 2;
    }
    std::printf("=== rd_net event-loop bench: events=%zu reps=%d wake_rounds=%zu ===\n",
                events, reps, wake_rounds);
    std::uint64_t bad = 0;
    std::uint64_t warmup_bad = 0;
    (void)RunPostRound(10000, &warmup_bad);  // 预热，不计入样本。
    std::vector<double> throughput;
    for (int r = 0; r < reps; ++r) {
        throughput.push_back(RunPostRound(events, &bad));
    }
    std::printf("rd-post-throughput  median %8.2f  min %8.2f  ns/event  bad=%llu\n",
                Median(throughput), Min(throughput),
                static_cast<unsigned long long>(bad));
    std::printf("  # samples ns/event:");
    for (const double value : throughput) {
        std::printf(" %.2f", value);
    }
    std::printf("  CV %.1f%% (n=%zu)\n", Cv(throughput), throughput.size());
    std::fflush(stdout);
    auto created = EventLoop::Create();
    if (!created.ok()) {
        std::printf("[汇总] EventLoop::Create 失败 bad=%llu\n",
                    static_cast<unsigned long long>(bad + 1));
        return 1;
    }
    auto loop = std::move(created.value());
    BenchWakeupLatency(loop.get(), 100, wake_rounds, &bad);
    std::printf("[汇总] bad=%llu\n", static_cast<unsigned long long>(bad));
    return bad == 0 ? 0 : 1;
}
