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
 * - **不伪装语义不同的 POSIX 系统调用**：`read`/`write`/`close`/`recvmsg`/
 *   `sendmmsg` 在 Windows 上名字或语义不同，本头**不**提供同名包装——调用方要么
 *   拿到明确的编译错误，要么拿到运行时 `ENOSYS`，绝不给「看起来能跑」的半成品。
 *   例外：`net::Socket` 在 `socket.cpp` 内部用 `WSASendMsg`/`WSARecvMsg` 实现了
 *   `sendmsg`/`recvmsg`/`sendmmsg`/`recvmmsg` 的等价语义（UDP 保持数据报边界），
 *   那是 `Socket` 的实现细节，不是本头导出的同名包装。
 *   例外是**语义可对齐且差异已在头内逐条标注**的三类：`poll`（仅 socket）、
 *   `fsync`/`fdatasync`（`_commit`，仅文件 fd）、`pread`/`pwrite`（模拟，不原子）；
 *   它们出现在「Windows 能力适配矩阵」里，调用方必须读对应的差异说明。
 *   本轮补的是**类型**（`iovec`/`msghdr`/`pollfd`）与**两个可安全降级的
 *   函数**（`poll` → `WSAPoll`；`readv`/`writev` → `ENOSYS`）。
 *   逐项支持/降级/不支持见文件末尾「Windows 能力适配矩阵」。
 * - `<sys/un.h>` 由本头统一提供（Windows 下等价物是 `<afunix.h>`，见上一节）；
 * - `<netinet/tcp.h>` 不再需要：`TCP_NODELAY` 由 `winsock2.h` 直接提供（值为
 *   `0x0001`，与 Linux 一致），调用方直接 include 本头即可使用；
 * - `<ifaddrs.h>` **不提供**：Windows 的本地地址枚举必须用
 *   `GetAdaptersAddresses`（`iphlpapi.h`），语义与 `getifaddrs` 不同
 *   （返回顺序、`ifa_flags` 取值、链路本地地址过滤规则都不同），本头不做
 *   假替身；`src/p2p/transport.cpp` 在本头之外单独实现 Windows 分支。
 * - `<sys/epoll.h>`（`epoll_event`/`epoll_wait`）**不提供**：Windows 没有
 *   epoll 语义，项目用 `WSAPoll` 后端（`src/network/io_backend_wsa_poll.cpp`）
 *   或未来的 IOCP completion 后端；`hook.hpp` 只把 `epoll_event` 当前置声明用。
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

// 公共 C++ 头：本头末尾的 SocketHandle / socket 调用包装在两个分支之外，POSIX 的
// 系统头不提供 std::size_t/std::uintptr_t 的 C++ 命名空间版本，因此这里
// 无条件引入（重复 include 有守卫，无副作用）。
// <climits>：Windows 分支把 size_t 长度有界收窄成 int 时要判 INT_MAX；
// <cerrno>：收窄失败时向 POSIX 风格调用方写 errno=EINVAL（Windows 分支的
// windows.h 不保证提供 errno 的 C++ 声明）。
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>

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
// WSAMSG / MSG_TRUNC / LPFN_WSASENDMSG / LPFN_WSARECVMSG 的权威来源是 mswsock.h：
// MSVC 的 winsock2.h 只到 ws2def.h（WSAMSG 在那里），MinGW 的 winsock2.h 自带
// WSAMSG 但 MSG_TRUNC 在 mswsock.h。两种工具链都包含它，语义一致。
// 注意：**不要**直接用其中的 LPFN_WSASENDMSG/LPFN_WSARECVMSG——前者被
// _WIN32_WINNT >= 0x0600 守卫，后者在 MinGW-w64 13 里少了 lpFlags 参数
// （头文件 bug）。net::Socket 在 socket.cpp 里用自定义签名 + 自定 GUID 实现。
#include <mswsock.h>

// windows.h（winbase.h）定义了 `#define Yield() SwitchToThread()`，会劫持本项目
// 的协程让出函数 `Scheduler::Yield(task)`，报
// "macro \"Yield\" passed 1 arguments, but takes just 0"。取消这个宏：Windows 上
// 没有任何 API 叫 Yield，也不会有人依赖该宏。
#ifdef Yield
#undef Yield
#endif

// winnt.h 还把 RotateLeft8/16/32/64 定义成**函数宏**（`_rotl8`/`_rotl16`/`_rotl`/
// `_rotl64`），会劫持同名的普通函数与模板。本项目 `src/storage/format.hpp` 有
// `RotateLeft32`，在 Windows 目标下会被替换成 `_rotl(...)` 而报
// "expected primary-expression before 'v'"。取消这组宏：windows.h 自己的内联函数
// 在包含时已经展开完毕，取消后不影响任何 Win32 API 的使用。
#ifdef RotateLeft8
#undef RotateLeft8
#endif
#ifdef RotateLeft16
#undef RotateLeft16
#endif
#ifdef RotateLeft32
#undef RotateLeft32
#endif
#ifdef RotateLeft64
#undef RotateLeft64
#endif

// winuser.h 把 `SendMessage` 定义成 `SendMessageA`/`SendMessageW` 宏（取决于是否
// 定义 UNICODE）。它会劫持同名成员函数：`CoapServer::SendMessage` 的定义被展开成
// `CoapServer::SendMessageA`，MSVC 报 C2039（不是类成员）。本项目是跨平台库，
// 不使用 Win32 的消息发送 API，取消该宏无损。
#ifdef SendMessage
#undef SendMessage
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

// MSVC 的 <sys/types.h> 不提供 POSIX 的 ssize_t（MinGW-w64 提供）。
// Windows 的等价类型是 SSIZE_T（BaseTsd.h：Win64 下 LONG_PTR，与 size_t 同宽，
// 同为「有符号字节计数」）；本头 readv/writev/pread/pwrite 包装的返回类型依赖它。
// 用本项目独立守卫，避免与将来引入的、同样 typedef ssize_t 的第三方头冲突。
#if defined(_MSC_VER) && !defined(GO2CPP_SSIZE_T_DEFINED)
#define GO2CPP_SSIZE_T_DEFINED 1
typedef SSIZE_T ssize_t;
#endif

// MSVC 的 <sys/types.h> 不提供 POSIX 的 mode_t（MinGW-w64 提供）。
// Windows 的权限位由 _S_IFMT/_S_IFDIR 表达，语义与 POSIX 一致，仅类型名缺；
// os::File::Open/Create 与 os::MkdirAll 的默认参数需要它。
// 用本项目独立守卫，避免与将来引入的、同样 typedef mode_t 的第三方头冲突。
#if defined(_MSC_VER) && !defined(GO2CPP_MODE_T_DEFINED)
#define GO2CPP_MODE_T_DEFINED 1
typedef unsigned short mode_t;
#endif

