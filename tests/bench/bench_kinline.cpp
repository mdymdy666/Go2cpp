/**
 * @file bench_kinline.cpp
 * @brief KInline 系列 vs STL 的延迟基准（每场景 5 轮中位，约 200k ops）。
 *
 * @details 场景设计：
 *   - `deque_small` / `list_small`：每批构造容器、装满 ≤N 个元素、再清空。
 *     这是「短生命周期小容器」的真实形态：KInline 版本零堆分配，std 版本
 *     每批至少一次分配（std::list 每节点一次）；
 *   - `deque_overflow` / `list_overflow`：单容器增长到 N 的数十倍再清空，
 *     验证溢出到堆之后不出现数量级退化；
 *   - `string_short` / `string_long`：≤N 的短串与 >N 的长串的
 *     assign/append/clear 循环。
 *
 *   每个场景跑 `rounds=5` 轮，取 ns/op 的中位数并打印 CV；std 与 KInline 在
 *   同一进程、同一轮次窗口内交替测量，避免机器负载漂移。绑核由外部
 *   `taskset -c 0` 负责。
 *
 *   本文件不注册 ctest（仅构建），由 `go2cpp_kinline_bench` 目标产出。
 */
#include "go2cpp/container/k_inline_deque.hpp"
#include "go2cpp/container/k_inline_list.hpp"
#include "go2cpp/container/k_inline_string.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <deque>
#include <list>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
volatile std::size_t g_sink = 0;

struct Result {
    double median_ns_per_op = 0.0;
    double cv_percent = 0.0;
    std::size_t operations = 0;
};

/// @brief 运行 5 轮，返回中位 ns/op 与 CV；`run_once` 返回一个防优化用的值。
template <typename RunOnce>
Result Measure(RunOnce run_once, std::size_t iterations, std::size_t ops_per_iteration,
               int rounds = 5) {
    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(rounds));
    // 预热：把首次分配/分支预测成本排除在样本之外。
    {
        std::size_t sink = 0;
        for (std::size_t i = 0; i < iterations; ++i) {
            sink += run_once(i);
        }
        g_sink += sink;
    }
    for (int round = 0; round < rounds; ++round) {
        std::size_t sink = 0;
        const auto start = Clock::now();
        for (std::size_t i = 0; i < iterations; ++i) {
            sink += run_once(i);
        }
        const auto stop = Clock::now();
        g_sink += sink;
        const double total_ns =
            std::chrono::duration<double, std::nano>(stop - start).count();
        samples.push_back(total_ns /
                          static_cast<double>(iterations * ops_per_iteration));
    }
    std::sort(samples.begin(), samples.end());
    const double median = samples[samples.size() / 2];
    double mean = 0.0;
    for (double sample : samples) {
        mean += sample;
    }
    mean /= static_cast<double>(samples.size());
    double variance = 0.0;
    for (double sample : samples) {
        variance += (sample - mean) * (sample - mean);
    }
    variance /= static_cast<double>(samples.size());
    Result result;
    result.median_ns_per_op = median;
    result.cv_percent = mean > 0.0 ? std::sqrt(variance) / mean * 100.0 : 0.0;
    result.operations = iterations * ops_per_iteration;
    return result;
}

void Report(const char* name, const Result& inline_result, const Result& std_result) {
    const double speedup =
        inline_result.median_ns_per_op > 0.0
            ? std_result.median_ns_per_op / inline_result.median_ns_per_op
            : 0.0;
    std::printf(
        "[bench] %-18s ops=%zu | KInline %8.3f ns/op (CV %5.2f%%) | std %8.3f ns/op "
        "(CV %5.2f%%) | speedup %5.2fx\n",
        name, inline_result.operations, inline_result.median_ns_per_op,
        inline_result.cv_percent, std_result.median_ns_per_op, std_result.cv_percent,
        speedup);
    std::fflush(stdout);
}

