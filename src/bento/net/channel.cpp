/**
 * @file channel.cpp
 * @brief Bento 可靠/不可靠/视频通道实现。
 * @author go2cpp contributors
 * @date 2026-10-26
 * @copyright MIT License
 */

#include "go2cpp/bento/net/channel.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "go2cpp/network/endian.hpp"

namespace go2cpp::bento {
namespace {

/// 把 64 位毫秒差压到 32 位计数器；RTT 超过 4 秒没有记录意义。
std::uint32_t ClampRtt(std::uint64_t rtt_ms) noexcept {
    constexpr std::uint64_t kMaxRecordedRttMs = 0xFFFFFFFFULL;
    return static_cast<std::uint32_t>(std::min(rtt_ms, kMaxRecordedRttMs));
}

void WriteU16BE(std::uint8_t* out, std::uint16_t value) noexcept {
    go2cpp::net::WriteBE16(out, value);
}

std::uint16_t ReadU16BE(const std::uint8_t* in) noexcept {
    return go2cpp::net::ReadBE16(in);
}

/// 确保视频重组缓冲至少覆盖到 end 字节；按 2 倍几何增长，避免每片一次重新分配。
void EnsureReassemblyBytes(std::vector<std::uint8_t>* data, std::size_t end) {
    if (data->size() >= end) {
        return;
    }
    data->resize(std::max(end, data->size() * 2), 0);
}

}  // namespace

// ---------------------------------------------------------------------------
// RttEstimator
// ---------------------------------------------------------------------------

RttEstimator::RttEstimator() noexcept : RttEstimator(Config{}) {}

RttEstimator::RttEstimator(Config config) noexcept {
    SetConfig(config);
}

void RttEstimator::SetConfig(Config config) noexcept {
    if (config.min_pto_ms == 0) {
        config.min_pto_ms = 1;
    }
    if (config.max_pto_ms < config.min_pto_ms) {
        config.max_pto_ms = config.min_pto_ms;
    }
    if (config.initial_rtt_ms == 0) {
        config.initial_rtt_ms = 1;
    }
    m_config = config;
    if (!m_has_sample) {
        m_srtt_ms = m_config.initial_rtt_ms;
        m_rttvar_ms = m_config.initial_rtt_ms / 2;
    }
}

void RttEstimator::Reset() noexcept {
    m_has_sample = false;
    m_srtt_ms = m_config.initial_rtt_ms;
    m_rttvar_ms = m_config.initial_rtt_ms / 2;
}

void RttEstimator::OnSample(std::uint32_t rtt_ms) noexcept {
    if (!m_has_sample) {
        // 首样本：直接采用，方差取一半（RFC 9002 §5.3）。
        m_srtt_ms = rtt_ms;
        m_rttvar_ms = rtt_ms / 2;
        m_has_sample = true;
        return;
    }
    // 先用旧 srtt 算偏差，再更新 srtt；整数除法误差 < 1ms。
    const std::uint32_t delta =
        m_srtt_ms > rtt_ms ? m_srtt_ms - rtt_ms : rtt_ms - m_srtt_ms;
    m_rttvar_ms = static_cast<std::uint32_t>(
        (3ULL * static_cast<std::uint64_t>(m_rttvar_ms) + delta) / 4ULL);
    m_srtt_ms = static_cast<std::uint32_t>(
        (7ULL * static_cast<std::uint64_t>(m_srtt_ms) + rtt_ms) / 8ULL);
}

std::uint32_t RttEstimator::base_pto_ms() const noexcept {
    if (m_config.fixed_pto_ms != 0) {
        // 固定模式：完全复现旧实现的基础 PTO，用于弱网对比实验。
        return std::min(std::max(m_config.fixed_pto_ms, m_config.min_pto_ms),
                        m_config.max_pto_ms);
    }
    // min(srtt + 4*rttvar + max_ack_delay, srtt + 4*rttvar) = srtt + 4*rttvar：
    // ACK 延迟补偿只用于把公式收敛到这个上限，绝不把 PTO 抬得更高。
    // 旧实现固定下限 200ms，在 20%+200ms 抖动链路上与 RTT 同量级，
    // 会把每个迟到 ACK 都拖成一次伪超时重传。
    //
    // rttvar 抗退化下限 srtt/8：ACK 聚合 + 调度抖动使 rttvar 在稳定链路上
    // 收敛到 0，此时 PTO 会退化成「恰好一个 RTT」，在 ACK 到达前必然超时，
    // 造成持续伪重传（实测 5%+50ms 场景 200 条消息触发 150~217 次重传）。
    // 下限把 PTO 抬到 1.5*srtt，仍远低于旧的 200ms 固定下限。
    const std::uint64_t jitter_floor = static_cast<std::uint64_t>(m_srtt_ms) / 8ULL;
    const std::uint64_t rttvar = std::max<std::uint64_t>(m_rttvar_ms, jitter_floor);
    const std::uint64_t rtt_term =
        static_cast<std::uint64_t>(m_srtt_ms) + 4ULL * rttvar;
    const std::uint64_t formula = rtt_term + m_config.max_ack_delay_ms;
    std::uint64_t pto = std::min(formula, rtt_term);
    if (pto < m_config.min_pto_ms) {
        pto = m_config.min_pto_ms;
    }
    if (pto > m_config.max_pto_ms) {
        pto = m_config.max_pto_ms;
    }
    return static_cast<std::uint32_t>(pto);
}

std::uint32_t RttEstimator::BackoffPtoMs(std::uint32_t retransmits) const noexcept {
    std::uint64_t pto = base_pto_ms();
    for (std::uint32_t i = 0; i < retransmits; ++i) {
        pto *= 2ULL;
        if (pto >= m_config.max_pto_ms) {
            return m_config.max_pto_ms;
        }
    }
    return static_cast<std::uint32_t>(pto);
}

// ---------------------------------------------------------------------------
// StreamReassembler
// ---------------------------------------------------------------------------

StreamReassembler::StreamReassembler() noexcept : StreamReassembler(Config{}) {}

StreamReassembler::StreamReassembler(Config config) noexcept {
    SetConfig(config);
}

void StreamReassembler::SetConfig(Config config) noexcept {
    if (config.timeout_ms == 0) {
        config.timeout_ms = 1;
    }
    if (config.max_active == 0) {
        config.max_active = 1;
    }
    m_config = config;
}

void StreamReassembler::Reset() noexcept {
    m_active.clear();
    m_stats = Stats{};
}

void StreamReassembler::EvictOne() {
    if (m_active.empty()) {
        return;
    }
    // 挤掉最久未更新的半成品，而不是固定 frame_id：可靠层乱序缓存时
    // 较老的消息可能仍在等待重传，按时间淘汰更接近真实占用。
    auto victim = m_active.begin();
    for (auto it = m_active.begin(); it != m_active.end(); ++it) {
        if (it->second.last_update_ms < victim->second.last_update_ms) {
            victim = it;
        }
    }
    m_active.erase(victim);
    ++m_stats.frames_evicted;
}

StreamReassembler::Result StreamReassembler::AddFragment(
    std::uint32_t frame_id, std::uint16_t frag_index, std::uint16_t frag_count,
    const std::uint8_t* data, std::size_t bytes, std::uint64_t now_ms) {
    if (frag_count == 0 || frag_count > kMaxStreamFragments || frag_index >= frag_count) {
        ++m_stats.fragments_invalid;
        return Result::kInvalid;
    }
    if (bytes > kStreamFragmentBytes || (bytes > 0 && data == nullptr)) {
        ++m_stats.fragments_invalid;
        return Result::kInvalid;
    }
    const bool is_last = static_cast<std::uint32_t>(frag_index) + 1U == frag_count;
    // 非末片必须满片，否则按固定偏移重组会错位；末片长度任意（含 0）。
    if (!is_last && bytes != kStreamFragmentBytes) {
        ++m_stats.fragments_invalid;
        return Result::kInvalid;
    }

    auto it = m_active.find(frame_id);
    if (it == m_active.end()) {
        if (m_active.size() >= m_config.max_active) {
            EvictOne();
        }
        Assembly assembly;
        assembly.frag_count = frag_count;
        assembly.last_update_ms = now_ms;
        assembly.data.assign(static_cast<std::size_t>(frag_count) * kStreamFragmentBytes, 0);
        assembly.received.assign(frag_count, 0);
        it = m_active.emplace(frame_id, std::move(assembly)).first;
        ++m_stats.frames_started;
    }

    Assembly& assembly = it->second;
    if (assembly.frag_count != frag_count) {
        // 同一 frame_id 的分片总数不一致：无法安全重组，整帧状态保留但不收。
        ++m_stats.fragments_invalid;
        return Result::kInvalid;
    }
    if (assembly.received[frag_index] != 0) {
        ++m_stats.fragments_duplicate;
        assembly.last_update_ms = now_ms;
        return Result::kDuplicate;
    }

    assembly.received[frag_index] = 1;
    ++assembly.received_count;
    ++m_stats.fragments_received;
    const std::size_t offset = static_cast<std::size_t>(frag_index) * kStreamFragmentBytes;
    if (bytes > 0) {
        std::memcpy(assembly.data.data() + offset, data, bytes);
    }
    if (is_last) {
        assembly.last_fragment_bytes = static_cast<std::uint16_t>(bytes);
    }
    assembly.last_update_ms = now_ms;

    if (assembly.received_count != assembly.frag_count) {
        return Result::kBuffered;
    }

    const std::size_t total_bytes =
        static_cast<std::size_t>(assembly.frag_count - 1) * kStreamFragmentBytes +
        assembly.last_fragment_bytes;
    std::vector<std::uint8_t> complete(assembly.data.begin(),
                                       assembly.data.begin() +
                                           static_cast<std::ptrdiff_t>(total_bytes));
    // 先移除状态再回调：上层可能在回调里继续注入/发送。
    m_active.erase(it);
    ++m_stats.frames_delivered;
    if (m_deliver) {
        m_deliver(frame_id, complete.data(), complete.size());
    }
    return Result::kDelivered;
}

std::size_t StreamReassembler::OnTimer(std::uint64_t now_ms) {
    std::size_t dropped = 0;
    auto it = m_active.begin();
    while (it != m_active.end()) {
        if (now_ms >= it->second.last_update_ms &&
            now_ms - it->second.last_update_ms >= m_config.timeout_ms) {
            it = m_active.erase(it);
            ++dropped;
            ++m_stats.frames_timed_out;
        } else {
            ++it;
        }
    }
    return dropped;
}

std::uint64_t StreamReassembler::NextTimerDeadlineMs() const noexcept {
    std::uint64_t next = 0;
    for (const auto& entry : m_active) {
        const std::uint64_t deadline = entry.second.last_update_ms + m_config.timeout_ms;
        if (next == 0 || deadline < next) {
            next = deadline;
        }
    }
    return next;
}

// ---------------------------------------------------------------------------
// ReliableChannel
// ---------------------------------------------------------------------------

ReliableChannel::ReliableChannel(std::uint8_t channel_id, Relation* relation, DeliverFn deliver)
    : ReliableChannel(channel_id, relation, std::move(deliver), Config{}, ClockFn{}) {}

ReliableChannel::ReliableChannel(std::uint8_t channel_id, Relation* relation, DeliverFn deliver,
                                 Config config)
    : ReliableChannel(channel_id, relation, std::move(deliver), std::move(config),
                      ClockFn{}) {}

ReliableChannel::ReliableChannel(std::uint8_t channel_id, Relation* relation, DeliverFn deliver,
                                 Config config, ClockFn clock)
    : m_channel_id(channel_id),
      m_relation(relation),
      m_deliver(std::move(deliver)),
      m_config(config),
      m_clock(std::move(clock)),
      m_rtt(m_config.rtt),
      m_cc(m_config.congestion),
      m_bandwidth(m_config.bandwidth),
      m_reorder() {
    // G2 开关：默认 OFF。`BENTO_REORDER_FILTER=1` 一键开启（与
    // BENTO_CRYPTO_SIMD 同款的测试/排障开关；"0" 与空串视为关闭）。
    if (const char* filter_text = std::getenv("BENTO_REORDER_FILTER");
        filter_text != nullptr && *filter_text != '\0' &&
        std::strcmp(filter_text, "0") != 0) {
        m_config.reorder_filter = true;
    }
    // G4 开关：默认 OFF。`BENTO_ADAPTIVE_FEC=1` 开启（与上面同款的测试/
    // 排障开关）；显式 "0" 关闭程序化配置，方便同一个二进制做 A/B。
    if (const char* adaptive_text = std::getenv("BENTO_ADAPTIVE_FEC");
        adaptive_text != nullptr && *adaptive_text != '\0') {
        m_config.fec_adaptive = std::strcmp(adaptive_text, "0") != 0;
    }
    if (m_config.fec_adaptive) {
        // 不放进 init-list：逐个采样窗口的滞后参数由 Config 快照决定。
        if (m_config.fec_window_ms == 0) {
            m_config.fec_window_ms = 1;
        }
        if (m_config.fec_min_packets == 0) {
            m_config.fec_min_packets = 1;
        }
        m_fec_ctl = go2cpp::net::FecController(m_config.fec_ctl);
        m_fec_next_sample_ms = Now() + m_config.fec_window_ms;
    }
    if (m_config.fast_retransmit_threshold == 0) {
        m_config.fast_retransmit_threshold = 1;
    }
    if (m_config.reassembly_timeout_ms == 0) {
        m_config.reassembly_timeout_ms = 1;
    }
    if (m_config.max_reassembly == 0) {
        m_config.max_reassembly = 1;
    }
    if (m_config.initial_max_data == 0) {
        m_config.initial_max_data = 1U << 20;
    }
    if (m_config.peer_initial_max_data == 0) {
        m_config.peer_initial_max_data = m_config.initial_max_data;
    }
    m_local_max_data = m_config.initial_max_data;
    m_peer_max_data = m_config.peer_initial_max_data;
    m_last_advertised_max_data = m_config.initial_max_data;
    StreamReassembler::Config reassembly_config;
    reassembly_config.timeout_ms = m_config.reassembly_timeout_ms;
    reassembly_config.max_active = m_config.max_reassembly;
    m_reassembler.SetConfig(reassembly_config);
    m_reassembler.SetDeliver(
        [this](std::uint32_t /*frame_id*/, const std::uint8_t* data, std::size_t bytes) {
            ++m_stats.messages_reassembled;
            ++m_stats.messages_delivered;
            if (m_deliver) {
                m_deliver(m_delivery_first_seq, data, bytes);
            }
        });
    m_cc.Reset(Now());
    RefreshRttStats();
}

std::uint64_t ReliableChannel::Now() const noexcept {
    return m_clock ? m_clock() : NowMs();
}

void ReliableChannel::RefreshRttStats() noexcept {
    m_stats.srtt_ms = m_rtt.smoothed_rtt_ms();
    m_stats.rttvar_ms = m_rtt.rttvar_ms();
    m_stats.pto_ms = m_rtt.base_pto_ms();
    RefreshCongestionStats();
}

void ReliableChannel::RefreshCongestionStats() noexcept {
    const CongestionStats snapshot = m_cc.Snapshot(kSendWindow);
    m_stats.cwnd_packets = snapshot.cwnd_packets;
    m_stats.ssthresh_packets = snapshot.ssthresh_packets;
    m_stats.effective_cwnd = snapshot.effective_window;
    m_stats.pacing_rate_bps = snapshot.pacing_rate_bps;
    m_stats.pacing_deferrals = snapshot.pacing_deferrals;
    m_stats.loss_events = snapshot.loss_events;
    m_stats.timeout_loss_events = snapshot.timeout_events;
    m_stats.congestion_bytes_sent = snapshot.bytes_sent;
    m_stats.slow_start = snapshot.slow_start;
}

bool ReliableChannel::Send(const std::uint8_t* data, std::size_t bytes,
                           std::uint32_t dep_seq) {
    return TrySend(data, bytes, dep_seq) == SendStatus::kOk;
}

const char* SendStatusName(SendStatus status) noexcept {
    switch (status) {
        case SendStatus::kOk:
            return "OK";
        case SendStatus::kWouldBlock:
            return "WOULD_BLOCK";
        case SendStatus::kError:
            return "ERROR";
    }
    return "UNKNOWN";
}

SendStatus ReliableChannel::TrySend(const std::uint8_t* data, std::size_t bytes,
                                    std::uint32_t dep_seq) {
    if (bytes > kMaxStreamMessageBytes || (bytes > 0 && data == nullptr)) {
        ++m_stats.send_failures;
        return SendStatus::kError;
    }

    // <=1300B 保持 v0.1 单帧格式；更大的消息按 1292B 分片（8B 子头使
    // 每帧载荷仍 <=1300B）。分片总数为 0 不会出现。
    const bool fragmented = bytes > kMaxFramePayload;
    const std::size_t frag_count =
        fragmented ? (bytes + kStreamFragmentBytes - 1) / kStreamFragmentBytes : 1;
    if (frag_count > kMaxStreamFragments) {
        ++m_stats.send_failures;
        return SendStatus::kError;
    }

    // 流控（RFC 9000 MAX_DATA）：线上载荷（分片头也占用窗口）的累计
    // 偏移不得超过对端通告的上限。超窗是暂时状态，返回 WouldBlock，
    // 不能静默丢弃；调用方在收到 MAX_DATA 后重试同一消息。
    const std::uint64_t wire_payload =
        static_cast<std::uint64_t>(bytes) +
        (fragmented ? static_cast<std::uint64_t>(frag_count) * kStreamFragmentHeaderBytes : 0);
    if (m_tx_bytes_total > m_peer_max_data ||
        wire_payload > m_peer_max_data - m_tx_bytes_total) {
        ++m_stats.flow_control_blocked;
        return SendStatus::kWouldBlock;
    }

    // 窗口按「帧」计：一条大消息的所有分片必须在窗口内一次容纳，
    // 否则部分分片入队会破坏消息原子性。窗口不足时按背压返回 WouldBlock。
    if (m_unsent.size() + m_inflight.size() + frag_count > kSendWindow) {
        ++m_stats.send_window_blocked;
        return SendStatus::kWouldBlock;
    }

    std::uint32_t frame_id = m_next_frame_id++;
    if (m_next_frame_id == 0) {
        m_next_frame_id = 1;  // frame_id 0 保留为「未设置」。
    }

    for (std::size_t index = 0; index < frag_count; ++index) {
        Outgoing message;
        message.seq = m_next_tx_seq++;
        if (m_next_tx_seq == 0) {
            m_next_tx_seq = 1;  // seq 0 保留为「无效」。
        }
        // hs_seq 永不回绕：乱序直方图按 u64 单调序号判 gap，u32 seq 跨 0
        // 回绕时直接喂会把 gap 算成 4e9（见 net/reorder_histogram.hpp）。
        message.hs_seq = m_next_hs_seq++;
        message.dep_seq = dep_seq;
        message.fragmented = fragmented;
        if (fragmented) {
            const std::size_t offset = index * kStreamFragmentBytes;
            const std::size_t chunk = std::min(kStreamFragmentBytes, bytes - offset);
            message.payload.resize(kStreamFragmentHeaderBytes + chunk);
            StreamFragmentHeader fragment;
            fragment.frame_id = frame_id;
            fragment.frag_index = static_cast<std::uint16_t>(index);
            fragment.frag_count = static_cast<std::uint16_t>(frag_count);
            EncodeStreamFragmentHeader(fragment, message.payload.data());
            if (chunk > 0) {
                std::memcpy(message.payload.data() + kStreamFragmentHeaderBytes, data + offset,
                            chunk);
            }
        } else if (bytes > 0) {
            message.payload.assign(data, data + bytes);
        }
        m_unsent.push_back(std::move(message));
    }
    m_tx_bytes_total += wire_payload;
    ++m_stats.messages_sent;
    const std::uint64_t send_failures_before = m_stats.send_failures;
    Pump(Now());
    m_stats.inflight = m_inflight.size();
    m_stats.unsent = m_unsent.size();
    // 物理发送失败（sink 返回 false / 编码失败）不能报 kOk：上层会认为已发出，
    // 实际一个字节都没出去（A4 P1，link_server case4/6/7「Send==kOk 但数据不到」的根因）。
    // 注意只对「send_failures 增加」返回 kError；pacing/cwnd 门控让消息暂留
    // m_unsent 是正常的「已接受、稍后发」，仍返回 kOk。
    if (m_stats.send_failures > send_failures_before) {
        return SendStatus::kError;
    }
    return SendStatus::kOk;
}

void ReliableChannel::Pump(std::uint64_t now_ms) {
    while (!m_unsent.empty() && m_inflight.size() < kSendWindow) {
        // 拥塞窗口 + pacing 令牌双重门控：cwnd 满或令牌不足都不发新数据；
        // 已排队消息保留在 m_unsent，等 ACK/定时器继续 Pump。
        // 在途计数必须剔除「已被 SACK 确认、只等累积 ACK 前移」的项：
        // 它们已经到达对端，不再占用瓶颈队列。旧实现按 m_inflight.size()
        // 门控，一次乱序就会让 cwnd 被虚占、Pump 提前停下（窗口 bug）。
        std::size_t unacked_inflight = 0;
        for (const Outgoing& inflight_message : m_inflight) {
            if (m_sacked.count(inflight_message.seq) == 0) {
                ++unacked_inflight;
            }
        }
        if (!m_cc.AllowSend(now_ms, unacked_inflight)) {
            ++m_stats.send_window_blocked;
            break;
        }
        Outgoing message = std::move(m_unsent.front());
        const std::size_t wire_bytes =
            kFrameHeaderBytes + kAckBytes + message.payload.size();
        if (!SendNow(message, false, now_ms)) {
            // 放回队首，保留 seq，等下一次 timer 重试；不能丢弃，
            // 否则接收端的 expected 会永久卡住。
            m_unsent.push_front(std::move(message));
            break;
        }
        if (m_config.fec.enabled) {
            AppendFecSource(message.seq, message.payload.data(), message.payload.size(),
                            message.fragmented);
        }
        m_unsent.pop_front();
        m_inflight.push_back(std::move(message));
        m_cc.OnPacketSent(now_ms, wire_bytes);
        ++m_stats.fragments_sent;
    }
    SendFecOutbox(now_ms);
    RefreshCongestionStats();
}

bool ReliableChannel::SendNow(Outgoing& message, bool retransmit, std::uint64_t now_ms) {
    if (!m_sink) {
        ++m_stats.send_failures;
        return false;
    }
    AckState ack;
    FillAck(&ack);
    std::uint8_t flags = kFlagAck;
    if (retransmit) {
        flags = static_cast<std::uint8_t>(flags | kFlagRetransmit);
    }
    if (message.fragmented) {
        flags = static_cast<std::uint8_t>(flags | kFlagFragmented);
    }
    FrameHeader header;
    header.type = FrameType::kStream;
    header.channel = m_channel_id;
    header.flags = flags;
    header.seq = message.seq;
    header.dep_seq = message.dep_seq;
    const std::vector<std::uint8_t> frame =
        BuildFrame(header, &ack, message.payload.data(), message.payload.size());
    if (frame.empty()) {
        ++m_stats.send_failures;
        return false;
    }
    if (!m_sink(frame.data(), frame.size())) {
        ++m_stats.send_failures;
        return false;
    }
    if (message.first_send_ms == 0) {
        message.first_send_ms = now_ms;
    }
    message.last_send_ms = now_ms;
    // 只在成功交给 sink 后推进：物理失败的重试不参与 RTT 采样基准（P1-02）。
    message.last_tx_ms = now_ms;
    // 数据帧已捎带当前接收状态，独立 ACK 不必重复发送。
    MarkAckSent();
    return true;
}

void ReliableChannel::OnFrame(const FrameHeader& header, const std::uint8_t* payload,
                              std::size_t bytes, const AckState* piggyback_ack) {
    if (header.channel != m_channel_id) {
        ++m_stats.invalid_frames;
        return;
    }
    if (piggyback_ack != nullptr) {
        OnAck(*piggyback_ack);
    }
    if (bytes > kMaxFramePayload || (bytes > 0 && payload == nullptr)) {
        ++m_stats.invalid_frames;
        return;
    }
    const bool fragmented = (header.flags & kFlagFragmented) != 0;
    if (fragmented && bytes < kStreamFragmentHeaderBytes) {
        ++m_stats.fragments_invalid;
        return;
    }
    const std::uint32_t seq = header.seq;
    if (seq == 0) {
        ++m_stats.invalid_frames;
        return;
    }

    // 因果等待：依赖未满足时拒绝该帧，且**不 ACK**。发送端会在 PTO 后
    // 重传；依赖满足后重传到达即可交付。这里不做乱序缓存，避免可靠通道
    // 在依赖满足后出现「越过较小 seq」的交付。
    if (header.dep_seq != 0 && m_relation != nullptr && !m_relation->IsReady(header.dep_seq)) {
        ++m_stats.dependency_deferred;
        return;
    }

    if (SeqGreater(m_next_rx_seq, seq)) {
        ++m_stats.stale_dropped;
        m_pending_ack = true;
        return;
    }
    if (static_cast<std::uint32_t>(seq - m_next_rx_seq) >=
        static_cast<std::uint32_t>(kReceiveWindow)) {
        ++m_stats.stale_dropped;
        return;
    }
    if (m_rx_seen.count(seq) != 0) {
        ++m_stats.duplicates_dropped;
        m_pending_ack = true;
        return;
    }

    // 流控：对端不得让累计偏移超过本端通告的 MAX_DATA。超窗帧不 ACK，
    // 由对端 PTO 重传；正常实现会在窗口耗尽前阻塞发送端。
    const std::uint64_t wire_bytes = static_cast<std::uint64_t>(bytes);
    if (m_rx_bytes_total > m_local_max_data ||
        wire_bytes > m_local_max_data - m_rx_bytes_total) {
        ++m_stats.flow_control_violations;
        return;
    }
    m_rx_bytes_total += wire_bytes;

    m_rx_seen.insert(seq);
    // 延迟 ACK 记账：in-order 帧计入「2 帧阈值」；乱序帧要求立即 ACK。
    // 旧实现只在 Link 的 ack_interval tick 上发 ACK，回环 10ms 的 tick
    // 会把突发末尾额外压 ~4ms，并把 RTT 估计污染成 3-4ms。
    ++m_frames_since_ack;
    if (seq != m_next_rx_seq) {
        m_out_of_order_since_ack = true;
    }
    if (!fragmented) {
        RememberFecPayload(seq, payload, bytes);
    }
    Received frame;
    frame.fragmented = fragmented;
    if (bytes > 0) {
        frame.payload.assign(payload, payload + bytes);
    }
    m_rx_buffer.emplace(seq, std::move(frame));
    m_pending_ack = true;
    AdvanceDelivery();

    // 接收窗口消耗过半即推进 MAX_DATA。这里按「已接收字节」而不是
    // 「已交付字节」前进：对端可以在应用消费前继续发送，内存上界仍由
    // kReceiveWindow（帧级）与初始窗口共同约束。
    const std::uint64_t window = m_config.initial_max_data;
    if (window > 0 && m_rx_bytes_total <= m_local_max_data &&
        m_local_max_data - m_rx_bytes_total < window / 2) {
        m_local_max_data = m_rx_bytes_total + window;
    }
    m_stats.inflight = m_inflight.size();
    m_stats.unsent = m_unsent.size();
}

void ReliableChannel::AdvanceDelivery() {
    const std::uint64_t now_ms = Now();
    while (m_rx_seen.erase(m_next_rx_seq) != 0) {
        auto it = m_rx_buffer.find(m_next_rx_seq);
        if (it != m_rx_buffer.end()) {
            // 先摘下再交付：回调里可能调用 Send()，不能持有 map 迭代器。
            Received frame = std::move(it->second);
            m_rx_buffer.erase(it);
            const std::uint32_t seq = m_next_rx_seq;
            MoveFecPayloadToHistory(seq);
            if (frame.fragmented) {
                StreamFragmentHeader fragment;
                if (frame.payload.size() < kStreamFragmentHeaderBytes ||
                    !DecodeStreamFragmentHeader(frame.payload.data(), frame.payload.size(),
                                                &fragment)) {
                    ++m_stats.fragments_invalid;
                } else {
                    ++m_stats.fragments_received;
                    // 同一消息的分片 seq 连续，首片 seq = 当前 seq - frag_index。
                    m_delivery_first_seq = seq - fragment.frag_index;
                    const StreamReassembler::Result result = m_reassembler.AddFragment(
                        fragment.frame_id, fragment.frag_index, fragment.frag_count,
                        frame.payload.data() + kStreamFragmentHeaderBytes,
                        frame.payload.size() - kStreamFragmentHeaderBytes, now_ms);
                    if (result == StreamReassembler::Result::kDuplicate) {
                        ++m_stats.fragments_duplicate;
                    } else if (result == StreamReassembler::Result::kInvalid) {
                        ++m_stats.fragments_invalid;
                    }
                }
            } else {
                ++m_stats.messages_delivered;
                if (m_deliver) {
                    m_deliver(seq, frame.payload.data(), frame.payload.size());
                }
            }
        }
        ++m_next_rx_seq;
        if (m_next_rx_seq == 0) {
            m_next_rx_seq = 1;
        }
    }
}

void ReliableChannel::OnAck(const AckState& ack) {
    if (ack.ack_seq == 0 || m_inflight.empty()) {
        return;
    }
    const std::uint64_t now_ms = Now();
    const bool progressed = SeqGreater(ack.ack_seq, m_highest_ack);
    std::uint32_t acked_now = 0;
    if (progressed) {
        m_highest_ack = ack.ack_seq;
        m_dup_acks = 0;
        m_sack_evidence = 0;
        m_in_fast_recovery = false;
        m_pto_recovery = false;
        // RFC 6298 §5：收到新 ACK 说明链路仍然通，所有在途消息的退避计数清零。
        // 旧实现从不重置 retransmits，一次伪超时后该消息的 PTO 永久 2^n 膨胀
        // （A4 新①；bento/net 全树无 `retransmits = 0`）。
        for (Outgoing& inflight : m_inflight) {
            inflight.retransmits = 0;
        }
        // 位图锚点前移：旧 SACK 记录以旧 ack_seq 为基准，落在新锚点之前的
        // 项已经等价于累积确认，可以丢弃；但**不能全清**——扩展块可能报得
        // 比新锚点更远（例如 ack_seq 从 1 跳到 50 而块覆盖 100..150），
        // 这些证据仍然有效，清掉会让发送端对远端重发。
        for (auto it = m_sacked.begin(); it != m_sacked.end();) {
            if (SeqGreater(*it, ack.ack_seq)) {
                ++it;
            } else {
                it = m_sacked.erase(it);
            }
        }
    }

    // 累积确认：ack_seq 之前的所有消息都已收到。
    while (!m_inflight.empty() && SeqGreater(ack.ack_seq, m_inflight.front().seq)) {
        m_sacked.erase(m_inflight.front().seq);
        // G2：累积确认是「包已到达对端」的最强证据，喂给乱序直方图推进
        // max_seq_seen（否则直方图永远学不到东西）。
        if (m_config.reorder_filter) {
            m_reorder.OnPacket(m_inflight.front().hs_seq, now_ms);
        }
        Acknowledge(m_inflight.front(), now_ms);
        ++acked_now;
        m_inflight.pop_front();
    }

    // ---- SACK 证据（32 位位图 + 多块扩展）----
    // 位图 bit i = ack_seq+i；扩展块是位图窗口外的任意连续区间，可把已知
    // 已收范围推进到发送窗口末端。两者都只表示「对端已收到」：命中的
    // inflight 项立即移出重传集合，不计入拥塞窗口增长（窗口只由累积 ACK
    // 驱动，否则一次 SACK 风暴会在丢包减窗前虚增 cwnd）。
    std::uint32_t max_sacked = m_max_sacked;
    for (std::uint32_t bit = 1; bit < 32; ++bit) {
        if ((ack.ack_bits & (1U << bit)) == 0) {
            continue;
        }
        const std::uint32_t sacked_seq = ack.ack_seq + bit;
        m_sacked.insert(sacked_seq);
        if (SeqGreater(sacked_seq, max_sacked)) {
            max_sacked = sacked_seq;
        }
    }
    std::size_t block_seqs = 0;
    for (std::size_t i = 0; i < ack.sack_block_count; ++i) {
        const SackBlock& block = ack.sack_blocks[i];
        if (block.length == 0) {
            continue;
        }
        const std::uint32_t block_last =
            ack.ack_seq + block.start_offset + block.length - 1;
        if (SeqGreater(block_last, max_sacked)) {
            max_sacked = block_last;
        }
        block_seqs += block.length;
    }
    if (block_seqs > 0) {
        ++m_stats.sack_acks_with_blocks;
        m_stats.sack_seqs_covered += block_seqs;
    }

    // 判定某个 inflight seq 是否被本次 ACK 隐含确认（位图 or 扩展块）。
    const auto sack_contains = [&ack](std::uint32_t seq) {
        const std::uint32_t delta = seq - ack.ack_seq;
        if (delta < 32) {
            return (ack.ack_bits & (1U << delta)) != 0;
        }
        for (std::size_t i = 0; i < ack.sack_block_count; ++i) {
            const SackBlock& block = ack.sack_blocks[i];
            // 块内偏移：delta >= start 且 delta-start < length。
            if (delta >= block.start_offset &&
                delta - block.start_offset < static_cast<std::uint32_t>(block.length)) {
                return true;
            }
        }
        return false;
    };

    std::size_t new_sack = 0;
    for (auto it = m_inflight.begin(); it != m_inflight.end();) {
        if (!sack_contains(it->seq)) {
            ++it;
            continue;
        }
        m_sacked.erase(it->seq);
        // G2：SACK 是发送侧能观测到的唯一「该包已到达对端」证据。按 ACK
        // 到达顺序喂 hs_seq，迟到包的乱序距离会被直方图采样。
        if (m_config.reorder_filter) {
            m_reorder.OnPacket(it->hs_seq, now_ms);
        }
        Acknowledge(*it, now_ms);
        it = m_inflight.erase(it);
        ++new_sack;
    }
    m_max_sacked = max_sacked;
    m_sack_evidence += new_sack;
    // 无时间戳回显时，只要出现 SACK 空洞，空洞之后的消息（包括乱序到达、
    // 已被 SACK 的）其 ACK 时刻都可能被 ACK 调度/空洞恢复推迟；保守地
    // 全部跳过采样，只让「无空洞的累积 ACK」产生 RTT 样本。
    if (new_sack > 0 && !m_inflight.empty()) {
        const std::uint32_t first_unacked = m_inflight.front().seq;
        for (Outgoing& message : m_inflight) {
            if (SeqGreater(message.seq, first_unacked)) {
                message.hol_blocked = true;
            }
        }
    }

    // ACK 腾出了窗口：先增长拥塞窗口，再补发排队消息。
    // 传本次 ACK 里真实采到的 RTT（Acknowledge 写入 last_rtt_ms），
    // 而不是 srtt 本身：把平滑值当新样本会让 min_rtt 永远不动、
    // BBR 的 BDP/RTO 全部退化成自反馈（旧实现的实际缺陷）。
    m_cc.OnAck(acked_now, m_stats.last_rtt_ms, now_ms);
    Pump(now_ms);
    (void)TryFastRetransmit(progressed, new_sack, now_ms);
    RefreshRttStats();
    m_stats.inflight = m_inflight.size();
    m_stats.unsent = m_unsent.size();
}

bool ReliableChannel::TryFastRetransmit(bool ack_progressed, std::size_t new_sack,
                                        std::uint64_t now_ms) {
    if (!m_config.fast_retransmit || m_inflight.empty()) {
        return false;
    }
    if (m_in_fast_recovery) {
        // 快速恢复期间继续用重复 ACK 重传 HOL 阻塞点（只重传队首、不降窗）。
        // 旧实现整段快速恢复只重传一次：那次重传一旦再丢（20% 丢包），
        // 整条流就要等完整 PTO 退避（997ms→2s→2s），实测 p50 被推到
        // 4.5~7s。TCP 的 fast recovery 每个重复 ACK 都会推进重传，这里
        // 用「每 threshold 个重复 ACK 重发一次队首」的等价限速。
        if (!ack_progressed && new_sack == 0) {
            ++m_dup_acks;
            if (m_dup_acks >= m_config.fast_retransmit_threshold) {
                m_dup_acks = 0;
                Outgoing& head = m_inflight.front();
                // 同一队首的补发至少隔一个 SRTT：扩展 SACK 后接收端每
                // ack_interval 重报带块 ACK，重复 ACK 以 10ms 级速度累积，
                // 不限制就会每 30ms 重发一次队首。1Mbit 限速链路的重传本身
                // 要排队 1s+，不限速实测重传 141~177 次（目标 <150）；按
                // SRTT 限速后降到 115~131 次，20/40% 场景的 p95 也同步下降
                // （1306~1712 / 1316~3723ms）。更短的 250ms 上限反而让重传
                // 与快速恢复互相踩踏（20% p95 升到 2.5s），不采用。
                const std::uint64_t interval =
                    std::max<std::uint64_t>(m_rtt.smoothed_rtt_ms(), 1);
                if (now_ms >= head.last_send_ms && now_ms - head.last_send_ms < interval) {
                    return false;
                }
                // 先发再计数：物理发送失败（sink 返回 false）既不是重传、也不能置
                // ever_retransmitted——否则 :990 的 Karn 判断会把这个「从未发出」
                // 的消息永久排除在 RTT 采样之外（A4 新①，违 RFC 6298 §5）。
                if (!SendNow(head, true, now_ms)) {
                    head.last_send_ms = now_ms;
                    return true;
                }
                ++head.retransmits;
                head.ever_retransmitted = true;
                ++m_stats.fast_retransmits;
                ++m_stats.retransmits;
                m_cc.NoteRetransmit();
                m_bandwidth.OnLoss(now_ms, 1);
                return true;
            }
        }
        return false;
    }
    const std::uint32_t first_unacked = m_inflight.front().seq;
    const std::uint64_t first_unacked_hs = m_inflight.front().hs_seq;
    // 「最远已收 seq」超过队首，说明队首与它之间至少有 1 个空洞。旧实现
    // 只看 32 位位图（sacked_above），位图窗口外的已收 seq 不可见，只能等
    // PTO 整批兜底；扩展块把最远已收推进到发送窗口末端，空洞因此可判定。
    bool sack_gap = SeqGreater(m_max_sacked, first_unacked) &&
                    m_sack_evidence >= m_config.fast_retransmit_threshold;
    // G2：SACK 空洞只证明「比队首更晚的包到了」，不证明队首真丢——可能只是
    // 乱序迟到。额外要求乱序直方图判定 gap 已超过历史 p50 容忍度。注意
    // **只作用于这条 SACK 判据**：下面的纯重复 ACK 判据（尾包恢复）与
    // OnTimer 的 PTO/TLP 兜底都不受影响。
    //
    // 冷启动保护：直方图还没有任何「到达」样本时（连接刚开始、首个空洞），
    // `IsLikelyLost` 恒为 false；若直接用它过滤，第一个丢包只能等 PTO
    // （实测 loss=1% 场景 PTO 重传 0 -> 232 次，p99 8ms -> 52ms）。
    // 没有历史就没有判据，此时沿用原 SACK 判据。
    if (sack_gap && m_config.reorder_filter && m_reorder.has_packets() &&
        !m_reorder.IsLikelyLost(first_unacked_hs)) {
        ++m_stats.reorder_suppressed;
        sack_gap = false;
    }
    bool trigger = sack_gap;
    if (!trigger && !ack_progressed && new_sack == 0) {
        // 只有「不推进累积确认、也没有新 SACK」的 ACK 才算重复 ACK。
        ++m_dup_acks;
        trigger = m_dup_acks >= m_config.fast_retransmit_threshold;
    }
    if (!trigger) {
        return false;
    }

    m_dup_acks = 0;
    m_sack_evidence = 0;
    m_in_fast_recovery = true;
    // 空洞数：所有 <= 最远已收 seq 的未确认 inflight 项都是可判定丢失
    // （它们和已知已收项之间必有缺口），比旧实现的「32 位窗口内计数」更
    // 精确，也让拥塞控制看到真实批量丢包规模。
    std::uint32_t holes = 1;
    if (sack_gap) {
        holes = 0;
        for (const Outgoing& message : m_inflight) {
            if (SeqGreater(message.seq, m_max_sacked)) {
                break;  // inflight 按 seq 递增，之后的只会更远。
            }
            // G2：仍在乱序容忍度内的项只是迟到，不是丢包，不能计入降窗规模
            // （否则每次乱序都会让拥塞控制器误以为发生了批量丢包）。
            if (m_config.reorder_filter && m_reorder.has_packets() &&
                !m_reorder.IsLikelyLost(message.hs_seq)) {
                continue;
            }
            ++holes;
        }
        if (holes == 0) {
            holes = 1;
        }
    }
    // 每轮快速恢复只降一次窗；随机丢包时拥塞控制器不会降窗（见 congestion.cpp）。
    CongestionController::LossContext loss_context;
    loss_context.now_ms = now_ms;
    loss_context.srtt_ms = m_rtt.smoothed_rtt_ms();
    loss_context.holes = holes;
    loss_context.inflight = m_inflight.size();
    m_cc.OnLoss(loss_context);
    std::size_t retransmitted = 0;
    for (auto it = m_inflight.begin();
         it != m_inflight.end() && retransmitted < kFastRetransmitBatch; ++it) {
        if (sack_gap) {
            // 远端已收 seq 之外的项仍在网络中（可能只是迟到），不能计入
            // 本批重传；<= m_max_sacked 的项才是确定空洞。
            if (SeqGreater(it->seq, m_max_sacked)) {
                break;
            }
            // 已由扩展块确认的项不是空洞：跳过而不是重传（旧实现会把
            // 它们当空洞补发，弱网下重传量虚高、接收端重复帧增加）。
            if (m_sacked.count(it->seq) != 0) {
                continue;
            }
            // G2：还在乱序容忍度内的项只是迟到，不占本批重传名额
            // （continue 不会递增 retransmitted，因此不挤压真正的空洞）。
            if (m_config.reorder_filter && m_reorder.has_packets() &&
                !m_reorder.IsLikelyLost(it->hs_seq)) {
                continue;
            }
        } else if (it != m_inflight.begin()) {
            // 纯重复 ACK（无 SACK 信息）只能确定最小未确认这一条。
            break;
        }
        // 先发再计数：物理失败既不是重传，也不能置 ever_retransmitted
        // （否则 Karn 把该消息永久排除 RTT 采样，A4 新①）。
        if (!SendNow(*it, true, now_ms)) {
            // 发送失败也推进时间戳，避免同一次 Tick 反复重试。
            it->last_send_ms = now_ms;
            continue;
        }
        ++it->retransmits;
        it->ever_retransmitted = true;
        ++m_stats.fast_retransmits;
        ++m_stats.retransmits;
        m_cc.NoteRetransmit();
        m_bandwidth.OnLoss(now_ms, 1);
        ++retransmitted;
    }
    return retransmitted != 0;
}

void ReliableChannel::Acknowledge(Outgoing& message, std::uint64_t now_ms) {
    ++m_stats.acks_applied;
    // ABR 用应用层字节：分片消息的 8B 子头不计入有效载荷。
    const std::size_t app_bytes =
        message.fragmented && message.payload.size() >= kStreamFragmentHeaderBytes
            ? message.payload.size() - kStreamFragmentHeaderBytes
            : message.payload.size();
    m_bandwidth.OnAck(now_ms, app_bytes);
    // Karn 算法：重传过的消息不采样 RTT，避免把重传等待算进 RTT。
    // hol_blocked 表示「这条消息的 ACK 时刻可能被 HOL 推迟」，常规情况跳过；
    // 但在还没有任何 RTT 样本时允许它参与采样：SACK 空洞会把同一突发的
    // 所有后续消息都标成 hol_blocked，若严格跳过，srtt 会永远锁死在初始值
    // （1Mbit 场景 200 条消息 0 个样本，PTO 固定 600ms < 实际 RTT 650ms，
    // 每批消息集体伪超时，实测 274 次重传）。有了首样本后立即恢复严格策略。
    const bool bootstrap_sample = !m_rtt.has_sample();
    // P1-02：采样基准是「最近一次实际发送」而不是首次发送。TLP 会在 PTO/2
    // 处重发同一 seq，旧实现两条缺陷叠加——TLP 不置 ever_retransmitted，
    // 这里又按 first_send_ms 采样——于是 ACK 把 PTO/2 的探测等待算进 RTT，
    // srtt 被抬高约 PTO/2。last_tx_ms 只在 SendNow 真正成功时推进，物理失败
    // 的重试不会污染它；为本轮之前构造的 Outgoing（无 last_tx_ms）保留回退。
    const std::uint64_t sent_at =
        message.last_tx_ms != 0 ? message.last_tx_ms : message.first_send_ms;
    if (!message.ever_retransmitted && (!message.hol_blocked || bootstrap_sample) &&
        now_ms >= sent_at) {
        // 本地回环/同机场景实际 RTT 可能 <1ms：钳到 1ms，避免 0 RTT 把
        // srtt/rttvar 退化为 0 并污染统计与 pacing 分母。
        const std::uint32_t rtt_ms =
            std::max<std::uint32_t>(1, ClampRtt(now_ms - sent_at));
        m_stats.last_rtt_ms = rtt_ms;
        m_rtt.OnSample(rtt_ms);
    }
}

void ReliableChannel::OnTimer(std::uint64_t now_ms) {
    Pump(now_ms);
    // PTO 兜底补发：每个 tick 最多重传 kPtoRetransmitBatch 条已超时消息。
    // 扩展 SACK 后，绝大多数「对端已收到」的项在 OnAck 里就被移出 inflight，
    // 因此这里的兜底集合比只有 32 位位图时小得多；PTO 仍保留为最后防线
    // （ACK 全丢/对端卡住时只能靠它推进）。
    std::size_t retransmitted = 0;
    for (auto it = m_inflight.begin();
         it != m_inflight.end() && retransmitted < kPtoRetransmitBatch; ++it) {
        if (m_sacked.count(it->seq) != 0) {
            // 跨 ACK 保留的 SACK 证据：对端已收到，重传纯属浪费。
            continue;
        }
        const std::uint32_t pto = m_rtt.BackoffPtoMs(it->retransmits);
        if (now_ms < it->last_send_ms || now_ms - it->last_send_ms < pto) {
            continue;
        }
        // 先发再计数：物理失败不算重传、不置 ever_retransmitted（Karn，A4 新①）。
        if (!SendNow(*it, true, now_ms)) {
            it->last_send_ms = now_ms;
            continue;
        }
        ++it->retransmits;
        it->ever_retransmitted = true;
        ++m_stats.retransmits;
        ++m_stats.pto_retransmits;
        m_cc.NoteRetransmit();
        ++retransmitted;
    }
    // TLP（RFC 8985 简化）：没有新数据可发、但仍有未确认数据时，接收端
    // 可能因为「后面没有包」收不到重复 ACK/SACK，快速重传无法触发，只能
    // 等整轮 PTO（5% 丢包 + 50ms 延迟实测尾部 p95 被推到 300ms 以上）。
    // 在 PTO 的一半时刻补发一个探测包，让接收端立刻用累积 ACK + SACK 报告
    // 状态。探测不递增 retransmits，不参与 PTO 退避——否则一次尾包丢失会
    // 把后续恢复间隔整体翻倍。
    if (retransmitted == 0 && m_unsent.empty() && !m_inflight.empty()) {
        Outgoing& probe = m_inflight.back();
        const std::uint32_t pto = m_rtt.BackoffPtoMs(probe.retransmits);
        const std::uint64_t half = std::max<std::uint64_t>(pto / 2, 1);
        if (m_sacked.count(probe.seq) == 0 && now_ms >= probe.last_send_ms &&
            now_ms - probe.last_send_ms >= half && now_ms - probe.last_send_ms < pto) {
            // P1-02：探测**必须**与其它重传路径一样置 ever_retransmitted。
            // TLP 在 PTO/2 处重发了同一 seq，接收端对该 seq 的 ACK 时刻包含
            // PTO/2 的探测等待；旧实现不置标记（且 Acknowledge 按 first_send_ms
            // 采样），srtt 因此被抬高约 PTO/2（Karn 反向缺陷）。这里仍不递增
            // probe.retransmits：TLP 半 PTO 探测不参与 PTO 退避，否则一次尾包
            // 丢失会把后续恢复间隔整体翻倍。
            ++m_stats.retransmits;
            ++m_stats.tlp_probes;
            if (!SendNow(probe, true, now_ms)) {
                probe.last_send_ms = now_ms;
            } else {
                probe.ever_retransmitted = true;
            }
        }
    }
    if (retransmitted > 0 && !m_pto_recovery) {
        // 一次 PTO 丢失事件只降窗一次；ACK 前进后 m_pto_recovery 清除。
        m_pto_recovery = true;
        // PTO 没有 ACK 位图可参考（对端 ACK 可能已经停了），按孤立丢包上报，
        // 由拥塞控制器结合 SRTT 膨胀与丢包率决定是否真的降窗。
        CongestionController::LossContext loss_context;
        loss_context.now_ms = now_ms;
        loss_context.srtt_ms = m_rtt.smoothed_rtt_ms();
        loss_context.holes = 1;
        loss_context.inflight = m_inflight.size();
        m_cc.OnTimeout(loss_context);
        m_bandwidth.OnLoss(now_ms, retransmitted);
    }
    MaybeAdaptFec(now_ms);
    PruneFecGroups(now_ms);
    SendFecOutbox(now_ms);
    const std::size_t dropped = m_reassembler.OnTimer(now_ms);
    m_stats.reassembly_timeouts += dropped;
    RefreshRttStats();
    m_stats.inflight = m_inflight.size();
    m_stats.unsent = m_unsent.size();
}

std::uint64_t ReliableChannel::NextTimerDeadlineMs() const noexcept {
    std::uint64_t next = 0;
    auto consider = [&next](std::uint64_t deadline) {
        if (deadline == 0) {
            return;
        }
        if (next == 0 || deadline < next) {
            next = deadline;
        }
    };
    for (const Outgoing& message : m_inflight) {
        if (m_sacked.count(message.seq) != 0) {
            continue;  // 对端已收到，不会再触发 PTO。
        }
        consider(message.last_send_ms + m_rtt.BackoffPtoMs(message.retransmits));
    }
    // TLP：与 OnTimer 的判定完全一致（无新数据可发、仍有未确认数据）。
    if (m_unsent.empty() && !m_inflight.empty()) {
        const Outgoing& probe = m_inflight.back();
        const std::uint32_t pto = m_rtt.BackoffPtoMs(probe.retransmits);
        const std::uint64_t half = std::max<std::uint64_t>(pto / 2, 1);
        if (m_sacked.count(probe.seq) == 0 && half < pto) {
            consider(probe.last_send_ms + half);
        }
    }
    consider(m_reassembler.NextTimerDeadlineMs());
    return next;
}

void ReliableChannel::OnMaxData(std::uint64_t limit) noexcept {
    ++m_stats.max_data_received;
    if (limit <= m_peer_max_data) {
        return;
    }
    m_peer_max_data = limit;
    // 窗口扩大后立刻补发：已入队但被拥塞/pacing 挡住的消息在这里前进。
    // 被 WouldBlock 拒绝的消息不会入队，需要调用方重试。
    Pump(Now());
}

bool ReliableChannel::PendingMaxData(std::uint64_t* limit, std::uint64_t now_ms) const noexcept {
    if (limit != nullptr) {
        *limit = m_local_max_data;
    }
    if (m_local_max_data <= m_config.initial_max_data) {
        return false;  // 初始窗口双方已知，无需通告。
    }
    if (m_local_max_data > m_last_advertised_max_data) {
        return true;
    }
    if (m_config.max_data_refresh_ms == 0 || m_last_max_data_sent_ms == 0) {
        return false;
    }
    // 幂等重发：MAX_DATA 可能丢失，对端在收到前会一直阻塞；按固定
    // 周期重发最新上限，直到窗口再次推进或连接关闭。
    return now_ms >= m_last_max_data_sent_ms &&
           now_ms - m_last_max_data_sent_ms >= m_config.max_data_refresh_ms;
}

void ReliableChannel::OnMaxDataSent(std::uint64_t limit, std::uint64_t now_ms) noexcept {
    if (limit > m_last_advertised_max_data) {
        m_last_advertised_max_data = limit;
    }
    m_last_max_data_sent_ms = now_ms;
    ++m_stats.max_data_sent;
}

FlowControlStats ReliableChannel::flow_control() const noexcept {
    FlowControlStats stats;
    stats.local_max_data = m_local_max_data;
    stats.peer_max_data = m_peer_max_data;
    stats.tx_bytes_total = m_tx_bytes_total;
    stats.rx_bytes_total = m_rx_bytes_total;
    stats.max_data_sent = m_stats.max_data_sent;
    stats.max_data_received = m_stats.max_data_received;
    stats.blocked = m_stats.flow_control_blocked;
    stats.violations = m_stats.flow_control_violations;
    return stats;
}

BandwidthStats ReliableChannel::bandwidth_stats() const noexcept {
    return m_bandwidth.Snapshot(Now());
}

bool ReliableChannel::FillAck(AckState* out) const noexcept {
    if (out == nullptr) {
        return false;
    }
    out->ack_seq = m_next_rx_seq;
    out->ack_bits = 0;
    for (std::uint32_t i = 0; i < 32; ++i) {
        if (m_rx_seen.count(m_next_rx_seq + i) != 0) {
            out->ack_bits |= (1U << i);
        }
    }

    // ---- SACK 多块扩展 ----
    // m_rx_seen 只保存 > next_rx 的乱序 seq（已交付项在 AdvanceDelivery 中
    // 擦除），规模上界是接收窗口 512。把 32 位位图之外的乱序项合并成连续
    // 区间，供对端精确定位「已收到但位图外」的 seq。
    struct Run {
        std::uint32_t start_offset;
        std::uint32_t length;
    };
    // 512 窗口最坏是 256 个单包 run；栈上固定数组，fill 在每次数据帧发送时
    // 都会调用，不能在这里分配堆内存。超出上限时保留近端块 + 最远块（见下）。
    std::array<Run, kReceiveWindow / 2> runs{};
    std::size_t run_count = 0;
    std::uint32_t run_start = 0;
    std::uint32_t run_last = 0;
    bool have_run = false;
    auto flush_run = [&]() {
        if (!have_run) {
            return;
        }
        have_run = false;
        const std::uint32_t first = run_start - m_next_rx_seq;
        const std::uint32_t last = run_last - m_next_rx_seq;
        if (last < 32) {
            return;  // 完全落在基础位图内，扩展重复表达没有收益。
        }
        // 跨越 32 边界的 run 只保留位图外的部分，保持「基础 8B 已表达全部
        // 低 32 位」这一不变式，便于旧端/新端解析结果一致。
        const std::uint32_t begin = first < 32 ? 32 : first;
        const std::uint32_t length = last - begin + 1;
        if (begin > 0xFFFFU || length > 0xFFFFU) {
            return;  // u16 偏移/长度表达不了（接收窗口 512，正常不会发生）。
        }
        if (run_count >= runs.size()) {
            return;
        }
        runs[run_count].start_offset = begin;
        runs[run_count].length = length;
        ++run_count;
    };
    // m_rx_seen 是 std::set<std::uint32_t>，数值序在 seq 回绕（跨 0）时会打乱
    // 「相对 next_rx 的偏移序」：接近 2^32 的项排在 1 之后，偏移却最小。
    // 扩展块必须按 start_offset 升序编码，否则解析端按协议拒绝整帧，这里
    // 先按相对偏移重排。窗口上界 512，栈上数组，不引入堆分配。
    std::array<std::uint32_t, kReceiveWindow> ordered{};
    std::size_t ordered_count = 0;
    for (const std::uint32_t seq : m_rx_seen) {
        if (!SeqGreater(seq, m_next_rx_seq)) {
            continue;
        }
        if (seq - m_next_rx_seq >= static_cast<std::uint32_t>(kReceiveWindow)) {
            continue;  // 不能用 break：回绕时窗口外的项可能排在前面。
        }
        ordered[ordered_count++] = seq;
    }
    const std::uint32_t base = m_next_rx_seq;
    std::sort(ordered.begin(), ordered.begin() + static_cast<std::ptrdiff_t>(ordered_count),
              [base](std::uint32_t lhs, std::uint32_t rhs) { return lhs - base < rhs - base; });
    for (std::size_t i = 0; i < ordered_count; ++i) {
        const std::uint32_t seq = ordered[i];
        if (have_run && seq == run_last + 1) {
            run_last = seq;
            continue;
        }
        flush_run();
        run_start = seq;
        run_last = seq;
        have_run = true;
    }
    flush_run();

    // 块数选择：<=16 个区间全报；更多时保留前 15 个（近端，紧邻 HOL 空洞，
    // 快速重传据此判定确失包）+ 最后 1 个（最远已收 seq，发送端据此跳过
    // 远端已收项的 PTO 兜底重传）。块按 start_offset 升序，解析端据此校验。
    std::size_t selected = 0;
    if (run_count <= kMaxSackBlocks) {
        for (; selected < run_count; ++selected) {
            out->sack_blocks[selected].start_offset =
                static_cast<std::uint16_t>(runs[selected].start_offset);
            out->sack_blocks[selected].length = static_cast<std::uint16_t>(runs[selected].length);
        }
    } else {
        for (std::size_t i = 0; i + 1 < kMaxSackBlocks; ++i) {
            out->sack_blocks[selected].start_offset =
                static_cast<std::uint16_t>(runs[i].start_offset);
            out->sack_blocks[selected].length = static_cast<std::uint16_t>(runs[i].length);
            ++selected;
        }
        const Run& far = runs[run_count - 1];
        out->sack_blocks[selected].start_offset = static_cast<std::uint16_t>(far.start_offset);
        out->sack_blocks[selected].length = static_cast<std::uint16_t>(far.length);
        ++selected;
    }
    out->sack_block_count = static_cast<std::uint8_t>(selected);
    return true;
}

// ---------------------------------------------------------------------------
// UnreliableChannel
// ---------------------------------------------------------------------------

UnreliableChannel::UnreliableChannel(std::uint8_t channel_id, Relation* relation,
                                   DeliverFn deliver)
    : UnreliableChannel(channel_id, relation, std::move(deliver), Config{}) {}

UnreliableChannel::UnreliableChannel(std::uint8_t channel_id, Relation* relation, DeliverFn deliver,
                                     Config config)
    : m_channel_id(channel_id), m_relation(relation), m_deliver(std::move(deliver)),
      m_config(config) {
    if (m_config.reorder_timeout_ms == 0) {
        // 0 表示「不等待」：只保证同一 tick 内连续交付，缺口下一次 Tick 就跳过。
        m_config.reorder_timeout_ms = 1;
    }
}

bool UnreliableChannel::Send(const std::uint8_t* data, std::size_t bytes, std::uint32_t dep_seq) {
    if (bytes > kMaxFramePayload || (bytes > 0 && data == nullptr)) {
        return false;
    }
    const std::uint32_t seq = m_next_tx_seq++;
    if (m_next_tx_seq == 0) {
        m_next_tx_seq = 1;
    }
    FrameHeader header;
    header.type = FrameType::kDatagram;
    header.channel = m_channel_id;
    header.seq = seq;
    header.dep_seq = dep_seq;
    const std::vector<std::uint8_t> frame = BuildFrame(header, nullptr, data, bytes);
    if (frame.empty() || !m_sink || !m_sink(frame.data(), frame.size())) {
        return false;
    }
    ++m_stats.messages_sent;
    return true;
}

void UnreliableChannel::OnFrame(const FrameHeader& header, const std::uint8_t* payload,
                                std::size_t bytes) {
    if (header.channel != m_channel_id) {
        ++m_stats.invalid_frames;
        return;
    }
    if (bytes > kMaxFramePayload || (bytes > 0 && payload == nullptr)) {
        ++m_stats.invalid_frames;
        return;
    }
    const std::uint32_t seq = header.seq;
    if (seq == 0) {
        ++m_stats.invalid_frames;
        return;
    }
    if (!SeqGreater(seq, m_applied_seq)) {
        // 真·过期：重复包，或某个已被交付越过之后才迟到的旧包。
        // 乱序容忍不等于采纳旧值——应用层看到的 seq 永远单调递增。
        ++m_stats.stale_dropped;
        return;
    }

    std::vector<std::uint8_t> owned;
    if (bytes > 0) {
        owned.assign(payload, payload + bytes);
    }
    if (header.dep_seq != 0 && m_relation != nullptr && !m_relation->IsReady(header.dep_seq)) {
        ++m_stats.dependency_deferred;
        const std::uint32_t pending_seq = seq;
        m_relation->Enqueue(header.dep_seq,
                            [this, pending_seq, owned = std::move(owned)]() mutable {
                                Accept(pending_seq, std::move(owned), true);
                            });
        // 依赖满足的时机只可能来自本帧之外（后续帧/BARRIER）；这里不 Flush。
        return;
    }

    Accept(seq, std::move(owned), false);
    FlushPending();
}

void UnreliableChannel::Accept(std::uint32_t seq, std::vector<std::uint8_t> payload,
                               bool from_pending) {
    if (!SeqGreater(seq, m_applied_seq)) {
        ++m_stats.stale_dropped;
        return;
    }
    if (from_pending) {
        // 因果等待已经提供了「等」；再进乱序缓存会二次延迟，且可能与
        // 已释放的更晚 seq 冲突。直接交付，并作废缓存里所有更旧的项。
        auto cutoff = m_reorder.lower_bound(seq);
        for (auto it = m_reorder.begin(); it != cutoff; ++it) {
            ++m_stats.reorder_stale;
        }
        m_reorder.erase(m_reorder.begin(), cutoff);
        m_gap_active = false;
        DeliverFrame(seq, std::move(payload));
        AdvanceBuffered();
        return;
    }

    if (!SeqGreater(seq, m_applied_seq + 1)) {
        // 恰好是下一个期望 seq：立即交付并冲刷连续段。
        DeliverFrame(seq, std::move(payload));
        AdvanceBuffered();
        return;
    }

    if (m_config.reorder_window == 0) {
        // 关闭乱序缓存：跳过缺口直接交付（旧 DropStale 语义）。
        DeliverFrame(seq, std::move(payload));
        m_gap_active = false;
        return;
    }

    if (m_reorder.size() >= m_config.reorder_window) {
        // 缓存满：先丢弃最老缺口，给新帧腾位置。跳过数量计入可观测统计。
        SkipGap();
    }
    if (m_reorder.count(seq) != 0) {
        // 同一 seq 的重复副本（UDP 重复）：缓存里已有更新语义的副本，丢弃。
        ++m_stats.reorder_stale;
        m_stats.reorder_pending = m_reorder.size();
        return;
    }
    Buffered entry;
    entry.payload = std::move(payload);
    entry.arrival_ms = NowMs();
    const std::uint64_t arrival_ms = entry.arrival_ms;
    m_reorder.emplace(seq, std::move(entry));
    ++m_stats.reorder_buffered;
    if (!m_gap_active) {
        m_gap_active = true;
        m_gap_since_ms = arrival_ms;
    }
    AdvanceBuffered();
}

bool UnreliableChannel::AdvanceBuffered() {
    bool delivered = false;
    for (;;) {
        if (m_reorder.empty()) {
            m_gap_active = false;
            break;
        }
        auto it = m_reorder.begin();
        const std::uint32_t seq = it->first;
        if (SeqGreater(seq, m_applied_seq) && !SeqGreater(seq, m_applied_seq + 1)) {
            // 与 applied_seq 连续：按序交付，继续看下一项。
            std::vector<std::uint8_t> payload = std::move(it->second.payload);
            m_reorder.erase(it);
            ++m_stats.reorder_released;
            m_gap_active = false;
            DeliverFrame(seq, std::move(payload));
            delivered = true;
            continue;
        }
        if (SeqGreater(seq, m_applied_seq + 1)) {
            // 仍有缺口：记录等待起点（缺口后最早缓存帧的到达时刻）。
            if (!m_gap_active) {
                m_gap_active = true;
                m_gap_since_ms = it->second.arrival_ms;
            }
        } else {
            // 已被 applied_seq 越过（pending 直接交付/屏障）：永久作废。
            ++m_stats.reorder_stale;
            m_reorder.erase(it);
            continue;
        }
        break;
    }
    m_stats.reorder_pending = m_reorder.size();
    return delivered;
}

void UnreliableChannel::SkipGap() {
    if (m_reorder.empty()) {
        m_gap_active = false;
        return;
    }
    auto it = m_reorder.begin();
    const std::uint32_t seq = it->first;
    std::vector<std::uint8_t> payload = std::move(it->second.payload);
    m_reorder.erase(it);
    m_gap_active = false;
    ++m_stats.reorder_skipped;
    DeliverFrame(seq, std::move(payload));
    m_stats.reorder_pending = m_reorder.size();
}

void UnreliableChannel::DeliverFrame(std::uint32_t seq, std::vector<std::uint8_t> payload) {
    if (!SeqGreater(seq, m_applied_seq)) {
        ++m_stats.stale_dropped;
        return;
    }
    m_applied_seq = seq;
    m_stats.applied_seq = seq;
    if (m_relation != nullptr) {
        m_relation->AdvanceUnreliable(seq);
    }
    ++m_stats.messages_delivered;
    if (m_deliver) {
        m_deliver(seq, payload.data(), payload.size());
    }
}

std::uint64_t UnreliableChannel::NextTimerDeadlineMs() const noexcept {
    if (!m_gap_active || m_reorder.empty()) {
        return 0;
    }
    return m_gap_since_ms +
           static_cast<std::uint64_t>(m_config.reorder_timeout_ms == 0 ? 1
                                                                       : m_config.reorder_timeout_ms);
}

void UnreliableChannel::OnTimer(std::uint64_t now_ms) {
    if (m_reorder.empty()) {
        m_gap_active = false;
        return;
    }
    bool delivered = false;
    for (;;) {
        delivered = AdvanceBuffered() || delivered;
        if (m_reorder.empty()) {
            m_gap_active = false;
            break;
        }
        auto it = m_reorder.begin();
        if (!m_gap_active) {
            m_gap_active = true;
            m_gap_since_ms = it->second.arrival_ms;
        }
        if (now_ms < m_gap_since_ms ||
            now_ms - m_gap_since_ms < m_config.reorder_timeout_ms) {
            break;
        }
        // 缺口等待超时：跳过它交付缓存最小 seq，避免实时流被永久阻塞。
        SkipGap();
        delivered = true;
    }
    // 交付推进了不可靠水位：挂起的因果依赖可能已满足，立即尝试释放。
    if (delivered) {
        FlushPending();
    }
}

void UnreliableChannel::FlushPending() {
    if (m_relation != nullptr) {
        m_relation->Flush();
    }
}

void UnreliableChannel::OnBarrier(std::uint32_t barrier_seq) noexcept {
    if (SeqGreater(barrier_seq, m_applied_seq)) {
        m_applied_seq = barrier_seq;
        m_stats.applied_seq = barrier_seq;
    }
    // 屏障之前的缓存项已被永久作废，不能再交给上层。
    while (!m_reorder.empty() && !SeqGreater(m_reorder.begin()->first, m_applied_seq)) {
        ++m_stats.reorder_stale;
        m_reorder.erase(m_reorder.begin());
    }
    if (m_reorder.empty()) {
        m_gap_active = false;
    }
    m_stats.reorder_pending = m_reorder.size();
}

// ---------------------------------------------------------------------------
// VideoChannel
// ---------------------------------------------------------------------------

VideoChannel::VideoChannel(FrameSink sink, DeliverFn deliver)
    : VideoChannel(std::move(sink), std::move(deliver), Config{}) {}

VideoChannel::VideoChannel(FrameSink sink, DeliverFn deliver, Config config)
    : m_sink(std::move(sink)), m_deliver(std::move(deliver)), m_config(config) {
    // FEC 只支持 2..8 的分组；其余值（含 1）一律视为关闭，避免
    // 生成“1 片数据 + 1 片校验”这种纯复制、无恢复价值的行为。
    if (m_config.fec_group_size < 2 ||
        m_config.fec_group_size > static_cast<std::uint16_t>(kMaxFecGroupSize)) {
        m_config.fec_group_size = 0;
    }
}

bool VideoChannel::SendFrame(std::uint32_t frame_id, bool key, const std::uint8_t* data,
                             std::size_t bytes) {
    if (bytes > 0 && data == nullptr) {
        return false;
    }
    const std::size_t frag_count = bytes == 0 ? 1 : (bytes + kFragmentBytes - 1) / kFragmentBytes;
    if (frag_count > kMaxFragments) {
        return false;
    }
    ++m_stats.frames_sent;

    for (std::size_t index = 0; index < frag_count; ++index) {
        const std::size_t offset = index * kFragmentBytes;
        const std::size_t chunk = bytes == 0 ? 0 : std::min(kFragmentBytes, bytes - offset);
        VideoFragmentHeader video_header;
        video_header.frame_id = frame_id;
        video_header.frag_index = static_cast<std::uint16_t>(index);
        video_header.frag_count = static_cast<std::uint16_t>(frag_count);
        std::vector<std::uint8_t> payload(kVideoHeaderBytes + chunk);
        EncodeVideoHeader(video_header, payload.data());
        if (chunk > 0) {
            std::memcpy(payload.data() + kVideoHeaderBytes, data + offset, chunk);
        }

        FrameHeader header;
        header.type = FrameType::kVideo;
        header.channel = kChannelVideo;
        header.flags = key ? kFlagKey : 0;
        header.seq = m_next_tx_seq++;
        if (m_next_tx_seq == 0) {
            m_next_tx_seq = 1;
        }
        const std::vector<std::uint8_t> frame =
            BuildFrame(header, nullptr, payload.data(), payload.size());
        if (frame.empty() || !m_sink || !m_sink(frame.data(), frame.size())) {
            ++m_stats.fragments_send_failed;
        } else {
            ++m_stats.fragments_sent;
        }
    }

    if (m_config.fec_group_size >= 2) {
        for (std::size_t start = 0; start < frag_count; start += m_config.fec_group_size) {
            const std::size_t count =
                std::min<std::size_t>(m_config.fec_group_size, frag_count - start);
            if (count < 2) {
                // 单片的组没有恢复价值（校验片等于数据本身）。
                continue;
            }
            (void)SendFecParity(frame_id, key, m_config.fec_group_size,
                                static_cast<std::size_t>(frag_count), data, bytes,
                                static_cast<std::uint16_t>(start));
        }
    }
    return true;
}

bool VideoChannel::SendFecParity(std::uint32_t frame_id, bool key, std::uint16_t group_size,
                                 std::size_t frag_count, const std::uint8_t* data,
                                 std::size_t bytes, std::uint16_t group_start) {
    const std::size_t count =
        std::min<std::size_t>(group_size, frag_count - static_cast<std::size_t>(group_start));
    if (count < 2 || count > kMaxFecGroupSize) {
        return false;
    }
    std::vector<std::uint16_t> lengths(count, 0);
    std::uint16_t max_len = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t offset =
            (static_cast<std::size_t>(group_start) + i) * kFragmentBytes;
        const std::size_t length = bytes == 0 ? 0 : std::min(kFragmentBytes, bytes - offset);
        lengths[i] = static_cast<std::uint16_t>(length);
        max_len = std::max(max_len, lengths[i]);
    }

