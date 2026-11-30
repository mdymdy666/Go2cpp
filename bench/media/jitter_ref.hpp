#pragma once

/**
 * @file jitter_ref.hpp
 * @brief `JitterBuffer` 的**同功能参考实现**（工业级简化版）：期望序号 +
 *        `std::map` 重排窗口 + 迟到计数 + 目标延迟（固定/自适应）。
 * @details
 * ## 为什么需要它
 * `docs/reports/t3/module/media.md` 长期用「512 槽 naive 环 + 顺序弹出」当 jitter
 * 对照，得到 1.793×。那个对照**没有乱序重排、没有自适应目标延迟、没有迟到队列**，
 * 与 `JitterBuffer` 不是同一功能口径，不能据此判定「比工业实现慢 1.79 倍」。
 * 本文件补一个**逐语义对齐**的参考实现：同样维护期望序号、同样在窗口内按 seq
 * 重排、同样统计迟到/重复/空洞，同样按 RFC 3550 的 `J += (|D| - J) / 16` 估计抖动
 * 并换算目标延迟。
 *
 * ## 算法（对齐 libwebrtc `modules/video_coding/jitter_buffer.cc` 的核心）
 * - **容器**：`std::map<int64_t, Packet>`，key 是相对锚点的 `int32_t` 序号差
 *   （跨 32 位回绕仍单调）；Push 插入 `O(log n)`，Pop 取最小键 `O(log n)`。
 * - **期望序号**：`next_seq` 与 ours 相同，`int32_t(seq - next_seq)` 判新旧。
 * - **窗口**：容量与 ours 相同（512）；窗口满时淘汰最小键（对应环形槽被滑过的
 *   包覆盖），并计入 `overwrites`。
 * - **每包一次堆分配**：`std::vector` 存负载 + 一个 map 节点。这是「工业级简化版」
 *   与 ours（构造期一次性池化）的**主要成本差**，也是本轮对照要量化的东西。
 * - **迟到**：`seq < next_seq` 时按 `late_tolerance` 与 `deliver_late` 判定，
 *   语义与 ours 逐条一致（默认丢弃并计 `dropped_late`）。
 *
 * ## 与 ours 的对拍契约
 * 同输入（同 seq / timestamp / arrival / payload）下，本实现必须给出**逐包相同**
 * 的 `PushResult` / `PopResult` 序列、相同的交付顺序、相同的丢失判定与统计。
 * 验证见 `tests/media/test_jitter_buffer.cpp::TestReferenceParity` 与
 * `bench/media/bench_jitter_ref.cpp` 的 PARITY 行。
 *
 * @author go2cpp contributors
 * @date 2026-11-29
 * @copyright MIT License
 */

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <utility>
#include <vector>

#include "go2cpp/media/jitter_buffer.hpp"

namespace go2cpp::media::bench {

/// @brief 同功能参考实现：`std::map` 重排窗口 + 固定/自适应目标延迟。
class JitterRefBuffer {
   public:
    /// @brief 按 `JitterBufferConfig` 构造（规范化规则与 `JitterBuffer` 相同）。
    explicit JitterRefBuffer(const JitterBufferConfig& config = JitterBufferConfig())
        : m_config(config) {
        // 槽宽与 ours 一致：clamp 到 [64B, 65536B] 后向上 64B 对齐。
        std::size_t slot = m_config.max_payload_bytes;
        if (slot < kSlotAlign) {
            slot = kSlotAlign;
        }
        if (slot > kMaxJitterPayloadBytes) {
            slot = kMaxJitterPayloadBytes;
        }
        m_slot_bytes = (slot + kSlotAlign - 1) & ~(kSlotAlign - 1);

        // 容量与 ours 一致：至少 8，向上取 2 的幂，上限 4096。
        std::uint32_t capacity = 8;
        while (capacity < m_config.capacity && capacity < kMaxJitterCapacity) {
            capacity <<= 1;
        }
        m_capacity = capacity;
        m_config.capacity = capacity;
        m_config.max_payload_bytes = m_slot_bytes;

        // 时间戳 -> 纳秒的 Q16 定点比例（与 ours 相同，构造期算一次）。
        const std::uint32_t hz = m_config.timestamp_hz == 0 ? 90000 : m_config.timestamp_hz;
        m_ts_scale_q16 = (1'000'000'000LL << 16) / static_cast<std::int64_t>(hz);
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
            m_config.jitter_factor_q8 = 256;
        }
        m_target_delay_ns = m_config.base_delay_ns;
    }

    JitterRefBuffer(const JitterRefBuffer&) = delete;
    JitterRefBuffer& operator=(const JitterRefBuffer&) = delete;
    JitterRefBuffer(JitterRefBuffer&&) = delete;
    JitterRefBuffer& operator=(JitterRefBuffer&&) = delete;

