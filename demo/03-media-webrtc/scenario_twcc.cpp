/**
 * @file scenario_twcc.cpp
 * @brief 场景 5：TWCC 反馈 → GCC 带宽估计 → Pacer 目标码率闭环。
 *
 * 真实 media API：
 * - `TwccFeedbackBuilder::OnPacket` / `Build`（接收端，`src/media/twcc.cpp`）
 * - `GccCongestionController::AllocateTransportSequence` / `OnRtpSent` /
 *   `FeedTwcc` / `TargetBitrate`（发送端，`src/media/gcc_controller.cpp`）
 * - `Pacer::Enqueue` / `Process` / `SetTargetBitrate`（5ms 预算，`src/media/pacer.cpp`）
 *
 * 网络模型（确定性）：
 * - 模拟 6 秒；每 20ms 产生一帧 8 个 1200B 的 RTP 包，交由 Pacer 平滑；
 * - 链路容量分三段：0–2s 220KB/s、2–4s 900KB/s、4–6s 150KB/s；
 * - 发送超过容量时队列增长，到达延迟 = 20ms + queue/capacity；
 * - 队列超过 150KB 后按尾部丢弃模型丢包（最多 60%）。
 *
 * 期望看到：过载段目标码率下降、延迟上升、丢包上升；容量恢复段反弹。
 */
#include "scenarios.hpp"

#include "json_util.hpp"
#include "scenario_common.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "go2cpp/media/gcc_controller.hpp"
#include "go2cpp/media/pacer.hpp"
#include "go2cpp/media/twcc.hpp"

