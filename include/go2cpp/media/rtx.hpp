/**
 * @file rtx.hpp
 * @brief RTP 重传的两半：**RFC 4585 Generic NACK** 的编解码 + **RFC 4588 RTX**
 *        的封装/解封装，以及发送端重传缓存 `RtxCache` 与接收端 NACK 生成器
 *        `NackGenerator`。
 *
 * ## 为什么存在
 * `04-rtp-rtcp-nack-fec.md` §4.2 的差距表把「无 RTCP、无 NACK/RTX」列为媒体面
 * 最大的空缺：丢包只能靠 `src/bento/net/fec.cpp` 的整帧 FEC 或可靠通道的整帧
 * 重传，无法按 RTP seq 做选择性重传。本文件只做**媒体面的恢复原语**，不碰
 * `src/bento/` 的 FEC（那里已有 Cauchy-RS，且语义是帧级分片，不是 RTP 包级）。
 *
 * 四个部件与标准的对应关系：
 * - `EncodeNack` / `ParseNack`：RFC 4585 §6.2.1，PT=205（RTPFB）、FMT=1，
 *   FCI 为 `PID + 16 bit BLP`；连续丢失 >17 个时拆多个 FCI；
 * - `MakeRtxPacket` / `EncodeRtxPacket` / `ParseRtxPacket`：RFC 4588 §3/§4，
 *   重传流用独立 SSRC + 独立序号空间，载荷前 2 字节是原始 seq（OSN），
 *   其后是**完整的原始 RTP 包**（含原始 12B 头，不重新打包）；
 * - `RtxCache`：发送端按 seq 保存最近发出的原始包，容量 + 老化双限；
 *   `OnNack(seqs)` 命中时生成 `RtxPacket`（已分配 RTX 序号）；
 * - `NackGenerator`：接收端按 seq 缺口 + 重排窗口产生 NACK，
 *   同一 seq 每 RTT 最多请求一次，重试次数有上限。
 *
 * ## 与 `rtp_packet.hpp`（G1）的关系
 * 原包解析/RTX 内嵌包校验都走 `RtpPacketView::Parse`，**不重复实现 12B 头解析**；
 * RTX 头的编码复用 `EncodeFixedRtpHeader`。本文件只负责「在 RTP 之上套一层」。
 * `rtp_packet.hpp` 是视图（零拷贝），本文件的 `RtxPacket::original` 是**拥有**
 * 的字节串——重传缓存必须延长原包寿命，不能持有发送缓冲的借用视图。
 *
 * ## 边界（如实）
 * - 只做**单个** RTCP NACK 包（复合包解析在 G7 的 `rtcp_packet`，不在本文件）；
 * - 不做 NACK 的发送调度（多久发一次、合并几个 seq 由调用方的 pump 决定），
 *   本文件的 `NackGenerator` 只回答「这一轮该请求哪些 seq」；
 * - 不做 RTX 的 SDP 协商（`a=rtpmap:<pt> rtx/90000` + `a=fmtp:<pt> apt=<orig>`），
 *   那是 G4/signaling 的职责；`RtxCache` 只接受配置好的 RTX SSRC/PT；
 * - 不做加密（SRTP 在本层之外；RTX 的重传包与普通包一样要过 `SrtpSession`）；
 * - `NackGenerator` 不依赖 `TaskQueue`/`Clock`，时间由调用方以毫秒传入，
 *   与 `08-gap-plan.md` G9 的「不引入第二套线程」一致。
 *
 * ## 阅读建议
 * 先看 `NackPacket` + `EncodeNack`（报文格式），再看 `RtxPacket` +
 * `MakeRtxPacket`（封装），最后看 `RtxCache::OnNack` 与
 * `NackGenerator::OnPacket`（两端状态机）。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <unordered_map>
#include <vector>

namespace go2cpp::media {

// ---------------------------------------------------------------------------
// RFC 4585 §6.2.1：Generic NACK
// ---------------------------------------------------------------------------

/// @brief RTCP RTPFB 的 payload type（RFC 4585 §6.2，PT=205）。
inline constexpr std::uint8_t kNackPayloadType = 205;

/// @brief Generic NACK 的 FMT（RFC 4585 §6.2.1，FMT=1）。
inline constexpr std::uint8_t kNackFmt = 1;

/// @brief RTCP 公共头（4B）+ sender SSRC（4B）+ media SSRC（4B）的字节数。
inline constexpr std::size_t kNackHeaderBytes = 12;

/// @brief 一个 FCI 的字节数：PID（2B）+ BLP（2B）。
inline constexpr std::size_t kNackFciBytes = 4;

/// @brief 一个 FCI 能表达的连续序号跨度：PID 本身 + 16 个 BLP 位。
inline constexpr std::size_t kNackFciSeqSpan = 17;

/**
 * @brief 一个 Generic NACK 报文的字段（RFC 4585 §6.2.1）。
 *
 * @details `lost_seqs` 是**展开后**的丢失序号列表：编码时接受任意顺序/重复，
 *          内部排序去重后压成 `PID+BLP`；解析时把 BLP 的 16 位展开回逐项 seq。
 *          回绕（65535 → 0）由 16 位模运算自然处理。
 */