    /// @brief 入队一个包（语义逐条对齐 `JitterBuffer::Push`）。
    PushResult Push(std::uint32_t seq, std::uint32_t timestamp, const std::uint8_t* payload,
                    std::size_t bytes, std::int64_t arrival_ns) {
        // STEP 1：负载合法性。ours 用「槽宽」判上限（1200B 配置 -> 1216B 槽），
        //         这里必须同样用槽宽，否则接受性会与 ours 分叉。
        if (payload == nullptr || bytes == 0 || bytes > m_slot_bytes) {
            ++m_stats.dropped_invalid;
            return PushResult::kDroppedInvalid;
        }

        // STEP 2：锚定首个包 / 记录首包到达时刻（启动缓冲的计时基准）。
        if (!m_anchored) {
            m_anchored = true;
            m_next_seq = seq;
            m_highest_seq = seq;
            m_anchor_seq = seq;
            m_hole_deadline_ns = 0;
        }
        if (!m_has_first_arrival) {
            m_has_first_arrival = true;
            m_first_arrival_ns = arrival_ns;
        }
        ++m_stats.received;

        // STEP 3：迟到判定。首帧尚未交付时允许「回锚」吸收启动期乱序；
        //         否则按 deliver_late / late_tolerance 分流（默认丢弃）。
        std::int32_t ahead = static_cast<std::int32_t>(seq - m_next_seq);
        if (ahead < 0) {
            const std::uint32_t late_by = static_cast<std::uint32_t>(-ahead);
            if (!m_delivered_any && late_by <= m_config.late_tolerance) {
                m_next_seq = seq;
                ahead = 0;
            } else if (m_config.deliver_late && late_by <= m_config.late_tolerance &&
                       m_late.size() < kJitterLateSlots) {
                PushLate(seq, timestamp, payload, bytes, arrival_ns);
                return PushResult::kLateQueued;
            } else {
                ++m_stats.dropped_late;
                return PushResult::kDroppedLate;
            }
        }

        // STEP 4：跨窗口跳变 = 流重启，清空窗口后重锚（与 ours 的 ResetTo 相同）。
        bool discontinuity = false;
        if (ahead > 0 && static_cast<std::uint32_t>(ahead) >= m_capacity) {
            ++m_stats.discontinuities;
            ResetTo(seq);
            ahead = 0;
            discontinuity = true;
        }

        // STEP 5：重复包幂等丢弃（ours 在 UpdateJitter 之前判重复，这里同序）。
        const auto it = m_window.find(KeyOf(seq));
        if (it != m_window.end()) {
            ++m_stats.duplicates;
            return PushResult::kDuplicate;
        }

        // STEP 6：窗口满时淘汰最小键（等价于环槽被新包覆盖）。
        if (m_window.size() >= static_cast<std::size_t>(m_capacity)) {
            m_window.erase(m_window.begin());
            ++m_stats.overwrites;
            --m_buffered;
        }

        // STEP 7：入队。抖动估计与深度更新只在成功入队时做（与 ours 同序）。
        UpdateJitter(timestamp, arrival_ns);
        Packet packet;
        packet.seq = seq;
        packet.timestamp = timestamp;
        packet.arrival_ns = arrival_ns;
        packet.bytes.assign(payload, payload + bytes);
        m_window.emplace(KeyOf(seq), std::move(packet));
        ++m_buffered;
        ++m_stats.accepted;
        if (m_buffered > m_stats.max_buffered) {
            m_stats.max_buffered = m_buffered;
        }

        if (ahead <= 0) {
            m_hole_deadline_ns = 0;
        }
        if (static_cast<std::int32_t>(seq - m_highest_seq) > 0) {
            m_highest_seq = seq;
        } else if (seq != m_highest_seq) {
            ++m_stats.reordered;
        }
        return discontinuity ? PushResult::kDiscontinuity : PushResult::kAccepted;
    }

    /// @brief 按序取下一个包（语义对齐 `JitterBuffer::Pop`）。
    PopResult Pop(JitterPacketView* out, std::int64_t now_ns) {
        return PopInternal(out, now_ns, false);
    }

    /// @brief 排空模式（忽略等待窗口）。
    PopResult PopFlush(JitterPacketView* out, std::int64_t now_ns) {
        return PopInternal(out, now_ns, true);
    }

    /// @brief 统计快照（字段口径与 `JitterBuffer::Snapshot` 相同）。
    JitterStats Snapshot() const {
        JitterStats snapshot = m_stats;
        snapshot.capacity = m_capacity;
        snapshot.buffered = m_buffered;
        snapshot.target_delay_ns = m_target_delay_ns;
        snapshot.jitter_ns = m_jitter_ns;
        return snapshot;
    }

    /// @brief 下一个期望交付的序号。
    std::uint32_t next_seq() const noexcept {
        return m_next_seq;
    }

