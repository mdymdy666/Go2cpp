/**
 * @file platform_compat.hpp
 * @brief bento 对 `platform/net_types.hpp` 的薄适配层。
 *
 * ## 为什么存在
 * `net_types.hpp` 已经把 socket 头与 Windows 差异收敛到一处，但仍有三个
 * POSIX 名字没有等价常量，需要调用方显式处理：
 *
 * | 名字 | POSIX | Windows（MinGW-w64 13） | 本文件的做法 |
 * |---|---|---|---|
 * | `SHUT_RD` / `SHUT_WR` / `SHUT_RDWR` | `<sys/socket.h>` 的 0/1/2 | `winsock2.h` 提供 `SD_RECEIVE`/`SD_SEND`/`SD_BOTH`，**数值与语义一一对应** | 映射为 `SD_*`（真实等价，不是占位） |
 * | `MSG_NOSIGNAL` | `send(2)` 的「不产生 SIGPIPE」标志 | 没有 SIGPIPE；向已关闭连接写返回 `WSAECONNRESET` | 定义为 `0`（不改变语义） |
 * | 非阻塞 / close-on-exec | `fcntl(F_SETFL, O_NONBLOCK)` / `FD_CLOEXEC` | `ioctlsocket(FIONBIO)`；句柄默认不可继承 | `SetNonBlocking()` / `SetCloExec()` |
 * | `TCP_NODELAY` 的 `optval` 类型 | `const void*` | `const char*` | `SetTcpNoDelay()` |
 *
 * ## 生命周期（临时层，必须删除）
 * 这些都是 **platform 层职责**：正确归宿是 `include/go2cpp/platform/net_types.hpp`
 * （或独立的 `platform/socket_compat.hpp`）。本文件只是为了让 `src/bento` 在
 * net_types 补齐前先能交叉编译，**不新增任何平台能力实现**——每一处都只是在
 * 两种原生接口之间做名字/类型映射。
 * 补完 net_types 后：删除本文件，调用点改回直接包含 `net_types.hpp`。
 *
 * ## 边界
 * - 不伪装语义不同的系统调用（`read`/`write`/`close` 等由各自的头提供）；
 * - `SetNonBlocking()` 失败时返回 false，**不**写 errno（Windows 的错误码在
 *   `WSAGetLastError()`，与 POSIX 的 errno 不同源，调用方必须按平台读取）。
 */
#pragma once

#include "go2cpp/platform/net_types.hpp"

// fcntl / F_GETFL / FD_CLOEXEC：POSIX 侧 net_types 不包含 <fcntl.h>（Windows 侧包含）。
// MinGW 也提供该头，两平台都安全。
#include <fcntl.h>

#if defined(_WIN32)
// ensure 不会被 windows.h 里的同名宏干扰：SHUT_* 在 MinGW 下完全不存在。
#ifndef SHUT_RD
#define SHUT_RD SD_RECEIVE
#endif
#ifndef SHUT_WR
#define SHUT_WR SD_SEND
#endif
#ifndef SHUT_RDWR
#define SHUT_RDWR SD_BOTH
#endif
#ifndef MSG_NOSIGNAL
// Windows 没有 SIGPIPE；send 失败通过 WSAECONNRESET/WSAECONNABORTED 返回。
#define MSG_NOSIGNAL 0
#endif
#ifndef ESHUTDOWN
// MinGW 的 <errno.h> 不定义 POSIX 的 ESHUTDOWN（socket 已被 shutdown）。
// winsock 的等价错误码是 WSAESHUTDOWN（10058），同为「通道已关闭」。
#define ESHUTDOWN WSAESHUTDOWN
#endif
#endif  // _WIN32

