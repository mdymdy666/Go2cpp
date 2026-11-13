#pragma once

/**
 * @file twcc.hpp
 * @brief RTP 传输层拥塞控制反馈（TWCC / transport-cc）的线格式实现：
 *        头扩展的读写、接收端反馈生成、发送端反馈解析。
 *
 * ## 为什么存在
 * GCC（`bento::BweGcc`）只吃「发送时刻 + 到达时刻」的逐包样本，而本项目的
 * RTP 发送路径此前既不带 transport-wide 序号，也没有标准反馈通道，
 * 因此 GCC 只能停留在单测里（见 `important_docs/webRTC/05-jitter-buffer-pacer.md`
 * §3.4 的「算法齐、未接线」）。本模块补上两端：
 * - **接收端**：从 RTP 头扩展取出 transport-wide 序号，记录每个包的到达时间，
 *   按需把「收到/未收到 + 到达时间差」压缩成 RTCP 反馈；
 * - **发送端**：解析反馈，结合发送历史还原出 `(send_time, arrival_time)` 样本，
 *   交给 `GccCongestionController`（`gcc_controller.hpp`）喂 `BweGcc`。
 *
 * ## 线格式来源（重要，勿混淆）
 * WebRTC 生态里的 "transport-cc" 使用
 * `draft-holmer-rmcat-transport-wide-cc-extensions-01` 的 RTCP 反馈格式
 * （PT=205、FMT=15、`base sequence + status count + reference time + chunks +
 * recv deltas`），头扩展是 `Transport-Wide Congestion Control 00`（2 字节
 * 16-bit 序号）/ `01`（1 字节 8-bit 序号）。**RFC 8888 最终版**定义的是
 * per-SSRC 的 CCFB（同样 PT=205，但 FMT=11，2 字节/包的 metric block），
 * 与 WebRTC 的 TWCC **线格式不同**。本模块按任务书要求的
 * 「run-length + 1B/2B status chunk」实现 draft-holmer 格式（即 WebRTC
 * 实际在用的格式），并在此显式标注差异，避免把两者当成同一个东西。
 *
 * ## 反馈压缩（draft §3）
 * 状态序列按 seq 升序，用两种 chunk 描述：
 * - **Run Length Chunk**（1 字节）：`T=0`、2-bit 状态、13-bit 运行长度
 *   （1–8191），连续同状态 ≥ 8 个时使用；
 * - **Status Vector Chunk**（1 字节头 + 1/2/4 字节符号）：`T=1`、`S` 位选
 *   2-bit 符号（4/8/16 个包）或 1-bit 符号（8/16 个包，仅 0/1 两态）。
 * 接收 delta 用 1 字节（±128 × 250µs = ±32ms）或 2 字节（±8192 × 250µs）
 * 有符号数表示，时间为负说明该包乱序早于前一包到达。
 *
 * ## 线程模型
 * 所有类型都**非线程安全**；一个方向一个实例，由调用方串行喂数据。
 * 模块不读系统时钟：`now_us` / `arrival_time_us` 全部由调用方传入，
 * 因此同样的输入序列在任何机器上产生逐字节相同的反馈。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "go2cpp/media/rtp_packet.hpp"

namespace go2cpp::media {

// ---------------------------------------------------------------------------
// 常量
// ---------------------------------------------------------------------------

/// @brief RTCP 传输层反馈的 payload type（TWCC 与 RFC 8888 CCFB 共用）。
inline constexpr std::uint8_t kTwccRtcpPayloadType = 205;
/// @brief TWCC（draft-holmer）的 FMT 值；RFC 8888 CCFB 用 11，两者不兼容。
inline constexpr std::uint8_t kTwccRtcpFeedbackFormat = 15;
/// @brief RTCP 公共头发字节数（V/P/FMT + PT + length）。
inline constexpr std::size_t kTwccRtcpHeaderBytes = 4;
/// @brief 一个反馈包固定开销：RTCP 头 4 + 双 SSRC 8 + 序号/计数/参考时间 8。
inline constexpr std::size_t kTwccFeedbackHeaderBytes = 20;
/// @brief reference time 的单位：64ms（24-bit 有符号）。
inline constexpr std::int64_t kTwccReferenceTimeUnitUs = 64'000;
/// @brief recv delta 的单位：250µs。
inline constexpr std::int64_t kTwccDeltaUnitUs = 250;
/// @brief 1 字节 delta 能表示的最大/最小值（单位为 250µs）。
inline constexpr std::int32_t kTwccMaxSmallDeltaUnits = 127;
inline constexpr std::int32_t kTwccMinSmallDeltaUnits = -128;
/// @brief Run Length Chunk 的最大运行长度（13 bit）。
inline constexpr std::uint16_t kTwccMaxRunLength = 8191;
/// @brief 连续同状态达到该值才值得用 2 字节 run-length chunk 描述。
inline constexpr std::size_t kTwccRunLengthThreshold = 8;
/// @brief 单次反馈默认最多报告多少个包（400 × 2B delta ≈ 800B，留出 chunk 空间）。
inline constexpr std::uint16_t kTwccDefaultMaxPacketsPerFeedback = 400;
/// @brief 反馈包计数回绕周期（8 bit）。
inline constexpr std::uint8_t kTwccFeedbackCountMask = 0xFF;

// ---------------------------------------------------------------------------
// 头扩展开关
// ---------------------------------------------------------------------------

/// @brief TWCC 头扩展的两种线格式（draft-holmer 的 00 / 01 版本）。
enum class TwccExtensionFormat : std::uint8_t {
    /// @brief `Transport-Wide Congestion Control 00`：2 字节 16-bit 序号。
    kTwoByte = 0,
    /// @brief `Transport-Wide Congestion Control 01`：1 字节 8-bit 序号（0–255 回绕）。
    kOneByte = 1,
};

/// @brief 扩展格式名称（日志用，不返回 nullptr）。
const char* TwccExtensionFormatName(TwccExtensionFormat format) noexcept;

/// @brief 一次头扩展解析的结果。
struct TwccExtension {
    /// @brief transport-wide 序号（one-byte 格式只有低 8 位有效，高 8 位为 0）。
    std::uint16_t transport_sequence = 0;
    /// @brief 实际使用的线格式（按扩展元素长度推断，1 字节 = kOneByte）。
    TwccExtensionFormat format = TwccExtensionFormat::kTwoByte;
    /// @brief 扩展元素的数据字节数（1 或 2）。
    std::uint8_t bytes = 0;
};

/**
 * @brief 在 RTP 包中按扩展 ID 查找 transport-cc 头扩展并读出序号。
 *
 * @param packet [in] RTP 包首字节的借用视图；必须是完整包（含头、扩展、负载），
 *        调用方持有所有权，函数返回后不保留指针。可为 nullptr（返回 false）。
 * @param bytes [in] 包总长（字节）。< 12 或与内部长度字段矛盾时失败。
 * @param extmap_id [in] `a=extmap` 协商出的 transport-cc 扩展 ID；
 *        合法范围 1–255（one-byte 扩展实际可用 1–14，15 是保留终止符）。
 * @param out [out] 解析结果；成功时写入序号与格式，**失败时保持原值**；不可为 nullptr。
 *
 * @return
 * - true：`out->bytes` 为 1 或 2，`out->transport_sequence` 已写入；
 * - false：包不合法 / 没有扩展头 / 找不到该 ID / 扩展元素长度不是 1 或 2。
 *   调用方**必须**把「没有 TWCC 扩展」当作正常情况处理（对端未协商），
 *   而不是协议错误。
 *
 * ## 定位
 * 接收端进入拥塞控制反馈的**唯一**扩展读取入口。读错会导致：序号错位 →
 * 反馈里出现大量假丢包 → GCC 误降速；或把别人的扩展当 TWCC → 反馈对不上
 * 发送历史。
 *
 * ## 步骤
 * step1. `RtpPacketView::Parse` 校验固定头与分段偏移；
 * step2. 按 profile（0xBEDE one-byte / 0x1000 two-byte）遍历元素；
 * step3. 命中 extmap_id 且长度为 1/2 时写结果并返回。
 *
 * ## 并发/失败语义
 * - 纯函数，任意线程可并发调用；不抛异常（noexcept）；
 * - 只读输入，`out` 失败时不被修改。
 */
