/**
 * @file test_protocol_ack_time.cpp
 * @brief G1 反馈通道 C1：kAck 到达时间表（kCapArrivalTime）的编解码与降级。
 * @details 覆盖四类硬约束：
 *          1) 往返：随机 1000 组「SACK 块 + 时间表」编码→解码逐字段一致，
 *             并端到端过 BuildFrame / ParseFrame；
 *          2) 旧格式兼容：8B 与 9+4n 两种旧载荷用 golden 字节校验，编码结果
 *             逐字节不变、解码后 has_arrivals()==false——新端对旧载荷的行为
 *             与改动前完全相同；
 *          3) 越界降级：时间表 17 项 / 尾部多 3B / 少 1B → 降级空表且不崩；
 *             声明超出实际、nblocks 非法 → 整帧拒绝；
 *          4) 尺寸：满配（16 块 + 16 项）载荷 = kAckPayloadMaxBytes，单帧
 *             不超过 kMaxFrameBytes / kMaxFramePayload。
 *          另外做全长度截断与随机变异，保证任何输入都不越界、不崩。
 * @author go2cpp contributors
 * @date 2026-11-08
 * @copyright MIT License
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "go2cpp/bento/net/protocol.hpp"
#include "test_util.hpp"

namespace {

using namespace go2cpp::bento;

/// 测试侧独立的大端写入：故意不复用被测实现，避免「自己验自己」。
void StoreU16(std::uint8_t* out, std::uint16_t value) {
    out[0] = static_cast<std::uint8_t>(value >> 8);
    out[1] = static_cast<std::uint8_t>(value);
}

void StoreU32(std::uint8_t* out, std::uint32_t value) {
    out[0] = static_cast<std::uint8_t>(value >> 24);
    out[1] = static_cast<std::uint8_t>(value >> 16);
    out[2] = static_cast<std::uint8_t>(value >> 8);
    out[3] = static_cast<std::uint8_t>(value);
}

std::uint32_t NextRandom(std::uint32_t* state) {
    *state = (*state) * 1664525U + 1013904223U;
    return *state;
}

bool SameBlocks(const AckState& lhs, const AckState& rhs) {
    if (lhs.sack_block_count != rhs.sack_block_count) {
        return false;
    }
    for (std::size_t i = 0; i < lhs.sack_block_count; ++i) {
        if (lhs.sack_blocks[i].start_offset != rhs.sack_blocks[i].start_offset ||
            lhs.sack_blocks[i].length != rhs.sack_blocks[i].length) {
            return false;
        }
    }
    return true;
}

bool SameArrivals(const AckState& lhs, const AckState& rhs) {
    if (lhs.arrival_count != rhs.arrival_count) {
        return false;
    }
    for (std::size_t i = 0; i < lhs.arrival_count; ++i) {
        if (lhs.arrivals[i].seq_offset != rhs.arrivals[i].seq_offset ||
            lhs.arrivals[i].delta_ms != rhs.arrivals[i].delta_ms) {
            return false;
        }
    }
    return true;
}

bool SameAck(const AckState& lhs, const AckState& rhs) {
    return lhs.ack_seq == rhs.ack_seq && lhs.ack_bits == rhs.ack_bits &&
           SameBlocks(lhs, rhs) && SameArrivals(lhs, rhs);
}

/// 组一个纯 ACK 帧（不捎带 ACK 段）。
std::vector<std::uint8_t> MakeAckFrame(const std::uint8_t* payload, std::size_t bytes) {
    FrameHeader header;
    header.type = FrameType::kAck;
    header.channel = kChannelMove;
    header.seq = 1;
    return BuildFrame(header, nullptr, payload, bytes);
}

// ---------------------------------------------------------------------------
// 常量与能力位
// ---------------------------------------------------------------------------

void TestCapabilityAndConstants() {
    // 能力位必须与 SACK 扩展不重叠，否则旧端会把新能力误认成 SACK。
    BENTO_CHECK_EQ(static_cast<unsigned>(kCapArrivalTime), 0x0002U);
    BENTO_CHECK_EQ(static_cast<unsigned>(kCapArrivalTime & kCapSackExt), 0U);
    BENTO_CHECK_EQ(kMaxArrivalTimes, 16U);
    BENTO_CHECK_EQ(kArrivalTimeEntryBytes, 4U);
    BENTO_CHECK_EQ(kArrivalTableMaxBytes, 64U);
    // 兼容性硬约束：SACK 块与时间表共享 16 个 4B 单元，所以 ACK 载荷上限
    // 仍是 9 + 16*4 = 73B，长度空间（8B / 9+4k, k∈[1,16]）与改动前一致。
    BENTO_CHECK_EQ(kAckExtUnitMax, kMaxSackBlocks);
    BENTO_CHECK_EQ(kAckPayloadMaxBytes, 73U);
    BENTO_CHECK_EQ(kAckPayloadMaxBytes,
                   kAckExtHeaderBytes + kMaxSackBlocks * kSackBlockBytes);
    BENTO_CHECK(kAckPayloadMaxBytes <= kMaxFramePayload);
    BENTO_CHECK(kMaxFrameBytes <= 1500U);
    // 长度门禁与改动前逐条一致（既有 SACK 测试也依赖 73 合法 / 77 非法）。
    BENTO_CHECK(IsValidAckPayloadSize(kAckPayloadMaxBytes));
    BENTO_CHECK(!IsValidAckPayloadSize(kAckPayloadMaxBytes + kSackBlockBytes));
    BENTO_CHECK(!IsValidAckPayloadSize(kAckExtHeaderBytes));
}

// ---------------------------------------------------------------------------
// 旧格式兼容：golden 字节（这里是「改动前逐字节一致」的直接证据）
// ---------------------------------------------------------------------------

void TestGoldenLegacyPayload() {
    // 改动前 8B ACK 的线上字节：ack_seq=0x01020304, ack_bits=0xA1B2C3D4。
    const std::uint8_t wire[kAckBytes] = {0x01, 0x02, 0x03, 0x04,
                                          0xA1, 0xB2, 0xC3, 0xD4};
    AckState decoded;
    BENTO_CHECK(DecodeAckPayload(wire, sizeof(wire), &decoded));
    BENTO_CHECK_EQ(decoded.ack_seq, 0x01020304U);
    BENTO_CHECK_EQ(decoded.ack_bits, 0xA1B2C3D4U);
    BENTO_CHECK_EQ(decoded.sack_block_count, 0);
    BENTO_CHECK_EQ(decoded.arrival_count, 0);
    BENTO_CHECK(!decoded.has_arrivals());

    // 反向编码：必须与原字节逐字节一致（无 SACK 时一个字节都不许多）。
    std::uint8_t out[kAckPayloadMaxBytes] = {};
    BENTO_CHECK_EQ(AckPayloadBytes(decoded), kAckBytes);
    BENTO_CHECK_EQ(EncodeAckPayload(decoded, out, sizeof(out)), kAckBytes);
    BENTO_CHECK(std::memcmp(out, wire, sizeof(wire)) == 0);

    // 解出来的 AckState 只带旧字段；arrivals 必须保持全零。
    BENTO_CHECK_EQ(decoded.arrivals[0].seq_offset, 0);
    BENTO_CHECK_EQ(decoded.arrivals[0].delta_ms, 0);

    // 端到端：8B 载荷的纯 ACK 帧解析后同样没有时间表。
    const std::vector<std::uint8_t> frame = MakeAckFrame(wire, sizeof(wire));
    BENTO_CHECK(!frame.empty());
    BENTO_CHECK_EQ(frame.size(), kFrameHeaderBytes + kAckBytes);
    FrameView view;
    BENTO_CHECK(ParseFrame(frame.data(), frame.size(), &view));
    BENTO_CHECK(!view.ack.has_arrivals());
    BENTO_CHECK_EQ(view.ack.ack_seq, 0x01020304U);
}

void TestGoldenSackPayload() {
    // 改动前 9+4n 的两块载荷：ack_seq=7, bits=0b10, {4,4} 与 {40,2}。
    const std::uint8_t wire[kAckExtHeaderBytes + 2 * kSackBlockBytes] = {
        0x00, 0x00, 0x00, 0x07,  // ack_seq = 7
        0x00, 0x00, 0x00, 0x02,  // ack_bits = 0b10
        0x02,                    // nblocks = 2
        0x00, 0x04, 0x00, 0x04,  // {start 4, len 4} -> seq 11..14
        0x00, 0x28, 0x00, 0x02,  // {start 40, len 2} -> seq 47..48
    };
    AckState decoded;
    BENTO_CHECK(DecodeAckPayload(wire, sizeof(wire), &decoded));
    BENTO_CHECK_EQ(decoded.ack_seq, 7U);
    BENTO_CHECK_EQ(decoded.ack_bits, 0x00000002U);
    BENTO_CHECK_EQ(static_cast<unsigned>(decoded.sack_block_count), 2U);
    BENTO_CHECK_EQ(decoded.sack_blocks[0].start_offset, 4);
    BENTO_CHECK_EQ(decoded.sack_blocks[0].length, 4);
    BENTO_CHECK_EQ(decoded.sack_blocks[1].start_offset, 40);
    BENTO_CHECK_EQ(decoded.sack_blocks[1].length, 2);
    // 旧载荷里没有时间表：必须为 false，且字段全零。
    BENTO_CHECK(!decoded.has_arrivals());
    BENTO_CHECK_EQ(decoded.arrival_count, 0);
    BENTO_CHECK_EQ(decoded.arrivals[0].seq_offset, 0);

    // 反向编码逐字节一致：C1 不改动 9+4n 的任何字节。
    std::uint8_t out[kAckPayloadMaxBytes] = {};
    BENTO_CHECK_EQ(AckPayloadBytes(decoded), sizeof(wire));
    BENTO_CHECK_EQ(EncodeAckPayload(decoded, out, sizeof(out)), sizeof(wire));
    BENTO_CHECK(std::memcmp(out, wire, sizeof(wire)) == 0);

    // 端到端保持同样的旧语义。
    const std::vector<std::uint8_t> frame = MakeAckFrame(wire, sizeof(wire));
    FrameView view;
    BENTO_CHECK(ParseFrame(frame.data(), frame.size(), &view));
    BENTO_CHECK(!view.ack.has_arrivals());
    BENTO_CHECK(SameBlocks(decoded, view.ack));
}

void TestGoldenArrivalPayload() {
    // 1 个 SACK 块 + 2 项时间表的完整线上字节（21B）。
    const std::uint8_t wire[kAckExtHeaderBytes + kSackBlockBytes +
                            2 * kArrivalTimeEntryBytes] = {
        0x00, 0x00, 0x00, 0x09,  // ack_seq = 9
        0x00, 0x00, 0x00, 0x01,  // ack_bits = 1
        0x01,                    // nblocks = 1
        0x00, 0x04, 0x00, 0x02,  // {start 4, len 2}
        0x00, 0x08, 0x00, 0x0C,  // {seq_offset 8, delta_ms 12}
        0x00, 0x0B, 0x00, 0x1E,  // {seq_offset 11, delta_ms 30}
    };
    AckState decoded;
    BENTO_CHECK(DecodeAckPayload(wire, sizeof(wire), &decoded));
    BENTO_CHECK(decoded.has_arrivals());
    BENTO_CHECK_EQ(static_cast<unsigned>(decoded.arrival_count), 2U);
    BENTO_CHECK_EQ(decoded.arrivals[0].seq_offset, 8);
    BENTO_CHECK_EQ(decoded.arrivals[0].delta_ms, 12);
    BENTO_CHECK_EQ(decoded.arrivals[1].seq_offset, 11);
    BENTO_CHECK_EQ(decoded.arrivals[1].delta_ms, 30);
    BENTO_CHECK_EQ(static_cast<unsigned>(decoded.sack_block_count), 1U);

    std::uint8_t out[kAckPayloadMaxBytes] = {};
    BENTO_CHECK_EQ(AckPayloadBytes(decoded), sizeof(wire));
    BENTO_CHECK_EQ(EncodeAckPayload(decoded, out, sizeof(out)), sizeof(wire));
    BENTO_CHECK(std::memcmp(out, wire, sizeof(wire)) == 0);

    // 端到端：BuildFrame / ParseFrame 不改变时间表。
    const std::vector<std::uint8_t> frame = MakeAckFrame(wire, sizeof(wire));
    BENTO_CHECK(!frame.empty());
    BENTO_CHECK_EQ(frame.size(), kFrameHeaderBytes + sizeof(wire));
    FrameView view;
    BENTO_CHECK(ParseFrame(frame.data(), frame.size(), &view));
    BENTO_CHECK(SameAck(decoded, view.ack));
}

// ---------------------------------------------------------------------------
// 随机往返（1000 组，含端到端）
// ---------------------------------------------------------------------------

void TestRandomRoundTrip() {
    std::uint32_t state = 0x5EED1234U;
    int mismatches = 0;
    int decoded_ok = 0;
    for (int iter = 0; iter < 1000; ++iter) {
        AckState ack;
        ack.ack_seq = NextRandom(&state);
        ack.ack_bits = NextRandom(&state);
        // 0..16 块，块间升序不重叠（发送端的合法形态）；块数可以为 0，
        // 此时时间表直接挂在 ack_bits 位图之后。
        const std::size_t blocks = NextRandom(&state) % (kMaxSackBlocks + 1);
        ack.sack_block_count = static_cast<std::uint8_t>(blocks);
        std::uint32_t start = 1 + NextRandom(&state) % 5;
        for (std::size_t i = 0; i < blocks; ++i) {
            const std::uint32_t length = 1 + NextRandom(&state) % 48;
            ack.sack_blocks[i].start_offset = static_cast<std::uint16_t>(start);
            ack.sack_blocks[i].length = static_cast<std::uint16_t>(length);
            start += length + 1 + NextRandom(&state) % 3;
        }
        // 时间表与块共享 16 单元预算：0..(16-blocks) 项，offset 严格升序。
        const std::size_t slots = kMaxSackBlocks - blocks;
        const std::size_t arrivals =
            slots == 0 ? 0 : NextRandom(&state) % (slots + 1);
        ack.arrival_count = static_cast<std::uint8_t>(arrivals);
        std::uint32_t seq_offset = 1 + NextRandom(&state) % 7;
        for (std::size_t i = 0; i < arrivals; ++i) {
            ack.arrivals[i].seq_offset = static_cast<std::uint16_t>(seq_offset);
            ack.arrivals[i].delta_ms = static_cast<std::uint16_t>(NextRandom(&state) & 0xFFFFU);
            seq_offset += 1 + NextRandom(&state) % 11;
        }

        std::uint8_t buffer[kAckPayloadMaxBytes] = {};
        const std::size_t expected = AckPayloadBytes(ack);
        const std::size_t bytes = EncodeAckPayload(ack, buffer, sizeof(buffer));
        if (bytes != expected) {
            ++mismatches;
        }
        AckState decoded;
        if (!DecodeAckPayload(buffer, bytes, &decoded) || !SameAck(ack, decoded)) {
            ++mismatches;
        } else {
            ++decoded_ok;
        }

        // 端到端：帧层不得改变 AckState 的任何字段。
        const std::vector<std::uint8_t> frame = MakeAckFrame(buffer, bytes);
        FrameView view;
        if (frame.empty() || !ParseFrame(frame.data(), frame.size(), &view) ||
            !SameAck(ack, view.ack)) {
            ++mismatches;
        }
    }
    BENTO_CHECK_EQ(decoded_ok, 1000);
    BENTO_CHECK_EQ(mismatches, 0);
}

// ---------------------------------------------------------------------------
// 越界：时间表超限 / 尾部长度不整 → 降级空表
// ---------------------------------------------------------------------------

void TestArrivalOverflowDegrades() {
    // 1 个 SACK 块 {4,4} + 17 项时间表 = 81B；形状仍是 9+4k，但项数超限。
    std::uint8_t payload[kAckPayloadMaxBytes + 16] = {};
    StoreU32(payload, 100);
    StoreU32(payload + 4, 0);
    payload[8] = 1;
    StoreU16(payload + kAckExtHeaderBytes, 4);
    StoreU16(payload + kAckExtHeaderBytes + 2, 4);
    std::size_t offset = kAckExtHeaderBytes + kSackBlockBytes;
    for (std::size_t i = 0; i < kMaxArrivalTimes + 1; ++i) {
        StoreU16(payload + offset, static_cast<std::uint16_t>(i + 1));
        StoreU16(payload + offset + 2, static_cast<std::uint16_t>(i));
        offset += kArrivalTimeEntryBytes;
    }
    BENTO_CHECK_EQ(offset, 81U);
    // 18 个 4B 单元（1 块 + 17 项）超过 16 单元预算：线格式长度非法。
    BENTO_CHECK(!IsValidAckPayloadSize(offset));

    AckState decoded;
    BENTO_CHECK(DecodeAckPayload(payload, offset, &decoded));
    BENTO_CHECK_EQ(static_cast<unsigned>(decoded.sack_block_count), 1U);
    BENTO_CHECK_EQ(decoded.sack_blocks[0].start_offset, 4);
    BENTO_CHECK_EQ(decoded.arrival_count, 0);  // 降级为空表
    BENTO_CHECK(!decoded.has_arrivals());

    // 端到端：长度超过预算 -> 组帧返回空；即使手工拼出完整帧，解析层也会
    // 在长度门禁处拒绝。两条路径都不崩、都不会产生半截时间表。
    BENTO_CHECK(MakeAckFrame(payload, offset).empty());
    std::uint8_t raw[kFrameHeaderBytes + 81] = {};
    FrameHeader header;
    header.type = FrameType::kAck;
    header.seq = 1;
    EncodeHeader(header, raw);
    std::memcpy(raw + kFrameHeaderBytes, payload, offset);
    FrameView view;
    BENTO_CHECK(!ParseFrame(raw, sizeof(raw), &view));
}

void TestArrivalLengthMismatchDegrades() {
    // 基线：1 块 {4,4} + 2 项 = 21B，正常解析。
    std::uint8_t payload[kAckPayloadMaxBytes] = {};
    StoreU32(payload, 5);
    StoreU32(payload + 4, 0);
    payload[8] = 1;
    StoreU16(payload + 9, 4);
    StoreU16(payload + 11, 4);
    StoreU16(payload + 13, 8);
    StoreU16(payload + 15, 12);
    StoreU16(payload + 17, 9);
    StoreU16(payload + 19, 30);
    AckState decoded;
    BENTO_CHECK(DecodeAckPayload(payload, 21, &decoded));
    BENTO_CHECK_EQ(static_cast<unsigned>(decoded.arrival_count), 2U);

    // 尾部多 3 字节：剩余 11B 非 4B 对齐 -> 降级空表，SACK 保留。
    BENTO_CHECK(DecodeAckPayload(payload, 24, &decoded));
    BENTO_CHECK_EQ(decoded.arrival_count, 0);
    BENTO_CHECK_EQ(static_cast<unsigned>(decoded.sack_block_count), 1U);
    BENTO_CHECK_EQ(decoded.sack_blocks[0].length, 4);

    // 尾部少 1 字节：剩余 7B 非 4B 对齐 -> 降级空表，SACK 保留。
    BENTO_CHECK(DecodeAckPayload(payload, 20, &decoded));
    BENTO_CHECK_EQ(decoded.arrival_count, 0);
    BENTO_CHECK_EQ(static_cast<unsigned>(decoded.sack_block_count), 1U);

    // 短到连一个 SACK 块都放不下：整帧拒绝（不能猜，避免误确认）。
    BENTO_CHECK(!DecodeAckPayload(payload, 12, &decoded));
    BENTO_CHECK(!DecodeAckPayload(payload, 9, &decoded));
    // 声明 6 块但只有 21B（连 3 块都不够）：整帧拒绝（与改动前一致）。
    // 注意「声明 2 块 + 21B」是合法的——它正好拆成 2 块 + 1 个时间表条目，
    // 所以这里必须让 sack_bytes 真正超过载荷长度才能构造矛盾。
    payload[8] = 6;
    BENTO_CHECK(!DecodeAckPayload(payload, 21, &decoded));
    payload[8] = 1;

    // 线格式形状非法（多 3B / 少 1B 都不是 9+4k）：组帧与解析都拒绝，
    // 不会产生半截帧，更不会崩。
    BENTO_CHECK(!IsValidAckPayloadSize(24));
    BENTO_CHECK(!IsValidAckPayloadSize(20));
    BENTO_CHECK(MakeAckFrame(payload, 24).empty());
    BENTO_CHECK(MakeAckFrame(payload, 20).empty());

    std::uint8_t raw[kFrameHeaderBytes + 24] = {};
    FrameHeader header;
    header.type = FrameType::kAck;
    header.seq = 1;
    EncodeHeader(header, raw);
    std::memcpy(raw + kFrameHeaderBytes, payload, 24);
    FrameView view;
    BENTO_CHECK(!ParseFrame(raw, sizeof(raw), &view));
}

// ---------------------------------------------------------------------------
// 编码端自检与容量降级
// ---------------------------------------------------------------------------

void TestEncodeSelfCheckDegrades() {
    AckState ack;
    ack.ack_seq = 1;
    ack.sack_block_count = 1;
    ack.sack_blocks[0] = SackBlock{4, 4};
    ack.arrival_count = 2;
    ack.arrivals[0] = ArrivalTimeEntry{8, 1};
    ack.arrivals[1] = ArrivalTimeEntry{9, 2};
    std::uint8_t buffer[kAckPayloadMaxBytes] = {};
    BENTO_CHECK_EQ(AckPayloadBytes(ack), 21U);
    BENTO_CHECK_EQ(EncodeAckPayload(ack, buffer, sizeof(buffer)), 21U);

    // 容量只够 SACK 段：写 SACK 并返回 13，时间表整张丢弃（不写半截）。
    BENTO_CHECK_EQ(EncodeAckPayload(ack, buffer, 13), 13U);
    AckState decoded;
    BENTO_CHECK(DecodeAckPayload(buffer, 13, &decoded));
    BENTO_CHECK_EQ(decoded.arrival_count, 0);
    BENTO_CHECK_EQ(static_cast<unsigned>(decoded.sack_block_count), 1U);
    // 容量不足 SACK 段：降级 8B；容量不足 8B：0（一个字节都不写）。
    BENTO_CHECK_EQ(EncodeAckPayload(ack, buffer, 12), kAckBytes);
    BENTO_CHECK_EQ(EncodeAckPayload(ack, buffer, kAckBytes - 1), 0U);

    // 时间表条目不自洽 -> 只丢时间表，SACK 照发。
    ack.arrivals[0].seq_offset = 0;
    BENTO_CHECK_EQ(EncodeAckPayload(ack, buffer, sizeof(buffer)), 13U);
    ack.arrivals[0].seq_offset = 9;  // 与第二项相等（非严格升序）
    BENTO_CHECK_EQ(EncodeAckPayload(ack, buffer, sizeof(buffer)), 13U);
    ack.arrivals[0].seq_offset = 10;  // 逆序
    BENTO_CHECK_EQ(EncodeAckPayload(ack, buffer, sizeof(buffer)), 13U);

    // 项数越界 -> 载荷长度退化为 SACK 长度。
    ack.arrival_count = static_cast<std::uint8_t>(kMaxArrivalTimes + 1);
    BENTO_CHECK_EQ(AckPayloadBytes(ack), 13U);
    BENTO_CHECK_EQ(EncodeAckPayload(ack, buffer, sizeof(buffer)), 13U);

    // 预算边界：16 块 + 1 项 -> 丢表保块（16 个单元已被块占满）。
    AckState budget;
    budget.ack_seq = 2;
    budget.sack_block_count = static_cast<std::uint8_t>(kMaxSackBlocks);
    for (std::size_t i = 0; i < kMaxSackBlocks; ++i) {
        budget.sack_blocks[i] = SackBlock{static_cast<std::uint16_t>(1 + i * 3), 1};
    }
    budget.arrival_count = 1;
    budget.arrivals[0] = ArrivalTimeEntry{2, 5};
    BENTO_CHECK_EQ(AckPayloadBytes(budget), kAckPayloadMaxBytes);
    BENTO_CHECK_EQ(EncodeAckPayload(budget, buffer, sizeof(buffer)), kAckPayloadMaxBytes);

    // 只有时间表（nblocks == 0）也是合法形态：9 + 4m，负担落在 ack_bits 上。
    AckState table_only;
    table_only.ack_seq = 3;
    table_only.ack_bits = 0x3;
    table_only.arrival_count = 1;
    table_only.arrivals[0] = ArrivalTimeEntry{1, 42};
    BENTO_CHECK_EQ(AckPayloadBytes(table_only), 13U);
    BENTO_CHECK_EQ(EncodeAckPayload(table_only, buffer, sizeof(buffer)), 13U);
    BENTO_CHECK(DecodeAckPayload(buffer, 13, &decoded));
    BENTO_CHECK_EQ(decoded.sack_block_count, 0);
    BENTO_CHECK_EQ(decoded.arrival_count, 1);
    BENTO_CHECK_EQ(decoded.arrivals[0].seq_offset, 1);
    BENTO_CHECK_EQ(decoded.arrivals[0].delta_ms, 42);
    // 只有时间表且 17 项（超 16 单元预算）-> 没有块可退，整体 8B。
    AckState too_many_table;
    too_many_table.ack_seq = 4;
    too_many_table.arrival_count = static_cast<std::uint8_t>(kMaxArrivalTimes + 1);
    BENTO_CHECK_EQ(AckPayloadBytes(too_many_table), kAckBytes);
    BENTO_CHECK_EQ(EncodeAckPayload(too_many_table, buffer, sizeof(buffer)), kAckBytes);

    // SACK 块非法 -> 8B（时间表一并丢弃，宁可少报也不发坏帧）。
    ack.arrival_count = 2;
    ack.arrivals[0].seq_offset = 8;
    ack.sack_blocks[0] = SackBlock{0, 4};
    BENTO_CHECK_EQ(EncodeAckPayload(ack, buffer, sizeof(buffer)), kAckBytes);
}

// ---------------------------------------------------------------------------
// 尺寸上限：满配仍远小于单帧上限
// ---------------------------------------------------------------------------

void TestMaxPayloadAndFrameLimit() {
    FrameView view;
    // 形态 A：纯时间表满配（nblocks = 0, m = 16）= 1B + 64B + 8B = 73B。
    AckState table_only;
    table_only.ack_seq = 0xFFFFFFFFU;
    table_only.ack_bits = 0xFFFFFFFFU;
    table_only.arrival_count = static_cast<std::uint8_t>(kMaxArrivalTimes);
    for (std::size_t i = 0; i < kMaxArrivalTimes; ++i) {
        table_only.arrivals[i] = ArrivalTimeEntry{static_cast<std::uint16_t>(i + 1),
                                                  static_cast<std::uint16_t>(i * 10)};
    }
    BENTO_CHECK_EQ(AckPayloadBytes(table_only), kAckPayloadMaxBytes);
    std::uint8_t buffer[kAckPayloadMaxBytes] = {};
    const std::size_t bytes = EncodeAckPayload(table_only, buffer, sizeof(buffer));
    BENTO_CHECK_EQ(bytes, kAckPayloadMaxBytes);
    BENTO_CHECK(bytes <= kAckPayloadMaxBytes);
    const std::vector<std::uint8_t> frame = MakeAckFrame(buffer, bytes);
    BENTO_CHECK(!frame.empty());
    BENTO_CHECK_EQ(frame.size(), kFrameHeaderBytes + kAckPayloadMaxBytes);
    BENTO_CHECK(frame.size() <= kMaxFrameBytes);
    BENTO_CHECK(frame.size() <= kMaxProbeFrameBytes);
    BENTO_CHECK(ParseFrame(frame.data(), frame.size(), &view));
    BENTO_CHECK(SameAck(table_only, view.ack));
    BENTO_CHECK_EQ(static_cast<std::size_t>(view.ack.arrival_count), kMaxArrivalTimes);

    // 形态 B：SACK 满配（16 块 + 0 项）同样是 73B。
    AckState sack_only;
    sack_only.ack_seq = 1;
    sack_only.sack_block_count = static_cast<std::uint8_t>(kMaxSackBlocks);
    std::uint16_t offset = 1;
    for (std::size_t i = 0; i < kMaxSackBlocks; ++i) {
        sack_only.sack_blocks[i] = SackBlock{offset, 1};
        offset = static_cast<std::uint16_t>(offset + 2);
    }
    BENTO_CHECK_EQ(EncodeAckPayload(sack_only, buffer, sizeof(buffer)), kAckPayloadMaxBytes);
    BENTO_CHECK(DecodeAckPayload(buffer, kAckPayloadMaxBytes, &view.ack));
    BENTO_CHECK(SameAck(sack_only, view.ack));

    // 形态 C：混合（15 块 + 1 项）也是 73B，16 个单元刚好用满。
    AckState mixed = sack_only;
    mixed.sack_block_count = static_cast<std::uint8_t>(kMaxSackBlocks - 1);
    mixed.arrival_count = 1;
    mixed.arrivals[0] = ArrivalTimeEntry{3, 7};
    BENTO_CHECK_EQ(AckPayloadBytes(mixed), kAckPayloadMaxBytes);
    BENTO_CHECK_EQ(EncodeAckPayload(mixed, buffer, sizeof(buffer)), kAckPayloadMaxBytes);
    BENTO_CHECK(DecodeAckPayload(buffer, kAckPayloadMaxBytes, &view.ack));
    BENTO_CHECK(SameAck(mixed, view.ack));

    // 容量恰好等于满配（不多给字节）也必须成功写出。
    std::uint8_t exact[kAckPayloadMaxBytes] = {};
    BENTO_CHECK_EQ(EncodeAckPayload(table_only, exact, sizeof(exact)), kAckPayloadMaxBytes);
    BENTO_CHECK(std::memcmp(exact, buffer, kAckPayloadMaxBytes) != 0);  // 与形态 C 不同
}

// ---------------------------------------------------------------------------
// 失败语义与全长度截断 / 随机变异不崩
// ---------------------------------------------------------------------------

void TestFailureKeepsOut() {
    const std::uint8_t short_payload[4] = {1, 2, 3, 4};
    AckState decoded;
    decoded.ack_seq = 0xABCDU;
    decoded.arrival_count = 7;
    BENTO_CHECK(!DecodeAckPayload(short_payload, sizeof(short_payload), &decoded));
    BENTO_CHECK_EQ(decoded.ack_seq, 0xABCDU);  // 失败保持原值
    BENTO_CHECK_EQ(decoded.arrival_count, 7);
    BENTO_CHECK(!DecodeAckPayload(nullptr, kAckBytes, &decoded));
    BENTO_CHECK(!DecodeAckPayload(short_payload, kAckBytes, nullptr));

    // 单条目编解码。
    ArrivalTimeEntry entry;
    const std::uint8_t wire[kArrivalTimeEntryBytes] = {0x01, 0x2C, 0x03, 0xE8};
    BENTO_CHECK(DecodeArrivalTimeEntry(wire, sizeof(wire), &entry));
    BENTO_CHECK_EQ(entry.seq_offset, 300);
    BENTO_CHECK_EQ(entry.delta_ms, 1000);
    std::uint8_t out[kArrivalTimeEntryBytes] = {};
    EncodeArrivalTimeEntry(entry, out);
    BENTO_CHECK(std::memcmp(out, wire, sizeof(wire)) == 0);
    BENTO_CHECK(!DecodeArrivalTimeEntry(wire, 3, &entry));
    BENTO_CHECK(!DecodeArrivalTimeEntry(nullptr, 4, &entry));
    BENTO_CHECK(!DecodeArrivalTimeEntry(wire, 4, nullptr));
}

void TestTruncationAndMutationNoCrash() {
    std::uint32_t state = 0x00C0FFEEU;
    int accepted = 0;
    // 全长度截断：前 13B 是合法 SACK 块，其后是随机字节。
    for (std::size_t size = 0; size <= kAckPayloadMaxBytes + 8; ++size) {
        std::uint8_t buffer[kAckPayloadMaxBytes + 16] = {};
        StoreU32(buffer, 3);
        StoreU32(buffer + 4, 1);
        buffer[8] = 1;
        StoreU16(buffer + 9, 4);
        StoreU16(buffer + 11, 2);
        for (std::size_t i = 13; i < sizeof(buffer); ++i) {
            buffer[i] = static_cast<std::uint8_t>(NextRandom(&state));
        }
        AckState decoded;
        if (DecodeAckPayload(buffer, size, &decoded)) {
            ++accepted;
            BENTO_CHECK_EQ(decoded.ack_seq, 3U);
            BENTO_CHECK(static_cast<std::size_t>(decoded.arrival_count) <=
                        kMaxArrivalTimes);
            BENTO_CHECK(static_cast<std::size_t>(decoded.sack_block_count) <=
                        kMaxSackBlocks);
        }
    }
    BENTO_CHECK(accepted > 0);

    // 随机完整帧变异：头合法、载荷纯随机，解析结果不确定但不得崩。
    for (int iter = 0; iter < 500; ++iter) {
        std::vector<std::uint8_t> frame(kFrameHeaderBytes + 40);
        for (std::size_t i = 0; i < frame.size(); ++i) {
            frame[i] = static_cast<std::uint8_t>(NextRandom(&state));
        }
        FrameHeader header;
        header.type = FrameType::kAck;
        header.seq = static_cast<std::uint32_t>(iter);
        EncodeHeader(header, frame.data());
        FrameView view;
        (void)ParseFrame(frame.data(), frame.size(), &view);
    }
    BENTO_CHECK(true);  // 走到这里即证明 500 次变异解析没有崩
}

}  // namespace

int main() {
    TestCapabilityAndConstants();
    TestGoldenLegacyPayload();
    TestGoldenSackPayload();
    TestGoldenArrivalPayload();
    TestRandomRoundTrip();
    TestArrivalOverflowDegrades();
    TestArrivalLengthMismatchDegrades();
    TestEncodeSelfCheckDegrades();
    TestMaxPayloadAndFrameLimit();
    TestFailureKeepsOut();
    TestTruncationAndMutationNoCrash();
    return bento_test::Finish("test_protocol_ack_time");
}
