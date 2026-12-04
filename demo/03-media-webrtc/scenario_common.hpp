/**
 * @file scenario_common.hpp
 * @brief 6 个场景共用的确定性工具：伪随机、RTP 包构造、SRTP 向量、REMB 块。
 *
 * 这里**不重新实现 RTP/RTCP**：
 * - 普通 RTP 头一律调 `media::EncodeFixedRtpHeader` 编码；
 * - 带 CSRC/扩展的包是为了覆盖 `RtpPacketView::Parse` 的偏移计算而手工拼装的
 *   **测试向量**（媒体栈没有「写扩展」的通用入口，TWCC 的
 *   `WriteTwccExtension` 只写 transport-cc 一个扩展）；
 * - RTCP 一律用 `media::ParseRtcpPacket` / `ParseCompound` 解析；
 * - REMB 是 media 未实现的 RTCP 扩展（见 docs/modules/webrtc-media.md §9），
 *   本文件按 RFC 4585 / REMB draft 生成 `RtcpRawPacket` 的字节，再交给
 *   media 的 RTCP 解析器验证「未知块原样保留」。
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "go2cpp/media/rtcp_packet.hpp"
#include "go2cpp/media/rtp_packet.hpp"
#include "go2cpp/media/srtp.hpp"

namespace demo03 {

/// @brief 演示用视频 SSRC（A 端发送）。
inline constexpr std::uint32_t kDemoSsrc = 0x51A2B3C4U;
/// @brief 演示用接收端 SSRC（RTCP 报告者）。
inline constexpr std::uint32_t kDemoRecvSsrc = 0x0BADC0DEU;
/// @brief 演示视频 payload type（动态 PT）。
inline constexpr std::uint8_t kDemoVideoPt = 96;
/// @brief 演示 RTX payload type。
inline constexpr std::uint8_t kDemoRtxPt = 97;
/// @brief 演示 transport-cc 扩展 ID（SDP 里 a=extmap:3 ...）。
inline constexpr std::uint8_t kDemoTwccExtId = 3;

/// @brief 确定性 xorshift64* 伪随机；同一个 seed 永远同一序列，便于复跑对拍。
class DeterministicRng final {
 public:
    explicit DeterministicRng(std::uint64_t seed) : state_(seed == 0 ? 0x9E3779B97F4A7C15ULL : seed) {}

    /// @brief 下一个 64 位随机数。
    std::uint64_t NextU64() noexcept {
        std::uint64_t x = state_;
        x ^= x >> 12U;
        x ^= x << 25U;
        x ^= x >> 27U;
        state_ = x;
        return x * 0x2545F4914F6CDD1DULL;
    }

    /// @brief 下一个 32 位随机数。
    std::uint32_t NextU32() noexcept { return static_cast<std::uint32_t>(NextU64() >> 32U); }

    /// @brief [0, bound) 的整数；bound==0 返回 0。
    std::uint32_t Below(std::uint32_t bound) noexcept {
        if (bound == 0) {
            return 0;
        }
        return static_cast<std::uint32_t>((NextU64() >> 11U) % bound);
    }

    /// @brief [0.0, 1.0) 的浮点。
    double Unit() noexcept {
        return static_cast<double>(NextU64() >> 11U) * (1.0 / 9007199254740992.0);
    }

    /// @brief [lo, hi] 闭区间整数。
    int RangeInt(int lo, int hi) noexcept {
        if (hi <= lo) {
            return lo;
        }
        return lo + static_cast<int>(Below(static_cast<std::uint32_t>(hi - lo + 1)));
    }

    /// @brief 以 `p` 的概率返回 true。
    bool Chance(double p) noexcept { return Unit() < p; }

 private:
    std::uint64_t state_;
};

/// @brief SRTP 测试用的 master key + salt（固定值，绝不能用于生产）。
struct DemoKeyMaterial {
    std::array<std::uint8_t, 16> key{};
    std::array<std::uint8_t, 14> salt{};
};

/// @brief 固定的 SRTP 密钥材料（RFC 3711 风格的演示向量）。
DemoKeyMaterial DemoKeys();

/// @brief 填充确定性负载（内容由 seed 决定，接收端可逐字节对拍）。
void FillPayload(std::vector<std::uint8_t>* payload, std::uint64_t seed, std::size_t bytes);

/// @brief 用 media 的 `EncodeFixedRtpHeader` 构造一个普通 RTP 包（12B 头 + payload）。
std::vector<std::uint8_t> BuildRtpPacket(std::uint16_t seq, std::uint32_t timestamp,
                                         std::uint32_t ssrc, std::uint8_t payload_type,
                                         bool marker, const std::vector<std::uint8_t>& payload);

/**
 * @brief 构造「2 个 CSRC + 1 个 one-byte 扩展」的 RTP 包测试向量。
 *
 * 线格式：12B 固定头（X=1, CC=2）+ 8B CSRC + 4B 扩展头 + 4B 扩展数据
 * （id=ext_id、长度 2B 的 TWCC 序号 + 1B padding）+ payload。
 * 解析结果用于验证 `RtpPacketView::Parse` 的 `payload_offset` / `payload_bytes`。
 */
std::vector<std::uint8_t> BuildRtpPacketWithExtension(std::uint16_t seq,
                                                      std::uint32_t timestamp,
                                                      std::uint32_t ssrc,
                                                      std::uint8_t payload_type,
                                                      const std::vector<std::uint8_t>& payload,
                                                      std::uint8_t ext_id,
                                                      std::uint16_t twcc_seq);

/**
 * @brief 构造一个 REMB RTCP 块（PT=206、FMT=15）。
 *
 * RFC 6724 / REMB draft 的 FCI：`Num SSRC(8) | BR Exp(6) | BR Mantissa(18)`，
 * 后跟 `num_ssrc` 个 32 位 SSRC。本函数只生成字节；调用方应再用
 * `ParseRtcpPacket` 确认 media 的通用 RTCP 解析器把它当未知块原样保留。
 */
std::vector<std::uint8_t> BuildRembBlock(std::uint32_t sender_ssrc, std::uint32_t media_ssrc,
                                         std::uint64_t bitrate_bps,
                                         const std::vector<std::uint32_t>& ssrcs);

/// @brief 从 REMB 字节解析 bitrate 与 SSRC 列表（demo 层解析，不是 media 的 API）。
bool ParseRembBlock(const std::uint8_t* data, std::size_t bytes, std::uint64_t* bitrate_bps,
                    std::vector<std::uint32_t>* ssrcs);

/// @brief 取前 n 字节的十六进制（日志用，最多 16 字节）。
std::string HexPreview(const std::uint8_t* data, std::size_t bytes, std::size_t max_bytes = 8);

/// @brief 毫秒转 `x.x ms`。
std::string FormatMs(double ms);

/// @brief 百分比格式化 `xx.x%`。
std::string FormatPercent(double ratio);

}  // namespace demo03
