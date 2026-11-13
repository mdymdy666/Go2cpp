/**
 * @file rtcp_packet.hpp
 * @brief RTCP 复合包（RFC 3550 §6）：`SR` / `RR` / `SDES` / `BYE` 的编码与解析，
 *        以及把 G5 的 `NackPacket`（RFC 4585 §6.2.1）作为 RTCP RTPFB 块纳入
 *        复合包的处理。
 *
 * ## 为什么存在
 * `04-rtp-rtcp-nack-fec.md` §1.4 的差距表指出：本项目此前只有 RTP 头解析与
 * 单块 Generic NACK（`rtx.hpp`），**没有 RTCP 复合包**——因此发送端无法回 SR、
 * 接收端无法用 RR 的 `LSR`/`DLSR` 算 RTT，`NackScheduler`（G9）没有承载报文。
 * 本文件补的是「RTCP 复合包的线格式层」：一个纯函数编码器 + 一个纯函数解析器，
 * 不持有 socket、不引入线程（与 `08-gap-plan.md` G7 的「先做纯函数解析器」一致）。
 *
 * ## 与 `rtx.hpp` 的分工（**不重复实现 BLP**）
 * - NACK 的 `PID + 16 bit BLP` 编解码**唯一实现在 `rtx.cpp`**（`EncodeNack` /
 *   `ParseNack`）。本文件只负责把它当作 RTCP 块（PT=205、FMT=1）放进复合包，
 *   以及从复合包里把它识别出来；`EncodeRtcpPacket(NackPacket)` 直接调用
 *   `EncodeNack`，字节级完全一致。
 * - 本文件不实现 PLI/FIR/REMB 的语义：PT=205 且 FMT≠1、或其它未知 PT 的块
 *   解析成 `RtcpRawPacket`（保留完整字节，便于转发/日志），**不猜测**其含义。
 *
 * ## 标准依据
 * - RFC 3550 §6.4.1：SR（PT=200，`RC` 个报告块）、RR（PT=201）；
 * - RFC 3550 §6.4.2：报告块 24 字节（SSRC / fraction lost / 24 位累计丢失 /
 *   扩展最高序号 / jitter / LSR / DLSR）；
 * - RFC 3550 §6.5：SDES（PT=202，`SC` 个 chunk，CNAME item type=1，chunk 内
 *   item 列表以 type=0 终止，chunk 补齐到 32 位边界）；
 * - RFC 3550 §6.6：BYE（PT=203，`SC` 个 SSRC，可选 reason 带 1 字节长度并补齐）；
 * - RFC 3550 §6.1 / §6.4：RTCP 公共头 4 字节（V=2、P、`RC/FMT`、PT、16 位
 *   `length` = 以 32 位字计的长度减 1）；复合包 = 多个 RTCP 包首尾串联。
 *
 * ## 本轮边界（如实）
 * - **不**实现 `P`（padding）位的生成：编码器产生的包永远不带 padding；
 *   解析器**接受** P=1 并用包尾的 padding count 裁剪 body（对端可能合法发送）。
 * - **不**校验「复合包第一个块必须是 SR/RR」：解析器只做长度/结构校验，
 *   顺序与语义由调用方（transport pump）判断；这是为了便于单测与转发未知块。
 * - 不实现 RTCP 发送间隔（RFC 3550 §6.3.2）、不实现 APP（PT=204）语义
 *   （作为 raw 块原样保留）。
 * - 所有函数都是**纯函数**：不读时钟、不访问全局状态；`NackPacket` 的
 *   `lost_seqs` 允许乱序/重复，交给 `EncodeNack` 归一化。
 *
 * ## 阅读建议
 * 先看 `RtcpPacket` + `RtcpBody`（数据模型），再看 `EncodeRtcpPacket` 与
 * `ParseRtcpPacket`（单块线格式），最后看 `ParseCompound`（多块串联与总长校验）。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "go2cpp/media/rtx.hpp"

namespace go2cpp::media {

// ---------------------------------------------------------------------------
// RTCP 常量（RFC 3550 §6）
// ---------------------------------------------------------------------------

/// @brief SR 的 payload type（RFC 3550 §6.4.1，PT=200）。
inline constexpr std::uint8_t kRtcpSenderReportPayloadType = 200;

/// @brief RR 的 payload type（RFC 3550 §6.4.1，PT=201）。
inline constexpr std::uint8_t kRtcpReceiverReportPayloadType = 201;

/// @brief SDES 的 payload type（RFC 3550 §6.5，PT=202）。
inline constexpr std::uint8_t kRtcpSdesPayloadType = 202;

/// @brief BYE 的 payload type（RFC 3550 §6.6，PT=203）。
inline constexpr std::uint8_t kRtcpByePayloadType = 203;

/// @brief APP 的 payload type（RFC 3550 §6.7，PT=204）；本文件只保留原始字节。
inline constexpr std::uint8_t kRtcpAppPayloadType = 204;

/// @brief RTPFB 的 payload type（RFC 4585 §6.2，PT=205）；NACK 的 FMT=1。
inline constexpr std::uint8_t kRtcpRtpFeedbackPayloadType = 205;

/// @brief RTCP 公共头的字节数（V/P/RC/FMT + PT + length）。
inline constexpr std::size_t kRtcpHeaderBytes = 4;

/// @brief 一个报告块的字节数（RFC 3550 §6.4.2）。
inline constexpr std::size_t kRtcpReportBlockBytes = 24;

/// @brief SR 固定字段的字节数：SSRC(4) + NTP(8) + RTP ts(4) + 计数(8) = 24。
inline constexpr std::size_t kRtcpSenderInfoBytes = 24;

/// @brief 复合包里单个 RTCP 块的最大字节数：`length` 是 16 位，最大 `(65535+1)*4`。
inline constexpr std::size_t kRtcpMaxBlockBytes = 262144;

/// @brief `RC`/`SC`/`FMT` 字段（5 位）的最大值。
inline constexpr std::size_t kRtcpMaxCount = 31;

/// @brief SDES CNAME 的 item type（RFC 3550 §6.5）。
inline constexpr std::uint8_t kRtcpSdesCnameItemType = 1;

/// @brief SDES NAME 的 item type。
inline constexpr std::uint8_t kRtcpSdesNameItemType = 2;

/// @brief SDES EMAIL 的 item type。
inline constexpr std::uint8_t kRtcpSdesEmailItemType = 3;

/// @brief SDES 的终止 item type（列表结束）。
inline constexpr std::uint8_t kRtcpSdesEndItemType = 0;

// ---------------------------------------------------------------------------
// 报告块与四种标准包
// ---------------------------------------------------------------------------

/**
 * @brief 一个 RTCP 接收报告块（RFC 3550 §6.4.2，24 字节）。
 *
 * @details 字段直接对应线格式，**不做**语义换算：
 *          - `fraction_lost` 是「上一个报告间隔内的丢失比例 × 256」；
 *          - `cumulative_lost` 是 24 位**有符号**值（RFC 允许为负，表示重复包
 *            多于丢失包），编码时写低 24 位补码；
 *          - `last_sr` 是最近一次 SR 的 NTP 时间中间 32 位（LSR）；
 *          - `delay_since_last_sr` 是收到该 SR 到发出本报告块的延迟，单位
 *            1/65536 秒（DLSR）。
 */