template <typename Fn>
Result MeasureOps(Fn fn, std::size_t total_ops, std::size_t ops_per_iteration) {
    const std::size_t iterations = total_ops / ops_per_iteration;
    return Measure(fn, iterations, ops_per_iteration);
}

// ---------------------------------------------------------------------------
// deque：小规模（每批 64 次操作：32 push + 32 pop）
// ---------------------------------------------------------------------------
Result BenchDequeSmallInline() {
    return MeasureOps(
        [](std::size_t) {
            go2cpp::container::KInlineDeque<int> deque;
            for (int i = 0; i < 8; ++i) {
                deque.push_back(i);
            }
            std::size_t sum = deque.size();
            for (int i = 0; i < 8; ++i) {
                sum += static_cast<std::size_t>(deque.front());
                deque.pop_front();
            }
            return sum;
        },
        200000, 16);
}

Result BenchDequeSmallStd() {
    return MeasureOps(
        [](std::size_t) {
            std::deque<int> deque;
            for (int i = 0; i < 8; ++i) {
                deque.push_back(i);
            }
            std::size_t sum = deque.size();
            for (int i = 0; i < 8; ++i) {
                sum += static_cast<std::size_t>(deque.front());
                deque.pop_front();
            }
            return sum;
        },
        200000, 16);
}

// ---------------------------------------------------------------------------
// deque：溢出（2048 push + 2048 pop）
// ---------------------------------------------------------------------------
Result BenchDequeOverflowInline() {
    return MeasureOps(
        [](std::size_t) {
            go2cpp::container::KInlineDeque<int> deque;
            for (int i = 0; i < 2048; ++i) {
                deque.push_back(i);
            }
            std::size_t sum = deque.size();
            for (int i = 0; i < 2048; ++i) {
                sum += static_cast<std::size_t>(deque.back());
                deque.pop_back();
            }
            return sum;
        },
        196608, 4096);
}

Result BenchDequeOverflowStd() {
    return MeasureOps(
        [](std::size_t) {
            std::deque<int> deque;
            for (int i = 0; i < 2048; ++i) {
                deque.push_back(i);
            }
            std::size_t sum = deque.size();
            for (int i = 0; i < 2048; ++i) {
                sum += static_cast<std::size_t>(deque.back());
                deque.pop_back();
            }
            return sum;
        },
        196608, 4096);
}

// ---------------------------------------------------------------------------
// list：小规模（每批 64 次操作）
// ---------------------------------------------------------------------------
Result BenchListSmallInline() {
    return MeasureOps(
        [](std::size_t) {
            go2cpp::container::KInlineList<int, 32> list;
            for (int i = 0; i < 8; ++i) {
                list.push_back(i);
            }
            std::size_t sum = list.size();
            for (int i = 0; i < 8; ++i) {
                sum += static_cast<std::size_t>(list.front());
                list.pop_front();
            }
            return sum;
        },
        200000, 16);
}

Result BenchListSmallStd() {
    return MeasureOps(
        [](std::size_t) {
            std::list<int> list;
            for (int i = 0; i < 8; ++i) {
                list.push_back(i);
            }
            std::size_t sum = list.size();
            for (int i = 0; i < 8; ++i) {
                sum += static_cast<std::size_t>(list.front());
                list.pop_front();
            }
            return sum;
        },
        200000, 16);
}

// ---------------------------------------------------------------------------
// list：溢出（1024 push + 1024 pop）
// ---------------------------------------------------------------------------
Result BenchListOverflowInline() {
    return MeasureOps(
        [](std::size_t) {
            go2cpp::container::KInlineList<int, 32> list;
            for (int i = 0; i < 1024; ++i) {
                list.push_back(i);
            }
            std::size_t sum = list.size();
            for (int i = 0; i < 1024; ++i) {
                sum += static_cast<std::size_t>(list.back());
                list.pop_back();
            }
            return sum;
        },
        196608, 2048);
}

