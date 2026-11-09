# rd_net · `src/rd_net` 代码级迁移分析（2 文件 / 27 点）

> **本文档层级**：**代码点 → 开源库 `文件:函数` → 迁移方案**。
> `poll`/`WSAPoll`/`select` 的**语义层论证**已在
> [`../../platform_diff/02-socket.md`](../../platform_diff/02-socket.md) §1–§7 完成；
> 就绪模型与 IOCP 的关系在
> [`../../platform_diff/01-io-model.md`](../../platform_diff/01-io-model.md) §0–§6；
> `errno`↔`WSAGetLastError` 的 23 条映射在 02 §5。
> **本文不重复这些论证**，只回答「这一行落到哪个开源库的哪个函数、怎么改、收到哪里」。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）；
> 本项目真树：`/UserData/CodexWorkSpace/Go2cpp`（`\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **计数依据**：`INVENTORY.md` §`src/rd_net`（2 文件 / 27 点）。

---

## 0. 口径与覆盖对账

### 0.1 为什么 `protocol.cpp` 是 0 点（实测）

`src/rd_net/` 有 **3 个 `.cpp`**：`socket.cpp`（2160 行）、`event_loop.cpp`
（1378 行）、`protocol.cpp`（440 行）。`INVENTORY.md` 只给前两个分配代码点
（21 + 6 = 27），`protocol.cpp` 是 0 点。

**核实命令与输出**：

```
grep -n "sys/\|netinet\|arpa\|unistd\|poll\|socket(" src/rd_net/protocol.cpp
→ （无输出）
```

`protocol.cpp` 是**纯协议编解码**（长度前缀、批次头、校验），不碰任何
socket/文件系统原语，用的是 `ByteView` 与纯内存拷贝。**0 点是正确的**，
本文不硬凑。

### 0.2 判定口径（沿用 `include.md` / `storage.md`）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 目标平台有 **1:1 语义**的 API，替换后调用方无需补偿 | `TCP_NODELAY`（同一 socket 选项、同一数值）；`FIONBIO`（置非阻塞） |
| **近似等价（须论证）** | 能对齐主语义，但**触发模型/超时基准/句柄宽度/错误码**至少一项不同，必须写补偿 | `poll`→`WSAEventSelect+WFMO`；`select` 等 connect；`SO_REUSEADDR`（语义相反） |
| **不可能等价（须论证）** | 目标平台**没有对应能力**，只能改写算法、降级或显式不移植 | `recvmsg(MSG_TRUNC)` 返回**真实报文长度**（Winsock 拿不到） |
| **不需迁移（已收口）** | 纯 `#include` / 平台门，且平台差异已由某个收口点处理 | `#include <sys/socket.h>` 等 9 个头、`#if !defined(_WIN32)` |

**本模块的计数约定**：

1. **本模块与前几个模块最大的不同**：`socket.cpp` 与 `event_loop.cpp`
   **都已经写好了 Windows 分支**（`#if !defined(_WIN32)` … `#else` … `#endif`）。
   所以这里的「代码点」不是「Linux 代码待移植」，而是「**同一语义的两份实现
   里，哪一份的写法与开源库一致 / 哪一份有缺陷**」。
2. **POSIX 头按行计点**（9 行 = 9 点），**平台门也计点**（`#if` 与 `#else` 各 1 点）。
3. **`MSG_*` 标志按调用点计点**：`send`/`sendto`/`recv`/`recvmsg` 各 1 点，
   同一调用里的多个标志不拆分。

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根（本文引用路径相对于它） |
|---|---|---|
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` |
| **curl** | **8.5.0** | `/tmp/refsrc/curl-8.5.0/` |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` |
| **boost** | **1.83**（Asio 1.28.2） | `/tmp/refsrc/boost/` |

> 所有 `文件:函数` 均已在上述源码树里 `read`/`grep` 确认存在；行号为该版本源码的真实行号。
> 本模块**未使用** SQLite/SDL2/OpenSSL——rd_net 是「RD 协议 + 事件循环」，
> 不涉及持久化、音视频、TLS（TLS 在 `include/go2cpp/relay/` 侧）。

### 0.4 结论先行：本模块不是「补实现」，而是「校正语义 + 修 4 个缺陷」

`socket.cpp` 从 `:12` 的 `#if !defined(_WIN32)` 到 `:1099` 的 `#else`，
**Linux 侧 1087 行、Windows 侧 1061 行**，两份实现都完整；
`event_loop.cpp` 同样（`:9` / `:642`）。两个 Windows 分支都经过编译，
能跑（`closesocket`/`ioctlsocket`/`WSAEWOULDBLOCK`/`WSAGetLastError` 都在用）。

**所以 27 点的真实分布是**：

| 类别 | 点数 | 说明 |
|---|---:|---|
| **等价** | 2 | `TCP_NODELAY`（`:833`）、`FIONBIO`（`:1529`） |
| **近似等价** | 9 | 9 个 socket 原语（`SO_REUSEADDR` 两处、`sendto`、`send`、`recv`、`connect`、`select`、`poll` 后端、WFMO 后端） |
| **不可能等价** | 1 | `recvmsg(MSG_TRUNC)` 的真实长度（`:720`） |
| **不需迁移** | 15 | 9 个 POSIX 头 + 4 个 event_loop 头/门 + 2 个 socket.cpp 门 |

**四条必须修的**（§4.3 详列）：

1. **`socket.cpp:1507` 在 Windows 上设 `SO_REUSEADDR`**——语义与 Linux **相反**
   （允许端口劫持），libuv `src/win/tcp.c:346` 的注释明确说「我们**不设**它」；
2. **`socket.cpp:1927` 的 `select` 把 `error_set` 当 connect 失败判据**——
   Winsock 的 `exceptfds` 是 **OOB 数据**集合，connect 失败只保证 `writefds` 可写
   （后面 `:1937` 的 `SO_ERROR` 才是正确判据，所以当前代码「能工作但语义靠巧合」）；
3. **`socket.cpp:720` 的 `MSG_TRUNC` 真实长度在 Windows 上拿不到**——
   Windows 分支已经承认（`RecvFrom` 注释：「截断时是缓冲大小（Windows 限制）」），
   但 `kTruncated` 的语义在两端不一致；
