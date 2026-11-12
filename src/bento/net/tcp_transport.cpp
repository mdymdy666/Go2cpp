/**
 * @file tcp_transport.cpp
 * @brief `TcpTransport` 实现：非阻塞 connect/accept、poll deadline、EINTR/EAGAIN 循环。
 * @author go2cpp contributors
 * @date 2026-10-28
 * @copyright MIT License
 */

#include "go2cpp/bento/net/tcp_transport.hpp"

// 平台差异全部由 platform 层承担：socket 类型/常量/句柄来自 net_types.hpp，
// 创建/接受/关闭/等待/收发/选项来自 socket_compat.hpp，错误码归一来自
// last_error.hpp。本文件不再直接包含平台头（unistd/fcntl/winsock 均由
// net_types.hpp 的平台分支聚合）。
#include "go2cpp/platform/net_types.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "go2cpp/platform/last_error.hpp"      // WsaToErrno（connect 的错误域）
#include "go2cpp/platform/socket_compat.hpp"  // CloseSocket
#include "go2cpp/platform/socket_option.hpp"

namespace go2cpp::bento::net {
namespace {

/// @brief 取最近一次 socket 调用的错误码，归一到 errno 语义。
///
/// ## 定位
/// Windows 的 socket 错误写在 WSAGetLastError；`errno` 在非阻塞 `connect`
/// 这类路径上经常是 0（实测 `errno=0 wsa=10035`）。若直接读 `errno`，
/// 「连接正在进行」会被误判成硬失败，于是每个连接都被立刻关掉重试。
int LastSocketError() noexcept {
    // 平台层负责「Linux errno / Winsock 原始码」的读取与归一：Windows 的
    // WSAEWOULDBLOCK(10035) 与 UCRT 的 EWOULDBLOCK(140) 是两个域，直接比较
    // 永远不等；WsaToErrno 把 WSA 码折成 POSIX errno 语义。
    return go2cpp::platform::WsaToErrno(go2cpp::platform::LastSocketErrorCode());
}

/// @brief 是否是「被信号打断」——可以直接重试同一调用。
bool IsInterrupted(int error) noexcept {
    return error == EINTR;
}

/// @brief 是否是「暂时不可读写」——必须等 poll 就绪后再试。
///
/// ## 为什么不写 `error == EAGAIN || error == EWOULDBLOCK`
/// POSIX 上两者通常同为 11，但 **MSVC/UCRT 上是 `EAGAIN=11`、`EWOULDBLOCK=140`**
/// 两个不相等的常量（`ucrt/errno.h`）；而 `WsaToErrno(WSAEWOULDBLOCK)` 归一为 11。
/// 若判据只认 `EWOULDBLOCK`，Windows 上所有非阻塞 connect/recv/send 的
/// `WSAEWOULDBLOCK(10035)` 都会被当成硬失败。用数组逐个比较，既覆盖两个常量，
/// 又不会在 Linux（两者相等）上触发「同一表达式比较两次」（-Wlogical-op）。
bool IsWouldBlock(int error) noexcept {
    constexpr int kWouldBlockCodes[] = {EAGAIN, EWOULDBLOCK};
    for (const int code : kWouldBlockCodes) {
        if (error == code) {
            return true;
        }
    }
    return false;
}

/// @brief 非阻塞 `connect` 的「仍在进行」集合。
///
/// Winsock 可能报 `WSAEWOULDBLOCK`/`WSAEINPROGRESS`/`WSAEALREADY`（`WsaToErrno`
/// 分别归一为 `EAGAIN`/`EINPROGRESS`/`EALREADY`），POSIX 报 `EINPROGRESS`/
/// `EALREADY`。`EINTR` 表示 connect 被信号打断但内核仍会推进，同样**不能重连**
/// （重连会得到 `EALREADY`/`WSAEALREADY`）。
bool IsConnectPending(int error) noexcept {
    return error == EINPROGRESS || error == EALREADY || IsWouldBlock(error) ||
           IsInterrupted(error);
}

/// @brief 单次 `send`/`recv` 能安全传入的最大字节数。
///
/// ## 为什么需要
/// Windows 的 `send`/`recv` 长度参数是 `int`，`platform::Send/Recv` 内部是
/// `static_cast<int>(bytes)`；当 `size_t` 超过 `INT_MAX`（2 GiB）时会被截断成
/// 负数，调用失败或产生未定义行为。分片后每次调用都在 `int` 范围内，语义不变。
constexpr std::size_t kMaxSingleIo =
    static_cast<std::size_t>(std::numeric_limits<int>::max());

#if defined(_WIN32)
/// @brief 进程级 Winsock 初始化（**文件作用域静态对象**）。
///
/// ## 为什么不做成函数内静态局部
/// 在 `Resolve`（匿名命名空间函数）里首次调用 `WSAStartup` 实测会让进程
/// `0xC0000409`（STACK_BUFFER_OVERRUN），且崩在诊断输出之前 —— 函数内静态
/// 局部初始化发生在「首次执行到这里」的时刻，那时 CRT/线程环境未必就绪。
/// 文件作用域对象的构造发生在 CRT 初始化阶段，这是 asio `winsock_init<>`
/// 的既定做法。
///
/// ## 生命周期
/// 故意不调 `WSACleanup`：进程退出时由系统回收，避免「析构顺序 vs 仍在用
/// socket 的全局对象」这类退出期崩溃。
struct WinsockInit {
    WinsockInit() noexcept {
        // WSAStartup 与 timeBeginPeriod(1) 由 platform 层幂等入口承担
        // （socket_compat.hpp 的 EnsureWinsockOnce）；本结构只决定触发
        // 时机——CRT 初始化阶段，早于任何 getaddrinfo。
        (void)go2cpp::platform::EnsureWinsockOnce();
    }
};

const WinsockInit g_winsock_init;
#endif

using Clock = std::chrono::steady_clock;

/// 一条解析结果：sockaddr_storage 足够容纳 IPv4/IPv6。
struct AddrEntry {
    sockaddr_storage storage{};
    socklen_t length = 0;
};

/// 负超时按 0 处理。
std::chrono::milliseconds NormalizeTimeout(std::chrono::milliseconds timeout) noexcept {
    return timeout.count() < 0 ? std::chrono::milliseconds(0) : timeout;
}

/**
 * @brief 解析端点。
 * @param passive true 用于监听（允许空 host 通配、端口 0）。
 * @param[out] addresses 解析出的地址列表（按 getaddrinfo 顺序）。
 * @param[out] error 失败原因（errno 风格）。
 * @return 至少拿到一个地址时 true。
 *
 * @note 只保留 `sockaddr_storage` 能容纳的地址；AF_UNIX 等类型被过滤。
 * @note DNS 解析不受调用方 timeout 约束，这是 getaddrinfo 的固有限制；
 *       需要硬上界时传 IP 字面量。
 */
bool Resolve(const Endpoint& endpoint, bool passive, std::vector<AddrEntry>* addresses,
             int* error) {
    addresses->clear();
    if (!passive && endpoint.host.empty()) {
        *error = EINVAL;
        return false;
    }
    if (!passive && endpoint.port == 0) {
        *error = EINVAL;
        return false;
    }

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_NUMERICSERV;
    if (passive) {
        hints.ai_flags |= AI_PASSIVE;
    }

    addrinfo* raw = nullptr;
    const std::string service = std::to_string(endpoint.port);
    const char* node = endpoint.host.empty() ? nullptr : endpoint.host.c_str();
    const int rc = ::getaddrinfo(node, service.c_str(), &hints, &raw);
    if (rc != 0 || raw == nullptr) {
        if (raw != nullptr) {
            ::freeaddrinfo(raw);
        }
        *error = EHOSTUNREACH;
        return false;
    }

    for (const addrinfo* it = raw; it != nullptr; it = it->ai_next) {
        if (it->ai_addr == nullptr || it->ai_addrlen == 0 ||
            static_cast<std::size_t>(it->ai_addrlen) > sizeof(sockaddr_storage)) {
            continue;
        }
        AddrEntry entry;
        std::memcpy(&entry.storage, it->ai_addr, it->ai_addrlen);
        entry.length = static_cast<socklen_t>(it->ai_addrlen);
        addresses->push_back(entry);
    }
    ::freeaddrinfo(raw);

    if (addresses->empty()) {
        *error = EHOSTUNREACH;
        return false;
    }
    return true;
}

/// 关闭 Nagle：本层承载帧/小消息，延迟优先于合并小包。
void SetNoDelay(SocketHandle fd) noexcept {
    // Windows 的 setsockopt 值指针是 const char*、Linux 是 const void*；
    // 由 platform::SetSocketOptionInt 逐平台转换，调用点不再写 #if。
    (void)go2cpp::platform::SetSocketOptionInt(fd, IPPROTO_TCP, TCP_NODELAY, 1);
}

/// 设置非阻塞 + close-on-exec；失败返回 false（错误码来自平台层）。
bool SetNonBlocking(SocketHandle fd) noexcept {
    // Linux: fcntl(F_SETFL, O_NONBLOCK)；Windows: ioctlsocket(FIONBIO)。
    if (!go2cpp::platform::SetNonBlockingSocket(fd)) {
        return false;
    }
    // Linux: fcntl(F_SETFD, FD_CLOEXEC)；Windows: 句柄默认不可继承（幂等）。
    (void)go2cpp::platform::SetCloExecSocket(fd);
    return true;
}

enum class WaitStatus : std::uint8_t {
    kReady = 0,
    kTimeout = 1,
    kError = 2,
};

/**
 * @brief 等待 fd 的指定事件就绪，严格受 deadline 约束。
 *
 * @details `timeout == 0` 时仍会执行一次 `poll(..., 0)`：这样非阻塞调用
 *          可以先消费内核里已经就绪的数据，而不是直接报超时。
 *          `EINTR` 不视为错误：重新计算剩余时间后继续等待。
 *
 * @param[out] error 超时写 `ETIMEDOUT`，poll 失败写 errno。
 */
WaitStatus WaitFor(SocketHandle fd, short events, Clock::time_point deadline, int* error) {
    for (;;) {
        int wait_ms = 0;
        const Clock::duration left = deadline - Clock::now();
        if (left > Clock::duration::zero()) {
            const auto ms = std::chrono::ceil<std::chrono::milliseconds>(left);
            const std::int64_t clamped = std::min<std::int64_t>(
                static_cast<std::int64_t>(ms.count()),
                static_cast<std::int64_t>(std::numeric_limits<int>::max()));
            wait_ms = static_cast<int>(clamped);
        }

        // 单 socket 就绪等待：Linux 走项目 Hook 过的 poll，Windows 走 WSAPoll；
        // 差异与 revents 语义都在 platform::PollSocketOnce 里。
        const int rc = ::PollSocketOnce(fd, events, wait_ms, nullptr);
        if (rc > 0) {
            return WaitStatus::kReady;
        }
        if (rc == 0) {
            if (Clock::now() >= deadline) {
                *error = ETIMEDOUT;
                return WaitStatus::kTimeout;
            }
            continue;
        }
        // poll 失败同样写平台错误域：POSIX 是 errno，Windows 的 POSIX 垫片
        // 直接转发 WSAPoll，错误在 WSAGetLastError（errno 只是残留值）。
        const int wait_error = LastSocketError();
        if (IsInterrupted(wait_error)) {
            continue;
        }
        *error = wait_error;
        return WaitStatus::kError;
    }
}

/// errno -> 可移植分类。保留原始 errno 供排障。
Result MapIoError(int error, std::size_t bytes) noexcept {
    // 「对端关闭/重置」的判据由 platform 层统一（Windows 同时认 WSA 原始码与
    // 已归一的 errno，两个平台的集合一致）；本层不再手写 ESHUTDOWN 的
    // Windows 映射（该宏不在 net_types 里，平台层内部处理）。
    if (go2cpp::platform::IsConnReset(error)) {
        return Result{Code::kClosed, error, bytes};
    }
    if (error == ETIMEDOUT) {
        return Result{Code::kTimeout, error, bytes};
    }
    return Result{Code::kError, error, bytes};
}

}  // namespace

TcpTransport::~TcpTransport() {
    (void)Close();
}

Result TcpTransport::Connect(const Endpoint& endpoint, std::chrono::milliseconds timeout) {
    if (IsValidSocket(m_fd)) {
        return Result{Code::kError, EALREADY, 0};
    }
    if (endpoint.host.empty() || endpoint.port == 0) {
        return Result{Code::kError, EINVAL, 0};
    }

    std::vector<AddrEntry> addresses;
    int resolve_error = 0;
    if (!Resolve(endpoint, false, &addresses, &resolve_error)) {
        return Result{Code::kError, resolve_error, 0};
    }

    const Clock::time_point deadline = Clock::now() + NormalizeTimeout(timeout);
    int last_error = ECONNREFUSED;
    for (const AddrEntry& entry : addresses) {
        // platform::CreateSocket 统一 SOCK_CLOEXEC（POSIX）与幂等 WSAStartup
        // （Windows），句柄类型始终是 SocketHandle，不经过 int 中转。
        const SocketHandle fd = go2cpp::platform::CreateSocket(
            entry.storage.ss_family, SOCK_STREAM, IPPROTO_TCP);
        if (!IsValidSocket(fd)) {
            last_error = LastSocketError();
            continue;
        }
        if (!SetNonBlocking(fd)) {
            last_error = LastSocketError();
            go2cpp::platform::CloseSocket(fd);
            continue;
        }

        const int rc =
            ::connect(ToNative(fd), reinterpret_cast<const sockaddr*>(&entry.storage), entry.length);
        if (rc != 0) {
            // 错误域：POSIX 写 errno；Windows 写 WSAGetLastError（非阻塞 connect
            // 报 WSAEWOULDBLOCK=10035，归一后是 EAGAIN=11，而 UCRT 的
            // EWOULDBLOCK 是 140）。必须先归一再判断。
            const int connect_error = LastSocketError();
            // 连接仍在进行（EINPROGRESS/EALREADY）或被信号打断（EINTR）：
            // 继续走 poll(POLLOUT) + SO_ERROR，绝不能重新 connect。
            if (!IsConnectPending(connect_error)) {
                last_error = connect_error;
                go2cpp::platform::CloseSocket(fd);
                continue;
            }

            int wait_error = 0;
            const WaitStatus status = WaitFor(fd, POLLOUT, deadline, &wait_error);
            if (status == WaitStatus::kTimeout) {
                go2cpp::platform::CloseSocket(fd);
                return Result{Code::kTimeout, ETIMEDOUT, 0};
            }
            if (status == WaitStatus::kError) {
                last_error = wait_error;
                go2cpp::platform::CloseSocket(fd);
                continue;
            }

            int so_error = 0;
            socklen_t so_length = sizeof(so_error);
            if (::GetSockOpt(fd, SOL_SOCKET, SO_ERROR, &so_error, &so_length) != 0) {
                last_error = LastSocketError();
                go2cpp::platform::CloseSocket(fd);
                continue;
            }
            if (so_error != 0) {
                // Windows 的 SO_ERROR 是 WSA 原始码（如 10061），必须归一到
                // errno 域，否则 Result.system_error 跨平台不可比。
                last_error = go2cpp::platform::WsaToErrno(so_error);
                go2cpp::platform::CloseSocket(fd);
                continue;
            }
        }

        SetNoDelay(fd);
        m_fd = fd;
        m_listening = false;
        m_write_shutdown = false;
        return Result{Code::kOk, 0, 0};
    }

    return Result{Code::kError, last_error, 0};
}

Result TcpTransport::Listen(const Endpoint& bind_endpoint, int backlog) {
    if (IsValidSocket(m_fd)) {
        return Result{Code::kError, EALREADY, 0};
    }
    if (backlog <= 0) {
        backlog = 64;
    }

    std::vector<AddrEntry> addresses;
    int resolve_error = 0;
    if (!Resolve(bind_endpoint, true, &addresses, &resolve_error)) {
        return Result{Code::kError, resolve_error, 0};
    }

    int last_error = EADDRINUSE;
    for (const AddrEntry& entry : addresses) {
        // platform::CreateSocket 统一 SOCK_CLOEXEC（POSIX）与幂等 WSAStartup
        // （Windows），句柄类型始终是 SocketHandle，不经过 int 中转。
        const SocketHandle fd = go2cpp::platform::CreateSocket(
            entry.storage.ss_family, SOCK_STREAM, IPPROTO_TCP);
        if (!IsValidSocket(fd)) {
            last_error = LastSocketError();
            continue;
        }
        if (!SetNonBlocking(fd)) {
            last_error = LastSocketError();
            go2cpp::platform::CloseSocket(fd);
            continue;
        }

        // 跨平台「重启不失败」语义：Linux 用 SO_REUSEADDR（只复用 TIME_WAIT）；
        // Windows 用 SO_EXCLUSIVEADDRUSE——Windows 的 SO_REUSEADDR 允许其他
        // 进程抢绑同一端口（端口劫持），绝不能直接用。监听 socket 上**不设**
        // SO_LINGER{1,0}：它会被所有 accepted 连接继承，把正常关闭变成 RST
        // （见 platform/socket_option.hpp 的实测说明）。
        // 设置失败就换下一个地址：在 Windows 上忽略失败等于放弃独占，不能
        // 静默继续监听。
        int reuse_error = 0;
        if (!go2cpp::platform::SetReuseAddr(fd, &reuse_error)) {
            // SetReuseAddr(int*) 的出口是平台原始码：Windows 写 WSA 码。
            last_error = go2cpp::platform::WsaToErrno(reuse_error);
            go2cpp::platform::CloseSocket(fd);
            continue;
        }
        if (entry.storage.ss_family == AF_INET6) {
            // 双栈监听：绑定 :: 时同时接受 IPv4 映射地址，部署更省事。
            int v6_only = 0;
            (void)::SetSockOpt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6_only, sizeof(v6_only));
        }

        if (::bind(ToNative(fd), reinterpret_cast<const sockaddr*>(&entry.storage), entry.length) != 0) {
            last_error = LastSocketError();
            go2cpp::platform::CloseSocket(fd);
            continue;
        }
        if (::listen(ToNative(fd), backlog) != 0) {
            last_error = LastSocketError();
            go2cpp::platform::CloseSocket(fd);
            continue;
        }

        m_fd = fd;
        m_listening = true;
        m_write_shutdown = false;
        return Result{Code::kOk, 0, 0};
    }