struct NackPacket {
    std::uint32_t sender_ssrc = 0;              ///< 发送该 NACK 的 SSRC（本端）。
    std::uint32_t media_ssrc = 0;               ///< 被请求重传的媒体 SSRC（对端）。
    std::vector<std::uint16_t> lost_seqs;       ///< 丢失的 RTP 序号（可乱序/重复输入）。
};

/**
 * @brief 把一个 NACK 请求编码成 RFC 4585 §6.2.1 的 RTCP 报文。
 *
 * @param nack [in] 字段与丢失序号列表；`lost_seqs` 允许乱序与重复，本函数先排序
 *        去重；空列表编码成「只有 12B 头、0 个 FCI」的合法报文。
 * @param max_fci [in] 最多编码多少个 FCI；`0` 表示不限制。限制生效时只编码
 *        循环顺序下最靠前的若干组，**不**在返回值里报告被截断的 seq——需要精确
 *        知道编码了哪些 seq 的调用方应传 `0` 或自行分组。
 *
 * @return 报文字节；`sender_ssrc`/`media_ssrc` 为 0 或 `lost_seqs` 为空也返回
 *         合法报文（SSRC=0 在测试/占位场景有用）。返回值不含 RTCP 复合包里的
 *         其他块，调用方可直接追加到发送缓冲。
 *
 * ## 定位
 * NACK 的唯一编码入口（`ParseNack` 是唯一解码入口）。若 BLP 位序写反，接收端
 * 会请求错误的 seq → 重传的包对不上缺口 → 丢包持续到 RTT 超时；若 length 字段
 * 少算一个 FCI，对端会把最后一个 FCI 当别的 RTCP 块解析，整包被丢弃。
 *
 * ## 步骤
 * step1. 排序去重，并按 16 位循环顺序旋转（把 65535→0 的连续段拼在一起）；
 * step2. 以 `PID + 16 bit BLP` 贪心分组，跨度超过 16 就开新 FCI；
 * step3. 写 RTCP 公共头（V=2、FMT=1、PT=205、length）与两个 SSRC；
 * step4. 按 `max_fci` 截断后追加 FCI。
 *
 * ## 并发/失败语义
 * - 纯函数，无共享状态，任意线程可并发调用；
 * - 不做 `max_fci` 与 RTCP 64KB 上限以外的合法性检查；分配失败按异常传播；
 * - 不变量：返回报文的 `length` 字段与字节数严格一致（`(length+1)*4 == size`）。
 */
std::vector<std::uint8_t> EncodeNack(const NackPacket& nack, std::size_t max_fci = 0);

/**
 * @brief 解析一个 RFC 4585 §6.2.1 Generic NACK 报文。
 *
 * @param data [in] 报文首字节的借用视图；必须覆盖 `bytes`，调用方持有所有权，
 *        本函数返回后不保留指针。可为 nullptr（返回 false）。
 * @param bytes [in] 报文总长度（字节）；< 12 直接失败。
 * @param out [out] 解析结果；**失败时保持原值**，不可为 nullptr。
 *
 * @return
 * - true：`out->sender_ssrc/media_ssrc` 与展开后的 `lost_seqs` 已写入；
 * - false：非法报文（版本非 2 / PT≠205 / FMT≠1 / 长度字段越界 / FCI 长度不是
 *   4 的倍数）。调用方**必须**丢弃该包，不要按半解析结果重传。
 *
 * ## 定位
 * 接收 RTCP 的**唯一** NACK 解析入口。解析错误会导致请求错误的 seq 或越界读，
 * 所以所有长度检查都在读 FCI 之前完成。
 *
 * ## 步骤
 * step1. 校验最小长度、版本、PT、FMT；
 * step2. 用 length 字段算报文总长并校验 `bytes` 足够、FCI 段 %4==0；
 * step3. 读两个 SSRC；
 * step4. 逐 FCI 展开 PID + BLP 的 16 位（16 位回绕）。
 *
 * ## 并发/失败语义
 * - 纯函数、无共享状态，任意线程可并发调用；
 * - noexcept：所有失败通过返回值报告；
 * - 不变量：返回 true 时每个展开的 seq 都来自报文内的 PID/BLP，不越界读取。
 */