bool ParseTwccExtension(const std::uint8_t* packet, std::size_t bytes,
                        std::uint8_t extmap_id, TwccExtension* out) noexcept;

/**
 * @brief 给一个 RTP 包写入（或追加）transport-cc 头扩展。
 *
 * @param packet [in,out] 完整 RTP 包（含固定头/CSRC/扩展/负载），**所有权在本函数**：
 *        成功时可能插入字节、移动负载、修改固定头的 X 位与扩展长度字段；
 *        失败时保持原值。不可为 nullptr，不可为空。
 * @param extmap_id [in] 扩展 ID；one-byte profile 要求 1–14，two-byte 要求 1–255。
 * @param transport_sequence [in] 要写入的序号；one-byte 格式只取低 8 位。
 * @param format [in] 线格式（1 字节或 2 字节）。
 * @param error [out] 可选错误说明；非 nullptr 时失败写入可读原因，
 *        成功时清空。调用方**不要**在成功路径依赖其内容。
 *
 * @return
 * - true：扩展已写入；调用方**必须**重新 `RtpPacketView::Parse` 取新的
 *   `payload_offset`（扩展变长会让负载后移）；
 * - false：包不是合法 RTP / 已有未知扩展 profile / one-byte 空间超过 15 words /
 *   extmap_id 越界。调用方**不要**继续按旧偏移发这个包。
 *
 * ## 定位
 * 发送路径给每个 RTP 包盖 transport-wide 序号的**唯一**入口。写错会导致：
 * 序号与发送历史对不上 → 反馈解析全部失配；扩展长度算错 → 负载错位。
 *
 * ## 步骤
 * step1. 解析固定头，定位 CSRC 之后的插入点；
 * step2. 无扩展时构造 `profile+length+元素`，有扩展时复制原数据并追加元素；
 * step3. 元素与扩展区按 4 字节补齐，回填 X 位与 16-bit 字数。
 *
 * ## 并发/失败语义
 * - 非线程安全：调用方必须独占该包缓冲；
 * - 强保证：失败时 `*packet` 逐字节不变；
 * - 不变量：成功后 `packet->size()` 增加 8（无扩展）或 4/8 的整数倍（有扩展）。
 */