    std::vector<std::uint8_t> parity(max_len, 0);
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t offset =
            (static_cast<std::size_t>(group_start) + i) * kFragmentBytes;
        for (std::uint16_t j = 0; j < lengths[i]; ++j) {
            parity[j] = static_cast<std::uint8_t>(parity[j] ^ data[offset + j]);
        }
    }

    // 载荷：8B 视频子头 + 2B group_start + 2B group_count + 2B max_len
    //      + count×2B 原始长度 + max_len 字节 XOR 校验。
    // 校验片的 frag_index 固定为 group_size（题目约定 frag_idx=N）；
    // 多组时由 group_start 区分。frag_count 仍是数据片总数。
    const std::size_t payload_bytes =
        kVideoHeaderBytes + kFecExtensionBytes + count * 2 + max_len;
    std::vector<std::uint8_t> payload(payload_bytes, 0);
    VideoFragmentHeader video_header;
    video_header.frame_id = frame_id;
    video_header.frag_index = group_size;
    video_header.frag_count = static_cast<std::uint16_t>(frag_count);
    EncodeVideoHeader(video_header, payload.data());
    WriteU16BE(payload.data() + kVideoHeaderBytes, group_start);
    WriteU16BE(payload.data() + kVideoHeaderBytes + 2, static_cast<std::uint16_t>(count));
    WriteU16BE(payload.data() + kVideoHeaderBytes + 4, max_len);
    std::size_t cursor = kVideoHeaderBytes + kFecExtensionBytes;
    for (std::size_t i = 0; i < count; ++i) {
        WriteU16BE(payload.data() + cursor, lengths[i]);
        cursor += 2;
    }
    if (max_len > 0) {
        std::memcpy(payload.data() + cursor, parity.data(), max_len);
    }

    FrameHeader header;
    header.type = FrameType::kVideo;
    header.channel = kChannelVideo;
    header.flags = static_cast<std::uint8_t>(kFlagFec | (key ? kFlagKey : 0));
    header.seq = m_next_tx_seq++;
    if (m_next_tx_seq == 0) {
        m_next_tx_seq = 1;
    }
    const std::vector<std::uint8_t> frame =
        BuildFrame(header, nullptr, payload.data(), payload.size());
    if (frame.empty() || !m_sink || !m_sink(frame.data(), frame.size())) {
        ++m_stats.fec_parity_send_failed;
        return false;
    }
    ++m_stats.fec_parity_sent;
    return true;
}

