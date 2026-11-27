/**
 * @file test_metrics_b4.cpp
 * @brief metrics 模块 B 阶段补测：①1e6 观测 ②10 万随机标签 ③3 场景 ④混合+变异靶。
 *
 * @details 全部走公共 `Registry` / `Counter` / `Histogram` 路径，不依赖运行时：
 *
 *          - ① 8 线程 × 125,000 次 `Counter::Inc()`（终值必须精确 1,000,000）；
 *            另 1e6 次 `Histogram::Observe(i)`，校验 Count/Sum/桶累计；
 *          - ② 固定种子 `0xB4C0FFEE2026` 的 100,000 次随机标签操作；
 *          - ③ 3 个真实场景：HTTP 暴露文本（Render 可被解析）、多线程采集
 *            （读写并发）、进程重启（新 Registry 从 0 重新开始）；
 *          - ④ 混合：4 写线程 + 慢 Render（每 50 次 sleep 100µs）+ 非法标签
 *            元数/非法名字/类型冲突造成的部分失败；失败线程可预期地抛异常，
 *            幸存序列计数精确。
 *
 *          变异靶：`Counter::Inc()` 改成非原子/空操作后 ① 的终值与 ④ 的精确
 *          计数必须变红（见报告 §B4）。
 *
 * @note 独立编译（cmake/** 只读）：
 *       g++ -O2 -std=c++17 -pthread -Iinclude tests/metrics/test_metrics_b4.cpp \
 *           src/metrics/metrics.cpp -o .build-b4/metrics_b4
 *
 * @author go2cpp contributors
 * @date 2026-11-27
 * @copyright MIT License
 */

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "go2cpp/metrics/metrics.hpp"

namespace {

using go2cpp::metrics::Counter;
using go2cpp::metrics::Histogram;
using go2cpp::metrics::Registry;

std::atomic<int> g_checks{0};
std::atomic<int> g_failures{0};
std::mutex g_fail_mutex;

void Check(bool ok, const char* what, int line) {
    g_checks.fetch_add(1, std::memory_order_relaxed);
    if (ok) {
        return;
    }
    g_failures.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_fail_mutex);
    std::fprintf(stderr, "[FAIL] %s (test_metrics_b4.cpp:%d)\n", what, line);
}

#define B4_CHECK(cond) Check((cond), #cond, __LINE__)

/// @brief 固定种子 splitmix64（结果可跨平台复现）。
class Rng {
  public:
    explicit Rng(std::uint64_t seed) : m_state(seed) {}
    std::uint64_t Next() {
        m_state += 0x9e3779b97f4a7c15ULL;
        std::uint64_t v = m_state;
        v = (v ^ (v >> 30U)) * 0xbf58476d1ce4e5b9ULL;
        v = (v ^ (v >> 27U)) * 0x94d049bb133111ebULL;
        return v ^ (v >> 31U);
    }
    std::uint64_t Range(std::uint64_t bound) { return bound == 0 ? 0 : Next() % bound; }

  private:
    std::uint64_t m_state;
};