    /// @brief 当前目标等待深度（纳秒）。
    std::int64_t target_delay_ns() const noexcept {
        return m_target_delay_ns;
    }

    /// @brief 清空并复位全部状态（保留已分配容量）。
    void Reset() {
        m_window.clear();
        m_late.clear();
        m_buffered = 0;
        m_anchored = false;
        m_has_first_arrival = false;
        m_has_timing = false;
        m_delivered_any = false;
        m_next_seq = 0;
        m_highest_seq = 0;
        m_anchor_seq = 0;
        m_hole_seq = 0;
        m_hole_deadline_ns = 0;
        m_jitter_ns = 0;
        m_prev_arrival_ns = 0;
        m_prev_timestamp = 0;
        m_first_arrival_ns = 0;
        m_target_delay_ns = m_config.base_delay_ns;
        m_stats = JitterStats{};
        m_last_delivered = Packet{};
    }

   private:
    /// @brief 槽内 64B 对齐（与 ours 的 `kSlotAlign` 相同）。
    static constexpr std::size_t kSlotAlign = 64;

    /// @brief 一个待交付包的完整副本（map 节点 / 迟到队列共用）。
    struct Packet {
        std::uint32_t seq = 0;
        std::uint32_t timestamp = 0;
        std::int64_t arrival_ns = 0;
        std::vector<std::uint8_t> bytes;
    };

    /// @brief 把绝对序号映射为「相对锚点的 int32 差值」，跨 32 位回绕仍单调。
    std::int64_t KeyOf(std::uint32_t seq) const noexcept {
        return static_cast<std::int64_t>(static_cast<std::int32_t>(seq - m_anchor_seq));
    }

    /// @brief 流重启：清空窗口并重锚（不清统计，与 ours 的 `ResetTo` 一致）。
    void ResetTo(std::uint32_t seq) {
        m_window.clear();
        m_late.clear();
        m_buffered = 0;
        m_next_seq = seq;
        m_highest_seq = seq;
        m_anchor_seq = seq;
        m_hole_seq = 0;
        m_hole_deadline_ns = 0;
        m_delivered_any = false;
        m_has_first_arrival = false;
        m_first_arrival_ns = 0;
        // D3：与 ours 同步——重锚后旧流的时间戳/到达时刻不可比，必须清时序。
        m_has_timing = false;
        m_prev_timestamp = 0;
        m_prev_arrival_ns = 0;
        m_jitter_ns = 0;
        m_target_delay_ns = m_config.base_delay_ns;
    }

    /// @brief 迟到包入补发队列（FIFO，上限 `kJitterLateSlots`）。
    void PushLate(std::uint32_t seq, std::uint32_t timestamp, const std::uint8_t* payload,
                  std::size_t bytes, std::int64_t arrival_ns) {
        Packet packet;
        packet.seq = seq;
        packet.timestamp = timestamp;
        packet.arrival_ns = arrival_ns;
        packet.bytes.assign(payload, payload + bytes);
        m_late.push_back(std::move(packet));
    }