struct RtcpReportBlock {
    std::uint32_t ssrc = 0;               ///< 被报告的媒体源 SSRC。
    std::uint8_t fraction_lost = 0;       ///< 8 位丢失比例（×256）。
    std::int32_t cumulative_lost = 0;     ///< 24 位有符号累计丢失（可负）。
    std::uint32_t extended_highest_sequence = 0;  ///< 扩展最高序号（ROC<<16 | seq）。
    std::uint32_t jitter = 0;             ///< 到达间隔抖动（时间戳单位）。
    std::uint32_t last_sr = 0;            ///< LSR：最近 SR 的 NTP 中间 32 位。
    std::uint32_t delay_since_last_sr = 0;  ///< DLSR：1/65536 秒。
};

/// @brief SR：发送者报告（RFC 3550 §6.4.1，PT=200）。
struct RtcpSenderReport {
    std::uint32_t sender_ssrc = 0;     ///< 发送者 SSRC。
    std::uint32_t ntp_seconds = 0;     ///< NTP 时间戳高 32 位（秒，自 1900）。
    std::uint32_t ntp_fractions = 0;   ///< NTP 时间戳低 32 位（小数）。
    std::uint32_t rtp_timestamp = 0;   ///< 对应 NTP 时间的 RTP 时间戳。
    std::uint32_t packet_count = 0;    ///< 累计发送的 RTP 包数。
    std::uint32_t octet_count = 0;     ///< 累计发送的 RTP 载荷字节数。
    std::vector<RtcpReportBlock> report_blocks;  ///< 0..31 个接收报告块。
};