void VideoChannel::OnFrame(const FrameHeader& header, const std::uint8_t* payload,
                           std::size_t bytes) {
    if (header.channel != kChannelVideo) {
        ++m_stats.fragments_invalid;
        return;
    }
    if ((header.flags & kFlagFec) != 0) {
        OnFecParity(header, payload, bytes);
        return;
    }
    VideoFragmentHeader video_header;
    if (!DecodeVideoHeader(payload, bytes, &video_header)) {
        ++m_stats.fragments_invalid;
        return;
    }
    if (video_header.frag_count == 0 || video_header.frag_count > kMaxFragments ||
        video_header.frag_index >= video_header.frag_count) {
        ++m_stats.fragments_invalid;
        return;
    }
    const std::size_t frag_bytes = bytes - kVideoHeaderBytes;
    const bool is_last = (video_header.frag_index + 1) == video_header.frag_count;
    if (frag_bytes > kFragmentBytes) {
        ++m_stats.fragments_invalid;
        return;
    }
    // 非末片必须是满片，否则重组偏移会错位；末片允许 0..1200。
    if (!is_last && frag_bytes != kFragmentBytes) {
        ++m_stats.fragments_invalid;
        return;
    }
    if (!SeqGreater(video_header.frame_id, m_delivered_frame_id)) {
        ++m_stats.fragments_stale;
        return;
    }

    auto it = m_active.find(video_header.frame_id);
    if (it == m_active.end()) {
        if (!SeqGreater(video_header.frame_id, m_max_active_frame_id)) {
            // 比当前最大重组帧还旧：丢弃，避免丢包后旧帧一直占着重组缓冲。
            ++m_stats.fragments_stale;
            return;
        }
        if (m_active.size() >= kMaxReassembly) {
            DropReassembly(m_active.begin());
        }
        Reassembly reassembly;
        reassembly.frag_count = video_header.frag_count;
        reassembly.last_update_ms = NowMs();
        // data 按需增长；received 是内联数组，默认构造已清零。
        it = m_active.emplace(video_header.frame_id, std::move(reassembly)).first;
        m_max_active_frame_id = video_header.frame_id;
    }

    Reassembly& reassembly = it->second;
    if (reassembly.frag_count != video_header.frag_count) {
        ++m_stats.fragments_invalid;
        return;
    }
    if ((header.flags & kFlagKey) != 0) {
        reassembly.key = true;
    }
    if (reassembly.received[video_header.frag_index] != 0) {
        ++m_stats.fragments_duplicate;
        reassembly.last_update_ms = NowMs();
        return;
    }
    reassembly.received[video_header.frag_index] = 1;
    ++reassembly.received_count;
    const std::size_t write_offset =
        static_cast<std::size_t>(video_header.frag_index) * kFragmentBytes;
    if (frag_bytes > 0) {
        EnsureReassemblyBytes(&reassembly.data, write_offset + frag_bytes);
        std::memcpy(reassembly.data.data() + write_offset, payload + kVideoHeaderBytes, frag_bytes);
    }
    if (is_last) {
        reassembly.last_fragment_bytes = static_cast<std::uint16_t>(frag_bytes);
    }
    reassembly.last_update_ms = NowMs();

    // 数据片迟到时也要重试恢复：校验片可能先于缺失的数据片到达。
    (void)TryRecover(video_header.frame_id, reassembly);
    if (reassembly.received_count == reassembly.frag_count) {
        DeliverFrame(video_header.frame_id, reassembly);
    }
}