bool ParseNack(const std::uint8_t* data, std::size_t bytes, NackPacket* out) noexcept;

// ---------------------------------------------------------------------------
// RFC 4588 §3/§4：RTX
// ---------------------------------------------------------------------------

/// @brief RTX 载荷前缀 `OSN`（original sequence number）的字节数。
inline constexpr std::size_t kRtxOsnBytes = 2;

/// @brief RTX 包固定 RTP 头的字节数（与普通 RTP 相同）。
inline constexpr std::size_t kRtxHeaderBytes = 12;

/**
 * @brief 一个 RTX 重传包：外层 RTX 头字段 + 原始 RTP 包字节。
 *
 * @details `original` 是**完整**原始 RTP 包（原始 SSRC、原始 seq、原始头扩展、
 *          原始载荷），不是裸载荷。RTX 的语义是「把整个原包塞进重传流」，
 *          接收端按 `osn` 还原后应能直接交给普通 RTP 解析路径。
 */
struct RtxPacket {
    std::uint32_t rtx_ssrc = 0;              ///< 重传流 SSRC（与媒体 SSRC 不同）。
    std::uint16_t rtx_seq = 0;               ///< 重传流自己的序号空间。
    std::uint8_t payload_type = 0;           ///< RTX 的 PT（SDP 里 `rtx/90000` 协商值）。
    bool marker = false;                     ///< 复制原始包的 M 位。
    std::uint16_t osn = 0;                   ///< 原始 seq（原始 RTP 头里的 seq）。
    std::vector<std::uint8_t> original;      ///< 完整原始 RTP 包；空 = 无效/失败。
};

/**
 * @brief 把一个原始 RTP 包包装成 RTX 重传包（RFC 4588 §4）。
 *
 * @param original [in] 完整原始 RTP 包（含 12B 头、扩展、padding）；借用并复制
 *        进返回值。长度为 0 或不是合法 RTP 包时返回 `original` 为空的 `RtxPacket`。
 * @param rtx_ssrc [in] 重传流 SSRC；应与媒体 SSRC 不同，但本函数不校验（由调用方
 *        的 SDP/配置保证）。
 * @param rtx_seq [in] 重传流序号；调用方负责递增/回绕（`RtxCache` 会自动分配）。
 * @param rtx_payload_type [in] RTX 的 payload type（7 bit，取低 7 位）。
 *
 * @return
 * - `original` 非空：`osn` = 原包 seq、`marker` = 原包 M 位，其余字段按入参；
 * - `original` 为空：入参不是合法 RTP 包，调用方**必须**丢弃，不要重传。
 *
 * ## 定位
 * RTX 封装的唯一入口（`EncodeRtxPacket` 负责序列化）。若这里取错 `osn`
 * （例如用了 RTX 自己的 seq），接收端还原出的包会带错序号，重组必然错位。
 *
 * ## 步骤
 * step1. 用 `RtpPacketView::Parse` 校验并取原包 seq/timestamp/marker；
 * step2. 写 `osn` 与 `original`；step3. 填充 RTX 头字段（timestamp 在
 * `EncodeRtxPacket` 里从原包复制，保证同一帧的 RTX 包时间戳一致）。
 *
 * ## 并发/失败语义
 * - 纯函数，只读入参、返回新对象，任意线程可并发调用；
 * - 分配失败按异常传播；
 * - 不变量：返回值的 `original` 与入参逐字节相同（或为空表示失败）。
 */
RtxPacket MakeRtxPacket(const std::vector<std::uint8_t>& original, std::uint32_t rtx_ssrc,
                        std::uint16_t rtx_seq, std::uint8_t rtx_payload_type);

