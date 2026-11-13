/**
 * @file test_rtx.cpp
 * @brief G5 RTP RTX + NACK 的单元测试：RFC 4585 §6.2.1 Generic NACK 的
 *        PID+BLP 编解码、RFC 4588 RTX 的 OSN 封装/解封装、发送端 `RtxCache`
 *        的容量/老化、接收端 `NackGenerator` 的缺口检测与 RTT 限速。
 *
 * @details 覆盖：
 *  1. **NACK 位图**：单 FCI 多 seq（BLP 位序逐位对拍）、空列表、
 *     `17/18/20/40` 个连续丢失的 FCI 拆分边界、`max_fci` 截断。
 *  2. **回绕**：`{65534,65535,0,1}` 必须压进一个 FCI；跨回绕 20 个连续 seq。
 *  3. **NACK 解析拒绝**：nullptr/短包/版本/PT/FMT/length 越界；失败时 out 不变；
 *     复合包尾随字节被忽略。
 *  4. **RTX 封装**：外层 12B 头（PT/seq/SSRC/timestamp/marker）逐字节断言、
 *     OSN 位置、原始包（含扩展、padding、回绕 seq）逐字节往返。
 *  5. **RTX 拒绝**：空/非法原包、OSN 与内嵌 seq 不一致、截断、内嵌非 RTP。
 *  6. **RtxCache**：命中/未命中、容量淘汰、老化边界（100ms 恰好有效、101ms 过期）、
 *     同 seq 覆盖、`capacity==0`、`max_age_ms==0`、RTX 序号回绕、重复 NACK 去重。
 *  7. **NackGenerator**：首包基准、新缺口立即请求、同 RTT 不重复、迟到撤销、
 *     窗口外迟到保留、重试上限后移除、`max_missing` 截断、回绕、1000 包无丢包静默。
 *  8. **与 `rtp_packet.hpp` 一致**：RTP 头解析出的 seq == RTX `osn` ==
 *     NACK 请求的 seq（含 65535→0 回绕）。
 *  9. **压测**：1e4 次随机 NACK 编解码往返、1e4 次 RTX 往返、1e5 包丢包+乱序
 *     下的 NackGenerator（限速间隔、覆盖全部丢失、返回值无重复）。
 *
 * 随机性：固定种子 xorshift，测试可重复，不使用系统随机数/真实时钟。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "go2cpp/media/rtp_packet.hpp"
#include "go2cpp/media/rtx.hpp"
#include "media_test_util.hpp"

namespace {

using namespace go2cpp::media;

// ---------------------------------------------------------------------------
// 辅助
// ---------------------------------------------------------------------------

std::vector<std::uint8_t> SequenceBytes(std::uint8_t start, std::size_t count) {
    std::vector<std::uint8_t> bytes(count);
    for (std::size_t i = 0; i < count; ++i) {
        bytes[i] = static_cast<std::uint8_t>(start + i);
    }
    return bytes;
}

std::vector<std::uint8_t> BuildRtp(std::uint16_t seq, std::uint32_t timestamp, std::uint32_t ssrc,
                                   const std::vector<std::uint8_t>& payload, bool marker,
                                   std::uint8_t payload_type = 96) {
    std::vector<std::uint8_t> packet(RtpPacketView::kFixedHeaderBytes + payload.size());
    RtpPacketView view;
    view.marker = marker;
    view.payload_type = payload_type;
    view.sequence = seq;
    view.timestamp = timestamp;
    view.ssrc = ssrc;
    EncodeFixedRtpHeader(view, packet.data());
    if (!payload.empty()) {
        std::memcpy(packet.data() + RtpPacketView::kFixedHeaderBytes, payload.data(),
                    payload.size());
    }
    return packet;
}

/// @brief 带 one-byte 扩展的原始包：12B 头 + 4B 扩展头（0xBEDE, 1 word）+ 4B 数据。
std::vector<std::uint8_t> BuildRtpWithExtension(std::uint16_t seq, std::uint32_t timestamp,
                                                std::uint32_t ssrc,
                                                const std::vector<std::uint8_t>& payload) {
    constexpr std::size_t kExtensionBytes = 8;
    std::vector<std::uint8_t> packet(RtpPacketView::kFixedHeaderBytes + kExtensionBytes +
                                     payload.size());
    RtpPacketView view;
    view.sequence = seq;
    view.timestamp = timestamp;
    view.ssrc = ssrc;
    view.payload_type = 96;
    EncodeFixedRtpHeader(view, packet.data());
    packet[0] = static_cast<std::uint8_t>(packet[0] | 0x10U);  // X=1
    packet[12] = 0xBE;
    packet[13] = 0xDE;
    packet[14] = 0x00;
    packet[15] = 0x01;  // 1 word
    packet[16] = 0x11;
    packet[17] = 0x22;
    packet[18] = 0x33;
    packet[19] = 0x44;
    if (!payload.empty()) {
        std::memcpy(packet.data() + 20, payload.data(), payload.size());
    }
    return packet;
}

/// @brief 在包尾追加 4 字节 padding 并置 P=1。
std::vector<std::uint8_t> WithPadding(std::vector<std::uint8_t> packet) {
    packet[0] = static_cast<std::uint8_t>(packet[0] | 0x20U);  // P=1
    packet.push_back(0);
    packet.push_back(0);
    packet.push_back(0);
    packet.push_back(4);  // padding 长度（含自身）
    return packet;
}

std::set<std::uint16_t> SetOf(const std::vector<std::uint16_t>& seqs) {
    return std::set<std::uint16_t>(seqs.begin(), seqs.end());
}

std::set<std::uint16_t> SeqRange(std::uint16_t first, std::size_t count) {
    std::set<std::uint16_t> out;
    for (std::size_t i = 0; i < count; ++i) {
        out.insert(static_cast<std::uint16_t>(first + i));
    }
    return out;
}

NackPacket MakeNack(std::uint32_t sender, std::uint32_t media,
                    std::vector<std::uint16_t> seqs) {
    NackPacket nack;
    nack.sender_ssrc = sender;
    nack.media_ssrc = media;
    nack.lost_seqs = std::move(seqs);
    return nack;
}

std::optional<NackPacket> ParseNackBytes(const std::vector<std::uint8_t>& bytes) {
    NackPacket parsed;
    if (!ParseNack(bytes.data(), bytes.size(), &parsed)) {
        return std::nullopt;
    }
    return parsed;
}

// ---------------------------------------------------------------------------
// 1. NACK：PID + BLP 位图
// ---------------------------------------------------------------------------

void TestNackBlpBitmap() {
    // {100,102,103,105,110,111} 全部落在 PID=100 的 17 序号跨度内：
    // bit1=102、bit2=103、bit4=105、bit9=110、bit10=111 → BLP=0x0616。
    const NackPacket nack = MakeNack(0x11223344U, 0x55667788U, {100, 102, 103, 105, 110, 111});
    const std::vector<std::uint8_t> bytes = EncodeNack(nack);
    MEDIA_CHECK_EQ(bytes.size(), std::size_t{16});
    MEDIA_CHECK_EQ(bytes[0], std::uint8_t{0x81});  // V=2, FMT=1
    MEDIA_CHECK_EQ(bytes[1], kNackPayloadType);
    MEDIA_CHECK_EQ(bytes[2], std::uint8_t{0x00});
    MEDIA_CHECK_EQ(bytes[3], std::uint8_t{0x03});  // (16/4)-1 = 3
    MEDIA_CHECK_EQ(bytes[4], std::uint8_t{0x11});
    MEDIA_CHECK_EQ(bytes[5], std::uint8_t{0x22});
    MEDIA_CHECK_EQ(bytes[6], std::uint8_t{0x33});
    MEDIA_CHECK_EQ(bytes[7], std::uint8_t{0x44});
    MEDIA_CHECK_EQ(bytes[8], std::uint8_t{0x55});
    MEDIA_CHECK_EQ(bytes[9], std::uint8_t{0x66});
    MEDIA_CHECK_EQ(bytes[10], std::uint8_t{0x77});
    MEDIA_CHECK_EQ(bytes[11], std::uint8_t{0x88});
    MEDIA_CHECK_EQ(bytes[12], std::uint8_t{0x00});
    MEDIA_CHECK_EQ(bytes[13], std::uint8_t{0x64});  // PID=100
    MEDIA_CHECK_EQ(bytes[14], std::uint8_t{0x06});
    MEDIA_CHECK_EQ(bytes[15], std::uint8_t{0x16});  // BLP=0x0616

    const std::optional<NackPacket> parsed = ParseNackBytes(bytes);
    MEDIA_CHECK(parsed.has_value());
    if (parsed.has_value()) {
        MEDIA_CHECK_EQ(parsed->sender_ssrc, 0x11223344U);
        MEDIA_CHECK_EQ(parsed->media_ssrc, 0x55667788U);
        MEDIA_CHECK(SetOf(parsed->lost_seqs) == SetOf(nack.lost_seqs));
        MEDIA_CHECK_EQ(parsed->lost_seqs.size(), std::size_t{6});
    }
    std::printf("[nack] BLP bitmap: 6 seqs in one FCI (PID=100, BLP=0x0616)\n");
}

// ---------------------------------------------------------------------------
// 2. NACK：FCI 拆分边界与空列表
// ---------------------------------------------------------------------------

void TestNackFciSplitting() {
    // 17 个连续丢失恰好一个 FCI：PID + 16 个 BLP 位。
    const std::vector<std::uint8_t> exactly17 = EncodeNack(MakeNack(1, 2, [&] {
        std::vector<std::uint16_t> seqs;
        for (std::uint16_t i = 0; i < 17; ++i) {
            seqs.push_back(static_cast<std::uint16_t>(100 + i));
        }
        return seqs;
    }()));
    MEDIA_CHECK_EQ(exactly17.size(), std::size_t{16});
    MEDIA_CHECK_EQ(exactly17[13], std::uint8_t{100});
    MEDIA_CHECK_EQ(exactly17[14], std::uint8_t{0xFF});
    MEDIA_CHECK_EQ(exactly17[15], std::uint8_t{0xFF});

    // 18 个连续丢失 → 2 个 FCI：第二个 PID=117 只带 118。
    const std::vector<std::uint8_t> exactly18 = EncodeNack(MakeNack(1, 2, [&] {
        std::vector<std::uint16_t> seqs;
        for (std::uint16_t i = 0; i < 18; ++i) {
            seqs.push_back(static_cast<std::uint16_t>(100 + i));
        }
        return seqs;
    }()));
    MEDIA_CHECK_EQ(exactly18.size(), std::size_t{20});
    MEDIA_CHECK_EQ(exactly18[16], std::uint8_t{0x00});
    MEDIA_CHECK_EQ(exactly18[17], std::uint8_t{117});
    MEDIA_CHECK_EQ(exactly18[18], std::uint8_t{0x00});
    MEDIA_CHECK_EQ(exactly18[19], std::uint8_t{0x00});
    const std::optional<NackPacket> parsed18 = ParseNackBytes(exactly18);
    MEDIA_CHECK(parsed18.has_value());
    if (parsed18.has_value()) {
        MEDIA_CHECK(SetOf(parsed18->lost_seqs) == SeqRange(100, 18));
    }

    // 20 个连续丢失：第一 FCI 覆盖 100..116，第二 FCI 117..119。
    const std::vector<std::uint8_t> twenty = EncodeNack(MakeNack(1, 2, [&] {
        std::vector<std::uint16_t> seqs;
        for (std::uint16_t i = 0; i < 20; ++i) {
            seqs.push_back(static_cast<std::uint16_t>(100 + i));
        }
        return seqs;
    }()));
    MEDIA_CHECK_EQ(twenty.size(), std::size_t{20});
    MEDIA_CHECK_EQ(twenty[17], std::uint8_t{117});
    MEDIA_CHECK_EQ(twenty[19], std::uint8_t{0x03});  // 118,119

    // 空列表：只有 12B 头，length=2，解析出空集合。
    const std::vector<std::uint8_t> empty = EncodeNack(MakeNack(0xDEADBEEF, 0xFEEDFACE, {}));
    MEDIA_CHECK_EQ(empty.size(), std::size_t{12});
    MEDIA_CHECK_EQ(empty[3], std::uint8_t{0x02});
    const std::optional<NackPacket> parsed_empty = ParseNackBytes(empty);
    MEDIA_CHECK(parsed_empty.has_value());
    if (parsed_empty.has_value()) {
        MEDIA_CHECK(parsed_empty->lost_seqs.empty());
        MEDIA_CHECK_EQ(parsed_empty->sender_ssrc, 0xDEADBEEFu);
        MEDIA_CHECK_EQ(parsed_empty->media_ssrc, 0xFEEDFACEu);
    }

    // max_fci=1：40 个连续丢失只编码第一个 FCI（17 个 seq）。
    std::vector<std::uint16_t> forty;
    for (std::uint16_t i = 0; i < 40; ++i) {
        forty.push_back(static_cast<std::uint16_t>(100 + i));
    }
    const std::vector<std::uint8_t> truncated = EncodeNack(MakeNack(1, 2, forty), 1);
    MEDIA_CHECK_EQ(truncated.size(), std::size_t{16});
    const std::optional<NackPacket> parsed_truncated = ParseNackBytes(truncated);
    MEDIA_CHECK(parsed_truncated.has_value());
    if (parsed_truncated.has_value()) {
        MEDIA_CHECK(SetOf(parsed_truncated->lost_seqs) == SeqRange(100, 17));
    }
    std::printf("[nack] FCI split: 17->1, 18->2, 20->2, 40(max_fci=1)->17 seqs\n");
}

// ---------------------------------------------------------------------------
// 3. NACK：16 位回绕 / 乱序 / 重复
// ---------------------------------------------------------------------------

void TestNackWrapAndNormalization() {
    // 65534,65535,0,1 是循环意义下的连续 4 个 seq，必须压进一个 FCI。
    const std::vector<std::uint8_t> wrap =
        EncodeNack(MakeNack(7, 8, {65534, 65535, 0, 1}));
    MEDIA_CHECK_EQ(wrap.size(), std::size_t{16});
    MEDIA_CHECK_EQ(wrap[12], std::uint8_t{0xFF});
    MEDIA_CHECK_EQ(wrap[13], std::uint8_t{0xFE});  // PID=65534
    MEDIA_CHECK_EQ(wrap[14], std::uint8_t{0x00});
    MEDIA_CHECK_EQ(wrap[15], std::uint8_t{0x07});  // 65535,0,1
    const std::optional<NackPacket> parsed_wrap = ParseNackBytes(wrap);
    MEDIA_CHECK(parsed_wrap.has_value());
    if (parsed_wrap.has_value()) {
        MEDIA_CHECK(SetOf(parsed_wrap->lost_seqs) == SetOf({65534, 65535, 0, 1}));
    }

    // 跨回绕 20 个连续：65530..65535 + 0..13 → 2 个 FCI。
    std::vector<std::uint16_t> wrap20;
    for (std::uint16_t i = 0; i < 20; ++i) {
        wrap20.push_back(static_cast<std::uint16_t>(65530 + i));
    }
    const std::vector<std::uint8_t> wrap20_bytes = EncodeNack(MakeNack(1, 2, wrap20));
    MEDIA_CHECK_EQ(wrap20_bytes.size(), std::size_t{20});
    MEDIA_CHECK_EQ(wrap20_bytes[12], std::uint8_t{0xFF});
    MEDIA_CHECK_EQ(wrap20_bytes[13], std::uint8_t{0xFA});  // PID=65530
    MEDIA_CHECK_EQ(wrap20_bytes[15], std::uint8_t{0xFF});
    MEDIA_CHECK_EQ(wrap20_bytes[17], std::uint8_t{0x0B});  // 第二 PID=11
    MEDIA_CHECK_EQ(wrap20_bytes[19], std::uint8_t{0x03});  // 12,13
    const std::optional<NackPacket> parsed_wrap20 = ParseNackBytes(wrap20_bytes);
    MEDIA_CHECK(parsed_wrap20.has_value());
    if (parsed_wrap20.has_value()) {
        MEDIA_CHECK(SetOf(parsed_wrap20->lost_seqs) == SetOf(wrap20));
    }

    // 乱序 + 重复输入：{105,100,100,102,105} → 去重 {100,102,105}，bit1/bit5。
    const std::vector<std::uint8_t> normalized =
        EncodeNack(MakeNack(1, 2, {105, 100, 100, 102, 105}));
    MEDIA_CHECK_EQ(normalized.size(), std::size_t{16});
    MEDIA_CHECK_EQ(normalized[13], std::uint8_t{100});
    MEDIA_CHECK_EQ(normalized[15], std::uint8_t{0x12});
    const std::optional<NackPacket> parsed_normalized = ParseNackBytes(normalized);
    MEDIA_CHECK(parsed_normalized.has_value());
    if (parsed_normalized.has_value()) {
        MEDIA_CHECK(SetOf(parsed_normalized->lost_seqs) == SetOf({100, 102, 105}));
        MEDIA_CHECK_EQ(parsed_normalized->lost_seqs.size(), std::size_t{3});
    }
    std::printf("[nack] wrap: {65534,65535,0,1} -> one FCI PID=65534 BLP=0x0007\n");
}

// ---------------------------------------------------------------------------
// 4. NACK：非法报文拒绝
// ---------------------------------------------------------------------------

void TestNackMalformed() {
    const std::vector<std::uint8_t> good = EncodeNack(MakeNack(1, 2, {100, 102}));
    NackPacket out;
    out.sender_ssrc = 0xDEADBEEFU;
    out.media_ssrc = 0xCAFEBABEU;
    out.lost_seqs = {7, 8, 9};

    MEDIA_CHECK(!ParseNack(nullptr, good.size(), &out));
    MEDIA_CHECK(!ParseNack(good.data(), good.size(), nullptr));
    MEDIA_CHECK(!ParseNack(good.data(), 11, &out));

    std::vector<std::uint8_t> bad = good;
    bad[0] = 0x41;  // V=1
    MEDIA_CHECK(!ParseNack(bad.data(), bad.size(), &out));
    bad = good;
    bad[0] = 0x80;  // FMT=0
    MEDIA_CHECK(!ParseNack(bad.data(), bad.size(), &out));
    bad = good;
    bad[1] = 204;  // 不是 RTPFB
    MEDIA_CHECK(!ParseNack(bad.data(), bad.size(), &out));
    bad = good;
    bad[3] = 0x04;  // length 声明 20B，但缓冲只有 16B
    MEDIA_CHECK(!ParseNack(bad.data(), bad.size(), &out));
    bad = good;
    bad[2] = 0x00;
    bad[3] = 0x00;  // length=0 → total=4 < 12
    MEDIA_CHECK(!ParseNack(bad.data(), bad.size(), &out));

    // 失败时 out 必须保持原值。
    MEDIA_CHECK_EQ(out.sender_ssrc, 0xDEADBEEFU);
    MEDIA_CHECK_EQ(out.media_ssrc, 0xCAFEBABEU);
    MEDIA_CHECK_EQ(out.lost_seqs.size(), std::size_t{3});

    // 复合包场景：尾随其他 RTCP 块不影响本块解析（按 length 截断）。
    std::vector<std::uint8_t> compound = good;
    compound.insert(compound.end(), {0x81, 0xCE, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00});
    const std::optional<NackPacket> parsed_compound = ParseNackBytes(compound);
    MEDIA_CHECK(parsed_compound.has_value());
    if (parsed_compound.has_value()) {
        MEDIA_CHECK(SetOf(parsed_compound->lost_seqs) == SetOf({100, 102}));
    }
    std::printf("[nack] malformed: nullptr/short/V/FMT/PT/length rejected, out unchanged\n");
}

// ---------------------------------------------------------------------------
// 5. RTX：封装 / 解封装往返
// ---------------------------------------------------------------------------

void TestRtxRoundTrip() {
    const std::vector<std::uint8_t> payload = SequenceBytes(0x40, 20);
    const std::vector<std::uint8_t> original =
        BuildRtp(100, 9000, 0x11111111U, payload, false, 96);

    const RtxPacket rtx = MakeRtxPacket(original, 0x22222222U, 5, 96);
    MEDIA_CHECK(!rtx.original.empty());
    MEDIA_CHECK_EQ(rtx.rtx_ssrc, 0x22222222U);
    MEDIA_CHECK_EQ(rtx.rtx_seq, std::uint16_t{5});
    MEDIA_CHECK_EQ(rtx.payload_type, std::uint8_t{96});
    MEDIA_CHECK_EQ(rtx.marker, false);
    MEDIA_CHECK_EQ(rtx.osn, std::uint16_t{100});
    MEDIA_CHECK(rtx.original == original);

    const std::vector<std::uint8_t> encoded = EncodeRtxPacket(rtx);
    MEDIA_CHECK_EQ(encoded.size(), std::size_t{14} + original.size());
    MEDIA_CHECK_EQ(encoded[0], std::uint8_t{0x80});  // V=2
    MEDIA_CHECK_EQ(encoded[1], std::uint8_t{96});
    MEDIA_CHECK_EQ(encoded[2], std::uint8_t{0x00});
    MEDIA_CHECK_EQ(encoded[3], std::uint8_t{0x05});
    MEDIA_CHECK_EQ(encoded[4], std::uint8_t{0x00});
    MEDIA_CHECK_EQ(encoded[5], std::uint8_t{0x00});
    MEDIA_CHECK_EQ(encoded[6], std::uint8_t{0x23});
    MEDIA_CHECK_EQ(encoded[7], std::uint8_t{0x28});  // timestamp=9000
    MEDIA_CHECK_EQ(encoded[8], std::uint8_t{0x22});
    MEDIA_CHECK_EQ(encoded[9], std::uint8_t{0x22});
    MEDIA_CHECK_EQ(encoded[10], std::uint8_t{0x22});
    MEDIA_CHECK_EQ(encoded[11], std::uint8_t{0x22});
    MEDIA_CHECK_EQ(encoded[12], std::uint8_t{0x00});
    MEDIA_CHECK_EQ(encoded[13], std::uint8_t{0x64});  // OSN=100
    MEDIA_CHECK(std::equal(original.begin(), original.end(), encoded.begin() + 14));

    // 外层 RTX 头本身必须能被 RtpPacketView 解析（与 G1 的视图一致）。
    RtpPacketView outer;
    MEDIA_CHECK(RtpPacketView::Parse(encoded.data(), encoded.size(), &outer));
    MEDIA_CHECK_EQ(outer.sequence, std::uint16_t{5});
    MEDIA_CHECK_EQ(outer.payload_type, std::uint8_t{96});
    MEDIA_CHECK_EQ(outer.ssrc, 0x22222222U);
    MEDIA_CHECK_EQ(outer.timestamp, 9000U);
    MEDIA_CHECK_EQ(outer.payload_bytes, static_cast<std::int32_t>(2 + original.size()));

    RtxPacket parsed;
    MEDIA_CHECK(ParseRtxPacket(encoded.data(), encoded.size(), &parsed));
    MEDIA_CHECK_EQ(parsed.rtx_ssrc, 0x22222222U);
    MEDIA_CHECK_EQ(parsed.rtx_seq, std::uint16_t{5});
    MEDIA_CHECK_EQ(parsed.payload_type, std::uint8_t{96});
    MEDIA_CHECK_EQ(parsed.marker, false);
    MEDIA_CHECK_EQ(parsed.osn, std::uint16_t{100});
    MEDIA_CHECK(parsed.original == original);

    // marker 复制：原始包 M=1 时 RTX 外层 M 也应为 1。
    const std::vector<std::uint8_t> keyframe =
        BuildRtp(101, 9000, 0x11111111U, payload, true, 96);
    const RtxPacket marker_rtx = MakeRtxPacket(keyframe, 0x22222222U, 6, 96);
    const std::vector<std::uint8_t> marker_bytes = EncodeRtxPacket(marker_rtx);
    MEDIA_CHECK_EQ(marker_bytes[1], std::uint8_t{0xE0});  // M=1, PT=96
    RtxPacket marker_parsed;
    MEDIA_CHECK(ParseRtxPacket(marker_bytes.data(), marker_bytes.size(), &marker_parsed));
    MEDIA_CHECK_EQ(marker_parsed.marker, true);
    std::printf("[rtx] round trip: osn=100, rtx_ssrc=0x22222222, rtx_seq=5, marker copied\n");
}

// ---------------------------------------------------------------------------
// 6. RTX：带扩展 / padding / 回绕 / PT 截断
// ---------------------------------------------------------------------------

void TestRtxExtendedAndPadded() {
    const std::vector<std::uint8_t> payload = SequenceBytes(0x80, 16);
    const std::vector<std::uint8_t> extended =
        BuildRtpWithExtension(200, 12345, 0x01020304U, payload);
    const RtxPacket rtx = MakeRtxPacket(extended, 0xAABBCCDDU, 7, 97);
    const std::vector<std::uint8_t> bytes = EncodeRtxPacket(rtx);
    RtxPacket parsed;
    MEDIA_CHECK(ParseRtxPacket(bytes.data(), bytes.size(), &parsed));
    MEDIA_CHECK_EQ(parsed.osn, std::uint16_t{200});
    MEDIA_CHECK(parsed.original == extended);

    // 原始包带 padding：RTX 载荷里是完整原包（含 padding 字节）。
    const std::vector<std::uint8_t> padded = WithPadding(
        BuildRtp(201, 12346, 0x01020304U, payload, false, 96));
    const RtxPacket padded_rtx = MakeRtxPacket(padded, 0xAABBCCDDU, 8, 97);
    const std::vector<std::uint8_t> padded_bytes = EncodeRtxPacket(padded_rtx);
    RtxPacket padded_parsed;
    MEDIA_CHECK(ParseRtxPacket(padded_bytes.data(), padded_bytes.size(), &padded_parsed));
    MEDIA_CHECK_EQ(padded_parsed.osn, std::uint16_t{201});
    MEDIA_CHECK(padded_parsed.original == padded);

    // seq 回绕：原始包 seq=65535、RTX seq=0。
    const RtxPacket wrap_rtx = MakeRtxPacket(
        BuildRtp(65535, 1, 0x01020304U, payload, false, 96), 0xAABBCCDDU, 0, 97);
    MEDIA_CHECK_EQ(wrap_rtx.osn, std::uint16_t{65535});
    const std::vector<std::uint8_t> wrap_bytes = EncodeRtxPacket(wrap_rtx);
    RtxPacket wrap_parsed;
    MEDIA_CHECK(ParseRtxPacket(wrap_bytes.data(), wrap_bytes.size(), &wrap_parsed));
    MEDIA_CHECK_EQ(wrap_parsed.osn, std::uint16_t{65535});
    MEDIA_CHECK_EQ(wrap_parsed.rtx_seq, std::uint16_t{0});

    // PT 只保留 7 位（RTP 头 PT 字段宽度）。
    const RtxPacket pt_rtx = MakeRtxPacket(extended, 1, 1, 0xE0);
    MEDIA_CHECK_EQ(pt_rtx.payload_type, std::uint8_t{0x60});
    std::printf("[rtx] extended/padded/wrap original packets round-trip byte-exact\n");
}

// ---------------------------------------------------------------------------
// 7. RTX：非法输入拒绝
// ---------------------------------------------------------------------------

void TestRtxMalformed() {
    const std::vector<std::uint8_t> valid =
        BuildRtp(300, 7000, 0x12345678U, SequenceBytes(0x00, 8), false, 96);
    const RtxPacket rtx = MakeRtxPacket(valid, 0x87654321U, 9, 97);
    const std::vector<std::uint8_t> encoded = EncodeRtxPacket(rtx);
    MEDIA_CHECK(!encoded.empty());

    // MakeRtxPacket：空 / 非 RTP。
    MEDIA_CHECK(MakeRtxPacket({}, 1, 1, 96).original.empty());
    std::vector<std::uint8_t> not_rtp = valid;
    not_rtp[0] = 0x41;  // V=1
    MEDIA_CHECK(MakeRtxPacket(not_rtp, 1, 1, 96).original.empty());

    // EncodeRtxPacket：空原包 / OSN 不一致。
    RtxPacket empty;
    MEDIA_CHECK(EncodeRtxPacket(empty).empty());
    RtxPacket wrong_osn = rtx;
    wrong_osn.osn = static_cast<std::uint16_t>(rtx.osn + 1);
    MEDIA_CHECK(EncodeRtxPacket(wrong_osn).empty());

    RtxPacket out;
    out.rtx_seq = 0xBEEFU;
    out.original = {1, 2, 3};

    // ParseRtxPacket：nullptr / 截断 / 外层版本 / 内嵌版本 / OSN 不一致。
    MEDIA_CHECK(!ParseRtxPacket(nullptr, encoded.size(), &out));
    MEDIA_CHECK(!ParseRtxPacket(encoded.data(), encoded.size(), nullptr));
    MEDIA_CHECK(!ParseRtxPacket(encoded.data(), 13, &out));  // 载荷不足 2+12
    std::vector<std::uint8_t> bad = encoded;
    bad[0] = 0x41;
    MEDIA_CHECK(!ParseRtxPacket(bad.data(), bad.size(), &out));
    bad = encoded;
    bad[14] = 0x41;  // 内嵌原包 V=1
    MEDIA_CHECK(!ParseRtxPacket(bad.data(), bad.size(), &out));
    bad = encoded;
    bad[12] = 0x00;
    bad[13] = static_cast<std::uint8_t>(encoded[13] + 1U);  // OSN 与内嵌 seq 不一致
    MEDIA_CHECK(!ParseRtxPacket(bad.data(), bad.size(), &out));
    // 截断到内嵌头不足 12B（RTX 载荷 = 2B OSN + 11B）。
    MEDIA_CHECK(!ParseRtxPacket(encoded.data(), std::size_t{25}, &out));
    // 失败时 out 保持原值。
    MEDIA_CHECK_EQ(out.rtx_seq, std::uint16_t{0xBEEF});
    std::printf("[rtx] malformed: empty/non-RTP/OSN mismatch/truncated rejected\n");
}

// ---------------------------------------------------------------------------
// 8. RtxCache：命中、容量、老化、覆盖、序号回绕
// ---------------------------------------------------------------------------

void TestRtxCache() {
    RtxCacheConfig config;
    config.capacity = 4;
    config.max_age_ms = 100;
    config.rtx_ssrc = 0xABCDEF01U;
    config.rtx_payload_type = 97;
    config.first_rtx_seq = 1000;
    RtxCache cache(config);

    // 容量 4、写入 6 个（seq 10..15）：最旧两个被淘汰。
    const std::vector<std::uint8_t> payload = SequenceBytes(0x00, 8);
    for (std::uint16_t i = 0; i < 6; ++i) {
        const std::vector<std::uint8_t> packet = BuildRtp(
            static_cast<std::uint16_t>(10 + i), 1000 + i, 0x11111111U, payload, false, 96);
        MEDIA_CHECK(cache.Store(packet.data(), packet.size(), 0));
    }
    MEDIA_CHECK_EQ(cache.size(), std::size_t{4});
    MEDIA_CHECK_EQ(cache.capacity(), std::size_t{4});
    MEDIA_CHECK(!cache.Has(10, 0));
    MEDIA_CHECK(!cache.Has(11, 0));
    MEDIA_CHECK(cache.Has(12, 0));
    MEDIA_CHECK(cache.Has(15, 0));

    // OnNack：命中 12..15，未命中的 99 跳过，重复的 12 只生成一次。
    const std::vector<RtxPacket> retransmitted = cache.OnNack({12, 13, 14, 15, 99, 12}, 0);
    MEDIA_CHECK_EQ(retransmitted.size(), std::size_t{4});
    for (std::size_t i = 0; i < retransmitted.size(); ++i) {
        MEDIA_CHECK_EQ(retransmitted[i].osn, static_cast<std::uint16_t>(12 + i));
        MEDIA_CHECK_EQ(retransmitted[i].rtx_ssrc, 0xABCDEF01U);
        MEDIA_CHECK_EQ(retransmitted[i].payload_type, std::uint8_t{97});
        MEDIA_CHECK_EQ(retransmitted[i].rtx_seq, static_cast<std::uint16_t>(1000 + i));
        MEDIA_CHECK_EQ(retransmitted[i].original.size(), std::size_t{20});
    }
    // 未命中的 seq 不消耗 RTX 序号：下一次分配 1004。
    const std::vector<RtxPacket> again = cache.OnNack({15}, 0);
    MEDIA_CHECK_EQ(again.size(), std::size_t{1});
    MEDIA_CHECK_EQ(again[0].rtx_seq, std::uint16_t{1004});

    // 老化边界：存储于 t=1000、max_age=100；t=1100 仍有效，t=1101 过期。
    const std::vector<std::uint8_t> aged =
        BuildRtp(20, 2000, 0x11111111U, payload, false, 96);
    MEDIA_CHECK(cache.Store(aged.data(), aged.size(), 1000));
    MEDIA_CHECK(cache.Has(20, 1100));
    MEDIA_CHECK(!cache.Has(20, 1101));
    MEDIA_CHECK(cache.OnNack({20}, 1101).empty());

    // 同 seq 覆盖：容量不变，内容更新为最新一次 Store。
    RtxCache overwrite(config);
    const std::vector<std::uint8_t> first =
        BuildRtp(30, 1, 0x11111111U, SequenceBytes(0xAA, 4), false, 96);
    const std::vector<std::uint8_t> second =
        BuildRtp(30, 2, 0x11111111U, SequenceBytes(0xBB, 6), false, 96);
    MEDIA_CHECK(overwrite.Store(first.data(), first.size(), 0));
    MEDIA_CHECK(overwrite.Store(second.data(), second.size(), 0));
    MEDIA_CHECK_EQ(overwrite.size(), std::size_t{1});
    const std::vector<RtxPacket> overwritten = overwrite.OnNack({30}, 0);
    MEDIA_CHECK_EQ(overwritten.size(), std::size_t{1});
    MEDIA_CHECK(overwritten[0].original == second);

    // capacity==0：不缓存。
    RtxCacheConfig zero_config;
    zero_config.capacity = 0;
    RtxCache zero(zero_config);
    MEDIA_CHECK(!zero.Store(first.data(), first.size(), 0));
    MEDIA_CHECK_EQ(zero.size(), std::size_t{0});
    MEDIA_CHECK(zero.OnNack({30}, 0).empty());

    // max_age_ms==0：不老化（只受容量限制）。
    RtxCacheConfig forever_config;
    forever_config.capacity = 8;
    forever_config.max_age_ms = 0;
    RtxCache forever(forever_config);
    MEDIA_CHECK(forever.Store(first.data(), first.size(), 0));
    MEDIA_CHECK(forever.Has(30, 1000000));

    // RTX 序号回绕：first_rtx_seq=65535，两个包依次 65535、0。
    RtxCacheConfig wrap_config;
    wrap_config.capacity = 4;
    wrap_config.first_rtx_seq = 65535;
    RtxCache wrap_cache(wrap_config);
    MEDIA_CHECK(wrap_cache.Store(first.data(), first.size(), 0));
    MEDIA_CHECK(wrap_cache.Store(second.data(), second.size(), 0));
    const std::vector<std::uint8_t> other =
        BuildRtp(31, 3, 0x11111111U, payload, false, 96);
    MEDIA_CHECK(wrap_cache.Store(other.data(), other.size(), 0));
    const std::vector<RtxPacket> wrap_two = wrap_cache.OnNack({30, 31}, 0);
    MEDIA_CHECK_EQ(wrap_two.size(), std::size_t{2});
    if (wrap_two.size() == 2) {
        MEDIA_CHECK_EQ(wrap_two[0].rtx_seq, std::uint16_t{65535});
        MEDIA_CHECK_EQ(wrap_two[1].rtx_seq, std::uint16_t{0});
    }

    wrap_cache.Clear();
    MEDIA_CHECK_EQ(wrap_cache.size(), std::size_t{0});
    std::printf("[rtx-cache] capacity=4/evict, age 100ms boundary, overwrite, wrap seq\n");
}

// ---------------------------------------------------------------------------
// 9. NackGenerator：缺口、RTT 限速、迟到撤销
// ---------------------------------------------------------------------------

void TestNackGeneratorBasics() {
    NackGeneratorConfig config;
    config.reorder_window = 16;
    config.rtt_ms = 100;
    config.max_retries = 3;
    config.max_missing = 64;
    NackGenerator generator(config);

    MEDIA_CHECK(generator.OnPacket(100, 0).empty());  // 首包只建立基准
    MEDIA_CHECK_EQ(generator.missing_count(), std::size_t{0});

    // 102 到达 → 101 是缺口，立即请求。
    const std::vector<std::uint16_t> first = generator.OnPacket(102, 1);
    MEDIA_CHECK_EQ(first.size(), std::size_t{1});
    if (!first.empty()) {
        MEDIA_CHECK_EQ(first[0], std::uint16_t{101});
    }
    MEDIA_CHECK_EQ(generator.missing_count(), std::size_t{1});
    MEDIA_CHECK(generator.IsMissing(101));

    // 同一 RTT 内不重复请求。
    MEDIA_CHECK(generator.OnPacket(103, 2).empty());
    MEDIA_CHECK(generator.OnPacket(104, 50).empty());
    // 距上次请求 100ms → 允许重问。
    const std::vector<std::uint16_t> retry = generator.OnPacket(105, 101);
    MEDIA_CHECK_EQ(retry.size(), std::size_t{1});
    if (!retry.empty()) {
        MEDIA_CHECK_EQ(retry[0], std::uint16_t{101});
    }

    // 迟到撤销：101 在重排窗口内到达，缺失表清空且不再请求。
    NackGenerator cancel_gen(config);
    MEDIA_CHECK(cancel_gen.OnPacket(100, 0).empty());
    MEDIA_CHECK_EQ(cancel_gen.OnPacket(102, 1).size(), std::size_t{1});
    MEDIA_CHECK(cancel_gen.OnPacket(101, 2).empty());
    MEDIA_CHECK_EQ(cancel_gen.missing_count(), std::size_t{0});
    MEDIA_CHECK(!cancel_gen.IsMissing(101));
    MEDIA_CHECK(cancel_gen.OnPacket(103, 3).empty());

    // Cancel() 接口：FEC 已恢复的 seq 不应再被 NACK。
    NackGenerator fec_gen(config);
    MEDIA_CHECK(fec_gen.OnPacket(200, 0).empty());
    MEDIA_CHECK_EQ(fec_gen.OnPacket(202, 1).size(), std::size_t{1});
    fec_gen.Cancel(201);
    MEDIA_CHECK_EQ(fec_gen.missing_count(), std::size_t{0});
    MEDIA_CHECK(fec_gen.OnPacket(203, 200).empty());

    // 顺序 1000 包无丢包：全程静默。
    NackGenerator clean(config);
    std::size_t unexpected = 0;
    for (std::size_t i = 0; i < 1000; ++i) {
        const std::vector<std::uint16_t> requests =
            clean.OnPacket(static_cast<std::uint16_t>(1000 + i), i);
        unexpected += requests.size();
    }
    MEDIA_CHECK_EQ(unexpected, std::size_t{0});
    MEDIA_CHECK_EQ(clean.missing_count(), std::size_t{0});
    std::printf("[nack-gen] gap/immediate, RTT rate limit, late cancel, clean stream\n");
}

// ---------------------------------------------------------------------------
// 10. NackGenerator：重试上限、max_missing、窗口外迟到、回绕
// ---------------------------------------------------------------------------

void TestNackGeneratorLimits() {
    // 重试上限 2：101 只被请求 2 次，之后从缺失表移除。
    NackGeneratorConfig retry_config;
    retry_config.reorder_window = 16;
    retry_config.rtt_ms = 10;
    retry_config.max_retries = 2;
    retry_config.max_missing = 64;
    NackGenerator retry_gen(retry_config);
    MEDIA_CHECK(retry_gen.OnPacket(100, 0).empty());
    MEDIA_CHECK_EQ(retry_gen.OnPacket(102, 0).size(), std::size_t{1});
    MEDIA_CHECK_EQ(retry_gen.OnPacket(103, 10).size(), std::size_t{1});  // 第 2 次
    MEDIA_CHECK(retry_gen.OnPacket(104, 20).empty());                    // 达上限 → 移除
    MEDIA_CHECK_EQ(retry_gen.missing_count(), std::size_t{0});
    MEDIA_CHECK(retry_gen.OnPacket(105, 1000).empty());

    // max_missing=8：100 → 200 的巨大缺口只跟踪最近 8 个（192..199）。
    NackGeneratorConfig bounded_config;
    bounded_config.reorder_window = 16;
    bounded_config.rtt_ms = 100;
    bounded_config.max_retries = 3;
    bounded_config.max_missing = 8;
    NackGenerator bounded(bounded_config);
    MEDIA_CHECK(bounded.OnPacket(100, 0).empty());
    const std::vector<std::uint16_t> burst = bounded.OnPacket(200, 1);
    MEDIA_CHECK_EQ(burst.size(), std::size_t{8});
    MEDIA_CHECK(SetOf(burst) == SeqRange(192, 8));
    MEDIA_CHECK_EQ(bounded.missing_count(), std::size_t{8});

    // 重排窗口：距离 10 > 窗口 8 的迟到包不撤销；距离 1 的撤销。
    NackGeneratorConfig window_config;
    window_config.reorder_window = 8;
    window_config.rtt_ms = 100;
    window_config.max_retries = 3;
    window_config.max_missing = 256;
    NackGenerator window_gen(window_config);
    MEDIA_CHECK(window_gen.OnPacket(100, 0).empty());
    MEDIA_CHECK_EQ(window_gen.OnPacket(120, 1).size(), std::size_t{19});  // 101..119
    MEDIA_CHECK(window_gen.IsMissing(110));
    MEDIA_CHECK(window_gen.OnPacket(110, 2).empty());  // 窗口外：保留
    MEDIA_CHECK(window_gen.IsMissing(110));
    MEDIA_CHECK(window_gen.OnPacket(119, 3).empty());  // 窗口内：撤销
    MEDIA_CHECK(!window_gen.IsMissing(119));

    // 回绕：65534 之后 0 到达 → 缺 65535；65535 到达后撤销。
    NackGenerator wrap_gen(window_config);
    MEDIA_CHECK(wrap_gen.OnPacket(65534, 0).empty());
    const std::vector<std::uint16_t> wrap_requests = wrap_gen.OnPacket(0, 1);
    MEDIA_CHECK_EQ(wrap_requests.size(), std::size_t{1});
    if (!wrap_requests.empty()) {
        MEDIA_CHECK_EQ(wrap_requests[0], std::uint16_t{65535});
    }
    MEDIA_CHECK(wrap_gen.OnPacket(65535, 2).empty());
    MEDIA_CHECK_EQ(wrap_gen.missing_count(), std::size_t{0});
    // 之后 2 到达 → 缺 1。
    const std::vector<std::uint16_t> after_wrap = wrap_gen.OnPacket(2, 3);
    MEDIA_CHECK_EQ(after_wrap.size(), std::size_t{1});
    if (!after_wrap.empty()) {
        MEDIA_CHECK_EQ(after_wrap[0], std::uint16_t{1});
    }
    std::printf("[nack-gen] retry cap, max_missing=8, reorder window, 65535->0 wrap\n");
}

// ---------------------------------------------------------------------------
// 11. 与 rtp_packet.hpp 的 seq 计算一致
// ---------------------------------------------------------------------------

void TestRtpPacketConsistency() {
    // RTP 头里的 seq == RTX 的 OSN == NACK 请求的 seq。
    const std::vector<std::uint8_t> original =
        BuildRtp(5001, 99, 0x0A0B0C0DU, SequenceBytes(0x10, 10), false, 96);
    RtpPacketView view;
    MEDIA_CHECK(RtpPacketView::Parse(original.data(), original.size(), &view));
    MEDIA_CHECK_EQ(view.sequence, std::uint16_t{5001});

    const RtxPacket rtx = MakeRtxPacket(original, 0x0D0C0B0AU, 1, 97);
    MEDIA_CHECK_EQ(rtx.osn, view.sequence);

    const std::vector<std::uint8_t> rtx_bytes = EncodeRtxPacket(rtx);
    RtxPacket parsed_rtx;
    MEDIA_CHECK(ParseRtxPacket(rtx_bytes.data(), rtx_bytes.size(), &parsed_rtx));
    RtpPacketView inner;
    MEDIA_CHECK(RtpPacketView::Parse(parsed_rtx.original.data(), parsed_rtx.original.size(),
                                     &inner));
    MEDIA_CHECK_EQ(inner.sequence, parsed_rtx.osn);

    // NackGenerator 喂 RtpPacketView 解析出的 seq，请求的正是 RTP 头 seq 的缺口。
    NackGeneratorConfig config;
    config.reorder_window = 16;
    config.rtt_ms = 100;
    config.max_retries = 3;
    config.max_missing = 64;
    NackGenerator generator(config);
    const std::vector<std::uint8_t> first_packet =
        BuildRtp(5000, 98, 0x0A0B0C0DU, SequenceBytes(0x20, 4), false, 96);
    const std::vector<std::uint8_t> gap_packet =
        BuildRtp(5002, 100, 0x0A0B0C0DU, SequenceBytes(0x30, 4), false, 96);
    RtpPacketView first_view;
    RtpPacketView gap_view;
    MEDIA_CHECK(RtpPacketView::Parse(first_packet.data(), first_packet.size(), &first_view));
    MEDIA_CHECK(RtpPacketView::Parse(gap_packet.data(), gap_packet.size(), &gap_view));
    MEDIA_CHECK(generator.OnPacket(first_view.sequence, 0).empty());
    const std::vector<std::uint16_t> requests = generator.OnPacket(gap_view.sequence, 1);
    MEDIA_CHECK_EQ(requests.size(), std::size_t{1});
    if (!requests.empty()) {
        MEDIA_CHECK_EQ(requests[0], std::uint16_t{5001});
        MEDIA_CHECK_EQ(requests[0], static_cast<std::uint16_t>(first_view.sequence + 1U));
    }

    // 回绕：RTP seq 65535 之后 1 到达，缺 0；NACK 请求 0 必须能被 EncodeNack 表达。
    NackGenerator wrap_gen(config);
    MEDIA_CHECK(wrap_gen.OnPacket(65535, 0).empty());
    const std::vector<std::uint16_t> wrap_requests = wrap_gen.OnPacket(1, 1);
    MEDIA_CHECK_EQ(wrap_requests.size(), std::size_t{1});
    if (!wrap_requests.empty()) {
        MEDIA_CHECK_EQ(wrap_requests[0], std::uint16_t{0});
    }
    MEDIA_CHECK_EQ(wrap_requests.size(), std::size_t{1});
    const std::vector<std::uint8_t> nack_bytes =
        EncodeNack(MakeNack(1, 2, wrap_requests));
    const std::optional<NackPacket> parsed_nack = ParseNackBytes(nack_bytes);
    MEDIA_CHECK(parsed_nack.has_value());
    if (parsed_nack.has_value()) {
        MEDIA_CHECK(SetOf(parsed_nack->lost_seqs) == SetOf(wrap_requests));
    }
    std::printf("[consistency] RTP seq == RTX osn == NACK seq (incl. 65535->0)\n");
}

// ---------------------------------------------------------------------------
// 12. 压测：NACK 编解码 + RTX 往返 + NackGenerator 1e5 包
// ---------------------------------------------------------------------------

void TestStress() {
    std::uint32_t x = 0x2468ACE0U;
    auto next = [&x]() {
        x ^= x << 13U;
        x ^= x >> 17U;
        x ^= x << 5U;
        return x;
    };

    // NACK 编解码：1e4 次随机集合往返。
    std::size_t nack_mismatch = 0;
    std::size_t nack_bytes_total = 0;
    for (std::size_t round = 0; round < 10000; ++round) {
        const std::size_t count = next() % 200U;
        std::vector<std::uint16_t> seqs;
        seqs.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            seqs.push_back(static_cast<std::uint16_t>(next()));
        }
        const NackPacket nack = MakeNack(next(), next(), seqs);
        const std::vector<std::uint8_t> bytes = EncodeNack(nack, 0);
        nack_bytes_total += bytes.size();
        const std::optional<NackPacket> parsed = ParseNackBytes(bytes);
        if (!parsed.has_value() || SetOf(parsed->lost_seqs) != SetOf(seqs) ||
            parsed->sender_ssrc != nack.sender_ssrc || parsed->media_ssrc != nack.media_ssrc) {
            ++nack_mismatch;
        }
    }
    MEDIA_CHECK_EQ(nack_mismatch, std::size_t{0});
    MEDIA_CHECK_GE(nack_bytes_total, std::size_t{10000} * 12);

    // RTX 往返：1e4 次随机包长/seq。
    std::size_t rtx_mismatch = 0;
    std::size_t rtx_payload_total = 0;
    for (std::size_t round = 0; round < 10000; ++round) {
        const std::size_t payload_size = static_cast<std::size_t>(next() % 1200U);
        std::vector<std::uint8_t> payload(payload_size);
        for (std::size_t i = 0; i < payload_size; ++i) {
            payload[i] = static_cast<std::uint8_t>(next() & 0xFFU);
        }
        const std::uint16_t seq = static_cast<std::uint16_t>(next());
        const std::vector<std::uint8_t> original =
            BuildRtp(seq, next(), next(), payload, (next() & 1U) != 0U, 96);
        const RtxPacket rtx =
            MakeRtxPacket(original, next(), static_cast<std::uint16_t>(next()), 97);
        const std::vector<std::uint8_t> bytes = EncodeRtxPacket(rtx);
        RtxPacket parsed;
        if (bytes.empty() || !ParseRtxPacket(bytes.data(), bytes.size(), &parsed) ||
            parsed.original != original || parsed.osn != seq || parsed.rtx_seq != rtx.rtx_seq ||
            parsed.rtx_ssrc != rtx.rtx_ssrc) {
            ++rtx_mismatch;
        } else {
            rtx_payload_total += original.size();
        }
    }
    MEDIA_CHECK_EQ(rtx_mismatch, std::size_t{0});
    MEDIA_CHECK_GE(rtx_payload_total, std::size_t{10000} * 12);

    // NackGenerator：1e5 包、5% 丢包、每 32 个到达包块内逆序。
    constexpr std::size_t kPackets = 100000;
    NackGeneratorConfig config;
    config.reorder_window = 64;
    config.rtt_ms = 100;
    config.max_retries = 10;
    config.max_missing = 1024;
    NackGenerator generator(config);

    std::vector<bool> lost(kPackets, false);
    std::vector<std::uint16_t> arrivals;
    arrivals.reserve(kPackets);
    for (std::size_t i = 0; i < kPackets; ++i) {
        if ((next() % 100U) < 5U) {
            lost[i] = true;
        } else {
            arrivals.push_back(static_cast<std::uint16_t>(i));
        }
    }
    for (std::size_t base = 0; base + 32U <= arrivals.size(); base += 32U) {
        std::reverse(arrivals.begin() + static_cast<std::ptrdiff_t>(base),
                     arrivals.begin() + static_cast<std::ptrdiff_t>(base + 32U));
    }

    std::vector<std::vector<std::uint64_t>> request_times(kPackets);
    std::size_t duplicate_in_call = 0;
    std::size_t request_count = 0;
    std::uint64_t now = 0;
    for (const std::uint16_t seq : arrivals) {
        const std::vector<std::uint16_t> requests = generator.OnPacket(seq, now);
        const std::set<std::uint16_t> unique(requests.begin(), requests.end());
        if (unique.size() != requests.size()) {
            ++duplicate_in_call;
        }
        for (const std::uint16_t request : requests) {
            request_times[request].push_back(now);
            ++request_count;
        }
        ++now;
    }
    MEDIA_CHECK_EQ(duplicate_in_call, std::size_t{0});

    // 限速：同一 seq 相邻两次请求的间隔必须 >= rtt_ms。
    std::size_t rate_violations = 0;
    for (const auto& times : request_times) {
        for (std::size_t i = 1; i < times.size(); ++i) {
            if (times[i] - times[i - 1U] < config.rtt_ms) {
                ++rate_violations;
            }
        }
    }
    MEDIA_CHECK_EQ(rate_violations, std::size_t{0});

    // 覆盖：除末尾一个重排窗口外，每个丢失 seq 至少被请求一次。
    std::size_t uncovered = 0;
    std::size_t lost_count = 0;
    for (std::size_t i = 0; i < kPackets; ++i) {
        if (lost[i]) {
            ++lost_count;
        }
    }
    // seq 超过 16 位后会回绕，request_times 用 uint16 索引；覆盖检查只看前 65536 个。
    for (std::size_t i = 0; i + config.reorder_window + 1U < 65536U; ++i) {
        if (lost[i] && request_times[i].empty()) {
            ++uncovered;
        }
    }
    MEDIA_CHECK_EQ(uncovered, std::size_t{0});
    MEDIA_CHECK_GE(lost_count, std::size_t{4000});
    MEDIA_CHECK_GE(request_count, lost_count);
    std::printf("[stress] nack codec 1e4, rtx 1e4, generator 1e5 packets "
                "(lost=%zu, requests=%zu, rate violations=0)\n",
                lost_count, request_count);
}

}  // namespace

int main() {
    std::printf("[rtx] G5 RTP RTX + NACK (RFC 4585 / RFC 4588)\n");
    TestNackBlpBitmap();
    TestNackFciSplitting();
    TestNackWrapAndNormalization();
    TestNackMalformed();
    TestRtxRoundTrip();
    TestRtxExtendedAndPadded();
    TestRtxMalformed();
    TestRtxCache();
    TestNackGeneratorBasics();
    TestNackGeneratorLimits();
    TestRtpPacketConsistency();
    TestStress();
    return media_test::Finish("test_rtx");
}
