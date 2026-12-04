/**
 * @file scenario_common.cpp
 * @brief scenario_common.hpp 的实现。
 */
#include "scenario_common.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace demo03 {
namespace {

/// @brief 大端写 16 位。
void WriteU16(std::uint8_t* out, std::uint16_t value) noexcept {
    out[0] = static_cast<std::uint8_t>(value >> 8U);
    out[1] = static_cast<std::uint8_t>(value & 0xFFU);
}

/// @brief 大端写 32 位。
void WriteU32(std::uint8_t* out, std::uint32_t value) noexcept {
    out[0] = static_cast<std::uint8_t>(value >> 24U);
    out[1] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    out[2] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    out[3] = static_cast<std::uint8_t>(value & 0xFFU);
}

/// @brief 大端读 32 位。
std::uint32_t ReadU32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) | static_cast<std::uint32_t>(data[3]);
}

}  // namespace

DemoKeyMaterial DemoKeys() {
    DemoKeyMaterial material;
    for (std::size_t i = 0; i < material.key.size(); ++i) {
        material.key[i] = static_cast<std::uint8_t>(i * 11U + 5U);
    }
    for (std::size_t i = 0; i < material.salt.size(); ++i) {
        material.salt[i] = static_cast<std::uint8_t>(0xA0U + i * 3U);
    }
    return material;
}

void FillPayload(std::vector<std::uint8_t>* payload, std::uint64_t seed, std::size_t bytes) {
    if (payload == nullptr) {
        return;
    }
    payload->resize(bytes);
    DeterministicRng rng(seed);
    for (std::size_t i = 0; i < bytes; ++i) {
        payload->at(i) = static_cast<std::uint8_t>(rng.NextU32() & 0xFFU);
    }
}

std::vector<std::uint8_t> BuildRtpPacket(std::uint16_t seq, std::uint32_t timestamp,
                                         std::uint32_t ssrc, std::uint8_t payload_type,
                                         bool marker, const std::vector<std::uint8_t>& payload) {
    go2cpp::media::RtpPacketView view;
    view.version = 2;
    view.marker = marker;
    view.payload_type = static_cast<std::uint8_t>(payload_type & 0x7FU);
    view.sequence = seq;
    view.timestamp = timestamp;
    view.ssrc = ssrc;

    std::vector<std::uint8_t> packet(go2cpp::media::RtpPacketView::kFixedHeaderBytes +
                                     payload.size());
    go2cpp::media::EncodeFixedRtpHeader(view, packet.data());
    if (!payload.empty()) {
        std::memcpy(packet.data() + go2cpp::media::RtpPacketView::kFixedHeaderBytes, payload.data(),
                    payload.size());
    }
    return packet;
}

std::vector<std::uint8_t> BuildRtpPacketWithExtension(std::uint16_t seq,
                                                      std::uint32_t timestamp,
                                                      std::uint32_t ssrc,
                                                      std::uint8_t payload_type,
                                                      const std::vector<std::uint8_t>& payload,
                                                      std::uint8_t ext_id,
                                                      std::uint16_t twcc_seq) {
    // 固定头 12 + CSRC 2*4 + 扩展头 4 + 扩展数据 4 = 28B。
    constexpr std::size_t kHeaderBytes = 28;
    std::vector<std::uint8_t> packet(kHeaderBytes + payload.size(), 0);
    packet[0] = static_cast<std::uint8_t>(0x80U | 0x10U | 0x02U);  // V=2, X=1, CC=2
    packet[1] = static_cast<std::uint8_t>(payload_type & 0x7FU);
    WriteU16(packet.data() + 2, seq);
    WriteU32(packet.data() + 4, timestamp);
    WriteU32(packet.data() + 8, ssrc);
    WriteU32(packet.data() + 12, 0x11111111U);  // CSRC #1
    WriteU32(packet.data() + 16, 0x22222222U);  // CSRC #2
    packet[20] = 0xBE;                          // one-byte extension profile 0xBEDE
    packet[21] = 0xDE;
    WriteU16(packet.data() + 22, 1);            // extension length = 1 word
    // media 的 one-byte 扩展实现把低 4 位解释为**数据字节数**（见
    // `VisitOneByteExtensions` 与 `WriteTwccExtension`），不是 RFC 5285 的
    // len-1；这里按项目实现的编码写 2，保证与 media 自己的写入端一致。
    packet[24] = static_cast<std::uint8_t>((ext_id << 4U) | 2U);
    WriteU16(packet.data() + 25, twcc_seq);
    packet[27] = 0;                             // 扩展区 4B 对齐的 padding
    if (!payload.empty()) {
        std::memcpy(packet.data() + kHeaderBytes, payload.data(), payload.size());
    }
    return packet;
}