4. **`event_loop.cpp:1122` 的 63 句柄上限**——`MAXIMUM_WAIT_OBJECTS=64` 减去
   唤醒事件；超过时 `Attach*` 返回 `false`（`:848`），**但调用方没有任何降级路径**
   （`Transport`/`Sfu` 直接失败）。

---

## 1. `src/rd_net/socket.cpp`（21 点）

### 1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **R1** POSIX 头 | 19, 24, 26, 27, 28, 29, 30, 31, 32 | 9 | 头文件 | 不需迁移 ×9 |
| **R2** POSIX 侧 socket 调用 | 337, 487, 720, 833, 958, 1059 | 6 | `SO_REUSEADDR`/`sendto`/`recvmsg`/`TCP_NODELAY`/`send`/`recv` | 等价 ×1、近似 ×4、不可能 ×1 |
| **R3** Windows 侧 socket 调用 | 1507, 1529, 1907, 1927 | 4 | `SO_REUSEADDR`/`FIONBIO`/`connect`/`select` | 等价 ×1、近似 ×3 |
| **R4** 平台门 | 12, 1099 | 2 | `#if !defined(_WIN32)` / `#else` | 不需迁移 ×2 |
| **合计** | — | **21** | — | **2 / 7 / 1 / 11** |

### 1.2 R1 POSIX 头（19–32：9 点）

**原代码**

```cpp
#include <arpa/inet.h>    // :19  inet_pton（:52/:61）
#include <fcntl.h>        // :24  O_NONBLOCK 等（本文件未直接调 fcntl，见 :1529 的对照）
#include <netdb.h>        // :26  getaddrinfo（ResolveEndpoint 内部）
#include <netinet/in.h>   // :27  sockaddr_in/sockaddr_in6/IPPROTO_TCP
#include <netinet/tcp.h>  // :28  TCP_NODELAY（:833）
#include <poll.h>         // :29  pollfd（:94 的 UdpEndpoint 对照；本文件未直接 poll）
#include <sys/socket.h>   // :30  socket/bind/connect/send/recv/setsockopt
#include <sys/types.h>    // :31  ssize_t/socklen_t
#include <unistd.h>       // :32  close（:1170 的 POSIX 侧）
```

**开源库等价实现**：**libuv 1.53.0** `include/uv/win.h`（Windows 侧统一
`winsock2.h`/`ws2tcpip.h`/`mswsock.h`，并给 `uv_os_sock_t`）↔
**CPython 3.8.2** `Modules/socketmodule.c` 顶部 `#ifdef MS_WINDOWS`
（`winsock2.h` + `ws2tcpip.h` + `#define WSAEAGAIN WSAEWOULDBLOCK`）↔
**boost 1.83** `libs/asio/include/boost/asio/detail/socket_types.hpp`
（`socket_ops` 的类型集中定义）。

**等价性**：`不需迁移（已收口）`。逐行：

| 行 | 头 | Windows 接管者 | 备注 |
|---|---|---|---|
| 19 | `<arpa/inet.h>` | `ws2tcpip.h` 的 `inet_pton`/`InetPtonW` | `inet_pton` 在 Vista+ 可用；Win7 目标 OK |
| 24 | `<fcntl.h>` | 本文件 POSIX 侧用 `Socket::CreateUDP/CreateTCP` 内部置非阻塞；Windows 侧 `ioctlsocket(FIONBIO)` | 该头在本文件**没有直接调用点**，属「声明依赖」 |
| 26 | `<netdb.h>` | `ws2tcpip.h` 的 `getaddrinfo`/`freeaddrinfo` | 真正收口在 `network/address.cpp`（`ResolveEndpoint` 调它） |
| 27 | `<netinet/in.h>` | `winsock2.h` 的 `sockaddr_in`/`sockaddr_in6` | 布局一致，可直接用 |
| 28 | `<netinet/tcp.h>` | `ws2tcpip.h` 的 `TCP_NODELAY` | **数值一致**（`0x0001`），见 R2 :833 |
| 29 | `<poll.h>` | `winsock2.h` 的 `WSAPOLLFD`（`net_types.hpp:274`） | 本文件不用 poll；`UdpEndpoint` 在 `media/transport.cpp` 用 |
| 30 | `<sys/socket.h>` | `winsock2.h` | 收口在 `platform/net_types.hpp:410` |
| 31 | `<sys/types.h>` | MSVC 有同名头，但**不提供** `ssize_t`/`socklen_t` | 由 `net_types.hpp:161`/`:152` 补 |
| 32 | `<unistd.h>` | `_close` 只对 CRT fd 有效；socket 必须 `closesocket` | **本文件 POSIX 侧的 `::close`（:1170）在 Windows 上要换 `closesocket`**——Windows 分支已这么做（`:1170` 在 POSIX 侧，`:1787` 是 Windows 侧） |

**迁移方案**：删这 9 行，在 `:12` 的 `#if !defined(_WIN32)` **之前**加一行：

```cpp
#include "go2cpp/platform/net_types.hpp"   // 两端共用；Windows 侧自带 winsock2.h
```

验收：`grep -n "include <sys/socket.h>\|include <netinet\|include <arpa" src/rd_net/socket.cpp`
为空（当前 9 条）。

### 1.3 R2 POSIX 侧 socket 调用（337, 487, 720, 833, 958, 1059：6 点）

**原代码**

