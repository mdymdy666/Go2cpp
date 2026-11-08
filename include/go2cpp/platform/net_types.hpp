/**
 * @file net_types.hpp
 * @brief 四件 POSIX socket 头的跨平台统一入口。
 *
 * ## 为什么存在
 * 网络/地址解析代码原本直接包含 `<sys/socket.h>`、`<netinet/in.h>`、
 * `<arpa/inet.h>`、`<netdb.h>`。这四件头在 Windows 上不存在：MinGW-w64 / MSVC
 * 用 `winsock2.h` + `ws2tcpip.h` 提供同一批**类型与函数**
 * （`sockaddr`、`sockaddr_in6`、`sockaddr_storage`、`socklen_t`、`AF_INET`、
 * `getaddrinfo`、`freeaddrinfo`、`inet_pton`、`inet_ntop`、`INET6_ADDRSTRLEN` …）。
 * 若在每个翻译单元里手写平台分支，既啰嗦又容易漏；统一收敛到本头后，
 * **需要 socket 类型/地址解析的文件只包含本头**，Windows 交叉编译不再报
 * `fatal error: sys/socket.h: No such file or directory`。
 *
 * ## 包含什么
 * - **Windows（`_WIN32`）**，顺序不可调换：
 *   1. `winsock2.h` —— 必须**先于** `windows.h`：`windows.h` 会拉入旧版
 *      `winsock.h`，后包含 `winsock2.h` 会触发重定义；
 *   2. `ws2tcpip.h` —— `sockaddr_in6` / `sockaddr_storage` / `socklen_t` /
 *      `INET6_ADDRSTRLEN` / `getaddrinfo` / `inet_pton` / `inet_ntop`；
 *   3. `windows.h` —— Win32 基础类型与错误码。用 `WIN32_LEAN_AND_MEAN` 裁掉
 *      MFC/OLE/RPC 等大半内容，用 `NOMINMAX` 防止 `min`/`max` 宏破坏
 *      `std::min` / `std::max` / `std::numeric_limits<T>::max()`。
 *   另：本头**不设** `_WIN32_WINNT`——`inet_pton`/`inet_ntop` 要求
 *   `>= 0x0600`，MinGW-w64 13 默认已是 `0x0A00`；若工具链默认更低，调用方
 *   必须在包含本头之前自行定义，否则会缺 `inet_pton` 声明。
 * - **其他平台（POSIX）**：聚合 `sys/socket.h`、`netinet/in.h`、`arpa/inet.h`、
 *   `netdb.h`、`unistd.h`、`sys/un.h`，与原写法等价，Linux 行为不变。
 *
 * ## Unix domain socket（`sockaddr_un`）在 Windows 下的现状与限制
 *
 * **类型层（编译期）**：`AF_UNIX` 由 `winsock2.h` 提供；`sockaddr_un` /
 * `UNIX_PATH_MAX` 由 Windows SDK 的 `<afunix.h>` 提供（MinGW-w64 13 实测自带，
 * 位于 `x86_64-w64-mingw32/include/afunix.h`）。因此本头在 Windows 分支包含
 * `<afunix.h>`，**Unix 地址类型在所有平台都可编译**，调用方不需要 `#if` 守卫；
 * 其布局与 POSIX 一致（`ADDRESS_FAMILY` 2 字节 + `sun_path[108]`，
 * `offsetof(sun_path) == 2`、`sizeof(sockaddr_un) == 110`）。
 * 若工具链缺少该头（早于 Windows SDK 1803），本头用与 SDK 完全一致的最小定义
 * 兜底，布局不变。
 *
 * **运行时层（真正的限制）**——与 Linux 不同，必须由调用方明确处理：
 * 1. `AF_UNIX` 套接字只在 **Windows 10 1803+** 可用；更早的系统上
 *    `socket(AF_UNIX, ...)` 直接失败（`WSAEAFNOSUPPORT`），调用方拿到的是空
 *    `Socket::Ptr`，**必须**检查返回值，不能继续使用；
 * 2. **只支持文件系统路径**，且 `sun_path` 必须以 NUL 结尾；**不支持 Linux
 *    抽象命名空间**（以 NUL 开头的 `sun_path`）。本项目的 `net::UnixAddress`
 *    在 Windows 上对抽象路径**抛 `std::invalid_argument`**，绝不静默降级成
 *    「看起来能用」的半成品地址；
 * 3. `sun_path` 上限同为 108 字节，但 Windows 走 AF_UNIX 转换层，超出实现约束的
 *    路径会在 `bind`/`connect` 时运行时报错。
 *
 * 结论：上述差异**只影响 Unix 套接字的运行行为，不影响 Windows 交叉编译**。
 * 需要 Unix 套接字的诊断/`os::monitor` 传输层在 Windows 上应视为「运行时不支持」，
 * 而不是「编译期不可用」。
 *
 * ## 边界：不覆盖什么
 * - **不封装 POSIX 函数**：`read`/`write`/`close`/`poll`/`socketpair`/
 *   `recvmmsg`/`sendmmsg` 在 Windows 上名字或语义不同，本头只统一**类型与
 *   地址解析**。需要这些函数的翻译单元仍然只在 POSIX 上可编译——它们的
 *   头缺失（`poll.h`、`sys/uio.h`、`sys/syscall.h`、`ifaddrs.h` …）属于
 *   后续轮次，不在本头职责内（见 `docs/reports/windows-syntax-scan.md`）。
 * - `<sys/un.h>` 由本头统一提供（Windows 下等价物是 `<afunix.h>`，见上一节）；
 *   但**不提供** `<netinet/tcp.h>`（`TCP_NODELAY`）——Windows 无对应头，
 *   仍有 14 个文件需要专门适配。
 * - 不提供 `SOCK_CLOEXEC` / `SOCK_NONBLOCK` 等 Linux 专有 socket 标志——
 *   Windows 的句柄默认不可继承，语义等价物需要调用方显式适配。
 * - **不重复 typedef** `socklen_t` / `ssize_t` / `sockaddr_storage`：
 *   MinGW-w64 的 `ws2tcpip.h` 已提供，重复定义会冲突。
 * - **需要补的类型**：MinGW-w64 没有 POSIX 的 `sa_family_t`（Windows 的等价类型是
 *   `ADDRESS_FAMILY`，即 `USHORT`），本头在 Windows 分支补一个等价 typedef；
 *   用 `_SA_FAMILY_T_DEFINED` 守卫，避免与将来提供该名的工具链冲突。
 *
 * ## 用法
 * ```cpp
 * #include "go2cpp/platform/net_types.hpp"  // 必须早于任何其它 Windows 头
 * #include <windows.h>                       // 安全：winsock2.h 已在前面
 * ```
 * 若某个 TU 在包含本头之前已经包含过 `windows.h` / `winsock.h`，
 * `winsock2.h` 的顺序保护就失效了——必须先包含本头。
 */