/// @brief RR：接收者报告（RFC 3550 §6.4.1，PT=201）。
struct RtcpReceiverReport {
    std::uint32_t reporter_ssrc = 0;  ///< 报告者 SSRC。
    std::vector<RtcpReportBlock> report_blocks;  ///< 0..31 个接收报告块。
};

/// @brief 一个 SDES item（type + 最长 255 字节的值）。
struct RtcpSdesItem {
    std::uint8_t item_type = 0;  ///< item type（1=CNAME，2=NAME…）。
    std::string value;           ///< item 值（原始字节，UTF-8 不校验）。
};

/// @brief 一个 SDES chunk（一个 SSRC 的 item 列表）。
struct RtcpSdesChunk {
    std::uint32_t ssrc = 0;              ///< 该 chunk 描述的 SSRC。
    std::vector<RtcpSdesItem> items;     ///< item 列表；CNAME 通常是第一项。
};

/// @brief SDES：源描述（RFC 3550 §6.5，PT=202）。
struct RtcpSdes {
    std::vector<RtcpSdesChunk> chunks;   ///< 0..31 个 chunk。
};

/// @brief BYE：离开通告（RFC 3550 §6.6，PT=203）。
struct RtcpBye {
    std::vector<std::uint32_t> ssrcs;    ///< 0..31 个离开的 SSRC。
    std::string reason;                  ///< 可选原因；空 = 不带 reason 字段。
};

/**
 * @brief 未被本文件识别的 RTCP 块（PLI/FIR/REMB/TWCC/APP…）。
 *
 * @details `bytes` 保存**完整**块（含 4 字节公共头与可能的 padding），这样
 *          转发或上层解析（例如 `twcc.hpp` 的 `ParseTwccFeedback`）不需要
 *          重新拼接长度字段。`count`/`payload_type` 只是便捷副本。
 */
struct RtcpRawPacket {
    std::uint8_t count = 0;                 ///< `RC`/`SC`/`FMT` 原始值。
    std::uint8_t payload_type = 0;          ///< 原始 PT。
    std::vector<std::uint8_t> bytes;        ///< 完整块字节（含头）。
};

/// @brief RTCP 块的负载类型集合；NACK 复用 `rtx.hpp` 的 `NackPacket`。
using RtcpBody = std::variant<RtcpSenderReport, RtcpReceiverReport, RtcpSdes, RtcpBye,
                              NackPacket, RtcpRawPacket>;

/// @brief 一个 RTCP 块。复合包就是 `std::vector<RtcpPacket>`。
struct RtcpPacket {
    RtcpBody body;  ///< 负载；默认构造是空 SR。
};

// ---------------------------------------------------------------------------
// 相等比较（测试/去重需要；按字段逐项比较，不比较 padding）
// ---------------------------------------------------------------------------

bool operator==(const RtcpReportBlock& lhs, const RtcpReportBlock& rhs) noexcept;
bool operator==(const RtcpSenderReport& lhs, const RtcpSenderReport& rhs) noexcept;
bool operator==(const RtcpReceiverReport& lhs, const RtcpReceiverReport& rhs) noexcept;
bool operator==(const RtcpSdesItem& lhs, const RtcpSdesItem& rhs) noexcept;
bool operator==(const RtcpSdesChunk& lhs, const RtcpSdesChunk& rhs) noexcept;
bool operator==(const RtcpSdes& lhs, const RtcpSdes& rhs) noexcept;
bool operator==(const RtcpBye& lhs, const RtcpBye& rhs) noexcept;
bool operator==(const NackPacket& lhs, const NackPacket& rhs) noexcept;
bool operator==(const RtcpRawPacket& lhs, const RtcpRawPacket& rhs) noexcept;
bool operator==(const RtcpPacket& lhs, const RtcpPacket& rhs) noexcept;

// ---------------------------------------------------------------------------
// 编码
// ---------------------------------------------------------------------------

/**
 * @brief 取一个 RTCP 块的 payload type（200/201/202/203/205，raw 用自身字段）。
 * @param packet [in] 已填充的块；不可为 nullptr。
 * @return RTCP PT；`RtcpRawPacket` 返回其 `payload_type`。
 */
std::uint8_t RtcpPayloadTypeOf(const RtcpPacket& packet) noexcept;

