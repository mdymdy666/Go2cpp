/**
 * @file socket_compat.hpp
 * @brief P2P 模块的 socket 调用跨平台适配（POSIX socket ↔ Winsock）。
 *
 * ## 为什么需要这一层
 * P2P 的打洞/STUN 服务器直接调 POSIX socket API。这套 API 与 Winsock 的差异
 * 不是「头文件名不同」，而是**参数类型与句柄宽度**不同：
 * | 差异 | POSIX | Windows |
 * |---|---|---|
 * | 句柄 | int fd | SOCKET（64 位无符号） |
 * | 关闭 | close() | closesocket() |
 * | 非阻塞 | fcntl(O_NONBLOCK) | ioctlsocket(FIONBIO) |
 * | CLOEXEC | fcntl(FD_CLOEXEC) / SOCK_CLOEXEC | 句柄默认不可继承（bInheritHandle=FALSE） |
 * | 缓冲区参数 | const void* | const char* |
 * | 长度参数 | size_t | int |
 * | 错误码 | errno | WSAGetLastError() |
 * | SIGPIPE | MSG_NOSIGNAL | 无此信号（写已关闭连接返回 WSAECONNRESET） |
 *
 * 本头把上述差异收敛为与 TCP/UDP 数据面等价的薄封装：
 * - **句柄**用 SocketHandle（Windows 为 uintptr_t，POSIX 为 int），禁止用 int
 *   承载 Windows 句柄——那会把 64 位 SOCKET 截断成 32 位，运行期错乱；
 * - **Linux 分支逐字保留原系统调用**（close/fcntl/setsockopt/send/recv），
 *   只做句柄转换，不改变任何语义；
 * - Windows 分支用官方等价 API（closesocket/ioctlsocket/WSAGetLastError），
 *   失败时把 Winsock 错误翻译成 errno 风格的值，调用方可继续按 errno 判断。
 *
 * ## 边界
 * - 不包装 select/epoll/WSAPoll 之外的事件机制；poll 由
 *   go2cpp/platform/net_types.hpp 统一（Windows → WSAPoll）。注意 WSAPOLLFD.fd
 *   是 SOCKET，赋值时必须用 static_cast 到字段类型；
 * - 不包装 sendmsg/recvmsg（Windows 需 WSASendMsg 运行时函数指针），
 *   需要多 iovec 的调用方请改用单缓冲 sendto；
 * - Windows 上 CLOEXEC 是「默认满足」而不是「忽略」：Winsock 句柄创建时
 *   bInheritHandle 为 FALSE，与 POSIX 的 FD_CLOEXEC 同语义。
 */

#pragma once

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>

