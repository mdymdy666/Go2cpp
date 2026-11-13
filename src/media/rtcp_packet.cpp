/**
 * @file rtcp_packet.cpp
 * @brief `rtcp_packet.hpp` 的实现：RTCP SR/RR/SDES/BYE 的线格式编解码、
 *        复合包拼接/解析，以及 NACK（RFC 4585）作为 RTCP 块的封装。
 *
 * @details 全部字节序为网络序（大端）。NACK 的 PID/BLP **不**在本文件实现：
 *          `EncodeNack` / `ParseNack`（`rtx.cpp`）是唯一来源，本文件只负责
 *          「把它当成 PT=205/FMT=1 的 RTCP 块」放进复合包。
 *
 *          长度字段语义按 RFC 3550 §6.1：`length` 是**本块**的 32 位字数减 1，
 *          不是复合包总长；复合包解析必须逐块推进（见 `ParseCompound`）。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include "go2cpp/media/rtcp_packet.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace go2cpp::media {
namespace {

constexpr std::uint8_t kRtcpVersion = 2;
constexpr std::uint8_t kRtcpPaddingBit = 0x20;
constexpr std::uint8_t kRtcpCountMask = 0x1F;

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

/// @brief 4 字节对齐（RTCP 的 chunk/变长字段补齐规则）。
constexpr std::size_t Align4(std::size_t value) noexcept {
    return (value + 3U) & ~static_cast<std::size_t>(3U);
}

/// @brief 写 RTCP 公共头：V=2、P=0、count、PT、`length = total/4 - 1`。
void AppendHeader(std::vector<std::uint8_t>* out, std::uint8_t count, std::uint8_t payload_type,
                  std::size_t total_bytes) {
    out->push_back(static_cast<std::uint8_t>((kRtcpVersion << 6U) | (count & kRtcpCountMask)));
    out->push_back(payload_type);
    AppendU16(out, static_cast<std::uint16_t>(total_bytes / 4U - 1U));
}

/// @brief 编码一个报告块（24 字节，RFC 3550 §6.4.2）。
void AppendReportBlock(std::vector<std::uint8_t>* out, const RtcpReportBlock& block) {
    AppendU32(out, block.ssrc);
    AppendU32(out, (static_cast<std::uint32_t>(block.fraction_lost) << 24U) |
                       (static_cast<std::uint32_t>(block.cumulative_lost) & 0x00FFFFFFU));
    AppendU32(out, block.extended_highest_sequence);
    AppendU32(out, block.jitter);
    AppendU32(out, block.last_sr);
    AppendU32(out, block.delay_since_last_sr);
}

/// @brief 读一个报告块（调用方已保证 24 字节可读）。
RtcpReportBlock ParseReportBlock(const std::uint8_t* data) noexcept {
    RtcpReportBlock block;
    block.ssrc = ReadU32(data);
    const std::uint32_t lost = ReadU32(data + 4U);
    block.fraction_lost = static_cast<std::uint8_t>(lost >> 24U);
    std::int32_t cumulative = static_cast<std::int32_t>(lost & 0x00FFFFFFU);
    // 24 位补码符号扩展（RFC 3550 §6.4.2 允许负的累计丢失）。
    if ((cumulative & 0x00800000) != 0) {
        cumulative = static_cast<std::int32_t>(cumulative | 0xFF000000U);
    }
    block.cumulative_lost = cumulative;
    block.extended_highest_sequence = ReadU32(data + 8U);
    block.jitter = ReadU32(data + 12U);
    block.last_sr = ReadU32(data + 16U);
    block.delay_since_last_sr = ReadU32(data + 20U);
    return block;
}

// ---------------------------------------------------------------------------
// 编码分支
// ---------------------------------------------------------------------------

std::vector<std::uint8_t> EncodeSenderReport(const RtcpSenderReport& sr) {
    if (sr.report_blocks.size() > kRtcpMaxCount) {
        return {};
    }
    const std::size_t size = kRtcpHeaderBytes + kRtcpSenderInfoBytes +
                             sr.report_blocks.size() * kRtcpReportBlockBytes;
    std::vector<std::uint8_t> out;
    out.reserve(size);
    AppendHeader(&out, static_cast<std::uint8_t>(sr.report_blocks.size()),
                 kRtcpSenderReportPayloadType, size);
    AppendU32(&out, sr.sender_ssrc);
    AppendU32(&out, sr.ntp_seconds);
    AppendU32(&out, sr.ntp_fractions);
    AppendU32(&out, sr.rtp_timestamp);
    AppendU32(&out, sr.packet_count);
    AppendU32(&out, sr.octet_count);
    for (const RtcpReportBlock& block : sr.report_blocks) {
        AppendReportBlock(&out, block);
    }
    return out;
}

std::vector<std::uint8_t> EncodeReceiverReport(const RtcpReceiverReport& rr) {
    if (rr.report_blocks.size() > kRtcpMaxCount) {
        return {};
    }
    const std::size_t size = kRtcpHeaderBytes + 4U + rr.report_blocks.size() * kRtcpReportBlockBytes;
    std::vector<std::uint8_t> out;
    out.reserve(size);
    AppendHeader(&out, static_cast<std::uint8_t>(rr.report_blocks.size()),
                 kRtcpReceiverReportPayloadType, size);
    AppendU32(&out, rr.reporter_ssrc);
    for (const RtcpReportBlock& block : rr.report_blocks) {
        AppendReportBlock(&out, block);
    }
    return out;
}

std::vector<std::uint8_t> EncodeSdes(const RtcpSdes& sdes) {
    if (sdes.chunks.size() > kRtcpMaxCount) {
        return {};
    }
    std::vector<std::uint8_t> body;
    for (const RtcpSdesChunk& chunk : sdes.chunks) {
        std::vector<std::uint8_t> encoded;
        AppendU32(&encoded, chunk.ssrc);
        for (const RtcpSdesItem& item : chunk.items) {
            if (item.item_type == kRtcpSdesEndItemType || item.value.size() > 255U) {
                return {};
            }
            encoded.push_back(item.item_type);
            encoded.push_back(static_cast<std::uint8_t>(item.value.size()));
            encoded.insert(encoded.end(), item.value.begin(), item.value.end());
        }
        encoded.push_back(kRtcpSdesEndItemType);  // 终止 item（type=0）
        encoded.resize(Align4(encoded.size()), 0);  // chunk 补齐到 32 位边界
        body.insert(body.end(), encoded.begin(), encoded.end());
    }
    const std::size_t size = kRtcpHeaderBytes + body.size();
    std::vector<std::uint8_t> out;
    out.reserve(size);
    AppendHeader(&out, static_cast<std::uint8_t>(sdes.chunks.size()), kRtcpSdesPayloadType, size);
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

std::vector<std::uint8_t> EncodeBye(const RtcpBye& bye) {
    if (bye.ssrcs.size() > kRtcpMaxCount || bye.reason.size() > 255U) {
        return {};
    }
    const std::size_t reason_bytes =
        bye.reason.empty() ? 0U : Align4(1U + bye.reason.size());
    const std::size_t size = kRtcpHeaderBytes + bye.ssrcs.size() * 4U + reason_bytes;
    std::vector<std::uint8_t> out;
    out.reserve(size);
    AppendHeader(&out, static_cast<std::uint8_t>(bye.ssrcs.size()), kRtcpByePayloadType, size);
    for (std::uint32_t ssrc : bye.ssrcs) {
        AppendU32(&out, ssrc);
    }
    if (!bye.reason.empty()) {
        out.push_back(static_cast<std::uint8_t>(bye.reason.size()));
        out.insert(out.end(), bye.reason.begin(), bye.reason.end());
        out.resize(size, 0);  // reason 补齐到 32 位边界
    }
    return out;
}

/// @brief raw 块：校验 PT/长度/版本后原样返回（保留 padding）。
std::vector<std::uint8_t> EncodeRaw(const RtcpRawPacket& raw) {
    if (raw.bytes.size() < kRtcpHeaderBytes || raw.bytes.size() % 4U != 0U ||
        (raw.bytes[0] >> 6U) != kRtcpVersion || raw.bytes[1] != raw.payload_type) {
        return {};
    }
    const std::size_t declared = (static_cast<std::size_t>(ReadU16(raw.bytes.data() + 2U)) + 1U) * 4U;
    if (declared != raw.bytes.size()) {
        return {};
    }
    return raw.bytes;
}

template <typename... Visitors>
struct Overloaded : Visitors... {
    using Visitors::operator()...;
};
template <typename... Visitors>
Overloaded(Visitors...) -> Overloaded<Visitors...>;

}  // namespace

// ---------------------------------------------------------------------------
// 相等比较
// ---------------------------------------------------------------------------

bool operator==(const RtcpReportBlock& lhs, const RtcpReportBlock& rhs) noexcept {
    return lhs.ssrc == rhs.ssrc && lhs.fraction_lost == rhs.fraction_lost &&
           lhs.cumulative_lost == rhs.cumulative_lost &&
           lhs.extended_highest_sequence == rhs.extended_highest_sequence &&
           lhs.jitter == rhs.jitter && lhs.last_sr == rhs.last_sr &&
           lhs.delay_since_last_sr == rhs.delay_since_last_sr;
}

bool operator==(const RtcpSenderReport& lhs, const RtcpSenderReport& rhs) noexcept {
    return lhs.sender_ssrc == rhs.sender_ssrc && lhs.ntp_seconds == rhs.ntp_seconds &&
           lhs.ntp_fractions == rhs.ntp_fractions && lhs.rtp_timestamp == rhs.rtp_timestamp &&
           lhs.packet_count == rhs.packet_count && lhs.octet_count == rhs.octet_count &&
           lhs.report_blocks == rhs.report_blocks;
}

bool operator==(const RtcpReceiverReport& lhs, const RtcpReceiverReport& rhs) noexcept {
    return lhs.reporter_ssrc == rhs.reporter_ssrc && lhs.report_blocks == rhs.report_blocks;
}

bool operator==(const RtcpSdesItem& lhs, const RtcpSdesItem& rhs) noexcept {
    return lhs.item_type == rhs.item_type && lhs.value == rhs.value;
}

bool operator==(const RtcpSdesChunk& lhs, const RtcpSdesChunk& rhs) noexcept {
    return lhs.ssrc == rhs.ssrc && lhs.items == rhs.items;
}

bool operator==(const RtcpSdes& lhs, const RtcpSdes& rhs) noexcept {
    return lhs.chunks == rhs.chunks;
}

bool operator==(const RtcpBye& lhs, const RtcpBye& rhs) noexcept {
    return lhs.ssrcs == rhs.ssrcs && lhs.reason == rhs.reason;
}

bool operator==(const NackPacket& lhs, const NackPacket& rhs) noexcept {
    return lhs.sender_ssrc == rhs.sender_ssrc && lhs.media_ssrc == rhs.media_ssrc &&
           lhs.lost_seqs == rhs.lost_seqs;
}

bool operator==(const RtcpRawPacket& lhs, const RtcpRawPacket& rhs) noexcept {
    return lhs.count == rhs.count && lhs.payload_type == rhs.payload_type &&
           lhs.bytes == rhs.bytes;
}

bool operator==(const RtcpPacket& lhs, const RtcpPacket& rhs) noexcept {
    return lhs.body == rhs.body;
}

// ---------------------------------------------------------------------------
// 编码
// ---------------------------------------------------------------------------

std::uint8_t RtcpPayloadTypeOf(const RtcpPacket& packet) noexcept {
    return std::visit(Overloaded{
                          [](const RtcpSenderReport&) { return kRtcpSenderReportPayloadType; },
                          [](const RtcpReceiverReport&) { return kRtcpReceiverReportPayloadType; },
                          [](const RtcpSdes&) { return kRtcpSdesPayloadType; },
                          [](const RtcpBye&) { return kRtcpByePayloadType; },
                          [](const NackPacket&) { return kRtcpRtpFeedbackPayloadType; },
                          [](const RtcpRawPacket& raw) { return raw.payload_type; },
                      },
                      packet.body);
}

std::vector<std::uint8_t> EncodeRtcpPacket(const RtcpPacket& packet) {
    return std::visit(Overloaded{
                          [](const RtcpSenderReport& sr) { return EncodeSenderReport(sr); },
                          [](const RtcpReceiverReport& rr) { return EncodeReceiverReport(rr); },
                          [](const RtcpSdes& sdes) { return EncodeSdes(sdes); },
                          [](const RtcpBye& bye) { return EncodeBye(bye); },
                          [](const NackPacket& nack) { return EncodeNack(nack); },
                          [](const RtcpRawPacket& raw) { return EncodeRaw(raw); },
                      },
                      packet.body);
}

std::vector<std::uint8_t> EncodeCompound(const std::vector<RtcpPacket>& packets) {
    std::vector<std::uint8_t> out;
    for (const RtcpPacket& packet : packets) {
        std::vector<std::uint8_t> block = EncodeRtcpPacket(packet);
        if (block.empty()) {
            return {};
        }
        out.insert(out.end(), block.begin(), block.end());
    }
    return out;
}

std::vector<std::uint8_t> EncodeNackRtcp(std::uint32_t sender_ssrc, std::uint32_t media_ssrc,
                                         const std::vector<std::uint16_t>& lost_seqs) {
    // 复用 G5 的 EncodeNack（唯一 BLP 实现），这里只填字段。
    NackPacket nack;
    nack.sender_ssrc = sender_ssrc;
    nack.media_ssrc = media_ssrc;
    nack.lost_seqs = lost_seqs;
    return EncodeNack(nack);
}

// ---------------------------------------------------------------------------
// 解析
// ---------------------------------------------------------------------------

namespace {

/// @brief 解析 SR 的固定字段与报告块；`body_end` 已扣除 padding。
bool ParseSenderReport(const std::uint8_t* data, std::size_t body_end, std::uint8_t count,
                       std::size_t block_bytes, RtcpSenderReport* out) noexcept {
    const std::size_t expected = kRtcpHeaderBytes + kRtcpSenderInfoBytes +
                                 static_cast<std::size_t>(count) * kRtcpReportBlockBytes;
    if (body_end != expected || block_bytes < expected) {
        return false;
    }
    RtcpSenderReport sr;
    sr.sender_ssrc = ReadU32(data + 4U);
    sr.ntp_seconds = ReadU32(data + 8U);
    sr.ntp_fractions = ReadU32(data + 12U);
    sr.rtp_timestamp = ReadU32(data + 16U);
    sr.packet_count = ReadU32(data + 20U);
    sr.octet_count = ReadU32(data + 24U);
    sr.report_blocks.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        sr.report_blocks.push_back(ParseReportBlock(data + 28U + i * kRtcpReportBlockBytes));
    }
    *out = std::move(sr);
    return true;
}

bool ParseReceiverReport(const std::uint8_t* data, std::size_t body_end, std::uint8_t count,
                         RtcpReceiverReport* out) noexcept {
    const std::size_t expected =
        kRtcpHeaderBytes + 4U + static_cast<std::size_t>(count) * kRtcpReportBlockBytes;
    if (body_end != expected) {
        return false;
    }
    RtcpReceiverReport rr;
    rr.reporter_ssrc = ReadU32(data + 4U);
    rr.report_blocks.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        rr.report_blocks.push_back(ParseReportBlock(data + 8U + i * kRtcpReportBlockBytes));
    }
    *out = std::move(rr);
    return true;
}

bool ParseSdes(const std::uint8_t* data, std::size_t body_end, std::uint8_t chunk_count,
               RtcpSdes* out) noexcept {
    RtcpSdes sdes;
    sdes.chunks.reserve(chunk_count);
    std::size_t offset = kRtcpHeaderBytes;
    for (std::size_t chunk_index = 0; chunk_index < chunk_count; ++chunk_index) {
        if (offset + 4U > body_end) {
            return false;
        }
        RtcpSdesChunk chunk;
        chunk.ssrc = ReadU32(data + offset);
        offset += 4U;
        bool terminated = false;
        while (offset < body_end) {
            const std::uint8_t item_type = data[offset++];
            if (item_type == kRtcpSdesEndItemType) {
                terminated = true;
                break;
            }
            if (offset >= body_end) {
                return false;
            }
            const std::size_t item_bytes = data[offset++];
            if (offset + item_bytes > body_end) {
                return false;
            }
            RtcpSdesItem item;
            item.item_type = item_type;
            item.value.assign(reinterpret_cast<const char*>(data + offset), item_bytes);
            offset += item_bytes;
            chunk.items.push_back(std::move(item));
        }
        if (!terminated) {
            return false;
        }
        offset = Align4(offset);
        if (offset > body_end) {
            return false;
        }
        sdes.chunks.push_back(std::move(chunk));
    }
    if (offset != body_end) {
        return false;
    }
    *out = std::move(sdes);
    return true;
}

bool ParseBye(const std::uint8_t* data, std::size_t body_end, std::uint8_t ssrc_count,
              RtcpBye* out) noexcept {
    const std::size_t ssrc_end = kRtcpHeaderBytes + static_cast<std::size_t>(ssrc_count) * 4U;
    if (ssrc_end > body_end) {
        return false;
    }
    RtcpBye bye;
    bye.ssrcs.reserve(ssrc_count);
    for (std::size_t i = 0; i < ssrc_count; ++i) {
        bye.ssrcs.push_back(ReadU32(data + 4U + i * 4U));
    }
    if (ssrc_end == body_end) {
        *out = std::move(bye);
        return true;
    }
    // 有 reason：1 字节长度 + 文本，然后补齐到 32 位边界。
    const std::size_t reason_bytes = data[ssrc_end];
    if (ssrc_end + 1U + reason_bytes > body_end) {
        return false;
    }
    bye.reason.assign(reinterpret_cast<const char*>(data + ssrc_end + 1U), reason_bytes);
    if (Align4(ssrc_end + 1U + reason_bytes) != body_end) {
        return false;
    }
    *out = std::move(bye);
    return true;
}

}  // namespace

bool ParseRtcpPacket(const std::uint8_t* data, std::size_t bytes, RtcpPacket* out,
                     std::size_t* consumed) noexcept {
    // step1: 最小长度、版本、length 字段。
    if (data == nullptr || out == nullptr || bytes < kRtcpHeaderBytes) {
        return false;
    }
    if ((data[0] >> 6U) != kRtcpVersion) {
        return false;
    }
    const std::size_t declared_words = (static_cast<std::size_t>(data[2]) << 8U) |
                                       static_cast<std::size_t>(data[3]);
    const std::size_t block_bytes = (declared_words + 1U) * 4U;
    if (block_bytes < kRtcpHeaderBytes || block_bytes > bytes) {
        return false;
    }
    const std::uint8_t count = static_cast<std::uint8_t>(data[0] & kRtcpCountMask);
    const bool has_padding = (data[0] & kRtcpPaddingBit) != 0;
    const std::uint8_t payload_type = data[1];

    // step2: 处理 padding（RFC 3550 §6.1）：最后一个字节是 padding 字节数，
    //        padding 计入 length，但不属于 body。
    std::size_t body_end = block_bytes;
    if (has_padding) {
        const std::size_t padding_bytes = data[block_bytes - 1U];
        if (padding_bytes < 1U || padding_bytes + kRtcpHeaderBytes > block_bytes) {
            return false;
        }
        body_end = block_bytes - padding_bytes;
    }

    // step3/step4: 按 PT 分派并严格校验「声明长度 == 实际长度」。
    RtcpPacket parsed;
    bool ok = false;
    switch (payload_type) {
        case kRtcpSenderReportPayloadType: {
            RtcpSenderReport sr;
            ok = ParseSenderReport(data, body_end, count, block_bytes, &sr);
            if (ok) {
                parsed.body = std::move(sr);
            }
            break;
        }
        case kRtcpReceiverReportPayloadType: {
            RtcpReceiverReport rr;
            ok = ParseReceiverReport(data, body_end, count, &rr);
            if (ok) {
                parsed.body = std::move(rr);
            }
            break;
        }
        case kRtcpSdesPayloadType: {
            RtcpSdes sdes;
            ok = ParseSdes(data, body_end, count, &sdes);
            if (ok) {
                parsed.body = std::move(sdes);
            }
            break;
        }
        case kRtcpByePayloadType: {
            RtcpBye bye;
            ok = ParseBye(data, body_end, count, &bye);
            if (ok) {
                parsed.body = std::move(bye);
            }
            break;
        }
        case kRtcpRtpFeedbackPayloadType: {
            if (count == kNackFmt) {
                NackPacket nack;
                ok = ParseNack(data, block_bytes, &nack);
                if (ok) {
                    parsed.body = std::move(nack);
                }
            } else {
                // 其它反馈（PLI/FIR/REMB/TWCC）本层不理解：保留完整字节。
                RtcpRawPacket raw;
                raw.count = count;
                raw.payload_type = payload_type;
                raw.bytes.assign(data, data + block_bytes);
                parsed.body = std::move(raw);
                ok = true;
            }
            break;
        }
        default: {
            RtcpRawPacket raw;
            raw.count = count;
            raw.payload_type = payload_type;
            raw.bytes.assign(data, data + block_bytes);
            parsed.body = std::move(raw);
            ok = true;
            break;
        }
    }
    if (!ok) {
        return false;
    }

    // step5: 成功才写 out / consumed（失败保持原值）。
    *out = std::move(parsed);
    if (consumed != nullptr) {
        *consumed = block_bytes;
    }
    return true;
}

bool ParseCompound(const std::uint8_t* data, std::size_t bytes,
                   std::vector<RtcpPacket>* out) {
    // step1: 基本形状校验。
    if (data == nullptr || out == nullptr || bytes < kRtcpHeaderBytes || bytes % 4U != 0U) {
        return false;
    }

    // step2/step3: 逐块推进，每块只按自己的 length 消费。
    std::vector<RtcpPacket> parsed;
    std::size_t offset = 0;
    while (offset < bytes) {
        const std::size_t remaining = bytes - offset;
        if (remaining < kRtcpHeaderBytes) {
            return false;
        }
        const std::size_t declared_words =
            (static_cast<std::size_t>(data[offset + 2U]) << 8U) |
            static_cast<std::size_t>(data[offset + 3U]);
        const std::size_t block_bytes = (declared_words + 1U) * 4U;
        if (block_bytes < kRtcpHeaderBytes || block_bytes > remaining) {
            return false;
        }
        RtcpPacket packet;
        std::size_t consumed = 0;
        if (!ParseRtcpPacket(data + offset, block_bytes, &packet, &consumed)) {
            return false;
        }
        if (consumed != block_bytes) {
            return false;
        }
        parsed.push_back(std::move(packet));
        offset += block_bytes;
    }
    if (parsed.empty() || offset != bytes) {
        return false;
    }

    // step4: 全部成功才替换输出。
    *out = std::move(parsed);
    return true;
}

// ---------------------------------------------------------------------------
// 小工具
// ---------------------------------------------------------------------------

std::string_view RtcpSdesCname(const RtcpSdesChunk& chunk) noexcept {
    for (const RtcpSdesItem& item : chunk.items) {
        if (item.item_type == kRtcpSdesCnameItemType) {
            return std::string_view(item.value);
        }
    }
    return {};
}

}  // namespace go2cpp::media
