#pragma once

/**
 * @file transport.hpp
 * @brief 传输层：Bento VideoChannel（1200B 分片 + 4 路重组）+ UDP 回环，
 *        以及 RTP/RTCP 传输（G7 payload type 分流 + G13 帧级 jitter）。
 * @details 复用（不修改）`go2cpp::bento::VideoChannel`：
 *
 *          - 发送侧 `SendFrame(frame_id, key, data, bytes)` 把一段字节拆成
 *            `<=1200B` 的 VIDEO 分片，每个分片是完整的 16B 帧头 + 8B 视频子头 +
 *            数据，可直接 `sendto`；
 *          - 接收侧 `OnFrame(header, payload, bytes)` 做乱序重组、旧帧丢弃
 *            （DropStale）、缺片超时清理（1s）；
 *          - 单帧上限 256 片 ≈ 300KB，足够 640x480 BGRA（1.2MB）以外的路径；
 *            实际 BGRA 640x480 超过上限，这也是「默认走 I420/差分」的原因之一。
 *
 *          UDP 端点用 POSIX socket（AF_INET/SOCK_DGRAM），绑定 127.0.0.1:0 由
 *          内核分配端口，`Recv` 用 `poll` 实现带超时的非阻塞读，便于单线程
 *          pump 事件循环（不引入线程，测试可复现）。
 *
 *          `InProcessVideoLink` 是同一套分片逻辑的进程内直连版本：不经过 socket，
 *          用于隔离「编解码正确性」与「UDP 丢包」两类问题（单测更快更稳）。
 *
 *          `UdpRtpTransport` 是 WebRTC 风格的 RTP/RTCP 收发路径（RTCP mux，
 *          RFC 5761）：收包按第二个字节的 payload type 分流（192–223 为 RTCP），
 *          RTP 包进入 `FrameJitterBuffer` 组完整帧后交付，RTCP 复合包交给
 *          `RttEstimator`/`RtxCache`；缺包用 `NackScheduler`（内含 G5
 *          `NackGenerator`）生成 NACK，收到 NACK 用 `RtxCache` 重传。
 *          明文/密文两种模式共用同一分流路径：密文由调用方通过
 *          `RtpDecryptFn`/`RtpProtectFn` 完成 SRTP/SRTCP 包保护。
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "go2cpp/bento/net/channel.hpp"
#include "go2cpp/media/jitter_buffer.hpp"   // FrameJitterConfig / FrameJitterStats（G13）
#include "go2cpp/media/rtcp_scheduler.hpp"  // NackSchedulerConfig / RttEstimator（G7）
#include "go2cpp/media/rtp_packet.hpp"      // RtpPacketView（RTP 包视图）
#include "go2cpp/platform/net_types.hpp"    // SocketHandle / IsValidSocket / kInvalidSocket

namespace go2cpp::media {

/// @brief UDP 端点（IPv4 回环）。
class UdpEndpoint {
   public:
    UdpEndpoint() = default;
    ~UdpEndpoint();

    UdpEndpoint(const UdpEndpoint&) = delete;
    UdpEndpoint& operator=(const UdpEndpoint&) = delete;

    /// @brief 绑定 127.0.0.1:0（内核分配端口）。
    bool Open(std::string* error);

    /// @brief 记录对端端口（不调用 connect，保留收任意源的能力）。
    void SetPeerPort(std::uint16_t port) noexcept {
        m_peer_port = port;
    }

    /// @brief 已绑定端口；未打开返回 0。
    std::uint16_t port() const noexcept {
        return m_port;
    }

    /// @brief 发送一个数据报给对端。
    bool Send(const std::uint8_t* data, std::size_t bytes) noexcept;

    /// @brief 带超时收一个数据报。
    /// @param timeout_ms <=0 表示立即返回（非阻塞）。
    /// @return 收到返回字节数；0 表示超时；<0 表示错误。
    int Recv(std::uint8_t* buffer, std::size_t capacity, int timeout_ms) noexcept;

    /// @brief 关闭 socket。
    void Close() noexcept;

    /// @brief socket 是否已打开。
    /// @note Windows 的 `INVALID_SOCKET` 是 `~0`（无符号），不能用 `m_fd >= 0` 判断。
    bool opened() const noexcept {
        return IsValidSocket(m_fd);
    }

   private:
    /// @brief 原生 socket 句柄；Windows 的 `SOCKET` 是 64 位，不能窄化成 `int`。
    SocketHandle m_fd = kInvalidSocket;
    std::uint16_t m_port = 0;
    std::uint16_t m_peer_port = 0;
};

/// @brief 帧交付回调：frame_id、是否关键帧、重组后的完整帧字节。
using FrameDeliverFn =
    std::function<void(std::uint32_t frame_id, bool key, const std::uint8_t* data, std::size_t bytes)>;

/// @brief 基于 UDP 的视频发送端。
class UdpVideoSender {
   public:
    UdpVideoSender();
    ~UdpVideoSender();

    UdpVideoSender(const UdpVideoSender&) = delete;
    UdpVideoSender& operator=(const UdpVideoSender&) = delete;

    /// @brief 打开本地 socket 并指向 `peer_port`。
    bool Open(std::uint16_t peer_port, std::string* error);

    /// @brief 本端端口。
    std::uint16_t local_port() const noexcept;

    /// @brief 分片发送一帧（`<=300KB`）。
    bool SendFrame(std::uint32_t frame_id, bool key, const std::uint8_t* data, std::size_t bytes);

    /// @brief VideoChannel 统计。
    const go2cpp::bento::VideoChannel::Stats& stats() const noexcept;

    /// @brief 最近一次 sendto 的失败次数。
    std::uint64_t send_failures() const noexcept;

   private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

/// @brief 基于 UDP 的视频接收端。
class UdpVideoReceiver {
   public:
    explicit UdpVideoReceiver(FrameDeliverFn deliver);
    ~UdpVideoReceiver();

    UdpVideoReceiver(const UdpVideoReceiver&) = delete;
    UdpVideoReceiver& operator=(const UdpVideoReceiver&) = delete;

    /// @brief 绑定本地端口。
    bool Open(std::string* error);

    /// @brief 本地端口。
    std::uint16_t local_port() const noexcept;

    /// @brief 收包并驱动重组，直到超时或处理完 `max_packets` 个数据报。
    /// @return 交付的完整帧数。
    int Pump(int timeout_ms, int max_packets);

    /// @brief 清理超时重组项（应周期性调用）。
    void OnTimer(std::uint64_t now_ms);

    /// @brief VideoChannel 统计。
    const go2cpp::bento::VideoChannel::Stats& stats() const noexcept;

    /// @brief 收到的 UDP 数据报数。
    std::uint64_t datagrams() const noexcept {
        return m_datagrams;
    }

    /// @brief 解析失败（非 Bento 帧/版本不符）的数据报数。
    std::uint64_t malformed() const noexcept {
        return m_malformed;
    }

   private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    FrameDeliverFn m_deliver;
    std::uint64_t m_datagrams = 0;
    std::uint64_t m_malformed = 0;
};

/// @brief 进程内直连链路（同一套分片/重组，不走 socket）。
class InProcessVideoLink {
   public:
    InProcessVideoLink();
    ~InProcessVideoLink();

    InProcessVideoLink(const InProcessVideoLink&) = delete;
    InProcessVideoLink& operator=(const InProcessVideoLink&) = delete;

    /// @brief 发送一帧。
    bool SendFrame(std::uint32_t frame_id, bool key, const std::uint8_t* data, std::size_t bytes);

    /// @brief 把「已发送但未投递」的分片全部注入接收端（默认不丢包）。
    void Flush();

    /// @brief 模拟丢包：跳过第 `drop_every` 个分片（0/1 表示不丢）。
    void SetDropEvery(std::uint32_t drop_every) noexcept;

    /// @brief 设置交付回调。
    void SetDeliver(FrameDeliverFn deliver);

    /// @brief 发送端统计。
    const go2cpp::bento::VideoChannel::Stats& send_stats() const noexcept;

    /// @brief 接收端统计。
    const go2cpp::bento::VideoChannel::Stats& recv_stats() const noexcept;

    /// @brief 已交付帧数。
    std::uint64_t delivered() const noexcept {
        return m_delivered;
    }

    /// @brief 接收端超时清理（驱动缺片丢弃）。
    void OnTimer(std::uint64_t now_ms);

   private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    std::uint64_t m_delivered = 0;
};

// ===========================================================================
// RTP/RTCP 传输（G7 PT 分流 + G13 帧级 jitter）
// ===========================================================================

/// @brief 一个完整 RTP 帧的交付事件（帧级 jitter 路径）。
/// @warning `data` 指向 `FrameJitterBuffer` 的内部拼装区，只在**本次回调期间**
///          有效；回调返回后下一次 Push/Pop/Reset 会覆盖它。需要保存时由调用方拷贝。
struct RtpFrameEvent {
    std::uint32_t ssrc = 0;            ///< 媒体 SSRC（来自 `RtpTransportConfig::remote_ssrc`）。
    std::uint32_t rtp_timestamp = 0;   ///< 该帧共享的 RTP 时间戳。
    std::int64_t capture_ns = 0;       ///< 采集时刻；未知时为帧首包到达时刻。
    std::int64_t render_time_ns = 0;   ///< `capture_ns + 目标延迟`。
    std::int64_t complete_ns = 0;      ///< 帧收齐时刻（marker + 无空洞）。
    const std::uint8_t* data = nullptr;  ///< 拼装后的整帧负载（回调期间有效）。
    std::size_t bytes = 0;               ///< 整帧字节数。
    std::uint16_t first_seq = 0;         ///< 帧首包序号。
    std::uint16_t last_seq = 0;          ///< 帧末包（marker）序号。
    std::uint16_t packets = 0;           ///< 本帧已收包数。
    bool keyframe = false;               ///< 关键帧（由 jitter 缓冲的参考链字段透传）。
    bool incomplete = false;             ///< true = 缺包超时后按策略交付的不完整帧。
    bool decodable = false;              ///< 参考链是否满足。
    bool is_reference = true;            ///< 是否被后续帧参考。
};

/// @brief 一个 RTP 包的交付事件（旧按包路径，`SetFrameJitterEnabled(false)`）。
/// @warning `payload` 在回调期间有效，回调返回后可能被下一次收包覆盖。
struct RtpPacketEvent {
    RtpPacketView header;              ///< 已解析的 RTP 头（含 CSRC/扩展偏移）。
    const std::uint8_t* payload = nullptr;  ///< 负载起始（已扣除 padding）。
    std::size_t payload_bytes = 0;          ///< 负载字节数。
    std::int64_t arrival_ns = 0;            ///< 到达时刻（调用方时钟，纳秒）。
    bool retransmission = false;            ///< true = 由 RTX 包还原出的原始包。
};

/// @brief 完整帧交付回调（帧级 jitter 路径）。
using RtpFrameDeliverFn = std::function<void(const RtpFrameEvent&)>;

/// @brief 单包交付回调（旧按包路径）。
using RtpPacketDeliverFn = std::function<void(const RtpPacketEvent&)>;

/**
 * @brief 密文模式的解保护回调：调用方用 `SrtpSession`/`SrtcpSession` 解密。
 *
 * @param data [in] 收到的原始数据报（SRTP 或 SRTCP）；借用，回调期间有效。
 * @param bytes [in] 数据报字节数；至少 2（payload type 已由 transport 分流）。
 * @param is_rtcp [in] true = 该数据报已按 PT 192–223 判定为 RTCP（SRTCP 路径）。
 * @param plaintext [out] 成功时写入**明文** RTP/RTCP 包；失败时保持原值。
 * @return true = 解密/认证成功；false = 丢弃该包（计入 `decrypt_failures`）。
 *
 * ## 定位
 * 密文模式唯一入口。PT 分流发生在解密**之前**（SRTP/SRTCP 头按 RFC 保持明文），
 * 因此加密与否走同一条分流路径；SRTCP 由调用方在回调里解密后交回，transport
 * 只消费明文。
 *
 * ## 并发/失败语义
 * 单线程调用（与 `Pump`/`PushDatagram` 同一线程）；回调抛异常时按接收错误处理，
 * 不破坏已交付状态。
 */