```cpp
// :337 UDP bind 前设 REUSEADDR
if (options.reuse_address && !SetIntOption(*socket, SOL_SOCKET, SO_REUSEADDR, 1)) {
  return Result<DatagramSocket>::Err(IoStatus::kIoError, errno);
}

// :487 UDP 发送：非阻塞 + 禁止 SIGPIPE
::sendto(fd, data.data, data.size, MSG_DONTWAIT | MSG_NOSIGNAL,
         reinterpret_cast<const sockaddr*>(&dst), dst_len);

// :720 UDP 收包：要真实长度
const ssize_t n = ::recvmsg(fd, &msg, MSG_DONTWAIT | MSG_TRUNC);

// :833 TCP 建连后设 Nagle
if (options.tcp_no_delay && !SetIntOption(*socket, IPPROTO_TCP, TCP_NODELAY, 1)) { ... }

// :958 TCP 发送
const ssize_t n = ::send(fd, data.data, data.size, MSG_DONTWAIT | MSG_NOSIGNAL);

// :1059 TCP 收包
const ssize_t n = ::recv(fd, buf.data, buf.size, MSG_DONTWAIT);
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1027 uv__udp_bind`
（UDP 的 `SO_REUSEADDR` 处理）、`:310 uv__udp_recv_start`、`:467 WSARecvFrom`
（**截断时判 `WSAEMSGSIZE`**，`:411`/`:482`）、`src/win/tcp.c:1595 uv__tcp_bind`、
`:1612 uv__tcp_connect` ↔ **CPython 3.8.2** `Modules/socketmodule.c:744
internal_select`（非阻塞 connect 的等待）、`:3141 sock_connect_impl`、
`:607-608`（`SOCK_INPROGRESS_ERR = WSAEWOULDBLOCK`）↔ **curl 8.5.0**
`lib/select.c:124 our_select`、`lib/multi.c:1310 WSAWaitForMultipleEvents`。

**等价性**：逐点：

| 行 | 判定 | 论证 |
|---|---|---|
| 337 | **近似** | **`SO_REUSEADDR` 在 Windows 上语义相反**：Linux 是「允许绑定 TIME_WAIT 的端口」（TIME_WAIT 复用），Windows 是「允许两个 socket 绑同一端口」→ **端口劫持**。libuv `src/win/tcp.c:346` 的注释原文：「Unlike on Unix, here we don't set SO_REUSEADDR, because it doesn't just ...」。libuv 对 **UDP** 仍会设（`udp.c:226`），因为 UDP 没有 TIME_WAIT、`SO_REUSEADDR` 的用途是「多播/广播共用端口」。本项目的 `DatagramSocket` 需要广播 → **UDP 上保留 `SO_REUSEADDR` 可接受**，但必须与「独占端口」区分成两个选项 |
| 487 | **近似** | `MSG_DONTWAIT` 在 Winsock **不存在**（`sendto` 的 flags 只认 `MSG_OOB`/`MSG_PARTIAL`）；Windows 侧靠 `FIONBIO` 已置非阻塞（`:1529`），所以**不需要** `MSG_DONTWAIT`。`MSG_NOSIGNAL` 同样不存在（Windows 无 SIGPIPE）——两个标志在 Windows 分支里**都去掉了**（`:1712` 的 `SendDatagramRaw` 用裸 `WSASendTo`），这是正确的 |
| 720 | **不可能** | **`recvmsg(..., MSG_TRUNC)` 的返回值是「数据报的真实长度」**（即使大于缓冲），这是 Linux 独有的能力。Winsock 的 `WSARecvFrom`：报文超长时返回 `WSAEMSGSIZE`，`lpNumberOfBytesRecvd` 是**缓冲大小**；`WSARecvMsg`（`WSAIoctl(SIO_GET_EXTENSION_FUNCTION_POINTER)` 取得）只多一个 `MSG_TRUNC` **标志位**，也**不给真实长度**。libuv 因此**直接丢弃**超长数据报（`udp.c:411`/`:482` 的 `WSAEMSGSIZE` 分支）。本项目 Windows 分支的注释已经承认：「截断时是缓冲大小（Windows 限制）」（`socket.cpp:1746` 附近的 Doxygen） |
| 833 | **等价** | `TCP_NODELAY` 在两端的**选项号相同**（`IPPROTO_TCP=6`、`TCP_NODELAY=1`），`setsockopt` 的参数布局一致；唯一差异是 Windows 的 `setsockopt` 第五参是 `const char*`（POSIX 是 `const void*`）——`:1258` 的 `SetIntOption` 已经 `reinterpret_cast<const char*>` 处理了 |
| 958 | **近似** | 同 :487：`MSG_NOSIGNAL`/`MSG_DONTWAIT` 无对应；Windows 分支用裸 `::send`（`：1988` 附近），靠 `FIONBIO`。**但有一个真实差异**：Linux 的 `send` 在 `MSG_NOSIGNAL` 下返回 `EPIPE`，Windows 返回 `WSAECONNRESET`/`WSAECONNABORTED`——`MapSendErrno` 必须把这两个映射成 `kReset` |
| 1059 | **近似** | `MSG_DONTWAIT` 无对应；Windows 分支裸 `::recv`。`recv` 返回 0 的语义两端一致（对端 FIN），但 Windows 在「连接被 reset」时返回 `WSAECONNRESET` 而不是 0——`MapRecvErrno` 要覆盖 |

**迁移方案**：

1. `:337` 拆成两个选项：`reuse_address`（**UDP 广播用，保留**）与新增
   `exclusive_address`（TCP listen 用，Windows 设 `SO_EXCLUSIVEADDRUSE`）；
2. `:720` 的 `kTruncated` 语义**在两端统一成「长度 = 缓冲大小」**（Windows 已是），
   并在 `RecvFrom` 的 Doxygen 里写明「真实长度不可得」；**不要**试图用
   `WSARecvMsg` 模拟——它也给不出长度（libuv 的选择是丢弃，本项目的选择是
   「报告截断 + 缓冲大小」，更保守，保留）；
3. `:958`/`:1059` 的错误映射：Windows 侧 `MapSendError`（`:1264`）/
   `MapRecvError`（`:1284`）**已覆盖** `WSAECONNRESET`/`WSAECONNABORTED`
   （`:1269-1270`/`:1290-1291`）；**缺 `WSAENETRESET`**（全文件 grep 无命中）
   → 当前落到 `kIoError`。`WSAENETRESET` 表示「连接因保活失败被断开」，
   应归 `kReset`（§4.3 R6）。

### 1.4 R3 Windows 侧 socket 调用（1507, 1529, 1907, 1927：4 点）

**原代码**

