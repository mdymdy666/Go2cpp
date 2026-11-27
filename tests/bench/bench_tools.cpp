/**
 * @file bench_tools.cpp
 * @brief tools 模块最小基准：fmt::Sprintf / strconv::Itoa+Atoi / strings::Split+Join。
 *
 * 三个热路径都复用 tests/tools/ 的公开 API（无第三方依赖、header-only）。
 * 口径：固定迭代，sample 内一次跑完再除 op 数；进程内 samples 轮取
 * median/min/CV，外层 5 进程取跨进程 median/CV。
 * 运行：taskset -c 2 ./go2cpp_bench_tools [samples=5] [scale_pct=100]
 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "go2cpp/fmt.hpp"
#include "go2cpp/strconv.hpp"
#include "go2cpp/strings.hpp"

namespace {

using Clock = std::chrono::steady_clock;

volatile std::uint64_t g_sink = 0;

struct Stats {
    double median{0.0};
    double min{0.0};
    double cv{0.0};
};

Stats Summarize(std::vector<double> samples) {
    Stats out;
    if (samples.empty()) return out;
    std::sort(samples.begin(), samples.end());
    const std::size_t n = samples.size();
    out.min = samples.front();
    out.median = (n % 2 == 1) ? samples[n / 2]
                              : (samples[n / 2 - 1] + samples[n / 2]) / 2.0;
    double mean = 0.0;
    for (double v : samples) mean += v;
    mean /= static_cast<double>(n);
    double variance = 0.0;
    for (double v : samples) variance += (v - mean) * (v - mean);
    variance /= static_cast<double>(n);
    out.cv = mean > 0.0 ? std::sqrt(variance) / mean * 100.0 : 0.0;
    return out;
}

/// fmt：`%d:%s:%.3f` 三参数格式化（项目日志/错误信息最常见形态）。
double RunSprintf(std::uint64_t iters) {
    std::uint64_t sink = 0;
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        const std::string text =
            go2cpp::Sprintf("%d:%s:%.3f", static_cast<int>(i & 0xffff), "bench",
                            static_cast<double>(i % 1000) * 0.125);
        sink += text.size();
    }
    const auto end = Clock::now();
    g_sink += sink;
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(iters);
}

/// strconv：Itoa + Atoi 往返（数字→文本→数字）。
double RunItoaAtoi(std::uint64_t iters) {
    std::uint64_t sink = 0;
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        const std::string text = go2cpp::Itoa(static_cast<std::int64_t>(i) * 7919);
        const auto parsed = go2cpp::Atoi(text);
        if (parsed.error != nullptr) {
            std::fprintf(stderr, "[bench_tools] Atoi 失败\n");
            std::exit(2);
        }
        sink += static_cast<std::uint64_t>(parsed.value);
    }
    const auto end = Clock::now();
    g_sink += sink;
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(iters);
}

/// strings：Split 5 字段 + Join 还原。
double RunSplitJoin(std::uint64_t iters) {
    constexpr std::string_view kText = "alpha,beta,gamma,delta,epsilon";
    std::uint64_t sink = 0;
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) {
        const go2cpp::StringSlice parts = go2cpp::Split(kText, ",");
        const std::string joined = go2cpp::Join(parts, ",");
        sink += parts.size() + joined.size();
    }
    const auto end = Clock::now();
    g_sink += sink;
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(iters);
}

struct Scenario {
    const char* name;
    double (*run)(std::uint64_t);
    std::uint64_t iters;
};

void Report(const char* bench, const Scenario& scenario, const Stats& stats,
            const std::vector<double>& samples) {
    std::printf("RESULT %s %s iters=%llu median_ns=%.3f min_ns=%.3f cv_pct=%.3f\n",
                bench, scenario.name, static_cast<unsigned long long>(scenario.iters),
                stats.median, stats.min, stats.cv);
    std::printf("SAMPLES %s %s", bench, scenario.name);
    for (double v : samples) std::printf(" %.3f", v);
    std::printf("\n");
}

}  // namespace

int main(int argc, char** argv) {
    int samples = argc > 1 ? std::atoi(argv[1]) : 5;
    int scale = argc > 2 ? std::atoi(argv[2]) : 100;
    if (samples < 1 || samples > 50 || scale < 1 || scale > 1000) {
        std::fprintf(stderr, "用法: %s [samples=5] [scale_pct=100]\n", argv[0]);
        return 2;
    }
    const std::uint64_t k = static_cast<std::uint64_t>(scale);
    const Scenario scenarios[] = {
        {"fmt_sprintf_3args", &RunSprintf, 1000000ULL * k / 100},
        {"strconv_itoa_atoi", &RunItoaAtoi, 5000000ULL * k / 100},
        {"strings_split_join_5f", &RunSplitJoin, 1000000ULL * k / 100},
    };
    for (const Scenario& scenario : scenarios) {
        std::vector<double> values;
        values.reserve(static_cast<std::size_t>(samples));
        for (int i = 0; i < samples; ++i) {
            values.push_back(scenario.run(scenario.iters));
        }
        Report("tools", scenario, Summarize(values), values);
    }
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