using RtpDecryptFn = std::function<bool(const std::uint8_t* data, std::size_t bytes, bool is_rtcp,
                                        std::vector<std::uint8_t>* plaintext)>;

/**
 * @brief 密文模式的保护回调：调用方用 `SrtpSession`/`SrtcpSession` 加密。
 *
 * @param data [in] 待发送的明文 RTP/RTCP/RTX 包；借用。
 * @param bytes [in] 字节数。
 * @param is_rtcp [in] true = RTCP 复合包（SRTCP）；false = RTP/RTX（SRTP）。
 * @param protected_packet [out] 成功时写入密文；空/失败时计入 `protect_failures`。
 * @return true = 保护成功并且非空；false = 不发送该包。
 */
using RtpProtectFn = std::function<bool(const std::uint8_t* data, std::size_t bytes, bool is_rtcp,
                                        std::vector<std::uint8_t>* protected_packet)>;

/// @brief 可注入时钟：`now_ns` 用于 jitter/NACK（单调），`now_ntp` 用于 RTCP RTT。
/// @details 为空时分别使用 `steady_clock` 与 `system_clock`（NTP 纪元）；
///          测试注入固定时钟即可让 render_time/RTT 完全确定。
struct RtpTransportClock {
    std::function<std::int64_t()> now_ns;  ///< 单调纳秒；空 = steady_clock。
    std::function<void(std::uint32_t*, std::uint32_t*)> now_ntp;  ///< 墙钟 NTP；空 = system_clock。
};

