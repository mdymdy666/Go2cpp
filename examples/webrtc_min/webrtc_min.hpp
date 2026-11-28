#pragma once

/**
 * @file webrtc_min.hpp
 * @brief WebRTC 等价最小端到端管线：信令 → ICE(host) → DTLS 占位 → SRTP → PCM → RTCP/CC。
 * @details 仅供 demo 与 e2e 测试使用，POSIX only。
 *
 *          数据流（单向媒体）：
 *          - offerer：TCP 发 offer/candidate → 收 answer/candidate → 派生密钥 → 发 50 帧 PCM；
 *          - answerer：TCP 收 offer → 回 answer/candidate → 派生密钥 → 收帧、比对、发 PLI/NACK。
 *
 *          **复用**：p2p::Candidate 的 host 候选文本、media::SrtpSession（AES128_CM_HMAC_SHA1_80）、
 *          media::SrtpRocState/SrtpReplayWindow、media::ParseCompound/EncodeNackRtcp、media::SrtpHmacSha1。
 *          **占位**：DTLS 握手（TODO T2-1）、SRTCP（TODO T2-3）、GCC（TODO T2-4）。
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
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "go2cpp/media/rtcp_packet.hpp"
#include "go2cpp/media/srtp.hpp"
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
inline constexpr std::uint32_t kFixedSsrc = 0x5EED1234;      ///< 媒体 SSRC。
inline constexpr std::uint32_t kFeedbackSsrc = 0x0BADBEEF;   ///< 反馈 SSRC。
inline constexpr std::uint16_t kInitialSeq = 1000;           ///< 首帧 RTP 序号。
inline constexpr const char* kDefaultPsk = "go2cpp-webrtc-min-psk-v1";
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
    std::string psk = kDefaultPsk;   ///< TODO(T2-1)：DTLS 就绪后删除。
    int frames = 50;                 ///< 媒体帧数（20 ms/帧）。
    int drop_frame = -1;             ///< 发送端故意跳过的帧下标（模拟丢包）。
    int receive_timeout_ms = 10000;  ///< 接收端总超时。
    bool verbose = true;
};

struct SessionResult {
    bool ok = false;
    std::string error;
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

/// 构造 12 字节 RTP 头 + PCM payload。
inline std::vector<std::uint8_t> BuildRtp(std::uint16_t seq, std::uint32_t timestamp,
                                          const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> packet(12 + payload.size());
    packet[0] = 0x80;  // V=2, P=0, X=0, CC=0
    packet[1] = static_cast<std::uint8_t>(kRtpPayloadType);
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
// 小工具：SRTP 占位密钥派生（TODO(T2-1) 替换为 DTLS exporter）
// ---------------------------------------------------------------------------

struct SrtpDirectionKeys {
    std::array<std::uint8_t, 16> master_key{};
    std::array<std::uint8_t, 14> master_salt{};
};

/// 固定 PSK + HMAC-SHA1 派生一个方向（client/server）的 master key/salt。
/// TODO(T2-1)：DTLS 握手完成后改为 DtlsTransport 的 RFC 5764 ExportSrtpKeys。
inline SrtpDirectionKeys DerivePlaceholderKeys(const std::string& psk, const char* direction) {
    const std::string label = std::string("go2cpp-webrtc-min/") + direction;
    std::array<std::uint8_t, 20> digest{};
    media::SrtpHmacSha1(reinterpret_cast<const std::uint8_t*>(psk.data()), psk.size(),
                        reinterpret_cast<const std::uint8_t*>(label.data()), label.size(),
                        digest.data());
    SrtpDirectionKeys keys;
    std::copy(digest.begin(), digest.begin() + 16, keys.master_key.begin());

    const std::string salt_label = label + "-salt";
    media::SrtpHmacSha1(reinterpret_cast<const std::uint8_t*>(psk.data()), psk.size(),
                        reinterpret_cast<const std::uint8_t*>(salt_label.data()), salt_label.size(),
                        digest.data());
    std::copy(digest.begin(), digest.begin() + 14, keys.master_salt.begin());
    return keys;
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
    std::uint8_t buffer[2048];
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

        if (!InstallSrtp(&result)) {
            return result;
        }
        Log("srtp", "keys installed profile=AES128_CM_HMAC_SHA1_80 send/recv=client/server by role");

        if (config_.role == Role::kOfferer) {
            RunSender(&result);
        } else {
            RunReceiver(&result);
        }
        Close();
        result.ok = result.error.empty() && (config_.role == Role::kOfferer
                                                 ? result.frames_sent == config_.frames
                                                 : result.frames_decoded == config_.frames &&
                                                       result.payload_mismatches == 0);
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
        return std::string("{\"type\":\"") + type + "\",\"ufrag\":\"mini1\",\"pwd\":\"minipwd-" +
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

    bool InstallSrtp(SessionResult* result) {
        const bool is_offerer = config_.role == Role::kOfferer;
        const SrtpDirectionKeys client = DerivePlaceholderKeys(config_.psk, "client");
        const SrtpDirectionKeys server = DerivePlaceholderKeys(config_.psk, "server");
        const SrtpDirectionKeys& send_keys = is_offerer ? client : server;
        const SrtpDirectionKeys& recv_keys = is_offerer ? server : client;
        Log("dtls", "PLACEHOLDER: psk-export (TODO T2-1), is_dtls_client=" +
                        std::string(is_offerer ? "true" : "false"));

        if (!send_srtp_.SetMasterKey(send_keys.master_key.data(), send_keys.master_key.size(),
                                     send_keys.master_salt.data(), send_keys.master_salt.size()) ||
            !recv_srtp_.SetMasterKey(recv_keys.master_key.data(), recv_keys.master_key.size(),
                                     recv_keys.master_salt.data(), recv_keys.master_salt.size())) {
            result->error = "install srtp keys failed";
            return false;
        }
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
            const auto plain = BuildRtp(seq, static_cast<std::uint32_t>(index) * kSamplesPerFrame,
                                        cache[index]);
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

    void RunSender(SessionResult* result) {
        std::vector<std::vector<std::uint8_t>> cache(static_cast<std::size_t>(config_.frames));
        const auto start = Clock::now();
        for (int i = 0; i < config_.frames; ++i) {
            cache[static_cast<std::size_t>(i)] = GenerateSineFrame(i);
            const auto seq = static_cast<std::uint16_t>(kInitialSeq + i);
            const auto plain =
                BuildRtp(seq, static_cast<std::uint32_t>(i) * kSamplesPerFrame, cache[static_cast<std::size_t>(i)]);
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
            std::this_thread::sleep_until(start + std::chrono::milliseconds((i + 1) * kFrameMs));
        }
        Log("media", "sent " + std::to_string(result->frames_sent) + " frames (" +
                         std::to_string(config_.frames * kFrameMs) + " ms), waiting feedback");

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
            if (!rtp.has_value() || rtp->payload.size() != kPcmBytesPerFrame) {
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
        result->loss_ratio =
            config_.frames == 0 ? 0.0
                                : static_cast<double>(config_.frames - decoded) / config_.frames;
        Log("media", "received " + std::to_string(result->frames_received) + ", decoded " +
                         std::to_string(decoded) + "/" + std::to_string(config_.frames) +
                         ", mismatches=" + std::to_string(result->payload_mismatches) +
                         ", srtp-failures=" + std::to_string(result->srtp_failures) +
                         ", mse=" + std::to_string(result->mse));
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
    media::SrtpSession send_srtp_{media::kAesCm128HmacSha1_80};
    media::SrtpSession recv_srtp_{media::kAesCm128HmacSha1_80};
    media::SrtpRocState roc_state_;
    media::SrtpReplayWindow replay_window_;
};

}  // namespace go2cpp::webrtc_min