// ===========================================================================
// POSIX IO 类型与函数的 Windows 适配（poll / iovec / msghdr / SIGPIPE）
// ===========================================================================
//
// ## Windows 能力适配矩阵
//
// | 能力 | Linux | Windows（MinGW-w64 13） | 说明 |
// |---|---|---|---|
// | `struct iovec` | 原生 `<sys/uio.h>` | **类型可用**（本头补齐） | 布局与 POSIX 相同：`void* iov_base` + `size_t iov_len`，64 位下 16 字节。winsock 的 `WSABUF`（`char* buf` + `ULONG len`）字段名与长度类型不同，**不做强制转换**，需要时由调用方逐字段搬运 |
// | `readv` / `writev` | 原生多缓冲系统调用 | **不支持**：返回 `-1`、`errno = ENOSYS` | Windows 的 socket 句柄是 64 位 `SOCKET`，POSIX 的 `int fd` 装不下高 32 位；MinGW 也没有 `writev` 符号。真正可用的多缓冲 API 是 `WSASend`/`WSARecv`（`WSABUF` 数组 + `DWORD` 计数），由 `net::Socket` 层实现。任何依赖 `writev` 原子提交的代码在 Windows 上会**明确失败**，不会静默降级为逐段 `send`（那会破坏「一次系统调用提交全部 iovec」的语义，例如隧道帧的原子性） |
// | `poll` / `pollfd` / `nfds_t` | 原生 `<poll.h>` | **编译可用、运行时仅限 socket**：`pollfd` = `WSAPOLLFD`，`nfds_t` = `ULONG`，`poll()` = `WSAPoll` 包装 | `WSAPoll` 只接受 socket，不能监听普通文件/管道/`HANDLE`；事件常量数值与 Linux **不同**（`POLLIN=0x0300` vs Linux `0x001`），因此两端代码**必须用宏名而不是字面量**比较，且不能把 Linux 的 revents 数值带到 Windows |
// | `TCP_NODELAY` | `<netinet/tcp.h>` | **原生可用**（`winsock2.h` 定义 `0x0001`） | 无需额外头；调用方删掉 `<netinet/tcp.h>` 后直接可用 |
// | `SIGPIPE` | `<csignal>`（默认定义） | **无真实信号**：本头补 `SIGPIPE = 13` 仅为编译通过 | MinGW 的 `signal.h` 只在定义了 `_POSIX` 时才给 `SIGPIPE`，默认不可见。Windows 上向已关闭的连接写入返回 `WSAECONNRESET`/`WSAECONNABORTED`，**不会**产生进程级信号；因此 `signal(SIGPIPE, SIG_IGN)` 在 Windows 上是空操作，调用方应加 `#if !defined(_WIN32)` 守卫 |
// | `getifaddrs` | `<ifaddrs.h>` | **不支持**（本头不提供） | 见上文「边界」一节；`src/p2p/transport.cpp` 用 `GetAdaptersAddresses` 单独实现 |
// | `fsync` / `fdatasync` | 原生 `<unistd.h>` | **可对齐**：`_commit(fd)` | 对**文件 fd** 语义等价；Windows 不能用 CRT `open` 打开目录，因此「fsync 目录项」没有等价物，调用点必须 `#if !defined(_WIN32)` 跳过 |
// | `pread` / `pwrite` | 原生 `<unistd.h>` | **模拟**：`_lseeki64 + _read/_write` | **不原子**：同一 fd 上的并发调用会互踩文件指针，只适用于单线程顺序访问（或多线程下由调用方加锁）；`count` 上限 `unsigned int`，超过返回 `EINVAL` |
// | `uid_t` / `gid_t` | 原生 `<sys/types.h>` | **类型占位**：`unsigned int` | Windows 的进程身份是 SID，没有整数用户 ID；只保证 `std::optional<uid_t>` 之类的声明可编译，**不**提供 setuid 语义 |
// | `O_CLOEXEC` / `O_DIRECTORY` / `O_NONBLOCK` / `O_NOFOLLOW` / `O_SYNC` | 原生 `<fcntl.h>` | **部分可用** | `O_CLOEXEC` 映射到 `O_NOINHERIT`（MinGW 的 `_open` 真正识别，实际生效）；其余无等价物，定义为 0（无害常量），调用点必须自己处理语义差异 |
// | `sendmsg` / `recvmsg` / `sendmmsg` / `recvmmsg` | 原生多缓冲数据报收发 | **等价实现，在 `net::Socket` 内部**：`WSASendMsg`/`WSARecvMsg`（运行时 `WSAIoctl(SIO_GET_EXTENSION_FUNCTION_POINTER)` 取函数指针）；取不到时降级 `WSASend`/`WSARecv`/`WSASendTo`/`WSARecvFrom`，仍是一次调用提交全部 `WSABUF` | 本头**不提供同名包装**（见「边界」一节）。`iovec`→`WSABUF` 必须**逐项转换**（字段顺序相反：`{base,len}` vs `{len,buf}`，`reinterpret_cast` 必错）。UDP 上保持「一次调用 = 一个数据报」的消息边界，缓冲区不足按 `MSG_TRUNC` 语义返回已复制字节数。`sendmmsg`/`recvmmsg` 在 Windows 上是**循环**（一次一条），部分成功返回已处理条数（与 Linux 一致），但性能低于 Linux 的单次系统调用批量 |
//
// ## 使用约束（重要）
//
// 1. 本头的 `poll()` 只是**语法层**等价：它把 `int` 句柄原样交给 `WSAPoll`。
//    在 Windows 上 `SOCKET` 是 64 位无符号数，若调用方把句柄存进 `int`，
//    高 32 位会被截断——那是**调用方的句柄类型错误**，不是本头的降级。
//    项目内 `net::Socket` 用 `std::intptr_t` 承载句柄（见 socket.cpp 的
//    `NativeSocket`/`ToNative`），因此不受影响。
// 2. `readv`/`writev` 在 Windows 上**永远返回 -1 + ENOSYS**，包括 `fd` 无效、
//    `iovcnt == 0` 等边界情形——不做参数校验，因为「不支持」是唯一事实。
// 3. `msghdr` 是 `net::Socket` 收发实现所需的 POSIX 结构（Windows 的等价物
//    是 `WSAMSG`）。`net::Socket` 在 `socket.cpp` 里用 `WSASendMsg`/`WSARecvMsg`
//    （运行时函数指针）实现 `sendmsg`/`recvmsg` 语义，指针取不到时降级到
//    `WSASend`/`WSARecv`/`WSASendTo`/`WSARecvFrom`——**不再返回 ENOSYS**。
//    本头仍**不导出** `sendmsg`/`recvmsg` 同名函数：那会让调用方绕开
//    `Socket` 的生命周期（begin_operation / close）与等待（timeout/cancel）协议。
// 4. 本头**定义** `MSG_NOSIGNAL` / `SHUT_RD` / `SHUT_WR` / `SHUT_RDWR` 四个
//    写语义常量（见下方「写语义常量」段）。Windows 没有 SIGPIPE，`MSG_NOSIGNAL`
//    定义为 0 与 Linux「写失败返回错误而不是杀进程」的行为等价；`SHUT_*` 映射
//    到 winsock 的 `SD_RECEIVE`/`SD_SEND`/`SD_BOTH`（数值相同、名字不同）。
//    它们不是「伪造的 Linux 语义」：只消除调用点的平台分支，Linux 侧仍用系统头
//    的原生定义（POSIX 分支不重复定义）。`MSG_DONTWAIT` 仍然不定义：Windows 的
//    非阻塞语义由 socket 层显式管理。

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>   // SEEK_SET/SEEK_CUR：pread/pwrite 包装要用
#include <fcntl.h>  // O_RDONLY/O_WRONLY/O_CREAT…（MinGW 的 <fcntl.h> 提供 POSIX 名）
#include <direct.h>  // _rmdir：rmdir 的 Windows 等价物（见下方文件系统段）
#include <io.h>      // _commit / _fileno：fsync / fdatasync 的 Windows 等价物
#include <process.h>  // _getpid：getpid 的 Windows 等价物（见文件末尾）
#include <sys/types.h>