namespace go2cpp::bento::compat {

/**
 * @brief 把 socket 设为非阻塞（跨平台）。
 *
 * @param fd [in] socket 句柄（`SocketHandle`：Windows 64 位 `SOCKET`、POSIX `int`）。
 * @return true=设置成功；false=失败——调用方**必须**关闭该 socket 并放弃本次连接，
 *         不要继续按非阻塞语义使用它。
 *
 * ## 定位
 * 各传输实现（TCP/UDP/SOCKS5/HTTP）建连后都要设非阻塞；漏设会让 `poll`
 * 驱动的读写路径永久阻塞，整个事件循环卡死。
 *
 * ## 并发/失败语义
 * - 调用约束：socket 创建后、被任何其它线程使用前调用；
 * - 原子性：单个系统调用，无中间状态；
 * - 失败语义：`noexcept`，返回 false 时 socket 保持原状态（阻塞），由调用方关闭。
 */
inline bool SetNonBlocking(SocketHandle fd) noexcept {
#if defined(_WIN32)
    u_long mode = 1;
    return ::ioctlsocket(ToNative(fd), FIONBIO, &mode) == 0;
#else
    const int flags = ::fcntl(ToNative(fd), F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return ::fcntl(ToNative(fd), F_SETFL, flags | O_NONBLOCK) >= 0;
#endif
}

/**
 * @brief 设置 close-on-exec（跨平台，失败不致命）。
 *
 * @param fd [in] 已打开的 fd / socket。
 *
 * ## 边界
 * Windows 句柄默认不可继承（除非显式 `SetHandleInformation`），因此这里是
 * 空操作；Linux 走 `fcntl(F_SETFD, FD_CLOEXEC)`。
 */
inline void SetCloExec(SocketHandle fd) noexcept {
#if defined(_WIN32)
    (void)fd;  // Windows 句柄默认不可继承，无需处理。
#else
    const int flags = ::fcntl(ToNative(fd), F_GETFD, 0);
    if (flags >= 0) {
        (void)::fcntl(ToNative(fd), F_SETFD, flags | FD_CLOEXEC);
    }
#endif
}

/**
 * @brief 关闭 Nagle（跨平台；`TCP_NODELAY` 的 `optval` 类型不同）。
 *
 * @param fd [in] 已连接的 TCP socket。
 * @return true=设置成功。
 *
 * ## 边界
 * Linux 的 `setsockopt` 收 `const void*`，Windows 收 `const char*`；这里按平台
 * 传正确的指针类型，**不做** `reinterpret_cast` 之后的语义改写。
 */
inline bool SetTcpNoDelay(SocketHandle fd) noexcept {
    const int enabled = 1;
#if defined(_WIN32)
    return ::setsockopt(ToNative(fd), IPPROTO_TCP, TCP_NODELAY,
                        reinterpret_cast<const char*>(&enabled),
                        static_cast<int>(sizeof(enabled))) == 0;
#else
    return ::setsockopt(ToNative(fd), IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)) == 0;
#endif
}

// ---------------------------------------------------------------------------
// socket 调用的小包装：只处理「Windows 与 POSIX 的指针/长度类型不同」，
// 语义、参数顺序、返回值完全一致，不改变调用方逻辑。
// ---------------------------------------------------------------------------

/**
 * @brief `setsockopt` 跨平台包装（Windows 的 `optval` 是 `const char*`）。
 * @return 与 `setsockopt` 相同：0 成功，-1 失败（错误码在 errno / WSAGetLastError）。
 */
inline int SetSockOpt(SocketHandle fd, int level, int name, const void* value,
                      socklen_t value_len) noexcept {
#if defined(_WIN32)
    return ::setsockopt(ToNative(fd), level, name,
                        static_cast<const char*>(value), static_cast<int>(value_len));
#else
    return ::setsockopt(ToNative(fd), level, name, value, value_len);
#endif
}

/**
 * @brief `getsockopt` 跨平台包装（Windows 的 `optval` 是 `char*`，长度是 `int*`）。
 * @param value_len [in,out] 传入缓冲区大小，返回实际长度；不可为 nullptr。
 */
inline int GetSockOpt(SocketHandle fd, int level, int name, void* value,
                      socklen_t* value_len) noexcept {
#if defined(_WIN32)
    return ::getsockopt(ToNative(fd), level, name,
                        static_cast<char*>(value),
                        reinterpret_cast<int*>(value_len));
#else
    return ::getsockopt(ToNative(fd), level, name, value, value_len);
#endif
}

/** @brief `send` 跨平台包装（Windows 缓冲区是 `const char*`，长度 `int`）。 */
inline ssize_t Send(SocketHandle fd, const void* data, std::size_t bytes, int flags) noexcept {
#if defined(_WIN32)
    return ::send(ToNative(fd), static_cast<const char*>(data),
                  static_cast<int>(bytes), flags);
#else
    return ::send(ToNative(fd), data, bytes, flags);
#endif
}

/** @brief `recv` 跨平台包装（Windows 缓冲区是 `char*`，长度 `int`）。 */
inline ssize_t Recv(SocketHandle fd, void* data, std::size_t bytes, int flags) noexcept {
#if defined(_WIN32)
    return ::recv(ToNative(fd), static_cast<char*>(data),
                  static_cast<int>(bytes), flags);
#else
    return ::recv(ToNative(fd), data, bytes, flags);
#endif
}

/** @brief `sendto` 跨平台包装（同上，另有 `socklen_t` → `int`）。 */
inline ssize_t SendTo(SocketHandle fd, const void* data, std::size_t bytes, int flags,
                      const sockaddr* to, socklen_t to_len) noexcept {
#if defined(_WIN32)
    return ::sendto(ToNative(fd), static_cast<const char*>(data),
                    static_cast<int>(bytes), flags, to, static_cast<int>(to_len));
#else
    return ::sendto(ToNative(fd), data, bytes, flags, to, to_len);
#endif
}

/** @brief `recvfrom` 跨平台包装（同上）。 */
inline ssize_t RecvFrom(SocketHandle fd, void* data, std::size_t bytes, int flags,
                        sockaddr* from, socklen_t* from_len) noexcept {
#if defined(_WIN32)
    return ::recvfrom(ToNative(fd), static_cast<char*>(data),
                      static_cast<int>(bytes), flags, from,
                      reinterpret_cast<int*>(from_len));
#else
    return ::recvfrom(ToNative(fd), data, bytes, flags, from, from_len);
#endif
}

}  // namespace go2cpp::bento::compat
