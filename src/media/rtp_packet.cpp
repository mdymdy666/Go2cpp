/**
 * @file rtp_packet.cpp
 * @brief `RtpPacketView::Parse`：RFC 3550 固定头 + CSRC + 扩展 + padding 的零拷贝解析。
 */

#include "go2cpp/media/rtp_packet.hpp"

namespace go2cpp::media {

bool RtpPacketView::Parse(const std::uint8_t* data, std::size_t bytes,
                          RtpPacketView* out) noexcept {
    if (data == nullptr || out == nullptr || bytes < kFixedHeaderBytes) {
        return false;
    }
    // step1: 版本必须为 2；CC/P/X 从第一个字节取。
    const std::uint8_t first = data[0];
    if ((first >> 6) != kVersion) {
        return false;
    }
    const std::uint8_t csrc_count = static_cast<std::uint8_t>(first & 0x0FU);
    const bool has_padding = (first & 0x20U) != 0;
    const bool has_extension = (first & 0x10U) != 0;

    // step2: CSRC 段（CC * 4 字节）必须在包内。
    const std::size_t csrc_end =
        kFixedHeaderBytes + kCsrcBytes * static_cast<std::size_t>(csrc_count);
    if (csrc_end > bytes) {
        return false;
    }
    std::size_t cursor = csrc_end;
    std::uint16_t extension_profile = 0;
    std::uint16_t extension_words = 0;

    // step3: 扩展头 4B（profile/length），数据 length*4B 必须在包内。
    if (has_extension) {
        if (bytes - cursor < kExtensionHeaderBytes) {
            return false;
        }
        extension_profile = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(data[cursor]) << 8) | data[cursor + 1]);
        extension_words = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(data[cursor + 2]) << 8) | data[cursor + 3]);
        cursor += kExtensionHeaderBytes;
        const std::size_t extension_bytes =
            static_cast<std::size_t>(extension_words) * 4U;
        if (extension_bytes > bytes - cursor) {
            return false;
        }
        cursor += extension_bytes;
    }
    const std::size_t extension_offset = csrc_end;

    // step4: padding 长度在包尾最后一个字节；必须 > 0 且不超过剩余负载。
    std::size_t padding_bytes = 0;
    if (has_padding) {
        const std::uint8_t last = data[bytes - 1];
        if (last == 0) {
            return false;
        }
        padding_bytes = static_cast<std::size_t>(last);
        if (padding_bytes > bytes - cursor) {
            return false;
        }
    }

    // step5: 写字段与偏移（失败路径不修改 out）。
    out->version = kVersion;
    out->padding = has_padding;
    out->extension = has_extension;
    out->csrc_count = csrc_count;
    out->marker = (data[1] & 0x80U) != 0;
    out->payload_type = static_cast<std::uint8_t>(data[1] & 0x7FU);
    out->sequence = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[2]) << 8) | data[3]);
    out->timestamp = (static_cast<std::uint32_t>(data[4]) << 24) |
                     (static_cast<std::uint32_t>(data[5]) << 16) |
                     (static_cast<std::uint32_t>(data[6]) << 8) |
                     static_cast<std::uint32_t>(data[7]);
    out->ssrc = (static_cast<std::uint32_t>(data[8]) << 24) |
                (static_cast<std::uint32_t>(data[9]) << 16) |
                (static_cast<std::uint32_t>(data[10]) << 8) |
                static_cast<std::uint32_t>(data[11]);
    out->csrc_offset = kFixedHeaderBytes;
    out->extension_offset = extension_offset;
    out->payload_offset = cursor;
    out->payload_bytes = static_cast<std::int32_t>(bytes - cursor - padding_bytes);
    out->extension_profile = extension_profile;
    out->extension_words = extension_words;
    return true;
}

}  // namespace go2cpp::media
