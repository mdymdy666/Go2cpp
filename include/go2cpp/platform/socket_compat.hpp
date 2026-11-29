/**
 * @file socket_compat.hpp
 * @brief socket 句柄原语的跨平台入口：创建 / 关闭 / 非阻塞 / close-on-exec / 选项 / 等待。
 *
 * ## 为什么存在
 * `p2p/transport.cpp`、`tunnel/net.cpp`、`rpc/transport.cpp` 直接调用
 * `::socket(family, SOCK_DGRAM | SOCK_CLOEXEC, 0)`、`::fcntl(F_SETFD)`、
 * `::setsockopt(fd, ..., &value, sizeof(value))`。这三类写法在 Windows 目标上
 * 分别对应三种不同的失败：
 *
 * | 写法 | Linux | Windows | 本头怎么做 |
 * |---|---|---|---|
 * | `SOCK_CLOEXEC` | Linux 专有打开标志 | **未声明**（编译失败）；句柄默认不可继承 | `CreateSocket`：POSIX 带 `SOCK_CLOEXEC`，Windows 普通 `socket()` |
 * | `fcntl(F_SETFD/F_GETFD)` | 原生 | **未声明**（编译失败） | `SetCloExecSocket`：Windows 显式清 `HANDLE_FLAG_INHERIT` |
 * | `fcntl(F_SETFL, O_NONBLOCK)` | 原生 | **未声明**；`ioctlsocket(FIONBIO)` 才是等价物 | `SetNonBlockingSocket` |
 * | `setsockopt(..., const void*, socklen_t)` | `const void*` | `const char*`（**按 int 指针传会编译错**） | `SetSocketOptionInt` 逐平台转换 |
 * | `close(fd)` | 关 fd | **`closesocket`**；`close` 对 `SOCKET` 无效 | `CloseSocket` |
 *
 * ## 句柄类型
 * 一律用 `net_types.hpp` 的 `SocketHandle`（POSIX `int` / Windows `uintptr_t`），
 * 不把 `SOCKET` 塞进 `int`。已有手写 `int m_fd` 的模块（p2p/tunnel/rpc）在
 * **Windows 上本来就不完整**（`int` 装不下 64 位 `SOCKET`），本头不掩盖这一点：
 * 需要时由调用方显式 `static_cast`，并自行承担截断风险。
 *
 * ## 命名空间（容易误用）
 * `SocketHandle` / `ToNative` / `IsValidSocket` / `kInvalidSocket` /
 * `PollSocketOnce` / `PollSocketsOnce` 由 `net_types.hpp` 定义在**全局命名空间**
 * （历史原因：与系统头的 `socket`/`sockaddr`/`poll` 保持同一层）。因此
 * **不要**写 `go2cpp::platform::SocketHandle`——它不存在，会编译失败；
 * 直接用全局名。只有本头里的 `CreateSocket` / `CloseSocket` / `Send` / `Recv` /
 * `Accept` / `WaitSocket` 等才在 `go2cpp::platform` 下。
 *
 * ## 边界
 * - 不封装 `bind`/`connect`/`accept`/`getaddrinfo`：参数类型由
 *   `net_types.hpp` 统一，语义两个平台一致，没有封装收益。
 * - 不实现 `SO_REUSEADDR` 的语义反转：那是 `socket_option.hpp` 的职责。
 *
 * @author go2cpp contributors
 * @date 2026-11-10
 * @copyright MIT License
 */

#pragma once

#include "go2cpp/platform/last_error.hpp"  // WsaToErrno：把 WSA 码归一成 errno
#include "go2cpp/platform/net_types.hpp"

#if defined(_WIN32)
#include <timeapi.h>  // timeBeginPeriod（winmm.lib）；依赖已包含的 windows.h/winsock2.h
#endif

#include <cerrno>
#include <climits>  // INT_MAX：Windows 的 send/recv 长度是 int
#include <fcntl.h>  // POSIX: fcntl / F_GETFL / F_SETFD / FD_CLOEXEC（net_types 的 POSIX 分支不含）