std::vector<std::uint8_t> BuildRembBlock(std::uint32_t sender_ssrc, std::uint32_t media_ssrc,
                                         std::uint64_t bitrate_bps,
                                         const std::vector<std::uint32_t>& ssrcs) {
    if (ssrcs.size() > 255) {
        return {};
    }
    const std::size_t total = 16 + 4 * ssrcs.size();
    std::vector<std::uint8_t> out(total, 0);
    out[0] = static_cast<std::uint8_t>(0x80U | 0x0FU);  // V=2, FMT=15
    out[1] = 206;                                      // PSFB
    WriteU16(out.data() + 2, static_cast<std::uint16_t>(total / 4 - 1));
    WriteU32(out.data() + 4, sender_ssrc);
    WriteU32(out.data() + 8, media_ssrc);

    std::uint64_t mantissa = bitrate_bps;
    std::uint8_t exp = 0;
    while (mantissa > 0x3FFFFU && exp < 63U) {
        mantissa >>= 1U;
        ++exp;
    }
    const std::uint32_t exp_mantissa =
        (static_cast<std::uint32_t>(exp) << 18U) | static_cast<std::uint32_t>(mantissa & 0x3FFFFU);
    out[12] = static_cast<std::uint8_t>(ssrcs.size());
    out[13] = static_cast<std::uint8_t>((exp_mantissa >> 16U) & 0xFFU);
    out[14] = static_cast<std::uint8_t>((exp_mantissa >> 8U) & 0xFFU);
    out[15] = static_cast<std::uint8_t>(exp_mantissa & 0xFFU);
    for (std::size_t i = 0; i < ssrcs.size(); ++i) {
        WriteU32(out.data() + 16 + 4 * i, ssrcs[i]);
    }
    return out;
}

bool ParseRembBlock(const std::uint8_t* data, std::size_t bytes, std::uint64_t* bitrate_bps,
                    std::vector<std::uint32_t>* ssrcs) {
    if (data == nullptr || bytes < 16 || bitrate_bps == nullptr || ssrcs == nullptr) {
        return false;
    }
    if ((data[0] >> 6U) != 2U || (data[0] & 0x1FU) != 0x0FU || data[1] != 206U) {
        return false;
    }
    const std::size_t declared =
        (static_cast<std::size_t>(data[2]) << 8U | data[3]) + 1U;
    if (declared * 4U != bytes) {
        return false;
    }
    const std::uint8_t count = data[12];
    if (16U + 4U * count != bytes) {
        return false;
    }
    const std::uint32_t exp_mantissa = (static_cast<std::uint32_t>(data[13]) << 16U) |
                                       (static_cast<std::uint32_t>(data[14]) << 8U) |
                                       static_cast<std::uint32_t>(data[15]);
    const std::uint32_t exp = (exp_mantissa >> 18U) & 0x3FU;
    const std::uint32_t mantissa = exp_mantissa & 0x3FFFFU;
    *bitrate_bps = static_cast<std::uint64_t>(mantissa) << exp;
    ssrcs->clear();
    ssrcs->reserve(count);
    for (std::uint8_t i = 0; i < count; ++i) {
        ssrcs->push_back(ReadU32(data + 16 + 4U * i));
    }
    return true;
}

std::string HexPreview(const std::uint8_t* data, std::size_t bytes, std::size_t max_bytes) {
    if (data == nullptr || bytes == 0) {
        return "<empty>";
    }
    const std::size_t limit = std::min(bytes, max_bytes);
    std::string out;
    out.reserve(limit * 3 + 4);
    char buffer[8];
    for (std::size_t i = 0; i < limit; ++i) {
        std::snprintf(buffer, sizeof(buffer), "%02x", static_cast<unsigned>(data[i]));
        out += buffer;
        if (i + 1 < limit) {
            out.push_back(' ');
        }
    }
    if (limit < bytes) {
        out += " ...";
    }
    return out;
}

std::string FormatMs(double ms) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.1f ms", ms);
    return std::string(buffer);
}

std::string FormatPercent(double ratio) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.1f%%", ratio * 100.0);
    return std::string(buffer);
}

}  // namespace demo03