// ---- SIGPIPE：仅为编译通过，Windows 无此信号 -----------------------------
// 用 `#if !defined(SIGPIPE)` 是因为它通常是宏；未来工具链若在 `_POSIX` 下暴露
// 同名宏，本定义自动让位，不会重复定义。注意：这是**常量**不是宏，所以
// `#ifdef SIGPIPE` 在未包含本头时仍为假——需要条件编译请用
// `#if !defined(_WIN32)`（真正的行为差异），不要靠本常量探测。
#if !defined(SIGPIPE)
inline constexpr int SIGPIPE = 13;
#endif

// ---- 写语义常量：MSG_NOSIGNAL / SHUT_* ------------------------------------
// 这两组常量原先散落在 app/tunnel/rpc 等 6 个文件里，各自写一份
// `#if defined(_WIN32)` 分支；收敛到这里后调用点只有一份写法。
//
// - `MSG_NOSIGNAL`：Linux 的 `send(2)` 用它在对端关闭时返回 `EPIPE` 而不投递
//   SIGPIPE；Windows 根本不产生 SIGPIPE（写失败返回 `WSAECONNRESET` /
//   `WSAECONNABORTED`），传 0 与「不杀进程」的语义等价，**不是**伪造标志位。
//   POSIX 侧由 `<sys/socket.h>` 提供，本头不重复定义。
// - `SHUT_RD` / `SHUT_WR` / `SHUT_RDWR`：`shutdown(2)` 的方向参数。winsock 的
//   `SD_RECEIVE` / `SD_SEND` / `SD_BOTH` 数值相同（0/1/2）但名字不同，映射后
//   调用点不需要平台分支。用 `#ifndef` 守卫，兼容未来在 `_POSIX` 下暴露
//   `SHUT_*` 的 MinGW 版本。
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#ifndef SHUT_RD
#define SHUT_RD SD_RECEIVE
#endif
#ifndef SHUT_WR
#define SHUT_WR SD_SEND
#endif
#ifndef SHUT_RDWR
#define SHUT_RDWR SD_BOTH
#endif

// ---- iovec：MinGW 没有 <sys/uio.h>，按 POSIX 布局补齐 ---------------------
// 布局与 Linux 完全一致（64 位：8 + 8 = 16 字节），因此可以安全地和
// `struct iovec` 的 POD 语义互操作（memcpy/数组），但不能直接把 `WSABUF`
// 数组 reinterpret_cast 过来（`ulen` 是 32 位，且字段顺序/名字不同）。
struct iovec {
    void* iov_base;    ///< 缓冲区首地址；长度 >0 时不可为 nullptr。
    std::size_t iov_len;  ///< 缓冲区字节数。
};

// ---- msghdr：POSIX 收发结构的 Windows 占位 -------------------------------
// POSIX 的 `msghdr` 字段顺序与类型被 `Socket::send_impl/recv_impl` 的签名引用。
// Windows 的等价结构是 `WSAMSG`（`name`/`namelen`/`lpBuffers`/`dwBufferCount`/
// `Control`/`dwFlags`），语义相同但字段名与类型不同，收发通过
// `WSASendMsg`/`WSARecvMsg`（运行时经 `WSAIoctl(SIO_GET_EXTENSION_FUNCTION_POINTER)`
// 获取）。**字段映射在 `socket.cpp` 里逐项完成**（`iovec`↔`WSABUF` 字段顺序
// 相反，禁止 `reinterpret_cast`）。本头只补类型；`net::Socket` 的
// `sendmsg`/`recvmsg` 等价语义由 socket.cpp 提供，本头不导出同名包装。
struct msghdr {
    void* msg_name;            ///< 目标/来源地址；可为 nullptr。
    socklen_t msg_namelen;     ///< 地址长度（POSIX 同为 socklen_t → Windows int）。
    struct iovec* msg_iov;     ///< 缓冲区数组；`msg_iovlen > 0` 时不可为 nullptr。
    std::size_t msg_iovlen;    ///< 缓冲区个数。
    void* msg_control;         ///< 控制消息（辅助数据）；本平台未实现。
    std::size_t msg_controllen;///< 控制消息长度。
    int msg_flags;             ///< 输入/输出标志；本平台未实现。
};

// ---- readv / writev：明确不支持 -------------------------------------------
// 返回 -1 + ENOSYS 是**契约**，不是占位：调用方必须把它当「该平台没有这个
// 能力」处理（例如隧道写路径回退到单段 send 由上层决定，而不是在这里偷偷拆）。
// 之所以不实现成循环 `send()`：POSIX 的 writev 是**一次系统调用、部分写时前缀
// 原子提交**；拆成多次 send 会让对端观察到半帧，破坏流式协议的帧边界假设。
inline ssize_t readv(int /*fd*/, const struct iovec* /*iov*/, int /*iovcnt*/) noexcept {
    errno = ENOSYS;
    return -1;
}

/// @brief 分散写。
inline ssize_t writev(int /*fd*/, const struct iovec* /*iov*/, int /*iovcnt*/) noexcept {
    errno = ENOSYS;
    return -1;
}

#if defined(_WIN32) && defined(__MINGW32__)
// MinGW-w64 无 <poll.h>，且系统 pollfd 声明随版本/头序不稳定：用独立名字
// `go2cpp_pollfd` 彻底避开与系统 `struct pollfd` 的冲突；poll() 用 select 实现。
struct go2cpp_pollfd {
    SOCKET fd;
    SHORT events;
    SHORT revents;
};
using nfds_t = ULONG;

