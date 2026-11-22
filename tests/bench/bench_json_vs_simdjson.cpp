// json vs simdjson 同口径对照基准（补充测试，2026-11-18；P0 口径修正 2026-11-22）。
//
// 口径：同一份 JSON 文本；go2cpp 用 `json::Parser::Parse` 写进 `Document`
// （扁平池 DOM），simdjson 用 `simdjson::dom::parser::parse`（DOM）。
//
// P0 改进（docs/reports/t3/bench-methodology.md §⑥）：
//   1. 预热：每个实现先跑 3 轮，不计入统计（Google Benchmark 默认
//      `--benchmark_min_warmup_time=0`，工程折中取 ≥1s / ≥3 轮）；
//   2. 每轮 N 次按 `min_time=0.5s` 估算：先用倍增法测单次成本，再反推 N，
//      避免固定 N 在不同文档尺寸下落到 10ms 级（噪声占比过高）或 10s 级；
//   3. 统计口径：5 轮中位 + 轮间 CV（总体标准差/均值），同时给出 p50/p99；
//      不再取 best（旧实现 `best=min` 系统性低估，且与「取中位」注释矛盾）；
//   4. 轮内交替：奇偶轮交换 ours/ref 的先后顺序，抑制「后跑者受益于
//      cache/频率稳态」的顺序偏差（与 Google `--benchmark_enable_random_interleaving`
//      同目的，轮级交替比逐迭代交替更贴近真实批处理）。
//
// 输出（机器可解析）：
//   go2cpp round=<r> ns=<ns/op> sink=<n>
//   go2cpp median_ns=<x> cv_pct=<x> p50_ns=<x> p99_ns=<x> min_ns=<x> max_ns=<x>
//   simdjson 同上；末尾 `ratio_median=<ours/ref>`。
// 注意：n=5 时最近秩 p99 等于最大值，仅作上界；需要更细尾部时用
// `run_bench_suite.sh` 汇总多次进程级复跑。
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "go2cpp/json.hpp"
#include "simdjson.h"

namespace {

using Clock = std::chrono::steady_clock;

constexpr int kWarmupRounds = 3;
constexpr int kMeasuredRounds = 5;
constexpr double kTargetRoundSeconds = 0.5;
constexpr std::size_t kMaxIterations = 4000000;

std::string MakeSmall() {
    return R"({"id":12345,"name":"go2cpp-bench","ok":true,"score":3.5,"tags":["a","b","c"]})";
}

std::string MakeArray(std::size_t elements) {
    std::string text = "[";
    text.reserve(elements * 40);
    for (std::size_t i = 0; i < elements; ++i) {
        if (i != 0) text.push_back(',');
        text += R"({"id":)" + std::to_string(i) + R"(,"name":"bench-item","ok":true,"score":3.5})";
    }
    text.push_back(']');
    return text;
}

double NsPerOp(Clock::duration d, std::size_t n) {
    return static_cast<double>(
               std::chrono::duration_cast<std::chrono::nanoseconds>(d).count()) /
           static_cast<double>(n);
}

/// @brief 5 轮样本的汇总统计（median/CV/p50/p99/min/max）。
struct RoundStats final {
    double median_ns = 0.0;
    double mean_ns = 0.0;
    double cv_pct = 0.0;
    double p50_ns = 0.0;
    double p99_ns = 0.0;
    double min_ns = 0.0;
    double max_ns = 0.0;
};

/**
 * @brief 汇总一组 ns/op 样本。
 * @param samples [in] 每轮一个样本（本基准固定 5 个）；函数内排序副本。
 * @return 中位/CV/p50/p99/min/max；空输入返回全 0，调用方需自行判无效。
 * @details CV 用**总体**标准差（除以 n，而不是 n-1）：样本就是全部测量轮次，
 *          不是从总体抽样；与 05-PERF 既有口径一致。p99 用最近秩
 *          `ceil(0.99*n)`，n=5 时等于最大值，报告中明确标注为上界。
 */
RoundStats Summarize(std::vector<double> samples) {
    RoundStats stats;
    if (samples.empty()) {
        return stats;
    }
    std::sort(samples.begin(), samples.end());
    const std::size_t n = samples.size();
    stats.min_ns = samples.front();
    stats.max_ns = samples.back();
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
    stats.mean_ns = sum / static_cast<double>(n);
    double variance = 0.0;
    for (double sample : samples) {
        const double delta = sample - stats.mean_ns;
        variance += delta * delta;
    }
    variance /= static_cast<double>(n);
    stats.cv_pct =
        stats.mean_ns > 0.0 ? std::sqrt(variance) / stats.mean_ns * 100.0 : 0.0;
    return stats;
}

/**
 * @brief 按 min_time 目标估算单轮迭代次数。
 * @param fn [in] 接受迭代次数的可调用对象（内部完成 n 次解析）。
 * @param target_seconds [in] 单轮目标墙钟时长（秒），本基准取 0.5。
 * @return 迭代次数；至少 1，至多 kMaxIterations。
 * @details 倍增法：从 1 次开始翻倍，直到单次探测 ≥20ms（保证计时精度）
 *          或达到 1e6 次；用探测总耗时反推目标 N。探测本身也起到预热作用。
 *          失败（时间非正）时回退到 1000 次，由调用方在统计阶段判无效。
 */
template <typename Fn>
std::size_t EstimateIterations(Fn fn, double target_seconds) {
    std::size_t n = 1;
    double elapsed_seconds = 0.0;
    for (int attempt = 0; attempt < 24; ++attempt) {
        const auto start = Clock::now();
        fn(n);
        const auto stop = Clock::now();
        elapsed_seconds = std::chrono::duration<double>(stop - start).count();
        if (elapsed_seconds >= 0.02 || n >= 1000000) {
            break;
        }
        n *= 2;
    }
    const double per_op = elapsed_seconds / static_cast<double>(n);
    if (!(per_op > 0.0)) {
        return 1000;
    }
    const double wanted = std::ceil(target_seconds / per_op);
    if (!(wanted > 0.0)) {
        return 1;
    }
    return std::min<std::size_t>(
        kMaxIterations,
        std::max<std::size_t>(std::size_t{1}, static_cast<std::size_t>(wanted)));
}

void PrintStats(const char* name, const RoundStats& stats) {
    std::printf(
        "%s median_ns=%.2f cv_pct=%.2f p50_ns=%.2f p99_ns=%.2f min_ns=%.2f max_ns=%.2f\n",
        name, stats.median_ns, stats.cv_pct, stats.p50_ns, stats.p99_ns,
        stats.min_ns, stats.max_ns);
}

}  // namespace

