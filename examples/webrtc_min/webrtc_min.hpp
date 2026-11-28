#pragma once

/**
 * @file webrtc_min.hpp
 * @brief WebRTC 等价最小端到端管线：信令 → ICE(host) → DTLS 1.2 → SRTP → PCM/视频 → RTCP/CC。
 * @details 仅供 demo 与 e2e 测试使用，POSIX only。
 *
 *          数据流（单向媒体）：
 *          - offerer（DTLS client，`a=setup:active`）：TCP 发 offer/candidate → 收 answer/candidate
 *            → DTLS 握手 → RFC 5764 导出 SRTP 密钥 → 发 config.frames 帧 PCM
 *            （`--video=` 时发真实视频码流）；
 *          - answerer（DTLS server，`a=setup:passive`）：TCP 收 offer → 回 answer/candidate
 *            → DTLS 握手 → 导出密钥 → 收帧、比对、发 PLI/NACK。
 *
 *          **复用**：p2p::Candidate 的 host 候选文本、media::DtlsTransport（T2-1 的 libssl 后端，
 *          memory BIO）、`SSL_export_keying_material("EXTRACTOR-dtls_srtp")`、media::SrtpSession
 *          （AES128_CM_HMAC_SHA1_80）、media::SrtpRocState/SrtpReplayWindow、
 *          media::ParseCompound/EncodeNackRtcp。
 *          **媒体模式**：默认（`video_codec` 为空）走上面的合成 PCM——50 帧逐字节
 *          一致、MSE=0；`SessionConfig::video_codec` 有值时改用 `media::VideoCodec`
 *          编码 `MakeGradientTestFrame(64x48)` → SRTP → 解码，比对最差 PSNR（≥30 dB）。
 *
 *          **占位**：SRTCP（TODO T2-3）、GCC（TODO T2-4）。DTLS 已从占位换成真实握手，
 *          见 `Session::RunDtlsHandshake()`。
 *
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "go2cpp/media/dtls_srtp.hpp"
#include "go2cpp/media/dtls_transport.hpp"
#include "go2cpp/media/rtcp_packet.hpp"
#include "go2cpp/media/srtp.hpp"
#include "go2cpp/media/video_codec.hpp"
#include "go2cpp/p2p/candidate.hpp"
#include "go2cpp/p2p/endpoint.hpp"

namespace go2cpp::webrtc_min {

// ---------------------------------------------------------------------------
// 常量：媒体格式与协议约定
// ---------------------------------------------------------------------------

inline constexpr std::uint16_t kRtpPayloadType = 96;   ///< 动态负载类型（L16/8k）。
inline constexpr std::uint32_t kAudioClockRate = 8000;  ///< PCM 采样率。
inline constexpr int kFrameMs = 20;                     ///< 帧时长。
inline constexpr int kSamplesPerFrame = 160;            ///< 8 kHz × 20 ms。
inline constexpr std::size_t kPcmBytesPerFrame = kSamplesPerFrame * 2;
/// 视频动态负载类型（与音频 PT=96 区分；demo 不解析 SDP m-line，按两端配置分派）。
inline constexpr std::uint16_t kVideoPayloadType = 97;
inline constexpr std::uint32_t kVideoClockRate = 90000;  ///< 视频 RTP 时钟（90 kHz）。
inline constexpr int kVideoFps = 30;                     ///< 视频帧率（时间戳步长 3000）。
inline constexpr int kVideoWidth = 64;                   ///< 测试帧宽（偶数，4:2:0）。
inline constexpr int kVideoHeight = 48;                  ///< 测试帧高（偶数）。
/// 视频 PSNR 门限：低于此值说明「编码 → SRTP → 解码」链路已损坏，接收端判失败。
inline constexpr double kMinVideoPsnr = 30.0;
/// 单帧视频码流上限（UDP 单包 vs SRTP）：64x48 实测 < 2 KB，留足余量。
inline constexpr std::size_t kMaxVideoPacketBytes = 60000;
inline constexpr std::uint32_t kFixedSsrc = 0x5EED1234;      ///< 媒体 SSRC。
inline constexpr std::uint32_t kFeedbackSsrc = 0x0BADBEEF;   ///< 反馈 SSRC。
inline constexpr std::uint16_t kInitialSeq = 1000;           ///< 首帧 RTP 序号。
/// DTLS-PSK 默认预共享密钥；两端字符串字节必须相同，否则握手失败（不再有「占位派生」）。
inline constexpr const char* kDefaultPsk = "go2cpp-webrtc-min-psk-v1";
/// DTLS-PSK identity（RFC 4279 §2）：两端一致，否则服务端 PSK 回调拒绝。
inline constexpr const char* kDtlsPskIdentity = "go2cpp-webrtc-min";
/// 本次 demo 协商的 SRTP profile；RFC 5764 §4.1.2 要求实现 80 位标签。
inline constexpr media::SrtpProtectionProfile kSrtpProfile =
    media::SrtpProtectionProfile::kAes128CmHmacSha1_80;
/// DTLS 握手总超时；本地回环握手 < 10 ms，超时说明 PSK 失配/记录损坏。
inline constexpr int kDtlsHandshakeTimeoutMs = 3000;
inline constexpr double kPi = 3.14159265358979323846;

enum class Role : std::uint8_t { kOfferer = 0, kAnswerer = 1 };

inline const char* RoleName(Role role) noexcept {
    return role == Role::kOfferer ? "offerer" : "answerer";
}

// ---------------------------------------------------------------------------
// 配置与结果
// ---------------------------------------------------------------------------

struct SessionConfig {
    Role role = Role::kOfferer;
    std::string host = "127.0.0.1";
    std::uint16_t signal_port = 0;   ///< offerer 监听端口；0 = 内核分配。
    std::uint16_t connect_port = 0;  ///< answerer 连接端口。
    std::string psk = kDefaultPsk;   ///< DTLS-PSK 预共享密钥（两端必须一致）。
    int frames = 50;                 ///< 媒体帧数（20 ms/帧）。
    int drop_frame = -1;             ///< 发送端故意跳过的帧下标（模拟丢包）。
    int receive_timeout_ms = 10000;  ///< 接收端总超时。
    int dtls_handshake_timeout_ms = kDtlsHandshakeTimeoutMs;  ///< DTLS 握手总超时。
    bool verbose = true;
    /// 媒体模式：nullopt = 合成 PCM（默认，保持旧行为）；有值 = 真实视频编解码。
    std::optional<media::VideoCodecId> video_codec;
};

struct SessionResult {
    bool ok = false;
    std::string error;
    bool dtls_connected = false;    ///< DTLS 1.2 握手是否完成。
    int dtls_handshake_rounds = 0;  ///< 握手循环轮数（诊断用）。
    std::string dtls_srtp_key_hex;  ///< RFC 5764 导出材料前 8 字节（hex，双方应相同）。
    /// 两端 key-first8 hex 的 `memcmp` 返回值（0 = 逐字节相同；-1 = 未比较）。
    int dtls_key_memcmp = -1;
    int frames_sent = 0;
    int frames_received = 0;
    int frames_decoded = 0;
    int payload_mismatches = 0;
    int srtp_failures = 0;
    int replay_rejected = 0;
    int nack_sent = 0;
    int nack_received = 0;
    int retransmits = 0;
    int pli_sent = 0;
    int pli_received = 0;
    int local_signal_port = 0;
    int local_media_port = 0;
    int remote_media_port = 0;
    double mse = 0.0;
    double loss_ratio = 0.0;
    /// 媒体模式名："none"（PCM）或 "mjpeg"/"h264"/"mpeg4"/"vp8"。
    std::string video_codec = "none";
    int video_frames_encoded = 0;   ///< 发送端编码成功帧数。
    int video_frames_decoded = 0;   ///< 接收端解码成功帧数。
    int video_decode_failures = 0;  ///< 接收端解码失败帧数。
    double psnr = 999.0;            ///< 视频最差 PSNR（MSE=0 记 999）；PCM 模式恒 999。
    std::size_t max_video_packet_bytes = 0;  ///< 最大单帧码流字节数（诊断/体积核对）。
};

// ---------------------------------------------------------------------------
// 小工具：日志（多线程共享 stdout 时避免交错）
// ---------------------------------------------------------------------------

inline std::mutex& LogMutex() {
    static std::mutex mutex;
    return mutex;
}

inline void LogLine(const std::string& line) {
    std::lock_guard<std::mutex> lock(LogMutex());
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
}

// ---------------------------------------------------------------------------
// 小工具：JSON（扁平字段，足够信令使用）
// ---------------------------------------------------------------------------

/// 从扁平 JSON 对象里取字符串字段；找不到返回 nullopt。
inline std::optional<std::string> JsonString(const std::string& json, const std::string& key) {
    const std::string pattern = "\"" + key + "\":\"";
    const auto pos = json.find(pattern);
    if (pos == std::string::npos) {
        return std::nullopt;
    }
    const auto begin = pos + pattern.size();
    const auto end = json.find('"', begin);
    if (end == std::string::npos) {
        return std::nullopt;
    }
    return json.substr(begin, end - begin);
}

// ---------------------------------------------------------------------------
// 小工具：PCM / RTP
// ---------------------------------------------------------------------------

/// 生成第 index 帧的 16-bit LE 单声道正弦 PCM（40 Hz 相位连续）。
inline std::vector<std::uint8_t> GenerateSineFrame(int index) {
    std::vector<std::uint8_t> pcm(kPcmBytesPerFrame);
    for (int i = 0; i < kSamplesPerFrame; ++i) {
        const double t = static_cast<double>(index * kSamplesPerFrame + i) / kAudioClockRate;
        const double value = 12000.0 * std::sin(2.0 * kPi * 440.0 * t);
        const auto sample = static_cast<std::int16_t>(std::lround(value));
        pcm[static_cast<std::size_t>(i) * 2] = static_cast<std::uint8_t>(sample & 0xFF);
        pcm[static_cast<std::size_t>(i) * 2 + 1] = static_cast<std::uint8_t>((sample >> 8) & 0xFF);
    }
    return pcm;
}

inline void WriteBe16(std::vector<std::uint8_t>* out, std::size_t offset, std::uint16_t value) {
    (*out)[offset] = static_cast<std::uint8_t>(value >> 8);
    (*out)[offset + 1] = static_cast<std::uint8_t>(value & 0xFF);
}

inline void WriteBe32(std::vector<std::uint8_t>* out, std::size_t offset, std::uint32_t value) {
    (*out)[offset] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
    (*out)[offset + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    (*out)[offset + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    (*out)[offset + 3] = static_cast<std::uint8_t>(value & 0xFF);
}

inline std::uint16_t ReadBe16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) | data[1]);
}

inline std::uint32_t ReadBe32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) | (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) | static_cast<std::uint32_t>(data[3]);
}

/// 构造 12 字节 RTP 头 + payload；`payload_type` 默认音频 96，视频传 97。
inline std::vector<std::uint8_t> BuildRtp(std::uint16_t seq, std::uint32_t timestamp,
                                          const std::vector<std::uint8_t>& payload,
                                          std::uint16_t payload_type = kRtpPayloadType) {
    std::vector<std::uint8_t> packet(12 + payload.size());
    packet[0] = 0x80;  // V=2, P=0, X=0, CC=0
    packet[1] = static_cast<std::uint8_t>(payload_type);
    WriteBe16(&packet, 2, seq);
    WriteBe32(&packet, 4, timestamp);
    WriteBe32(&packet, 8, kFixedSsrc);
    std::memcpy(packet.data() + 12, payload.data(), payload.size());
    return packet;
}

struct RtpView {
    std::uint16_t seq = 0;
    std::uint32_t timestamp = 0;
    std::vector<std::uint8_t> payload;
};

inline std::optional<RtpView> ParseRtp(const std::vector<std::uint8_t>& packet) {
    if (packet.size() < 12 || (packet[0] >> 6) != 2) {
        return std::nullopt;
    }
    RtpView view;
    view.seq = ReadBe16(packet.data() + 2);
    view.timestamp = ReadBe32(packet.data() + 4);
    view.payload.assign(packet.begin() + 12, packet.end());
    return view;
}

// ---------------------------------------------------------------------------
// 小工具：RTCP PLI / NACK
// ---------------------------------------------------------------------------

/// PLI：V=2/FMT=1/PT=205/length=2，共 12 字节（RFC 4585 §6.3.1）。
inline std::vector<std::uint8_t> BuildPli() {
    std::vector<std::uint8_t> rtcp(12);
    rtcp[0] = 0x82;  // V=2, FMT=2 = PLI (RFC 4585 §6.3.1)
    rtcp[1] = 205;
    rtcp[2] = 0;
    rtcp[3] = 2;
    WriteBe32(&rtcp, 4, kFeedbackSsrc);
    WriteBe32(&rtcp, 8, kFixedSsrc);
    return rtcp;
}

struct RtcpFeedback {
    int pli = 0;
    std::vector<std::uint16_t> lost_seqs;
};

/// 解析对端反馈：PLI 计入 pli，NACK 展开 lost_seqs。
inline RtcpFeedback ParseFeedback(const std::vector<std::uint8_t>& datagram) {
    RtcpFeedback feedback;
    // PLI 是 12 字节裸块（PT=205、FMT=2）。media::ParseCompound 只把 FMT=1 识别为
    // NACK，FMT=2 会落进 raw 分支——这里先按线格式直接识别，避免解析歧义。
    if (datagram.size() == 12 && datagram[1] == 205 && (datagram[0] & 0x1F) == 2) {
        feedback.pli += 1;
        return feedback;
    }
    std::vector<media::RtcpPacket> blocks;
    if (!media::ParseCompound(datagram.data(), datagram.size(), &blocks)) {
        return feedback;
    }
    for (const auto& block : blocks) {
        if (const auto* nack = std::get_if<media::NackPacket>(&block.body)) {
            feedback.lost_seqs.insert(feedback.lost_seqs.end(), nack->lost_seqs.begin(),
                                      nack->lost_seqs.end());
        } else if (const auto* raw = std::get_if<media::RtcpRawPacket>(&block.body)) {
            if (raw->payload_type == 205 && raw->count == 1) {
                feedback.pli += 1;
            }
        }
    }
    return feedback;
}

// ---------------------------------------------------------------------------
// 小工具：DTLS 记录判别 + RFC 5764 §4.2 密钥切分
// ---------------------------------------------------------------------------

/// 小写 hex（不带分隔符）；用于打印双方导出的密钥前 8 字节。
inline std::string HexBytes(const std::uint8_t* data, std::size_t size) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        hex.push_back(kHex[data[i] >> 4U]);
        hex.push_back(kHex[data[i] & 0x0FU]);
    }
    return hex;
}

inline std::string HexBytes(const std::vector<std::uint8_t>& bytes) {
    return HexBytes(bytes.data(), bytes.size());
}

/// 判断一个 UDP 数据报是否是 DTLS 记录（RFC 6347 §4：content_type 20..25、version 0xFE**）。
/// 握手完成后媒体阶段仍可能收到对端重传的 DTLS 记录，必须交给 DtlsTransport 而不是 SRTP。
inline bool IsDtlsRecord(const std::vector<std::uint8_t>& datagram) {
    return datagram.size() >= 13 && datagram[0] >= 20 && datagram[0] <= 25 && datagram[1] == 0xFE;
}

/**
 * @brief 按 RFC 5764 §4.2 把 exporter 输出切成四段 SRTP 密钥材料。
 *
 * @details 切分顺序固定为 client_key → server_key → client_salt → server_salt，
 *          与 `media::ExportSrtpKeys` 的实现一致（那个函数从 48 字节 master_secret
 *          出发；本 demo 直接使用 libssl `SSL_export_keying_material` 的 60 字节
 *          输出，两者同为 `EXTRACTOR-dtls_srtp` + 无 context，长度由 profile 决定）。
 *          长度按 profile 计算而不是硬编码 60，避免换 profile 时静默错位。
 */