inline int poll(struct go2cpp_pollfd* descriptors, nfds_t count, int timeout_ms) noexcept {
    if (descriptors == nullptr || count == 0) {
        if (timeout_ms > 0) {
            ::Sleep(static_cast<DWORD>(timeout_ms));
        }
        return 0;
    }
    fd_set readfds;
    fd_set writefds;
    fd_set exceptfds;
    FD_ZERO(&readfds);
    FD_ZERO(&writefds);
    FD_ZERO(&exceptfds);
    for (nfds_t i = 0; i < count; ++i) {
        descriptors[i].revents = 0;
        if (descriptors[i].fd == INVALID_SOCKET) {
            continue;
        }
        if ((descriptors[i].events & POLLIN) != 0) {
            FD_SET(descriptors[i].fd, &readfds);
        }
        if ((descriptors[i].events & POLLOUT) != 0) {
            FD_SET(descriptors[i].fd, &writefds);
        }
        FD_SET(descriptors[i].fd, &exceptfds);
    }
    struct timeval tv;
    struct timeval* ptv = nullptr;
    if (timeout_ms >= 0) {
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        ptv = &tv;
    }
    const int ready = ::select(0, &readfds, &writefds, &exceptfds, ptv);
    if (ready == SOCKET_ERROR) {
        return -1;
    }
    int count_ready = 0;
    for (nfds_t i = 0; i < count; ++i) {
        if (descriptors[i].fd == INVALID_SOCKET) {
            continue;
        }
        SHORT revents = 0;
        if (FD_ISSET(descriptors[i].fd, &readfds)) {
            revents |= POLLIN;
        }
        if (FD_ISSET(descriptors[i].fd, &writefds)) {
            revents |= POLLOUT;
        }
        if (FD_ISSET(descriptors[i].fd, &exceptfds)) {
            revents |= POLLERR;
        }
        descriptors[i].revents = revents;
        if (revents != 0) {
            ++count_ready;
        }
    }
    return count_ready;
}
#elif defined(_WIN32) && !defined(WSAPOLLFD)
// MinGW-w64 自带 <poll.h>（提供 struct pollfd + poll()，内部用 select 模拟）：
// 直接复用系统类型与函数，避免自定义 struct 重定义。
#include <poll.h>
#define GO2CPP_MINGW_SYSTEM_POLL 1
#elif defined(_WIN32) && (defined(__MINGW32__) || !defined(WSAPOLLFD))
// MinGW 无 poll.h 时：用 select 实现最小 poll（仅 socket）。
// 语义与 POSIX poll 对齐：timeout_ms<0 无限等待、0 立即返回；仅支持 socket。
struct pollfd {
    SOCKET fd;
    SHORT events;
    SHORT revents;
};
using nfds_t = ULONG;

inline int poll(struct pollfd* descriptors, nfds_t count, int timeout_ms) noexcept {
    if (descriptors == nullptr || count == 0) {
        if (timeout_ms > 0) {
            ::Sleep(static_cast<DWORD>(timeout_ms));
        }
        return 0;
    }
    fd_set readfds;
    fd_set writefds;
    fd_set exceptfds;
    FD_ZERO(&readfds);
    FD_ZERO(&writefds);
    FD_ZERO(&exceptfds);
    for (nfds_t i = 0; i < count; ++i) {
        descriptors[i].revents = 0;
        if (descriptors[i].fd == INVALID_SOCKET) {
            continue;
        }
        if ((descriptors[i].events & POLLIN) != 0) {
            FD_SET(descriptors[i].fd, &readfds);
        }
        if ((descriptors[i].events & POLLOUT) != 0) {
            FD_SET(descriptors[i].fd, &writefds);
        }
        FD_SET(descriptors[i].fd, &exceptfds);
    }
    struct timeval tv;
    struct timeval* ptv = nullptr;
    if (timeout_ms >= 0) {
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        ptv = &tv;
    }
    const int ready = ::select(0, &readfds, &writefds, &exceptfds, ptv);
    if (ready == SOCKET_ERROR) {
        return -1;
    }
    int count_ready = 0;
    for (nfds_t i = 0; i < count; ++i) {
        if (descriptors[i].fd == INVALID_SOCKET) {
            continue;
        }
        SHORT revents = 0;
        if (FD_ISSET(descriptors[i].fd, &readfds)) {
            revents |= POLLIN;
        }
        if (FD_ISSET(descriptors[i].fd, &writefds)) {
            revents |= POLLOUT;
        }
        if (FD_ISSET(descriptors[i].fd, &exceptfds)) {
            revents |= POLLERR;
        }
        descriptors[i].revents = revents;
        if (revents != 0) {
            ++count_ready;
        }
    }
    return count_ready;
}
#else
// ---- poll：类型映射到 WSAPOLLFD，函数包装 WSAPoll -------------------------
// `WSAPOLLFD` 的字段是 `SOCKET fd; SHORT events; SHORT revents;`，与 POSIX
// `pollfd`（`int fd; short events; short revents;`）布局兼容（fd 更宽）。
// `POLLIN/POLLOUT/POLLERR/POLLHUP/POLLNVAL/POLLPRI` 由 `winsock2.h` 提供，
// **不重复定义**（数值是 Windows 自己的：POLLIN=0x0300，POLLERR=0x0001 …）。
using pollfd = WSAPOLLFD;
using nfds_t = ULONG;

/// @brief POSIX `poll()` 的 Windows 替身：直接转发 `WSAPoll`。
/// @param descriptors [in,out] 待等待的 socket 数组；`revents` 由内核写回。
/// @param count [in] 数组元素个数（`ULONG`）。
/// @param timeout_ms [in] 超时毫秒；0 立即返回，负数表示无限等待。
/// @return >0 就绪个数；0 超时；-1 出错（Windows 错误码在 `WSAGetLastError()`，
///         不在 `errno`——调用方若按 POSIX 方式读 `errno` 会拿到旧值）。
/// @note 只支持 socket；传普通文件/管道句柄会返回 `WSAENOTSOCK`。
/// @note **空集合边界两平台不同**：POSIX `poll(NULL, 0, timeout)` 会睡满
///       `timeout` 后返回 0；`WSAPoll(NULL, 0, timeout)` 返回 `SOCKET_ERROR`
///       + `WSAEINVAL`。需要「零超时、空集合一定返回 0」请用
///       `PollSocketsOnce`（已在该函数里短路 count==0）。本包装保持对
///       `WSAPoll` 的逐字转发，不额外伪造语义。
inline int poll(struct pollfd* descriptors, nfds_t count, int timeout_ms) noexcept {
    return ::WSAPoll(descriptors, count, timeout_ms);
}
#endif  // _WIN32 && !WSAPOLLFD

// ===========================================================================
// POSIX 文件 / 进程基础类型与打开标志的 Windows 等价（uid_t / fsync / O_*）
// ===========================================================================
//
// `os`、`distributed` 等模块按 POSIX 写法使用 `uid_t` / `fsync` / `O_DIRECTORY`。
// Windows CRT 没有这些名字，其中一部分有**语义可对齐**的等价物，另一部分没有。
// 本段只补能对齐的部分，并把「没有等价物」的标志明确定义为**无害常量**
// （值为 0，即不产生任何效果），同时逐个写明语义差异与调用方义务——绝不让
// 调用方以为「传了 O_DIRECTORY 就会按目录打开」。

// ---- uid_t / gid_t：Windows 没有整数用户 ID ----
// Windows 的进程身份是 SID（可变长二进制），CRT 也没有 setuid/setgid。
// 这两个 typedef 只保证 `std::optional<uid_t>` 之类的**声明**可编译；不要把它
// 当真实用户 ID：Windows 分支的降权调用点必须显式实现（或返回 ENOTSUP），
// 本头不提供「假装能 setuid」的包装。
using uid_t = unsigned int;
using gid_t = unsigned int;