int main(int argc, char** argv) {
    std::string text;
    if (argc > 1 && std::strcmp(argv[1], "--flat") == 0) {
        // 全标量对象：应命中 TryParseFlatObjectBody 快路径
        text = R"({"id":12345,"name":"go2cpp-bench","ok":true,"score":3.5})";
    } else if (argc > 1 && std::strcmp(argv[1], "--large") == 0) {
        text = MakeArray(20000);   // ~1 MB
    } else if (argc > 1 && std::strcmp(argv[1], "--medium") == 0) {
        text = MakeArray(200);     // ~10 KB
    } else {
        text = MakeSmall();
    }

    std::size_t sink_total = 0;

    // 每个实现的单轮执行器：返回 ns/op，同时把结果写入 sink 防止被优化掉。
    auto run_ours = [&](std::size_t iterations) -> double {
        std::size_t sink = 0;
        go2cpp::json::Document reused;
        const auto start = Clock::now();
        for (std::size_t i = 0; i < iterations; ++i) {
            reused.Clear();  // 复用池：长生命周期 Document 的真实用法
            go2cpp::ErrorPtr error;
            if (go2cpp::json::Parser{}.Parse(text, reused, error)) {
                sink += reused.Root().Size();
            }
        }
        const auto stop = Clock::now();
        sink_total += sink;
        return NsPerOp(stop - start, iterations);
    };

    simdjson::dom::parser parser;
    auto run_ref = [&](std::size_t iterations) -> double {
        std::size_t sink = 0;
        const auto start = Clock::now();
        for (std::size_t i = 0; i < iterations; ++i) {
            auto doc = parser.parse(text);
            if (doc.error() == simdjson::SUCCESS) {
                sink += 1;
            }
        }
        const auto stop = Clock::now();
        sink_total += sink;
        return NsPerOp(stop - start, iterations);
    };

    // 两边取较大 N，保证两个实现每轮都 ≥ 目标时长（比值仍按 ns/op 归一）。
    const std::size_t n_ours = EstimateIterations(run_ours, kTargetRoundSeconds);
    const std::size_t n_ref = EstimateIterations(run_ref, kTargetRoundSeconds);
    const std::size_t n = std::max(n_ours, n_ref);

    std::printf(
        "doc_bytes=%zu n_per_round=%zu rounds=%d warmup_rounds=%d "
        "target_round_seconds=%.2f order=alternating\n",
        text.size(), n, kMeasuredRounds, kWarmupRounds, kTargetRoundSeconds);

    std::vector<double> ours_samples;
    std::vector<double> ref_samples;
    ours_samples.reserve(kMeasuredRounds);
    ref_samples.reserve(kMeasuredRounds);

    // 预热（不计入统计）：同样交替顺序，避免只让某一侧先进入稳态。
    for (int round = 0; round < kWarmupRounds; ++round) {
        if (round % 2 == 0) {
            (void)run_ours(n);
            (void)run_ref(n);
        } else {
            (void)run_ref(n);
            (void)run_ours(n);
        }
    }

    for (int round = 0; round < kMeasuredRounds; ++round) {
        const bool ours_first = (round % 2 == 0);
        if (ours_first) {
            const double ours = run_ours(n);
            std::printf("go2cpp round=%d ns=%.2f sink=%zu\n", round + 1, ours,
                        sink_total);
            const double ref = run_ref(n);
            std::printf("simdjson round=%d ns=%.2f sink=%zu\n", round + 1, ref,
                        sink_total);
            ours_samples.push_back(ours);
            ref_samples.push_back(ref);
        } else {
            const double ref = run_ref(n);
            std::printf("simdjson round=%d ns=%.2f sink=%zu\n", round + 1, ref,
                        sink_total);
            const double ours = run_ours(n);
            std::printf("go2cpp round=%d ns=%.2f sink=%zu\n", round + 1, ours,
                        sink_total);
            ref_samples.push_back(ref);
            ours_samples.push_back(ours);
        }
    }

    const RoundStats ours_stats = Summarize(ours_samples);
    const RoundStats ref_stats = Summarize(ref_samples);
    PrintStats("go2cpp", ours_stats);
    PrintStats("simdjson", ref_stats);
    const double ratio =
        ref_stats.median_ns > 0.0 ? ours_stats.median_ns / ref_stats.median_ns : 0.0;
    std::printf("ratio_median=%.3f\n", ratio);
    std::printf("sink_total=%zu\n", sink_total);
    if (!(ours_stats.median_ns > 0.0) || !(ref_stats.median_ns > 0.0)) {
        std::fprintf(stderr, "invalid benchmark measurement\n");
        return 1;
    }
    return 0;
}
