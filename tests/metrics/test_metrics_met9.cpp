/**
 * @file test_metrics_met9.cpp
 * @brief metrics 九阶段重滚：批量观测等价、1e6 吞吐、10 万固定种子、4 场景、混合并发。
 *
 * @details 独立编译（不改 cmake/**）：
 *   g++ -O2 -std=c++17 -pthread -Iinclude tests/metrics/test_metrics_met9.cpp \
 *       src/metrics/metrics.cpp -o /tmp/met9/met9 && /tmp/met9/met9
 *
 * 覆盖：
 *   ① `ObserveBatch` 与逐条 `Observe` 的 Count/Sum/桶/Quantile 等价（含 NaN/±Inf）
 *   ② 1e6 批量 vs 1e6 逐条吞吐（ns/样本）
 *   ③ 10 万固定种子 `0x9E75C0DE2026` 随机样本，批量/逐条桶计数逐位相等 + 复现性
 *   ④ 4 场景：文本暴露 / 1000 序列高基数 / Registry 重启清零 / 8 线程 1e6 + 并发 Render
 *   ⑤ 混合：4 线程批量观测 1e6 + 抓取线程并发 Render，Count 与桶累计精确
 *
 * @author go2cpp contributors
 * @date 2026-11-29
 * @copyright MIT License
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <limits>
#include <stdexcept>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "go2cpp/metrics/metrics.hpp"

namespace {

using go2cpp::metrics::Counter;
using go2cpp::metrics::Histogram;
using go2cpp::metrics::Registry;

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            ++g_failures;                                                 \
            std::printf("[met9] FAIL %s:%d: %s\n", __FILE__, __LINE__,    \
                        #cond);                                           \
        }                                                                 \
    } while (false)

double NowNs() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double, std::nano>(
               clock::now().time_since_epoch())
        .count();
}

std::vector<std::uint64_t> Cum(const Histogram& h) {
    return h.CumulativeBucketCounts();
}

bool SameBuckets(const std::vector<std::uint64_t>& a,
                 const std::vector<std::uint64_t>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

bool Near(double a, double b, double rel) {
    const double scale = std::fmax(1.0, std::fmax(std::fabs(a), std::fabs(b)));
    return std::fabs(a - b) <= rel * scale;
}

/// ① 批量 vs 逐条等价（有限值 + NaN + ±Inf + 超上界值）。
void TestBatchEquivalence() {
    Registry registry;
    Histogram& single = registry.GetHistogram("req_single", "help");
    Histogram& batch = registry.GetHistogram("req_batch", "help");
    std::vector<double> values;
    for (int i = 0; i < 1000; ++i) {
        values.push_back(static_cast<double>(i) * 0.0137);
    }
    values.push_back(-1.0);
    values.push_back(1e12);
    values.push_back(std::numeric_limits<double>::quiet_NaN());
    values.push_back(std::numeric_limits<double>::infinity());
    values.push_back(-std::numeric_limits<double>::infinity());
    for (double v : values) {
        single.Observe(v);
    }
    batch.ObserveBatch(values.data(), values.size());
    const std::size_t finite =
        values.size() - 1;  // NaN 不计入 Count，其余（含 ±Inf）计入
    CHECK(batch.Count() == finite);
    CHECK(single.Count() == batch.Count());
    CHECK(SameBuckets(Cum(single), Cum(batch)));
    CHECK(Near(single.Sum(), batch.Sum(), 1e-12));
    CHECK(Near(single.Quantile(0.5), batch.Quantile(0.5), 1e-12));
    CHECK(Near(single.Quantile(0.99), batch.Quantile(0.99), 1e-12));
    CHECK(single.DroppedNonFinite() == 2);
    CHECK(batch.DroppedNonFinite() == 2);

    /// 空批与 nullptr 契约。
    batch.ObserveBatch(nullptr, 0);
    CHECK(batch.Count() == finite);
    bool threw = false;
    try {
        batch.ObserveBatch(nullptr, 3);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

/// ② 1e6 吞吐：批量（64 一块）vs 逐条。
void TestThroughput() {
    Registry registry;
    Histogram& single = registry.GetHistogram("t_single", "help");
    Histogram& batch = registry.GetHistogram("t_batch", "help");
    constexpr std::size_t kTotal = 1000000;
    std::vector<double> values(kTotal);
    for (std::size_t i = 0; i < kTotal; ++i) {
        values[i] = static_cast<double>((i * 2654435761u) % 100000) * 0.001;
    }
    const double t0 = NowNs();
    for (double v : values) {
        single.Observe(v);
    }
    const double t1 = NowNs();
    constexpr std::size_t kChunk = 64;
    for (std::size_t off = 0; off < kTotal; off += kChunk) {
        batch.ObserveBatch(values.data() + off,
                           std::min(kChunk, kTotal - off));
    }
    const double t2 = NowNs();
    const double per_single = (t1 - t0) / static_cast<double>(kTotal);
    const double per_batch = (t2 - t1) / static_cast<double>(kTotal);
    std::printf(
        "[met9] 1e6 observe: single=%.3f ns/op batch(64)=%.3f ns/op ratio=%.2fx\n",
        per_single, per_batch, per_single / per_batch);
    CHECK(single.Count() == kTotal);
    CHECK(batch.Count() == kTotal);
    CHECK(SameBuckets(Cum(single), Cum(batch)));
    CHECK(per_batch < per_single);
}

/// ③ 10 万固定种子随机：批量/逐条逐桶相等 + 同种子可复现。
void TestRandom100k() {
    constexpr std::uint64_t kSeed = 0x9E75C0DE2026ULL;
    constexpr std::size_t kOps = 100000;
    std::mt19937_64 rng(kSeed);
    std::lognormal_distribution<double> dist(2.0, 1.1);
    std::vector<double> values(kOps);
    for (std::size_t i = 0; i < kOps; ++i) {
        values[i] = dist(rng);
    }
    Registry r1;
    Histogram& s = r1.GetHistogram("rnd_single", "help");
    Histogram& b = r1.GetHistogram("rnd_batch", "help");
    for (double v : values) {
        s.Observe(v);
    }
    b.ObserveBatch(values.data(), values.size());
    CHECK(s.Count() == kOps);
    CHECK(b.Count() == kOps);
    const auto c1 = Cum(s);
    const auto c2 = Cum(b);
    CHECK(c1.size() == c2.size());
    CHECK(SameBuckets(c1, c2));
    CHECK(c1.back() == kOps);
    CHECK(Near(s.Sum(), b.Sum(), 1e-12));

    /// 同种子重跑：桶快照逐位相同（无隐藏状态）。
    Registry r2;
    Histogram& b2 = r2.GetHistogram("rnd_batch2", "help");
    b2.ObserveBatch(values.data(), values.size());
    CHECK(SameBuckets(c2, Cum(b2)));
    std::printf("[met9] l3 seed=0x%llX ops=%zu buckets=%zu count=%llu\n",
                static_cast<unsigned long long>(kSeed), kOps, c2.size(),
                static_cast<unsigned long long>(b.Count()));
}

/// ④ 场景：文本暴露 / 1000 序列 / 重启清零 / 8 线程 1e6 + 并发 Render。
void TestScenarios() {
    /// S1 文本暴露可解析。
    {
        Registry registry;
        Counter& c = registry.GetCounter("http_requests_total", "help");
        c.Add(3);
        Histogram& h = registry.GetHistogram("http_latency_seconds", "help");
        h.Observe(0.004);
        h.Observe(0.2);
        const std::string text = registry.Render();
        CHECK(text.find("# HELP http_requests_total") != std::string::npos);
        CHECK(text.find("# TYPE http_latency_seconds histogram") !=
              std::string::npos);
        CHECK(text.find("http_latency_seconds_bucket{le=\"0.005\"} 1") !=
              std::string::npos);
        CHECK(text.find("http_latency_seconds_count 2") != std::string::npos);
        CHECK(text.find("http_requests_total 3") != std::string::npos);
    }
    /// S2 1000 序列高基数导出。
    {
        Registry registry;
        Counter& root = registry.GetCounter("evt_total", "help",
                                                   {"worker", "shard"});
        for (int w = 0; w < 10; ++w) {
            for (int sd = 0; sd < 100; ++sd) {
                root.With({std::to_string(w), std::to_string(sd)}).Add(1);
            }
        }
        const std::string text = registry.Render();
        std::size_t lines = 0;
        for (char ch : text) {
            if (ch == '\n') {
                ++lines;
            }
        }
        CHECK(root.SeriesCount() == 1000);
        CHECK(lines == 1002);  // HELP + TYPE + 1000 样本
    }
    /// S3 Registry 重启：新对象从 0 开始。
    {
        Registry fresh;
        Counter& c = fresh.GetCounter("restart_total", "help");
        CHECK(c.Value() == 0);
        c.Inc();
        CHECK(c.Value() == 1);
    }
    /// S4 8 线程 × 125k = 1e6，同时 4 线程并发 Render。
    {
        Registry registry;
        Counter& c = registry.GetCounter("concurrent_total", "help");
        std::atomic<bool> stop{false};
        std::atomic<int> renders{0};
        std::vector<std::thread> readers;
        for (int i = 0; i < 4; ++i) {
            readers.emplace_back([&] {
                while (!stop.load(std::memory_order_relaxed)) {
                    const std::string text = registry.Render();
                    if (!text.empty()) {
                        renders.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
        }
        std::vector<std::thread> writers;
        for (int i = 0; i < 8; ++i) {
            writers.emplace_back([&c] {
                for (int k = 0; k < 125000; ++k) {
                    c.Inc();
                }
            });
        }
        for (auto& th : writers) {
            th.join();
        }
        stop.store(true);
        for (auto& th : readers) {
            th.join();
        }
        CHECK(c.Value() == 1000000);
        CHECK(renders.load() > 0);
        std::printf("[met9] s4 concurrent: counter=%llu renders=%d\n",
                    static_cast<unsigned long long>(c.Value()),
                    renders.load());
    }
}

/// ⑤ 混合：4 线程批量观测共 1e6 + 抓取线程并发 Render。
void TestMixed() {
    Registry registry;
    Histogram& h = registry.GetHistogram("mixed_latency_seconds", "help");
    constexpr int kThreads = 4;
    constexpr int kPerThread = 250000;
    constexpr int kChunk = 100;
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> scrapes{0};
    std::thread scraper([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            const std::string text = registry.Render();
            if (!text.empty()) {
                scrapes.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });
    std::vector<std::thread> writers;
    for (int t = 0; t < kThreads; ++t) {
        writers.emplace_back([&h, t] {
            std::vector<double> buf(kChunk);
            for (int i = 0; i < kPerThread / kChunk; ++i) {
                for (int k = 0; k < kChunk; ++k) {
                    buf[k] = 0.001 * static_cast<double>(
                                        (i * kChunk + k + t) % 9973) +
                             0.0005;
                }
                h.ObserveBatch(buf.data(), buf.size());
            }
        });
    }
    for (auto& th : writers) {
        th.join();
    }
    stop.store(true);
    scraper.join();
    CHECK(h.Count() == static_cast<std::uint64_t>(kThreads) * kPerThread);
    const auto cum = Cum(h);
    CHECK(cum.back() == h.Count());
    CHECK(scrapes.load() > 0);
    std::printf("[met9] mixed: count=%llu scrapes=%llu\n",
                static_cast<unsigned long long>(h.Count()),
                static_cast<unsigned long long>(scrapes.load()));
}

}  // namespace

int main() {
    TestBatchEquivalence();
    TestThroughput();
    TestRandom100k();
    TestScenarios();
    TestMixed();
    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
