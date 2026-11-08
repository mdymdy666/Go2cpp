/**
 * @file protocol.cpp
 * @brief Bento 协议帧编解码实现。
 * @details 所有多字节字段按网络字节序（大端）写入/读取，不依赖主机字节序，
 *          也不依赖 htonl/ntohl，便于在测试里手工构造异常帧。
 * @author go2cpp contributors
 * @date 2026-10-26
 * @copyright MIT License
 */

#include "go2cpp/bento/net/protocol.hpp"

#include <chrono>

#include "go2cpp/network/endian.hpp"

namespace go2cpp::bento {
namespace {

// 大端读写统一走 network/endian.hpp（全仓唯一实现），保留原名以固定调用点。
void WriteU16(std::uint8_t* out, std::uint16_t value) noexcept {
    go2cpp::net::WriteBE16(out, value);
}

void WriteU32(std::uint8_t* out, std::uint32_t value) noexcept {
    go2cpp::net::WriteBE32(out, value);
}

std::uint16_t ReadU16(const std::uint8_t* in) noexcept {
    return go2cpp::net::ReadBE16(in);
}

std::uint32_t ReadU32(const std::uint8_t* in) noexcept {
    return go2cpp::net::ReadBE32(in);
}

/// 分片标志只允许出现在 STREAM 上，且载荷必须够放 8B 子头。
bool ValidateFragmentFlag(const FrameHeader& header, std::size_t payload_bytes) noexcept {
    if ((header.flags & kFlagFragmented) == 0) {
        return true;
    }
    return header.type == FrameType::kStream &&
           payload_bytes >= kStreamFragmentHeaderBytes;
}

/// FEC 校验片只允许出现在 VIDEO 上。
bool ValidateFecFlag(const FrameHeader& header) noexcept {
    if ((header.flags & kFlagFec) == 0) {
        return true;
    }
    return header.type == FrameType::kVideo;
}

/// 帧类型对应的固定/最小载荷约束。
bool ValidatePayloadShape(FrameType type, std::size_t payload_bytes) noexcept {
    switch (type) {
        case FrameType::kHello:
        case FrameType::kHelloAck:
            // 4B magic + 4B session + 4B conn_id。
            return payload_bytes >= 12;
        case FrameType::kStream:
        case FrameType::kDatagram:
            return true;
        case FrameType::kVideo:
            // 视频分片子头：frame_id(4) + frag_idx(2) + frag_cnt(2)。
            return payload_bytes >= kVideoHeaderBytes;
        case FrameType::kAck:
            // 纯 ACK 的载荷是 8B 旧格式，或 9+4n 的 SACK 多块扩展。
            return IsValidAckPayloadSize(payload_bytes);
        case FrameType::kBarrier:
            // 屏障序号放在 header.seq，无载荷。
            return payload_bytes == 0;
        case FrameType::kMaxData:
            // 绝对上限：8B 大端 u64。
            return payload_bytes == kMaxDataPayloadBytes;
        case FrameType::kPmtudProbe:
        case FrameType::kPmtudAck:
            // token + target；探针其余字节是填充。
            return payload_bytes >= kPmtudPayloadBytes;
        case FrameType::kFec:
            // FEC 子头 + 长度表 + parity 的最小形状；完整校验在 DecodeFecHeader。
            return payload_bytes >= kFecHeaderBytes;
    }
    return false;
}

}  // namespace

std::uint64_t NowMs() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

std::uint64_t NowUs() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

bool IsKnownFrameType(std::uint8_t raw) noexcept {
    switch (static_cast<FrameType>(raw)) {
        case FrameType::kHello:
        case FrameType::kHelloAck:
        case FrameType::kStream:
        case FrameType::kDatagram:
        case FrameType::kVideo:
        case FrameType::kAck:
        case FrameType::kBarrier:
        case FrameType::kMaxData:
        case FrameType::kPmtudProbe:
        case FrameType::kPmtudAck:
        case FrameType::kFec:
            return true;
    }
    return false;
}

const char* FrameTypeName(FrameType type) noexcept {
    switch (type) {
        case FrameType::kHello:
            return "HELLO";
        case FrameType::kHelloAck:
            return "HELLO_ACK";
        case FrameType::kStream:
            return "STREAM";
        case FrameType::kDatagram:
            return "DATAGRAM";
        case FrameType::kVideo:
            return "VIDEO";
        case FrameType::kAck:
            return "ACK";
        case FrameType::kBarrier:
            return "BARRIER";
        case FrameType::kMaxData:
            return "MAX_DATA";
        case FrameType::kPmtudProbe:
            return "PMTUD_PROBE";
        case FrameType::kPmtudAck:
            return "PMTUD_ACK";
        case FrameType::kFec:
            return "FEC";
    }
    return "UNKNOWN";
}

void EncodeHeader(const FrameHeader& header, std::uint8_t* out) noexcept {
    out[0] = header.version;
    out[1] = static_cast<std::uint8_t>(header.type);
    out[2] = header.channel;
    out[3] = header.flags;
    WriteU32(out + 4, header.conn_id);
    WriteU32(out + 8, header.seq);
    WriteU32(out + 12, header.dep_seq);
}

bool DecodeHeader(const std::uint8_t* data, std::size_t size, FrameHeader* out) noexcept {
    if (out == nullptr || data == nullptr || size < kFrameHeaderBytes) {
        return false;
    }
    if (data[0] != kProtocolVersion || !IsKnownFrameType(data[1])) {
        return false;
    }
    FrameHeader header;
    header.version = data[0];
    header.type = static_cast<FrameType>(data[1]);
    header.channel = data[2];
    header.flags = data[3];
    header.conn_id = ReadU32(data + 4);
    header.seq = ReadU32(data + 8);
    header.dep_seq = ReadU32(data + 12);
    *out = header;
    return true;
}

void EncodeAck(const AckState& ack, std::uint8_t* out) noexcept {
    WriteU32(out, ack.ack_seq);
    WriteU32(out + 4, ack.ack_bits);
}

bool DecodeAck(const std::uint8_t* data, std::size_t size, AckState* out) noexcept {
    if (out == nullptr || data == nullptr || size < kAckBytes) {
        return false;
    }
    out->ack_seq = ReadU32(data);
    out->ack_bits = ReadU32(data + 4);
    // 8B 捎带段只承载 ack_seq/ack_bits：显式清空扩展字段，避免调用方复用
    // 同一个 AckState 时残留上一帧的 SACK 块/时间表（会误导快速重传与 BWE）。
    out->sack_block_count = 0;
    out->arrival_count = 0;
    return true;
}

bool IsValidAckPayloadSize(std::size_t bytes) noexcept {
    if (bytes == kAckBytes) {
        return true;
    }
    // 扩展段 = 1B 块数 + 若干个 4B 单元（SACK 块与时间表条目共享 16 个
    // 单元预算），所以合法长度仍是 9+4k（k ∈ [1,16]）——与改动前逐字相同。
    // 长度本身无法区分「几块 + 几项」，那由第 9 字节的 nblocks 决定。
    if (bytes < kAckExtHeaderBytes + kSackBlockBytes) {
        return false;
    }
    const std::size_t tail = bytes - kAckExtHeaderBytes;
    if (tail % kSackBlockBytes != 0) {
        return false;
    }
    const std::size_t units = tail / kSackBlockBytes;
    return units >= 1 && units <= kAckExtUnitMax;
}

std::size_t AckPayloadBytes(const AckState& ack) noexcept {
    if (ack.sack_block_count > kMaxSackBlocks) {
        return kAckBytes;
    }
    const std::size_t blocks = ack.sack_block_count;
    std::size_t table = ack.arrival_count;
    if (table > kMaxArrivalTimes || blocks + table > kAckExtUnitMax) {
        // 项数越界或 4B 单元预算超限：丢弃时间表，只按 SACK 计长。
        // 时间表是可选的 BWE 观测，不能因为它的预算问题让 SACK 也发不出去。
        table = 0;
    }
    const std::size_t units = blocks + table;
    if (units == 0) {
        return kAckBytes;
    }
    return kAckExtHeaderBytes + units * kSackBlockBytes;
}

std::size_t EncodeAckPayload(const AckState& ack, std::uint8_t* out,
                             std::size_t capacity) noexcept {
    if (out == nullptr || capacity < kAckBytes) {
        return 0;
    }
    WriteU32(out, ack.ack_seq);
    WriteU32(out + 4, ack.ack_bits);
    if (ack.sack_block_count > kMaxSackBlocks) {
        // 块数非法：只写 8B 旧格式（时间表一并丢弃，绝不发坏帧）。
        return kAckBytes;
    }
    const std::size_t blocks = ack.sack_block_count;
    if (blocks == 0 && ack.arrival_count == 0) {
        // 既无块也无时间表：与改动前的 8B 载荷逐字节一致。
        return kAckBytes;
    }
    const std::size_t sack_bytes = kAckExtHeaderBytes + blocks * kSackBlockBytes;
    if (capacity < sack_bytes) {
        // 连块区都放不下：降级为 8B，绝不写半截扩展。
        return kAckBytes;
    }
    // 块自检（与改动前相同）：0 偏移/0 长度/乱序/重叠/越界 -> 8B。宁可少报
    // 信息，也不能让对端把整帧当非法帧丢掉——那会让本已工作的累积确认
    // 一起失效。
    std::uint32_t previous_end = 0;
    for (std::size_t i = 0; i < blocks; ++i) {
        const SackBlock& block = ack.sack_blocks[i];
        if (block.start_offset == 0 || block.length == 0) {
            return kAckBytes;
        }
        const std::uint32_t end = static_cast<std::uint32_t>(block.start_offset) + block.length;
        if (end > 0x10000U ||
            static_cast<std::uint32_t>(block.start_offset) < previous_end) {
            return kAckBytes;
        }
        previous_end = end;
    }
    // 时间表与 SACK 块共享 16 个 4B 单元预算：依次做「预算 / 容量 / 内容」
    // 三重自检，任何一项不过都只丢时间表（保留块）；连块都没有时整体退化
    // 为 8B。时间表不参与「哪些包已收到」的判定，丢它只损失 BWE 样本密度。
    const std::size_t max_table = blocks < kAckExtUnitMax ? kAckExtUnitMax - blocks : 0;
    std::size_t table = ack.arrival_count;
    if (table == 0 || table > kMaxArrivalTimes || table > max_table ||
        capacity < sack_bytes + table * kArrivalTimeEntryBytes) {
        table = 0;
    } else {
        std::uint16_t previous_offset = 0;
        for (std::size_t i = 0; i < table; ++i) {
            const ArrivalTimeEntry& entry = ack.arrivals[i];
            if (entry.seq_offset == 0 || entry.seq_offset <= previous_offset) {
                table = 0;
                break;
            }
            previous_offset = entry.seq_offset;
        }
    }
    if (blocks == 0 && table == 0) {
        // 只有时间表、但它容量或内容不合格：退化为 8B（9B 是非法形态）。
        return kAckBytes;
    }
    out[8] = static_cast<std::uint8_t>(blocks);
    std::size_t offset = kAckExtHeaderBytes;
    for (std::size_t i = 0; i < blocks; ++i) {
        WriteU16(out + offset, ack.sack_blocks[i].start_offset);
        WriteU16(out + offset + 2, ack.sack_blocks[i].length);
        offset += kSackBlockBytes;
    }
    for (std::size_t i = 0; i < table; ++i) {
        EncodeArrivalTimeEntry(ack.arrivals[i], out + offset);
        offset += kArrivalTimeEntryBytes;
    }
    return offset;
}

bool DecodeAckPayload(const std::uint8_t* data, std::size_t size, AckState* out) noexcept {
    if (out == nullptr || data == nullptr || size < kAckBytes || size > kMaxFramePayload) {
        return false;
    }
    AckState ack;
    ack.ack_seq = ReadU32(data);
    ack.ack_bits = ReadU32(data + 4);
    if (size == kAckBytes) {
        // 旧格式：逐字节与 v0.2 一致，无 SACK、无时间表。
        *out = ack;
        return true;
    }
    if (size < kAckExtHeaderBytes + kSackBlockBytes) {
        // 扩展段连一个 4B 单元（块或时间表条目）都放不下：长度自相矛盾。
        return false;
    }
    const std::size_t blocks = data[8];
    if (blocks > kMaxSackBlocks) {
        return false;
    }
    const std::size_t sack_bytes = kAckExtHeaderBytes + blocks * kSackBlockBytes;
    if (size < sack_bytes) {
        // 声明 n 块但剩余字节不足 n 块：与旧版一致，整帧拒绝（不能猜）。
        return false;
    }
    ack.sack_block_count = static_cast<std::uint8_t>(blocks);
    std::size_t offset = kAckExtHeaderBytes;
    std::uint32_t previous_end = 0;
    for (std::size_t i = 0; i < blocks; ++i) {
        const std::uint16_t start = ReadU16(data + offset);
        const std::uint16_t length = ReadU16(data + offset + 2);
        // start_offset==0 表示 ack_seq 自身已收到，与「ack_seq 是下一个
        // 期望 seq」矛盾。若接受，发送端会把未确认的队首误判为已收并从
        // inflight 移除，等于丢消息；0 长度块同理没有信息量。直接拒绝。
        if (start == 0 || length == 0) {
            return false;
        }
        // 块必须按 start 升序且不重叠（接收端按此生成），既避免重复处理，
        // 也让「已收到区间」的合并保持单调。u32 运算避免 u16 溢出回绕。
        const std::uint32_t end = static_cast<std::uint32_t>(start) + length;
        if (end > 0x10000U || static_cast<std::uint32_t>(start) < previous_end) {
            return false;
        }
        previous_end = end;
        ack.sack_blocks[i].start_offset = start;
        ack.sack_blocks[i].length = length;
        offset += kSackBlockBytes;
    }

    const std::size_t remainder = size - sack_bytes;
    if (remainder == 0) {
        if (blocks == 0) {
            // 9B：既没有 SACK 块也没有时间表，与旧语义一致地拒绝（无信息量）。
            return false;
        }
        *out = ack;
        return true;
    }
    // 时间表：长度不合法（剩余非 4B 对齐 / 与块数相加超过 16 个 4B 单元
    // 预算）一律降级为空表并返回成功。它不是「哪些包已收到」的判据，只是
    // BWE 的可选观测；为一个可选尾部把整帧判非法，会让累积确认与 SACK 一起
    // 失效（只能等 PTO 整批重传），代价远大于少几个延迟样本。
    if (remainder % kArrivalTimeEntryBytes != 0) {
        *out = ack;
        return true;
    }
    const std::size_t entries = remainder / kArrivalTimeEntryBytes;
    if (entries > kMaxArrivalTimes || blocks + entries > kAckExtUnitMax) {
        *out = ack;
        return true;
    }
    // 条目内容自检：offset 0 指向 ack_seq 自身（尚未收到）；非严格升序
    // 会让 trendline 重复采样同一个包。任一条目坏 → 整表丢弃、SACK 保留。
    std::uint16_t previous_offset = 0;
    for (std::size_t i = 0; i < entries; ++i) {
        const std::uint16_t seq_offset = ReadU16(data + offset);
        const std::uint16_t delta_ms = ReadU16(data + offset + 2);
        if (seq_offset == 0 || seq_offset <= previous_offset) {
            *out = ack;
            return true;
        }
        previous_offset = seq_offset;
        ack.arrivals[i].seq_offset = seq_offset;
        ack.arrivals[i].delta_ms = delta_ms;
        offset += kArrivalTimeEntryBytes;
    }
    ack.arrival_count = static_cast<std::uint8_t>(entries);
    *out = ack;
    return true;
}

void EncodeArrivalTimeEntry(const ArrivalTimeEntry& entry, std::uint8_t* out) noexcept {
    WriteU16(out, entry.seq_offset);
    WriteU16(out + 2, entry.delta_ms);
}

bool DecodeArrivalTimeEntry(const std::uint8_t* data, std::size_t size,
                            ArrivalTimeEntry* out) noexcept {
    if (out == nullptr || data == nullptr || size < kArrivalTimeEntryBytes) {
        return false;
    }
    out->seq_offset = ReadU16(data);
    out->delta_ms = ReadU16(data + 2);
    return true;
}

std::vector<std::uint8_t> BuildFrame(const FrameHeader& header, const AckState* ack,
                                     const std::uint8_t* payload, std::size_t payload_bytes) {
    // 探针是唯一允许超过 kMaxFramePayload 的帧类型：它的填充字节用于
    // 试探路径 MTU，仍然限制在 kMaxProbeFrameBytes 内。
    const std::size_t payload_limit = header.type == FrameType::kPmtudProbe
                                          ? kMaxProbeFrameBytes - kFrameHeaderBytes
                                          : kMaxFramePayload;
    if (payload_bytes > payload_limit) {
        return {};
    }
    if (payload_bytes > 0 && payload == nullptr) {
        return {};
    }
    if (!IsKnownFrameType(static_cast<std::uint8_t>(header.type))) {
        return {};
    }
    if (!ValidatePayloadShape(header.type, payload_bytes)) {
        return {};
    }
    if (!ValidateFragmentFlag(header, payload_bytes) || !ValidateFecFlag(header)) {
        return {};
    }
    if (header.version != kProtocolVersion) {
        return {};
    }
    // ACK/BARRIER 自身不捎带 ACK 段；PMTUD 探针也不捎带，保持尺寸可控。
    if (ack != nullptr &&
        (header.type == FrameType::kAck || header.type == FrameType::kBarrier ||
         header.type == FrameType::kPmtudProbe || header.type == FrameType::kPmtudAck)) {
        return {};
    }

    const bool with_ack = ack != nullptr;
    const std::size_t ack_bytes = with_ack ? kAckBytes : 0;
    std::vector<std::uint8_t> frame(kFrameHeaderBytes + ack_bytes + payload_bytes);

    FrameHeader wire_header = header;
    if (with_ack) {
        wire_header.flags = static_cast<std::uint8_t>(wire_header.flags | kFlagAck);
    } else {
        wire_header.flags =
            static_cast<std::uint8_t>(wire_header.flags & static_cast<std::uint8_t>(~kFlagAck));
    }
    EncodeHeader(wire_header, frame.data());
    std::size_t offset = kFrameHeaderBytes;
    if (with_ack) {
        EncodeAck(*ack, frame.data() + offset);
        offset += kAckBytes;
    }
    if (payload_bytes > 0) {
        for (std::size_t i = 0; i < payload_bytes; ++i) {
            frame[offset + i] = payload[i];
        }
    }
    return frame;
}

bool ParseFrame(const std::uint8_t* data, std::size_t size, FrameView* out) noexcept {
    if (out == nullptr || data == nullptr || size < kFrameHeaderBytes) {
        return false;
    }
    FrameView view;
    if (!DecodeHeader(data, size, &view.header)) {
        return false;
    }
    // 先拿到类型再决定尺寸上限：只有 PMTUD 探针允许 1500B。
    const std::size_t frame_limit =
        view.header.type == FrameType::kPmtudProbe ? kMaxProbeFrameBytes : kMaxFrameBytes;
    if (size > frame_limit) {
        return false;
    }

    std::size_t offset = kFrameHeaderBytes;
    if ((view.header.flags & kFlagAck) != 0) {
        if (view.header.type == FrameType::kAck || view.header.type == FrameType::kBarrier ||
            view.header.type == FrameType::kPmtudProbe ||
            view.header.type == FrameType::kPmtudAck) {
            // 这些帧没有「包头后 ACK 段」的合法形态。
            return false;
        }
        if (size < offset + kAckBytes) {
            return false;
        }
        if (!DecodeAck(data + offset, kAckBytes, &view.ack)) {
            return false;
        }
        view.has_piggyback_ack = true;
        offset += kAckBytes;
    }

    view.payload_bytes = size - offset;
    const std::size_t payload_limit = view.header.type == FrameType::kPmtudProbe
                                          ? kMaxProbeFrameBytes - offset
                                          : kMaxFramePayload;
    if (view.payload_bytes > payload_limit) {
        return false;
    }
    if (!ValidatePayloadShape(view.header.type, view.payload_bytes)) {
        return false;
    }
    if (!ValidateFragmentFlag(view.header, view.payload_bytes) || !ValidateFecFlag(view.header)) {
        return false;
    }
    view.payload = data + offset;

    if (view.header.type == FrameType::kAck) {
        // 纯 ACK 帧的 ACK 状态在载荷里；与捎带 ACK 不共用字段，避免歧义。
        // 这里接受旧 8B 与 SACK 多块扩展两种长度（扩展只在能力协商后出现，
        // 但解析层不做能力判断：旧端把 9+4n 当非法帧丢弃，不会误解语义）。
        AckState ack;
        if (!DecodeAckPayload(view.payload, view.payload_bytes, &ack)) {
            return false;
        }
        view.ack = ack;
    }

    *out = view;
    return true;
}

void EncodeStreamFragmentHeader(const StreamFragmentHeader& header,
                                std::uint8_t* out) noexcept {
    WriteU32(out, header.frame_id);
    WriteU16(out + 4, header.frag_index);
    WriteU16(out + 6, header.frag_count);
}

bool DecodeStreamFragmentHeader(const std::uint8_t* data, std::size_t size,
                                StreamFragmentHeader* out) noexcept {
    if (out == nullptr || data == nullptr || size < kStreamFragmentHeaderBytes) {
        return false;
    }
    out->frame_id = ReadU32(data);
    out->frag_index = ReadU16(data + 4);
    out->frag_count = ReadU16(data + 6);
    return true;
}

void EncodeVideoHeader(const VideoFragmentHeader& header, std::uint8_t* out) noexcept {
    WriteU32(out, header.frame_id);
    WriteU16(out + 4, header.frag_index);
    WriteU16(out + 6, header.frag_count);
}

bool DecodeVideoHeader(const std::uint8_t* data, std::size_t size,
                       VideoFragmentHeader* out) noexcept {
    if (out == nullptr || data == nullptr || size < kVideoHeaderBytes) {
        return false;
    }
    out->frame_id = ReadU32(data);
    out->frag_index = ReadU16(data + 4);
    out->frag_count = ReadU16(data + 6);
    return true;
}


// ---------------------------------------------------------------------------
// FEC 帧编解码
// ---------------------------------------------------------------------------

std::size_t FecPayloadBytes(const FecFrameHeader& header) noexcept {
    return kFecHeaderBytes + static_cast<std::size_t>(header.data_shards) * 2U +
           static_cast<std::size_t>(header.max_len);
}

void EncodeFecHeader(const FecFrameHeader& header, std::uint8_t* out) noexcept {
    out[0] = header.kind;
    out[1] = header.flags;
    WriteU16(out + 2, header.group_id);
    WriteU32(out + 4, header.base_seq);
    WriteU16(out + 8, header.data_shards);
    WriteU16(out + 10, header.parity_shards);
    WriteU16(out + 12, header.parity_index);
    WriteU16(out + 14, header.max_len);
}

bool DecodeFecHeader(const std::uint8_t* data, std::size_t size, FecFrameHeader* out) noexcept {
    if (out == nullptr || data == nullptr || size < kFecHeaderBytes) {
        return false;
    }
    FecFrameHeader header;
    header.kind = data[0];
    header.flags = data[1];
    header.group_id = ReadU16(data + 2);
    header.base_seq = ReadU32(data + 4);
    header.data_shards = ReadU16(data + 8);
    header.parity_shards = ReadU16(data + 10);
    header.parity_index = ReadU16(data + 12);
    header.max_len = ReadU16(data + 14);
    if (header.kind > 1 || header.flags != 0) {
        return false;
    }
    if (header.data_shards < 2 || header.data_shards > 64) {
        return false;
    }
    if (header.parity_shards < 1 || header.parity_shards > 16) {
        return false;
    }
    if (header.kind == 0 && header.parity_shards != 1) {
        return false;
    }
    if (static_cast<std::uint32_t>(header.data_shards) + header.parity_shards > 255U) {
        return false;
    }
    if (header.parity_index >= header.parity_shards) {
        return false;
    }
    if (header.max_len == 0) {
        return false;
    }
    *out = header;
    return true;
}

std::vector<std::uint8_t> BuildFecPayload(const FecFrameHeader& header,
                                          const std::uint16_t* lengths,
                                          const std::uint8_t* parity) {
    if (lengths == nullptr || parity == nullptr) {
        return {};
    }
    if (header.data_shards == 0 || header.max_len == 0) {
        return {};
    }
    const std::size_t total = FecPayloadBytes(header);
    if (total > kMaxFramePayload) {
        return {};
    }
    std::vector<std::uint8_t> payload(total, 0);
    EncodeFecHeader(header, payload.data());
    std::size_t offset = kFecHeaderBytes;
    for (std::uint16_t i = 0; i < header.data_shards; ++i) {
        if (lengths[i] > header.max_len) {
            return {};
        }
        WriteU16(payload.data() + offset, lengths[i]);
        offset += 2;
    }
    for (std::size_t i = 0; i < header.max_len; ++i) {
        payload[offset + i] = parity[i];
    }
    return payload;
}

bool ParseFecPayload(const std::uint8_t* data, std::size_t size, FecPayloadView* out) noexcept {
    if (out == nullptr || data == nullptr) {
        return false;
    }
    FecFrameHeader header;
    if (!DecodeFecHeader(data, size, &header)) {
        return false;
    }
    if (size != FecPayloadBytes(header)) {
        return false;
    }
    FecPayloadView view;
    view.header = header;
    view.lengths = data + kFecHeaderBytes;
    view.parity = data + kFecHeaderBytes + static_cast<std::size_t>(header.data_shards) * 2U;
    *out = view;
    return true;
}

std::uint16_t FecLengthAt(const FecPayloadView& view, std::size_t index) noexcept {
    if (index >= view.header.data_shards || view.lengths == nullptr) {
        return 0;
    }
    return ReadU16(view.lengths + index * 2U);
}

}  // namespace go2cpp::bento