/**
 * @brief 把 `RtxPacket` 序列化成线格式（RFC 4588 §4）：
 *        `12B RTX 头 || 2B OSN || 完整原始 RTP 包`。
 *
 * @param packet [in] 已填充的 RTX 包；`original` 必须是合法 RTP 包，且其内部 seq
 *        必须等于 `packet.osn`（不一致返回空，防止调用方手工填错）。
 *
 * @return 线格式字节；`original` 为空、非法或 OSN 不一致时返回空 vector。
 *         调用方**必须**检查空返回值，不要发送空包。
 *
 * ## 定位
 * RTX 的唯一序列化入口。RTX 头的 timestamp 从原始包复制、SSRC/seq/PT 用外层字段；
 * 若这里把原始头也写一遍，接收端会把两个头拼在一起。
 *
 * ## 并发/失败语义
 * - 纯函数，无共享状态；
 * - 分配失败按异常传播；不变量：返回非空时
 *   `size == 12 + 2 + original.size()` 且 `data[12..13] == osn`。
 */
std::vector<std::uint8_t> EncodeRtxPacket(const RtxPacket& packet);

/**
 * @brief 解析一个 RTX 重传包（RFC 4588 §4）。
 *
 * @param data [in] 包首字节的借用视图；必须覆盖 `bytes`；可为 nullptr（返回 false）。
 * @param bytes [in] 包总长度（字节）。
 * @param out [out] 解析结果；**失败时保持原值**，不可为 nullptr。
 *
 * @return
 * - true：外层 RTX 字段与 `original`（完整原始 RTP 包）已写入；
 * - false：外层不是合法 RTP / 载荷不足 `2+12` 字节 / OSN 与内嵌原包 seq 不一致 /
 *   内嵌原包不是合法 RTP。调用方**必须**丢弃该包，不要按「部分还原」处理。
 *
 * ## 定位
 * RTX 的唯一解封装入口。**不能**跳过「OSN == 内嵌 seq」的一致性校验：
 * 只信 OSN 会让一个损坏的包带着错误序号进入重排缓冲；只信内嵌 seq 则对端
 * 若实现有 bug 也不会被发现。
 *
 * ## 步骤
 * step1. 用 `RtpPacketView::Parse` 解析外层 RTX 头；
 * step2. 取载荷前 2B 为 OSN，剩余为内嵌原包；
 * step3. 解析内嵌原包并校验 seq；step4. 写 `out`（含原包字节副本）。
 *
 * ## 并发/失败语义
 * - 纯函数，无共享状态；
 * - noexcept：所有失败通过返回值报告（内部 vector 分配失败会 terminate，
 *   这是 noexcept 的固有代价；解析路径的输入都来自网络，长度有限）；
 * - 不变量：返回 true 时 `out->original` 是完整原包，`out->osn == 原包 seq`。
 */
bool ParseRtxPacket(const std::uint8_t* data, std::size_t bytes, RtxPacket* out) noexcept;

// ---------------------------------------------------------------------------
// 发送端：重传缓存
// ---------------------------------------------------------------------------

/// @brief `RtxCache` 的配置。
struct RtxCacheConfig {
    /// 最多缓存的包数；`0` 表示不缓存（所有 Store 返回 false）。
    std::size_t capacity = 1024;
    /// 包的存活时间（毫秒）；`0` 表示不老化（只受 capacity 限制）。
    std::uint32_t max_age_ms = 1000;
    /// 重传流 SSRC。
    std::uint32_t rtx_ssrc = 0;
    /// 重传流 PT（7 bit）。
    std::uint8_t rtx_payload_type = 0;
    /// 第一个 RTX 包的序号（之后递增并按 16 位回绕）。
    std::uint16_t first_rtx_seq = 0;
};

/**
 * @brief 发送端的重传历史：按 RTP seq 保存最近发出的原始包，响应 NACK 时生成 RTX。
 *
 * @details 语义是「**环形 + 老化**」：容量满时淘汰最旧的包，超过 `max_age_ms` 的包
 *          在下次 `Store`/`OnNack` 时被清掉。同一 seq 再次 `Store` 会覆盖旧条目并
 *          刷新时间（重发场景），不会占两份容量。
 *
 *          线程约束：**非线程安全**。发送线程写、RTCP 线程读的场景应由调用方
 *          加锁，或把 NACK 回调投递到发送线程（libwebrtc 的做法）。
 */