```cpp
// :1507 Windows UDP bind 前设 REUSEADDR（注释与 POSIX 侧完全一样）
if (options.reuse_address &&
    !SetIntOption(guard.get(), SOL_SOCKET, SO_REUSEADDR, 1)) {
  return Result<DatagramSocket>::Err(IoStatus::kIoError, ::WSAGetLastError());
}

// :1529 置非阻塞
u_long nonblocking = 1;
if (::ioctlsocket(guard.get(), FIONBIO, &nonblocking) == SOCKET_ERROR) { ... }

// :1907 非阻塞 connect
if (::connect(guard.get(), reinterpret_cast<const sockaddr*>(&addr), addr_len) ==
    SOCKET_ERROR) {
  const int err = ::WSAGetLastError();
  if (err != WSAEWOULDBLOCK) { return Result<StreamSocket>::Err(MapConnectError(err), err); }
  ...
}

// :1927 等 connect 完成：writefds + exceptfds
const int ready = ::select(0, nullptr, &write_set, &error_set, &tv);
```

**开源库等价实现**：**curl 8.5.0** `lib/select.c:124 our_select`
（`select((int)maxfd + 1, ...)`；`:134` 注释「WinSock select() can't handle
zero events」）、`:98 select(0, NULL, NULL, NULL, ...)`（纯 sleep 用法）↔
**CPython 3.8.2** `Modules/socketmodule.c:744 internal_select`（Windows 分支
用 `select` 等 connect，`writing=1` 时只放 `writefds` + `exceptfds`）↔
**libuv 1.53.0** `src/win/tcp.c:1612 uv__tcp_connect`（**不用 select**：
用 `ConnectEx` + IOCP 完成通知——这是工业界的另一条路）。

**等价性**：逐点：

| 行 | 判定 | 论证 |
|---|---|---|
| 1507 | **近似（有缺陷）** | Windows 的 `SO_REUSEADDR` = 允许**其他 socket 绑同一端口**（端口劫持）。本项目 UDP 用它做广播是合理；但**同一段代码若被 TCP listen 复用，会允许任意进程抢绑端口**。libuv `tcp.c:346` 明确不设；`udp.c:226` 只给 UDP 设。**当前代码把 UDP 与 TCP 的选项语义混在一起**（`DatagramSocket` 与 `StreamSocket` 各有一份，但 `reuse_address` 字段同名） |
| 1529 | **等价** | `ioctlsocket(FIONBIO, &1)` 与 POSIX 的 `fcntl(F_SETFL, O_NONBLOCK)` 语义 1:1（都是「置/清 O_NONBLOCK」，无额外补偿）。**唯一差异**：`FIONBIO` 的参数是 `u_long`（4 字节），传 `int` 会在 64 位上读错栈——本代码用 `u_long`，正确 |
| 1907 | **近似** | Windows 非阻塞 `connect` 的「进行中」错误码是 `WSAEWOULDBLOCK`（10035），POSIX 是 `EINPROGRESS`（115）；**代码已正确判 `WSAEWOULDBLOCK`**。差异：Windows 的 `WSAEALREADY`（10037）也可能出现（重复 connect），本代码未单独判 → 落到 `MapConnectError` |
| 1927 | **近似（有缺陷）** | **两个坑**：① Winsock 的 `select` **忽略第一个参数 `nfds`**（POSIX 要求 maxfd+1）——本代码传 0 是**对的**，但注释（`:1913`「Windows 的 select 忽略 nfds 参数」）应保留；② **`exceptfds` 在 Winsock 里是「OOB 数据」集合**，不是「错误」集合——`connect` 失败时 socket 会**同时**进 `writefds` 和 `exceptfds`，所以本代码「任一就绪就查 `SO_ERROR`」**能工作**，但 `ready` 的数量语义与 POSIX 不同（POSIX 里 `exceptfds` 也只表示 OOB）。**真正的判据是 `:1937` 的 `getsockopt(SO_ERROR)`**，这一点代码是对的 |

**迁移方案**：

1. `:1507` 拆字段：`DatagramSocketOptions::reuse_address`（UDP 广播，
   Windows 保留 `SO_REUSEADDR`）与 `StreamSocketOptions::exclusive_address`
   （TCP listen，Windows 用 `SO_EXCLUSIVEADDRUSE`）。**不要两边都设**
   （会互相抵消，见 `include.md` §7.12 GN 段）；
2. `:1927` 保留 `select` 写法（与 CPython `internal_select` 同款），但
   **加注释**说明「`exceptfds` 在 Winsock 是 OOB 集合，connect 失败靠
   `SO_ERROR` 判定」；若将来要支持 >64 个并发 connect，**换 `ConnectEx` + IOCP**
   （libuv `uv__tcp_connect` 的做法），`select` 的 `FD_SETSIZE=64` 是硬上限；
3. `:1907` 补 `WSAEALREADY` → 按「已在连接中」处理（重试 `select`），
   不要当错误返回。

### 1.5 R4 平台门（12, 1099：2 点）

**原代码**

```cpp
#if !defined(_WIN32)                                    // :12
...
#else  // _WIN32：Winsock 实现。Windows 头只在本 .cpp 内出现，公共头保持干净。
                                                        // :1099
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c` / `src/unix/tcp.c`
（同一 API 两份实现，靠构建系统选文件，**不用 `#if`**）↔
**CPython 3.8.2** `Modules/socketmodule.c`（同一个文件里 `#ifdef MS_WINDOWS`
分段，与本项目同款）↔ **curl 8.5.0** `lib/select.c`（`#ifdef USE_WINSOCK` 分段）。

**等价性**：`不需迁移（已收口）`。这是**正确的组织方式**（与 CPython 同款）：
Windows 头（`winsock2.h`/`windows.h`）只出现在 `.cpp` 内，公共头
`go2cpp/rd_net/socket.hpp` 不含任何平台头——这正是 `include.md` §0.1
「收口」的定义。

**迁移方案**：**不改**。但补一条构建门禁：

```cmake
# 验收：公共头不得出现 winsock2.h / windows.h / sys/socket.h
add_test(NAME rd_net_public_header_purity
         COMMAND ${CMAKE_COMMAND} -P ${CMAKE_SOURCE_DIR}/cmake/check_header_purity.cmake
                 include/go2cpp/rd_net/socket.hpp include/go2cpp/rd_net/event_loop.hpp)
```

