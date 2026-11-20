/**
 * @file transport.cpp
 * @brief TCP 传输/监听实现（getaddrinfo + 非阻塞 connect + 就绪等待）。
 *
 * @details
 * 本文件是 RPC 唯一的 socket 数据面，Linux 与 Windows **同一份代码**：
 *
 * | 能力 | 走哪个封装 | 为什么不能直接调 |
 * |---|---|---|
 * | 创建句柄 | `platform::CreateSocket` | POSIX 要 `SOCK_CLOEXEC`；Windows 要 `WSAStartup` 且句柄是 64 位 |
 * | 关闭 | `platform::CloseSocket` | Windows 是 `closesocket`，`close()` 对 `SOCKET` 无效 |
 * | 收发 | `platform::Send/Recv` | Windows 缓冲区是 `char*`、长度是 `int` |
 * | 就绪等待 | `platform::WaitSocket` | Windows 没有 `poll`，等价物是 `WSAPoll` 且只认 socket |
 * | 非阻塞 | `platform::SetNonBlockingSocket` | Windows 是 `ioctlsocket(FIONBIO)` |
 * | 错误码 | `platform::LastSocketErrorCode` + `WsaToErrno` | **Windows 的 socket 失败不写 `errno`**，只看 `errno` 会把 `WSAECONNREFUSED` 读成「No error」 |
 *
 * ## 错误域约定（本文件最重要的一条）
 *
 * 每个可能失败的 socket 调用**紧跟着**读一次 `LastSocketErrorCode()` 存进局部变量
 * `raw`，之后只对 `raw` 做判断与取文本：
 * - 可重试判据用 `platform::IsInterrupted(raw)` / `IsWouldBlock(raw)`（吃平台错误码）；
 * - 业务判据（`EINPROGRESS` 等）先 `WsaToErrno(raw)` 归一成 errno 语义再比较；
 * - 生成状态文本走 `SocketErrorStatus(action, raw)`，由它内部再归一。
 *
 * 违反这条（例如先 poll 再读 errno）会让 Windows 上的错误文本变成「No error」，
 * 而 Linux 上一切正常——这正是本模块此前「只在 Linux 上看起来对」的根因。
 *
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include "go2cpp/rpc/transport.hpp"

#include "go2cpp/logging/log.hpp"

#include "go2cpp/platform/last_error.hpp"     // LastSocketErrorCode / WsaToErrno / IsWouldBlock
#include "go2cpp/platform/net_types.hpp"      // TCP_NODELAY / addrinfo / sockaddr_in / POLLIN
#include "go2cpp/platform/socket_compat.hpp"  // CreateSocket / CloseSocket / Send / WaitSocket

#include <cerrno>
#include <chrono>
#include <cstring>
#include <string>
#include <utility>

namespace go2cpp::rpc {
namespace {

using Clock = std::chrono::steady_clock;

/// @brief 最近一次 socket 失败的错误码（Linux `errno` / Windows `WSAGetLastError`）。
/// @note **必须紧跟失败调用**读取：中间任何一次可能失败的系统调用都会覆盖它。
int LastSocketError() noexcept { return platform::LastSocketErrorCode(); }

#if defined(_WIN32)
/// @brief socket errno 的 POSIX 语义文本（Windows 专用）。
/// @details MinGW 链接的 msvcrt `std::strerror` 只覆盖 0..43，100..140 的 socket errno
///          （ECONNREFUSED=107、ECONNRESET=108、ETIMEDOUT=138、ECONNABORTED=106）
///          一律返回 "Unknown error"；只有 MSVC/UCRT 才带该段文本。跨平台测试要求
///          两平台都出现 "refus"/"reset"/"timed out"/"abort" 词根，故这里显式建表。
/// @param errno_value 已经过 `platform::WsaToErrno` 归一的 errno。
/// @return 表内文本；未命中返回 nullptr（调用方回退 strerror）。
const char* WindowsSocketErrnoText(int errno_value) noexcept {
    switch (errno_value) {
        case ECONNREFUSED:
            return "Connection refused";
        case ECONNRESET:
            return "Connection reset by peer";
        case ETIMEDOUT:
            return "Connection timed out";
        case ECONNABORTED:
            return "Software caused connection abort";
        case EPIPE:
            return "Broken pipe";
        case ENOTCONN:
            return "Transport endpoint is not connected";
        case EAGAIN:
            return "Resource temporarily unavailable";
        case EINTR:
            return "Interrupted system call";
        case EINPROGRESS:
            return "Operation now in progress";
        case EALREADY:
            return "Operation already in progress";
        case EBADF:
            return "Bad file descriptor";
        case EINVAL:
            return "Invalid argument";
        case EMSGSIZE:
            return "Message too long";
        case EAFNOSUPPORT:
            return "Address family not supported by protocol";
        case ENOBUFS:
            return "No buffer space available";
        case EADDRINUSE:
            return "Address already in use";
        case EADDRNOTAVAIL:
            return "Cannot assign requested address";
        case ENETUNREACH:
            return "Network is unreachable";
        case ENETDOWN:
            return "Network is down";
        default:
            break;
    }
    return nullptr;
}
#endif

/// @brief 设置阻塞/非阻塞（POSIX `fcntl` / Windows `ioctlsocket(FIONBIO)`）。
/// @param fd [in] socket 句柄；借用，不接管所有权。
/// @param non_blocking [in] true = 非阻塞。
/// @return true 成功。
bool SetNonBlocking(SocketHandle fd, bool non_blocking) noexcept {
    return non_blocking ? platform::SetNonBlockingSocket(fd)
                        : platform::SetBlockingSocket(fd);
}

/// @brief 设置 TCP_NODELAY（RPC 小消息延迟的关键）。
/// @param fd [in] socket 句柄；借用。
/// @param enabled [in] true=1（开启，默认）、false=0（显式关闭）。
/// @return true 成功；false 失败（`errno` / `WSAGetLastError` 由调用点紧跟读取）。
/// @note 必须显式写 0/1 两个方向：旧实现只在 true 时 setsockopt，false 依赖
///       平台默认值（Windows 上曾出现设置未生效且返回值被丢弃，阶段 3 归因 #14）。
bool SetNoDelay(SocketHandle fd, bool enabled) noexcept {
    return platform::SetSocketOptionInt(fd, IPPROTO_TCP, TCP_NODELAY,
                                        enabled ? 1 : 0);
}

/// @brief 计算剩余超时毫秒（至少 0）。
int RemainingMillis(Clock::time_point deadline) noexcept {
    const auto now = Clock::now();
    if (now >= deadline) {
        return 0;
    }
    return static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
}

/// @brief 端口文本。
std::string PortText(std::uint16_t port) { return std::to_string(static_cast<unsigned>(port)); }

/**
 * @brief 保证 socket 运行时已就绪（Windows 的 `WSAStartup`）。
 *
 * @param status [out] 失败时写入原因；可为 nullptr。成功时不改动。
 * @return true = 可以继续；false = 运行时不可用。
 *
 * ## 定位
 * `CreateSocket` 内部会做 `WSAStartup`，但 **`getaddrinfo` 在它之前调用**：
 * 没有初始化时 Windows 的 `getaddrinfo` 返回 `WSANOTINITIALISED(10093)`，
 * 而 `errno` 仍是 0——调用方只会看到「getaddrinfo: Unknown error」。
 * 所以连接/监听入口必须先过本函数。
 *
 * ## 平台差异
 * POSIX 上没有运行时初始化，直接返回 true（编译期不产生任何代码）。
 */