    /// @brief RFC 3550 抖动估计：`J += (|D| - J) / 16`，D 为到达差减媒体时间差。
    void UpdateJitter(std::uint32_t timestamp, std::int64_t arrival_ns) {
        if (!m_has_timing) {
            m_has_timing = true;
            m_prev_timestamp = timestamp;
            m_prev_arrival_ns = arrival_ns;
            return;
        }
        const std::int64_t arrival_delta = arrival_ns - m_prev_arrival_ns;
        const std::int32_t ts_delta = static_cast<std::int32_t>(timestamp - m_prev_timestamp);
        const std::int64_t media_delta =
            (static_cast<std::int64_t>(ts_delta) * m_ts_scale_q16) >> 16;
        std::int64_t deviation = arrival_delta - media_delta;
        if (deviation < 0) {
            deviation = -deviation;
        }
        m_jitter_ns += (deviation - m_jitter_ns) / 16;
        if (m_jitter_ns < 0) {
            m_jitter_ns = 0;
        }
        if (m_jitter_ns > m_config.max_delay_ns) {
            m_jitter_ns = m_config.max_delay_ns;
        }
        m_prev_timestamp = timestamp;
        m_prev_arrival_ns = arrival_ns;

        if (!m_config.adaptive) {
            m_target_delay_ns = m_config.base_delay_ns;
            return;
        }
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

    /// @brief Pop 的公共实现；`flush=true` 时忽略等待窗口。
    PopResult PopInternal(JitterPacketView* out, std::int64_t now_ns, bool flush) {
        if (out == nullptr) {
            return PopResult::kEmpty;
        }

        // STEP 1：迟到补发优先（与 ours 相同）。
        if (!m_late.empty()) {
            m_last_delivered = std::move(m_late.front());
            m_late.pop_front();
            const Packet& packet = m_last_delivered;
            out->seq = packet.seq;
            out->timestamp = packet.timestamp;
            out->data = packet.bytes.data();
            out->bytes = packet.bytes.size();
            out->arrival_ns = packet.arrival_ns;
            out->held_ns = now_ns - packet.arrival_ns;
            out->late = true;
            ++m_stats.late_delivered;
            ++m_stats.delivered;
            return PopResult::kLateDelivered;
        }

        if (m_buffered == 0) {
            return PopResult::kEmpty;
        }

        // STEP 2：启动缓冲——首帧交付前先攒够 target_delay。
        if (!flush && m_config.startup_buffering && !m_delivered_any && m_has_first_arrival &&
            now_ns < m_first_arrival_ns + m_target_delay_ns) {
            return PopResult::kEmpty;
        }

        // STEP 3：按期望序号推进；缺失时等待 target_delay，超时判丢并跳过。
        bool skipped = false;
        for (std::uint32_t spins = 0; spins <= m_capacity; ++spins) {
            const auto it = m_window.find(KeyOf(m_next_seq));
            if (it != m_window.end()) {
                m_last_delivered = std::move(it->second);
                m_window.erase(it);
                const Packet& packet = m_last_delivered;
                out->seq = packet.seq;
                out->timestamp = packet.timestamp;
                out->data = packet.bytes.data();
                out->bytes = packet.bytes.size();
                out->arrival_ns = packet.arrival_ns;
                out->held_ns = now_ns - packet.arrival_ns;
                out->late = false;
                --m_buffered;
                ++m_next_seq;
                ++m_stats.delivered;
                m_delivered_any = true;
                m_hole_deadline_ns = 0;
                return PopResult::kOk;
            }

            // 没有更晚的包 = 只是还没到，不是空洞。
            if (static_cast<std::int32_t>(m_highest_seq - m_next_seq) <= 0) {
                return skipped ? PopResult::kGapSkipped : PopResult::kEmpty;
            }

            if (!flush && !skipped) {
                // 每个空洞单独计时：next_seq 变了就重开。
                if (m_hole_deadline_ns == 0 || m_hole_seq != m_next_seq) {
                    m_hole_seq = m_next_seq;
                    m_hole_deadline_ns = now_ns + m_target_delay_ns;
                }
                if (now_ns < m_hole_deadline_ns) {
                    return PopResult::kEmpty;
                }
            }

            ++m_stats.gap_events;
            ++m_stats.lost_packets;
            ++m_next_seq;
            m_hole_deadline_ns = 0;
            skipped = true;
        }
        return skipped ? PopResult::kGapSkipped : PopResult::kEmpty;
    }

    JitterBufferConfig m_config;              ///< 生效配置（规范化后）。
    std::size_t m_slot_bytes = 64;            ///< 槽宽（对齐后）。
    std::uint32_t m_capacity = 512;           ///< 窗口容量（2 的幂）。
    std::int64_t m_ts_scale_q16 = 0;          ///< 时间戳 -> ns 的 Q16 比例。
    std::map<std::int64_t, Packet> m_window;  ///< 按 seq 排序的重排窗口。
    std::deque<Packet> m_late;                ///< 迟到补发队列（FIFO）。
    Packet m_last_delivered;                  ///< 最近一次交付（保证 view 有效）。

    std::uint64_t m_buffered = 0;             ///< 窗口内包数。
    bool m_anchored = false;                  ///< 是否已锚定首个序号。
    bool m_has_first_arrival = false;         ///< 是否已记录首包到达时刻。
    bool m_has_timing = false;                ///< 是否已有抖动估计的上一包。
    bool m_delivered_any = false;             ///< 是否已交付过包。
    std::uint32_t m_next_seq = 0;             ///< 期望下一个交付的序号。
    std::uint32_t m_highest_seq = 0;          ///< 已收到的最大序号。
    std::uint32_t m_anchor_seq = 0;           ///< map 键的锚点序号。
    std::uint32_t m_hole_seq = 0;             ///< 当前正在等待的空洞序号。
    std::int64_t m_hole_deadline_ns = 0;      ///< 空洞判丢的截止时刻。
    std::int64_t m_jitter_ns = 0;             ///< RFC 3550 抖动 EWMA。
    std::int64_t m_prev_arrival_ns = 0;       ///< 上一包到达时刻。
    std::uint32_t m_prev_timestamp = 0;       ///< 上一包媒体时间戳。
    std::int64_t m_first_arrival_ns = 0;      ///< 首包到达时刻。
    std::int64_t m_target_delay_ns = 0;       ///< 当前目标延迟。
    JitterStats m_stats{};                    ///< 统计累计。
};

}  // namespace go2cpp::media::bench