`#endif  // _WIN32`（`:2160`）同样不需迁移。

---

## 2. `src/rd_net/event_loop.cpp`（6 点）

### 2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **E1** 平台门与头 | 9, 14, 15, 16 | 4 | `#if !defined(_WIN32)`、`<poll.h>`、`<sys/eventfd.h>`、`<unistd.h>` | 不需迁移 ×4 |
| **E2** poll 等待 | 406 | 1 | `poll(2)` | 近似 ×1 |
| **E3** Windows 后端 | 642 | 1 | `#else` + `WSAEventSelect`/`WaitForMultipleObjectsEx` | 近似 ×1 |
| **合计** | — | **6** | — | **0 / 2 / 0 / 4** |

### 2.2 E1 平台门与头（9, 14, 15, 16：4 点）

**原代码**

```cpp
#if !defined(_WIN32)          // :9
...
#include <poll.h>             // :14  poll(2) + pollfd（:406）
#include <sys/eventfd.h>      // :15  eventfd（:94）
#include <unistd.h>           // :16  read/write/close（唤醒管道）
```

**开源库等价实现**：**libuv 1.53.0** `src/win/core.c`（`uv_loop_t` 的 Windows
后端：IOCP + `uv_async_t` 的唤醒事件）↔ **CPython 3.8.2**
`Modules/selectmodule.c`（`select.poll` 的 Windows 分支只有 socket）↔
**curl 8.5.0** `lib/select.c`（`#ifdef USE_WINSOCK` 段）。

**等价性**：`不需迁移（已收口）`。逐行：

| 行 | 头/门 | Windows 接管者 |
|---|---|---|
| 9 | 平台门 | `:642` 的 `#else` 是它的另一半；一对门 |
| 14 | `<poll.h>` | `WSAPOLLFD`（`net_types.hpp:274`）；但 Windows 后端**不用 poll**，用 `WSAEventSelect` |
| 15 | `<sys/eventfd.h>` | **无等价物**：`eventfd` 是「可读写的 64 位计数器 + 可 poll 的 fd」；Windows 用 `CreateEventA(nullptr, FALSE, FALSE, nullptr)`（自动重置事件，`:786`） |
| 16 | `<unistd.h>` | `read`/`write` 唤醒 fd → `SetEvent`/`WaitForSingleObject`；`close` → `CloseHandle` |

**`eventfd` 的语义差**（这是本模块唯一「无等价物」的底层原语，但被 `CreateEvent`
**替代**而非「不可移植」）：

| 维度 | `eventfd(EFD_NONBLOCK)` | `CreateEventA(FALSE, FALSE)` |
|---|---|---|
| 计数 | 64 位累加（`write` 加、`read` 清零） | 二值（signaled/not） |
| 合并 | 多次 `write` 累加，一次 `read` 取走全部 | 多次 `SetEvent` 仍是一个信号 |
| 等待 | `poll` 可读 | `WaitForSingleObject`/`WaitForMultipleObjectsEx` |
| 溢出 | `EAGAIN`（计数到 `UINT64_MAX-1`） | 不存在 |

**对本项目无影响**：唤醒只需要「有没有待处理 Post/Stop」，**不需要计数**
（`DrainPostedTasks` 每轮整批排空，`:1105`）。所以 `CreateEvent` 的「二值合并」
正好等价。**但要写进契约**：若将来有人依赖「唤醒次数」，会丢事件。

**迁移方案**：不改结构；在 `event_loop.hpp` 的注释里补一句
「唤醒事件是二值的，`Post` 多次可能合并为一次唤醒——`Run` 每轮必须整批
排空 `posted`，不得假设「一次唤醒一个任务」」。

### 2.3 E2 poll 等待（406：1 点）

**原代码**

```cpp
// step4: 刷新 poll 集合并按最近定时器截止时间计算超时；EINTR 重试，其它错误 Stop 退出。
const int ready = ::poll(impl_->pollfds.data(),
                         static_cast<nfds_t>(impl_->pollfds.size()),
                         timeout_ms);
if (ready < 0) {
  if (errno == EINTR) { continue; }
  Stop();
  break;
}
DispatchReadyEvents(ready);
```

**开源库等价实现**：**libuv 1.53.0** `src/win/poll.c:406 uv_poll_init` /
`:514 uv_poll_start`（**不用 `WSAPoll`**，走 AFD 的 `NtDeviceIoControlFile`）↔
**curl 8.5.0** `lib/select.c:272 Curl_poll`（Windows 上用 `select` 而非
`WSAPoll`，理由见 02 §7.1）↔ **CPython 3.8.2** `Modules/selectmodule.c`
（Windows 的 `poll` 只支持 socket）。

**等价性**：`近似等价`。`poll(2)` 的四条语义与 Windows 的对应：

| `poll(2)` 语义 | Windows 现实 | 本项目的处置 |
|---|---|---|
| 水平触发（数据未读完，下次仍报可读） | `WSAEventSelect` 是**边沿触发**：`FD_READ` 只在「从无数据到有数据」时置位，**必须 `WSAEnumNetworkEvents` 重置** | `:1274` 已调用 `WSAEnumNetworkEvents`（`:1251` 注释「取事件并**重置事件对象**」）——**这是正确的，也是 curl `multi.c:1325` 的同款做法** |
| 一次等待任意多个 fd | `WaitForMultipleObjectsEx` 最多 64 个句柄 | `kMaxWaitHandles = 64`（`:696`），索引 0 给唤醒事件 → 63 socket |
| 超时是 `int` 毫秒 | `DWORD` 毫秒 | 一致；`INFINITE` 用 `-1` 映射（`:1120`） |
| `EINTR` 重试 | Windows 无 `EINTR` | Windows 后端不需要该分支 |
| 非 socket 的 fd（pipe/eventfd） | `WaitForMultipleObjectsEx` **可以**等任意 `HANDLE`（含事件、管道） | 唤醒事件直接进等待集合，不需要 `self-pipe` |

**迁移方案**：**不改**（Windows 后端已经是正确写法）。要补的是**容量契约**：