bool WriteTwccExtension(std::vector<std::uint8_t>* packet, std::uint8_t extmap_id,
                        std::uint16_t transport_sequence, TwccExtensionFormat format,
                        std::string* error = nullptr);

// ---------------------------------------------------------------------------
// 反馈包
// ---------------------------------------------------------------------------

/// @brief 单个 transport-wide 序号的接收状态（draft §3 的 2-bit 状态码）。
enum class TwccPacketState : std::uint8_t {
    /// @brief 未收到（`00`）；不携带 delta。
    kNotReceived = 0,
    /// @brief 收到，1 字节 delta（`01`）：相对前一包的到达时间在 ±32ms 内。
    kReceivedSmallDelta = 1,
    /// @brief 收到，2 字节 delta（`10`）：大偏移或负偏移（乱序提前到达）。
    kReceivedLargeDelta = 2,
    /// @brief 保留（`11`）；解析时按「收到但无法解释」处理，不产生 delta。
    kReserved = 3,
};

/// @brief 状态码名称（日志用，不返回 nullptr）。
const char* TwccPacketStateName(TwccPacketState state) noexcept;

/// @brief 反馈中一个包的完整状态。
struct TwccPacketStatus {
    /// @brief transport-wide 序号。
    std::uint16_t sequence = 0;
    /// @brief 接收状态。
    TwccPacketState state = TwccPacketState::kNotReceived;
    /// @brief 相对前一包的到达时间差，单位 250µs（有符号；未收到时为 0）。
    std::int32_t delta_units = 0;
    /// @brief 绝对到达时间（与发送端本地时钟同 epoch；未收到为 -1）。
    std::int64_t arrival_time_us = -1;
    /// @brief delta 的线上字节数（1 或 2；未收到为 0）。
    std::uint8_t delta_bytes = 0;
};

