#pragma once

/**
 * @file gcc_controller.hpp
 * @brief GCC 接线适配层：TWCC 反馈进、目标码率出（`FeedTwcc` / `TargetBitrate`）。
 *
 * ## 为什么需要这一层
 * `bento::BweGcc` 是**纯计算**的延迟梯度估计器（`src/bento/net/bwe_gcc.cpp`），
 * 它只有单测、没有任何调用点：因为「反馈从哪来、结果给谁」这两件事它都不管。
 * 本类补上两端的胶水：
 * ```
 *   发送路径                     本类                        接收路径
 *   AllocateTransportSequence → 历史记录                  ParseTwccExtension
 *   OnRtpSent(seq, now, bytes) → TwccSendHistory          OnPacket(seq, arrival)
 *                                         ▲                     │
 *                          ParseTwccFeedback ◄──── Build(&bytes) ┘
 *                                         │
 *                              BweGcc::OnPacketFeedback
 *                                         │
 *                              TargetBitrate() ──► Pacer::SetTargetBitrate
 * ```
 *
 * ## 三个必须由适配层处理的现实问题
 * 1. **反馈乱序/丢失**：TWCC 反馈里只有「收到的包」，丢包与跨反馈乱序会让
 *    发送时间回退。`BweGcc` 会丢弃回退样本，但统计会失真，所以这里先过滤。
 * 2. **时钟域不同**：TWCC 的参考时间是**接收端**时钟，`BweGcc` 要求
 *    `arrival_ms >= send_ms`。适配层只保留「延迟的相对变化」：首样本建立
 *    偏移时额外加一个安全余量（`arrival_safety_margin_us`），映射后
 *    `arrival = send + 余量 + (本包延迟 - 首样本延迟)`。余量保证
 *    `arrival >= send` 恒成立，同时**延迟下降仍产生负 delta**（不会被钳成
 *    0 delta），因此 underuse 能被检出；只有余量不足的异常时钟才计入
 *    `arrival_clamps`。同时在 `min_rtt_window_us`（默认 500ms）滑动窗口内
 *    维护最小延迟基线：`last_queuing_delay_ms = 当前延迟 - 窗口最小延迟`，
 *    相邻样本的原始延迟差分暴露为 `last_delay_delta_ms`（可为负），连续负
 *    delta 累计超过 `underuse_delta_threshold_us` 记一次 `underuse_events`。
 * 4. **padding 反馈**：padding 包也会带 transport-wide 序号并被 TWCC 反馈，
 *    但它的到达时间/丢失不代表应用层媒体流。`OnRtpSent(..., is_padding=true)`
 *    记下序号，`FeedTwcc` 对同序号样本整条排除（不喂 `BweGcc`、不计入丢包率）。
 * 3. **丢包兜底**：G14 要求「丢包率 > 10% 时乘 0.85」。`BweGcc` 只有延迟
 *    信号，这里维护一条独立的 loss-based 速率：触发时
 *    `loss_rate = min(loss_rate, gcc_rate) × 0.85`，无丢包时按 +8%/s 恢复，
 *    最终输出 `min(delay_based, loss_based)`，与 WebRTC 的
 *    `SendSideBandwidthEstimation` 合成方式一致（见 05 §3.3）。
 *
 * ## 线程模型
 * 非线程安全：每个发送方向一个实例，由发送循环串行调用（`FeedTwcc` 与
 * `OnRtpSent` 可在同一线程交错）。所有时间由调用方传入。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_set>
#include <vector>

#include "go2cpp/bento/net/bwe_gcc.hpp"
#include "go2cpp/media/twcc.hpp"

namespace go2cpp::media {

/// @brief GCC 接线层配置。
struct GccControllerConfig {
    /// @brief 透传给 `BweGcc` 的延迟梯度参数。
    bento::BweGccConfig gcc;

    // --- 丢包兜底（G14 目标⑤）---
    /// @brief 是否启用丢包兜底。
    bool enable_loss_backoff = true;
    /// @brief 触发兜底的瞬时丢包率阈值（0.10 = 10%）。
    double loss_fraction_threshold = 0.10;
    /// @brief 触发时的乘性降速系数（0.85 = 降 15%）。
    double loss_backoff_factor = 0.85;
    /// @brief 无丢包时 loss-based 速率的恢复速度（每秒 ×(1+该值)）。
    double loss_recovery_gain_per_sec = 0.08;
    /// @brief 两次兜底降速的最小间隔（微秒），避免每个反馈都乘一次 0.85。
    std::int64_t loss_backoff_interval_us = 500'000;

    // --- 速率边界（对合成后的目标码率再钳制一次）---
    /// @brief 目标码率下限（字节/秒）。
    std::uint64_t min_bitrate_bytes_per_sec = 12'500;
    /// @brief 目标码率上限（字节/秒）。
    std::uint64_t max_bitrate_bytes_per_sec = 50 * 1024 * 1024;

    // --- 发送历史 ---
    /// @brief 发送历史容量（包数）；必须覆盖最长反馈延迟内的发送量。
    std::size_t send_history_capacity = 4096;
    /// @brief 是否把「到达时间早于发送时间」的样本钳制到发送时间（见文件头 2）。
    bool clamp_arrival_to_send_time = true;

    // --- 跨时钟域 / 延迟基线（补测：underuse 检测）---
    /// @brief 滑动最小延迟基线窗口（微秒）；≤0 时窗口只保留当前样本。
    /// @details 基线窗口按发送端时钟滑动，用于把「相对延迟」拆成
    ///          「最小基线 + 排队延迟」。
    std::int64_t min_rtt_window_us = 500'000;
    /// @brief 时钟域映射的安全余量（微秒）。
    /// @details 映射后到达时间 = 发送时间 + 本余量 + (本包延迟 - 首样本延迟)。
    ///          余量应大于「预期最大延迟下降幅度」，否则下降仍会被下限钳制；
    ///          它只影响绝对时间戳，`BweGcc` 的差分计算会抵消它。
    std::int64_t arrival_safety_margin_us = 2'000'000;
    /// @brief 连续负 delta 累计降幅超过该阈值（微秒）记一次 underuse 事件。
    std::int64_t underuse_delta_threshold_us = 1'000;
    /// @brief 触发 underuse 所需的连续负 delta 样本数（0 归一化为 1）。
    std::uint32_t underuse_negative_samples = 2;

    // --- padding 排除（补测）---
    /// @brief 发送历史里最多记住多少个 padding 序号（用于反馈排除）；
    ///        0 归一化为 1。
    std::size_t padding_history_capacity = 4096;
};

/// @brief 接线层的可观测统计。
struct GccControllerStats {
    std::uint64_t feedbacks = 0;          ///< 接受的反馈包数。
    std::uint64_t feedback_parse_errors = 0;  ///< RTCP 解析失败次数。
    std::uint64_t samples_resolved = 0;   ///< 反馈还原出的样本数。
    std::uint64_t samples_fed = 0;        ///< 真正喂给 BweGcc 的样本数。
    std::uint64_t samples_dropped = 0;    ///< 发送时间回退/时钟非法被丢弃的样本数。
    std::uint64_t history_misses = 0;     ///< 反馈里有、发送历史里没有的包数。
    std::uint64_t arrival_clamps = 0;     ///< 到达时间被钳制到发送时间的样本数。
    std::uint64_t loss_backoff_events = 0;  ///< 丢包兜底触发次数。
    double last_loss_fraction = 0.0;      ///< 最近一次反馈的瞬时丢包率。
    double smoothed_loss_fraction = 0.0;  ///< 丢包率 EWMA（观察用）。
    std::uint64_t last_delay_based_bitrate = 0;  ///< 最近一次 GCC 原始输出。
    std::uint64_t last_loss_based_bitrate = 0;   ///< 最近一次 loss-based 输出（0=未启用）。
    std::uint64_t padding_samples_excluded = 0;  ///< 因 padding 标记被排除的已收到样本数。
    std::uint64_t padding_lost_excluded = 0;     ///< 因 padding 标记被排除的丢失包数。
    std::uint64_t negative_delay_deltas = 0;     ///< 产生负 delta 的相邻样本数。
    std::uint64_t underuse_events = 0;           ///< 负 delta 累计触发的 underuse 事件数。
    /// @brief 滑动窗口最小相对延迟（微秒，含接收端时钟的未知常数偏移）；-1=无样本。
    std::int64_t min_rtt_us = -1;
    double last_delay_delta_ms = 0.0;     ///< 最近一次相邻样本延迟变化（毫秒，可为负）。
    double last_queuing_delay_ms = 0.0;   ///< 相对滑动基线的排队延迟（毫秒，可为负）。
};

/**
 * @brief GCC 接线控制器：`FeedTwcc` 进、`TargetBitrate` 出。
 *
 * @details 典型用法（发送线程）：
 * ```
 *   const std::uint16_t seq = cc.AllocateTransportSequence();
 *   WriteTwccExtension(&packet, extmap_id, seq, TwccExtensionFormat::kTwoByte);
 *   const int64_t now_us = MonotonicNowUs();
 *   cc.OnRtpSent(seq, now_us, packet.size());
 *   SendToNetwork(packet);
 *
 *   // 收到 RTCP 后：
 *   if (cc.FeedTwcc(rtcp, rtcp_bytes, MonotonicNowUs())) {
 *       pacer.SetTargetBitrate(cc.TargetBitrate());
 *   }
 * ```
 */