```cpp
// event_loop.hpp
// Windows 后端：单 loop 最多 63 个 socket（MAXIMUM_WAIT_OBJECTS=64 - 唤醒事件）。
// 超过时 AttachDatagram/AttachStream 返回 false；调用方必须降级为「多 loop 分片」。
```

### 2.4 E3 Windows 后端（642：1 点）

**原代码**

```cpp
#else  // defined(_WIN32)：Winsock 事件后端（WSAEventSelect + WaitForMultipleObjectsEx）。
...
/// @details 为什么不用 WSAPoll：WSAPoll 在 Windows 上有已知缺陷（对非阻塞
///          connect 完成后不报 POLLOUT、UDP 的 POLLOUT/POLLHUP 语义与 poll(2)
///          不一致），且它**无法等待一个非 socket 的 HANDLE**...
///          本实现改用 WSAEventSelect + WaitForMultipleObjectsEx ... 代价是句柄数受
///          MAXIMUM_WAIT_OBJECTS=64 约束——每个 loop 最多 63 个 socket。
constexpr std::size_t kMaxWaitHandles = 64;                  // :697
...
fresh.event = ::WSACreateEvent();                            // :854
if (::WSAEventSelect(fresh.socket, fresh.event, FD_READ) == SOCKET_ERROR) { ... }  // :858
...
const DWORD ready = ::WaitForMultipleObjectsEx(               // :1122
    handle_count, impl_->handles.data(), FALSE, wait_ms, FALSE);
```

**开源库等价实现**：**curl 8.5.0** `lib/multi.c:402 WSACreateEvent`
+ `:1239 WSAEventSelect` + `:1310 WSAWaitForMultipleEvents`
+ `:1325/:1360 WSAEnumNetworkEvents` + `:1370 WSAResetEvent`（**完整的
「WSAEventSelect 事件循环」参考实现**）↔ **libuv 1.53.0** `src/win/poll.c:406`
（另一条路：AFD，无 63 上限）↔ **boost 1.83**
`libs/asio/include/boost/asio/detail/win_iocp_socket_service_base.hpp:53`
（第三条路：IOCP，无 63 上限）。

**等价性**：`近似等价`，**四件逐项**（任务点名的 `:642-696` 段落）：

| # | 件 | 内容 |
|---|---|---|
| 1 | **代码点定位** | `event_loop.cpp:642`（门）+ `:696`（`kMaxWaitHandles`）+ `:854/:858`（注册）+ `:1122`（等待）+ `:1274`（消费/重置） |
| 2 | **开源库等价** | curl 8.5.0 `lib/multi.c:402/1239/1310/1325/1370`（同款四步）；libuv 1.53.0 `src/win/poll.c:406/514`（AFD 路线）；boost 1.83 `win_iocp_socket_service_base.hpp:53`（IOCP 路线） |
| 3 | **等价性** | **逐步对齐**：① `WSACreateEvent` ↔ curl `:402`；② `WSAEventSelect(FD_READ)` ↔ curl `:1239`；③ `WaitForMultipleObjectsEx(handle_count, handles, FALSE, wait_ms, FALSE)` ↔ curl `:1310` 的 `WSAWaitForMultipleEvents(1, &event, FALSE, timeout, FALSE)`（curl 只等 1 个聚合事件，本项目等 N 个 per-socket 事件**更精确**，能直接定位到 slot，不需要 `WSAEnumNetworkEvents(s, NULL, ...)` 二次扫描）；④ `WSAEnumNetworkEvents(slot.socket, slot.event, &events)` ↔ curl `:1325`（curl 传 `NULL` 只查不清，因为它的同一个事件对象被所有 socket 共享） |
| 4 | **迁移方案** | **保持现状**（判定「符合」）。补三条：① 63 上限要从 `Attach*` 冒泡到调用方并给降级（多 loop 分片）；② `WSAEnumNetworkEvents` 的 `iErrorCode[FD_CLOSE_BIT]` **当前没检查**（`:1274` 只判返回值），对端 reset 时靠 `recv` 的错误码兜底——可以接受，但要写进注释；③ 若将来需要 `FD_WRITE`（发送缓冲可写），**不能**只在 attach 时注册一次：`FD_WRITE` 是**边沿**（`WSAEventSelect` 的 `FD_WRITE` 只在「从不可写变可写」时触发），每次 `send` 返回 `WSAEWOULDBLOCK` 后必须重新 `WSAEventSelect` 注册 |

**为什么判「近似」而不是「等价」**：两者的**主语义**（「等到至少一个 socket
可读」）一致，但三处不同：① 触发模型（水平 vs 边沿，靠 `WSAEnumNetworkEvents`
补偿）；② 容量（无上限 vs 63）；③ 事件类型（`POLLHUP`/`POLLERR` vs
`FD_CLOSE`，UDP 上无 `FD_CLOSE`）。这三条都是**契约级**差异，不能当等价。

---

## 3. 跨文件主题：`WSAEventSelect + WaitForMultipleObjectsEx` 的四件分析（汇总）

任务点名的 `event_loop.cpp:642-696` 已判「符合」，本节把**四件**集中写一遍，
避免读者在 §2.4 的表格里来回找：

### 3.1 原代码（完整四步）

```cpp
// 注册（每个 socket 一个事件对象）
fresh.event = ::WSACreateEvent();                                   // :854
if (::WSAEventSelect(fresh.socket, fresh.event, FD_READ) == SOCKET_ERROR) {  // :858
  ::WSACloseEvent(fresh.event); return false;
}
// TCP 额外注册 FD_CLOSE
if (::WSAEventSelect(fresh.socket, fresh.event, FD_READ | FD_CLOSE) == SOCKET_ERROR) {  // :903

// 等待（事件对象数组 + 毫秒超时）
const DWORD ready = ::WaitForMultipleObjectsEx(
    handle_count, impl_->handles.data(), FALSE, wait_ms, FALSE);     // :1122

// 消费 + 重置（边沿 → 水平 的桥）
WSANETWORKEVENTS events{};
if (::WSAEnumNetworkEvents(slot.socket, slot.event, &events) == SOCKET_ERROR) {  // :1274
  DetachSlot(slot_index); return;
}
```

