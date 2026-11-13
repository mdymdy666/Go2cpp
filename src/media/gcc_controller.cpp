/**
 * @file gcc_controller.cpp
 * @brief GCC 接线适配层实现：反馈还原、时钟域映射、丢包兜底与目标码率合成。
 * @details 本文件只做「粘合」，不重新实现 trendline/AIMD——那部分在
 *          `src/bento/net/bwe_gcc.cpp`（已有单测 `tests/net/test_bwe_gcc.cpp`）。
 *          因此这里的行为可以逐条对照：延迟上升 → `GccTrendState::kOverusing`
 *          → `BweGcc` 降速；延迟平稳 → 缓慢升速；丢包 >10% → 独立的
 *          loss-based 速率乘 0.85。
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include "go2cpp/media/gcc_controller.hpp"

#include <algorithm>
#include <cmath>

namespace go2cpp::media {
namespace {

std::uint64_t ClampBitrate(std::uint64_t value, std::uint64_t lower, std::uint64_t upper) noexcept {
    if (upper < lower) {
        upper = lower;
    }
    return std::min(std::max(value, lower), upper);
}

}  // namespace

GccCongestionController::GccCongestionController(const GccControllerConfig& config) {
    SetConfig(config);
}

void GccCongestionController::SetConfig(const GccControllerConfig& config) {
    m_config = config;
    if (!(m_config.loss_fraction_threshold >= 0.0) || m_config.loss_fraction_threshold >= 1.0) {
        m_config.loss_fraction_threshold = 0.10;
    }
    if (!(m_config.loss_backoff_factor > 0.0) || m_config.loss_backoff_factor > 1.0) {
        m_config.loss_backoff_factor = 0.85;
    }
    if (!(m_config.loss_recovery_gain_per_sec >= 0.0)) {
        m_config.loss_recovery_gain_per_sec = 0.08;
    }
    if (m_config.loss_backoff_interval_us < 0) {
        m_config.loss_backoff_interval_us = 0;
    }
    if (m_config.min_bitrate_bytes_per_sec == 0) {
        m_config.min_bitrate_bytes_per_sec = 1;
    }
    if (m_config.max_bitrate_bytes_per_sec < m_config.min_bitrate_bytes_per_sec) {
        m_config.max_bitrate_bytes_per_sec = m_config.min_bitrate_bytes_per_sec;
    }
    if (m_config.send_history_capacity == 0) {
        m_config.send_history_capacity = 1;
    }
    m_gcc.SetConfig(m_config.gcc);
    m_history = TwccSendHistory(m_config.send_history_capacity);
    Reset();
}

void GccCongestionController::Reset() {
    m_gcc.Reset();
    m_history.Clear();
    m_stats = GccControllerStats();
    m_next_transport_sequence = 0;
    m_has_arrival_offset = false;
    m_arrival_offset_us = 0;
    m_has_last_feed = false;
    m_last_feed_send_ms = 0;
    m_last_feed_arrival_ms = 0;
    m_loss_based_bitrate = 0;
    m_last_loss_update_us = 0;
    m_last_loss_backoff_us = 0;
    m_has_loss_backoff = false;
}

std::uint16_t GccCongestionController::AllocateTransportSequence() noexcept {
    return m_next_transport_sequence++;
}

void GccCongestionController::OnRtpSent(std::uint16_t transport_sequence,
                                        std::int64_t send_time_us, std::size_t size_bytes) {
    m_history.OnSent(transport_sequence, send_time_us, size_bytes);
}

bool GccCongestionController::FeedTwcc(const std::uint8_t* rtcp, std::size_t bytes,
                                       std::int64_t now_us) {
    TwccFeedback feedback;
    std::string error;
    if (!ParseTwccFeedback(rtcp, bytes, &feedback, &error)) {
        ++m_stats.feedback_parse_errors;
        return false;
    }
    return FeedTwcc(feedback, now_us);
}

bool GccCongestionController::FeedTwcc(const TwccFeedback& feedback, std::int64_t now_us) {
    if (feedback.packets.size() != feedback.status_count) {
        return false;
    }
    ++m_stats.feedbacks;

    // step1: 反馈序号 → 发送历史里的 (send, arrival, size)。
    std::vector<TwccPacketSample> samples;
    m_history.Resolve(feedback, &samples);
    m_stats.samples_resolved += samples.size();
    m_stats.history_misses = m_history.stats().missing;

    // step2: 过滤回退样本并做时钟域映射。首样本建立固定偏移；映射后的到达
    //        时间若早于发送时间（延迟下降/时钟漂移），钳制到发送时间，
    //        保证 BweGcc 不会把合法样本当坏时钟丢掉。
    for (const TwccPacketSample& sample : samples) {
        if (sample.send_time_us < 0) {
            ++m_stats.samples_dropped;
            continue;
        }
        const std::uint64_t send_ms =
            static_cast<std::uint64_t>(sample.send_time_us) / 1000U;
        if (m_has_last_feed && send_ms < m_last_feed_send_ms) {
            ++m_stats.samples_dropped;
            continue;
        }
        if (!m_has_arrival_offset) {
            m_arrival_offset_us = sample.send_time_us - sample.arrival_time_us;
            m_has_arrival_offset = true;
        }
        std::int64_t mapped_arrival_us = sample.arrival_time_us + m_arrival_offset_us;
        if (m_config.clamp_arrival_to_send_time && mapped_arrival_us < sample.send_time_us) {
            mapped_arrival_us = sample.send_time_us;
            ++m_stats.arrival_clamps;
        }
        if (mapped_arrival_us < 0) {
            ++m_stats.samples_dropped;
            continue;
        }
        std::uint64_t arrival_ms = static_cast<std::uint64_t>(mapped_arrival_us) / 1000U;
        // 同一反馈内乱序到达会让 arrival 回退；BweGcc 会把它当「0 delta」，
        // 这里统一钳制到上次值，避免人为放大/缩小累计延迟。
        if (m_has_last_feed && arrival_ms < m_last_feed_arrival_ms) {
            arrival_ms = m_last_feed_arrival_ms;
        }
        // step3: 喂延迟梯度估计器（毫秒精度、payload 仅统计）。
        m_gcc.OnPacketFeedback(send_ms, arrival_ms, sample.size_bytes);
        ++m_stats.samples_fed;
        m_last_feed_send_ms = send_ms;
        m_last_feed_arrival_ms = arrival_ms;
        m_has_last_feed = true;
    }

    // step4: 丢包兜底。瞬时丢包率 > 阈值时把 loss-based 速率乘 0.85（有节流）；
    //        无丢包时按 +8%/s 恢复，且不超过当前 GCC 速率。
    const double instant_loss = feedback.loss_fraction();
    m_stats.last_loss_fraction = instant_loss;
    m_stats.smoothed_loss_fraction =
        0.7 * m_stats.smoothed_loss_fraction + 0.3 * instant_loss;
    const std::uint64_t gcc_rate = m_gcc.TargetBitrate();
    const bool over_threshold =
        m_config.enable_loss_backoff && instant_loss > m_config.loss_fraction_threshold;
    const bool throttled =
        m_has_loss_backoff && (now_us - m_last_loss_backoff_us) < m_config.loss_backoff_interval_us;
    if (over_threshold && !throttled) {
        const std::uint64_t base =
            m_loss_based_bitrate == 0 ? gcc_rate : std::min(m_loss_based_bitrate, gcc_rate);
        const double reduced = static_cast<double>(base) * m_config.loss_backoff_factor;
        const std::uint64_t floor_rate = m_config.min_bitrate_bytes_per_sec;
        m_loss_based_bitrate =
            std::max(static_cast<std::uint64_t>(reduced > 1.0 ? reduced : 1.0), floor_rate);
        m_last_loss_update_us = now_us;
        m_last_loss_backoff_us = now_us;
        m_has_loss_backoff = true;
        ++m_stats.loss_backoff_events;
    } else if (m_loss_based_bitrate > 0 && !over_threshold) {
        const std::int64_t elapsed_us =
            now_us > m_last_loss_update_us ? now_us - m_last_loss_update_us : 0;
        if (elapsed_us > 0) {
            const double elapsed_s = static_cast<double>(elapsed_us) / 1'000'000.0;
            double grown = static_cast<double>(m_loss_based_bitrate) *
                           std::pow(1.0 + m_config.loss_recovery_gain_per_sec, elapsed_s);
            const double ceiling = static_cast<double>(std::max(gcc_rate, m_config.min_bitrate_bytes_per_sec));
            if (grown > ceiling) {
                grown = ceiling;
            }
            m_loss_based_bitrate = static_cast<std::uint64_t>(grown);
            m_last_loss_update_us = now_us;
        }
    }

    // step5: 统计快照（合成后的 TargetBitrate 在读取时计算）。
    m_stats.last_delay_based_bitrate = gcc_rate;
    m_stats.last_loss_based_bitrate = m_loss_based_bitrate;
    return true;
}

std::uint64_t GccCongestionController::ComposeTargetBitrate() const noexcept {
    std::uint64_t target = m_gcc.TargetBitrate();
    if (m_loss_based_bitrate > 0) {
        target = std::min(target, m_loss_based_bitrate);
    }
    return ClampBitrate(target, m_config.min_bitrate_bytes_per_sec,
                        m_config.max_bitrate_bytes_per_sec);
}

std::uint64_t GccCongestionController::TargetBitrate() const noexcept {
    return ComposeTargetBitrate();
}

}  // namespace go2cpp::media
