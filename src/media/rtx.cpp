/**
 * @file rtx.cpp
 * @brief `rtx.hpp` 的实现：RFC 4585 Generic NACK、RFC 4588 RTX 封装、
 *        发送端重传缓存与接收端 NACK 生成器。
 *
 * @details 所有线格式的字节序都是网络序（大端）。本文件**不**复制 RTP 头解析：
 *          `RtpPacketView::Parse` / `EncodeFixedRtpHeader`（G1，`rtp_packet.hpp`）
 *          是唯一来源。NACK 的 PID/BLP 位序按 RFC 4585 §6.2.1：
 *          BLP 的 bit i 表示 `PID + i + 1`（16 位模运算，允许回绕）。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include "go2cpp/media/rtx.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <unordered_set>
#include <utility>

#include "go2cpp/media/rtp_packet.hpp"

namespace go2cpp::media {
namespace {

// ---------------------------------------------------------------------------
// 字节序辅助（RTCP/RTP 都是网络序）
// ---------------------------------------------------------------------------

std::uint16_t ReadU16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8U) |
                                      static_cast<std::uint16_t>(data[1]));
}

std::uint32_t ReadU32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) | static_cast<std::uint32_t>(data[3]);
}

void AppendU16(std::vector<std::uint8_t>* out, std::uint16_t value) {
    out->push_back(static_cast<std::uint8_t>(value >> 8U));
    out->push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void AppendU32(std::vector<std::uint8_t>* out, std::uint32_t value) {
    out->push_back(static_cast<std::uint8_t>(value >> 24U));
    out->push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    out->push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out->push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

// ---------------------------------------------------------------------------
// NACK：把丢失 seq 列表压成 PID + BLP
// ---------------------------------------------------------------------------

/// @brief 排序 + 去重；重复项会让 BLP 位被写两次，解析端会看到重复 seq。
std::vector<std::uint16_t> NormalizeSeqs(const std::vector<std::uint16_t>& input) {
    std::vector<std::uint16_t> seqs = input;
    std::sort(seqs.begin(), seqs.end());
    seqs.erase(std::unique(seqs.begin(), seqs.end()), seqs.end());
    return seqs;
}

/**
 * @brief 按 16 位循环顺序旋转：把 65535→0 的连续段拼在一起。
 *
 * @details 做法是找到相邻元素之间**最大**的循环间隔，从间隔之后开始排列。
 *          这样「65534, 65535, 0, 1」不会被拆成两个 FCI；排序后它们本来会
 *          变成「0, 1, 65534, 65535」，中间隔了 65532，需要旋转。
 */
std::vector<std::uint16_t> CyclicOrder(std::vector<std::uint16_t> seqs) {
    if (seqs.size() < 2U) {
        return seqs;
    }
    std::size_t best_index = seqs.size() - 1U;
    std::uint32_t best_gap = static_cast<std::uint32_t>(seqs.front()) + 65536U -
                             static_cast<std::uint32_t>(seqs.back());
    for (std::size_t i = 0; i + 1U < seqs.size(); ++i) {
        const std::uint32_t gap =
            static_cast<std::uint32_t>(seqs[i + 1U]) - static_cast<std::uint32_t>(seqs[i]);
        if (gap > best_gap) {
            best_gap = gap;
            best_index = i;
        }
    }
    const std::size_t start = (best_index + 1U) % seqs.size();
    std::rotate(seqs.begin(), seqs.begin() + static_cast<std::ptrdiff_t>(start), seqs.end());
    return seqs;
}

struct NackFci {
    std::uint16_t pid = 0;
    std::uint16_t blp = 0;
};

/// @brief 贪心分组：每个 FCI 覆盖 `pid` 与 `pid+1 .. pid+16`。
std::vector<NackFci> BuildFcis(const std::vector<std::uint16_t>& cyclic_seqs) {
    std::vector<NackFci> fcis;
    for (const std::uint16_t seq : cyclic_seqs) {
        if (fcis.empty()) {
            fcis.push_back(NackFci{seq, 0});
            continue;
        }
        const std::uint16_t delta = static_cast<std::uint16_t>(seq - fcis.back().pid);
        if (delta >= 1U && delta <= 16U) {
            const std::uint16_t mask =
                static_cast<std::uint16_t>(1U << static_cast<unsigned>(delta - 1U));
            if ((fcis.back().blp & mask) == 0U) {
                fcis.back().blp = static_cast<std::uint16_t>(fcis.back().blp | mask);
                continue;
            }
        }
        fcis.push_back(NackFci{seq, 0});
    }
    return fcis;
}