### 3.2 开源库等价实现

| 步骤 | curl 8.5.0 | libuv 1.53.0 | boost 1.83 |
|---|---|---|---|
| 建事件 | `lib/multi.c:402 WSACreateEvent` | 不用（AFD） | 不用（IOCP） |
| 注册 | `lib/multi.c:1239 WSAEventSelect`（所有 socket 共用 1 个事件） | `src/win/poll.c:406 uv_poll_init`（`NtDeviceIoControlFile`） | `win_iocp_socket_service_base.hpp:53`（`CreateIoCompletionPort`） |
| 等待 | `lib/multi.c:1310 WSAWaitForMultipleEvents(1, ...)` | `GetQueuedCompletionStatus` | `GetQueuedCompletionStatus` |
| 消费 | `lib/multi.c:1325/:1360 WSAEnumNetworkEvents` | `io_status.Status` | `overlapped->Internal` |

### 3.3 等价性：三条契约差异

1. **触发模型**：`poll` 水平 vs `WSAEventSelect` 边沿。补偿 = `WSAEnumNetworkEvents`
   （本项目 `:1274` 已做）；**漏做会导致死锁**（事件不再置位，socket 永远不被 drain）。
2. **容量**：`poll` 无上限 vs `MAXIMUM_WAIT_OBJECTS=64`。本项目用 63（留 1 个
   给唤醒事件），`Attach*` 超限返回 `false`。
3. **事件集合**：`POLLIN/POLLOUT/POLLERR/POLLHUP` vs `FD_READ/FD_WRITE/FD_CLOSE/FD_ACCEPT`。
   本项目只注册 `FD_READ`（UDP）与 `FD_READ|FD_CLOSE`（TCP），**避开了 `FD_WRITE`
   的边沿坑**——这是正确的取舍（发送侧用「直接 send + 失败即丢/重试」，
   不需要写就绪通知）。

### 3.4 迁移方案

**保持现状**（这是本模块唯一「已经按工业做法写对」的地方）；补：

```cpp
// 1) 容量降级：Attach* 返回 false 时，Transport 层按 63 个 socket 分片成多 loop。
// 2) iErrorCode 检查（可选，防御性）：
if (events.iErrorCode[FD_CLOSE_BIT] != 0 && slot.is_stream) {
  // 对端 reset：直接走 OnClosed，不必等 recv。
}
// 3) 注释里禁止承诺 FD_WRITE 可用（当前没注册，将来也不要在 attach 时一次性注册）。
```

---

## 4. 模块总结

### 4.1 27 点 → 章节映射（逐文件对账）

| # | 文件 | INVENTORY 点数 | 本文节 | 结算（等价/近似/不可能/不需） |
|---:|---|---:|---|---|
| 1 | `src/rd_net/socket.cpp` | 21 | §1 | 2 / 7 / 1 / 11 |
| 2 | `src/rd_net/event_loop.cpp` | 6 | §2 | 0 / 2 / 0 / 4 |
| **合计** | **2 文件** | **27** | — | **2 / 9 / 1 / 15** |

> 逐列求和：等价 2、近似 9、不可能 1、不需 15，**2 + 9 + 1 + 15 = 27**。
> 行号之和：socket 9+6+4+2=21、event_loop 4+1+1=6。

### 4.2 三档分布（合计 27）

| 判定 | 点数 | 占比 | 主要构成 |
|---|---:|---:|---|
| **等价** | **2** | 7.4% | `TCP_NODELAY`（`:833`）、`FIONBIO`（`:1529`） |
| **近似等价** | **9** | 33.3% | `SO_REUSEADDR` ×2、`sendto`、`send`、`recv`、`connect`、`select`、`poll`、WFMO 后端 |
| **不可能等价** | **1** | 3.7% | `recvmsg(MSG_TRUNC)` 的真实报文长度（`:720`） |
| **不需迁移** | **15** | 55.6% | 9 个 POSIX 头 + 2 个 socket 门 + 4 个 event_loop 头/门 |
| **合计** | **27** | 100% | — |

**怎么读这张表**：

- **55.6% 是「不需迁移」**，因为两个文件**都已经有 Windows 分支**——本模块
  的工作量不在「写实现」，而在「校正 4 个语义缺陷」（§4.3）。
- **唯一的「不可能」**（`:720`）是**能力缺失**，不是「没写」：Windows 拿不到
  UDP 真实报文长度。处置是「统一语义为截断 + 缓冲大小」，不是「假装等价」。
- **2 个「等价」** 都是 socket 选项级（数值/参数布局完全一致），可以放心替换。

### 4.3 新发现的待重构项（建议补进 README §8）

| # | 问题 | 位置 | 类型 | 优先级 |
|---|---|---|---|---|
| **R1** | **Windows 的 `SO_REUSEADDR` 语义相反**：`DatagramSocket` 与 `StreamSocket` 共用 `reuse_address` 选项，但 Windows 上它允许端口劫持；TCP listen 必须换 `SO_EXCLUSIVEADDRUSE` | `src/rd_net/socket.cpp:1507`（对照 libuv `src/win/tcp.c:346`） | 正确性/安全 | **P1** |
| **R2** | **`select` 的 `exceptfds` 在 Winsock 是 OOB 集合**，不是错误集合；当前「writefds 或 exceptfds 就绪 → 查 SO_ERROR」能工作但语义靠巧合，注释也没写清 | `src/rd_net/socket.cpp:1913-1937` | 注释一致性 | **P2** |
| **R3** | **`kTruncated` 语义两端不一致**：Linux 返回真实长度，Windows 返回缓冲大小；`OnDatagram` 拿到的 `length` 在两端含义不同 | `src/rd_net/socket.cpp:720`（Linux）/ `:1744` 附近（Windows 注释） | 正确性 | **P1** |
| **R4** | **63 句柄上限无降级路径**：`Attach*` 超限返回 `false`，上层 `Transport`/`Sfu` 直接失败，没有「多 loop 分片」或「友好错误」 | `src/rd_net/event_loop.cpp:697/850` | 架构 | **P1** |
| **R5** | **`WSAEnumNetworkEvents` 的 `iErrorCode` 未检查**：对端 reset 时靠 `recv` 兜底；TCP 要等一次 `recv` 才发现，UDP 无 `FD_CLOSE` 只能靠 `recvfrom` 错误 | `src/rd_net/event_loop.cpp:1274` | 正确性（弱） | **P2** |
| **R6** | **`WSAENETRESET` 未映射**：`MapSendError`（`:1264`）/`MapRecvError`（`:1284`）只覆盖 `WSAECONNRESET`/`WSAECONNABORTED`，保活失败断连会落到 `kIoError`（调用方不会当「连接已断」处理） | `src/rd_net/socket.cpp:1264-1300` | 正确性 | **P2** |