/// @brief `UdpRtpTransport` 的配置。
struct RtpTransportConfig {
    /// @brief 本端 SSRC（NACK 的 sender_ssrc、发送的 SR/RTX 使用）。
    std::uint32_t local_ssrc = 0;
    /// @brief 对端媒体 SSRC（NACK 的 media_ssrc）。仅支持单 SSRC 流。
    std::uint32_t remote_ssrc = 0;
    /// @brief RTX 流 SSRC（RFC 4588）；`rtx_payload_type == 0` 时不启用 RTX。
    std::uint32_t rtx_ssrc = 0;
    /// @brief 发送 RTP 包使用的媒体 payload type（7 bit，通常 96–127）。
    std::uint8_t media_payload_type = 96;
    /// @brief RTX 的 payload type（SDP `apt=` 协商值）；0 = 未协商，不识别 RTX。
    std::uint8_t rtx_payload_type = 0;
    /// @brief `RtxCache` 容量（包数）；0 = 不缓存（收到 NACK 也不重传）。
    std::size_t rtx_capacity = 1024;
    /// @brief `RtxCache` 老化时间（毫秒）；0 = 不老化。
    std::uint32_t rtx_max_age_ms = 1000;
    /// @brief RTX 序号空间起点。
    std::uint16_t first_rtx_seq = 0;