class RtxCache {
public:
    /// @param config [in] 容量/老化/RTX 流参数；`capacity==0` 合法。
    explicit RtxCache(RtxCacheConfig config = {});

    /**
     * @brief 记录一个刚发出的原始 RTP 包。
     *
     * @param packet [in] 完整原始 RTP 包字节；借用，本函数复制一份。
     * @param bytes [in] 字节数；< 12 或不是合法 RTP 包时返回 false。
     * @param now_ms [in] 当前时间（毫秒，单调时钟）；用于老化。
     * @return true = 已缓存（同 seq 覆盖）；false = 非法包或 capacity==0。
     */
    bool Store(const std::uint8_t* packet, std::size_t bytes, std::uint64_t now_ms);

    /**
     * @brief 响应一次 NACK：为命中的 seq 生成 RTX 包。
     *
     * @param seqs [in] 对端请求重传的 seq 列表；允许乱序/重复，重复只生成一次。
     * @param now_ms [in] 当前时间（毫秒）；命中但已老化的包会被跳过。
     *
     * @return 按输入顺序（去重后）生成的 RTX 包；未命中/过期的 seq 不出现。
     *         每个返回包的 `rtx_seq` 已按配置递增分配（16 位回绕），
     *         `rtx_ssrc`/`payload_type` 来自配置，`osn` 是请求的 seq。
     *
     * ## 定位
     * 发送端「NACK → 重传」的唯一状态转移点。若这里返回了错误的包
     * （seq 对不上或原包已被覆盖），接收端会继续 NACK 直到重试上限。
     *
     * ## 步骤
     * step1. 清掉过期条目；step2. 逐个查表（去重）；step3. 对命中项生成
     * `RtxPacket` 并分配 RTX 序号；step4. 跳过未命中/过期项。
     *
     * ## 并发/失败语义
     * - 非线程安全（见类注释）；调用方负责串行化；
     * - 分配失败按异常传播；不修改未命中的缓存条目；
     * - 不变量：返回的每个包 `osn == 对应请求 seq`，且 `original` 非空。
     */
    std::vector<RtxPacket> OnNack(const std::vector<std::uint16_t>& seqs, std::uint64_t now_ms);

    /**
     * @brief 查询某 seq 是否仍可重传（未老化）。
     * @param seq [in] RTP 序号。
     * @param now_ms [in] 当前时间（毫秒）。
     * @return true = 缓存命中且未过期；false = 未命中或已过期。
     * @note 非线程安全；不清理过期条目（`Store`/`OnNack` 才清理）。
     */
    bool Has(std::uint16_t seq, std::uint64_t now_ms) const noexcept;

    /// @brief 当前缓存条目数（含尚未清理的过期项）；无锁、O(1)。
    std::size_t size() const noexcept;

    /// @brief 配置里的容量上限。
    std::size_t capacity() const noexcept;

    /// @brief 清空全部缓存（不改变 RTX 序号分配器）。
    void Clear() noexcept;

private:
    struct Entry {
        std::uint16_t seq = 0;
        std::vector<std::uint8_t> packet;
        std::uint64_t stored_ms = 0;
    };

    bool Expired(const Entry& entry, std::uint64_t now_ms) const noexcept;
    void PruneExpired(std::uint64_t now_ms);
    void TrimToCapacity();

    RtxCacheConfig config_;
    std::list<Entry> order_;  ///< 头部最旧、尾部最新，容量淘汰用。
    std::unordered_map<std::uint16_t, std::list<Entry>::iterator> index_;
    std::uint16_t next_rtx_seq_ = 0;
};

// ---------------------------------------------------------------------------
// 接收端：NACK 生成
// ---------------------------------------------------------------------------

/// @brief `NackGenerator` 的配置。
struct NackGeneratorConfig {
    /// 重排窗口：迟到包最多能回退多少个 seq 仍被接受（撤销对应 NACK）。
    std::uint16_t reorder_window = 128;
    /// 同一 seq 的最小重问间隔（毫秒）；通常等于 RTT。`0` 表示不限速。
    std::uint32_t rtt_ms = 100;
    /// 同一 seq 的最大请求次数（含首次）；达到后不再请求并从缺失表移除。
    /// `0` 表示不限制次数（仍需满足 `rtt_ms` 间隔）。
    std::uint8_t max_retries = 10;
    /// 缺失表上限；超出时丢弃最旧的缺失项（防止对端长时间静默后内存爆）。
    /// `0` 表示不跟踪缺失（永不产生 NACK，只推进最新序号）。
    std::size_t max_missing = 512;
};

