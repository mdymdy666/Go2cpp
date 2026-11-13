/**
 * @file transport.cpp
 * @brief UDP 端点 + VideoChannel 分片/重组 + 进程内直连链路实现。
 * @details 单线程 pump 事件循环：`Recv` 用 `poll` 做带超时的非阻塞读，不引入
 *          后台线程，测试可以逐包精确控制（丢包/乱序注入）。
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include "go2cpp/media/transport.hpp"

#include "go2cpp/platform/last_error.hpp"     // LastErrorMessage：失败原因可诊断
#include "go2cpp/platform/net_types.hpp"      // socket / poll / unistd 的跨平台聚合点
#include "go2cpp/platform/socket_compat.hpp"  // CreateSocket：幂等 WSAStartup + close-on-exec

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <map>
#include <utility>
#include <vector>

#include "go2cpp/bento/net/protocol.hpp"

#include "go2cpp/media/rtcp_packet.hpp"
#include "go2cpp/media/rtx.hpp"

namespace go2cpp::media {
namespace {

/// @brief 单个 UDP 数据报缓冲上限（Bento 单帧最大 1524B，留余量）。
constexpr std::size_t kMaxDatagramBytes = 2048;

/// @brief 接收缓冲放大到 4MB：高码率视频在 pump 间隙会堆积，默认 208KB 太小。
constexpr int kSocketBufferBytes = 4 * 1024 * 1024;

}  // namespace

UdpEndpoint::~UdpEndpoint() {
    Close();
}

bool UdpEndpoint::Open(std::string* error) {
    Close();
    // 平台差异：Windows 的 socket() 之前必须先 WSAStartup，否则返回
    // WSANOTINITIALISED(10093)；platform::CreateSocket 幂等完成初始化（POSIX 侧
    // 顺带补 SOCK_CLOEXEC），返回 64 位 SocketHandle，不再窄化到 int。
    const SocketHandle handle = go2cpp::platform::CreateSocket(AF_INET, SOCK_DGRAM, 0);
    if (!IsValidSocket(handle)) {
        if (error != nullptr) {
            // 紧跟失败调用取错误码（last_error.hpp 的契约）。
            const int code = go2cpp::platform::LastSocketErrorCode();
            *error = "socket(AF_INET, SOCK_DGRAM) failed: " +
                     go2cpp::platform::LastErrorMessage(code);
        }
        return false;
    }
    m_fd = handle;
    int buffer = kSocketBufferBytes;
    (void)SetSockOpt(handle, SOL_SOCKET, SO_RCVBUF, &buffer,
                     static_cast<socklen_t>(sizeof(buffer)));
    (void)SetSockOpt(handle, SOL_SOCKET, SO_SNDBUF, &buffer,
                     static_cast<socklen_t>(sizeof(buffer)));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(ToNative(handle), reinterpret_cast<const sockaddr*>(&address),
               static_cast<socklen_t>(sizeof(address))) != 0) {
        if (error != nullptr) {
            *error = "bind(127.0.0.1:0) failed";
        }
        Close();
        return false;
    }
    sockaddr_in bound{};
    socklen_t length = static_cast<socklen_t>(sizeof(bound));
    if (::getsockname(ToNative(handle), reinterpret_cast<sockaddr*>(&bound), &length) != 0) {
        if (error != nullptr) {
            *error = "getsockname failed";
        }
        Close();
        return false;
    }
    m_port = ntohs(bound.sin_port);
    return true;
}

bool UdpEndpoint::Send(const std::uint8_t* data, std::size_t bytes) noexcept {
    if (!IsValidSocket(m_fd) || m_peer_port == 0) {
        return false;
    }
    sockaddr_in peer{};
    peer.sin_family = AF_INET;
    peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    peer.sin_port = htons(m_peer_port);
    const ssize_t sent = SendTo(m_fd, data, bytes, 0,
                                reinterpret_cast<const sockaddr*>(&peer),
                                static_cast<socklen_t>(sizeof(peer)));
    return sent == static_cast<ssize_t>(bytes);
}

int UdpEndpoint::Recv(std::uint8_t* buffer, std::size_t capacity, int timeout_ms) noexcept {
    if (!IsValidSocket(m_fd)) {
        return -1;
    }
    pollfd entry{};
    // POLLIN/POLLOUT 的数值两平台不同，必须用宏名（net_types.hpp 的适配矩阵有说明）。
    entry.fd = ToNative(m_fd);
    entry.events = POLLIN;
    const int ready = ::poll(&entry, 1, timeout_ms < 0 ? 0 : timeout_ms);
    if (ready == 0) {
        return 0;
    }
    if (ready < 0) {
        return -1;
    }
    // 限定全局命名空间：成员函数 UdpEndpoint::Recv 会屏蔽同名的平台包装。
    const ssize_t received = ::Recv(m_fd, buffer, capacity, 0);
    if (received < 0) {
        return -1;
    }
    return static_cast<int>(received);
}

void UdpEndpoint::Close() noexcept {
    if (IsValidSocket(m_fd)) {
        (void)CloseSocket(m_fd);
        m_fd = kInvalidSocket;
    }
    m_port = 0;
}

struct UdpVideoSender::Impl {
    UdpEndpoint endpoint;
    std::uint64_t send_failures = 0;
    std::unique_ptr<go2cpp::bento::VideoChannel> channel;

    Impl() {
        channel = std::make_unique<go2cpp::bento::VideoChannel>(
            [this](const std::uint8_t* data, std::size_t bytes) {
                if (!endpoint.Send(data, bytes)) {
                    ++send_failures;
                    return false;
                }
                return true;
            },
            [](std::uint32_t, bool, const std::uint8_t*, std::size_t) {});
    }
};

UdpVideoSender::UdpVideoSender() : m_impl(std::make_unique<Impl>()) {}

UdpVideoSender::~UdpVideoSender() = default;

bool UdpVideoSender::Open(std::uint16_t peer_port, std::string* error) {
    if (!m_impl->endpoint.Open(error)) {
        return false;
    }
    m_impl->endpoint.SetPeerPort(peer_port);
    return true;
}

std::uint16_t UdpVideoSender::local_port() const noexcept {
    return m_impl->endpoint.port();
}

bool UdpVideoSender::SendFrame(std::uint32_t frame_id, bool key, const std::uint8_t* data,
                               std::size_t bytes) {
    return m_impl->channel->SendFrame(frame_id, key, data, bytes);
}

const go2cpp::bento::VideoChannel::Stats& UdpVideoSender::stats() const noexcept {
    return m_impl->channel->stats();
}

std::uint64_t UdpVideoSender::send_failures() const noexcept {
    return m_impl->send_failures;
}

struct UdpVideoReceiver::Impl {
    UdpEndpoint endpoint;
    std::vector<std::uint8_t> buffer;
    std::unique_ptr<go2cpp::bento::VideoChannel> channel;

    explicit Impl(const FrameDeliverFn& deliver) {
        buffer.resize(kMaxDatagramBytes);
        channel = std::make_unique<go2cpp::bento::VideoChannel>(
            [](const std::uint8_t*, std::size_t) { return true; },
            [deliver](std::uint32_t frame_id, bool key, const std::uint8_t* data, std::size_t bytes) {
                if (deliver) {
                    deliver(frame_id, key, data, bytes);
                }
            });
    }
};

UdpVideoReceiver::UdpVideoReceiver(FrameDeliverFn deliver)
    : m_impl(std::make_unique<Impl>(deliver)), m_deliver(std::move(deliver)) {}

UdpVideoReceiver::~UdpVideoReceiver() = default;

bool UdpVideoReceiver::Open(std::string* error) {
    return m_impl->endpoint.Open(error);
}

std::uint16_t UdpVideoReceiver::local_port() const noexcept {
    return m_impl->endpoint.port();
}

int UdpVideoReceiver::Pump(int timeout_ms, int max_packets) {
    if (max_packets <= 0) {
        max_packets = 64;
    }
    int delivered = 0;
    for (int i = 0; i < max_packets; ++i) {
        const int received =
            m_impl->endpoint.Recv(m_impl->buffer.data(), m_impl->buffer.size(), i == 0 ? timeout_ms : 0);
        if (received <= 0) {
            break;
        }
        ++m_datagrams;
        go2cpp::bento::FrameView view;
        if (!go2cpp::bento::ParseFrame(m_impl->buffer.data(), static_cast<std::size_t>(received),
                                       &view) ||
            view.header.type != go2cpp::bento::FrameType::kVideo) {
            ++m_malformed;
            continue;
        }
        const std::uint64_t before = m_impl->channel->stats().frames_delivered;
        m_impl->channel->OnFrame(view.header, view.payload, view.payload_bytes);
        if (m_impl->channel->stats().frames_delivered > before) {
            ++delivered;
        }
    }
    return delivered;
}

void UdpVideoReceiver::OnTimer(std::uint64_t now_ms) {
    m_impl->channel->OnTimer(now_ms);
}

const go2cpp::bento::VideoChannel::Stats& UdpVideoReceiver::stats() const noexcept {
    return m_impl->channel->stats();
}

struct InProcessVideoLink::Impl {
    std::deque<std::vector<std::uint8_t>> queue;
    std::vector<std::vector<std::uint8_t>> sent;
    std::uint32_t drop_every = 0;
    std::uint32_t counter = 0;
    std::uint64_t delivered = 0;
    FrameDeliverFn deliver;
    std::unique_ptr<go2cpp::bento::VideoChannel> sender;
    std::unique_ptr<go2cpp::bento::VideoChannel> receiver;

    Impl() {
        sender = std::make_unique<go2cpp::bento::VideoChannel>(
            [this](const std::uint8_t* data, std::size_t bytes) {
                ++counter;
                if (drop_every >= 2 && (counter % drop_every) == 0) {
                    return true;  // 模拟丢包：吞掉这个分片但仍算发送成功。
                }
                sent.emplace_back(data, data + bytes);
                return true;
            },
            [](std::uint32_t, bool, const std::uint8_t*, std::size_t) {});
        receiver = std::make_unique<go2cpp::bento::VideoChannel>(
            [](const std::uint8_t*, std::size_t) { return true; },
            [this](std::uint32_t frame_id, bool key, const std::uint8_t* data, std::size_t bytes) {
                ++delivered;
                if (deliver) {
                    deliver(frame_id, key, data, bytes);
                }
            });
    }
};

InProcessVideoLink::InProcessVideoLink() : m_impl(std::make_unique<Impl>()) {}
InProcessVideoLink::~InProcessVideoLink() = default;

bool InProcessVideoLink::SendFrame(std::uint32_t frame_id, bool key, const std::uint8_t* data,
                                   std::size_t bytes) {
    return m_impl->sender->SendFrame(frame_id, key, data, bytes);
}

void InProcessVideoLink::Flush() {
    for (const auto& packet : m_impl->sent) {
        go2cpp::bento::FrameView view;
        if (go2cpp::bento::ParseFrame(packet.data(), packet.size(), &view)) {
            m_impl->receiver->OnFrame(view.header, view.payload, view.payload_bytes);
        }
    }
    m_impl->sent.clear();
    m_delivered = m_impl->delivered;
}

void InProcessVideoLink::SetDropEvery(std::uint32_t drop_every) noexcept {
    m_impl->drop_every = drop_every;
}

void InProcessVideoLink::SetDeliver(FrameDeliverFn deliver) {
    m_impl->deliver = std::move(deliver);
}

const go2cpp::bento::VideoChannel::Stats& InProcessVideoLink::send_stats() const noexcept {
    return m_impl->sender->stats();
}

const go2cpp::bento::VideoChannel::Stats& InProcessVideoLink::recv_stats() const noexcept {
    return m_impl->receiver->stats();
}

void InProcessVideoLink::OnTimer(std::uint64_t now_ms) {
    m_impl->receiver->OnTimer(now_ms);
}

// ===========================================================================
// RTP/RTCP 传输（G7 PT 分流 + G13 帧级 jitter）
// ===========================================================================

namespace {

/// @brief RTCP 在 8 位 payload type 字段里的范围（RFC 5761 §4）：192–223。
constexpr std::uint8_t kRtcpPayloadTypeMin = 192;

/// @brief 见上。
constexpr std::uint8_t kRtcpPayloadTypeMax = 223;

/// @brief 单个 UDP 数据报接收缓冲；SRTP/SRTCP 会追加 10/4 字节 tag，留足余量。
constexpr std::size_t kRtpRecvBufferBytes = 4096;

/// @brief 首帧锚定窗口：首个 marker 到达后再等这么久，收齐 marker 之前乱序的包。
constexpr std::int64_t kFirstFrameAnchorWindowNs = 20'000'000;

/// @brief 未注入时钟时的单调纳秒。
std::int64_t SteadyNowNs() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/// @brief 未注入时钟时的系统 NTP（RFC 3550 纪元：1900-01-01）。
void SystemNowNtp(std::uint32_t* seconds, std::uint32_t* fractions) noexcept {
    const auto since_epoch = std::chrono::system_clock::now().time_since_epoch();
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(since_epoch);
    const auto nanos =
        std::chrono::duration_cast<std::chrono::nanoseconds>(since_epoch - secs).count();
    // Unix 纪元（1970）到 NTP 纪元（1900）的偏移：2208988800 秒。
    *seconds = static_cast<std::uint32_t>(static_cast<std::uint64_t>(secs.count()) + 2208988800ULL);
    *fractions = static_cast<std::uint32_t>(
        (static_cast<std::uint64_t>(nanos) << 32U) / 1000000000ULL);
}

/// @brief 只按第二个字节判断是否 RTCP。
/// @details SRTP/SRTCP 的包头按 RFC 3550/3711 保持明文，因此 PT 分流可以发生在
///          解密之前；RTP 的 M 位（bit7）使 224–255 不会与 RTCP 的 192–223 重叠。
bool LooksLikeRtcp(const std::uint8_t* data, std::size_t bytes) noexcept {
    return data != nullptr && bytes >= 2 && data[1] >= kRtcpPayloadTypeMin &&
           data[1] <= kRtcpPayloadTypeMax;
}

/// @brief 32 位时间戳回绕安全的「a 在 b 之后」判定。
bool TimestampAfter(std::uint32_t a, std::uint32_t b) noexcept {
    return static_cast<std::int32_t>(a - b) > 0;
}

}  // namespace

struct UdpRtpTransport::Impl {
    /// @brief 首帧锚定期间暂存的一个 RTP 包（负载拥有所有权）。
    struct PendingPacket {
        std::vector<std::uint8_t> payload;  ///< 负载副本。
        std::int64_t arrival_ns = 0;        ///< 原始到达时刻（保留给 jitter 的超时判定）。
        bool marker = false;                ///< M 位。
    };

    /// @brief 同一 timestamp 的暂存帧。
    struct PendingFrame {
        std::map<std::uint16_t, PendingPacket> packets;  ///< seq → 包（有序）。
    };

    RtpTransportConfig config;          ///< 构造时复制的配置。
    RtpFrameDeliverFn on_frame;         ///< 完整帧回调。
    RtpPacketDeliverFn on_packet;       ///< 旧按包路径回调。
    RtpDecryptFn decrypt;               ///< 密文模式解保护（空 = 明文）。
    RtpProtectFn protect;               ///< 密文模式保护（空 = 明文发送）。
    RtpTransportClock clock;            ///< 可注入时钟（空成员回落系统时钟）。

    UdpEndpoint endpoint;               ///< UDP 端点。
    std::uint16_t peer_port = 0;        ///< 对端端口（UdpEndpoint 不暴露对端端口）。
    std::vector<std::uint8_t> recv_buffer;  ///< 收包缓冲。

    FrameJitterBuffer jitter;           ///< G13 帧级抖动缓冲。
    NackScheduler nack;                 ///< G5/G9 NACK 调度器。
    RttEstimator rtt;                   ///< G9 RTT 估计器。
    RtxCache rtx;                       ///< G5 发送端重传缓存。

    bool frame_jitter_enabled = true;   ///< 当前路径。
    RtpTransportStats stats;            ///< 累计统计（jitter 快照在 stats() 里合并）。

    /// @brief 首个 marker 出现前的暂存帧（timestamp → 帧）。
    std::map<std::uint32_t, PendingFrame> pending;
    std::size_t pending_packets = 0;    ///< 暂存包总数（容量保护用）。
    bool anchored = false;              ///< 是否已由首个 marker 建立首包锚点。
    std::uint16_t last_marker_seq = 0;  ///< 线上最近一次 marker 的 seq。
    bool pending_marker_seen = false;   ///< 首帧 marker 是否已到（等待锚定窗口）。
    std::uint32_t pending_marker_timestamp = 0;  ///< 该 marker 所属 timestamp。
    std::uint16_t pending_marker_seq = 0;        ///< 该 marker 的 seq。
    std::int64_t pending_marker_arrival_ns = 0;  ///< 该 marker 的到达时刻。

    std::uint16_t next_send_seq = 0;    ///< SendRtpFrame 的序号分配器。
    std::uint32_t sent_packets = 0;     ///< 已发送 RTP 包数（SR 的 packet count）。
    std::uint32_t sent_octets = 0;      ///< 已发送负载字节数（SR 的 octet count）。

    Impl(RtpTransportConfig cfg, RtpFrameDeliverFn frame_fn, RtpPacketDeliverFn packet_fn)
        : config(std::move(cfg)),
          on_frame(std::move(frame_fn)),
          on_packet(std::move(packet_fn)),
          jitter(config.jitter),
          nack(config.nack),
          rtt(config.initial_rtt_ms),
          rtx(RtxCacheConfig{config.rtx_capacity, config.rtx_max_age_ms, config.rtx_ssrc,
                             config.rtx_payload_type, config.first_rtx_seq}),
          frame_jitter_enabled(config.frame_jitter_enabled) {
        recv_buffer.resize(kRtpRecvBufferBytes);
    }

    /// @brief 取当前单调纳秒；`explicit_ns >= 0` 时直接用调用方给的值。
    std::int64_t NowNs(std::int64_t explicit_ns) const {
        if (explicit_ns >= 0) {
            return explicit_ns;
        }
        if (clock.now_ns) {
            return clock.now_ns();
        }
        return SteadyNowNs();
    }

    /// @brief 取当前 NTP（RTT 用）。
    void NowNtp(std::uint32_t* seconds, std::uint32_t* fractions) const {
        if (clock.now_ntp) {
            clock.now_ntp(seconds, fractions);
            return;
        }
        SystemNowNtp(seconds, fractions);
    }

    /// @brief 纳秒 → 毫秒（NACK/RtxCache 的时间单位）。
    static std::uint64_t ToMs(std::int64_t now_ns) noexcept {
        return static_cast<std::uint64_t>(now_ns / 1000000);
    }

    /// @brief 发送一个数据报；密文模式下先交给调用方的保护回调。
    bool SendProtected(const std::uint8_t* data, std::size_t bytes, bool is_rtcp) {
        if (!endpoint.opened() || peer_port == 0) {
            return false;
        }
        if (protect) {
            std::vector<std::uint8_t> protected_bytes;
            bool ok = false;
            try {
                ok = protect(data, bytes, is_rtcp, &protected_bytes);
            } catch (...) {
                ok = false;
            }
            if (!ok || protected_bytes.empty()) {
                ++stats.protect_failures;
                return false;
            }
            return endpoint.Send(protected_bytes.data(), protected_bytes.size());
        }
        return endpoint.Send(data, bytes);
    }

    /// @brief 密文模式解保护；明文模式直接借用输入。
    /// @return false = 丢弃该数据报（已计入 decrypt_failures）。
    bool Decrypt(const std::uint8_t* data, std::size_t bytes, bool is_rtcp,
                 std::vector<std::uint8_t>* storage, const std::uint8_t** plain,
                 std::size_t* plain_bytes) {
        if (!decrypt) {
            *plain = data;
            *plain_bytes = bytes;
            return true;
        }
        storage->clear();
        bool ok = false;
        try {
            ok = decrypt(data, bytes, is_rtcp, storage);
        } catch (...) {
            ok = false;
        }
        if (!ok || storage->empty()) {
            ++stats.decrypt_failures;
            return false;
        }
        *plain = storage->data();
        *plain_bytes = storage->size();
        return true;
    }

    /// @brief 把 jitter 里所有「可交付/需丢弃」的帧处理掉。
    int DrainFrames(std::int64_t now_ns) {
        int delivered = 0;
        const std::uint32_t guard = jitter.capacity() * 2U + 2U;
        for (std::uint32_t spin = 0; spin < guard; ++spin) {
            FrameJitterFrameView view;
            const FramePopResult result = jitter.Pop(&view, now_ns);
            if (result == FramePopResult::kEmpty) {
                break;
            }
            if (result == FramePopResult::kOk) {
                ++delivered;
                ++stats.frames_delivered;
                if (on_frame) {
                    RtpFrameEvent event;
                    event.ssrc = config.remote_ssrc;
                    event.rtp_timestamp = view.rtp_timestamp;
                    event.capture_ns = view.capture_ns;
                    event.render_time_ns = view.render_time_ns;
                    event.complete_ns = view.complete_ns;
                    event.data = view.data;
                    event.bytes = view.bytes;
                    event.first_seq = view.first_seq;
                    event.last_seq = view.last_seq;
                    event.packets = view.packets;
                    event.keyframe = view.keyframe;
                    event.incomplete = view.incomplete;
                    event.decodable = view.decodable;
                    event.is_reference = view.is_reference;
                    on_frame(event);
                }
                continue;
            }
            ++stats.frame_drops;
        }
        return delivered;
    }

    /// @brief 把一个包 Push 进帧级缓冲（`first` 由调用方决定）。
    void PushPacket(std::uint16_t seq, std::uint32_t timestamp, bool marker,
                    const std::uint8_t* payload, std::size_t bytes, std::int64_t arrival_ns,
                    bool first) {
        if (payload == nullptr || bytes == 0) {
            return;
        }
        FrameJitterPacket packet;
        packet.seq = seq;
        packet.timestamp = timestamp;
        packet.marker = marker;
        packet.first = first;
        packet.payload = payload;
        packet.bytes = bytes;
        packet.arrival_ns = arrival_ns;
        (void)jitter.Push(packet);
    }

    /// @brief 把 pending 里某个 timestamp 的帧按 seq 升序 Push（首包 = 最小 seq）。
    void FlushOnePending(std::uint32_t timestamp, std::int64_t now_ns) {
        auto it = pending.find(timestamp);
        if (it == pending.end()) {
            return;
        }
        auto& frame = it->second;
        const std::uint16_t min_seq = frame.packets.empty() ? 0 : frame.packets.begin()->first;
        for (auto& entry : frame.packets) {
            PushPacket(entry.first, timestamp, entry.second.marker, entry.second.payload.data(),
                       entry.second.payload.size(), entry.second.arrival_ns,
                       entry.first == min_seq);
        }
        pending_packets -= frame.packets.size();
        pending.erase(it);
        if (pending_marker_seen && timestamp == pending_marker_timestamp) {
            pending_marker_seen = false;  // 该帧没有建立锚点，等下一个 marker 再来。
        }
        (void)now_ns;
    }

    /// @brief 首个 marker 出现：把暂存帧全部按 seq 升序 Push 并建立锚点。
    void FlushPendingOnMarker(std::uint32_t marker_timestamp, std::uint16_t marker_seq,
                              std::int64_t now_ns) {
        for (auto it = pending.begin(); it != pending.end();) {
            const std::uint32_t timestamp = it->first;
            auto& frame = it->second;
            if (frame.packets.empty()) {
                it = pending.erase(it);
                continue;
            }
            const std::uint16_t min_seq = frame.packets.begin()->first;
            const bool later = TimestampAfter(timestamp, marker_timestamp);
            for (auto& entry : frame.packets) {
                const bool first =
                    later ? (entry.first == static_cast<std::uint16_t>(marker_seq + 1U))
                          : (entry.first == min_seq);
                PushPacket(entry.first, timestamp, entry.second.marker,
                           entry.second.payload.data(), entry.second.payload.size(),
                           entry.second.arrival_ns, first);
            }
            pending_packets -= frame.packets.size();
            it = pending.erase(it);
        }
        anchored = true;
        last_marker_seq = marker_seq;
        pending_marker_seen = false;
        (void)now_ns;
    }

    /// @brief 首帧 marker 已到且过了重排窗口 → 按 seq 升序 Push 并建立锚点。
    void MaybeFlushPending(std::int64_t now_ns) {
        if (!pending_marker_seen ||
            now_ns - pending_marker_arrival_ns < kFirstFrameAnchorWindowNs) {
            return;
        }
        FlushPendingOnMarker(pending_marker_timestamp, pending_marker_seq, now_ns);
        pending_marker_seen = false;
    }

    /// @brief 暂存容量保护：超过上限时丢掉（Push 掉）最旧 timestamp 的帧，避免无界内存。
    void TrimPending(std::int64_t now_ns) {
        const std::size_t limit =
            std::max<std::size_t>(
                1024U, static_cast<std::size_t>(config.jitter.max_packets_per_frame) * 2U);
        while (pending_packets > limit && !pending.empty()) {
            FlushOnePending(pending.begin()->first, now_ns);
        }
    }

    /// @brief 定时器路径：暂存超过 `max_wait_ns` 仍无 marker 的帧先 Push（让 jitter 自己超时）。
    void FlushStalePending(std::int64_t now_ns) {
        const std::int64_t max_wait =
            config.jitter.max_wait_ns > 0 ? config.jitter.max_wait_ns : 150'000'000;
        std::vector<std::uint32_t> stale;
        for (const auto& entry : pending) {
            if (entry.second.packets.empty()) {
                continue;
            }
            const auto& oldest = entry.second.packets.begin()->second;
            if (now_ns - oldest.arrival_ns >= max_wait) {
                stale.push_back(entry.first);
            }
        }
        for (const std::uint32_t timestamp : stale) {
            FlushOnePending(timestamp, now_ns);
        }
    }

    /// @brief 旧按包路径 / 帧级路径的共同入口。
    int DeliverRtp(const RtpPacketView& view, const std::uint8_t* payload,
                   std::size_t payload_bytes, std::int64_t now_ns, bool retransmission) {
        // step1: 每个（非 RTX 还原的）到达序号都交给 NACK 调度器；RTX 命中用 Cancel
        //        撤销缺口，不再把它当「新到达」推进最新序号。
        if (retransmission) {
            nack.Cancel(view.sequence);
        } else {
            const std::vector<std::uint16_t> missing =
                nack.OnPacket(view.sequence, ToMs(now_ns));
            if (!missing.empty()) {
                if (config.nack_enabled) {
                    const std::vector<std::uint8_t> nack_block = EncodeNackRtcp(
                        config.local_ssrc, config.remote_ssrc, missing);
                    if (!nack_block.empty() &&
                        SendProtected(nack_block.data(), nack_block.size(), true)) {
                        ++stats.nack_sent;
                    }
                    jitter.OnNackSent(static_cast<std::uint32_t>(missing.size()));
                }
            }
        }

        // step2: 旧路径逐包交付（与 G13 之前一致）。
        if (!frame_jitter_enabled) {
            ++stats.packets_delivered;
            if (on_packet) {
                RtpPacketEvent event;
                event.header = view;
                event.payload = payload;
                event.payload_bytes = payload_bytes;
                event.arrival_ns = now_ns;
                event.retransmission = retransmission;
                on_packet(event);
            }
            return 1;
        }

        // step3: 帧级路径。首个 marker 之前先暂存，以便首帧乱序时仍能确定首包边界。
        if (!anchored) {
            PendingFrame& frame = pending[view.timestamp];
            if (frame.packets.find(view.sequence) == frame.packets.end()) {
                PendingPacket packet;
                packet.payload.assign(payload, payload + payload_bytes);
                packet.arrival_ns = now_ns;
                packet.marker = view.marker;
                frame.packets.emplace(view.sequence, std::move(packet));
                ++pending_packets;
                ++stats.frame_buffered;
            }
            if (view.marker) {
                if (!pending_marker_seen) {
                    pending_marker_seen = true;
                    pending_marker_timestamp = view.timestamp;
                    pending_marker_seq = view.sequence;
                    pending_marker_arrival_ns = now_ns;
                } else if (view.timestamp != pending_marker_timestamp) {
                    // 另一帧的 marker 先到：先按已知锚点 Push，避免暂存无界等待。
                    FlushPendingOnMarker(pending_marker_timestamp, pending_marker_seq, now_ns);
                    pending_marker_seen = false;
                }
            }
            MaybeFlushPending(now_ns);
            TrimPending(now_ns);
            return DrainFrames(now_ns);
        }

        const bool first =
            view.sequence == static_cast<std::uint16_t>(last_marker_seq + 1U);
        PushPacket(view.sequence, view.timestamp, view.marker, payload, payload_bytes, now_ns,
                   first);
        if (view.marker &&
            static_cast<std::int16_t>(view.sequence - last_marker_seq) > 0) {
            last_marker_seq = view.sequence;
        }
        return DrainFrames(now_ns);
    }

    /// @brief RTP 数据报：解析 →（RTX 先还原）→ 交付。
    int HandleRtp(const std::uint8_t* data, std::size_t bytes, std::int64_t now_ns) {
        RtpPacketView view;
        if (bytes < RtpPacketView::kFixedHeaderBytes ||
            !RtpPacketView::Parse(data, bytes, &view)) {
            ++stats.malformed;
            return 0;
        }
        if (config.rtx_payload_type != 0 && view.payload_type == config.rtx_payload_type) {
            RtxPacket outer;
            if (!ParseRtxPacket(data, bytes, &outer)) {
                ++stats.malformed;
                return 0;
            }
            ++stats.rtx_received;
            RtpPacketView inner;
            if (!RtpPacketView::Parse(outer.original.data(), outer.original.size(), &inner)) {
                ++stats.malformed;
                return 0;
            }
            if (config.remote_ssrc != 0 && inner.ssrc != config.remote_ssrc) {
                return 0;
            }
            ++stats.rtp_packets;
            return DeliverRtp(inner, outer.original.data() + inner.payload_offset,
                              static_cast<std::size_t>(inner.payload_bytes), now_ns, true);
        }
        if (config.remote_ssrc != 0 && view.ssrc != config.remote_ssrc) {
            return 0;  // 单 SSRC 传输：忽略其它同步源的包（RTCP mux 上的串流/扫描）。
        }
        ++stats.rtp_packets;
        return DeliverRtp(view, data + view.payload_offset,
                          static_cast<std::size_t>(view.payload_bytes), now_ns, false);
    }

    /// @brief SR/RR 的报告块：交给 `RttEstimator`，有效样本驱动 NACK 的 RTT。
    void ProcessReportBlocks(const std::vector<RtcpReportBlock>& blocks,
                             std::uint32_t now_ntp_seconds,
                             std::uint32_t now_ntp_fractions) {
        for (const RtcpReportBlock& block : blocks) {
            if (config.local_ssrc != 0 && block.ssrc != 0 &&
                block.ssrc != config.local_ssrc) {
                continue;
            }
            std::uint32_t sample_ms = 0;
            if (rtt.OnReportBlock(block, now_ntp_seconds, now_ntp_fractions, &sample_ms)) {
                ++stats.rtt_samples;
                nack.UpdateRtt(rtt.rtt_ms());
            }
        }
    }

    /// @brief 收到对端 NACK：用重传缓存生成 RTX 并发回。
    void HandleNack(const NackPacket& nack_packet, std::int64_t now_ns) {
        if (!config.rtx_enabled || config.rtx_payload_type == 0 ||
            nack_packet.lost_seqs.empty()) {
            return;
        }
        if (config.local_ssrc != 0 && nack_packet.media_ssrc != 0 &&
            nack_packet.media_ssrc != config.local_ssrc) {
            return;  // 请求的是别的媒体源（多路复用/串流），不查本端重传缓存。
        }
        const std::vector<RtxPacket> packets = rtx.OnNack(nack_packet.lost_seqs, ToMs(now_ns));
        for (const RtxPacket& packet : packets) {
            const std::vector<std::uint8_t> bytes = EncodeRtxPacket(packet);
            if (bytes.empty()) {
                continue;
            }
            if (SendProtected(bytes.data(), bytes.size(), false)) {
                ++stats.rtx_sent;
            }
        }
    }

    /// @brief RTCP 复合包：逐块分流（一个 UDP 包里可以有多个 RTCP 包）。
    void HandleRtcp(const std::uint8_t* data, std::size_t bytes, std::int64_t now_ns) {
        ++stats.rtcp_datagrams;
        std::vector<RtcpPacket> packets;
        if (!ParseCompound(data, bytes, &packets)) {
            ++stats.malformed;
            return;
        }
        stats.rtcp_blocks += packets.size();
        std::uint32_t now_ntp_seconds = 0;
        std::uint32_t now_ntp_fractions = 0;
        NowNtp(&now_ntp_seconds, &now_ntp_fractions);
        for (const RtcpPacket& packet : packets) {
            if (const auto* sr = std::get_if<RtcpSenderReport>(&packet.body)) {
                ++stats.sender_reports;
                ProcessReportBlocks(sr->report_blocks, now_ntp_seconds, now_ntp_fractions);
            } else if (const auto* rr = std::get_if<RtcpReceiverReport>(&packet.body)) {
                ++stats.receiver_reports;
                ProcessReportBlocks(rr->report_blocks, now_ntp_seconds, now_ntp_fractions);
            } else if (const auto* nack_packet = std::get_if<NackPacket>(&packet.body)) {
                ++stats.nack_received;
                HandleNack(*nack_packet, now_ns);
            }
            // SDES/BYE/raw 块只计数（stats.rtcp_blocks），本轮不做语义处理。
        }
    }

    /// @brief 一个 UDP 数据报的总入口：PT 分流 →（按需解密）→ RTP/RTCP。
    int HandleDatagram(const std::uint8_t* data, std::size_t bytes, std::int64_t now_ns) {
        ++stats.datagrams;
        if (data == nullptr || bytes < 2) {
            ++stats.malformed;
            return 0;
        }
        const bool is_rtcp = LooksLikeRtcp(data, bytes);
        std::vector<std::uint8_t> plain_storage;
        const std::uint8_t* plain = data;
        std::size_t plain_bytes = bytes;
        if (!Decrypt(data, bytes, is_rtcp, &plain_storage, &plain, &plain_bytes)) {
            return 0;
        }
        if (is_rtcp) {
            HandleRtcp(plain, plain_bytes, now_ns);
            return 0;
        }
        return HandleRtp(plain, plain_bytes, now_ns);
    }
};

UdpRtpTransport::UdpRtpTransport(RtpTransportConfig config, RtpFrameDeliverFn on_frame,
                                 RtpPacketDeliverFn on_packet)
    : m_impl(std::make_unique<Impl>(std::move(config), std::move(on_frame),
                                    std::move(on_packet))) {}

UdpRtpTransport::~UdpRtpTransport() = default;

bool UdpRtpTransport::Open(std::string* error) {
    return m_impl->endpoint.Open(error);
}

void UdpRtpTransport::Close() noexcept {
    m_impl->endpoint.Close();
}

bool UdpRtpTransport::opened() const noexcept {
    return m_impl->endpoint.opened();
}

std::uint16_t UdpRtpTransport::local_port() const noexcept {
    return m_impl->endpoint.port();
}

void UdpRtpTransport::SetPeerPort(std::uint16_t port) noexcept {
    m_impl->peer_port = port;
    m_impl->endpoint.SetPeerPort(port);
}

std::uint16_t UdpRtpTransport::peer_port() const noexcept {
    return m_impl->peer_port;
}

void UdpRtpTransport::SetFrameJitterEnabled(bool enabled) noexcept {
    if (m_impl->frame_jitter_enabled == enabled) {
        return;
    }
    m_impl->frame_jitter_enabled = enabled;
    m_impl->pending.clear();
    m_impl->pending_packets = 0;
    m_impl->anchored = false;
    m_impl->last_marker_seq = 0;
    m_impl->pending_marker_seen = false;
    m_impl->jitter.Reset();
}

bool UdpRtpTransport::frame_jitter_enabled() const noexcept {
    return m_impl->frame_jitter_enabled;
}

void UdpRtpTransport::SetClock(RtpTransportClock clock) {
    m_impl->clock = std::move(clock);
}

void UdpRtpTransport::SetDecryptor(RtpDecryptFn decrypt) {
    m_impl->decrypt = std::move(decrypt);
}

void UdpRtpTransport::SetProtector(RtpProtectFn protect) {
    m_impl->protect = std::move(protect);
}

bool UdpRtpTransport::SendRtpPacket(std::uint16_t seq, std::uint32_t timestamp, bool marker,
                                    const std::uint8_t* payload, std::size_t bytes) {
    if (payload == nullptr && bytes != 0) {
        return false;
    }
    std::vector<std::uint8_t> packet(RtpPacketView::kFixedHeaderBytes + bytes);
    RtpPacketView header;
    header.marker = marker;
    header.payload_type = static_cast<std::uint8_t>(m_impl->config.media_payload_type & 0x7FU);
    header.sequence = seq;
    header.timestamp = timestamp;
    header.ssrc = m_impl->config.local_ssrc;
    EncodeFixedRtpHeader(header, packet.data());
    if (bytes != 0) {
        std::memcpy(packet.data() + RtpPacketView::kFixedHeaderBytes, payload, bytes);
    }
    ++m_impl->sent_packets;
    m_impl->sent_octets += static_cast<std::uint32_t>(bytes);
    if (m_impl->config.rtx_payload_type != 0 && m_impl->config.rtx_capacity != 0) {
        (void)m_impl->rtx.Store(packet.data(), packet.size(),
                                Impl::ToMs(m_impl->NowNs(-1)));
    }
    return m_impl->SendProtected(packet.data(), packet.size(), false);
}

bool UdpRtpTransport::SendRtpFrame(std::uint32_t timestamp, const std::uint8_t* data,
                                   std::size_t bytes, std::size_t fragment_bytes) {
    if (data == nullptr && bytes != 0) {
        return false;
    }
    if (fragment_bytes <= 1) {
        fragment_bytes = 1200;
    }
    const std::size_t packets =
        bytes == 0 ? 1 : (bytes + fragment_bytes - 1) / fragment_bytes;
    std::size_t offset = 0;
    for (std::size_t i = 0; i < packets; ++i) {
        const std::size_t chunk = bytes == 0 ? 0 : std::min(fragment_bytes, bytes - offset);
        const bool marker = i + 1 == packets;
        if (!SendRtpPacket(m_impl->next_send_seq, timestamp, marker,
                           data == nullptr ? nullptr : data + offset, chunk)) {
            return false;
        }
        ++m_impl->next_send_seq;
        offset += chunk;
    }
    return true;
}

bool UdpRtpTransport::SendSenderReport(std::uint32_t ntp_seconds,
                                       std::uint32_t ntp_fractions) {
    RtcpSenderReport report;
    report.sender_ssrc = m_impl->config.local_ssrc;
    report.ntp_seconds = ntp_seconds;
    report.ntp_fractions = ntp_fractions;
    report.packet_count = m_impl->sent_packets;
    report.octet_count = m_impl->sent_octets;
    RtcpPacket packet;
    packet.body = report;
    const std::vector<std::uint8_t> bytes = EncodeRtcpPacket(packet);
    if (bytes.empty()) {
        return false;
    }
    // 先记录 LSR：对端 RR 会把它回显在 last_sr 里，RTT 才能算出来。
    (void)m_impl->rtt.RecordSentSenderReport(ntp_seconds, ntp_fractions);
    return m_impl->SendProtected(bytes.data(), bytes.size(), true);
}

bool UdpRtpTransport::SendCompound(const std::vector<RtcpPacket>& packets) {
    const std::vector<std::uint8_t> bytes = EncodeCompound(packets);
    if (bytes.empty()) {
        return false;
    }
    return m_impl->SendProtected(bytes.data(), bytes.size(), true);
}

int UdpRtpTransport::Pump(int timeout_ms, int max_packets) {
    if (max_packets <= 0) {
        max_packets = 64;
    }
    int delivered = 0;
    for (int i = 0; i < max_packets; ++i) {
        const int received = m_impl->endpoint.Recv(m_impl->recv_buffer.data(),
                                                   m_impl->recv_buffer.size(),
                                                   i == 0 ? timeout_ms : 0);
        if (received <= 0) {
            break;
        }
        const std::int64_t now_ns = m_impl->NowNs(-1);
        delivered += m_impl->HandleDatagram(m_impl->recv_buffer.data(),
                                            static_cast<std::size_t>(received), now_ns);
    }
    // 收包等待期间可能已有帧到 render_time；再驱动一次（同一时刻通常是 no-op）。
    delivered += m_impl->DrainFrames(m_impl->NowNs(-1));
    return delivered;
}

int UdpRtpTransport::PushDatagram(const std::uint8_t* data, std::size_t bytes,
                                  std::int64_t now_ns) {
    return m_impl->HandleDatagram(data, bytes, m_impl->NowNs(now_ns));
}

void UdpRtpTransport::OnTimer(std::int64_t now_ns) {
    const std::int64_t now = m_impl->NowNs(now_ns);
    m_impl->MaybeFlushPending(now);
    m_impl->FlushStalePending(now);
    (void)m_impl->DrainFrames(now);
}

RtpTransportStats UdpRtpTransport::stats() const {
    RtpTransportStats snapshot = m_impl->stats;
    snapshot.jitter = m_impl->jitter.Snapshot();
    snapshot.pending_packets = m_impl->pending_packets;
    return snapshot;
}

FrameJitterStats UdpRtpTransport::frame_jitter_stats() const {
    return m_impl->jitter.Snapshot();
}

const RttEstimator& UdpRtpTransport::rtt_estimator() const noexcept {
    return m_impl->rtt;
}

const NackScheduler& UdpRtpTransport::nack_scheduler() const noexcept {
    return m_impl->nack;
}

std::size_t UdpRtpTransport::rtx_cache_size() const noexcept {
    return m_impl->rtx.size();
}

}  // namespace go2cpp::media
