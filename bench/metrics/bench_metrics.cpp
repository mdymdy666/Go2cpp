/**
 * @file bench_metrics.cpp
 * @brief metrics 热路径基准：counter 单次 inc、histogram 单条/批量、导出吞吐。
 *
 * 独立编译（不走 cmake）：
 *   g++ -O3 -std=c++17 -DNDEBUG -pthread -Iinclude bench/metrics/bench_metrics.cpp \
 *       src/metrics/metrics.cpp -o /tmp/met9/bench
 *
 * 用法：
 *   taskset -c 2 ./bench counter [iters]   # 默认 1e7，单线程 Counter::Inc
 *   taskset -c 2 ./bench hist [iters]      # 默认 1e6，单条 vs 批量(64)
 *   taskset -c 2 ./bench render [series]   # 默认 1000 序列，2000 次 RenderTo
 *
 * 每次运行只输出一行，便于 shell 循环 5 轮取中位（报告 §⑤ 的 5 轮 CV）。
 *
 * @author go2cpp contributors
 * @date 2026-11-29
 * @copyright MIT License
 */

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "go2cpp/metrics/metrics.hpp"

namespace {

using go2cpp::metrics::Counter;
using go2cpp::metrics::Histogram;
using go2cpp::metrics::Registry;

double NowNs() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double, std::nano>(
               clock::now().time_since_epoch())
        .count();
}

std::size_t Arg(std::size_t fallback, int argc, char** argv, int index) {
    if (argc <= index) {
        return fallback;
    }
    return static_cast<std::size_t>(std::strtoull(argv[index], nullptr, 10));
}

int BenchCounter(std::size_t iters) {
    Registry registry;
    Counter& c = registry.GetCounter("bench_total", "help");
    double best = 1e18;
    for (int round = 0; round < 5; ++round) {
        const double t0 = NowNs();
        for (std::size_t i = 0; i < iters; ++i) {
            c.Inc();
        }
        const double elapsed = NowNs() - t0;
        best = elapsed < best ? elapsed : best;
        std::printf("counter round=%d ns_per_inc=%.4f", round + 1,
                    elapsed / static_cast<double>(iters));
        std::printf(" mops=%.2f\n", static_cast<double>(iters) / elapsed * 1e3);
    }
    std::printf("counter best_ns_per_inc=%.4f value=%llu checks=%d\n",
                best / static_cast<double>(iters),
                static_cast<unsigned long long>(c.Value()),
                c.Value() == iters * 5 ? 0 : 1);
    return c.Value() == iters * 5 ? 0 : 1;
}

int BenchHist(std::size_t iters) {
    Registry registry;
    Histogram& single = registry.GetHistogram("bench_single", "help");
    Histogram& batch = registry.GetHistogram("bench_batch", "help");
    std::vector<double> values(iters);
    for (std::size_t i = 0; i < iters; ++i) {
        values[i] = static_cast<double>((i * 2654435761u) % 100000) * 0.001;
    }
    const double t0 = NowNs();
    for (double v : values) {
        single.Observe(v);
    }
    const double t1 = NowNs();
    constexpr std::size_t kChunk = 64;
    for (std::size_t off = 0; off < iters; off += kChunk) {
        const std::size_t n = iters - off < kChunk ? iters - off : kChunk;
        batch.ObserveBatch(values.data() + off, n);
    }
    const double t2 = NowNs();
    const double per_single = (t1 - t0) / static_cast<double>(iters);
    const double per_batch = (t2 - t1) / static_cast<double>(iters);
    std::printf("hist single_ns=%.4f batch64_ns=%.4f ratio=%.3f", per_single,
                per_batch, per_single / per_batch);
    std::printf(" count_ok=%d buckets_ok=%d\n", single.Count() == iters &&
                                                    batch.Count() == iters,
                single.CumulativeBucketCounts() ==
                        batch.CumulativeBucketCounts()
                    ? 1
                    : 0);
    return 0;
}

int BenchRender(std::size_t series) {
    Registry registry;
    for (std::size_t i = 0; i < series; ++i) {
        registry.GetCounter("bench_c" + std::to_string(i), "help").Add(i);
        registry.GetGauge("bench_g" + std::to_string(i), "help")
            .Set(static_cast<double>(i) * 0.5);
    }
    std::string buf;
    registry.RenderTo(buf);
    constexpr int kRenders = 2000;
    const double t0 = NowNs();
    for (int i = 0; i < kRenders; ++i) {
        registry.RenderTo(buf);
    }
    const double elapsed = NowNs() - t0;
    const double per_series = elapsed / (static_cast<double>(kRenders) *
                                         static_cast<double>(series * 2));
    const double mb_per_s = static_cast<double>(buf.size()) * kRenders /
                            elapsed * 1e3;
    std::printf("render series=%zu ns_per_series=%.4f mbps=%.2f bytes=%zu\n",
                series * 2, per_series, mb_per_s, buf.size());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: bench counter|hist|render [iters]\n");
        return 2;
    }
    if (std::strcmp(argv[1], "counter") == 0) {
        return BenchCounter(Arg(10000000, argc, argv, 2));
    }
    if (std::strcmp(argv[1], "hist") == 0) {
        return BenchHist(Arg(1000000, argc, argv, 2));
    }
    if (std::strcmp(argv[1], "render") == 0) {
        return BenchRender(Arg(1000, argc, argv, 2));
    }
    std::printf("unknown mode\n");
    return 2;
}