void VideoChannel::OnFecParity(const FrameHeader& header, const std::uint8_t* payload,
                               std::size_t bytes) {
    VideoFragmentHeader video_header;
    if (!DecodeVideoHeader(payload, bytes, &video_header) ||
        bytes < kVideoHeaderBytes + kFecExtensionBytes) {
        ++m_stats.fragments_invalid;
        return;
    }
    const std::uint16_t group_start =
        ReadU16BE(payload + kVideoHeaderBytes);
    const std::uint16_t group_count =
        ReadU16BE(payload + kVideoHeaderBytes + 2);
    const std::uint16_t max_len =
        ReadU16BE(payload + kVideoHeaderBytes + 4);
    if (video_header.frag_count == 0 || video_header.frag_count > kMaxFragments ||
        group_count < 2 || group_count > kMaxFecGroupSize || max_len > kFragmentBytes ||
        static_cast<std::size_t>(group_start) + group_count > video_header.frag_count) {
        ++m_stats.fragments_invalid;
        return;
    }
    const std::size_t lengths_bytes = static_cast<std::size_t>(group_count) * 2;
    if (bytes < kVideoHeaderBytes + kFecExtensionBytes + lengths_bytes + max_len) {
        ++m_stats.fragments_invalid;
        return;
    }
    if (!SeqGreater(video_header.frame_id, m_delivered_frame_id)) {
        ++m_stats.fragments_stale;
        return;
    }

    auto it = m_active.find(video_header.frame_id);
    if (it == m_active.end()) {
        if (!SeqGreater(video_header.frame_id, m_max_active_frame_id)) {
            ++m_stats.fragments_stale;
            return;
        }
        if (m_active.size() >= kMaxReassembly) {
            DropReassembly(m_active.begin());
        }
        Reassembly reassembly;
        reassembly.frag_count = video_header.frag_count;
        reassembly.last_update_ms = NowMs();
        // 与 OnFrame 相同：data 按需增长，received 内联清零。
        it = m_active.emplace(video_header.frame_id, std::move(reassembly)).first;
        m_max_active_frame_id = video_header.frame_id;
    }
    Reassembly& reassembly = it->second;
    if (reassembly.frag_count != video_header.frag_count) {
        ++m_stats.fragments_invalid;
        return;
    }
    if ((header.flags & kFlagKey) != 0) {
        reassembly.key = true;
    }
    FecBlock block;
    block.group_start = group_start;
    block.group_count = group_count;
    block.max_len = max_len;
    block.lengths.resize(group_count);
    std::size_t cursor = kVideoHeaderBytes + kFecExtensionBytes;
    for (std::size_t i = 0; i < group_count; ++i) {
        const std::uint16_t length = ReadU16BE(payload + cursor);
        cursor += 2;
        if (length > kFragmentBytes) {
            ++m_stats.fragments_invalid;
            return;
        }
        // 非末片必须是满片；否则恢复出的重组偏移会错位。
        const std::size_t absolute = static_cast<std::size_t>(group_start) + i;
        if (absolute + 1 < video_header.frag_count && length != kFragmentBytes) {
            ++m_stats.fragments_invalid;
            return;
        }
        block.lengths[i] = length;
    }
    block.parity.assign(payload + cursor, payload + cursor + max_len);
    reassembly.last_update_ms = NowMs();
    m_fec[video_header.frame_id][group_start] = std::move(block);
    ++m_stats.fec_parity_received;

    (void)TryRecover(video_header.frame_id, reassembly);
    if (reassembly.received_count == reassembly.frag_count) {
        DeliverFrame(video_header.frame_id, reassembly);
    }
}