bool EnsureSocketRuntime(Status* status) {
#if defined(_WIN32)
    if (!platform::EnsureWinsockOnce()) {
        if (status != nullptr) {
            *status = Status(StatusCode::kUnavailable, "WSAStartup failed");
        }
        return false;
    }
#else
    (void)status;
#endif
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// Endpoint
// ---------------------------------------------------------------------------

bool Endpoint::Parse(std::string_view text, Endpoint* out) {
    if (out == nullptr || text.empty()) {
        return false;
    }
    // 取最后一个冒号切 host/port；IPv6 字面量（"[::1]:80"）显式拒绝，不静默误解析。
    const std::size_t colon = text.rfind(':');
    if (colon == std::string_view::npos) {
        return false;
    }
    const std::string_view host = text.substr(0, colon);
    const std::string_view port_text = text.substr(colon + 1);
    if (host.find('[') != std::string_view::npos || host.find(']') != std::string_view::npos) {
        return false;  // IPv6 字面量暂不支持。
    }
    if (port_text.empty() || port_text.size() > 5) {
        return false;
    }
    unsigned value = 0;
    for (const char character : port_text) {
        if (character < '0' || character > '9') {
            return false;
        }
        value = value * 10 + static_cast<unsigned>(character - '0');
    }
    if (value > 65535) {
        return false;
    }
    out->host.assign(host);
    out->port = static_cast<std::uint16_t>(value);
    return true;
}

std::string Endpoint::ToString() const {
    std::string text;
    text.reserve(host.size() + 6);
    text += host;
    text += ':';
    text += PortText(port);
    return text;
}

Status SocketErrorStatus(const char* action, int error_number) {
    // step1: 归一错误域。Linux 恒等；Windows 把 WSA 码映射到 UCRT 的 errno 命名空间
    //        （WSAECONNREFUSED=10061 → ECONNREFUSED=107），两平台的判据与文本才对得上。
    // step2: 文本取 strerror。**不能**用 platform::LastErrorMessage：它在 Windows 上走
    //        FormatMessageW，会把 errno 107 解释成 Win32 的 ERROR_DISK_FULL（"The disk
    //        is full."），与 socket 语义完全错位。UCRT 的 strerror 覆盖 errno 命名空间
    //        （含 100..140 的 socket 段），两平台输出一致。
    // step3: Windows 额外带上原始 WSA 码——errno 归一后信息有损（未知码都变 EIO），
    //        排查时仍需要原始码。
    const int normalized = platform::WsaToErrno(error_number);
    std::string message(action != nullptr ? action : "socket");
    message += ": ";
#if defined(_WIN32)
    if (const char* mapped = WindowsSocketErrnoText(normalized); mapped != nullptr) {
        message += mapped;
    } else {
        const char* fallback = std::strerror(normalized);
        if (fallback == nullptr || std::strncmp(fallback, "Unknown error", 13) == 0) {
            // MinGW 的 msvcrt strerror 不认识该码：退化成原始 WSA 码，避免「Unknown error」。
            message += "socket error ";
            message += std::to_string(error_number);
        } else {
            message += fallback;
        }
    }
#else
    message += std::strerror(normalized);
#endif
#if defined(_WIN32)
    message += " (socket error ";
    message += std::to_string(error_number);
    message += ")";
#endif
    return Status(StatusCode::kUnavailable, std::move(message));
}

// ---------------------------------------------------------------------------
// TcpTransport
// ---------------------------------------------------------------------------

std::unique_ptr<TcpTransport> TcpTransport::Connect(const Endpoint& endpoint,
                                                    std::chrono::milliseconds timeout,
                                                    Status* status, bool no_delay) {
    // step1: 先保证运行时（Windows WSAStartup）——getaddrinfo 依赖它，且它在
    //        CreateSocket 之前被调用，不能指望 CreateSocket 的惰性初始化。
    if (!EnsureSocketRuntime(status)) {
        return nullptr;
    }
    const std::string host = endpoint.host.empty() ? "127.0.0.1" : endpoint.host;
    const std::string port = PortText(endpoint.port);

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* results = nullptr;
    const int lookup = ::getaddrinfo(host.c_str(), port.c_str(), &hints, &results);
    if (lookup != 0) {
        if (status != nullptr) {
            *status = Status(StatusCode::kInvalidArgument,
                             std::string("getaddrinfo: ") + ::gai_strerror(lookup));
        }
        return nullptr;
    }

    const auto deadline = Clock::now() + timeout;
    Status last_error = Status(StatusCode::kUnavailable, "no usable address");
    std::unique_ptr<TcpTransport> transport;
    for (addrinfo* entry = results; entry != nullptr; entry = entry->ai_next) {
        // step2: 创建句柄。CreateSocket 自带 close-on-exec（POSIX）/ 不可继承（Windows），
        //        调用点不再需要 SetCloExec；句柄用 SocketHandle 承载，绝不经过 int。
        const SocketHandle fd = platform::CreateSocket(entry->ai_family, entry->ai_socktype,
                                                       entry->ai_protocol);
        if (!IsValidSocket(fd)) {
            last_error = SocketErrorStatus("socket", LastSocketError());
            continue;
        }
        if (!SetNonBlocking(fd, true)) {
            last_error = SocketErrorStatus("nonblocking", LastSocketError());
            platform::CloseSocket(fd);
            continue;
        }
        bool connected = false;
        // step3: 非阻塞 connect。0 = 立即成功；可重试的「进行中」需要等可写。
        //        ai_addrlen 在 POSIX 是 socklen_t、Windows 是 size_t，显式收窄。
        const int rc = ::connect(ToNative(fd), entry->ai_addr,
                                 static_cast<socklen_t>(entry->ai_addrlen));
        if (rc == 0) {
            connected = true;
        } else {
            const int raw = LastSocketError();
            const int err = platform::WsaToErrno(raw);
            if (err == EINPROGRESS || err == EAGAIN) {
                int ready = 0;
                do {
                    ready = platform::WaitSocket(fd, POLLOUT, RemainingMillis(deadline));
                } while (ready < 0 && platform::IsInterrupted(LastSocketError()));
                if (ready == 0) {
                    // 等待原语没报就绪：再用 SO_ERROR 兜一层。某些平台/中间设备
                    // 会把「连接已失败」的消息拖到超时之后才暴露，此时必须报失败
                    // 而不是报超时（否则上层会重试一个必然失败的连接）。
                    // 实测：某 Windows 机器的 loopback 上「连接被拒」的 RST 延迟约
                    // 2 s，500 ms 的等待只能看到超时；这里是唯一能区分二者的地方。
                    int pending_error = 0;
                    last_error =
                        (platform::GetSocketOptionInt(fd, SOL_SOCKET, SO_ERROR, &pending_error) &&
                         pending_error != 0)
                            ? SocketErrorStatus("connect", pending_error)
                            : Status(StatusCode::kDeadlineExceeded, "connect timed out");
                } else if (ready < 0) {
                    last_error = SocketErrorStatus("wait", LastSocketError());
                } else {
                    // step4: 可写 ≠ 连上。必须用 SO_ERROR 区分「握手完成」与「握手失败
                    //        但 socket 已可写」——后者两个平台都会发生。
                    int socket_error = 0;
                    if (platform::GetSocketOptionInt(fd, SOL_SOCKET, SO_ERROR, &socket_error) &&
                        socket_error == 0) {
                        connected = true;
                    } else {
                        last_error = SocketErrorStatus(
                            "connect", socket_error != 0 ? socket_error : LastSocketError());
                    }
                }
            } else {
                last_error = SocketErrorStatus("connect", raw);
            }
        }
        if (!connected) {
            platform::CloseSocket(fd);
            if (Clock::now() >= deadline) {
                break;  // 超时后不再尝试其他地址。
            }
            continue;
        }
        if (!SetNonBlocking(fd, false)) {
            last_error = SocketErrorStatus("blocking", LastSocketError());
            platform::CloseSocket(fd);
            continue;
        }
        // TCP_NODELAY 必须双向显式设置并检查返回值：丢返回值会把
        // 「选项没落地」伪装成连接成功（WinSock 上 setsockopt 失败不会
        // 让 connect 失败），测试侧 getsockopt 才暴露。
        if (!SetNoDelay(fd, no_delay)) {
            last_error = SocketErrorStatus("TCP_NODELAY", LastSocketError());
            platform::CloseSocket(fd);
            continue;
        }
        transport = std::unique_ptr<TcpTransport>(new TcpTransport(fd, no_delay));
        break;
    }
    ::freeaddrinfo(results);

    if (!transport) {
        // 所有地址候选都失败才走到这里；记录目标与最后一次错误便于排查。
        GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("rpc"))
            << "tcp connect failed: endpoint=" << endpoint.ToString()
            << " error=" << last_error.message;
    }
    if (!transport && status != nullptr) {
        *status = std::move(last_error);
    } else if (status != nullptr) {
        *status = Status::Ok();
    }
    return transport;
}