// ---- fsync / fdatasync → CRT `_commit` ----
// `_commit(fd)` 把 CRT 缓冲区刷到操作系统；对**文件 fd** 语义与 fsync 对齐
// （调用方仍必须检查返回值）。差异：
// 1. Windows 不能用 CRT `open` 打开**目录**（没有目录 fd 概念），因此
//    「fsync 目录项」必须由调用方显式跳过或改用 `FlushFileBuffers`；
// 2. `_commit` 不保证 NTFS 元数据（时间戳/文件大小）落盘，FAT 上会刷元数据。
/// @brief fsync 的 Windows 兼容实现（转发 _commit）。
inline int fsync(int fd) noexcept { return ::_commit(fd); }
/// @brief fdatasync 的 Windows 兼容实现（转发 _commit）。
inline int fdatasync(int fd) noexcept { return ::_commit(fd); }

// ---- 文件类型 / 权限位宏：MSVC 只提供下划线版本 ----
// `_S_IFMT`/`_S_IFREG`/`_S_IFDIR` 由 <sys/stat.h> 提供（本头已包含），与 POSIX 的
// `S_IFMT`/`S_IFREG` 数值相同。`S_ISREG`/`S_ISDIR` 是 POSIX 的取值宏，CRT 没有。
#ifndef S_ISREG
#define S_ISREG(mode) (((mode) & _S_IFMT) == _S_IFREG)
#endif
#ifndef S_ISDIR
#define S_ISDIR(mode) (((mode) & _S_IFMT) == _S_IFDIR)
#endif
#ifndef S_IRWXU
#define S_IRWXU 0700
#endif
// Windows 的权限模型是 ACL，没有组/其他用户的权限位；`_stat` 也不填这两位。
// 定义为 0 = 「该检查在 Windows 上恒不触发」，而不是假装 0600 检查生效——
// 真正的访问控制必须由调用方用 ACL 实现（keystore 的告警因此只在 POSIX 有意义）。
#ifndef S_IRWXG
#define S_IRWXG 0
#endif
#ifndef S_IRWXO
#define S_IRWXO 0
#endif

// ---- ftruncate：Windows 用 _chsize_s(fd, size) ----
// 语义对齐：把文件截断/扩展到 length 字节，失败返回 -1 并设 errno。
// 差异：`_chsize_s` 的 size 是 64 位有符号，超出 off_t 范围时 POSIX 会 EFBIG，
// 这里同样先做 EINVAL 检查。
/// @brief ftruncate 的 Windows 兼容实现（转发 _chsize_s）。
inline int ftruncate(int fd, off_t length) noexcept {
    if (length < 0) {
        errno = EINVAL;
        return -1;
    }
    // CRT 的 _chsize_s 对无效 fd 直接走 invalid parameter 终止路径（不是
    // 返回错误码），所以负 fd 必须在进 CRT 前拦下（P2-13）。
    if (fd < 0) {
        errno = EBADF;
        return -1;
    }
    // _chsize_s 直接用返回值给出 errno（成功 0），不像 POSIX ftruncate 设
    // errno；不同步会让调用方看到「失败 + 上一次的残留 errno」（P2-13）。
    const int rc = ::_chsize_s(fd, static_cast<long long>(length));
    if (rc != 0) {
        errno = rc;
        return -1;
    }
    return 0;
}

// ---- rmdir：Windows 的 <direct.h> 已导出 POSIX 别名 rmdir ----
// 本头包含 <direct.h> 后调用点可直接用 ::rmdir（与 _rmdir 同义，MSVC 默认
// 开启 _CRT_DECLARE_NONSTDC_NAMES）。**不要**在这里重复定义：CRT 的声明带
// 不同的异常规范，重复定义会报 C2382。

// ---- POSIX open(2) 标志 ----
// MinGW 的 <fcntl.h> 已提供 O_RDONLY/O_WRONLY/O_RDWR/O_APPEND/O_CREAT/
// O_TRUNC/O_EXCL/O_BINARY/O_TEXT/O_NOINHERIT/O_ACCMODE；下面补其余：
#ifndef O_CLOEXEC
// **语义接近**：O_NOINHERIT 让句柄不被子进程继承（exec 后关闭的等价物），
// 且 MinGW 的 _open 真正识别 _O_NOINHERIT，所以这不是空宏。
#define O_CLOEXEC O_NOINHERIT
#endif
#ifndef O_NONBLOCK
// 没有等价物：Windows 的文件/管道不能靠 open 标志设非阻塞；socket 用
// ioctlsocket(FIONBIO)。定义为 0 = 不产生效果，调用方若依赖「open 返回的
// 非阻塞 fd」必须自己用显式调用完成。
#define O_NONBLOCK 0
#endif
#ifndef O_DIRECTORY
// 没有等价物：CRT 的 _open 不能打开目录，带该标志会按普通文件打开并失败。
// 定义为 0 只为源码可编译；依赖「目录 fd + fsync」的代码段必须在调用点
// `#if !defined(_WIN32)` 排除。
#define O_DIRECTORY 0
#endif
#ifndef O_NOFOLLOW
// 没有等价物：Windows 的符号链接（reparse point）要在 CreateFile 传
// FILE_FLAG_OPEN_REPARSE_POINT，CRT _open 做不到。定义为 0。
#define O_NOFOLLOW 0
#endif
#ifndef O_SYNC
// 没有等价物：用 _commit(fd) 显式刷盘代替（见上）。
#define O_SYNC 0
#endif
#ifndef O_DSYNC
#define O_DSYNC 0
#endif
#ifndef O_RSYNC
#define O_RSYNC 0
#endif
#ifndef F_OK
// `access(path, F_OK)` 的 mode 常量：Windows 的 `<io.h>` 提供 `_access` 与 POSIX
// 别名 `access`，但没有 `F_OK`（值为 0）。这里补 0，与 POSIX 完全一致。
#define F_OK 0
#endif

