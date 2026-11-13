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
 *    `arrival_ms >= send_ms`。适配层用「首样本偏移 + 下限钳制」把到达时间
 *    搬到发送端时钟域（只保留差值，绝对值无意义），钳制次数计入
 *    `arrival_clamps`。代价是延迟**下降**的样本被压成 0 delta，因此
 *    underuse 事件变少；延迟上升的检测不受影响。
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
#include <string>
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
    void OnRtpSent(std::uint16_t transport_sequence, std::int64_t send_time_us,
                   std::size_t size_bytes);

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

    /// @brief 清空 GCC/历史/统计（连接重建）；序号归零。
    void Reset();

   private:
    /// @brief 合成最终目标码率并钳制到配置边界。
    std::uint64_t ComposeTargetBitrate() const noexcept;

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

    // loss-based 兜底状态。
    std::uint64_t m_loss_based_bitrate = 0;
    std::int64_t m_last_loss_update_us = 0;
    std::int64_t m_last_loss_backoff_us = 0;
    bool m_has_loss_backoff = false;
};

}  // namespace go2cpp::media