/// @brief length 字段是 16 位，FCI 数不能超过 `65533`（否则写不下）。
constexpr std::size_t kMaxEncodableFci = 65533U;

}  // namespace

std::vector<std::uint8_t> EncodeNack(const NackPacket& nack, std::size_t max_fci) {
    // step1: 排序去重 + 循环旋转（处理 65535→0 回绕）。
    std::vector<std::uint16_t> ordered = CyclicOrder(NormalizeSeqs(nack.lost_seqs));
    // step2: PID + BLP 贪心分组；每个 FCI 最多 17 个 seq。
    std::vector<NackFci> fcis = BuildFcis(ordered);
    // step3: 截断到调用方预算与协议上限，保证 length 字段可写。
    const std::size_t limit = max_fci == 0 ? kMaxEncodableFci : std::min(max_fci, kMaxEncodableFci);
    if (fcis.size() > limit) {
        fcis.resize(limit);
    }

    const std::size_t total_bytes = kNackHeaderBytes + fcis.size() * kNackFciBytes;
    std::vector<std::uint8_t> out;
    out.reserve(total_bytes);
    // step4: RTCP 公共头：V=2、P=0、FMT=1、PT=205、length=(总字节/4)-1。
    out.push_back(static_cast<std::uint8_t>((RtpPacketView::kVersion << 6U) | kNackFmt));
    out.push_back(kNackPayloadType);
    AppendU16(&out, static_cast<std::uint16_t>(total_bytes / 4U - 1U));
    AppendU32(&out, nack.sender_ssrc);
    AppendU32(&out, nack.media_ssrc);
    for (const NackFci& fci : fcis) {
        AppendU16(&out, fci.pid);
        AppendU16(&out, fci.blp);
    }
    return out;
}

bool ParseNack(const std::uint8_t* data, std::size_t bytes, NackPacket* out) noexcept {
    // step1: 最小长度、版本、PT、FMT。
    if (data == nullptr || out == nullptr || bytes < kNackHeaderBytes) {
        return false;
    }
    if ((data[0] >> 6U) != RtpPacketView::kVersion) {
        return false;
    }
    if ((data[0] & 0x1FU) != kNackFmt) {
        return false;
    }
    if (data[1] != kNackPayloadType) {
        return false;
    }
    // step2: length 字段 = (length+1)*4 字节；要求调用方给的缓冲足够，
    // 且 FCI 段是 4 的倍数（RFC 4585 §6.2.1）。
    const std::size_t declared_words = (static_cast<std::size_t>(data[2]) << 8U) |
                                       static_cast<std::size_t>(data[3]);
    const std::size_t total_bytes = (declared_words + 1U) * 4U;
    if (total_bytes < kNackHeaderBytes || bytes < total_bytes) {
        return false;
    }
    const std::size_t fci_bytes = total_bytes - kNackHeaderBytes;
    if (fci_bytes % kNackFciBytes != 0U) {
        return false;
    }
    // step3: 两个 SSRC。
    NackPacket parsed;
    parsed.sender_ssrc = ReadU32(data + 4U);
    parsed.media_ssrc = ReadU32(data + 8U);
    // step4: 展开 PID + BLP（16 位回绕由 uint16 加法自然完成）。
    const std::size_t fci_count = fci_bytes / kNackFciBytes;
    parsed.lost_seqs.reserve(fci_count * 2U);
    for (std::size_t i = 0; i < fci_count; ++i) {
        const std::uint8_t* fci = data + kNackHeaderBytes + i * kNackFciBytes;
        const std::uint16_t pid = ReadU16(fci);
        const std::uint16_t blp = ReadU16(fci + 2U);
        parsed.lost_seqs.push_back(pid);
        for (std::uint8_t bit = 0; bit < 16U; ++bit) {
            const std::uint16_t mask = static_cast<std::uint16_t>(1U << bit);
            if ((blp & mask) != 0U) {
                parsed.lost_seqs.push_back(static_cast<std::uint16_t>(pid + bit + 1U));
            }
        }
    }
    *out = std::move(parsed);
    return true;
}