bool VideoChannel::TryRecover(std::uint32_t frame_id, Reassembly& reassembly) {
    auto fec_it = m_fec.find(frame_id);
    if (fec_it == m_fec.end()) {
        return false;
    }
    bool recovered_any = false;
    for (auto& entry : fec_it->second) {
        FecBlock& block = entry.second;
        if (block.group_count < 2 ||
            static_cast<std::size_t>(block.group_start) + block.group_count >
                reassembly.frag_count) {
            continue;
        }
        std::size_t missing = 0;
        std::size_t missing_index = 0;
        for (std::size_t i = 0; i < block.group_count; ++i) {
            const std::size_t index = static_cast<std::size_t>(block.group_start) + i;
            if (reassembly.received[index] == 0) {
                ++missing;
                missing_index = index;
            }
        }
        // 只有“恰好缺 1 片”才可解；缺 2 片及以上绝不能猜，直接保持
        // 未完成状态，最终由 OnTimer 丢弃整帧。
        if (missing != 1 || block.lengths.size() != block.group_count ||
            block.parity.size() != block.max_len) {
            continue;
        }
        const std::size_t relative = missing_index - block.group_start;
        const std::uint16_t missing_len = block.lengths[relative];
        // 从校验片开始，再异或其余数据片：结果就是缺失片的原始字节。
        std::vector<std::uint8_t> recovered = block.parity;
        recovered.resize(block.max_len, 0);
        for (std::size_t i = 0; i < block.group_count; ++i) {
            const std::size_t index = static_cast<std::size_t>(block.group_start) + i;
            if (index == missing_index) {
                continue;
            }
            const std::uint16_t length = block.lengths[i];
            if (length > block.max_len) {
                continue;
            }
            // 已收到的分片一定写过自己那一段；但校验头声明的长度可能比实际
            // 收到的长（损坏/恶意），读取前统一确保覆盖到 length，避免越界读。
            EnsureReassemblyBytes(&reassembly.data,
                                  static_cast<std::size_t>(index) * kFragmentBytes + length);
            const std::uint8_t* fragment =
                reassembly.data.data() + index * kFragmentBytes;
            for (std::uint16_t j = 0; j < length; ++j) {
                recovered[j] = static_cast<std::uint8_t>(recovered[j] ^ fragment[j]);
            }
        }
        if (missing_len > block.max_len) {
            continue;
        }
        if (missing_len > 0) {
            const std::size_t target_offset = missing_index * kFragmentBytes;
            EnsureReassemblyBytes(&reassembly.data, target_offset + missing_len);
            std::memcpy(reassembly.data.data() + target_offset, recovered.data(), missing_len);
        }
        reassembly.received[missing_index] = 1;
        ++reassembly.received_count;
        if (missing_index + 1 == reassembly.frag_count) {
            reassembly.last_fragment_bytes = missing_len;
        }
        ++m_stats.fec_recovered;
        recovered_any = true;
        if (reassembly.received_count == reassembly.frag_count) {
            break;
        }
    }
    return recovered_any;
}