// ---- pread / pwrite：Windows 用 `_lseeki64 + _read/_write` 模拟 ----
// **不原子**：Windows CRT 没有「带偏移的读」原语，这里靠临时改文件指针实现。
// 差异（调用方必须知道）：
// 1. 同一 fd 上的**并发** pread/pwrite 会互相踩文件指针，因此只适用于
//    「单线程顺序访问」的 fd（数据库 WAL 的装载路径就是这种）；多线程并发
//    访问必须由调用方自行加锁，或改用 `ReadFile`/`WriteFile` + `OVERLAPPED`
//    （真正的定位读写）；
// 2. `count` 上限是 `unsigned int`（CRT 的 `_read/_write` 参数），超过直接
//    `EINVAL`，不做静默截断；
// 3. 失败时返回值与 errno 语义与 POSIX 对齐，但文件指针在失败路径上也会被
//    恢复（POSIX pread 本来就不改文件指针）。
/// @brief pread 的 Windows 兼容实现，读后恢复文件指针。
inline ssize_t pread(int fd, void* buffer, std::size_t count, off_t offset) noexcept {
    // count == 0 是合法输入（POSIX 允许 buffer 为 nullptr）。**必须在进
    // CRT 之前短路**：MSVC 的 _read 用 `_VALIDATE_RETURN(buffer != nullptr)`
    // 校验缓冲区，即使 count == 0 也要求非空指针，nullptr 会触发
    // _invalid_parameter → __fastfail（0xC0000409，整个进程直接终止）。
    // 这是实测崩溃，不是理论风险（tests/platform/test_platform_cross.cpp
    // TestFileIoPreadPwrite 的 `Pread(fd, nullptr, 0, 0)` 用例暴露）。
    if (count == 0) {
        return 0;
    }
    if (count > static_cast<std::size_t>(0xFFFFFFFFu)) {
        errno = EINVAL;
        return -1;
    }
    const long long saved = ::_lseeki64(fd, 0, SEEK_CUR);
    if (saved < 0) {
        return -1;
    }
    if (::_lseeki64(fd, static_cast<long long>(offset), SEEK_SET) < 0) {
        const int seek_errno = errno;
        (void)::_lseeki64(fd, saved, SEEK_SET);
        errno = seek_errno;
        return -1;
    }
    const int got = ::_read(fd, buffer, static_cast<unsigned int>(count));
    const int read_errno = (got < 0) ? errno : 0;
    // 恢复失败 = 文件指针已错位：POSIX pread 从不改指针，此时报告成功会让
    // 调用方在错位的 fd 上继续读写。宁可把这次读取判失败（EIO），也不静默。
    if (::_lseeki64(fd, saved, SEEK_SET) < 0) {
      errno = EIO;
      return -1;
    }
    if (got < 0) {
      errno = read_errno;
    }
    return static_cast<ssize_t>(got);
}

/// @brief pwrite 的 Windows 兼容实现，写后恢复文件指针。
inline ssize_t pwrite(int fd, const void* buffer, std::size_t count, off_t offset) noexcept {
    // 同 pread：count == 0 + nullptr 合法，必须绕开 MSVC 的
    // _write 缓冲区校验（否则 _invalid_parameter → __fastfail）。
    if (count == 0) {
        return 0;
    }
    if (count > static_cast<std::size_t>(0xFFFFFFFFu)) {
        errno = EINVAL;
        return -1;
    }
    const long long saved = ::_lseeki64(fd, 0, SEEK_CUR);
    if (saved < 0) {
        return -1;
    }
    if (::_lseeki64(fd, static_cast<long long>(offset), SEEK_SET) < 0) {
        const int seek_errno = errno;
        (void)::_lseeki64(fd, saved, SEEK_SET);
        errno = seek_errno;
        return -1;
    }
    const int put = ::_write(fd, buffer, static_cast<unsigned int>(count));
    const int write_errno = (put < 0) ? errno : 0;
    // 同 pread：恢复失败后 fd 偏移已错位，必须显式报错而不是静默返回写入字节数。
    if (::_lseeki64(fd, saved, SEEK_SET) < 0) {
      errno = EIO;
      return -1;
    }
    if (put < 0) {
      errno = write_errno;
    }
    return static_cast<ssize_t>(put);
}

#else
// POSIX 侧把 socket / 地址解析 / poll / 零散 iovec / TCP 选项聚合到一处：
// 调用方只包含本头，删除各自的 <poll.h>、<sys/uio.h>、<netinet/tcp.h> 后
// Linux 行为与原来逐字等价（都是系统头的直接暴露，无包装、无宏改写）。
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <sys/un.h>
#include <poll.h>       // pollfd / nfds_t / poll / POLLIN…
#if defined(__linux__)
#include <sys/syscall.h>  // SYS_poll：零超时探测必须用裸 syscall 绕过项目 poll Hook
#endif
#include <sys/uio.h>    // iovec / readv / writev
#include <sys/select.h> // fd_set / select（hook.hpp 的 select_f 声明需要）
#include <netinet/tcp.h>// TCP_NODELAY
#endif


// ---- Socket 句柄类型（**唯一权威定义**）----------------------------------
//
// 为什么需要它：Windows 的 `SOCKET` 是 `UINT_PTR`（64 位），POSIX 的 fd 是 `int`（32 位）。
// 把句柄存进 `int` 会在 Windows 上**截断高 32 位**，句柄永远无效（历史 P0）。
//
// 约定（全项目统一）：
//   - `SocketHandle` 是**内部存储类型**：Windows `std::uintptr_t`、POSIX `int`；
//   - 传给系统调用**必须**经 `ToNative()` 转回原生类型（Windows `SOCKET` / POSIX `int`）；
//   - 判断有效性用 `IsValidSocket()`，**不要**写 `fd >= 0`（Windows 的 `SOCKET` 无符号，
//     `INVALID_SOCKET` 是 `~0`，`>= 0` 恒真）；
//   - 无效值用 `kInvalidSocket`，**不要**写 `-1`（Windows 上是 `INVALID_SOCKET`）。
//
// **位置说明**：本段必须放在文件**末尾**（`#if defined(_WIN32)` / `#else` 两个分支
// **都结束之后**）——因为它要用到 `SOCKET`（Windows 分支 include 的 winsock2.h）
// 和 `int`（POSIX 分支 include 的 sys/socket.h），放在任一分支内都会让另一分支缺失。
#if defined(_WIN32)
/// @brief socket 句柄的内部存储类型（Windows：64 位 `SOCKET`）。
using SocketHandle = std::uintptr_t;
/// @brief 无效 socket 句柄（Windows：`INVALID_SOCKET`）。
inline constexpr SocketHandle kInvalidSocket =
    static_cast<SocketHandle>(static_cast<std::uintptr_t>(~static_cast<std::uintptr_t>(0)));
#else
/// @brief socket 句柄的内部存储类型（POSIX：`int` fd）。
using SocketHandle = int;
/// @brief 无效 socket 句柄（POSIX：`-1`）。
inline constexpr SocketHandle kInvalidSocket = -1;
#endif

/// @brief 内部存储类型 → 平台原生句柄。
/// @param fd [in] 内部句柄；**调用方保证有效**（无效值请先判 `IsValidSocket`）。
/// @return Windows 返回 `SOCKET`、POSIX 返回 `int`；位模式保持不变。
inline auto ToNative(SocketHandle fd) noexcept
#if defined(_WIN32)
    -> SOCKET
#else
    -> int
#endif
{
#if defined(_WIN32)
    return static_cast<SOCKET>(fd);
#else
    return static_cast<int>(fd);
#endif
}

/// @brief 判断句柄是否有效（≠ `kInvalidSocket`）。
/// @param fd [in] 内部句柄。
/// @return true = 有效；false = 未初始化或已关闭。
/// @note **不要**用 `fd >= 0`：Windows 的 `SOCKET` 无符号，`INVALID_SOCKET` 是 `~0`。
inline bool IsValidSocket(SocketHandle fd) noexcept { return fd != kInvalidSocket; }