inline bool SplitDtlsSrtpKeyingMaterial(const std::vector<std::uint8_t>& material,
                                        media::SrtpProtectionProfile profile,
                                        media::SrtpKeyingMaterial* out) {
    const std::size_t key = media::SrtpMasterKeyBytes(profile);
    const std::size_t salt = media::SrtpMasterSaltBytes(profile);
    if (out == nullptr || material.size() != media::SrtpKeyingMaterialBytes(profile)) {
        return false;
    }
    out->Clear();
    out->profile = profile;
    const auto k = static_cast<std::ptrdiff_t>(key);
    const auto s = static_cast<std::ptrdiff_t>(salt);
    out->client_write_master_key.assign(material.begin(), material.begin() + k);
    out->server_write_master_key.assign(material.begin() + k, material.begin() + 2 * k);
    out->client_write_master_salt.assign(material.begin() + 2 * k, material.begin() + 2 * k + s);
    out->server_write_master_salt.assign(material.begin() + 2 * k + s, material.end());
    return out->total_bytes() == material.size();
}

// ---------------------------------------------------------------------------
// 小工具：POSIX socket
// ---------------------------------------------------------------------------

inline bool SetSocketTimeout(int fd, int option, int timeout_ms) {
    timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    return ::setsockopt(fd, SOL_SOCKET, option, &tv, sizeof(tv)) == 0;
}

