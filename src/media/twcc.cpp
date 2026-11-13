/**
 * @file twcc.cpp
 * @brief TWCC（transport-cc）线格式实现：头扩展读写、反馈生成与解析、
 *        发送历史还原。
 * @details 全部逻辑都是「字节 ↔ 结构」的确定性转换：不读时钟、不碰网络、
 *          不依赖全局状态。反馈生成与解析互为逆运算，测试用 round-trip
 *          覆盖丢包、乱序、run-length 压缩与跨 chunk 边界。
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include "go2cpp/media/twcc.hpp"

#include <algorithm>

namespace go2cpp::media {
namespace {

/// one-byte 头扩展 profile（RFC 5285 §4.2）。
constexpr std::uint16_t kOneByteExtensionProfile = 0xBEDE;
/// two-byte 头扩展 profile（RFC 5285 §4.3）。
constexpr std::uint16_t kTwoByteExtensionProfile = 0x1000;
/// one-byte profile 下扩展 ID 的上限（15 是保留终止符）。
constexpr std::uint8_t kMaxOneByteExtensionId = 14;
/// 防御性上限：单个反馈最多 16384 个包（序号空间的四分之一）。
constexpr std::size_t kMaxFeedbackPackets = 16384;
/// 状态 chunk 的 4 字节对齐掩码。
constexpr std::size_t kChunkAlignment = 4;

std::uint16_t ReadBe16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) |
                                      static_cast<std::uint16_t>(data[1]));
}

std::uint32_t ReadBe32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) | static_cast<std::uint32_t>(data[3]);
}

void AppendBe16(std::vector<std::uint8_t>* out, std::uint16_t value) {
    out->push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    out->push_back(static_cast<std::uint8_t>(value & 0xFF));
}

/// 向 64ms 单位的整数倍取整（负数向下取整）。
std::int64_t FloorToReferenceUnit(std::int64_t time_us) noexcept {
    std::int64_t units = time_us / kTwccReferenceTimeUnitUs;
    if (time_us < 0 && time_us % kTwccReferenceTimeUnitUs != 0) {
        --units;
    }
    return units * kTwccReferenceTimeUnitUs;
}

/// 把微秒差量化成 250µs 单位，四舍五入到最近整数（正负对称）。
std::int32_t QuantizeDeltaUnits(std::int64_t delta_us) noexcept {
    const std::int64_t magnitude = delta_us >= 0 ? delta_us : -delta_us;
    const std::int64_t units = (magnitude + kTwccDeltaUnitUs / 2) / kTwccDeltaUnitUs;
    return static_cast<std::int32_t>(delta_us >= 0 ? units : -units);
}

/// 读取 one-byte profile 的扩展元素；返回 false 表示格式损坏。
bool VisitOneByteExtensions(const std::uint8_t* data, std::size_t begin, std::size_t end,
                            std::uint8_t target_id, TwccExtension* out) noexcept {
    std::size_t pos = begin;
    while (pos < end) {
        const std::uint8_t header = data[pos++];
        const std::uint8_t id = static_cast<std::uint8_t>(header >> 4);
        std::uint8_t length = static_cast<std::uint8_t>(header & 0x0F);
        if (id == 15) {
            break;  // 保留 ID：其后全是 padding。
        }
        if (id == 0) {
            continue;  // 单字节 padding。
        }
        if (length == 15) {
            if (pos >= end) {
                return false;
            }
            length = data[pos++];
        }
        if (pos + length > end) {
            return false;
        }
        if (id == target_id) {
            if (length != 1 && length != 2) {
                return false;
            }
            out->bytes = length;
            out->format = length == 1 ? TwccExtensionFormat::kOneByte
                                      : TwccExtensionFormat::kTwoByte;
            out->transport_sequence =
                length == 1 ? static_cast<std::uint16_t>(data[pos])
                            : ReadBe16(data + pos);
            return true;
        }
        pos += length;
    }
    return false;
}

/// 读取 two-byte profile 的扩展元素；返回 false 表示格式损坏。
bool VisitTwoByteExtensions(const std::uint8_t* data, std::size_t begin, std::size_t end,
                            std::uint8_t target_id, TwccExtension* out) noexcept {
    std::size_t pos = begin;
    while (pos + 1 < end) {
        const std::uint8_t id = data[pos++];
        if (id == 0) {
            continue;  // 单字节 padding。
        }
        const std::uint8_t length = data[pos++];
        if (pos + length > end) {
            return false;
        }
        if (id == target_id) {
            if (length != 1 && length != 2) {
                return false;
            }
            out->bytes = length;
            out->format = length == 1 ? TwccExtensionFormat::kOneByte
                                      : TwccExtensionFormat::kTwoByte;
            out->transport_sequence =
                length == 1 ? static_cast<std::uint16_t>(data[pos])
                            : ReadBe16(data + pos);
            return true;
        }
        pos += length;
    }
    return false;
}

/// 计算从 index 开始的同状态运行长度（不超过 remaining）。
std::size_t RunLengthAt(const std::vector<TwccPacketState>& states, std::size_t index,
                        std::size_t remaining) noexcept {
    std::size_t run = 1;
    while (run < remaining && states[index + run] == states[index]) {
        ++run;
    }
    return run;
}

/// 把状态序列压成 chunk 字节流（不含 4 字节对齐 padding）。
void AppendStatusChunks(const std::vector<TwccPacketState>& states,
                        std::vector<std::uint8_t>* chunks,
                        TwccFeedbackBuilderStats* stats) {
    std::size_t index = 0;
    while (index < states.size()) {
        const std::size_t remaining = states.size() - index;
        const std::size_t run = RunLengthAt(states, index, remaining);
        if (run >= kTwccRunLengthThreshold) {
            // run-length chunk：T=0、2-bit 状态、13-bit 长度；长段比 vector 省得多。
            const std::size_t encoded = std::min(run, static_cast<std::size_t>(kTwccMaxRunLength));
            const std::uint16_t value = static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>(states[index]) << 13) |
                static_cast<std::uint16_t>(encoded));
            AppendBe16(chunks, value);
            ++stats->runlength_chunks;
            index += encoded;
            continue;
        }

        // status-vector：收集到「下一个长 run」之前，最多 16 个包。
        std::size_t end = index;
        while (end < states.size() && end - index < 16) {
            const std::size_t segment = RunLengthAt(states, end, states.size() - end);
            if (segment >= kTwccRunLengthThreshold && end > index) {
                break;
            }
            end += std::min(segment, static_cast<std::size_t>(16) - (end - index));
        }
        if (end == index) {
            end = index + 1;  // 防御：外层已排除长 run，这里不会触发。
        }
        // 长度码只能表达 4/8/16 个符号：中间段必须补齐到边界（把下一个长 run
        // 的前几个同状态包吃进来）。否则解析端会把补齐用的 0 符号当成真实
        // 状态，整条状态序列错位——初版实现就踩过这个坑。
        std::size_t count = end - index;
        if (count <= 4) {
            count = 4;
        } else if (count <= 8) {
            count = 8;
        } else {
            count = 16;
        }
        count = std::min(count, states.size() - index);  // 末尾不足时按实际包数截断
        const bool one_bit = count >= 8 && std::all_of(
            states.begin() + static_cast<std::ptrdiff_t>(index),
            states.begin() + static_cast<std::ptrdiff_t>(end),
            [](TwccPacketState state) {
                return state == TwccPacketState::kNotReceived ||
                       state == TwccPacketState::kReceivedSmallDelta;
            });
        if (one_bit) {
            // 1-bit 符号：8 个包 1 字节；不足 8 个时按 8 个编码。
            const std::size_t bytes = count <= 8 ? 1 : 2;
            chunks->push_back(static_cast<std::uint8_t>(0x80 | 0x40 | ((bytes == 1 ? 0 : 1) << 3)));
            const std::size_t base = chunks->size();
            chunks->resize(base + bytes, 0);
            for (std::size_t i = 0; i < count; ++i) {
                const bool received = states[index + i] == TwccPacketState::kReceivedSmallDelta;
                if (received) {
                    (*chunks)[base + i / 8] |= static_cast<std::uint8_t>(1U << (7 - i % 8));
                }
            }
        } else {
            // 2-bit 符号：4 个包 1 字节，长度 4/8/16 对应 1/2/4 字节。
            const std::size_t bytes = count <= 4 ? 1 : (count <= 8 ? 2 : 4);
            const std::uint8_t length_code = bytes == 1 ? 0 : (bytes == 2 ? 1 : 2);
            chunks->push_back(static_cast<std::uint8_t>(0x80 | (length_code << 3)));
            const std::size_t base = chunks->size();
            chunks->resize(base + bytes, 0);
            for (std::size_t i = 0; i < count; ++i) {
                const std::uint8_t symbol = static_cast<std::uint8_t>(states[index + i]);
                (*chunks)[base + i / 4] |= static_cast<std::uint8_t>(symbol << (6 - 2 * (i % 4)));
            }
        }
        ++stats->status_vector_chunks;
        index += count;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// 名称
// ---------------------------------------------------------------------------

const char* TwccExtensionFormatName(TwccExtensionFormat format) noexcept {
    switch (format) {
        case TwccExtensionFormat::kTwoByte:
            return "twcc-00(2B)";
        case TwccExtensionFormat::kOneByte:
            return "twcc-01(1B)";
    }
    return "unknown";
}

const char* TwccPacketStateName(TwccPacketState state) noexcept {
    switch (state) {
        case TwccPacketState::kNotReceived:
            return "not-received";
        case TwccPacketState::kReceivedSmallDelta:
            return "received-small";
        case TwccPacketState::kReceivedLargeDelta:
            return "received-large";
        case TwccPacketState::kReserved:
            return "reserved";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------
// 头扩展
// ---------------------------------------------------------------------------

bool ParseTwccExtension(const std::uint8_t* packet, std::size_t bytes,
                        std::uint8_t extmap_id, TwccExtension* out) noexcept {
    if (packet == nullptr || out == nullptr || extmap_id == 0) {
        return false;
    }
    RtpPacketView view;
    if (!RtpPacketView::Parse(packet, bytes, &view) || !view.extension) {
        return false;
    }
    const std::size_t begin = view.extension_offset + RtpPacketView::kExtensionHeaderBytes;
    const std::size_t end = begin + static_cast<std::size_t>(view.extension_words) * 4;
    if (begin > bytes || end > bytes) {
        return false;
    }
    if (view.extension_profile == kOneByteExtensionProfile) {
        return VisitOneByteExtensions(packet, begin, end, extmap_id, out);
    }
    if (view.extension_profile == kTwoByteExtensionProfile) {
        return VisitTwoByteExtensions(packet, begin, end, extmap_id, out);
    }
    return false;
}

bool WriteTwccExtension(std::vector<std::uint8_t>* packet, std::uint8_t extmap_id,
                        std::uint16_t transport_sequence, TwccExtensionFormat format,
                        std::string* error) {
    const auto fail = [error](const char* reason) {
        if (error != nullptr) {
            *error = reason;
        }
        return false;
    };
    if (packet == nullptr || packet->empty()) {
        return fail("packet 为空");
    }
    RtpPacketView view;
    if (!RtpPacketView::Parse(packet->data(), packet->size(), &view)) {
        return fail("不是合法的 RTP 包");
    }
    if (extmap_id == 0) {
        return fail("extmap_id 不能为 0");
    }
    const bool one_byte_sequence = format == TwccExtensionFormat::kOneByte;
    const std::uint8_t data_bytes = one_byte_sequence ? 1 : 2;

    // step1: 确定扩展 profile。已有扩展沿用原 profile（未知 profile 不碰，
    //        否则会把别人的扩展解释坏）；无扩展时默认 one-byte。
    const bool existing = view.extension;
    std::uint16_t profile = kOneByteExtensionProfile;
    if (existing) {
        profile = view.extension_profile;
        if (profile != kOneByteExtensionProfile && profile != kTwoByteExtensionProfile) {
            return fail("已有扩展使用未知 profile，拒绝追加");
        }
    }
    if (profile == kOneByteExtensionProfile && extmap_id > kMaxOneByteExtensionId) {
        return fail("one-byte 扩展 ID 超出 1–14");
    }

    // step2: 构造扩展元素。one-byte profile 下 2 字节序号需要 2 字节元素，
    //        two-byte profile 则需要额外的 2 字节元素头。
    std::vector<std::uint8_t> element;
    if (profile == kOneByteExtensionProfile) {
        element.push_back(static_cast<std::uint8_t>((extmap_id << 4) | data_bytes));
    } else {
        element.push_back(extmap_id);
        element.push_back(data_bytes);
    }
    if (one_byte_sequence) {
        element.push_back(static_cast<std::uint8_t>(transport_sequence & 0xFF));
    } else {
        element.push_back(static_cast<std::uint8_t>((transport_sequence >> 8) & 0xFF));
        element.push_back(static_cast<std::uint8_t>(transport_sequence & 0xFF));
    }

    const std::size_t extension_start =
        RtpPacketView::kFixedHeaderBytes +
        static_cast<std::size_t>(view.csrc_count) * RtpPacketView::kCsrcBytes;

    // step3: 组装新包（在局部缓冲里完成，失败时原包逐字节不变）。
    std::vector<std::uint8_t> rebuilt;
    rebuilt.reserve(packet->size() + element.size() + 4);
    if (!existing) {
        std::vector<std::uint8_t> block;
        const std::size_t data_length = element.size();
        const std::size_t words = (data_length + 3) / 4;
        block.reserve(4 + words * 4);
        block.push_back(static_cast<std::uint8_t>(profile >> 8));
        block.push_back(static_cast<std::uint8_t>(profile & 0xFF));
        block.push_back(static_cast<std::uint8_t>((words >> 8) & 0xFF));
        block.push_back(static_cast<std::uint8_t>(words & 0xFF));
        block.insert(block.end(), element.begin(), element.end());
        block.resize(4 + words * 4, 0);
        rebuilt.insert(rebuilt.end(), packet->begin(),
                       packet->begin() + static_cast<std::ptrdiff_t>(extension_start));
        rebuilt.insert(rebuilt.end(), block.begin(), block.end());
        rebuilt.insert(rebuilt.end(), packet->begin() + static_cast<std::ptrdiff_t>(extension_start),
                       packet->end());
        rebuilt[0] = static_cast<std::uint8_t>(rebuilt[0] | 0x10);  // X=1
    } else {
        const std::size_t data_begin =
            view.extension_offset + RtpPacketView::kExtensionHeaderBytes;
        const std::size_t data_end =
            data_begin + static_cast<std::size_t>(view.extension_words) * 4;
        std::vector<std::uint8_t> data(packet->begin() + static_cast<std::ptrdiff_t>(data_begin),
                                       packet->begin() + static_cast<std::ptrdiff_t>(data_end));
        data.insert(data.end(), element.begin(), element.end());
        const std::size_t words = (data.size() + 3) / 4;
        if (words > 0xFFFF) {
            return fail("扩展长度超过 16-bit 字数上限");
        }
        data.resize(words * 4, 0);
        rebuilt.insert(rebuilt.end(), packet->begin(),
                       packet->begin() + static_cast<std::ptrdiff_t>(data_begin));
        rebuilt.insert(rebuilt.end(), data.begin(), data.end());
        rebuilt.insert(rebuilt.end(), packet->begin() + static_cast<std::ptrdiff_t>(data_end),
                       packet->end());
        rebuilt[view.extension_offset + 2] = static_cast<std::uint8_t>((words >> 8) & 0xFF);
        rebuilt[view.extension_offset + 3] = static_cast<std::uint8_t>(words & 0xFF);
    }
    packet->swap(rebuilt);
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

// ---------------------------------------------------------------------------
// 反馈解析
// ---------------------------------------------------------------------------

std::uint32_t TwccFeedback::received_count() const noexcept {
    std::uint32_t count = 0;
    for (const TwccPacketStatus& packet : packets) {
        if (packet.state == TwccPacketState::kReceivedSmallDelta ||
            packet.state == TwccPacketState::kReceivedLargeDelta) {
            ++count;
        }
    }
    return count;
}

std::uint32_t TwccFeedback::lost_count() const noexcept {
    std::uint32_t count = 0;
    for (const TwccPacketStatus& packet : packets) {
        if (packet.state == TwccPacketState::kNotReceived) {
            ++count;
        }
    }
    return count;
}

double TwccFeedback::loss_fraction() const noexcept {
    const std::uint32_t total = received_count() + lost_count();
    if (total == 0) {
        return 0.0;
    }
    return static_cast<double>(lost_count()) / static_cast<double>(total);
}

bool ParseTwccFeedback(const std::uint8_t* data, std::size_t bytes, TwccFeedback* out,
                       std::string* error) {
    const auto fail = [error](const char* reason) {
        if (error != nullptr) {
            *error = reason;
        }
        return false;
    };
    if (data == nullptr || out == nullptr) {
        return fail("输入/输出为空");
    }
    if (bytes < kTwccFeedbackHeaderBytes) {
        return fail("长度小于 TWCC 固定头");
    }
    // step1: RTCP 头校验。V=2、PT=205、FMT=15 三者缺一不可。
    if ((data[0] >> 6) != 2) {
        return fail("RTP 版本不是 2");
    }
    if (data[1] != kTwccRtcpPayloadType) {
        return fail("PT 不是 205");
    }
    if ((data[0] & 0x0F) != kTwccRtcpFeedbackFormat) {
        return fail("FMT 不是 15（不是 TWCC）");
    }
    const std::size_t total = (static_cast<std::size_t>(ReadBe16(data + 2)) + 1) * 4;
    if (total < kTwccFeedbackHeaderBytes || total > bytes) {
        return fail("length 字段与缓冲区不一致");
    }

    // step2: 固定字段 + 24-bit 有符号参考时间（64ms 单位）。
    TwccFeedback feedback;
    feedback.sender_ssrc = ReadBe32(data + 4);
    feedback.media_ssrc = ReadBe32(data + 8);
    feedback.base_sequence = ReadBe16(data + 12);
    feedback.status_count = ReadBe16(data + 14);
    std::int32_t reference_units =
        (static_cast<std::int32_t>(data[16]) << 16) |
        (static_cast<std::int32_t>(data[17]) << 8) | static_cast<std::int32_t>(data[18]);
    if ((reference_units & 0x00800000) != 0) {
        reference_units |= ~0x00FFFFFF;  // 24-bit 符号扩展。
    }
    feedback.reference_time_us =
        static_cast<std::int64_t>(reference_units) * kTwccReferenceTimeUnitUs;
    feedback.feedback_packet_count = data[19];
    if (feedback.status_count > kMaxFeedbackPackets) {
        return fail("status count 超过 16384");
    }

    // step3: 展开 status chunk。chunk 可能越过 status_count（run length 的
    //        自然截断），循环以「已展开数量」为准。
    std::vector<TwccPacketState> states;
    states.reserve(feedback.status_count);
    std::size_t position = kTwccFeedbackHeaderBytes;
    const std::size_t chunk_begin = position;
    while (states.size() < feedback.status_count) {
        if (position >= total) {
            return fail("chunk 区越界");
        }
        const std::uint8_t header = data[position];
        if ((header & 0x80) != 0) {
            // status vector：S 位选 1-bit/2-bit 符号，3-bit 长度码选 1/2/4 字节。
            const bool one_bit = (header & 0x40) != 0;
            const std::uint8_t length_code = static_cast<std::uint8_t>((header >> 3) & 0x07);
            const std::size_t symbol_bytes =
                length_code == 0 ? 1 : (length_code == 1 ? 2 : (length_code == 2 ? 4 : 0));
            if (symbol_bytes == 0) {
                return fail("status vector 长度码保留值");
            }
            ++position;
            if (position + symbol_bytes > total) {
                return fail("status vector 越界");
            }
            const std::size_t symbol_count = one_bit ? symbol_bytes * 8 : symbol_bytes * 4;
            for (std::size_t i = 0; i < symbol_count && states.size() < feedback.status_count; ++i) {
                std::uint8_t symbol = 0;
                if (one_bit) {
                    symbol = static_cast<std::uint8_t>(
                        (data[position + i / 8] >> (7 - i % 8)) & 0x01);
                } else {
                    symbol = static_cast<std::uint8_t>(
                        (data[position + i / 4] >> (6 - 2 * (i % 4))) & 0x03);
                }
                states.push_back(static_cast<TwccPacketState>(symbol));
            }
            position += symbol_bytes;
        } else {
            // run-length chunk：2 字节，13-bit 运行长度 + 2-bit 状态。
            if (position + 2 > total) {
                return fail("run-length chunk 越界");
            }
            const std::uint16_t value = ReadBe16(data + position);
            const std::size_t run = static_cast<std::size_t>(value & 0x1FFF);
            const auto state = static_cast<TwccPacketState>((value >> 13) & 0x03);
            if (run == 0) {
                return fail("run-length chunk 长度为 0");
            }
            position += 2;
            for (std::size_t i = 0; i < run && states.size() < feedback.status_count; ++i) {
                states.push_back(state);
            }
        }
    }

    // step4: chunk 区按 4 字节对齐，随后逐个「收到」的包读 1/2 字节 delta。
    const std::size_t consumed = position - chunk_begin;
    position = chunk_begin + ((consumed + kChunkAlignment - 1) / kChunkAlignment) * kChunkAlignment;
    if (position > total) {
        return fail("chunk padding 越界");
    }
    feedback.packets.resize(feedback.status_count);
    std::int64_t arrival_time_us = feedback.reference_time_us;
    for (std::size_t i = 0; i < feedback.status_count; ++i) {
        TwccPacketStatus& packet = feedback.packets[i];
        packet.sequence =
            static_cast<std::uint16_t>(feedback.base_sequence + static_cast<std::uint16_t>(i));
        packet.state = states[i];
        if (packet.state == TwccPacketState::kNotReceived) {
            continue;
        }
        if (packet.state == TwccPacketState::kReserved) {
            return fail("状态码 11 为保留值，无法确定 delta 长度");
        }
        if (packet.state == TwccPacketState::kReceivedSmallDelta) {
            if (position + 1 > total) {
                return fail("recv delta 越界");
            }
            const std::int8_t delta = static_cast<std::int8_t>(data[position]);
            packet.delta_units = delta;
            packet.delta_bytes = 1;
            position += 1;
        } else {
            if (position + 2 > total) {
                return fail("recv delta 越界");
            }
            const std::int16_t delta = static_cast<std::int16_t>(ReadBe16(data + position));
            packet.delta_units = delta;
            packet.delta_bytes = 2;
            position += 2;
        }
        arrival_time_us += static_cast<std::int64_t>(packet.delta_units) * kTwccDeltaUnitUs;
        packet.arrival_time_us = arrival_time_us;
    }

    *out = std::move(feedback);
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

// ---------------------------------------------------------------------------
// 接收端反馈生成
// ---------------------------------------------------------------------------

TwccFeedbackBuilder::TwccFeedbackBuilder(const TwccFeedbackBuilderConfig& config) : m_config(config) {
    if (m_config.max_packets_per_feedback == 0) {
        m_config.max_packets_per_feedback = kTwccDefaultMaxPacketsPerFeedback;
    }
}

void TwccFeedbackBuilder::SetSsrc(std::uint32_t sender_ssrc, std::uint32_t media_ssrc) noexcept {
    m_sender_ssrc = sender_ssrc;
    m_media_ssrc = media_ssrc;
}

void TwccFeedbackBuilder::SetBaseSequence(std::uint16_t base_sequence) noexcept {
    m_base = base_sequence;
    m_has_base = true;
}

void TwccFeedbackBuilder::Reset() {
    m_base = 0;
    m_has_base = false;
    m_feedback_count = 0;
    m_pending.clear();
    m_stats = TwccFeedbackBuilderStats();
}

bool TwccFeedbackBuilder::OnPacket(std::uint16_t sequence, std::int64_t arrival_time_us) {
    if (arrival_time_us < 0) {
        return false;
    }
    if (!m_has_base) {
        m_base = sequence;
        m_has_base = true;
    }
    // 相对序号：16-bit 回绕后仍保持「落后为负、超前为正」的单调性。
    const std::int32_t relative =
        static_cast<std::int16_t>(static_cast<std::uint16_t>(sequence - m_base));
    if (relative < 0) {
        ++m_stats.late_packets;
        return false;
    }
    const auto inserted = m_pending.emplace(relative, arrival_time_us);
    if (!inserted.second) {
        ++m_stats.duplicate_packets;  // draft §3：重复包保留首次到达时间。
        return false;
    }
    ++m_stats.accepted_packets;
    return true;
}

bool TwccFeedbackBuilder::Build(std::vector<std::uint8_t>* out) {
    if (out == nullptr) {
        return false;
    }
    out->clear();
    if (m_pending.empty()) {
        return false;
    }
    // step1: 报告 [base, base+count)。只报告到「已收到的最大相对序号」，
    //        避免把仍在途中的包误报为丢失；单次报告数受配置上限约束。
    const std::int32_t max_relative = m_pending.rbegin()->first;
    if (max_relative < 0) {
        return false;
    }
    std::size_t count = static_cast<std::size_t>(max_relative) + 1;
    count = std::min<std::size_t>(count, m_config.max_packets_per_feedback);
    if (count == 0) {
        return false;
    }

    // step2: 逐包状态。缺失的包状态为 lost，收到的包按 delta 大小选 1/2 字节。
    std::vector<TwccPacketState> states(count, TwccPacketState::kNotReceived);
    std::vector<std::int64_t> arrivals(count, -1);
    for (std::size_t i = 0; i < count; ++i) {
        const auto it = m_pending.find(static_cast<std::int32_t>(i));
        if (it != m_pending.end()) {
            arrivals[i] = it->second;
        }
    }
    std::int64_t reference_time_us = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (arrivals[i] >= 0) {
            reference_time_us = FloorToReferenceUnit(arrivals[i]);
            break;
        }
    }
    std::vector<std::int32_t> delta_units(count, 0);
    std::int64_t encoded_previous = reference_time_us;
    for (std::size_t i = 0; i < count; ++i) {
        if (arrivals[i] < 0) {
            continue;
        }
        const std::int32_t units = QuantizeDeltaUnits(arrivals[i] - encoded_previous);
        delta_units[i] = units;
        states[i] = (units >= kTwccMinSmallDeltaUnits && units <= kTwccMaxSmallDeltaUnits)
                        ? TwccPacketState::kReceivedSmallDelta
                        : TwccPacketState::kReceivedLargeDelta;
        // 以量化后的时间作为下一包的基准，避免 250µs 取整误差逐包累积。
        encoded_previous = encoded_previous + static_cast<std::int64_t>(units) * kTwccDeltaUnitUs;
    }

    // step3: 状态压缩。chunk 区补齐到 4 字节后才是 delta 区。
    std::vector<std::uint8_t> chunks;
    std::size_t received = 0;
    std::size_t lost = 0;
    for (const TwccPacketState state : states) {
        if (state == TwccPacketState::kNotReceived) {
            ++lost;
        } else {
            ++received;
        }
    }
    AppendStatusChunks(states, &chunks, &m_stats);
    chunks.resize(((chunks.size() + kChunkAlignment - 1) / kChunkAlignment) * kChunkAlignment, 0);

    std::vector<std::uint8_t> deltas;
    deltas.reserve(received * 2);
    for (std::size_t i = 0; i < count; ++i) {
        if (states[i] == TwccPacketState::kReceivedSmallDelta) {
            deltas.push_back(static_cast<std::uint8_t>(static_cast<std::int8_t>(delta_units[i])));
        } else if (states[i] == TwccPacketState::kReceivedLargeDelta) {
            AppendBe16(&deltas, static_cast<std::uint16_t>(static_cast<std::int16_t>(delta_units[i])));
        }
    }

    // step4: 组 RTCP 包并补齐到 32-bit 边界。
    const std::size_t unpadded =
        kTwccFeedbackHeaderBytes + chunks.size() + deltas.size();
    const std::size_t total = ((unpadded + 3) / 4) * 4;
    out->assign(total, 0);
    (*out)[0] = static_cast<std::uint8_t>(0x80 | kTwccRtcpFeedbackFormat);
    (*out)[1] = kTwccRtcpPayloadType;
    const std::size_t length_words = total / 4 - 1;
    (*out)[2] = static_cast<std::uint8_t>((length_words >> 8) & 0xFF);
    (*out)[3] = static_cast<std::uint8_t>(length_words & 0xFF);
    const std::uint32_t ssrcs[2] = {m_sender_ssrc, m_media_ssrc};
    for (std::size_t i = 0; i < 2; ++i) {
        (*out)[4 + i * 4 + 0] = static_cast<std::uint8_t>((ssrcs[i] >> 24) & 0xFF);
        (*out)[4 + i * 4 + 1] = static_cast<std::uint8_t>((ssrcs[i] >> 16) & 0xFF);
        (*out)[4 + i * 4 + 2] = static_cast<std::uint8_t>((ssrcs[i] >> 8) & 0xFF);
        (*out)[4 + i * 4 + 3] = static_cast<std::uint8_t>(ssrcs[i] & 0xFF);
    }
    (*out)[12] = static_cast<std::uint8_t>((m_base >> 8) & 0xFF);
    (*out)[13] = static_cast<std::uint8_t>(m_base & 0xFF);
    (*out)[14] = static_cast<std::uint8_t>((count >> 8) & 0xFF);
    (*out)[15] = static_cast<std::uint8_t>(count & 0xFF);
    // reference time 只有 24 bit：超出时按回绕写入（验收方/适配层用首样本
    // 偏移吸收绝对差值，不依赖 64ms 单位的绝对时间）。
    const std::uint32_t reference_bits = static_cast<std::uint32_t>(
        reference_time_us / kTwccReferenceTimeUnitUs) & 0x00FFFFFFU;
    (*out)[16] = static_cast<std::uint8_t>((reference_bits >> 16) & 0xFF);
    (*out)[17] = static_cast<std::uint8_t>((reference_bits >> 8) & 0xFF);
    (*out)[18] = static_cast<std::uint8_t>(reference_bits & 0xFF);
    (*out)[19] = m_feedback_count;
    std::copy(chunks.begin(), chunks.end(), out->begin() + static_cast<std::ptrdiff_t>(kTwccFeedbackHeaderBytes));
    std::copy(deltas.begin(), deltas.end(),
              out->begin() + static_cast<std::ptrdiff_t>(kTwccFeedbackHeaderBytes + chunks.size()));

    // step5: 前移 base、保留未报告项、更新统计。反馈包计数按 8 bit 回绕。
    m_base = static_cast<std::uint16_t>(m_base + static_cast<std::uint16_t>(count));
    std::map<std::int32_t, std::int64_t> remaining;
    for (const auto& entry : m_pending) {
        if (entry.first >= static_cast<std::int32_t>(count)) {
            remaining.emplace(entry.first - static_cast<std::int32_t>(count), entry.second);
        }
    }
    m_pending.swap(remaining);
    m_feedback_count = static_cast<std::uint8_t>((m_feedback_count + 1) & kTwccFeedbackCountMask);
    ++m_stats.feedbacks;
    m_stats.packets_reported += count;
    m_stats.received += received;
    m_stats.lost += lost;
    return true;
}

// ---------------------------------------------------------------------------
// 发送历史
// ---------------------------------------------------------------------------

TwccSendHistory::TwccSendHistory(std::size_t capacity)
    : m_capacity(capacity == 0 ? 1 : capacity) {}

void TwccSendHistory::OnSent(std::uint16_t sequence, std::int64_t send_time_us,
                             std::size_t size_bytes) {
    if (size_bytes > 0xFFFFFFFFULL) {
        size_bytes = 0xFFFFFFFFULL;
    }
    TwccSendRecord record;
    record.sequence = sequence;
    record.send_time_us = send_time_us;
    record.size_bytes = static_cast<std::uint32_t>(size_bytes);
    m_by_sequence[sequence] = record;
    m_order.push_back(record);
    ++m_stats.recorded;
    while (m_order.size() > m_capacity) {
        const TwccSendRecord oldest = m_order.front();
        m_order.pop_front();
        const auto it = m_by_sequence.find(oldest.sequence);
        if (it != m_by_sequence.end() && it->second.send_time_us == oldest.send_time_us) {
            m_by_sequence.erase(it);
        }
        ++m_stats.evicted;
    }
}

void TwccSendHistory::Clear() {
    m_order.clear();
    m_by_sequence.clear();
}

bool TwccSendHistory::Resolve(const TwccFeedback& feedback,
                              std::vector<TwccPacketSample>* out) {
    if (out == nullptr || feedback.packets.size() != feedback.status_count) {
        return false;
    }
    out->clear();
    for (const TwccPacketStatus& status : feedback.packets) {
        if (status.state != TwccPacketState::kReceivedSmallDelta &&
            status.state != TwccPacketState::kReceivedLargeDelta) {
            continue;
        }
        const auto it = m_by_sequence.find(status.sequence);
        if (it == m_by_sequence.end()) {
            ++m_stats.missing;
            continue;
        }
        TwccPacketSample sample;
        sample.sequence = status.sequence;
        sample.send_time_us = it->second.send_time_us;
        sample.arrival_time_us = status.arrival_time_us;
        sample.size_bytes = it->second.size_bytes;
        out->push_back(sample);
        ++m_stats.resolved;
    }
    return true;
}

}  // namespace go2cpp::media