    return Result{Code::kError, last_error, 0};
}

Result TcpTransport::Accept(TcpTransport* accepted, std::chrono::milliseconds timeout) {
    if (accepted == nullptr || accepted == this) {
        return Result{Code::kError, EINVAL, 0};
    }
    if (IsValidSocket(accepted->m_fd)) {
        return Result{Code::kError, EALREADY, 0};
    }
    if (!IsValidSocket(m_fd) || !m_listening) {
        return Result{Code::kClosed, ENOTCONN, 0};
    }

    const Clock::time_point deadline = Clock::now() + NormalizeTimeout(timeout);
    for (;;) {
        int wait_error = 0;
        const WaitStatus status = WaitFor(m_fd, POLLIN, deadline, &wait_error);
        if (status == WaitStatus::kTimeout) {
            return Result{Code::kTimeout, ETIMEDOUT, 0};
        }
        if (status == WaitStatus::kError) {
            return MapIoError(wait_error, 0);
        }

        const SocketHandle fd = go2cpp::platform::Accept(m_fd, nullptr, nullptr);
        if (IsValidSocket(fd)) {
            if (!SetNonBlocking(fd)) {
                const int error = LastSocketError();
                go2cpp::platform::CloseSocket(fd);
                return Result{Code::kError, error, 0};
            }
            return accepted->Adopt(fd);
        }

        // accept 失败同样是平台错误域（Windows: WSAGetLastError）。
        const int accept_error = LastSocketError();
        if (IsInterrupted(accept_error) || IsWouldBlock(accept_error)) {
            continue;
        }
        return MapIoError(accept_error, 0);
    }
}