### 4.4 未核实项（**如实列出，不假装已验证**）

| # | 项 | 为什么未核实 | 建议的验证方式 |
|---|---|---|---|
| 1 | Windows 上 `SO_REUSEADDR` 的「端口劫持」是否在 Win10 1903+ 被缓解 | 只按 MSDN 与 libuv 注释推断，未实测 | Windows 上两个进程先后 `bind` 同一 UDP 端口，观察第二个是否成功 |
| 2 | `WaitForMultipleObjectsEx` 的 64 上限是否在 Win10 上仍是 64 | `MAXIMUM_WAIT_OBJECTS` 是编译期常量，未在真机跑 63/64 边界 | Windows 上 attach 63 个 socket（成功）与第 64 个（失败），断言返回值 |
| 3 | `WSAENETRESET`（保活失败断连）在收发路径的归类 | 已确认 `MapSendError:1264`/`MapRecvError:1284` **未覆盖**它（grep 无命中），但「应归 `kReset` 还是 `kIoError`」是产品语义，不是事实问题 | 在 Windows 上开 `SO_KEEPALIVE` 后拔网线，观察 `recv` 返回码；再决定映射 |
| 4 | `select` 在 Winsock 上对「非阻塞 connect 完成」的 `exceptfds` 行为 | MSDN 说失败时 socket 进 `exceptfds`，但未在 Win7/Win10 实测 | 最小 demo：连接一个关闭的端口，打印 `writefds`/`exceptfds`/`SO_ERROR` |
| 5 | `WSARecvMsg` 是否真拿不到真实长度 | 只读 libuv 的 `WSAEMSGSIZE` 处理（`udp.c:411`/`:482`），未自己调 `WSARecvMsg` | Windows 上发 2000B 到 1500B 缓冲，打印 `WSARecvMsg` 的 `dwFlags`/返回值 |
| 6 | `curl 8.5.0` 的 `multi.c:1239` 段落是否就是「完整流程」 | 读了 1239–1330 与 1300–1370，未读 `Curl_poll` 的完整实现 | `sed -n "1100,1400p" lib/multi.c` 通读一遍 |

### 4.5 引用最多的开源库

| 排名 | 项目 | 被引用点（示意） |
|---|---|---|
| 1 | **libuv 1.53.0** | `src/win/tcp.c:346/1595/1612`（bind/connect/不设 REUSEADDR）、`src/win/udp.c:226/310/411/467/482/1027`（bind/recv/WSAEMSGSIZE）、`src/win/poll.c:406/514`（AFD） |
| 2 | **curl 8.5.0** | `lib/multi.c:402 WSACreateEvent`、`:1239 WSAEventSelect`、`:1310 WSAWaitForMultipleEvents`、`:1325/:1360 WSAEnumNetworkEvents`、`:1370 WSAResetEvent`、`lib/select.c:98/124/272` |
| 3 | **CPython 3.8.2** | `Modules/socketmodule.c:607/608`（`WSAEWOULDBLOCK` 映射）、`:744 internal_select`、`:3141 sock_connect_impl`、`Modules/selectmodule.c`（Windows poll 只支持 socket） |

（其后是 **boost 1.83** `win_iocp_socket_service_base.hpp:53`——只作「IOCP 路线」
的对照，不是必须依赖。）

### 4.6 与 `platform_diff/` 各章的分工（避免重复）

| 问题 | 去哪看 |
|---|---|
| `int fd` vs `SOCKET`、`sendmsg` 族、`iovec↔WSABUF`、`SO_REUSEADDR` 语义相反 | **02-socket.md** §1–§4 |
| `errno` vs `WSAGetLastError` 的 23 条映射、`MSG_*` 数值差异 | **02-socket.md** §5–§6 |
| `WSAPoll` 的 Win7 bug、四家都不用它的证据 | **02-socket.md** §7.1 / **01-io-model.md** §0 |
| `poll`/`epoll`/IOCP 的就绪模型对比 | **01-io-model.md** §1–§6 |
| **某个 `文件:行` 对应哪个开源库函数、怎么改、收到哪里** | **本文档** |

### 4.7 本文档状态

| 项 | 值 |
|---|---|
| 覆盖文件 | 2 / 2（`INVENTORY.md` §`src/rd_net` 全部有代码点的文件；`protocol.cpp` 实测 0 点） |
| 覆盖代码点 | 27 / 27；2 行对账表逐列求和 = 27 |
| 四件齐 | 27 / 27（每个点都有 `文件:行` + 原代码 + 库引用 + 等价性 + 迁移方案） |
| 「不需迁移」的收口位置 | 15 / 15（`platform/net_types.hpp:97-420` + 本文件的 `#if/#else` 门） |
| 三档分布 | 等价 2 / 近似 9 / 不可能 1 / 不需 15 |
| 新发现待重构项 | 5 条（§4.3） |
| 未核实项 | 6 条（§4.4），**没有一条被写成「已验证」** |
| 参考源码 | `/tmp/refsrc/`（`\\wsl$\Ubuntu\tmp\refsrc\`），4 个库的真实源码 |

> **下一步（不属于本文档范围）**：R1（`SO_REUSEADDR` 拆分）与 R3（`kTruncated`
> 语义统一）是 Windows 正确性的前置；R4（63 上限）要在 `Transport` 层给降级。
> 每落地一条，回到 `INVENTORY.md` 把 `src/rd_net` 对应文件的 `TODO` 改成 `DONE`。
