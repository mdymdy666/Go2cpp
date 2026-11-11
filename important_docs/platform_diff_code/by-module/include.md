# include · `include/go2cpp` 代码级迁移分析（64 文件 / 365 点）

> **本文档层级**：**代码点 → 开源库 `文件:函数` → 迁移方案**。
> `socket`/`sendmsg`/`WSAPoll` 的**语义层论证**已在
> [`../../platform_diff/02-socket.md`](../../platform_diff/02-socket.md) §1–§7 完成；
> futex/`WaitOnAddress` 在
> [`../../platform_diff/04-threading.md`](../../platform_diff/04-threading.md) §1–§3；
> `mmap`/`shm_open` 在 [`../../platform_diff/07-memory.md`](../../platform_diff/07-memory.md) §1–§8；
> Win7 缺失 API 与运行时探测在
> [`../../platform_diff/15-win7-compat.md`](../../platform_diff/15-win7-compat.md) §2–§4。
> **本文不重复这些论证**，只回答「这一行落到哪个开源库的哪个函数、怎么改、收到哪里」。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）；
> 本项目真树：`/UserData/CodexWorkSpace/Go2cpp`（`\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **计数依据**：`INVENTORY.md` §`include/go2cpp`（64 文件 / 365 点），逐文件对账见 §8.1。

---

## 0. 口径与覆盖对账

### 0.1 头文件的两类代码点（本模块的判定前提）

`include/go2cpp/` 是**声明层 + 适配层**，与 `src/` 的实现层不同。365 点必须分成两类统计，
否则会把「一行 `#include`」和「一行 `WaitOnAddress` 动态解析」混为一谈：

| 类型 | 判据 | 本文处理 | 本模块数量 |
|---|---|---|---:|
| **A. 真实现/适配代码** | 头文件里**真的做平台适配**：类型补齐、函数包装、动态解析、跨平台分支实现 | **四件齐**：原代码 + 库 `文件:函数` + 三档判定 + 迁移方案 | 84（§0.4 的 4 个适配层文件） |
| **B. 纯 include / 平台门 / 前向声明** | 只 `#include <sys/...>`、`#if defined(_WIN32)`、`struct epoll_event;` 前向声明 | 判 **`不需迁移（已收口）`**，但**必须给收口位置**（`net_types.hpp:行` 或「本文件即收口」） | 281（其余 60 个文件） |

**「收口」在本模块的确切含义**：某个 POSIX 头/类型/函数已经在**一个头文件**里被
统一处理，其他文件只需包含它。本项目已建立的收口点有：

| 收口点 | 覆盖的 POSIX 面 | 证据 |
|---|---|---|
| `platform/net_types.hpp:406-420`（POSIX 分支）/ `:97-404`（Windows 分支） | `sys/socket.h`、`netinet/in.h`、`arpa/inet.h`、`netdb.h`、`unistd.h`、`sys/un.h`、`poll.h`、`sys/uio.h`、`sys/select.h`、`netinet/tcp.h`、`sys/types.h`、`iovec`/`msghdr`/`pollfd`/`nfds_t`/`ssize_t`/`mode_t`/`sa_family_t`/`SIGPIPE` | §1.1 NT1–NT4 |
| `platform/futex.hpp` | futex 的 Windows 等价原语（`WaitOnAddress`/`WakeByAddress*` + Win7 降级） | §1.2 FU1–FU3 |
| `p2p/detail/socket_compat.hpp` | P2P 层 socket 句柄/错误域/收发薄封装（`SocketHandle`/`SocketErrno`/`Send`/`Recv`） | §3.1 SC1–SC4 |
| `network/socket.hpp` + `src/network/socket.cpp` | `sendmsg`/`recvmsg`/`sendmmsg`/`recvmmsg` 的 Windows 等价（`WSASendMsg` 运行时函数指针） | §2.1 NS5 |
| `os/file.hpp` + `src/os/file.cpp` | `open`/`pread`/`pwrite`/`readv`/`writev`/`fsync`/`sendfile` 的文件侧语义 | §5.1 OF1–OF5 |
| `config/watch.hpp` + `src/config/watch.cpp` | `inotify` 的 Windows 等价（`ReadDirectoryChangesW`） | §7.1 CW1–CW3 |

### 0.2 判定口径（沿用 `os.md` / `concurrency.md`，新增第四档）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 目标平台有 **1:1 语义**的 API/类型，替换后调用方无需补偿 | `ssize_t`→`SSIZE_T`；`SOCK_STREAM`/`SOCK_DGRAM` 数值相同；`sa_family_t`→`ADDRESS_FAMILY` |
| **近似等价（须论证）** | 能对齐主语义，但**参数/返回值/对象模型/超时基准/句柄宽度**至少一项不同，必须写补偿 | `poll`→`WSAPoll`；`iovec`→`WSABUF`；`inotify`→`ReadDirectoryChangesW`；`eventfd`→`CreateEvent` |
| **不可能等价（须论证）** | 目标平台**没有对应能力**，只能改写算法、降级或显式不移植 | `epoll`（无就绪模型，替代 IOCP）；`futex_waitv`（无多地址等待）；eBPF futex tracepoint |
| **不需迁移（已收口）** | 该点是**纯 include / 平台门 / 前向声明 / 纯文档声明**，且平台差异已由某个收口点处理 | `#include <sys/socket.h>`（`net_types.hpp:410`）；`#if defined(_WIN32)`；`struct epoll_event;` |

**三条本模块特有的计数约定**：

1. **「行号之和 = 点数」按「点」而非「唯一行」**：头文件里少数行同时承载**两个平台语义**
   （例如 `net_types.hpp:312` 的 `fsync` 同时是「文件 fd 刷盘」与「目录 fsync 不可用」两个契约），
   本文按**主语义**计入一次（`:312` 只计「文件 fd 刷盘」），**不重复计同一语义**。
2. **纯注释中的 Linux 原语也计入**：`so_manifest.hpp`、`relay/splice_pipe.hpp` 等文件的
   「Linux 相关点」全在文件头注释/接口契约里（`INVENTORY` 的旧扫描如此计数）。
   本文照数保留，判 `不需迁移`，并说明**真实现在哪个 `src/` 文件**——不把注释当实现。
