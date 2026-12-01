/**
 * @file test_rtcp.cpp
 * @brief G7 + G9 的单元测试：RTCP 复合包（SR/RR/SDES/BYE + NACK 块）、SRTCP
 *        （E + 31 位 index + HMAC-SHA1-80/32）、RTT 估计（LSR/DLSR）与
 *        NACK 调度的 RTT/2 等待窗。
 *
 * @details 覆盖：
 *  1. **四种标准块**：SR（0/1/31 个报告块、负累计丢失、NTP 回绕）、RR（空报告、
 *     多报告块）、SDES（CNAME 长度 1/3/4/5/255、未知 item、chunk 对齐）、
 *     BYE（0/31 个 SSRC、reason 对齐）的字段往返与字节级往返。
 *  2. **复合包**：SR+SDES+NACK+BYE+RR 五块串联；逐块 `length` 字段与总长校验；
 *     解析后再编码逐字节一致。
 *  3. **非法输入**：空/短/非 4 倍数、length 越界、RC 与报告块数不一致、
 *     SDES 缺终止符、BYE reason 越界、padding 非法；失败时输出不被修改。
 *  4. **NACK 与 RTCP**：`EncodeNackRtcp` 与 G5 `EncodeNack` 字节级一致；复合包
 *     中的 NACK 解回 seq 列表；PT=205 但 FMT≠1 的块保留为 raw（不误判）。
 *  5. **SRTCP**：openssl/hmac 独立参考向量（KDF + 密文 + tag）；固定 master key/salt
 *     的加密/解密往返；`E=1`/`E=0`；index
 *     0/0x7FFFFFFF；`_80` 与 `_32` 两种 tag；`PeekIndex`；G6 material 的四向
 *     选段互通与方向错配拒绝；SRTCP 与 SRTP 的 session key 必须不同。
 *  6. **SRTCP 篡改拒绝**：密文/头/tag/trailer/index 各改 1 位、截断、错误 key、
 *     未安装 key、非 RTCP、profile 不支持；E=0 包改 1 字节也必须拒绝。
 *  7. **RTT**：LSR/DLSR 已知值（1000ms）、SRTT 平滑（1000→938）、
 *     `MakeDlsr`/`MakeLsSr` 边界、SR→RR→报告块的端到端。
 *  8. **NackScheduler**：首包基准、新缺口立即请求、同一 seq 在 RTT 内不重复、
 *      RTT/2 等待窗（50ms）、`UpdateRtt` 钳制与缺失清空后重建、重试上限、
 *      `BuildNackCompound` 与 RTCP 解析一致。
 *  9. **压测**：1e4 随机复合包往返、1e4 SRTCP 往返 + 1e3 篡改拒绝、
 *     1e5 包/1% 丢包下的 NackScheduler（记录每次请求时刻，断言同一 seq 的
 *     两次请求间隔 ≥ RTT）。
 *
 * 随机性：固定种子 xorshift64*，不使用系统随机数/真实时钟；测试可重复。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "go2cpp/media/rtcp_packet.hpp"
#include "go2cpp/media/rtcp_scheduler.hpp"
#include "go2cpp/media/rtp_packet.hpp"
#include "go2cpp/media/srtcp.hpp"
#include "go2cpp/media/srtp.hpp"
#include "media_test_util.hpp"

namespace {

using namespace go2cpp::media;

// ---------------------------------------------------------------------------
// 辅助：字节序、随机数、固定密钥
// ---------------------------------------------------------------------------

std::uint16_t ReadBe16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8U) | data[1]);
}

std::uint32_t ReadBe32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) | static_cast<std::uint32_t>(data[3]);
}

void WriteBe32(std::vector<std::uint8_t>* out, std::uint32_t value) {
    out->push_back(static_cast<std::uint8_t>(value >> 24U));
    out->push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    out->push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out->push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

/// @brief 确定性 xorshift64*（测试可重复，不依赖 std::random 的实现差异）。
class Rng {
  public:
    explicit Rng(std::uint64_t seed) : state_(seed == 0 ? 0x9E3779B97F4A7C15ULL : seed) {}

    std::uint64_t Next() {
        state_ ^= state_ >> 12U;
        state_ ^= state_ << 25U;
        state_ ^= state_ >> 27U;
        return state_ * 0x2545F4914F6CDD1DULL;
    }

    std::uint32_t Below(std::uint32_t bound) {
        return bound == 0 ? 0 : static_cast<std::uint32_t>(Next() % bound);
    }

    std::uint8_t Byte() { return static_cast<std::uint8_t>(Next() & 0xFFU); }

  private:
    std::uint64_t state_;
};

/// @brief RFC 3711 附录 B.3 的 master key（与 G8 测试共用，便于对拍）。
std::array<std::uint8_t, 16> MasterKey() {
    return {0xE1, 0xF9, 0x7A, 0x0D, 0x3E, 0x01, 0x8B, 0xE0,
            0xD6, 0x4F, 0xA3, 0x2C, 0x06, 0xDE, 0x41, 0x39};
}

/// @brief RFC 3711 附录 B.3 的 master salt（14 字节）。
std::array<std::uint8_t, 14> MasterSalt() {
    return {0x0E, 0xC6, 0x75, 0xAD, 0x49, 0x8A, 0xFE,
            0xEB, 0xB6, 0x96, 0x0B, 0x3A, 0xAB, 0xE6};
}

/// @brief 另一个 master key（错误密钥场景）。
std::array<std::uint8_t, 16> OtherMasterKey() {
    std::array<std::uint8_t, 16> key = MasterKey();
    key[0] ^= 0xFFU;
    return key;
}

// ---------------------------------------------------------------------------
// 块构造
// ---------------------------------------------------------------------------

RtcpReportBlock MakeReportBlock(std::uint32_t ssrc, std::uint8_t fraction, std::int32_t lost,
                                std::uint32_t highest, std::uint32_t jitter, std::uint32_t lsr,
                                std::uint32_t dlsr) {
    RtcpReportBlock block;
    block.ssrc = ssrc;
    block.fraction_lost = fraction;
    block.cumulative_lost = lost;
    block.extended_highest_sequence = highest;
    block.jitter = jitter;
    block.last_sr = lsr;
    block.delay_since_last_sr = dlsr;
    return block;
}

RtcpSenderReport MakeSenderReport() {
    RtcpSenderReport sr;
    sr.sender_ssrc = 0x11223344U;
    sr.ntp_seconds = 0x00010002U;
    sr.ntp_fractions = 0x80004000U;
    sr.rtp_timestamp = 0xDEADBEEFU;
    sr.packet_count = 0x01020304U;
    sr.octet_count = 0xFFFFFFFFU;
    sr.report_blocks.push_back(MakeReportBlock(0xA0A0A0A0U, 25, -7, 0x12345678U, 99,
                                               0x55667788U, 0x00008000U));
    return sr;
}

RtcpReceiverReport MakeReceiverReport() {
    RtcpReceiverReport rr;
    rr.reporter_ssrc = 0x55667788U;
    rr.report_blocks.push_back(MakeReportBlock(0x01020304U, 0, 0, 0x00010000U, 0, 0, 0));
    rr.report_blocks.push_back(MakeReportBlock(0x99999999U, 255, 0x7FFFFF, 0xFFFFFFFFU,
                                               0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFFU));
    return rr;
}

RtcpSdes MakeSdes() {
    RtcpSdes sdes;
    RtcpSdesChunk first;
    first.ssrc = 0x11223344U;
    first.items.push_back(RtcpSdesItem{kRtcpSdesCnameItemType, "cname-a"});
    RtcpSdesChunk second;
    second.ssrc = 0x55667788U;
    second.items.push_back(RtcpSdesItem{kRtcpSdesCnameItemType, "b"});
    second.items.push_back(RtcpSdesItem{7, "unknown-item"});  // 未知 item 也必须往返。
    sdes.chunks.push_back(std::move(first));
    sdes.chunks.push_back(std::move(second));
    return sdes;
}

RtcpBye MakeBye() {
    RtcpBye bye;
    bye.ssrcs = {0x11223344U, 0x55667788U};
    bye.reason = "hi";  // 1 + 2 = 3 → 需要 1 字节 padding。
    return bye;
}

NackPacket MakeNack() {
    NackPacket nack;
    nack.sender_ssrc = 0xCAFEBABEU;
    nack.media_ssrc = 0x12345678U;
    nack.lost_seqs = {101, 103, 104, 105};
    return nack;
}

std::vector<RtcpPacket> MakeFixture() {
    std::vector<RtcpPacket> packets;
    // 固定 5 个元素：预分配容量，避免 push_back 扩容重分配路径上 GCC 13 在
    // -std=c++20 对 std::variant 内联移动构造的 -Wmaybe-uninitialized 误报。
    packets.reserve(5);
    packets.push_back(RtcpPacket{MakeSenderReport()});
    packets.push_back(RtcpPacket{MakeSdes()});
    packets.push_back(RtcpPacket{MakeNack()});
    packets.push_back(RtcpPacket{MakeBye()});
    packets.push_back(RtcpPacket{MakeReceiverReport()});
    return packets;
}

// ---------------------------------------------------------------------------
// SRTCP 辅助
// ---------------------------------------------------------------------------

SrtcpSession MakeSrtcp(std::array<std::uint8_t, 16> key = MasterKey(),
                       SrtpProfile profile = kAesCm128HmacSha1_80) {
    SrtcpSession session(profile);
    const std::array<std::uint8_t, 14> salt = MasterSalt();
    const bool ok = session.SetMasterKey(key.data(), key.size(), salt.data(), salt.size());
    MEDIA_CHECK(ok);
    return session;
}

/// @brief 手工构造一个 E=0 的 SRTCP 包（明文 + trailer + HMAC tag）。
std::vector<std::uint8_t> MakePlainSrtcp(const SrtcpSessionKeys& keys,
                                         const std::vector<std::uint8_t>& rtcp_packet,
                                         std::uint32_t index, std::size_t tag_bytes) {
    std::vector<std::uint8_t> out = rtcp_packet;
    WriteBe32(&out, index & kSrtcpMaxIndex);  // E=0
    std::array<std::uint8_t, kSrtpFullTagBytes> mac{};
    SrtpHmacSha1(keys.auth_key.data(), keys.auth_key.size(), out.data(), out.size(), mac.data());
    out.insert(out.end(), mac.begin(), mac.begin() + static_cast<std::ptrdiff_t>(tag_bytes));
    return out;
}

/// @brief 构造一个合法的复合包（SR + SDES + NACK + BYE），用于 SRTCP 往返。
std::vector<std::uint8_t> FixtureCompoundBytes() {
    return EncodeCompound(MakeFixture());
}

// ---------------------------------------------------------------------------
// 1. 四种标准块
// ---------------------------------------------------------------------------

void TestSenderReportRoundTrip() {
    // 空报告块。
    RtcpSenderReport empty;
    empty.sender_ssrc = 0x01020304U;
    empty.ntp_seconds = 1;
    empty.ntp_fractions = 2;
    empty.rtp_timestamp = 3;
    empty.packet_count = 4;
    empty.octet_count = 5;

    const std::vector<std::uint8_t> empty_bytes = EncodeRtcpPacket(RtcpPacket{empty});
    MEDIA_CHECK_EQ(empty_bytes.size(), std::size_t{28});
    MEDIA_CHECK_EQ(static_cast<int>(empty_bytes[0]), 0x80);  // V=2、RC=0。
    MEDIA_CHECK_EQ(static_cast<int>(empty_bytes[1]), 200);
    MEDIA_CHECK_EQ(ReadBe16(empty_bytes.data() + 2U), std::uint16_t{6});  // (6+1)*4 = 28。
    RtcpPacket parsed;
    MEDIA_CHECK(ParseRtcpPacket(empty_bytes.data(), empty_bytes.size(), &parsed));
    MEDIA_CHECK(std::holds_alternative<RtcpSenderReport>(parsed.body));
    MEDIA_CHECK(std::get<RtcpSenderReport>(parsed.body) == empty);

    // 1 个报告块（含负 cumulative_lost）。
    const RtcpSenderReport sr = MakeSenderReport();
    const std::vector<std::uint8_t> bytes = EncodeRtcpPacket(RtcpPacket{sr});
    MEDIA_CHECK_EQ(bytes.size(), std::size_t{28 + 24});
    MEDIA_CHECK_EQ(static_cast<int>(bytes[0]), 0x81);  // RC=1。
    MEDIA_CHECK(ParseRtcpPacket(bytes.data(), bytes.size(), &parsed));
    MEDIA_CHECK(std::get<RtcpSenderReport>(parsed.body) == sr);
    MEDIA_CHECK_EQ(std::get<RtcpSenderReport>(parsed.body).report_blocks[0].cumulative_lost,
                   std::int32_t{-7});

    // 31 个报告块（RC 上限）。
    RtcpSenderReport many = sr;
    many.report_blocks.clear();
    for (std::uint32_t i = 0; i < 31; ++i) {
        many.report_blocks.push_back(MakeReportBlock(i, static_cast<std::uint8_t>(i),
                                                     static_cast<std::int32_t>(i) - 15, i, i, i, i));
    }
    const std::vector<std::uint8_t> many_bytes = EncodeRtcpPacket(RtcpPacket{many});
    MEDIA_CHECK_EQ(many_bytes.size(), std::size_t{28 + 24 * 31});
    MEDIA_CHECK_EQ(static_cast<int>(many_bytes[0]), 0x9F);  // V=2、RC=31。
    MEDIA_CHECK(ParseRtcpPacket(many_bytes.data(), many_bytes.size(), &parsed));
    MEDIA_CHECK(std::get<RtcpSenderReport>(parsed.body) == many);

    // 32 个报告块 → 编码拒绝。
    RtcpSenderReport too_many = many;
    too_many.report_blocks.push_back(MakeReportBlock(0, 0, 0, 0, 0, 0, 0));
    MEDIA_CHECK(EncodeRtcpPacket(RtcpPacket{too_many}).empty());

    // RC 与 length 不一致 → 解析拒绝（把 RC 改成 2，但包里只有 1 个块）。
    std::vector<std::uint8_t> tampered = bytes;
    tampered[0] = static_cast<std::uint8_t>(0x82);
    MEDIA_CHECK(!ParseRtcpPacket(tampered.data(), tampered.size(), &parsed));

    // length 少 4 字节 → 拒绝。
    std::vector<std::uint8_t> short_length = bytes;
    short_length[3] = static_cast<std::uint8_t>(ReadBe16(short_length.data() + 2U) - 1U);
    MEDIA_CHECK(!ParseRtcpPacket(short_length.data(), short_length.size(), &parsed));
}

void TestReceiverReportRoundTrip() {
    RtcpReceiverReport empty;
    empty.reporter_ssrc = 0xAABBCCDDU;
    const std::vector<std::uint8_t> empty_bytes = EncodeRtcpPacket(RtcpPacket{empty});
    MEDIA_CHECK_EQ(empty_bytes.size(), std::size_t{8});
    MEDIA_CHECK_EQ(static_cast<int>(empty_bytes[1]), 201);
    RtcpPacket parsed;
    MEDIA_CHECK(ParseRtcpPacket(empty_bytes.data(), empty_bytes.size(), &parsed));
    MEDIA_CHECK(std::get<RtcpReceiverReport>(parsed.body) == empty);

    const RtcpReceiverReport rr = MakeReceiverReport();
    const std::vector<std::uint8_t> bytes = EncodeRtcpPacket(RtcpPacket{rr});
    MEDIA_CHECK_EQ(bytes.size(), std::size_t{8 + 24 * 2});
    MEDIA_CHECK_EQ(static_cast<int>(bytes[0]), 0x82);
    MEDIA_CHECK(ParseRtcpPacket(bytes.data(), bytes.size(), &parsed));
    MEDIA_CHECK(std::get<RtcpReceiverReport>(parsed.body) == rr);
    MEDIA_CHECK_EQ(std::get<RtcpReceiverReport>(parsed.body).report_blocks[1].cumulative_lost,
                   std::int32_t{0x7FFFFF});

    // 字节级往返：Parse → Encode 必须逐字节相同。
    std::vector<std::uint8_t> reencoded = EncodeRtcpPacket(parsed);
    MEDIA_CHECK(reencoded == bytes);
}

void TestSdesRoundTrip() {
    RtcpSdes sdes;
    RtcpSdesChunk chunk;
    chunk.ssrc = 0x01020304U;
    // CNAME 长度 1/3/4/5：覆盖 chunk 对齐的 4 种余数。
    for (const char* cname : {"a", "abc", "abcd", "abcde"}) {
        RtcpSdesItem item;
        item.item_type = kRtcpSdesCnameItemType;
        item.value = cname;
        chunk.items.push_back(std::move(item));
    }
    sdes.chunks.push_back(chunk);

    const std::vector<std::uint8_t> bytes = EncodeRtcpPacket(RtcpPacket{sdes});
    MEDIA_CHECK_EQ(bytes.size() % 4U, std::size_t{0});
    MEDIA_CHECK_EQ(static_cast<int>(bytes[0]), 0x81);  // SC=1。
    RtcpPacket parsed;
    MEDIA_CHECK(ParseRtcpPacket(bytes.data(), bytes.size(), &parsed));
    MEDIA_CHECK(std::get<RtcpSdes>(parsed.body) == sdes);
    MEDIA_CHECK_EQ(RtcpSdesCname(std::get<RtcpSdes>(parsed.body).chunks[0]), std::string_view{"a"});

    // 255 字节 CNAME（item 长度上限）。
    RtcpSdes long_sdes;
    RtcpSdesChunk long_chunk;
    long_chunk.ssrc = 0xFFFFFFFFU;
    long_chunk.items.push_back(RtcpSdesItem{kRtcpSdesCnameItemType, std::string(255, 'x')});
    long_sdes.chunks.push_back(std::move(long_chunk));
    const std::vector<std::uint8_t> long_bytes = EncodeRtcpPacket(RtcpPacket{long_sdes});
    MEDIA_CHECK_EQ(long_bytes.size() % 4U, std::size_t{0});
    MEDIA_CHECK(ParseRtcpPacket(long_bytes.data(), long_bytes.size(), &parsed));
    MEDIA_CHECK(std::get<RtcpSdes>(parsed.body) == long_sdes);

    // 256 字节 → 拒绝。
    RtcpSdes too_long;
    RtcpSdesChunk too_long_chunk;
    too_long_chunk.ssrc = 1;
    too_long_chunk.items.push_back(RtcpSdesItem{kRtcpSdesCnameItemType, std::string(256, 'x')});
    too_long.chunks.push_back(std::move(too_long_chunk));
    MEDIA_CHECK(EncodeRtcpPacket(RtcpPacket{too_long}).empty());

    // item type=0 是终止符，不允许出现在 item 列表里。
    RtcpSdes zero_item;
    RtcpSdesChunk zero_chunk;
    zero_chunk.ssrc = 1;
    zero_chunk.items.push_back(RtcpSdesItem{kRtcpSdesEndItemType, "bad"});
    zero_item.chunks.push_back(std::move(zero_chunk));
    MEDIA_CHECK(EncodeRtcpPacket(RtcpPacket{zero_item}).empty());

    // 空 SDES（0 chunk）：4 字节头，解析回来 0 chunk。
    RtcpSdes empty_sdes;
    const std::vector<std::uint8_t> empty_bytes = EncodeRtcpPacket(RtcpPacket{empty_sdes});
    MEDIA_CHECK_EQ(empty_bytes.size(), std::size_t{4});
    MEDIA_CHECK(ParseRtcpPacket(empty_bytes.data(), empty_bytes.size(), &parsed));
    MEDIA_CHECK(std::get<RtcpSdes>(parsed.body).chunks.empty());

    // 截断到 8 字节（只剩头 + SSRC）并同步 length → chunk 缺终止符/越界。
    std::vector<std::uint8_t> truncated(bytes.begin(), bytes.begin() + 8);
    truncated[3] = 1;  // (1+1)*4 = 8 字节。
    MEDIA_CHECK(!ParseRtcpPacket(truncated.data(), truncated.size(), &parsed));

    // 31/32 chunk 上限。
    RtcpSdes many;
    for (std::uint32_t i = 0; i < 31; ++i) {
        RtcpSdesChunk c;
        c.ssrc = i;
        c.items.push_back(RtcpSdesItem{kRtcpSdesCnameItemType, "c"});
        many.chunks.push_back(std::move(c));
    }
    MEDIA_CHECK(!EncodeRtcpPacket(RtcpPacket{many}).empty());
    RtcpSdesChunk extra;
    extra.ssrc = 99;
    many.chunks.push_back(extra);
    MEDIA_CHECK(EncodeRtcpPacket(RtcpPacket{many}).empty());
}

void TestByeRoundTrip() {
    RtcpBye empty;
    empty.ssrcs = {0x01020304U};
    const std::vector<std::uint8_t> empty_bytes = EncodeRtcpPacket(RtcpPacket{empty});
    MEDIA_CHECK_EQ(empty_bytes.size(), std::size_t{8});  // 4 + 1*4。
    RtcpPacket parsed;
    MEDIA_CHECK(ParseRtcpPacket(empty_bytes.data(), empty_bytes.size(), &parsed));
    MEDIA_CHECK(std::get<RtcpBye>(parsed.body) == empty);

    const RtcpBye bye = MakeBye();
    const std::vector<std::uint8_t> bytes = EncodeRtcpPacket(RtcpPacket{bye});
    // 4 头 + 2*4 SSRC + (1 长度 + 2 reason) 补齐到 4 = 12 + 4 = 16。
    MEDIA_CHECK_EQ(bytes.size(), std::size_t{16});
    MEDIA_CHECK_EQ(static_cast<int>(bytes[0]), 0x82);  // SC=2。
    MEDIA_CHECK_EQ(static_cast<int>(bytes[12]), 2);    // reason length。
    MEDIA_CHECK_EQ(static_cast<int>(bytes[15]), 0);    // padding。
    MEDIA_CHECK(ParseRtcpPacket(bytes.data(), bytes.size(), &parsed));
    MEDIA_CHECK(std::get<RtcpBye>(parsed.body) == bye);

    // 31 个 SSRC + 空 reason。
    RtcpBye many;
    for (std::uint32_t i = 0; i < 31; ++i) {
        many.ssrcs.push_back(i);
    }
    const std::vector<std::uint8_t> many_bytes = EncodeRtcpPacket(RtcpPacket{many});
    MEDIA_CHECK_EQ(many_bytes.size(), std::size_t{4 + 31 * 4});
    MEDIA_CHECK(ParseRtcpPacket(many_bytes.data(), many_bytes.size(), &parsed));
    MEDIA_CHECK(std::get<RtcpBye>(parsed.body) == many);

    // 32 个 SSRC / 256 字节 reason → 拒绝。
    RtcpBye too_many;
    for (std::uint32_t i = 0; i < 32; ++i) {
        too_many.ssrcs.push_back(i);
    }
    MEDIA_CHECK(EncodeRtcpPacket(RtcpPacket{too_many}).empty());
    RtcpBye long_reason;
    long_reason.ssrcs = {1};
    long_reason.reason = std::string(256, 'r');
    MEDIA_CHECK(EncodeRtcpPacket(RtcpPacket{long_reason}).empty());

    // reason 越界：把 len 改成 200 → 解析拒绝。
    std::vector<std::uint8_t> tampered = bytes;
    tampered[12] = 200;
    MEDIA_CHECK(!ParseRtcpPacket(tampered.data(), tampered.size(), &parsed));
}

// ---------------------------------------------------------------------------
// 2. 复合包
// ---------------------------------------------------------------------------

void TestCompoundRoundTrip() {
    const std::vector<RtcpPacket> packets = MakeFixture();
    const std::vector<std::uint8_t> bytes = EncodeCompound(packets);
    MEDIA_CHECK(!bytes.empty());
    MEDIA_CHECK_EQ(bytes.size() % 4U, std::size_t{0});

    // 逐块 length 字段必须与块边界一致。
    std::size_t offset = 0;
    std::size_t block_count = 0;
    while (offset < bytes.size()) {
        const std::size_t block =
            (static_cast<std::size_t>(ReadBe16(bytes.data() + offset + 2U)) + 1U) * 4U;
        MEDIA_CHECK_GE(block, std::size_t{4});
        MEDIA_CHECK(block <= bytes.size() - offset);
        offset += block;
        ++block_count;
    }
    MEDIA_CHECK_EQ(offset, bytes.size());
    MEDIA_CHECK_EQ(block_count, packets.size());

    std::vector<RtcpPacket> parsed;
    MEDIA_CHECK(ParseCompound(bytes.data(), bytes.size(), &parsed));
    MEDIA_CHECK_EQ(parsed.size(), packets.size());
    for (std::size_t i = 0; i < packets.size(); ++i) {
        MEDIA_CHECK(parsed[i] == packets[i]);
    }

    // 解析后重新编码必须逐字节一致。
    const std::vector<std::uint8_t> reencoded = EncodeCompound(parsed);
    MEDIA_CHECK(reencoded == bytes);

    // 输出参数在失败时保持原值。
    std::vector<RtcpPacket> sentinel{RtcpPacket{RtcpBye{}}};
    std::vector<std::uint8_t> bad = bytes;
    bad[3] = 0xFF;  // 第一块 length 巨大。
    MEDIA_CHECK(!ParseCompound(bad.data(), bad.size(), &sentinel));
    MEDIA_CHECK_EQ(sentinel.size(), std::size_t{1});
    MEDIA_CHECK(std::holds_alternative<RtcpBye>(sentinel[0].body));
}

void TestCompoundMalformed() {
    std::vector<RtcpPacket> out;
    MEDIA_CHECK(!ParseCompound(nullptr, 0, &out));
    const std::vector<std::uint8_t> empty;
    MEDIA_CHECK(!ParseCompound(empty.data(), 0, &out));

    const std::vector<std::uint8_t> single = EncodeRtcpPacket(RtcpPacket{MakeReceiverReport()});
    MEDIA_CHECK(!single.empty());

    // 非 4 倍数（尾随 1–3 字节）。
    for (std::size_t extra = 1; extra <= 3; ++extra) {
        std::vector<std::uint8_t> trailing = single;
        trailing.insert(trailing.end(), extra, 0);
        MEDIA_CHECK(!ParseCompound(trailing.data(), trailing.size(), &out));
    }

    // 块声明长度大于剩余。
    std::vector<std::uint8_t> truncated(single.begin(), single.end() - 4);
    const std::uint16_t words = static_cast<std::uint16_t>(truncated.size() / 4U - 1U);
    truncated[2] = static_cast<std::uint8_t>(words >> 8U);
    truncated[3] = static_cast<std::uint8_t>(words & 0xFFU);
    MEDIA_CHECK(!ParseCompound(truncated.data(), truncated.size(), &out));

    // 两块复合包里的第二块 length 越界。
    std::vector<std::uint8_t> two = single;
    two.insert(two.end(), single.begin(), single.end());
    const std::size_t second = single.size();
    two[second + 3] = 0xFF;
    MEDIA_CHECK(!ParseCompound(two.data(), two.size(), &out));

    // 一个合法的块 + 一个非法块中间，解析必须整体失败（不要部分结果）。
    std::vector<RtcpPacket> partial_out{RtcpPacket{RtcpSdes{}}};
    MEDIA_CHECK(!ParseCompound(two.data(), two.size(), &partial_out));
    MEDIA_CHECK_EQ(partial_out.size(), std::size_t{1});

    // P=1 padding：合法 padding 能解析；padding 数越界拒绝。
    std::vector<std::uint8_t> padded = single;
    padded.insert(padded.end(), {0, 0, 0, 4});  // 4 字节 padding，最后字节 = 4。
    padded[0] = static_cast<std::uint8_t>(padded[0] | 0x20U);
    const std::uint16_t padded_words = static_cast<std::uint16_t>(padded.size() / 4U - 1U);
    padded[2] = static_cast<std::uint8_t>(padded_words >> 8U);
    padded[3] = static_cast<std::uint8_t>(padded_words & 0xFFU);
    std::vector<RtcpPacket> padded_out;
    MEDIA_CHECK(ParseCompound(padded.data(), padded.size(), &padded_out));
    MEDIA_CHECK_EQ(padded_out.size(), std::size_t{1});
    MEDIA_CHECK(std::holds_alternative<RtcpReceiverReport>(padded_out[0].body));

    std::vector<std::uint8_t> bad_padding = padded;
    bad_padding.back() = 200;  // padding 超过块长。
    MEDIA_CHECK(!ParseCompound(bad_padding.data(), bad_padding.size(), &out));
}

// ---------------------------------------------------------------------------
// 3. NACK 与 RTCP
// ---------------------------------------------------------------------------

void TestNackInCompound() {
    NackPacket nack;
    nack.sender_ssrc = 0xCAFEBABEU;
    nack.media_ssrc = 0x12345678U;
    // 101/103 两个单点 + 65535→1 的回绕 + 17 个连续（正好一个 FCI）。
    nack.lost_seqs = {101, 103, 65535, 0, 1};
    for (std::uint16_t seq = 200; seq < 217; ++seq) {
        nack.lost_seqs.push_back(seq);
    }

    // 单块封装与 G5 的 EncodeNack 逐字节一致。
    const std::vector<std::uint8_t> block = EncodeRtcpPacket(RtcpPacket{nack});
    const std::vector<std::uint8_t> direct = EncodeNack(nack);
    MEDIA_CHECK(block == direct);
    MEDIA_CHECK_EQ(EncodeNackRtcp(nack.sender_ssrc, nack.media_ssrc, nack.lost_seqs), direct);
    MEDIA_CHECK_EQ(static_cast<int>(block[0]), 0x81);  // V=2、FMT=1。
    MEDIA_CHECK_EQ(static_cast<int>(block[1]), 205);

    // 放进复合包：SR + SDES + NACK + BYE。
    std::vector<RtcpPacket> packets{RtcpPacket{MakeSenderReport()}, RtcpPacket{MakeSdes()},
                                    RtcpPacket{nack}, RtcpPacket{MakeBye()}};
    const std::vector<std::uint8_t> compound = EncodeCompound(packets);
    std::vector<RtcpPacket> parsed;
    MEDIA_CHECK(ParseCompound(compound.data(), compound.size(), &parsed));
    MEDIA_CHECK_EQ(parsed.size(), std::size_t{4});
    MEDIA_CHECK(std::holds_alternative<NackPacket>(parsed[2].body));
    const NackPacket& parsed_nack = std::get<NackPacket>(parsed[2].body);
    MEDIA_CHECK_EQ(parsed_nack.sender_ssrc, nack.sender_ssrc);
    MEDIA_CHECK_EQ(parsed_nack.media_ssrc, nack.media_ssrc);
    std::vector<std::uint16_t> expected = nack.lost_seqs;
    std::vector<std::uint16_t> actual = parsed_nack.lost_seqs;
    std::sort(expected.begin(), expected.end());
    expected.erase(std::unique(expected.begin(), expected.end()), expected.end());
    std::sort(actual.begin(), actual.end());
    actual.erase(std::unique(actual.begin(), actual.end()), actual.end());
    MEDIA_CHECK(actual == expected);

    // PT=205 但 FMT≠1（例如 TWCC 的 FMT=15）→ 保留为 raw，不误判为 NACK。
    std::vector<std::uint8_t> twcc(12, 0);
    twcc[0] = static_cast<std::uint8_t>(0x80U | 15U);
    twcc[1] = 205;
    twcc[2] = 0;
    twcc[3] = 2;  // (2+1)*4 = 12 字节。
    RtcpPacket raw_packet;
    MEDIA_CHECK(ParseRtcpPacket(twcc.data(), twcc.size(), &raw_packet));
    MEDIA_CHECK(std::holds_alternative<RtcpRawPacket>(raw_packet.body));
    MEDIA_CHECK_EQ(std::get<RtcpRawPacket>(raw_packet.body).count, std::uint8_t{15});
    MEDIA_CHECK_EQ(std::get<RtcpRawPacket>(raw_packet.body).bytes, twcc);
    MEDIA_CHECK(EncodeRtcpPacket(raw_packet) == twcc);

    // NACK 块长度不足 12 → 拒绝（PT=205/FMT=1，length=1 → 8 字节）。
    std::vector<std::uint8_t> short_nack(8, 0);
    short_nack[0] = 0x81;
    short_nack[1] = 205;
    short_nack[3] = 1;
    MEDIA_CHECK(!ParseRtcpPacket(short_nack.data(), short_nack.size(), &raw_packet));
}

// ---------------------------------------------------------------------------
// 4. SRTCP
// ---------------------------------------------------------------------------

void TestSrtcpKnownVector() {
    // 独立参考向量（不是本实现的输出）：PRF 用 openssl AES-128-ECB、
    // 包体用 openssl AES-128-CTR、tag 用 Python hmac/hashlib 生成。
    // 这条用例同时锁定 KDF label、SRTCP IV（SSRC=0、31 位 index）、CTR 与 tag。
    const std::array<std::uint8_t, 16> key = MasterKey();
    const std::array<std::uint8_t, 14> salt = MasterSalt();
    SrtcpSessionKeys keys;
    MEDIA_CHECK(DeriveSrtcpSessionKeys(kAesCm128HmacSha1_80, key.data(), key.size(), salt.data(),
                                       salt.size(), &keys) == SrtcpKdfStatus::kOk);
    const std::vector<std::uint8_t> expected_ke = {0x4c, 0x1a, 0xa4, 0x5a, 0x81, 0xf7, 0x3d, 0x61,
                                                   0xc8, 0x00, 0xbb, 0xb0, 0x0f, 0xbb, 0x1e, 0xaa};
    const std::vector<std::uint8_t> expected_ka = {0x8d, 0x54, 0x53, 0x4f, 0xeb, 0x49, 0xae, 0x8e,
                                                   0x79, 0x93, 0xa6, 0xbd, 0x0b, 0x84, 0x4f, 0xc3,
                                                   0x23, 0xa9, 0x3d, 0xfd};
    const std::vector<std::uint8_t> expected_ks = {0x95, 0x81, 0xc7, 0xad, 0x87, 0xb3,
                                                   0xe5, 0x30, 0xbf, 0x3e, 0x44, 0x54,
                                                   0xa8, 0xb3};
    MEDIA_CHECK(std::equal(keys.cipher_key.begin(), keys.cipher_key.end(), expected_ke.begin()));
    MEDIA_CHECK(std::equal(keys.auth_key.begin(), keys.auth_key.end(), expected_ka.begin()));
    MEDIA_CHECK(std::equal(keys.cipher_salt.begin(), keys.cipher_salt.end(), expected_ks.begin()));

    // 明文：一个 28 字节 SR（SSRC=0x11223344、NTP=1.0、ts=0xDEADBEEF）。
    const std::vector<std::uint8_t> rtcp = {0x80, 0xc8, 0x00, 0x06, 0x11, 0x22, 0x33, 0x44,
                                            0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
                                            0xde, 0xad, 0xbe, 0xef, 0x00, 0x00, 0x00, 0x0a,
                                            0x00, 0x00, 0x00, 0x0b};
    const std::vector<std::uint8_t> expected = {
        0x80, 0xc8, 0x00, 0x06, 0x11, 0x22, 0x33, 0x44, 0x2b, 0xc4, 0xac, 0x68, 0xab, 0xf7, 0x09,
        0xe3, 0x5b, 0x3f, 0x9e, 0xd0, 0xbe, 0x7c, 0xf9, 0x6a, 0x43, 0x97, 0xa6, 0x36, 0x81, 0x23,
        0x45, 0x67, 0xb1, 0x56, 0xac, 0x61, 0xf3, 0x6e, 0xa4, 0xe7, 0x9d, 0xce};
    SrtcpSession session = MakeSrtcp();
    const std::vector<std::uint8_t> packet = session.Protect(rtcp, 0x01234567U);
    MEDIA_CHECK(packet == expected);

    std::vector<std::uint8_t> decrypted;
    std::uint32_t index = 0;
    bool encrypted = false;
    MEDIA_CHECK(session.Unprotect(packet.data(), packet.size(), &decrypted, &index, &encrypted));
    MEDIA_CHECK(decrypted == rtcp);
    MEDIA_CHECK_EQ(index, std::uint32_t{0x01234567});
    MEDIA_CHECK(encrypted);
}

void TestSrtcpRoundTrip() {
    const SrtcpSessionKeys keys = [] {
        SrtcpSessionKeys k;
        const std::array<std::uint8_t, 16> key = MasterKey();
        const std::array<std::uint8_t, 14> salt = MasterSalt();
        MEDIA_CHECK(DeriveSrtcpSessionKeys(kAesCm128HmacSha1_80, key.data(), key.size(),
                                           salt.data(), salt.size(), &k) ==
                    SrtcpKdfStatus::kOk);
        return k;
    }();

    // SRTCP 的 session key 必须与 SRTP 不同（label 0x00/0x01/0x02 vs 0x03/0x04/0x05）。
    SrtpSessionKeys srtp_keys;
    const std::array<std::uint8_t, 16> master_key = MasterKey();
    const std::array<std::uint8_t, 14> master_salt = MasterSalt();
    MEDIA_CHECK(DeriveSrtpSessionKeys(kAesCm128HmacSha1_80, master_key.data(), master_key.size(),
                                      master_salt.data(), master_salt.size(), 0, 0,
                                      &srtp_keys) == SrtpKdfStatus::kOk);
    MEDIA_CHECK(keys.cipher_key != srtp_keys.cipher_key);
    MEDIA_CHECK(keys.cipher_salt != srtp_keys.cipher_salt);
    MEDIA_CHECK(keys.auth_key != srtp_keys.auth_key);

    SrtcpSession session = MakeSrtcp();
    MEDIA_CHECK(session.has_key());
    MEDIA_CHECK_EQ(static_cast<int>(session.tag_bytes()), 10);

    const std::vector<std::uint8_t> plain = FixtureCompoundBytes();
    MEDIA_CHECK(!plain.empty());

    for (std::uint32_t index : {0U, 1U, 0x1234567U, kSrtcpMaxIndex}) {
        const std::vector<std::uint8_t> protected_packet = session.Protect(plain, index);
        MEDIA_CHECK_EQ(protected_packet.size(), plain.size() + 4 + 10);
        // trailer 的 E 位 = 1。
        const std::size_t trailer_offset = protected_packet.size() - 14;
        MEDIA_CHECK_EQ(static_cast<int>(protected_packet[trailer_offset] & 0x80U), 0x80);
        const std::uint32_t wire_index =
            ReadBe32(protected_packet.data() + trailer_offset) & kSrtcpMaxIndex;
        MEDIA_CHECK_EQ(wire_index, index);
        // 前 8 字节明文（RTCP 头 + SSRC）保持不变。
        MEDIA_CHECK(std::equal(plain.begin(), plain.begin() + 8, protected_packet.begin()));

        std::uint32_t parsed_index = 0;
        bool encrypted = false;
        MEDIA_CHECK(session.PeekIndex(protected_packet.data(), protected_packet.size(),
                                      &parsed_index, &encrypted));
        MEDIA_CHECK_EQ(parsed_index, index);
        MEDIA_CHECK(encrypted);

        std::vector<std::uint8_t> decrypted;
        std::uint32_t decrypt_index = 0;
        bool decrypt_encrypted = false;
        MEDIA_CHECK(session.Unprotect(protected_packet.data(), protected_packet.size(),
                                      &decrypted, &decrypt_index, &decrypt_encrypted));
        MEDIA_CHECK(decrypted == plain);
        MEDIA_CHECK_EQ(decrypt_index, index);
        MEDIA_CHECK(decrypt_encrypted);
    }

    // 加密必须真的改变包体（第 8 字节起），且同一输入两次相同。
    const std::vector<std::uint8_t> first = session.Protect(plain, 7);
    const std::vector<std::uint8_t> second = session.Protect(plain, 7);
    MEDIA_CHECK(first == second);
    MEDIA_CHECK(!std::equal(plain.begin() + 8, plain.end(), first.begin() + 8));

    // E=0 明文包：手工构造（trailer E=0 + 正确 tag）必须能解析。
    const std::vector<std::uint8_t> e0 = MakePlainSrtcp(keys, plain, 42, 10);
    std::vector<std::uint8_t> e0_plain;
    std::uint32_t e0_index = 0;
    bool e0_encrypted = true;
    MEDIA_CHECK(session.Unprotect(e0.data(), e0.size(), &e0_plain, &e0_index, &e0_encrypted));
    MEDIA_CHECK(e0_plain == plain);
    MEDIA_CHECK_EQ(e0_index, std::uint32_t{42});
    MEDIA_CHECK(!e0_encrypted);

    // Protect(encrypt=false) 与手工 E=0 包逐字节一致。
    const std::vector<std::uint8_t> generated_e0 = session.Protect(plain, 42, false);
    MEDIA_CHECK(generated_e0 == e0);

    // 32 位 tag profile。
    SrtcpSession session32 = MakeSrtcp(MasterKey(), kAesCm128HmacSha1_32);
    MEDIA_CHECK_EQ(static_cast<int>(session32.tag_bytes()), 4);
    const std::vector<std::uint8_t> packet32 = session32.Protect(plain, 9);
    MEDIA_CHECK_EQ(packet32.size(), plain.size() + 4 + 4);
    std::vector<std::uint8_t> plain32;
    MEDIA_CHECK(session32.Unprotect(packet32.data(), packet32.size(), &plain32));
    MEDIA_CHECK(plain32 == plain);

    // 不同 tag 长度的密钥互不通用：80 位 session 解 32 位包会失败。
    std::vector<std::uint8_t> wrong_tag;
    MEDIA_CHECK(!session.Unprotect(packet32.data(), packet32.size(), &wrong_tag));
    MEDIA_CHECK(wrong_tag.empty());

    // index 越界 / 空包 / 非 RTCP / 少于 8 字节 → 拒绝。
    MEDIA_CHECK(session.Protect(plain, kSrtcpMaxIndex + 1).empty());
    MEDIA_CHECK(session.Protect(std::vector<std::uint8_t>{}, 0).empty());
    std::vector<std::uint8_t> not_rtcp(plain);
    not_rtcp[0] = 0x40;  // V=1。
    MEDIA_CHECK(session.Protect(not_rtcp, 0).empty());
    const std::vector<std::uint8_t> too_short{0x80, 203, 0, 0};  // BYE count=0（4 字节）。
    MEDIA_CHECK(session.Protect(too_short, 0).empty());
}

void TestSrtcpTamperReject() {
    SrtcpSession session = MakeSrtcp();
    const SrtcpSessionKeys keys = [] {
        SrtcpSessionKeys k;
        const std::array<std::uint8_t, 16> key = MasterKey();
        const std::array<std::uint8_t, 14> salt = MasterSalt();
        DeriveSrtcpSessionKeys(kAesCm128HmacSha1_80, key.data(), key.size(), salt.data(),
                               salt.size(), &k);
        return k;
    }();

    const std::vector<std::uint8_t> plain = FixtureCompoundBytes();
    const std::vector<std::uint8_t> protected_packet = session.Protect(plain, 123);

    std::vector<std::uint8_t> original;
    MEDIA_CHECK(session.Unprotect(protected_packet.data(), protected_packet.size(), &original));

    // 对密文区/头/trailer/tag 的每一个字节翻转 1 位，都必须拒绝。
    std::size_t rejected = 0;
    std::size_t attempts = 0;
    for (std::size_t offset = 0; offset < protected_packet.size(); ++offset) {
        std::vector<std::uint8_t> tampered = protected_packet;
        tampered[offset] = static_cast<std::uint8_t>(tampered[offset] ^ 0x01U);
        std::vector<std::uint8_t> out = original;  // 失败时保持原值。
        ++attempts;
        if (!session.Unprotect(tampered.data(), tampered.size(), &out)) {
            ++rejected;
            MEDIA_CHECK(out == original);
        }
    }
    MEDIA_CHECK_EQ(attempts, protected_packet.size());
    MEDIA_CHECK_EQ(rejected, attempts);  // 每一字节都受 HMAC 保护（含明文头）。

    // 截断 / 非 4 倍数 / 太短。
    for (std::size_t cut = 1; cut <= 4; ++cut) {
        std::vector<std::uint8_t> truncated(protected_packet.begin(),
                                            protected_packet.end() - static_cast<std::ptrdiff_t>(cut));
        std::vector<std::uint8_t> out;
        MEDIA_CHECK(!session.Unprotect(truncated.data(), truncated.size(), &out));
    }
    std::vector<std::uint8_t> odd = protected_packet;
    odd.push_back(0);
    MEDIA_CHECK(!session.Unprotect(odd.data(), odd.size(), &odd));

    // 错误密钥 / 未安装密钥。
    SrtcpSession wrong_key = MakeSrtcp(OtherMasterKey());
    std::vector<std::uint8_t> out;
    MEDIA_CHECK(!wrong_key.Unprotect(protected_packet.data(), protected_packet.size(), &out));
    SrtcpSession no_key;
    MEDIA_CHECK(!no_key.Unprotect(protected_packet.data(), protected_packet.size(), &out));
    MEDIA_CHECK(no_key.Protect(plain, 0).empty());

    // E=0 包改 1 字节也必须拒绝。
    const std::vector<std::uint8_t> e0 = MakePlainSrtcp(keys, plain, 5, 10);
    std::vector<std::uint8_t> e0_tampered = e0;
    e0_tampered[9] ^= 0x01U;
    MEDIA_CHECK(!session.Unprotect(e0_tampered.data(), e0_tampered.size(), &out));

    // 认证通过但 RTCP 结构非法：手工构造 E=0 包，把明文改成 V=1 再重算 tag。
    std::vector<std::uint8_t> bad_rtcp(plain);
    bad_rtcp[0] = 0x40;
    const std::vector<std::uint8_t> bad_packet = MakePlainSrtcp(keys, bad_rtcp, 6, 10);
    MEDIA_CHECK(!session.Unprotect(bad_packet.data(), bad_packet.size(), &out));

    // profile 不支持（GCM）→ SetMasterKey/Protect 全部失败。
    SrtcpSession gcm(SrtpProtectionProfile::kAeadAes128Gcm);
    const std::array<std::uint8_t, 16> key = MasterKey();
    const std::array<std::uint8_t, 14> salt = MasterSalt();
    MEDIA_CHECK(!gcm.SetMasterKey(key.data(), key.size(), salt.data(), salt.size()));
    MEDIA_CHECK(gcm.Protect(plain, 0).empty());
}

void TestSrtcpKeyingMaterial() {
    // 手工构造 G6 的四段 material（长度必须与 AES-CM profile 一致）。
    SrtpKeyingMaterial material;
    material.profile = kAesCm128HmacSha1_80;
    material.client_write_master_key.assign(16, 0x11);
    material.server_write_master_key.assign(16, 0x22);
    material.client_write_master_salt.assign(14, 0x33);
    material.server_write_master_salt.assign(14, 0x44);

    SrtcpSession client(kAesCm128HmacSha1_80);
    SrtcpSession server(kAesCm128HmacSha1_80);
    MEDIA_CHECK(client.SetKeyingMaterial(material, true, SrtpKeyDirection::kSend));
    MEDIA_CHECK(server.SetKeyingMaterial(material, false, SrtpKeyDirection::kReceive));

    const std::vector<std::uint8_t> plain = FixtureCompoundBytes();
    const std::vector<std::uint8_t> packet = client.Protect(plain, 1);
    std::vector<std::uint8_t> decrypted;
    MEDIA_CHECK(server.Unprotect(packet.data(), packet.size(), &decrypted));
    MEDIA_CHECK(decrypted == plain);

    // 反方向：server 发送 = server_write，client 接收 = server_write。
    SrtcpSession server_send(kAesCm128HmacSha1_80);
    SrtcpSession client_recv(kAesCm128HmacSha1_80);
    MEDIA_CHECK(server_send.SetKeyingMaterial(material, false, SrtpKeyDirection::kSend));
    MEDIA_CHECK(client_recv.SetKeyingMaterial(material, true, SrtpKeyDirection::kReceive));
    const std::vector<std::uint8_t> packet2 = server_send.Protect(plain, 2);
    MEDIA_CHECK(client_recv.Unprotect(packet2.data(), packet2.size(), &decrypted));
    MEDIA_CHECK(decrypted == plain);

    // 方向错配（client send 的包用 client recv 解）必须失败。
    SrtcpSession client_recv_same(kAesCm128HmacSha1_80);
    MEDIA_CHECK(client_recv_same.SetKeyingMaterial(material, true, SrtpKeyDirection::kReceive));
    MEDIA_CHECK(!client_recv_same.Unprotect(packet.data(), packet.size(), &decrypted));

    // profile 不匹配 → 拒绝（不隐式切换）。
    SrtpKeyingMaterial other = material;
    other.profile = kAesCm128HmacSha1_32;
    SrtcpSession mismatch(kAesCm128HmacSha1_80);
    MEDIA_CHECK(!mismatch.SetKeyingMaterial(other, true, SrtpKeyDirection::kSend));

    // 长度不合法 → 拒绝。
    SrtpKeyingMaterial short_material = material;
    short_material.client_write_master_key.assign(15, 0x11);
    SrtcpSession bad(kAesCm128HmacSha1_80);
    MEDIA_CHECK(!bad.SetKeyingMaterial(short_material, true, SrtpKeyDirection::kSend));
}

// ---------------------------------------------------------------------------
// 5. RTT
// ---------------------------------------------------------------------------

void TestRttEstimator() {
    RttEstimator estimator;
    MEDIA_CHECK_EQ(estimator.rtt_ms(), std::uint32_t{100});  // 默认值。
    MEDIA_CHECK_EQ(estimator.sample_count(), std::uint32_t{0});
    MEDIA_CHECK_EQ(estimator.last_rtt_ms(), std::uint32_t{0});

    // MakeLsSr / MakeDlsr 的已知值。
    MEDIA_CHECK_EQ(RttEstimator::MakeLsSr(0x12345678U, 0x9ABCDEF0U), std::uint32_t{0x56789ABC});
    MEDIA_CHECK_EQ(RttEstimator::MakeDlsr(1500, 1000), std::uint32_t{32768});  // 0.5s。
    MEDIA_CHECK_EQ(RttEstimator::MakeDlsr(1000, 1000), std::uint32_t{0});
    MEDIA_CHECK_EQ(RttEstimator::MakeDlsr(999, 1000), std::uint32_t{0});
    MEDIA_CHECK_EQ(RttEstimator::MakeDlsr(100'000'000, 0), 0xFFFFFFFFU);  // 饱和。

    // SR 发出：NTP = 1.0s → LSR = 0x00010000。
    const std::uint32_t lsr = estimator.RecordSentSenderReport(1, 0);
    MEDIA_CHECK_EQ(lsr, std::uint32_t{0x00010000});
    MEDIA_CHECK_EQ(estimator.last_sr_lsr(), lsr);

    // RR 报告块：LSR = 0x00010000、DLSR = 0x8000（0.5s）；now = 2.5s。
    RtcpReportBlock block;
    block.last_sr = lsr;
    block.delay_since_last_sr = 0x8000U;
    std::uint32_t sample_ms = 0;
    MEDIA_CHECK(estimator.OnReportBlock(block, 2, 0x80000000U, &sample_ms));
    MEDIA_CHECK_EQ(sample_ms, std::uint32_t{1000});
    MEDIA_CHECK_EQ(estimator.rtt_ms(), std::uint32_t{1000});
    MEDIA_CHECK_EQ(estimator.sample_count(), std::uint32_t{1});

    // 第二个样本 500ms：now = 2.5s、DLSR = 1.0s。
    block.delay_since_last_sr = 0x10000U;
    MEDIA_CHECK(estimator.OnReportBlock(block, 2, 0x80000000U, &sample_ms));
    MEDIA_CHECK_EQ(sample_ms, std::uint32_t{500});
    // SRTT = (7*65536 + 32768)/8 = 61440 → 937.5ms → 四舍五入 938。
    MEDIA_CHECK_EQ(estimator.rtt_ms(), std::uint32_t{938});
    MEDIA_CHECK_EQ(estimator.last_rtt_ms(), std::uint32_t{500});
    MEDIA_CHECK_EQ(estimator.sample_count(), std::uint32_t{2});

    // LSR=0 → 无样本；0 RTT / 超大 RTT 不污染估计。
    RtcpReportBlock no_lsr;
    MEDIA_CHECK(!estimator.OnReportBlock(no_lsr, 10, 0));
    RtcpReportBlock zero_rtt;
    zero_rtt.last_sr = lsr;
    zero_rtt.delay_since_last_sr = 0x20000U;  // now(2.5s) - lsr(1s) - 2s = 0。
    MEDIA_CHECK(!estimator.OnReportBlock(zero_rtt, 2, 0x80000000U));
    MEDIA_CHECK_EQ(estimator.sample_count(), std::uint32_t{2});
    RtcpReportBlock huge;
    huge.last_sr = 0x00100000U;  // 16s（>60s 上限）→ 拒绝。
    MEDIA_CHECK(!estimator.OnReportBlock(huge, 0, 0));

    // Reset。
    estimator.Reset(250);
    MEDIA_CHECK_EQ(estimator.rtt_ms(), std::uint32_t{250});
    MEDIA_CHECK_EQ(estimator.sample_count(), std::uint32_t{0});

    // 端到端：SR 编码 → 解析 → 记录 → RR 编码 → 解析 → 算 RTT。
    RtcpSenderReport sr = MakeSenderReport();
    sr.ntp_seconds = 1;
    sr.ntp_fractions = 0;
    const std::vector<std::uint8_t> sr_bytes = EncodeRtcpPacket(RtcpPacket{sr});
    RtcpPacket parsed_sr;
    MEDIA_CHECK(ParseRtcpPacket(sr_bytes.data(), sr_bytes.size(), &parsed_sr));
    RttEstimator e2;
    const std::uint32_t sr_lsr =
        e2.RecordSentSenderReport(std::get<RtcpSenderReport>(parsed_sr.body).ntp_seconds,
                                  std::get<RtcpSenderReport>(parsed_sr.body).ntp_fractions);
    RtcpReceiverReport rr;
    rr.reporter_ssrc = 0x11223344U;
    rr.report_blocks.push_back(MakeReportBlock(0x55667788U, 0, 0, 0, 0, sr_lsr,
                                               RttEstimator::MakeDlsr(1200, 1000)));
    const std::vector<std::uint8_t> rr_bytes = EncodeRtcpPacket(RtcpPacket{rr});
    RtcpPacket parsed_rr;
    MEDIA_CHECK(ParseRtcpPacket(rr_bytes.data(), rr_bytes.size(), &parsed_rr));
    const RtcpReportBlock& parsed_block =
        std::get<RtcpReceiverReport>(parsed_rr.body).report_blocks[0];
    MEDIA_CHECK_EQ(parsed_block.last_sr, sr_lsr);
    // now = 1.3s（200ms 后），DLSR = 0.2s → RTT = 1.3 - 1.0 - 0.2 = 100ms。
    std::uint32_t e2_rtt = 0;
    MEDIA_CHECK(e2.OnReportBlock(parsed_block, 1, 0x4CCCCCCDU, &e2_rtt));
    MEDIA_CHECK_EQ(e2_rtt, std::uint32_t{100});
    MEDIA_CHECK_EQ(e2.rtt_ms(), std::uint32_t{100});
}

// ---------------------------------------------------------------------------
// 6. NackScheduler
// ---------------------------------------------------------------------------

void TestNackScheduler() {
    NackSchedulerConfig config;
    config.initial_rtt_ms = 100;
    NackScheduler scheduler(config);
    MEDIA_CHECK_EQ(scheduler.rtt_ms(), std::uint32_t{100});
    MEDIA_CHECK_EQ(scheduler.RetransmitWaitMs(), std::uint32_t{50});

    // 首包只建立基准。
    MEDIA_CHECK(scheduler.OnPacket(100, 0).empty());
    MEDIA_CHECK_EQ(scheduler.missing_count(), std::size_t{0});

    // 收到 102（100 已收）→ 101 缺口立即请求。
    std::vector<std::uint16_t> requests = scheduler.OnPacket(102, 10);
    MEDIA_CHECK_EQ(requests.size(), std::size_t{1});
    MEDIA_CHECK_EQ(requests[0], std::uint16_t{101});
    MEDIA_CHECK(scheduler.IsMissing(101));
    MEDIA_CHECK_EQ(scheduler.wait_count(), std::size_t{1});

    // 103 到达：101 距上次请求 10ms < 100ms → 不重复请求。
    MEDIA_CHECK(scheduler.OnPacket(103, 20).empty());
    // 99ms 时再次推进：仍不重复（101 已请求 89ms）。
    MEDIA_CHECK(scheduler.OnPacket(104, 99).empty());

    // 110ms：101 间隔 100ms → 重问；103 首次在 20ms，间隔 90ms → 不重问。
    requests = scheduler.OnPacket(105, 110);
    MEDIA_CHECK_EQ(requests.size(), std::size_t{1});
    MEDIA_CHECK_EQ(requests[0], std::uint16_t{101});

    // 迟到包 101 撤销缺失与等待记录。
    requests = scheduler.OnPacket(101, 120);
    MEDIA_CHECK(!scheduler.IsMissing(101));
    MEDIA_CHECK(std::find(requests.begin(), requests.end(), std::uint16_t{101}) ==
                requests.end());
    MEDIA_CHECK_EQ(scheduler.wait_count(), std::size_t{0});

    // RTT/2 等待窗：105 处有 101 请求记录已撤销；重新制造缺口 107。
    MEDIA_CHECK(scheduler.OnPacket(106, 130).empty());
    requests = scheduler.OnPacket(108, 140);
    MEDIA_CHECK_EQ(requests.size(), std::size_t{1});
    MEDIA_CHECK_EQ(requests[0], std::uint16_t{107});
    MEDIA_CHECK(scheduler.ExpiredWaits(140 + 49).empty());  // 49 < 50。
    std::vector<std::uint16_t> expired = scheduler.ExpiredWaits(140 + 50);
    MEDIA_CHECK_EQ(expired.size(), std::size_t{1});
    MEDIA_CHECK_EQ(expired[0], std::uint16_t{107});

    // UpdateRtt：缺失非空时只更新等待窗，generator 限速保持 100。
    scheduler.UpdateRtt(200);
    MEDIA_CHECK_EQ(scheduler.rtt_ms(), std::uint32_t{200});
    MEDIA_CHECK_EQ(scheduler.RetransmitWaitMs(), std::uint32_t{100});
    MEDIA_CHECK_EQ(scheduler.generator_config().rtt_ms, std::uint32_t{100});
    // 迟到 107 → 缺失清空，pending RTT 生效（generator 重建后序号基准重置）。
    scheduler.OnPacket(107, 200);
    MEDIA_CHECK_EQ(scheduler.missing_count(), std::size_t{0});
    MEDIA_CHECK_EQ(scheduler.generator_config().rtt_ms, std::uint32_t{200});

    // 重建后重新建立基准（108 已收，避免把已收 seq 当缺口）。
    MEDIA_CHECK(scheduler.OnPacket(120, 220).empty());
    requests = scheduler.OnPacket(122, 230);  // 缺口 121 立即请求。
    MEDIA_CHECK_EQ(requests.size(), std::size_t{1});
    MEDIA_CHECK_EQ(requests[0], std::uint16_t{121});
    MEDIA_CHECK(scheduler.OnPacket(123, 300).empty());  // 70ms < 200ms。
    MEDIA_CHECK(scheduler.OnPacket(124, 429).empty());  // 199ms < 200ms。
    requests = scheduler.OnPacket(125, 430);            // 200ms → 重问。
    MEDIA_CHECK(std::find(requests.begin(), requests.end(), std::uint16_t{121}) !=
                requests.end());

    // RTT 钳制。
    scheduler.UpdateRtt(1);
    MEDIA_CHECK_EQ(scheduler.rtt_ms(), std::uint32_t{20});
    MEDIA_CHECK_EQ(scheduler.RetransmitWaitMs(), std::uint32_t{10});
    scheduler.UpdateRtt(99999);
    MEDIA_CHECK_EQ(scheduler.rtt_ms(), std::uint32_t{5000});
    MEDIA_CHECK_EQ(scheduler.RetransmitWaitMs(), std::uint32_t{2500});

    // Cancel / Reset。
    scheduler.Cancel(125);
    MEDIA_CHECK(!scheduler.IsMissing(125));
    scheduler.Reset();
    MEDIA_CHECK_EQ(scheduler.missing_count(), std::size_t{0});
    MEDIA_CHECK_EQ(scheduler.wait_count(), std::size_t{0});

    // BuildNackCompound → RTCP 复合包解析回 seq 列表。
    const std::vector<std::uint16_t> lost = {7, 9, 10, 11};
    const std::vector<std::uint8_t> block = scheduler.BuildNackCompound(0xAABBCCDDU, 0x11223344U,
                                                                        lost);
    std::vector<RtcpPacket> parsed;
    MEDIA_CHECK(ParseCompound(block.data(), block.size(), &parsed));
    MEDIA_CHECK_EQ(parsed.size(), std::size_t{1});
    MEDIA_CHECK(std::holds_alternative<NackPacket>(parsed[0].body));
    std::vector<std::uint16_t> actual = std::get<NackPacket>(parsed[0].body).lost_seqs;
    std::sort(actual.begin(), actual.end());
    MEDIA_CHECK(actual == lost);
    MEDIA_CHECK_EQ(std::get<NackPacket>(parsed[0].body).sender_ssrc, std::uint32_t{0xAABBCCDDU});
    MEDIA_CHECK_EQ(std::get<NackPacket>(parsed[0].body).media_ssrc, std::uint32_t{0x11223344U});
}

void TestNackSchedulerRetryLimit() {
    NackSchedulerConfig config;
    config.initial_rtt_ms = 100;
    config.max_retries = 2;
    NackScheduler scheduler(config);

    MEDIA_CHECK(scheduler.OnPacket(1000, 0).empty());
    std::vector<std::uint16_t> requests = scheduler.OnPacket(1002, 10);
    MEDIA_CHECK_EQ(requests.size(), std::size_t{1});
    MEDIA_CHECK_EQ(requests[0], std::uint16_t{1001});

    // 第 2 次请求（100ms 后）。
    requests = scheduler.OnPacket(1003, 110);
    MEDIA_CHECK(std::find(requests.begin(), requests.end(), std::uint16_t{1001}) !=
                requests.end());
    // 第 3 次到期时 retries 已达上限 → 移除，不再请求。
    requests = scheduler.OnPacket(1004, 210);
    MEDIA_CHECK(std::find(requests.begin(), requests.end(), std::uint16_t{1001}) ==
                requests.end());
    MEDIA_CHECK(!scheduler.IsMissing(1001));
}

// ---------------------------------------------------------------------------
// 7. 压测
// ---------------------------------------------------------------------------

RtcpPacket RandomPacket(Rng* rng) {
    switch (rng->Below(5)) {
        case 0: {
            RtcpSenderReport sr;
            sr.sender_ssrc = static_cast<std::uint32_t>(rng->Next());
            sr.ntp_seconds = static_cast<std::uint32_t>(rng->Next());
            sr.ntp_fractions = static_cast<std::uint32_t>(rng->Next());
            sr.rtp_timestamp = static_cast<std::uint32_t>(rng->Next());
            sr.packet_count = static_cast<std::uint32_t>(rng->Next());
            sr.octet_count = static_cast<std::uint32_t>(rng->Next());
            const std::uint32_t blocks = rng->Below(4);
            for (std::uint32_t i = 0; i < blocks; ++i) {
                sr.report_blocks.push_back(MakeReportBlock(
                    static_cast<std::uint32_t>(rng->Next()), rng->Byte(),
                    static_cast<std::int32_t>(rng->Below(0xFFFFFFU)) - 0x800000,
                    static_cast<std::uint32_t>(rng->Next()), static_cast<std::uint32_t>(rng->Next()),
                    static_cast<std::uint32_t>(rng->Next()), static_cast<std::uint32_t>(rng->Next())));
            }
            return RtcpPacket{sr};
        }
        case 1: {
            RtcpReceiverReport rr;
            rr.reporter_ssrc = static_cast<std::uint32_t>(rng->Next());
            const std::uint32_t blocks = rng->Below(3);
            for (std::uint32_t i = 0; i < blocks; ++i) {
                rr.report_blocks.push_back(MakeReportBlock(
                    static_cast<std::uint32_t>(rng->Next()), rng->Byte(),
                    static_cast<std::int32_t>(rng->Next()), static_cast<std::uint32_t>(rng->Next()),
                    static_cast<std::uint32_t>(rng->Next()), static_cast<std::uint32_t>(rng->Next()),
                    static_cast<std::uint32_t>(rng->Next())));
            }
            return RtcpPacket{rr};
        }
        case 2: {
            RtcpSdes sdes;
            const std::uint32_t chunks = rng->Below(3);
            for (std::uint32_t i = 0; i < chunks; ++i) {
                RtcpSdesChunk chunk;
                chunk.ssrc = static_cast<std::uint32_t>(rng->Next());
                const std::uint32_t items = 1 + rng->Below(3);
                for (std::uint32_t j = 0; j < items; ++j) {
                    RtcpSdesItem item;
                    item.item_type = static_cast<std::uint8_t>(1 + rng->Below(15));
                    const std::uint32_t length = 1 + rng->Below(20);
                    for (std::uint32_t k = 0; k < length; ++k) {
                        item.value.push_back(static_cast<char>('a' + rng->Below(26)));
                    }
                    chunk.items.push_back(std::move(item));
                }
                sdes.chunks.push_back(std::move(chunk));
            }
            return RtcpPacket{sdes};
        }
        case 3: {
            RtcpBye bye;
            const std::uint32_t ssrcs = 1 + rng->Below(3);
            for (std::uint32_t i = 0; i < ssrcs; ++i) {
                bye.ssrcs.push_back(static_cast<std::uint32_t>(rng->Next()));
            }
            const std::uint32_t reason = rng->Below(12);
            for (std::uint32_t i = 0; i < reason; ++i) {
                bye.reason.push_back(static_cast<char>('A' + rng->Below(26)));
            }
            return RtcpPacket{bye};
        }
        default: {
            NackPacket nack;
            nack.sender_ssrc = static_cast<std::uint32_t>(rng->Next());
            nack.media_ssrc = static_cast<std::uint32_t>(rng->Next());
            const std::uint32_t count = rng->Below(30);
            std::set<std::uint16_t> seqs;
            for (std::uint32_t i = 0; i < count; ++i) {
                seqs.insert(static_cast<std::uint16_t>(rng->Next() & 0xFFFFU));
            }
            nack.lost_seqs.assign(seqs.begin(), seqs.end());
            return RtcpPacket{nack};
        }
    }
}

void TestStress() {
    Rng rng(0x5EED1234ULL);

    // 1e4 随机复合包（2..5 块）：解析后块数一致且重新编码逐字节一致。
    std::size_t round_trips = 0;
    std::size_t total_blocks = 0;
    for (std::size_t i = 0; i < 10'000; ++i) {
        std::vector<RtcpPacket> packets;
        const std::size_t blocks = 2 + rng.Below(4);
        for (std::size_t b = 0; b < blocks; ++b) {
            packets.push_back(RandomPacket(&rng));
        }
        const std::vector<std::uint8_t> bytes = EncodeCompound(packets);
        if (bytes.empty()) {
            continue;  // 随机 NACK 可能出现空列表（合法），不会为空包；保险跳过。
        }
        std::vector<RtcpPacket> parsed;
        MEDIA_CHECK(ParseCompound(bytes.data(), bytes.size(), &parsed));
        MEDIA_CHECK_EQ(parsed.size(), packets.size());
        MEDIA_CHECK(EncodeCompound(parsed) == bytes);
        ++round_trips;
        total_blocks += packets.size();
    }
    MEDIA_CHECK_EQ(round_trips, std::size_t{10'000});

    // 1e4 个伪 RTCP 包的 SRTCP 往返（长度 8..2008，4 字节对齐）。
    SrtcpSession session = MakeSrtcp();
    std::size_t srtcp_round_trips = 0;
    for (std::size_t i = 0; i < 10'000; ++i) {
        const std::size_t size = 8 + 4 * static_cast<std::size_t>(rng.Below(500));
        std::vector<std::uint8_t> plain(size, 0);
        plain[0] = 0x80;
        plain[1] = 201;
        const std::uint16_t words = static_cast<std::uint16_t>(size / 4U - 1U);
        plain[2] = static_cast<std::uint8_t>(words >> 8U);
        plain[3] = static_cast<std::uint8_t>(words & 0xFFU);
        for (std::size_t j = 4; j < size; ++j) {
            plain[j] = rng.Byte();
        }
        const std::uint32_t index = static_cast<std::uint32_t>(rng.Next() & kSrtcpMaxIndex);
        const std::vector<std::uint8_t> protected_packet = session.Protect(plain, index);
        MEDIA_CHECK(!protected_packet.empty());
        std::vector<std::uint8_t> decrypted;
        std::uint32_t parsed_index = 0;
        MEDIA_CHECK(session.Unprotect(protected_packet.data(), protected_packet.size(), &decrypted,
                                      &parsed_index));
        MEDIA_CHECK(decrypted == plain);
        MEDIA_CHECK_EQ(parsed_index, index);
        ++srtcp_round_trips;
    }
    MEDIA_CHECK_EQ(srtcp_round_trips, std::size_t{10'000});

    // 1e3 次随机单字节篡改：必须全部拒绝。
    std::size_t tamper_rejected = 0;
    for (std::size_t i = 0; i < 1'000; ++i) {
        const std::vector<std::uint8_t> plain = FixtureCompoundBytes();
        const std::vector<std::uint8_t> protected_packet =
            session.Protect(plain, static_cast<std::uint32_t>(i));
        std::vector<std::uint8_t> tampered = protected_packet;
        const std::size_t offset = static_cast<std::size_t>(rng.Below(
            static_cast<std::uint32_t>(tampered.size())));
        tampered[offset] = static_cast<std::uint8_t>(tampered[offset] ^
                                                     static_cast<std::uint8_t>(1U << rng.Below(8)));
        std::vector<std::uint8_t> out;
        if (!session.Unprotect(tampered.data(), tampered.size(), &out)) {
            ++tamper_rejected;
        }
    }
    MEDIA_CHECK_EQ(tamper_rejected, std::size_t{1'000});

    // 1e5 包 / 1% 丢包：NackScheduler 的请求间隔必须 ≥ RTT。
    NackSchedulerConfig config;
    config.initial_rtt_ms = 100;
    NackScheduler scheduler(config);
    std::map<std::uint16_t, std::uint64_t> last_request;
    std::size_t rate_violations = 0;
    std::size_t request_count = 0;
    std::size_t lost_count = 0;
    for (std::size_t i = 0; i < 100'000; ++i) {
        const std::uint16_t seq = static_cast<std::uint16_t>(i);
        const std::uint64_t now_ms = static_cast<std::uint64_t>(i) * 2U;  // 每包 2ms。
        const bool lost = (rng.Below(100) == 0);
        if (lost) {
            ++lost_count;
            continue;
        }
        const std::vector<std::uint16_t> requests = scheduler.OnPacket(seq, now_ms);
        for (std::uint16_t requested : requests) {
            ++request_count;
            auto it = last_request.find(requested);
            if (it != last_request.end() && now_ms - it->second < 100U) {
                ++rate_violations;
            }
            last_request[requested] = now_ms;
        }
    }
    MEDIA_CHECK_EQ(rate_violations, std::size_t{0});
    MEDIA_CHECK_GE(request_count, lost_count);
    std::printf("[stress] rtcp 1e4 compound (%zu blocks), srtcp 1e4, tamper 1e3, "
                "nack 1e5 packets (lost=%zu, requests=%zu, rate violations=%zu)\n",
                total_blocks, lost_count, request_count, rate_violations);
}

// ---------------------------------------------------------------------------
// B2 四类（2026-11-28）：①1e6 解析 ②随机 RTP 头/RTCP ③3 场景 ④混合 + 变异靶
// ---------------------------------------------------------------------------

/// @brief 随机合法 RTP 包（12B 固定头 + 0–15 CSRC + 可选扩展 + 负载）。
/// @param rng [in] 固定种子随机源。
/// @param view [out] 与返回字节一致的**独立期望值**（不经过 Parse，避免同源对照）。
/// @return 包字节（长度 >= 12）。
std::vector<std::uint8_t> MakeRandomRtp(Rng* rng, RtpPacketView* view) {
    const std::uint8_t csrc_count = static_cast<std::uint8_t>(rng->Below(16));
    const bool has_extension = rng->Below(4) == 0;
    const std::uint16_t extension_words =
        has_extension ? static_cast<std::uint16_t>(rng->Below(8)) : 0;
    const std::size_t header_bytes =
        12U + 4U * static_cast<std::size_t>(csrc_count) +
        (has_extension ? 4U + 4U * static_cast<std::size_t>(extension_words) : 0U);
    std::vector<std::uint8_t> bytes(header_bytes + rng->Below(96));
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        bytes[i] = rng->Byte();
    }

    view->version = 2;
    view->padding = false;
    view->extension = has_extension;
    view->csrc_count = csrc_count;
    view->marker = rng->Below(2) != 0;
    view->payload_type = static_cast<std::uint8_t>(rng->Below(128));
    view->sequence = static_cast<std::uint16_t>(rng->Next());
    view->timestamp = static_cast<std::uint32_t>(rng->Next());
    view->ssrc = static_cast<std::uint32_t>(rng->Next());
    view->csrc_offset = 12U;
    view->extension_offset = has_extension ? 12U + 4U * csrc_count : header_bytes;
    view->payload_offset = header_bytes;
    view->payload_bytes = static_cast<std::int32_t>(bytes.size() - header_bytes);
    view->extension_profile = has_extension ? 0xBEDEU : 0U;
    view->extension_words = extension_words;

    bytes[0] = static_cast<std::uint8_t>(0x80U | (has_extension ? 0x10U : 0U) | csrc_count);
    bytes[1] = static_cast<std::uint8_t>((view->marker ? 0x80U : 0U) |
                                         (view->payload_type & 0x7FU));
    bytes[2] = static_cast<std::uint8_t>(view->sequence >> 8U);
    bytes[3] = static_cast<std::uint8_t>(view->sequence & 0xFFU);
    bytes[4] = static_cast<std::uint8_t>(view->timestamp >> 24U);
    bytes[5] = static_cast<std::uint8_t>((view->timestamp >> 16U) & 0xFFU);
    bytes[6] = static_cast<std::uint8_t>((view->timestamp >> 8U) & 0xFFU);
    bytes[7] = static_cast<std::uint8_t>(view->timestamp & 0xFFU);
    bytes[8] = static_cast<std::uint8_t>(view->ssrc >> 24U);
    bytes[9] = static_cast<std::uint8_t>((view->ssrc >> 16U) & 0xFFU);
    bytes[10] = static_cast<std::uint8_t>((view->ssrc >> 8U) & 0xFFU);
    bytes[11] = static_cast<std::uint8_t>(view->ssrc & 0xFFU);
    if (has_extension) {
        const std::size_t ext = 12U + 4U * csrc_count;
        bytes[ext] = 0xBE;
        bytes[ext + 1U] = 0xDE;
        bytes[ext + 2U] = static_cast<std::uint8_t>(extension_words >> 8U);
        bytes[ext + 3U] = static_cast<std::uint8_t>(extension_words & 0xFFU);
    }
    return bytes;
}

void TestB2FourClass() {
    Rng rng(0xB2C0FFEE2026ULL);

    // ① 1e6 次解析：5 块复合包 + 单块 SR 交替；每 1000 次核对一次结果。
    const std::vector<RtcpPacket> fixture = MakeFixture();
    const std::vector<std::uint8_t> compound = EncodeCompound(fixture);
    const std::vector<std::uint8_t> single_sr =
        EncodeRtcpPacket(RtcpPacket{MakeSenderReport()});
    MEDIA_CHECK(!compound.empty());
    MEDIA_CHECK(!single_sr.empty());

    constexpr std::size_t kParseIters = 1000000;
    std::size_t compound_ok = 0;
    std::size_t single_ok = 0;
    std::uint64_t parsed_blocks = 0;
    for (std::size_t i = 0; i < kParseIters; ++i) {
        std::vector<RtcpPacket> blocks;
        if (ParseCompound(compound.data(), compound.size(), &blocks)) {
            ++compound_ok;
            parsed_blocks += blocks.size();
            if ((i % 1000U) == 0) {
                MEDIA_CHECK_EQ(blocks.size(), fixture.size());
                MEDIA_CHECK(blocks == fixture);
            }
        }
        RtcpPacket one;
        if (ParseRtcpPacket(single_sr.data(), single_sr.size(), &one)) {
            ++single_ok;
            if ((i % 1000U) == 0) {
                MEDIA_CHECK(std::holds_alternative<RtcpSenderReport>(one.body));
            }
        }
    }
    MEDIA_CHECK_EQ(compound_ok, kParseIters);
    MEDIA_CHECK_EQ(single_ok, kParseIters);
    MEDIA_CHECK_EQ(parsed_blocks, static_cast<std::uint64_t>(kParseIters) * fixture.size());

    // ② 随机 RTP 头（CSRC 0–15 / 可选扩展 / 随机 PT/seq/ts/ssrc）1e4 次解析。
    std::size_t rtp_ok = 0;
    for (std::size_t i = 0; i < 10000; ++i) {
        RtpPacketView expected;
        const std::vector<std::uint8_t> bytes = MakeRandomRtp(&rng, &expected);
        RtpPacketView parsed;
        if (!RtpPacketView::Parse(bytes.data(), bytes.size(), &parsed)) {
            continue;
        }
        ++rtp_ok;
        MEDIA_CHECK_EQ(parsed.version, expected.version);
        MEDIA_CHECK_EQ(parsed.extension, expected.extension);
        MEDIA_CHECK_EQ(parsed.csrc_count, expected.csrc_count);
        MEDIA_CHECK_EQ(parsed.marker, expected.marker);
        MEDIA_CHECK_EQ(parsed.payload_type, expected.payload_type);
        MEDIA_CHECK_EQ(parsed.sequence, expected.sequence);
        MEDIA_CHECK_EQ(parsed.timestamp, expected.timestamp);
        MEDIA_CHECK_EQ(parsed.ssrc, expected.ssrc);
        MEDIA_CHECK_EQ(parsed.payload_offset, expected.payload_offset);
        MEDIA_CHECK_EQ(parsed.payload_bytes, expected.payload_bytes);
        MEDIA_CHECK_EQ(parsed.extension_words, expected.extension_words);
    }
    MEDIA_CHECK_EQ(rtp_ok, std::size_t{10000});

    // ② 随机 RTCP 字段（RC 0–5、随机 SSRC/计数/报告块）1e4 次编码→解析往返。
    std::size_t rtcp_random_ok = 0;
    for (std::size_t i = 0; i < 10000; ++i) {
        RtcpSenderReport sr;
        sr.sender_ssrc = static_cast<std::uint32_t>(rng.Next());
        sr.ntp_seconds = static_cast<std::uint32_t>(rng.Next());
        sr.ntp_fractions = static_cast<std::uint32_t>(rng.Next());
        sr.rtp_timestamp = static_cast<std::uint32_t>(rng.Next());
        sr.packet_count = static_cast<std::uint32_t>(rng.Next());
        sr.octet_count = static_cast<std::uint32_t>(rng.Next());
        const std::uint32_t block_count = rng.Below(6);
        for (std::uint32_t b = 0; b < block_count; ++b) {
            sr.report_blocks.push_back(MakeReportBlock(
                static_cast<std::uint32_t>(rng.Next()), static_cast<std::uint8_t>(rng.Byte()),
                static_cast<std::int32_t>(rng.Next() % 1000001U),
                static_cast<std::uint32_t>(rng.Next()), static_cast<std::uint32_t>(rng.Next()),
                static_cast<std::uint32_t>(rng.Next()), static_cast<std::uint32_t>(rng.Next())));
        }
        const RtcpPacket packet{sr};
        const std::vector<std::uint8_t> bytes = EncodeRtcpPacket(packet);
        RtcpPacket parsed;
        if (!bytes.empty() && ParseRtcpPacket(bytes.data(), bytes.size(), &parsed) &&
            parsed == packet) {
            ++rtcp_random_ok;
        }
    }
    MEDIA_CHECK_EQ(rtcp_random_ok, std::size_t{10000});

    // ③ 场景 A 低延迟：单块 SR（无报告块）最小包，必须 1 块解析成功。
    RtcpSenderReport sr_min = MakeSenderReport();
    sr_min.report_blocks.clear();
    const std::vector<std::uint8_t> sr_min_bytes = EncodeRtcpPacket(RtcpPacket{sr_min});
    MEDIA_CHECK_EQ(sr_min_bytes.size(), std::size_t{28});
    std::vector<RtcpPacket> scenario_blocks;
    MEDIA_CHECK(ParseCompound(sr_min_bytes.data(), sr_min_bytes.size(), &scenario_blocks));
    MEDIA_CHECK_EQ(scenario_blocks.size(), std::size_t{1});

    // ③ 场景 B 高丢包/突发：NACK + BYE + SDES 复合（无 SR/RR），块序与字节都要对。
    std::vector<RtcpPacket> burst;
    burst.push_back(RtcpPacket{MakeNack()});
    burst.push_back(RtcpPacket{MakeBye()});
    burst.push_back(RtcpPacket{MakeSdes()});
    const std::vector<std::uint8_t> burst_bytes = EncodeCompound(burst);
    scenario_blocks.clear();
    MEDIA_CHECK(ParseCompound(burst_bytes.data(), burst_bytes.size(), &scenario_blocks));
    MEDIA_CHECK_EQ(scenario_blocks.size(), burst.size());
    MEDIA_CHECK(scenario_blocks == burst);
    // 逐块 length 与边界一致（复合包总长必须恰等于各块和）。
    std::size_t offset = 0;
    while (offset < burst_bytes.size()) {
        const std::size_t block =
            (static_cast<std::size_t>(ReadBe16(burst_bytes.data() + offset + 2U)) + 1U) * 4U;
        MEDIA_CHECK_GE(block, std::size_t{4});
        MEDIA_CHECK(block <= burst_bytes.size() - offset);
        offset += block;
    }
    MEDIA_CHECK_EQ(offset, burst_bytes.size());

    // ③ 场景 C 恶意输入：长度越界/版本错/截断/空包，必须全部拒绝。
    std::vector<std::vector<std::uint8_t>> malformed;
    {
        std::vector<std::uint8_t> bad_version = compound;
        bad_version[0] = static_cast<std::uint8_t>(bad_version[0] & 0x3FU);  // V=0。
        malformed.push_back(bad_version);
    }
    {
        std::vector<std::uint8_t> bad_length = compound;
        bad_length[3] = 0xFF;  // 首块 length 远超整包。
        malformed.push_back(bad_length);
    }
    {
        std::vector<std::uint8_t> truncated(compound.begin(), compound.end() - 4);
        malformed.push_back(truncated);
    }
    malformed.emplace_back();
    std::size_t rejected = 0;
    for (const std::vector<std::uint8_t>& bad : malformed) {
        std::vector<RtcpPacket> out;
        if (!ParseCompound(bad.data(), bad.size(), &out)) {
            ++rejected;
        }
    }
    MEDIA_CHECK_EQ(rejected, malformed.size());

    // ④ 混合 + 变异靶：合法复合包与「length 低字节翻转 1 位」交替 1e4 轮。
    // 变异靶 = `src/media/rtcp_packet.cpp:570` 的 `consumed != block_bytes` 校验：
    // 删掉它（或放宽块边界）后，被篡改的复合包会被接受 → 本段红。
    std::size_t mixed_ok = 0;
    std::size_t tamper_rejected = 0;
    for (std::size_t i = 0; i < 10000; ++i) {
        std::vector<RtcpPacket> out;
        if (ParseCompound(compound.data(), compound.size(), &out) && out == fixture) {
            ++mixed_ok;
        }
        std::vector<std::uint8_t> tampered = compound;
        tampered[3] = static_cast<std::uint8_t>(tampered[3] ^ 0x01U);
        std::vector<RtcpPacket> tampered_out;
        if (!ParseCompound(tampered.data(), tampered.size(), &tampered_out)) {
            ++tamper_rejected;
        }
    }
    MEDIA_CHECK_EQ(mixed_ok, std::size_t{10000});
    MEDIA_CHECK_EQ(tamper_rejected, std::size_t{10000});
    std::printf("[b2] rtcp: 1e6 compound parses (%llu blocks), 1e4 random rtp, "
                "1e4 random rtcp, 3 scenarios, 1e4 mixed, tamper rejected=%zu\n",
                static_cast<unsigned long long>(parsed_blocks), tamper_rejected);
}

// ---------------------------------------------------------------------------
// B-2：RTCP **编码**压测（此前只压解析，编码仅 1e4 随机）
//
// 每类（SR/RR/SDES/BYE/NACK/PLI/REMB）编码 1e6 次，其中每 100 次抽一次
// 「编码 → 单块解析 → 逐字段/逐字节相等」回环（每类 1e4 次回环，共 7e4）。
// PLI/REMB 走 `RtcpRawPacket`（PT=206 PSFB，FMT=1/15），验证未知 PT 块的
// 编码-解析透传不丢字节。
//
// 变异靶：`src/media/rtcp_packet.cpp` 的 `AppendHeader` 把
// `total_bytes / 4U - 1U` 改成 `total_bytes / 4U`（length 多声明 1 个字）。
// 改坏后本段 7 类的回环全部失败（解析要求 (length+1)*4 == 块长）→ 红；
// 还原后绿。
// ---------------------------------------------------------------------------
RtcpPacket MakePliRtcp() {
    RtcpRawPacket raw;
    raw.count = 1;           // FMT=1：PLI（RFC 4585 §6.3.1）。
    raw.payload_type = 206;  // PSFB。
    raw.bytes = {0x81U, 206U, 0x00U, 0x02U, 0x11U, 0x22U, 0x33U, 0x44U,
                 0x55U, 0x66U, 0x77U, 0x88U};
    return RtcpPacket{raw};
}

RtcpPacket MakeRembRtcp() {
    RtcpRawPacket raw;
    raw.count = 15;          // FMT=15：REMB。
    raw.payload_type = 206;  // PSFB。
    // 4B 头 + sender SSRC + media SSRC + "REMB" + exp/bitrate + 3 个 SSRC = 28B。
    raw.bytes = {0x8FU, 206U, 0x00U, 0x06U,
                 0xAAU, 0xBBU, 0xCCU, 0xDDU,
                 0x11U, 0x22U, 0x33U, 0x44U,
                 'R',   'E',   'M',   'B',
                 0x40U, 0x09U, 0x27U, 0xC0U,
                 0x01U, 0x02U, 0x03U, 0x04U,
                 0x05U, 0x06U, 0x07U, 0x08U};
    return RtcpPacket{raw};
}

void TestB2EncodeStress() {
    struct Case {
        const char* name;
        std::vector<RtcpPacket> variants;
    };
    std::vector<Case> cases;
    {
        Case item{"SR", {}};
        for (std::uint32_t index = 0; index < 4; ++index) {
            RtcpSenderReport sr = MakeSenderReport();
            sr.sender_ssrc += index;
            sr.rtp_timestamp += index * 960U;
            item.variants.push_back(RtcpPacket{sr});
        }
        cases.push_back(std::move(item));
    }
    {
        Case item{"RR", {}};
        for (std::uint32_t index = 0; index < 4; ++index) {
            RtcpReceiverReport rr = MakeReceiverReport();
            rr.reporter_ssrc += index * 7U;
            item.variants.push_back(RtcpPacket{rr});
        }
        cases.push_back(std::move(item));
    }
    {
        Case item{"SDES", {}};
        for (std::uint32_t index = 0; index < 4; ++index) {
            RtcpSdes sdes = MakeSdes();
            for (RtcpSdesChunk& chunk : sdes.chunks) {
                chunk.ssrc += index;
            }
            item.variants.push_back(RtcpPacket{sdes});
        }
        cases.push_back(std::move(item));
    }
    {
        Case item{"BYE", {}};
        for (std::uint32_t index = 0; index < 4; ++index) {
            RtcpBye bye = MakeBye();
            for (std::uint32_t& ssrc : bye.ssrcs) {
                ssrc += index;
            }
            item.variants.push_back(RtcpPacket{bye});
        }
        cases.push_back(std::move(item));
    }
    {
        Case item{"NACK", {}};
        for (std::uint32_t index = 0; index < 4; ++index) {
            NackPacket nack = MakeNack();
            nack.sender_ssrc += index;
            item.variants.push_back(RtcpPacket{nack});
        }
        cases.push_back(std::move(item));
    }
    {
        Case item{"PLI", {}};
        for (std::uint32_t index = 0; index < 4; ++index) {
            RtcpRawPacket raw = std::get<RtcpRawPacket>(MakePliRtcp().body);
            const std::uint32_t ssrc = 0x11223344U + index;
            raw.bytes[4] = static_cast<std::uint8_t>(ssrc >> 24U);
            raw.bytes[5] = static_cast<std::uint8_t>(ssrc >> 16U);
            raw.bytes[6] = static_cast<std::uint8_t>(ssrc >> 8U);
            raw.bytes[7] = static_cast<std::uint8_t>(ssrc);
            item.variants.push_back(RtcpPacket{raw});
        }
        cases.push_back(std::move(item));
    }
    {
        Case item{"REMB", {}};
        for (std::uint32_t index = 0; index < 4; ++index) {
            RtcpRawPacket raw = std::get<RtcpRawPacket>(MakeRembRtcp().body);
            raw.bytes[23] = static_cast<std::uint8_t>(raw.bytes[23] + index);  // 位率低字节。
            item.variants.push_back(RtcpPacket{raw});
        }
        cases.push_back(std::move(item));
    }

    constexpr std::size_t kEncodes = 1000000;                        // 每类 1e6 次编码。
    constexpr std::size_t kRoundTripEvery = 100;                     // 每 100 次抽 1 次回环。
    constexpr std::size_t kRoundTrips = kEncodes / kRoundTripEvery;  // 1e4/类。

    std::size_t total_encodes = 0;
    std::size_t total_round_trips = 0;
    for (const Case& item : cases) {
        std::size_t encoded_ok = 0;
        std::size_t round_trip_ok = 0;
        std::uint64_t bytes_total = 0;
        for (std::size_t index = 0; index < kEncodes; ++index) {
            const RtcpPacket& packet = item.variants[index & 3U];
            const std::vector<std::uint8_t> bytes = EncodeRtcpPacket(packet);
            // 编码不变量：非空、4 字节对齐、length 恰为 size/4-1。
            if (!bytes.empty() && bytes.size() % 4U == 0U &&
                (bytes.size() / 4U - 1U) == ReadBe16(bytes.data() + 2U)) {
                ++encoded_ok;
            }
            bytes_total += bytes.size();
            if (index % kRoundTripEvery == 0) {
                RtcpPacket parsed;
                std::size_t consumed = 0;
                if (!bytes.empty() &&
                    ParseRtcpPacket(bytes.data(), bytes.size(), &parsed, &consumed) &&
                    consumed == bytes.size() && parsed == packet) {
                    ++round_trip_ok;
                }
            }
        }
        MEDIA_CHECK_EQ(encoded_ok, kEncodes);
        MEDIA_CHECK_EQ(round_trip_ok, kRoundTrips);
        MEDIA_CHECK_GE(bytes_total, static_cast<std::uint64_t>(kEncodes) * 12U);
        total_encodes += kEncodes;
        total_round_trips += round_trip_ok;
        std::printf("[b2-encode] %-4s encodes=%zu round_trips=%zu/%zu avg_bytes=%.1f\n",
                    item.name, encoded_ok, round_trip_ok, kRoundTrips,
                    static_cast<double>(bytes_total) / static_cast<double>(kEncodes));
    }
    MEDIA_CHECK_EQ(total_encodes, kEncodes * cases.size());
    MEDIA_CHECK_EQ(total_round_trips, kRoundTrips * cases.size());
    std::printf("[b2-encode] total: %zu encodes (7 classes), %zu round-trips, all equal\n",
                total_encodes, total_round_trips);
}


}  // namespace

int main() {
    std::printf("[rtcp] G7 + G9 RTCP compound / SRTCP / NACK / RTT\n");
    TestSenderReportRoundTrip();
    TestReceiverReportRoundTrip();
    TestSdesRoundTrip();
    TestByeRoundTrip();
    TestCompoundRoundTrip();
    TestCompoundMalformed();
    TestNackInCompound();
    TestSrtcpKnownVector();
    TestSrtcpRoundTrip();
    TestSrtcpTamperReject();
    TestSrtcpKeyingMaterial();
    TestRttEstimator();
    TestNackScheduler();
    TestNackSchedulerRetryLimit();
    TestStress();
    TestB2FourClass();
    TestB2EncodeStress();
    return media_test::Finish("test_rtcp");
}