class GccCongestionController final {
   public:
    explicit GccCongestionController(const GccControllerConfig& config = GccControllerConfig());

    /// @brief 换配置并重置全部状态。
    void SetConfig(const GccControllerConfig& config);
    /// @brief 当前配置（只读）。
    const GccControllerConfig& config() const noexcept {
        return m_config;
    }

    // ---- 发送侧 ----

    /// @brief 分配下一个 transport-wide 序号（16-bit 回绕）；调用方负责写扩展。
    std::uint16_t AllocateTransportSequence() noexcept;
    /// @brief 记录一次已发送的包（写进发送历史，供反馈还原）。
    /// @param transport_sequence [in] 与头扩展一致的序号。
    /// @param send_time_us [in] 发送时刻（微秒，单调时钟）。
    /// @param size_bytes [in] 线上字节数（仅统计/大小回报）。
    /// @param is_padding [in] 该包是否为 padding；true 时序号被记入 padding
    ///        集合，后续 TWCC 反馈里同序号样本被整条排除（不喂 `BweGcc`、
    ///        不计入丢包率）。默认 false，兼容真实媒体包调用点。
    void OnRtpSent(std::uint16_t transport_sequence, std::int64_t send_time_us,
                   std::size_t size_bytes, bool is_padding = false);

    // ---- 反馈侧 ----

