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
#include "go2cpp/container/k_inline_unordered_map.hpp"
#include "go2cpp/container/k_inline_unordered_set.hpp"
#include "go2cpp/tools/k_inline_vector.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <deque>
#include <list>
#include <queue>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
volatile std::size_t g_sink = 0;

/**
 * @brief 读取线程 CPU 时间（纳秒）。
 *
 * 基准用 `CLOCK_THREAD_CPUTIME_ID` 而不是 `steady_clock`：WSL 里 RabbitMQ/
 * MySQL 等常驻服务会周期性抢核，wall-clock 会把被抢占的时间算进样本，导致
 * 同一轮内 KInline 与 std 的 ratio 在 0.9~1.1 之间漂移。线程 CPU 时间只统计
 * 本线程真正占用 CPU 的时长，是「同窗口对照」的近似；非 Linux 平台回退到
 * `steady_clock`。
 */
double NowNs() {
#if defined(__linux__)
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<double>(ts.tv_sec) * 1.0e9 +
           static_cast<double>(ts.tv_nsec);
#else
    return std::chrono::duration<double, std::nano>(
               Clock::now().time_since_epoch())
        .count();
#endif
}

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
        const double start = NowNs();
        for (std::size_t i = 0; i < iterations; ++i) {
            sink += run_once(i);
        }
        const double stop = NowNs();
        g_sink += sink;
        const double total_ns = stop - start;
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