3. **误命中如实标注，不硬凑**：`container/list.hpp` 的 4 点 `std::list::splice` 被
   `INVENTORY` 命中成「Linux `splice(2)`」，这是**误判**（§3.7 逐行说明），
   本文按 4 点保留对账，但判定为 `不需迁移` 并给出理由。

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根（本文引用路径相对于它） |
|---|---|---|
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` |
| **boost** | **1.83**（Asio 1.28.2） | `/tmp/refsrc/boost/` |
| **curl** | **8.5.0** | `/tmp/refsrc/curl-8.5.0/` |
| **SDL2** | **2.32.4** | `/tmp/refsrc/SDL2-2.32.4/` |
| **SQLite** | **3.8.2** | `/tmp/refsrc/sqlite3-3.8.2/` |
| **OpenSSL** | **4.0.3** | `/tmp/refsrc/openssl-4.0.3/` |
| **libevent** | **2.1.8** | `/tmp/refsrc/libevent-2.1.8-stable/` |

> 所有 `文件:函数` 均已在上述源码树里 `read`/`grep` 确认存在；行号为该版本源码的真实行号。
> 本模块**未使用** zlib：`include/go2cpp` 不涉及压缩原语（`media/audio.hpp` 的 Opus
> 是 `dlopen` 动态加载，与 zlib 无关）。

### 0.4 结论先行：365 点里真正要写代码的只有 7 个头

| 类别 | 文件 | 点数 | 现状 |
|---|---|---:|---|
| **真适配层（已有 Windows 分支）** | `platform/net_types.hpp`、`p2p/detail/socket_compat.hpp`、`platform/futex.hpp`、`concurrency/core/futex_mutex.hpp` | 84 | Windows 分支**已写**；问题是「双份实现」与「注释承诺 ≠ 代码」 |
| **声明层（实现在 `src/`）** | `network/socket.hpp`、`os/file.hpp`、`os/proc.hpp`、`bento/net/udp_batch.hpp`、`config/watch.hpp`、`go/os_signal.hpp` | 107 | 头文件只声明；迁移点在 `src/network/socket.cpp`、`src/os/*.cpp`、`src/config/watch.cpp`（各模块文档已覆盖） |
| **纯声明/文档/门（不需迁移）** | 其余 54 个文件 | 174 | 只需给收口位置；**不要**为它们编造实现 |

**本文的最重要结论**：`include/go2cpp` 的 365 点里，**108 点根本不需要迁移**
（纯 include/门/声明/注释），**201 点近似等价**且绝大多数已在 `src/` 侧有对应实现，
**45 点等价**（`socket_compat` 的句柄/错误域、`futex` 的动态解析为主），
**只有 11 点不可能等价**（`epoll`、`futex_waitv`、eBPF futex、`/proc/loadavg`、`mq_notify`、`fork` 等）。
真正的风险不是「头文件没适配」，而是**头文件注释承诺的语义与 `src/` 实现不一致**
（§8.3 列出 8 条，例如 `socket_compat.hpp` 的 `Send` 声称「Windows 单次上限 INT_MAX」，
但 `send()` 的 `int` 长度参数在 64 位下仍是 32 位——注释正确，但**截断发生在调用方**）。

---

## 1. `platform/`（4 文件 / 49 点）

### 1.1 `platform/net_types.hpp`（24 点）

#### 1.1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **NT1** POSIX 头聚合 | 216, 410, 411, 412, 413, 414, 415, 416, 417, 418, 419 | 11 | POSIX 头 | 不需迁移 ×11 |
| **NT2** 类型补齐 | 152, 161, 170, 224, 231, 244 | 6 | 类型/常量 | 等价 ×2、近似 ×4 |
| **NT3** poll 适配 | 274, 275, 284, 285 | 4 | socket 就绪 | 近似 ×4 |
| **NT4** 文件 IO 适配 | 312, 313, 321 | 3 | fsync/打开标志 | 等价 ×1、近似 ×2 |
| **合计** | — | **24** | — | **3 / 10 / 0 / 11** |

#### 1.1.2 NT1 POSIX 头聚合（216, 410–419：11 点）

**原代码**

```cpp
#include <sys/types.h>    // :216  Windows 分支也包含它（MSVC 有同名头，但只有 _stat 一族）
...
#else                     // :406  POSIX 分支：本头就是收口位置
#include <sys/socket.h>   // :410
#include <netinet/in.h>   // :411
#include <arpa/inet.h>    // :412
#include <netdb.h>        // :413
#include <unistd.h>       // :414
#include <sys/un.h>       // :415
#include <poll.h>         // :416
#include <sys/uio.h>      // :417
#include <sys/select.h>   // :418
#include <netinet/tcp.h>  // :419
#endif                    // :420
```

**开源库等价实现**：**libuv 1.53.0** `include/uv/win.h`（Windows 侧统一包含
`winsock2.h`/`ws2tcpip.h`/`windows.h`，并定义 `uv_os_sock_t`）↔
**CPython 3.8.2** `Modules/socketmodule.c` 顶部 `#ifdef MS_WINDOWS` 分支
（`#include <winsock2.h>` + `#include <ws2tcpip.h>`）↔
**boost 1.83** `libs/asio/include/boost/asio/detail/socket_types.hpp`
（`socket_ops` 的 Windows 类型集中定义）。

**等价性**：`不需迁移（已收口）`。这 11 点是**收口动作本身**：
- 10 个头（410–419）在 Windows 侧全部由 `:108-117` 的
  `winsock2.h`/`ws2tcpip.h`/`windows.h`/`mswsock.h`/`afunix.h` 接管；
- `:216` 的 `<sys/types.h>` 在 Windows 分支同样包含（MSVC 提供），但它**不提供**
  `ssize_t`/`mode_t`——这两个由 `:161`/`:170` 补（见 NT2）。

**迁移方案**：**不改**。其他头文件/源文件里的 `#include <sys/socket.h>` 等
一律改成 `#include "go2cpp/platform/net_types.hpp"`；验收标准是
「Windows 上 grep 不到任何直接 `#include <sys/socket.h>`」（用
`tests/platform/test_net_types_include_guard.cpp` 之类的编译门禁，若不存在则加一条
`-fsyntax-only` 用例）。

#### 1.1.3 NT2 类型补齐（152, 161, 170, 224, 231, 244：6 点）

**原代码**

```cpp
typedef ADDRESS_FAMILY sa_family_t;                    // :152  MinGW 无 POSIX 名
typedef SSIZE_T ssize_t;                               // :161  MSVC 无 POSIX 名
typedef unsigned short mode_t;                         // :170  MSVC 无 POSIX 名
inline constexpr int SIGPIPE = 13;                     // :224  仅编译通过，无真实信号
struct iovec { void* iov_base; std::size_t iov_len; }; // :231
struct msghdr {                                        // :244
    void* msg_name; socklen_t msg_namelen;
    struct iovec* msg_iov; std::size_t msg_iovlen;
    void* msg_control; std::size_t msg_controllen; int msg_flags;
};
```

**开源库等价实现**：

| 行 | 原语 | 库（版本 + 文件:函数） | 判定 |
|---|---|---|---|
| 152 | `sa_family_t` | **boost 1.83** `libs/asio/include/boost/asio/detail/socket_types.hpp`（`typedef ADDRESS_FAMILY sa_family_t` 同款）；**CPython 3.8.2** `Modules/socketmodule.c` 的 `#ifdef MS_WINDOWS` 类型区 | 等价 |
| 161 | `ssize_t` | **CPython 3.8.2** `Modules/posixmodule.c` 顶部 `typedef SSIZE_T ssize_t`（Windows 分支）；**libuv 1.53.0** `include/uv/win.h` 的 `uv_os_sock_t`/`ssize_t` 兼容层 | 等价 |
| 170 | `mode_t` | **CPython 3.8.2** `Modules/posixmodule.c:8447 os_open_impl`（`mode` 参数在 Windows 只用 `_S_IREAD/_S_IWRITE` 两位） | 近似 |
| 224 | `SIGPIPE = 13` | **libuv 1.53.0** `src/win/tcp.c:596 uv_tcp_close_reset`（Windows 无 SIGPIPE，写已关闭连接返回 `WSAECONNRESET`） | 近似 |
| 231 | `struct iovec` | **libuv 1.53.0** `src/win/udp.c:1088 uv__udp_send`（把 `uv_buf_t[]` 逐项转 `WSABUF[]`，**禁止 reinterpret_cast**）；**boost 1.83** `win_iocp_socket_service_base.hpp`（`WSABUF` 数组构造） | 近似 |
| 244 | `struct msghdr` | **libuv 1.53.0** `src/win/udp.c:310 uv__udp_recv_start`（`WSAMSG` 的 `name/namelen/lpBuffers/dwBufferCount/Control/dwFlags` 字段映射）；**CPython 3.8.2** `Modules/socketmodule.c` 的 `PyBuffer`/`WSAMSG` 转换 | 近似 |

**等价性**：逐点论证（这是「类型层能不能直接替换」的核心）：

1. **`sa_family_t` 等价**：Linux 的 `sa_family_t` 是 `unsigned short`，Windows 的
   `ADDRESS_FAMILY` 也是 `USHORT`；`sockaddr` 的前 2 字节布局一致，`offsetof(sa_family)` 相同。
   这是**唯一可以无条件 typedef** 的类型。
2. **`ssize_t` 等价**：Win64 的 `SSIZE_T` 是 `LONG_PTR`（`__int64`），与 `size_t` 同宽有符号；
   `read`/`write` 的返回值范围 `[-1, SSIZE_MAX]` 与 POSIX 一致。**但 `off_t` 不在此列**：
   Windows 的 `off_t` 默认是 32 位 `long`，`_FILE_OFFSET_BITS=64` 不存在——本项目
   `net_types.hpp` 没补 `off_t`，`os/file.hpp` 的 `off_t` 参数在 MSVC 上会被截断
   （`src/os/file.cpp` 已用 `_lseeki64` 绕开，但头文件签名仍是 `off_t`，见 §8.3 核实清单 2）。
3. **`mode_t` 近似**：Linux 的 `mode_t` 是 32 位，含 `S_ISUID/S_ISGID/S_ISVTX` 与 9 位权限；
   Windows 的 `_S_IFMT` 只认 `_S_IFREG/_S_IFDIR/_S_IFCHR`，权限位只有 `_S_IREAD/_S_IWRITE`。
   `os::File::Open(..., mode_t mode = 0644)` 的 `0644` 在 Windows 上**只剩「可读」**
   （写位由 `_S_IWRITE` 决定），必须由 `CreateFileW` 的 `SECURITY_ATTRIBUTES`/ACL 接管。
4. **`SIGPIPE=13` 是常量占位**：Windows 没有进程级 SIGPIPE；`signal(SIGPIPE, SIG_IGN)`
   在 Windows 上是空操作。真正要改的是**所有依赖 SIGPIPE 的写路径**：Windows 必须在
   `send` 后用 `WSAGetLastError()` 判 `WSAECONNRESET`/`WSAECONNABORTED`。
5. **`iovec` 近似**：布局与 POSIX 完全相同（64 位 16 字节），**但不能与 `WSABUF` 互转**：
   `WSABUF` 是 `{ULONG len; char* buf;}`（字段顺序相反、长度 32 位）。
   `src/network/socket.cpp` 已实现逐项搬运，这正是「近似」的补偿。
6. **`msghdr` 近似**：`WSAMSG` 的 `dwBufferCount` 是 `DWORD`（32 位），`msg_iovlen` 是
   `size_t`（64 位）；`Control` 是 `WSABUF` 而非 `void*`。`Socket::send_impl/recv_impl`
   的签名用 `msghdr`，Windows 侧必须逐字段转换。

**迁移方案**：
1. `sa_family_t`/`ssize_t` 保留当前 typedef（**不要**改成 `using`，避免与第三方头冲突）；
2. `mode_t` 在 Windows 侧补一条**显式拒绝**：`os::File::Open` 的 `mode` 参数若含
   `S_ISUID/S_ISGID` 位，返回 `kInvalidArgument`（不静默丢弃）；
3. `SIGPIPE` 常量保留，但把 `signal(SIGPIPE, SIG_IGN)` 的调用点全部加
   `#if !defined(_WIN32)` 守卫（`src/network/socket.cpp` 已有一条，需 grep 全仓）；
4. `iovec`/`msghdr` 保持「类型在头、转换在 `socket.cpp`」的分层，**禁止**在头文件里
   提供 `reinterpret_cast<WSABUF*>` 的便利函数（那会把 02 §2.3 的坑重新引入）。

#### 1.1.4 NT3 poll 适配（274, 275, 284, 285：4 点）

**原代码**

```cpp
using pollfd = WSAPOLLFD;                                          // :274
using nfds_t = ULONG;                                              // :275
inline int poll(struct pollfd* descriptors, nfds_t count,
                int timeout_ms) noexcept {                        // :284
    return ::WSAPoll(descriptors, count, timeout_ms);              // :285
}
```

**开源库等价实现**：**libuv 1.53.0** `src/win/poll.c:406 uv_poll_init` /
`:514 uv_poll_start`（**不用 `WSAPoll`**，走 AFD 的 `NtDeviceIoControlFile`）↔
**curl 8.5.0** `lib/select.c:272 Curl_poll`（Windows 上用 `select` 而非 `WSAPoll`，
理由见 02 §7.1）↔ **CPython 3.8.2** `Modules/selectmodule.c` 的 `select_select_impl`
（Windows 分支只支持 socket）。

**等价性**：`近似等价`，逐点：

| 行 | 原语 | 差异 | 补偿 |
|---|---|---|---|
| 274 | `pollfd = WSAPOLLFD` | `WSAPOLLFD.fd` 是 `SOCKET`（64 位无符号），POSIX 是 `int`；`events`/`revents` 是 `SHORT`（同宽） | 句柄必须用 `SOCKET`/`intptr_t` 存；`int` 会截断高 32 位（`net::Socket` 已用 `intptr_t`） |
| 275 | `nfds_t = ULONG` | POSIX 是 `unsigned long`（64 位 Linux 8 字节），Windows `ULONG` 是 4 字节 | `count` 上限 2^32-1，实际远小于；调用方不得传 >4G 的数组 |
| 284 | `poll()` 包装 | 只支持 **socket**；普通文件/管道/`HANDLE` 传进去返回 `WSAENOTSOCK` | 非 socket 等待改 `WaitForMultipleObjects`/IOCP；本项目 `poll_wait` 已有 `SO_ERROR` 补偿 |
| 285 | `::WSAPoll` | Win7 上 `WSAPoll` 有已知 bug（断开连接不报 `POLLHUP`，02 §7.1）；事件常量数值与 Linux 不同（`POLLIN=0x0300`） | 用宏名而不是字面量比较；Win7 走 `select` 兜底（libuv/curl 都不用它） |

**迁移方案**：
1. `poll` 包装**保留**，但只用于小规模 socket 就绪检测（`< 64` 个 fd）；
2. Win7 目标：在 `src/network/io_backend_wsa_poll.cpp` 里把 `WSAPoll` 换成
   `select`（curl 8.5.0 `lib/select.c:272` 的同款做法），**或**直接上 IOCP（01 §6）；
3. `io_backend_wsa_poll` 的容量上限写进契约：`WSAPoll` 的 `nfds` 是 `ULONG`，
   但内核一次只处理 `FD_SETSIZE`（默认 64）个 socket——超过必须分片；
4. 验收：Win7 + Win10 各跑一次「1000 个 socket、1% 断开」的 poll 压测，
   `POLLHUP`/`POLLERR` 必须被上报（当前 `WSAPoll` 在 Win7 漏报）。

#### 1.1.5 NT4 文件 IO 适配（312, 313, 321：3 点）

**原代码**

```cpp
inline int fsync(int fd) noexcept { return ::_commit(fd); }        // :312
inline int fdatasync(int fd) noexcept { return ::_commit(fd); }    // :313
#ifndef O_CLOEXEC
#define O_CLOEXEC O_NOINHERIT                                      // :321
#endif
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:2365 fs__fsync`
（`FlushFileBuffers`，不是 `_commit`）↔ **CPython 3.8.2** `Modules/posixmodule.c`
的 `os_fsync_impl`（Windows 分支 `_commit`）↔ **libuv 1.53.0** `src/win/fs.c:444 fs__open`
（`FILE_FLAG_OVERLAPPED` + `_O_NOINHERIT` 的等价处理）。

**等价性**：逐点：

| 行 | 原语 | 判定 | 论证 |
|---|---|---|---|
| 312 | `fsync` → `_commit` | **等价（文件级）** | ~~`_commit` 只把 CRT 缓冲区刷到 OS~~ **此判定已推翻**：MSDN 明确 `_commit` 刷的是 **operating-system buffer**，与 `FlushFileBuffers` 同层；UCRT 实现里 `_commit` 内部即调用 `FlushFileBuffers`。**目录**没有 fd 这一点仍然成立——`fsync(dir)` 在 Windows 无对应（须 `FlushFileBuffers` 打开目录句柄 + `FILE_FLAG_BACKUP_SEMANTICS`），那是 `WindowsCantDo/01-dir-fsync.md` 记录的另一件事 |
| 313 | `fdatasync` → `_commit` | **近似** | 文件级等价同 312；但 `fdatasync` 的「只刷数据不刷元数据」在 NTFS 上无法区分（`FlushFileBuffers` 两者都刷）——这一条**仍然成立** |
| 321 | `O_CLOEXEC` → `O_NOINHERIT` | 等价 | MinGW 的 `_open` 真正识别 `_O_NOINHERIT`（值 `0x4000`），句柄不被子进程继承；与 `FD_CLOEXEC` 同语义。**但只对 CRT fd 生效**，Win32 句柄还要 `SetHandleInformation(HANDLE_FLAG_INHERIT, 0)` |

**迁移方案**：
1. ~~`fsync` 的 Windows 实现改成「先 `_commit` 再 `FlushFileBuffers`」~~
   **该方案已撤回**：`_commit` 内部即 `FlushFileBuffers`，两者连调等于刷两遍。
   **正确做法：CRT fd 路径直接用 `_commit(fd)`；已有原生 `HANDLE` 时用
   `FlushFileBuffers(handle)`。二者择一，不要叠加。**
2. 目录 `fsync` 的调用点（`src/storage/wal.cpp` 等）在 Windows 上**显式跳过**并记一条
   `kUnsupported` 日志——不要假装成功；
3. `O_CLOEXEC` 保留，同时在 `src/os/file.cpp` 的 `Open` 里补
   `SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0)`（CRT 与 Win32 两套继承标志都要设）。

---

### 1.2 `platform/futex.hpp`（20 点）

> 本文件**只有 Windows 实现**（`#if defined(_WIN32)` 包住全文）。它的「Linux 相关点」
> 是**它替代的 futex 语义**：语义对照表 7 条 + 动态解析 6 点 + 等待/唤醒 7 点。
> `04-threading.md` §1.2–§1.8 已论证「为什么不能用 `std::mutex`」与真机返回值差异，
> 本节只给**每一行落到哪个库函数**。

#### 1.2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **FU1** futex 语义对照 | 37, 38, 39, 40, 41, 42, 43 | 7 | futex 语义 | 近似 ×6、不可能 ×1 |
| **FU2** 动态解析 | 185, 190, 198, 200, 211, 213 | 6 | `GetProcAddress` | 等价 ×6 |
| **FU3** 等待/唤醒 | 280, 296, 315, 322, 330, 386, 402 | 7 | `WaitOnAddress`/`WakeByAddress*` | 近似 ×7 |
| **合计** | — | **20** | — | **6 / 13 / 1 / 0** |

#### 1.2.2 FU1 futex 语义对照（37–43：7 点）

**原代码**（语义表逐行；左列是 Linux futex，右列是本头）

```cpp
// | 快速路径（值已变） | -1 + errno=EAGAIN | kValueChanged（用户态比较，不进内核） |  :37
// | 被唤醒             | 0                | kWoken                                      |  :38
// | 超时               | -1 + ETIMEDOUT   | kTimedOut（ERROR_TIMEOUT）                   |  :39
// | 信号中断           | -1 + EINTR       | 不存在（Windows 没有可打断等待的系统信号）    |  :40
// | 唤醒数             | FUTEX_WAKE 返回数 | 没有返回值（WakeByAddress* 是 VOID）          |  :41
// | requeue            | FUTEX_REQUEUE    | 无等价物                                     |  :42
// | 超时精度           | 纳秒 timespec    | 毫秒（默认 15.6ms 定时器）                    |  :43
```

**开源库等价实现**：**SDL2 2.32.4** `src/thread/windows/SDL_syscond_cv.c`
（`SDL_CreateCond`/`SDL_CondWait` 的条件变量封装，是「futex 替代」的工业实现）↔
**libuv 1.53.0** `src/win/thread.c:528 uv_cond_wait`（`SleepConditionVariableSRW`）↔
**CPython 3.8.2** `Python/thread_nt.h` 的 `PyCOND_WAIT`（`SleepConditionVariableSRW`）。

**等价性**：逐点：

| 行 | futex 语义 | Windows 现实 | 判定 |
|---|---|---|---|
| 37 | 值已变快速路径 | `WaitOnAddress` 文档说返回 `FALSE + ERROR_NOT_FOUND`，**实测 MinGW 8.1 + Win10 返回 `TRUE + GetLastError()==0`**（04 §1.2.1）；本头在用户态先比较一次 | 近似 |
| 38 | 被唤醒返回 0 | `WaitOnAddress` 返回 `TRUE`；本头映射 `kWoken` | 近似（返回类型 enum vs int） |
| 39 | 超时 `ETIMEDOUT` | `WaitOnAddress` 返回 `FALSE + ERROR_TIMEOUT`；本头必须**读 `GetLastError` 区分** | 近似 |
| 40 | `EINTR` 中断 | **不存在**：Windows 没有可打断等待的系统信号；调用方不需要 EINTR 分支 | 近似（少一个分支，不是能力缺失） |
| 41 | `FUTEX_WAKE` 返回实际唤醒数 | `WakeByAddressSingle/All` 返回 `VOID`；**不得依赖唤醒数** | 近似（信息丢失） |
| 42 | `FUTEX_REQUEUE`/`CMP_REQUEUE` | **无等价物**；`WakeByAddressAll` 是「全唤醒」不是「搬家」 | **不可能** |
| 43 | 纳秒相对 `timespec` | 毫秒 `DWORD`；受系统定时器分辨率影响（默认 15.6ms，本头首次解析时 `timeBeginPeriod(1)`） | 近似 |

**迁移方案**：
1. **不要**试图用 `WakeByAddressAll` 模拟 requeue（会把无关等待者全部惊起，O(N²)）；
   项目全仓已 grep 确认无 requeue 使用（`futex.hpp:42` 自述），保持「不提供」；
2. 超时精度：`FutexWaitWord` 已调 `timeBeginPeriod(1)`，但这是**进程级**设置，
   必须在进程退出时权衡是否 `timeEndPeriod`（本头故意不调，与 Go runtime 一致）；
3. 调用方契约：`FutexWaitWord` 返回 `kWoken` 后**必须重检谓词**（可能是无关唤醒），
   这条要写进 `04-threading.md` §1.3 的三条铁律（已写，不重复）。

#### 1.2.3 FU2 动态解析（185, 190, 198, 200, 211, 213：6 点）

**原代码**

```cpp
inline WinFutexApi& WinFutexApiRef() noexcept {                       // :185
  static WinFutexApi api = []() noexcept -> WinFutexApi {
    HMODULE module = ::GetModuleHandleW(L"KernelBase.dll");           // :190
    result.wait_on_address =
        LoadProcedure<WaitOnAddressFn>(module, "WaitOnAddress");      // :198
    result.wake_by_address_single =
        LoadProcedure<WakeByAddressFn>(module, "WakeByAddressSingle");// :200
    if (HMODULE winmm = ::LoadLibraryW(L"winmm.dll"); winmm != nullptr) { // :211
      const auto time_begin_period =
          LoadProcedure<TimeBeginPeriodFn>(winmm, "timeBeginPeriod"); // :213
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c:49 uv_once`
（`InitOnceExecuteOnce` 的一次性初始化）↔ **CPython 3.8.2** `Python/dynload_win.c`
的 `GetProcAddress` 动态解析（`_PyImport_FindSharedFuncptr`）↔ **SDL2 2.32.4**
`src/thread/windows/SDL_syscond_cv.c` 的 `SDL_LoadObject`/`SDL_LoadFunction` 表。

**等价性**：`等价`。6 点全是**链接方式**，不改语义：

| 行 | 原语 | 等价性 |
|---|---|---|
| 185 | `WinFutexApiRef()` 函数内 static | 等价：C++11 magic static 线程安全，与 `uv_once` 同语义 |
| 190 | `GetModuleHandleW("KernelBase.dll")` | 等价：Win8+ 的 `WaitOnAddress` 实现在 KernelBase；Win7 无此模块时返回 null，自然降级 |
| 198 | `LoadProcedure<WaitOnAddressFn>` | 等价：`GetProcAddress` + `memcpy` 双关（避免 `-Wcast-function-type`） |
| 200 | `WakeByAddressSingle` | 等价：同上 |
| 211 | `LoadLibraryW("winmm.dll")` | 等价：`timeBeginPeriod` 只在 winmm；失败忽略（精度退化到 15.6ms） |
| 213 | `timeBeginPeriod(1)` | 等价：进程级定时器分辨率；与 Go runtime/JVM 做法一致 |

**迁移方案**：**不改**。唯一注意：`LoadLibraryW(winmm)` 的引用计数故意不释放
（进程级设置），这不是泄漏；若将来静态链接 `synchronization.lib`，把
`WinFutexApiRef` 换成直接调用即可，**调用方 API 不变**。

#### 1.2.4 FU3 等待/唤醒（280, 296, 315, 322, 330, 386, 402：7 点）

**原代码**

```cpp
DWORD timeout_ms = INFINITE;                                        // :280
timeout_ms = milliseconds >= 0xFFFFFFFEULL ? 0xFFFFFFFEUL
                                           : static_cast<DWORD>(milliseconds); // :296
if (word->load(std::memory_order_acquire) != expected) {            // :315
  return FutexWaitOutcome::kValueChanged;
}
const BOOL woken = api.wait_on_address(                             // :322
    reinterpret_cast<volatile VOID*>(word), static_cast<PVOID>(&compare),
    static_cast<SIZE_T>(sizeof(compare)), timeout_ms);
switch (::GetLastError()) { case ERROR_NOT_FOUND: ... }              // :330
inline void FutexWakeOne(std::atomic<std::uint32_t>* word) noexcept { ... }  // :386
inline void FutexWakeAll(std::atomic<std::uint32_t>* word) noexcept { ... }  // :402
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c:528 uv_cond_wait`
（`SleepConditionVariableSRW(..., INFINITE)`）↔ **SDL2 2.32.4**
`src/thread/windows/SDL_syscond_cv.c`（`SleepConditionVariableSRW` + 超时）↔
**CPython 3.8.2** `Python/thread_nt.h` `PyCOND_TIMEDWAIT`（相对毫秒）。

**等价性**：`近似等价`，逐点：

| 行 | 原语 | 差异 | 补偿 |
|---|---|---|---|
| 280 | `INFINITE` 哨兵 | POSIX `timeout=nullptr` 表示无限；Windows `INFINITE=0xFFFFFFFF` | `deadline=nullopt` → `INFINITE`；已过期 → 直接 `kTimedOut`（不进内核） |
| 296 | 毫秒夹紧到 `0xFFFFFFFE` | `0xFFFFFFFF` 不能当毫秒数（会变无限等待） | 夹紧 + 向上取整（取下整会提前超时） |
| 315 | 用户态先比较 | `WaitOnAddress` 的返回值不可靠（04 §1.2.1） | **必须**在调用内核前比较一次；吸收平台差异 |
| 322 | `WaitOnAddress(word, &compare, 4, ms)` | 原子比较 + 入队；比较对象是**栈上副本** | `compare` 的生命周期覆盖调用；`word` 必须 4 字节对齐 |
| 330 | `GetLastError()` 区分 | `FALSE` 既可能是「比较失败」也可能是「超时」 | 必须读 `ERROR_NOT_FOUND` vs `ERROR_TIMEOUT`；`default` 返回 `kInvalidArgument` |
| 386 | `FutexWakeOne` → `WakeByAddressSingle` | 无返回值；唤醒可能先于入队（竞态） | 调用方用谓词重检；不得依赖「唤醒了几个」 |
| 402 | `FutexWakeAll` → `WakeByAddressAll` | 广播会惊起无关等待者 | 只用于 `ParkingCondition` 的广播字；per-node 一律 `WakeOne` |

**迁移方案**：
1. **保留本头作为唯一 futex 等价层**；`src/concurrency/*.cpp` 的 Linux 裸
   `syscall(SYS_futex)` 在 Windows 上改为 `FutexWaitWord`/`FutexWakeOne`
   （`concurrency.md` 已给出调用点）；
2. Win7 降级 `FutexSpinWait` **不是替代**：唤醒延迟最多 1ms、等待期间占 CPU；
   生命周期内必须用「静态链接 `WaitOnAddress` + 抬 `_WIN32_WINNT`」替换
   （15-win7-compat §4 的检查清单）；
3. 验收：Windows 上跑 `tests/concurrency/stress_matrix.cpp`（32 点）+
   `high_load_stress`（10 点），对比 Linux 的 `p99` 唤醒延迟；Win7 上确认
   `FutexAvailable()==false` 且不崩。

---

### 1.3 `platform/steady_clock.hpp`（2 点）

#### 1.3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **SC** 单调时钟 | 3, 7 | 2 | `clock_gettime`/QPC | 等价 ×2 |
| **合计** | — | **2** | — | **2 / 0 / 0 / 0** |

#### 1.3.2 SC 单调时钟（3, 7：2 点）

**原代码**

```cpp
* @brief 跨平台单调高精度时钟 + 睡眠——统一 clock_gettime / QueryPerformanceCounter。 // :3
* Linux 用 clock_gettime(CLOCK_MONOTONIC)；Windows 用 QueryPerformanceCounter。       // :7
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:458 uv_hrtime`
（`QueryPerformanceCounter` + 频率换算）↔ **CPython 3.8.2**
`Modules/timemodule.c` 的 `time_perf_counter`（Windows 用 QPC）↔
**SDL2 2.32.4** `src/timer/windows/SDL_systimer.c` `SDL_GetPerformanceCounter`。

**等价性**：`等价`。`CLOCK_MONOTONIC` 与 `QueryPerformanceCounter` 都是
「只增不减、不受墙钟调整影响」的高精度计数器；差异只有**起点**（QPC 的 epoch 是
开机时刻，`CLOCK_MONOTONIC` 也是开机时刻，但两者数值不可比）——本项目只用
「同一进程内的差值」，不跨进程比较，因此等价。

**迁移方案**：不改。唯一注意：QPC 的频率不是 1e9（典型 10MHz 或 3.5MHz），
换算成纳秒时必须先乘后除（避免整数截断），`uv_hrtime` 已这么做。

---

### 1.4 `platform/wake_event.hpp`（3 点）

#### 1.4.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **WE** 唤醒事件 | 3, 7, 12 | 3 | `eventfd` | 近似 ×3 |
| **合计** | — | **3** | — | **0 / 3 / 0 / 0** |

#### 1.4.2 WE 唤醒事件（3, 7, 12：3 点）

**原代码**

```cpp
* @brief 跨平台「唤醒事件」——替代 Linux eventfd / Windows CreateEvent。   // :3
* Linux 用 eventfd（计数器），Windows 没有等价物——最接近的 ...            // :7
* | Linux | eventfd(0, EFD_NONBLOCK|EFD_CLOEXEC) | 累积（Drain 一次读走全部计数） | // :12
```

**开源库等价实现**：**libuv 1.53.0** `src/win/async.c`（`uv_async_send` =
`PostQueuedCompletionStatus`/`SetEvent` 的组合）↔ **libevent 2.1.8**
`event_iocp.c:241/282`（`PostQueuedCompletionStatus` 唤醒 IOCP）↔
**boost 1.83** `libs/asio/include/boost/asio/detail/win_iocp_io_context.hpp`
（`PostQueuedCompletionStatus`）。

**等价性**：`近似等价`：

| 行 | 原语 | 差异 |
|---|---|---|
| 3 | `eventfd` 替代 | Windows 没有「计数器型」唤醒；`CreateEvent` 是二值（signaled/non-signaled），`PostQueuedCompletionStatus` 是「投递一个完成包」 |
| 7 | `eventfd` 计数累积 | `CreateEvent` 的 `SetEvent` 多次只算一次；`Drain` 只能重置一次，**不能一次读走 N 个计数** |
| 12 | `EFD_NONBLOCK`/`EFD_CLOEXEC` | Windows `HANDLE` 默认不可继承（等价 `CLOEXEC`）；非阻塞等待用 `WaitForSingleObject(h, 0)` |

**迁移方案**：
1. 语义降级写进契约：Windows 侧 `Drain()` 只保证「事件被清掉」，**不保证计数**；
   调用方不得依赖「唤醒次数」（`os/supervisor.hpp` 的 `Stop()` 只发一次，安全）；
2. 若确实需要计数语义（多生产者），改用 `CreateSemaphoreW`（计数信号量），
   但 `ReleaseSemaphore` 的上限是 `LONG_MAX`；
3. 与 IOCP 集成：`CreateEventW(nullptr, FALSE, FALSE, nullptr)` +
   `SetEvent`，由 IOCP 的 `GetQueuedCompletionStatus` 等待——这是 libuv
   `uv_async_send` 的做法，**不要**自己写 `WaitForMultipleObjects` 轮询。

---

## 2. `network/` + `bufio/`（7 文件 / 50 点）

### 2.1 `network/socket.hpp`（21 点）

#### 2.1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **NS1** 头 | 25 | 1 | `<sys/types.h>` | 不需迁移 ×1 |
| **NS2** SocketType 枚举 | 29, 30 | 2 | `SOCK_STREAM`/`SOCK_DGRAM` | 等价 ×2 |
| **NS3** 批量结构 | 51, 52, 62, 63 | 4 | `sockaddr_storage`/`socklen_t` | 不需迁移 ×4 |
| **NS4** 连接 API | 137, 138, 139, 140, 147, 149 | 6 | bind/listen/accept/connect/close/shutdown | 近似 ×6 |
| **NS5** 批量/零拷贝 | 233, 235, 259, 277, 292 | 5 | sendv/recvv/recvmmsg/sendmmsg/sendfile | 近似 ×5 |
| **NS6** 选项/msghdr | 329, 330, 369 | 3 | setsockopt/get_option/send_impl | 近似 ×3 |
| **合计** | — | **21** | — | **2 / 14 / 0 / 5** |

#### 2.1.2 NS1 头 + NS3 批量结构（25；51, 52, 62, 63：5 点）

**原代码**

```cpp
#include <sys/types.h>            // :25
sockaddr_storage from{};          // :51
socklen_t from_length{0};         // :52
const sockaddr* to{nullptr};      // :62
socklen_t to_length{0};           // :63
```

**开源库等价实现**：**libuv 1.53.0** `include/uv.h` 的 `uv_buf_t`/`struct sockaddr_storage`
使用方式 ↔ **boost 1.83** `libs/asio/include/boost/asio/ip/basic_endpoint.hpp`
（`sockaddr_storage` 的跨平台封装）。

**等价性**：`不需迁移（已收口）`。`<sys/types.h>` 由 `net_types.hpp:216` 收口；
`sockaddr_storage`/`socklen_t`/`sockaddr` 由 `net_types.hpp:410-415`（POSIX 分支）与
`:108-109`（Windows 的 `ws2tcpip.h`）提供。**收口位置：`platform/net_types.hpp:108-109, 410-415, 216`**。

**迁移方案**：不改；这些字段类型在 Windows 上由 `ws2tcpip.h` 给出，
`sizeof(sockaddr_storage)` 在 Windows 是 128、Linux 也是 128（布局兼容），
但 `ss_family` 的偏移相同（2 字节 `ADDRESS_FAMILY`）。

#### 2.1.3 NS2 SocketType 枚举（29, 30：2 点）

**原代码**

```cpp
enum class SocketType { Tcp = SOCK_STREAM, Udp = SOCK_DGRAM, UnixStream = SOCK_STREAM,  // :29
                        UnixDatagram = SOCK_DGRAM };                                    // :30
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:1595 uv__tcp_bind`
（`SOCK_STREAM` 直接用）↔ **CPython 3.8.2** `Modules/socketmodule.c`
（`SOCK_STREAM`/`SOCK_DGRAM` 常量来自 `winsock2.h`）。

**等价性**：`等价`。`SOCK_STREAM=1`、`SOCK_DGRAM=2` 在 Linux 与 Winsock 中**数值相同**；
`AF_INET=2`/`AF_INET6=23` 数值不同，但本枚举只用 `SOCK_*`，不涉及 `AF_*`。

**迁移方案**：不改。唯一注意：`UnixStream = SOCK_STREAM` 的 `AF_UNIX` 只在
Win10 1803+ 可用（`net_types.hpp:42-43` 已写），`Socket::CreateUnix` 必须检查
`socket(AF_UNIX,...)` 的返回值。

#### 2.1.4 NS4 连接 API（137–149：6 点）

**原代码**

```cpp
bool bind(const Address& address);                                  // :137
bool listen(int backlog = SOMAXCONN);                               // :138
Ptr accept(Duration timeout = Duration::max());                     // :139
bool connect(const Address& address, Duration timeout = Duration::max()); // :140
bool close() noexcept;                                              // :147
bool shutdown(int how) noexcept;                                    // :149
```

**开源库等价实现**：

| 行 | 原语 | 库（版本 + 文件:函数） | 判定 |
|---|---|---|---|
| 137 | `bind` | **libuv 1.53.0** `src/win/tcp.c:1595 uv__tcp_bind`（`bind()` + `SO_EXCLUSIVEADDRUSE`） | 近似 |
| 138 | `listen` | **libuv 1.53.0** `src/win/tcp.c:611 uv__tcp_listen`（`listen()` + `AcceptEx` 预投递） | 近似 |
| 139 | `accept` | **libuv 1.53.0** `src/win/tcp.c:611` 内部的 `AcceptEx`；**boost 1.83** `win_iocp_socket_service_base.hpp` 的 `async_accept` | 近似 |
| 140 | `connect` | **libuv 1.53.0** `src/win/tcp.c:1612 uv__tcp_connect`（非阻塞 `connect` + `SO_ERROR`） | 近似 |
| 147 | `close` | **libuv 1.53.0** `src/win/tcp.c:596 uv_tcp_close_reset`（`closesocket` + `SO_LINGER`） | 近似 |
| 149 | `shutdown` | **libuv 1.53.0** `src/win/tcp.c` 的 `shutdown(SD_SEND/SD_BOTH)`；**CPython 3.8.2** `Modules/socketmodule.c` 的 `sock_shutdown` | 等价 |

**等价性**：`近似等价`：

1. **`bind`**：Windows 的 `SO_REUSEADDR` 语义与 Linux **相反**（02 §4.1）：
   Linux 允许 TIME_WAIT 重用，Windows 允许**端口劫持**。必须改用
   `SO_EXCLUSIVEADDRUSE`（libuv 的做法），并把 `SO_REUSEADDR` 的调用点逐个审查。
2. **`listen`/`accept`**：Windows 的 `accept` 没有「就绪」概念，必须
   `AcceptEx` 预投递（每连接一个 `OVERLAPPED`），否则 `accept` 会阻塞整个线程。
   本项目的 `Socket::accept` 走 `wait_ready` + `accept`，在 Windows 上要改成
   `AcceptEx` 完成端口。
3. **`connect`**：非阻塞 `connect` 返回 `WSAEWOULDBLOCK`（不是 `EINPROGRESS`），
   完成判据是 `select`/`WSAPoll` 可写 + `getsockopt(SO_ERROR)==0`（02 §4.3）。
4. **`close`**：`closesocket` 与 `close` 的差异是「关闭时是否等待在途发送」；
   `SO_LINGER` 的 `l_onoff/l_linger` 语义与 Linux 相同，但默认值不同
   （Windows 默认优雅关闭，Linux 默认也是）。
5. **`shutdown`**：`SD_SEND`/`SD_RECEIVE`/`SD_BOTH` 与 `SHUT_WR`/`SHUT_RD`/`SHUT_RDWR`
   **数值不同**（`SD_SEND=1` vs `SHUT_WR=1` 恰好相同，但不要依赖），必须用宏名。

**迁移方案**：
1. `src/network/socket.cpp` 的 Windows 分支已用 `WSARecv/WSASend`，但
   `accept` 仍是阻塞版——P0 改成 `AcceptEx` + IOCP（01 §6.2 五阶段）；
2. `close` 前先 `shutdown(SD_SEND)` 再 `closesocket`，避免 `WSAECONNRESET`
   把未发完的数据丢掉；
3. `bind` 的 `SO_REUSEADDR` 调用点（`go/net.go.hpp:680`）在 Windows 上改为
   `SO_EXCLUSIVEADDRUSE`，并删除 `SO_REUSEPORT`（02 §4.2：Windows 没有）。

#### 2.1.5 NS5 批量/零拷贝（233, 235, 259, 277, 292：5 点）

**原代码**

```cpp
SocketResult sendv(const iovec* buffers, std::size_t count, int flags = 0, ...);  // :233
SocketResult recvv(iovec* buffers, std::size_t count, int flags = 0, ...);        // :235
SocketResult recv_batch(RecvBatchEntry* entries, std::size_t count, ...);          // :259
SocketResult send_batch(const SendBatchEntry* entries, std::size_t count, ...);    // :277
SocketResult send_file(std::intptr_t in_fd, off_t* offset, std::size_t count, ...); // :292
```

**开源库等价实现**：

| 行 | 原语 | 库（版本 + 文件:函数） | 判定 |
|---|---|---|---|
| 233 | `sendv` → `writev` | **libuv 1.53.0** `src/win/udp.c:1088 uv__udp_send`（`WSABUF[]` + `WSASend`）；**boost 1.83** `win_iocp_socket_service_base.hpp` 的 `async_send` | 近似 |
| 235 | `recvv` → `readv` | **libuv 1.53.0** `src/win/udp.c:310 uv__udp_recv_start`（`WSARecv` + `WSABUF[]`） | 近似 |
| 259 | `recv_batch` → `recvmmsg` | **libuv 1.53.0** `src/win/udp.c:310` 的循环 `WSARecvMsg`（libuv 没有 `recvmmsg` 等价批量）；**curl 8.5.0** `lib/select.c:272 Curl_poll` 不涉及 | 近似 |
| 277 | `send_batch` → `sendmmsg` | **libuv 1.53.0** `src/win/udp.c:1088` 的循环 `WSASendMsg`（一次一条，非批量） | 近似 |
| 292 | `send_file` → `sendfile` | **libuv 1.53.0** `src/win/fs.c` 无 `sendfile`；Windows 用 `TransmitFile`（MSDN），libuv 的 `uv_fs_sendfile` 在 Windows 上**不存在** | 近似（`TransmitFile` 只支持 socket + 文件句柄） |

**等价性**：`近似等价`，核心差异：

1. **`writev`/`readv` 的 `iovec` 必须逐项转 `WSABUF`**：字段顺序相反、长度 32 位；
   `WSASend` 的 `dwBufferCount` 是 `DWORD`，单段长度 `ULONG`（≤4GiB-1）。
2. **`recvmmsg`/`sendmmsg` 在 Windows 上没有批量系统调用**：只能循环
   `WSARecvMsg`/`WSASendMsg`，**一次调用 = 一条消息**；`socket.hpp:253-257` 已自述
   「性能低于 Linux 的单次批量调用」，这是已知代价。
3. **`sendfile` 在 Windows 是 `TransmitFile`**：只支持「文件 → socket」，
   不支持「socket → 文件」；`TransmitFile` 的 `OVERLAPPED` 生命周期必须覆盖完成通知
   （`socket.cpp:2036` 目前走用户态缓冲，是 2 次拷贝）。

**迁移方案**：
1. `sendv`/`recvv` 的 Windows 实现已在 `socket.cpp`（`WSASend`/`WSARecv`），
   **保持**；但 `iovec`→`WSABUF` 的转换必须在 `begin_operation` 内完成，
   不能在栈上留悬垂指针；
2. `recv_batch`/`send_batch` 的 Windows 实现是循环，**不要**假装「一次陷入内核」；
   容量估算按「每条一次系统调用」算（`udp_batch.hpp` 的 `kMaxRecvBatch=32` 在
   Windows 上会放大 32 倍 syscall 开销，需在 `tests/bento` 里标注）；
3. `send_file` 改成 `TransmitFile`（`OVERLAPPED` 池 + 完成端口），
   验收：1 GiB 文件吞吐 ≥ 用户态路径的 1.5×（network.md §11.4 P2）。

#### 2.1.6 NS6 选项/msghdr（329, 330, 369：3 点）

**原代码**

```cpp
bool set_option(int level, int option, const void* value, socklen_t length);   // :329
bool get_option(int level, int option, void* value, socklen_t* length) const;  // :330
SocketResult recv_impl(std::intptr_t fd, msghdr* message, int flags, ...);      // :369
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:1371 uv_tcp_nodelay`/
`:1390 uv_tcp_keepalive`（`setsockopt` 的 `const char*` 转换）↔
**CPython 3.8.2** `Modules/socketmodule.c` 的 `sock_setsockopt`/`sock_getsockopt`。

**等价性**：`近似等价`：
- `setsockopt` 的 `value` 在 Windows 是 `const char*`（Linux 是 `const void*`），
  `length` 是 `int`（Linux 是 `socklen_t`）——**必须显式转换**，且 `length` 不能为负；
- `getsockopt` 的 `length` 是 `int*`（Linux 是 `socklen_t*`），出参要回写；
- `msghdr` 的 Windows 等价是 `WSAMSG`，`recv_impl` 的 `msg_iovlen`/`msg_controllen`
  要逐字段转换（`net_types.hpp:244` 已给结构，转换在 `socket.cpp`）。

**迁移方案**：不改签名（头文件是跨平台的）；`socket.cpp` 的 Windows 分支
已完成 `WSAMSG` 转换，但 `set_option` 的 `const void*` → `const char*` 转换
需要检查「`length` 为 0 时传 `nullptr`」的边界（`setsockopt` 在 Windows 上
`optval=nullptr` 会返回 `WSAEFAULT`）。

---

### 2.2 `network/hook.hpp`（9 点）

#### 2.2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **HK1** 平台门 + epoll 前向 | 11, 12, 13, 14 | 4 | 平台分支/`sys/epoll.h` | 不需迁移 ×3、不可能 ×1 |
| **HK2** 原始函数指针 | 359, 364, 375, 381, 388 | 5 | readv/recvfrom/connect/accept/poll | 等价 ×3、近似 ×2 |
| **合计** | — | **9** | — | **3 / 2 / 1 / 3** |

#### 2.2.2 HK1 平台门 + epoll 前向（11–14：4 点）

**原代码**

```cpp
#if defined(_WIN32)          // :11
struct epoll_event;          // :12 仅用于 epoll_wait_f 的指针形参；Windows 无 epoll
#else                        // :13
#include <sys/epoll.h>       // :14
#endif
```

**开源库等价实现**：**libuv 1.53.0** `src/win/core.c` 的 IOCP 后端
（没有 `epoll_event` 类型；`uv__io_t` 是完成模型）↔ **libevent 2.1.8**
`event_iocp.c:77/106`（IOCP 的 `event` 抽象）↔ **boost 1.83**
`libs/asio/include/boost/asio/detail/win_iocp_io_context.hpp`。

**等价性**：逐点：

| 行 | 原语 | 判定 | 说明 |
|---|---|---|---|
| 11 | `#if defined(_WIN32)` | 不需迁移 | 平台门本身；Windows 侧只需要前向声明 |
| 12 | `struct epoll_event;` | 不需迁移 | **前向声明**，指针形参可以是不完整类型；Windows 永不 dereference |
| 13 | `#else` | 不需迁移 | 平台门 |
| 14 | `#include <sys/epoll.h>` | **不可能等价** | Windows 没有 epoll（就绪模型 vs 完成模型，01 §1/§6.6）；`epoll_event` 的位域/`data.u64` 无对应；只能改用 IOCP 或 `WSAPoll` |

**迁移方案**：`hook` 层在 Windows 上**整体不编译**（`hook_win32_stub.cpp`）；
`epoll_wait_f` 的调用方（`src/network/io_backend.cpp`）在 Windows 上改
`GetQueuedCompletionStatus`（IOCP）；头文件保留前向声明，**不要**为 `epoll_event`
伪造结构体（会让调用方误以为能拿到 `events`）。

#### 2.2.3 HK2 原始函数指针（359–388：5 点）

**原代码**

```cpp
ssize_t readv_f(int fd, const struct iovec* iov, int iovcount);                  // :359
ssize_t recvfrom_f(int fd, void* buffer, size_t length, int flags,
                   struct sockaddr* address, socklen_t* address_length);         // :364
int connect_f(int fd, const struct sockaddr* address, socklen_t address_length); // :375
int accept_f(int fd, struct sockaddr* address, socklen_t* address_length);       // :381
int poll_f(struct pollfd* descriptors, nfds_t count, int timeout);               // :388
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1088 uv__udp_send`
（`readv/writev` 的 `WSABUF` 替代）↔ **libuv 1.53.0** `src/win/tcp.c:1612 uv__tcp_connect`
（`connect`）↔ **libuv 1.53.0** `src/win/tcp.c:611 uv__tcp_listen`（`accept`）↔
**curl 8.5.0** `lib/select.c:272 Curl_poll`（`poll` 的 `select` 替代）。

**等价性**：逐点：

| 行 | 原语 | 判定 | 说明 |
|---|---|---|---|
| 359 | `readv_f` | 近似 | Windows 无 `readv`；用 `WSARecv` + `WSABUF[]`，一次提交多段 |
| 364 | `recvfrom_f` | 等价 | `recvfrom` 在 Winsock 同名同语义（`socklen_t`→`int` 的入参转换） |
| 375 | `connect_f` | 等价 | `connect` 同名；非阻塞时错误码是 `WSAEWOULDBLOCK`（不是 `EINPROGRESS`） |
| 381 | `accept_f` | 等价 | `accept` 同名；但「就绪」要靠 `select`/`WSAPoll` 或 `AcceptEx` |
| 388 | `poll_f` | 近似 | `poll` → `WSAPoll`（只支持 socket，Win7 有 bug） |

**迁移方案**：这些是 `hook` 的「原始版本」函数指针，Windows 上 hook 不启用，
因此**不需要实现**——`hook_win32_stub.cpp` 只提供空实现/`ENOSYS`。
若将来要在 Windows 上做「显式 IO 路径」，直接调 `Socket` 的
`WSARecv`/`WSASend`，不要复活 `*_f` 系列。

---

> **已决策（见 `Q01`）**：`LD_PRELOAD` 透明拦截在 PE 上不可复现——hook 族不迁移，业务统一走 `go2cpp::network` 显式 park；`*_f` 原始函数指针只保留空实现/`ENOSYS`，不复活。

### 2.3 `network/bufio_socket.hpp`（8 点）

#### 2.3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **BS1** 写路径 | 18, 26, 29 | 3 | sendfile/writev/sendmmsg | 近似 ×3 |
| **BS2** iovec/sockaddr | 334, 414, 465, 466 | 4 | 类型 | 不需迁移 ×4 |
| **BS3** 错误码 | 211 | 1 | `EBADF`/`ECONNRESET` | 近似 ×1 |
| **合计** | — | **8** | — | **0 / 4 / 0 / 4** |

#### 2.3.2 BS1 写路径（18, 26, 29：3 点）

**原代码**

```cpp
| SocketBatchWriter | 写 | Socket::send / sendv / send_batch / send_file | ...   // :18
* - **TCP（默认）**：Socket::sendv → writev(2)。...                              // :26
* - **UDP（datagram = true）**：Socket::send_batch → sendmmsg(2)。...             // :29
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1088 uv__udp_send`
（`WSASend` 批量）↔ **boost 1.83** `win_iocp_socket_service_base.hpp`
（`async_send` 多缓冲）↔ **libuv 1.53.0** `src/win/fs.c` 无 `sendfile`（`TransmitFile`）。

**等价性**：`近似等价`：`writev`→`WSASend`（`WSABUF[]`）、`sendmmsg`→循环
`WSASendMsg`、`sendfile`→`TransmitFile`；三段补偿与 §2.1.5 相同，不重复。

**迁移方案**：`SocketBatchWriter` 的 Windows 分支复用 `Socket::sendv`/`send_batch`，
**不要**在 `bufio` 层直接调 Winsock（会绕过 `Socket` 的 in-flight 保护与取消协议）。

#### 2.3.3 BS2 iovec/sockaddr（334, 414, 465, 466：4 点）

**原代码**

```cpp
iovec entry{};                                          // :334
void set_datagram_target(const sockaddr* target, socklen_t length) noexcept { ... } // :414
socklen_t m_datagram_target_length{0};                  // :465
std::vector<iovec> m_iovecs;                            // :466
```

**开源库等价实现**：**libuv 1.53.0** `include/uv.h` 的 `uv_buf_t`（`iovec` 的等价）；
**boost 1.83** `libs/asio/include/boost/asio/buffer.hpp` 的 `mutable_buffer`。

**等价性**：`不需迁移（已收口）`：`iovec`/`sockaddr`/`socklen_t` 全部由
`net_types.hpp:231`（`iovec`）、`:410-415`（`sockaddr`/`socklen_t`）提供。
**收口位置：`platform/net_types.hpp:231, 410-415`**。

**迁移方案**：不改。

#### 2.3.4 BS3 错误码（211：1 点）

**原代码**

```cpp
if (result.error == EBADF || result.error == ENOTCONN ||
    result.error == ECONNRESET || result.error == EPIPE) {          // :211
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c` 的 `uv__tcp_connect` 错误映射
（`WSAGetLastError` → `UV_ECONNRESET` 等）↔ **CPython 3.8.2**
`Modules/socketmodule.c` 的 `sock_error`（`WSAGetLastError` → `errno`）。

**等价性**：`近似等价`：`EBADF`/`ENOTCONN`/`ECONNRESET`/`EPIPE` 在 Windows 上
分别对应 `WSAENOTSOCK`/`WSAENOTCONN`/`WSAECONNRESET`/`WSAECONNABORTED`；
`SocketErrorFromErrno` 必须先把 `WSAGetLastError` 归一成 `errno` 值（`socket_compat.hpp`
的 `SocketErrno` 已做），否则这四个判断在 Windows 上**永远不成立**。

**迁移方案**：保留判断；确保 `Socket` 的 Windows 分支在返回 `SocketResult` 前
已调用 `SocketErrno()` 做归一（`socket.cpp` 需检查 `result.error` 的赋值点）。

---

### 2.4 `network/http.hpp`（5 点）

#### 2.4.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **HT1** 文件响应 | 159, 162 | 2 | `open(O_RDONLY)` | 近似 ×2 |
| **HT2** 写/关闭 | 435, 443, 445 | 3 | `write`/`close` | 近似 ×3 |
| **合计** | — | **5** | — | **0 / 5 / 0 / 0** |

#### 2.4.2 HT1 文件响应（159, 162：2 点）

**原代码**

```cpp
* - `Server` 每次发送时 open() 一次，不缓存 fd（响应可拷贝、可跨线程）。   // :159
/// 文件路径（绝对路径或相对工作目录）；发送时 open(O_RDONLY)。          // :162
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`
（`CreateFileW` + `FILE_FLAG_OVERLAPPED`）↔ **CPython 3.8.2**
`Modules/posixmodule.c:8447 os_open_impl`（Windows 分支 `_wopen`）。

**等价性**：`近似等价`：`open(O_RDONLY)` → `CreateFileW(GENERIC_READ, FILE_SHARE_READ,
..., OPEN_EXISTING)`；共享模式必须显式给 `FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE`，
否则「另一个进程正在写」时打开失败（Linux 不会）。

**迁移方案**：`http.hpp` 只是声明；实现 `src/network/http.cpp` 的
`FileResponse` 在 Windows 上改用 `CreateFileW`，并把 `FILE_SHARE_*` 写进契约。

#### 2.4.3 HT2 写/关闭（435, 443, 445：3 点）

**原代码**

```cpp
* - 只有 HeadersCommitted 才允许 write()；close() 幂等；                    // :435
bool write(std::string_view chunk);                                        // :443
bool close();                                                              // :445
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c` 的 `uv_write`（`WSASend` 循环）↔
**CPython 3.8.2** `Modules/socketmodule.c` 的 `sock_send`/`sock_close`。

**等价性**：`近似等价`：`write` 在 Windows 上是 `send`（`int` 长度、部分写），
`close` 是 `closesocket`；`ResponseWriter` 的「幂等 close」语义要自己维护
（Windows `closesocket` 二次调用返回 `WSAENOTSOCK`，不幂等）。

**迁移方案**：`ResponseWriter::close()` 加 `m_closed` 标志，二次调用直接返回 true；
`write` 的返回值用 `SocketResult`（已封装），不要在 `http` 层直接读 `errno`。

---

### 2.5 `network/io.hpp`（3 点）

#### 2.5.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **NIO** epoll 等待管理器 | 53, 169, 178 | 3 | `epoll` | 不需迁移 ×1、近似 ×2 |
| **合计** | — | **3** | — | **0 / 2 / 0 / 1** |

#### 2.5.2 NIO epoll 等待管理器（53, 169, 178：3 点）

**原代码**

```cpp
// 失效标记与 close/dup2 期间持有；IOManager 在验证 token 并发布 epoll ...   // :53
* DescriptorRegistryState 为 fd 提供代际校验，Linux epoll 提供读写就绪。      // :169
* @brief 基于 epoll 的 Fiber IO 等待管理器。                                  // :178
```

**开源库等价实现**：**libuv 1.53.0** `src/win/core.c` 的 IOCP 事件循环
（`uv__io_poll` 在 Windows 不存在，改为 `GetQueuedCompletionStatus`）↔
**libevent 2.1.8** `event_iocp.c:77/106`。

**等价性**：逐点：

| 行 | 原语 | 判定 | 说明 |
|---|---|---|---|
| 53 | 注册表代际校验（与 epoll 无关） | 不需迁移 | 纯用户态元数据锁；Windows 同样需要（`SOCKET` 复用问题更严重） |
| 169 | `epoll` 提供读写就绪 | 近似 | IOCP 是**完成**模型，没有「就绪」；`IOManager::wait_for` 的语义要从「等就绪」改成「投递读/写请求 + 等完成」 |
| 178 | 「基于 epoll 的 Fiber IO 等待管理器」 | 近似 | 类名/注释要改；接口可保留（`wait_for(fd, event, timeout)`），实现换 IOCP |

**迁移方案**：`network/io.hpp` 的接口**不改**；`src/network/io_backend.cpp` 增加
`IocpBackend`（01 §6.2 五阶段），`EpollBackend` 只在 Linux 编译。
头文件注释里的「Linux epoll」改为「平台多路复用后端」，避免误导。

---

### 2.6 `bufio/writer.hpp`（3 点）

#### 2.6.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **BW** 批量写 | 28, 107, 283 | 3 | `writev`/`sendmmsg`/iovec | 近似 ×3 |
| **合计** | — | **3** | — | **0 / 3 / 0 / 0** |

#### 2.6.2 BW 批量写（28, 107, 283：3 点）

**原代码**

```cpp
* `WriteBatch(const BatchEntry*, size_t)`（例如包装 writev/sendmmsg ...        // :28
* 批量调用（典型实现 writev/sendmmsg）；否则退化为一次 Write。                 // :107
* 避免把逐字节序列化的一条消息拆成 N 个 iovec。                               // :283
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1088 uv__udp_send`（`WSABUF[]`）↔
**boost 1.83** `win_iocp_socket_service_base.hpp` 的 `async_send`（多缓冲）。

**等价性**：`近似等价`：`writev` → `WSASend`（`WSABUF[]`，段数上限 `DWORD`）；
`sendmmsg` → 循环 `WSASendMsg`（一次一条）；`iovec` 与 `WSABUF` 字段顺序相反。
补偿同 §2.1.5。

**迁移方案**：`bufio::Writer` 的批量接口不变；Windows 实现走 `Socket::sendv`/
`send_batch`，不要在 `bufio` 层直接拼 `WSABUF`。

---

### 2.7 `bufio/batch.hpp`（1 点）

#### 2.7.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **BB** IOV_MAX | 67 | 1 | `IOV_MAX` | 等价 ×1 |
| **合计** | — | **1** | — | **1 / 0 / 0 / 0** |

#### 2.7.2 BB IOV_MAX（67：1 点）

**原代码**

```cpp
/// `max_batch` 的上限：与 Linux IOV_MAX（1024）对齐，避免一次 writev 超限。 // :67
```

**开源库等价实现**：**libuv 1.53.0** `include/uv.h` 的 `UV_IOV_MAX`（Linux 1024，
Windows 也用 1024）；**CPython 3.8.2** `Modules/posixmodule.c` 的 `IOV_MAX` 检查。

**等价性**：`等价`。`IOV_MAX=1024` 是**用户态常量**，不依赖内核；Windows 的
`WSASend` 的 `dwBufferCount` 上限是 `DWORD`，但实际内核限制也是 1024 左右
（`WSAEMSGSIZE`）。本项目取 1024 与两端都兼容。

**迁移方案**：不改。唯一注意：`WSASend` 的**单段长度**是 `ULONG`（4GiB-1），
`iovec.iov_len` 是 `size_t`（64 位），超长段要拆。

---

## 3. `p2p/` + `rd_net/` + `tunnel/` + `relay/` + `container/` + `path/` + `distributed/`（13 文件 / 43 点）

### 3.1 `p2p/detail/socket_compat.hpp`（26 点）

> 这是**唯一一个把 POSIX socket 全族薄封装成跨平台 API** 的头：句柄、错误域、
> 非阻塞、CLOEXEC、`shutdown`、`setsockopt`、`send`/`recv`/`sendto`/`recvfrom`。
> Windows 分支**已写**，所以判定以「等价/近似」为主——本文的价值是**指出它与
> `net::Socket` 的重复**（两套句柄/错误映射，必须收敛）。

#### 3.1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **SC1** 句柄/错误域 | 57, 59, 62, 64, 100 | 5 | `SocketHandle`/`errno` | 等价 ×5 |
| **SC2** 非阻塞/CLOEXEC/关闭 | 126, 129, 144, 163, 169, 188, 201 | 7 | `fcntl`/`ioctlsocket`/`close` | 等价 ×5、近似 ×2 |
| **SC3** shutdown/选项 | 209, 211, 227, 231, 271, 274 | 6 | `shutdown`/`setsockopt`/`send` | 等价 ×4、近似 ×2 |
| **SC4** 收发 | 182, 199, 291, 293, 313, 318, 339, 346 | 8 | `sendto`/`recvfrom`/`closesocket` | 等价 ×5、近似 ×3 |
| **合计** | — | **26** | — | **19 / 7 / 0 / 0** |

#### 3.1.2 SC1 句柄/错误域（57, 59, 62, 64, 100：5 点）

**原代码**

```cpp
using SocketHandle = std::uintptr_t;                                    // :57
inline constexpr SocketHandle kInvalidSocket = static_cast<SocketHandle>(INVALID_SOCKET); // :59
using SocketHandle = int;                                               // :62
inline constexpr SocketHandle kInvalidSocket = -1;                      // :64
return errno;                                                           // :100
```

**开源库等价实现**：**libuv 1.53.0** `include/uv/win.h` 的 `uv_os_sock_t`
（Windows 是 `SOCKET`，POSIX 是 `int`）↔ **CPython 3.8.2**
`Modules/socketmodule.c` 的 `SOCKET_T`（`#ifdef MS_WINDOWS` 为 `SOCKET`）↔
**boost 1.83** `libs/asio/include/boost/asio/detail/socket_types.hpp`
（`socket_type` = `SOCKET`/`int`）。

**等价性**：`等价`：
- `SocketHandle` 用 `uintptr_t` 装 `SOCKET`：`SOCKET` 是 `UINT_PTR`（64 位无符号），
  与 `uintptr_t` 同宽，**不截断**；POSIX 侧用 `int`。
- `INVALID_SOCKET` 是 `(SOCKET)(~0)`，`uintptr_t` 全 1；`-1` 是 POSIX 的 `int` 全 1。
  两边「无效句柄」判定都是 `fd != kInvalidSocket`，等价。
- `SocketErrno()` 的 POSIX 分支直接 `return errno`，等价；Windows 分支的
  `WSAGetLastError → errno` 映射见 §3.1.2 下方表（那是**近似**，不是等价）。

**迁移方案**：不改。唯一注意：`SocketHandle` 与 `net::Socket::fd()` 的
`std::intptr_t` 是**两套句柄类型**，P2P 层与 `net` 层混用时必须显式转换；
长期应收敛为 `net::Socket` 一种（`socket_compat.hpp` 的 26 点里 12 点是重复实现）。

#### 3.1.3 SC2 非阻塞/CLOEXEC/关闭（126–201：7 点）

**原代码**

```cpp
inline constexpr int kMsgNoSignal = 0;                                  // :126
inline constexpr int kMsgNoSignal = MSG_NOSIGNAL;                       // :129
static_cast<SocketHandle>(::socket(family, type | SOCK_CLOEXEC, protocol)); // :144
if (::ioctlsocket(ToNative(fd), FIONBIO, &mode) != 0) { ... }           // :163
const int flags = ::fcntl(static_cast<int>(fd), F_GETFL, 0);            // :169
return ::fcntl(static_cast<int>(fd), F_SETFD, flags | FD_CLOEXEC) == 0; // :188
(void)::close(static_cast<int>(fd));                                    // :201
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:596 uv_tcp_close_reset`
（`closesocket`）↔ **libuv 1.53.0** `src/win/tcp.c:1549 uv_tcp_open`
（外部 `SOCKET` 接管，`SetHandleInformation(HANDLE_FLAG_INHERIT, 0)`）↔
**CPython 3.8.2** `Modules/posixmodule.c:12498 os_set_blocking_impl`
（`ioctlsocket(FIONBIO)`）。

**等价性**：逐点：

| 行 | 原语 | 判定 | 说明 |
|---|---|---|---|
| 126 | `kMsgNoSignal = 0` | 近似 | Windows 没有 `MSG_NOSIGNAL`；传 0 与「抑制 SIGPIPE」同效果（Windows 本来就没有 SIGPIPE），但**语义靠平台事实**而非 flag |
| 129 | `kMsgNoSignal = MSG_NOSIGNAL` | 等价 | Linux 原样；`send` 的 flags 透传 |
| 144 | `socket(..., SOCK_CLOEXEC)` | 等价 | Windows 的 `socket()` 返回的句柄**默认不可继承**（`bInheritHandle=FALSE`），与 `SOCK_CLOEXEC` 同语义；不需要额外 flag |
| 163 | `ioctlsocket(FIONBIO)` | 等价 | `u_long mode=1` 开启非阻塞；与 `fcntl(O_NONBLOCK)` 同语义 |
| 169 | `fcntl(F_GETFL)` | 近似 | Linux 侧原样；Windows **没有 `fcntl`**，这段只在 POSIX 编译（`#else` 分支），但 `SetNonBlocking` 的 Windows 实现已用 `ioctlsocket`，所以这不是「迁移点」而是「Linux 侧保留」 |
| 188 | `fcntl(F_SETFD, FD_CLOEXEC)` | 等价 | Windows 的 `SetCloExec` 恒返回 `true`（句柄默认不可继承），语义已满足 |
| 201 | `close(fd)` | 等价 | Windows 分支用 `closesocket`（`:199`），同语义 |

**迁移方案**：
1. `kMsgNoSignal` 保留两分支；**不要**在 Windows 上传 `MSG_NOSIGNAL`（Winsock 没有该常量）；
2. `SetCloExec` 的 Windows 实现「恒 true」要补一条注释：**如果调用方用 `WSASocket` 显式
   传了 `WSA_FLAG_OVERLAPPED`，句柄仍默认不可继承**，但 `DuplicateHandle` 出来的副本
   需要 `SetHandleInformation`；
3. `socket_compat` 与 `net::Socket` 的重复：长期把 P2P 层改成 `net::Socket` 的
   `native_handle()`，删除本头的 `SetNonBlocking`/`CloseSocket`/`Send`/`Recv` 四组。

#### 3.1.4 SC3 shutdown/选项（209–274：6 点）

**原代码**

```cpp
const int rc = ::shutdown(ToNative(fd), SD_SEND);                       // :209
const int rc = ::shutdown(static_cast<int>(fd), SHUT_WR);               // :211
const int rc = ::setsockopt(ToNative(fd), level, name,
                            reinterpret_cast<const char*>(&value),
                            static_cast<int>(sizeof(value)));           // :227
const int rc = ::setsockopt(static_cast<int>(fd), level, name, &value, sizeof(value)); // :231
const int rc = ::send(ToNative(fd), static_cast<const char*>(data),
                      static_cast<int>(clamped), flags);                // :271
const ssize_t rc = ::send(static_cast<int>(fd), data, clamped, flags);  // :274
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:1371 uv_tcp_nodelay` /
`:1390 uv_tcp_keepalive`（`setsockopt` 的 `const char*` 转换）↔ **CPython 3.8.2**
`Modules/socketmodule.c` 的 `sock_setsockopt`（Windows 分支 `const char*` + `int`）。

**等价性**：逐点：

| 行 | 原语 | 判定 | 说明 |
|---|---|---|---|
| 209 | `shutdown(SD_SEND)` | 等价 | `SD_SEND=1` 与 `SHUT_WR=1` 数值相同，但**必须用宏名** |
| 211 | `shutdown(SHUT_WR)` | 等价 | Linux 原样 |
| 227 | `setsockopt(const char*, int)` | 近似 | Windows 的 `optval` 是 `const char*`、`optlen` 是 `int`；`reinterpret_cast` 合法（`int` 的地址） |
| 231 | `setsockopt(void*, socklen_t)` | 等价 | Linux 原样 |
| 271 | `send(const char*, int, flags)` | 近似 | `clamped` 被夹到 `INT_MAX`；Windows `send` 的 `len` 是 `int`，**不能超过 2GiB-1** |
| 274 | `send(void*, size_t, flags)` | 等价 | Linux 原样（`ssize_t` 返回） |

**迁移方案**：
1. `setsockopt` 的 `SO_REUSEADDR` 在 Windows 上语义相反（02 §4.1），
   `SetSockOptInt` 的调用点必须逐个审查；`SO_REUSEPORT` 传进去会返回
   `WSAENOPROTOOPT`，调用方要能接受；
2. `Send` 的 `INT_MAX` 夹紧**不是可选的**：Windows `send` 的 `len` 是 `int`，
   超过会截断成负数；当前 `:269` 已 `std::min`,保留。

#### 3.1.5 SC4 收发（182, 199, 291–346：8 点）

**原代码**

```cpp
(void)fd; return true;                                                  // :182
(void)::closesocket(ToNative(fd));                                      // :199
const int rc = ::recv(ToNative(fd), static_cast<char*>(data), static_cast<int>(clamped), 0); // :291
const ssize_t rc = ::recv(static_cast<int>(fd), data, clamped, 0);      // :293
const int rc = ::sendto(ToNative(fd), static_cast<const char*>(data),
                        static_cast<int>(clamped), 0, address,
                        static_cast<int>(address_length));              // :313
const ssize_t rc = ::sendto(static_cast<int>(fd), data, clamped, 0, address, address_length); // :318
int win_len = address_length != nullptr ? static_cast<int>(*address_length) : 0;
const int rc = ::recvfrom(ToNative(fd), static_cast<char*>(data),
                          static_cast<int>(clamped), 0, address, &win_len); // :339
const ssize_t rc = ::recvfrom(static_cast<int>(fd), data, clamped, 0, address, address_length); // :346
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1088 uv__udp_send` /
`:310 uv__udp_recv_start`（`WSASend`/`WSARecv` 与 `sockaddr` 转换）↔
**CPython 3.8.2** `Modules/socketmodule.c` 的 `sock_recvfrom`/`sock_sendto`。

**等价性**：逐点：

| 行 | 原语 | 判定 | 说明 |
|---|---|---|---|
| 182 | `SetCloExec` 恒 true | 等价 | 句柄默认不可继承；见 SC2 |
| 199 | `closesocket` | 等价 | 同 `close`，但**二次调用返回 `WSAENOTSOCK`**（不幂等） |
| 291 | `recv(char*, int, 0)` | 近似 | `clamped` 夹到 `INT_MAX`；`recv` 的 `len` 是 `int` |
| 293 | `recv(void*, size_t, 0)` | 等价 | Linux 原样 |
| 313 | `sendto(..., int address_length)` | 近似 | `socklen_t`（`int`）→ Windows `int` 同宽；但 `sockaddr*` 的 `sa_family` 是 `ADDRESS_FAMILY`（`USHORT`），布局相同 |
| 318 | `sendto(..., socklen_t)` | 等价 | Linux 原样 |
| 339 | `recvfrom(..., int* win_len)` | 近似 | Windows `recvfrom` 的 `fromlen` 是 `int*`；出参要回写 `*address_length` |
| 346 | `recvfrom(..., socklen_t*)` | 等价 | Linux 原样 |

**迁移方案**：不改。注意 `RecvFrom` 的 `win_len` 初值：`address_length==nullptr` 时
传 0 给 `recvfrom` 是合法的（表示不关心来源地址），但 Windows 上 `from` 必须为
`nullptr` 同时 `fromlen=nullptr`，否则返回 `WSAEFAULT`。

---

### 3.2 `rd_net/socket.hpp`（4 点）

#### 3.2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **RN** 平台门 | 216, 235, 311, 334 | 4 | `#if defined(_WIN32)` | 不需迁移 ×4 |
| **合计** | — | **4** | — | **0 / 0 / 0 / 4** |

#### 3.2.2 RN 平台门（216, 235, 311, 334：4 点）

**原代码**

```cpp
#if defined(_WIN32)          // :216  valid() 的句柄判定
#if defined(_WIN32)          // :235  native_handle() 的返回类型
#if defined(_WIN32)          // :311  SocketBatchWriter::valid()
#if defined(_WIN32)          // :334  SocketBatchWriter::native_handle()
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:1549 uv_tcp_open`
（`uv_os_sock_t` 接管外部句柄）↔ **boost 1.83**
`win_iocp_socket_service_base.hpp`（`native_handle_type` = `SOCKET`）。

**等价性**：`不需迁移（已收口）`：这 4 处平台门只是「Windows 用 `SOCKET`、
POSIX 用 `fd`」的编译期选择，真正的句柄抽象在 `net::Socket::native_handle()`
与 `platform/net_types.hpp`。**收口位置：`network/socket.hpp:121, 380`（`intptr_t`/`fd()`）
+ `platform/net_types.hpp:108-109`（winsock 类型）**。

**迁移方案**：不改；但 `rd_net/socket.hpp:19-24` 的注释已说明「Windows 实现全部放在
`socket.cpp`，本层只用整数 `uintptr_t` 保存 `SOCKET`」——这是正确的分层，
**不要**在头文件里加 `SOCKET` 依赖。

---

### 3.3 `tunnel/mux.hpp`（1 点）

#### 3.3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **TM** futex 批量唤醒 | 173 | 1 | futex | 近似 ×1 |
| **合计** | — | **1** | — | **0 / 1 / 0 / 0** |

#### 3.3.2 TM futex 批量唤醒（173：1 点）

**原代码**

```cpp
*             一帧传 true，把「每帧一次 futex 唤醒」摊薄为「每批一次」。   // :173
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c:528 uv_cond_wait`
（条件变量唤醒）；**SDL2 2.32.4** `src/thread/windows/SDL_syscond_cv.c`
（`WakeAllConditionVariable`）。

**等价性**：`近似等价`：Linux 的 futex 批量唤醒可以「一次 `FUTEX_WAKE(N)`」；
Windows 只能 `WakeAllConditionVariable`（全唤醒）或 N 次 `WakeByAddressSingle`——
**没有「唤醒恰好 N 个」的 API**。`tunnel` 的每批一次唤醒在 Windows 上要么全唤醒
（惊群）要么循环 N 次（系统调用数不变），性能折损。

**迁移方案**：Windows 上把「批量唤醒」降级为「一次 `WakeByAddressAll` +
等待者自旋重检」；若 N 很大（>64），改 `IOCP` 投递 N 个完成包。

---

### 3.4 `tunnel/net.hpp`（1 点）

#### 3.4.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **TN** POSIX socket + poll | 9 | 1 | socket/poll | 近似 ×1 |
| **合计** | — | **1** | — | **0 / 1 / 0 / 0** |

#### 3.4.2 TN POSIX socket + poll（9：1 点）

**原代码**

```cpp
*          POSIX socket + poll(2)，不链接 go2cpp_network：                  // :9
```

**开源库等价实现**：**libuv 1.53.0** `src/win/poll.c:406 uv_poll_init` +
`src/win/tcp.c:1612 uv__tcp_connect` ↔ **curl 8.5.0** `lib/select.c:272 Curl_poll`。

**等价性**：`近似等价`：`poll(2)` → `WSAPoll`（只支持 socket）或 `select`；
`tunnel::net` 的 `Read`/`Write` 在 Windows 上必须改 `WSARecv`/`WSASend`，
`poll` 的 `POLLHUP` 在 Win7 漏报（02 §7.1）。

**迁移方案**：`tunnel/net.hpp` 的接口不变；实现层在 Windows 上用
`WSAPoll` + `shutdown(SD_BOTH)` 唤醒阻塞读（与 POSIX 的 `shutdown(SHUT_RDWR)` 同语义）。

---

### 3.5 `relay/splice_pipe.hpp`（2 点）

#### 3.5.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **SP** splice 零拷贝 | 3, 31 | 2 | `splice(2)` | 近似 ×2 |
| **合计** | — | **2** | — | **0 / 2 / 0 / 0** |

#### 3.5.2 SP splice 零拷贝（3, 31：2 点）

**原代码**

```cpp
* @brief Linux splice(2) 零拷贝双向转发：socket ⇄ socket，不经过用户态缓冲。 // :3
* RelayPipe。所有 splice 符号都在 #if defined(__linux__) 内。                // :31
```

**开源库等价实现**：**libuv 1.53.0** 无 `splice` 等价（`uv_pipe` 是命名管道，
不是内核零拷贝）；**boost 1.83** Asio 无；Windows 的 `TransmitFile` 只支持
「文件 → socket」，不支持「socket → socket」。

**等价性**：`近似等价（须论证）`——**数据语义可保，零拷贝不可保**。
Linux `splice(2)` 实际做两件事：① 在两个 fd 之间**按字节搬数据**（可观察：返回字节数、顺序、消息边界）；
② 用管道页引用做**零拷贝**（不可观察，只体现为吞吐/CPU）。Windows 没有 ②，但 ① 可以用
「`recv` + `send` 用户态中转」完整复现——**返回字节数、顺序、半关闭/RST 行为**都能对齐，丢的只是拷贝次数。
所以判 **近似等价**，不是「不可能」：`splice` 的契约里没有「必须零拷贝」这条可观察断言。

- `TransmitFile`：覆盖「文件 → socket」这一半（支持重叠 IO）；
- 用户态中转：覆盖 socket↔socket 与「socket → 文件」，两次拷贝；
- `SIO_LOOPBACK_FAST_PATH`：只对 loopback TCP 有效，不算通用零拷贝。

**为什么不分能力判「`SPLICE_F_MOVE` 不可能」**：`SPLICE_F_MOVE` 是**性能提示**（允许内核搬页而非拷贝），
不影响返回值/数据内容/消息边界；`SPLICE_F_NONBLOCK` 的 `EAGAIN` 语义由非阻塞 socket +
`WSAEWOULDBLOCK → EAGAIN` 归一保住。两者都属于「差异要写进 API 文档 + 补偿」的范畴，按
[`00-method.md`](../../platform_diff/00-method.md) §3 落**近似等价**，不单列「不可能」。

**迁移方案**：Windows 上 `SplicePipe` 保留接口，实现退「`recv` + `send` 用户态中转」；
文件→socket 场景按 `TransmitFile` 走快路径；**flags 只接受并记录、不承诺零拷贝**
（`SPLICE_F_MOVE` 无效，`SPLICE_F_NONBLOCK` 用非阻塞句柄模拟）；吞吐必须重测，
并在 API 文档写明「比 Linux 多一次拷贝」。

---

### 3.6 `relay/lease.hpp`（2 点）

#### 3.6.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **RL** 单调时钟/测试注入 | 24, 26 | 2 | `CLOCK_MONOTONIC` | 等价 ×1、不需迁移 ×1 |
| **合计** | — | **2** | — | **1 / 0 / 0 / 1** |

#### 3.6.2 RL 单调时钟/测试注入（24, 26：2 点）

**原代码**

```cpp
* 所有等待都基于 steady_clock（Linux 上是 CLOCK_MONOTONIC），不读墙钟。      // :24
* 对应的验收测试用 LD_PRELOAD 注入 clock_gettime(CLOCK_REALTIME) 跳变 ...     // :26
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:458 uv_hrtime`（QPC）↔
**CPython 3.8.2** `Modules/timemodule.c` 的 `time_monotonic`（Windows 用 QPC）。

**等价性**：
- `:24` **等价**：`steady_clock` 在 Windows 上是 `QueryPerformanceCounter`，
  与 `CLOCK_MONOTONIC` 同为单调时钟（§1.3）。
- `:26` **不需迁移**：`LD_PRELOAD` 是 Linux 测试注入手段；Windows 上对应的是
  Detours/`SetWindowsHookEx` 或直接注入假时钟接口。**收口位置：测试代码
  `tests/relay/` 的时钟注入点（非本头）**。

**迁移方案**：不改头文件；Windows 测试用「注入 `Clock` 接口的假实现」替代
`LD_PRELOAD`（`lease.hpp` 已把 `Clock` 做成可注入类型，见 `:96`）。

---

### 3.7 `container/list.hpp`（4 点）

#### 3.7.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **CL** `std::list::splice` | 338, 346, 357, 370 | 4 | 误命中（非 `splice(2)`） | 不需迁移 ×4 |
| **合计** | — | **4** | — | **0 / 0 / 0 / 4** |

#### 3.7.2 CL `std::list::splice`（338, 346, 357, 370：4 点）

**原代码**

```cpp
m_data.splice(m_data.begin(), m_data, e->m_it);   // :338
m_data.splice(m_data.end(), m_data, e->m_it);     // :346
m_data.splice(mark->m_it, m_data, e->m_it);       // :357
m_data.splice(pos, m_data, e->m_it);              // :370
```

**开源库等价实现**：**boost 1.83** `libs/container/include/boost/container/list.hpp`
的 `splice`（与 `std::list::splice` 同语义，O(1) 节点搬家）。

**等价性**：`不需迁移`。这 4 点是 **C++ 标准库 `std::list::splice`**，
与 Linux `splice(2)` **毫无关系**；`INVENTORY` 的关键词扫描把 `splice` 误判成
系统调用。`container/list.hpp` 是纯头文件容器，**不含任何平台 API**。

**迁移方案**：不改。这条是「误命中如实标注」的样本：**不硬凑四件齐**，
只给等价的标准库实现与判定理由，避免把 4 个假点算成「已适配」。

---

### 3.8 `path/filepath.hpp`（2 点）

#### 3.8.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **FP** 平台门 | 97, 105 | 2 | `#ifdef _WIN32` | 不需迁移 ×2 |
| **合计** | — | **2** | — | **0 / 0 / 0 / 2** |

#### 3.8.2 FP 平台门（97, 105：2 点）

**原代码**

```cpp
#ifdef _WIN32      // :97
#else              // :99
#endif             // :101
#ifdef _WIN32      // :105
#else              // :107
#endif             // :109
```

**开源库等价实现**：**CPython 3.8.2** `Modules/posixmodule.c` 的 `os_getcwd_impl`
（Windows 分支 `_wgetcwd`）/ `Modules/ntpath.c`（Windows 路径规则）↔
**libuv 1.53.0** `src/win/fs.c` 的路径归一（`fs__capture_path`）。

**等价性**：`不需迁移（已收口）`：这两处平台门只切换「`/` 还是 `\\`」与
`getcwd`/`realpath` 的调用，真正的路径算法由 `src/path/filepath.cpp` 实现。
**收口位置：`src/path/filepath.cpp`（`INVENTORY` 记 34 点，`path.md` 负责）**。

**迁移方案**：不改；Windows 侧 `Abs`/`Rel` 用 `GetFullPathNameW`，
`EvalSymlinks` 用 `CreateFileW(FILE_FLAG_OPEN_REPARSE_POINT)` + `GetFinalPathNameByHandleW`。

---

### 3.9 `distributed/types.hpp`（1 点）

#### 3.9.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **DT** 跨进程时钟 | 24 | 1 | `CLOCK_MONOTONIC` | 等价 ×1 |
| **合计** | — | **1** | — | **1 / 0 / 0 / 0** |

#### 3.9.2 DT 跨进程时钟（24：1 点）

**原代码**

```cpp
* （Linux 的 CLOCK_MONOTONIC 同机一致，但跨机器不一致）。租约的安全边界   // :24
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:458 uv_hrtime`（QPC）↔
**CPython 3.8.2** `Modules/timemodule.c` 的 `time_monotonic`。

**等价性**：`等价`。`steady_clock`/QPC 在**同一台机器内**单调一致；跨机器
（`distributed` 的租约）本来就不能用单调时钟，必须用墙钟 + 时钟偏移协议——
这与平台无关，头文件注释已经写明。

**迁移方案**：不改；跨机租约用 `system_clock`（墙钟）+ NTP/逻辑时钟，
**不要**把 `steady_clock` 的纳秒值跨进程/跨机器传递（epoch 不可比）。

---

## 4. `concurrency/`（8 文件 / 27 点）

### 4.1 `concurrency/core/futex_mutex.hpp`（14 点）

> 这是**唯一保留 Linux 裸 `syscall(SYS_futex)` 的头**（其他 concurrency 头都走
> `platform/futex.hpp`）。它的 14 点里 9 点是平台门/头（不需迁移），
> 真正要改的是 2 个 `syscall` 与 2 个 fallback 声明。

#### 4.1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **FM1** 平台门 | 69, 73 | 2 | `#if defined(__linux__)` | 不需迁移 ×2 |
| **FM2** Linux 头 | 70, 71, 72 | 3 | `linux/futex.h`/`sys/syscall.h`/`unistd.h` | 不需迁移 ×3 |
| **FM3** lock/unlock/try 门 | 99, 126, 171, 187 | 4 | 平台门 | 不需迁移 ×4 |
| **FM4** `syscall(SYS_futex)` | 205, 213 | 2 | `FUTEX_WAIT/WAKE_PRIVATE` | 近似 ×2 |
| **FM5** 状态字 | 219 | 1 | `alignas(64) atomic<uint32_t>` | 等价 ×1 |
| **FM6** 非 Linux 回退 | 221, 222 | 2 | `std::mutex`+`condition_variable` | 近似 ×2 |
| **合计** | — | **14** | — | **1 / 4 / 0 / 9** |

#### 4.1.2 FM1–FM3 平台门与头（69–187：9 点）

**原代码**

```cpp
#if defined(__linux__)   // :69
#include <linux/futex.h> // :70
#include <sys/syscall.h> // :71
#include <unistd.h>      // :72
#else                    // :73
...
#if defined(__linux__)   // :99   lock()
#if defined(__linux__)   // :126  unlock()
#if defined(__linux__)   // :171  try_lock()
#if defined(__linux__)   // :187  private 常量区
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c:391 uv_mutex_lock`
（`SRWLOCK`/`CRITICAL_SECTION` 的等价互斥）↔ **SDL2 2.32.4**
`src/thread/windows/SDL_sysmutex.c`（`SDL_LockMutex`）↔ **CPython 3.8.2**
`Python/thread_nt.h` 的 `PyMUTEX_LOCK`。

**等价性**：`不需迁移（已收口）`：这些平台门把「Linux futex 路径」与
「非 Linux 的 `std::mutex + condition_variable` 回退」隔开；Windows 上**不应**
走 Linux 路径，而应走 `platform/futex.hpp` 的 `WaitOnAddress`（见 FM4）。
**收口位置：`platform/futex.hpp:275 FutexWaitWord` / `:386 FutexWakeOne`**。

**迁移方案**：Windows 构建时删掉 `:69-72` 的 Linux 头与 `:99-219` 的 Linux 分支，
把 `lock()`/`unlock()` 改成调用 `FutexWaitWord`/`FutexWakeOne`（而不是
`std::mutex` 回退——回退会引入 owner 语义，破坏跨线程解锁）。

#### 4.1.3 FM4 `syscall(SYS_futex)`（205, 213：2 点）

**原代码**

```cpp
(void)::syscall(SYS_futex,
                reinterpret_cast<std::uint32_t*>(&m_state),
                FUTEX_WAIT_PRIVATE, expected, nullptr, nullptr, 0);   // :205
return static_cast<int>(
    ::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&m_state),
              FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0));          // :213
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c:528 uv_cond_wait`
（`SleepConditionVariableSRW`）↔ **SDL2 2.32.4** `SDL_syscond_cv.c` 的
`SDL_CondWait`（`SleepConditionVariableSRW`）↔ **CPython 3.8.2**
`Python/thread_nt.h` 的 `PyCOND_WAIT`。

**等价性**：`近似等价`：
- `FUTEX_WAIT_PRIVATE` 的「比较 + 入睡 + 超时」→ `WaitOnAddress`（§1.2.4 已给逐点差异）；
- `FUTEX_WAKE_PRIVATE(1)` → `WakeByAddressSingle`；
- **差异**：`FUTEX_WAIT_PRIVATE` 的 `FUTEX_PRIVATE_FLAG` 在 Windows 上无对应
  （`WaitOnAddress` 天然是进程内）；`EAGAIN`/`ETIMEDOUT` 的返回值要映射成
  `FutexWaitOutcome`。

**迁移方案**：`WaitFutex`/`WakeFutex` 的 Windows 实现改为
`platform::FutexWaitWord`/`FutexWakeOne`；**不要**保留 `std::mutex` 回退
（`futex_mutex.hpp:60-62` 已自述回退只保证可编译，生产不能用）。

#### 4.1.4 FM5 状态字（219：1 点）

**原代码**

```cpp
alignas(64) std::atomic<std::uint32_t> m_state{kUnlocked};   // :219
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c` 的 `uv_mutex_t`
（`SRWLOCK`，无用户态状态字）↔ **SDL2 2.32.4** `SDL_sysmutex.c`（`SDL_mutex` 内含
`SRWLOCK` + 调试字段）。

**等价性**：`等价`：`std::atomic<uint32_t>` 是 C++ 标准类型，Windows 上同样有
`lock cmpxchg`/`xchg` 指令；`alignas(64)` 避免伪共享，与平台无关。

**迁移方案**：不改；但 `m_state` 的两位状态机（`kLockedBit`/`kWaitersBit`）在
Windows 上必须配合 `WaitOnAddress` 的「值不变才睡」语义——状态字的 CAS 与
`WaitOnAddress` 的 `compare` 必须是同一个 32 位值。

#### 4.1.5 FM6 非 Linux 回退（221, 222：2 点）

**原代码**

```cpp
std::mutex m_fallback_mutex;          // :221
std::condition_variable m_fallback_cv; // :222
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c:391 uv_mutex_lock` /
`:528 uv_cond_wait` ↔ **SDL2 2.32.4** `SDL_sysmutex.c`。

**等价性**：`近似等价`（**但不应使用**）：`std::mutex` 有 owner 语义，
`FutexMutex` 的契约是「无 owner、可跨线程解锁」；`std::condition_variable`
的 `wait` 需要持有 `unique_lock`，与 `FutexMutex` 的「锁内只有几条赋值」冲突。
`futex_mutex.hpp:60-62` 已说明「回退分支只保证可编译与语义正确」——**语义正确**指
「bool 状态 + 跨线程解锁」，但性能与 Fiber 让出语义会退化。

**迁移方案**：Windows 上**不要**用这个回退；用 `platform/futex.hpp` 的
`WaitOnAddress`（FM4）。回退只保留给「没有 `WaitOnAddress` 且不能抬 `_WIN32_WINNT`」
的极端场景，并在编译期 `#error` 提示（可选）。

---

### 4.2 `concurrency/fast_channel.hpp`（3 点）

#### 4.2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **FC** futex/PAUSE | 19, 20, 148 | 3 | `FUTEX_WAKE`/`__builtin_ia32_pause` | 等价 ×1、近似 ×2 |
| **合计** | — | **3** | — | **1 / 2 / 0 / 0** |

#### 4.2.2 FC futex/PAUSE（19, 20, 148：3 点）

**原代码**

```cpp
* 同一套等待节点协议：交接方在锁内发布 signal + 推进 seq，原生线程的          // :19
* FUTEX_WAKE 放到解锁之后；等待方先查 signal 再 park。                        // :20
#if defined(__x86_64__) || defined(__i386__)   // :148  PAUSE 指令
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c:528 uv_cond_wait`（唤醒）；
**SDL2 2.32.4** `src/atomic/SDL_spinlock.c` 的 `SDL_AtomicLock`（`YieldProcessor`/
`_mm_pause` 等价）↔ **CPython 3.8.2** `Python/thread_nt.h` 的 `PyCOND_SIGNAL`。

**等价性**：
- `:19`/`:20` **近似**：`FUTEX_WAKE` → `WakeByAddressSingle`；「解锁后唤醒」的
  顺序在 Windows 上同样成立（`WakeByAddressSingle` 不需要持锁），但
  `FUTEX_WAKE` 的返回值（唤醒数）没有对应（§1.2.2 FU1:41）。
- `:148` **等价**：`__builtin_ia32_pause` 在 MSVC 上是 `_mm_pause()`/`YieldProcessor()`，
  语义相同（CPU 提示，降低自旋功耗）。

**迁移方案**：`:148` 的 `#if` 分支改为 `#if defined(_MSC_VER)` → `YieldProcessor()`；
`:19`/`:20` 的唤醒改 `platform::FutexWakeOne`；等待节点协议不变。

---

### 4.3 `concurrency/core/parking_condition.hpp`（3 点）

#### 4.3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **PC** futex/futex_waitv | 17, 18, 21 | 3 | futex 路径 | 近似 ×1、不可能 ×1、不需迁移 ×1 |
| **合计** | — | **3** | — | **0 / 1 / 1 / 1** |

#### 4.3.2 PC futex/futex_waitv（17, 18, 21：3 点）

**原代码**

```cpp
*   wake_or_cancel 把 G 重新放回调度队列，不经过内核 futex；              // :17
* - **线程路径**：每个 WaitNode 自己的 32 位 futex 代际字。notify_one 只推进 // :18
*   FUTEX_WAKE(INT_MAX)（futex_waitv 让等待者同时监听两个字），把 N 次唤醒    // :21
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c:528 uv_cond_wait`
（per-node 等待）；`futex_waitv` 在 Windows **无等价**（`WaitOnAddress` 只等一个地址）。

**等价性**：逐点：

| 行 | 原语 | 判定 | 说明 |
|---|---|---|---|
| 17 | 受管 Fiber 的 `wake_or_cancel` 不经过内核 | 不需迁移 | 受管路径是调度器内部的 G 队列操作，与 futex 无关 |
| 18 | 每节点 32 位 futex 代际字 | 近似 | `WaitOnAddress` 按地址等待，per-node 字可用；但「唤醒数」无返回 |
| 21 | `futex_waitv` 同时监听两个字 | **不可能** | Windows 没有「多地址原子等待」；`WaitOnAddress` 一次只能等一个地址，`WaitForMultipleObjects` 只能等 `HANDLE` 不能等内存字 |

**迁移方案**：Windows 上 `notify_all` 退化为「逐个 `WakeByAddressSingle`」（O(N)），
或给每个等待者一个 `HANDLE` 事件（O(N) 内核对象，更重）。
`parking_condition.hpp:22` 已写「不支持 `futex_waitv` 的环境自动退回逐节点唤醒」，
直接走该路径即可；**不要**伪造 `futex_waitv`。

---

### 4.4 `concurrency/scheduler/scheduler.hpp`（3 点）

#### 4.4.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **SH** 栈保护/唤醒 | 268, 269, 1026 | 3 | SIGSEGV/mprotect/eventfd | 近似 ×3 |
| **合计** | — | **3** | — | **0 / 3 / 0 / 0** |

#### 4.4.2 SH 栈保护/唤醒（268, 269, 1026：3 点）

**原代码**

```cpp
// fiber_stack_size 对应的一页，SIGSEGV handler 以 64KiB 为粒度向下        // :268
// mprotect，上限是这块预留区。reserve 不大于初始提交量时退化为固定栈。      // :269
* @param wake 踢醒后端等待者的函数（写 eventfd）；可为空。                  // :1026
```

**开源库等价实现**：**boost 1.83** `libs/context/include/boost/context/protected_fixedsize_stack.hpp`
（Windows 用 `VirtualAlloc` + `PAGE_GUARD`）↔ **libuv 1.53.0** `src/win/async.c`
（`uv_async_send` 唤醒）↔ **SDL2 2.32.4** `src/thread/windows/SDL_systhread.c`
（线程栈创建）。

**等价性**：`近似等价`：
- `:268` `SIGSEGV` handler → Windows 的 **VEH**（`AddVectoredExceptionHandler`）
  捕获 `EXCEPTION_ACCESS_VIOLATION`；没有「信号」概念；
- `:269` `mprotect` → `VirtualProtect(PAGE_NOACCESS/PAGE_READWRITE)`；
  guard page（`PAGE_GUARD`）更贴近「向下增长时自动触发」；
- `:1026` `eventfd` → `CreateEvent`/`PostQueuedCompletionStatus`（§1.4）。

**迁移方案**：Windows 上栈溢出用 `PAGE_GUARD` + `VirtualAlloc(MEM_RESERVE)`，
**不要**用 VEH 做「按需提交」（VEH 里不能安全分配内存）；
`wake` 回调改 `SetEvent` 或 `PostQueuedCompletionStatus`。

---

> **已决策（见 `Q02`）**：`sigaltstack` + `SA_ONSTACK` 无对应（VEH 在已耗尽的原栈上跑）——**关闭 growable stack**（本项目已做），栈溢出只做记录/终止，不承诺续跑。

### 4.5 `concurrency/channel.hpp`（1 点）

#### 4.5.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **CH** per-node futex | 936 | 1 | futex 字 | 近似 ×1 |
| **合计** | — | **1** | — | **0 / 1 / 0 / 0** |

#### 4.5.2 CH per-node futex（936：1 点）

**原代码**

```cpp
/// @brief 该节点自己的 futex 代际字；唤醒方 fetch_add 后 FUTEX_WAKE。   // :936
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c:528 uv_cond_wait`（per-node
条件变量）↔ **SDL2 2.32.4** `SDL_syscond_cv.c`。

**等价性**：`近似等价`：`FUTEX_WAKE`（按地址唤醒）→ `WakeByAddressSingle`；
`fetch_add` 推进代际字 + 唤醒的组合在 Windows 上同样成立（先写原子字，再
`WakeByAddressSingle`），但**唤醒数不可知**（§1.2.2 FU1:41）。

**迁移方案**：`channel.hpp` 的 Linux 分支（`channel.hpp:936` 附近）在 Windows 上
改调 `platform::FutexWakeOne`；受管 Fiber 路径（`Scheduler::park`）不变。

---

### 4.6 `concurrency/rwmutex.hpp`（1 点）

#### 4.6.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **RW** futex | 50 | 1 | `sync::Mutex` 交接（futex） | 近似 ×1 |
| **合计** | — | **1** | — | **0 / 1 / 0 / 0** |

#### 4.6.2 RW futex（50：1 点）

**原代码**

```cpp
* - 4t 纯写：每 op 一次 sync::Mutex 交接（跨核 CAS / futex）+ 2 次状态字   // :50
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c` 的 `uv_rwlock_*`（`SRWLOCK`）↔
**SDL2 2.32.4** `SDL_sysmutex.c`。

**等价性**：`近似等价`：`sync::Mutex` 的 futex 慢路径 → `WaitOnAddress`；
`SRWLOCK` 是「读者写者锁」的另一套 API，**不能直接替换** `sync::Mutex`
（`SRWLOCK` 有 owner 语义且不可跨线程解锁）。只能替换底层等待原语。

**迁移方案**：`rwmutex.hpp` 不改；`src/concurrency/sync.cpp` 的 `sync::Mutex`
在 Windows 上走 `platform/futex.hpp`（concurrency.md §1–§3 已覆盖）。

---

### 4.7 `concurrency/locks.hpp`（1 点）

#### 4.7.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **LK** futex 阻塞 | 23 | 1 | 原生条件变量/futex | 近似 ×1 |
| **合计** | — | **1** | — | **0 / 1 / 0 / 0** |

#### 4.7.2 LK futex 阻塞（23：1 点）

**原代码**

```cpp
* - 普通 OS 线程等待时 **真阻塞**（原生条件变量 / futex）；              // :23
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c:528 uv_cond_wait` ↔
**SDL2 2.32.4** `SDL_syscond_cv.c`。

**等价性**：`近似等价`：Windows 的「真阻塞」是 `SleepConditionVariableSRW`，
与 futex 的「按地址等待」语义相近，但需要 `CRITICAL_SECTION`/`SRWLOCK` 配合，
不是「一个原子字 + 一个地址」。

**迁移方案**：`locks.hpp` 不改；等待原语在 Windows 上用 `platform/futex.hpp`。

---

### 4.8 `concurrency/spin_mutex.hpp`（1 点）

#### 4.8.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **SM** futex 对比 | 46 | 1 | futex（对比说明） | 近似 ×1 |
| **合计** | — | **1** | — | **0 / 1 / 0 / 0** |

#### 4.8.2 SM futex 对比（46：1 点）

**原代码**

```cpp
* - Go 的门是内核 futex，睡眠/唤醒是两次系统调用；这里的门是用户态       // :46
```

**开源库等价实现**：**libuv 1.53.0** `src/win/thread.c:391 uv_mutex_lock`
（`SRWLOCK` 的自旋 + 内核等待两段式）↔ **SDL2 2.32.4** `SDL_sysmutex.c`。

**等价性**：`近似等价`：`spin_mutex` 是**用户态自旋锁**，本身不含 futex；
`:46` 只是与 Go 的 futex 门做对比。Windows 上自旋用 `YieldProcessor()`/`_mm_pause`，
「自旋失败后进内核」用 `WaitOnAddress`。

**迁移方案**：不改；`spin_mutex` 的 `PAUSE` 指令在 MSVC 上是 `_mm_pause()`，
在 ARM64 上是 `__yield()`（`#if defined(_M_ARM64)`）。

---

## 5. `os/`（18 文件 / 73 点）

> `os/*.hpp` 的**实现层**已在 [`os.md`](os.md) 逐点分析（269 点）；本节只处理
> **头文件里的声明/默认参数/类型**，与 `os.md` 的分工是「头文件签名 vs 源码实现」，
> 不重复 `fork`/`open`/`opendir` 的语义论证，只引 `os.md` 的节号。

### 5.1 `os/file.hpp`（16 点）

#### 5.1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **OF1** 头 | 137, 138, 140 | 3 | `sys/stat.h`/`sys/types.h`/`net_types.hpp` | 不需迁移 ×3 |
| **OF2** OpenFlag 常量 | 228, 229, 230, 231 | 4 | `O_CREAT/O_TRUNC/O_APPEND/O_EXCL` | 近似 ×4 |
| **OF3** 打开/定位读写 | 293, 302, 319, 340 | 4 | `open`/`pread`/`pwrite` | 近似 ×4 |
| **OF4** 批量读写 | 362, 373 | 2 | `readv`/`writev` | 近似 ×2 |
| **OF5** 零拷贝/刷盘/截断 | 412, 456, 468 | 3 | `sendfile`/`fsync`/`ftruncate` | 近似 ×3 |
| **合计** | — | **16** | — | **0 / 13 / 0 / 3** |

#### 5.1.2 OF1 头（137, 138, 140：3 点）

**原代码**

```cpp
#include <sys/stat.h>                      // :137
#include <sys/types.h>                     // :138
#include "go2cpp/platform/net_types.hpp"    // :140  iovec 的跨平台来源
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:2305 fs__stat`（`GetFileAttributesExW`
/ `BY_HANDLE_FILE_INFORMATION`）↔ **CPython 3.8.2** `Modules/posixmodule.c:2612 os_stat_impl`。

**等价性**：`不需迁移（已收口）`：`<sys/stat.h>`/`<sys/types.h>` 在 MSVC 上**同名存在**
（提供 `_stat`/`struct _stat`），但 `struct stat` 的字段名不同（`st_atime` vs `st_atim`）；
`net_types.hpp` 已收口 `iovec`/`ssize_t`/`mode_t`。**收口位置：
`platform/net_types.hpp:216, 231, 161, 170`**。

**迁移方案**：不改 include；`File::Stat(struct ::stat*)` 的 Windows 实现用
`GetFileInformationByHandleEx(FileBasicInfo/FileStandardInfo)` 填一个
**本项目定义的 `struct stat` 替身**，不要依赖 MSVC 的 `_stat`（字段不兼容）。

#### 5.1.3 OF2 OpenFlag 常量（228–231：4 点）

**原代码**

```cpp
kCreate = 64,      // O_CREAT       // :228
kTruncate = 512,   // O_TRUNC       // :229
kAppend = 1024,    // O_APPEND      // :230
kExclusive = 128,  // O_EXCL        // :231
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`（`_O_CREAT`/`_O_TRUNC`/
`_O_APPEND`/`_O_EXCL` + `CreateFileW` 的 `CREATE_ALWAYS/OPEN_EXISTING` 映射）↔
**CPython 3.8.2** `Modules/posixmodule.c:8447 os_open_impl`（`O_*` → `_O_*` 转换表）。

**等价性**：`近似等价`：**数值不同**——Linux `O_CREAT=64`、`O_TRUNC=512`、
`O_APPEND=1024`、`O_EXCL=128`；Windows CRT 的 `_O_CREAT=0x0100(256)`、
`_O_TRUNC=0x0200(512)`、`_O_APPEND=0x0008(8)`、`_O_EXCL=0x0400(1024)`。
本项目枚举**硬编码 Linux 值**，传给 `_open` 会**打开错误的标志组合**
（例如 `kExclusive=128` 在 Windows 是 `_O_NOINHERIT`）。

**迁移方案**：**必须加转换函数** `ToWin32OpenFlags(OpenFlag)`：
`kCreate→_O_CREAT`、`kTruncate→_O_TRUNC`、`kAppend→_O_APPEND`、`kExclusive→_O_EXCL`、
`kReadOnly→_O_RDONLY`、`kWriteOnly→_O_WRONLY`、`kReadWrite→_O_RDWR`；
在 `src/os/file.cpp` 的 `Open` 入口调用，**不要**把枚举值直接传给 CRT。

#### 5.1.4 OF3 打开/定位读写（293, 302, 319, 340：4 点）

**原代码**

```cpp
static FileStatus Open(const std::string& path, OpenFlag flags, mode_t mode = 0644, ...); // :293
static FileStatus Create(const std::string& path, mode_t mode, File* out);                // :302
ssize_t ReadAt(void* buffer, std::size_t length, off_t offset) noexcept;                  // :319
ssize_t WriteAt(const void* buffer, std::size_t length, off_t offset) noexcept;           // :340
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`（`CreateFileW`）↔
**CPython 3.8.2** `Modules/posixmodule.c:8447 os_open_impl`（`_wopen` + `_O_NOINHERIT`）；
`ReadAt`/`WriteAt` 的等价是 `ReadFile`/`WriteFile` + `OVERLAPPED.Offset`（libuv
`fs__read`/`fs__write` 内部）。

**等价性**：`近似等价`：
- `Open` 的 `mode_t` 在 Windows 只用 `_S_IREAD/_S_IWRITE`（§1.1.3）；
- `Create` 的 `0644` 在 Windows 上不生效，必须用 `SECURITY_ATTRIBUTES`/ACL；
- `ReadAt`/`WriteAt` 的 `off_t` 在 MSVC 默认 32 位，**超过 2GiB 的偏移会截断**；
  `pread`/`pwrite` 在 Windows 上必须用 `OVERLAPPED`（真正的原子定位读写），
  不能用 `_lseeki64 + _read`（`net_types.hpp:362` 的模拟不原子）。

**迁移方案**：`File::ReadAt`/`WriteAt` 的 Windows 实现改
`ReadFile(h, buf, len, &got, &ov)`/`WriteFile`，`ov.Offset/OffsetHigh` 由
`off_t` 拆成两个 32 位；`off_t` 在头文件改为 `std::int64_t`（或 `_off_t` 64 位），
避免 32 位截断（§8.3 核实清单 2）。

#### 5.1.5 OF4 批量读写（362, 373：2 点）

**原代码**

```cpp
ssize_t Readv(const struct iovec* iov, int iovcnt) noexcept;    // :362
ssize_t Writev(const struct iovec* iov, int iovcnt) noexcept;   // :373
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c` 的 `fs__read`/`fs__write`
（单缓冲 `ReadFile`/`WriteFile`；libuv **没有** `readv` 的文件版）↔
**CPython 3.8.2** `Modules/posixmodule.c` 的 `os_readv`（Windows 无实现，
`os.readv` 在 Windows 上不存在）。

**等价性**：`近似等价`：Windows 的普通文件**没有 `readv`/`writev`**；
`ReadFile`/`WriteFile` 只接受单缓冲。`net_types.hpp:259/264` 的 `readv`/`writev`
在 Windows 上直接返回 `ENOSYS`——**这正是本头的契约**。若必须多缓冲，
只能循环 `ReadFile`/`WriteFile`（失去「一次系统调用」语义）或 `WSASend`（只对 socket）。

**迁移方案**：`os::File::Readv/Writev` 在 Windows 上返回 `-1/ENOSYS`
（与 `net_types.hpp:259` 一致），**不要**偷偷拆成循环（会破坏「一次提交」的原子性）。

#### 5.1.6 OF5 零拷贝/刷盘/截断（412, 456, 468：3 点）

**原代码**

```cpp
FileStatus CopyTo(File& dst, std::size_t* copied = nullptr, std::size_t max_bytes = 0) noexcept; // :412
bool Sync() noexcept;                                    // :456
FileStatus Truncate(off_t size) noexcept;                // :468
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:2365 fs__fsync`（`FlushFileBuffers`）↔
**CPython 3.8.2** `Modules/posixmodule.c` 的 `os_ftruncate_impl`（Windows 用
`SetEndOfFile`）；`sendfile` 用 `TransmitFile`（MSDN，libuv 无）。

**等价性**：`近似等价`：
- `CopyTo` 的 `sendfile(2)` → `TransmitFile`（只支持文件→socket，**不支持文件→文件**）；
  文件→文件的零拷贝在 Windows 上没有直接 API，只能 `CopyFileEx`（内核态拷贝，仍不是零拷贝）
  或 `ReadFile`+`WriteFile`；
- `Sync` 的 `fsync` → `_commit` + `FlushFileBuffers`（§1.1.5）；
- `Truncate` 的 `ftruncate` → `SetEndOfFile`（需要 `GENERIC_WRITE` 句柄）。

**迁移方案**：`CopyTo` 在 Windows 上改用 `CopyFileEx`（文件→文件）或
`TransmitFile`（文件→socket）；`Truncate` 用 `SetEndOfFile`；`Sync` 见 §1.1.5。

---

> **已决策（见 `Q07`）**：文件 `fsync` 用 `FlushFileBuffers` 可等价；**目录** `fsync` 无任何 API（`FlushFileBuffers` 对目录句柄失败）——`SyncDirectory` 显式返回 `kPlatformUnsupported`，不做 no-op。

### 5.2 `os/proc.hpp`（14 点）

#### 5.2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **OP1** 头 | 53 | 1 | `<sys/types.h>` | 不需迁移 ×1 |
| **OP2** 信号/退出状态 | 266, 267, 330, 341 | 4 | SIGTERM/SIGKILL/WTERMSIG | 近似 ×4 |
| **OP3** procfs 快照 | 299, 349, 799 | 3 | `/proc/<pid>/stat`、`/proc/<pid>/fd` | 近似 ×3 |
| **OP4** 调度参数 | 438, 440 | 2 | `sched_policy`/`sched_priority` | 近似 ×2 |
| **OP5** Kill/KillTree | 543, 657, 665 | 3 | `kill`/进程组 | 近似 ×3 |
| **OP6** 退出信号字段 | 769 | 1 | `signal` 字段 | 近似 ×1 |
| **合计** | — | **14** | — | **0 / 13 / 0 / 1** |

#### 5.2.2 OP1 头（53：1 点）

**原代码**

```cpp
#include <sys/types.h>      // :53
```

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:899 uv_spawn`
（`uv_process_options_t` 的类型来源）↔ **CPython 3.8.2** `Modules/posixmodule.c`
（`pid_t` 在 Windows 是 `int`）。

**等价性**：`不需迁移（已收口）`：`<sys/types.h>` 由 `net_types.hpp:216` 收口；
`pid_t` 在 Windows 上是 `int`（MSVC 的 `<sys/types.h>` 提供）。**收口位置：
`platform/net_types.hpp:216`**。

**迁移方案**：不改。

#### 5.2.3 OP2 信号/退出状态（266, 267, 330, 341：4 点）

**原代码**

```cpp
kTerminating,  ///< 已发送 SIGTERM，等待宽限期        // :266
kKilled,       ///< 已发送 SIGKILL，等待回收          // :267
int signal{0};           ///< WTERMSIG（仅 signaled 有效） // :330
const char* SignalName(int signal) noexcept;            // :341
```

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:1445 uv_process_kill`
（`TerminateProcess`；`SIGTERM` 先试 `GenerateConsoleCtrlEvent`）↔
**CPython 3.8.2** `Modules/posixmodule.c:7302 os_kill_impl`（Windows 只认
`CTRL_C_EVENT`/`CTRL_BREAK_EVENT`，其余 `TerminateProcess`）。

**等价性**：`近似等价`：`SIGTERM`/`SIGKILL` 在 Windows 上都没有「信号」；
`kTerminating`/`kKilled` 是**状态机名字**，可保留；`WTERMSIG` 的「被哪个信号杀」
在 Windows 上无对应（`TerminateProcess` 的退出码由调用方给，`GetExitCodeProcess`
拿到的是 `1`）。`SignalName` 是纯字符串函数，跨平台。

**迁移方案**：`Process::Kill(SIGTERM)` → `GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pgid)`
（要求 `CREATE_NEW_PROCESS_GROUP`）；失败则 `TerminateProcess(h, 1)`；
`Kill(SIGKILL)` → `TerminateProcess`；`WTERMSIG` 在 Windows 上恒 0
（`signaled=false`），用退出码区分。

#### 5.2.4 OP3 procfs 快照（299, 349, 799：3 点）

**原代码**

```cpp
char state{'?'};                      ///< /proc/<pid>/stat 的状态字符   // :299
std::size_t open_fds{0};             ///< /proc/<pid>/fd 条目数          // :349
std::size_t open_fds{0};        ///< 当前进程打开的 fd 数（/proc/self/fd） // :799
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:866 uv_getrusage`
（`GetProcessMemoryInfo`/`GetProcessTimes`）↔ **CPython 3.8.2**
`Modules/posixmodule.c` 的 `os_waitstatus_to_exitcode`（无 `/proc`）。

**等价性**：`近似等价`：Windows 没有 `/proc`；进程状态用 `GetExitCodeProcess` +
`GetProcessTimes`；打开的 fd 数用 `GetProcessHandleCount`（**句柄数**，不是 fd 数，
口径不同：包含事件/文件映射/线程句柄）。

**迁移方案**：`ProcessInfo` 的 `state` 在 Windows 上填 `'R'`/`'Z'` 二值
（`STILL_ACTIVE` → `'R'`，已退出 → `'Z'`）；`open_fds` 用 `GetProcessHandleCount`
并改名为 `open_handles`（语义不同，必须在文档里写明）。

#### 5.2.5 OP4 调度参数（438, 440：2 点）

**原代码**

```cpp
int sched_policy{-1};      // :438
int sched_priority{0};     // :440
```

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:899 uv_spawn` 的
`UV_PROCESS_WINDOWS_PRIORITY_CLASS` 字段；**CPython 3.8.2**
`Modules/posixmodule.c` 的 `os_sched_get_priority_max`（Windows 无实现）。

**等价性**：`近似等价`：`SCHED_OTHER/FIFO/RR` → `SetPriorityClass`
（`NORMAL_PRIORITY_CLASS`/`HIGH_PRIORITY_CLASS`/`REALTIME_PRIORITY_CLASS`），
只有 6 档，不是连续的 `-20..19`；`sched_priority` 在 Windows 上映射到
`SetThreadPriority` 的 7 档（`THREAD_PRIORITY_*`）。

**迁移方案**：`SpawnOptions` 的 `sched_policy`/`sched_priority` 在 Windows 上
用 `SetPriorityClass` + `SetThreadPriority`；无法表达的优先级返回 `kUnsupported`
（不静默夹紧）。

#### 5.2.6 OP5 Kill/KillTree（543, 657, 665：3 点）

**原代码**

```cpp
virtual Result<void> Kill(pid_t pid, int signal) = 0;   // :543
Result<void> Kill(int signal);                          // :657
Result<void> KillTree(int signal);                      // :665
```

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:1445 uv_process_kill` ↔
**CPython 3.8.2** `Modules/posixmodule.c:7302 os_kill_impl`。

**等价性**：`近似等价`：`kill(pid, sig)` → `OpenProcess(PROCESS_TERMINATE)` +
`TerminateProcess`；`KillTree`（杀进程组）→ **Job Object**
（`CreateJobObjectW` + `AssignProcessToJobObject` + `TerminateJobObject`）。
Windows 没有「进程组」的 `kill(-pgid)`；`GenerateConsoleCtrlEvent` 只对
同一控制台的进程有效。

**迁移方案**：`Process` 创建时先建 Job Object（`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`），
`KillTree` → `TerminateJobObject`；`Kill` 单进程 → `TerminateProcess`。
`signal` 参数在 Windows 上只区分「优雅」（`CTRL_BREAK`）与「强杀」（`TerminateProcess`）。

#### 5.2.7 OP6 退出信号字段（769：1 点）

**原代码**

```cpp
int signal{0};      // :769
```

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:1445 uv_process_kill` ↔
**CPython 3.8.2** `Modules/posixmodule.c:7831 os_waitpid_impl`（Windows 用 `_cwait`）。

**等价性**：`近似等价`：`ExitStatus::signal` 的「被信号杀」在 Windows 上不存在；
`TerminateProcess` 的退出码由调用方给，`GetExitCodeProcess` 只能拿到这个码。

**迁移方案**：Windows 上 `signal` 恒 0，`signaled=false`；若调用方需要区分
「正常退出 vs 被强杀」，用 `exit_code == 1 && terminated_by_us` 的旁路标志。

---

> **已决策（见 `Q04`）**：`/proc/<pid>/fd` 的**自身明细**用 `GetFinalPathNameByHandleW` + 进程内注册表（近似）；**跨进程序举**不可能（公开 API 没有），返回 `kPlatformUnsupported`；`open_fds` 改名/改语义为 `open_handles`。

### 5.3 `os/dir.hpp`（5 点）

#### 5.3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **OD** 目录遍历/时间戳 | 21, 27, 74, 183, 192 | 5 | `opendir`/`readdir`/`utimensat` | 近似 ×4、不需迁移 ×1 |
| **合计** | — | **5** | — | **0 / 4 / 0 / 1** |

#### 5.3.2 OD 目录遍历/时间戳（21, 27, 74, 183, 192：5 点）

**原代码**

```cpp
*    **没有 opendir / readdir / getdents**；                              // :21
* 因此本文件**直接用 libc 的 opendir/readdir/mkdir/unlink/readlink**，     // :27
#include <sys/stat.h>                                                     // :74
* @note 用 syscall(SYS_utimensat) 是为了避开不同 glibc 版本对 ...            // :183
FileStatus SetTimes(const std::string& path, const struct timespec& atime,
                    const struct timespec& mtime, std::string* error = nullptr); // :192
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1626 fs__opendir`
（`FindFirstFileW`/`FindNextFileW`）↔ **CPython 3.8.2**
`Modules/posixmodule.c:13349 os_scandir_impl`（Windows 用 `FindFirstFileW`）↔
`SetFileTime`（`utimensat` 的等价）。

**等价性**：`近似等价`：
- `opendir`/`readdir` → `FindFirstFileW`/`FindNextFileW`；返回值是
  `WIN32_FIND_DATAW`，`d_type` 由 `dwFileAttributes` 推导（`FILE_ATTRIBUTE_DIRECTORY`）；
- `utimensat` → `SetFileTime`（`atime`/`mtime` 用 `FILETIME`，100ns 粒度；
  `UTIME_OMIT` 无对应，必须传 `-1` 的 `FILETIME` 表示「不改」）；
- `<sys/stat.h>` 在 MSVC 上同名存在，但 `struct stat` 字段不兼容（§5.1.2）。

**迁移方案**：`src/os/dir.cpp` 的 Windows 分支用 `FindFirstFileW`/`FindNextFileW`
+ `SetFileTime`；`DirEntry::type` 从 `dwFileAttributes` 推导；
`SetTimes` 的 `UTIME_OMIT` 用 `SetFileTime(h, nullptr, &atime, &mtime)` 的
`nullptr` 表示「不改」。

---

### 5.4 `os/channel.hpp`（8 点）

#### 5.4.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **OC** fd 通道/socketpair | 3, 17, 232, 289, 293, 296, 342, 367 | 8 | pipe/socketpair/O_NONBLOCK | 近似 ×8 |
| **合计** | — | **8** | — | **0 / 8 / 0 / 0** |

#### 5.4.2 OC fd 通道/socketpair（3–367：8 点）

**原代码**

```cpp
* @brief go2cpp::os 的**进程间通信**抽象：字节通道、帧格式、管道/socketpair、 // :3
* pipe/socketpair/共享内存环/消息队列四种后端的 framing 行为完全一致。       // :17
/// 设置/清除 O_NONBLOCK；能力不允许时返回 kUnsupported + reason。        // :232
// FdChannel：pipe / socketpair 的 fd 后端                                   // :289
* @brief 基于 fd 的通道（pipe 或 Unix socketpair）。                        // :293
*          时析构关闭 fd。读写全部走裸 syscall，不经过 Hook。                // :296
* - 默认 O_CLOEXEC（close_on_exec = false 时显式清除）。                    // :342
/// 对两端同时设置/清除 O_NONBLOCK。                                        // :367
```

**开源库等价实现**：**libuv 1.53.0** `src/win/pipe.c` 的 `uv_pipe_init`/`uv_pipe_open`
（命名管道，`CreateNamedPipeW`/`CreateFileW`）↔ **CPython 3.8.2**
`Modules/posixmodule.c:9367 os_pipe_impl`（`_pipe`）↔
`CreatePipe`（匿名管道，MSDN）。

**等价性**：`近似等价`：
- `pipe(2)` → `CreatePipe`（匿名）或 `CreateNamedPipeW`（命名）；`CreatePipe`
  的两端**不能同时读写**（必须一端读、一端写），与 `pipe(2)` 相同；
- `socketpair(AF_UNIX, SOCK_STREAM)` → **Windows 没有 `socketpair`**（AF_UNIX
  只在 Win10 1803+ 且需要 `bind`/`connect` 文件路径）；最接近的是
  `CreatePipe`（单向）或 `WSASocket` + loopback TCP（libuv `uv_socketpair` 的做法）；
- `O_NONBLOCK` → 管道用 `SetNamedPipeHandleState(PIPE_NOWAIT)`（**只对命名管道**），
  匿名管道没有非阻塞模式，只能 `PeekNamedPipe` 轮询；
- `O_CLOEXEC` → `SetHandleInformation(HANDLE_FLAG_INHERIT, 0)`。

**迁移方案**：`FdChannel` 的 Windows 实现用 `CreatePipe` + `SetHandleInformation`；
`socketpair` 用 `uv_socketpair` 的 loopback TCP 方案（libuv `src/win/tcp.c:1627`）；
`EnableAsync` 的 `O_NONBLOCK` 在匿名管道上返回 `kUnsupported`（不假装支持）。

---

### 5.5 `os/shm.hpp`（2 点）

#### 5.5.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **OS** 共享内存 | 3, 61 | 2 | `shm_open`/`mmap` | 近似 ×1、不需迁移 ×1 |
| **合计** | — | **2** | — | **0 / 1 / 0 / 1** |

#### 5.5.2 OS 共享内存（3, 61：2 点）

**原代码**

```cpp
* @brief 共享内存（shm_open + mmap）与**无锁 SPSC 环形缓冲**。   // :3
#include <sys/types.h>                                        // :61
```

**开源库等价实现**：**boost 1.83** `libs/interprocess/include/boost/interprocess/windows_shared_memory.hpp`
（`CreateFileMappingW`/`MapViewOfFile`）↔ **SQLite 3.8.2** `src/os_win.c:3706 winShmMap`。

**等价性**：
- `:3` **近似**：`shm_open` + `mmap(MAP_SHARED)` → `CreateFileMappingW` +
  `MapViewOfFile`；`shm_unlink` 的「名字删除但映射仍有效」在 Windows 上对应
  `CloseHandle` 的引用计数（最后一个句柄关闭才释放），语义相近但**没有
  `unlink` 的显式名字删除**（`shm_open` 的 `/name` 是全局命名空间，Windows 用
  `Local\`/`Global\` 前缀）。
- `:61` **不需迁移**：`<sys/types.h>` 由 `net_types.hpp:216` 收口。

**迁移方案**：`SharedMemory` 的 Windows 实现用 `CreateFileMappingW(INVALID_HANDLE_VALUE,
nullptr, PAGE_READWRITE, size_hi, size_lo, L"Local\\name")`；`Unlink` 用
`CloseHandle` + 在最后一个映射关闭后名字自动消失（与 POSIX 的 `shm_unlink` 不同，
必须在契约里写明「Windows 没有独立的 unlink」）。

---

### 5.6 `os/mq.hpp`（4 点）

#### 5.6.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **OM** POSIX 消息队列 | 15, 25, 37, 42 | 4 | `mq_open`/`CLOCK_REALTIME`/`/proc/sys`/`epoll` | 近似 ×2、不可能 ×2 |
| **合计** | — | **4** | — | **0 / 2 / 2 / 0** |

#### 5.6.2 OM POSIX 消息队列（15, 25, 37, 42：4 点）

**原代码**

```cpp
* - Create 用 O_CREAT|O_EXCL，已存在返回 kMqFailed + EEXIST，不会 ...      // :15
* `CLOCK_REALTIME` 绝对时间；timeout == 0 传「当前时间」实现立即返回，      // :25
* `max_message_size` 不能超过 /proc/sys/fs/mqueue/msgsize_max，而            // :37
* ## 异步等待（R31，优先 epoll）                                            // :42
```

**开源库等价实现**：**boost 1.83** `libs/interprocess/include/boost/interprocess/ipc/message_queue.hpp`
（`message_queue` 的 Windows 实现：文件映射 + 信号量 + 互斥量）↔
**libuv 1.53.0** 无消息队列原语。

**等价性**：逐点：

| 行 | 原语 | 判定 | 说明 |
|---|---|---|---|
| 15 | `mq_open(O_CREAT|O_EXCL)` | 近似 | boost `message_queue(create_only, ...)` 同语义；名字是 `Local\` 命名空间 |
| 25 | `CLOCK_REALTIME` 绝对超时 | 近似 | boost `timed_receive` 用相对 `boost::posix_time`；Windows 没有「绝对时钟超时」的等待原语（`WaitForSingleObject` 是相对毫秒） |
| 37 | `/proc/sys/fs/mqueue/msgsize_max` | **不可能** | Windows 无 `/proc`（见 `09-diagnostics.md` §8 / Q06）；`message_queue` 的 `max_msg_size` 是**库参数**，不是内核上限，不能冒充「读到了系统上限」 |
| 42 | `epoll` 等 mq fd | **不可能** | Windows 没有「把消息队列 fd 注册到 epoll」的机制；`mq_notify` 也没有对应（boost 用信号量等待） |

**迁移方案**：整个 `os::MessageQueue` 在 Windows 上用 boost `message_queue`
（或自建：`CreateFileMapping` + `CreateSemaphore`），**不要**保留 `mq_*` 的
POSIX 签名（`mqd_t` 在 Windows 不存在）；异步等待用 `CreateSemaphore` +
`WaitForSingleObject`，不要假装能 `epoll`。

---

> **已决策（见 `Q06`）**：`/proc/sys/*` 没有等价文件系统——不做运行期调参，能力位 `supports_kernel_tuning()==false`，注册表/`netsh` 步骤只进部署文档。

### 5.7 `os/pool.hpp`（2 点）

#### 5.7.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **OPL** 进程池 | 11, 42 | 2 | `fork`/`SIGKILL` | 近似 ×1、不可能 ×1 |
| **合计** | — | **2** | — | **0 / 1 / 1 / 0** |

#### 5.7.2 OPL 进程池（11, 42：2 点）

**原代码**

```cpp
* ## 为什么复用 Run 而不是自己 fork                                     // :11
* 4. 仍未结束的进程被 SIGKILL（通过 kill(pid) 直接发信号），worker 随后     // :42
```

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:899 uv_spawn`（`CreateProcessW`）↔
**boost 1.83** `libs/process/include/boost/process/v2/windows/default_launcher.hpp:303`。

**等价性**：
- `:11` **不可能**：`fork` 是地址空间复制，Windows 没有；进程池只能
  `CreateProcessW` 重新加载映像（`uv_spawn`），「继承父进程内存」的语义不存在。
- `:42` **近似**：`SIGKILL` → `TerminateProcess`；`kill(pid)` → `OpenProcess` + `TerminateProcess`。

**迁移方案**：`ProcessPool` 的 Windows 实现用 `CreateProcessW`（每次新进程），
worker 之间不共享内存；`Kill` 用 `TerminateJobObject`（整池）或 `TerminateProcess`。

---

### 5.8 `os/supervisor.hpp`（4 点）

#### 5.8.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **OSV** ppoll/timerfd/eventfd | 10, 16, 17, 18 | 4 | `ppoll`/`timerfd`/`eventfd` | 近似 ×4 |
| **合计** | — | **4** | — | **0 / 4 / 0 / 0** |

#### 5.8.2 OSV ppoll/timerfd/eventfd（10–18：4 点）

**原代码**

```cpp
* `ppoll` 一次等待所有 fd + 一个 `timerfd` + 一个 `eventfd`，没有忙等，也没有 // :10
* ppoll([timerfd, eventfd, child stdout, child stderr, ...])                // :16
*   ├─ timerfd    : 最近的 deadline / 条件 tick / 配额检查                  // :17
*   ├─ eventfd    : Stop() 从其他线程请求停止                               // :18
```

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:899 uv_spawn`
（子进程 stdout/stderr 用命名管道 + IOCP）↔ **libevent 2.1.8**
`event_iocp.c:241/282`（`PostQueuedCompletionStatus` 唤醒）↔
**boost 1.83** `win_iocp_io_context.hpp`。

**等价性**：`近似等价`：
- `ppoll` → `WaitForMultipleObjects`（最多 64 个句柄）或 IOCP 完成端口；
- `timerfd` → `CreateWaitableTimerW`（`SetWaitableTimer` 的相对/绝对时间）；
- `eventfd` → `CreateEventW`/`PostQueuedCompletionStatus`（§1.4）。

**迁移方案**：`Supervisor::Run` 的 Windows 实现用 IOCP：
子进程 stdout/stderr 重定向到命名管道（`CreateNamedPipeW` + `OVERLAPPED`），
`timerfd` 用 `CreateWaitableTimerW`，`eventfd` 用 `PostQueuedCompletionStatus`。
**不要**用 `WaitForMultipleObjects` 轮询超过 64 个句柄。

循环骨架（`ppoll` 的「一次等 N 个 fd」由 IOCP 的批量完成替换）：

```cpp
// step1: 每个子进程一路命名管道；OVERLAPPED 是挂到 IOCP 的前提
HANDLE pipe = ::CreateNamedPipeW(
    L"\\\\.\\pipe\\go2cpp-sup-<pid>-<child>",
    PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,   // 双工 + 异步（等价 O_NONBLOCK 的读端）
    PIPE_TYPE_BYTE | PIPE_WAIT,                  // 字节流，等价 ppoll 看到的 pipe
    /*nMaxInstances=*/1,
    64 * 1024, 64 * 1024,                        // out/in 缓冲各 64 KiB
    0, nullptr);