inline int BindUdp(const p2p::Endpoint& local, p2p::Endpoint* bound) {
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        return -1;
    }
    if (::bind(fd, local.sockaddr_ptr(), local.sockaddr_length()) != 0) {
        ::close(fd);
        return -1;
    }
    sockaddr_storage addr{};
    socklen_t length = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &length) != 0) {
        ::close(fd);
        return -1;
    }
    *bound = p2p::Endpoint::FromSockaddr(reinterpret_cast<const sockaddr*>(&addr), length);
    return fd;
}

inline int ListenTcp(const p2p::Endpoint& local, p2p::Endpoint* bound) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (::bind(fd, local.sockaddr_ptr(), local.sockaddr_length()) != 0 || ::listen(fd, 1) != 0) {
        ::close(fd);
        return -1;
    }
    sockaddr_storage addr{};
    socklen_t length = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &length) != 0) {
        ::close(fd);
        return -1;
    }
    *bound = p2p::Endpoint::FromSockaddr(reinterpret_cast<const sockaddr*>(&addr), length);
    return fd;
}

inline int AcceptWithTimeout(int listen_fd, int timeout_ms) {
    pollfd pfd{};
    pfd.fd = listen_fd;
    pfd.events = POLLIN;
    if (::poll(&pfd, 1, timeout_ms) <= 0) {
        return -1;
    }
    return ::accept(listen_fd, nullptr, nullptr);
}

inline int ConnectWithRetry(const p2p::Endpoint& remote, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) {
            return -1;
        }
        if (::connect(fd, remote.sockaddr_ptr(), remote.sockaddr_length()) == 0) {
            return fd;
        }
        ::close(fd);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return -1;
}

inline bool SendAll(int fd, const std::string& data) {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t n = ::send(fd, data.data() + offset, data.size() - offset, MSG_NOSIGNAL);
        if (n <= 0) {
            return false;
        }
        offset += static_cast<std::size_t>(n);
    }
    return true;
}

inline bool SendLine(int fd, const std::string& line) {
    return SendAll(fd, line + "\n");
}

/// 逐字节读一行（信令消息只有几百字节），超时返回 false。
inline bool RecvLine(int fd, std::string* line, int timeout_ms) {
    line->clear();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        const int remaining = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                   deadline - std::chrono::steady_clock::now())
                                                   .count());
        if (::poll(&pfd, 1, std::max(remaining, 0)) <= 0) {
            return false;
        }
        char ch = 0;
        const ssize_t n = ::recv(fd, &ch, 1, 0);
        if (n <= 0) {
            return false;
        }
        if (ch == '\n') {
            return true;
        }
        line->push_back(ch);
    }
    return false;
}

/// 收一个 UDP 数据报；返回字节数，0 = 超时，-1 = 错误。
inline int RecvDatagram(int fd, std::vector<std::uint8_t>* out, p2p::Endpoint* from,
                        int timeout_ms) {
    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLIN;
    const int ready = ::poll(&pfd, 1, timeout_ms);
    if (ready <= 0) {
        return ready;
    }
    // 视频单帧（64x48 MJPEG/H.264 关键帧）可达数 KB，缓冲必须大于单包，
    // 否则 recvfrom 截断后 SRTP 认证失败会被误判成密钥错误。
    std::uint8_t buffer[65536];
    sockaddr_storage addr{};
    socklen_t length = sizeof(addr);
    const ssize_t n =
        ::recvfrom(fd, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&addr), &length);
    if (n <= 0) {
        return -1;
    }
    out->assign(buffer, buffer + n);
    if (from != nullptr) {
        *from = p2p::Endpoint::FromSockaddr(reinterpret_cast<const sockaddr*>(&addr), length);
    }
    return static_cast<int>(n);
}

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------

/**
 * @brief 一次 WebRTC 最小会话（单线程驱动，Prepare 后可交给独立线程 Run）。
 *
 * 职责：TCP 信令交换、host 候选解析、SRTP 密钥安装、PCM 收发、RTCP 反馈。
 * 不变量：`Run()` 返回后 socket 已关闭，结果通过 `SessionResult` 返回。
 */
class Session {
  public:
    explicit Session(SessionConfig config) : config_(std::move(config)) {}