/// @brief 解析后的一个 TWCC 反馈包。
struct TwccFeedback {
    std::uint32_t sender_ssrc = 0;             ///< 反馈发送方 SSRC。
    std::uint32_t media_ssrc = 0;              ///< 被反馈的媒体源 SSRC。
    std::uint16_t base_sequence = 0;           ///< 首个被报告包的序号。
    std::uint16_t status_count = 0;            ///< 报告的包数。
    std::int64_t reference_time_us = 0;        ///< 24-bit 参考时间（64ms 单位）展开值。
    std::uint8_t feedback_packet_count = 0;    ///< 反馈包计数（8 bit 回绕）。
    /// @brief 按序号升序的逐包状态；`packets.size() == status_count`（成功解析时）。
    std::vector<TwccPacketStatus> packets;

    /// @brief 成功解析且状态为「收到」的包数。
    std::uint32_t received_count() const noexcept;
    /// @brief 状态为「未收到」的包数。
    std::uint32_t lost_count() const noexcept;
    /// @brief 丢包率 = lost / status_count；status_count 为 0 时返回 0。
    double loss_fraction() const noexcept;
};

/**
 * @brief 解析一个 TWCC RTCP 反馈包（可位于复合包首部，多余字节被忽略）。
 *
 * @param data [in] 包首字节；借用，返回后不保留。可为 nullptr（返回 false）。
 * @param bytes [in] 可读字节数；必须 ≥ RTCP length 字段指示的长度。
 * @param out [out] 解析结果；成功时 `packets` 被覆盖为 status_count 个条目，
 *        **失败时保持原值**（实现用局部变量最后交换）。不可为 nullptr。
 * @param error [out] 可选错误说明；失败时写入原因。
 *
 * @return
 * - true：`base_sequence/status_count/reference_time_us/packets` 全部有效，
 *   每个 `packets[i].arrival_time_us` 已展开成本地 epoch 的微秒；
 * - false：不是 TWCC（PT/FMT/版本不符）/ length 与缓冲区矛盾 / chunk 或
 *   delta 越界。调用方**必须**丢弃该反馈，不要用半解析状态。
 *
 * ## 定位
 * 发送端把「RTCP 字节」变成「GCC 样本」的唯一入口。解析错会导致：
 * 到达时间整体偏移（参考时间算错）→ GCC 把稳定链路误判为排队；
 * 或 delta 越界读 → 崩溃。
 *
 * ## 步骤
 * step1. 校验 RTCP 头（V=2、PT=205、FMT=15）与 length；
 * step2. 读 base/count/reference/fb_count，参考时间做 24-bit 符号扩展；
 * step3. 逐个 chunk 展开 2-bit 状态，直到集齐 `status_count` 个；
 * step4. chunk 区按 4 字节对齐后逐包读 1/2 字节 delta 并累加出绝对到达时间。
 *
 * ## 并发/失败语义
 * - 纯函数（只写 `*out` 与 `*error`），任意线程可并发调用；
 * - 解析过程中不分配「按包数放大」的临时缓冲以外的资源；
 * - 不变量：返回 true 时 `out->packets.size() == out->status_count`。
 */
bool ParseTwccFeedback(const std::uint8_t* data, std::size_t bytes, TwccFeedback* out,
                       std::string* error = nullptr);

// ---------------------------------------------------------------------------
// 接收端：反馈生成
// ---------------------------------------------------------------------------

/// @brief 反馈生成配置。
struct TwccFeedbackBuilderConfig {
    /// @brief 单个反馈最多报告多少包（防止反馈超过路径 MTU）；0 归一化为默认值。
    std::uint16_t max_packets_per_feedback = kTwccDefaultMaxPacketsPerFeedback;
};

/// @brief 反馈生成器的可观测统计（测试与日志用）。
struct TwccFeedbackBuilderStats {
    std::uint64_t feedbacks = 0;              ///< 成功生成的反馈包数。
    std::uint64_t packets_reported = 0;       ///< 累计报告包数。
    std::uint64_t received = 0;               ///< 累计「收到」包数。
    std::uint64_t lost = 0;                   ///< 累计「未收到」包数。
    std::uint64_t runlength_chunks = 0;       ///< 累计 run-length chunk 数。
    std::uint64_t status_vector_chunks = 0;   ///< 累计 status-vector chunk 数。
    std::uint64_t accepted_packets = 0;       ///< 接受的到达记录数。
    std::uint64_t duplicate_packets = 0;      ///< 首包之后重复到达、被忽略的记录数。
    std::uint64_t late_packets = 0;           ///< 已报告过区间之后才到达、无法再报告的记录数。
};

