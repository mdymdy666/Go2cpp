/**
 * @file bench_math.cpp
 * @brief `go2cpp::math` 一元函数压测（P0 口径：1 轮预热 + 5 轮中位 + CV/p50/p99）。
 *
 * 背景（docs/reports/t3/bench-methodology.md §⑤/§⑥）：
 *   - `tests/math/test_math.cpp` 的 `[bench]` 段是**单次计时**、无预热，
 *     与同文件 `[bench2]` 的「5 轮中位 + CV」口径不一致；
 *   - 该文件属于 math 模块所有，本任务文件所有权只覆盖 `tests/bench/**`，
 *     因此在这里提供同函数、同输入分布的 P0 口径基准，供 05-PERF 复跑引用。
 *
 * 口径：
 *   - 输入：4096 个随机 double（固定种子 0xC0FFEE，可复现），
 *     sqrt ∈ [0.25,4)、exp ∈ [-5,5)、log ∈ [0.001,1000)；
 *   - 每项 1000 万次（与 test_math `[bench]` 相同），1 轮预热不计入统计；
 *   - 5 轮实测，报告 median / CV / p50 / p99（n=5 时 p99=最大轮，注明上界）；
 *   - 累加器用普通 double，整轮结束写一次 `volatile` sink；旧 `[bench]`
 *     每迭代写一次 volatile，实测会给约 1ns/op 的固定开销，本基准不继承它。
 *
 * 运行：`bench_math`（无参数）；CMake 未注册，构建命令见
 * `tests/bench/run_bench_suite.sh` 的 `build` 分支或 05-PERF §7。
 */
#include "go2cpp/math/math.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <random>
#include <vector>

namespace m = go2cpp::math;

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kInputs = 4096;
constexpr std::size_t kIterations = 10000000;
constexpr int kWarmupRounds = 1;
constexpr int kMeasuredRounds = 5;

/// @brief 5 轮 ns/op 样本的汇总统计。
struct Stats final {
    double median_ns = 0.0;
    double cv_pct = 0.0;
    double p50_ns = 0.0;
    double p99_ns = 0.0;
};

/**
 * @brief 计算 median/CV/p50/p99。
 * @param samples [in] 每轮一个 ns/op 样本（本基准 5 个）。
 * @return 统计量；空输入全 0，调用方判无效。
 * @details CV = 总体标准差/均值；p99 用最近秩 ceil(0.99*n)，n=5 即最大轮。
 */
Stats Summarize(std::vector<double> samples) {
    Stats stats;
    if (samples.empty()) {
        return stats;
    }
    std::sort(samples.begin(), samples.end());
    const std::size_t n = samples.size();
    stats.median_ns =
        (n % 2 == 1) ? samples[n / 2] : 0.5 * (samples[n / 2 - 1] + samples[n / 2]);
    stats.p50_ns = stats.median_ns;
    std::size_t rank = static_cast<std::size_t>(std::ceil(0.99 * static_cast<double>(n)));
    rank = std::max<std::size_t>(std::size_t{1}, std::min(rank, n));
    stats.p99_ns = samples[rank - 1];
    double sum = 0.0;
    for (double sample : samples) {
        sum += sample;
    }
    const double mean = sum / static_cast<double>(n);
    double variance = 0.0;
    for (double sample : samples) {
        const double delta = sample - mean;
        variance += delta * delta;
    }
    variance /= static_cast<double>(n);
    stats.cv_pct = mean > 0.0 ? std::sqrt(variance) / mean * 100.0 : 0.0;
    return stats;
}

/// @brief 一元被测函数条目：名字 + 输入区间 + 函数指针。
struct UnaryCase final {
    const char* name;
    double low;
    double high;
    double (*fn)(double);
};

/**
 * @brief 对一个一元函数做「预热 + 5 轮」计时。
 * @param item [in] 被测函数与输入区间；fn 非空，high > low。
 * @param values [in] 预先随机生成、长度为 kInputs 的输入（2 的幂，掩码取下标）。
 * @return 0 表示数值有效；1 表示出现非正耗时，调用方应让进程返回非零。
 * @details 每轮独立计时；函数指针调用与 `test_math [bench]` 一致（测跨 TU
 *          调用边界，不测内联收益）。结果同时打印逐轮行与汇总行，便于
 *          `run_bench_suite.sh` 做多进程级汇总。
 */
int RunUnary(const UnaryCase& item, const std::vector<double>& values) {
    std::vector<double> samples;
    samples.reserve(kMeasuredRounds);
    double sink = 0.0;

    // 预热 1 轮：填 I-cache/D-cache、触发 libm 首次分支与分配器扩容，不计时。
    for (std::size_t i = 0; i < kIterations; ++i) {
        sink += item.fn(values[i & (kInputs - 1)]);
    }

    for (int round = 0; round < kMeasuredRounds; ++round) {
        const auto start = Clock::now();
        double local = 0.0;
        for (std::size_t i = 0; i < kIterations; ++i) {
            local += item.fn(values[i & (kInputs - 1)]);
        }
        const auto stop = Clock::now();
        sink += local;
        const double seconds = std::chrono::duration<double>(stop - start).count();
        const double ns = seconds / static_cast<double>(kIterations) * 1e9;
        const double mops = static_cast<double>(kIterations) / seconds / 1e6;
        samples.push_back(ns);
        std::printf("[bench_math] round=%d case=%s ns=%.4f mops=%.3f\n", round + 1,
                    item.name, ns, mops);
    }

    // 防止整轮结果被优化掉：只在最后写一次 volatile（旧 [bench] 每迭代写）。
    static volatile double g_sink = 0.0;
    g_sink = g_sink + sink;

    const Stats stats = Summarize(samples);
    double sum = 0.0;
    for (double sample : samples) {
        sum += sample;
    }
    const double mean_ns = sum / static_cast<double>(samples.size());
    const double mops_median =
        stats.median_ns > 0.0 ? 1e3 / stats.median_ns : 0.0;
    std::printf(
        "[bench_math] case=%s iterations=%zu warmup_rounds=%d rounds=%d "
        "median_ns=%.4f cv_pct=%.2f p50_ns=%.4f p99_ns=%.4f "
        "mops_median=%.3f mops_mean=%.3f\n",
        item.name, kIterations, kWarmupRounds, kMeasuredRounds, stats.median_ns,
        stats.cv_pct, stats.p50_ns, stats.p99_ns, mops_median, 1e3 / mean_ns);
    if (!(stats.median_ns > 0.0)) {
        std::fprintf(stderr, "[bench_math] invalid measurement for %s\n", item.name);
        return 1;
    }
    return 0;
}

}  // namespace

int main() {
    std::printf(
        "[bench_math] env=%s rounds=%d warmup_rounds=%d iterations=%zu inputs=%zu\n",
#if defined(_MSC_VER)
        "msvc",
#elif defined(__MINGW32__)
        "mingw",
#else
        "gcc-linux",
#endif
        kMeasuredRounds, kWarmupRounds, kIterations, kInputs);

    const UnaryCase cases[] = {
        {"sqrt", 0.25, 4.0, m::Sqrt},
        {"exp", -5.0, 5.0, m::Exp},
        {"log", 0.001, 1000.0, m::Log},
    };

    int failures = 0;
    for (const UnaryCase& item : cases) {
        std::vector<double> values(kInputs);
        std::mt19937_64 rng(0xC0FFEEULL);
        std::uniform_real_distribution<double> distribution(item.low, item.high);
        for (double& value : values) {
            value = distribution(rng);
        }
        failures += RunUnary(item, values);
    }
    std::printf("[bench_math] failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