Result TcpTransport::Read(std::uint8_t* buffer, std::size_t capacity,
                          std::chrono::milliseconds timeout) {
    if (!IsValidSocket(m_fd)) {
        return Result{Code::kClosed, ENOTCONN, 0};
    }
    if (capacity == 0) {
        return Result{Code::kOk, 0, 0};
    }
    if (buffer == nullptr) {
        return Result{Code::kError, EINVAL, 0};
    }

    const Clock::time_point deadline = Clock::now() + NormalizeTimeout(timeout);
    for (;;) {
        int wait_error = 0;
        const WaitStatus status = WaitFor(m_fd, POLLIN, deadline, &wait_error);
        if (status == WaitStatus::kTimeout) {
            return Result{Code::kTimeout, ETIMEDOUT, 0};
        }
        if (status == WaitStatus::kError) {
            if (!IsValidSocket(m_fd)) {
                return Result{Code::kClosed, ENOTCONN, 0};
            }
            return MapIoError(wait_error, 0);
        }

        // 单次 recv 不能超过 int 范围（Windows 的长度参数是 int）。
        const std::size_t chunk = std::min(capacity, kMaxSingleIo);
        const ssize_t received = go2cpp::platform::Recv(m_fd, buffer, chunk, 0);
        if (received > 0) {
            return Result{Code::kOk, 0, static_cast<std::size_t>(received)};
        }
        if (received == 0) {
            return Result{Code::kClosed, 0, 0};
        }
        // recv 失败写平台错误域（Windows: WSAGetLastError）。
        const int error = LastSocketError();
        if (IsInterrupted(error) || IsWouldBlock(error)) {
            continue;
        }
        return MapIoError(error, 0);
    }
}