/**
 * @brief 把一个 RTCP 块编码成线格式（RFC 3550 §6.1）。
 *
 * @param packet [in] 块；`SR/RR` 的 `report_blocks` 超过 31 个、SDES chunk 超过
 *        31 个、BYE SSRC 超过 31 个、SDES item 值超过 255 字节、BYE reason 超过
 *        255 字节时视为非法，返回空 vector。
 *
 * @return 线格式字节（长度一定是 4 的倍数，且 `length` 字段自洽）；非法输入
 *         返回**空 vector**——调用方**必须**检查，不要发送空块。
 *
 * ## 定位
 * RTCP 编码的唯一入口。`length` 字段写错会让对端把下一个块当成载荷的一部分；
 * 少写 4 字节会让对端解析越界。NACK 分支直接委托 `EncodeNack`（`rtx.cpp`），
 * 保证与 G5 的位图实现逐字节一致。
 *
 * ## 步骤
 * step1. 按 body 类型取 count（RC/SC/FMT）与固定字段；
 * step2. 计算总字节数并校验 4 字节对齐、字段上限；
 * step3. 写公共头（V=2、P=0、count、PT、length = size/4 - 1）；
 * step4. 按 RFC 的字段顺序追加，SDES/BYE 的变长部分补 0 对齐。
 *
 * ## 并发/失败语义
 * - 纯函数，无共享状态，任意线程可并发调用；
 * - 分配失败按异常传播；非法输入返回空，不写半成品；
 * - 不变量：返回非空时 `size % 4 == 0` 且 `(length + 1) * 4 == size`。
 */
std::vector<std::uint8_t> EncodeRtcpPacket(const RtcpPacket& packet);

/**
 * @brief 把多个 RTCP 块编码成复合包（RFC 3550 §6.1：块首尾串联）。
 *
 * @param packets [in] 块列表；空列表返回空 vector（空复合包无意义）。
 *
 * @return 复合包字节；任一块编码失败时返回空 vector（不输出部分复合包）。
 *         调用方**必须**检查空返回值。
 *
 * ## 定位
 * 发送路径的复合包唯一拼装入点（典型顺序：SR → SDES(CNAME) → NACK → BYE）。
 * 若这里把失败块静默跳过，接收端会看到「RR 缺失但 SDES 存在」的复合包。
 *
 * ## 并发/失败语义
 * - 纯函数；不修改入参；
 * - 分配失败按异常传播；不变量：返回非空时字节数 = 各块字节数之和。
 */
std::vector<std::uint8_t> EncodeCompound(const std::vector<RtcpPacket>& packets);

/**
 * @brief 把 G5 的 `NackPacket` 封装成一个 RTCP NACK 块（PT=205、FMT=1）。
 *
 * @param sender_ssrc [in] 发出 NACK 的本端 SSRC。
 * @param media_ssrc [in] 请求重传的媒体 SSRC（对端）。
 * @param lost_seqs [in] 丢失序号；允许乱序/重复，由 `EncodeNack` 归一化。
 *
 * @return 单块字节（可直接作为复合包成员）；`lost_seqs` 为空时仍是合法的
 *         12 字节 NACK 块。返回值与 `EncodeNack(NackPacket{...})` 逐字节相同。
 *
 * ## 定位
 * 「NACK 与 RTCP 结合」的唯一入口；不重新实现 BLP。
 *
 * ## 并发/失败语义
 * 纯函数；分配失败按异常传播；不变量：`RtcpPayloadTypeOf(Parse(...)) == 205`。
 */
std::vector<std::uint8_t> EncodeNackRtcp(std::uint32_t sender_ssrc, std::uint32_t media_ssrc,
                                         const std::vector<std::uint16_t>& lost_seqs);

// ---------------------------------------------------------------------------
// 解析
// ---------------------------------------------------------------------------