    /// @brief 默认开启帧级 jitter（G13）；false = 保留旧按包交付路径。
    bool frame_jitter_enabled = true;
    /// @brief 收到 RTP 缺口时是否发送 RTCP NACK（G5 `NackGenerator`）。
    bool nack_enabled = true;
    /// @brief 收到 RTCP NACK 时是否用 `RtxCache` 重传。
    bool rtx_enabled = true;

    /// @brief 帧级 jitter 配置（容量/目标延迟/缺包等待等）。
    FrameJitterConfig jitter;
    /// @brief NACK 调度配置（RTT/重排窗口/重试上限）。
    NackSchedulerConfig nack;
    /// @brief 尚无 RTT 样本时 `RttEstimator` 返回的默认值（毫秒）。
    std::uint32_t initial_rtt_ms = 100;
};

/// @brief `UdpRtpTransport` 的可观测统计快照（拷贝，非热路径）。
struct RtpTransportStats {
    std::uint64_t datagrams = 0;         ///< 收到的 UDP 数据报数（含非法）。
    std::uint64_t rtp_packets = 0;       ///< 解密后合法的 RTP 包数（含 RTX 外层）。
    std::uint64_t rtcp_datagrams = 0;    ///< 判定为 RTCP 的数据报数。
    std::uint64_t rtcp_blocks = 0;       ///< 复合包里解析出的 RTCP 块数。
    std::uint64_t malformed = 0;         ///< 长度/版本/结构非法的数据报数。
    std::uint64_t decrypt_failures = 0;  ///< 解保护回调失败的数据报数。
    std::uint64_t protect_failures = 0;  ///< 发送前保护失败的数据报数。
    std::uint64_t sender_reports = 0;    ///< 收到的 SR 块数。
    std::uint64_t receiver_reports = 0;  ///< 收到的 RR 块数。
    std::uint64_t nack_received = 0;     ///< 收到的 NACK 块数。
    std::uint64_t nack_sent = 0;         ///< 发出的 NACK 复合包数。
    std::uint64_t rtx_sent = 0;          ///< 发出的 RTX 包数。
    std::uint64_t rtx_received = 0;      ///< 收到的 RTX 包数。
    std::uint64_t frames_delivered = 0;  ///< 帧级路径交付的完整/不完整帧数。
    std::uint64_t packets_delivered = 0; ///< 旧按包路径交付的包数。
    std::uint64_t frame_drops = 0;       ///< jitter 缓冲丢弃的帧数（缺包/迟到）。
    std::uint64_t frame_buffered = 0;    ///< 首帧锚定期间**累计**暂存的包数。
    std::uint64_t rtt_samples = 0;       ///< 被 `RttEstimator` 接受的有效样本数。
    std::uint64_t pending_packets = 0;   ///< 当前首帧锚定缓冲里的包数。
    FrameJitterStats jitter;             ///< `FrameJitterBuffer` 原始统计快照。
};