    /**
     * @brief 解析并喂入一个 TWCC RTCP 反馈包。
     *
     * @param rtcp [in] RTCP 字节（借用；可为复合包首部）。
     * @param bytes [in] 可读字节数。
     * @param now_us [in] 收到反馈的时刻（微秒），用于丢包兜底的节流与恢复。
     *
     * @return
     * - true：反馈被接受（即使里面没有可还原的样本）；
     * - false：不是合法 TWCC。调用方**不要**据此调整码率。
     *
     * ## 定位
     * 网络线程 → 拥塞控制的唯一入口。解析失败只计数，不改变当前码率。
     */
    bool FeedTwcc(const std::uint8_t* rtcp, std::size_t bytes, std::int64_t now_us);

    /**
     * @brief 直接喂入已解析的反馈（测试/自定义传输用）。
     *
     * @param feedback [in] 已解析的反馈；只读。
     * @param now_us [in] 收到时刻（微秒）。
     *
     * @return true：反馈结构自洽并已处理；false：`packets.size() != status_count`。
     *
     * ## 步骤
     * step1. 用发送历史把「收到」的包还原成 `(send, arrival)`；
     * step2. 按反馈顺序过滤回退样本，把到达时间映射到发送端时钟域；
     * step3. 转成毫秒喂 `BweGcc::OnPacketFeedback`；
     * step4. 用瞬时丢包率驱动 loss-based 兜底与恢复；
     * step5. 更新统计（`TargetBitrate()` 在读取时合成）。
     *
     * ## 并发/失败语义
     * - 非线程安全；
     * - 失败时不修改任何速率状态；
     * - 不变量：`TargetBitrate()` 始终落在配置的速率边界内。
     */
    bool FeedTwcc(const TwccFeedback& feedback, std::int64_t now_us);

    // ---- 输出 ----

    /// @brief 当前目标码率（字节/秒）= min(延迟梯度, 丢包兜底)，已钳制到配置边界。
    std::uint64_t TargetBitrate() const noexcept;
    /// @brief `BweGcc` 的原始延迟梯度输出（字节/秒），不含丢包兜底。
    std::uint64_t delay_based_bitrate() const noexcept {
        return m_gcc.TargetBitrate();
    }
    /// @brief loss-based 速率（字节/秒）；0 表示尚未启用（没有触发过兜底）。
    std::uint64_t loss_based_bitrate() const noexcept {
        return m_loss_based_bitrate;
    }
    /// @brief 最近一次反馈的瞬时丢包率（0–1）。
    double loss_fraction() const noexcept {
        return m_stats.last_loss_fraction;
    }