#pragma once

#if defined(_WIN32)
// winsock2.h 必须先于 windows.h：否则 windows.h 会拉入旧 winsock.h 造成重定义。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// windows.h 默认把 min/max 定义成宏，会破坏 std::min/std::max。
#ifndef NOMINMAX
#define NOMINMAX
#endif
// inet_pton/inet_ntop 需要 _WIN32_WINNT >= 0x0600；本头不覆盖调用方的定义，
// MinGW-w64 13 默认 0x0A00 已满足。
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

// windows.h（winbase.h）定义了 `#define Yield() SwitchToThread()`，会劫持本项目
// 的协程让出函数 `Scheduler::Yield(task)`，报
// "macro \"Yield\" passed 1 arguments, but takes just 0"。取消这个宏：Windows 上
// 没有任何 API 叫 Yield，也不会有人依赖该宏。
#ifdef Yield
#undef Yield
#endif

// Unix domain socket：`AF_UNIX`（=1）已由 winsock2.h 给出；`sockaddr_un` /
// `UNIX_PATH_MAX` 由 Windows SDK 的 afunix.h 给出（MinGW-w64 13 实测自带）。
// 若工具链没有该头（早于 Windows SDK 1803），用与 SDK 完全一致的定义兜底，
// 保证 offsetof/sizeof 与 POSIX 相同。运行时限制见文件头「Unix domain socket」一节。
#if defined(__has_include)
#  if __has_include(<afunix.h>)
#    define GO2CPP_HAS_AFUNIX_H 1
#  endif
#endif
#if defined(GO2CPP_HAS_AFUNIX_H)
#include <afunix.h>
#else
#ifndef _AFUNIX_
#define _AFUNIX_
#define UNIX_PATH_MAX 108
typedef struct sockaddr_un {
    ADDRESS_FAMILY sun_family;
    char sun_path[UNIX_PATH_MAX];
} SOCKADDR_UN, *PSOCKADDR_UN;
#endif  // _AFUNIX_
#endif  // GO2CPP_HAS_AFUNIX_H

// MinGW-w64 没有 POSIX 的 sa_family_t（Windows 的等价类型是 ADDRESS_FAMILY = USHORT）。
// P2P 等模块把它当类型名使用，这里补齐；用宏守卫避免与将来提供该名的工具链冲突。
#ifndef _SA_FAMILY_T_DEFINED
typedef ADDRESS_FAMILY sa_family_t;
#endif
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <sys/un.h>
#endif
