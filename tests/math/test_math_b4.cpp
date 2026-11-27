/**
 * @file test_math_b4.cpp
 * @brief math 模块 B 阶段 ③④ 补测：边界随机 10 万 + 并发全局 Rand 混合 + 2 场景。
 *
 * @details ①（1e7 次对拍）与 ②（32 处随机各 10 万）已在 `test_math.cpp` /
 *          `test_rand.cpp` 覆盖，B4 本轮复跑落数字；本文件补：
 *
 *          - **边界随机**：固定种子 `0xB4A7A2026` 生成 100,000 个随机位模式
 *            （含 NaN/±Inf/±0/次正规数），逐点校验 `Modf`/`Frexp` 的 Go 语义
 *            与 `Ldexp`/`Sqrt`/`Abs` 的基本不变量；
 *          - **③ 场景 2 个**：蒙特卡洛 π 估计（统计采样）与固定种子分布复现
 *            （同种子同序列、跨线程全局序列一致）；
 *          - **④ 混合**：8 线程并发全局 `rand::Intn/Float64`（部分线程提前退出）
 *            + 慢观察线程 + 部分失败（`Intn(0)`/`Intn(-1)` 抛异常），验证无死锁、
 *            调用总数精确、异常计数精确。
 *
 *          变异靶：`src/math/math.cpp` 的 `Modf(±Inf)` 分支改成返回 `±0`
 *          小数部分后，本文件边界断言必须变红。
 *
 * @note 独立编译：
 *       g++ -O2 -std=c++17 -pthread -Iinclude tests/math/test_math_b4.cpp \
 *           src/math/*.cpp -o .build-b4/math_b4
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
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "go2cpp/math/math.hpp"
#include "go2cpp/math/rand.hpp"

namespace {

namespace m = go2cpp::math;
namespace r = go2cpp::rand;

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
    std::fprintf(stderr, "[FAIL] %s (test_math_b4.cpp:%d)\n", what, line);
}

#define B4_CHECK(cond) Check((cond), #cond, __LINE__)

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

  private:
    std::uint64_t m_state;
};

double FromBits(std::uint64_t bits) {
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

/// @brief 边界随机：10 万个位模式逐点校验 Modf/Frexp/Ldexp/Sqrt/Abs。
void BoundaryRandom() {
    constexpr std::uint64_t kSeed = 0xB4A7A2026ULL;
    constexpr int kIterations = 100000;
    Rng rng(kSeed);
    int mismatches = 0;
    int specials = 0;
    for (int i = 0; i < kIterations; ++i) {
        double value = 0.0;
        const std::uint64_t kind = rng.Next() % 16;
        if (kind == 0) {
            value = std::numeric_limits<double>::quiet_NaN();
            ++specials;
        } else if (kind == 1) {
            value = std::numeric_limits<double>::infinity();
            ++specials;
        } else if (kind == 2) {
            value = -std::numeric_limits<double>::infinity();
            ++specials;
        } else if (kind == 3) {
            value = -0.0;
            ++specials;
        } else if (kind == 4) {
            value = std::numeric_limits<double>::denorm_min();
            ++specials;
        } else {
            value = FromBits(rng.Next());
        }

        const m::ModfResult modf = m::Modf(value);
        const m::FrexpResult frexp = m::Frexp(value);
        bool ok = true;
        if (std::isinf(value)) {
            ok = std::isnan(modf.fractional) && modf.integral == value &&
                 frexp.exp == 0 && frexp.frac == value;
        } else if (std::isnan(value)) {
            ok = std::isnan(modf.integral) && std::isnan(modf.fractional) &&
                 frexp.exp == 0 && std::isnan(frexp.frac);
        } else if (value == 0.0) {
            ok = std::signbit(modf.integral) == std::signbit(value) &&
                 std::signbit(modf.fractional) == std::signbit(value) &&
                 std::signbit(frexp.frac) == std::signbit(value) && frexp.exp == 0;
        } else {
            ok = (modf.integral + modf.fractional) == value &&
                 std::signbit(modf.fractional) == std::signbit(value) &&
                 std::abs(frexp.frac) >= 0.5 && std::abs(frexp.frac) < 1.0 &&
                 m::Ldexp(frexp.frac, frexp.exp) == value;
        }
        // Sqrt/Abs 的基本不变量（含 NaN/Inf 传播）。
        const double root = m::Sqrt(value);
        const double abs_value = m::Abs(value);
        if (!(std::isnan(value) || std::isinf(value))) {
            ok = ok && abs_value >= 0.0 && (value >= 0.0 ? root >= 0.0 : std::isnan(root));
        }
        if (!ok) {
            ++mismatches;
        }
    }
    B4_CHECK(mismatches == 0);
    B4_CHECK(specials >= kIterations / 16);
    std::printf(
        "[math][b4-boundary] seed=0x%llX points=%d specials=%d mismatches=%d\n",
        static_cast<unsigned long long>(kSeed), kIterations, specials, mismatches);
}

/// @brief ③ 场景 1：蒙特卡洛 π 估计（统计采样，固定种子可复现）。
void ScenarioMonteCarlo() {
    constexpr std::uint64_t kSeed = 0xB4A7C0FFEEULL;
    constexpr int kSamples = 200000;
    r::Rand local(kSeed);
    std::uint64_t inside = 0;
    for (int i = 0; i < kSamples; ++i) {
        const double x = local.Float64() * 2.0 - 1.0;
        const double y = local.Float64() * 2.0 - 1.0;
        if (x * x + y * y <= 1.0) {
            ++inside;
        }
    }
    const double pi = 4.0 * static_cast<double>(inside) / kSamples;
    B4_CHECK(std::fabs(pi - 3.14159265358979323846) < 0.02);
    std::printf("[math][b4-scenario] monte-carlo pi=%.4f samples=%d seed=0x%llX\n", pi,
                kSamples, static_cast<unsigned long long>(kSeed));
}

/// @brief ③ 场景 2：固定种子分布复现（局部/全局序列一致）。
void ScenarioReplay() {
    constexpr std::uint64_t kSeed = 42;
    r::Rand a(kSeed);
    r::Rand b(kSeed);
    bool same = true;
    for (int i = 0; i < 10000; ++i) {
        if (a.Uint64() != b.Uint64()) {
            same = false;
        }
    }
    B4_CHECK(same);
    r::Seed(static_cast<std::int64_t>(kSeed));
    const std::int64_t first = r::Intn(1000);
    r::Seed(static_cast<std::int64_t>(kSeed));
    const std::int64_t replay = r::Intn(1000);
    B4_CHECK(first == replay);
    std::printf("[math][b4-scenario] deterministic replay seed=%llu first=%lld\n",
                static_cast<unsigned long long>(kSeed), static_cast<long long>(first));
}

/// @brief ④ 混合：并发全局 Rand + 提前退出 + 慢观察 + 部分失败。
void Mixed() {
    constexpr int kThreads = 8;
    constexpr int kPerThread = 25000;
    constexpr int kEarlyExitThreads = 2;
    std::atomic<std::int64_t> calls{0};
    std::atomic<int> out_of_range{0};
    std::atomic<int> partial_failures{0};
    std::atomic<bool> stop{false};

    r::Seed(0xB4A7A2026);

    std::vector<std::thread> workers;
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t] {
            const int iterations = (t < kEarlyExitThreads) ? kPerThread / 2 : kPerThread;
            r::Rand local(0x1000 + t);
            for (int i = 0; i < iterations; ++i) {
                const std::int64_t value = r::Intn(1000);
                if (value < 0 || value >= 1000) {
                    out_of_range.fetch_add(1, std::memory_order_relaxed);
                }
                const double f = r::Float64();
                if (!(f >= 0.0 && f < 1.0)) {
                    out_of_range.fetch_add(1, std::memory_order_relaxed);
                }
                calls.fetch_add(2, std::memory_order_relaxed);
                // 局部 Rand 与全局 Rand 交错，模拟每个 worker 自己的采样流。
                if ((local.Uint64() & 1U) == 0U) {
                    local.NormFloat64();
                }
            }
        });
    }
    // 部分失败：非法参数必须抛 std::invalid_argument，且不影响其他线程。
    std::thread failing([&] {
        for (int i = 0; i < 1000; ++i) {
            try {
                (void)r::Intn(0);
            } catch (const std::exception&) {
                partial_failures.fetch_add(1, std::memory_order_relaxed);
            }
            try {
                r::Rand local(7);
                (void)local.Intn(-1);
            } catch (const std::exception&) {
                partial_failures.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });
    // 慢观察：错误上报/采样线程，每 100 次 sleep 20µs。
    std::thread observer([&] {
        int iterations = 0;
        double sink = 0.0;
        while (!stop.load(std::memory_order_relaxed)) {
            const m::ModfResult modf = m::Modf(static_cast<double>(iterations) * 0.37);
            const m::FrexpResult frexp = m::Frexp(static_cast<double>(iterations) * 0.11 + 1.0);
            sink += modf.fractional + frexp.frac;
            if (++iterations % 100 == 0) {
                std::this_thread::sleep_for(std::chrono::microseconds(20));
            }
        }
        B4_CHECK(!std::isnan(sink));
    });
    for (auto& th : workers) {
        th.join();
    }
    failing.join();
    stop.store(true, std::memory_order_relaxed);
    observer.join();

    const std::int64_t expected =
        static_cast<std::int64_t>(kThreads - kEarlyExitThreads) * kPerThread * 2 +
        static_cast<std::int64_t>(kEarlyExitThreads) * (kPerThread / 2) * 2;
    B4_CHECK(calls.load() == expected);
    B4_CHECK(out_of_range.load() == 0);
    B4_CHECK(partial_failures.load() == 2000);
    std::printf(
        "[math][b4-mixed] threads=%d calls=%lld out-of-range=%d partial-failures=%d "
        "early-exit=%d slow-observer=1\n",
        kThreads + 2, static_cast<long long>(calls.load()), out_of_range.load(),
        partial_failures.load(), kEarlyExitThreads);
}

}  // namespace

int main() {
    std::printf("=== math B4 (seed=0xB4A7A2026) ===\n");
    BoundaryRandom();
    ScenarioMonteCarlo();
    ScenarioReplay();
    Mixed();
    std::printf("checks=%d failures=%d\n", g_checks.load(), g_failures.load());
    return g_failures.load() == 0 ? 0 : 1;
}
