/**
 * @file bench_jitter_ref.cpp
 * @brief 抖动缓冲的**同功能**对照基准：`JitterBuffer`（环形槽 + 零分配）vs
 *        `JitterRefBuffer`（`std::map` 重排窗口 + 每包堆分配）。
 *
 * @details
 * ## 为什么要换对照物
 * 历史基准（`tests/bench/a3_media_bench.cpp`）拿「512 槽 naive 环 + 顺序弹出」
 * 当对照，得到 1.793×。naive 环**没有重排窗口、没有期望序号、没有迟到判定、
 * 没有自适应目标延迟**，与 `JitterBuffer` 不是同一功能口径。本基准把对照换成
 * `bench/media/jitter_ref.hpp` 里的同功能参考实现：同样的期望序号、同样的
 * `std::map` 按 seq 重排、同样的迟到/重复/空洞判定、同样的 RFC 3550 抖动估计
 * 与目标延迟换算。只有容器与内存管理不同（这是本轮要量的「实现效率」）。
 *
 * ## 两个场景（同输入、同输出）
 * - `sequential`：复现历史基准的输入口径（顺序 seq、1ms 间隔、40ms 交付延迟、
 *   512 容量、1200B 负载、adaptive=true），用于与历史 20.50 ns 对齐。
 * - `reorder_loss`：32 包一块、块内固定置换、每块丢 1 包、每 1024 包 1 个迟到
 *   60ms 的包、到达抖动 ±2ms，触发真实重排/空洞/迟到路径。
 *
 * 两个实现消费**同一份确定性事件流**；每轮结束比对交付序列哈希、逐包判定哈希与
 * 全部统计字段，任一不等即打印 `PARITY ... ok=0` 并以 1 退出（红）。
 *
 * ## 口径
 * `taskset -c 2`，每场景 5 轮，每轮 `packets` 个包；输出 ns/包、5 轮中位、CV；
 * 奇偶轮交换两个实现的先后顺序以抵消缓存预热偏差；同时打印 `/proc/loadavg`。
 *
 * 复跑：
 *   g++ -O3 -DNDEBUG -std=c++20 -Wall -Wextra -Wpedantic -Iinclude \
 *       bench/media/bench_jitter_ref.cpp .build-jit9/libgo2cpp_media.a \
 *       -lssl -lcrypto -lpthread -o /tmp/bench_jitter_ref
 *   taskset -c 2 /tmp/bench_jitter_ref 5 8000000
 *
 * @author go2cpp contributors
 * @date 2026-11-29
 * @copyright MIT License
 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "go2cpp/media/jitter_buffer.hpp"
#include "jitter_ref.hpp"

namespace {

using namespace go2cpp::media;
using bench::JitterRefBuffer;
using Clock = std::chrono::steady_clock;

/// @brief 单包负载字节数（与历史基准一致）。
constexpr std::size_t kPayloadBytes = 1200;

/// @brief 每轮默认包数（与历史基准 `--packets 8000000` 一致）。
constexpr long kDefaultPackets = 8'000'000;

/// @brief FNV-1a 64 位偏移基。
constexpr std::uint64_t kFnvOffset = 1469598103934665603ULL;

/// @brief FNV-1a 64 位质数。
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

/// @brief 逐字节 FNV-1a（只用于对拍哈希，不在被测实现内部）。
std::uint64_t Fnv(std::uint64_t hash, const void* data, std::size_t bytes) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < bytes; ++i) {
        hash ^= p[i];
        hash *= kFnvPrime;
    }
    return hash;
}

/// @brief 把一次 Push/Pop 的返回码混入哈希（保证「逐步判定相同」）。
std::uint64_t MixCode(std::uint64_t hash, std::uint8_t code) {
    hash ^= code;
    hash *= kFnvPrime;
    return hash;
}

/// @brief 一个场景的可观测输出（用于 ours vs ref 的逐项对拍）。
struct StreamMetrics {
    std::uint64_t delivered = 0;      ///< 交付包数（含迟到补发）。
    std::uint64_t event_hash = kFnvOffset; ///< 逐包判定 + 交付 seq/负载的哈希。
    std::uint64_t received = 0;       ///< Push 调用数。
    std::uint64_t accepted = 0;       ///< 入队包数。
    std::uint64_t dropped_late = 0;   ///< 迟到丢弃数。
    std::uint64_t duplicates = 0;     ///< 重复包数。
    std::uint64_t reordered = 0;      ///< 乱序重排数。
    std::uint64_t gap_events = 0;     ///< 空洞事件数。
    std::uint64_t lost = 0;           ///< 判定丢失的包数。
    std::uint64_t late_delivered = 0; ///< 迟到补发交付数。
    std::uint64_t overwrites = 0;     ///< 窗口覆盖数。
    std::uint64_t discontinuities = 0;///< 流重启次数。
    std::uint64_t max_buffered = 0;   ///< 峰值占用槽数。
    std::uint32_t next_seq = 0;       ///< 最终期望序号。
    std::int64_t target_delay_ns = 0; ///< 最终目标延迟。
    std::int64_t jitter_ns = 0;       ///< 最终抖动估计。
};

/// @brief 一轮的结果：耗时 + 可观测输出。
struct RunResult {
    double ns_per_pkt = 0.0;
    StreamMetrics metrics;
};

/// @brief 把 buffer 的统计快照填入 `StreamMetrics`（不含耗时与哈希）。
template <typename Buffer>
void CollectStats(const Buffer& buffer, StreamMetrics* m) {
    const JitterStats s = buffer.Snapshot();
    m->received = s.received;
    m->accepted = s.accepted;
    m->dropped_late = s.dropped_late;
    m->duplicates = s.duplicates;
    m->reordered = s.reordered;
    m->gap_events = s.gap_events;
    m->lost = s.lost_packets;
    m->late_delivered = s.late_delivered;
    m->overwrites = s.overwrites;
    m->discontinuities = s.discontinuities;
    m->max_buffered = s.max_buffered;
    m->next_seq = buffer.next_seq();
    m->target_delay_ns = s.target_delay_ns;
    m->jitter_ns = s.jitter_ns;
}

/// @brief 消费一个交付视图：混入 seq + 负载前 8 字节（顺带校验拷贝未被优化掉）。
inline void ConsumeView(std::uint64_t* hash, const JitterPacketView& view) {
    *hash = Fnv(*hash, &view.seq, sizeof(view.seq));
    const std::size_t bytes = view.bytes < 8 ? view.bytes : 8;
    *hash = Fnv(*hash, view.data, bytes);
}

/// @brief 场景 1：顺序流（复现历史基准输入口径）。
template <typename Buffer>
RunResult RunSequential(Buffer& buffer, long packets, const std::vector<std::uint8_t>& payload) {
    StreamMetrics m;
    JitterPacketView view;
    const auto t0 = Clock::now();
    for (long i = 0; i < packets; ++i) {
        const auto seq = static_cast<std::uint32_t>(i);
        const auto pushed = buffer.Push(seq, seq * 90U, payload.data(), payload.size(),
                                        static_cast<std::int64_t>(i) * 1'000'000);
        m.event_hash = MixCode(m.event_hash, static_cast<std::uint8_t>(pushed));
        if (i >= 40) {
            const auto now = static_cast<std::int64_t>(i - 40) * 1'000'000;
            for (;;) {
                const auto popped = buffer.Pop(&view, now);
                m.event_hash = MixCode(m.event_hash, static_cast<std::uint8_t>(popped));
                if (popped != PopResult::kOk && popped != PopResult::kLateDelivered) {
                    break;
                }
                ++m.delivered;
                ConsumeView(&m.event_hash, view);
            }
        }
    }
    const double elapsed_ns =
        std::chrono::duration<double, std::nano>(Clock::now() - t0).count();
    RunResult result;
    result.ns_per_pkt = elapsed_ns / static_cast<double>(packets);
    CollectStats(buffer, &m);
    result.metrics = m;
    return result;
}

/// @brief 32 元块内置换表（固定；按块号轮换，避免单一乱序模式）。
constexpr std::uint8_t kPerm[32] = {0,  17, 3,  28, 9,  22, 1,  12, 31, 5,  19, 7,  26, 14, 2,  24,
                                    11, 30, 4,  20, 16, 8,  27, 6,  23, 13, 29, 10, 18, 25, 15, 21};

/// @brief 场景 2：乱序 + 丢包 + 迟到 + 到达抖动（触发全部功能路径）。
template <typename Buffer>
RunResult RunReorderLoss(Buffer& buffer, long packets, const std::vector<std::uint8_t>& payload) {
    StreamMetrics m;
    JitterPacketView view;
    const long blocks = packets / 32;
    const auto t0 = Clock::now();
    for (long k = 0; k < blocks; ++k) {
        const long base = k * 32;
        const auto drop_slot = static_cast<long>((static_cast<std::uint64_t>(k) * 7U) % 32U);
        for (long s = 0; s < 32; ++s) {
            const long slot = kPerm[(static_cast<std::size_t>(s) + static_cast<std::size_t>(k)) % 32];
            if (slot == drop_slot) {
                continue;  // 每块固定丢 1 包（位置随块号轮换）。
            }
            const long i = base + slot;
            const auto seq = static_cast<std::uint32_t>(i);
            // 到达抖动 ±2ms（确定性整数哈希，无 RNG 状态）。
            const auto raw = static_cast<std::int64_t>(
                (static_cast<std::uint64_t>(i) * 2654435761ULL) % 4'000'001ULL);
            std::int64_t arrival = static_cast<std::int64_t>(i) * 1'000'000 + raw - 2'000'000;
            if (i % 1024 == 100) {
                arrival += 60'000'000;  // 迟到 60ms：超过 40ms 交付窗口。
            }
            const auto pushed =
                buffer.Push(seq, seq * 90U, payload.data(), payload.size(), arrival);
            m.event_hash = MixCode(m.event_hash, static_cast<std::uint8_t>(pushed));
            if (i % 509 == 0) {
                // 每 509 包重发一次同序号包，覆盖 duplicate 路径。
                const auto dup = buffer.Push(seq, seq * 90U, payload.data(), payload.size(),
                                             arrival + 1'000);
                m.event_hash = MixCode(m.event_hash, static_cast<std::uint8_t>(dup));
            }
            const auto now = static_cast<std::int64_t>(i) * 1'000'000;
            for (int spins = 0; spins < 64; ++spins) {
                const auto popped = buffer.Pop(&view, now);
                m.event_hash = MixCode(m.event_hash, static_cast<std::uint8_t>(popped));
                if (popped != PopResult::kOk && popped != PopResult::kLateDelivered) {
                    break;
                }
                ++m.delivered;
                ConsumeView(&m.event_hash, view);
            }
        }
    }
    const double elapsed_ns =
        std::chrono::duration<double, std::nano>(Clock::now() - t0).count();
    RunResult result;
    const long counted = blocks * 32;
    result.ns_per_pkt = elapsed_ns / static_cast<double>(counted);
    CollectStats(buffer, &m);
    result.metrics = m;
    return result;
}

/// @brief 5 轮样本的摘要（中位 + 变异系数百分比）。
struct Summary {
    double median_ns = 0.0;
    double cv_pct = 0.0;
};

/// @brief 中位数与 CV（标准差/均值）。
Summary Summarize(std::vector<double> values) {
    Summary s;
    if (values.empty()) {
        return s;
    }
    std::sort(values.begin(), values.end());
    s.median_ns = values[values.size() / 2];
    double mean = 0.0;
    for (double v : values) {
        mean += v;
    }
    mean /= static_cast<double>(values.size());
    double var = 0.0;
    for (double v : values) {
        const double d = v - mean;
        var += d * d;
    }
    var /= static_cast<double>(values.size());
    s.cv_pct = mean == 0.0 ? 0.0 : 100.0 * std::sqrt(var) / mean;
    return s;
}

/// @brief 逐项比对 ours 与 ref 的可观测输出；返回 true = 完全一致。
bool Parity(const StreamMetrics& a, const StreamMetrics& b, const char* scene) {
    bool ok = true;
    auto diff = [&](const char* field, unsigned long long x, unsigned long long y) {
        if (x != y) {
            std::printf("MEDIA_JITTER_REF_DIFF scene=%s field=%s ours=%llu ref=%llu\n", scene, field,
                        x, y);
            ok = false;
        }
    };
    diff("delivered", a.delivered, b.delivered);
    diff("event_hash", a.event_hash, b.event_hash);
    diff("received", a.received, b.received);
    diff("accepted", a.accepted, b.accepted);
    diff("dropped_late", a.dropped_late, b.dropped_late);
    diff("duplicates", a.duplicates, b.duplicates);
    diff("reordered", a.reordered, b.reordered);
    diff("gap_events", a.gap_events, b.gap_events);
    diff("lost", a.lost, b.lost);
    diff("late_delivered", a.late_delivered, b.late_delivered);
    diff("overwrites", a.overwrites, b.overwrites);
    diff("discontinuities", a.discontinuities, b.discontinuities);
    diff("max_buffered", a.max_buffered, b.max_buffered);
    diff("next_seq", a.next_seq, b.next_seq);
    diff("target_delay_ns", static_cast<unsigned long long>(a.target_delay_ns),
         static_cast<unsigned long long>(b.target_delay_ns));
    diff("jitter_ns", static_cast<unsigned long long>(a.jitter_ns),
         static_cast<unsigned long long>(b.jitter_ns));
    std::printf("MEDIA_JITTER_REF_PARITY scene=%s ok=%d\n", scene, ok ? 1 : 0);
    return ok;
}

/// @brief 打印一行负载与 loadavg（便于报告注明测试窗口）。
void PrintEnv() {
    std::ifstream load("/proc/loadavg");
    std::string line;
    std::getline(load, line);
    std::printf("MEDIA_JITTER_REF_ENV cores=%u loadavg=\"%s\"\n",
                static_cast<unsigned>(std::thread::hardware_concurrency()), line.c_str());
}

/// @brief 打印一个实现的一轮结果。
void PrintRound(int round, const char* scene, const char* impl, const RunResult& r) {
    const StreamMetrics& m = r.metrics;
    std::printf("MEDIA_JITTER_REF round=%d scene=%s impl=%s ns_per_pkt=%.3f delivered=%llu "
                "hash=%llu lost=%llu late_drop=%llu dup=%llu reorder=%llu gap=%llu next=%u "
                "target_ns=%lld\n",
                round, scene, impl, r.ns_per_pkt,
                static_cast<unsigned long long>(m.delivered),
                static_cast<unsigned long long>(m.event_hash),
                static_cast<unsigned long long>(m.lost),
                static_cast<unsigned long long>(m.dropped_late),
                static_cast<unsigned long long>(m.duplicates),
                static_cast<unsigned long long>(m.reordered),
                static_cast<unsigned long long>(m.gap_events),
                static_cast<unsigned>(m.next_seq),
                static_cast<long long>(m.target_delay_ns));
    std::fflush(stdout);
}

/// @brief 跑一个场景的 5 轮（奇偶轮交换实现顺序），返回是否全部对拍通过。
template <typename Ours, typename Ref, typename Runner>
bool RunScene(const char* scene, int rounds, JitterBufferConfig config, Runner run) {
    std::vector<double> ours_ns;
    std::vector<double> ref_ns;
    bool parity_ok = true;
    for (int r = 0; r < rounds; ++r) {
        Ours ours(config);
        Ref ref(config);
        RunResult a;
        RunResult b;
        if (r % 2 == 0) {
            a = run(ours);
            b = run(ref);
        } else {
            b = run(ref);
            a = run(ours);
        }
        PrintRound(r + 1, scene, "go2cpp", a);
        PrintRound(r + 1, scene, "map_ref", b);
        if (!Parity(a.metrics, b.metrics, scene)) {
            parity_ok = false;
        }
        ours_ns.push_back(a.ns_per_pkt);
        ref_ns.push_back(b.ns_per_pkt);
    }
    const Summary so = Summarize(ours_ns);
    const Summary sr = Summarize(ref_ns);
    std::printf("MEDIA_JITTER_REF_SUMMARY scene=%s impl=go2cpp median_ns=%.3f cv_pct=%.3f\n", scene,
                so.median_ns, so.cv_pct);
    std::printf("MEDIA_JITTER_REF_SUMMARY scene=%s impl=map_ref median_ns=%.3f cv_pct=%.3f\n",
                scene, sr.median_ns, sr.cv_pct);
    std::printf("MEDIA_JITTER_REF_RATIO scene=%s go2cpp_over_map_ref=%.3f\n", scene,
                so.median_ns / sr.median_ns);
    return parity_ok;
}

}  // namespace

int main(int argc, char** argv) {
    const int rounds = argc > 1 ? std::atoi(argv[1]) : 5;
    const long packets = argc > 2 ? std::atol(argv[2]) : kDefaultPackets;
    if (rounds <= 0 || packets <= 0) {
        std::printf("usage: bench_jitter_ref [rounds] [packets]\n");
        return 2;
    }

    // 与历史基准完全相同的配置（含 adaptive=true / startup_buffering=true）。
    JitterBufferConfig config;
    config.capacity = 512;
    config.max_payload_bytes = kPayloadBytes;
    config.base_delay_ns = 20'000'000;
    config.min_delay_ns = 10'000'000;
    config.adaptive = true;
    config.startup_buffering = true;

    std::vector<std::uint8_t> payload(kPayloadBytes, 0x7E);
    PrintEnv();
    std::printf("MEDIA_JITTER_REF_BEGIN rounds=%d packets=%ld payload_bytes=%zu\n", rounds, packets,
                payload.size());

    bool ok = true;
    ok = RunScene<JitterBuffer, JitterRefBuffer>(
             "sequential", rounds, config,
             [&](auto& buffer) { return RunSequential(buffer, packets, payload); }) &&
         ok;
    ok = RunScene<JitterBuffer, JitterRefBuffer>(
             "reorder_loss", rounds, config,
             [&](auto& buffer) { return RunReorderLoss(buffer, packets, payload); }) &&
         ok;

    std::printf("MEDIA_JITTER_REF_DONE parity_ok=%d\n", ok ? 1 : 0);
    return ok ? 0 : 1;
}
