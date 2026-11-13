/**
 * @file pacer.cpp
 * @brief IntervalBudget + 优先队列 Pacer 实现。
 * @details 关键不变量：
 *          - 预算永远不超过 `max(rate × window, min_burst)`，因此任何一次
 *            长 sleep 之后最多爆发一个窗口 + 一个包的额度；
 *          - `Process` 只在「预算非负」时开始发新包，发完一个包允许把预算
 *            打成负数（欠债），下一轮循环立即停下；
 *          - 空队列时 `Process` 直接返回 0、`NextSendTimeUs` 返回
 *            `INT64_MAX`，调用方不会陷入忙轮询。
 *          全部时间为调用方传入的微秒单调时钟，模块不读系统时钟。
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include "go2cpp/media/pacer.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace go2cpp::media {

// ---------------------------------------------------------------------------
// IntervalBudget
// ---------------------------------------------------------------------------

IntervalBudget::IntervalBudget(std::uint64_t rate_bytes_per_sec, double window_ms)
    : m_rate(rate_bytes_per_sec),
      m_window_ms(window_ms > 0.0 ? window_ms : 5.0) {
    RecomputeCapacity();
}

void IntervalBudget::SetRate(std::uint64_t rate_bytes_per_sec) noexcept {
    m_rate = rate_bytes_per_sec;
    RecomputeCapacity();
    m_bytes = std::min<std::int64_t>(m_bytes, m_capacity);
}

void IntervalBudget::SetWindowMs(double window_ms) noexcept {
    m_window_ms = window_ms > 0.0 ? window_ms : 5.0;
    RecomputeCapacity();
    m_bytes = std::min<std::int64_t>(m_bytes, m_capacity);
}

void IntervalBudget::SetMinimumCapacity(std::int64_t min_bytes) noexcept {
    m_min_capacity = std::max<std::int64_t>(min_bytes, 0);
    RecomputeCapacity();
    m_bytes = std::min<std::int64_t>(m_bytes, m_capacity);
}

void IntervalBudget::RecomputeCapacity() noexcept {
    const double raw = static_cast<double>(m_rate) * m_window_ms / 1000.0;
    const double clamped = std::min(raw, static_cast<double>(std::numeric_limits<std::int64_t>::max() / 2));
    m_capacity = std::max<std::int64_t>(static_cast<std::int64_t>(clamped), m_min_capacity);
}

std::int64_t IntervalBudget::Increase(std::int64_t dt_us) noexcept {
    if (dt_us <= 0) {
        return 0;
    }
    // 不足 1 字节的积分余数跨调用保留：低码率 + 高频 tick 时不会永远为 0。
    m_fractional_bytes += static_cast<double>(m_rate) * static_cast<double>(dt_us) / 1'000'000.0;
    const double whole = std::floor(m_fractional_bytes);
    if (whole < 1.0) {
        return 0;
    }
    m_fractional_bytes -= whole;
    const std::int64_t before = m_bytes;
    m_bytes = std::min<std::int64_t>(m_bytes + static_cast<std::int64_t>(whole), m_capacity);
    return m_bytes - before;
}

void IntervalBudget::Use(std::size_t bytes) noexcept {
    m_bytes -= static_cast<std::int64_t>(bytes);
}

void IntervalBudget::Reset(std::int64_t initial_bytes) noexcept {
    m_bytes = std::min<std::int64_t>(std::max<std::int64_t>(initial_bytes, 0), m_capacity);
    m_fractional_bytes = 0.0;
}

double IntervalBudget::budget_ratio() const noexcept {
    if (m_capacity <= 0) {
        return 0.0;
    }
    return static_cast<double>(m_bytes) / static_cast<double>(m_capacity);
}

// ---------------------------------------------------------------------------
// Pacer
// ---------------------------------------------------------------------------

Pacer::Pacer(const PacerConfig& config) : m_config(config) {
    if (!(m_config.budget_window_ms > 0.0)) {
        m_config.budget_window_ms = 5.0;
    }
    if (m_config.max_queue_packets == 0) {
        m_config.max_queue_packets = 1;
    }
    if (m_config.max_probe_packets == 0) {
        m_config.max_probe_packets = 1;
    }
    if (m_config.max_padding_bytes == 0) {
        m_config.max_padding_bytes = 1200;
    }
    m_budget.SetWindowMs(m_config.budget_window_ms);
    m_budget.SetMinimumCapacity(static_cast<std::int64_t>(m_config.min_burst_bytes));
    m_budget.SetRate(m_config.initial_bitrate_bytes_per_sec);
    m_budget.Reset(m_budget.capacity_bytes());
    m_normal_rate_bytes_per_sec = m_config.initial_bitrate_bytes_per_sec;
    m_probe_target_rate = m_normal_rate_bytes_per_sec;
}

void Pacer::SetTargetBitrate(std::uint64_t bytes_per_sec) {
    // step1: 正常码率始终记录；探测期间不覆盖探测码率，避免 GCC 反馈把正在
    //        进行的探测突发掐断。
    m_normal_rate_bytes_per_sec = bytes_per_sec;
    if (!IsProbing()) {
        m_budget.SetRate(bytes_per_sec);
        m_probe_target_rate = bytes_per_sec;
    }
}

void Pacer::StartProbe(std::size_t num_packets, std::uint64_t target_bitrate_bytes_per_sec) {
    // step1: 0 包不启动探测（调用方若想结束探测应调 CancelProbe）。
    if (num_packets == 0) {
        return;
    }
    if (num_packets > m_config.max_probe_packets) {
        num_packets = m_config.max_probe_packets;
    }
    // step2: 首次进入探测时保存正常码率并计轮数；重复调用只覆盖剩余额度。
    if (!IsProbing()) {
        m_normal_rate_bytes_per_sec = m_budget.rate();
        ++m_stats.probe_rounds;
    }
    // step3: 切到探测码率（0 表示沿用当前码率），设置额度。
    m_probe_target_rate =
        target_bitrate_bytes_per_sec > 0 ? target_bitrate_bytes_per_sec : m_budget.rate();
    m_budget.SetRate(m_probe_target_rate);
    m_probe_packets_remaining = num_packets;
}

void Pacer::CancelProbe() noexcept {
    if (m_probe_packets_remaining == 0) {
        return;
    }
    FinishProbe();
}

void Pacer::FinishProbe() noexcept {
    m_probe_packets_remaining = 0;
    m_probe_target_rate = m_normal_rate_bytes_per_sec;
    // 探测期间透支的预算（负数）保留：探测结束后按正常码率偿还，第 N+1 个包
    // 自然回到预算限制，而不是继续无限制突发。
    m_budget.SetRate(m_normal_rate_bytes_per_sec);
}

bool Pacer::Enqueue(PacerPacket packet, std::int64_t now_us) {
    return EnqueueInternal(packet, now_us, false);
}

bool Pacer::EnqueuePadding(std::uint32_t size_bytes, std::int64_t now_us) {
    // step1: 0 字节 padding 无意义（RTP padding 至少 1 字节），直接拒绝；
    //        超过 MTU 上限时钳制，保证生成的包一定能上线。
    if (size_bytes == 0) {
        ++m_stats.padding_rejected_packets;
        return false;
    }
    std::uint32_t size = size_bytes;
    if (size > m_config.max_padding_bytes) {
        size = m_config.max_padding_bytes;
        ++m_stats.padding_clamped_packets;
    }
    // step2: 独立 id 空间 + is_padding 标记：应用层按 id 建重传历史时天然不会
    //        把 padding 收进去。
    PacerPacket packet;
    packet.id = kPacerPaddingIdFlag | (m_next_padding_id++);
    packet.size_bytes = size;
    packet.priority = kPacerPaddingPriority;
    packet.is_padding = true;
    // step3: 与真实包共用容量上限。
    if (!EnqueueInternal(packet, now_us, true)) {
        return false;
    }
    ++m_stats.padding_enqueued_packets;
    m_stats.padding_enqueued_bytes += size;
    return true;
}

bool Pacer::EnqueueInternal(PacerPacket packet, std::int64_t now_us, bool padding) {
    if (m_queued_packets + 1 > m_config.max_queue_packets ||
        m_queued_bytes + static_cast<std::int64_t>(packet.size_bytes) >
            static_cast<std::int64_t>(m_config.max_queue_bytes)) {
        ++m_stats.rejected_packets;
        if (padding) {
            ++m_stats.padding_rejected_packets;
        }
        return false;
    }
    if (padding) {
        packet.is_padding = true;
        packet.priority = kPacerPaddingPriority;
    }
    if (packet.priority > kPacerPaddingPriority) {
        packet.priority = kPacerPaddingPriority;
    }
    packet.enqueue_time_us = now_us;
    packet.not_before_us = std::max<std::int64_t>(packet.not_before_us, now_us);
    m_queues[packet.priority].push_back(packet);
    ++m_queued_packets;
    m_queued_bytes += static_cast<std::int64_t>(packet.size_bytes);
    ++m_stats.enqueued_packets;
    m_stats.enqueued_bytes += packet.size_bytes;
    return true;
}

std::int64_t Pacer::BudgetFor(std::int64_t dt_us) {
    return m_budget.Increase(dt_us);
}

std::size_t Pacer::Process(std::int64_t now_us, std::vector<PacerPacket>* out) {
    if (out == nullptr) {
        return 0;
    }
    if (!m_has_time_base) {
        // step1: 首次调用建立基准并给满一个窗口的初始预算：允许首包立即发出，
        //        否则低码率 + 5ms 窗口会让第一个包必然等 5ms。
        m_has_time_base = true;
        m_last_update_us = now_us;
        m_budget.Reset(m_budget.capacity_bytes());
    }
    m_now_us = now_us;
    // step2: 时间换预算；dt 为负（时钟回退）按 0 处理。
    if (now_us > m_last_update_us) {
        BudgetFor(now_us - m_last_update_us);
        m_last_update_us = now_us;
    }

    std::size_t sent = 0;
    while (m_queued_packets > 0) {
        // step3: 取最高优先级队头；not_before 未到的包挡住本档（保持顺序）。
        PacerPacket* head = HeadPacket();
        if (head == nullptr || head->not_before_us > now_us) {
            break;
        }
        const bool probing = m_probe_packets_remaining > 0;
        const std::int64_t remaining = m_budget.bytes_remaining();
        // step4: 预算为负说明上一包已经透支，必须先等时间偿还。探测模式下
        //        （probing=true）跳过这一步：探测包必须无视预算连发。
        if (!probing) {
            if (remaining < 0) {
                ++m_stats.budget_blocks;
                break;
            }
            if (!m_config.allow_packet_debt &&
                remaining < static_cast<std::int64_t>(head->size_bytes)) {
                ++m_stats.budget_blocks;
                break;
            }
        }
        PacerPacket packet = *head;
        PopHead();
        m_budget.Use(packet.size_bytes);
        if (!probing && m_budget.bytes_remaining() < 0) {
            ++m_stats.debt_packets;
        }
        if (packet.is_padding) {
            ++m_stats.padding_sent_packets;
            m_stats.padding_sent_bytes += packet.size_bytes;
        }
        if (probing) {
            // 探测额度只按「真实发出」递减；额度用尽的那一包仍按探测处理，
            // 发完后立刻恢复正常码率，下一包回到预算限制。
            --m_probe_packets_remaining;
            ++m_stats.probe_packets_sent;
            if (m_probe_packets_remaining == 0) {
                FinishProbe();
            }
        }
        // step5: 统计排队时延并写出；欠债时下一轮循环会因预算为负而停下。
        if (m_stats.last_send_time_us >= 0) {
            const std::int64_t delay_us = now_us - packet.enqueue_time_us;
            m_stats.max_queue_delay_us = std::max<std::int64_t>(m_stats.max_queue_delay_us, delay_us);
        }
        m_stats.last_send_time_us = now_us;
        ++sent;
        ++m_stats.sent_packets;
        m_stats.sent_bytes += packet.size_bytes;
        out->push_back(packet);
    }
    return sent;
}

std::int64_t Pacer::NextSendTimeUs() const noexcept {
    const PacerPacket* head = HeadPacket();
    if (head == nullptr) {
        return std::numeric_limits<std::int64_t>::max();
    }
    const std::int64_t now = m_has_time_base ? m_now_us : 0;
    std::int64_t result = now;
    if (head->not_before_us > result) {
        result = head->not_before_us;
    }
    if (m_probe_packets_remaining > 0) {
        // 探测额度内不受预算限制：有包就能立即发。
        return result;
    }
    const std::int64_t remaining = m_budget.bytes_remaining();
    if (remaining < 0) {
        const std::uint64_t rate = m_budget.rate();
        if (rate == 0) {
            return std::numeric_limits<std::int64_t>::max();  // 码率 0：永远还不清。
        }
        const std::int64_t debt_us =
            static_cast<std::int64_t>((static_cast<std::uint64_t>(-remaining) * 1'000'000ULL +
                                       rate - 1) / rate);
        const std::int64_t paid_at = now + debt_us;
        if (paid_at > result) {
            result = paid_at;
        }
    }
    return result;
}

void Pacer::Reset() {
    for (std::deque<PacerPacket>& queue : m_queues) {
        queue.clear();
    }
    m_queued_packets = 0;
    m_queued_bytes = 0;
    m_has_time_base = false;
    m_last_update_us = 0;
    m_now_us = 0;
    m_stats = PacerStats();
    m_probe_packets_remaining = 0;
    m_probe_target_rate = m_normal_rate_bytes_per_sec;
    m_next_padding_id = 0;
    m_budget.SetRate(m_normal_rate_bytes_per_sec);
    m_budget.Reset(m_budget.capacity_bytes());
}

PacerPacket* Pacer::HeadPacket() noexcept {
    for (std::deque<PacerPacket>& queue : m_queues) {
        if (!queue.empty()) {
            return &queue.front();
        }
    }
    return nullptr;
}

const PacerPacket* Pacer::HeadPacket() const noexcept {
    for (const std::deque<PacerPacket>& queue : m_queues) {
        if (!queue.empty()) {
            return &queue.front();
        }
    }
    return nullptr;
}

void Pacer::PopHead() {
    for (std::deque<PacerPacket>& queue : m_queues) {
        if (!queue.empty()) {
            m_queued_bytes -= static_cast<std::int64_t>(queue.front().size_bytes);
            queue.pop_front();
            --m_queued_packets;
            return;
        }
    }
}

}  // namespace go2cpp::media