    ~Session() { Close(); }

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    /// 预绑定 UDP 媒体 socket；offerer 额外建立 TCP 监听并返回实际端口。
    bool Prepare() {
        if (prepared_) {
            return true;
        }
        const auto local = p2p::Endpoint::FromIPv4(config_.host, 0);
        udp_fd_ = BindUdp(local, &media_endpoint_);
        if (udp_fd_ < 0) {
            error_ = "bind udp failed";
            return false;
        }
        local_candidate_.type = p2p::CandidateType::kHost;
        local_candidate_.endpoint = media_endpoint_;
        local_candidate_.base = media_endpoint_;
        local_candidate_.foundation =
            p2p::MakeFoundation(local_candidate_.type, local_candidate_.base);
        local_candidate_.priority = p2p::ComputeCandidatePriority(local_candidate_.type);

        if (config_.role == Role::kOfferer) {
            listen_fd_ = ListenTcp(p2p::Endpoint::FromIPv4(config_.host, config_.signal_port),
                                   &signal_endpoint_);
            if (listen_fd_ < 0) {
                error_ = "listen tcp failed";
                return false;
            }
        }
        prepared_ = true;
        return true;
    }

    std::uint16_t signal_port() const noexcept { return signal_endpoint_.port(); }
    std::uint16_t media_port() const noexcept { return media_endpoint_.port(); }

    /// 完整会话：信令 → ICE → DTLS 占位 → SRTP → 媒体 → RTCP。
    SessionResult Run() {
        SessionResult result;
        if (!Prepare()) {
            result.error = error_;
            return result;
        }
        result.local_signal_port = signal_endpoint_.port();
        result.local_media_port = media_endpoint_.port();
        Log("signal", std::string("role=") + RoleName(config_.role) + " media-port=" +
                          std::to_string(media_endpoint_.port()) + " signal-port=" +
                          std::to_string(result.local_signal_port));

        if (!ExchangeSignaling(&result)) {
            return result;
        }
        if (!remote_endpoint_.has_value() || !remote_endpoint_->valid()) {
            result.error = "no remote candidate";
            return result;
        }
        result.remote_media_port = remote_endpoint_->port();
        Log("ice", "local host candidate: " + local_candidate_.ToLine());
        Log("ice", "remote candidate: " + remote_candidate_line_);
        Log("ice", "connected (host pair, STUN binding skipped: TODO T2-2)");

        if (!RunDtlsHandshake(&result)) {
            return result;
        }
        // 双方都完成 DTLS 后再开媒体：用既有 TCP 通道做 barrier，并对比两端导出的
        // 密钥前 8 字节（hex + memcmp）——不一致说明 exporter/切分有 bug，直接失败。
        if (!ExchangeDtlsReady(&result)) {
            return result;
        }
        if (!InstallSrtp(&result)) {
            return result;
        }

        if (!PrepareMediaCodec(&result)) {
            return result;
        }
        if (config_.role == Role::kOfferer) {
            RunSender(&result);
        } else {
            RunReceiver(&result);
        }
        Close();
        const bool sender_ok =
            result.frames_sent == config_.frames &&
            (!config_.video_codec.has_value() || result.video_frames_encoded == config_.frames);
        // 视频门限在 RunReceiver 收尾处写入 psnr/video_decode_failures；PCM 保持
        // 「逐字节一致 + 无 mismatch」的旧判定（默认路径行为不变）。
        const bool receiver_ok =
            result.frames_decoded == config_.frames && result.payload_mismatches == 0 &&
            (!config_.video_codec.has_value() ||
             (result.video_decode_failures == 0 && result.psnr >= kMinVideoPsnr));
        result.ok = result.error.empty() &&
                    (config_.role == Role::kOfferer ? sender_ok : receiver_ok);
        return result;
    }

  private:
    using Clock = std::chrono::steady_clock;

    void Log(const char* tag, const std::string& message) const {
        if (!config_.verbose) {
            return;
        }
        LogLine(std::string("[") + RoleName(config_.role) + "][" + tag + "] " + message);
    }