/**
 * @brief 解析一个 RTCP 块（RFC 3550 §6.1 / §6.4 / §6.5 / §6.6）。
 *
 * @param data [in] 块首字节的借用视图；必须覆盖 `bytes`；可为 nullptr（false）。
 * @param bytes [in] 可读字节数；至少 4，且必须**恰好**容纳 `length` 字段声明的
 *        块长（允许更大，但 `consumed` 只前进块长；复合包由 `ParseCompound` 负责）。
 * @param out [out] 解析结果；失败时**保持原值**，不可为 nullptr。
 * @param consumed [out] 可选。成功时写入 `(length + 1) * 4`（即本块占用的字节数）；
 *        失败时**保持原值**。可为 nullptr。
 *
 * @return
 * - true：`out->body` 已按 PT 填充；未知 PT / 非 FMT=1 的 205 块填入
 *   `RtcpRawPacket`（完整字节），不丢弃；
 * - false：版本 != 2、`length` 越界、padding 非法、SR/RR 报告块数与 `RC`
 *   不一致、SDES chunk/item 截断、BYE reason 越界、NACK 块非法。调用方
 *   **必须**丢弃该包。
 *
 * ## 定位
 * 接收 RTCP 的唯一块解析入口。所有长度检查都在读字段之前完成；若 `RC` 与
 * `length` 不一致时按 `RC` 继续读，会越界读或把下一个块当成报告块，所以这里
 * 要求**严格相等**。
 *
 * ## 步骤
 * step1. 校验最小长度、V=2、`(length+1)*4 <= bytes`；
 * step2. 处理 P=1 的 padding（裁掉包尾 padding 字节，保留 4B 头）；
 * step3. 按 PT 分派：200/201/202/203/205(FMT=1)，其余进 raw；
 * step4. 各分支先做「声明长度 vs 实际长度」的严格校验，再读字段；
 * step5. 成功后写 `out` 与 `consumed`（失败不修改两者）。
 *
 * ## 并发/失败语义
 * - 纯函数、无共享状态，任意线程可并发调用；
 * - noexcept：所有失败通过返回值报告（内部 vector 分配失败会 terminate，
 *   这是 noexcept 的固有代价；输入都来自网络，单块上限 256KB）；
 * - 不变量：返回 true 时 `consumed == (data[2]<<8 | data[3])` 对应的块长，
 *   且 `out` 的 raw 字节（若为 raw）与输入块逐字节相同。
 */
bool ParseRtcpPacket(const std::uint8_t* data, std::size_t bytes, RtcpPacket* out,
                     std::size_t* consumed = nullptr) noexcept;

/**
 * @brief 解析一个 RTCP 复合包：循环解析并校验「每块 length + 总长一致」。
 *
 * @param data [in] 复合包首字节的借用视图；必须覆盖 `bytes`；不可为 nullptr。
 * @param bytes [in] 复合包总字节数；必须 ≥ 4 且是 4 的倍数。
 * @param out [out] 解析出的块列表；成功时**替换**为解析结果，失败时保持原值，
 *        不可为 nullptr。
 *
 * @return
 * - true：每块都通过 `ParseRtcpPacket`，且各块长度之和 == `bytes`；
 * - false：空输入、尾部剩 1–3 字节、某块 `length` 超出剩余、块结构非法。
 *   调用方**必须**整包丢弃（不要使用部分结果）。
 *
 * ## 定位
 * 接收复合包的唯一入口。RTCP 的 `length` 是「本块」而不是「整包」，所以
 * 必须逐块推进；把复合包总长当单块长解析是常见错误（会丢掉后续块或越界）。
 *
 * ## 步骤
 * step1. 校验 `data != nullptr`、`bytes >= 4`、`bytes % 4 == 0`；
 * step2. 循环：剩余 < 4 或首块 `length` 超出剩余 → 失败；
 * step3. 调 `ParseRtcpPacket(剩余, 块长)` 并核对 `consumed == 块长`；
 * step4. 全部消费完才算成功，最后一次性替换 `out`。
 *
 * ## 并发/失败语义
 * - 纯函数；不读时钟、不访问全局状态；
 * - 失败时 `out` 不被修改（内部临时 vector 丢弃）；
 * - 不变量：返回 true 时 `out->size() >= 1`，且 `bytes` 恰好等于各块字节和。
 */
bool ParseCompound(const std::uint8_t* data, std::size_t bytes,
                   std::vector<RtcpPacket>* out);

// ---------------------------------------------------------------------------
// 小工具
// ---------------------------------------------------------------------------

/// @brief 取 NTP 时间戳的中间 32 位（RR 的 LSR 字段，RFC 3550 §6.4.2）。
constexpr std::uint32_t RtcpMiddleNtp(std::uint32_t ntp_seconds,
                                      std::uint32_t ntp_fractions) noexcept {
    return ((ntp_seconds & 0xFFFFU) << 16U) | (ntp_fractions >> 16U);
}

/// @brief 从 SDES chunk 中取第一个 CNAME；没有时返回空串。
std::string_view RtcpSdesCname(const RtcpSdesChunk& chunk) noexcept;

}  // namespace go2cpp::media