namespace go2cpp::platform {

/**
 * @brief 创建 socket，并保证句柄不可被子进程继承。
 *
 * @param family   [in] `AF_INET` / `AF_INET6` / `AF_UNIX`（取决于平台能力）。
 * @param type     [in] `SOCK_STREAM` / `SOCK_DGRAM`；**不要**再或上 `SOCK_CLOEXEC`。
 * @param protocol [in] 通常 0 或 `IPPROTO_TCP` / `IPPROTO_UDP`。
 * @return 有效句柄（用 `IsValidSocket` 判断）；失败返回 `kInvalidSocket`，
 *         错误码在 `errno`（Windows 上为 `WSAGetLastError` 的返回值；
 *         `WSAStartup` 失败时其原始返回码同样经 `WSASetLastError` 转发）。
 *
 * ## 平台差异
 * - Linux：优先 `socket(family, type | SOCK_CLOEXEC, protocol)`；老内核返回
 *   `EINVAL` 时退回普通 `socket` 再 `fcntl(F_SETFD, FD_CLOEXEC)`；
 * - Windows：`socket(family, type, protocol)`；`SOCKET` 默认不可继承，无需额外标志。
 */
#if defined(_WIN32)
namespace detail {

/**
 * @brief 把 `WSAStartup` 的返回码落成「上层可读到」的错误码。
 *
 * @param startup_code [in] `WSAStartup` 的原始返回码：0 = 成功；非 0 为
 *        `WSASYSNOTREADY(10091)` / `WSAVERNOTSUPPORTED(10092)` /
 *        `WSAEINVAL(10022)` 等。
 * @return true = 初始化成功；false = 失败，且 `WSAGetLastError()` 已被置为
 *         `startup_code`。
 *
 * ## 定位
 * `WSAStartup` 与其它 Winsock API 的约定不同：失败码**直接作为返回值**，
 * **不写** `WSAGetLastError()`。若这里不显式转发，`CreateSocket` 返回
 * `kInvalidSocket` 后，调用方读 `LastSocketErrorCode()` 得到的是 0（或上一次
 * 调用的残留码），表现为 `socket(...) failed: error 0`（A-4 即此缺陷）。
 *
 * ## 并发/失败语义
 * 无状态；`WSASetLastError` 只影响当前线程的 last-error 槽，可从任意线程
 * 调用。独立成函数而非内联在 `EnsureWinsockOnce` 里，是为了让「失败码转发」
 * 这条分支可以被单测注入（真实 `WSAStartup` 失败在测试环境无法可靠构造）。
 */
inline bool ApplyWinsockStartupResult(int startup_code) noexcept {
    if (startup_code == 0) {
        return true;
    }
    ::WSASetLastError(startup_code);
    return false;
}

}  // namespace detail

/**
 * @brief 进程级 WSA 初始化（幂等，**不配对** `WSACleanup`）。
 *
 * @details Windows 上任何 `socket()` / `getaddrinfo()` 之前必须先 `WSAStartup`，
 *          否则统一返回 `WSAENOTINITIALISED(10093)`，而 `errno` 仍是 0 ——
 *          调用方看到的是「socket: No error」这种无从排查的失败（tunnel 在
 *          2026-11-11 就是这样暴露的）。这里把它收口到 CreateSocket 内部：
 *          凡是走 platform 层的 socket 创建都不再依赖调用方先初始化。
 *
 *          与 src/network/winsock_init.hpp 的 `go2cpp::net::EnsureWinsock()`
 *          同源同语义（都是 call_once + 不 Cleanup）；两处各自独立是因为
 *          platform 不能反向依赖 network（分层约束）。WSAStartup 可重复调用，
 *          不会互相干扰。
 * @return
 * - true：已初始化（或之前已成功）；
 * - false：`WSAStartup` 失败——此时 `LastSocketErrorCode()` 读到的是它的
 *   **真实返回码（非 0）**，调用方不得把 0 当「无错误」。
 */
inline bool EnsureWinsockOnce() noexcept {
    // 返回码只取一次：与旧实现的 call_once 语义一致（失败后不重试，避免
    // 半初始化；进程生命周期内 WSA 未就绪就始终是同一个原因）。
    static const int startup_code = [] {
        // Windows 默认定时器粒度是 15.6ms：WSAPoll(1ms) 实测 p50=15.5ms、
        // WSAPoll(5ms) 也是 15.5ms（2026-11-12 loopback 实测）。bento 的
        // PeerHub::RunOnce(5ms)/TestClient::PumpFor(1ms) 依赖 1ms 级超时，
        // 粒度不修就会出现「等待被放大 15 倍」——link_server case8 实测
        // 52.8s（Linux 2.4s）与测试超时误判都源于此。
        // 处理方式与 Go 1.4 runtime 一致：runtime/os_windows.c:135 在初始化
        // 时 stdcall timeBeginPeriod(1)，且**不配对 timeEndPeriod**（进程退出
        // 自然释放），因此本处同样不配对，与不配对 WSACleanup 的策略相同。
        // 实测：调用后 WSAPoll(1ms) p50=1.15ms、WSAPoll(5ms) p50=5.16ms。
        (void)::timeBeginPeriod(1);
        WSADATA data{};
        return ::WSAStartup(MAKEWORD(2, 2), &data);
    }();
    return detail::ApplyWinsockStartupResult(startup_code);
}
#endif

/// @brief 构造/编码 Socket。
inline SocketHandle CreateSocket(int family, int type, int protocol) noexcept {
#if defined(_WIN32)
    if (!EnsureWinsockOnce()) {
        return kInvalidSocket;
    }
    const SOCKET handle = ::socket(family, type, protocol);
    if (handle == INVALID_SOCKET) {
        // 项目既有契约是「Windows 错误码在 WSAGetLastError」；但大量调用点按
        // POSIX 习惯读 errno（如 SocketErrorText("socket", errno)），Windows
        // 上会得到 0 / 残留值。这里把 WSA 码归一后同时写 errno，两个错误域
        // 都可读（P2-13：CreateSocket 失败不写 errno）。
        errno = WsaToErrno(::WSAGetLastError());
        return kInvalidSocket;
    }
    return static_cast<SocketHandle>(handle);
#else
    int fd = -1;
#if defined(SOCK_CLOEXEC)
    fd = ::socket(family, type | SOCK_CLOEXEC, protocol);
    if (fd < 0 && errno == EINVAL) {
        fd = ::socket(family, type, protocol);  // 老内核不认识 SOCK_CLOEXEC
    }
#else
    fd = ::socket(family, type, protocol);
#endif
    if (fd < 0) {
        return kInvalidSocket;
    }
    // 兜底：即使 SOCK_CLOEXEC 生效，也显式设一次（幂等，代价一次 syscall）。
    (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
#endif
}

/**
 * @brief 关闭 socket 句柄（POSIX `close` / Windows `closesocket`）。
 *
 * @param fd [in] socket 句柄；`kInvalidSocket` 时安全忽略（幂等）。
 * @note 关闭失败不报告：调用方通常在析构/清理路径，已无法补救；
 *         需要诊断时在调用前自行检查 `IsValidSocket`。
 */
inline void CloseSocket(SocketHandle fd) noexcept {
    if (!IsValidSocket(fd)) {
        return;
    }
#if defined(_WIN32)
    (void)::closesocket(ToNative(fd));
#else
    (void)::close(ToNative(fd));
#endif
}

/**
 * @brief 把 socket 设为非阻塞。
 *
 * @param fd [in] socket 句柄；借用，不接管所有权。
 * @return `true` 成功；`false` 失败（Linux `errno` / Windows `WSAGetLastError`）。
 *
 * ## 平台差异
 * - Linux：`fcntl(F_GETFL | F_SETFL, O_NONBLOCK)`；
 * - Windows：`ioctlsocket(FIONBIO)`。
 */
inline bool SetNonBlockingSocket(SocketHandle fd) noexcept {
#if defined(_WIN32)
    u_long mode = 1;
    if (::ioctlsocket(ToNative(fd), FIONBIO, &mode) != 0) {
        // Windows 的错误域是 WSA，不是 errno：调用方按 POSIX 判据读 errno
        // 会得到 0/残留值（缺陷 D1）。这里统一归一到 errno，失败后始终可读。
        errno = WsaToErrno(::WSAGetLastError());
        return false;
    }
    return true;
#else
    const int flags = ::fcntl(ToNative(fd), F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return ::fcntl(ToNative(fd), F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

/**
 * @brief 把 socket 设回阻塞模式（`SetNonBlockingSocket` 的逆操作）。
 *
 * @param fd [in] socket 句柄；借用。
 * @return `true` 成功；`false` 失败（`errno` / `WSAGetLastError`）。
 *
 * @note 连接建立后通常要清掉非阻塞：否则后续 `send`/`recv` 会返回
 *       `EAGAIN`，而上层若没有超时重试逻辑就会把「暂时没数据」当成错误。
 */
inline bool SetBlockingSocket(SocketHandle fd) noexcept {
#if defined(_WIN32)
    u_long mode = 0;
    if (::ioctlsocket(ToNative(fd), FIONBIO, &mode) != 0) {
        // 与 SetNonBlockingSocket 同：统一错误域（D1）。
        errno = WsaToErrno(::WSAGetLastError());
        return false;
    }
    return true;
#else
    const int flags = ::fcntl(ToNative(fd), F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return ::fcntl(ToNative(fd), F_SETFL, flags & ~O_NONBLOCK) == 0;
#endif
}

/**
 * @brief 对**已打开**的 socket 设置 close-on-exec。
 *
 * @param fd [in] socket 句柄；借用。
 * @return `true` 已设置（有效句柄）；`false` 失败（含无效句柄）。
 *
 * ## 平台差异
 * - Linux：`fcntl(F_SETFD, FD_CLOEXEC)`；
 * - Windows：`SOCKET` 句柄默认不可继承，`CreateSocket` 也未设可继承标志，
 *   因此这里是**幂等空操作**。仍显式尝试一次 `SetHandleInformation`，以防
 *   调用方持有由其它路径创建的、被设过 `HANDLE_FLAG_INHERIT` 的句柄。
 *   **注意**：它对无效句柄（`kInvalidSocket`）会失败并返回 `false`——
 *   文档旧版写的「Windows 上恒为 true」与实现不符，已按实现更正。
 */
inline bool SetCloExecSocket(SocketHandle fd) noexcept {
#if defined(_WIN32)
    const HANDLE handle = reinterpret_cast<HANDLE>(ToNative(fd));
    if (::SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0) == 0) {
        // Win32 错误域（非 WSA）：WsaToErrno 对未知码退化为 EIO；原始码仍可
        // 从 GetLastError() 读到，诊断日志不受影响（D3）。
        errno = WsaToErrno(static_cast<int>(::GetLastError()));
        return false;
    }
    return true;
#else
    return ::fcntl(ToNative(fd), F_SETFD, FD_CLOEXEC) == 0;
#endif
}

/**
 * @brief 设置整数值 socket 选项（`setsockopt` 的跨平台入口）。
 *
 * @param fd      [in] socket 句柄；借用。
 * @param level   [in] 协议层（`SOL_SOCKET` / `IPPROTO_TCP` / `IPPROTO_IPV6` …）。
 * @param optname [in] 选项名（`SO_REUSEADDR` / `TCP_NODELAY` / `IPV6_V6ONLY` …）。
 * @param value   [in] 整数值（布尔选项传 1）。
 * @return `true` 成功；`false` 失败（`errno` / `WSAGetLastError`）。
 *
 * ## 为什么需要
 * POSIX 的 `setsockopt` 第四个参数是 `const void*`，Windows 是 `const char*`；
 * 直接传 `&value` 在 Windows 上编译失败（`const int*` → `const char*` 不兼容）。
 * 统一在内部 `reinterpret_cast<const char*>`，调用点不再关心。
 */
inline bool SetSocketOptionInt(SocketHandle fd, int level, int optname,
                               int value) noexcept {
    if (::setsockopt(ToNative(fd), level, optname,
                     reinterpret_cast<const char*>(&value),
                     static_cast<socklen_t>(sizeof(value))) == 0) {
        return true;
    }
#if defined(_WIN32)
    // 统一错误域：POSIX 的 setsockopt 自己写 errno，Windows 只设 WSA 码（D2）。
    errno = WsaToErrno(::WSAGetLastError());
#endif
    return false;
}

/**
 * @brief 读取整数值 socket 选项（`getsockopt` 的跨平台入口）。
 *
 * @param fd      [in] socket 句柄；借用。
 * @param level   [in] 协议层（`SOL_SOCKET` 等）。
 * @param optname [in] 选项名（`SO_ERROR` / `SO_RCVBUF` 等）。
 * @param value   [out] 接收整数值；不可为 nullptr，失败时保持原值。
 * @return `true` 成功；`false` 失败（`errno` / `WSAGetLastError`）。
 *
 * @note POSIX 的 `getsockopt` 用 `socklen_t*`、值指针是 `void*`；Windows 的
 *       值指针是 `char*`、长度是 `int*`。统一在内部转换，调用点不用写平台分支。
 */
inline bool GetSocketOptionInt(SocketHandle fd, int level, int optname,
                               int* value) noexcept {
    if (value == nullptr) {
        errno = EINVAL;
        return false;
    }
    socklen_t length = static_cast<socklen_t>(sizeof(*value));
    if (::getsockopt(ToNative(fd), level, optname,
                     reinterpret_cast<char*>(value), &length) == 0) {
        return true;
    }
#if defined(_WIN32)
    // 统一错误域（D2）。
    errno = WsaToErrno(::WSAGetLastError());
#endif
    return false;
}

/**
 * @brief 发送数据（`send(2)` 的跨平台入口）。
 *
 * @param fd     [in] 已连接的 socket 句柄；借用。
 * @param data   [in] 待发数据；`length > 0` 时不可为 nullptr。
 * @param length [in] 字节数；Windows 单次上限 `INT_MAX`，超出返回 `EINVAL`。
 * @param flags  [in] `MSG_NOSIGNAL` 等（由 `net_types.hpp` 定义）。
 * @return 已发送字节数；`-1` 失败（`errno` 已设置）。
 *
 * @note POSIX 的 `send` 接受 `const void*`，Windows 接受 `const char*`；
 *       差异在内部吸收，调用方不用 `reinterpret_cast`。
 */
inline ssize_t Send(SocketHandle fd, const void* data, std::size_t length,
                    int flags) noexcept {
#if defined(_WIN32)
    if (length > static_cast<std::size_t>(INT_MAX)) {
        errno = EINVAL;
        return -1;
    }
    const int sent = ::send(ToNative(fd), static_cast<const char*>(data),
                            static_cast<int>(length), flags);
    if (sent == -1) {
        // send 失败不写 errno：统一错误域，否则调用方读到的是上一次的值。
        errno = WsaToErrno(::WSAGetLastError());
    }
    return static_cast<ssize_t>(sent);
#else
    return ::send(ToNative(fd), data, length, flags);
#endif
}

/**
 * @brief 接收数据（`recv(2)` 的跨平台入口）。
 *
 * @param fd     [in] socket 句柄；借用。
 * @param buffer [out] 接收缓冲区；`length > 0` 时不可为 nullptr。
 * @param length [in] 缓冲区容量；Windows 单次上限 `INT_MAX`。
 * @param flags  [in] 接收标志（通常 0）。
 * @return 读到的字节数（0 = 对端关闭）；`-1` 失败（`errno` 已设置）。
 */
inline ssize_t Recv(SocketHandle fd, void* buffer, std::size_t length,
                    int flags) noexcept {
#if defined(_WIN32)
    if (length > static_cast<std::size_t>(INT_MAX)) {
        errno = EINVAL;
        return -1;
    }
    const int received = ::recv(ToNative(fd), static_cast<char*>(buffer),
                                static_cast<int>(length), flags);
    if (received == -1) {
        // 与 Send 同：Windows 的 recv 只设 WSA 码，这里统一成 errno。
        errno = WsaToErrno(::WSAGetLastError());
    }
    return static_cast<ssize_t>(received);
#else
    return ::recv(ToNative(fd), buffer, length, flags);
#endif
}

/**
 * @brief 发送一个数据报（`sendto(2)` 的跨平台入口）。
 *
 * @param fd             [in] 未连接的 socket 句柄；借用。
 * @param data           [in] 数据报内容；`length > 0` 时不可为 nullptr。
 * @param length         [in] 字节数；Windows 单次上限 `INT_MAX`。
 * @param flags          [in] 发送标志（通常 0）。
 * @param address        [in] 目标地址；不可为 nullptr。
 * @param address_length [in] 目标地址结构长度（`socklen_t`，Windows 同为 int）。
 * @return 已发送字节数；`-1` 失败。
 */
inline ssize_t SendTo(SocketHandle fd, const void* data, std::size_t length,
                      int flags, const sockaddr* address,
                      socklen_t address_length) noexcept {
#if defined(_WIN32)
    if (length > static_cast<std::size_t>(INT_MAX)) {
        errno = EINVAL;
        return -1;
    }
    return ::sendto(ToNative(fd), static_cast<const char*>(data),
                    static_cast<int>(length), flags, address, address_length);
#else
    return ::sendto(ToNative(fd), data, length, flags, address, address_length);
#endif
}

/**
 * @brief 接收一个数据报并回填来源地址（`recvfrom(2)` 的跨平台入口）。
 *
 * @param fd             [in] socket 句柄；借用。
 * @param buffer         [out] 接收缓冲区；`length > 0` 时不可为 nullptr。
 * @param length         [in] 缓冲区容量；Windows 单次上限 `INT_MAX`。
 * @param flags          [in] 接收标志（通常 0）。
 * @param address        [out] 来源地址；可为 nullptr 表示不关心。
 * @param address_length [in,out] 调用前是 `address` 容量，返回后是实际长度；
 *                       `address` 为 nullptr 时可为 nullptr。
 * @return 读到的字节数；`-1` 失败。
 */
inline ssize_t RecvFrom(SocketHandle fd, void* buffer, std::size_t length,
                        int flags, sockaddr* address,
                        socklen_t* address_length) noexcept {
#if defined(_WIN32)
    if (length > static_cast<std::size_t>(INT_MAX)) {
        errno = EINVAL;
        return -1;
    }
    return ::recvfrom(ToNative(fd), static_cast<char*>(buffer),
                      static_cast<int>(length), flags, address, address_length);
#else
    return ::recvfrom(ToNative(fd), buffer, length, flags, address,
                      address_length);
#endif
}

/**
 * @brief 接受一个连接（`accept4(..., SOCK_CLOEXEC)` 的跨平台入口）。
 *
 * @param fd      [in] 监听 socket 句柄；借用。
 * @param address [out] 对端地址；可为 nullptr。
 * @param length  [in,out] 地址容量/实际长度；`address` 为 nullptr 时可为 nullptr。
 * @return 新连接句柄（`IsValidSocket` 判断）；失败返回 `kInvalidSocket`。
 *
 * ## 平台差异
 * - Linux：`accept4(SOCK_CLOEXEC)`（一次系统调用完成）；
 * - 其它 POSIX：`accept` + `fcntl(F_SETFD, FD_CLOEXEC)`；
 * - Windows：`accept`（`SOCKET` 默认不可继承）。
 */
inline SocketHandle Accept(SocketHandle fd, sockaddr* address,
                           socklen_t* length) noexcept {
#if defined(_WIN32)
    const SOCKET accepted = ::accept(ToNative(fd), address, length);
    if (accepted == INVALID_SOCKET) {
        return kInvalidSocket;
    }
    return static_cast<SocketHandle>(accepted);
#else
#  if defined(__linux__)
    const int accepted = ::accept4(ToNative(fd), address, length, SOCK_CLOEXEC);
    if (accepted < 0) {
        return kInvalidSocket;
    }
    return accepted;
#  else
    const int accepted = ::accept(ToNative(fd), address, length);
    if (accepted < 0) {
        return kInvalidSocket;
    }
    (void)::fcntl(accepted, F_SETFD, FD_CLOEXEC);
    return accepted;
#  endif
#endif
}

/**
 * @brief 半关闭 socket（`shutdown(2)` 的跨平台入口）。
 *
 * @param fd  [in] socket 句柄；借用。
 * @param how [in] `SHUT_RD` / `SHUT_WR` / `SHUT_RDWR`（由 `net_types.hpp` 映射到
 *                Windows 的 `SD_RECEIVE`/`SD_SEND`/`SD_BOTH`，数值相同）。
 * @return `true` 成功；`false` 失败。
 */
inline bool ShutdownSocket(SocketHandle fd, int how) noexcept {
    return ::shutdown(ToNative(fd), how) == 0;
}

/**
 * @brief 等待 socket 就绪（`poll(2)` 的 socket 专用入口）。
 *
 * @param fd         [in] socket 句柄；借用。
 * @param events     [in] `POLLIN` / `POLLOUT`（可位或）。
 * @param timeout_ms [in] 超时毫秒；0 立即返回，负数无限等待。
 * @return >0 就绪个数；0 超时；`-1` 失败。
 *
 * ## 平台差异
 * Windows 走 `WSAPoll`（`net_types.hpp` 已把 `pollfd` 映射为 `WSAPOLLFD`、
 * `nfds_t` 映射为 `ULONG`）。注意 `POLLIN` 等常量在 Windows 上是**不同数值**
 * （`POLLIN=0x0300`），调用方必须用宏名比较，不能写字面量。
 *
 * @note 普通文件/管道句柄在 Windows 上不能用本函数（`WSAPOLLFD.fd` 是
 *       `SOCKET`）；文件 fd 的能力缺口见 `file_io.hpp` 的 `WaitFd`。
 */
inline int WaitSocket(SocketHandle fd, short events, int timeout_ms) noexcept {
    pollfd entry{};
    entry.fd = ToNative(fd);
    entry.events = events;
    entry.revents = 0;
    // 非限定调用：Windows 解析到 net_types.hpp 在全局命名空间定义的 poll() 包装；
    // POSIX 解析到全局 `poll(2)`。MinGW 的 winsock2.h 没有全局 poll，
    // 两条路径都不依赖 winsock2.h 是否声明全局 poll。
    return poll(&entry, static_cast<nfds_t>(1), timeout_ms);
}

}  // namespace go2cpp::platform