TcpTransport::TcpTransport(SocketHandle fd, bool no_delay) noexcept : m_fd(fd) {
    if (IsValidSocket(m_fd)) {
        // Connect 已设置过；这里幂等重设并显式落 0，保证「默认关闭」不再
        // 依赖平台默认值。失败只告警（连接本身仍可用，仅延迟特性缺失）。
        if (!SetNoDelay(m_fd, no_delay)) {
            GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("rpc"))
                << "TCP_NODELAY setup failed: errno=" << LastSocketError();
        }
    }
}

TcpTransport::~TcpTransport() {
    if (IsValidSocket(m_fd)) {
        platform::CloseSocket(m_fd);
        m_fd = kInvalidSocket;
    }
}

bool TcpTransport::WriteAll(const void* data, std::size_t size, Status* status) {
    if (m_closed.load(std::memory_order_acquire)) {
        if (status != nullptr) {
            *status = Status(StatusCode::kUnavailable, "transport closed");
        }
        return false;
    }
    const auto* cursor = static_cast<const std::uint8_t*>(data);
    std::size_t remaining = size;
    while (remaining > 0) {
        const ssize_t written = platform::Send(m_fd, cursor, remaining, MSG_NOSIGNAL);
        if (written > 0) {
            cursor += written;
            remaining -= static_cast<std::size_t>(written);
            continue;
        }
        // 紧跟失败读错误码：Windows 上 errno 不会被 socket 调用更新。
        const int raw = LastSocketError();
        if (written < 0 && platform::IsInterrupted(raw)) {
            continue;
        }
        if (written < 0 && platform::IsWouldBlock(raw)) {
            // 阻塞 socket 上理论上不会走到这里；保守处理：等可写再试。
            const int ready = platform::WaitSocket(m_fd, POLLOUT, 1000);
            if (ready >= 0) {
                continue;
            }
            // ready < 0：落到下面的失败分支，用刚读到的 raw（不是 wait 的）。
        }
        if (status != nullptr) {
            *status = m_closed.load(std::memory_order_acquire)
                          ? Status(StatusCode::kUnavailable, "transport closed")
                          : SocketErrorStatus("send", raw);
        }
        return false;
    }
    if (status != nullptr) {
        *status = Status::Ok();
    }
    return true;
}