Result TcpTransport::Write(const std::uint8_t* data, std::size_t size,
                           std::chrono::milliseconds timeout) {
    if (!IsValidSocket(m_fd)) {
        return Result{Code::kClosed, ENOTCONN, 0};
    }
    if (m_write_shutdown) {
        return Result{Code::kClosed, EPIPE, 0};
    }
    if (size == 0) {
        return Result{Code::kOk, 0, 0};
    }
    if (data == nullptr) {
        return Result{Code::kError, EINVAL, 0};
    }

    const Clock::time_point deadline = Clock::now() + NormalizeTimeout(timeout);
    std::size_t written = 0;
    while (written < size) {
        // 单次 send 不能超过 int 范围（Windows 的长度参数是 int）。
        const std::size_t chunk = std::min(size - written, kMaxSingleIo);
        const ssize_t sent =
            go2cpp::platform::Send(m_fd, data + written, chunk, MSG_NOSIGNAL);
        if (sent > 0) {
            written += static_cast<std::size_t>(sent);
            continue;
        }
        if (sent == 0) {
            return Result{Code::kError, EIO, written};
        }
        // send 失败写平台错误域（Windows: WSAGetLastError）。
        const int error = LastSocketError();
        if (IsInterrupted(error)) {
            continue;
        }
        if (IsWouldBlock(error)) {
            int wait_error = 0;
            const WaitStatus status = WaitFor(m_fd, POLLOUT, deadline, &wait_error);
            if (status == WaitStatus::kTimeout) {
                return Result{Code::kTimeout, ETIMEDOUT, written};
            }
            if (status == WaitStatus::kError) {
                if (!IsValidSocket(m_fd)) {
                    return Result{Code::kClosed, ENOTCONN, written};
                }
                return MapIoError(wait_error, written);
            }
            continue;
        }
        return MapIoError(error, written);
    }
    return Result{Code::kOk, 0, written};
}

