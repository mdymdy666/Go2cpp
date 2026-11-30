/**
 * @file jitter_buffer.cpp
 * @brief `JitterBuffer` 的实现：环形槽位寻址、RFC 3550 抖动估计、深度自适应。
 * @details 热路径（`Push` 命中 `kAccepted`、`Pop` 命中 `kOk`）不含堆分配、不含
 *          锁、不含原子操作、不含虚调用，只有数组寻址 + 一次 `memcpy`。
 *          所有可变量都在构造期定型（容量 / 槽宽），运行期不增长。
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include "go2cpp/media/jitter_buffer.hpp"

#include <algorithm>
#include <cstring>

namespace go2cpp::media {
namespace {

/// @brief 最小槽数（低于它没有重排意义）。
constexpr std::uint32_t kMinCapacity = 8;

/// @brief 槽内 64B 对齐（`memcpy` 与缓存行友好）。
constexpr std::size_t kSlotAlign = 64;

/// @brief 环槽数规范化为 2 的幂并 clamp 到 `[kMinCapacity, kMaxJitterCapacity]`。
std::uint32_t NormalizeCapacity(std::uint32_t value) noexcept {
    std::uint32_t capacity = kMinCapacity;
    while (capacity < value && capacity < kMaxJitterCapacity) {
        capacity <<= 1;
    }
    return capacity;
}

/// @brief 每槽负载容量：clamp 到 `[64B, kMaxJitterPayloadBytes]` 后向上 64B 对齐。
std::size_t NormalizeSlotBytes(std::size_t value) noexcept {
    std::size_t clamped = value < kSlotAlign ? kSlotAlign : value;
    if (clamped > kMaxJitterPayloadBytes) {
        clamped = kMaxJitterPayloadBytes;
    }
    return (clamped + kSlotAlign - 1) & ~(kSlotAlign - 1);
}

}  // namespace

JitterBuffer::JitterBuffer(const JitterBufferConfig& config) : m_config(config) {
    m_capacity = NormalizeCapacity(m_config.capacity);
    m_mask = m_capacity - 1;
    m_slot_bytes = NormalizeSlotBytes(m_config.max_payload_bytes);

    // 规范化配置：调用方传 0/非法值时也不会产生除零或负深度。
    m_config.capacity = m_capacity;
    m_config.max_payload_bytes = m_slot_bytes;
    if (m_config.timestamp_hz == 0) {
        m_config.timestamp_hz = 90000;
    }
    if (m_config.min_delay_ns < 0) {
        m_config.min_delay_ns = 0;
    }
    if (m_config.max_delay_ns < m_config.min_delay_ns) {
        m_config.max_delay_ns = m_config.min_delay_ns;
    }
    if (m_config.base_delay_ns < m_config.min_delay_ns) {
        m_config.base_delay_ns = m_config.min_delay_ns;
    }
    if (m_config.base_delay_ns > m_config.max_delay_ns) {
        m_config.base_delay_ns = m_config.max_delay_ns;
    }
    if (m_config.jitter_factor_q8 == 0) {
        m_config.jitter_factor_q8 = 256;  // Q8：256 = 1.0x
    }
    // 时间戳 -> 纳秒的 Q16 定点比例：构造期算一次，热路径只做乘法+移位。
    m_ts_scale_q16 =
        (1'000'000'000LL << 16) / static_cast<std::int64_t>(m_config.timestamp_hz);

    // 构造期一次性分配：之后无论收多少包都不再申请内存。
    m_meta.reset(new SlotMeta[m_capacity]());
    m_pool.reset(new std::uint8_t[static_cast<std::size_t>(m_capacity) * m_slot_bytes]);
    if (m_config.deliver_late) {
        m_late_meta.reset(new LateMeta[kJitterLateSlots]());
        m_late_pool.reset(
            new std::uint8_t[static_cast<std::size_t>(kJitterLateSlots) * m_slot_bytes]);
    }
    m_target_delay_ns = m_config.base_delay_ns;
}

JitterBuffer::~JitterBuffer() = default;

PushResult JitterBuffer::Push(std::uint32_t seq, std::uint32_t timestamp,
                              const std::uint8_t* payload, std::size_t bytes,
                              std::int64_t arrival_ns) noexcept {
    if (payload == nullptr || bytes == 0 || bytes > m_slot_bytes) {
        ++m_stats.dropped_invalid;
        return PushResult::kDroppedInvalid;
    }

    if (!m_anchored) {
        m_anchored = true;
        m_next_seq = seq;
        m_highest_seq = seq;
        m_hole_deadline_ns = 0;
    }
    if (!m_has_first_arrival) {
        m_has_first_arrival = true;
        m_first_arrival_ns = arrival_ns;
    }
    ++m_stats.received;

    std::int32_t ahead = static_cast<std::int32_t>(seq - m_next_seq);
    if (ahead < 0) {
        // 序号已经滑过交付点：迟到。
        const std::uint32_t late_by = static_cast<std::uint32_t>(-ahead);
        if (!m_delivered_any && late_by <= m_config.late_tolerance) {
            // 首帧尚未交付：向前回锚，吸收「第一个包本身就乱序」的启动期问题。
            m_next_seq = seq;
            ahead = 0;
        } else if (m_config.deliver_late && late_by <= m_config.late_tolerance &&
                   m_late_count < kJitterLateSlots) {
            PushLate(seq, timestamp, payload, bytes, arrival_ns);
            return PushResult::kLateQueued;
        } else {
            // 视频默认路径：解码器按参考帧顺序工作，乱序补发会让它重置，故丢弃。
            ++m_stats.dropped_late;
            return PushResult::kDroppedLate;
        }
    }

    bool discontinuity = false;
    if (ahead > 0 && static_cast<std::uint32_t>(ahead) >= m_capacity) {
        // 跳变超过整个窗口：对端重启或长时间断流，重锚而不是永久追赶。
        ++m_stats.discontinuities;
        ResetTo(seq);
        ahead = 0;
        discontinuity = true;
    }

    const std::size_t idx = static_cast<std::size_t>(seq) & m_mask;
    SlotMeta* meta = m_meta.get() + idx;
    if (meta->occupied != 0) {
        if (meta->seq == seq) {
            ++m_stats.duplicates;
            return PushResult::kDuplicate;
        }
        // 同槽但序号不同 = 窗口已滑过一整圈，旧包被新包覆盖。
        ++m_stats.overwrites;
        --m_buffered;
    }

    UpdateJitter(timestamp, arrival_ns);

    std::memcpy(m_pool.get() + idx * m_slot_bytes, payload, bytes);
    meta->seq = seq;
    meta->timestamp = timestamp;
    meta->bytes = static_cast<std::uint32_t>(bytes);
    meta->occupied = 1;
    meta->arrival_ns = arrival_ns;
    ++m_buffered;
    ++m_stats.accepted;
    if (m_buffered > m_stats.max_buffered) {
        m_stats.max_buffered = m_buffered;
    }

    if (ahead <= 0) {
        // 当前空洞被填上，取消等待计时。
        m_hole_deadline_ns = 0;
    }
    if (static_cast<std::int32_t>(seq - m_highest_seq) > 0) {
        m_highest_seq = seq;
    } else if (seq != m_highest_seq) {
        // 乱序到达但落在窗口内：会被 Pop 按序吐出，这里只计数。
        ++m_stats.reordered;
    }
    return discontinuity ? PushResult::kDiscontinuity : PushResult::kAccepted;
}

PopResult JitterBuffer::Pop(JitterPacketView* out, std::int64_t now_ns) noexcept {
    return PopInternal(out, now_ns, false);
}

PopResult JitterBuffer::PopFlush(JitterPacketView* out, std::int64_t now_ns) noexcept {
    return PopInternal(out, now_ns, true);
}

PopResult JitterBuffer::PopInternal(JitterPacketView* out, std::int64_t now_ns,
                                    bool flush) noexcept {
    if (out == nullptr) {
        return PopResult::kEmpty;
    }

    // 迟到补发优先（仅 deliver_late 时可能非空；常规路径只多一次比较）。
    if (m_late_count != 0) {
        const std::size_t slot = static_cast<std::size_t>(m_late_head);
        const LateMeta* late = m_late_meta.get() + slot;
        out->seq = late->seq;
        out->timestamp = late->timestamp;
        out->data = m_late_pool.get() + slot * m_slot_bytes;
        out->bytes = late->bytes;
        out->arrival_ns = late->arrival_ns;
        out->held_ns = now_ns - late->arrival_ns;
        out->late = true;
        m_late_head = (m_late_head + 1) % kJitterLateSlots;
        --m_late_count;
        ++m_stats.late_delivered;
        ++m_stats.delivered;
        return PopResult::kLateDelivered;
    }

    if (m_buffered == 0) {
        return PopResult::kEmpty;
    }

    // 启动缓冲：首帧交付前先攒够 target_delay，让启动期的乱序有机会补上。
    if (!flush && m_config.startup_buffering && !m_delivered_any && m_has_first_arrival) {
        if (now_ns < m_first_arrival_ns + m_target_delay_ns) {
            return PopResult::kEmpty;
        }
    }

    bool skipped = false;
    for (std::uint32_t spins = 0; spins <= m_capacity; ++spins) {
        const std::size_t idx = static_cast<std::size_t>(m_next_seq) & m_mask;
        SlotMeta* meta = m_meta.get() + idx;
        if (meta->occupied != 0 && meta->seq == m_next_seq) {
            out->seq = meta->seq;
            out->timestamp = meta->timestamp;
            out->data = m_pool.get() + idx * m_slot_bytes;
            out->bytes = meta->bytes;
            out->arrival_ns = meta->arrival_ns;
            out->held_ns = now_ns - meta->arrival_ns;
            out->late = false;
            meta->occupied = 0;
            --m_buffered;
            ++m_next_seq;
            ++m_stats.delivered;
            m_delivered_any = true;
            m_hole_deadline_ns = 0;
            return PopResult::kOk;
        }

        // 当前序号缺失：只有「已经收到更晚的包」才说明这是空洞，否则只是还没到。
        if (static_cast<std::int32_t>(m_highest_seq - m_next_seq) <= 0) {
            return skipped ? PopResult::kGapSkipped : PopResult::kEmpty;
        }

        if (!flush && !skipped) {
            // 每个空洞单独计时：next_seq 变了就重新开始等。
            // 一旦本次调用已经判超时跳过（`skipped`），后续空洞属于同一次饥饿事件，
            // 直接连续跳过——否则「连丢 10 个包」要花 10 个渲染 tick 才能追上。
            if (m_hole_deadline_ns == 0 || m_hole_seq != m_next_seq) {
                m_hole_seq = m_next_seq;
                m_hole_deadline_ns = now_ns + m_target_delay_ns;
            }
            if (now_ns < m_hole_deadline_ns) {
                return PopResult::kEmpty;
            }
        }

        // 超过等待窗口（或显式排空）：判定该序号丢失并跳过。
        ++m_stats.gap_events;
        ++m_stats.lost_packets;
        ++m_next_seq;
        m_hole_deadline_ns = 0;
        skipped = true;
    }
    return skipped ? PopResult::kGapSkipped : PopResult::kEmpty;
}

void JitterBuffer::Reset() noexcept {
    std::memset(m_meta.get(), 0, sizeof(SlotMeta) * m_capacity);
    m_buffered = 0;
    m_anchored = false;
    m_has_first_arrival = false;
    m_has_timing = false;
    m_delivered_any = false;
    m_next_seq = 0;
    m_highest_seq = 0;
    m_hole_seq = 0;
    m_hole_deadline_ns = 0;
    m_jitter_ns = 0;
    m_prev_arrival_ns = 0;
    m_prev_timestamp = 0;
    m_first_arrival_ns = 0;
    m_late_head = 0;
    m_late_count = 0;
    m_target_delay_ns = m_config.base_delay_ns;
    m_stats = JitterStats{};
}

void JitterBuffer::ResetTo(std::uint32_t seq) noexcept {
    std::memset(m_meta.get(), 0, sizeof(SlotMeta) * m_capacity);
    m_buffered = 0;
    m_next_seq = seq;
    m_highest_seq = seq;
    m_hole_seq = 0;
    m_hole_deadline_ns = 0;
    m_delivered_any = false;
    m_has_first_arrival = false;
    m_first_arrival_ns = 0;
    m_late_head = 0;
    m_late_count = 0;
    // 断流重锚后旧流的时间戳/到达时刻不再可比：不清时序状态的话，下一次
    // UpdateJitter 的 ts_delta 可达数秒，抖动估计会被直接推到 max_delay。
    m_has_timing = false;
    m_prev_timestamp = 0;
    m_prev_arrival_ns = 0;
    m_jitter_ns = 0;
    m_target_delay_ns = m_config.base_delay_ns;
}

void JitterBuffer::UpdateJitter(std::uint32_t timestamp, std::int64_t arrival_ns) noexcept {
    if (!m_has_timing) {
        m_has_timing = true;
        m_prev_timestamp = timestamp;
        m_prev_arrival_ns = arrival_ns;
        return;
    }

    // RFC 3550 的 D：到达时间差减媒体时间戳差。`int32_t` 差值天然处理 32 位回绕。
    const std::int64_t arrival_delta = arrival_ns - m_prev_arrival_ns;
    const std::int32_t ts_delta = static_cast<std::int32_t>(timestamp - m_prev_timestamp);
    // Q16 定点换算（构造期已算好 1e9/hz），避免运行时 64 位除法。
    const std::int64_t media_delta =
        (static_cast<std::int64_t>(ts_delta) * m_ts_scale_q16) >> 16;
    std::int64_t deviation = arrival_delta - media_delta;
    if (deviation < 0) {
        deviation = -deviation;
    }

    // J += (|D| - J) / 16：整数除法（编译器展开为 3-4 条指令），无浮点、无实现定义行为。
    m_jitter_ns += (deviation - m_jitter_ns) / 16;
    if (m_jitter_ns < 0) {
        m_jitter_ns = 0;
    }
    if (m_jitter_ns > m_config.max_delay_ns) {
        m_jitter_ns = m_config.max_delay_ns;
    }

    m_prev_timestamp = timestamp;
    m_prev_arrival_ns = arrival_ns;
    UpdateDepth();
}

void JitterBuffer::UpdateDepth() noexcept {
    if (!m_config.adaptive) {
        m_target_delay_ns = m_config.base_delay_ns;
        return;
    }
    // Q8 定点：target = base + J * factor。
    const std::int64_t scaled =
        (m_jitter_ns * static_cast<std::int64_t>(m_config.jitter_factor_q8)) >> 8;
    std::int64_t target = m_config.base_delay_ns + scaled;
    if (target < m_config.min_delay_ns) {
        target = m_config.min_delay_ns;
    }
    if (target > m_config.max_delay_ns) {
        target = m_config.max_delay_ns;
    }
    m_target_delay_ns = target;
}

void JitterBuffer::PushLate(std::uint32_t seq, std::uint32_t timestamp,
                            const std::uint8_t* payload, std::size_t bytes,
                            std::int64_t arrival_ns) noexcept {
    const std::size_t slot =
        (static_cast<std::size_t>(m_late_head) + m_late_count) % kJitterLateSlots;
    LateMeta* late = m_late_meta.get() + slot;
    std::memcpy(m_late_pool.get() + slot * m_slot_bytes, payload, bytes);
    late->seq = seq;
    late->timestamp = timestamp;
    late->bytes = static_cast<std::uint32_t>(bytes);
    late->arrival_ns = arrival_ns;
    ++m_late_count;
}

std::size_t JitterBuffer::allocated_bytes() const noexcept {
    std::size_t total = sizeof(SlotMeta) * m_capacity;
    total += static_cast<std::size_t>(m_capacity) * m_slot_bytes;
    if (m_late_meta) {
        total += sizeof(LateMeta) * kJitterLateSlots;
        total += static_cast<std::size_t>(kJitterLateSlots) * m_slot_bytes;
    }
    return total;
}

JitterStats JitterBuffer::Snapshot() const noexcept {
    JitterStats snapshot = m_stats;
    snapshot.capacity = m_capacity;
    snapshot.buffered = m_buffered;
    snapshot.target_delay_ns = m_target_delay_ns;
    snapshot.jitter_ns = m_jitter_ns;
    return snapshot;
}


// ===========================================================================
// FrameJitterBuffer（G13）实现
// ===========================================================================
namespace {

/// @brief 16 位序号的回绕安全比较：`a` 在 `b` 之前（差值在 ±32768 内）。
bool SeqBefore(std::uint16_t a, std::uint16_t b) noexcept {
    return static_cast<std::int16_t>(b - a) > 0;
}

}  // namespace

FrameJitterBuffer::FrameJitterBuffer(const FrameJitterConfig& config) : m_config(config) {
    // 容量与槽宽：先规范化，再按「包池总字节上限」钳制，避免恶意配置 OOM。
    m_capacity = m_config.capacity == 0 ? 1U : m_config.capacity;
    if (m_capacity > 256U) {
        m_capacity = 256U;
    }
    m_slot_bytes = NormalizeSlotBytes(m_config.max_payload_bytes);
    m_max_packets = m_config.max_packets_per_frame == 0 ? 1U : m_config.max_packets_per_frame;
    if (m_max_packets > kMaxFrameJitterPackets) {
        m_max_packets = kMaxFrameJitterPackets;
    }
    constexpr std::size_t kMaxPoolBytes = 64U * 1024U * 1024U;
    if (m_slot_bytes != 0) {
        const std::size_t budget_slots = kMaxPoolBytes / m_slot_bytes;
        if (static_cast<std::size_t>(m_capacity) * m_max_packets > budget_slots) {
            std::uint32_t fit = static_cast<std::uint32_t>(budget_slots / m_capacity);
            if (fit == 0) {
                fit = 1;
            }
            if (fit < m_max_packets) {
                m_max_packets = fit;
            }
        }
    }

    // 单帧上限不能超过包池单帧可容纳的字节数，否则永远拼不出来。
    const std::size_t pool_frame_bytes =
        static_cast<std::size_t>(m_max_packets) * m_slot_bytes;
    if (m_config.max_frame_bytes == 0) {
        m_config.max_frame_bytes = 1;
    }
    if (m_config.max_frame_bytes > kMaxFrameJitterBytes) {
        m_config.max_frame_bytes = kMaxFrameJitterBytes;
    }
    if (m_config.max_frame_bytes > pool_frame_bytes) {
        m_config.max_frame_bytes = pool_frame_bytes;
    }
    m_config.max_frame_bytes = (m_config.max_frame_bytes + kSlotAlign - 1) & ~(kSlotAlign - 1);

    if (m_config.timestamp_hz == 0) {
        m_config.timestamp_hz = 90000;
    }
    m_config.capacity = m_capacity;
    m_config.max_payload_bytes = m_slot_bytes;
    m_config.max_packets_per_frame = m_max_packets;
    if (m_config.min_target_delay_ns < 0) {
        m_config.min_target_delay_ns = 0;
    }
    if (m_config.max_target_delay_ns < m_config.min_target_delay_ns) {
        m_config.max_target_delay_ns = m_config.min_target_delay_ns;
    }
    if (m_config.late_window_ns < 0) {
        m_config.late_window_ns = 0;
    }
    if (m_config.max_wait_ns < 0) {
        m_config.max_wait_ns = 0;
    }
    m_target_delay_ns = m_config.target_delay_ns;
    if (m_target_delay_ns < m_config.min_target_delay_ns) {
        m_target_delay_ns = m_config.min_target_delay_ns;
    }
    if (m_target_delay_ns > m_config.max_target_delay_ns) {
        m_target_delay_ns = m_config.max_target_delay_ns;
    }

    // 构造期一次性分配：帧表 / 包池 / 拼装缓冲；运行期不增长。
    m_frames.reset(new FrameSlot[m_capacity]);
    for (std::uint32_t i = 0; i < m_capacity; ++i) {
        m_frames[i].packets.reserve(m_max_packets);
    }
    m_pool.reset(new std::uint8_t[static_cast<std::size_t>(m_capacity) * m_max_packets *
                                 m_slot_bytes]);
    m_assembly.reset(new std::uint8_t[m_config.max_frame_bytes]);
    m_stats.target_delay_ns = m_target_delay_ns;
}

FrameJitterBuffer::~FrameJitterBuffer() = default;

std::int32_t FrameJitterBuffer::FindFrame(std::uint32_t timestamp) const noexcept {
    for (std::uint32_t i = 0; i < m_capacity; ++i) {
        const FrameSlot& frame = m_frames[i];
        if (frame.used && frame.timestamp == timestamp) {
            return static_cast<std::int32_t>(i);
        }
    }
    return -1;
}

FrameJitterBuffer::FrameSlot* FrameJitterBuffer::EarliestFrame() noexcept {
    FrameSlot* best = nullptr;
    for (std::uint32_t i = 0; i < m_capacity; ++i) {
        FrameSlot* frame = m_frames.get() + i;
        if (!frame->used) {
            continue;
        }
        if (best == nullptr ||
            static_cast<std::int32_t>(frame->timestamp - best->timestamp) < 0) {
            best = frame;
        }
    }
    return best;
}

void FrameJitterBuffer::ClearFrame(FrameSlot* frame) noexcept {
    frame->packets.clear();
    frame->timestamp = 0;
    frame->first_seq = 0;
    frame->marker_seq = 0;
    frame->min_seq = 0;
    frame->max_seq = 0;
    frame->count = 0;
    frame->total_bytes = 0;
    frame->nack_attempts = 0;
    frame->first_arrival_ns = 0;
    frame->capture_ns = 0;
    frame->complete_ns = 0;
    frame->picture_id = 0;
    frame->depends_on_picture_id = 0;
    frame->used = false;
    frame->marker_seen = false;
    frame->complete = false;
    frame->first_fixed = false;
    frame->keyframe = false;
    frame->is_reference = true;
    frame->has_picture_id = false;
    frame->has_dependency = false;
}

void FrameJitterBuffer::DropFrame(FrameSlot* frame) noexcept {
    if (frame == nullptr || !frame->used) {
        return;
    }
    if (frame->is_reference) {
        // 只有「链原本连续」时才算一次新的断裂事件，避免每个丢帧都重复计数。
        if (m_chain_ok) {
            ++m_stats.reference_breaks;
        }
        m_chain_ok = false;
    }
    // 被丢弃的帧可能就含下一帧的首包/末包：不能再用它的 marker 推导边界，
    // 但要把「已滑过的包序号」推进，避免后续帧把已收旧包当成自己的包。
    if (frame->count != 0) {
        const std::uint16_t next = static_cast<std::uint16_t>(frame->max_seq + 1U);
        if (!m_have_next_seq || SeqBefore(m_next_seq, next)) {
            m_next_seq = next;
            m_have_next_seq = true;
        }
    }
    m_have_last_marker = false;
    ClearFrame(frame);
    if (m_used != 0) {
        --m_used;
    }
}

std::int32_t FrameJitterBuffer::AllocateFrame() noexcept {
    for (std::uint32_t i = 0; i < m_capacity; ++i) {
        if (!m_frames[i].used) {
            m_frames[i].used = true;
            ++m_used;
            return static_cast<std::int32_t>(i);
        }
    }
    // 帧表满：驱逐 timestamp 最早的帧（弱网下最可能已经过期）。
    FrameSlot* victim = EarliestFrame();
    if (victim == nullptr) {
        return -1;
    }
    ++m_stats.frames_evicted;
    DropFrame(victim);
    victim->used = true;
    ++m_used;
    return static_cast<std::int32_t>(victim - m_frames.get());
}

bool FrameJitterBuffer::ComputeDecodable(const FrameSlot& frame) const noexcept {
    if (frame.keyframe) {
        return true;
    }
    if (m_config.wait_for_keyframe && !m_seen_keyframe) {
        return false;
    }
    if (frame.has_dependency) {
        return m_have_last_picture && frame.depends_on_picture_id == m_last_picture_id;
    }
    return m_chain_ok;
}

void FrameJitterBuffer::NoteDelivered(const FrameSlot& frame, bool decodable) noexcept {
    // 只有「可解码」的帧才能成为后续帧的参考：不可解码帧虽然交付给了上层
    // （由上层决定是否做 PLC），但它的 picture_id 不能算作已解码参考。
    if (frame.has_picture_id && decodable) {
        m_last_picture_id = frame.picture_id;
        m_have_last_picture = true;
    }
    if (frame.keyframe) {
        m_seen_keyframe = true;
        m_chain_ok = true;
        return;
    }
    // 交付了不可解码帧：链仍然断着，等下一个关键帧或显式依赖命中的帧。
    m_chain_ok = decodable;
}

bool FrameJitterBuffer::AssembleFrame(FrameSlot* frame, FrameJitterFrameView* out) noexcept {
    if (frame == nullptr || out == nullptr || frame->packets.empty()) {
        return false;
    }
    const std::uint16_t first = frame->first_seq;
    std::sort(frame->packets.begin(), frame->packets.end(),
              [first](const PacketRef& left, const PacketRef& right) {
                  return static_cast<std::uint16_t>(left.seq - first) <
                         static_cast<std::uint16_t>(right.seq - first);
              });
    std::size_t offset = 0;
    for (const PacketRef& ref : frame->packets) {
        if (offset + ref.bytes > m_config.max_frame_bytes) {
            return false;
        }
        std::memcpy(m_assembly.get() + offset,
                    m_pool.get() + static_cast<std::size_t>(ref.pool_slot) * m_slot_bytes,
                    ref.bytes);
        offset += ref.bytes;
    }
    out->data = m_assembly.get();
    out->bytes = offset;
    out->first_seq = frame->first_seq;
    out->last_seq = frame->marker_seen ? frame->marker_seq : frame->max_seq;
    out->packets = static_cast<std::uint16_t>(frame->count);
    out->keyframe = frame->keyframe;
    out->is_reference = frame->is_reference;
    out->has_picture_id = frame->has_picture_id;
    out->picture_id = frame->picture_id;
    return true;
}

void FrameJitterBuffer::UpdateCompleted(FrameSlot* frame, std::int64_t now_ns) noexcept {
    if (frame == nullptr || !frame->used || frame->complete || !frame->marker_seen) {
        return;
    }
    const std::uint32_t total =
        static_cast<std::uint32_t>(static_cast<std::uint16_t>(frame->marker_seq - frame->first_seq)) +
        1U;
    if (total == 0 || total > m_max_packets) {
        return;
    }
    if (!frame->first_fixed) {
        // 首包边界未确定：无法区分「这真是首包」与「首包丢了、这是第二包」。
        // 只允许等到 `first` 提示或超时丢弃，绝不在这里判完整。
        return;
    }
    if (frame->count != total) {
        return;
    }
    // 每个已收包都必须落在 [first_seq, marker_seq] 内，否则说明混入了别的帧。
    for (const PacketRef& ref : frame->packets) {
        if (static_cast<std::uint32_t>(static_cast<std::uint16_t>(frame->marker_seq - ref.seq)) >=
            total) {
            return;
        }
    }
    frame->complete = true;
    frame->complete_ns = now_ns;
    ++m_stats.frames_completed;
}

FramePushResult FrameJitterBuffer::Push(const FrameJitterPacket& packet) noexcept {
    ++m_stats.packets_received;
    if (packet.payload == nullptr || packet.bytes == 0 || packet.bytes > m_slot_bytes) {
        ++m_stats.packets_dropped_invalid;
        return FramePushResult::kDroppedInvalid;
    }

    // step1: 旧包判定。只有「已交付/已丢弃过帧」之后才有可靠锚点：
    // 首帧启动期允许乱序首包回填（否则逆序到达的首帧会被误杀）。
    if (m_have_next_seq && SeqBefore(packet.seq, m_next_seq)) {
        ++m_stats.packets_dropped_stale;
        return FramePushResult::kDroppedStale;
    }

    // step2: 按 timestamp 归帧；没有则新建（必要时驱逐最早帧）。
    std::int32_t index = FindFrame(packet.timestamp);
    const bool fresh = index < 0;
    if (fresh) {
        index = AllocateFrame();
        if (index < 0) {
            ++m_stats.packets_dropped_too_large;
            return FramePushResult::kNoCapacity;
        }
        FrameSlot& created = m_frames[static_cast<std::uint32_t>(index)];
        created.timestamp = packet.timestamp;
        created.min_seq = packet.seq;
        created.max_seq = packet.seq;
        created.first_arrival_ns = packet.arrival_ns;
        created.capture_ns = packet.capture_ns;
        // 首包边界：只有两种可靠来源——调用方的 `first` 提示（VP8 描述符 S 位 /
        // H.264 FU-A start），或「该包正好是上一帧末包 + 1」（同 SSRC 的 RTP
        // seq 连续）。两者都没有时以首个到达包为起点、边界标记为「未确定」，
        // **不允许出队**：否则「marker 先到 + 中间包恰好连续」会被误判成
        // 一个更小的完整帧（丢首包时尤其危险）。未确定的帧等到超时丢弃，
        // 由上层 NACK/关键帧请求恢复，而不是把错误内容交给解码器。
        created.first_seq = packet.seq;
        created.first_fixed = packet.first;
        if (!packet.first && m_have_last_marker &&
            packet.seq == static_cast<std::uint16_t>(m_last_marker_seq + 1U)) {
            created.first_fixed = true;
        }
        created.keyframe = packet.keyframe;
        created.is_reference = packet.is_reference;
        created.has_picture_id = packet.has_picture_id;
        created.picture_id = packet.picture_id;
        created.has_dependency = packet.has_dependency;
        created.depends_on_picture_id = packet.depends_on_picture_id;
        ++m_stats.frames_started;
    }

    FrameSlot& frame = m_frames[static_cast<std::uint32_t>(index)];

    // step3: 重复/陈旧包。complete 帧在等待 render_time 时仍可被重复包命中。
    for (const PacketRef& ref : frame.packets) {
        if (ref.seq == packet.seq) {
            ++m_stats.packets_duplicate;
            return FramePushResult::kDuplicate;
        }
    }
    if (frame.complete) {
        ++m_stats.packets_dropped_stale;
        return FramePushResult::kDroppedStale;
    }

    // step4: 首包边界修正。只有「首包边界未确定」的帧（流的第一帧，或
    // 首包提示尚未到达）允许把 first_seq 往前挪——这是吸收「乱序首包」的
    // 唯一手段；已确定边界的帧不接受更早的包（那属于上一帧的迟到补包）。
    if (!frame.first_fixed) {
        if (packet.first || SeqBefore(packet.seq, frame.first_seq)) {
            frame.first_seq = packet.seq;
            if (packet.first) {
                frame.first_fixed = true;
            }
        }
    }
    // step5: 帧范围校验。marker 已到：本包必须落在 [first_seq, marker_seq]。
    if (frame.marker_seen) {
        const std::uint32_t total = static_cast<std::uint32_t>(
                                        static_cast<std::uint16_t>(frame.marker_seq - frame.first_seq)) +
                                    1U;
        if (static_cast<std::uint32_t>(static_cast<std::uint16_t>(frame.marker_seq - packet.seq)) >=
            total) {
            ++m_stats.packets_dropped_stale;
            return FramePushResult::kDroppedStale;
        }
    }

    // step6: 容量上限（包数/字节）——宁可不收，也不让单帧拖垮整个缓冲。
    if (frame.count >= m_max_packets) {
        ++m_stats.packets_dropped_too_large;
        return FramePushResult::kDroppedTooLarge;
    }
    if (static_cast<std::size_t>(frame.total_bytes) + packet.bytes >
        m_config.max_frame_bytes) {
        ++m_stats.packets_dropped_too_large;
        return FramePushResult::kDroppedTooLarge;
    }

    // step7: 拷进包池并登记（packets 已在构造期 reserve，这里不分配）。
    const std::uint32_t pool_slot =
        static_cast<std::uint32_t>(index) * m_max_packets + frame.count;
    std::memcpy(m_pool.get() + static_cast<std::size_t>(pool_slot) * m_slot_bytes,
                packet.payload, packet.bytes);
    PacketRef ref;
    ref.seq = packet.seq;
    ref.bytes = static_cast<std::uint32_t>(packet.bytes);
    ref.pool_slot = pool_slot;
    ref.arrival_ns = packet.arrival_ns;
    frame.packets.push_back(ref);
    ++frame.count;
    frame.total_bytes += static_cast<std::uint32_t>(packet.bytes);
    ++m_stats.packets_accepted;
    if (SeqBefore(packet.seq, frame.min_seq)) {
        frame.min_seq = packet.seq;
    }
    if (SeqBefore(frame.max_seq, packet.seq)) {
        frame.max_seq = packet.seq;
    }

    // step8: M 位定帧尾；收齐则立即标记 complete（完整性由连续区间保证）。
    if (packet.marker && (!frame.marker_seen || SeqBefore(frame.marker_seq, packet.seq))) {
        frame.marker_seen = true;
        frame.marker_seq = packet.seq;
    }
    UpdateCompleted(&frame, packet.arrival_ns);
    return frame.complete ? FramePushResult::kCompleted : FramePushResult::kStored;
}

FramePopResult FrameJitterBuffer::Pop(FrameJitterFrameView* out, std::int64_t now_ns) noexcept {
    return PopInternal(out, now_ns, false);
}

FramePopResult FrameJitterBuffer::PopFlush(FrameJitterFrameView* out,
                                           std::int64_t now_ns) noexcept {
    return PopInternal(out, now_ns, true);
}

FramePopResult FrameJitterBuffer::PopInternal(FrameJitterFrameView* out, std::int64_t now_ns,
                                              bool flush) noexcept {
    if (out == nullptr) {
        return FramePopResult::kEmpty;
    }
    FramePopResult event = FramePopResult::kEmpty;
    // 每次 Pop 最多处理「帧表容量两倍」的丢弃/交付，异常输入也不会卡死调用方。
    const std::uint32_t guard = m_capacity * 2U + 2U;
    for (std::uint32_t spins = 0; spins < guard; ++spins) {
        FrameSlot* frame = EarliestFrame();
        if (frame == nullptr) {
            return event;
        }
        const std::int64_t capture_ns =
            frame->capture_ns > 0 ? frame->capture_ns : frame->first_arrival_ns;
        const std::int64_t render_time_ns = capture_ns + m_target_delay_ns;

        if (frame->complete) {
            // step1: 迟到判定。complete_ns 是「收齐」时刻；晚于 render_time 超过
            // late_window 的帧没有交付价值（解码/渲染都来不及），丢弃并计数。
            if (frame->complete_ns - render_time_ns > m_config.late_window_ns) {
                ++m_stats.frames_dropped_late;
                DropFrame(frame);
                event = FramePopResult::kDroppedLate;
                continue;
            }
            // step2: 未到渲染时刻（或启动缓冲期）先留在缓冲里。
            if (!flush && now_ns < render_time_ns) {
                return event;
            }
            if (!flush && m_config.startup_buffering && !m_delivered_any &&
                now_ns < frame->first_arrival_ns + m_target_delay_ns) {
                return event;
            }
            // step3: 参考链判定；配置为丢弃时直接丢，否则交付并标记不可解码。
            const bool decodable = ComputeDecodable(*frame);
            if (!decodable && m_config.drop_undecodable) {
                ++m_stats.frames_dropped_undecodable;
                DropFrame(frame);
                event = FramePopResult::kDroppedUndecodable;
                continue;
            }
            if (!AssembleFrame(frame, out)) {
                ++m_stats.frames_dropped_incomplete;
                DropFrame(frame);
                event = FramePopResult::kDroppedIncomplete;
                continue;
            }
            out->rtp_timestamp = frame->timestamp;
            out->capture_ns = capture_ns;
            out->render_time_ns = render_time_ns;
            out->complete_ns = frame->complete_ns;
            out->incomplete = false;
            out->decodable = decodable;
            if (!decodable) {
                ++m_stats.undecodable_marked;
            }
            NoteDelivered(*frame, decodable);
            m_have_next_seq = true;
            m_next_seq = static_cast<std::uint16_t>(frame->marker_seq + 1U);
            m_have_last_marker = true;
            m_last_marker_seq = frame->marker_seq;
            ++m_stats.frames_delivered;
            m_delivered_any = true;
            ClearFrame(frame);
            if (m_used != 0) {
                --m_used;
            }
            return FramePopResult::kOk;
        }

        // step4: 未完整：先等缺包（超时/NACK 轮数用尽后按策略处理）。
        if (!flush) {
            const int64_t waited_ns = now_ns - frame->first_arrival_ns;
            const bool nack_exhausted = m_config.max_nack_attempts != 0 &&
                                        frame->nack_attempts >= m_config.max_nack_attempts;
            if (waited_ns < m_config.max_wait_ns && !nack_exhausted) {
                return event;
            }
        }
        if (m_config.deliver_incomplete && frame->marker_seen && frame->count > 0) {
            // step5: 不完整交付：已收包按 seq 拼好，上层拿 incomplete 标记做 PLC。
            if (!AssembleFrame(frame, out)) {
                ++m_stats.frames_dropped_incomplete;
                DropFrame(frame);
                event = FramePopResult::kDroppedIncomplete;
                continue;
            }
            out->rtp_timestamp = frame->timestamp;
            out->capture_ns = capture_ns;
            out->render_time_ns = render_time_ns;
            out->complete_ns = frame->complete_ns;
            out->incomplete = true;
            out->decodable = false;
            ++m_stats.incomplete_delivered;
            NoteDelivered(*frame, false);
            m_have_next_seq = true;
            m_next_seq = static_cast<std::uint16_t>(frame->max_seq + 1U);
            // 不完整帧的 max_seq 不等于真实末包（缺的可能是末包），不能再拿
            // 它推导下一帧首包；下一帧应重新靠 `first` 提示确定边界。
            m_have_last_marker = false;
            ++m_stats.frames_delivered;
            m_delivered_any = true;
            ClearFrame(frame);
            if (m_used != 0) {
                --m_used;
            }
            return FramePopResult::kOk;
        }
        // step6: 放弃该帧：不让坏参考链进解码器，继续处理下一帧。
        ++m_stats.frames_dropped_incomplete;
        DropFrame(frame);
        event = FramePopResult::kDroppedIncomplete;
    }
    return event;
}

void FrameJitterBuffer::SetTargetDelay(std::int64_t delay_ns) noexcept {
    if (delay_ns < m_config.min_target_delay_ns) {
        delay_ns = m_config.min_target_delay_ns;
    }
    if (delay_ns > m_config.max_target_delay_ns) {
        delay_ns = m_config.max_target_delay_ns;
    }
    m_target_delay_ns = delay_ns;
}

std::int64_t FrameJitterBuffer::RenderTimeFor(std::int64_t capture_ns) const noexcept {
    return capture_ns + m_target_delay_ns;
}

std::int64_t FrameJitterBuffer::RenderTimeFor(const VideoFrame& frame) const noexcept {
    return RenderTimeFor(frame.capture_ns);
}

std::size_t FrameJitterBuffer::MissingSeqs(std::uint16_t* out,
                                           std::size_t capacity) const noexcept {
    const FrameSlot* frame = nullptr;
    for (std::uint32_t i = 0; i < m_capacity; ++i) {
        const FrameSlot& candidate = m_frames[i];
        if (!candidate.used || candidate.complete || !candidate.marker_seen) {
            continue;
        }
        if (frame == nullptr ||
            static_cast<std::int32_t>(candidate.timestamp - frame->timestamp) < 0) {
            frame = &candidate;
        }
    }
    if (frame == nullptr) {
        return 0;
    }
    const std::uint32_t total = static_cast<std::uint32_t>(
                                    static_cast<std::uint16_t>(frame->marker_seq - frame->first_seq)) +
                                1U;
    if (total == 0 || total > m_max_packets) {
        return 0;
    }
    std::size_t missing = 0;
    for (std::uint32_t offset = 0; offset < total; ++offset) {
        const std::uint16_t seq = static_cast<std::uint16_t>(frame->first_seq + offset);
        bool present = false;
        for (const PacketRef& ref : frame->packets) {
            if (ref.seq == seq) {
                present = true;
                break;
            }
        }
        if (!present) {
            if (out != nullptr && missing < capacity) {
                out[missing] = seq;
            }
            ++missing;
        }
    }
    return missing;
}

void FrameJitterBuffer::OnNackSent(std::uint32_t count) noexcept {
    if (count == 0) {
        count = 1;
    }
    m_stats.nack_requests += count;
    FrameSlot* frame = nullptr;
    for (std::uint32_t i = 0; i < m_capacity; ++i) {
        FrameSlot* candidate = m_frames.get() + i;
        if (!candidate->used || candidate->complete) {
            continue;
        }
        if (frame == nullptr ||
            static_cast<std::int32_t>(candidate->timestamp - frame->timestamp) < 0) {
            frame = candidate;
        }
    }
    if (frame != nullptr) {
        frame->nack_attempts += count;
    }
}

void FrameJitterBuffer::Reset() noexcept {
    for (std::uint32_t i = 0; i < m_capacity; ++i) {
        ClearFrame(m_frames.get() + i);
    }
    m_used = 0;
    m_chain_ok = true;
    m_seen_keyframe = false;
    m_have_last_picture = false;
    m_last_picture_id = 0;
    m_have_next_seq = false;
    m_next_seq = 0;
    m_have_last_marker = false;
    m_last_marker_seq = 0;
    m_delivered_any = false;
    m_target_delay_ns = m_config.target_delay_ns;
    if (m_target_delay_ns < m_config.min_target_delay_ns) {
        m_target_delay_ns = m_config.min_target_delay_ns;
    }
    if (m_target_delay_ns > m_config.max_target_delay_ns) {
        m_target_delay_ns = m_config.max_target_delay_ns;
    }
    m_stats = FrameJitterStats{};
    m_stats.target_delay_ns = m_target_delay_ns;
}

std::size_t FrameJitterBuffer::allocated_bytes() const noexcept {
    std::size_t total = sizeof(FrameSlot) * m_capacity;
    total += static_cast<std::size_t>(m_capacity) * m_max_packets * m_slot_bytes;
    total += m_config.max_frame_bytes;
    for (std::uint32_t i = 0; i < m_capacity; ++i) {
        total += m_frames[i].packets.capacity() * sizeof(PacketRef);
    }
    return total;
}

FrameJitterStats FrameJitterBuffer::Snapshot() const noexcept {
    FrameJitterStats snapshot = m_stats;
    snapshot.buffered_frames = m_used;
    snapshot.target_delay_ns = m_target_delay_ns;
    return snapshot;
}

}  // namespace go2cpp::media
