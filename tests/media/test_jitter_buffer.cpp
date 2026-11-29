/**
 * @file test_jitter_buffer.cpp
 * @brief `JitterBuffer` 的功能、随机与压测：顺序/乱序/重复/丢包/迟到/断流/
 *        32 位回绕/抖动模拟（±50ms，1e5 帧）/1e6 帧吞吐/内存有界/零分配。
 * @details 全部用例都是确定性的（固定种子的 `mt19937` 或纯整数序列），
 *          因此失败可精确复现；时间用模拟纳秒时钟，不 sleep。
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "go2cpp/media/jitter_buffer.hpp"
#include "go2cpp/media/stats.hpp"
#include "media_test_util.hpp"
#include "../../bench/media/jitter_ref.hpp"

#if defined(__GLIBC__)
#include <malloc.h>
#endif

// `media_test_util.hpp` 提供 CHECK / CHECK_EQ / CHECK_GE；这里补一个 LE（语义相同：
// 不中断、计一次检查），供「上界」断言使用。
#define MEDIA_CHECK_LE(actual, bound) MEDIA_CHECK((actual) <= (bound))

namespace {

using namespace go2cpp::media;

using Clock = std::chrono::steady_clock;

/// @brief 1 毫秒对应的纳秒数。
constexpr std::int64_t kMsNs = 1'000'000;

/// @brief 30fps 的帧间隔（纳秒）。
constexpr std::int64_t kFrameNs = 33'333'333;

/// @brief 从某个时间点起的纳秒耗时。
double NsSince(Clock::time_point start) {
    return std::chrono::duration<double, std::nano>(Clock::now() - start).count();
}

/// @brief 当前进程已分配的堆字节数（glibc；其他平台返回 0）。
std::size_t HeapInUse() {
#if defined(__GLIBC__)
    return mallinfo2().uordblks;
#else
    return 0;
#endif
}

/// @brief 构造一段可校验负载：前 4 字节是小端 seq。
std::vector<std::uint8_t> MakePayload(std::uint32_t seq, std::size_t bytes) {
    std::vector<std::uint8_t> data(bytes, 0);
    if (bytes >= 4) {
        std::memcpy(data.data(), &seq, 4);
    }
    for (std::size_t i = 4; i < bytes; ++i) {
        data[i] = static_cast<std::uint8_t>((seq * 7U + i) & 0xFFU);
    }
    return data;
}

/// @brief 负载前 4 字节解出的 seq。
std::uint32_t PayloadSeq(const JitterPacketView& view) {
    std::uint32_t seq = 0;
    if (view.bytes >= 4 && view.data != nullptr) {
        std::memcpy(&seq, view.data, 4);
    }
    return seq;
}

// ---------------------------------------------------------------------------
// 场景 1：顺序流（基线）
// ---------------------------------------------------------------------------
void TestInOrder() {
    JitterBufferConfig config;
    config.startup_buffering = false;
    JitterBuffer buffer(config);
    MEDIA_CHECK_EQ(buffer.capacity(), 512U);

    constexpr std::uint32_t kFrames = 2000;
    const std::vector<std::uint8_t> payload = MakePayload(0, 1200);
    std::uint32_t expected = 0;
    std::uint64_t delivered = 0;

    for (std::uint32_t i = 0; i < kFrames; ++i) {
        const std::int64_t now = static_cast<std::int64_t>(i) * kFrameNs;
        MEDIA_CHECK(buffer.Push(i, i * 3000U, payload.data(), payload.size(), now) ==
                    PushResult::kAccepted);
        JitterPacketView view;
        while (buffer.Pop(&view, now) == PopResult::kOk) {
            MEDIA_CHECK_EQ(view.seq, expected);
            MEDIA_CHECK(!view.late);
            expected = view.seq + 1;
            ++delivered;
        }
    }
    MEDIA_CHECK_EQ(delivered, static_cast<std::uint64_t>(kFrames));
    MEDIA_CHECK_EQ(buffer.buffered(), 0U);

    const JitterStats stats = buffer.Snapshot();
    MEDIA_CHECK_EQ(stats.received, static_cast<std::uint64_t>(kFrames));
    MEDIA_CHECK_EQ(stats.delivered, static_cast<std::uint64_t>(kFrames));
    MEDIA_CHECK_EQ(stats.duplicates, 0U);
    MEDIA_CHECK_EQ(stats.dropped_late, 0U);
    MEDIA_CHECK_EQ(stats.lost_packets, 0U);
    MEDIA_CHECK_EQ(stats.gap_events, 0U);
    std::printf("  [in-order] %u frames, target=%.2fms jitter=%.2fms\n",
                static_cast<unsigned>(kFrames), static_cast<double>(stats.target_delay_ns) / 1e6,
                static_cast<double>(stats.jitter_ns) / 1e6);
}

// ---------------------------------------------------------------------------
// 场景 2：负载完整性（不同长度 93..1488B，逆序到达，零拷贝内容逐字节一致）
// ---------------------------------------------------------------------------
void TestPayloadIntegrity() {
    JitterBufferConfig config;
    JitterBuffer buffer(config);

    constexpr int kCount = 16;
    std::vector<std::vector<std::uint8_t>> payloads;
    payloads.reserve(kCount);
    std::size_t total = 0;
    for (int i = 0; i < kCount; ++i) {
        payloads.push_back(MakePayload(static_cast<std::uint32_t>(i),
                                       static_cast<std::size_t>(i + 1) * 93));
        total += payloads.back().size();
    }
    MEDIA_CHECK_GE(total, 7000U);

    const std::int64_t now = 0;
    // 完全逆序到达：15, 14, ... 0。
    for (int i = kCount - 1; i >= 0; --i) {
        MEDIA_CHECK(buffer.Push(static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(i) * 3000U,
                                payloads[static_cast<std::size_t>(i)].data(),
                                payloads[static_cast<std::size_t>(i)].size(),
                                0) == PushResult::kAccepted);
    }
    const std::int64_t later = now + 200 * kMsNs;
    for (int i = 0; i < kCount; ++i) {
        JitterPacketView view;
        MEDIA_CHECK(buffer.Pop(&view, later) == PopResult::kOk);
        MEDIA_CHECK_EQ(view.seq, static_cast<std::uint32_t>(i));
        MEDIA_CHECK_EQ(view.bytes, payloads[static_cast<std::size_t>(i)].size());
        MEDIA_CHECK(std::memcmp(view.data, payloads[static_cast<std::size_t>(i)].data(),
                                view.bytes) == 0);
        MEDIA_CHECK_EQ(PayloadSeq(view), static_cast<std::uint32_t>(i));
    }
    std::printf("  [payload] %d sizes 93..1488B, reverse arrival -> byte-identical\n", kCount);
}

// ---------------------------------------------------------------------------
// 场景 3：窗口内乱序（块内 32 帧 Fisher-Yates 打乱，2000 帧全部按序交付）
// ---------------------------------------------------------------------------
void TestReorder() {
    JitterBufferConfig config;
    config.startup_buffering = false;
    config.capacity = 256;
    JitterBuffer buffer(config);

    constexpr std::uint32_t kFrames = 2048;
    constexpr std::uint32_t kBlock = 32;
    static_assert(kFrames % kBlock == 0, "块必须整除帧数");

    const std::vector<std::uint8_t> payload = MakePayload(1, 1200);
    std::uint32_t expected = 0;
    std::uint64_t delivered = 0;
    std::int64_t now = 0;
    std::uint32_t state = 0x12345678U;

    for (std::uint32_t base = 0; base < kFrames; base += kBlock) {
        std::uint32_t order[kBlock];
        for (std::uint32_t i = 0; i < kBlock; ++i) {
            order[i] = base + i;
        }
        // Fisher-Yates（LCG 代替 std::shuffle，保证跨标准库实现可复现）。
        for (std::uint32_t i = kBlock - 1; i > 0; --i) {
            state = state * 1664525U + 1013904223U;
            const std::uint32_t j = state % (i + 1);
            const std::uint32_t tmp = order[i];
            order[i] = order[j];
            order[j] = tmp;
        }
        for (std::uint32_t i = 0; i < kBlock; ++i) {
            const std::uint32_t seq = order[i];
            MEDIA_CHECK(buffer.Push(seq, seq * 3000U, payload.data(), payload.size(), now) ==
                        PushResult::kAccepted);
        }
        now += 40 * kMsNs;
        JitterPacketView view;
        for (;;) {
            const PopResult result = buffer.Pop(&view, now);
            if (result != PopResult::kOk) {
                break;
            }
            MEDIA_CHECK_EQ(view.seq, expected);
            expected = view.seq + 1;
            ++delivered;
        }
    }

    MEDIA_CHECK_EQ(delivered, static_cast<std::uint64_t>(kFrames));
    const JitterStats stats = buffer.Snapshot();
    MEDIA_CHECK_EQ(stats.dropped_late, 0U);
    MEDIA_CHECK_EQ(stats.lost_packets, 0U);
    MEDIA_CHECK_EQ(stats.discontinuities, 0U);
    MEDIA_CHECK_GE(stats.reordered, 500U);
    MEDIA_CHECK_GE(stats.max_buffered, 8U);
    std::printf("  [reorder] %u frames shuffled in blocks of %u, delivered=%llu "
                "reordered=%llu max_buffered=%llu\n",
                static_cast<unsigned>(kFrames), static_cast<unsigned>(kBlock),
                static_cast<unsigned long long>(delivered),
                static_cast<unsigned long long>(stats.reordered),
                static_cast<unsigned long long>(stats.max_buffered));
}

// ---------------------------------------------------------------------------
// 场景 4：重复包（每包发 3 次，只交付一次）
// ---------------------------------------------------------------------------
void TestDuplicate() {
    JitterBufferConfig config;
    config.startup_buffering = false;
    JitterBuffer buffer(config);

    constexpr std::uint32_t kFrames = 500;
    constexpr std::uint32_t kCopies = 3;
    const std::vector<std::uint8_t> payload = MakePayload(2, 1200);
    std::uint32_t expected = 0;
    std::uint64_t delivered = 0;

    for (std::uint32_t i = 0; i < kFrames; ++i) {
        const std::int64_t now = static_cast<std::int64_t>(i) * kFrameNs;
        for (std::uint32_t copy = 0; copy < kCopies; ++copy) {
            const PushResult result =
                buffer.Push(i, i * 3000U, payload.data(), payload.size(), now + copy);
            if (copy == 0) {
                MEDIA_CHECK(result == PushResult::kAccepted);
            } else {
                MEDIA_CHECK(result == PushResult::kDuplicate);
            }
        }
        JitterPacketView view;
        while (buffer.Pop(&view, now) == PopResult::kOk) {
            MEDIA_CHECK_EQ(view.seq, expected);
            expected = view.seq + 1;
            ++delivered;
        }
    }
    MEDIA_CHECK_EQ(delivered, static_cast<std::uint64_t>(kFrames));
    const JitterStats stats = buffer.Snapshot();
    MEDIA_CHECK_EQ(stats.duplicates, static_cast<std::uint64_t>(kFrames) * (kCopies - 1));
    std::printf("  [duplicate] %u frames x%u copies -> delivered=%llu duplicates=%llu\n",
                static_cast<unsigned>(kFrames), kCopies,
                static_cast<unsigned long long>(delivered),
                static_cast<unsigned long long>(stats.duplicates));
}

// ---------------------------------------------------------------------------
// 场景 5：随机丢包 5%（丢的包被检测为空洞，其余全部按序交付）
// ---------------------------------------------------------------------------
void TestLoss() {
    JitterBufferConfig config;
    config.startup_buffering = false;
    JitterBuffer buffer(config);

    constexpr std::uint32_t kFrames = 2000;
    constexpr std::uint32_t kDropEvery = 20;  // 5%
    const std::vector<std::uint8_t> payload = MakePayload(3, 1200);
    std::uint32_t expected = 0;
    std::uint64_t delivered = 0;
    std::uint64_t dropped = 0;

    for (std::uint32_t i = 0; i < kFrames; ++i) {
        const std::int64_t now = static_cast<std::int64_t>(i) * kFrameNs;
        if ((i % kDropEvery) != (kDropEvery - 1)) {
            buffer.Push(i, i * 3000U, payload.data(), payload.size(), now);
        } else {
            ++dropped;
        }
        JitterPacketView view;
        for (;;) {
            const PopResult result = buffer.Pop(&view, now);
            if (result != PopResult::kOk) {
                break;
            }
            // 丢包会让交付序号跳跃：断言「单调且跳过的一定是被丢的」，
            // 不能断言 view.seq 与一个连续 expected 相等。
            MEDIA_CHECK_GE(view.seq, expected);
            MEDIA_CHECK((view.seq % kDropEvery) != (kDropEvery - 1));
            expected = view.seq + 1;
            ++delivered;
        }
    }
    MEDIA_CHECK_EQ(delivered + dropped, static_cast<std::uint64_t>(kFrames));
    const JitterStats stats = buffer.Snapshot();
    // 最后一个被丢的包后面没有更晚的包，永远不会被判定为空洞，因此允许差 1。
    MEDIA_CHECK_GE(stats.lost_packets, dropped > 0 ? dropped - 1 : 0);
    MEDIA_CHECK_LE(stats.lost_packets, dropped);
    MEDIA_CHECK_GE(stats.gap_events, dropped > 0 ? dropped - 1 : 0);
    std::printf("  [loss] %u frames, dropped=%llu delivered=%llu lost_packets=%llu gaps=%llu\n",
                static_cast<unsigned>(kFrames), static_cast<unsigned long long>(dropped),
                static_cast<unsigned long long>(delivered),
                static_cast<unsigned long long>(stats.lost_packets),
                static_cast<unsigned long long>(stats.gap_events));
}

// ---------------------------------------------------------------------------
// 场景 6：连续丢 10 个（一次跳过整段空洞，不需要 10 个 tick）
// ---------------------------------------------------------------------------
void TestBurstLoss() {
    JitterBufferConfig config;
    config.startup_buffering = false;
    JitterBuffer buffer(config);

    const std::vector<std::uint8_t> payload = MakePayload(4, 1200);
    // 先投 10 个正常包并取走。
    for (std::uint32_t i = 0; i < 10; ++i) {
        const std::int64_t now = static_cast<std::int64_t>(i) * kFrameNs;
        buffer.Push(i, i * 3000U, payload.data(), payload.size(), now);
        JitterPacketView view;
        while (buffer.Pop(&view, now) == PopResult::kOk) {
        }
    }
    // 序号 10..19 全丢，直接发 20（时间必须晚于前 10 个包，避免时钟倒退）。
    const std::int64_t now = 400 * kMsNs;
    MEDIA_CHECK(buffer.Push(20, 20 * 3000U, payload.data(), payload.size(), now) ==
                PushResult::kAccepted);
    // 第一次 Pop：空洞未超时 -> kEmpty。
    JitterPacketView view;
    MEDIA_CHECK(buffer.Pop(&view, now) == PopResult::kEmpty);
    // 超时后一次调用应连续跳过 10 个空洞并交付 seq=20。
    const std::int64_t later = now + 100 * kMsNs;
    const PopResult result = buffer.Pop(&view, later);
    MEDIA_CHECK(result == PopResult::kOk);
    MEDIA_CHECK_EQ(view.seq, 20U);
    const JitterStats stats = buffer.Snapshot();
    MEDIA_CHECK_EQ(stats.lost_packets, 10U);
    MEDIA_CHECK_EQ(stats.gap_events, 10U);
    std::printf("  [burst-loss] 10 consecutive gaps skipped in one Pop, lost=%llu\n",
                static_cast<unsigned long long>(stats.lost_packets));
}

// ---------------------------------------------------------------------------
// 场景 7：迟到帧（默认丢弃 / deliver_late 补发）
// ---------------------------------------------------------------------------
void TestLate() {
    const std::vector<std::uint8_t> payload = MakePayload(5, 1200);

    {
        JitterBufferConfig config;
        config.startup_buffering = false;
        config.capacity = 64;
        JitterBuffer buffer(config);
        // 先交付 seq 0..4。
        for (std::uint32_t i = 0; i < 5; ++i) {
            const std::int64_t now = static_cast<std::int64_t>(i) * kFrameNs;
            buffer.Push(i, i * 3000U, payload.data(), payload.size(), now);
            JitterPacketView view;
            while (buffer.Pop(&view, now) == PopResult::kOk) {
            }
        }
        // seq 2 迟到（已经交付过）。
        const PushResult result = buffer.Push(2, 2 * 3000U, payload.data(), payload.size(), 200);
        MEDIA_CHECK(result == PushResult::kDroppedLate);
        MEDIA_CHECK_EQ(buffer.Snapshot().dropped_late, 1U);
        // 超窗口的迟到（差值 > late_tolerance=64）同样丢弃。
        MEDIA_CHECK(buffer.Push(0xFFFFF000U, 0, payload.data(), payload.size(), 200) ==
                    PushResult::kDroppedLate);
        MEDIA_CHECK_EQ(buffer.Snapshot().dropped_late, 2U);
        std::printf("  [late] drop policy: dropped_late=%llu\n",
                    static_cast<unsigned long long>(buffer.Snapshot().dropped_late));
    }

    {
        JitterBufferConfig config;
        config.startup_buffering = false;
        config.capacity = 64;
        config.deliver_late = true;
        JitterBuffer buffer(config);
        for (std::uint32_t i = 0; i < 5; ++i) {
            const std::int64_t now = static_cast<std::int64_t>(i) * kFrameNs;
            buffer.Push(i, i * 3000U, payload.data(), payload.size(), now);
            JitterPacketView view;
            while (buffer.Pop(&view, now) == PopResult::kOk) {
            }
        }
        const std::int64_t now = 10 * kMsNs;
        MEDIA_CHECK(buffer.Push(3, 3 * 3000U, payload.data(), payload.size(), now) ==
                    PushResult::kLateQueued);
        JitterPacketView view;
        MEDIA_CHECK(buffer.Pop(&view, now) == PopResult::kLateDelivered);
        MEDIA_CHECK_EQ(view.seq, 3U);
        MEDIA_CHECK(view.late);
        MEDIA_CHECK_EQ(view.bytes, payload.size());
        MEDIA_CHECK_EQ(buffer.Snapshot().late_delivered, 1U);
        MEDIA_CHECK_GE(buffer.allocated_bytes(), 64U * 1536U + 8U * 1536U);
        std::printf("  [late] deliver policy: late_delivered=%llu bytes=%zu\n",
                    static_cast<unsigned long long>(buffer.Snapshot().late_delivered),
                    buffer.allocated_bytes());
    }
}

// ---------------------------------------------------------------------------
// 场景 8：断流重锚（序号跳变超过容量）
// ---------------------------------------------------------------------------
void TestDiscontinuity() {
    JitterBufferConfig config;
    config.startup_buffering = false;
    config.capacity = 128;
    JitterBuffer buffer(config);
    const std::vector<std::uint8_t> payload = MakePayload(6, 1200);

    for (std::uint32_t i = 0; i < 10; ++i) {
        const std::int64_t now = static_cast<std::int64_t>(i) * kFrameNs;
        buffer.Push(i, i * 3000U, payload.data(), payload.size(), now);
        JitterPacketView view;
        while (buffer.Pop(&view, now) == PopResult::kOk) {
        }
    }
    // 跳到 5000：差值 4990 >= capacity(128) -> 判定流重启。
    const PushResult jump = buffer.Push(5000, 5000 * 3000U, payload.data(), payload.size(),
                                        static_cast<std::int64_t>(20 * kFrameNs));
    MEDIA_CHECK(jump == PushResult::kDiscontinuity);
    MEDIA_CHECK_EQ(buffer.next_seq(), 5000U);
    MEDIA_CHECK_EQ(buffer.Snapshot().discontinuities, 1U);
    // 重置后继续按序交付。
    JitterPacketView view;
    MEDIA_CHECK(buffer.Pop(&view, 100 * kMsNs) == PopResult::kOk);
    MEDIA_CHECK_EQ(view.seq, 5000U);
    std::printf("  [discontinuity] jump 9 -> 5000 detected, next_seq=%u\n", buffer.next_seq());
}

// ---------------------------------------------------------------------------
// 场景 9：32 位序号回绕
// ---------------------------------------------------------------------------
void TestWrapAround() {
    JitterBufferConfig config;
    config.startup_buffering = false;
    JitterBuffer buffer(config);
    const std::vector<std::uint8_t> payload = MakePayload(7, 1200);

    constexpr std::uint32_t kStart = 0xFFFFFF00U;
    constexpr std::uint32_t kFrames = 600;  // 跨越 0xFFFFFFFF -> 0x00000000
    std::uint32_t expected = kStart;
    std::uint64_t delivered = 0;

    for (std::uint32_t i = 0; i < kFrames; ++i) {
        const std::uint32_t seq = kStart + i;  // 自然回绕
        const std::int64_t now = static_cast<std::int64_t>(i) * kFrameNs;
        MEDIA_CHECK(buffer.Push(seq, seq * 3000U, payload.data(), payload.size(), now) ==
                    PushResult::kAccepted);
        JitterPacketView view;
        while (buffer.Pop(&view, now) == PopResult::kOk) {
            MEDIA_CHECK_EQ(view.seq, expected);
            expected = view.seq + 1;
            ++delivered;
        }
    }
    MEDIA_CHECK_EQ(delivered, static_cast<std::uint64_t>(kFrames));
    MEDIA_CHECK_EQ(buffer.Snapshot().discontinuities, 0U);
    std::printf("  [wrap] %u frames from 0x%08X, delivered=%llu, no false discontinuity\n",
                static_cast<unsigned>(kFrames), kStart,
                static_cast<unsigned long long>(delivered));
}

// ---------------------------------------------------------------------------
// 场景 10：非法输入与配置规范化
// ---------------------------------------------------------------------------
void TestInvalid() {
    {
        JitterBufferConfig config;
        config.capacity = 0;           // -> 8
        config.max_payload_bytes = 0;  // -> 64
        config.timestamp_hz = 0;       // -> 90000
        config.min_delay_ns = 5 * kMsNs;
        config.max_delay_ns = 1 * kMsNs;  // < min -> 被抬到 min
        config.base_delay_ns = 0;         // -> min
        JitterBuffer buffer(config);
        MEDIA_CHECK_EQ(buffer.capacity(), 8U);
        MEDIA_CHECK_GE(buffer.target_delay_ns(), 5 * kMsNs);
        MEDIA_CHECK_GE(buffer.allocated_bytes(), 8U * 64U);
        std::printf("  [invalid] normalized capacity=%u target=%.2fms bytes=%zu\n",
                    buffer.capacity(), static_cast<double>(buffer.target_delay_ns()) / 1e6,
                    buffer.allocated_bytes());
    }
    {
        JitterBufferConfig config;
        JitterBuffer buffer(config);
        const std::uint8_t byte = 0;
        MEDIA_CHECK(buffer.Push(0, 0, nullptr, 10, 0) == PushResult::kDroppedInvalid);
        MEDIA_CHECK(buffer.Push(0, 0, &byte, 0, 0) == PushResult::kDroppedInvalid);
        std::vector<std::uint8_t> huge(70000, 0);
        MEDIA_CHECK(buffer.Push(0, 0, huge.data(), huge.size(), 0) == PushResult::kDroppedInvalid);
        MEDIA_CHECK_EQ(buffer.Snapshot().dropped_invalid, 3U);
        // 空缓冲 Pop 必须是 kEmpty（不能崩、不能返回脏 view）。
        JitterPacketView view;
        MEDIA_CHECK(buffer.Pop(&view, 0) == PopResult::kEmpty);
        MEDIA_CHECK(buffer.Pop(nullptr, 0) == PopResult::kEmpty);
        // 时间倒退不应触发异常交付。
        buffer.Push(1, 1, &byte, 1, 1000);
        MEDIA_CHECK(buffer.Pop(&view, 500) == PopResult::kEmpty);
        MEDIA_CHECK(buffer.PopFlush(&view, 500) == PopResult::kOk);
        std::printf("  [invalid] invalid payloads rejected, empty/regress safe\n");
    }
}

// ---------------------------------------------------------------------------
// 场景 11：抖动模拟 ±50ms（1e5 帧，乱序到达，自适应深度）
// ---------------------------------------------------------------------------
void TestJitter() {
    JitterBufferConfig config;
    config.capacity = 512;
    config.startup_buffering = true;
    JitterBuffer buffer(config);

    constexpr std::uint32_t kFrames = 100'000;
    constexpr std::int64_t kJitterNs = 50 * kMsNs;

    struct Arrival {
        std::int64_t arrive_ns;
        std::uint32_t seq;
        std::uint32_t timestamp;
    };

    std::mt19937 rng(20261101U);
    std::uniform_int_distribution<std::int64_t> jitter(-kJitterNs, kJitterNs);
    std::vector<Arrival> arrivals(kFrames);
    for (std::uint32_t i = 0; i < kFrames; ++i) {
        const std::int64_t send = static_cast<std::int64_t>(i) * kFrameNs;
        std::int64_t arrive = send + jitter(rng);
        if (arrive < 0) {
            arrive = 0;
        }
        arrivals[i] = Arrival{arrive, i, i * 3000U};
    }
    std::sort(arrivals.begin(), arrivals.end(), [](const Arrival& a, const Arrival& b) {
        return a.arrive_ns < b.arrive_ns;
    });

    std::vector<std::uint8_t> payload(1200, 0xA5);
    LatencyRecorder held;
    std::uint32_t cursor = 0;
    std::uint32_t expected = 0;
    std::uint64_t delivered = 0;
    std::uint64_t violations = 0;
    std::uint64_t late_drops = 0;
    const std::uint32_t ticks = kFrames + 400;

    for (std::uint32_t tick = 0; tick < ticks; ++tick) {
        const std::int64_t render = static_cast<std::int64_t>(tick) * kFrameNs;
        while (cursor < kFrames && arrivals[cursor].arrive_ns <= render) {
            const Arrival& arrival = arrivals[cursor];
            ++cursor;
            if (buffer.Push(arrival.seq, arrival.timestamp, payload.data(), payload.size(),
                            arrival.arrive_ns) == PushResult::kDroppedLate) {
                ++late_drops;
            }
        }
        JitterPacketView view;
        for (;;) {
            const PopResult result = buffer.Pop(&view, render);
            if (result != PopResult::kOk) {
                break;
            }
            if (view.seq != expected) {
                ++violations;
            }
            expected = view.seq + 1;
            ++delivered;
            held.Add(static_cast<double>(view.held_ns) / 1e6);
        }
    }

    const JitterStats stats = buffer.Snapshot();
    const double delivery_ratio = static_cast<double>(delivered) / static_cast<double>(kFrames);
    MEDIA_CHECK_EQ(violations, 0U);
    MEDIA_CHECK_GE(delivery_ratio, 0.995);
    MEDIA_CHECK_EQ(delivered, stats.delivered);
    // 深度自适应：target = base(20ms) + 2 x J，J 是 |D| 的 EWMA（本模拟约 35ms），
    // 所以 target 应在 80~200ms；同时必须显著大于零抖动时的 20ms。
    MEDIA_CHECK_GE(stats.jitter_ns, 20 * kMsNs);
    MEDIA_CHECK_LE(stats.jitter_ns, 80 * kMsNs);
    MEDIA_CHECK_GE(stats.target_delay_ns, 20 * kMsNs + stats.jitter_ns);
    MEDIA_CHECK_GE(stats.target_delay_ns, 60 * kMsNs);
    MEDIA_CHECK_LE(stats.target_delay_ns, 400 * kMsNs);
    MEDIA_CHECK_GE(stats.reordered, 1000U);

    std::printf(
        "  [jitter] %u frames +-50ms: delivered=%.3f%% violations=%llu late_drops=%llu "
        "reordered=%llu target=%.2fms jitter=%.2fms held p50=%.2f p99=%.2f max=%.2f ms\n",
        static_cast<unsigned>(kFrames), delivery_ratio * 100.0,
        static_cast<unsigned long long>(violations),
        static_cast<unsigned long long>(late_drops),
        static_cast<unsigned long long>(stats.reordered),
        static_cast<double>(stats.target_delay_ns) / 1e6,
        static_cast<double>(stats.jitter_ns) / 1e6, held.p50(), held.p99(), held.max());
    MEDIA_CHECK_LE(held.p99(), 400.0);
}

// ---------------------------------------------------------------------------
// 场景 12：压测 1e6 帧 + 内存有界 + 零分配 + ns 级吞吐
// ---------------------------------------------------------------------------
void BenchAndMemory() {
    JitterBufferConfig config;
    config.capacity = 512;
    config.startup_buffering = false;
    JitterBuffer buffer(config);

    const std::size_t fixed_bytes = buffer.allocated_bytes();
    const std::size_t heap_before = HeapInUse();

    constexpr std::size_t kBytes = 1200;
    std::vector<std::uint8_t> payload(kBytes, 0x5A);
    constexpr std::uint32_t kBatch = 480;      // < capacity，避免覆盖
    constexpr std::uint32_t kBatches = 2200;   // 1.056e6 次 push
    constexpr std::uint32_t kTotal = kBatch * kBatches;

    std::uint32_t seq = 0;
    std::int64_t now = 0;
    double push_ns = 0.0;
    double pop_ns = 0.0;
    std::uint64_t pushed = 0;
    std::uint64_t popped = 0;
    std::uint64_t push_rejects = 0;
    std::uint64_t order_violations = 0;
    std::uint32_t expected = 0;

    for (std::uint32_t batch = 0; batch < kBatches; ++batch) {
        const auto push_start = Clock::now();
        for (std::uint32_t i = 0; i < kBatch; ++i) {
            // 计时循环内不做 MEDIA_CHECK（宏会自增全局计数，污染 ns 级测量）。
            if (buffer.Push(seq, seq * 3000U, payload.data(), payload.size(), now) !=
                PushResult::kAccepted) {
                ++push_rejects;
            }
            ++seq;
            ++pushed;
            now += kFrameNs;
        }
        push_ns += NsSince(push_start);

        const auto pop_start = Clock::now();
        JitterPacketView view;
        for (;;) {
            const PopResult result = buffer.PopFlush(&view, now);
            if (result != PopResult::kOk) {
                break;
            }
            if (view.seq != expected) {
                ++order_violations;
            }
            expected = view.seq + 1;
            ++popped;
        }
        pop_ns += NsSince(pop_start);
    }

    const std::size_t heap_after = HeapInUse();
    const std::size_t fixed_after = buffer.allocated_bytes();

    MEDIA_CHECK_EQ(pushed, static_cast<std::uint64_t>(kTotal));
    MEDIA_CHECK_EQ(popped, static_cast<std::uint64_t>(kTotal));
    MEDIA_CHECK_EQ(push_rejects, 0U);
    MEDIA_CHECK_EQ(order_violations, 0U);
    MEDIA_CHECK_EQ(fixed_bytes, fixed_after);
    MEDIA_CHECK_EQ(buffer.buffered(), 0U);

    const double push_per = push_ns / static_cast<double>(pushed);
    const double pop_per = pop_ns / static_cast<double>(popped);
    std::printf(
        "  [stress] %u push / %u pop: push=%.2f ns pop=%.2f ns  (%.2f Mpps / %.2f Mpps)\n",
        static_cast<unsigned>(pushed), static_cast<unsigned>(popped), push_per, pop_per,
        1e3 / push_per, 1e3 / pop_per);
    std::printf("  [memory] fixed=%zu B (meta+payload), heap delta=%lld B\n", fixed_after,
                static_cast<long long>(heap_after) - static_cast<long long>(heap_before));

    // 内存有界：固定字节数不随流量变化；堆增长只允许是 printf/getenv 这类一次性噪声。
    MEDIA_CHECK_LE(heap_after > heap_before ? heap_after - heap_before : 0, 256U * 1024U);
    MEDIA_CHECK_LE(fixed_after, 2U * 1024U * 1024U);

    // ns 级：1.2KB memcpy 的下限约 12~25ns（L1/L2），索引开销应在个位数 ns。
    MEDIA_CHECK_LE(push_per, 120.0);
    MEDIA_CHECK_LE(pop_per, 60.0);
}

// ---------------------------------------------------------------------------
// 基线：memcpy 吞吐与缓存延迟（用于「离物理下限几倍」的换算）
// ---------------------------------------------------------------------------
void BenchBaselines() {
    {
        constexpr std::size_t kBytes = 1200;
        std::vector<std::uint8_t> src(kBytes, 1);
        std::vector<std::uint8_t> dst(kBytes, 0);
        constexpr std::uint32_t kIters = 1'000'000;
        const auto start = Clock::now();
        for (std::uint32_t i = 0; i < kIters; ++i) {
            std::memcpy(dst.data(), src.data(), kBytes);
            dst[i & 31U] = static_cast<std::uint8_t>(dst[i & 31U] + 1U);
        }
        const double ns = NsSince(start) / static_cast<double>(kIters);
        std::printf("  [baseline] memcpy(1200B) = %.2f ns (%.1f GB/s effective)\n", ns,
                    2.0 * static_cast<double>(kBytes) / ns);
    }
    {
        constexpr std::size_t kBytes = 1U << 20;  // 1MB
        std::vector<std::uint8_t> src(kBytes, 1);
        std::vector<std::uint8_t> dst(kBytes, 0);
        constexpr std::uint32_t kIters = 500;
        const auto start = Clock::now();
        for (std::uint32_t i = 0; i < kIters; ++i) {
            std::memcpy(dst.data(), src.data(), kBytes);
            dst[i] = static_cast<std::uint8_t>(dst[i] + 1U);
        }
        const double ns = NsSince(start);
        const double gbs = 2.0 * static_cast<double>(kBytes) * kIters / ns;
        std::printf("  [baseline] memcpy(1MB) = %.1f GB/s (read+write)\n", gbs);
    }
    {
        // 指针追逐：测三级缓存的实际延迟（数组大小决定工作集）。
        const std::uint32_t sizes[] = {4U * 1024U, 256U * 1024U, 8U * 1024U * 1024U};
        const char* names[] = {"L1(4KB)", "L2(256KB)", "L3(8MB)"};
        for (int index = 0; index < 3; ++index) {
            const std::size_t count = sizes[index] / sizeof(std::uint32_t);
            std::vector<std::uint32_t> next(count);
            for (std::size_t i = 0; i < count; ++i) {
                next[i] = static_cast<std::uint32_t>((i * 167U + 13U) % count);
            }
            constexpr std::uint32_t kSteps = 2'000'000;
            std::uint32_t cursor = 0;
            const auto start = Clock::now();
            for (std::uint32_t step = 0; step < kSteps; ++step) {
                cursor = next[cursor];
            }
            const double ns = NsSince(start) / static_cast<double>(kSteps);
            std::printf("  [baseline] pointer-chase %s = %.2f ns/load (cursor=%u)\n", names[index],
                        ns, cursor);
        }
    }
}

// ---------------------------------------------------------------------------
// 场景 13：帧级交付（G13）——同一帧所有包到齐才出队、跨帧乱序不越序
// ---------------------------------------------------------------------------
void TestFrameLevelDelivery() {
    FrameJitterConfig config;
    config.capacity = 8;
    config.max_payload_bytes = 1500;
    config.max_frame_bytes = 64 * 1024;
    config.max_packets_per_frame = 32;
    config.target_delay_ns = 50 * kMsNs;
    config.max_wait_ns = 200 * kMsNs;
    config.startup_buffering = false;
    FrameJitterBuffer buffer(config);
    MEDIA_CHECK_EQ(buffer.capacity(), 8U);

    auto push = [&buffer](std::uint32_t seq, std::uint32_t ts, bool marker,
                          std::int64_t arrival_ns, std::int64_t capture_ns,
                          bool first = false) {
        const std::vector<std::uint8_t> data = MakePayload(seq, 1200);
        FrameJitterPacket packet;
        packet.seq = static_cast<std::uint16_t>(seq);
        packet.timestamp = ts;
        packet.marker = marker;
        packet.first = first;
        packet.payload = data.data();
        packet.bytes = data.size();
        packet.arrival_ns = arrival_ns;
        packet.capture_ns = capture_ns;
        return buffer.Push(packet);
    };
    auto packet_seq = [](const FrameJitterFrameView& view, std::size_t index) {
        const std::uint8_t* offset = view.data + index * 1200;
        std::uint32_t seq = 0;
        std::memcpy(&seq, offset, 4);
        return seq;
    };

    // 帧 A（ts=3000, seq 0..2）先到 0/1，缺末包；帧 B（ts=6000, seq 3..5）
    // 全部到齐（且末包先到）。B 不能越过 A 出队。
    MEDIA_CHECK(push(0, 3000, false, 0, 0, true) == FramePushResult::kStored);
    MEDIA_CHECK(push(1, 3000, false, 1 * kMsNs, 0) == FramePushResult::kStored);
    MEDIA_CHECK(push(5, 6000, true, 13 * kMsNs, 10 * kMsNs) == FramePushResult::kStored);
    MEDIA_CHECK(push(3, 6000, false, 11 * kMsNs, 10 * kMsNs, true) == FramePushResult::kStored);
    MEDIA_CHECK(push(4, 6000, false, 12 * kMsNs, 10 * kMsNs) == FramePushResult::kCompleted);

    FrameJitterFrameView view;
    MEDIA_CHECK(buffer.Pop(&view, 100 * kMsNs) == FramePopResult::kEmpty);
    MEDIA_CHECK_EQ(buffer.buffered_frames(), 2U);
    MEDIA_CHECK_EQ(buffer.Snapshot().frames_delivered, 0U);

    // 帧 A 的末包到达：此时才完整。
    MEDIA_CHECK(push(2, 3000, true, 2 * kMsNs, 0) == FramePushResult::kCompleted);

    MEDIA_CHECK(buffer.Pop(&view, 100 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK_EQ(view.rtp_timestamp, 3000U);
    MEDIA_CHECK_EQ(view.bytes, 3600U);
    MEDIA_CHECK_EQ(view.packets, 3U);
    MEDIA_CHECK_EQ(view.first_seq, 0U);
    MEDIA_CHECK_EQ(view.last_seq, 2U);
    MEDIA_CHECK(!view.incomplete);
    MEDIA_CHECK(view.decodable);
    MEDIA_CHECK_EQ(view.render_time_ns, 50 * kMsNs);  // capture=0 → 首包到达时刻兜底
    MEDIA_CHECK_EQ(packet_seq(view, 0), 0U);
    MEDIA_CHECK_EQ(packet_seq(view, 1), 1U);
    MEDIA_CHECK_EQ(packet_seq(view, 2), 2U);

    MEDIA_CHECK(buffer.Pop(&view, 100 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK_EQ(view.rtp_timestamp, 6000U);
    MEDIA_CHECK_EQ(view.bytes, 3600U);
    MEDIA_CHECK_EQ(view.first_seq, 3U);
    MEDIA_CHECK_EQ(view.last_seq, 5U);
    MEDIA_CHECK_EQ(view.render_time_ns, 60 * kMsNs);  // capture=10ms + 50ms
    MEDIA_CHECK_EQ(packet_seq(view, 0), 3U);
    MEDIA_CHECK_EQ(packet_seq(view, 1), 4U);
    MEDIA_CHECK_EQ(packet_seq(view, 2), 5U);
    MEDIA_CHECK(buffer.Pop(&view, 100 * kMsNs) == FramePopResult::kEmpty);

    const FrameJitterStats stats = buffer.Snapshot();
    MEDIA_CHECK_EQ(stats.frames_started, 2U);
    MEDIA_CHECK_EQ(stats.frames_completed, 2U);
    MEDIA_CHECK_EQ(stats.frames_delivered, 2U);
    MEDIA_CHECK_EQ(stats.frames_dropped_incomplete, 0U);

    // 缺包超时：同一帧已到 0/2（marker），缺 1；超过 max_wait 后丢弃整帧。
    FrameJitterBuffer timeout_buffer(config);
    auto push_timeout = [&timeout_buffer](std::uint32_t seq, bool marker,
                                          std::int64_t arrival_ns) {
        const std::vector<std::uint8_t> data = MakePayload(seq, 1200);
        FrameJitterPacket packet;
        packet.seq = static_cast<std::uint16_t>(seq);
        packet.timestamp = 9000;
        packet.marker = marker;
        packet.payload = data.data();
        packet.bytes = data.size();
        packet.arrival_ns = arrival_ns;
        return timeout_buffer.Push(packet);
    };
    MEDIA_CHECK(push_timeout(0, false, 0) == FramePushResult::kStored);
    MEDIA_CHECK(push_timeout(2, true, 2 * kMsNs) == FramePushResult::kStored);
    MEDIA_CHECK(timeout_buffer.Pop(&view, 10 * kMsNs) == FramePopResult::kEmpty);
    MEDIA_CHECK(timeout_buffer.Pop(&view, 200 * kMsNs) == FramePopResult::kDroppedIncomplete);
    MEDIA_CHECK_EQ(timeout_buffer.Snapshot().frames_dropped_incomplete, 1U);
    MEDIA_CHECK_EQ(timeout_buffer.Snapshot().frames_delivered, 0U);
    MEDIA_CHECK_EQ(timeout_buffer.buffered_frames(), 0U);
    std::printf("  [frame-level] A(0..2)+B(3..5): blocked until A complete; timeout drop OK\n");
}

// ---------------------------------------------------------------------------
// 场景 14：缺包策略——NACK 补包、NACK 轮数提前放弃、超时丢弃/不完整交付
// ---------------------------------------------------------------------------
void TestFrameMissingPacketPolicy() {
    FrameJitterConfig config;
    config.capacity = 4;
    config.max_payload_bytes = 1500;
    config.max_frame_bytes = 64 * 1024;
    config.max_packets_per_frame = 16;
    config.target_delay_ns = 50 * kMsNs;
    config.max_wait_ns = 100 * kMsNs;
    config.max_nack_attempts = 2;
    config.startup_buffering = false;

    auto push = [](FrameJitterBuffer& buffer, std::uint32_t seq, bool marker,
                   std::int64_t arrival_ns, bool first = false) {
        const std::vector<std::uint8_t> data = MakePayload(seq, 1200);
        FrameJitterPacket packet;
        packet.seq = static_cast<std::uint16_t>(seq);
        packet.timestamp = 3000;
        packet.marker = marker;
        packet.first = first;
        packet.payload = data.data();
        packet.bytes = data.size();
        packet.arrival_ns = arrival_ns;
        return buffer.Push(packet);
    };

    // ① NACK 补包：缺 seq2，补上后完整交付。
    {
        FrameJitterBuffer buffer(config);
        MEDIA_CHECK(push(buffer, 0, false, 0, true) == FramePushResult::kStored);
        MEDIA_CHECK(push(buffer, 1, false, 1 * kMsNs) == FramePushResult::kStored);
        MEDIA_CHECK(push(buffer, 3, true, 2 * kMsNs) == FramePushResult::kStored);
        FrameJitterFrameView view;
        MEDIA_CHECK(buffer.Pop(&view, 10 * kMsNs) == FramePopResult::kEmpty);

        std::uint16_t missing[8] = {};
        MEDIA_CHECK_EQ(buffer.MissingSeqs(missing, 8), 1U);
        MEDIA_CHECK_EQ(missing[0], 2U);
        buffer.OnNackSent(1);
        MEDIA_CHECK_EQ(buffer.Snapshot().nack_requests, 1U);
        // 只发了一轮 NACK，仍在等待窗口内：继续等。
        MEDIA_CHECK(buffer.Pop(&view, 20 * kMsNs) == FramePopResult::kEmpty);

        MEDIA_CHECK(push(buffer, 2, false, 30 * kMsNs) == FramePushResult::kCompleted);
        MEDIA_CHECK(buffer.Pop(&view, 50 * kMsNs) == FramePopResult::kOk);
        MEDIA_CHECK_EQ(view.bytes, 4U * 1200U);
        MEDIA_CHECK_EQ(view.packets, 4U);
        const FrameJitterStats stats = buffer.Snapshot();
        MEDIA_CHECK_EQ(stats.frames_dropped_incomplete, 0U);
        MEDIA_CHECK_EQ(stats.frames_delivered, 1U);
    }

    // ② NACK 轮数到上限：不再等满 max_wait，提前丢弃。
    {
        FrameJitterBuffer buffer(config);
        MEDIA_CHECK(push(buffer, 0, false, 0, true) == FramePushResult::kStored);
        MEDIA_CHECK(push(buffer, 1, false, 1 * kMsNs) == FramePushResult::kStored);
        MEDIA_CHECK(push(buffer, 3, true, 2 * kMsNs) == FramePushResult::kStored);
        buffer.OnNackSent(1);
        buffer.OnNackSent(1);
        FrameJitterFrameView view;
        MEDIA_CHECK(buffer.Pop(&view, 10 * kMsNs) == FramePopResult::kDroppedIncomplete);
        MEDIA_CHECK_EQ(buffer.Snapshot().frames_dropped_incomplete, 1U);
        MEDIA_CHECK_EQ(buffer.Snapshot().frames_delivered, 0U);
    }

    // ③ deliver_incomplete=true：超时后交付已收部分（上层做 PLC）。
    {
        FrameJitterConfig partial_config = config;
        partial_config.deliver_incomplete = true;
        FrameJitterBuffer buffer(partial_config);
        MEDIA_CHECK(push(buffer, 0, false, 0, true) == FramePushResult::kStored);
        MEDIA_CHECK(push(buffer, 1, false, 1 * kMsNs) == FramePushResult::kStored);
        MEDIA_CHECK(push(buffer, 3, true, 2 * kMsNs) == FramePushResult::kStored);
        FrameJitterFrameView view;
        MEDIA_CHECK(buffer.Pop(&view, 200 * kMsNs) == FramePopResult::kOk);
        MEDIA_CHECK(view.incomplete);
        MEDIA_CHECK(!view.decodable);
        MEDIA_CHECK_EQ(view.bytes, 3U * 1200U);
        MEDIA_CHECK_EQ(view.packets, 3U);
        MEDIA_CHECK_EQ(buffer.Snapshot().incomplete_delivered, 1U);
    }

    // ④ deliver_incomplete=false：超时丢弃并计数。
    {
        FrameJitterBuffer buffer(config);
        MEDIA_CHECK(push(buffer, 0, false, 0, true) == FramePushResult::kStored);
        MEDIA_CHECK(push(buffer, 1, false, 1 * kMsNs) == FramePushResult::kStored);
        MEDIA_CHECK(push(buffer, 3, true, 2 * kMsNs) == FramePushResult::kStored);
        FrameJitterFrameView view;
        MEDIA_CHECK(buffer.Pop(&view, 200 * kMsNs) == FramePopResult::kDroppedIncomplete);
        MEDIA_CHECK_EQ(buffer.Snapshot().frames_dropped_incomplete, 1U);
        MEDIA_CHECK_EQ(buffer.Snapshot().frames_completed, 0U);
    }
    std::printf("  [frame-missing] NACK wait/retransmit, retry-exhaust, incomplete, timeout OK\n");
}

// ---------------------------------------------------------------------------
// 场景 15：参考链——丢参考帧后子帧标记不可解码，关键帧恢复
// ---------------------------------------------------------------------------
/// @brief 帧级测试的推包助手（同一帧的包共享 ts/capture）。
FramePushResult PushFramePacket(FrameJitterBuffer& buffer, std::uint32_t seq,
                                std::uint32_t timestamp, bool marker,
                                std::int64_t arrival_ns, std::int64_t capture_ns,
                                bool keyframe = false, bool is_reference = true,
                                bool first = false, bool has_picture = false,
                                std::uint16_t picture_id = 0,
                                bool has_dependency = false,
                                std::uint16_t depends_on = 0) {
    const std::vector<std::uint8_t> data = MakePayload(seq, 1200);
    FrameJitterPacket packet;
    packet.seq = static_cast<std::uint16_t>(seq);
    packet.timestamp = timestamp;
    packet.marker = marker;
    packet.first = first;
    packet.payload = data.data();
    packet.bytes = data.size();
    packet.arrival_ns = arrival_ns;
    packet.capture_ns = capture_ns;
    packet.keyframe = keyframe;
    packet.is_reference = is_reference;
    packet.has_picture_id = has_picture;
    packet.picture_id = picture_id;
    packet.has_dependency = has_dependency;
    packet.depends_on_picture_id = depends_on;
    return buffer.Push(packet);
}

void TestFrameReferenceChain() {
    FrameJitterConfig config;
    config.capacity = 8;
    config.max_payload_bytes = 1500;
    config.max_frame_bytes = 64 * 1024;
    config.max_packets_per_frame = 16;
    config.target_delay_ns = 50 * kMsNs;
    config.max_wait_ns = 30 * kMsNs;
    config.startup_buffering = false;

    // 显式 picture_id 依赖：F2 丢包被弃 → F3/F4 依赖链断 → F5 关键帧恢复。
    FrameJitterBuffer buffer(config);
    FrameJitterFrameView view;
    // F1：关键帧 p100（ts=3000, seq 0..1）
    MEDIA_CHECK(PushFramePacket(buffer, 0, 3000, false, 0, 0, true, true, true, true, 100) ==
                FramePushResult::kStored);
    MEDIA_CHECK(PushFramePacket(buffer, 1, 3000, true, 1 * kMsNs, 0, true, true, false, true, 100) ==
                FramePushResult::kCompleted);
    // F2：p101 依赖 100（ts=6000, seq 2..3），缺 seq3。
    MEDIA_CHECK(PushFramePacket(buffer, 2, 6000, false, 10 * kMsNs, 10 * kMsNs, false, true, true,
                                true, 101, true, 100) == FramePushResult::kStored);
    // F3：p102 依赖 101（ts=9000, seq 4..5）
    MEDIA_CHECK(PushFramePacket(buffer, 4, 9000, false, 20 * kMsNs, 20 * kMsNs, false, true, true,
                                true, 102, true, 101) == FramePushResult::kStored);
    MEDIA_CHECK(PushFramePacket(buffer, 5, 9000, true, 21 * kMsNs, 20 * kMsNs, false, true, false,
                                true, 102, true, 101) == FramePushResult::kCompleted);
    // F4：p103 依赖 102（ts=12000, seq 6..7）
    MEDIA_CHECK(PushFramePacket(buffer, 6, 12000, false, 30 * kMsNs, 30 * kMsNs, false, true, true,
                                true, 103, true, 102) == FramePushResult::kStored);
    MEDIA_CHECK(PushFramePacket(buffer, 7, 12000, true, 31 * kMsNs, 30 * kMsNs, false, true, false,
                                true, 103, true, 102) == FramePushResult::kCompleted);
    // F5：关键帧 p200（ts=15000, seq 8..9）
    MEDIA_CHECK(PushFramePacket(buffer, 8, 15000, false, 40 * kMsNs, 40 * kMsNs, true, true, true,
                                true, 200) == FramePushResult::kStored);
    MEDIA_CHECK(PushFramePacket(buffer, 9, 15000, true, 41 * kMsNs, 40 * kMsNs, true, true, false,
                                true, 200) == FramePushResult::kCompleted);

    // F1 到点交付（render = 0 + 50ms）。
    MEDIA_CHECK(buffer.Pop(&view, 50 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK(view.decodable);
    MEDIA_CHECK(view.keyframe);
    // F2 缺包超时被弃（first_arrival=10ms, max_wait=30ms → 40ms 已超时）。
    MEDIA_CHECK(buffer.Pop(&view, 50 * kMsNs) == FramePopResult::kDroppedIncomplete);
    // F3（render=70ms）依赖 p101，但 p101 从未交付 → 不可解码。
    MEDIA_CHECK(buffer.Pop(&view, 70 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK(!view.decodable);
    MEDIA_CHECK_EQ(view.picture_id, 102U);
    // F4（render=80ms）依赖 p102；p102 虽交付但不可解码，不能作为参考。
    MEDIA_CHECK(buffer.Pop(&view, 80 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK(!view.decodable);
    // F5 关键帧恢复参考链。
    MEDIA_CHECK(buffer.Pop(&view, 90 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK(view.decodable);
    MEDIA_CHECK(view.keyframe);

    FrameJitterStats stats = buffer.Snapshot();
    MEDIA_CHECK_EQ(stats.frames_dropped_incomplete, 1U);
    MEDIA_CHECK_EQ(stats.undecodable_marked, 2U);
    MEDIA_CHECK_GE(stats.reference_breaks, 1U);
    MEDIA_CHECK_EQ(stats.frames_delivered, 4U);

    // 基础参考链（无 picture_id）：丢一帧 → 后续差分帧不可解码，关键帧恢复。
    FrameJitterBuffer chain(config);
    auto push_chain = [&chain](std::uint32_t seq, std::uint32_t ts, bool marker,
                               std::int64_t arrival_ns, std::int64_t capture_ns,
                               bool keyframe = false, bool is_reference = true,
                               bool first = false) {
        return PushFramePacket(chain, seq, ts, marker, arrival_ns, capture_ns, keyframe,
                               is_reference, first);
    };
    MEDIA_CHECK(push_chain(0, 3000, false, 0, 0, true, true, true) ==
                FramePushResult::kStored);
    MEDIA_CHECK(push_chain(1, 3000, true, 1 * kMsNs, 0, true) == FramePushResult::kCompleted);
    MEDIA_CHECK(push_chain(2, 6000, false, 10 * kMsNs, 10 * kMsNs, false, true, true) ==
                FramePushResult::kStored);
    MEDIA_CHECK(push_chain(4, 9000, false, 20 * kMsNs, 20 * kMsNs, false, true, true) ==
                FramePushResult::kStored);
    MEDIA_CHECK(push_chain(5, 9000, true, 21 * kMsNs, 20 * kMsNs) ==
                FramePushResult::kCompleted);
    MEDIA_CHECK(push_chain(6, 12000, false, 30 * kMsNs, 30 * kMsNs, true, true, true) ==
                FramePushResult::kStored);
    MEDIA_CHECK(push_chain(7, 12000, true, 31 * kMsNs, 30 * kMsNs, true) ==
                FramePushResult::kCompleted);
    MEDIA_CHECK(push_chain(8, 15000, false, 40 * kMsNs, 40 * kMsNs, false, true, true) ==
                FramePushResult::kStored);
    MEDIA_CHECK(push_chain(9, 15000, true, 41 * kMsNs, 40 * kMsNs) ==
                FramePushResult::kCompleted);

    MEDIA_CHECK(chain.Pop(&view, 50 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK(view.decodable);
    MEDIA_CHECK(chain.Pop(&view, 50 * kMsNs) == FramePopResult::kDroppedIncomplete);
    MEDIA_CHECK(chain.Pop(&view, 70 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK(!view.decodable);  // 链已断
    MEDIA_CHECK(chain.Pop(&view, 80 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK(view.decodable);   // 关键帧恢复
    MEDIA_CHECK(chain.Pop(&view, 90 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK(view.decodable);

    // 不可参考帧（is_reference=false）被丢弃不破坏链：后续差分帧仍可解码。
    FrameJitterBuffer disposable(config);
    MEDIA_CHECK(PushFramePacket(disposable, 0, 3000, false, 0, 0, true, true, true) ==
                FramePushResult::kStored);
    MEDIA_CHECK(PushFramePacket(disposable, 1, 3000, true, 1 * kMsNs, 0, true, true, false) ==
                FramePushResult::kCompleted);
    MEDIA_CHECK(PushFramePacket(disposable, 2, 6000, false, 10 * kMsNs, 10 * kMsNs, false, false,
                                true) == FramePushResult::kStored);
    MEDIA_CHECK(PushFramePacket(disposable, 4, 9000, false, 20 * kMsNs, 20 * kMsNs, false, true,
                                true) == FramePushResult::kStored);
    MEDIA_CHECK(PushFramePacket(disposable, 5, 9000, true, 21 * kMsNs, 20 * kMsNs) ==
                FramePushResult::kCompleted);
    MEDIA_CHECK(disposable.Pop(&view, 50 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK(view.decodable);
    MEDIA_CHECK(disposable.Pop(&view, 50 * kMsNs) == FramePopResult::kDroppedIncomplete);
    MEDIA_CHECK(disposable.Pop(&view, 70 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK(view.decodable);
    std::printf("  [frame-reference] explicit pid chain + basic chain + disposable frame OK\n");
}

// ---------------------------------------------------------------------------
// 场景 16：render_time——采集时间 + 目标延迟、SetTargetDelay、迟到帧丢弃计数
// ---------------------------------------------------------------------------
void TestFrameRenderTimeAndLate() {
    FrameJitterConfig config;
    config.capacity = 4;
    config.max_payload_bytes = 1500;
    config.max_frame_bytes = 64 * 1024;
    config.max_packets_per_frame = 16;
    config.target_delay_ns = 50 * kMsNs;
    config.min_target_delay_ns = 0;
    config.max_target_delay_ns = 2000 * kMsNs;
    config.max_wait_ns = 100 * kMsNs;
    config.late_window_ns = 0;
    config.startup_buffering = false;
    FrameJitterBuffer buffer(config);

    MEDIA_CHECK_EQ(buffer.RenderTimeFor(1'000 * kMsNs), 1'050 * kMsNs);
    buffer.SetTargetDelay(100 * kMsNs);
    MEDIA_CHECK_EQ(buffer.target_delay_ns(), 100 * kMsNs);
    MEDIA_CHECK_EQ(buffer.RenderTimeFor(1'000 * kMsNs), 1'100 * kMsNs);
    buffer.SetTargetDelay(-5);
    MEDIA_CHECK_EQ(buffer.target_delay_ns(), 0);
    buffer.SetTargetDelay(10'000 * kMsNs);
    MEDIA_CHECK_EQ(buffer.target_delay_ns(), 2000 * kMsNs);
    buffer.SetTargetDelay(50 * kMsNs);

    auto push = [&buffer](std::uint32_t seq, std::int64_t arrival_ns, std::int64_t capture_ns,
                          bool marker, bool first = false) {
        const std::vector<std::uint8_t> data = MakePayload(seq, 1200);
        FrameJitterPacket packet;
        packet.seq = static_cast<std::uint16_t>(seq);
        packet.timestamp = 3000;
        packet.marker = marker;
        packet.first = first;
        packet.payload = data.data();
        packet.bytes = data.size();
        packet.arrival_ns = arrival_ns;
        packet.capture_ns = capture_ns;
        return buffer.Push(packet);
    };

    // 帧 1：capture=1s，包在 1s+1ms 到 → render=1.05s，到点前不交付。
    MEDIA_CHECK(push(0, 1'001 * kMsNs, 1'000 * kMsNs, false, true) == FramePushResult::kStored);
    MEDIA_CHECK(push(1, 1'003 * kMsNs, 1'000 * kMsNs, true) == FramePushResult::kCompleted);
    FrameJitterFrameView view;
    MEDIA_CHECK(buffer.Pop(&view, 1'049 * kMsNs) == FramePopResult::kEmpty);
    MEDIA_CHECK(buffer.Pop(&view, 1'050 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK_EQ(view.capture_ns, 1'000 * kMsNs);
    MEDIA_CHECK_EQ(view.render_time_ns, 1'050 * kMsNs);
    MEDIA_CHECK_EQ(view.complete_ns, 1'003 * kMsNs);

    // 帧 2：入队后 SetTargetDelay 改变，render_time 以交付时的目标延迟为准。
    MEDIA_CHECK(push(2, 1'101 * kMsNs, 1'100 * kMsNs, false, true) == FramePushResult::kStored);
    MEDIA_CHECK(push(3, 1'102 * kMsNs, 1'100 * kMsNs, true) == FramePushResult::kCompleted);
    buffer.SetTargetDelay(20 * kMsNs);
    MEDIA_CHECK(buffer.Pop(&view, 1'120 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK_EQ(view.render_time_ns, 1'120 * kMsNs);
    buffer.SetTargetDelay(50 * kMsNs);

    // 帧 3：收齐时刻晚于 render_time（默认 late_window=0）→ 丢弃并计数。
    MEDIA_CHECK(push(4, 2'100 * kMsNs, 2'000 * kMsNs, false, true) == FramePushResult::kStored);
    MEDIA_CHECK(push(5, 2'102 * kMsNs, 2'000 * kMsNs, true) == FramePushResult::kCompleted);
    MEDIA_CHECK(buffer.Pop(&view, 2'200 * kMsNs) == FramePopResult::kDroppedLate);
    MEDIA_CHECK_EQ(buffer.Snapshot().frames_dropped_late, 1U);
    MEDIA_CHECK_EQ(buffer.Snapshot().frames_delivered, 2U);

    // 帧 4：晚到但落在 late_window 内 → 仍交付（晚到帧策略）。
    FrameJitterConfig window_config = config;
    window_config.late_window_ns = 30 * kMsNs;
    FrameJitterBuffer window_buffer(window_config);
    auto push_window = [&window_buffer](std::uint32_t seq, std::int64_t arrival_ns,
                                        std::int64_t capture_ns, bool marker,
                                        bool first = false) {
        const std::vector<std::uint8_t> data = MakePayload(seq, 1200);
        FrameJitterPacket packet;
        packet.seq = static_cast<std::uint16_t>(seq);
        packet.timestamp = 3000;
        packet.marker = marker;
        packet.first = first;
        packet.payload = data.data();
        packet.bytes = data.size();
        packet.arrival_ns = arrival_ns;
        packet.capture_ns = capture_ns;
        return window_buffer.Push(packet);
    };
    MEDIA_CHECK(push_window(0, 3'060 * kMsNs, 3'000 * kMsNs, false, true) == FramePushResult::kStored);
    MEDIA_CHECK(push_window(1, 3'062 * kMsNs, 3'000 * kMsNs, true) ==
                FramePushResult::kCompleted);
    MEDIA_CHECK(window_buffer.Pop(&view, 3'062 * kMsNs) == FramePopResult::kOk);
    MEDIA_CHECK_EQ(view.render_time_ns, 3'050 * kMsNs);  // 晚 12ms，窗口 30ms 内
    MEDIA_CHECK_EQ(window_buffer.Snapshot().frames_dropped_late, 0U);
    std::printf("  [frame-render-time] SetTargetDelay/RenderTimeFor + late drop/window OK\n");
}

// ---------------------------------------------------------------------------
// 场景 17：边界——单包帧、8192B/7 片、超限、16 位序号回绕、帧表驱逐
// ---------------------------------------------------------------------------
void TestFrameBoundaries() {
    FrameJitterConfig config;
    config.capacity = 4;
    config.max_payload_bytes = 1500;
    config.max_frame_bytes = 64 * 1024;
    config.max_packets_per_frame = 32;
    config.target_delay_ns = 50 * kMsNs;
    config.max_wait_ns = 100 * kMsNs;
    config.startup_buffering = false;

    // ① 单包帧：marker + first，立即完整。
    {
        FrameJitterBuffer buffer(config);
        const std::vector<std::uint8_t> data = MakePayload(7, 1200);
        FrameJitterPacket packet;
        packet.seq = 7;
        packet.timestamp = 3000;
        packet.marker = true;
        packet.first = true;
        packet.payload = data.data();
        packet.bytes = data.size();
        packet.arrival_ns = 1 * kMsNs;
        MEDIA_CHECK(buffer.Push(packet) == FramePushResult::kCompleted);
        FrameJitterFrameView view;
        MEDIA_CHECK(buffer.Pop(&view, 51 * kMsNs) == FramePopResult::kOk);
        MEDIA_CHECK_EQ(view.packets, 1U);
        MEDIA_CHECK_EQ(view.bytes, 1200U);
        MEDIA_CHECK_EQ(view.first_seq, 7U);
        MEDIA_CHECK_EQ(view.last_seq, 7U);
        MEDIA_CHECK_EQ(buffer.Snapshot().frames_completed, 1U);
    }

    // ② 最大帧 8192B / 7 片：乱序（末包先到、首包后到），按 seq 拼回。
    {
        FrameJitterBuffer buffer(config);
        constexpr std::size_t kTotal = 8192;
        std::vector<std::uint8_t> source(kTotal);
        for (std::size_t i = 0; i < kTotal; ++i) {
            source[i] = static_cast<std::uint8_t>((i * 31U + 7U) & 0xFFU);
        }
        constexpr std::size_t kChunks = 7;
        constexpr std::size_t kChunkBytes = 1170;  // 6 x 1170 + 1172 = 8192
        const std::uint16_t order[kChunks] = {6, 2, 0, 5, 1, 4, 3};
        std::uint16_t pushed = 0;
        for (std::uint16_t index : order) {
            const std::size_t offset = static_cast<std::size_t>(index) * kChunkBytes;
            const std::size_t bytes =
                index + 1 == kChunks ? kTotal - offset : kChunkBytes;
            FrameJitterPacket packet;
            packet.seq = index;
            packet.timestamp = 6000;
            packet.marker = (index + 1 == kChunks);
            packet.first = (index == 0);
            packet.payload = source.data() + offset;
            packet.bytes = bytes;
            packet.arrival_ns = static_cast<std::int64_t>(pushed) * kMsNs;
            const FramePushResult result = buffer.Push(packet);
            ++pushed;
            MEDIA_CHECK(result == (index == 3 && pushed == kChunks
                                       ? FramePushResult::kCompleted
                                       : FramePushResult::kStored));
        }
        FrameJitterFrameView view;
        MEDIA_CHECK(buffer.Pop(&view, 50 * kMsNs) == FramePopResult::kOk);
        MEDIA_CHECK_EQ(view.bytes, kTotal);
        MEDIA_CHECK_EQ(view.packets, 7U);
        MEDIA_CHECK(std::memcmp(view.data, source.data(), kTotal) == 0);
    }

    // ③ 超限：单帧字节上限、单帧包数上限。
    {
        FrameJitterConfig small = config;
        small.max_frame_bytes = 1024;
        FrameJitterBuffer buffer(small);
        const std::vector<std::uint8_t> data = MakePayload(0, 1200);
        FrameJitterPacket packet;
        packet.seq = 0;
        packet.timestamp = 3000;
        packet.marker = false;
        packet.payload = data.data();
        packet.bytes = data.size();
        packet.arrival_ns = 0;
        MEDIA_CHECK(buffer.Push(packet) == FramePushResult::kDroppedTooLarge);
        MEDIA_CHECK_EQ(buffer.Snapshot().packets_dropped_too_large, 1U);

        FrameJitterConfig many = config;
        many.max_packets_per_frame = 4;
        many.max_frame_bytes = 64 * 1024;
        FrameJitterBuffer packet_buffer(many);
        for (std::uint32_t seq = 0; seq < 4; ++seq) {
            const std::vector<std::uint8_t> chunk = MakePayload(seq, 100);
            FrameJitterPacket item;
            item.seq = static_cast<std::uint16_t>(seq);
            item.timestamp = 3000;
            item.payload = chunk.data();
            item.bytes = chunk.size();
            item.arrival_ns = static_cast<std::int64_t>(seq) * kMsNs;
            MEDIA_CHECK(packet_buffer.Push(item) == FramePushResult::kStored);
        }
        const std::vector<std::uint8_t> extra = MakePayload(4, 100);
        FrameJitterPacket overflow;
        overflow.seq = 4;
        overflow.timestamp = 3000;
        overflow.payload = extra.data();
        overflow.bytes = extra.size();
        overflow.arrival_ns = 4 * kMsNs;
        MEDIA_CHECK(packet_buffer.Push(overflow) == FramePushResult::kDroppedTooLarge);
    }

    // ④ 16 位序号回绕：65534..65535 后接 0..1，帧边界不误判。
    {
        FrameJitterBuffer buffer(config);
        auto push_wrap = [&buffer](std::uint16_t seq, std::uint32_t ts, bool marker,
                                   std::int64_t arrival_ns, bool first = false) {
            const std::vector<std::uint8_t> data = MakePayload(seq, 200);
            FrameJitterPacket packet;
            packet.seq = seq;
            packet.timestamp = ts;
            packet.marker = marker;
            packet.first = first;
            packet.payload = data.data();
            packet.bytes = data.size();
            packet.arrival_ns = arrival_ns;
            return buffer.Push(packet);
        };
        MEDIA_CHECK(push_wrap(65534, 3000, false, 0, true) == FramePushResult::kStored);
        MEDIA_CHECK(push_wrap(65535, 3000, true, 1 * kMsNs) == FramePushResult::kCompleted);
        MEDIA_CHECK(push_wrap(0, 6000, false, 2 * kMsNs, true) == FramePushResult::kStored);
        MEDIA_CHECK(push_wrap(1, 6000, true, 3 * kMsNs) == FramePushResult::kCompleted);
        FrameJitterFrameView view;
        MEDIA_CHECK(buffer.Pop(&view, 50 * kMsNs) == FramePopResult::kOk);
        MEDIA_CHECK_EQ(view.first_seq, 65534U);
        MEDIA_CHECK_EQ(view.last_seq, 65535U);
        MEDIA_CHECK(buffer.Pop(&view, 60 * kMsNs) == FramePopResult::kOk);
        MEDIA_CHECK_EQ(view.first_seq, 0U);
        // 已交付帧的旧包：迟到 → stale（不新建僵尸帧）。
        MEDIA_CHECK(push_wrap(65535, 3000, true, 60 * kMsNs) == FramePushResult::kDroppedStale);
        MEDIA_CHECK(buffer.Pop(&view, 60 * kMsNs) == FramePopResult::kEmpty);
    }

    // ⑤ 帧表满：驱逐最早帧（capacity=2 时第三帧触发）。
    {
        FrameJitterConfig tiny = config;
        tiny.capacity = 2;
        FrameJitterBuffer buffer(tiny);
        auto push_ts = [&buffer](std::uint32_t seq, std::uint32_t ts) {
            const std::vector<std::uint8_t> data = MakePayload(seq, 200);
            FrameJitterPacket packet;
            packet.seq = static_cast<std::uint16_t>(seq);
            packet.timestamp = ts;
            packet.payload = data.data();
            packet.bytes = data.size();
            packet.arrival_ns = 0;
            return buffer.Push(packet);
        };
        MEDIA_CHECK(push_ts(0, 3000) == FramePushResult::kStored);
        MEDIA_CHECK(push_ts(1, 6000) == FramePushResult::kStored);
        MEDIA_CHECK_EQ(buffer.buffered_frames(), 2U);
        MEDIA_CHECK(push_ts(2, 9000) == FramePushResult::kStored);
        MEDIA_CHECK_EQ(buffer.buffered_frames(), 2U);
        MEDIA_CHECK_EQ(buffer.Snapshot().frames_evicted, 1U);
    }
    std::printf("  [frame-boundaries] single-packet / 8192B-7chunks / limits / wrap / evict OK\n");
}

// ---------------------------------------------------------------------------
// 场景 18：帧级随机压测——2000 帧 x 随机 1..7 包，帧内乱序 + 2% 丢包 +
//          5% 迟到帧；逐帧校验交付内容的字节级正确性与时间戳单调递增。
// ---------------------------------------------------------------------------
void TestFrameRandomStress() {
    FrameJitterConfig config;
    config.capacity = 32;
    config.max_payload_bytes = 1500;
    config.max_frame_bytes = 64 * 1024;
    config.max_packets_per_frame = 16;
    config.target_delay_ns = 50 * kMsNs;
    config.max_wait_ns = 20 * kMsNs;
    config.startup_buffering = false;
    FrameJitterBuffer buffer(config);

    constexpr std::uint32_t kFrames = 2000;
    std::mt19937 rng(0x913u);
    std::uniform_int_distribution<int> packet_dist(1, 7);
    std::uniform_int_distribution<int> size_dist(200, 1200);
    std::uniform_int_distribution<int> loss_dist(0, 99);
    std::uniform_int_distribution<int> late_dist(0, 99);
    std::uniform_int_distribution<int> delay_dist(0, 3);

    std::vector<std::vector<std::uint8_t>> originals(kFrames);
    std::vector<std::vector<std::uint8_t>> chunks;
    std::vector<std::uint16_t> order;
    std::uint32_t seq_base = 0;
    std::uint32_t vanished = 0;
    std::uint32_t late_frames = 0;
    std::uint64_t delivered = 0;
    std::uint64_t violations = 0;
    std::int64_t last_ts = -1;

    auto verify = [&](const FrameJitterFrameView& view) {
        if (view.rtp_timestamp < 3000U ||
            (view.rtp_timestamp - 3000U) % 3000U != 0U) {
            ++violations;
            return;
        }
        const std::size_t index = (view.rtp_timestamp - 3000U) / 3000U;
        if (index >= kFrames || view.bytes != originals[index].size() ||
            std::memcmp(view.data, originals[index].data(), view.bytes) != 0) {
            ++violations;
            return;
        }
        if (static_cast<std::int64_t>(view.rtp_timestamp) <= last_ts) {
            ++violations;
        }
        last_ts = view.rtp_timestamp;
    };

    for (std::uint32_t frame = 0; frame < kFrames; ++frame) {
        const int packet_count = packet_dist(rng);
        const std::int64_t capture = static_cast<std::int64_t>(frame) * 33 * kMsNs;
        const std::uint32_t timestamp = 3000U + frame * 3000U;
        const bool late_frame = late_dist(rng) < 5;

        chunks.clear();
        order.clear();
        originals[frame].clear();
        for (int i = 0; i < packet_count; ++i) {
            const std::size_t bytes = static_cast<std::size_t>(size_dist(rng));
            chunks.push_back(MakePayload(seq_base + static_cast<std::uint32_t>(i), bytes));
            originals[frame].insert(originals[frame].end(), chunks.back().begin(),
                                    chunks.back().end());
            order.push_back(static_cast<std::uint16_t>(seq_base + static_cast<std::uint32_t>(i)));
        }
        for (std::size_t i = order.size(); i > 1; --i) {
            std::uniform_int_distribution<std::size_t> pick(0, i - 1);
            const std::size_t other = pick(rng);
            std::swap(order[i - 1], order[other]);
        }

        bool any_arrived = false;
        for (std::uint16_t seq : order) {
            if (loss_dist(rng) < 2) {
                continue;
            }
            const std::size_t chunk = static_cast<std::size_t>(seq - seq_base);
            FrameJitterPacket packet;
            packet.seq = seq;
            packet.timestamp = timestamp;
            packet.marker = (chunk + 1 == chunks.size());
            packet.first = (chunk == 0);
            packet.payload = chunks[chunk].data();
            packet.bytes = chunks[chunk].size();
            packet.arrival_ns = capture + (late_frame ? 60 : 0) * kMsNs +
                                static_cast<std::int64_t>(delay_dist(rng)) * kMsNs;
            packet.capture_ns = capture;
            buffer.Push(packet);
            any_arrived = true;
        }
        if (!any_arrived) {
            ++vanished;
        }
        if (late_frame) {
            ++late_frames;
        }
        seq_base += static_cast<std::uint32_t>(packet_count);

        // 时间推进到 capture+80ms：短延迟帧早于 render_time，迟到帧晚于它。
        const std::int64_t now = capture + 80 * kMsNs;
        for (;;) {
            FrameJitterFrameView view;
            const FramePopResult result = buffer.Pop(&view, now);
            if (result == FramePopResult::kOk) {
                verify(view);
                ++delivered;
                continue;
            }
            if (result == FramePopResult::kEmpty) {
                break;
            }
        }
    }
    // 排空：flush 会丢弃所有未完成帧（与正常 Pop 的丢弃口径一致）。
    const std::int64_t flush_now = static_cast<std::int64_t>(kFrames) * 33 * kMsNs + 1000 * kMsNs;
    for (;;) {
        FrameJitterFrameView view;
        const FramePopResult result = buffer.PopFlush(&view, flush_now);
        if (result == FramePopResult::kOk) {
            verify(view);
            ++delivered;
            continue;
        }
        if (result == FramePopResult::kEmpty) {
            break;
        }
    }

    const FrameJitterStats stats = buffer.Snapshot();
    MEDIA_CHECK_EQ(violations, 0U);
    MEDIA_CHECK_EQ(stats.frames_started, static_cast<std::uint64_t>(kFrames - vanished));
    MEDIA_CHECK_EQ(delivered + stats.frames_dropped_late + stats.frames_dropped_incomplete,
                   stats.frames_started);
    MEDIA_CHECK_GE(delivered, static_cast<std::uint64_t>(kFrames) * 8U / 10U);
    MEDIA_CHECK_GE(stats.frames_dropped_late, 1U);
    MEDIA_CHECK_GE(stats.frames_dropped_incomplete, 1U);
    MEDIA_CHECK_EQ(stats.frames_evicted, 0U);
    MEDIA_CHECK_EQ(buffer.buffered_frames(), 0U);
    std::printf(
        "  [frame-random] %u frames: delivered=%llu late_drop=%llu incomplete=%llu "
        "vanished=%u violations=%llu\n",
        static_cast<unsigned>(kFrames), static_cast<unsigned long long>(delivered),
        static_cast<unsigned long long>(stats.frames_dropped_late),
        static_cast<unsigned long long>(stats.frames_dropped_incomplete),
        static_cast<unsigned>(vanished), static_cast<unsigned long long>(violations));
}

// ---------------------------------------------------------------------------
// 场景 12：与同功能参考实现（`std::map` 重排窗口）逐包对拍
// ---------------------------------------------------------------------------
//
// 目的：证明 `JitterBuffer` 与 `bench/media/jitter_ref.hpp` 在「期望序号 +
// 重排窗口 + 迟到计数 + 目标延迟」四个功能维度上**逐包等价**。等价成立后，
// 两者在同一输入下的 ns/包 比值才是「同功能实现效率比」；历史 1.793× 用的是
// 无重排/无迟到的 naive 环，属于非同功能口径。

/// @brief 对拍事件：一次 Push（可选）紧接若干次 Pop。
struct ParityEvent {
    std::uint32_t seq = 0;       ///< 包序号。
    std::uint32_t timestamp = 0; ///< 媒体时间戳。
    std::int64_t arrival_ns = 0; ///< 到达时刻。
    std::int64_t now_ns = 0;     ///< Pop 使用的当前时刻。
    bool push = true;            ///< false = 只推进 Pop（模拟该序号未到达）。
};

/// @brief 对拍轨迹：逐包判定哈希 + 交付计数。
struct ParityTrace {
    std::uint64_t hash = 1469598103934665603ULL;
    std::uint64_t delivered = 0;
};

/// @brief 把返回码混入对拍哈希（返回码相同才会得到相同轨迹）。
inline void ParityMix(std::uint64_t* hash, std::uint8_t code) {
    *hash ^= code;
    *hash *= 1099511628211ULL;
}

/// @brief 对拍用的 FNV-1a（与 bench 内部同算法，独立实现避免跨文件依赖）。
inline std::uint64_t ParityFnv(std::uint64_t hash, const void* data, std::size_t bytes) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < bytes; ++i) {
        hash ^= p[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

/// @brief 用一个事件流驱动任意缓冲实现，采集逐包轨迹。
template <typename Buffer>
ParityTrace DriveParity(Buffer* buffer, const std::vector<ParityEvent>& events,
                        const std::vector<std::uint8_t>& payload) {
    ParityTrace trace;
    JitterPacketView view;
    for (const ParityEvent& e : events) {
        if (e.push) {
            const PushResult pushed =
                buffer->Push(e.seq, e.timestamp, payload.data(), payload.size(), e.arrival_ns);
            ParityMix(&trace.hash, static_cast<std::uint8_t>(pushed));
        }
        for (int spins = 0; spins < 64; ++spins) {
            const PopResult popped = buffer->Pop(&view, e.now_ns);
            ParityMix(&trace.hash, static_cast<std::uint8_t>(popped));
            if (popped != PopResult::kOk && popped != PopResult::kLateDelivered) {
                break;
            }
            ++trace.delivered;
            trace.hash = ParityFnv(trace.hash, &view.seq, sizeof(view.seq));
            const std::size_t bytes = view.bytes < 8 ? view.bytes : 8;
            trace.hash = ParityFnv(trace.hash, view.data, bytes);
        }
    }
    return trace;
}

/// @brief 同一事件流喂给 ours 与 ref，逐项断言输出一致。
void RunParityCase(const char* name, const JitterBufferConfig& config,
                   const std::vector<ParityEvent>& events, std::size_t payload_bytes) {
    const std::vector<std::uint8_t> payload = MakePayload(0x51A7U, payload_bytes);
    JitterBuffer ours(config);
    go2cpp::media::bench::JitterRefBuffer ref(config);
    const ParityTrace a = DriveParity(&ours, events, payload);
    const ParityTrace b = DriveParity(&ref, events, payload);

    // 逐包判定 + 交付顺序（含负载前 8 字节）必须完全相同。
    MEDIA_CHECK_EQ(a.hash, b.hash);
    MEDIA_CHECK_EQ(a.delivered, b.delivered);

    // 统计口径逐字段相同（迟到/重复/空洞/覆盖/峰值占用/目标延迟）。
    const JitterStats sa = ours.Snapshot();
    const JitterStats sb = ref.Snapshot();
    MEDIA_CHECK_EQ(sa.received, sb.received);
    MEDIA_CHECK_EQ(sa.accepted, sb.accepted);
    MEDIA_CHECK_EQ(sa.delivered, sb.delivered);
    MEDIA_CHECK_EQ(sa.duplicates, sb.duplicates);
    MEDIA_CHECK_EQ(sa.dropped_late, sb.dropped_late);
    MEDIA_CHECK_EQ(sa.late_delivered, sb.late_delivered);
    MEDIA_CHECK_EQ(sa.reordered, sb.reordered);
    MEDIA_CHECK_EQ(sa.gap_events, sb.gap_events);
    MEDIA_CHECK_EQ(sa.lost_packets, sb.lost_packets);
    MEDIA_CHECK_EQ(sa.overwrites, sb.overwrites);
    MEDIA_CHECK_EQ(sa.discontinuities, sb.discontinuities);
    MEDIA_CHECK_EQ(sa.max_buffered, sb.max_buffered);
    MEDIA_CHECK_EQ(ours.next_seq(), ref.next_seq());
    MEDIA_CHECK_EQ(sa.target_delay_ns, sb.target_delay_ns);
    MEDIA_CHECK_EQ(sa.jitter_ns, sb.jitter_ns);
    std::printf("  [parity:%s] delivered=%llu hash=%016llx lost=%llu late_drop=%llu dup=%llu\n",
                name, static_cast<unsigned long long>(a.delivered),
                static_cast<unsigned long long>(a.hash),
                static_cast<unsigned long long>(sa.lost_packets),
                static_cast<unsigned long long>(sa.dropped_late),
                static_cast<unsigned long long>(sa.duplicates));
}

/// @brief 生成「乱序块」事件流：每 16 包一块，块内固定置换。
std::vector<ParityEvent> MakeReorderEvents(int blocks, std::int64_t step_ns) {
    static constexpr int kPerm[16] = {0, 3, 1, 2, 7, 4, 5, 6, 15, 8, 9, 10, 11, 12, 13, 14};
    std::vector<ParityEvent> events;
    events.reserve(static_cast<std::size_t>(blocks) * 16U);
    for (int k = 0; k < blocks; ++k) {
        for (int s = 0; s < 16; ++s) {
            const int i = k * 16 + kPerm[s];
            ParityEvent e;
            e.seq = static_cast<std::uint32_t>(i);
            e.timestamp = e.seq * 90U;
            e.arrival_ns = static_cast<std::int64_t>(i) * step_ns;
            e.now_ns = static_cast<std::int64_t>(i) * step_ns;
            events.push_back(e);
        }
    }
    return events;
}

void TestReferenceParity() {
    std::printf("[reference-parity] JitterBuffer vs std::map reference\n");
    JitterBufferConfig base;
    base.capacity = 64;
    base.max_payload_bytes = 256;
    base.base_delay_ns = 20 * kMsNs;
    base.min_delay_ns = 10 * kMsNs;
    base.max_delay_ns = 400 * kMsNs;
    base.adaptive = true;
    base.startup_buffering = true;
    constexpr std::size_t kBytes = 256;

    // 12-1：顺序流（基线，交付数应等于入队数）。
    {
        std::vector<ParityEvent> events;
        for (int i = 0; i < 200; ++i) {
            ParityEvent e;
            e.seq = static_cast<std::uint32_t>(i);
            e.timestamp = e.seq * 90U;
            e.arrival_ns = static_cast<std::int64_t>(i) * kMsNs;
            e.now_ns = static_cast<std::int64_t>(i) * kMsNs;
            events.push_back(e);
        }
        RunParityCase("sequential", base, events, kBytes);
    }

    // 12-2：块内乱序（重排窗口必须把 0,3,1,2... 还原成 0,1,2,3...）。
    {
        const std::vector<ParityEvent> events = MakeReorderEvents(20, kMsNs);
        RunParityCase("reorder", base, events, kBytes);
    }

    // 12-3：丢包 + 空洞超时（每 17 包缺 1 个，now 持续推进 1ms）。
    {
        std::vector<ParityEvent> events;
        for (int i = 0; i < 300; ++i) {
            ParityEvent e;
            e.seq = static_cast<std::uint32_t>(i);
            e.timestamp = e.seq * 90U;
            e.arrival_ns = static_cast<std::int64_t>(i) * kMsNs;
            e.now_ns = static_cast<std::int64_t>(i) * kMsNs;
            e.push = (i % 17 != 5);
            events.push_back(e);
        }
        RunParityCase("loss", base, events, kBytes);
    }

    // 12-4：重复包（每 23 包重发一次，必须幂等丢弃）。
    {
        std::vector<ParityEvent> events;
        for (int i = 0; i < 200; ++i) {
            ParityEvent e;
            e.seq = static_cast<std::uint32_t>(i);
            e.timestamp = e.seq * 90U;
            e.arrival_ns = static_cast<std::int64_t>(i) * kMsNs;
            e.now_ns = static_cast<std::int64_t>(i) * kMsNs;
            events.push_back(e);
            if (i % 23 == 0) {
                e.arrival_ns += 1'000;
                events.push_back(e);
            }
        }
        RunParityCase("duplicate", base, events, kBytes);
    }

    // 12-5：迟到丢弃——先交付 0..15，再补发 seq=10（已滑过交付点）。
    {
        std::vector<ParityEvent> events;
        for (int i = 0; i < 16; ++i) {
            ParityEvent e;
            e.seq = static_cast<std::uint32_t>(i);
            e.timestamp = e.seq * 90U;
            e.arrival_ns = static_cast<std::int64_t>(i) * kMsNs;
            e.now_ns = 100 * kMsNs;
            events.push_back(e);
        }
        ParityEvent late;
        late.seq = 10;
        late.timestamp = 10U * 90U;
        late.arrival_ns = 120 * kMsNs;
        late.now_ns = 120 * kMsNs;
        events.push_back(late);
        RunParityCase("late_drop", base, events, kBytes);
    }

    // 12-6：迟到补发（deliver_late=true 时进入 8 槽补发队列并优先吐出）。
    {
        JitterBufferConfig late_config = base;
        late_config.deliver_late = true;
        std::vector<ParityEvent> events;
        for (int i = 0; i < 16; ++i) {
            ParityEvent e;
            e.seq = static_cast<std::uint32_t>(i);
            e.timestamp = e.seq * 90U;
            e.arrival_ns = static_cast<std::int64_t>(i) * kMsNs;
            e.now_ns = 100 * kMsNs;
            events.push_back(e);
        }
        ParityEvent late;
        late.seq = 10;
        late.timestamp = 10U * 90U;
        late.arrival_ns = 120 * kMsNs;
        late.now_ns = 120 * kMsNs;
        events.push_back(late);
        RunParityCase("late_queue", late_config, events, kBytes);
    }

    // 12-7：序号跳变超过整个窗口（流重启，必须重置后接受）。
    {
        std::vector<ParityEvent> events;
        for (int i = 0; i < 8; ++i) {
            ParityEvent e;
            e.seq = static_cast<std::uint32_t>(i);
            e.timestamp = e.seq * 90U;
            e.arrival_ns = static_cast<std::int64_t>(i) * kMsNs;
            e.now_ns = 100 * kMsNs;
            events.push_back(e);
        }
        ParityEvent jump;
        jump.seq = 5000;
        jump.timestamp = 5000U * 90U;
        jump.arrival_ns = 200 * kMsNs;
        jump.now_ns = 200 * kMsNs;
        events.push_back(jump);
        RunParityCase("discontinuity", base, events, kBytes);
    }

    // 12-8：32 位序号回绕（0xFFFFFF00 起 200 包跨 0）。
    {
        std::vector<ParityEvent> events;
        for (int i = 0; i < 200; ++i) {
            const std::uint32_t seq = 0xFFFFFF00U + static_cast<std::uint32_t>(i);
            ParityEvent e;
            e.seq = seq;
            e.timestamp = static_cast<std::uint32_t>(i) * 90U;
            e.arrival_ns = static_cast<std::int64_t>(i) * kMsNs;
            e.now_ns = static_cast<std::int64_t>(i) * kMsNs;
            events.push_back(e);
        }
        RunParityCase("wraparound", base, events, kBytes);
    }

    // 12-9：固定目标延迟（adaptive=false）下的乱序流。
    {
        JitterBufferConfig fixed = base;
        fixed.adaptive = false;
        const std::vector<ParityEvent> events = MakeReorderEvents(20, kMsNs);
        RunParityCase("fixed_delay", fixed, events, kBytes);
    }

    // 12-10：启动缓冲未到期（now 早于首包 + target_delay 时必须 kEmpty）。
    {
        std::vector<ParityEvent> events;
        for (int i = 0; i < 64; ++i) {
            ParityEvent e;
            e.seq = static_cast<std::uint32_t>(i);
            e.timestamp = e.seq * 90U;
            e.arrival_ns = 0;
            e.now_ns = 5 * kMsNs;  // 早于 20ms 目标延迟。
            events.push_back(e);
        }
        RunParityCase("startup", base, events, kBytes);
    }
}

}  // namespace

int main() {
    std::printf("[jitter_buffer] functional + random + stress\n");
    TestInOrder();
    TestPayloadIntegrity();
    TestReorder();
    TestDuplicate();
    TestLoss();
    TestBurstLoss();
    TestLate();
    TestDiscontinuity();
    TestWrapAround();
    TestInvalid();
    TestJitter();
    BenchAndMemory();
    BenchBaselines();
    TestFrameLevelDelivery();
    TestFrameMissingPacketPolicy();
    TestFrameReferenceChain();
    TestFrameRenderTimeAndLate();
    TestFrameBoundaries();
    TestFrameRandomStress();
    TestReferenceParity();
    return media_test::Finish("jitter_buffer");
}