// ---------------------------------------------------------------------------
// RTX
// ---------------------------------------------------------------------------

RtxPacket MakeRtxPacket(const std::vector<std::uint8_t>& original, std::uint32_t rtx_ssrc,
                        std::uint16_t rtx_seq, std::uint8_t rtx_payload_type) {
    RtxPacket packet;
    // step1: 原始包必须是合法 RTP；osn/marker/timestamp 都从原始头取。
    RtpPacketView inner;
    if (original.empty() || !RtpPacketView::Parse(original.data(), original.size(), &inner)) {
        return packet;
    }
    // step2: 外层字段；PT 只保留 7 位（RTP 头的 PT 字段宽度）。
    packet.rtx_ssrc = rtx_ssrc;
    packet.rtx_seq = rtx_seq;
    packet.payload_type = static_cast<std::uint8_t>(rtx_payload_type & 0x7FU);
    packet.marker = inner.marker;
    packet.osn = inner.sequence;
    packet.original = original;
    return packet;
}

std::vector<std::uint8_t> EncodeRtxPacket(const RtxPacket& packet) {
    if (packet.original.empty()) {
        return {};
    }
    RtpPacketView inner;
    if (!RtpPacketView::Parse(packet.original.data(), packet.original.size(), &inner)) {
        return {};
    }
    // OSN 必须与内嵌原包 seq 一致；不一致说明调用方手工填错，拒绝而不是发错包。
    if (inner.sequence != packet.osn) {
        return {};
    }

    std::vector<std::uint8_t> out(kRtxHeaderBytes + kRtxOsnBytes + packet.original.size());
    RtpPacketView header;
    header.version = RtpPacketView::kVersion;
    header.marker = packet.marker;
    header.payload_type = static_cast<std::uint8_t>(packet.payload_type & 0x7FU);
    header.sequence = packet.rtx_seq;
    header.timestamp = inner.timestamp;  // 同一帧的 RTX 包时间戳与原包一致。
    header.ssrc = packet.rtx_ssrc;
    EncodeFixedRtpHeader(header, out.data());
    out[kRtxHeaderBytes] = static_cast<std::uint8_t>(packet.osn >> 8U);
    out[kRtxHeaderBytes + 1U] = static_cast<std::uint8_t>(packet.osn & 0xFFU);
    std::memcpy(out.data() + kRtxHeaderBytes + kRtxOsnBytes, packet.original.data(),
                packet.original.size());
    return out;
}

bool ParseRtxPacket(const std::uint8_t* data, std::size_t bytes, RtxPacket* out) noexcept {
    if (data == nullptr || out == nullptr) {
        return false;
    }
    RtpPacketView outer;
    if (!RtpPacketView::Parse(data, bytes, &outer)) {
        return false;
    }
    // 载荷至少要有 OSN（2B）+ 一个最小 RTP 头（12B）。
    constexpr std::int32_t kMinPayload =
        static_cast<std::int32_t>(kRtxOsnBytes + RtpPacketView::kFixedHeaderBytes);
    if (outer.payload_bytes < kMinPayload) {
        return false;
    }
    const std::size_t payload_offset = outer.payload_offset;
    const std::uint16_t osn = ReadU16(data + payload_offset);
    const std::size_t inner_bytes = static_cast<std::size_t>(outer.payload_bytes) - kRtxOsnBytes;
    RtpPacketView inner;
    if (!RtpPacketView::Parse(data + payload_offset + kRtxOsnBytes, inner_bytes, &inner)) {
        return false;
    }
    // 一致性校验：只信 OSN 会让损坏包带错序号进重排；只信内嵌 seq 则无法发现对端
    // 实现错误。两者必须相等（RFC 4588 §4 的 OSN 就是原包的 seq）。
    if (inner.sequence != osn) {
        return false;
    }

    RtxPacket parsed;
    parsed.rtx_ssrc = outer.ssrc;
    parsed.rtx_seq = outer.sequence;
    parsed.payload_type = outer.payload_type;
    parsed.marker = outer.marker;
    parsed.osn = osn;
    parsed.original.assign(data + payload_offset + kRtxOsnBytes,
                           data + payload_offset + kRtxOsnBytes + inner_bytes);
    *out = std::move(parsed);
    return true;
}

