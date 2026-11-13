/**
 * @file rtcp_scheduler.cpp
 * @brief `rtcp_scheduler.hpp` 的实现：RTT 估计（LSR/DLSR + SRTT 平滑）与
 *        NACK 调度的 RTT/2 等待窗。
 *
 * @details 本文件**不**实现 PID/BLP 编码（`rtx.cpp` 唯一）与 per-seq 限速
 *          （`NackGenerator` 唯一）；`NackScheduler` 只做「RTT 注入 + 等待窗 +
 *          复合包块封装」。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include "go2cpp/media/rtcp_scheduler.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace go2cpp::media {
namespace {

/// @brief 把 RTT 钳制到配置区间；`min > max` 时以 `min` 为准。
std::uint32_t ClampRtt(std::uint32_t rtt_ms, const NackSchedulerConfig& config) noexcept {
    const std::uint32_t low = config.min_rtt_ms;
    const std::uint32_t high = std::max(low, config.max_rtt_ms);
    return std::clamp(rtt_ms, low, high);
}

/// @brief 用钳制后的 RTT 构造 `NackGenerator` 配置（透传窗口/重试/上限）。
NackGeneratorConfig MakeGeneratorConfigFrom(const NackSchedulerConfig& config,
                                        std::uint32_t rtt_ms) noexcept {
    NackGeneratorConfig generator;
    generator.reorder_window = config.reorder_window;
    generator.rtt_ms = rtt_ms;
    generator.max_retries = config.max_retries;
    generator.max_missing = config.max_missing;
    return generator;
}

/// @brief 1/65536 秒单位的 RTT 换算成毫秒（四舍五入）。
std::uint32_t UnitsToMs(std::uint32_t units) noexcept {
    return (units * 1000U + kRtcpNtpUnitsPerSecond / 2U) / kRtcpNtpUnitsPerSecond;
}

}  // namespace

// ---------------------------------------------------------------------------
// RttEstimator
// ---------------------------------------------------------------------------

RttEstimator::RttEstimator(std::uint32_t initial_rtt_ms) noexcept
    : initial_rtt_ms_(initial_rtt_ms) {}

void RttEstimator::Reset(std::uint32_t initial_rtt_ms) noexcept {
    initial_rtt_ms_ = initial_rtt_ms;
    srtt_units_ = 0;
    last_rtt_units_ = 0;
    samples_ = 0;
    last_sr_lsr_ = 0;
}

std::uint32_t RttEstimator::RecordSentSenderReport(std::uint32_t ntp_seconds,
                                                   std::uint32_t ntp_fractions) noexcept {
    last_sr_lsr_ = MakeLsSr(ntp_seconds, ntp_fractions);
    return last_sr_lsr_;
}

std::uint32_t RttEstimator::MakeDlsr(std::uint64_t now_ms, std::uint64_t last_sr_ms) noexcept {
    if (now_ms <= last_sr_ms) {
        return 0;
    }
    const std::uint64_t delta_ms = now_ms - last_sr_ms;
    const std::uint64_t units = (delta_ms * kRtcpNtpUnitsPerSecond) / 1000U;
    if (units > 0xFFFFFFFFULL) {
        return 0xFFFFFFFFU;  // 饱和：DLSR 是 32 位字段。
    }
    return static_cast<std::uint32_t>(units);
}

bool RttEstimator::OnReportBlock(const RtcpReportBlock& block, std::uint32_t now_ntp_seconds,
                                 std::uint32_t now_ntp_fractions,
                                 std::uint32_t* rtt_ms) noexcept {
    // step1: LSR=0 → 对端还没收到本端 SR，没有样本。
    if (block.last_sr == 0U) {
        return false;
    }
    // step2/step3: RTT = (now - LSR - DLSR)，32 位模运算（NTP 中间 32 位可能回绕）。
    const std::uint32_t now_middle = MakeLsSr(now_ntp_seconds, now_ntp_fractions);
    const std::uint32_t rtt_units = now_middle - block.last_sr - block.delay_since_last_sr;

    // step4: 0 与 >60s 视为异常，不污染 SRTT。
    if (rtt_units == 0U || rtt_units > kRtcpMaxRttUnits) {
        return false;
    }
    if (samples_ == 0U) {
        srtt_units_ = rtt_units;
    } else {
        // RFC 3550 附录 A.3：srtt = 7/8 * srtt + 1/8 * rtt（定点截断）。
        srtt_units_ = (7U * srtt_units_ + rtt_units) / 8U;
    }
    last_rtt_units_ = rtt_units;
    ++samples_;

    // step5: 写出本次 RTT（毫秒）。
    if (rtt_ms != nullptr) {
        *rtt_ms = UnitsToMs(rtt_units);
    }
    return true;
}

std::uint32_t RttEstimator::rtt_ms() const noexcept {
    if (samples_ == 0U) {
        return initial_rtt_ms_;
    }
    return UnitsToMs(srtt_units_);
}

std::uint32_t RttEstimator::last_rtt_ms() const noexcept {
    if (samples_ == 0U) {
        return 0;
    }
    return UnitsToMs(last_rtt_units_);
}

// ---------------------------------------------------------------------------
// NackScheduler
// ---------------------------------------------------------------------------

NackScheduler::NackScheduler(NackSchedulerConfig config)
    : config_(config),
      generator_config_(MakeGeneratorConfigFrom(config, ClampRtt(config.initial_rtt_ms, config))),
      generator_(generator_config_),
      rtt_ms_(generator_config_.rtt_ms) {}

std::vector<std::uint16_t> NackScheduler::OnPacket(std::uint16_t seq, std::uint64_t now_ms) {
    // step1: 缺口检测与限速完全交给 G5 的 NackGenerator。
    std::vector<std::uint16_t> requests = generator_.OnPacket(seq, now_ms);

    // step2: 该 seq 已到达，撤销等待记录。
    waits_.erase(seq);

    // step3: 记录本轮请求的首次/最近时刻，供 RTT/2 等待窗使用。
    for (std::uint16_t requested : requests) {
        auto it = waits_.find(requested);
        if (it == waits_.end()) {
            waits_.emplace(requested, WaitInfo{now_ms, now_ms});
        } else {
            it->second.last_request_ms = now_ms;
        }
    }

    // step4: 缺失表已清空时应用待更新的 RTT 限速。
    RebuildGeneratorIfIdle();
    return requests;
}

void NackScheduler::UpdateRtt(std::uint32_t rtt_ms) noexcept {
    const std::uint32_t clamped = ClampRtt(rtt_ms, config_);
    if (clamped == rtt_ms_) {
        return;
    }
    rtt_ms_ = clamped;
    // 新值与生成器当前限速相同 → 取消待应用值（避免旧 pending 覆盖新值）。
    pending_rtt_ms_ = (generator_config_.rtt_ms == clamped) ? 0U : clamped;
    RebuildGeneratorIfIdle();
}

std::uint32_t NackScheduler::RetransmitWaitMs() const noexcept {
    // 「RTT/2」：重传的最短合理到达时间；下限 1ms 避免 RTT 很小时等待窗为 0。
    return std::max<std::uint32_t>(1U, rtt_ms_ / 2U);
}

std::vector<std::uint16_t> NackScheduler::ExpiredWaits(std::uint64_t now_ms) const {
    std::vector<std::uint16_t> expired;
    const std::uint32_t wait_ms = RetransmitWaitMs();
    for (const auto& entry : waits_) {
        if (!generator_.IsMissing(entry.first)) {
            continue;  // 已恢复（迟到/FEC），不再算等待超时。
        }
        const std::uint64_t age =
            now_ms >= entry.second.last_request_ms ? now_ms - entry.second.last_request_ms : 0U;
        if (age >= wait_ms) {
            expired.push_back(entry.first);
        }
    }
    return expired;
}

std::vector<std::uint8_t> NackScheduler::BuildNackCompound(
    std::uint32_t sender_ssrc, std::uint32_t media_ssrc,
    const std::vector<std::uint16_t>& seqs) const {
    // 复用 G5 的 EncodeNack（BLP 唯一实现），本层只封装成 RTCP 块。
    return EncodeNackRtcp(sender_ssrc, media_ssrc, seqs);
}

void NackScheduler::Cancel(std::uint16_t seq) noexcept {
    generator_.Cancel(seq);
    waits_.erase(seq);
}

bool NackScheduler::IsMissing(std::uint16_t seq) const noexcept {
    return generator_.IsMissing(seq);
}

std::size_t NackScheduler::missing_count() const noexcept { return generator_.missing_count(); }

void NackScheduler::Reset() noexcept {
    generator_.Reset();
    waits_.clear();
    // 有 pending RTT 时顺便重建，让限速跟随最新估计。
    if (pending_rtt_ms_ != 0U) {
        generator_config_.rtt_ms = pending_rtt_ms_;
        pending_rtt_ms_ = 0;
        generator_ = NackGenerator(generator_config_);
    }
}

void NackScheduler::RebuildGeneratorIfIdle() noexcept {
    if (pending_rtt_ms_ == 0U || generator_.missing_count() != 0U) {
        return;
    }
    generator_config_.rtt_ms = pending_rtt_ms_;
    pending_rtt_ms_ = 0;
    generator_ = NackGenerator(generator_config_);
    waits_.clear();
}

}  // namespace go2cpp::media
