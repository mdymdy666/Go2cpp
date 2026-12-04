/**
 * @file scenario_jitter.cpp
 * @brief 场景 3：JitterBuffer 在乱序 / 丢包 / 延迟抖动下的重排。
 *
 * 使用 `go2cpp::media::JitterBuffer`（`src/media/jitter_buffer.cpp`）：
 * - `Push(seq, timestamp, payload, bytes, arrival_ns)` 按**到达顺序**入队；
 * - `Pop(&view, now_ns)` 按目标延迟交付（空洞超过 target_delay 才判丢包）；
 * - `Snapshot()` 给出 reordered / lost_packets / late_delivered / jitter 等统计。
 *
 * 模拟参数（确定性，可复跑对拍）：
 * - 600 个包，每 20ms 一个（媒体时间戳 90kHz，步进 1800）；
 * - 到达时间 = 理想时间 + ±8ms 抖动；10% 的包额外晚到 60ms（乱序）；
 * - 8% 的包在网络中丢失（不进入 Buffer）。
 *
 * 对照组：不做重排、按到达顺序直接交付，统计「序号倒退」次数。
 */
#include "scenarios.hpp"

#include "json_util.hpp"
#include "scenario_common.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "go2cpp/media/jitter_buffer.hpp"

namespace demo03 {
namespace {

/// @brief 一个网络到达事件。
struct ArrivalEvent {
    std::int64_t at_ns = 0;
    std::uint32_t seq = 0;
    bool dropped = false;
    bool late = false;
};

}  // namespace

void RunJitterScenario(RunContext& ctx) {
    using go2cpp::media::JitterBuffer;
    using go2cpp::media::JitterBufferConfig;
    using go2cpp::media::JitterPacketView;
    using go2cpp::media::JitterStats;
    using go2cpp::media::PopResult;
    using go2cpp::media::PushResult;

    constexpr int kPackets = 600;
    constexpr std::int64_t kIntervalNs = 20'000'000;  // 20ms
    constexpr std::int64_t kMs = 1'000'000;
    const double loss_ratio = ctx.Param("loss_pct", 8.0) / 100.0;
    const double late_ratio = ctx.Param("late_pct", 10.0) / 100.0;
    const int jitter_span_ms = static_cast<int>(ctx.Param("jitter_ms", 8.0));

    JitterBufferConfig config;
    config.capacity = 256;
    config.max_payload_bytes = 1200;
    config.timestamp_hz = 90000;
    config.base_delay_ns = 25 * kMs;
    config.min_delay_ns = 10 * kMs;
    config.max_delay_ns = 400 * kMs;
    config.adaptive = true;
    config.startup_buffering = true;
    config.deliver_late = true;
    config.late_tolerance = 64;
    JitterBuffer buffer(config);

    ctx.Phase("生成乱序到达序列");
    DeterministicRng rng(0x6A6974746572ULL);  // "jitter"
    std::vector<ArrivalEvent> events;
    events.reserve(kPackets);
    std::uint64_t dropped_network = 0;
    std::uint64_t late_network = 0;
    for (int i = 0; i < kPackets; ++i) {
        const std::int64_t ideal = static_cast<std::int64_t>(i) * kIntervalNs;
        const std::int64_t jitter =
            static_cast<std::int64_t>(rng.RangeInt(-jitter_span_ms, jitter_span_ms)) * kMs;
        const bool dropped = rng.Chance(loss_ratio);
        const bool late = rng.Chance(late_ratio);
        ArrivalEvent event;
        event.at_ns = ideal + jitter + (late ? 60 * kMs : 0);
        event.seq = static_cast<std::uint32_t>(i);
        event.dropped = dropped;
        event.late = late;
        events.push_back(event);
        if (dropped) {
            ++dropped_network;
        }
        if (late) {
            ++late_network;
        }
    }
    std::sort(events.begin(), events.end(), [](const ArrivalEvent& lhs, const ArrivalEvent& rhs) {
        if (lhs.at_ns != rhs.at_ns) {
            return lhs.at_ns < rhs.at_ns;
        }
        return lhs.seq < rhs.seq;
    });

    ctx.Phase("JitterBuffer 重排");
    std::uint64_t accepted = 0;
    std::uint64_t delivered = 0;
    std::uint64_t gap_events = 0;
    std::uint64_t discontinued = 0;
    std::uint64_t direct_order_violations = 0;
    std::uint32_t direct_highest = 0;
    bool direct_has_highest = false;
    std::uint64_t delivery_order_violations = 0;
    std::uint32_t expected_seq = 0;
    std::vector<std::uint8_t> payload(160, 0);
    std::int64_t last_now = 0;

    for (const ArrivalEvent& event : events) {
        if (ctx.Cancelled()) {
            return;
        }
        last_now = std::max(last_now, event.at_ns);
        if (event.dropped) {
            continue;
        }
        FillPayload(&payload, 0x4200U + event.seq, 160);
        const PushResult push =
            buffer.Push(event.seq, event.seq * 3000U, payload.data(), payload.size(), event.at_ns);
        if (push == PushResult::kAccepted || push == PushResult::kLateQueued) {
            ++accepted;
        } else if (push == PushResult::kDiscontinuity) {
            ++discontinued;
        }

        // 对照组：无缓冲直接交付，统计序号倒退（乱序）。
        if (direct_has_highest && event.seq < direct_highest) {
            ++direct_order_violations;
        }
        direct_highest = std::max(direct_highest, event.seq);
        direct_has_highest = true;

        // 有缓冲：按当前时刻交付所有到期包。
        for (;;) {
            JitterPacketView view;
            const PopResult pop = buffer.Pop(&view, event.at_ns);
            if (pop == PopResult::kOk || pop == PopResult::kLateDelivered) {
                if (pop == PopResult::kOk && view.seq < expected_seq) {
                    ++delivery_order_violations;
                }
                if (pop == PopResult::kLateDelivered) {
                    // 迟到包不参与按序交付的连续性判断。
                } else {
                    expected_seq = view.seq + 1;
                }
                ++delivered;
            } else if (pop == PopResult::kGapSkipped) {
                ++gap_events;
            } else {
                break;
            }
        }

        if (event.seq % 20 == 0) {
            ctx.Point("抖动估计", "ms", "#f472b6", event.seq,
                      static_cast<double>(buffer.jitter_ns()) / 1e6);
            ctx.Point("目标延迟", "ms", "#22d3ee", event.seq,
                      static_cast<double>(buffer.target_delay_ns()) / 1e6);
            ctx.Point("累计交付", "包", "#34d399", event.seq, static_cast<double>(delivered));
        }
    }

    // 排空：网络事件结束后，忽略等待窗口把剩余包交付/跳过。
    ctx.Phase("排空剩余缓冲");
    std::int64_t flush_now = last_now + 10 * kMs;
    for (int guard = 0; guard < 4000; ++guard) {
        JitterPacketView view;
        const PopResult pop = buffer.PopFlush(&view, flush_now);
        if (pop == PopResult::kOk || pop == PopResult::kLateDelivered) {
            ++delivered;
            flush_now += 1 * kMs;
        } else if (pop == PopResult::kGapSkipped) {
            ++gap_events;
            flush_now += 1 * kMs;
        } else {
            break;
        }
    }

    const JitterStats stats = buffer.Snapshot();
    const double jitter_ms = static_cast<double>(stats.jitter_ns) / 1e6;
    const double target_ms = static_cast<double>(stats.target_delay_ns) / 1e6;
    const std::uint64_t received = kPackets - dropped_network;
    const double delivery_rate =
        received > 0 ? static_cast<double>(delivered) / static_cast<double>(received) : 0.0;

    ctx.Metric("sent", "发送", std::to_string(kPackets), "包");
    ctx.Metric("network_lost", "网络丢失", std::to_string(dropped_network), "包",
               FormatPercent(loss_ratio) + " 确定性丢包");
    ctx.Metric("received", "到达 Buffer", std::to_string(received), "包");
    ctx.Metric("delivered", "按序交付", std::to_string(delivered), "包");
    ctx.Metric("reordered", "重排包数", std::to_string(stats.reordered), "包",
               "到达序与 seq 序不同");
    ctx.Metric("late_delivered", "迟到补发", std::to_string(stats.late_delivered), "包",
               "deliver_late=true");
    ctx.Metric("lost_packets", "Buffer 判丢", std::to_string(stats.lost_packets), "包",
               "空洞累计（网络丢包 + 迟到丢弃）");
    ctx.Metric("jitter", "抖动估计", FormatDouble(jitter_ms, 2), "ms", "RFC 3550 EWMA");
    ctx.Metric("target", "目标延迟", FormatDouble(target_ms, 1), "ms", "自适应深度");
    ctx.Metric("direct", "无缓冲乱序", std::to_string(direct_order_violations), "次",
               "对照组：直接按到达顺序交付");
    ctx.Metric("drop_late", "迟到丢弃", std::to_string(stats.dropped_late), "包",
               "超过 late_tolerance");
    ctx.Metric("order_errors", "交付乱序", std::to_string(delivery_order_violations), "次",
               "Buffer 输出顺序倒退");
    ctx.Metric("delivery_rate", "交付率", FormatPercent(delivery_rate), "", "delivered/received");
    ctx.Metric("late_network", "网络晚到", std::to_string(late_network), "包", "额外 +60ms");
    ctx.Metric("max_buffered", "缓冲峰值", std::to_string(stats.max_buffered), "包");
    ctx.Metric("gap_events", "空洞跳过", std::to_string(gap_events), "次");
    ctx.Metric("discontinuity", "流重启", std::to_string(discontinued), "次");

    ctx.Point("抖动估计", "ms", "#f472b6", kPackets, jitter_ms);
    ctx.Point("目标延迟", "ms", "#22d3ee", kPackets, target_ms);
    ctx.Point("累计交付", "包", "#34d399", kPackets, static_cast<double>(delivered));

    ctx.Log("info", "发送 " + std::to_string(kPackets) + " 包，网络丢 " +
                        std::to_string(dropped_network) + "，到达 " + std::to_string(received) +
                        "，Buffer 交付 " + std::to_string(delivered));
    ctx.Log("info", "乱序：到达顺序倒退 " + std::to_string(direct_order_violations) +
                        " 次；Buffer 统计重排 " + std::to_string(stats.reordered) +
                        " 包、迟到补发 " + std::to_string(stats.late_delivered) + " 包");
    ctx.Log("info", "抖动估计 " + FormatDouble(jitter_ms, 2) + " ms，目标延迟 " +
                        FormatDouble(target_ms, 1) + " ms，判丢 " +
                        std::to_string(stats.lost_packets) + " 包");

    if (delivered + stats.lost_packets + stats.dropped_late < received) {
        // 正常情况下 delivered + lost + late_drop 应覆盖所有到达包。
        ctx.Log("warn", "交付 + 判丢 + 迟到丢弃 = " +
                            std::to_string(delivered + stats.lost_packets + stats.dropped_late) +
                            " < 到达 " + std::to_string(received) + "，存在未解释的丢弃");
    }
    if (direct_order_violations == 0) {
        ctx.Log("warn", "对照组没有观测到乱序，抖动模型可能失效");
    }
    ctx.slot->Finish(std::to_string(kPackets) + " 包 / " + FormatPercent(loss_ratio) +
                     " 丢包 / " + FormatPercent(late_ratio) + " 晚到：Buffer 交付 " +
                     std::to_string(delivered) + " 包，重排 " +
                     std::to_string(stats.reordered) + "、迟到补发 " +
                     std::to_string(stats.late_delivered) + "、判丢 " +
                     std::to_string(stats.lost_packets) + "；抖动 " +
                     FormatDouble(jitter_ms, 2) + "ms，目标延迟 " +
                     FormatDouble(target_ms, 1) + "ms");
}

}  // namespace demo03