Result TcpTransport::ShutdownWrite() {
    if (!IsValidSocket(m_fd)) {
        return Result{Code::kClosed, ENOTCONN, 0};
    }
    if (m_listening) {
        return Result{Code::kError, ENOTCONN, 0};
    }
    if (m_write_shutdown) {
        return Result{Code::kOk, 0, 0};
    }

    if (!go2cpp::platform::ShutdownSocket(m_fd, SHUT_WR)) {
        // 对端已经关闭时 shutdown 可能返回 ENOTCONN/EPIPE；此时写方向本来
        // 就不可用，按「已经半关闭」处理，保证幂等。
        const int shutdown_error = LastSocketError();
        if (shutdown_error == ENOTCONN || shutdown_error == EPIPE) {
            m_write_shutdown = true;
            return Result{Code::kOk, 0, 0};
        }
        return MapIoError(shutdown_error, 0);
    }
    m_write_shutdown = true;
    return Result{Code::kOk, 0, 0};
}

Result TcpTransport::Close() {
    if (IsValidSocket(m_fd)) {
        go2cpp::platform::CloseSocket(m_fd);
        m_fd = kInvalidSocket;
    }
    m_listening = false;
    m_write_shutdown = false;
    return Result{Code::kOk, 0, 0};
}

Result TcpTransport::LocalEndpoint(Endpoint* endpoint) const {
    if (endpoint == nullptr) {
        return Result{Code::kError, EINVAL, 0};
    }
    if (!IsValidSocket(m_fd)) {
        return Result{Code::kClosed, ENOTCONN, 0};
    }

    sockaddr_storage storage{};
    socklen_t length = sizeof(storage);
    if (::getsockname(ToNative(m_fd), reinterpret_cast<sockaddr*>(&storage), &length) != 0) {
        return Result{Code::kError, LastSocketError(), 0};
    }

    char host[NI_MAXHOST]{};
    char service[NI_MAXSERV]{};
    const int rc = ::getnameinfo(reinterpret_cast<const sockaddr*>(&storage), length, host,
                                 sizeof(host), service, sizeof(service),
                                 NI_NUMERICHOST | NI_NUMERICSERV);
    if (rc != 0) {
        return Result{Code::kError, EINVAL, 0};
    }

    endpoint->host = host;
    endpoint->port = static_cast<std::uint16_t>(std::strtoul(service, nullptr, 10));
    return Result{Code::kOk, 0, 0};
}

Result TcpTransport::Adopt(SocketHandle fd) noexcept {
    if (IsValidSocket(m_fd)) {
        go2cpp::platform::CloseSocket(fd);
        return Result{Code::kError, EALREADY, 0};
    }
    SetNoDelay(fd);
    m_fd = fd;
    m_listening = false;
    m_write_shutdown = false;
    return Result{Code::kOk, 0, 0};
}

}  // namespace go2cpp::bento::net