// ---------------------------------------------------------------------------
// RtxCache
// ---------------------------------------------------------------------------

RtxCache::RtxCache(RtxCacheConfig config)
    : config_(config), next_rtx_seq_(config.first_rtx_seq) {}

bool RtxCache::Expired(const Entry& entry, std::uint64_t now_ms) const noexcept {
    if (config_.max_age_ms == 0U) {
        return false;  // 0 = 不老化，只受容量限制。
    }
    return now_ms >= entry.stored_ms && now_ms - entry.stored_ms > config_.max_age_ms;
}

void RtxCache::PruneExpired(std::uint64_t now_ms) {
    while (!order_.empty() && Expired(order_.front(), now_ms)) {
        index_.erase(order_.front().seq);
        order_.pop_front();
    }
}

void RtxCache::TrimToCapacity() {
    while (order_.size() > config_.capacity) {
        index_.erase(order_.front().seq);
        order_.pop_front();
    }
}

bool RtxCache::Store(const std::uint8_t* packet, std::size_t bytes, std::uint64_t now_ms) {
    if (packet == nullptr || bytes < RtpPacketView::kFixedHeaderBytes || config_.capacity == 0U) {
        return false;
    }
    RtpPacketView view;
    if (!RtpPacketView::Parse(packet, bytes, &view)) {
        return false;
    }
    PruneExpired(now_ms);
    // 同一 seq 覆盖：先摘掉旧条目，避免重复占容量与产生两条插入顺序。
    const auto existing = index_.find(view.sequence);
    if (existing != index_.end()) {
        order_.erase(existing->second);
        index_.erase(existing);
    }
    order_.push_back(Entry{view.sequence, std::vector<std::uint8_t>(packet, packet + bytes), now_ms});
    index_[view.sequence] = std::prev(order_.end());
    TrimToCapacity();
    return true;
}

std::vector<RtxPacket> RtxCache::OnNack(const std::vector<std::uint16_t>& seqs,
                                        std::uint64_t now_ms) {
    std::vector<RtxPacket> out;
    PruneExpired(now_ms);
    std::unordered_set<std::uint16_t> seen;
    seen.reserve(seqs.size());
    for (const std::uint16_t seq : seqs) {
        // 同一个 seq 在一个 NACK 里出现多次时只重传一次。
        if (!seen.insert(seq).second) {
            continue;
        }
        const auto it = index_.find(seq);
        if (it == index_.end() || Expired(*it->second, now_ms)) {
            continue;  // 未命中或已老化：跳过，不分配 RTX 序号。
        }
        RtxPacket packet = MakeRtxPacket(it->second->packet, config_.rtx_ssrc, next_rtx_seq_,
                                         config_.rtx_payload_type);
        if (packet.original.empty()) {
            continue;
        }
        next_rtx_seq_ = static_cast<std::uint16_t>(next_rtx_seq_ + 1U);
        out.push_back(std::move(packet));
    }
    return out;
}

bool RtxCache::Has(std::uint16_t seq, std::uint64_t now_ms) const noexcept {
    const auto it = index_.find(seq);
    return it != index_.end() && !Expired(*it->second, now_ms);
}

std::size_t RtxCache::size() const noexcept {
    return order_.size();
}

std::size_t RtxCache::capacity() const noexcept {
    return config_.capacity;
}

void RtxCache::Clear() noexcept {
    order_.clear();
    index_.clear();
}

// ---------------------------------------------------------------------------
// NackGenerator
// ---------------------------------------------------------------------------

NackGenerator::NackGenerator(NackGeneratorConfig config) : config_(config) {}

std::int64_t NackGenerator::Extend(std::uint16_t seq) const noexcept {
    // 以最新扩展序号的低 16 位为参考，取最近的 16 位差值（[-32768, 32767]）。
    const std::uint16_t reference = static_cast<std::uint16_t>(newest_ext_);
    std::int32_t delta = static_cast<std::int32_t>(seq) - static_cast<std::int32_t>(reference);
    if (delta < -32768) {
        delta += 65536;
    } else if (delta > 32767) {
        delta -= 65536;
    }
    return static_cast<std::int64_t>(newest_ext_) + static_cast<std::int64_t>(delta);
}