/**
 * @brief RTP/RTCP 传输（UDP + RTCP mux）：PT 分流、帧级 jitter、NACK/RTX。
 *
 * @details
 * ## 收包分流（G7）
 * 每收到一个 UDP 数据报，只看**第二个字节的原始值**（RTP 的 M 位与 RTCP 的
 * PT 不重叠）：
 * - `192–223` → RTCP：`ParseCompound` 逐块解析；SR/RR 的报告块交给
 *   `RttEstimator`（LSR/DLSR 算 RTT 并驱动 `NackScheduler`），NACK 块交给
 *   `RtxCache::OnNack` 触发重传；SDES/BYE/未知块只计数。
 * - 其余 → RTP：`RtpPacketView` 解析；PT 等于 `rtx_payload_type` 时先
 *   `ParseRtxPacket` 还原原始包，再走普通 RTP 路径。
 *
 * ## 帧级 jitter（G13）
 * 默认把（解密后的）RTP 负载 Push 进 `FrameJitterBuffer`，收齐整帧后经
 * `RtpFrameDeliverFn` 交付；`SetFrameJitterEnabled(false)` 退回逐包交付
 * （`RtpPacketDeliverFn`），行为与 G13 之前一致。
 *
 * 首帧没有「上一帧 marker + 1」可依据，因此先暂存到**首个 marker 出现**并再
 * 等 20ms 重排窗口，然后按 seq 升序 Push、把最小 seq 标为首包（假设流从帧边界
 * 开始）；之后直接用 `seq == 上一 marker + 1` 推断首包，缺首包的帧不会被误判为
 * 完整帧。配置了 `remote_ssrc`/`local_ssrc` 时，入站 RTP、NACK 与报告块按 SSRC
 * 过滤（0 = 不校验）。
 *
 * ## 缺包恢复
 * 每个到达的 RTP seq 都喂给 `NackScheduler::OnPacket`（内含 G5
 * `NackGenerator` 的 per-seq 限速），返回的缺口编码成 RTCP NACK 复合包发出；
 * 收到对端 NACK 时用 `RtxCache::OnNack` 生成 RTX 包并发送。
 *
 * ## 明文/密文
 * 分流在解密前完成（SRTP/SRTCP 头保持明文），密文模式由调用方安装
 * `SetDecryptor`（SRTP/SRTCP 解密）与 `SetProtector`（发送加密）；未安装时
 * 视为明文，路径完全一致。
 *
 * ## 线程模型
 * 单线程（与 `UdpEndpoint`/`FrameJitterBuffer` 一致）：`Pump`/`PushDatagram`/
 * `OnTimer` 不得并发调用；不引入后台线程，时间由 pump tick 或注入时钟提供。
 */