/**
 * @brief 接收端反馈生成器：记录到达时间 → 压缩成 RTCP TWCC 反馈。
 *
 * @details 生命周期：
 * ```
 *   OnPacket(seq, arrival_us) × N        // 乱序/重复都安全
 *        │
 *        ▼
 *   Build(&bytes)                        // 报告 [base, base+count)
 *        │  base 前移，未收到的包状态为 lost
 *        ▼
 *   ...下一批
 * ```
 * 报告区间只推进到「已收到的最大序号」，因此不会把仍在途中的包误报为丢失；
 * 长期丢包时每次 Build 至少报告 1 个包，保证 base 不会卡死。
 */
class TwccFeedbackBuilder final {
   public:
    explicit TwccFeedbackBuilder(const TwccFeedbackBuilderConfig& config = TwccFeedbackBuilderConfig());

    /// @brief 设置反馈包与媒体源的 SSRC（0 合法，仅测试/单 SSRC 场景）。
    void SetSsrc(std::uint32_t sender_ssrc, std::uint32_t media_ssrc) noexcept;
    /// @brief 显式指定首个报告的序号（默认由第一个到达包决定）。
    void SetBaseSequence(std::uint16_t base_sequence) noexcept;
    /// @brief 清空待报告队列与统计，保留 SSRC 配置。
    void Reset();

    /**
     * @brief 记录一个包的到达。
     *
     * @param sequence [in] transport-wide 序号（16-bit 回绕由实现处理）。
     * @param arrival_time_us [in] 到达时刻（微秒，本地单调时钟，必须 ≥ 0）。
     *
     * @return
     * - true：首次记录（或已回绕到未来区间）；
     * - false：重复包（保留首次到达时间，draft §3 要求）或迟到包
     *   （该序号所在的报告区间已经发出，无法再补报）。
     *
     * ## 并发/失败语义
     * - 非线程安全，调用方串行；
     * - 不变量：返回 true 后 `pending_packets()` 至少加 1。
     */
    bool OnPacket(std::uint16_t sequence, std::int64_t arrival_time_us);

    /**
     * @brief 生成下一个反馈包。
     *
     * @param out [out,not-null] 输出缓冲；成功时被覆盖为完整 RTCP 包（含 4 字节
     *        对齐 padding）。失败/无内容时清空。
     *
     * @return
     * - true：`out` 中是一个可发送的 TWCC 反馈；base 已前移，`feedback_packet_count` 加 1；
     * - false：没有可报告的内容（无待报告包）。调用方**不要**发送空包。
     *
     * ## 定位
     * 接收端唯一出反馈的地方。报告区间一旦前移，迟到的包只能丢弃（计入
     * `late_packets`）；这是 draft 允许的行为，避免了无限等待。
     *
     * ## 步骤
     * step1. 确定报告区间 [base, base+count)：count 取「已收到的最大相对序号 + 1」
     *        与配置上限的较小值；
     * step2. 逐包确定状态：有到达记录 → 按 delta 大小选 1/2 字节，否则 lost；
     * step3. 参考时间取首个收到包的 64ms 下界，逐包算 delta；
     * step4. 状态序列压缩成 run-length / status-vector chunk 并 4 字节对齐；
     * step5. 追加 delta 字节，整个 RTCP 包补齐到 4 字节。
     *
     * ## 并发/失败语义
     * - 非线程安全；失败后状态不变（`out` 被清空，base 不前移）；
     * - 不变量：成功时 `out->size() % 4 == 0` 且 length 字段与大小一致。
     */
    bool Build(std::vector<std::uint8_t>* out);