/// @brief 单 socket 就绪等待：`poll` 语义并带回 `revents`。
///
/// @param fd [in] socket 句柄；借用。
/// @param events [in] `POLLIN` / `POLLOUT` 位掩码（Windows 数值与 Linux 不同，
///        必须用宏名）。
/// @param timeout_ms [in] 超时毫秒；0 立即返回，负值无限等待。
/// @param revents [out] 可为 nullptr；非空时写入内核返回的 `revents`。
///
/// @return >0 就绪；0 超时；-1 失败（错误码在 `errno` / `WSAGetLastError()`）。
///
/// ## 平台差异
/// Windows 走 `WSAPoll`（只接受 socket，不能等普通文件/`HANDLE`）；POSIX 走
/// `poll(2)`——**会被项目 Hook 接管**，这正是 socket 层等待的既有语义（park 到
/// IOManager）。
inline int PollSocketOnce(SocketHandle fd, short events, int timeout_ms,
                          short* revents) noexcept {
#if defined(_WIN32)
#if defined(__MINGW32__)
    struct go2cpp_pollfd descriptor{};
    descriptor.fd = ToNative(fd);
    descriptor.events = events;
    descriptor.revents = 0;
    const int result = poll(&descriptor, 1, timeout_ms);
    if (revents != nullptr) *revents = descriptor.revents;
    return result;
#else
    WSAPOLLFD descriptor{};
    descriptor.fd = ToNative(fd);
    descriptor.events = events;
    descriptor.revents = 0;
    const int result = ::WSAPoll(&descriptor, 1, timeout_ms);
    if (revents != nullptr) *revents = descriptor.revents;
    return result;
#endif
#else
    pollfd descriptor{ToNative(fd), events, 0};
    const int result = ::poll(&descriptor, 1, timeout_ms);
    if (revents != nullptr) *revents = descriptor.revents;
    return result;
#endif
}

/// @brief 零超时探测一组 socket 的当前就绪状态（Linux **绕过 poll Hook**）。
///
/// @param descriptors [in,out] `pollfd` 数组；`revents` 由内核写回。
/// @param count [in] 元素个数；必须与数组实际长度一致。
///
/// @return >0 就绪个数；0 全未就绪；-1 失败（错误码在 `errno` /
///         `WSAGetLastError()`）。
///
/// ## 定位
/// `io.cpp` 的零超时探测（`probe_immediate` / `WaitMany` 预探测与补探测）的
/// **唯一实现点**。Linux 必须用裸 `syscall(SYS_poll)`：项目在 `poll` 上装了
/// Hook，走 libc `poll` 会在探测路径递归注册 Fiber 等待，与「零超时立即返回」
/// 的契约冲突。Windows 没有这个 Hook，直接走 `WSAPoll`。
///
/// ## 语义约束
/// 只支持 socket（`WSAPoll` 不接受普通文件/`HANDLE`）；水平触发，无边缘语义。
inline int PollSocketsOnce(pollfd* descriptors, std::size_t count) noexcept {
    // 空集合是合法输入：POSIX `poll(NULL, 0, 0)` 返回 0（没有 fd 可等）；
    // Windows 的 `WSAPoll(NULL, 0, 0)` 却返回 SOCKET_ERROR + WSAEINVAL。
    // 零超时探测的契约是「全部未就绪 -> 0」，必须在进 WSAPoll 前短路。
    if (count == 0) {
        return 0;
    }
#if defined(__linux__)
    return static_cast<int>(
        ::syscall(SYS_poll, descriptors, static_cast<nfds_t>(count), 0));
#elif defined(_WIN32)
#if defined(__MINGW32__)
    return poll(reinterpret_cast<struct go2cpp_pollfd*>(descriptors),
                static_cast<nfds_t>(count), 0);
#elif defined(_WIN32) && !defined(WSAPOLLFD)
    return poll(descriptors, static_cast<nfds_t>(count), 0);
#else
    return ::WSAPoll(descriptors, static_cast<ULONG>(count), 0);
#endif
#else
    return ::poll(descriptors, static_cast<nfds_t>(count), 0);
#endif
}

// ===========================================================================
// socket 调用包装：只抹平「Windows 与 POSIX 的指针/长度类型不同」
// ===========================================================================
//
// 语义、参数顺序、返回值与原生调用一致，**只强制一个上界**（见下）：POSIX 侧
// 直接转发系统函数；Windows 侧把 `const void*` 转成 winsock 要求的
// `const char*`，并把 `size_t` 长度**有界收窄**成 `int`——超过 `INT_MAX` 时
// **不截断**，直接返回 -1（`WSAEMSGSIZE` + `errno=EINVAL`）。调用点因此可以
// 统一写 `Send(fd, ...)` 而不散落 `#if`，也不会把超长请求静默变成短发送。
//
// 与 `go2cpp::bento::compat` 的同名包装暂时重复：那一层是 bento 的历史适配层，
// 平台层才是这些映射的正确归宿（新代码请直接用本头）。

// ---- winsock 长度收窄（唯一检查点，P1 修复）-------------------------------
//
// winsock 的 `send`/`recv`/`sendto`/`recvfrom` 用 `int` 表达长度。把 `size_t`
// 直接 `static_cast<int>`，在 `bytes > INT_MAX` 时会按模 2^32 截断成负数
// （WSAEINVAL）或一个错误的小长度（只发/收一部分，静默丢数据，或让调用方
// 以为剩余数据已处理）。因此本头所有 Windows 分支的收窄必须经过这里：
// 可表示才写 `int`；超界返回 false，由调用方映射成明确错误。
//
// 与平台无关：POSIX 分支的长度参数本身就是 `size_t`，**不经过**本函数；
// 但实现保留为普通 inline（始终编译），使 Windows 分支的边界语义能在 Linux
// 上用单元测试验证（WSL 无法实跑 Windows 分支，见 tests/platform/
// test_platform_length_guard.cpp 的说明）。
namespace go2cpp {
namespace platform {
namespace detail {

/// @brief 把请求字节数有界收窄为 winsock 的 `int`（`send`/`recv` 的长度参数）。
///
/// @param bytes [in] 调用方请求的字节数；任意 `size_t`，含 `SIZE_MAX`。
/// @param narrowed [out] 成功时写入 `[0, INT_MAX]`；失败时**保持原值**。
///        调用方不得在返回 false 时读取它。
///
/// @return
/// - `true`：长度可表示，`narrowed` 有效——调用方直接传给 winsock；
/// - `false`：长度超过 `INT_MAX`——调用方**必须**返回 -1 并设置
///   `WSAEMSGSIZE`（Windows）与 `errno=EINVAL`，**不要**截断后继续调用。
///
/// ## 定位
/// 全局 `Send`/`Recv`/`SendTo`/`RecvFrom` 在 Windows 分支上的**唯一**收窄点。
/// 绕过它直接 `static_cast<int>` 会重现原缺陷（大长度静默截断）。
///
/// ## 并发/失败语义
/// 纯函数，无状态；任意线程可调用。失败不产生副作用（不改 `narrowed`，
/// 不碰 `errno`/Winsock 错误码）——错误映射由调用方负责。
inline bool TryNarrowWinsockLength(std::size_t bytes, int& narrowed) noexcept {
    if (bytes > static_cast<std::size_t>(INT_MAX)) {
        return false;
    }
    narrowed = static_cast<int>(bytes);
    return true;
}

}  // namespace detail
}  // namespace platform
}  // namespace go2cpp