class UdpRtpTransport {
   public:
    /**
     * @brief 构造。
     * @param config [in] SSRC/PT/RTX/jitter/NACK 配置；按值复制。
     * @param on_frame [in] 完整帧交付回调；为空时仍会统计但丢弃帧内容。
     * @param on_packet [in] 旧按包路径回调；`frame_jitter_enabled == false` 时使用。
     */
    UdpRtpTransport(RtpTransportConfig config, RtpFrameDeliverFn on_frame,
                    RtpPacketDeliverFn on_packet = {});
    ~UdpRtpTransport();

    UdpRtpTransport(const UdpRtpTransport&) = delete;
    UdpRtpTransport& operator=(const UdpRtpTransport&) = delete;

    /// @brief 绑定本地 UDP 端口（127.0.0.1:0）。
    bool Open(std::string* error);
    /// @brief 关闭 socket（不重置 jitter/NACK 状态）。
    void Close() noexcept;
    /// @brief socket 是否已打开。
    bool opened() const noexcept;
    /// @brief 本地端口；未打开返回 0。
    std::uint16_t local_port() const noexcept;
    /// @brief 设置对端端口（发送 NACK/RTX/SR 用）。
    void SetPeerPort(std::uint16_t port) noexcept;
    /// @brief 对端端口；未设置返回 0。
    std::uint16_t peer_port() const noexcept;

    /// @brief 切换帧级/按包路径；切换时清空 jitter 与首帧锚定缓冲。
    void SetFrameJitterEnabled(bool enabled) noexcept;
    /// @brief 当前是否帧级路径。
    bool frame_jitter_enabled() const noexcept;

    /// @brief 注入时钟（空成员回落系统时钟）；已注入的时钟可用 `{}` 清空。
    void SetClock(RtpTransportClock clock);
    /// @brief 安装密文模式解保护回调；`fn` 为空表示明文模式。
    void SetDecryptor(RtpDecryptFn decrypt);
    /// @brief 安装密文模式保护回调；`fn` 为空表示明文发送。
    void SetProtector(RtpProtectFn protect);