    /// @brief 待报告的包数。
    std::size_t pending_packets() const noexcept {
        return m_pending.size();
    }
    /// @brief 下一个反馈的起始序号。
    std::uint16_t next_sequence() const noexcept {
        return m_base;
    }
    /// @brief 统计快照。
    const TwccFeedbackBuilderStats& stats() const noexcept {
        return m_stats;
    }

   private:
    TwccFeedbackBuilderConfig m_config;
    std::uint32_t m_sender_ssrc = 0;
    std::uint32_t m_media_ssrc = 0;
    std::uint16_t m_base = 0;
    bool m_has_base = false;
    std::uint8_t m_feedback_count = 0;
    /// 相对 base 的有符号序号 → 首次到达时间；用相对值避免 65535→0 的排序回绕。
    std::map<std::int32_t, std::int64_t> m_pending;
    TwccFeedbackBuilderStats m_stats;
};

// ---------------------------------------------------------------------------
// 发送端：发送历史与样本还原
// ---------------------------------------------------------------------------

/// @brief 发送端为一个 RTP 包保存的记录。
struct TwccSendRecord {
    std::uint16_t sequence = 0;      ///< transport-wide 序号。
    std::int64_t send_time_us = 0;   ///< 发送时刻（微秒，本地单调时钟）。
    std::uint32_t size_bytes = 0;    ///< 线上字节数。
};

/// @brief 反馈还原出的一个 `(发送, 到达)` 样本。
struct TwccPacketSample {
    std::uint16_t sequence = 0;      ///< transport-wide 序号。
    std::int64_t send_time_us = 0;   ///< 发送时刻。
    std::int64_t arrival_time_us = 0;  ///< 到达时刻。
    std::uint32_t size_bytes = 0;    ///< 线上字节数（来自发送历史）。
};

/// @brief 发送历史的可观测统计。
struct TwccSendHistoryStats {
    std::uint64_t recorded = 0;       ///< 记录过的发送数。
    std::uint64_t evicted = 0;        ///< 因容量/回绕淘汰的记录数。
    std::uint64_t resolved = 0;       ///< 成功还原的样本数。
    std::uint64_t missing = 0;        ///< 反馈里有、历史里没有（超出窗口）的包数。
};

/// @brief 发送端发送历史：把反馈里的序号还原成 `(send_time, arrival_time)`。
/// @details 容量必须覆盖「最长反馈延迟 × 发送速率」；默认 4096 个包，足以覆盖
///          200ms × 1600 包/s 的公网场景。序号 16-bit 回绕时旧记录会被新记录
///          覆盖（由容量淘汰保证不会残留过旧条目）。
class TwccSendHistory final {
   public:
    explicit TwccSendHistory(std::size_t capacity = 4096);

    /// @brief 记录一次发送；容量满时淘汰最旧记录。
    void OnSent(std::uint16_t sequence, std::int64_t send_time_us, std::size_t size_bytes);
    /// @brief 清空历史（连接重建）。
    void Clear();

    /**
     * @brief 用反馈还原逐包样本（按反馈中的序号升序）。
     *
     * @param feedback [in] 已解析的反馈；只读。
     * @param out [out,not-null] 覆盖为还原出的样本；没有可还原的包时为空。
     *
     * @return
     * - true：反馈有效（即使 `out` 为空也返回 true）；
     * - false：`feedback.packets.size() != status_count`（半解析的反馈）。
     *
     * ## 并发/失败语义
     * - 非线程安全；
     * - 历史里找不到的「收到」包计入 `missing` 并跳过（调用方据此告警）；
     * - 不变量：`out` 中每个样本的 `send_time_us <= arrival_time_us` 不保证
     *   （时钟域不同），时钟校验由 `GccCongestionController` 负责。
     */
    bool Resolve(const TwccFeedback& feedback, std::vector<TwccPacketSample>* out);

    /// @brief 当前记录数。
    std::size_t size() const noexcept {
        return m_order.size();
    }
    /// @brief 统计快照。
    const TwccSendHistoryStats& stats() const noexcept {
        return m_stats;
    }

   private:
    std::size_t m_capacity;
    std::deque<TwccSendRecord> m_order;
    std::unordered_map<std::uint16_t, TwccSendRecord> m_by_sequence;
    TwccSendHistoryStats m_stats;
};

}  // namespace go2cpp::media