void VideoChannel::DeliverFrame(std::uint32_t frame_id, Reassembly& reassembly) {
    const std::size_t total_bytes =
        static_cast<std::size_t>(reassembly.frag_count - 1) * kFragmentBytes +
        reassembly.last_fragment_bytes;
    std::vector<std::uint8_t> complete(
        reassembly.data.begin(),
        reassembly.data.begin() + static_cast<std::ptrdiff_t>(total_bytes));
    const bool key = reassembly.key;
    m_delivered_frame_id = frame_id;
    ++m_stats.frames_delivered;

    // 交付后清理所有 <= delivered 的重组项与 FEC 状态；回调里可能继续发
    // 新帧，所以先清状态再交付。
    for (auto active_it = m_active.begin(); active_it != m_active.end();) {
        if (!SeqGreater(active_it->first, m_delivered_frame_id)) {
            m_fec.erase(active_it->first);
            active_it = m_active.erase(active_it);
        } else {
            ++active_it;
        }
    }
    if (m_deliver) {
        m_deliver(frame_id, key, complete.data(), complete.size());
    }
}

void VideoChannel::OnTimer(std::uint64_t now_ms) {
    auto it = m_active.begin();
    while (it != m_active.end()) {
        if (now_ms >= it->second.last_update_ms &&
            now_ms - it->second.last_update_ms >= kReassemblyTimeoutMs) {
            m_fec.erase(it->first);
            it = m_active.erase(it);
            ++m_stats.frames_incomplete_dropped;
        } else {
            ++it;
        }
    }
}