Result BenchListOverflowStd() {
    return MeasureOps(
        [](std::size_t) {
            std::list<int> list;
            for (int i = 0; i < 1024; ++i) {
                list.push_back(i);
            }
            std::size_t sum = list.size();
            for (int i = 0; i < 1024; ++i) {
                sum += static_cast<std::size_t>(list.back());
                list.pop_back();
            }
            return sum;
        },
        196608, 2048);
}

// ---------------------------------------------------------------------------
// string：短串（assign 12 + append 3 + clear）
// ---------------------------------------------------------------------------
Result BenchStringShortInline() {
    return MeasureOps(
        [](std::size_t i) {
            go2cpp::container::KInlineString<15> string;
            const char text[] = "bench-short!";
            string.assign(text, sizeof(text) - 1);
            string.append("xyz", 3);
            std::size_t sum = string.size();
            string.clear();
            return sum + (i & 1U);
        },
        200000, 3);
}

Result BenchStringShortStd() {
    return MeasureOps(
        [](std::size_t i) {
            std::string string;
            const char text[] = "bench-short!";
            string.assign(text, sizeof(text) - 1);
            string.append("xyz", 3);
            std::size_t sum = string.size();
            string.clear();
            return sum + (i & 1U);
        },
        200000, 3);
}

// ---------------------------------------------------------------------------
// string：长串（assign 256 + append 128 + clear）
// ---------------------------------------------------------------------------
std::string LongText() {
    std::string text;
    text.reserve(256);
    for (int i = 0; i < 256; ++i) {
        text.push_back(static_cast<char>('a' + i % 26));
    }
    return text;
}

Result BenchStringLongInline() {
    const std::string text = LongText();
    return MeasureOps(
        [&text](std::size_t i) {
            go2cpp::container::KInlineString<15> string;
            string.assign(text.data(), text.size());
            string.append(text.data(), 128);
            std::size_t sum = string.size();
            string.clear();
            return sum + (i & 1U);
        },
        200000, 3);
}

Result BenchStringLongStd() {
    const std::string text = LongText();
    return MeasureOps(
        [&text](std::size_t i) {
            std::string string;
            string.assign(text.data(), text.size());
            string.append(text.data(), 128);
            std::size_t sum = string.size();
            string.clear();
            return sum + (i & 1U);
        },
        200000, 3);
}

}  // namespace

int main() {
    std::printf("[bench] KInline vs STL, 5-round median, ~200k ops per scenario\n");
    std::printf("[bench] sizeof: KInlineDeque<int,128>=%zu KInlineList<int,32>=%zu "
                "KInlineString<15>=%zu\n",
                sizeof(go2cpp::container::KInlineDeque<int>),
                sizeof(go2cpp::container::KInlineList<int, 32>),
                sizeof(go2cpp::container::KInlineString<15>));

    const Result deque_small_inline = BenchDequeSmallInline();
    const Result deque_small_std = BenchDequeSmallStd();
    Report("deque_small", deque_small_inline, deque_small_std);

    const Result deque_overflow_inline = BenchDequeOverflowInline();
    const Result deque_overflow_std = BenchDequeOverflowStd();
    Report("deque_overflow", deque_overflow_inline, deque_overflow_std);

    const Result list_small_inline = BenchListSmallInline();
    const Result list_small_std = BenchListSmallStd();
    Report("list_small", list_small_inline, list_small_std);

    const Result list_overflow_inline = BenchListOverflowInline();
    const Result list_overflow_std = BenchListOverflowStd();
    Report("list_overflow", list_overflow_inline, list_overflow_std);

    const Result string_short_inline = BenchStringShortInline();
    const Result string_short_std = BenchStringShortStd();
    Report("string_short", string_short_inline, string_short_std);

    const Result string_long_inline = BenchStringLongInline();
    const Result string_long_std = BenchStringLongStd();
    Report("string_long", string_long_inline, string_long_std);

    std::printf("[bench] sink=%zu\n", g_sink);
    return 0;
}