    void Close() {
        if (conn_fd_ >= 0) {
            ::close(conn_fd_);
            conn_fd_ = -1;
        }
        if (listen_fd_ >= 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
        if (udp_fd_ >= 0) {
            ::close(udp_fd_);
            udp_fd_ = -1;
        }
    }

    std::string MakeOfferOrAnswer(const char* type) const {
        // `video` 字段是 demo 的「媒体协商」：两端必须一致，否则 answerer 直接拒绝，
        // 避免一端发 H.264、另一端按 PCM 解析却只表现为「0 帧超时」。
        return std::string("{\"type\":\"") + type + "\",\"video\":\"" + MediaModeName() +
               "\",\"ufrag\":\"mini1\",\"pwd\":\"minipwd-" +
               std::to_string(media_endpoint_.port()) + "\",\"fingerprint\":\"sha-256 " +
               "00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF" +
               "\"}";
    }

    std::string MakeCandidateLine() const {
        return "{\"type\":\"candidate\",\"candidate\":\"" + local_candidate_.ToLine() + "\"}";
    }

    bool ExchangeSignaling(SessionResult* result) {
        if (config_.role == Role::kOfferer) {
            Log("signal", "listening on 127.0.0.1:" + std::to_string(signal_endpoint_.port()));
            conn_fd_ = AcceptWithTimeout(listen_fd_, 5000);
            if (conn_fd_ < 0) {
                result->error = "accept failed";
                return false;
            }
            Log("signal", "peer connected");
            if (!SendLine(conn_fd_, MakeOfferOrAnswer("offer")) ||
                !SendLine(conn_fd_, MakeCandidateLine()) ||
                !SendLine(conn_fd_, "{\"type\":\"end-of-candidates\"}")) {
                result->error = "send offer failed";
                return false;
            }
            std::string answer;
            std::string candidate;
            std::string end;
            if (!RecvLine(conn_fd_, &answer, 5000) || !RecvLine(conn_fd_, &candidate, 5000) ||
                !RecvLine(conn_fd_, &end, 5000)) {
                result->error = "recv answer failed";
                return false;
            }
            if (JsonString(answer, "type").value_or("") != "answer") {
                result->error = "unexpected signaling message: " + answer;
                return false;
            }
            return ParseRemoteCandidate(candidate, result);
        }

        conn_fd_ = ConnectWithRetry(p2p::Endpoint::FromIPv4(config_.host, config_.connect_port), 5000);
        if (conn_fd_ < 0) {
            result->error = "connect failed";
            return false;
        }
        std::string offer;
        if (!RecvLine(conn_fd_, &offer, 5000)) {
            result->error = "recv offer failed";
            return false;
        }
        if (JsonString(offer, "type").value_or("") != "offer") {
            result->error = "unexpected signaling message: " + offer;
            return false;
        }
        const std::string peer_video = JsonString(offer, "video").value_or("none");
        if (peer_video != MediaModeName()) {
            result->error =
                "video codec mismatch: offer=" + peer_video + " local=" + MediaModeName();
            return false;
        }
        Log("signal", "offer received (ufrag=" + JsonString(offer, "ufrag").value_or("?") + ")");
        if (!SendLine(conn_fd_, MakeOfferOrAnswer("answer")) ||
            !SendLine(conn_fd_, MakeCandidateLine()) ||
            !SendLine(conn_fd_, "{\"type\":\"end-of-candidates\"}")) {
            result->error = "send answer failed";
            return false;
        }
        std::string candidate;
        std::string end;
        if (!RecvLine(conn_fd_, &candidate, 5000) || !RecvLine(conn_fd_, &end, 5000)) {
            result->error = "recv candidate failed";
            return false;
        }
        if (!ParseRemoteCandidate(candidate, result)) {
            return false;
        }
        Log("signal", "offer-answer done");
        return true;
    }

    bool ParseRemoteCandidate(const std::string& message, SessionResult* result) {
        const auto line = JsonString(message, "candidate");
        if (!line.has_value()) {
            result->error = "candidate field missing: " + message;
            return false;
        }
        const auto parsed = p2p::Candidate::Parse(*line);
        if (!parsed.has_value() || !parsed->endpoint.valid()) {
            result->error = "candidate parse failed: " + *line;
            return false;
        }
        remote_candidate_line_ = line->c_str();
        remote_endpoint_ = parsed->endpoint;
        return true;
    }

    /// 用 DTLS 导出的密钥安装 SRTP：offerer 发 client_write、收 server_write（反之亦然）。
    bool InstallSrtp(SessionResult* result) {
        const bool is_client = config_.role == Role::kOfferer;
        const auto& send_key =
            is_client ? dtls_keys_.client_write_master_key : dtls_keys_.server_write_master_key;
        const auto& send_salt =
            is_client ? dtls_keys_.client_write_master_salt : dtls_keys_.server_write_master_salt;
        const auto& recv_key =
            is_client ? dtls_keys_.server_write_master_key : dtls_keys_.client_write_master_key;
        const auto& recv_salt =
            is_client ? dtls_keys_.server_write_master_salt : dtls_keys_.client_write_master_salt;
        if (!send_srtp_.SetMasterKey(send_key.data(), send_key.size(), send_salt.data(),
                                     send_salt.size()) ||
            !recv_srtp_.SetMasterKey(recv_key.data(), recv_key.size(), recv_salt.data(),
                                     recv_salt.size())) {
            result->error = "install srtp keys failed";
            return false;
        }
        Log("srtp", std::string("keys installed from DTLS exporter, send=") +
                        (is_client ? "client_write" : "server_write") + " recv=" +
                        (is_client ? "server_write" : "client_write"));
        return true;
    }

    /// 当前媒体模式名（"none" 或视频 codec 名），用于日志与信令一致性检查。
    const char* MediaModeName() const noexcept {
        return config_.video_codec.has_value() ? media::VideoCodecIdName(*config_.video_codec)
                                               : "none";
    }

    /// 是否已启用真实视频编解码（false = 合成 PCM 旧路径）。
    bool IsVideo() const noexcept { return config_.video_codec.has_value(); }

    /// 视频 RTP 时间戳：90 kHz / 30 fps = 3000/帧；PCM 保持 160 样本/帧。
    std::uint32_t MediaTimestamp(int index) const noexcept {
        return IsVideo() ? static_cast<std::uint32_t>(index) * (kVideoClockRate / kVideoFps)
                         : static_cast<std::uint32_t>(index) * kSamplesPerFrame;
    }

    /// 媒体发送节奏：视频 30 fps（33 ms），PCM 20 ms。
    int FrameIntervalMs() const noexcept { return IsVideo() ? 1000 / kVideoFps : kFrameMs; }

    /// 视频 PT=97；PCM 沿用 96。
    std::uint16_t MediaPayloadType() const noexcept {
        return IsVideo() ? kVideoPayloadType : kRtpPayloadType;
    }

    /**
     * @brief 按 `config_.video_codec` 创建编码器（offerer）或解码器（answerer）。
     *
     * @details 先用 `ProbeVideoCodecAvailability()` 探后端：不可用返回 false 并写
     *          `result->error`（demo/e2e 据此 SKIP 或报错，而不是把空码流当成功）。
     *          创建失败（配置非法 / avcodec_open2 失败）同样判失败，**绝不静默回退
     *          到 PCM**——否则 `--video=h264` 实际跑旧路径，测试会假绿。
     */
    bool PrepareMediaCodec(SessionResult* result) {
        if (!config_.video_codec.has_value()) {
            return true;
        }
        const media::VideoCodecId id = *config_.video_codec;
        result->video_codec = media::VideoCodecIdName(id);
        const auto availability = media::ProbeVideoCodecAvailability();
        bool available = false;
        switch (id) {
            case media::VideoCodecId::kH264:
                available = availability.h264;
                break;
            case media::VideoCodecId::kMjpeg:
                available = availability.mjpeg;
                break;
            case media::VideoCodecId::kMpeg4:
                available = availability.mpeg4;
                break;
            case media::VideoCodecId::kVp8:
                available = availability.vp8;
                break;
        }
        if (!available) {
            result->error = std::string("video codec backend unavailable: ") +
                            media::VideoCodecIdName(id);
            return false;
        }
        if (config_.role == Role::kOfferer) {
            media::VideoCodecConfig codec_config;
            codec_config.id = id;
            codec_config.width = kVideoWidth;
            codec_config.height = kVideoHeight;
            codec_config.fps = kVideoFps;
            codec_config.bitrate = 1'000'000;  // 64x48@30fps 足够；只为演示真实码流
            codec_config.gop = 30;
            codec_config.quality = 2;  // MJPEG qscale：64x48 小图需要更高质量才能稳过 30 dB
            codec_config.low_latency = true;
            encoder_ = media::VideoCodec::CreateEncoder(codec_config);
            if (encoder_ == nullptr) {
                result->error = std::string("create video encoder failed: ") +
                                media::VideoCodecIdName(id);
                return false;
            }
            Log("media", std::string("video encoder ready codec=") + encoder_->Name() +
                             " size=" + std::to_string(kVideoWidth) + "x" +
                             std::to_string(kVideoHeight) + " fps=" + std::to_string(kVideoFps));
        } else {
            decoder_ = media::VideoCodec::CreateDecoder(id, kVideoWidth, kVideoHeight);
            if (decoder_ == nullptr) {
                result->error = std::string("create video decoder failed: ") +
                                media::VideoCodecIdName(id);
                return false;
            }
            Log("media", std::string("video decoder ready codec=") + decoder_->Name());
        }
        Log("media", std::string("video media mode enabled codec=") + MediaModeName());
        return true;
    }

    /// 把 memory BIO 里待发的 DTLS 记录全部 sendto 到对端媒体端口。
    /// `DrainOutgoing` 在队列空时返回 kWrongState；缓冲不足时翻倍重试（不出队）。
    void FlushDtlsOutgoing() {
        if (dtls_ == nullptr) {
            return;
        }
        std::vector<std::uint8_t> buffer(2048);
        for (;;) {
            std::size_t size = 0;
            const auto status = dtls_->DrainOutgoing(buffer.data(), buffer.size(), &size);
            if (status == media::DtlsStatus::kBufferTooSmall && buffer.size() < 65536) {
                buffer.resize(buffer.size() * 2);
                continue;
            }
            if (status != media::DtlsStatus::kOk) {
                return;
            }
            SendToRemote(std::vector<std::uint8_t>(
                buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(size)));
        }
    }

    /**
     * @brief 在已打通的 UDP 媒体通道上跑 DTLS 1.2 握手，完成后导出 RFC 5764 密钥。
     *
     * @details 角色映射：offerer = DTLS client（SDP `a=setup:active`）、
     *          answerer = DTLS server（`a=setup:passive`）。两端都用 PSK 模式
     *          （RFC 4279 + RFC 5489），identity 固定、密钥取 `config_.psk` 的字节。
     *          握手记录用 memory BIO 搬运：`DrainOutgoing()` → `sendto` 对端媒体端口，
     *          `recvfrom` → `Receive()`，`Step()` 驱动重传定时器，直到 `kConnected`。
     *          完成后导出 60 字节 `EXTRACTOR-dtls_srtp`（无 context），按
     *          RFC 5764 §4.2 切成四段装进 `dtls_keys_`。
     *
     * @return true = 已连接且密钥已切分；false = 失败，`result->error` 已填。
     */
    bool RunDtlsHandshake(SessionResult* result) {
        if (!media::DtlsBackendAvailable()) {
            result->error = "dtls backend unavailable (build without libssl)";
            return false;
        }
        const bool is_client = config_.role == Role::kOfferer;
        // PSK 的 key 直接取字符串字节（demo 约定）；生产由 G2 提供二进制 PSK。
        std::vector<std::uint8_t> psk_key(config_.psk.begin(), config_.psk.end());
        media::DtlsPskCredentials psk{kDtlsPskIdentity, psk_key};
        media::DtlsConfig dtls_config;
        dtls_config.role = is_client ? media::DtlsRole::kClient : media::DtlsRole::kServer;
        dtls_config.srtp_profiles = {kSrtpProfile};
        dtls_config.psk = &psk;
        if (media::ValidateDtlsConfig(dtls_config) != media::DtlsStatus::kOk) {
            result->error = "dtls config invalid (empty psk?)";
            return false;
        }
        dtls_ = media::CreateDtlsTransport();
        if (dtls_ == nullptr) {
            result->error = "dtls transport creation failed";
            return false;
        }
        const auto started = dtls_->Start(dtls_config);
        if (started != media::DtlsStatus::kOk) {
            result->error = std::string("dtls start failed: ") + media::DtlsStatusName(started);
            return false;
        }
        Log("dtls", std::string("handshake start role=") + (is_client ? "client" : "server") +
                        " psk-identity=" + kDtlsPskIdentity +
                        " profile=" + media::SrtpProtectionProfileName(kSrtpProfile));

        const auto deadline =
            Clock::now() + std::chrono::milliseconds(config_.dtls_handshake_timeout_ms);
        int rounds = 0;
        while (Clock::now() < deadline) {
            FlushDtlsOutgoing();  // ClientHello / ServerHello / Finished 等握手记录
            if (dtls_->state() == media::DtlsState::kConnected) {
                break;
            }
            if (dtls_->state() == media::DtlsState::kFailed) {
                result->dtls_handshake_rounds = rounds;
                result->error = "dtls handshake failed (psk/identity mismatch or bad record)";
                return false;
            }
            std::vector<std::uint8_t> datagram;
            const int n = RecvDatagram(udp_fd_, &datagram, nullptr, 10);
            if (n > 0 && IsDtlsRecord(datagram)) {
                dtls_->Receive(datagram.data(), datagram.size());
            }
            dtls_->Step();
            ++rounds;
        }
        result->dtls_handshake_rounds = rounds;
        if (dtls_->state() != media::DtlsState::kConnected) {
            result->error = "dtls handshake timeout after " +
                            std::to_string(config_.dtls_handshake_timeout_ms) + "ms";
            return false;
        }
        FlushDtlsOutgoing();  // client 最后一条 flight（含 Finished）必须在首帧媒体前发出

        std::vector<std::uint8_t> material(media::SrtpKeyingMaterialBytes(kSrtpProfile), 0);
        const auto exported = dtls_->ExportKeyingMaterial(media::kDtlsSrtpExporterLabel, nullptr, 0,
                                                          false, material.data(), material.size());
        if (exported != media::DtlsStatus::kOk) {
            result->error = std::string("dtls export failed: ") + media::DtlsStatusName(exported);
            return false;
        }
        if (!SplitDtlsSrtpKeyingMaterial(material, kSrtpProfile, &dtls_keys_)) {
            result->error = "dtls keying material split failed";
            return false;
        }
        result->dtls_connected = true;
        result->dtls_srtp_key_hex = HexBytes(material.data(), 8);
        Log("dtls", "handshake complete rounds=" + std::to_string(rounds) +
                        " srtp-profile=" + media::SrtpProtectionProfileName(dtls_keys_.profile) +
                        " keying-material=" + std::to_string(material.size()) + "B");
        Log("dtls",
            "srtp keys client-key=" + HexBytes(dtls_keys_.client_write_master_key.data(), 8) +
                " server-key=" + HexBytes(dtls_keys_.server_write_master_key.data(), 8));
        Log("dtls",
            "srtp salts client-salt=" + HexBytes(dtls_keys_.client_write_master_salt.data(), 8) +
                " server-salt=" + HexBytes(dtls_keys_.server_write_master_salt.data(), 8));
        Log("dtls", "exported EXTRACTOR-dtls_srtp first8=" + result->dtls_srtp_key_hex +
                        " (RFC 5764 §4.2)");
        return true;
    }

    /**
     * @brief 用既有 TCP 信令做「双方 DTLS 都完成」的 barrier，并对比密钥前 8 字节。
     *
     * @details DTLS 没有「对端已 connected」的应用层通知：server 收到 client 的
     *          Finished 才算完成，而 client 早已 connected。若 client 立即开始发
     *          SRTP，这些包会落在 server 仍在握手的窗口里（被 IsDtlsRecord 过滤丢弃）。
     *          这里用已建立的 TCP 连接交换 `{"type":"dtls-ready","key":"<hex>"}`：
     *          两端都进入媒体阶段后再发第一帧。同时把两端导出的密钥前 8 字节做
     *          `memcmp`——不一致直接失败，不允许「各用不同密钥静默跑完」。
     *
     * @note demo-only：hex 只用于本机自检日志/断言；生产只交换「是否就绪」，
     *       绝不在信令里传密钥材料。
     */
    bool ExchangeDtlsReady(SessionResult* result) {
        const std::string mine =
            std::string("{\"type\":\"dtls-ready\",\"key\":\"") + result->dtls_srtp_key_hex + "\"}";
        std::string peer;
        if (config_.role == Role::kOfferer) {
            if (!SendLine(conn_fd_, mine) || !RecvLine(conn_fd_, &peer, 3000)) {
                result->error = "dtls-ready exchange failed (offerer)";
                return false;
            }
        } else {
            if (!RecvLine(conn_fd_, &peer, 3000) || !SendLine(conn_fd_, mine)) {
                result->error = "dtls-ready exchange failed (answerer)";
                return false;
            }
        }
        const auto peer_key = JsonString(peer, "key");
        if (!peer_key.has_value() || peer_key->size() != result->dtls_srtp_key_hex.size()) {
            result->error = "dtls-ready reply malformed: " + peer;
            return false;
        }
        const int memcmp_result =
            std::memcmp(peer_key->data(), result->dtls_srtp_key_hex.data(), peer_key->size());
        result->dtls_key_memcmp = memcmp_result;
        Log("dtls", "peer exported key first8=" + *peer_key +
                        " local=" + result->dtls_srtp_key_hex +
                        " memcmp=" + std::to_string(memcmp_result));
        if (memcmp_result != 0) {
            result->error = "dtls srtp keying material mismatch (local=" +
                            result->dtls_srtp_key_hex + " peer=" + *peer_key + ")";
            return false;
        }
        Log("dtls", "both sides exported identical keying material (memcmp==0)");
        return true;
    }

    bool SendToRemote(const std::vector<std::uint8_t>& datagram) {
        if (!remote_endpoint_.has_value()) {
            return false;
        }
        const ssize_t n = ::sendto(udp_fd_, datagram.data(), datagram.size(), 0,
                                   remote_endpoint_->sockaddr_ptr(),
                                   remote_endpoint_->sockaddr_length());
        return n == static_cast<ssize_t>(datagram.size());
    }

    void SendPli(SessionResult* result) {
        const auto pli = BuildPli();
        if (SendToRemote(pli)) {
            result->pli_sent += 1;
            Log("rtcp", "PLI sent (request keyframe)");
        }
    }

    void SendNack(const std::vector<std::uint16_t>& lost, SessionResult* result) {
        media::NackPacket nack;
        nack.sender_ssrc = kFeedbackSsrc;
        nack.media_ssrc = kFixedSsrc;
        nack.lost_seqs = lost;
        const auto rtcp = media::EncodeNackRtcp(nack.sender_ssrc, nack.media_ssrc, nack.lost_seqs);
        if (!rtcp.empty() && SendToRemote(rtcp)) {
            result->nack_sent += 1;
            std::string seqs;
            for (const auto seq : lost) {
                seqs += std::to_string(seq) + " ";
            }
            Log("rtcp", "NACK sent for " + std::to_string(lost.size()) + " seq(s): " + seqs);
        }
    }

    /// 处理收到的 RTCP；返回 true 表示收到 PLI。
    bool HandleRtcp(const std::vector<std::vector<std::uint8_t>>& cache, SessionResult* result) {
        bool got_pli = false;
        while (true) {
            std::vector<std::uint8_t> datagram;
            const int n = RecvDatagram(udp_fd_, &datagram, nullptr, 0);
            if (n <= 0 || datagram.size() < 2 || datagram[1] < 200) {
                break;
            }
            const auto feedback = ParseFeedback(datagram);
            if (feedback.pli > 0) {
                got_pli = true;
                result->pli_received += feedback.pli;
                Log("rtcp",
                    "PLI received -> respond (audio: keyframe request acknowledged, no retransmit)");
            }
            for (const auto seq : feedback.lost_seqs) {
                Retransmit({seq}, cache, result);
            }
        }
        return got_pli;
    }

    void Retransmit(const std::vector<std::uint16_t>& seqs,
                    const std::vector<std::vector<std::uint8_t>>& cache, SessionResult* result) {
        for (const auto seq : seqs) {
            const int index = static_cast<int>(seq) - static_cast<int>(kInitialSeq);
            if (index < 0 || index >= static_cast<int>(cache.size()) || cache[index].empty()) {
                continue;
            }
            const auto plain =
                BuildRtp(seq, MediaTimestamp(index), cache[index], MediaPayloadType());
            const auto protected_packet = send_srtp_.Protect(plain, 0, seq);
            if (!protected_packet.empty() && SendToRemote(protected_packet)) {
                result->retransmits += 1;
                Log("media", "retransmit seq=" + std::to_string(seq) + " (NACK response)");
            }
        }
        if (result->retransmits > 0) {
            Log("cc", "loss observed: target 128000 -> 64000 bps (simplified feedback)");
        }
    }

    /// 生成第 index 帧的媒体负载：PCM 正弦，或视频编码后的裸码流。
    /// 视频编码失败返回空（调用方据此写 error 并中止发送，不静默跳过）。
    std::vector<std::uint8_t> MakeMediaPayload(int index, SessionResult* result) {
        if (!IsVideo()) {
            return GenerateSineFrame(index);
        }
        const media::VideoFrame source = media::MakeGradientTestFrame(
            kVideoWidth, kVideoHeight, static_cast<std::uint32_t>(index + 1));
        media::VideoPacket packet;
        if (!encoder_->Encode(source, &packet) || packet.data.empty()) {
            result->error = std::string("video encode failed at frame ") + std::to_string(index) +
                            ": " + encoder_->LastError();
            return {};
        }
        ++result->video_frames_encoded;
        result->max_video_packet_bytes =
            std::max(result->max_video_packet_bytes, packet.data.size());
        return std::move(packet.data);
    }

    void RunSender(SessionResult* result) {
        std::vector<std::vector<std::uint8_t>> cache(static_cast<std::size_t>(config_.frames));
        const auto start = Clock::now();
        for (int i = 0; i < config_.frames; ++i) {
            cache[static_cast<std::size_t>(i)] = MakeMediaPayload(i, result);
            if (cache[static_cast<std::size_t>(i)].empty()) {
                return;  // 编码失败，error 已填
            }
            const auto seq = static_cast<std::uint16_t>(kInitialSeq + i);
            const auto plain = BuildRtp(seq, MediaTimestamp(i), cache[static_cast<std::size_t>(i)],
                                        MediaPayloadType());
            const auto protected_packet = send_srtp_.Protect(plain, 0, seq);
            if (protected_packet.empty()) {
                result->error = "srtp protect failed at frame " + std::to_string(i);
                return;
            }
            if (i == config_.drop_frame) {
                Log("media", "simulated drop frame=" + std::to_string(i) + " (waiting NACK)");
                result->frames_sent += 1;  // 模拟「已提交发送但网络丢失」
            } else if (!SendToRemote(protected_packet)) {
                result->error = "sendto failed at frame " + std::to_string(i);
                return;
            } else {
                result->frames_sent += 1;
            }
            if (HandleRtcp(cache, result)) {
                Log("media", "sender got PLI, keep sending remaining frames");
            }
            std::this_thread::sleep_until(start +
                                          std::chrono::milliseconds((i + 1) * FrameIntervalMs()));
        }
        Log("media", "sent " + std::to_string(result->frames_sent) + " frames (" +
                         std::to_string(config_.frames * FrameIntervalMs()) +
                         " ms), waiting feedback");
        if (IsVideo()) {
            Log("media", std::string("video codec=") + MediaModeName() + " encoded=" +
                             std::to_string(result->video_frames_encoded) +
                             " max-packet=" + std::to_string(result->max_video_packet_bytes) + "B");
        }

        const auto deadline = Clock::now() + std::chrono::milliseconds(1200);
        while (Clock::now() < deadline) {
            if (HandleRtcp(cache, result)) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        Log("cc", "target bitrate 128000 bps, loss ratio=" +
                      std::to_string(result->loss_ratio) + ", nack=" +
                      std::to_string(result->nack_received));
    }

    /// PCM 模式收尾：逐字节比对（mismatch 计数）+ 采样点 MSE（期望 0）。
    void ComparePcm(const std::vector<std::vector<std::uint8_t>>& payloads,
                    const std::vector<bool>& received, SessionResult* result) {
        double squared_error = 0.0;
        std::size_t compared = 0;
        for (int i = 0; i < config_.frames; ++i) {
            if (!received[static_cast<std::size_t>(i)]) {
                continue;
            }
            const auto expected = GenerateSineFrame(i);
            const auto& actual = payloads[static_cast<std::size_t>(i)];
            if (actual != expected) {
                ++result->payload_mismatches;
                continue;
            }
            for (std::size_t j = 0; j + 1 < actual.size(); j += 2) {
                const auto a = static_cast<std::int16_t>(actual[j] | (actual[j + 1] << 8));
                const auto e = static_cast<std::int16_t>(expected[j] | (expected[j + 1] << 8));
                const double diff = static_cast<double>(a) - static_cast<double>(e);
                squared_error += diff * diff;
                compared += 1;
            }
        }
        result->mse = compared == 0 ? 0.0 : squared_error / static_cast<double>(compared);
    }

    /**
     * @brief 视频模式收尾：逐帧解码并与发送端同源测试帧比较，取**最差** PSNR。
     *
     * @details 用最差而不是平均：任一帧解码损坏/花屏都必须让 PSNR 掉破门限，
     *          平均会被大量完好帧稀释。`frames_decoded` 在这里改写为「成功解码帧数」，
     *          与 PCM 模式「收到即可用」的语义对齐；解码失败单独计入
     *          `video_decode_failures`，不混进 RTP 层 `payload_mismatches`。
     */
    void CompareVideo(const std::vector<std::vector<std::uint8_t>>& payloads,
                      const std::vector<bool>& received, SessionResult* result) {
        double worst_psnr = 999.0;
        double worst_mse = 0.0;
        int decoded = 0;
        for (int i = 0; i < config_.frames; ++i) {
            if (!received[static_cast<std::size_t>(i)]) {
                continue;
            }
            const auto& payload = payloads[static_cast<std::size_t>(i)];
            media::VideoFrame frame;
            if (!decoder_->Decode(payload.data(), payload.size(), &frame)) {
                ++result->video_decode_failures;
                continue;
            }
            ++decoded;
            const media::VideoFrame reference = media::MakeGradientTestFrame(
                kVideoWidth, kVideoHeight, static_cast<std::uint32_t>(i + 1));
            const media::VideoQuality quality = media::MeasureI420(reference, frame);
            if (quality.psnr < worst_psnr) {
                worst_psnr = quality.psnr;
                worst_mse = quality.mse;
            }
        }
        result->video_frames_decoded = decoded;
        result->frames_decoded = decoded;
        result->psnr = worst_psnr;
        result->mse = worst_mse;
    }

    void RunReceiver(SessionResult* result) {
        const std::size_t total = static_cast<std::size_t>(config_.frames);
        std::vector<std::vector<std::uint8_t>> payloads(total);
        std::vector<bool> received(total, false);
        int decoded = 0;
        std::uint16_t expected_seq = kInitialSeq;
        const auto deadline = Clock::now() + std::chrono::milliseconds(config_.receive_timeout_ms);

        while (decoded < config_.frames && Clock::now() < deadline) {
            std::vector<std::uint8_t> datagram;
            const int n = RecvDatagram(udp_fd_, &datagram, nullptr, 200);
            if (n <= 0) {
                if (result->srtp_failures >= config_.frames && result->frames_received > 0) {
                    break;  // 全部包都解不开（错误的 PSK），提前结束避免空等
                }
                continue;
            }
            if (IsDtlsRecord(datagram)) {
                // 握手完成后对端仍可能重传 DTLS 记录（Finished/alert）：交给传输层读掉，
                // 绝不能计成 SRTP 解保护失败。
                if (dtls_ != nullptr) {
                    dtls_->Receive(datagram.data(), datagram.size());
                }
                continue;
            }
            if (datagram.size() < 2 || datagram[1] >= 200) {
                continue;  // 本端不预期 RTCP，丢弃
            }
            result->frames_received += 1;
            const std::uint16_t seq = ReadBe16(datagram.data() + 2);
            const std::uint32_t roc = roc_state_.EstimateIndex(seq) >> 16U;
            const auto plain = recv_srtp_.Unprotect(datagram, roc);
            if (!plain.has_value()) {
                result->srtp_failures += 1;
                continue;
            }
            roc_state_.Commit(seq);
            if (!replay_window_.Accept(media::MakeSrtpIndex(roc, seq))) {
                result->replay_rejected += 1;
                continue;
            }
            const auto rtp = ParseRtp(*plain);
            // 视频单帧长度可变（MJPEG 每帧独立、H.264/VP8 帧间差异大），只做上限
            // 校验；PCM 仍要求精确 320 字节，保持旧行为。
            const bool payload_size_ok =
                rtp.has_value() && !rtp->payload.empty() &&
                (IsVideo() ? rtp->payload.size() <= kMaxVideoPacketBytes
                           : rtp->payload.size() == kPcmBytesPerFrame);
            if (!payload_size_ok) {
                result->payload_mismatches += 1;
                continue;
            }
            const int index = static_cast<int>(seq) - static_cast<int>(kInitialSeq);
            if (index < 0 || index >= config_.frames || received[static_cast<std::size_t>(index)]) {
                continue;
            }
            received[static_cast<std::size_t>(index)] = true;
            payloads[static_cast<std::size_t>(index)] = rtp->payload;
            decoded += 1;
            if (seq > expected_seq) {
                std::vector<std::uint16_t> lost;
                for (std::uint16_t missing = expected_seq; missing < seq; ++missing) {
                    const int missing_index = static_cast<int>(missing) - static_cast<int>(kInitialSeq);
                    if (missing_index >= 0 && missing_index < config_.frames &&
                        !received[static_cast<std::size_t>(missing_index)]) {
                        lost.push_back(missing);
                    }
                }
                if (!lost.empty()) {
                    SendNack(lost, result);
                }
            }
            expected_seq = static_cast<std::uint16_t>(std::max<std::uint16_t>(expected_seq, seq + 1));
        }

        result->frames_decoded = decoded;
        if (IsVideo()) {
            CompareVideo(payloads, received, result);
        } else {
            ComparePcm(payloads, received, result);
        }
        result->loss_ratio =
            config_.frames == 0 ? 0.0
                                : static_cast<double>(config_.frames - decoded) / config_.frames;
        Log("media", "received " + std::to_string(result->frames_received) + ", decoded " +
                         std::to_string(decoded) + "/" + std::to_string(config_.frames) +
                         ", mismatches=" + std::to_string(result->payload_mismatches) +
                         ", srtp-failures=" + std::to_string(result->srtp_failures) +
                         ", mse=" + std::to_string(result->mse));
        if (IsVideo()) {
            Log("media", std::string("video codec=") + MediaModeName() + " decoded=" +
                             std::to_string(result->video_frames_decoded) +
                             " decode-failures=" + std::to_string(result->video_decode_failures) +
                             " psnr=" + std::to_string(result->psnr) + "dB mse=" +
                             std::to_string(result->mse));
        }
        Log("cc", "loss ratio=" + std::to_string(result->loss_ratio) +
                      (result->loss_ratio > 0.1 ? ", target 128000 -> 64000 bps (degrade)"
                                                : ", target 128000 bps"));
        SendPli(result);
    }

    SessionConfig config_;
    bool prepared_ = false;
    std::string error_;
    p2p::Candidate local_candidate_;
    std::string remote_candidate_line_;
    p2p::Endpoint media_endpoint_;
    p2p::Endpoint signal_endpoint_;
    std::optional<p2p::Endpoint> remote_endpoint_;
    int udp_fd_ = -1;
    int listen_fd_ = -1;
    int conn_fd_ = -1;
    /// DTLS 1.2 关联（libssl memory BIO 后端）；握手后保留以读掉残余记录。
    std::unique_ptr<media::DtlsTransport> dtls_;
    /// RFC 5764 §4.2 切好的四段密钥（安装到 send/recv 两个 SrtpSession）。
    media::SrtpKeyingMaterial dtls_keys_;
    media::SrtpSession send_srtp_{media::kAesCm128HmacSha1_80};
    media::SrtpSession recv_srtp_{media::kAesCm128HmacSha1_80};
    media::SrtpRocState roc_state_;
    media::SrtpReplayWindow replay_window_;
    /// 视频方向实例：offerer 只建编码器、answerer 只建解码器（未启用视频时为空）。
    std::unique_ptr<media::VideoCodec> encoder_;
    std::unique_ptr<media::VideoCodec> decoder_;
};

}  // namespace go2cpp::webrtc_min