std::uint64_t VideoChannel::NextTimerDeadlineMs() const noexcept {
    std::uint64_t next = 0;
    for (const auto& entry : m_active) {
        const std::uint64_t deadline = entry.second.last_update_ms + kReassemblyTimeoutMs;
        if (next == 0 || deadline < next) {
            next = deadline;
        }
    }
    return next;
}

void VideoChannel::DropReassembly(std::map<std::uint32_t, Reassembly>::iterator it) {
    if (it == m_active.end()) {
        return;
    }
    m_fec.erase(it->first);
    m_active.erase(it);
    ++m_stats.frames_incomplete_dropped;
}


// ---------------------------------------------------------------------------
// ReliableChannel: FEC 发送侧
// ---------------------------------------------------------------------------

void ReliableChannel::AppendFecSource(std::uint32_t seq, const std::uint8_t* payload,
                                      std::size_t bytes, bool fragmented) {
    if (!m_config.fec.enabled) {
        return;
    }
    const std::uint16_t data_shards = m_config.fec.data_shards;
    if (data_shards < 2 || m_config.fec.parity_shards < 1) {
        return;
    }
    if (fragmented) {
        // 分片帧不参与 FEC：恢复后无法判定分片标志，注入会破坏重组。
        // 当前组作废，这些帧仍由重传兜底。
        if (m_fec_send_group.filled > 0) {
            ++m_stats.fec_groups_skipped;
            m_fec_send_group = FecSendGroup();
        }
        return;
    }
    if (m_fec_send_group.filled == 0) {
        m_fec_send_group = FecSendGroup();
        m_fec_send_group.group_id = m_next_fec_group_id++;
        m_fec_send_group.base_seq = seq;
        m_fec_send_group.payloads.resize(data_shards);
        m_fec_send_group.lengths.assign(data_shards, 0);
        m_fec_send_group.usable = true;
    }
    const std::uint32_t offset = seq - m_fec_send_group.base_seq;
    if (offset >= data_shards) {
        // seq 不连续（回绕/跨组）：当前组作废，重新开组。
        m_fec_send_group.usable = false;
        FlushFecGroup();
        AppendFecSource(seq, payload, bytes, false);
        return;
    }
    if (bytes > 0xFFFFU) {
        m_fec_send_group.usable = false;
        FlushFecGroup();
        return;
    }
    m_fec_send_group.payloads[offset].assign(payload, payload + bytes);
    m_fec_send_group.lengths[offset] = static_cast<std::uint16_t>(bytes);
    m_fec_send_group.max_len = std::max(m_fec_send_group.max_len, bytes);
    ++m_fec_send_group.filled;

    if (m_fec_send_group.filled >= data_shards) {
        FlushFecGroup();
    }
}

void ReliableChannel::FlushFecGroup() {
    if (m_fec_send_group.filled == 0) {
        return;
    }
    const std::uint16_t data_shards = m_config.fec.data_shards;
    const std::uint16_t parity_shards = m_config.fec.parity_shards;
    const bool complete = m_fec_send_group.usable && m_fec_send_group.filled == data_shards;
    const std::size_t max_payload =
        FecEncoder::MaxPayloadFor(kMaxFramePayload, kFecHeaderBytes, data_shards);
    const bool fits = m_fec_send_group.max_len <= max_payload &&
                      m_fec_send_group.max_len <= m_config.fec.max_payload_bytes;
    if (!complete || !fits) {
        ++m_stats.fec_groups_skipped;
        m_fec_send_group = FecSendGroup();
        return;
    }

    FecEncoder encoder(m_config.fec.kind, data_shards, parity_shards);
    for (std::uint16_t i = 0; i < data_shards; ++i) {
        const std::vector<std::uint8_t>& payload = m_fec_send_group.payloads[i];
        if (!encoder.AddSource(i, payload.data(), payload.size())) {
            ++m_stats.fec_groups_skipped;
            m_fec_send_group = FecSendGroup();
            return;
        }
    }
    std::vector<FecShard> parity;
    std::size_t max_len = 0;
    if (!encoder.Encode(&parity, &max_len)) {
        ++m_stats.fec_groups_skipped;
        m_fec_send_group = FecSendGroup();
        return;
    }

    bool encoded = true;
    const std::size_t outbox_before = m_fec_outbox.size();
    for (std::uint16_t j = 0; j < parity_shards && encoded; ++j) {
        FecFrameHeader fec_header;
        fec_header.kind = static_cast<std::uint8_t>(m_config.fec.kind);
        fec_header.group_id = m_fec_send_group.group_id;
        fec_header.base_seq = m_fec_send_group.base_seq;
        fec_header.data_shards = data_shards;
        fec_header.parity_shards = parity_shards;
        fec_header.parity_index = j;
        fec_header.max_len = static_cast<std::uint16_t>(max_len);
        const std::vector<std::uint8_t> fec_payload = BuildFecPayload(
            fec_header, m_fec_send_group.lengths.data(), parity[j].data.data());
        if (fec_payload.empty()) {
            encoded = false;
            break;
        }
        FrameHeader header;
        header.type = FrameType::kFec;
        header.channel = m_channel_id;
        header.seq = m_fec_send_group.group_id;
        const std::vector<std::uint8_t> frame =
            BuildFrame(header, nullptr, fec_payload.data(), fec_payload.size());
        if (frame.empty()) {
            encoded = false;
            break;
        }
        m_fec_outbox.push_back(std::move(frame));
    }
    if (encoded) {
        ++m_stats.fec_groups_encoded;
    } else {
        ++m_stats.fec_groups_skipped;
        m_fec_outbox.resize(outbox_before);
    }
    m_fec_send_group = FecSendGroup();
}

