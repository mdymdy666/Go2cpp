/**
 * @file rtp_packet.hpp
 * @brief RTP 固定头（RFC 3550 §5.1）的**零拷贝视图**：解析偏移，不复制负载。
 *
 * ## 为什么存在
 * `audio.cpp` 的 `DecodeRtpHeader` 只接受 12B 定长头，遇到 `X=1`（扩展）或
 * `CC>0`（CSRC）直接拒绝。WebRTC 的音频/视频包普遍带扩展（abs-send-time、
 * transport-cc、audio-level），拒绝等于无法互通。本视图把「头有多长、负载从
 * 哪里开始」算清楚，调用方按 `payload_offset/payload_bytes` 取负载即可。
 *
 * ## 与 `DecodeRtpHeader` 的关系
 * 后者保留为兼容入口（只读固定 12B 字段，仍拒绝 X/CC）；新代码用本视图。
 * 两者对合法 12B 头的字段解析结果必须一致（有测试覆盖）。
 *
 * ## 边界
 * - 只做**解析**，不校验 SSRC/时间戳语义，不做重排/解密；
 * - `payload_bytes` 是 `int32`：`-1` 表示「解析失败/未调用 Parse」；
 * - 视图不持有数据，`data` 的生命周期由调用方保证（回调期间有效）。
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace go2cpp::media {

/**
 * @brief RTP 包头的字段 + 各段偏移（相对包首字节）。
 *
 * @details 字段布局（RFC 3550 §5.1）：
 * ```
 *  0                   1                   2                   3
 *  0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
 * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
 * |V=2|P|X|  CC   |M|     PT      |       sequence number         |
 * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
 * |                           timestamp                           |
 * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
 * |           synchronization source (SSRC) identifier            |
 * +=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+=+
 * |            contributing source (CSRC) identifiers             |
 * |                             ....                              |
 * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
 * |      extension profile        |       extension length        |
 * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
 * |                    extension header data ...                  |
 * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
 * |                          payload ...                          |
 * +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
 * ```
 */
struct RtpPacketView {
    /// RTP 固定头字节数（不含 CSRC/扩展/padding）。
    static constexpr std::size_t kFixedHeaderBytes = 12;
    /// 本实现支持的 RTP 版本。
    static constexpr std::uint8_t kVersion = 2;
    /// 单个 CSRC 标识的字节数。
    static constexpr std::size_t kCsrcBytes = 4;
    /// 扩展头的字节数（profile 2B + length 2B）。
    static constexpr std::size_t kExtensionHeaderBytes = 4;

    // ---- 固定头字段 ----
    std::uint8_t version = 0;       ///< V（必须为 2）。
    bool padding = false;           ///< P 位：包尾有 padding。
    bool extension = false;         ///< X 位：有扩展头。
    std::uint8_t csrc_count = 0;    ///< CC：CSRC 个数（0–15）。
    bool marker = false;            ///< M 位。
    std::uint8_t payload_type = 0;  ///< PT（7 bit）。
    std::uint16_t sequence = 0;     ///< 序号。
    std::uint32_t timestamp = 0;    ///< 时间戳（采样率相关）。
    std::uint32_t ssrc = 0;         ///< 同步源。

    // ---- 分段偏移（相对包首）----
    std::size_t csrc_offset = 0;       ///< 第一个 CSRC 的偏移（= 12）。
    std::size_t extension_offset = 0;  ///< 扩展头偏移（= 12 + 4*CC）；无扩展时等于 payload_offset。
    std::size_t payload_offset = 0;    ///< 负载起始偏移（含扩展之后）。
    std::int32_t payload_bytes = -1;   ///< 负载字节数（已扣 padding）；-1 = 未解析/失败。

    // ---- 扩展头（仅 extension=true 时有效）----
    std::uint16_t extension_profile = 0;  ///< 由上层约定（0xBEDE = one-byte，0x1000 = two-byte）。
    std::uint16_t extension_words = 0;    ///< 扩展数据长度（32-bit 字数）。

    /**
     * @brief 解析一个 RTP 包，写入字段与偏移（零拷贝）。
     *
     * @param data [in] 包首字节的借用视图；必须覆盖整个 `bytes`，调用方持有所有权，
     *        本函数返回后不保留任何指针（`out` 只存偏移）。可为 nullptr（返回 false）。
     * @param bytes [in] 包总长度（字节）；< 12 直接失败。
     * @param out [out] 解析结果；**失败时保持原值**（调用方可用 `payload_bytes == -1` 判断），
     *        不可为 nullptr。
     *
     * @return
     * - true：字段与偏移已写入；`payload_bytes >= 0`，可直接按 `data + payload_offset`
     *   取负载、长度 `payload_bytes`；
     * - false：非法包（版本非 2 / 长度不足 / CSRC 越界 / 扩展越界 / padding 非法 /
     *   padding 长度超过负载）。调用方**必须**丢弃该包，不要继续解析。
     *
     * ## 定位
     * 媒体接收路径的**唯一** RTP 头解析入口（`DecodeRtpHeader` 是旧兼容入口）。
     * 解析错会导致：负载偏移错位 → 解码器吃进头部字节 → 花屏/爆音；
     * padding 长度算错 → 越界读。
     *
     * ## 步骤
     * step1. 校验长度与版本；step2. 算 CSRC 段并校验；step3. 算扩展段并校验；
     * step4. 算 padding 并校验；step5. 写字段与偏移。
     *
     * ## 并发/失败语义
     * - 纯函数、无共享状态，任意线程可并发调用；
     * - noexcept：所有失败通过返回值报告；
     * - 不变量：返回 true 时 `payload_offset + payload_bytes <= bytes`。
     */
    static bool Parse(const std::uint8_t* data, std::size_t bytes, RtpPacketView* out) noexcept;
};

/// @brief 把 RTP 固定头字段编码成 12 字节（不含 CSRC/扩展）。
/// @param header [in] 字段；`version` 会被强制写为 2，`csrc_count/extension/padding` 不编码。
/// @param out [out] 至少 12 字节，调用方持有；失败时不写。
inline void EncodeFixedRtpHeader(const RtpPacketView& header, std::uint8_t* out) noexcept {
    if (out == nullptr) {
        return;
    }
    out[0] = static_cast<std::uint8_t>(RtpPacketView::kVersion << 6);
    out[1] = static_cast<std::uint8_t>((header.marker ? 0x80U : 0U) |
                                       (header.payload_type & 0x7FU));
    out[2] = static_cast<std::uint8_t>(header.sequence >> 8);
    out[3] = static_cast<std::uint8_t>(header.sequence & 0xFFU);
    out[4] = static_cast<std::uint8_t>(header.timestamp >> 24);
    out[5] = static_cast<std::uint8_t>((header.timestamp >> 16) & 0xFFU);
    out[6] = static_cast<std::uint8_t>((header.timestamp >> 8) & 0xFFU);
    out[7] = static_cast<std::uint8_t>(header.timestamp & 0xFFU);
    out[8] = static_cast<std::uint8_t>(header.ssrc >> 24);
    out[9] = static_cast<std::uint8_t>((header.ssrc >> 16) & 0xFFU);
    out[10] = static_cast<std::uint8_t>((header.ssrc >> 8) & 0xFFU);
    out[11] = static_cast<std::uint8_t>(header.ssrc & 0xFFU);
}

}  // namespace go2cpp::media