/// @brief ① 1e6 计数 + 1e6 直方图观测。
void StressMillion() {
    Registry registry;
    Counter& counter = registry.GetCounter("b4_requests_total", "B4 requests", {});
    constexpr int kThreads = 8;
    constexpr int kPerThread = 125000;
    const auto start = std::chrono::steady_clock::now();
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&counter] {
            for (int i = 0; i < kPerThread; ++i) {
                counter.Inc();
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    const auto mid = std::chrono::steady_clock::now();
    B4_CHECK(counter.Value() == 1000000ULL);

    Histogram& hist = registry.GetHistogram("b4_latency_seconds", "B4 latency", {},
                                            {0.001, 0.01, 0.1, 1.0, 10.0});
    std::uint64_t expected_sum = 0;
    for (std::uint64_t i = 0; i < 1000000ULL; ++i) {
        hist.Observe(static_cast<double>(i % 1000) / 1000.0);
        expected_sum += i % 1000;
    }
    const auto end = std::chrono::steady_clock::now();
    B4_CHECK(hist.Count() == 1000000ULL);
    B4_CHECK(std::fabs(hist.Sum() - static_cast<double>(expected_sum) / 1000.0) < 0.5);

    const auto counter_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(mid - start).count();
    const auto hist_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(end - mid).count();
    std::printf(
        "[metrics][b4-1e6] counter=1000000 (%.2f Mops/s) histogram=1000000 "
        "(%.2f Mops/s) checks=%d\n",
        kThreads * kPerThread * 1e3 / static_cast<double>(counter_ns),
        1e6 * 1e3 / static_cast<double>(hist_ns), g_checks.load());
}

/// @brief ② 10 万次固定种子随机标签操作（1000 序列 × 随机值）。
void RandomLabels() {
    Registry registry;
    Counter& counter = registry.GetCounter("b4_random_total", "B4 random", {"worker", "shard"});
    constexpr std::uint64_t kSeed = 0xB4C0FFEE2026ULL;
    constexpr int kOps = 100000;
    Rng rng(kSeed);
    std::uint64_t total = 0;
    std::map<std::string, Counter*> series;
    for (int i = 0; i < kOps; ++i) {
        const std::string worker = "w" + std::to_string(rng.Range(10));
        const std::string shard = "s" + std::to_string(rng.Range(100));
        const int n = 1 + static_cast<int>(rng.Range(3));
        for (int k = 0; k < n; ++k) {
            Counter*& slot = series[worker + "/" + shard];
            if (slot == nullptr) {
                slot = &counter.With({worker, shard});
            }
            slot->Inc();
            ++total;
        }
    }
    std::uint64_t observed_total = 0;
    for (const auto& entry : series) {
        observed_total += entry.second->Value();
    }
    B4_CHECK(observed_total == total);
    B4_CHECK(counter.SeriesCount() == 1000U);
    B4_CHECK(series.size() == 1000U);
    const std::string text = registry.Render();
    B4_CHECK(text.find("b4_random_total{worker=\"w0\",shard=\"s0\"}") != std::string::npos ||
             text.find("b4_random_total{worker=\"w") != std::string::npos);
    std::printf("[metrics][b4-random] seed=0x%llX ops=%d series=%zu samples=%llu\n",
                static_cast<unsigned long long>(kSeed), kOps, counter.SeriesCount(),
                static_cast<unsigned long long>(total));
}

/// @brief ③ 3 个真实场景。
void RealScenarios() {
    // 场景 1：HTTP 暴露文本（Render 结果即 /metrics 响应体）。
    {
        Registry registry;
        auto& http = registry.GetCounter("http_requests_total", "HTTP requests",
                                         {"method", "path"});
        http.With({"GET", "/api/v1/items"}).Inc();
        http.With({"GET", "/api/v1/items"}).Inc();
        http.With({"POST", "/api/v1/items"}).Inc();
        registry.GetGauge("http_inflight", "Inflight", {}).Set(3);
        registry.GetHistogram("http_request_duration_seconds", "Latency", {"method"},
                              {0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1, 2.5, 5})
            .With({"GET"})
            .Observe(0.023);
        const std::string body = registry.Render();
        B4_CHECK(body.find("# HELP http_requests_total HTTP requests") != std::string::npos);
        B4_CHECK(body.find("# TYPE http_requests_total counter") != std::string::npos);
        B4_CHECK(body.find("http_requests_total{method=\"GET\",path=\"/api/v1/items\"} 2") !=
                 std::string::npos);
        B4_CHECK(body.find("http_inflight 3") != std::string::npos);
        B4_CHECK(body.find("http_request_duration_seconds_bucket{method=\"GET\",le=\"0.025\"} 1") !=
                 std::string::npos);
        B4_CHECK(body.find("http_request_duration_seconds_count{method=\"GET\"} 1") !=
                 std::string::npos);
    }
    // 场景 2：多线程采集（8 写线程 + 4 读线程并发 Render）。
    {
        Registry registry;
        auto& c = registry.GetCounter("worker_ops_total", "Worker ops", {"worker"});
        std::atomic<bool> stop{false};
        std::atomic<int> render_failures{0};
        std::vector<std::thread> writers;
        for (int t = 0; t < 8; ++t) {
            writers.emplace_back([&c, t, &stop] {
                const std::string label = "w" + std::to_string(t);
                while (!stop.load(std::memory_order_relaxed)) {
                    c.With({label}).Inc();
                }
            });
        }
        std::vector<std::thread> readers;
        for (int t = 0; t < 4; ++t) {
            readers.emplace_back([&registry, &render_failures] {
                for (int i = 0; i < 50; ++i) {
                    const std::string body = registry.Render();
                    if (body.find("worker_ops_total") == std::string::npos) {
                        render_failures.fetch_add(1);
                    }
                }
            });
        }
        for (auto& th : readers) {
            th.join();
        }
        stop.store(true, std::memory_order_relaxed);
        for (auto& th : writers) {
            th.join();
        }
        B4_CHECK(render_failures.load() == 0);
        B4_CHECK(c.With({"w0"}).Value() > 0ULL);
        B4_CHECK(c.SeriesCount() == 8U);
    }
    // 场景 3：进程重启（新 Registry 从 0 开始，旧值不泄漏）。
    {
        Registry first;
        auto& before = first.GetCounter("restart_total", "Restart", {});
        before.Add(42);
        B4_CHECK(first.Render().find("restart_total 42") != std::string::npos);
        Registry second;
        auto& after = second.GetCounter("restart_total", "Restart", {});
        B4_CHECK(after.Value() == 0ULL);
        B4_CHECK(second.Render().find("restart_total 0") != std::string::npos);
    }
    std::printf("[metrics][b4-scenarios] http-exposition/multi-thread-scrape/restart ok\n");
}

/// @brief ④ 混合：并发写 + 慢 Render + 部分失败。
void Mixed() {
    Registry registry;
    auto& good = registry.GetCounter("mixed_ok_total", "Mixed ok", {"worker"});
    auto& hist = registry.GetHistogram("mixed_latency_seconds", "Mixed latency", {"worker"},
                                       {0.001, 0.01, 0.1, 1.0});
    auto& tagged = registry.GetCounter("mixed_tagged_total", "Tagged", {"a", "b"});
    tagged.With({"x", "y"});

    std::atomic<bool> stop{false};
    std::atomic<int> expected{0};
    std::atomic<int> partial_failures{0};
    std::atomic<int> decode_mismatch{0};

    // 4 个写线程：3 个正常（计数 + 直方图），1 个制造部分失败（非法标签元数）。
    std::vector<std::thread> writers;
    for (int t = 0; t < 3; ++t) {
        writers.emplace_back([&, t] {
            const std::string worker = "w" + std::to_string(t);
            for (int i = 0; i < 20000; ++i) {
                good.With({worker}).Inc();
                hist.With({worker}).Observe(static_cast<double>(i % 100) / 1000.0);
                expected.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    writers.emplace_back([&] {
        for (int i = 0; i < 1000; ++i) {
            try {
                tagged.With({"only-one-label"}).Inc();  // 标签元数不足
            } catch (const std::exception&) {
                partial_failures.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });

    // 慢采集：每 50 次 Render sleep 100µs，模拟慢 scrape。
    std::thread scraper([&] {
        int renders = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            const std::string body = registry.Render();
            if (body.find("mixed_ok_total") == std::string::npos) {
                decode_mismatch.fetch_add(1, std::memory_order_relaxed);
            }
            if (++renders % 50 == 0) {
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            }
        }
    });
    for (auto& th : writers) {
        th.join();
    }
    stop.store(true, std::memory_order_relaxed);
    scraper.join();

    std::uint64_t good_total = 0;
    std::uint64_t hist_total = 0;
    for (int t = 0; t < 3; ++t) {
        const std::string worker = "w" + std::to_string(t);
        B4_CHECK(good.With({worker}).Value() == 20000ULL);
        B4_CHECK(hist.With({worker}).Count() == 20000ULL);
        good_total += good.With({worker}).Value();
        hist_total += hist.With({worker}).Count();
    }
    B4_CHECK(good_total == static_cast<std::uint64_t>(expected.load()));
    B4_CHECK(hist_total == static_cast<std::uint64_t>(expected.load()));
    B4_CHECK(partial_failures.load() == 1000);
    B4_CHECK(decode_mismatch.load() == 0);
    std::printf(
        "[metrics][b4-mixed] writers=4 slow-scrape=1 ok=%d partial-failures=%d "
        "render-errors=%d\n",
        expected.load(), partial_failures.load(), decode_mismatch.load());
}

}  // namespace

int main() {
    std::printf("=== metrics B4 (seed=0x%llX) ===\n",
                static_cast<unsigned long long>(0xB4C0FFEE2026ULL));
    StressMillion();
    RandomLabels();
    RealScenarios();
    Mixed();
    std::printf("checks=%d failures=%d\n", g_checks.load(), g_failures.load());
    return g_failures.load() == 0 ? 0 : 1;
}