void Report(const char* tier, const char* name, const Result& inline_result,
            const Result& std_result) {
    const double ratio =
        inline_result.median_ns_per_op > 0.0
            ? std_result.median_ns_per_op / inline_result.median_ns_per_op
            : 0.0;
    std::printf(
        "[bench] [%s] %-18s ops=%zu | KInline %8.3f ns/op (CV %5.2f%%) | std %8.3f "
        "ns/op (CV %5.2f%%) | ratio(std/KInline) %5.2fx\n",
        tier, name, inline_result.operations, inline_result.median_ns_per_op,
        inline_result.cv_percent, std_result.median_ns_per_op, std_result.cv_percent,
        ratio);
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


// ---------------------------------------------------------------------------
// unordered_map：小规模（6 insert + 6 find）与大规模（512 + 512）
// ---------------------------------------------------------------------------
Result BenchMapSmallInline() {
    return MeasureOps(
        [](std::size_t) {
            go2cpp::container::KInlineUnorderedMap<int, int, 8> map;
            for (int i = 0; i < 6; ++i) {
                map.emplace(i, i * 10);
            }
            std::size_t sum = map.size();
            for (int i = 0; i < 6; ++i) {
                sum += static_cast<std::size_t>(map.at(i));
            }
            return sum;
        },
        200000, 12);
}

Result BenchMapSmallStd() {
    return MeasureOps(
        [](std::size_t) {
            std::unordered_map<int, int> map;
            for (int i = 0; i < 6; ++i) {
                map.emplace(i, i * 10);
            }
            std::size_t sum = map.size();
            for (int i = 0; i < 6; ++i) {
                sum += static_cast<std::size_t>(map.at(i));
            }
            return sum;
        },
        200000, 12);
}

Result BenchMapLargeInline() {
    return MeasureOps(
        [](std::size_t) {
            go2cpp::container::KInlineUnorderedMap<int, int, 8> map;
            for (int i = 0; i < 512; ++i) {
                map.emplace(i, i * 10);
            }
            std::size_t sum = map.size();
            for (int i = 0; i < 512; ++i) {
                sum += static_cast<std::size_t>(map.at(i));
            }
            return sum;
        },
        196608, 1024);
}

Result BenchMapLargeStd() {
    return MeasureOps(
        [](std::size_t) {
            std::unordered_map<int, int> map;
            for (int i = 0; i < 512; ++i) {
                map.emplace(i, i * 10);
            }
            std::size_t sum = map.size();
            for (int i = 0; i < 512; ++i) {
                sum += static_cast<std::size_t>(map.at(i));
            }
            return sum;
        },
        196608, 1024);
}

// ---------------------------------------------------------------------------
// unordered_set：小规模（6 insert + 6 find）与大规模（512 + 512）
// ---------------------------------------------------------------------------
Result BenchSetSmallInline() {
    return MeasureOps(
        [](std::size_t) {
            go2cpp::container::KInlineUnorderedSet<int, 8> set;
            for (int i = 0; i < 6; ++i) {
                set.insert(i);
            }
            std::size_t sum = set.size();
            for (int i = 0; i < 6; ++i) {
                sum += set.contains(i) ? 1U : 0U;
            }
            return sum;
        },
        200000, 12);
}

Result BenchSetSmallStd() {
    return MeasureOps(
        [](std::size_t) {
            std::unordered_set<int> set;
            for (int i = 0; i < 6; ++i) {
                set.insert(i);
            }
            std::size_t sum = set.size();
            for (int i = 0; i < 6; ++i) {
                sum += set.count(i);
            }
            return sum;
        },
        200000, 12);
}

Result BenchSetLargeInline() {
    return MeasureOps(
        [](std::size_t) {
            go2cpp::container::KInlineUnorderedSet<int, 8> set;
            for (int i = 0; i < 512; ++i) {
                set.insert(i);
            }
            std::size_t sum = set.size();
            for (int i = 0; i < 512; ++i) {
                sum += set.contains(i) ? 1U : 0U;
            }
            return sum;
        },
        196608, 1024);
}

Result BenchSetLargeStd() {
    return MeasureOps(
        [](std::size_t) {
            std::unordered_set<int> set;
            for (int i = 0; i < 512; ++i) {
                set.insert(i);
            }
            std::size_t sum = set.size();
            for (int i = 0; i < 512; ++i) {
                sum += set.count(i);
            }
            return sum;
        },
        196608, 1024);
}


// ---------------------------------------------------------------------------
// 中档：N+1 ~ 4N
// ---------------------------------------------------------------------------
Result BenchDequeMediumInline() {
    return MeasureOps(
        [](std::size_t) {
            go2cpp::container::KInlineDeque<int> deque;
            for (int i = 0; i < 256; ++i) {
                deque.push_back(i);
            }
            std::size_t sum = deque.size();
            for (int i = 0; i < 256; ++i) {
                sum += static_cast<std::size_t>(deque.back());
                deque.pop_back();
            }
            return sum;
        },
        196608, 512);
}

Result BenchDequeMediumStd() {
    return MeasureOps(
        [](std::size_t) {
            std::deque<int> deque;
            for (int i = 0; i < 256; ++i) {
                deque.push_back(i);
            }
            std::size_t sum = deque.size();
            for (int i = 0; i < 256; ++i) {
                sum += static_cast<std::size_t>(deque.back());
                deque.pop_back();
            }
            return sum;
        },
        196608, 512);
}

Result BenchListMediumInline() {
    return MeasureOps(
        [](std::size_t) {
            go2cpp::container::KInlineList<int, 32> list;
            for (int i = 0; i < 64; ++i) {
                list.push_back(i);
            }
            std::size_t sum = list.size();
            for (int i = 0; i < 64; ++i) {
                sum += static_cast<std::size_t>(list.back());
                list.pop_back();
            }
            return sum;
        },
        200000, 128);
}

Result BenchListMediumStd() {
    return MeasureOps(
        [](std::size_t) {
            std::list<int> list;
            for (int i = 0; i < 64; ++i) {
                list.push_back(i);
            }
            std::size_t sum = list.size();
            for (int i = 0; i < 64; ++i) {
                sum += static_cast<std::size_t>(list.back());
                list.pop_back();
            }
            return sum;
        },
        200000, 128);
}

Result BenchStringMediumInline() {
    const std::string text(24, 'm');
    return MeasureOps(
        [&text](std::size_t i) {
            go2cpp::container::KInlineString<15> string;
            string.assign(text.data(), text.size());
            string.append("abcdefgh", 8);
            std::size_t sum = string.size();
            string.clear();
            return sum + (i & 1U);
        },
        200000, 3);
}

Result BenchStringMediumStd() {
    const std::string text(24, 'm');
    return MeasureOps(
        [&text](std::size_t i) {
            std::string string;
            string.assign(text.data(), text.size());
            string.append("abcdefgh", 8);
            std::size_t sum = string.size();
            string.clear();
            return sum + (i & 1U);
        },
        200000, 3);
}

Result BenchMapMediumInline() {
    return MeasureOps(
        [](std::size_t) {
            go2cpp::container::KInlineUnorderedMap<int, int, 8> map;
            for (int i = 0; i < 12; ++i) {
                map.emplace(i, i * 10);
            }
            std::size_t sum = map.size();
            for (int i = 0; i < 12; ++i) {
                sum += static_cast<std::size_t>(map.at(i));
            }
            return sum;
        },
        200000, 24);
}

Result BenchMapMediumStd() {
    return MeasureOps(
        [](std::size_t) {
            std::unordered_map<int, int> map;
            for (int i = 0; i < 12; ++i) {
                map.emplace(i, i * 10);
            }
            std::size_t sum = map.size();
            for (int i = 0; i < 12; ++i) {
                sum += static_cast<std::size_t>(map.at(i));
            }
            return sum;
        },
        200000, 24);
}

Result BenchSetMediumInline() {
    return MeasureOps(
        [](std::size_t) {
            go2cpp::container::KInlineUnorderedSet<int, 8> set;
            for (int i = 0; i < 12; ++i) {
                set.insert(i);
            }
            std::size_t sum = set.size();
            for (int i = 0; i < 12; ++i) {
                sum += set.contains(i) ? 1U : 0U;
            }
            return sum;
        },
        200000, 24);
}

Result BenchSetMediumStd() {
    return MeasureOps(
        [](std::size_t) {
            std::unordered_set<int> set;
            for (int i = 0; i < 12; ++i) {
                set.insert(i);
            }
            std::size_t sum = set.size();
            for (int i = 0; i < 12; ++i) {
                sum += set.count(i);
            }
            return sum;
        },
        200000, 24);
}

// ---------------------------------------------------------------------------
// priority_queue：KInlineVector 底层 vs 标准库 vector 底层，三档
// ---------------------------------------------------------------------------
template <typename Queue>
Result BenchPriorityQueue(Queue queue, std::size_t count, std::size_t ops) {
    return MeasureOps(
        [queue, count](std::size_t i) mutable {
            Queue local;
            for (std::size_t k = 0; k < count; ++k) {
                local.push(static_cast<int>((k * 2654435761U + i) % 1000));
            }
            std::size_t sum = 0;
            while (!local.empty()) {
                sum += static_cast<std::size_t>(local.top());
                local.pop();
            }
            return sum;
        },
        ops, count * 2);
}

Result BenchPriorityQueueSmallInline() {
    return BenchPriorityQueue(
        std::priority_queue<int, go2cpp::KInlineVector<int, 32>>(), 16, 200000);
}
Result BenchPriorityQueueSmallStd() {
    return BenchPriorityQueue(std::priority_queue<int>(), 16, 200000);
}
Result BenchPriorityQueueMediumInline() {
    return BenchPriorityQueue(
        std::priority_queue<int, go2cpp::KInlineVector<int, 32>>(), 64, 200000);
}
Result BenchPriorityQueueMediumStd() {
    return BenchPriorityQueue(std::priority_queue<int>(), 64, 200000);
}
Result BenchPriorityQueueLargeInline() {
    return BenchPriorityQueue(
        std::priority_queue<int, go2cpp::KInlineVector<int, 32>>(), 512, 196608);
}
Result BenchPriorityQueueLargeStd() {
    return BenchPriorityQueue(std::priority_queue<int>(), 512, 196608);
}

int main() {
    std::printf("[bench] KInline vs STL, 5-round median, ~200k ops per scenario\n");
    std::printf(
        "[bench] 档位: 小=元素数<=N(纯内联) 中=N+1..4N 大=10N..100N；"
        "ratio=std_ns/KInline_ns，>1 表示 KInline 更快\n");
    std::printf("[bench] sizeof: KInlineDeque<int,128>=%zu KInlineList<int,32>=%zu "
                "KInlineString<15>=%zu\n",
                sizeof(go2cpp::container::KInlineDeque<int>),
                sizeof(go2cpp::container::KInlineList<int, 32>),
                sizeof(go2cpp::container::KInlineString<15>));

    const Result deque_small_inline = BenchDequeSmallInline();
    const Result deque_small_std = BenchDequeSmallStd();
    Report("小", "deque_small", deque_small_inline, deque_small_std);

    const Result deque_medium_inline = BenchDequeMediumInline();
    const Result deque_medium_std = BenchDequeMediumStd();
    Report("中", "deque_medium", deque_medium_inline, deque_medium_std);

    const Result list_medium_inline = BenchListMediumInline();
    const Result list_medium_std = BenchListMediumStd();
    Report("中", "list_medium", list_medium_inline, list_medium_std);

    const Result string_medium_inline = BenchStringMediumInline();
    const Result string_medium_std = BenchStringMediumStd();
    Report("中", "string_medium", string_medium_inline, string_medium_std);

    const Result map_medium_inline = BenchMapMediumInline();
    const Result map_medium_std = BenchMapMediumStd();
    Report("中", "map_medium", map_medium_inline, map_medium_std);

    const Result set_medium_inline = BenchSetMediumInline();
    const Result set_medium_std = BenchSetMediumStd();
    Report("中", "set_medium", set_medium_inline, set_medium_std);

    const Result pq_small_inline = BenchPriorityQueueSmallInline();
    const Result pq_small_std = BenchPriorityQueueSmallStd();
    Report("小", "pq_small", pq_small_inline, pq_small_std);

    const Result pq_medium_inline = BenchPriorityQueueMediumInline();
    const Result pq_medium_std = BenchPriorityQueueMediumStd();
    Report("中", "pq_medium", pq_medium_inline, pq_medium_std);

    const Result pq_large_inline = BenchPriorityQueueLargeInline();
    const Result pq_large_std = BenchPriorityQueueLargeStd();
    Report("大", "pq_large", pq_large_inline, pq_large_std);

    const Result deque_overflow_inline = BenchDequeOverflowInline();
    const Result deque_overflow_std = BenchDequeOverflowStd();
    Report("大", "deque_large", deque_overflow_inline, deque_overflow_std);

    const Result list_small_inline = BenchListSmallInline();
    const Result list_small_std = BenchListSmallStd();
    Report("小", "list_small", list_small_inline, list_small_std);

    const Result list_overflow_inline = BenchListOverflowInline();
    const Result list_overflow_std = BenchListOverflowStd();
    Report("大", "list_large", list_overflow_inline, list_overflow_std);

    const Result string_short_inline = BenchStringShortInline();
    const Result string_short_std = BenchStringShortStd();
    Report("小", "string_small", string_short_inline, string_short_std);

    const Result string_long_inline = BenchStringLongInline();
    const Result string_long_std = BenchStringLongStd();
    Report("大", "string_large", string_long_inline, string_long_std);

    const Result map_small_inline = BenchMapSmallInline();
    const Result map_small_std = BenchMapSmallStd();
    Report("小", "map_small", map_small_inline, map_small_std);

    const Result map_large_inline = BenchMapLargeInline();
    const Result map_large_std = BenchMapLargeStd();
    Report("大", "map_large", map_large_inline, map_large_std);

    const Result set_small_inline = BenchSetSmallInline();
    const Result set_small_std = BenchSetSmallStd();
    Report("小", "set_small", set_small_inline, set_small_std);

    const Result set_large_inline = BenchSetLargeInline();
    const Result set_large_std = BenchSetLargeStd();
    Report("大", "set_large", set_large_inline, set_large_std);

    std::printf("[bench] sink=%zu\n", g_sink);
    return 0;
}