    /**
     * @brief 发送一个 RTP 包（同时写入 `RtxCache`，供对端 NACK 重传）。
     *
     * @param seq [in] RTP 序号；调用方负责递增/回绕（`SendRtpFrame` 自动分配）。
     * @param timestamp [in] RTP 时间戳（同一帧共享）。
     * @param marker [in] M 位：帧末包。
     * @param payload [in] 负载借用视图；可为 nullptr 当且仅当 `bytes == 0`。
     * @param bytes [in] 负载字节数。
     * @return true = 已发送（或已交给保护回调并成功发出）；false = 未打开/无对端/
     *         保护失败。**无论发送结果如何**，合法包都会进入重传缓存。
     */
    bool SendRtpPacket(std::uint16_t seq, std::uint32_t timestamp, bool marker,
                       const std::uint8_t* payload, std::size_t bytes);

    /**
     * @brief 把一段帧数据切成 `fragment_bytes` 的 RTP 包发出（序号自动递增）。
     * @param timestamp [in] 该帧 RTP 时间戳。
     * @param data [in] 帧字节借用视图；可为 nullptr 当且仅当 `bytes == 0`。
     * @param bytes [in] 帧字节数；0 合法（发一个空负载包）。
     * @param fragment_bytes [in] 每包负载上限；0/1 按 1200 处理。
     * @return true = 全部包发送成功；false = 中途失败（已发出的包不回滚）。
     */
    bool SendRtpFrame(std::uint32_t timestamp, const std::uint8_t* data, std::size_t bytes,
                      std::size_t fragment_bytes = 1200);

    /**
     * @brief 发送一个 SR（并记录其 LSR 供对端 RR 回显）。
     * @param ntp_seconds [in] NTP 秒（自 1900）。
     * @param ntp_fractions [in] NTP 小数。
     * @return true = SR 已编码并发出；false = 编码/发送失败。
     */
    bool SendSenderReport(std::uint32_t ntp_seconds, std::uint32_t ntp_fractions);

    /**
     * @brief 编码并发送一个 RTCP 复合包（明文；密文模式走保护回调）。
     * @param packets [in] 块列表；为空或任一块非法时不发送。
     * @return true = 已发送；false = 编码为空/未打开/保护失败。
     */
    bool SendCompound(const std::vector<RtcpPacket>& packets);

    /**
     * @brief 收包并处理，直到超时或处理完 `max_packets` 个数据报。
     * @param timeout_ms [in] 第一个数据报的等待毫秒；<=0 表示非阻塞。
     * @param max_packets [in] 本次最多处理的数据报数；<=0 按 64 处理。
     * @return 帧级路径返回本次交付的完整/不完整帧数；按包路径返回交付的包数。
     *         丢弃/超时不算交付。
     */
    int Pump(int timeout_ms, int max_packets);

    /**
     * @brief 注入一个数据报（PT 分流入口；测试与密文模式复用同一路径）。
     * @param data [in] 数据报借用视图；不可为 nullptr。
     * @param bytes [in] 字节数；< 2 计入 malformed。
     * @param now_ns [in] 到达时刻（单调纳秒）；< 0 时用注入时钟。
     * @return 同 `Pump` 的返回值（0 或 1，帧级路径可能因一次注入交付 1 帧）。
     */
    int PushDatagram(const std::uint8_t* data, std::size_t bytes, std::int64_t now_ns = -1);

    /**
     * @brief 驱动 jitter 缓冲的 render_time/缺包超时（应周期性调用）。
     * @param now_ns [in] 当前单调纳秒；< 0 时用注入时钟。
     */
    void OnTimer(std::int64_t now_ns = -1);

    /// @brief 统计快照（含 `FrameJitterBuffer` 的原始快照）。
    RtpTransportStats stats() const;

    /// @brief `FrameJitterBuffer` 的原始统计快照。
    FrameJitterStats frame_jitter_stats() const;

    /// @brief RTT 估计器（只读；测试/诊断用）。
    const RttEstimator& rtt_estimator() const noexcept;

    /// @brief NACK 调度器（只读；测试/诊断用）。
    const NackScheduler& nack_scheduler() const noexcept;

    /// @brief 当前重传缓存条目数。
    std::size_t rtx_cache_size() const noexcept;

   private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace go2cpp::media