#if defined(_WIN32)
#include "go2cpp/platform/net_types.hpp"  // winsock2/ws2tcpip：必须早于 windows.h
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace go2cpp::p2p::detail {

#if defined(_WIN32)
/// @brief Windows 的 socket 句柄是 64 位 SOCKET；用 uintptr_t 装载避免截断。
using SocketHandle = std::uintptr_t;
/// @brief 无效句柄（对应 INVALID_SOCKET）。
inline constexpr SocketHandle kInvalidSocket = static_cast<SocketHandle>(INVALID_SOCKET);
#else
/// @brief POSIX 的 socket 句柄就是 int 文件描述符。
using SocketHandle = int;
/// @brief 无效句柄（对应 -1）。
inline constexpr SocketHandle kInvalidSocket = -1;
#endif

// 前置声明：CreateSocket 在非阻塞失败时要关闭刚创建的句柄，定义在文件后半部分。
inline bool SetNonBlocking(SocketHandle fd) noexcept;
inline void CloseSocket(SocketHandle fd) noexcept;

/// @brief 把 Winsock 错误码翻译成 errno 风格的常量。
/// @return POSIX 侧原样返回 errno；Windows 侧返回与 POSIX 同义的 errno 值。
inline int SocketErrno() noexcept {
#if defined(_WIN32)
    switch (::WSAGetLastError()) {
        case WSAEWOULDBLOCK:
            return EWOULDBLOCK;
        case WSAEINPROGRESS:
            return EINPROGRESS;
        case WSAEINTR:
            return EINTR;
        case WSAECONNRESET:
            return ECONNRESET;
        case WSAECONNREFUSED:
            return ECONNREFUSED;
        case WSAETIMEDOUT:
            return ETIMEDOUT;
        case WSAENOTSOCK:
            return EBADF;
        case WSAEADDRINUSE:
            return EADDRINUSE;
        case WSAEADDRNOTAVAIL:
            return EADDRNOTAVAIL;
        case WSAEAFNOSUPPORT:
            return EAFNOSUPPORT;
        default:
            return EIO;
    }
#else
    return errno;
#endif
}

/// @brief 取出可传给系统调用的原生句柄。
/// @param fd [in] 适配层句柄；调用方保证有效（无效句柄不要传入）。
inline
#if defined(_WIN32)
    SOCKET
#else
    int
#endif
    ToNative(SocketHandle fd) noexcept {
#if defined(_WIN32)
    return static_cast<SOCKET>(fd);
#else
    return static_cast<int>(fd);
#endif
}

/// @brief 判断句柄是否有效。
inline bool IsValidSocket(SocketHandle fd) noexcept { return fd != kInvalidSocket; }

#if defined(_WIN32)
/// @brief Windows 无 SIGPIPE：向已关闭连接写返回 WSAECONNRESET，flags 传 0 与
///        POSIX 的 MSG_NOSIGNAL 同语义（不产生进程级信号）。
inline constexpr int kMsgNoSignal = 0;
#else
/// @brief POSIX 的 MSG_NOSIGNAL：抑制 SIGPIPE。
inline constexpr int kMsgNoSignal = MSG_NOSIGNAL;
#endif

/// @brief 创建 socket。
/// @param family [in] AF_INET / AF_INET6。
/// @param type [in] SOCK_STREAM / SOCK_DGRAM；不要带 SOCK_CLOEXEC/SOCK_NONBLOCK。
/// @param protocol [in] IPPROTO_TCP / IPPROTO_UDP / 0。
/// @param nonblocking [in] true 时创建后立即置非阻塞。
/// @return 有效句柄；失败返回 kInvalidSocket 并设置 errno。
/// @note POSIX 分支保留原子的 SOCK_CLOEXEC；Windows 句柄默认不可继承。
inline SocketHandle CreateSocket(int family, int type, int protocol, bool nonblocking) noexcept {
#if defined(_WIN32)
    // Windows 上任何 socket API 之前必须 WSAStartup，否则 ::socket 返回
    // WSAENOTINITIALISED(10093) 而 errno 仍是 0 —— 表现为「socket 失败: 成功」。
    // p2p 的测试与服务端直接走这里、不经过 network 层，所以在本函数内做一次
    // 进程级初始化（幂等；不配对 WSACleanup，与 platform::EnsureWinsockOnce 同语义）。
    static const bool wsa_ready = [] {
        WSADATA data{};
        return ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    if (!wsa_ready) {
        return kInvalidSocket;
    }
    const SocketHandle fd = static_cast<SocketHandle>(::socket(family, type, protocol));
#else
    const SocketHandle fd =
        static_cast<SocketHandle>(::socket(family, type | SOCK_CLOEXEC, protocol));
#endif
    if (!IsValidSocket(fd)) {
        errno = SocketErrno();
        return kInvalidSocket;
    }
    if (nonblocking && !SetNonBlocking(fd)) {
        CloseSocket(fd);
        return kInvalidSocket;
    }
    return fd;
}

/// @brief 置非阻塞：POSIX 用 fcntl(O_NONBLOCK)，Windows 用 ioctlsocket(FIONBIO)。
/// @param fd [in] 有效 socket 句柄。
/// @return true 设置成功；false 失败（errno 已设置）。
inline bool SetNonBlocking(SocketHandle fd) noexcept {
#if defined(_WIN32)
    u_long mode = 1;
    if (::ioctlsocket(ToNative(fd), FIONBIO, &mode) != 0) {
        errno = SocketErrno();
        return false;
    }
    return true;
#else
    const int flags = ::fcntl(static_cast<int>(fd), F_GETFL, 0);
    if (flags < 0 || ::fcntl(static_cast<int>(fd), F_SETFL, flags | O_NONBLOCK) < 0) {
        return false;
    }
    return true;
#endif
}

/// @brief 置 close-on-exec。
/// @return Windows 恒为 true（句柄默认不可继承，语义已满足）；POSIX 失败时 false。
inline bool SetCloExec(SocketHandle fd) noexcept {
#if defined(_WIN32)
    (void)fd;
    return true;
#else
    const int flags = ::fcntl(static_cast<int>(fd), F_GETFD, 0);
    if (flags < 0) {
        return false;
    }
    return ::fcntl(static_cast<int>(fd), F_SETFD, flags | FD_CLOEXEC) == 0;
#endif
}

/// @brief 关闭 socket：POSIX 用 close，Windows 用 closesocket。
/// @param fd [in] 句柄；无效句柄安全忽略。
inline void CloseSocket(SocketHandle fd) noexcept {
    if (!IsValidSocket(fd)) {
        return;
    }
#if defined(_WIN32)
    (void)::closesocket(ToNative(fd));
#else
    (void)::close(static_cast<int>(fd));
#endif
}

/// @brief 半关闭写方向（POSIX SHUT_WR / Windows SD_SEND）。
/// @return 0 成功；非 0 失败（errno 已设置）。
inline int ShutdownWrite(SocketHandle fd) noexcept {
#if defined(_WIN32)
    const int rc = ::shutdown(ToNative(fd), SD_SEND);
#else
    const int rc = ::shutdown(static_cast<int>(fd), SHUT_WR);
#endif
    if (rc != 0) {
        errno = SocketErrno();
    }
    return rc;
}

/// @brief setsockopt 的 int 选项。
/// @param fd [in] 有效句柄。
/// @param level [in] 协议层（SOL_SOCKET 等）。
/// @param name [in] 选项名。
/// @param value [in] 选项值（按 int 解释）。
/// @return true 成功；false 失败（errno 已设置）。
inline bool SetSockOptInt(SocketHandle fd, int level, int name, int value) noexcept {
#if defined(_WIN32)
    const int rc = ::setsockopt(ToNative(fd), level, name,
                                reinterpret_cast<const char*>(&value),
                                static_cast<int>(sizeof(value)));
#else
    const int rc = ::setsockopt(static_cast<int>(fd), level, name, &value, sizeof(value));
#endif
    if (rc != 0) {
        errno = SocketErrno();
        return false;
    }
    return true;
}

/// @brief getsockopt 的 int 选项。
/// @param fd [in] 有效句柄。
/// @param level [in] 协议层。
/// @param name [in] 选项名。
/// @param value [out] 成功时写入选项值；失败时保持原值。
/// @return true 成功；false 失败（errno 已设置）。
inline bool GetSockOptInt(SocketHandle fd, int level, int name, int* value) noexcept {
#if defined(_WIN32)
    int length = static_cast<int>(sizeof(*value));
    if (::getsockopt(ToNative(fd), level, name, reinterpret_cast<char*>(value),
                     &length) != 0) {
        errno = SocketErrno();
        return false;
    }
    return true;
#else
    socklen_t length = sizeof(*value);
    return ::getsockopt(static_cast<int>(fd), level, name, value, &length) == 0;
#endif
}

/// @brief 发送（流式/数据报）。
/// @param fd [in] 有效句柄。
/// @param data [in] 缓冲区。
/// @param length [in] 字节数；Windows 单次上限 INT_MAX。
/// @param flags [in] 透传 flags；跨平台请用 kMsgNoSignal。
/// @return >0 实际字节数；-1 失败（errno 已设置）。
inline std::ptrdiff_t Send(SocketHandle fd, const void* data, std::size_t length,
                           int flags) noexcept {
    const std::size_t clamped = std::min<std::size_t>(length, static_cast<std::size_t>(INT_MAX));
#if defined(_WIN32)
    const int rc = ::send(ToNative(fd), static_cast<const char*>(data),
                          static_cast<int>(clamped), flags);
#else
    const ssize_t rc = ::send(static_cast<int>(fd), data, clamped, flags);
#endif
    if (rc < 0) {
        errno = SocketErrno();
        return -1;
    }
    return static_cast<std::ptrdiff_t>(rc);
}

/// @brief 接收。
/// @param fd [in] 有效句柄。
/// @param data [out] 缓冲区；至少 length 字节。
/// @param length [in] 容量；Windows 单次上限 INT_MAX。
/// @return >0 实际字节数；0 对端关闭；-1 失败（errno 已设置）。
inline std::ptrdiff_t Recv(SocketHandle fd, void* data, std::size_t length) noexcept {
    const std::size_t clamped = std::min<std::size_t>(length, static_cast<std::size_t>(INT_MAX));
#if defined(_WIN32)
    const int rc = ::recv(ToNative(fd), static_cast<char*>(data), static_cast<int>(clamped), 0);
#else
    const ssize_t rc = ::recv(static_cast<int>(fd), data, clamped, 0);
#endif
    if (rc < 0) {
        errno = SocketErrno();
        return -1;
    }
    return static_cast<std::ptrdiff_t>(rc);
}

/// @brief 发送一个数据报到指定地址。
/// @param fd [in] 有效 UDP 句柄。
/// @param data [in] 缓冲。
/// @param length [in] 字节数；Windows 单次上限 INT_MAX。
/// @param address [in] 目标地址。
/// @param address_length [in] 地址长度。
/// @return >0 实际字节数；-1 失败（errno 已设置）。
inline std::ptrdiff_t SendTo(SocketHandle fd, const void* data, std::size_t length,
                             const sockaddr* address, socklen_t address_length) noexcept {
    const std::size_t clamped = std::min<std::size_t>(length, static_cast<std::size_t>(INT_MAX));
#if defined(_WIN32)
    const int rc = ::sendto(ToNative(fd), static_cast<const char*>(data),
                            static_cast<int>(clamped), 0, address,
                            static_cast<int>(address_length));
#else
    const ssize_t rc =
        ::sendto(static_cast<int>(fd), data, clamped, 0, address, address_length);
#endif
    if (rc < 0) {
        errno = SocketErrno();
        return -1;
    }
    return static_cast<std::ptrdiff_t>(rc);
}

/// @brief 接收一个数据报并回写来源地址。
/// @param fd [in] 有效 UDP 句柄。
/// @param data [out] 缓冲。
/// @param length [in] 容量；Windows 单次上限 INT_MAX。
/// @param address [out] 来源地址；成功时写入。
/// @param address_length [in,out] 传入容量，返回实际长度。
/// @return >0 实际字节数；-1 失败（errno 已设置）。
inline std::ptrdiff_t RecvFrom(SocketHandle fd, void* data, std::size_t length,
                               sockaddr* address, socklen_t* address_length) noexcept {
    const std::size_t clamped = std::min<std::size_t>(length, static_cast<std::size_t>(INT_MAX));
#if defined(_WIN32)
    int win_len = address_length != nullptr ? static_cast<int>(*address_length) : 0;
    const int rc = ::recvfrom(ToNative(fd), static_cast<char*>(data),
                              static_cast<int>(clamped), 0, address, &win_len);
    if (address_length != nullptr) {
        *address_length = static_cast<socklen_t>(win_len);
    }
#else
    const ssize_t rc =
        ::recvfrom(static_cast<int>(fd), data, clamped, 0, address, address_length);
#endif
    if (rc < 0) {
        errno = SocketErrno();
        return -1;
    }
    return static_cast<std::ptrdiff_t>(rc);
}

}  // namespace go2cpp::p2p::detail