void ReliableChannel::MaybeAdaptFec(std::uint64_t now_ms) {
    // step1: 默认路径（未开启或窗口未到）直接返回：不取快照、不改配置。
    if (!m_config.fec_adaptive || now_ms < m_fec_next_sample_ms) {
        return;
    }
    m_fec_next_sample_ms = now_ms + m_config.fec_window_ms;

    // step2: 用累计 acked/lost 的差分算本窗口的期望到达数。取累计值而
    //        不是快照里的窗口值，避免两个窗口边界不一致导致重复/漏计。
    const BandwidthStats snapshot = m_bandwidth.Snapshot(now_ms);
    const std::uint64_t acked_delta =
        snapshot.acked_packets >= m_fec_last_acked
            ? snapshot.acked_packets - m_fec_last_acked
            : 0;
    const std::uint64_t lost_delta = snapshot.lost_packets >= m_fec_last_lost
                                         ? snapshot.lost_packets - m_fec_last_lost
                                         : 0;
    m_fec_last_acked = snapshot.acked_packets;
    m_fec_last_lost = snapshot.lost_packets;

    // step3: 包数不足的窗口不喂控制器：20 包以下最小可分辨丢包率是 5%，
    //        统计噪声会直接变成冗余抖动（模块文档 §1.2）。
    const std::uint64_t expected = acked_delta + lost_delta;
    if (expected < m_config.fec_min_packets) {
        return;
    }

    // step4: 原始周期丢包率（丢包数 / 期望到达数）推进闭环。
    const double loss =
        static_cast<double>(lost_delta) / static_cast<double>(expected);
    m_fec_ctl.OnLossSample(loss);

    // step5: 换算校验分片数。XOR 编码器只允许 m=1（fec.cpp 构造时校验），
    //        必须传 max_parity=1，否则会写出越界配置让下一组编码失败。
    const std::uint16_t max_parity =
        m_config.fec.kind == FecKind::kXor ? 1 : 16;
    const std::uint16_t parity =
        m_fec_ctl.RecommendedParityShards(m_config.fec.data_shards, max_parity);
    if (parity == m_config.fec.parity_shards) {
        return;
    }
    m_config.fec.parity_shards = parity;
    // 已积累的未满组按旧配置继续没有意义（m=0 时 AppendFecSource 会直接
    // 早退，组会永久滞留），这里作废它，下一帧重新开组。
    if (m_fec_send_group.filled > 0) {
        ++m_stats.fec_groups_skipped;
        m_fec_send_group = FecSendGroup();
    }
}

void ReliableChannel::SendFecOutbox(std::uint64_t now_ms) {
    while (!m_fec_outbox.empty()) {
        const std::vector<std::uint8_t>& frame = m_fec_outbox.front();
        if (!m_sink || !m_sink(frame.data(), frame.size())) {
            ++m_stats.send_failures;
            break;
        }
        ++m_stats.fec_frames_sent;
        m_stats.fec_bytes_sent += frame.size();
        m_cc.OnSend(frame.size(), now_ms);
        m_fec_outbox.pop_front();
    }
}

// ---------------------------------------------------------------------------
// ReliableChannel: FEC 接收侧
// ---------------------------------------------------------------------------

void ReliableChannel::RememberFecPayload(std::uint32_t seq, const std::uint8_t* payload,
                                         std::size_t bytes) {
    if (!m_config.fec.enabled) {
        return;
    }
    m_fec_rx_payloads[seq].assign(payload, payload + bytes);
}

void ReliableChannel::MoveFecPayloadToHistory(std::uint32_t seq) {
    if (!m_config.fec.enabled) {
        return;
    }
    auto it = m_fec_rx_payloads.find(seq);
    if (it == m_fec_rx_payloads.end()) {
        return;
    }
    if (m_config.fec_delivered_history > 0) {
        m_fec_history[seq] = std::move(it->second);
        while (m_fec_history.size() > m_config.fec_delivered_history) {
            m_fec_history.erase(m_fec_history.begin());
        }
    }
    m_fec_rx_payloads.erase(it);
}

void ReliableChannel::OnFecFrame(const FrameHeader& header, const std::uint8_t* payload,
                                 std::size_t bytes) {
    if (header.channel != m_channel_id) {
        ++m_stats.invalid_frames;
        return;
    }
    if (!m_config.fec.enabled) {
        return;
    }
    FecPayloadView view;
    if (!ParseFecPayload(payload, bytes, &view)) {
        ++m_stats.invalid_frames;
        return;
    }
    const FecFrameHeader& fec_header = view.header;
    auto it = m_fec_rx_groups.find(fec_header.base_seq);
    if (it == m_fec_rx_groups.end()) {
        if (m_fec_rx_groups.size() >= m_config.fec_max_groups) {
            auto oldest = m_fec_rx_groups.begin();
            for (auto cur = m_fec_rx_groups.begin(); cur != m_fec_rx_groups.end(); ++cur) {
                if (cur->second.created_ms < oldest->second.created_ms) {
                    oldest = cur;
                }
            }
            m_fec_rx_groups.erase(oldest);
            ++m_stats.fec_groups_expired;
        }
        FecRecvGroup group;
        group.group_id = fec_header.group_id;
        group.base_seq = fec_header.base_seq;
        group.data_shards = fec_header.data_shards;
        group.parity_shards = fec_header.parity_shards;
        group.kind = fec_header.kind;
        group.max_len = fec_header.max_len;
        group.created_ms = Now();
        group.lengths.resize(fec_header.data_shards, 0);
        for (std::uint16_t i = 0; i < fec_header.data_shards; ++i) {
            group.lengths[i] = FecLengthAt(view, i);
        }
        group.parities.resize(fec_header.parity_shards);
        group.have_parity.assign(fec_header.parity_shards, false);
        it = m_fec_rx_groups.emplace(fec_header.base_seq, std::move(group)).first;
    }
    FecRecvGroup& group = it->second;
    if (group.data_shards != fec_header.data_shards ||
        group.parity_shards != fec_header.parity_shards || group.kind != fec_header.kind ||
        group.max_len != fec_header.max_len) {
        ++m_stats.invalid_frames;
        return;
    }
    if (fec_header.parity_index >= group.have_parity.size()) {
        ++m_stats.invalid_frames;
        return;
    }
    if (group.have_parity[fec_header.parity_index]) {
        ++m_stats.fec_duplicate_parity;
        return;
    }
    group.parities[fec_header.parity_index].assign(view.parity, view.parity + fec_header.max_len);
    group.have_parity[fec_header.parity_index] = true;

    (void)TryRecoverFec(fec_header.base_seq, Now());
}

bool ReliableChannel::TryRecoverFec(std::uint32_t base_seq, std::uint64_t now_ms) {
    auto group_it = m_fec_rx_groups.find(base_seq);
    if (group_it == m_fec_rx_groups.end()) {
        return false;
    }
    FecRecvGroup& group = group_it->second;
    const std::uint16_t data_shards = group.data_shards;
    if (data_shards < 2 || group.max_len == 0) {
        m_fec_rx_groups.erase(group_it);
        return false;
    }
    std::vector<bool> present(data_shards, false);
    std::vector<const std::vector<std::uint8_t>*> known(data_shards, nullptr);
    std::uint16_t missing = 0;
    for (std::uint16_t i = 0; i < data_shards; ++i) {
        const std::uint32_t seq = base_seq + i;
        auto rx_it = m_fec_rx_payloads.find(seq);
        if (rx_it != m_fec_rx_payloads.end()) {
            present[i] = true;
            known[i] = &rx_it->second;
            continue;
        }
        auto history_it = m_fec_history.find(seq);
        if (history_it != m_fec_history.end()) {
            present[i] = true;
            known[i] = &history_it->second;
            continue;
        }
        if (SeqGreater(m_next_rx_seq, seq)) {
            // 已交付且历史副本已淘汰：无法参与解码，放弃本组。
            m_fec_rx_groups.erase(group_it);
            ++m_stats.fec_recovery_failures;
            return false;
        }
        ++missing;
    }
    if (missing == 0) {
        m_fec_rx_groups.erase(group_it);
        return true;
    }
    std::uint16_t parity_count = 0;
    for (bool have : group.have_parity) {
        if (have) {
            ++parity_count;
        }
    }
    if (parity_count < missing) {
        return false;  // 继续等校验帧或迟到的数据帧
    }

    FecDecoder decoder(static_cast<FecKind>(group.kind), data_shards, group.parity_shards);
    if (!decoder.SetMaxLen(group.max_len)) {
        m_fec_rx_groups.erase(group_it);
        ++m_stats.fec_recovery_failures;
        return false;
    }
    for (std::uint16_t i = 0; i < data_shards; ++i) {
        if (!present[i]) {
            continue;
        }
        std::size_t bytes = known[i]->size();
        if (i < group.lengths.size()) {
            bytes = std::min<std::size_t>(bytes, group.lengths[i]);
        }
        if (!decoder.AddSource(i, known[i]->data(), bytes)) {
            m_fec_rx_groups.erase(group_it);
            ++m_stats.fec_recovery_failures;
            return false;
        }
    }
    for (std::uint16_t j = 0; j < group.parity_shards; ++j) {
        if (!group.have_parity[j]) {
            continue;
        }
        if (!decoder.AddParity(j, group.parities[j].data(), group.parities[j].size())) {
            m_fec_rx_groups.erase(group_it);
            ++m_stats.fec_recovery_failures;
            return false;
        }
    }
    std::vector<FecShard> recovered;
    std::string error;
    if (!decoder.Recover(&recovered, &error)) {
        m_fec_rx_groups.erase(group_it);
        ++m_stats.fec_recovery_failures;
        return false;
    }

    const std::vector<std::uint16_t> lengths = group.lengths;
    m_fec_rx_groups.erase(group_it);
    (void)now_ms;
    bool injected = false;
    for (const FecShard& shard : recovered) {
        if (shard.index >= data_shards) {
            continue;
        }
        const std::uint32_t seq = base_seq + shard.index;
        if (SeqGreater(m_next_rx_seq, seq) || m_rx_seen.count(seq) != 0) {
            continue;
        }
        std::size_t length = shard.data.size();
        if (shard.index < lengths.size()) {
            length = std::min<std::size_t>(length, lengths[shard.index]);
        }
        FrameHeader synthetic;
        synthetic.type = FrameType::kStream;
        synthetic.channel = m_channel_id;
        synthetic.flags = 0;
        synthetic.seq = seq;
        synthetic.dep_seq = 0;
        OnFrame(synthetic, shard.data.data(), length, nullptr);
        ++m_stats.fec_frames_recovered;
        injected = true;
    }
    if (injected) {
        m_pending_ack = true;
    }
    return true;
}

void ReliableChannel::PruneFecGroups(std::uint64_t now_ms) {
    if (!m_config.fec.enabled) {
        return;
    }
    for (auto it = m_fec_rx_groups.begin(); it != m_fec_rx_groups.end();) {
        if (now_ms >= it->second.created_ms &&
            now_ms - it->second.created_ms >= m_config.fec.group_timeout_ms) {
            const std::uint32_t base = it->second.base_seq;
            const std::uint16_t shards = it->second.data_shards;
            for (std::uint16_t i = 0; i < shards; ++i) {
                m_fec_rx_payloads.erase(base + i);
            }
            it = m_fec_rx_groups.erase(it);
            ++m_stats.fec_groups_expired;
        } else {
            ++it;
        }
    }
    const std::size_t limit =
        std::max<std::size_t>(static_cast<std::size_t>(m_config.fec.data_shards) * 4U, 64U);
    while (m_fec_rx_payloads.size() > limit) {
        m_fec_rx_payloads.erase(m_fec_rx_payloads.begin());
    }
}

}  // namespace go2cpp::bento