/// @brief 关闭 socket（Windows `closesocket`；POSIX `close`）。
/// @return 0 成功；-1 失败（错误码在 errno / WSAGetLastError）。
inline int CloseSocket(SocketHandle fd) noexcept {
#if defined(_WIN32)
    return ::closesocket(ToNative(fd));
#else
    return ::close(ToNative(fd));
#endif
}

/// @brief `send(2)` 的跨平台包装（Windows 缓冲区是 `const char*`、长度 `int`）。
/// @param bytes [in] 待发字节数；Windows 分支上限 `INT_MAX`，超出返回 -1。
/// @return 已发送字节数；-1 失败。Windows 上 `bytes > INT_MAX` 时**不截断**：
///         返回 -1，`WSAGetLastError()` 为 `WSAEMSGSIZE`、`errno` 为 `EINVAL`。
/// @note 与 `socket_compat.hpp` 的 `go2cpp::platform::Send` 是历史遗留的两份
///       实现，二者现在都做 `INT_MAX` 有界收窄；新代码优先用
///       `go2cpp::platform::Send`。
inline ssize_t Send(SocketHandle fd, const void* data, std::size_t bytes, int flags) noexcept {
#if defined(_WIN32)
    // 先有界收窄：超过 winsock 单次上限时明确失败，绝不截断后发送。
    int length = 0;
    if (!go2cpp::platform::detail::TryNarrowWinsockLength(bytes, length)) {
        ::WSASetLastError(WSAEMSGSIZE);
        errno = EINVAL;
        return -1;
    }
    return ::send(ToNative(fd), static_cast<const char*>(data), length, flags);
#else
    // POSIX 的长度参数就是 size_t：原样转发，不引入人为上限。
    return ::send(ToNative(fd), data, bytes, flags);
#endif
}

/// @brief `recv(2)` 的跨平台包装（Windows 缓冲区是 `char*`、长度 `int`）。
/// @param bytes [in] 缓冲区容量；Windows 分支上限 `INT_MAX`，超出返回 -1。
/// @return 读到的字节数（0 = 对端关闭）；-1 失败。Windows 上
///         `bytes > INT_MAX` 时**不截断**：返回 -1，`WSAGetLastError()` 为
///         `WSAEMSGSIZE`、`errno` 为 `EINVAL`。
inline ssize_t Recv(SocketHandle fd, void* data, std::size_t bytes, int flags) noexcept {
#if defined(_WIN32)
    int length = 0;
    if (!go2cpp::platform::detail::TryNarrowWinsockLength(bytes, length)) {
        ::WSASetLastError(WSAEMSGSIZE);
        errno = EINVAL;
        return -1;
    }
    return ::recv(ToNative(fd), static_cast<char*>(data), length, flags);
#else
    return ::recv(ToNative(fd), data, bytes, flags);
#endif
}

/// @brief `sendto(2)` 的跨平台包装（另有 `socklen_t` → `int`）。
/// @param bytes [in] 数据报字节数；Windows 分支上限 `INT_MAX`，超出返回 -1
///        （`WSAEMSGSIZE` + `errno=EINVAL`）。
inline ssize_t SendTo(SocketHandle fd, const void* data, std::size_t bytes, int flags,
                      const sockaddr* to, socklen_t to_len) noexcept {
#if defined(_WIN32)
    int length = 0;
    if (!go2cpp::platform::detail::TryNarrowWinsockLength(bytes, length)) {
        ::WSASetLastError(WSAEMSGSIZE);
        errno = EINVAL;
        return -1;
    }
    return ::sendto(ToNative(fd), static_cast<const char*>(data), length, flags, to,
                    static_cast<int>(to_len));
#else
    return ::sendto(ToNative(fd), data, bytes, flags, to, to_len);
#endif
}

/// @brief `recvfrom(2)` 的跨平台包装（同上，`from_len` 是 `int*`）。
/// @param bytes [in] 缓冲区容量；Windows 分支上限 `INT_MAX`，超出返回 -1
///        （`WSAEMSGSIZE` + `errno=EINVAL`）。
inline ssize_t RecvFrom(SocketHandle fd, void* data, std::size_t bytes, int flags, sockaddr* from,
                        socklen_t* from_len) noexcept {
#if defined(_WIN32)
    int length = 0;
    if (!go2cpp::platform::detail::TryNarrowWinsockLength(bytes, length)) {
        ::WSASetLastError(WSAEMSGSIZE);
        errno = EINVAL;
        return -1;
    }
    return ::recvfrom(ToNative(fd), static_cast<char*>(data), length, flags, from,
                      reinterpret_cast<int*>(from_len));
#else
    return ::recvfrom(ToNative(fd), data, bytes, flags, from, from_len);
#endif
}

/// @brief `setsockopt(2)` 的跨平台包装（Windows 的 `optval` 是 `const char*`）。
inline int SetSockOpt(SocketHandle fd, int level, int name, const void* value,
                      socklen_t value_len) noexcept {
#if defined(_WIN32)
    return ::setsockopt(ToNative(fd), level, name, static_cast<const char*>(value),
                        static_cast<int>(value_len));
#else
    return ::setsockopt(ToNative(fd), level, name, value, value_len);
#endif
}

/// @brief `getsockopt(2)` 的跨平台包装（Windows 的 `optlen` 是 `int*`）。
inline int GetSockOpt(SocketHandle fd, int level, int name, void* value,
                      socklen_t* value_len) noexcept {
#if defined(_WIN32)
    return ::getsockopt(ToNative(fd), level, name, static_cast<char*>(value),
                        reinterpret_cast<int*>(value_len));
#else
    return ::getsockopt(ToNative(fd), level, name, value, value_len);
#endif
}

// ===========================================================================
// pid_t / getpid：MSVC 的 CRT 没有 POSIX 的进程 ID 类型与函数
// ===========================================================================
//
// `os::ProcessInfo`（proc.hpp）与 `bento::net::Command`（command.hpp）用 `pid_t`
// 表达进程号。Windows 的进程 ID 是 `DWORD`（`GetProcessId` 文档保证范围
// 0..0xFFFFFF），用 32 位有符号 `int` 承载与 POSIX 的 `pid_t` 同宽、同语义：
// 本项目只做相等比较、打印与传参，不做算术。
//
// 守卫宏与 MinGW-w64 的 `<sys/types.h>` 一致（它 typedef 后置 `_PID_T_DEFINED`），
// 因此 MinGW 下本段自动让位，不会重复 typedef；MSVC 的 `<sys/types.h>` 不提供
// `pid_t`，本段生效。
#if defined(_WIN32) && !defined(__MINGW32__) && !defined(_PID_T_DEFINED)
#define _PID_T_DEFINED
using pid_t = int;
#endif

// `getpid()`：POSIX 在 `<unistd.h>`；Windows 的 CRT 通过 `<process.h>` 的
// POSIX 别名同样导出 `getpid`（`_CRT_DECLARE_NONSTDC_NAMES` 默认开启），本头
// 已包含 `<process.h>`，调用点（`bento/net/coap.cpp`、`bento/net/peer_hub.cpp`
// 生成会话 ID）因此不需要平台分支。**不要**在这里重复定义：MSVC 的声明不带
// `noexcept`，重复定义会报 C2382（重定义；不同的异常规范）。