void NackGenerator::TrimMissing() {
    if (config_.max_missing == 0U) {
        missing_.clear();
        return;
    }
    while (missing_.size() > config_.max_missing) {
        missing_.erase(missing_.begin());  // map 按扩展序号有序 → 头部就是最旧缺口。
    }
}

std::vector<std::uint16_t> NackGenerator::OnPacket(std::uint16_t seq, std::uint64_t now_ms) {
    std::vector<std::uint16_t> requests;
    // step1: 首包只建立基准（还不知道前面的 seq 是否「丢失」）。
    if (!started_) {
        started_ = true;
        newest_ext_ = seq;
        return requests;
    }
    const std::int64_t ext = Extend(seq);
    if (ext < 0) {
        return requests;  // 比基准还早 32768 以上，视为过老包，忽略。
    }
    const std::uint64_t ext_u = static_cast<std::uint64_t>(ext);

    if (ext_u > newest_ext_) {
        // step2: 新缺口 = (newest_ext_, ext) 之间所有未到达的 seq。
        //        后续包已经到了，说明这些缺口不是乱序而是丢失 → 立即请求。
        const std::uint64_t first = newest_ext_ + 1U;
        const std::uint64_t last = ext_u - 1U;
        if (config_.max_missing != 0U && last >= first) {
            const std::uint64_t count = last - first + 1U;
            std::uint64_t start = first;
            if (count > config_.max_missing) {
                // 缺口大到超出缺失表上限：只跟踪最近的 max_missing 个。
                start = last + 1U - config_.max_missing;
            }
            for (std::uint64_t missing_seq = start; missing_seq <= last; ++missing_seq) {
                const auto inserted = missing_.try_emplace(missing_seq);
                if (inserted.second) {
                    inserted.first->second.last_request_ms = now_ms;
                    inserted.first->second.retries = 1U;
                    requests.push_back(static_cast<std::uint16_t>(missing_seq));
                }
            }
        }
        newest_ext_ = ext_u;
        TrimMissing();
    } else if (ext_u < newest_ext_) {
        // step3: 迟到包。只在重排窗口内撤销；窗口外的包可能已被 NACK 请求，
        //        撤销反而会让缺口永远不被重传，所以保留。
        const std::uint64_t distance = newest_ext_ - ext_u;
        if (distance <= config_.reorder_window) {
            missing_.erase(ext_u);
        }
    }
    // ext_u == newest_ext_：重复包，缺口表不变。

    // step4: 到期重问：同一 seq 距离上次请求 >= rtt_ms 才再次请求；
    //        达到 max_retries 的 seq 从表中移除（不再无限重问）。
    for (auto it = missing_.begin(); it != missing_.end();) {
        MissingInfo& info = it->second;
        const std::uint64_t age = now_ms >= info.last_request_ms ? now_ms - info.last_request_ms : 0U;
        if (age >= config_.rtt_ms) {
            if (config_.max_retries != 0U && info.retries >= config_.max_retries) {
                it = missing_.erase(it);
                continue;
            }
            info.retries = static_cast<std::uint8_t>(info.retries + 1U);
            info.last_request_ms = now_ms;
            requests.push_back(static_cast<std::uint16_t>(it->first));
        }
        ++it;
    }
    return requests;
}

bool NackGenerator::IsMissing(std::uint16_t seq) const noexcept {
    if (!started_) {
        return false;
    }
    const std::int64_t ext = Extend(seq);
    if (ext < 0) {
        return false;
    }
    return missing_.find(static_cast<std::uint64_t>(ext)) != missing_.end();
}

std::size_t NackGenerator::missing_count() const noexcept {
    return missing_.size();
}

void NackGenerator::Cancel(std::uint16_t seq) noexcept {
    if (!started_) {
        return;
    }
    const std::int64_t ext = Extend(seq);
    if (ext >= 0) {
        missing_.erase(static_cast<std::uint64_t>(ext));
    }
}

void NackGenerator::Reset() noexcept {
    missing_.clear();
    newest_ext_ = 0;
    started_ = false;
}

}  // namespace go2cpp::media