/**
 * @brief 接收端的 NACK 生成器：按 seq 缺口产生请求，并按 RTT 限速。
 *
 * @details 状态机（对应 libwebrtc `DEPRECATED_NackModule` 的
 *          `nack_on_seq_num_passed` + `nack_on_rtt_passed` 两条触发）：
 *          - **新缺口**：收到 seq=N 时，`(最新已收, N)` 之间的所有 seq 立即请求
 *            （后续包已到，说明缺口不是乱序而是丢失）；
 *          - **重问**：同一 seq 距上次请求 ≥ `rtt_ms` 才再次请求，最多
 *            `max_retries` 次；
 *          - **迟到撤销**：`newest - seq <= reorder_window` 的迟到包会从缺失表
 *            移除；超出窗口的迟到包被忽略（NACK 可能已在途，不必撤销）。
 *
 *          线程约束：**非线程安全**，由接收线程独占；时间由调用方传入，不读时钟。
 */
class NackGenerator {
public:
    /// @param config [in] 窗口/限速/重试上限；默认值对应「100ms RTT、10 次」。
    explicit NackGenerator(NackGeneratorConfig config = {});

    /**
     * @brief 登记一个到达的媒体包序号，返回本轮应发送的 NACK seq。
     *
     * @param seq [in] 刚到达的 RTP 包序号（16 位，允许 65535→0 回绕）。
     * @param now_ms [in] 当前时间（毫秒，单调时钟）；首次调用只初始化状态。
     *
     * @return 本轮需要请求的 seq 列表，顺序为「新缺口按扩展序号升序，随后是到期
     *         重问项按缺失表顺序」；空表示无需发送 NACK。列表内无重复。
     *
     * ## 定位
     * 接收端「什么时候 NACK 哪些 seq」的唯一状态转移点。若这里把乱序当丢失，
     * 会产生无谓重传放大带宽；若漏掉真丢包，接收端会一直等到帧超时。
     *
     * ## 步骤
     * step1. 首次包只建立基准；step2. 把 16 位 seq 扩展成 64 位绝对序号；
     * step3. 新缺口加入缺失表并立即请求；step4. 迟到包按窗口撤销；
     * step5. 扫描缺失表，按 RTT 重问并执行重试上限。
     *
     * ## 并发/失败语义
     * - 非线程安全；调用方按接收线程串行调用；
     * - 不分配失败（返回值可能抛异常，缺失表状态已更新）；
     * - 不变量：同一 seq 在 `rtt_ms` 内最多出现在返回值里一次；
     *   返回的每个 seq 在本次调用时都在缺失表中。
     */
    std::vector<std::uint16_t> OnPacket(std::uint16_t seq, std::uint64_t now_ms);

    /// @brief 查询某个 16 位 seq 当前是否在缺失表中（按最新扩展序号解释）。
    bool IsMissing(std::uint16_t seq) const noexcept;

    /// @brief 缺失表条目数（用于测试/统计）。
    std::size_t missing_count() const noexcept;

    /**
     * @brief 撤销某个 seq 的待请求状态（例如 FEC 已恢复、或上层已知不需要重传）。
     * @param seq [in] 16 位序号；按最新扩展序号解释，超出重排窗口的忽略。
     * @note 与 `08-gap-plan.md` G9 的「FEC 已恢复的 seq 跳过」衔接点。
     */
    void Cancel(std::uint16_t seq) noexcept;

    /// @brief 重置全部状态（切换 SSRC/重新同步时调用）。
    void Reset() noexcept;

private:
    struct MissingInfo {
        std::uint64_t last_request_ms = 0;
        std::uint8_t retries = 0;
    };

    /// @brief 把 16 位 seq 映射到相对 `newest_ext_` 最近的 64 位绝对序号。
    std::int64_t Extend(std::uint16_t seq) const noexcept;
    void TrimMissing();

    NackGeneratorConfig config_;
    std::map<std::uint64_t, MissingInfo> missing_;  ///< key = 扩展序号，有序便于淘汰最旧。
    std::uint64_t newest_ext_ = 0;
    bool started_ = false;
};

}  // namespace go2cpp::media