namespace demo03 {
namespace {

/// @brief 当前时刻的链路容量（字节/秒），分三段模拟「好 → 很好 → 差」。
double LinkCapacityBytesPerSec(std::int64_t now_us, double scale) {
    if (now_us < 2'000'000) {
        return 220.0 * 1024.0 * scale;
    }
    if (now_us < 4'000'000) {
        return 900.0 * 1024.0 * scale;
    }
    return 150.0 * 1024.0 * scale;
}

/// @brief 当前链路的基线单向延迟（微秒）。
constexpr std::int64_t kBaseDelayUs = 20'000;

}  // namespace

void RunTwccScenario(RunContext& ctx) {
    using go2cpp::media::GccCongestionController;
    using go2cpp::media::Pacer;
    using go2cpp::media::PacerConfig;
    using go2cpp::media::PacerPacket;
    using go2cpp::media::TwccFeedbackBuilder;

    constexpr std::int64_t kDurationUs = 6'000'000;
    constexpr std::int64_t kTickUs = 1000;          // 1ms 调度粒度
    constexpr std::int64_t kFrameIntervalUs = 20'000;
    constexpr std::uint32_t kPacketsPerFrame = 8;
    constexpr std::uint32_t kPacketBytes = 1200;
    constexpr std::int64_t kFeedbackIntervalUs = 50'000;
    const double capacity_scale = ctx.Param("capacity_scale_pct", 100.0) / 100.0;

    GccCongestionController controller;
    TwccFeedbackBuilder builder;
    builder.SetSsrc(kDemoRecvSsrc, kDemoSsrc);
    PacerConfig pacer_config;
    pacer_config.budget_window_ms = 5.0;
    pacer_config.min_burst_bytes = kPacketBytes;
    pacer_config.initial_bitrate_bytes_per_sec = 500 * 1024;
    Pacer pacer(pacer_config);
    pacer.SetTargetBitrate(pacer_config.initial_bitrate_bytes_per_sec);

    DeterministicRng rng(0x54574343ULL);  // "TWCC"
    std::vector<PacerPacket> ready;
    double queue_bytes = 0.0;
    std::int64_t next_feedback_us = kFeedbackIntervalUs;

    std::uint64_t packets_sent = 0;
    std::uint64_t packets_dropped = 0;
    std::uint64_t packets_arrived = 0;
    std::uint64_t feedbacks_built = 0;
    std::uint64_t feedbacks_parsed = 0;
    std::uint64_t enqueue_rejected = 0;
    std::uint64_t target_min = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t target_max = 0;
    std::uint64_t target_last = 0;
    std::uint64_t samples_fed = 0;
    double loss_ratio_sum = 0.0;
    int loss_samples = 0;

    ctx.Phase("TWCC/GCC 闭环");

    for (std::int64_t now_us = 0; now_us < kDurationUs && !ctx.Cancelled(); now_us += kTickUs) {
        // 每 50ms 尝试把 GCC 的输出接到 Pacer；第一次反馈前保持初始码率。
        if (now_us >= next_feedback_us) {
            std::vector<std::uint8_t> feedback_bytes;
            if (builder.Build(&feedback_bytes)) {
                ++feedbacks_built;
                const bool accepted = controller.FeedTwcc(feedback_bytes.data(), feedback_bytes.size(),
                                                          now_us + 500);
                if (accepted) {
                    ++feedbacks_parsed;
                    const std::uint64_t target = controller.TargetBitrate();
                    target_last = target;
                    target_min = std::min(target_min, target);
                    target_max = std::max(target_max, target);
                    pacer.SetTargetBitrate(target);
                    samples_fed = controller.stats().samples_fed;
                    loss_ratio_sum += controller.loss_fraction();
                    ++loss_samples;
                }
            }
            next_feedback_us += kFeedbackIntervalUs;
        }

        // 每 20ms 入队一帧（8 包）。队列过深时模拟编码器反压：直接拒绝入队。
        if (now_us % kFrameIntervalUs == 0) {
            for (std::uint32_t i = 0; i < kPacketsPerFrame; ++i) {
                if (pacer.queue_size() > 400) {
                    ++enqueue_rejected;
                    continue;
                }
                PacerPacket packet;
                packet.id = (static_cast<std::uint64_t>(now_us) << 8U) | i;
                packet.size_bytes = kPacketBytes;
                packet.priority = go2cpp::media::kPacerVideoPriority;
                if (!pacer.Enqueue(packet, now_us)) {
                    ++enqueue_rejected;
                }
            }
        }

        ready.clear();
        pacer.Process(now_us, &ready);
        for (const PacerPacket& packet : ready) {
            const std::uint16_t transport_seq = controller.AllocateTransportSequence();
            controller.OnRtpSent(transport_seq, now_us, packet.size_bytes);
            const double capacity = LinkCapacityBytesPerSec(now_us, capacity_scale);
            // 发送时刻的排队延迟 = 当前积压字节 / 链路容量。
            const double queuing_delay_us = (queue_bytes / capacity) * 1e6;
            queue_bytes += static_cast<double>(packet.size_bytes);
            ++packets_sent;

            // 尾部丢弃模型：以「排队延迟」而不是绝对字节数触发，容量变化时
            // 也能得到合理的丢包率（100ms 起丢，400ms 封顶 60%）。
            const double loss_probability =
                std::clamp((queuing_delay_us / 1000.0 - 100.0) / 300.0, 0.0, 0.60);
            const bool dropped = loss_probability > 0.0 && rng.Chance(loss_probability);
            if (dropped) {
                ++packets_dropped;
            } else {
                const std::int64_t arrival_us =
                    now_us + kBaseDelayUs + static_cast<std::int64_t>(queuing_delay_us) +
                    rng.RangeInt(0, 3000);
                builder.OnPacket(transport_seq, arrival_us);
                ++packets_arrived;
            }
        }
        // 链路排空：每个 tick 只按容量服务一次（不管本 tick 发出多少包）。
        {
            const double capacity = LinkCapacityBytesPerSec(now_us, capacity_scale);
            queue_bytes = std::max(0.0, queue_bytes - capacity * (static_cast<double>(kTickUs) / 1e6));
        }

        // 每 100ms 记录曲线与中间指标。
        if (now_us % 100'000 == 0 && now_us > 0) {
            const double capacity = LinkCapacityBytesPerSec(now_us, capacity_scale);
            const double delay_ms = 20.0 + (queue_bytes / capacity) * 1000.0;
            const double loss_ratio =
                packets_sent > 0 ? static_cast<double>(packets_dropped) / packets_sent : 0.0;
            ctx.Point("目标码率", "kbps", "#22d3ee", static_cast<double>(now_us) / 1000.0,
                      static_cast<double>(target_last) / 1024.0);
            ctx.Point("排队延迟", "ms", "#f472b6", static_cast<double>(now_us) / 1000.0, delay_ms);
            ctx.Point("丢包率", "%", "#fbbf24", static_cast<double>(now_us) / 1000.0,
                      loss_ratio * 100.0);
            ctx.Metric("target", "目标码率", FormatDouble(static_cast<double>(target_last) / 1024.0, 0),
                       "kbps", "GCC TargetBitrate");
            ctx.Metric("delay", "排队延迟", FormatDouble(delay_ms, 1), "ms", "20ms 基线 + 队列");
            ctx.Metric("loss", "累计丢包", FormatPercent(loss_ratio), "", "尾部丢弃模型");
            ctx.Metric("queue", "Pacer 队列", std::to_string(pacer.queue_size()), "包",
                       "积压 " + FormatBytes(static_cast<std::uint64_t>(pacer.queued_bytes())));
            ctx.Metric("feedbacks", "TWCC 反馈", std::to_string(feedbacks_built), "个",
                       "解析成功 " + std::to_string(feedbacks_parsed));
            ctx.Metric("samples", "GCC 样本", std::to_string(samples_fed), "个");
        }
    }

    // 结束前再取一次反馈与最终码率，保证曲线最后一点有意义。
    std::vector<std::uint8_t> final_feedback;
    if (builder.Build(&final_feedback)) {
        ++feedbacks_built;
        if (controller.FeedTwcc(final_feedback.data(), final_feedback.size(), kDurationUs + 1000)) {
            ++feedbacks_parsed;
            target_last = controller.TargetBitrate();
            target_min = std::min(target_min, target_last);
            target_max = std::max(target_max, target_last);
        }
    }

    if (target_min == UINT64_MAX) {
        target_min = target_last;
    }
    const double avg_loss = loss_samples > 0 ? loss_ratio_sum / loss_samples : 0.0;
    const auto& stats = controller.stats();
    const auto& pacer_stats = pacer.stats();

    ctx.Metric("sent", "发送包", std::to_string(packets_sent), "包", "含 Pacer 平滑");
    ctx.Metric("arrived", "到达包", std::to_string(packets_arrived), "包");
    ctx.Metric("dropped", "网络丢包", std::to_string(packets_dropped), "包");
    ctx.Metric("target_last", "最终码率", FormatDouble(static_cast<double>(target_last) / 1024.0, 0),
               "kbps");
    ctx.Metric("target_range", "码率范围",
               FormatDouble(static_cast<double>(target_min) / 1024.0, 0) + " – " +
                   FormatDouble(static_cast<double>(target_max) / 1024.0, 0),
               "kbps", "GCC 输出区间");
    ctx.Metric("delay_based", "延迟梯度码率",
               FormatDouble(static_cast<double>(controller.delay_based_bitrate()) / 1024.0, 0),
               "kbps", "BweGcc 原始输出");
    ctx.Metric("loss_based", "丢包兜底码率",
               FormatDouble(static_cast<double>(controller.loss_based_bitrate()) / 1024.0, 0),
               "kbps");
    ctx.Metric("samples", "GCC 样本", std::to_string(stats.samples_fed), "个");
    ctx.Metric("feedbacks", "TWCC 反馈", std::to_string(feedbacks_built) + "/" +
                                              std::to_string(feedbacks_parsed),
               "个", "构建 / 解析成功");
    ctx.Metric("avg_loss", "反馈平均丢包", FormatPercent(avg_loss), "", "TWCC 反馈口径");
    ctx.Metric("pacer_sent", "Pacer 发出", std::to_string(pacer_stats.sent_packets), "包");
    ctx.Metric("pacer_reject", "入队拒绝", std::to_string(enqueue_rejected), "包", "反压");
    ctx.Metric("gcc_state", "GCC 趋势", std::to_string(static_cast<int>(controller.state())), "",
               "0=hold 1=overuse 2=underuse（枚举值）");
    ctx.Metric("underuse", "underuse 事件", std::to_string(controller.underuse_events()), "次",
               "负延迟梯度");

    // 曲线收尾点。
    ctx.Point("目标码率", "kbps", "#22d3ee", static_cast<double>(kDurationUs) / 1000.0,
              static_cast<double>(target_last) / 1024.0);

    ctx.Log("info", "6s 模拟：发送 " + std::to_string(packets_sent) + " 包，到达 " +
                        std::to_string(packets_arrived) + "，丢 " +
                        std::to_string(packets_dropped) + "；TWCC 反馈 " +
                        std::to_string(feedbacks_built) + " 个，解析 " +
                        std::to_string(feedbacks_parsed));
    ctx.Log("info", "GCC 样本 " + std::to_string(stats.samples_fed) + "，目标码率 " +
                        FormatDouble(static_cast<double>(target_min) / 1024.0, 0) + "–" +
                        FormatDouble(static_cast<double>(target_max) / 1024.0, 0) +
                        " kbps，最终 " + FormatDouble(static_cast<double>(target_last) / 1024.0, 0) +
                        " kbps；Pacer 发出 " + std::to_string(pacer_stats.sent_packets) + " 包");
    if (target_max == target_min) {
        ctx.Log("warn", "目标码率没有变化：网络模型未触发 GCC 的 overuse/underuse");
    }

    if (feedbacks_parsed == 0) {
        ctx.slot->Fail("TWCC 反馈解析全部失败（GCC 未收到样本）");
        return;
    }
    if (target_last == 0) {
        ctx.slot->Fail("GCC TargetBitrate 为 0");
        return;
    }
    ctx.slot->Finish("6s / 300 帧：TWCC 反馈 " + std::to_string(feedbacks_parsed) +
                     " 个，GCC 样本 " + std::to_string(stats.samples_fed) + "，目标码率 " +
                     FormatDouble(static_cast<double>(target_min) / 1024.0, 0) + "–" +
                     FormatDouble(static_cast<double>(target_max) / 1024.0, 0) + " kbps（最终 " +
                     FormatDouble(static_cast<double>(target_last) / 1024.0, 0) + "）");
}

}  // namespace demo03