std::ptrdiff_t TcpTransport::Read(void* data, std::size_t size, Status* status) {
    for (;;) {
        const ssize_t received = platform::Recv(m_fd, data, size, 0);
        if (received >= 0) {
            if (status != nullptr) {
                *status = Status::Ok();
            }
            return static_cast<std::ptrdiff_t>(received);
        }
        const int raw = LastSocketError();
        if (platform::IsInterrupted(raw)) {
            continue;
        }
        if (platform::IsWouldBlock(raw)) {
            const int ready = platform::WaitSocket(m_fd, POLLIN, 1000);
            if (ready >= 0) {
                continue;
            }
        }
        if (status != nullptr) {
            *status = m_closed.load(std::memory_order_acquire)
                          ? Status(StatusCode::kUnavailable, "transport closed")
                          : SocketErrorStatus("recv", raw);
        }
        return -1;
    }
}

int TcpTransport::WaitReadable(int timeout_ms) {
    if (!IsValidSocket(m_fd) || m_closed.load(std::memory_order_acquire)) {
        return -1;
    }
    const int ready = platform::WaitSocket(m_fd, POLLIN, timeout_ms);
    if (ready < 0) {
        return -1;
    }
    return ready > 0 ? 1 : 0;
}

void TcpTransport::Close() noexcept {
    if (m_closed.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (IsValidSocket(m_fd)) {
        (void)platform::ShutdownSocket(m_fd, SHUT_RDWR);
    }
}

// ---------------------------------------------------------------------------
// TcpListener
// ---------------------------------------------------------------------------

std::unique_ptr<TcpListener> TcpListener::Bind(const Endpoint& endpoint, int backlog,
                                               Status* status) {
    if (!EnsureSocketRuntime(status)) {
        return nullptr;
    }
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE;
    const std::string port = PortText(endpoint.port);
    const char* host = endpoint.host.empty() ? nullptr : endpoint.host.c_str();
    addrinfo* results = nullptr;
    const int lookup = ::getaddrinfo(host, port.c_str(), &hints, &results);
    if (lookup != 0) {
        if (status != nullptr) {
            *status = Status(StatusCode::kInvalidArgument,
                             std::string("getaddrinfo: ") + ::gai_strerror(lookup));
        }
        return nullptr;
    }

    SocketHandle listen_fd = kInvalidSocket;
    std::uint16_t actual_port = endpoint.port;
    Status last_error = Status(StatusCode::kUnavailable, "no usable address");
    for (addrinfo* entry = results; entry != nullptr; entry = entry->ai_next) {
        const SocketHandle fd = platform::CreateSocket(entry->ai_family, entry->ai_socktype,
                                                       entry->ai_protocol);
        if (!IsValidSocket(fd)) {
            last_error = SocketErrorStatus("socket", LastSocketError());
            continue;
        }
        // 监听端口复用：便于测试反复 bind 同一端口。Windows 的 SO_REUSEADDR 语义与
        // Linux 不同（允许多个绑定），本模块只在测试里复用端口，语义可接受。
        (void)platform::SetSocketOptionInt(fd, SOL_SOCKET, SO_REUSEADDR, 1);
        if (::bind(ToNative(fd), entry->ai_addr,
                   static_cast<socklen_t>(entry->ai_addrlen)) != 0) {
            last_error = SocketErrorStatus("bind", LastSocketError());
            platform::CloseSocket(fd);
            continue;
        }
        if (::listen(ToNative(fd), backlog <= 0 ? 128 : backlog) != 0) {
            last_error = SocketErrorStatus("listen", LastSocketError());
            platform::CloseSocket(fd);
            continue;
        }
        sockaddr_in bound{};
        socklen_t bound_length = static_cast<socklen_t>(sizeof(bound));
        if (::getsockname(ToNative(fd), reinterpret_cast<sockaddr*>(&bound), &bound_length) == 0) {
            actual_port = ntohs(bound.sin_port);
        }
        listen_fd = fd;
        break;
    }
    ::freeaddrinfo(results);

    if (!IsValidSocket(listen_fd)) {
        if (status != nullptr) {
            *status = std::move(last_error);
        }
        return nullptr;
    }
    if (status != nullptr) {
        *status = Status::Ok();
    }
    return std::unique_ptr<TcpListener>(new TcpListener(listen_fd, actual_port));
}

TcpListener::~TcpListener() {
    Close();
    if (IsValidSocket(m_fd)) {
        platform::CloseSocket(m_fd);
        m_fd = kInvalidSocket;
    }
}

std::unique_ptr<TcpTransport> TcpListener::Accept(int timeout_ms, Status* status) {
    if (!IsValidSocket(m_fd) || m_closed.load(std::memory_order_acquire)) {
        if (status != nullptr) {
            *status = Status(StatusCode::kUnavailable, "listener closed");
        }
        return nullptr;
    }
    if (timeout_ms >= 0) {
        int ready = 0;
        do {
            ready = platform::WaitSocket(m_fd, POLLIN, timeout_ms);
        } while (ready < 0 && platform::IsInterrupted(LastSocketError()));
        if (ready == 0) {
            if (status != nullptr) {
                *status = Status::Ok();
            }
            return nullptr;  // 超时不是错误。
        }
        if (ready < 0) {
            if (status != nullptr) {
                *status = SocketErrorStatus("wait", LastSocketError());
            }
            return nullptr;
        }
    }
    const SocketHandle accepted = platform::Accept(m_fd, nullptr, nullptr);
    if (!IsValidSocket(accepted)) {
        // accept 的「被信号打断」与「非阻塞无连接」都属于可重试，不是错误。
        const int raw = LastSocketError();
        if (status != nullptr) {
            *status = (platform::IsInterrupted(raw) || platform::IsWouldBlock(raw))
                          ? Status::Ok()
                          : SocketErrorStatus("accept", raw);
        }
        return nullptr;
    }
    // platform::Accept 已保证 close-on-exec；这里补 TCP_NODELAY（服务端
    // accept 路径恒开，见 transport.hpp）。失败只告警：连接可用，但延迟
    // 特性缺失必须可诊断（别再把返回值丢弃）。
    if (!SetNoDelay(accepted, true)) {
        GO2CPP_LOG_WARN(GO2CPP_LOG_NAME("rpc"))
            << "TCP_NODELAY on accepted socket failed: errno=" << LastSocketError();
    }
    if (status != nullptr) {
        *status = Status::Ok();
    }
    return std::unique_ptr<TcpTransport>(new TcpTransport(accepted));
}

void TcpListener::Close() noexcept {
    if (m_closed.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (IsValidSocket(m_fd)) {
        (void)platform::ShutdownSocket(m_fd, SHUT_RDWR);
    }
}

}  // namespace go2cpp::rpc