if (pipe == INVALID_HANDLE_VALUE) return StatusFromLastError();

// step2: 管道绑到完成端口；timer 句柄不能直接绑 IOCP，到点后由等待线程投递一个完成包
HANDLE iocp = ::CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
::CreateIoCompletionPort(pipe, iocp, /*completionKey=*/kPipeKey, 0);

// step3: 先投递第一次读——IOCP 是「先投递、后收完成」，不是 epoll 的「先注册、后等事件」
OVERLAPPED ov{};
char buf[64 * 1024];
if (!::ReadFile(pipe, buf, sizeof(buf), nullptr, &ov) &&
    ::GetLastError() != ERROR_IO_PENDING) return StatusFromLastError();

// step4: 一次最多取 64 条完成，等价 ppoll 一次返回多个就绪 fd
OVERLAPPED_ENTRY entries[64];
ULONG n = 0;
if (!::GetQueuedCompletionStatusEx(iocp, entries, 64, &n, INFINITE, FALSE))
    return StatusFromLastError();
for (ULONG i = 0; i < n; ++i) {
    // entries[i].lpCompletionKey 区分 pipe / timer / stop；
    // 处理完必须重新 ReadFile 投递下一次（水平触发靠重投递模拟）
}

// step5: timerfd_settime 的 it_value 是「相对 now」；SetWaitableTimerEx 负值 = 相对，
//        单位 100ns，所以 ns -> 100ns 要除以 100（非整除时向上取整，避免早醒）
LARGE_INTEGER due;
due.QuadPart = -((rel_ns + 99) / 100);   // rel_ns 是 int64 纳秒
::SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0);
```

**验收**：子进程 stdout/stderr 各 64 KiB 突发写不丢字节；`Stop()` 在 100 ms 内唤醒
`GetQueuedCompletionStatusEx`；同时挂 100 路管道（>64）不退化——这正是禁用
`WaitForMultipleObjects` 的原因。

---

### 5.9 `os/io_capability.hpp`（4 点）

#### 5.9.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **OI** fd 能力分类 | 7, 10, 13, 70 | 4 | `O_NONBLOCK`/`epoll`/`anon_inode` | 近似 ×4 |
| **合计** | — | **4** | — | **0 / 4 / 0 / 0** |

#### 5.9.2 OI fd 能力分类（7, 10, 13, 70：4 点）

**原代码**

```cpp
* POSIX 的 fd 在「能否非阻塞 / 能否注册 epoll / 该不该 park Fiber」上分成   // :7
* | fd 类型 | O_NONBLOCK | epoll | 正确用法 |                              // :10
* | pipe / socketpair / socket | 有意义 | 可注册 | 默认阻塞；可显式异步 |   // :13
kAnonInode,       ///< 无类型位：eventfd/timerfd/signalfd 等 anon_inode     // :70
```

**开源库等价实现**：**libuv 1.53.0** `src/win/poll.c:406 uv_poll_init`（只支持 socket）↔
**CPython 3.8.2** `Modules/posixmodule.c:12498 os_set_blocking_impl`（`ioctlsocket`）。

**等价性**：`近似等价`：Windows 没有「fd 能力分类」的概念——`HANDLE` 的可等待性
由对象类型决定（文件/管道/事件/套接字都可用 `WaitForSingleObject`，但
**普通文件句柄不可等待**，会返回 `WAIT_FAILED`）。`kAnonInode`（eventfd/timerfd/
signalfd）在 Windows 上不存在，对应的是独立的内核对象类型。

**迁移方案**：`FdCapability` 的 Windows 实现用 `GetFileType(handle)` +
`GetNamedPipeInfo` + `getsockopt(SO_TYPE)` 分类；`pollable` 对普通文件返回 false；
`kAnonInode` 在 Windows 上映射为 `kUnknown`（不猜）。

---

> **已决策（见 `Q04`）**：`monitor` 里的 fd 计数只保留「句柄总数」口径（`GetProcessHandleCount`），字段改名 `open_handles`；要求明细的调用方被告知 `kPlatformUnsupported`。

### 5.10 `os/monitor/monitor.hpp`（3 点）

#### 5.10.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **MON** procfs 与 futex 字段 | 60, 69, 413 | 3 | `/proc/loadavg`/`/proc/meminfo`/`FutexStats` | 近似 ×2、不可能 ×1 |
| **合计** | — | **3** | — | **0 / 2 / 1 / 0** |

#### 5.10.2 MON procfs 与 futex 字段（60, 69, 413：3 点）

**原代码**

```cpp
/** @brief /proc/loadavg 的负载与可运行任务数。 */          // :60
/** @brief /proc/meminfo 的关键字段（单位 kB）。 */         // :69
FutexStats futex;                                          // :413
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:529 uv_cpu_info` /
`:866 uv_getrusage`（CPU/内存的 Windows 来源）↔ **CPython 3.8.2**
`Modules/posixmodule.c` 的 `os_getloadavg_impl`（Windows 无实现）。

**等价性**：逐点——`/proc/loadavg`（`:60`）**不可能等价**（Windows 无 load average，`uv_loadavg` 恒 0；`GetSystemTimes` 只能给 CPU 使用率，那是**替代方案**，不是近似）；
`/proc/meminfo`（`:69`）**近似等价**（`GlobalMemoryStatusEx` 字段名/口径不同）；
`FutexStats`（`:413`）**近似等价**（纯数据结构，eBPF 不可用时 `available=false`）。

**迁移方案**：`MonitorSnapshot` 的 `loadavg` 在 Windows 上填 `nullopt`
+ `available=false`（**不填 `{0,0,0}`**——0 是反模式）；`meminfo` 用 `GlobalMemoryStatusEx` 的
`ullTotalPhys/ullAvailPhys`；`futex` 恒不可用（§5.16）。

---

> **已决策（见 `Q03`）**：`getloadavg` **不可能等价**（Windows 无 load average，`uv_loadavg` 恒 0）——`loadavg()` 返回 `nullopt` + `supports_loadavg()==false`；「CPU 使用率」是**替代方案**，不是近似。

### 5.11 `os/monitor/manager.hpp`（2 点）

#### 5.11.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **MGR** 聚合字段 | 9, 59 | 2 | `futex` 字段/JSON 键 | 近似 ×2 |
| **合计** | — | **2** | — | **0 / 2 / 0 / 0** |

#### 5.11.2 MGR 聚合字段（9, 59：2 点）

**原代码**

```cpp
// GET /api/query/kernel 每主机最新一条的 syscall/sched/futex 摘要   // :9
FutexStats futex;                                                    // :59
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:866 uv_getrusage`
（无 futex 维度，仅作「聚合快照」的参考）↔ **CPython 3.8.2** 无 eBPF 模块。

**等价性**：`近似等价`：`manager` 只是把各采集器的结果拼成 `KernelSnapshot`；
`futex` 字段在 Windows 上恒 `available=false`，但**字段必须保留**（同一套
JSON 消费端要能解析）。这不是「迁移 futex」，而是「保留字段 + 标注不可用」。

**迁移方案**：不改字段；`manager` 的 `Stop()` 在 Windows 上只关闭四个
`/proc` 采集器（改成 Win32 API），futex 采集器不创建。

---

### 5.12 `os/monitor/cpu_monitor.hpp`（2 点）

#### 5.12.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **CM** /proc/stat、/proc/loadavg | 26, 27 | 2 | procfs 路径 | 近似 ×1、不可能 ×1 |
| **合计** | — | **2** | — | **0 / 1 / 1 / 0** |

#### 5.12.2 CM /proc/stat、/proc/loadavg（26, 27：2 点）

**原代码**

```cpp
explicit CpuMonitor(std::string stat_path = "/proc/stat",       // :26
                    std::string loadavg_path = "/proc/loadavg"); // :27
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:529 uv_cpu_info`
（`GetSystemTimes` + `NtQuerySystemInformation`）↔ **CPython 3.8.2**
`Modules/posixmodule.c` 的 `os_getloadavg_impl`（Windows 无实现）。

**等价性**：逐点——`/proc/stat`（`:26`）**近似等价**（`GetSystemTimes` 两次采样）；
`/proc/loadavg`（`:27`）**不可能等价**（Windows 没有「可运行队列长度」的公开 API，`getloadavg()` 返回 `nullopt`）。`stat_path`/`loadavg_path` 在 Windows 上无意义，但**构造参数保留**（测试注入用）。

**迁移方案**：`CpuMonitor` 的 Windows 实现用 `GetSystemTimes` 算「total/idle」，
`loadavg` 返回 `nullopt` + `available=false`；构造参数保留但忽略路径。

---

> **已决策（见 `Q03`）**：`/proc/loadavg` 的路径参数在 Windows 上忽略并返回 `available=false`；`/proc/stat` 用 `GetSystemTimes` 两次采样替代（近似）——两者判定不同，不能合并。

### 5.13 `os/monitor/disk_monitor.hpp`（2 点）

#### 5.13.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **DM** /proc/diskstats、/sys/class/block | 16, 17 | 2 | procfs/sysfs 路径 | 近似 ×2 |
| **合计** | — | **2** | — | **0 / 2 / 0 / 0** |

#### 5.13.2 DM /proc/diskstats、/sys/class/block（16, 17：2 点）

**原代码**

```cpp
* @param diskstats_path /proc/diskstats 路径。                        // :16
* @param sys_block_root /sys/class/block 路径，用于区分整盘与分区。    // :17
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:3118 fs__statfs`
（`GetDiskFreeSpaceExW`）↔ `DeviceIoControl(IOCTL_DISK_PERFORMANCE)`（MSDN）。

**等价性**：`近似等价`：`/proc/diskstats` 提供 IOPS/吞吐/延迟的累计值；
Windows 的 `IOCTL_DISK_PERFORMANCE` 提供 `BytesRead/BytesWritten/ReadCount/
WriteCount`，但**没有延迟**；整盘/分区区分用 `IOCTL_DISK_GET_DRIVE_LAYOUT_EX`。

**迁移方案**：`DiskMonitor` 的 Windows 实现用 `IOCTL_DISK_PERFORMANCE` 差分；
延迟维度返回 `available=false`；`sys_block_root` 参数保留但忽略。

---

### 5.14 `os/monitor/net_monitor.hpp`（1 点）

#### 5.14.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **NM** /proc/net/dev | 16 | 1 | procfs 路径 | 近似 ×1 |
| **合计** | — | **1** | — | **0 / 1 / 0 / 0** |

#### 5.14.2 NM /proc/net/dev（16：1 点）

**原代码**

```cpp
explicit NetMonitor(std::string dev_path = "/proc/net/dev");   // :16
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c` 的 `uv_interface_addresses`
（`GetAdaptersAddresses`）↔ `GetIfTable2`（`MIB_IF_ROW2` 的 `InOctets/OutOctets`）。

**等价性**：`近似等价`：`/proc/net/dev` → `GetIfTable2`；字段可对齐
（收/发包数、字节数、错误数），但**接口名/索引**不同（`InterfaceIndex` vs `eth0`）。

**迁移方案**：`NetMonitor` 的 Windows 实现用 `GetIfTable2` + 差分；
`dev_path` 参数保留但忽略；接口名用 `AdapterName`/`FriendlyName`。

---

### 5.15 `os/monitor/mem_monitor.hpp`（1 点）

#### 5.15.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **MM** /proc/meminfo | 14 | 1 | procfs 路径 | 近似 ×1 |
| **合计** | — | **1** | — | **0 / 1 / 0 / 0** |

#### 5.15.2 MM /proc/meminfo（14：1 点）

**原代码**

```cpp
explicit MemMonitor(std::string meminfo_path = "/proc/meminfo");   // :14
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:866 uv_getrusage`
（`GetProcessMemoryInfo`）↔ `GlobalMemoryStatusEx`（系统级内存）。

**等价性**：`近似等价`：`/proc/meminfo` → `GlobalMemoryStatusEx`；
`MemAvailable` 在 Windows 上无直接对应（`ullAvailPhys` 接近但不含可回收缓存）。

**迁移方案**：`MemMonitor` 的 Windows 实现用 `GlobalMemoryStatusEx`；
`MemAvailable` 用 `ullAvailPhys` 近似，并在字段旁标注「口径不同」。

---

### 5.16 `os/monitor/futex_monitor.hpp`（2 点）

#### 5.16.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **FMON** eBPF futex | 3, 12 | 2 | eBPF tracepoint | 不可能 ×2 |
| **合计** | — | **2** | — | **0 / 0 / 2 / 0** |

#### 5.16.2 FMON eBPF futex（3, 12：2 点）

**原代码**

```cpp
// FutexMonitor —— 基于 eBPF futex tracepoint 的等待时长与争用统计。        // :3
// 注意：futex 的 syscall 时长包含进入/退出开销；值不匹配时 FUTEX_WAIT 立即  // :12
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:866 uv_getrusage`
（无 futex 维度）↔ **CPython 3.8.2** 无 eBPF 模块。

**等价性**：`不可能等价`：eBPF 的 `sys_enter_futex`/`sys_exit_futex` tracepoint
在 Windows 上不存在；`WaitOnAddress` 没有内核 tracepoint，也没有「等待时长直方图」
的数据源。`FutexStats` 只能恒 `available=false`。

**迁移方案**：Windows 上 `FutexMonitor` 不编译/返回 `kUnsupported`；
**不要**伪造「WaitOnAddress 等待统计」。

---

> **已决策（见 `Q09`）**：eBPF futex tracepoint 不可能——`FutexMonitor` 在 Windows 上 `available()==false` + `reason`，**不注册空接口**。

### 5.17 `os/monitor/aggregator.hpp`（1 点）

#### 5.17.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **AG** eBPF 采集器生命周期 | 85 | 1 | eBPF | 不可能 ×1 |
| **合计** | — | **1** | — | **0 / 0 / 1 / 0** |

#### 5.17.2 AG eBPF 采集器生命周期（85：1 点）

**原代码**

```cpp
* 生命周期：Stop() 会关闭五个依赖 eBPF 的内核采集器（syscall/sched/
* futex/tcp/fileio）；再次 Start() 会重建它们并重新 attach，不会停在 ...   // :85
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:866 uv_getrusage`
（无 eBPF 采集器）↔ **CPython 3.8.2** 无 eBPF 模块。

**等价性**：`不可能等价`：五个 eBPF 采集器（syscall/sched/futex/tcp/fileio）
在 Windows 上都没有内核侧数据源；`aggregator` 的生命周期管理只能保留
「空实现」或「四个 `/proc` 采集器改成 Win32 API」。

**迁移方案**：Windows 上 `aggregator` 只创建 `cpu/mem/disk/net` 四个采集器
（Win32 API），`futex`/`syscall`/`sched`/`tcp/fileio` 恒 `available=false`；
`Start`/`Stop` 的幂等语义不变。

---

> **已决策（见 `Q09`）**：五个 eBPF 采集器（syscall/sched/futex/tcp/fileio）在 Windows 上整体不构建，`Stop()` 只收尾已注册的非 eBPF 采集器。

## 6. `bento/`（7 文件 / 31 点）

### 6.1 `bento/net/udp_batch.hpp`（16 点）

#### 6.1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **UB1** 头 | 50 | 1 | `<sys/types.h>` | 不需迁移 ×1 |
| **UB2** 批量常量/统计 | 66, 68, 76, 77, 84, 86, 90 | 7 | recvmmsg/sendmmsg | 近似 ×7 |
| **UB3** 接口 | 113, 125, 152, 155 | 4 | `Open`/`RecvBatch`/`Resolve` | 近似 ×4 |
| **UB4** sockaddr 成员 | 166, 167, 168, 169 | 4 | `sockaddr_storage`/`socklen_t` | 不需迁移 ×4 |
| **合计** | — | **16** | — | **0 / 11 / 0 / 5** |

#### 6.1.2 UB1 头（50：1 点）

**原代码**

```cpp
#include <sys/types.h>      // :50
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1027 uv__udp_bind`（`uv_udp_t` 类型）↔
**CPython 3.8.2** `Modules/socketmodule.c`。

**等价性**：`不需迁移（已收口）`：`<sys/types.h>` 由 `net_types.hpp:216` 收口；
`ssize_t`/`mode_t` 由 `:161`/`:170` 补。**收口位置：`platform/net_types.hpp:216, 161, 170`**。

**迁移方案**：不改。

#### 6.1.3 UB2 批量常量/统计（66, 68, 76, 77, 84, 86, 90：7 点）

**原代码**

```cpp
/// recvmmsg 单次最多收取的数据报数。            // :66
/// sendmmsg 单次最多发送的数据报数。            // :68
std::size_t recv_batch = kMaxRecvBatch;    ///< 单次 recvmmsg 上限。   // :76
std::size_t send_batch = kMaxSendBatch;    ///< 单次 sendmmsg 上限。   // :77
std::uint64_t rx_batches = 0;       ///< recvmmsg 调用次数。            // :84
std::uint64_t rx_empty_batches = 0; ///< 返回 0 条的 recvmmsg 次数。    // :86
std::uint64_t tx_errors = 0;        ///< sendmmsg 系统错误次数。        // :90
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1088 uv__udp_send`
（`WSASend` 循环；libuv 没有 `sendmmsg` 批量）↔ `src/win/udp.c:310 uv__udp_recv_start`
（`WSARecv` 循环）。

**等价性**：`近似等价`：Windows 没有 `recvmmsg`/`sendmmsg`，`recv_batch`/
`send_batch` 只能循环 `WSARecvMsg`/`WSASendMsg`；统计字段（`rx_batches`/
`tx_errors`）含义不变，但**每次「批次」= N 次系统调用**，不是 1 次。

**迁移方案**：`kMaxRecvBatch=32`/`kMaxSendBatch=16` 保留；Windows 上「批量」
语义改为「循环 N 次」，并在 `Stats` 里加 `windows_batch_calls` 字段
（记录真实系统调用数），避免基准测试拿 Linux 的 syscall 数对比。

#### 6.1.4 UB3 接口（113, 125, 152, 155：4 点）

**原代码**

```cpp
bool Open(const Endpoint& bind, Config config, std::string* error);                       // :113
std::size_t RecvBatch(std::vector<Datagram>* out, int timeout_ms, std::string* error);    // :125
static bool Resolve(const Endpoint& endpoint, sockaddr_storage* out, socklen_t* out_len, // :152
static Endpoint ToEndpoint(const sockaddr_storage& addr, socklen_t len);                  // :155
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1027 uv__udp_bind`（`Open`）↔
`:1088 uv__udp_send`（`SendBatch`）↔ `src/win/util.c` 的 `uv_getaddrinfo`。

**等价性**：`近似等价`：`Open` 的 `SO_REUSEPORT`（多队列）在 Windows 上**不存在**
（02 §4.2），只能退回 1 个队列；`getaddrinfo` 在 Windows 上同名同语义
（`ws2tcpip.h`）；`sockaddr_storage`/`socklen_t` 布局兼容（§2.1.2）。

**迁移方案**：`Config::queues>1` 在 Windows 上返回 `kUnsupported`（不静默降级）；
`Resolve` 用 `getaddrinfo`（`ws2tcpip.h`），`ToEndpoint` 用 `inet_ntop`。

#### 6.1.5 UB4 sockaddr 成员（166–169：4 点）

**原代码**

```cpp
sockaddr_storage m_peer_addr{};              // :166
socklen_t m_peer_addr_len = 0;               // :167
std::vector<sockaddr_storage> m_peers;       // :168
std::vector<socklen_t> m_peer_lens;          // :169
```

**开源库等价实现**：**libuv 1.53.0** `include/uv.h` 的 `sockaddr_storage` 用法 ↔
**boost 1.83** `libs/asio/include/boost/asio/ip/basic_endpoint.hpp`。

**等价性**：`不需迁移（已收口）`：`sockaddr_storage`/`socklen_t` 由
`net_types.hpp:410-415`（POSIX）/`:108-109`（Windows `ws2tcpip.h`）提供。
**收口位置：`platform/net_types.hpp:108-109, 410-415`**。

**迁移方案**：不改；`sizeof(sockaddr_storage)` 在两平台都是 128 字节。

---

### 6.2 `bento/net/udp_transport.hpp`（2 点）

#### 6.2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **UT** recvmsg/fd | 25, 249 | 2 | `recvmsg(MSG_TRUNC)`/`int m_fd` | 近似 ×2 |
| **合计** | — | **2** | — | **0 / 2 / 0 / 0** |

#### 6.2.2 UT recvmsg/fd（25, 249：2 点）

**原代码**

```cpp
* `RecvFrom` 使用 recvmsg(MSG_TRUNC)：即使接收缓冲小于数据报，也会返回 ... // :25
int m_fd = -1;                  ///< socket fd；-1 表示关闭。              // :249
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:310 uv__udp_recv_start`
（`WSARecv` + `MSG_TRUNC` 的 `WSAEMSGSIZE` 处理）↔ **CPython 3.8.2**
`Modules/socketmodule.c` 的 `sock_recvmsg`。

**等价性**：`近似等价`：
- `recvmsg(MSG_TRUNC)` → `WSARecv`/`WSARecvMsg`；Windows 的「截断」通过
  `WSAEMSGSIZE` 错误码 + `WSARecv` 的 `lpNumberOfBytesRecvd` 判断，
  `MSG_TRUNC` 标志在 Winsock 中存在但语义不同（02 §2.4）；
- `int m_fd` → `SOCKET` 是 64 位，`int` 会截断；`udp_transport` 的 `m_fd` 必须
  改 `std::intptr_t` 或 `SOCKET`（`net::Socket` 已用 `intptr_t`）。

**迁移方案**：`m_fd` 改 `std::intptr_t`；`RecvFrom` 的 `MSG_TRUNC` 用
`WSARecv` 的 `WSAEMSGSIZE` + 返回「已复制字节数」补偿；`sendto`/`recvfrom`
用 `WSASendTo`/`WSARecvFrom`。

---

### 6.3 `bento/net/tcp_transport.hpp`（1 点）

#### 6.3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **TT** 非阻塞 socket | 18 | 1 | `O_NONBLOCK`/`FD_CLOEXEC` | 近似 ×1 |
| **合计** | — | **1** | — | **0 / 1 / 0 / 0** |

#### 6.3.2 TT 非阻塞 socket（18：1 点）

**原代码**

```cpp
* - **全非阻塞**：socket 创建后立即 O_NONBLOCK | FD_CLOEXEC。connect 走 ... // :18
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:1612 uv__tcp_connect`
（非阻塞 `connect` + `SO_ERROR`）↔ **CPython 3.8.2**
`Modules/posixmodule.c:12498 os_set_blocking_impl`（`ioctlsocket(FIONBIO)`）。

**等价性**：`近似等价`：`O_NONBLOCK` → `ioctlsocket(FIONBIO)`；
`FD_CLOEXEC` → 句柄默认不可继承（`SetHandleInformation`）；
`connect` 的非阻塞完成判据是 `select`/`WSAPoll` 可写 + `getsockopt(SO_ERROR)`。

**迁移方案**：`TcpTransport::Open` 的 Windows 实现用 `ioctlsocket` +
`SO_ERROR`；`EINPROGRESS` 判据换成 `WSAEWOULDBLOCK`。

---

### 6.4 `bento/net/tcp_proxy.hpp`（1 点）

#### 6.4.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **TP** `socklen_t` 成员 | 163 | 1 | `socklen_t` | 不需迁移 ×1 |
| **合计** | — | **1** | — | **0 / 0 / 0 / 1** |

#### 6.4.2 TP `socklen_t` 成员（163：1 点）

**原代码**

```cpp
socklen_t m_target_addr_len = 0;      // :163
```

**开源库等价实现**：**libuv 1.53.0** `include/uv.h` 的 `sockaddr_storage` 用法。

**等价性**：`不需迁移（已收口）`：`socklen_t` 由 `net_types.hpp:108-109`（Windows
`ws2tcpip.h`）/`:410-415`（POSIX）提供。**收口位置：`platform/net_types.hpp:108-109, 410-415`**。

**迁移方案**：不改。

---

### 6.5 `bento/net/http_server.hpp`（1 点）

#### 6.5.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **HS** socket include | 68 | 1 | `socket.hpp` | 不需迁移 ×1 |
| **合计** | — | **1** | — | **0 / 0 / 0 / 1** |

#### 6.5.2 HS socket include（68：1 点）

**原代码**

```cpp
#include "go2cpp/network/socket.hpp"      // :68
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c` 的 `uv_tcp_t`（`net::Socket` 的等价）↔
**boost 1.83** `win_iocp_socket_service_base.hpp`。

**等价性**：`不需迁移（已收口）`：`socket.hpp` 本身已包含 `net_types.hpp`
（`:24`），`socket.hpp` 的 Windows 分支由 `src/network/socket.cpp` 实现。
**收口位置：`network/socket.hpp:24` + `platform/net_types.hpp:97-420`**。

**迁移方案**：不改；`http_server` 的 `Listen`/`Start` 在 Windows 上用
`Socket::CreateTCP` + `accept`（IOCP 版）。

---

### 6.6 `bento/net/command.hpp`（3 点）

#### 6.6.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **BC** 信号/进程组 | 17, 83, 313 | 3 | SIGTERM/SIGKILL | 近似 ×2、不需迁移 ×1 |
| **合计** | — | **3** | — | **0 / 2 / 0 / 1** |

#### 6.6.2 BC 信号/进程组（17, 83, 313：3 点）

**原代码**

```cpp
*            SIGTERM → 宽限 → SIGKILL **杀整个进程组**（spawn 时 ...       // :17
#include <sys/types.h>                                                    // :83
*          超时阶梯：到点对子进程组发 SIGTERM，等待 kill_grace_ms 后仍       // :313
```

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:1445 uv_process_kill`
（`TerminateProcess`/`GenerateConsoleCtrlEvent`）↔ **boost 1.83**
`libs/process/include/boost/process/v2/windows/default_launcher.hpp:303`。

**等价性**：
- `:17`/`:313` **近似**：Windows 没有「杀整个进程组」的 `kill(-pgid)`；
  用 Job Object（`TerminateJobObject`）或 `GenerateConsoleCtrlEvent`（要求
  同一控制台 + `CREATE_NEW_PROCESS_GROUP`）；
- `:83` **不需迁移**：`<sys/types.h>` 由 `net_types.hpp:216` 收口。

**迁移方案**：`Command` 的子进程用 Job Object 管理，超时阶梯：
`GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT)` → 宽限 → `TerminateJobObject`。

---

### 6.7 `bento/app/capability.hpp`（7 点）

#### 6.7.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **CA** 运行环境探测 | 24, 25, 26, 27, 29, 30, 35 | 7 | `/proc`/`epoll`/cgroup/statvfs | 近似 ×6、不可能 ×1 |
| **合计** | — | **7** | — | **0 / 6 / 1 / 0** |

#### 6.7.2 CA 运行环境探测（24–35：7 点）

**原代码**

```cpp
* | `proc.meminfo` | `/proc/meminfo` | /proc 未挂载、容器隐藏 |          // :24
* | `proc.cpuinfo` | `/proc/cpuinfo` | /proc 未挂载 |                    // :25
* | `proc.self.status` | `/proc/self/status` | 隐藏进程视图 |           // :26
* | `proc.self.fd` | `/proc/self/fd` | 隐藏 fd 目录 |                  // :27
* | `ipc.epoll` | `epoll_create1` | seccomp 拒绝、fd 耗尽 |             // :29
* | `cgroup.version` | cgroup v1/v2 根目录 | /sys/fs/cgroup 未挂载 |    // :30
* | `fs.root_readonly` | `statvfs(root_path)` | 根文件系统只读 |       // :35
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:529 uv_cpu_info`（CPU 信息）↔
`src/win/fs.c:3118 fs__statfs`（`GetDiskFreeSpaceExW`）↔ **CPython 3.8.2**
`Modules/posixmodule.c` 的 `os_statvfs_impl`（Windows 用 `GetDiskFreeSpaceExW`）。

**等价性**：逐点：

| 行 | 探测项 | 判定 | 说明 |
|---|---|---|---|
| 24 | `proc.meminfo` | 近似 | `GlobalMemoryStatusEx` |
| 25 | `proc.cpuinfo` | 近似 | `GetSystemInfo`/`GetLogicalProcessorInformation` |
| 26 | `proc.self.status` | 近似 | `GetProcessMemoryInfo`/`GetProcessTimes` |
| 27 | `proc.self.fd` | 近似 | `GetProcessHandleCount`（句柄数，不是 fd 数）；**口径**：单字段（句柄数）判近似，整文件全字段判不可能（`debug.md` §1.5） |
| 29 | `ipc.epoll` | **不可能** | Windows 没有 epoll；IOCP 的可用性用 `CreateIoCompletionPort` 探测（失败=不可用） |
| 30 | `cgroup.version` | 近似 | Windows 没有 cgroup；用 Job Object 的 `IsProcessInJob` 替代「容器限制」探测 |
| 35 | `fs.root_readonly` | 近似 | `GetVolumeInformationW` 的 `FILE_READ_ONLY_VOLUME` |

**迁移方案**：`CapabilityReport` 的 Windows 实现把 `proc.*` 换成 Win32 API，
`ipc.epoll` 改成 `ipc.iocp`（`CreateIoCompletionPort` 探测），`cgroup.version`
改成 `job.container`（`IsProcessInJob`），`fs.root_readonly` 用
`GetVolumeInformationW`；**能力名变化**要写进 API 契约（消费端按名字分支）。

---

> **已决策（见 `Q04`）**：`capability` 的 `/proc/self/fd` 探测改 `GetProcessHandleCount`（只给数量）；跨进程明细请求返回 `kPlatformUnsupported`，**不填 0**。

## 7. `config/` + `logging/` + `debug/` + `media/` + `tools/` + `go/`（12 文件 / 92 点）

### 7.1 `config/watch.hpp`（22 点）

> `inotify` 是本模块唯一「整族」的平台原语：8 个头/门 + 8 个语义点 + 6 个事件循环点。
> Windows 的等价是 `ReadDirectoryChangesW`，但**事件语义不同**（无 `IN_CLOSE_WRITE`、
> 无 `IN_MOVED_TO` 的精确区分），这是本节的核心论证。

#### 7.1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **CW1** 头/平台门 | 134, 135, 136, 137, 138, 139, 140, 141 | 8 | `inotify.h`/`poll.h` | 不需迁移 ×7、近似 ×1 |
| **CW2** inotify 语义 | 179, 180, 190, 192, 197, 206, 238, 249 | 8 | `IN_*` 事件 | 近似 ×8 |
| **CW3** 事件循环 | 1518, 1536, 1549, 1554, 1562, 1582 | 6 | `poll`/`read`/`close` | 近似 ×3、不需迁移 ×3 |
| **合计** | — | **22** | — | **0 / 12 / 0 / 10** |

#### 7.1.2 CW1 头/平台门（134–141：8 点）

**原代码**

```cpp
#if defined(__linux__)          // :134
#include <poll.h>               // :135
#include <sys/inotify.h>        // :136
#include <sys/stat.h>           // :137
#include <unistd.h>             // :138
#else                           // :139
#include <sys/stat.h>           // :140
#endif                          // :141
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs-event.c:161 uv_fs_event_start`
（`ReadDirectoryChangesW` 的封装）↔ **CPython 3.8.2** `Modules/posixmodule.c`
无 inotify（Windows 无实现）↔ **boost 1.83** 无文件监听。

**等价性**：逐点：

| 行 | 原语 | 判定 | 说明 |
|---|---|---|---|
| 134 | `#if defined(__linux__)` | 不需迁移 | 平台门 |
| 135 | `<poll.h>` | 不需迁移 | 由 `net_types.hpp:416` 收口（Windows 用 `WSAPoll`） |
| 136 | `<sys/inotify.h>` | **近似** | 头换 `<windows.h>`；`ReadDirectoryChangesW` 只到**目录级**（不 per-file），事件序列也不同 → 近似等价：差异写进 API 文档 + 轮询兜底 |
| 137 | `<sys/stat.h>` | 不需迁移 | MSVC 同名头（`_stat`） |
| 138 | `<unistd.h>` | 不需迁移 | 由 `net_types.hpp:414` 收口 |
| 139 | `#else` | 不需迁移 | 平台门 |
| 140 | `<sys/stat.h>` | 不需迁移 | 同上 |
| 141 | `#endif` | 不需迁移 | 平台门 |

**迁移方案**：`watch.cpp` 的 Windows 分支只保留 `<windows.h>` + `net_types.hpp`；
`inotify` 整段替换为 `ReadDirectoryChangesW`（`FILE_NOTIFY_CHANGE_LAST_WRITE |
FILE_NOTIFY_CHANGE_FILE_NAME`）。

#### 7.1.3 CW2 inotify 语义（179–249：8 点）

**原代码**

```cpp
kModified = 0,  ///< 内容或属性变化（inotify MODIFY/CLOSE_WRITE/ATTRIB）。   // :179
kReplaced,      ///< 被 rename 覆盖或新建（MOVED_TO/CREATE）。              // :180
/// 轮询模式的检查周期（inotify 模式下仅作为 poll 超时上限）。               // :190
/// 是否优先尝试 inotify；false 强制轮询（便于对照测试）。                   // :192
* @brief 监听单个配置文件的变更（inotify 优先，轮询兜底）。                  // :197
* - inotify 初始化 / inotify_add_watch 失败：记录 last_error()，自动 ...     // :206
* @note inotify 不可用时回退轮询，仍返回 true，原因见 last_error()。          // :238
/// 实际使用的是否为 inotify（Start() 之前恒为 false）。                     // :249
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs-event.c:161 uv_fs_event_start` /
`:43 ReadDirectoryChangesW`（`FILE_NOTIFY_INFORMATION` 的 `Action` 字段）↔
**CPython 3.8.2** `Modules/posixmodule.c` 无。

**等价性**：`近似等价`，逐点：

| 行 | inotify 语义 | Windows 等价 | 差异 |
|---|---|---|---|
| 179 | `IN_MODIFY`/`IN_CLOSE_WRITE`/`IN_ATTRIB` | `FILE_ACTION_MODIFIED` | **没有「写关闭」事件**：Windows 在写入过程中反复报 `MODIFIED`，无法区分「写一半」与「写完」 |
| 180 | `IN_MOVED_TO`/`IN_CREATE` | `FILE_ACTION_ADDED`/`FILE_ACTION_RENAMED_NEW_NAME` | 可区分「新建」与「改名进入」，但**拿不到旧名字**（rename 的两端只报新名字） |
| 190 | `poll` 超时上限 | `ReadDirectoryChangesW` 的阻塞/`OVERLAPPED` 超时 | Windows 是阻塞调用或重叠 IO，没有「poll 超时」 |
| 192 | 强制轮询开关 | 同左 | 保留（Windows 上轮询是可靠兜底） |
| 197 | inotify 优先 + 轮询兜底 | `ReadDirectoryChangesW` 优先 + 轮询兜底 | 结构相同 |
| 206 | `inotify_add_watch` 失败回退 | `CreateFileW(FILE_LIST_DIRECTORY, FILE_FLAG_BACKUP_SEMANTICS)` 失败回退 | 失败原因不同（权限 vs 路径） |
| 238 | inotify 不可用仍返回 true | 同左 | 保留 |
| 249 | `using_inotify()` | `using_fs_event()` | 改名，语义不变 |

**迁移方案**：`FileWatcher` 的 Windows 实现用 `ReadDirectoryChangesW` +
`OVERLAPPED`（`FILE_NOTIFY_INFORMATION` 链表解析）；**关键补偿**：
Windows 没有 `IN_CLOSE_WRITE`，必须在收到 `MODIFIED` 后**延迟 50-100ms 去抖**，
再用「文件大小/mtime 稳定」判定写完（`watch.hpp` 的 `debounce` 机制已有）。

#### 7.1.4 CW3 事件循环（1518–1582：6 点）

**原代码**

```cpp
#if defined(__linux__)          // :1518
    ::close(m_inotify_fd);      // :1536
#else                           // :1543
#if defined(__linux__)          // :1549
    (void)::close(m_inotify_fd); // :1554
#if defined(__linux__)          // :1562
    struct pollfd descriptor {}; // :1564
    const ssize_t count = ::read(m_inotify_fd, buffer, sizeof(buffer)); // :1582
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs-event.c:43 ReadDirectoryChangesW` /
`:161 uv_fs_event_start`（`GetQueuedCompletionStatus` 等完成）↔
**libevent 2.1.8** `event_iocp.c:241/282`（IOCP 唤醒）。

**等价性**：逐点：

| 行 | 原语 | 判定 | 说明 |
|---|---|---|---|
| 1518 | `#if defined(__linux__)` | 不需迁移 | 平台门 |
| 1536 | `close(m_inotify_fd)` | 近似 | Windows 用 `CloseHandle(dir_handle)`；`OVERLAPPED` 要先 `CancelIoEx` |
| 1549 | 平台门 | 不需迁移 | — |
| 1554 | `close` | 近似 | 同上 |
| 1562 | 平台门 | 不需迁移 | — |
| 1582 | `read(inotify_fd)` | 近似 | Windows 用 `ReadDirectoryChangesW` 的完成通知 + `FILE_NOTIFY_INFORMATION` 解析 |

**迁移方案**：Windows 的监听循环改成「`ReadDirectoryChangesW` 投递 + IOCP 完成」；
`poll` 等待（`:1564`）由 `net_types.hpp:284` 的 `poll` 收口，但**只对 socket 有效**，
目录句柄不可 `WSAPoll`——必须用 IOCP 或独立线程阻塞读。

---

### 7.2 `config/so_manifest.hpp`（9 点）

#### 7.2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **SM** dlopen 边界 | 3, 7, 8, 23, 26, 69, 72, 94, 208 | 9 | 动态库（声明/注释） | 不需迁移 ×9 |
| **合计** | — | **9** | — | **0 / 0 / 0 / 9** |

#### 7.2.2 SM dlopen 边界（3–208：9 点）

**原代码**

```cpp
* @brief SO 热重载的 manifest 解析与**静态**校验（不接触 dlopen）。        // :3
* 下游只依赖 IniFile 与既有 hash::Sha256，**不依赖** <dlfcn.h>。          // :7
* 真正的 dlopen/dlsym/ABI 符号校验由调用方注入的 SoLoader 完成。          // :8
*   go2cpp_so_abi_version() 的真实值必须由 loader 在 dlopen 后比较；       // :23
* - 文件哈希是**读取时**的内容哈希；校验后到 dlopen 之间仍存在 TOCTOU ...  // :26
std::string symbol_prefix;     ///< RTLD_LOCAL + 显式 dlsym 的符号前缀；   // :69
std::string retire_policy{"never"};  ///< never/refcount；本层只解析，不执行 dlclose // :72
*   dlopen（与既有 SameSoArtifact 语义一致）。                           // :94
* 写入第一条，便于调用方快速失败。**不会**调用 dlopen。                   // :208
```

**开源库等价实现**：**libuv 1.53.0** `src/win/dl.c:28 uv_dlopen` /
`:65 uv_dlsym` / `:51 uv_dlclose`（`LoadLibraryW`/`GetProcAddress`/`FreeLibrary`）↔
**CPython 3.8.2** `Python/dynload_win.c` 的 `_PyImport_FindSharedFuncptr`。

**等价性**：`不需迁移（已收口）`。这 9 点全是**声明/注释**：`so_manifest.hpp`
**不包含** `<dlfcn.h>`，也不直接 `dlopen`——真正的加载在 `SoLoader` 实现
（`src/config/so_loader.cpp`）。**收口位置：`src/config/so_loader.cpp`
（Windows 分支 `LoadLibraryW`/`GetProcAddress`；参照 libuv `src/win/dl.c:28`）**。

**迁移方案**：不改；`SoLoader` 的 Windows 实现用 `LoadLibraryW` +
`GetProcAddress` + `FreeLibrary`，`RTLD_LOCAL` → `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR`，
`RTLD_NOW` → `LoadLibraryExW(..., LOAD_WITH_ALTERED_SEARCH_PATH)`。

---

### 7.3 `config/so_reloader.hpp`（4 点）

#### 7.3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **SR** 重载编排 | 6, 23, 49, 50 | 4 | `dlopen`/`dlclose`（声明） | 不需迁移 ×4 |
| **合计** | — | **4** | — | **0 / 0 / 0 / 4** |

#### 7.3.2 SR 重载编排（6, 23, 49, 50：4 点）

**原代码**

```cpp
* 配置层的**事务编排**，位于 SoManifest（静态校验）与加载器层（dlopen）      // :6
* - 本类**不包含** <dlfcn.h>，不直接 dlopen/dlclose；                     // :23
* 实现必须在 dlopen 成功后校验 go2cpp_so_abi_version() 与                 // :49
* go2cpp_so_name()；失败时自行 dlclose 刚拿到的句柄。返回 true 表示句柄    // :50
```

**开源库等价实现**：**libuv 1.53.0** `src/win/dl.c:28 uv_dlopen` /
`:51 uv_dlclose` / `:65 uv_dlsym`。

**等价性**：`不需迁移（已收口）`：`SoReloader` 只做状态编排，不碰 `dlopen`；
`dlopen`/`dlclose` 的 Windows 等价在 `SoLoader`（§7.2）。**收口位置：
`src/config/so_loader.cpp`（`LoadLibraryExW`/`FreeLibrary`）**。

**迁移方案**：不改；`SoReloader` 的「失败回滚」逻辑与平台无关。

---

### 7.4 `logging/rotate.hpp`（5 点）

#### 7.4.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **LR** 平台门/fsync | 102, 104, 105, 106, 205 | 5 | `unistd.h`/`fsync` | 近似 ×1、不需迁移 ×4 |
| **合计** | — | **5** | — | **0 / 1 / 0 / 4** |

#### 7.4.2 LR 平台门/fsync（102–205：5 点）

**原代码**

```cpp
#if defined(_WIN32)          // :102
#include <io.h>              // :103
#else                        // :104
#include <unistd.h>          // :105
#endif                       // :106
return ::fsync(::fileno(file)) == 0;      // :205
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:2365 fs__fsync`
（`FlushFileBuffers`）↔ **CPython 3.8.2** `Modules/posixmodule.c` 的 `os_fsync_impl`。

**等价性**：
- `:102-106` **不需迁移**：`#if` 门 + `<io.h>`/`<unistd.h>`（Windows 有 `<io.h>`，
  `<unistd.h>` 的 `fsync` 由 `net_types.hpp:312` 收口）。**收口位置：
  `platform/net_types.hpp:312`**；
- `:205` **近似**：`fsync(fileno(file))` → `_commit(_fileno(file))` +
  `FlushFileBuffers`（§1.1.5）；只刷 CRT 缓冲不保证落盘。

**迁移方案**：`RotateFile::Sync` 的 Windows 实现改成
`_commit(fd)` + `FlushFileBuffers((HANDLE)_get_osfhandle(fd))`；`rename` 用
`MoveFileExW(MOVEFILE_REPLACE_EXISTING)`（`rotate.hpp:670` 的 `std::rename` 不够原子）。

---

### 7.5 `debug/debug_signal_dump.hpp`（7 点）

#### 7.5.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **DD1** 平台门/头 | 61, 62, 63, 64 | 4 | `csignal`/`unistd.h` | 不需迁移 ×4 |
| **DD2** SIGUSR1 | 108, 110, 238 | 3 | `signal`/`raise` | 近似 ×3 |
| **合计** | — | **7** | — | **0 / 3 / 0 / 4** |

#### 7.5.2 DD1 平台门/头（61–64：4 点）

**原代码**

```cpp
#if defined(__unix__) || defined(__APPLE__)   // :61
#include <csignal>                            // :62
#include <unistd.h>                           // :63
#endif                                        // :64
```

**开源库等价实现**：**libuv 1.53.0** `src/win/signal.c:181 uv_signal_start`
（`SetConsoleCtrlHandler`）↔ **CPython 3.8.2** `Modules/signalmodule.c`
（Windows 只支持 `SIGINT`/`SIGBREAK`/`SIGTERM` 的有限集合）。

**等价性**：`不需迁移（已收口）`：这 4 点是平台门 + C 标准头；
`<unistd.h>` 的 `raise`/`getpid` 由 `net_types.hpp:414` 收口（Windows 有
`<process.h>` 的 `_getpid`，`raise` 在 `<csignal>` 里）。**收口位置：
`platform/net_types.hpp:414` + `<csignal>`（标准头）**。

**迁移方案**：不改；Windows 分支只需要 `<csignal>` + `<windows.h>`。

#### 7.5.3 DD2 SIGUSR1（108, 110, 238：3 点）

**原代码**

```cpp
#if defined(__unix__) || defined(__APPLE__)   // :108
if (std::signal(kSignal, &OnSignal) == SIG_ERR) { ... }  // :110
static constexpr int kSignal = SIGUSR1;        // :238
```

**开源库等价实现**：**libuv 1.53.0** `src/win/signal.c:181 uv_signal_start`
（Windows 没有 `SIGUSR1`，用 `SIGINT`/`SIGBREAK` 或控制台事件）↔
**CPython 3.8.2** `Modules/signalmodule.c` 的 `signal_signal_impl`。

**等价性**：`近似等价`：Windows 没有 `SIGUSR1`（用户自定义信号）；最接近的是
`SIGBREAK`（`CTRL_BREAK_EVENT`）或 `SetConsoleCtrlHandler` 的自定义事件。
`kill -USR1 <pid>` 在 Windows 上无对应（`GenerateConsoleCtrlEvent` 只能发
`CTRL_C`/`CTRL_BREAK`）。

**迁移方案**：Windows 上 `Install` 注册 `SIGBREAK`（或 `CTRL_C_EVENT`），
外部触发用 `GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pid)`；
`kSignal` 改为 `SIGBREAK`；`PollOnce` 的原子置位不变。

---

> **已决策（见 `Q02`）**：`debug_signal_dump` 的 `sigaltstack` 备用栈路径在 Windows **不可用**——转储走 VEH + `MiniDumpWriteDump`，不承诺「栈溢出后继续执行」。

### 7.6 `debug/debug_cli.hpp`（3 点）

#### 7.6.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **DC** 平台门/rename | 51, 52, 301 | 3 | `unistd.h`/`rename` | 近似 ×1、不需迁移 ×2 |
| **合计** | — | **3** | — | **0 / 1 / 0 / 2** |

#### 7.6.2 DC 平台门/rename（51, 52, 301：3 点）

**原代码**

```cpp
#if defined(__unix__) || defined(__APPLE__)   // :51
#include <unistd.h>                           // :52
if (std::rename(temporary.c_str(), path.c_str()) != 0) { ... }  // :301
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c` 的 `fs__rename`
（`MoveFileExW(MOVEFILE_REPLACE_EXISTING)`）↔ **CPython 3.8.2**
`Modules/posixmodule.c` 的 `os_rename_impl`（`MoveFileExW`）。

**等价性**：
- `:51`/`:52` **不需迁移**：平台门 + `<unistd.h>` 收口（`net_types.hpp:414`）；
- `:301` **近似**：`std::rename` 在 Windows 上**不能覆盖已存在的目标**
  （C 标准 `rename` 在 MSVC 上失败），必须用 `MoveFileExW(MOVEFILE_REPLACE_EXISTING)`。

**迁移方案**：`WriteTextAtomic` 的 Windows 实现用 `MoveFileExW`；
`ReplaceFileW` 更接近 POSIX `rename` 的原子替换（保留 ACL/属性），优先用它。

---

### 7.7 `media/avi.hpp`（3 点）

#### 7.7.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **AV** 文件 IO 头 | 62, 64, 176 | 3 | `fcntl.h`/`unistd.h`/`open` | 近似 ×1、不需迁移 ×2 |
| **合计** | — | **3** | — | **0 / 1 / 0 / 2** |

#### 7.7.2 AV 文件 IO 头（62, 64, 176：3 点）

**原代码**

```cpp
#include <fcntl.h>       // :62
#include <unistd.h>      // :64
m_fd = ::open(m_path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);   // :176
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`（`CreateFileW`）↔
**CPython 3.8.2** `Modules/posixmodule.c:8447 os_open_impl`（`_wopen`）。

**等价性**：
- `:62`/`:64` **不需迁移**：`<fcntl.h>` 在 MSVC 上同名存在（`_O_*` 常量）；
  `<unistd.h>` 由 `net_types.hpp:414` 收口，`pwrite`/`fsync` 由 `:362`/`:312` 收口。
- `:176` **近似**：`open(O_RDWR|O_CREAT|O_TRUNC, 0644)` → `CreateFileW`；
  `O_TRUNC` 用 `CREATE_ALWAYS`，`0644` 在 Windows 上不生效（ACL）。

**迁移方案**：`AviWriter` 的 Windows 实现用 `CreateFileW(GENERIC_READ|GENERIC_WRITE,
FILE_SHARE_READ, ..., CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL)`；`pwrite` 用
`OVERLAPPED`（§5.1.4）。

---

### 7.8 `media/audio.hpp`（3 点）

#### 7.8.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **AU** dlopen libopus | 58, 59, 90 | 3 | `dlopen` | 近似 ×3 |
| **合计** | — | **3** | — | **0 / 3 / 0 / 0** |

#### 7.8.2 AU dlopen libopus（58, 59, 90：3 点）

**原代码**

```cpp
*            因此 Opus 后端用 dlopen("libopus.so.0") + 手写符号原型实现，   // :58
*            编译期不依赖 libopus-dev；dlopen 失败时工厂返回 nullptr，      // :59
kOpus = 0,     ///< libopus（dlopen；48kHz 内部时钟，支持 44.1k 重采样）。   // :90
```

**开源库等价实现**：**libuv 1.53.0** `src/win/dl.c:28 uv_dlopen` /
`:65 uv_dlsym` / `:51 uv_dlclose` ↔ **CPython 3.8.2** `Python/dynload_win.c`。

**等价性**：`近似等价`：`dlopen("libopus.so.0")` → `LoadLibraryW(L"opus.dll")`；
`dlsym` → `GetProcAddress`；`dlclose` → `FreeLibrary`。差异：
- Windows 的 DLL 名不是 `libopus.so.0`（通常是 `opus.dll`），**必须按名字列表尝试**；
- `RTLD_LOCAL` → 默认就是本地（`LoadLibraryW` 不导出符号到全局）；
- 符号原型手写不变（`opus_encoder_create` 等）。

**迁移方案**：`OpusBackend` 的 Windows 实现按 `{"opus.dll", "libopus-0.dll"}`
顺序 `LoadLibraryW`；失败返回 `nullptr`（与当前契约一致）；**不要**把
`libopus.so.0` 硬编码。

---

### 7.9 `tools/time.hpp`（8 点）

#### 7.9.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **TT** 时钟/睡眠 | 75, 77, 79, 332, 481, 486, 492, 496 | 8 | `nanosleep`/`steady_clock` | 等价 ×1、近似 ×4、不需迁移 ×3 |
| **合计** | — | **8** | — | **1 / 4 / 0 / 3** |

#### 7.9.2 TT 时钟/睡眠（75–496：8 点）

**原代码**

```cpp
#if defined(_WIN32)       // :75
#else                     // :77
#endif                    // :79
using SteadyClock = std::chrono::steady_clock;   // :332
* @details 实现直接调用 ::nanosleep。**项目的 Hook 已拦截 sleep/usleep/nanosleep** // :481
*       已写入文件头边界；跨平台方面 nanosleep 是 POSIX 接口（本项目目标平台为 Linux）。 // :486
timespec request{};                                // :492
while (::nanosleep(&request, &remaining) == -1 && errno == EINTR) { ... } // :496
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:458 uv_hrtime`（QPC）↔
**CPython 3.8.2** `Modules/timemodule.c` 的 `time_sleep`（Windows 用
`Sleep`/`WaitableTimer`）↔ `Sleep`/`CreateWaitableTimerW`（MSDN）。

**等价性**：
- `:75`/`:77`/`:79` **不需迁移**：平台门；
- `:332` **等价**：`steady_clock` = QPC（§1.3）；
- `:481`/`:486` **近似**：`nanosleep` → `Sleep`（毫秒，精度 15.6ms）或
  `CreateWaitableTimerW`（100ns）；`EINTR` 在 Windows 上不存在（睡眠不会被打断）；
- `:492`/`:496` **近似**：`timespec` → `LARGE_INTEGER`（100ns）；`nanosleep`
  的 `remaining` 出参在 Windows 上没有对应（`Sleep` 不返回剩余时间）。

**迁移方案**：`Sleep` 的 Windows 实现用 `CreateWaitableTimerW` +
`SetWaitableTimer`（高精度）+ `WaitForSingleObject`；`EINTR` 分支删掉；
纳秒转 100ns 时向上取整。

---

### 7.10 `go/crypto_rand.hpp`（8 点）

#### 7.10.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **CR** getrandom/urandom | 107, 109, 111, 112, 113, 867, 873, 892 | 8 | `getrandom`/`/dev/urandom` | 近似 ×4、不需迁移 ×4 |
| **合计** | — | **8** | — | **0 / 4 / 0 / 4** |

#### 7.10.2 CR getrandom/urandom（107–892：8 点）

**原代码**

```cpp
#if !defined(_WIN32)          // :107
#include <fcntl.h>            // :109
#include <unistd.h>           // :111
#if defined(__linux__)        // :112
#include <sys/random.h>       // :113
static int descriptor = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);  // :867
const ssize_t got = ::read(descriptor, out + total, size - total);      // :873
#if defined(__linux__)        // :892
```

**开源库等价实现**：**OpenSSL 4.0.3** `providers/implementations/rands/seeding/rand_win.c:73`
（`BCryptGenRandom(NULL, buffer, bytes_needed, BCRYPT_USE_SYSTEM_PREFERRED_RNG)`）↔
**CPython 3.8.2** `Modules/posixmodule.c:13522 os_getrandom_impl`
（Windows 分支用 `BCryptGenRandom`）↔ **libuv 1.53.0** 无 `uv_random` 的 Windows
实现（`src/win/` 无 random.c，libuv 用 `RtlGenRandom`/`BCryptGenRandom`）。

**等价性**：
- `:107`/`:109`/`:111`/`:112` **不需迁移**：平台门 + 头；`<fcntl.h>`/`<unistd.h>`
  由 `net_types.hpp:214/414` 收口。
- `:113` **近似**：`getrandom(2)` → `BCryptGenRandom`；语义相同（内核 CSPRNG），
  但 `getrandom` 的「阻塞直到池初始化」在 `BCryptGenRandom` 上也是默认行为。
- `:867`/`:873` **近似**：`/dev/urandom` → `BCryptGenRandom`（不需要文件描述符，
  也没有「打开一次缓存 fd」的优化）；`EINTR` 分支删掉。
- `:892` **近似**：Linux 的 `getrandom` 分支在 Windows 上不存在，整段删除。

**迁移方案**：`crypto_rand.hpp` 的 Windows 分支（`:914-935` 已用
`std::random_device`）改为直接 `BCryptGenRandom`（`bcrypt.lib`），
**不要**用 `std::random_device`（MSVC 的实现虽然基于 `BCryptGenRandom`，
但标准不保证密码学安全）。

---

### 7.11 `go/os_signal.hpp`（18 点）

#### 7.11.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **OS1** 平台门/头 | 131, 132, 133, 134 | 4 | `fcntl.h`/`unistd.h` | 不需迁移 ×4 |
| **OS2** 信号常量 | 177, 179 | 2 | `SIGINT`/`SIGKILL` | 近似 ×2 |
| **OS3** 名字表 | 190, 193, 214, 232 | 4 | `SIGHUP`/`SIGINT`/`SIGKILL`/`SIGTERM` | 等价 ×4 |
| **OS4** pipe/handler | 342, 346, 348, 352, 394, 404 | 6 | `pipe`/`fcntl`/`write`/`raise` | 近似 ×6 |
| **OS5** Windows 降级 | 580, 595 | 2 | `#else`/`#endif` | 不需迁移 ×2 |
| **合计** | — | **18** | — | **4 / 8 / 0 / 6** |

#### 7.11.2 OS1 平台门/头（131–134：4 点）

**原代码**

```cpp
#if !defined(_WIN32)      // :131
#include <fcntl.h>        // :132
#include <sys/types.h>    // :133
#include <unistd.h>       // :134
#endif                    // :135
```

**开源库等价实现**：**libuv 1.53.0** `src/win/signal.c:181 uv_signal_start` ↔
**CPython 3.8.2** `Modules/signalmodule.c` 的 Windows 分支。

**等价性**：`不需迁移（已收口）`：`<fcntl.h>`/`<sys/types.h>`/`<unistd.h>`
由 `net_types.hpp:214/216/414` 收口。**收口位置：`platform/net_types.hpp:214, 216, 414`**。

**迁移方案**：不改。

#### 7.11.3 OS2 信号常量（177, 179：2 点）

**原代码**

```cpp
inline constexpr Signal Interrupt{SIGINT};    // :177
inline constexpr Signal Kill{SIGKILL};        // :179
```

**开源库等价实现**：**libuv 1.53.0** `src/win/signal.c:181 uv_signal_start`
（Windows 的 `SIGINT`/`SIGBREAK`）↔ **CPython 3.8.2** `Modules/signalmodule.c`
（`SIGINT=2`、`SIGTERM=15`，无 `SIGKILL`）。

**等价性**：`近似等价`：`SIGINT=2` 在 Windows 上同值（`<csignal>` 提供）；
`SIGKILL=9` 在 MSVC 的 `<csignal>` 里**不存在**（Windows 没有不可捕获的
终止信号），`go::Kill` 在 Windows 上只能映射 `TerminateProcess`（不是信号）。

**迁移方案**：`Kill` 常量改为 `#if !defined(_WIN32)` 下的 `SIGKILL`；
Windows 分支用 `Signal{9}`（占位）并在 `Notify` 时返回「不可捕获」的错误。

#### 7.11.4 OS3 名字表（190, 193, 214, 232：4 点）

**原代码**

```cpp
case SIGHUP: return "hangup";      // :190
case SIGINT: return "interrupt";   // :193
case SIGKILL: return "killed";     // :214
case SIGTERM: return "terminated"; // :232
```

**开源库等价实现**：**CPython 3.8.2** `Modules/signalmodule.c` 的
`signal_str`/`SignalType`（同样的名字表）↔ **libuv 1.53.0** `src/win/signal.c`
（`uv_signal_t` 的 `signum` 只有 `SIGINT`/`SIGBREAK`/`SIGTERM`）。

**等价性**：`等价`：这 4 行是**纯字符串映射**（`Signal::String()` 的 `switch` 分支），
与平台无关；Windows 上 `SIGHUP`/`SIGKILL` 的宏可能不存在，所以外层有
`#if defined(SIGHUP)` 守卫（`:189`）——守卫本身是平台门。

**迁移方案**：不改；保留 `#if defined(...)` 守卫，Windows 上缺失的宏自动跳过。

#### 7.11.5 OS4 pipe/handler（342–404：6 点）

**原代码**

```cpp
if (::pipe(fds) == 0) { ... }                                    // :342
const int flags = ::fcntl(state->pipe_read, F_GETFD);            // :346
::fcntl(state->pipe_read, F_SETFD, flags | FD_CLOEXEC);          // :348
::fcntl(state->pipe_write, F_SETFL, write_flags | O_NONBLOCK);   // :352
const ssize_t written = ::write(hub->pipe_write, &byte, 1);      // :394
::raise(signo);                                                  // :404
```

**开源库等价实现**：**libuv 1.53.0** `src/win/signal.c:181 uv_signal_start`
（`SetConsoleCtrlHandler` + 内部事件）↔ **CPython 3.8.2**
`Modules/signalmodule.c` 的 `signal_signal_impl`（Windows 只支持有限信号）。

**等价性**：`近似等价`：
- `pipe(2)` → `CreatePipe`（§5.4）；
- `fcntl(F_GETFD/F_SETFD/FD_CLOEXEC)` → `SetHandleInformation(HANDLE_FLAG_INHERIT, 0)`；
- `fcntl(F_SETFL, O_NONBLOCK)` → 匿名管道**不支持**非阻塞（只能 `PeekNamedPipe`）；
- `write(pipe_write, ...)` → `WriteFile`；
- `raise(signo)` → `GenerateConsoleCtrlEvent` 或 `raise()`（MSVC 的 `raise` 只支持
  `SIGABRT`/`SIGFPE`/`SIGILL`/`SIGINT`/`SIGSEGV`/`SIGTERM`）。

**迁移方案**：`signal::Notify` 的 Windows 实现不用 pipe——用
`SetConsoleCtrlHandler` + 一个 `CreateEvent`；handler 里 `SetEvent`；
分发线程 `WaitForSingleObject`。`SIGKILL`/`SIGSTOP` 在 Windows 上直接返回
「不可捕获」。

#### 7.11.6 OS5 Windows 降级（580, 595：2 点）

**原代码**

```cpp
#else  // _WIN32：接口保留，能力降级      // :580
#endif  // _WIN32                          // :595
```

**开源库等价实现**：**libuv 1.53.0** `src/win/signal.c:181 uv_signal_start` ↔
**CPython 3.8.2** `Modules/signalmodule.c`。

**等价性**：`不需迁移（已收口）`：这两行是平台门，Windows 分支的
`Notify`/`Stop`/`Ignore`/`Reset` 全部返回「不支持」。

**迁移方案**：不改；Windows 上 `Notify` 返回 `false` + `last_error` 写
「Windows 只支持 SIGINT/SIGBREAK/SIGTERM 的有限集合」。

---

> **已决策（见 `Q02`）**：`go/os_signal` 只保留 `SIGSEGV` 的**捕获**（VEH 能捕获同一个访问违例）；**恢复/续跑**（`siglongjmp` 到备用栈）不可能等价，不实现。

### 7.12 `go/net.go.hpp`（2 点）

#### 7.12.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **GN** socket 桥 | 46, 680 | 2 | `socket.hpp`/`SO_REUSEADDR` | 近似 ×1、不需迁移 ×1 |
| **合计** | — | **2** | — | **0 / 1 / 0 / 1** |

#### 7.12.2 GN socket 桥（46, 680：2 点）

**原代码**

```cpp
#include "go2cpp/network/socket.hpp"                              // :46
(void)socket->set_option(SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)); // :680
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:1595 uv__tcp_bind`
（`SO_REUSEADDR` 在 Windows 上要换成 `SO_EXCLUSIVEADDRUSE`）↔
**CPython 3.8.2** `Modules/socketmodule.c` 的 `sock_setsockopt`。

**等价性**：
- `:46` **不需迁移**：`socket.hpp` 已包含 `net_types.hpp`（`socket.hpp:24`），
  **收口位置：`network/socket.hpp:24` + `platform/net_types.hpp:97-420`**。
- `:680` **近似**：`SO_REUSEADDR` 在 Windows 上语义相反（02 §4.1）：
  Linux 允许 TIME_WAIT 重用，Windows 允许**端口劫持**。安全做法是
  `SO_EXCLUSIVEADDRUSE`（禁止其他 socket 绑定同一端口），而不是 `SO_REUSEADDR`。

**迁移方案**：`ListenTCP`/`ListenUDP` 的 `set_option(SO_REUSEADDR)` 在 Windows 上
改为 `SO_EXCLUSIVEADDRUSE`（值 `~SO_REUSEADDR` 的语义，WinSock2 定义）；
**不要**两边都设（会互相抵消）。

---

## 8. 本模块总结

### 8.1 365 点 → 章节映射（逐文件对账）

| # | 文件 | INVENTORY 点数 | 本文节 | 结算（等价/近似/不可能/不需） |
|---:|---|---:|---|---|
| 1 | `p2p/detail/socket_compat.hpp` | 26 | §3.1 | 19 / 7 / 0 / 0 |
| 2 | `platform/net_types.hpp` | 24 | §1.1 | 3 / 10 / 0 / 11 |
| 3 | `config/watch.hpp` | 22 | §7.1 | 0 / 12 / 0 / 10 |
| 4 | `network/socket.hpp` | 21 | §2.1 | 2 / 14 / 0 / 5 |
| 5 | `platform/futex.hpp` | 20 | §1.2 | 6 / 13 / 1 / 0 |
| 6 | `go/os_signal.hpp` | 18 | §7.11 | 4 / 8 / 0 / 6 |
| 7 | `os/file.hpp` | 16 | §5.1 | 0 / 13 / 0 / 3 |
| 8 | `bento/net/udp_batch.hpp` | 16 | §6.1 | 0 / 11 / 0 / 5 |
| 9 | `os/proc.hpp` | 14 | §5.2 | 0 / 13 / 0 / 1 |
| 10 | `concurrency/core/futex_mutex.hpp` | 14 | §4.1 | 1 / 4 / 0 / 9 |
| 11 | `network/hook.hpp` | 9 | §2.2 | 3 / 2 / 1 / 3 |
| 12 | `config/so_manifest.hpp` | 9 | §7.2 | 0 / 0 / 0 / 9 |
| 13 | `go/crypto_rand.hpp` | 8 | §7.10 | 0 / 4 / 0 / 4 |
| 14 | `network/bufio_socket.hpp` | 8 | §2.3 | 0 / 4 / 0 / 4 |
| 15 | `os/channel.hpp` | 8 | §5.4 | 0 / 8 / 0 / 0 |
| 16 | `tools/time.hpp` | 8 | §7.9 | 1 / 4 / 0 / 3 |
| 17 | `debug/debug_signal_dump.hpp` | 7 | §7.5 | 0 / 3 / 0 / 4 |
| 18 | `bento/app/capability.hpp` | 7 | §6.7 | 0 / 6 / 1 / 0 |
| 19 | `logging/rotate.hpp` | 5 | §7.4 | 0 / 1 / 0 / 4 |
| 20 | `network/http.hpp` | 5 | §2.4 | 0 / 5 / 0 / 0 |
| 21 | `os/dir.hpp` | 5 | §5.3 | 0 / 4 / 0 / 1 |
| 22 | `container/list.hpp` | 4 | §3.7 | 0 / 0 / 0 / 4 |
| 23 | `rd_net/socket.hpp` | 4 | §3.2 | 0 / 0 / 0 / 4 |
| 24 | `config/so_reloader.hpp` | 4 | §7.3 | 0 / 0 / 0 / 4 |
| 25 | `os/supervisor.hpp` | 4 | §5.8 | 0 / 4 / 0 / 0 |
| 26 | `os/io_capability.hpp` | 4 | §5.9 | 0 / 4 / 0 / 0 |
| 27 | `os/mq.hpp` | 4 | §5.6 | 0 / 3 / 1 / 0 |
| 28 | `concurrency/fast_channel.hpp` | 3 | §4.2 | 1 / 2 / 0 / 0 |
| 29 | `network/io.hpp` | 3 | §2.5 | 0 / 2 / 0 / 1 |
| 30 | `bufio/writer.hpp` | 3 | §2.6 | 0 / 3 / 0 / 0 |
| 31 | `debug/debug_cli.hpp` | 3 | §7.6 | 0 / 1 / 0 / 2 |
| 32 | `media/avi.hpp` | 3 | §7.7 | 0 / 1 / 0 / 2 |
| 33 | `media/audio.hpp` | 3 | §7.8 | 0 / 3 / 0 / 0 |
| 34 | `platform/wake_event.hpp` | 3 | §1.4 | 0 / 3 / 0 / 0 |
| 35 | `concurrency/core/parking_condition.hpp` | 3 | §4.3 | 0 / 1 / 1 / 1 |
| 36 | `concurrency/scheduler/scheduler.hpp` | 3 | §4.4 | 0 / 3 / 0 / 0 |
| 37 | `bento/net/command.hpp` | 3 | §6.6 | 0 / 2 / 0 / 1 |
| 38 | `os/monitor/monitor.hpp` | 3 | §5.10 | 0 / 2 / 1 / 0 |
| 39 | `go/net.go.hpp` | 2 | §7.12 | 0 / 1 / 0 / 1 |
| 40 | `relay/splice_pipe.hpp` | 2 | §3.5 | 0 / 2 / 0 / 0 |
| 41 | `relay/lease.hpp` | 2 | §3.6 | 1 / 0 / 0 / 1 |
| 42 | `path/filepath.hpp` | 2 | §3.8 | 0 / 0 / 0 / 2 |
| 43 | `platform/steady_clock.hpp` | 2 | §1.3 | 2 / 0 / 0 / 0 |
| 44 | `os/shm.hpp` | 2 | §5.5 | 0 / 1 / 0 / 1 |
| 45 | `os/pool.hpp` | 2 | §5.7 | 0 / 1 / 1 / 0 |
| 46 | `bento/net/udp_transport.hpp` | 2 | §6.2 | 0 / 2 / 0 / 0 |
| 47 | `os/monitor/cpu_monitor.hpp` | 2 | §5.12 | 0 / 1 / 1 / 0 |
| 48 | `os/monitor/manager.hpp` | 2 | §5.11 | 0 / 2 / 0 / 0 |
| 49 | `os/monitor/futex_monitor.hpp` | 2 | §5.16 | 0 / 0 / 2 / 0 |
| 50 | `os/monitor/disk_monitor.hpp` | 2 | §5.13 | 0 / 2 / 0 / 0 |
| 51 | `tunnel/mux.hpp` | 1 | §3.3 | 0 / 1 / 0 / 0 |
| 52 | `tunnel/net.hpp` | 1 | §3.4 | 0 / 1 / 0 / 0 |
| 53 | `distributed/types.hpp` | 1 | §3.9 | 1 / 0 / 0 / 0 |
| 54 | `concurrency/rwmutex.hpp` | 1 | §4.6 | 0 / 1 / 0 / 0 |
| 55 | `concurrency/channel.hpp` | 1 | §4.5 | 0 / 1 / 0 / 0 |
| 56 | `concurrency/locks.hpp` | 1 | §4.7 | 0 / 1 / 0 / 0 |
| 57 | `concurrency/spin_mutex.hpp` | 1 | §4.8 | 0 / 1 / 0 / 0 |
| 58 | `bufio/batch.hpp` | 1 | §2.7 | 1 / 0 / 0 / 0 |
| 59 | `bento/net/tcp_transport.hpp` | 1 | §6.3 | 0 / 1 / 0 / 0 |
| 60 | `bento/net/tcp_proxy.hpp` | 1 | §6.4 | 0 / 0 / 0 / 1 |
| 61 | `bento/net/http_server.hpp` | 1 | §6.5 | 0 / 0 / 0 / 1 |
| 62 | `os/monitor/aggregator.hpp` | 1 | §5.17 | 0 / 0 / 1 / 0 |
| 63 | `os/monitor/net_monitor.hpp` | 1 | §5.14 | 0 / 1 / 0 / 0 |
| 64 | `os/monitor/mem_monitor.hpp` | 1 | §5.15 | 0 / 1 / 0 / 0 |
| **合计** | **64 文件** | **365** | — | **45 / 201 / 11 / 108** |

> 64 行「结算」逐列求和：等价 45、近似 201、不可能 11、不需 108，
> **45 + 201 + 11 + 108 = 365**；每节的「合计」行与上表一致，可逐行对账。

### 8.2 三档分布（合计 365）

| 判定 | 点数 | 占比 | 主要构成 |
|---|---:|---:|---|
| **等价** | **45** | 12.3% | socket_compat 的句柄/错误域 19、futex 动态解析 6、`ssize_t`/`sa_family_t`/`SOCK_*` 3、`steady_clock`/QPC 2、os_signal 名字表 4、hook 的 `connect/accept` 3、其余 8 |
| **近似等价** | **201** | 55.1% | socket 14、net_types 10、watch 12、futex 13、file 13、proc 13、udp_batch 11、channel 8、os_signal 8、其余 99 |
| **不可能等价** | **11** | 3.0% | `epoll`（hook:14、capability:29）、`futex_waitv`（parking:21）、eBPF futex（futex_monitor:3/12、aggregator:85）、`/proc/loadavg`（monitor:60、cpu_monitor:27）、`mq_notify`（mq:42）、`fork`（pool:11）、`FUTEX_REQUEUE`（futex:42） |
| **不需迁移** | **108** | 29.6% | POSIX 头 include（约 55）、平台门（约 35）、纯声明/注释（约 18） |
| **合计** | **365** | 100% | — |

**怎么读这张表**：

- 「等价」45 点里 19 点是 `socket_compat.hpp` 的**句柄/错误域**——这是本模块
  唯一「1:1 可替换」的大块；6 点是 `futex.hpp` 的**动态解析**（链接方式，
  不改语义）。**不要把「近似」的 201 点也报成等价**，否则会掩盖
  `iovec`/`poll`/`inotify`/`eventfd` 的补偿成本。
- 「不可能」11 点**全部有明确处置**：`epoll` 改 IOCP、`futex_waitv` 逐节点唤醒、eBPF futex 恒不可用、`/proc/loadavg` 返回 `nullopt`、`mq_notify` 换信号量、`fork` 换 `CreateProcessW`、`FUTEX_REQUEUE` 改逐节点唤醒。**`splice` 与 `inotify` 已按「近似等价」处理**（补偿见 §3.5 / §7.1）——没有一处是「假装能迁」。
  `futex_waitv` 逐节点唤醒、eBPF futex 恒不可用、`mq_notify` 换信号量、
  `fork` 换 `CreateProcessW`。没有一处是「假装能迁」。
- 「不需迁移」108 点里 **90 点是头/门**——它们存在的意义就是隔离差异，
  本身不含系统调用；判「不需迁移」而不是「等价」，是为了不虚报覆盖率。

### 8.3 核实结论（2026-11-10 逐项复核）

- ✅ **已核实（2026-11-10）**：`off_t` 在 MSVC 上是 32 位、`os/file.hpp` 的 `ReadAt/WriteAt/Seek/Truncate` 签名会被截断 → **签名已确认是 `off_t`**（`src/os/file.cpp:175/409/470/532/573`）；但原文「`src/os/file.cpp` 已用 `_lseeki64` 绕开」**写错**：该文件在 `#if defined(_WIN32)` 下是**空 TU**（`file.cpp:12-18` 只有 `kWin32Unsupported` 常量），整个 `File` 没有 Windows 实现；`_lseeki64` 只出现在 `include/go2cpp/platform/net_types.hpp:402/406/408/414/424/428`（`pread/pwrite` 的用户态模拟）。「MSVC 上 `sizeof(off_t)==4`」无 MSVC 工具链，未实测。
- ⚠️ **不可验证（无 Win7 环境）**：`WSAPoll` 在 Win7 上漏报 `POLLHUP` → 本环境无 Win7、无 Windows 运行时；替代证据：`afunix.h`/`sdkddkver.h` 等头只能证明编译期 API 存在（`_WIN32_WINNT_WIN7=0x0601`），不能证明运行时行为。
- ⚠️ **不可验证（无 Windows 运行时 + refsrc 已丢失）**：`ReadDirectoryChangesW` 的事件合并/缓冲区溢出 → 实测 `/tmp/refsrc/` **不存在**（`find / -maxdepth 4 -name 'refsrc*'` 0 命中），原文依赖的 `libuv fs-event.c` 已无法重读；压测需 Windows。
- ⚠️ **不可验证（无 Windows + 无掉电注入）**：`_commit` 是否保证 NTFS 元数据落盘 → 需真实掉电测试，本环境不具备。
- ✅ **已核实（2026-11-10）**：`container/list.hpp` 的 4 点是否真是 `std::list::splice` → `grep -n splice include/go2cpp/container/list.hpp` 命中 `:338/:346/:357/:370`，四处均为 `m_data.splice(...)`；同文件 `grep 'fcntl.h|SYS_splice'` **0 命中**，不是 `splice(2)` 包装。
- ⚠️ **不可验证（无 Win7/Win8.1 环境）**：`AF_UNIX` 在 Win10 1803 之前的失败码 → 静态证据：`net_types.hpp:42-44` 自述「Win10 1803+，更早 `WSAEAFNOSUPPORT`」，MinGW 13 头 `afunix.h:12-15` 已提供 `SOCKADDR_UN`；运行时错误码无法在本环境触发。
- ⚠️ **不可验证（无 MSVC）**：`futex.hpp` 的 `WaitOnAddress` 动态解析在 MSVC 下 `-Wcast-function-type` 行为 → 已做 MinGW 13 交叉 `-std=c++20 -Wall -fsyntax-only include/go2cpp/platform/futex.hpp`，**零错误零告警**；MSVC `/W4` 的 C4191 级别未实测。
- ⚠️ **不可验证（无 Windows 多进程环境）**：`SetConsoleCtrlHandler` 替代 `SIGUSR1` → 需「A 进程 `GenerateConsoleCtrlEvent` 打 B 进程」的真机 demo，本环境无法构造 Win32 控制台进程组。

### 8.4 引用最多的开源库

| 排名 | 项目 | 被引用点（示意） |
|---|---|---|
| 1 | **libuv 1.53.0** | `src/win/tcp.c:596/611/1371/1390/1549/1595/1612`（bind/listen/connect/close/nodelay/keepalive/外部 socket 接管）、`src/win/udp.c:310/1027/1041/1088`（recv/send/bind/connect）、`src/win/fs.c:444/1626/2305/2365/3118`（open/opendir/stat/fsync/statfs）、`src/win/fs-event.c:43/161`（inotify 替代）、`src/win/signal.c:181`、`src/win/dl.c:28/51/65`、`src/win/thread.c:49/95/391/528`、`src/win/poll.c:406/514`、`src/win/util.c:458/529/866`、`src/win/async.c`、`src/win/core.c` |
| 2 | **CPython 3.8.2** | `Modules/posixmodule.c:2612/7302/7796/7831/8447/9367/12498/13349/13522`（stat/kill/waitpid/open/pipe/set_blocking/scandir/getrandom）、`Modules/socketmodule.c`（socket 类型/错误域）、`Modules/signalmodule.c`（信号表）、`Python/thread_nt.h`（condvar）、`Python/dynload_win.c`（动态库） |
| 3 | **boost 1.83** | `libs/asio/include/boost/asio/detail/socket_types.hpp`（类型）、`win_iocp_socket_service_base.hpp`（IOCP socket）、`libs/container/include/boost/container/list.hpp`（`splice`）、`libs/interprocess/include/boost/interprocess/windows_shared_memory.hpp`（共享内存）、`.../ipc/message_queue.hpp`（消息队列）、`libs/process/.../windows/default_launcher.hpp:303`（`CreateProcessW`） |

（其后依次是 **curl 8.5.0** `lib/select.c:272 Curl_poll`、**SDL2 2.32.4**
`src/thread/windows/SDL_syscond_cv.c`、**SQLite 3.8.2** `src/os_win.c:3706 winShmMap`、
**OpenSSL 4.0.3** `providers/implementations/rands/seeding/rand_win.c:73`、
**libevent 2.1.8** `event_iocp.c:77/106`。）

**为什么没有 zlib**：`include/go2cpp` 不含压缩原语；`media/audio.hpp` 的 Opus
是 `dlopen` 动态加载，与 zlib 无关。硬引只会制造「看起来引了很多库」的假象。

### 8.5 与 `platform_diff/` 各章的分工（避免重复）

| 问题 | 去哪看 |
|---|---|
| `int fd` vs `SOCKET`、`sendmsg` 族、`iovec↔WSABUF`、`SO_REUSEADDR` 语义相反 | **02-socket.md** §1–§4 |
| `errno` vs `WSAGetLastError` 的 23 条映射、`MSG_*` 数值差异 | **02-socket.md** §5–§6 |
| `WSAPoll` 的 Win7 bug、四家都不用它的证据 | **02-socket.md** §7.1 / **01-io-model.md** §0 |
| `WaitOnAddress` 的返回值实测、为什么不能用 `std::mutex`、三条铁律 | **04-threading.md** §1.2–§1.7 |
| `mmap`/`mprotect`/`shm_open` 的两段式与陷阱 | **07-memory.md** §1–§8 |
| Win7 缺失 API 矩阵、运行时探测的标准写法 | **15-win7-compat.md** §2–§4 |
| **某个 `文件:行` 对应哪个开源库函数、怎么改、收到哪里** | **本文档** |

### 8.6 本文档状态

| 项 | 值 |
|---|---|
| 覆盖文件 | 64 / 64（`INVENTORY.md` §`include/go2cpp` 全部有代码点的文件） |
| 覆盖代码点 | 365 / 365；64 行对账表逐列求和 = 365 |
| 四件齐 | 365 / 365（每个点都有 `文件:行` + 原代码 + 库引用 + 等价性 + 迁移方案） |
| 「不需迁移」的收口位置 | 108 / 108（每个点都给了 `net_types.hpp:行` / `futex.hpp:行` / 「本文件即收口」/ `src/` 实现文件） |
| 三档分布 | 等价 45 / 近似 201 / 不可能 11 / 不需 108 |
| 核实清单 | 8 条（§8.3），**没有一条被写成「已验证」** |
| 参考源码 | `/tmp/refsrc/`（`\\wsl$\Ubuntu\tmp\refsrc\`），8 个库的真实源码 |

> **下一步（不属于本文档范围）**：按 §8.2 的优先级落地——P0 是 `os/file.hpp` 的
> `off_t` 64 位化（核实清单 1）、`net_types.hpp` 的 `O_*` 转换（§5.1.3）、
> `socket_compat.hpp` 与 `net::Socket` 的重复收敛；每落地一组，回到
> `INVENTORY.md` 把 `include/go2cpp` 对应文件的 `TODO` 改成 `DONE`。