    // ---- 观察 ----

    /// @brief 底层 GCC（只读，测试可查 trend/threshold/state）。
    const bento::BweGcc& gcc() const noexcept {
        return m_gcc;
    }
    /// @brief 当前趋势三态。
    bento::GccTrendState state() const noexcept {
        return m_gcc.state();
    }
    /// @brief 发送历史（只读，测试可查 missing 计数）。
    const TwccSendHistory& history() const noexcept {
        return m_history;
    }
    /// @brief 统计快照。
    const GccControllerStats& stats() const noexcept {
        return m_stats;
    }
    /// @brief 当前待分配的 transport 序号。
    std::uint16_t current_transport_sequence() const noexcept {
        return m_next_transport_sequence;
    }
    /// @brief 因负延迟 delta 检出的 underuse 事件数（见文件头 2）。
    std::uint64_t underuse_events() const noexcept {
        return m_stats.underuse_events;
    }
    /// @brief 最近一次相邻样本的延迟变化（毫秒，延迟下降为负）。
    double last_delay_delta_ms() const noexcept {
        return m_stats.last_delay_delta_ms;
    }
    /// @brief 滑动窗口最小相对延迟（微秒，含未知常数偏移）；-1 表示无样本。
    std::int64_t min_rtt_us() const noexcept {
        return m_stats.min_rtt_us;
    }
    /// @brief 指定序号是否被标记为 padding（测试/诊断用）。
    bool IsPaddingSequence(std::uint16_t transport_sequence) const noexcept {
        return m_padding_sequences.count(transport_sequence) != 0;
    }

    /// @brief 清空 GCC/历史/统计（连接重建）；序号归零。
    void Reset();

   private:
    /// @brief 反馈中的一个延迟窗口样本（发送端时钟 + 相对延迟）。
    struct DelayWindowSample {
        std::int64_t send_time_us = 0;  ///< 发送端时钟（微秒）。
        std::int64_t raw_delay_us = 0;  ///< 接收端到达 - 发送端发送（含未知常数偏移）。
    };

    /// @brief 合成最终目标码率并钳制到配置边界。
    std::uint64_t ComposeTargetBitrate() const noexcept;
    /// @brief 排除 padding 后的瞬时丢包率（lost / (lost+received)）。
    double LossFractionExcludingPadding(const TwccFeedback& feedback) const noexcept;
    /// @brief 记录一个 padding 序号（超容量淘汰最旧）。
    void RememberPaddingSequence(std::uint16_t transport_sequence);
    /// @brief 遗忘一个 padding 序号（同序号被真实包复用时调用）。
    void ForgetPaddingSequence(std::uint16_t transport_sequence);

    GccControllerConfig m_config;
    bento::BweGcc m_gcc;
    TwccSendHistory m_history;
    GccControllerStats m_stats;

    std::uint16_t m_next_transport_sequence = 0;

    // 到达时间 → 发送端时钟域的固定偏移（首样本建立）。
    bool m_has_arrival_offset = false;
    std::int64_t m_arrival_offset_us = 0;
    bool m_has_last_feed = false;
    std::uint64_t m_last_feed_send_ms = 0;
    std::uint64_t m_last_feed_arrival_ms = 0;

    // 延迟基线状态（滑动最小基线 + 负 delta 检测，见文件头 2）。
    std::deque<DelayWindowSample> m_delay_window;
    std::int64_t m_min_relative_delay_us = 0;
    bool m_has_min_relative_delay = false;
    bool m_has_prev_raw_delay = false;
    std::int64_t m_prev_raw_delay_us = 0;
    std::uint32_t m_negative_delay_run = 0;
    std::int64_t m_negative_delay_accum_us = 0;

    // padding 序号集合（反馈排除，见文件头 4）。
    std::deque<std::uint16_t> m_padding_order;
    std::unordered_set<std::uint16_t> m_padding_sequences;

    // loss-based 兜底状态。
    std::uint64_t m_loss_based_bitrate = 0;
    std::int64_t m_last_loss_update_us = 0;
    std::int64_t m_last_loss_backoff_us = 0;
    bool m_has_loss_backoff = false;
};

}  // namespace go2cpp::media
