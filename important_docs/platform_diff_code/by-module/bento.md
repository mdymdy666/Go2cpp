# bento · `src/bento` 代码级迁移分析（15 文件 / 119 点）

> **本文档层级**：**代码点 → 开源库 `文件:函数`（带版本）→ 等价性 → 迁移方案**。
> `socket`/`sendmmsg`/`MSG_*`/`SO_*`/`errno` 的**语义层论证**见
> [`../../platform_diff/02-socket.md`](../../platform_diff/02-socket.md)（下称 **02**）、
> `poll`/`epoll`/IOCP 见 [`../../platform_diff/01-io-model.md`](../../platform_diff/01-io-model.md)（下称 **01**）、
> 路径与编码见 [`../../platform_diff/11-paths-and-encoding.md`](../../platform_diff/11-paths-and-encoding.md)（下称 **11**）。
> **本项目真树**：`/UserData/CodexWorkSpace/Go2cpp`（Windows 侧 `\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）。
> **计数依据**：`INVENTORY.md` §`src/bento`（15 文件 / 119 点），逐文件对账见 §0.1。

---

## 0. 口径与覆盖对账

### 0.1 119 点 → 章节映射

| 文件 | INVENTORY 点数 | 本文分组 | 结算（等价 / 近似 / 不可能 / 不需） |
|---|---:|---|---|
| `src/bento/net/link.cpp` | 16 | L1–L5（§1.2–§1.6） | 0 / 7 / 7 / 2 |
| `src/bento/net/udp_batch.cpp` | 15 | U1–U3（§2.2–§2.4） | 0 / 6 / 1 / 8 |
| `src/bento/app/file_browser.cpp` | 21 | B1–B5（§3.2–§3.6） | 0 / 13 / 0 / 8 |
| `src/bento/app/capability.cpp` | 20 | C1–C2（§4.2–§4.3） | 0 / 7 / 2 / 11 |
| `src/bento/app/fetch.cpp` | 10 | F1–F3（§5.2–§5.4） | 0 / 3 / 0 / 7 |
| `src/bento/net/keystore.cpp` | 6 | K1（§6.2） | 0 / 0 / 0 / 6 |
| `src/bento/net/socks5.cpp` | 6 | S1–S2（§7.2–§7.3） | 0 / 4 / 0 / 2 |
| `src/bento/net/tcp_proxy.cpp` | 5 | P1–P2（§8.2–§8.3） | 0 / 3 / 0 / 2 |
| `src/bento/net/udp_transport.cpp` | 5 | T1–T2（§9.2–§9.3） | 0 / 3 / 0 / 2 |
| `src/bento/net/tcp_transport.cpp` | 4 | R1–R2（§10.2–§10.3） | 0 / 2 / 0 / 2 |
| `src/bento/net/peer_hub.cpp` | 3 | H1（§11.2） | 0 / 2 / 0 / 1 |
| `src/bento/net/command.cpp` | 3 | M1（§12.2） | 0 / 1 / 0 / 2 |
| `src/bento/net/http_server.cpp` | 3 | E1（§13.2） | 0 / 1 / 0 / 2 |
| `src/bento/net/coap.cpp` | 1 | A1（§14.2） | 0 / 0 / 0 / 1 |
| `src/bento/app/backup.cpp` | 1 | D1（§15.2） | 0 / 0 / 0 / 1 |
| **合计** | **119** | 15 文件 / 32 组 | **0 / 52 / 10 / 57** |

> 逐列求和：0+52+10+57 = **119**；逐文件求和 = 16+15+21+20+10+6+6+5+5+4+3+3+3+1+1 = 119。

**0 点文件（不在 119 内，但必须记录一处缺陷）**：

```
src/bento/net/channel.cpp   src/bento/net/crypto.cpp    src/bento/net/fec.cpp
src/bento/net/frame.cpp     src/bento/net/mqtt.cpp      src/bento/net/peer_hub.cpp(已计)
src/bento/net/relay.cpp     src/bento/net/websocket.cpp ...
```

`channel.cpp`（2401 行，bento 的 **UDP 可靠层**：`reorder`/`FEC`/`ack`，**不是** `src/concurrency/channel.cpp`）
`grep -cE '__linux__|_WIN32|#include <(unistd|sys/)'` = **0**，所以 `INVENTORY` 没把它算进 119 是对的。
**但它有两处 `std::getenv`**（`:304` `BENTO_REORDER_FILTER`、`:311` `BENTO_ADAPTIVE_FEC`）——
`getenv` 在 Windows 上是 **ANSI 版**（按 `CP_ACP` 解释值），非 ASCII 值会乱码（**11 §1** 已点名 `channel.cpp:304`）。
这是「119 点之外的平台相关点」，**不虚报进覆盖率**，单列在此（§16.4 P2）。

### 0.2 判定口径（本模块专用）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 目标平台 1:1，零补偿 | 本模块**没有**——连 `htons`/`inet_pton` 都算「近似」（要做 `WSAStartup` + 错误域） |
| **近似等价** | 主语义可对齐，但**对象模型 / 错误域 / 标志位 / 批量语义**至少一项不同 | `sendmmsg`→循环 `WSASendTo`（§1.5/§2.4）；`renameat2(NOREPLACE)`→`MoveFileExW(...,0)`（§3.6/§5.4）；`SO_REUSEADDR` 语义相反（§2.3） |
| **不可能等价** | 目标平台**没有对应能力**，只能换模型或显式禁用 | `SO_REUSEPORT`（§2.3 ★）、`MSG_ERRQUEUE`/`IP_RECVERR`（§1.5）、`eventfd` 计数器语义（§1.6）、`epoll`（§4.3） |
| **不需迁移** | 条件编译指令 / 平台分支起点 / 平台头；或该分支**已有完整 Windows 实现** | `keystore.cpp` 的 3 个 `_WIN32` 分支（`_O_NOINHERIT`/`SecureZeroMemory`）；`link.cpp:322` 的 REUSEPORT 门 |

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根（本文路径相对于它） |
|---|---|---|
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` |
| **curl** | **8.5.0** | `/tmp/refsrc/curl-8.5.0/` |
| **boost** | **1.83**（Asio 1.28.2） | `/tmp/refsrc/boost/` |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` |
| **SQLite** | **3.8.2** | `/tmp/refsrc/sqlite3-3.8.2/` |

### 0.4 模块级前置结论（先看这一段，再看逐点）

**`src/bento` 在 Windows 上不是「部分不可用」，而是「一个文件都编不过」**。两条证据：

1. **头是无条件的**：`link.cpp:12-14`、`tcp_proxy.cpp:12-13`、`udp_transport.cpp:12-13`、
   `tcp_transport.cpp:12-13`、`socks5.cpp:40-41`、`http_server.cpp:15-16`、`peer_hub.cpp:12`、
   `command.cpp:27-28`、`coap.cpp:12`、`backup.cpp:39`、`capability.cpp:29-40`、
   `file_browser.cpp:32-36`、`keystore.cpp:29-35` —— 全部**直接写在文件顶层**，
   没有 `#if defined(__linux__)` 包裹。Windows 上 `#include <linux/errqueue.h>` /
   `<sys/eventfd.h>` / `<unistd.h>` 都是 fatal error；
2. **CMake 不排除**：`cmake/Go2CppBento.cmake`（851 行）里 **`WIN32` 零命中**
   （`grep -n 'WIN32' cmake/Go2CppBento.cmake` → 0）——
   对比 `cmake/Go2CppModules.cmake` 对 `debug_server.cpp` 的 `if (NOT WIN32)`，
   bento **没有任何平台门**。

**只有 `udp_batch.cpp` 的头是包着的**（`:16-18` `#if defined(__linux__)` + `<unistd.h>`），
所以它是唯一「能编过、但整个 Open/SendBatch/RecvBatch 被 `#if !defined(__linux__)` 挡成 return false」
的文件。**「能编过」不等于「能用」**——这正是 §2 的重点。

> 这一条与任务给的「`udp_batch.cpp:201` 会编译失败」**不完全一致**，本文按实测口径写（见 §2.3 的「审计口径 vs 实测口径」）。

---

---

## 0.6 分层问题：`capability.cpp` 是**底座职责漏到应用层**（2026-11-09 用户质疑触发）

> 用户原话：「这个和 bento 有什么关系，跨模块不是基层底座的事情吗」

### 事实

`src/bento/app/capability.cpp`（20 点）里有 **4 处是纯平台能力探测**：

| 行 | 代码 | 探测什么 |
|---|---|---|
| `:348` | `::epoll_create1(EPOLL_CLOEXEC)` | epoll 是否可用 |
| `:509` | `::getifaddrs(&addresses)` | 本地网卡枚举是否可用 |
| `:550` | `::statfs(options.tmp_path.c_str(), &info)` | 临时目录是否 tmpfs（`f_type`） |
| `:36-37` | `#include <sys/statfs.h>`、`<sys/statvfs.h>` | 上述两个的头 |

### 问题：这些与 bento **无关**

- 它们是**平台能力**，任何模块（`network`/`os`/`concurrency`/`bento`）都可能需要；
- 放在 `src/bento/app/` 下 → 其他模块要么**重复实现**、要么**根本不知道存在**；
- Windows 适配时，这段会**随 bento（最后适配的应用层）一起被推迟**，导致底座能力缺位。

### 正确分层

```
src/platform/capability_probe.cpp        ← 应该在这里（底座）
  ├─ ProbeEpoll()       → bool + 失败原因
  ├─ ProbeGetifaddrs()  → bool + 失败原因
  ├─ ProbeTmpfs(path)   → enum { kTmpfs, kOther, kUnknown }
  └─ ProbeUnixSocket()  → bool（一并补上，Win10 1803 前不可用）
src/bento/app/capability.cpp             ← 只做「把探测结果映射到 bento 的功能开关」
```

### 对本模块判定的影响

这 4 点从 `近似等价` 改判为：**`不可能等价`（能力本身跨平台不同）+ 分层问题（应下沉到 `platform/`）**。
迁移方案不是「给 Windows 等价实现」，而是**先下沉、再在底座里给 Windows 实现**——
否则同一段探测会在每个模块里出现一次。

### 与 `scheduler` 的对比（**两类不同的问题**）

| 模块 | 做法 | 判定 |
|---|---|---|
| `concurrency/scheduler.cpp:2136-2139` | 定义 `IoIdlePoller{ std::function<int(int)> poll; std::function<void()> wake; }`，由 `IOManager`（`io.cpp:2517`）**注入实现** | ✅ **分层正确**：scheduler 不依赖 epoll/IOCP，换后端时 scheduler **零改动** |
| `bento/app/capability.cpp:348` | 直接 `#include <sys/epoll.h>` + `::epoll_create1()` | ❌ **分层泄漏**：应用层直接写平台调用，无注入点 |

> 这正是用户质疑的价值：**「跨模块」有两种——一种是靠抽象解耦（正确），一种是职责放错地方（需要搬）**。
> 我在早期报告里把 `scheduler` 的事说成「跨模块未实测」，方向错了：它根本不需要跨模块改动。

## 1. `src/bento/net/link.cpp`（16 点）

### 1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **L1** 平台头 | 12, 13, 14 | 3 | `<linux/errqueue.h>` / `<sys/eventfd.h>` / `<unistd.h>` | 不可能 ×2 / 不需 ×1 |
| **L2** `SO_REUSEPORT` 平台门 | 322 | 1 | `#if !defined(_WIN32)`（**正确样板**） | 不需 ×1 |
| **L3** 建链 | 259, 299, 326, 352 | 4 | `inet_pton` / `socket(SOCK_NONBLOCK\|SOCK_CLOEXEC)` / `setsockopt(SO_REUSEPORT)` / `bind` | 近似 ×3 / 不可能 ×1 |
| **L4** 收发生态 | 431, 481, 512, 536, 596 | 5 | `recvmsg(MSG_ERRQUEUE)` / `sendto` / `poll` / `recvfrom` / `recvmmsg` | 近似 ×4 / 不可能 ×1 |
| **L5** `eventfd` 唤醒 | 958, 1035, 1205 | 3 | `eventfd` / `write` / `read` | 不可能 ×3 |
| **合计** | — | **16** | — | **0 / 7 / 7 / 2** |

> 3+1+4+5+3 = **16**。

### 1.2 L1 平台头（12, 13, 14：3 点）★ 「有平台分支但编不过」

**原代码**（`link.cpp:9-14`，**顶层无条件**）

```cpp
 #include "go2cpp/bento/net/link.hpp"
 #include "go2cpp/platform/net_types.hpp"
 #include <linux/errqueue.h>   // :12  —— Linux 专有：struct sock_extended_err
 #include <sys/eventfd.h>      // :13  —— Linux 专有：eventfd(2)
 #include <unistd.h>           // :14  —— close/read/write/getpid
```

**开源库等价实现**：
- **`<linux/errqueue.h>`**：**libuv 1.53.0** `src/unix/udp.c:143 uv__udp_recvmsg_errqueue`（Linux 侧）
  ↔ `src/win/udp.c` **完全没有 errqueue**（Windows 的 ICMP 错误通过 `WSARecvFrom` 的
  `WSAECONNRESET` 返回，**没有**带 `sock_extended_err` 的 out-of-band 队列）；
- **`<sys/eventfd.h>`**：**libuv 1.53.0** `src/win/async.c:71 uv__async_notify`
  （`PostQueuedCompletionStatus`，IOCP 的伪完成包）；
- **`<unistd.h>`**：**libuv 1.53.0** `src/win/fs.c:1283 fs__unlink` / `uv_fs_close`
  （Windows 侧 `close` → `CloseHandle`，`read`/`write` → `ReadFile`/`WriteFile`）。

**等价性**：
- `12`：`不可能等价`——`MSG_ERRQUEUE` + `IP_RECVERR`/`IPV6_RECVERR` 是 **Linux 专有**的错误队列机制
  （让应用看到 ICMP 端口不可达/需要分片）。Winsock **没有**等价物：`WSARecvFrom` 只把
  `WSAECONNRESET` 当**一次失败**返回，无法区分「ICMP 不可达」与「对端 RST」，也拿不到
  `ee_origin`/`ee_info`（MTU 值）。**PMTUD 的丢失探测因此不可迁移**；
- `13`：`不可能等价`（理由见 §1.6）；
- `14`：`不需迁移`——`net_types.hpp` 已经提供 `close` 的映射，但**这一行本身要在 Windows 上删掉/条件化**，
  见下。

**迁移方案**（这是本文件**最高优先级的动作**，比 §1.3–§1.6 都高）：

```cpp
// 现状（Windows 上第一行就 fatal error）
#include <linux/errqueue.h>
#include <sys/eventfd.h>
#include <unistd.h>

// 正确形态（照 udp_batch.cpp:16-18 的写法）
#if defined(__linux__)
#include <linux/errqueue.h>
#include <sys/eventfd.h>
#include <unistd.h>
#endif
```

然后：
1. `RecvErrorQueue`（:431 所在函数）整体放进 `#if defined(__linux__)`，Windows 侧返回
   「不支持」——**不要**用 `WSARecvFrom` 的 `WSAECONNRESET` 假装等价（语义不同）；
2. `eventfd` 三件（:958/:1035/:1205）用 `#if defined(__linux__)` 包，Windows 侧退化到
   「调用线程轮询」——本项目 :960 已经写了「拿不到 eventfd 就退回调用线程轮询所有队列」的兜底，
   **正好可以复用**：Windows 上让 `m_rx_event_fd = -1` 即可；
3. `close`/`read`/`write` 用 `net_types.hpp` 的封装（已存在），删掉 `<unistd.h>`。

> **注意**：`link.cpp:322` 的 `#if !defined(_WIN32)`（§1.3）说明作者**知道**要做平台分支，
> 但只做了 REUSEPORT 那一处，**头文件这一层漏了**。这不是「设计不支持」，是**遗漏**——
> 对比 `debug_server.cpp` 的整文件门（`#if defined(_WIN32)` 空 TU），link.cpp 没有任何门。

### 1.3 L2 `SO_REUSEPORT` 平台门（322：1 点）——**全模块的正确样板**

**原代码**（`link.cpp:321-343`）

```cpp
 if (reuse_port) {
 #if !defined(_WIN32)                                  // :322
     const int reuse = 1;
     if (::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse)) != 0) {
         last_error = std::string("SO_REUSEPORT: ") + std::strerror(errno);
         ::close(fd);
         continue;
     }
 #else
     // Windows（Winsock）没有 SO_REUSEPORT，也不能拿 SO_REUSEADDR 顶替：
     // 后者在 Windows 上允许别人抢绑同一端口。这里显式告警一次，再按
     // 单进程监听继续——其余队列会在 bind 时失败，由 Link 退化为单队列。
     static std::once_flag reuse_port_warned;
     std::call_once(reuse_port_warned, [] {
         std::fprintf(stderr,
                      "[bento][warn] SO_REUSEPORT is unavailable on Windows; "
                      "UdpSocket degrades to single-process listen\n");
     });
 #endif
 }
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:188 uv__udp_maybe_bind`——
注释原文「There is no SO_REUSEPORT on Windows, Windows only knows SO_REUSEADDR. so we just
return an error directly when UV_UDP_REUSEPORT is requested for binding the socket.」，
代码 `if (flags & UV_UDP_REUSEPORT) return UV_ENOTSUP;`。

**等价性**：`不需迁移`——**这是 119 点里唯一一处「按工业做法写对了」的平台分支**：
1. 门是 `#if !defined(_WIN32)`（不是 `#if defined(__linux__)`）——语义正确：**除 Windows 外都有**；
2. Windows 分支**不假装成功**：不拿 `SO_REUSEADDR` 顶替（那会允许端口劫持，**02 §4.1**），
   而是 `fprintf` 明确告警 + 让上层退化；
3. 与 libuv 的 `UV_ENOTSUP` 是同一策略（**显式失败 > 静默半开**）。

**迁移方案**：**不改**。并把这一段的写法作为 §2.3（`udp_batch.cpp`）的修法模板。

### 1.4 L3 建链（259, 299, 326, 352：4 点）

**原代码**

```cpp
 // :259 解析点分十进制 IPv4
 if (::inet_pton(AF_INET, address.c_str(), &addr.sin_addr) != 1) { ... }

 // :299 建 socket：Linux 把 NONBLOCK/CLOEXEC 放进 type 位
 const int fd = ::socket(entry->ai_family, entry->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC,
                         entry->ai_protocol);

 // :326 多队列 REUSEPORT（在 #if !defined(_WIN32) 内）
 if (::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse)) != 0) { ... }

 // :352 bind（地址来自 getaddrinfo）
 if (::bind(fd, entry->ai_addr, entry->ai_addrlen) < 0) { ... }
```

**开源库等价实现**：
- **`inet_pton`**：**libuv 1.53.0** `src/inet.c:146 uv_inet_pton`（跨平台，Windows 走 `InetPtonW`
  或手写解析）；**CPython 3.8.2** `Modules/socketmodule.c:1072 setipaddr`（`InetPtonA`）；
- **`socket(SOCK_NONBLOCK|SOCK_CLOEXEC)`**：**libuv 1.53.0** `src/win/udp.c:188` 的
  `WSASocketW(..., WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT)`——**`WSA_FLAG_NO_HANDLE_INHERIT`
  就是 `SOCK_CLOEXEC` 的等价**；非阻塞在 Windows 上要 `ioctlsocket(FIONBIO)`
  （**curl 8.5.0** `lib/nonblock.c:67`）；
- **`SO_REUSEPORT`**：Windows **没有**（libuv 返回 `UV_ENOTSUP`）；
- **`bind`**：**libuv 1.53.0** `src/win/udp.c:319`（同一个 `uv__udp_maybe_bind` 里的
  `bind(handle->socket, addr, addrlen)`）。

**等价性**：
- `259`：`近似等价`——`InetPton` 在 Vista+ 才有（XP 要 `inet_addr`），错误码是 `WSAGetLastError`；
- `299`：`近似等价`，**两个标志都要换写法**：
  `SOCK_CLOEXEC` → `WSA_FLAG_NO_HANDLE_INHERIT`（Win8+ 才支持该 flag；Win7 要
  `SetHandleInformation`）；`SOCK_NONBLOCK` → `ioctlsocket(FIONBIO)`。**不是**「加个 `#ifdef` 就完」；
- `326`：`不可能等价`（同 §1.3，此处正确门掉了）；
- `352`：`近似等价`——`bind` 的 `sockaddr` 结构布局不同（`sockaddr_in` 的 `sin_len` 字段
  Windows 没有），但 `net_types.hpp` 已统一；错误码 `WSAEADDRINUSE` → `EADDRINUSE` 要映射。

**迁移方案**：
1. `inet_pton` → `net_types.hpp` 的 `InetPton` 封装（若没有就补，走 `InetPtonW`）；
2. `socket(...)` → 平台分支：

```cpp
#if defined(_WIN32)
    SOCKET fd = ::WSASocketW(entry->ai_family, entry->ai_socktype, entry->ai_protocol,
                             nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (fd != INVALID_SOCKET) {
        u_long nb = 1;
        ::ioctlsocket(fd, FIONBIO, &nb);          // SOCK_NONBLOCK 的等价
    }
#else
    int fd = ::socket(entry->ai_family, entry->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC,
                      entry->ai_protocol);
#endif
```

3. `bind` → 保持，但错误码经 `WsaToErrno`（`socket.cpp:238` 已有 23 条表）。

### 1.5 L4 收发生态（431, 481, 512, 536, 596：5 点）

**原代码**

```cpp
 // :431 从错误队列读 ICMP 错误（PMTUD 依赖）
 const ssize_t received = ::recvmsg(m_fd, &msg, MSG_ERRQUEUE | MSG_DONTWAIT);

 // :481 单发
 const ssize_t sent = ::sendto(fd, data, bytes, 0, (const sockaddr*)&peer, peer_len);

 // :512 等可读（带超时）
 const int result = ::poll(&descriptor, 1, timeout_ms);

 // :536 单收（带对端地址）
 const ssize_t received = ::recvfrom(fd, buffer, capacity, 0, (sockaddr*)&peer, &peer_length);

 // :596 批量收（一次 N 个）
 received = ::recvmmsg(fd, messages, (unsigned)n, MSG_DONTWAIT, nullptr);
```

**开源库等价实现**：
- **`recvmsg(MSG_ERRQUEUE)`**：**libuv 1.53.0** `src/unix/udp.c:143 uv__udp_recvmsg_errqueue`
  （Linux）↔ `src/win/udp.c` **无**；
- **`sendto`/`recvfrom`**：**libuv 1.53.0** `src/win/udp.c:1152 WSASendTo` /
  `:467 WSARecvFrom`；
- **`poll`**：**libuv 1.53.0** `src/win/poll.c:514 uv_poll_start`（`WSAPoll`）；
- **`recvmmsg`**：**libuv 1.53.0** `src/unix/udp.c:204 uv__udp_recvmmsg`（Linux 专有，且是
  `uv_udp_recv` 的**内部**优化）↔ Windows **没有** `recvmmsg`（**02 §2.1** 明确「无等价物」）。

**等价性**：
- `431`：`不可能等价`（理由见 §1.2 的 `12`）——**PMTUD 在 Windows 上只能靠系统自动 PMTUD**，
  应用层拿不到 `ee_info` 的 MTU 值；
- `481`：`近似等价`——`WSASendTo` 的参数是 `WSABUF`（`{ULONG len; char* buf;}`），
  **字段顺序与 `iovec` 相反**（**02 §2.3**）；返回 `SOCKET_ERROR` + `WSAGetLastError`；
- `512`：`近似等价`——`WSAPoll` 在 Vista+，但 **Win7 上连接失败时不报 `POLLOUT`**（**01 §0**）；
- `536`：`近似等价`——`WSARecvFrom` 的 `lpNumberOfBytesRecvd` 是 `LPDWORD`，且
  **缓冲不足返回 `WSAEMSGSIZE`**（Linux 是 `MSG_TRUNC`，**02 §2.4**）；
- `596`：`近似等价`——`recvmmsg` 要循环 `WSARecvFrom`，**性能差 N 倍**（N = 批大小），
  语义可保持（一包一槽位）。

**迁移方案**：
1. `431` → Windows 分支删掉整个 `RecvErrorQueue`，`Link::ProbePathMtu` 退化为「用固定 1200B
   起步 + 靠丢包重传自适应」，**不要**假装能拿到 `ee_info`；
2. `481/536` → 用 `net_types.hpp` 的 `SendTo`/`RecvFrom` 封装（已有 `iovec↔WSABUF` 搬运，
   见 `socket.cpp` 的 `SendMsgOnce:410`/`RecvMsgOnce:506`）；
3. `512` → `WSAPoll` + `WSAGetLastError` 兜底；
4. `596` → 循环 `WSARecvFrom`，**保留「一次最多 N 个」的契约**，只改实现。

### 1.6 L5 `eventfd` 唤醒（958, 1035, 1205：3 点）

**原代码**

```cpp
 // :958 每 Link 一个 eventfd，用于「接收线程 → 事件循环线程」的唤醒
 m_rx_event_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
 if (m_rx_event_fd < 0) {
     // 拿不到 eventfd 就退回「调用线程轮询所有队列」，不影响正确性。
 }

 // :1035 接收线程 push 成功后 write(1)
 const std::uint64_t one = 1;
 const ssize_t written = ::write(m_rx_event_fd, &one, sizeof(one));

 // :1205 事件循环线程 read 走全部计数
 std::uint64_t ticks = 0;
 const ssize_t consumed = ::read(m_rx_event_fd, &ticks, sizeof(ticks));
```

**开源库等价实现**：**libuv 1.53.0** `src/win/async.c:71 uv__async_notify`
（`PostQueuedCompletionStatus(loop->iocp, 0, 0, &handle->async_req)`）+
`src/win/core.c:236 CreateIoCompletionPort`；**SQLite 3.8.2** 无对应（不用事件唤醒）。

**等价性**：`不可能等价`，**核心是「计数器语义」**：
1. `eventfd` 是 **64 位计数器**：N 次 `write(1)` 后，一次 `read` 返回 N（**合并**）；
   Windows 的 `SetEvent` 是**布尔**（N 次只算 1 次）、`PostQueuedCompletionStatus` 是**队列**
   （N 个包，要 N 次 `GetQueuedCompletionStatus` 才能排空，**不合并**）；
2. 本项目的用法（:1035 写 1、:1205 读走全部）**正好依赖「合并」**——用 IOCP 伪包会让
   「一次 read 清空」变成「N 次循环」，语义要重写；
3. `EFD_NONBLOCK` 在 Windows 上没有对应（IOCP 的 `GetQueuedCompletionStatus` 本来就是非阻塞
   + 超时参数）。

**迁移方案**（**用户态重建计数器**，不要硬套 `SetEvent`）：

```cpp
// Windows 侧：atomic 计数 + IOCP 伪完成包（只做「唤醒」，不做「计数」）
std::atomic<std::uint64_t> m_rx_ticks{0};

// 生产者（:1035 的等价）
m_rx_ticks.fetch_add(1, std::memory_order_release);
::PostQueuedCompletionStatus(m_iocp, 0, kRxWakeupKey, nullptr);

// 消费者（:1205 的等价）
std::uint64_t ticks = m_rx_ticks.exchange(0, std::memory_order_acquire);   // 一次取走全部
```

**或者更简单**：本项目 :960 已经写了「拿不到 eventfd 就退回调用线程轮询」——
**Windows 上直接走这条兜底**（`m_rx_event_fd = -1`），代价是接收延迟从「即时唤醒」变成
「poll 间隔」，但**零平台代码**。这是**推荐方案**（P2，不是 P0）。

### 1.7 本文件合计

**合计**：16 点 = **等价 0 / 近似 7 / 不可能 7 / 不需迁移 2**。

- 不可能 7：`12`（`<linux/errqueue.h>`）、`13`（`<sys/eventfd.h>`）、`326`（`SO_REUSEPORT`）、
  `431`（`MSG_ERRQUEUE`）、`958`/`1035`/`1205`（`eventfd` 三件）；
- 近似 7：`259`、`299`、`352`、`481`、`512`、`536`、`596`；
- 不需 2：`14`（`<unistd.h>`，有 `net_types` 封装）、`322`（REUSEPORT 门，**正确样板**）。

---

## 2. `src/bento/net/udp_batch.cpp`（15 点）★ 重点问题 1

### 2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **U1** Linux-only 门 | 16, 17, 53, 98, 119, 164, 255, 343 | 8 | 1 个 `#if defined(__linux__)` 头门 + 4 个 `#if !defined(__linux__)` 整函数门 + 2 个 `#if defined(__linux__)` 段门 | 不需 ×8 |
| **U2** 建 socket 与 REUSEPORT ★ | 179, 195, 201, 218 | 4 | `socket(SOCK_NONBLOCK\|SOCK_CLOEXEC)` / `SO_REUSEADDR` / **`SO_REUSEPORT`** / `bind` | 近似 ×3 / **不可能 ×1** |
| **U3** 批量收发 | 303, 364, 397 | 3 | `sendmmsg` / `poll` / `recvmmsg` | 近似 ×3 |
| **合计** | — | **15** | — | **0 / 6 / 1 / 8** |

> 8+4+3 = **15**。

### 2.2 U1 Linux-only 门（16, 17, 53, 98, 119, 164, 255, 343：8 点）

**原代码**

```cpp
 #if defined(__linux__)                     // :16
 #include <unistd.h>                       // :17
 #endif

 // :53 Resolve：非 Linux 直接失败
 #if !defined(__linux__)
     (void)endpoint; ...
     *error = "UdpBatchSocket is only implemented on Linux";
     return false;
 #else
     ...getaddrinfo...
 #endif

 // :98 ToEndpoint / :119 CloseFds 的 Linux 段门
 // :164 Open：非 Linux 直接失败
 // :255 SendBatch：非 Linux 直接失败
 // :343 RecvBatch：非 Linux 直接失败
```

**开源库等价实现**：**libuv 1.53.0** `src/unix/udp.c:204 uv__udp_recvmmsg`（Linux 批量收）
↔ `src/win/udp.c`（无批量 API）；**CPython 3.8.2** `Modules/socketmodule.c` 的
`socket.recvmmsg` **只在 Linux 编**（`#ifdef __linux__`）。

**等价性**：`不需迁移`——这 8 个门本身是**正确的**（显式失败 > 半残实现）。但**必须接受它们的后果**：
`UdpBatchSocket` 在 Windows 上**整个类不可用**（`Resolve`/`Open`/`SendBatch`/`RecvBatch`
全部 `return false`），不是「慢一点」。

**迁移方案**：1. 门不改；2. 但要在 `udp_batch.hpp` 里给一个**编译期能力位**——`defined()` 只能用于
`#if`，**不能写进 `constexpr`**（`!defined(__linux__)` 在 MSVC/MinGW 上直接编译失败）：

```cpp
#if defined(__linux__)
inline constexpr bool kMultiQueueUdpSupported = true;
#else
inline constexpr bool kMultiQueueUdpSupported = false;
#endif
```

让调用方（`link.cpp` 的 `UdpBatch` 路径）`if constexpr` 就分支掉，而不是运行时拿到 `false` 再猜；
3. 文档化「Windows 上多队列 UDP 不存在」。

### 2.3 U2 建 socket 与 `SO_REUSEPORT`（179, 195, 201, 218：4 点）★ 重点问题

**原代码**（`udp_batch.cpp:177-238`，`Open()` 的 `#else`（Linux）分支内）

```cpp
 bool reuse_ok = false;
 for (std::size_t i = 0; i < m_config.queues; ++i) {
     const int fd = ::socket(family, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);   // :179
     ...
     int one = 1;
     (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));             // :195
     int socket_buffer = 4 * 1024 * 1024;
     (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &socket_buffer, sizeof(socket_buffer));
     (void)::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &socket_buffer, sizeof(socket_buffer));
     if (m_config.reuse_port) {
         if (::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one)) == 0) {     // :201 ★
             if (i == 0) { reuse_ok = true; }
         } else if (i == 0) {
             // 内核不支持 REUSEPORT：继续用单队列，不算错误。
             reuse_ok = false;
         } else {
             ::close(fd);
             break;
         }
     }
     ...
     if (::bind(fd, reinterpret_cast<const sockaddr*>(&local), addr_len) < 0) { ... }  // :218
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:188 uv__udp_maybe_bind`
（`if (flags & UV_UDP_REUSEPORT) return UV_ENOTSUP;`，注释「There is no SO_REUSEPORT on Windows」）
↔ **curl 8.5.0** 无对应（curl 不用 `REUSEPORT`）；**SQLite 3.8.2** 无（不涉及 socket）。

**等价性**：`不可能等价`。三层论证（**与审计口径的差异必须写清**）：

| 口径 | 说法 | 核实结果 |
|---|---|---|
| **审计**（`docs/reports/windows-semantics-audit.md:36`） | 「`bento/net/udp_batch.cpp:201` 无平台分支 → **Windows 编译失败**」 | **不成立**：`:164` 的 `#if !defined(__linux__)` 把整个 `Open()` 的 Linux 实现包住了，Windows 上 `:201` **被预处理剔除**，不会编译失败 |
| **实测**（本文） | 能编过，但**功能整体禁用** | `:164-168` 直接 `*error = "UdpBatchSocket is only implemented on Linux"; return false;` |
| **改法成立的前提** | 一旦按 `link.cpp:322` 的模式给 `:201` 补 `_WIN32` 分支（即**不再用整函数禁用回避**） | **`:201` 立即编译失败**：Winsock 没有 `SO_REUSEPORT` 这个宏；`net_types.hpp:79` 明确「不提供 `SOCK_CLOEXEC`/`SOCK_NONBLOCK` 等 Linux 专有 socket 标志」，也**没有**补 `SO_REUSEPORT` |

**为什么「没有 REUSEPORT」不是「加个 `#ifdef` 就完」**（**02 §4.2**）：
Linux 的 `SO_REUSEPORT` 让**多个 socket 绑同一 port**，**内核按四元组哈希把包分发给其中一个**；
Windows 的 `SO_REUSEADDR` 是**「允许绑定已被使用的地址」**（甚至能抢绑正在 `LISTEN` 的端口，
**02 §4.1**），**完全没有分发**——包只会进最后绑定的那个 socket。**这不是「差一点」，是模型缺失**。

**迁移方案**（**三档，必须显式选一档，不能默认成功**）：

```cpp
// 方案 A（推荐，最小改动）：与 link.cpp:322 同款——显式 ENOTSUP + 退化单队列
#if defined(_WIN32)
    if (m_config.reuse_port) {
        // 不假装成功：让调用方知道多队列语义已丢失
        if (error != nullptr) {
            *error = "SO_REUSEPORT is unavailable on Windows; "
                     "UdpBatchSocket degrades to single queue";
        }
        // 二选一：
        //   (a) 硬失败：return false;            —— 调用方必须显式改配置
        //   (b) 软退化：m_config.queues = 1;     —— 与 :158-161 的「没有 REUSEPORT 时 queues=1」一致
    }
#endif
    // 注意：:201 本身要放进 #if !defined(_WIN32)，否则编译失败
```

`udp_batch.cpp:158-161` **已经有**这个退化逻辑：

```cpp
 if (!config.reuse_port) {
     // 同一端口只能被一个 socket 绑定；没有 REUSEPORT 时多队列无意义。
     config.queues = 1;
 }
```

所以正确做法是**把 `reuse_port` 在 Windows 上强制置 `false`**，让这段已有逻辑生效，
**而不是**留着 `reuse_port=true` 去撞 `:201`。

```cpp
// 方案 B（要真多队列）：用户态分发
// 单 socket 收（或 SO_REUSEADDR 多 socket + 单接收线程），按 flow hash 派发到工作队列。
// 代价：多一次用户态拷贝 + 单接收线程成为瓶颈；吞吐/延迟与 Linux 不可比（02 §4.2 原文）。
// 需要新增：flow hash（src 地址+端口+ dst 地址+端口 的 5 元组哈希）、每 worker 一个队列。
```

**验收**：
1. Windows 上 `UdpBatchSocket::Open(..., reuse_port=true, queues=4)` 必须**返回明确错误**
   （或 `queues` 被强制为 1 且 `stats().reuse_port == false`），**不能**出现「4 个 socket 都绑上了
   但只有一个收到包」的半开状态；
2. `:201` 行必须位于 `#if !defined(_WIN32)` 内（否则编译失败）——用
   `grep -n -B3 'SO_REUSEPORT' src/bento/net/udp_batch.cpp` 复核；
3. 与 `link.cpp:326` 的行为**一致**（同一套语义，两处不能一个 warn 一个静默）。

### 2.4 U3 批量收发（303, 364, 397：3 点）

**原代码**

```cpp
 // :303 一轮发 N 个（sendmmsg）
 const int written = ::sendmmsg(m_fds[queue], messages.data(), (unsigned)n, 0);

 // :364 等可读
 const int ready = ::poll(polled.data(), (nfds_t)polled.size(), timeout_ms);

 // :397 一轮收 N 个（recvmmsg）
 const int received = ::recvmmsg(m_fds[i], messages.data(), (unsigned)batch, 0, nullptr);
```

**开源库等价实现**：**libuv 1.53.0** `src/unix/udp.c:204 uv__udp_recvmmsg`（Linux 批量收）
与 `src/unix/udp.c:53 uv__udp_sendmsg1`（单发）↔ `src/win/udp.c:1152 WSASendTo`（**无批量**）；
**CPython 3.8.2** `Modules/socketmodule.c` 的 `recvmmsg` **只在 Linux 编**；
**curl 8.5.0** 不用 `sendmmsg`（逐包 `send`）。

**等价性**：`近似等价`（**02 §2.1** 的判定）：
- `sendmmsg` → 循环 `WSASendTo`：**部分成功语义可保持**（返回已发条数，不重试已入内核的包），
  但 **N 次系统调用 vs 1 次**，吞吐差 N 倍；
- `recvmmsg` → 循环 `WSARecvFrom`：「一包一槽位」的边界不变，但同样 N 倍系统调用；
- `poll` → `WSAPoll`（Win7 bug，**01 §0**）。

**迁移方案**：
1. 写 `SendBatchWin`：`for (i < n) { WSASendTo(...); if (失败) break; }`，返回 `i`；
   **必须**保持「首包失败就返回 0、不重试」的契约（与 `sendmmsg` 一致）；
2. `RecvBatchWin`：`for (i < batch) { WSARecvFrom(..., MSG_DONTWAIT); if (WSAEWOULDBLOCK) break; }`；
3. 性能补偿：Windows 侧把 `kMaxSendBatch` 调小（减少无效循环），或干脆退化为 `link.cpp` 的
   单包路径（**link 已经有一套完整的单包收发**——`udp_batch` 在 Windows 上可以整个删掉，
   由 `link` 承担，这比硬写一个慢 2× 的批量层更划算）。

### 2.5 本文件合计

**合计**：15 点 = **等价 0 / 近似 6 / 不可能 1 / 不需迁移 8**。

- 不可能 1：`201`（`SO_REUSEPORT`，**重点问题 1**）；
- 近似 6：`179`、`195`、`218`、`303`、`364`、`397`；
- 不需 8：`16`、`17`、`53`、`98`、`119`、`164`、`255`、`343`（Linux-only 门）。

---

## 3. `src/bento/app/file_browser.cpp`（21 点）

### 3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **B1** 头与 Linux 能力探测 | 32, 33, 34, 35, 36, 39, 38, 305 | 8 | 5 个 POSIX 头 + `<sys/syscall.h>` + 2 个 `#if defined(__linux__)` 门 | 不需 ×8 |
| **B2** stat 族 | 126, 705, 756 | 3 | `lstat`（根目录校验 / 源文件 / 目标存在性） | 近似 ×3 |
| **B3** 排他打开与拷贝 | 250, 258, 271, 302, 351, 361 | 6 | `open(O_EXCL\|O_NOFOLLOW)` / `read` / `write` / `unlink` / `open` / `close` | 近似 ×6 |
| **B4** 目录遍历 | 543, 556, 574 | 3 | `open(O_DIRECTORY\|O_NOFOLLOW)` / `readdir` / `fstatat(AT_SYMLINK_NOFOLLOW)` | 近似 ×3 |
| **B5** `renameat2(NOREPLACE)` | 308 | 1 | `syscall(SYS_renameat2, ..., RENAME_NOREPLACE)` | 近似 ×1 |
| **合计** | — | **21** | — | **0 / 13 / 0 / 8** |

> 8+3+6+3+1 = **21**。

### 3.2 B1 头与 Linux 能力探测（32–36, 38, 39, 305：8 点）

**原代码**

```cpp
 #include <dirent.h>        // :32
 #include <fcntl.h>        // :33
 #include <sys/stat.h>     // :34
 #include <sys/types.h>    // :35
 #include <unistd.h>       // :36
 #if defined(__linux__)    // :38
 #include <sys/syscall.h>  // :39  —— SYS_renameat2
 #endif
 ...
 #if defined(__linux__) && defined(SYS_renameat2)   // :305
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c` 的对应族——`src/win/fs.c:444 fs__open`、
`src/win/fs.c:2305 fs__stat`、`src/win/fs.c:2311 fs__lstat`、`src/win/fs.c:1283 fs__unlink`、
`src/win/fs.c:1626 fs__opendir`、`src/win/fs.c:2340 fs__rename`；
**CPython 3.8.2** `Modules/posixmodule.c` 的 `os_open_impl:8447`（`_wopen`）、`os_stat_impl:2612`、
`os_listdir_impl:3869`。

**等价性**：`不需迁移`（门本身正确）；但**这 7 个头全部无条件包含**（只有 `<sys/syscall.h>`
是包着的）——所以 **file_browser.cpp 在 Windows 上编译失败**（§0.4）。这是「头没收进平台层」
的典型，与 `keystore.cpp`（头也在顶层）同形，但 keystore 有完整的 `_WIN32` 实现兜底。

**迁移方案**：把 5 个头收进 `#if !defined(_WIN32)`（或全部由 `net_types.hpp` 提供），
Windows 侧只留 `net_types.hpp` + `std::filesystem`。**这是编译前提，不是可选项**。

### 3.3 B2 stat 族（126, 705, 756：3 点）

**原代码**

```cpp
 // :126 CheckRootDirectory：lstat 根目录（不跟随软链）
 struct stat info {};
 if (::lstat(root.c_str(), &info) != 0) { return MapErrno(errno); }

 // :705 CopyAtomically：lstat 源文件
 if (::lstat(source.c_str(), &source_info) != 0) { return MapErrno(errno); }

 // :756 目标存在性（==0 表示存在）
 if (::lstat(target.c_str(), &target_info) == 0) {
     if (!m_options.overwrite) { return FileBrowserStatus::kAlreadyExists; }
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:2311 fs__lstat` → `fs__stat_impl(req, 1)` →
`GetFileAttributesExW` + `FILE_FLAG_OPEN_REPARSE_POINT`（`:2224`）；`:2305 fs__stat`（跟随）；
**CPython 3.8.2** `Modules/posixmodule.c:2612 os_stat_impl`（Windows 走 `win32_stat`，
`follow_symlinks` 参数决定 `lstat`/`stat`）。

**等价性**：`近似等价`：
1. `lstat` 返回的 `st_mode` 在 Windows 上是**合成的**（libuv 用 `_S_IFDIR`/`_S_IFREG` +
   权限位全 0），`S_ISLNK` 靠 `FILE_ATTRIBUTE_REPARSE_POINT` 判；
2. **符号链接与 junction 都算 reparse point**，`lstat` 分不出「文件软链」和「目录 junction」
   （要 `FSCTL_GET_REPARSE_POINT` 读 tag）；
3. 错误码：`ENOENT` ← `ERROR_FILE_NOT_FOUND`/`ERROR_PATH_NOT_FOUND`，
   `ENOTDIR` ← `ERROR_DIRECTORY`，映射表要补。

**迁移方案**：用 `GetFileAttributesExW`（**不跟随**）+ `FILE_ATTRIBUTE_REPARSE_POINT`；
`S_ISLNK` 映射到「有 reparse point 且不是 mount point」；错误码经 `WsaToErrno` 同族的
`platform::MapSystemError`（**本文件 :303 的 `MapErrno` 已有一层，要扩到 Windows 错误码**）。

### 3.4 B3 排他打开与拷贝（250, 258, 271, 302, 351, 361：6 点）

**原代码**

```cpp
 // :250 排他创建临时文件（O_EXCL 防抢占、O_NOFOLLOW 防软链攻击）
 int OpenExclusiveTemp(const std::string& path) {
     return ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644);
 }
 // :258/:271 拷贝循环
 const ssize_t got = ::read(source_fd, buffer.data(), buffer.size());
 const ssize_t result = ::write(target_fd, buffer.data() + written, size - written);
 // :302 失败清理
 ::unlink(temp_path.c_str());
 // :351/:361 打开源文件、关目标
 int source_fd = ::open(source.c_str(), flags);
 const int close_target = ::close(target_fd);
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`——`UV_FS_O_CREAT|UV_FS_O_EXCL`
→ `CREATE_NEW`（`:525`），`O_NOFOLLOW` → `FILE_FLAG_OPEN_REPARSE_POINT`（`:2224`）；
**CPython 3.8.2** `Modules/posixmodule.c:8473 _wopen(path->wide, flags, mode)`——
**`_wopen` 就是 Windows 上 `open` 的等价**（`O_CLOEXEC` → `_O_NOINHERIT`）。

**等价性**：`近似等价`，四个标志逐个对：

| POSIX 标志 | Windows 等价 | 差异 |
|---|---|---|
| `O_CREAT\|O_EXCL` | `CREATE_NEW`（`CreateFileW` 的 `dwCreationDisposition`） | 语义一致（目标存在就失败）；`_wopen` 的 `_O_CREAT\|_O_EXCL` 也映射到它 |
| `O_NOFOLLOW` | `FILE_FLAG_OPEN_REPARSE_POINT` | **语义不同**：前者是「目标是软链就失败」，后者是「打开软链本身而不是目标」——**要再判一次 reparse point 才能得到 `O_NOFOLLOW` 的拒绝语义** |
| `O_CLOEXEC` | `_O_NOINHERIT`（CRT）或默认不可继承（`CreateFileW` 的 `bInheritHandle=FALSE`） | 语义一致 |
| `0644` | 无（`CreateFileW` 的 `dwShareMode`/ACL 才是权限） | **权限位丢失**：Windows 上文件默认继承父目录 ACL，`0644` 不生效 |

**迁移方案**：
1. `OpenExclusiveTemp` → Windows 分支用 `_wopen(path, _O_WRONLY|_O_CREAT|_O_EXCL|_O_NOINHERIT|_O_BINARY, _S_IREAD|_S_IWRITE)`；
   **`O_NOFOLLOW` 要单独补**：打开后用 `GetFileInformationByHandleEx(FileAttributeTagInfo)`
   判 `FILE_ATTRIBUTE_REPARSE_POINT`，是则关掉 + 返回 `ELOOP`；
2. `read`/`write`/`close` → `_read`/`_write`/`_close`（CRT fd，与 `_wopen` 配套）；
   **不要**混用 `CreateFileW` 的 `HANDLE` 和 CRT fd；
3. `unlink` → `DeleteFileW`（`_unlink` 也行，但它是 ANSI 路径）；
4. `0644` → 显式 `SetNamedSecurityInfoW` 或**接受默认 ACL** 并在文档里写明差异。

### 3.5 B4 目录遍历（543, 556, 574：3 点）

**原代码**

```cpp
 // :543 打开目录 fd（O_DIRECTORY 只接受目录，O_NOFOLLOW 不跟随）
 const int directory_fd =
     ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
 // :556 枚举
 const struct dirent* item = ::readdir(handle.get());
 // :574 取条目 stat（不跟随软链）
 if (::fstatat(::dirfd(handle.get()), name.c_str(), &entry_info,
               AT_SYMLINK_NOFOLLOW) != 0) {
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1626 fs__opendir` → `FindFirstFileW`（`:1665`）、
`FindNextFileW`（`:1717`）、`FindClose`；**CPython 3.8.2** `Modules/posixmodule.c:3869 os_listdir_impl`
（Windows 走 `FindFirstFileW`，返回的 `WIN32_FIND_DATAW` 直接带 `dwFileAttributes` 与
`ftCreationTime` 等）。

**等价性**：`近似等价`：
1. `O_DIRECTORY` → `FILE_FLAG_BACKUP_SEMANTICS`（否则 `CreateFileW` 打不开目录）；
2. `readdir` 返回 `.`/`..`，`FindFirstFileW` **不返回**——本文件 :556 的循环**没有**跳过
   `.`/`..`（依赖 `fstatat` 过滤？需核对）→ Windows 侧行为不同；
3. `fstatat(dirfd, name, AT_SYMLINK_NOFOLLOW)` → `FindFirstFileW` 的 `WIN32_FIND_DATAW`
   **一次就带全部元数据**，不需要再 stat——**这是 Windows 的优势**，但代码结构要改（不能
   先 `readdir` 再 `fstatat`）。

**迁移方案**：Windows 分支整体换成 libuv `fs__opendir` 模式：`FindFirstFileW` 一次拿
`WIN32_FIND_DATAW`（含名字、属性、大小、时间），**不要**拆成「枚举 + 逐条 stat」——
后者在 Windows 上要多 N 次 `CreateFileW`，慢一个数量级。

### 3.6 B5 `renameat2(NOREPLACE)`（308：1 点）

**原代码**（`CommitNoReplace`，`file_browser.cpp:305-327`）

```cpp
 #if defined(__linux__) && defined(SYS_renameat2)
     if (::syscall(SYS_renameat2, AT_FDCWD, temp_path.c_str(), AT_FDCWD, target.c_str(),
                   1u /* RENAME_NOREPLACE */) == 0) {
         return FileBrowserStatus::kOk;
     }
     const int rename_error = errno;
     if (rename_error != ENOSYS && rename_error != EINVAL && rename_error != EOPNOTSUPP &&
         rename_error != ENOTSUP) { ... }
 #endif
 // fallback：硬链接 + unlink 模拟 RENAME_NOREPLACE
 if (::link(temp_path.c_str(), target.c_str()) != 0) { ... }
 ::unlink(temp_path.c_str());
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:2340 fs__rename` → `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING)`
（**这是覆盖语义**）；**「不覆盖」的等价**是 `MoveFileExW(..., 0)`——不传 `REPLACE_EXISTING` 时
目标存在返回 `ERROR_ALREADY_EXISTS`，**正好是 `RENAME_NOREPLACE` 的语义**；
**curl 8.5.0** `lib/rename.c:41 Curl_rename` 用的是 `REPLACE_EXISTING`（覆盖），
**CPython 3.8.2** `Modules/posixmodule.c:4210 internal_rename` 按 `is_replace` 区分
（`os.rename` 不覆盖、`os.replace` 覆盖）——**正是本项目要的两种语义**。

**等价性**：`近似等价`，两点差异：
1. **错误码**：`ERROR_ALREADY_EXISTS`（183）→ `EEXIST`，要映射；
2. **跨卷**：`renameat2` 跨卷返回 `EXDEV`（失败），`MoveFileExW` 不传 `MOVEFILE_COPY_ALLOWED`
   时同样失败（`ERROR_NOT_SAME_DEVICE`）——语义一致；**但** `MoveFileExW` 的原子性只在
   **同卷**保证，跨卷必须 `COPY_ALLOWED`（那就变成拷贝，不原子）——与 `renameat2` 一致。

**迁移方案**：

```cpp
#if defined(_WIN32)
    // 与 CPython 3.8.2 internal_rename(is_replace=0) 同款
    if (::MoveFileExW(Utf8ToWide(temp_path).c_str(), Utf8ToWide(target).c_str(), 0)) {
        return FileBrowserStatus::kOk;
    }
    const DWORD err = ::GetLastError();
    if (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS) {
        ::DeleteFileW(Utf8ToWide(temp_path).c_str());
        return FileBrowserStatus::kAlreadyExists;
    }
    ::DeleteFileW(...);
    return MapWin32Error(err);          // 扩 MapErrno 覆盖 Win32 错误码
#else
    ... 原 renameat2 + link fallback
#endif
```

**注意**：`:319` 的硬链接 fallback（`::link`）在 Windows 上 **不能用**——
`CreateHardLinkW` 只支持 NTFS，FAT/exFAT 会失败；而 `MoveFileExW(...,0)` 在所有文件系统上都能
给出「不覆盖」语义，**比硬链接 fallback 更稳**。

### 3.7 本文件合计

**合计**：21 点 = **等价 0 / 近似 13 / 不可能 0 / 不需迁移 8**。

- 近似 13：`126`、`705`、`756`（stat 族）、`250`、`258`、`271`、`302`、`351`、`361`（打开/拷贝）、
  `543`、`556`、`574`（目录）、`308`（`renameat2`）；
- 不需 8：`32`–`36`、`38`、`39`、`305`。

---

## 4. `src/bento/app/capability.cpp`（20 点）

### 4.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **C1** Linux 头 | 29, 30, 31, 33, 34, 35, 36, 37, 38, 39, 40 | 11 | `dirent`/`fcntl`/`ifaddrs`/`net/if`/`sys/{epoll,resource,stat,statfs,statvfs,types,utsname}`/`unistd` | 不需 ×11 |
| **C2** 能力探测调用 | 104, 109, 118, 305, 348, 509, 551, 566, 633 | 9 | `open`/`fstat`/`read`（读 `/proc`）· `opendir`（`/proc/self/fd`）· `epoll_create1` · `getifaddrs` · `statfs` · `statvfs` · `uname` | 近似 ×7 / **不可能 ×2** |
| **合计** | — | **20** | — | **0 / 7 / 2 / 11** |

> **已决策（见 `Q04`）**：`capability.cpp` 的 `/proc/self/fd` 类探测只保留计数口径；要明细的调用方得到 `kPlatformUnsupported`，不做「看起来有、其实没有」的降级。

### 4.2 C1 Linux 头（29–40：11 点）

**原代码**

```cpp
 #include <dirent.h>          // :29
 #include <fcntl.h>          // :30
 #include <ifaddrs.h>        // :31
 #include <net/if.h>         // :32（未单独计点，与 31 同族）
 #include <sys/epoll.h>      // :33
 #include <sys/resource.h>   // :34
 #include <sys/stat.h>       // :35
 #include <sys/statfs.h>     // :36
 #include <sys/statvfs.h>    // :37
 #include <sys/types.h>      // :38
 #include <sys/utsname.h>    // :39
 #include <unistd.h>         // :40
```

**开源库等价实现**：**libuv 1.53.0** 的 `src/win/util.c` 是这些探测的**集合替代**：
`src/win/util.c:650 uv_interface_addresses`（`GetAdaptersAddresses`，替代 `getifaddrs`）、
`src/win/util.c:1564 uv_os_uname`（`RtlGetVersion` + 注册表 `ProductName`，替代 `uname`）、
`src/win/fs.c:3807 uv_fs_statfs` → `src/win/fs.c:3118 fs__statfs`（`NtQueryVolumeInformationFile`，
替代 `statfs`/`statvfs`）、`src/win/util.c:486 uv_resident_set_memory`（`GetProcessMemoryInfo`）；
**CPython 3.8.2** `Modules/posixmodule.c` 的 `os.statvfs` **在 Windows 上不存在**（只在 POSIX 编）。

**等价性**：`不需迁移`（头本身）。但**这 12 行全部无条件**——所以 `capability.cpp` 在 Windows 上
**编译失败**（同 §0.4）。且这不是「探测代码」该有的形态：**能力探测模块本身在 Windows 上
一个头都编不过**，这是本模块最讽刺的一处。

**迁移方案**：把 12 个头收进 `#if !defined(_WIN32)`；Windows 分支直接 include `<winsock2.h>` +
`<iphlpapi.h>`（`GetAdaptersAddresses`）+ `<psapi.h>`（`GetProcessMemoryInfo`）+ `<io.h>`。

### 4.3 C2 能力探测调用（104, 109, 118, 305, 348, 509, 551, 566, 633：9 点）

**原代码**

```cpp
 // :104/:109/:118 ReadFile：读 /proc 文件（st_size 为 0，不能整块读）
 const UniqueFd descriptor(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
 if (::fstat(descriptor.get(), &info) != 0 || !S_ISREG(info.st_mode)) { return false; }
 const ssize_t count = ::read(descriptor.get(), buffer.data(), buffer.size());

 // :305 ProbeSelfFd：数 /proc/self/fd 的条目
 DIR* directory = ::opendir(path.c_str());          // path = proc_root + "/self/fd"

 // :348 ProbeEpoll：探测 epoll 可用
 const int descriptor = ::epoll_create1(EPOLL_CLOEXEC);

 // :509 ProbeNetIf：网卡列表
 if (::getifaddrs(&addresses) != 0) { ... }

 // :551 ProbeTmpfs / :566 ProbeRootReadonly
 if (::statfs(options.tmp_path.c_str(), &info) != 0) { ... }
 if (::statvfs(options.root_path.c_str(), &info) != 0) { ... }

 // :633 ProbeKernel
 if (::uname(&info) != 0) { ... }
```

**开源库等价实现**：
- `104/109/118`：**libuv 1.53.0** `src/win/fs.c:444 fs__open`（`_wopen` 等价）；
- `305`：**libuv 1.53.0** `src/win/fs.c:1626 fs__opendir`（`FindFirstFileW`）——**但 `/proc/self/fd`
  这个路径在 Windows 上不存在**，API 等价不代表「探测目标」存在；
- `348`：**libuv 1.53.0** `src/win/core.c:236 CreateIoCompletionPort`（IOCP，**完成模型**）；
- `509`：**libuv 1.53.0** `src/win/util.c:650 uv_interface_addresses`（`GetAdaptersAddresses`）；
- `551/566`：**libuv 1.53.0** `src/win/fs.c:3807 uv_fs_statfs` → `:3118 fs__statfs`；
- `633`：**libuv 1.53.0** `src/win/util.c:1564 uv_os_uname`。

**等价性**：

| 行 | 判定 | 理由 |
|---|---|---|
| `104` | 近似 | `open` 可等价（`_wopen`），但 `ReadFile` 的**用途**是读 `/proc`；Windows 上没有这些文件 |
| `109` | 近似 | `fstat` + `S_ISREG`：`_fstat` 的 `st_mode` 是合成的（同 §3.3） |
| `118` | 近似 | `read` → `_read`；`/proc` 文件 `st_size=0` 这个前提在 Windows 上无意义 |
| `305` | **不可能** | `/proc/self/fd` 在 Windows 上不存在；等价探测是 `GetProcessHandleCount`（**只给总数**，给不出明细） |
| `348` | **不可能** | `epoll` 是**就绪**模型，IOCP 是**完成**模型（**01 §1**）。「探测 epoll 是否可用」在 Windows 上**没有对应问题**——但这个 `CapabilityItem` 本身要报「不支持」而不是「失败」 |
| `509` | 近似 | `GetAdaptersAddresses` 要**两阶段**（先取 size 再分配），且返回的是 `IP_ADAPTER_ADDRESSES` 链表，字段名与 `ifaddrs` 完全不同 |
| `551` | 近似 | `statfs` 的 `f_type`（文件系统类型）在 Windows 上**拿不到**（`NtQueryVolumeInformationFile` 只给容量），这是**信息缺失** |
| `566` | 近似 | `statvfs` 的 `f_flag`（只读标志）→ `GetVolumeInformationW` 的 `FILE_READ_ONLY_VOLUME`；`f_bavail` 要自己算（配额） |
| `633` | 近似 | `uname` 的 `sysname/nodename/release/version/machine` → `uv_os_uname` 的五字段；**`release` 在 Win11 上要靠 build number 区分**（libuv `:1610` 的注释就是干这个） |

**迁移方案**：
1. `ProbeSelfFd`（`305`）→ Windows 上**报「不可用」而不是「0 个 fd」**：
   `CapabilityItem{available=false, reason="GetProcessHandleCount only returns a total"}`；
2. `ProbeEpoll`（`348`）→ Windows 上整个 probe 换成 `ProbeIocp`（`CreateIoCompletionPort` +
   `CloseHandle`），能力名从 `epoll` 改成 `iocp`，**不要**沿用同一个 key（否则配置/断言全错）；
3. `getifaddrs` → `GetAdaptersAddresses` 两阶段（照 `uv_interface_addresses` 的写法）；
4. `statfs`/`statvfs` → `GetDiskFreeSpaceExW`（容量）+ `GetVolumeInformationW`（只读/文件系统名）
   两个 API 拼；
5. `uname` → `uv_os_uname` 同款（`RtlGetVersion` 动态取，**不要** `GetVersionEx`——它在 Win8.1+
   会谎报 6.2）。

> **已决策（见 `Q04`）**：`ProbeSelfFd`（`:305`）改 `GetProcessHandleCount`，能力项报 `available=false` + `reason`（**不填 0**）；跨进程 fd 明细不在能力探测的承诺范围内。

### 4.4 本文件合计

**合计**：20 点 = **等价 0 / 近似 7 / 不可能 2 / 不需迁移 11**。

---

## 5. `src/bento/app/fetch.cpp`（10 点）

### 5.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **F1** 头与 Linux 门 | 37, 38, 39, 41, 42, 43, 1546 | 7 | `<fcntl.h>`/`<linux/fs.h>`/`<sys/stat.h>`/`<sys/types.h>`/`<unistd.h>` + 2 个 `#if defined(__linux__)` 门 | 不需 ×7 |
| **F2** close/open | 474, 1098 | 2 | `close` 的 `EINTR` 重试 / `open(O_EXCL\|O_NOFOLLOW)` | 近似 ×2 |
| **F3** `renameat2(NOREPLACE)` | 1547 | 1 | `renameat2(..., RENAME_NOREPLACE)` | 近似 ×1 |
| **合计** | — | **10** | — | **0 / 3 / 0 / 7** |

### 5.2 F1 头与 Linux 门（37–43, 1546：7 点）

**原代码**

```cpp
 #include <fcntl.h>          // :37
 #if defined(__linux__)      // :38
 #include <linux/fs.h>       // :39  —— RENAME_NOREPLACE
 #endif
 #include <sys/stat.h>       // :41
 #include <sys/types.h>      // :42
 #include <unistd.h>         // :43
 ...
 #if defined(__linux__) && defined(RENAME_NOREPLACE)   // :1546
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`、`:2340 fs__rename`；
**CPython 3.8.2** `Modules/posixmodule.c:4210 internal_rename`（`is_replace` 两态）。

**等价性**：`不需迁移`（门本身）。但 `<fcntl.h>`/`<sys/stat.h>`/`<sys/types.h>`/`<unistd.h>`
**在顶层** → `fetch.cpp` 在 Windows 上编译失败（§0.4）。

### 5.3 F2 close/open（474, 1098：2 点）

**原代码**

```cpp
 // :474 关 fd 时对 EINTR 重试（Linux 的 close 可能被打断）
 while (::close(*fd) != 0 && errno == EINTR) { ignored = 1; }

 // :1098 排他创建临时文件
 const int opened =
     ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644);
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1283 fs__unlink` / `uv_fs_close`（`CloseHandle`）；
**CPython 3.8.2** `Modules/posixmodule.c` 的 `os_close_impl`（Windows 走 `_close`，
**`_close` 不会返回 `EINTR`**）。

**等价性**：
- `474`：`近似等价`，但**这段循环在 Windows 上是死代码**——Windows 的 `_close`/`CloseHandle`
  不会返回 `EINTR`（**02 §5**：「`EINTR` 在 Windows 不存在」）。保留它无害，但**不要**以为
  「重试能修复 Windows 上的 close 失败」——Windows 的 close 失败通常是句柄被占用；
- `1098`：`近似等价`（同 §3.4 的 `O_EXCL|O_NOFOLLOW` 四标志对）。

**迁移方案**：`close` → `_close`（保持 `while` 循环也无害）；`open` → `_wopen` +
`_O_NOINHERIT|_O_BINARY`，`O_NOFOLLOW` 用 reparse point 复查（§3.4）。

### 5.4 F3 `renameat2(NOREPLACE)`（1547：1 点）★ 静默失效

**原代码**（`fetch.cpp:1544-1568` 的 `CommitNoReplace`）

```cpp
 bool CommitNoReplace(const std::string& temp_path, const std::string& target,
                      FetchResult* result) {
 #if defined(__linux__) && defined(RENAME_NOREPLACE)
     if (::renameat2(AT_FDCWD, temp_path.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE) == 0) {
         return true;
     }
     const int rename_errno = errno;
     if (rename_errno == EEXIST) {
         result->status = FetchStatus::kTargetExists;
         ...
     }
     ...
 #else
     (void)temp_path;
     (void)target;
     (void)result;                 // ← 什么都没做
 #endif
     return false;                 // ← 非 Linux 上恒为 false，且 status 未设置
 }
```

**开源库等价实现**：**CPython 3.8.2** `Modules/posixmodule.c:4210 internal_rename`
（`is_replace=0` 时 `MoveFileExW(src, dst, 0)`）；**libuv 1.53.0** `src/win/fs.c:2340 fs__rename`
（**只做覆盖**，`MOVEFILE_REPLACE_EXISTING`）；**curl 8.5.0** `lib/rename.c:41 Curl_rename`
（同样只做覆盖）。

**等价性**：`近似等价`（`MoveFileExW(...,0)` 能给出同样的「不覆盖」语义）。**但这个代码点比
`file_browser.cpp:308` 严重得多**：
1. `file_browser` 有 `::link` fallback（虽然 Windows 上也不好用，但**至少有实现**）；
2. `fetch` 的 `#else` 是**空的**——非 Linux（含 macOS/Windows）上 `CommitNoReplace` **永远 `false`**，
   且 `result->status` **保持默认值**（没有 `kTargetExists`、没有 `kIoError`）；
3. `Fetch` 的 `overwrite=false` 是**安全默认**（不覆盖已有文件），所以在非 Linux 上
   **默认路径 100% 失败**，调用方只看到「落盘失败」而不知道原因。

**迁移方案**：

```cpp
#if defined(_WIN32)
    // 与 CPython 3.8.2 internal_rename(is_replace=0) 同款
    if (::MoveFileExW(Utf8ToWide(temp_path).c_str(), Utf8ToWide(target).c_str(), 0)) {
        return true;
    }
    const DWORD err = ::GetLastError();
    if (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS) {
        result->status = FetchStatus::kTargetExists;
        result->message = "目标已存在且未允许覆盖（并发落盘时后到者被拒绝）";
        return false;
    }
    result->status = FetchStatus::kIoError;
    result->message = "落盘 rename 失败: " + Win32ErrorText(err);
    return false;
#elif defined(__linux__) && defined(RENAME_NOREPLACE)
    ... 原逻辑
#else
    result->status = FetchStatus::kIoError;
    result->message = "当前平台不支持「不覆盖」落盘（缺 renameat2/RENAME_NOREPLACE）";
    return false;                       // ← 至少把 status 设上，不要静默
#endif
```

**验收**：非 Linux 上 `overwrite=false` 落盘到已存在目标 → `status == kTargetExists`；
到不存在目标 → **成功**（当前是失败）。

### 5.5 本文件合计

**合计**：10 点 = **等价 0 / 近似 3 / 不可能 0 / 不需迁移 7**。

---

## 6. `src/bento/net/keystore.cpp`（6 点）——**全模块唯一 100% 不需迁移的文件**

### 6.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **K1** 头与 `_WIN32` 分支 | 29, 33, 35, 38, 61, 71 | 6 | `<fcntl.h>`/`<sys/stat.h>`/`<unistd.h>` + 3 个 `_WIN32` 分支（`_O_NOINHERIT` / `kReadOnlyNoInherit` / `SecureZeroMemory`） | 不需 ×6 |
| **合计** | — | **6** | — | **0 / 0 / 0 / 6** |

### 6.2 K1 头与 `_WIN32` 分支（29, 33, 35, 38, 61, 71：6 点）

**原代码**

```cpp
 #include <fcntl.h>        // :29
 #include <sys/stat.h>     // :33
 #include <unistd.h>       // :35
 #if defined(_WIN32)       // :38
 #include "go2cpp/platform/net_types.hpp"  // winsock2 必须先于 windows.h；借用 SecureZeroMemory
 #include <io.h>                            // _O_NOINHERIT / _O_BINARY
 ...
 #if defined(_WIN32)       // :61
 constexpr int kReadOnlyNoInherit = _O_RDONLY | _O_NOINHERIT | _O_BINARY;
 #else
 constexpr int kReadOnlyNoInherit = O_RDONLY | O_CLOEXEC;
 #endif
 ...
 #if defined(_WIN32)       // :71
     // SecureZeroMemory 是 Windows 官方的「编译器不得优化掉」清零，语义等价。
     ::SecureZeroMemory(data, bytes);
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`（`_O_NOINHERIT` 对应的
`WSA_FLAG_NO_HANDLE_INHERIT`/`bInheritHandle=FALSE`）；**CPython 3.8.2**
`Modules/posixmodule.c:8473 _wopen(path->wide, flags, mode)`；`SecureZeroMemory` 对应
Linux 的 `explicit_bzero`（glibc 2.25+），本项目用 `volatile` 写零。

**等价性**：`不需迁移`——**这是 119 点里质量最高的一处**，三点都对：
1. `_O_NOINHERIT` 是 `O_CLOEXEC` 的**语义等价**（不是「降级」），注释 :59-60 明确写了
   「漏掉 `_O_NOINHERIT` 会让密钥 fd 泄漏给子进程——这是语义等价，不是降级」；
2. `SecureZeroMemory` 是「编译器不得优化掉」的官方保证，对应 Linux 的 `explicit_bzero`——
   **两边都是「不可被优化掉」的零化**，语义一致；
3. 头文件顺序（winsock2 必须先于 windows.h）已处理。

**迁移方案**：**不改**。这是全模块的**参照实现**——其他文件的平台分支应照这个标准写
（显式、有注释说明「为什么等价」、不留半残）。

### 6.3 本文件合计

**合计**：6 点 = **等价 0 / 近似 0 / 不可能 0 / 不需迁移 6**。

- 6 个点全部「不需迁移」：3 个头（`29/33/35`）+ 3 个 `_WIN32` 分支（`38/61/71`），
  且 3 个分支**都有完整 Windows 实现**（不是空的）。

---

## 7. `src/bento/net/socks5.cpp`（6 点）

### 7.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **S1** 头 | 40, 41 | 2 | `<fcntl.h>` / `<unistd.h>` | 不需 ×2 |
| **S2** 监听/接受/连接 | 599, 607, 737, 922 | 4 | `socket` / `bind`+`listen` / `accept` / `connect` | 近似 ×4 |
| **合计** | — | **6** | — | **0 / 4 / 0 / 2** |

### 7.2 S1 头（40, 41：2 点）

**原代码**：`#include <fcntl.h>`（:40）、`#include <unistd.h>`（:41），**无条件**。

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`（`_wopen`）。

**等价性**：`不需迁移`（头本身）。但**无条件 → Windows 编译失败**（§0.4）。

### 7.3 S2 监听/接受/连接（599, 607, 737, 922：4 点）

**原代码**

```cpp
 // :599 监听 socket（不带 NONBLOCK/CLOEXEC，后面用 fcntl 补）
 const int fd = ::socket(it->ai_family, SOCK_STREAM, IPPROTO_TCP);
 // :607 绑定 + 监听（失败就试下一个地址）
 if (::bind(fd, it->ai_addr, it->ai_addrlen) == 0 &&
     ::listen(fd, m_config.backlog) == 0) {
 // :737 接受（非阻塞，EINTR 重试）
 const int client_fd = ::accept(m_listen_fd, nullptr, nullptr);
 // :922 连上游（非阻塞 connect，之后 poll + SO_ERROR）
 const int rc = ::connect(upstream_fd, (const sockaddr*)&target.address, target.length);
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:703 uv__tcp_accept`（`AcceptEx`）、
`src/win/tcp.c:40 uv__tcp_nodelay`；**CPython 3.8.2** `Modules/socketmodule.c` 的
`internal_connect`（Windows 走 `WSAConnect`）。

**等价性**：`近似等价`：
1. **`connect` 的非阻塞语义不同**：Linux 返回 `EINPROGRESS`，Windows 返回
   `WSAEWOULDBLOCK`（**02 §5.1 #2**）；本文件 :922 之后读 `errno` 的地方**必须**改
   `WSAGetLastError`；
2. **`accept` 返回 `SOCKET`（64 位）**，本文件存 `int`（:737）→ 截断（**02 §1**）；
3. `bind`/`listen` 的错误码在 `WSAGetLastError` 里；
4. `SetReuseAddr`（:606）已经走 `platform::SetReuseAddr`——**这是正确做法**（Windows 侧会换
   `SO_EXCLUSIVEADDRUSE`，**02 §4.1**）。

**迁移方案**：全链路 `socket_t`/`SOCKET` + `WsaToErrno`；`connect` 的
`EINPROGRESS`/`WSAEWOULDBLOCK` 双判。

### 7.4 本文件合计

**合计**：6 点 = **等价 0 / 近似 4 / 不可能 0 / 不需迁移 2**。

---

## 8. `src/bento/net/tcp_proxy.cpp`（5 点）

### 8.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **P1** 头 | 12, 13 | 2 | `<fcntl.h>` / `<unistd.h>` | 不需 ×2 |
| **P2** 监听/接受/连接 | 201, 300, 344 | 3 | `socket` / `accept` / `connect` | 近似 ×3 |
| **合计** | — | **5** | — | **0 / 3 / 0 / 2** |

### 8.2 P1 头（12, 13：2 点）

**原代码**

```cpp
 #include <fcntl.h>   // :12
 #include <unistd.h>  // :13
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`（`_wopen` 的等价，
`O_CLOEXEC` → `bInheritHandle=FALSE`）；**CPython 3.8.2** `Modules/posixmodule.c:8473 _wopen`。

**等价性**：`不需迁移`（头本身）。但**无条件 → Windows 编译失败**（§0.4）。

**迁移方案**：包进 `#if !defined(_WIN32)`；Windows 侧用 `<io.h>` + `<winsock2.h>`
（`net_types.hpp` 已引入），`close` → `_close`/`closesocket`。

### 8.3 P2 监听/接受/连接（201, 300, 344：3 点）

**原代码**

```cpp
 // :201
 const int listen_fd = ::socket(listen_addr.ss_family, SOCK_STREAM, IPPROTO_TCP);
 // :300
 const int client_fd = ::accept(m_listen_fd, reinterpret_cast<sockaddr*>(&peer), &peer_len);
 // :344 非阻塞 connect，EINPROGRESS 由 :346 判定
 const int rc = ::connect(target_fd, (const sockaddr*)&m_target_addr, m_target_addr_len);
 if (rc != 0 && errno != EINPROGRESS) { ... }
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:703 uv__tcp_accept`（`AcceptEx`）、
`src/win/tcp.c:40 uv__tcp_nodelay`；**CPython 3.8.2** `Modules/socketmodule.c` 的
`internal_connect`（Windows 走 `WSAConnect`）。

**等价性**：`近似等价`——:346 的 `errno != EINPROGRESS` 是**P0 级错误**：
Windows 上非阻塞 `connect` 返回 `SOCKET_ERROR` + `WSAEWOULDBLOCK`，`errno` 是**陈旧值**，
判定为「立即失败」→ **代理连接永远走不通**（与 `02 §5.1 #2` 的 `socket.cpp:1229` 同型）。

**迁移方案**：:346 改：

```cpp
#if defined(_WIN32)
    const int wsa = ::WSAGetLastError();
    if (rc == SOCKET_ERROR && wsa != WSAEWOULDBLOCK && wsa != WSAEINPROGRESS) { ... }
#else
    if (rc != 0 && errno != EINPROGRESS) { ... }
#endif
```

### 8.4 本文件合计

**合计**：5 点 = **等价 0 / 近似 3 / 不可能 0 / 不需迁移 2**。

---

## 9. `src/bento/net/udp_transport.cpp`（5 点）

### 9.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **T1** 头 | 12, 13 | 2 | `<fcntl.h>` / `<unistd.h>` | 不需 ×2 |
| **T2** 建/绑/发 | 126, 257, 513 | 3 | `socket(SOCK_DGRAM)` / `bind` / `sendto(MSG_NOSIGNAL)` | 近似 ×3 |
| **合计** | — | **5** | — | **0 / 3 / 0 / 2** |

### 9.2 T1 头（12, 13：2 点）

**原代码**

```cpp
 #include <fcntl.h>   // :12
 #include <unistd.h>  // :13
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:188 uv__udp_maybe_bind`（Windows 的
socket 建/绑全在这一支）；**CPython 3.8.2** `Modules/socketmodule.c:1072 setipaddr`。

**等价性**：`不需迁移`（头本身）。但**无条件包含 → Windows 编译失败**（§0.4）。

**迁移方案**：包进 `#if !defined(_WIN32)`。

### 9.3 T2 建/绑/发（126, 257, 513：3 点）

**原代码**

```cpp
 // :126
 const int fd = ::socket(family, SOCK_DGRAM, IPPROTO_UDP);
 // :257
 if (::bind(fd, (const sockaddr*)&entry.storage, entry.length) != 0) { ... }
 // :513
 const ssize_t sent = ::sendto(m_fd, data, size, MSG_NOSIGNAL,
                               (const sockaddr*)&entry.storage, entry.length);
```

**开源库等价实现**：**libuv 1.53.0** `src/win/udp.c:1152 WSASendTo`、`:188 uv__udp_maybe_bind`。

**等价性**：`近似等价`，**`MSG_NOSIGNAL` 是关键差异**：
- `MSG_NOSIGNAL`（Linux）让「对端已关闭」时不发 `SIGPIPE`；
- Windows **没有 `SIGPIPE`**（**02 §6**），所以这个标志在 Windows 上**无意义**，但
  `WSASendTo` 也不接受它——传进去会 `WSAEINVAL`。**必须删掉**；
- `sendto` 失败返回 `SOCKET_ERROR`，错误码在 `WSAGetLastError`。

**迁移方案**：Windows 分支 `WSASendTo(..., 0, ...)`（flags 传 0），错误码走 `WsaToErrno`。

### 9.4 本文件合计

**合计**：5 点 = **等价 0 / 近似 3 / 不可能 0 / 不需迁移 2**。

---

## 10. `src/bento/net/tcp_transport.cpp`（4 点）

### 10.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **R1** 头 | 12, 13 | 2 | `<fcntl.h>` / `<unistd.h>` | 不需 ×2 |
| **R2** 连接/接受 | 214, 360 | 2 | `socket(SOCK_STREAM)` / `accept` | 近似 ×2 |
| **合计** | — | **4** | — | **0 / 2 / 0 / 2** |

### 10.2 R1 头（12, 13：2 点）

**原代码**

```cpp
 #include <fcntl.h>   // :12
 #include <unistd.h>  // :13
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:703 uv__tcp_accept`（accept 族）；
**CPython 3.8.2** `Modules/socketmodule.c:2828 sock_settimeout`（超时设置的正确类型）。

**等价性**：`不需迁移`（头本身）。但**无条件包含 → Windows 编译失败**（§0.4）。

**迁移方案**：包进 `#if !defined(_WIN32)`。

### 10.3 R2 连接/接受（214, 360：2 点）

**原代码**

```cpp
 // :214
 const int fd = ::socket(entry.storage.ss_family, SOCK_STREAM, IPPROTO_TCP);
 // :360
 const int fd = ::accept(m_fd, nullptr, nullptr);
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:703 uv__tcp_accept`、`:40 uv__tcp_nodelay`。

**等价性**：`近似等价`（同 §7.3：`SOCKET` 64 位、错误码域）。

**迁移方案**：全链路 `socket_t`。

### 10.4 本文件合计

**合计**：4 点 = **等价 0 / 近似 2 / 不可能 0 / 不需迁移 2**。

---

## 11. `src/bento/net/peer_hub.cpp`（3 点）

### 11.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **H1** 头与地址/批量发 | 12, 174, 644 | 3 | `<unistd.h>` / `inet_ntop` / `sendmmsg` | 不需 ×1 / 近似 ×2 |
| **合计** | — | **3** | — | **0 / 2 / 0 / 1** |

### 11.2 H1 头与地址/批量发（12, 174, 644：3 点）

**原代码**

```cpp
 #include <unistd.h>                                             // :12（无条件）
 if (::inet_ntop(AF_INET, &v4->sin_addr, text, sizeof(text)) != nullptr) { ... }  // :174
 ::sendmmsg(m_socket.fd(), messages, (unsigned)count, 0);     // :644
```

**开源库等价实现**：**libuv 1.53.0** `src/inet.c:35 uv_inet_ntop`（跨平台）、
`src/win/udp.c:1152 WSASendTo`（无批量）。

**等价性**：`12` 不需（头）；`174` 近似（`InetNtop` Vista+）；
`644` 近似（`sendmmsg` → 循环 `WSASendTo`，**02 §2.1**）。

**迁移方案**：`inet_ntop` → `InetNtopA`；`sendmmsg` → 循环（同 §2.4）。

### 11.3 本文件合计

**合计**：3 点 = **等价 0 / 近似 2 / 不可能 0 / 不需迁移 1**。

---

## 12. `src/bento/net/command.cpp`（3 点）

### 12.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **M1** 头与轮询 | 27, 28, 821 | 3 | `<signal.h>` / `<unistd.h>` / `poll` | 不需 ×2 / 近似 ×1 |
| **合计** | — | **3** | — | **0 / 1 / 0 / 2** |

### 12.2 M1 头与轮询（27, 28, 821：3 点）

**原代码**

```cpp
 #include <signal.h>      // :27
 #include <unistd.h>      // :28
 ...
 (void)::poll(fds, count, static_cast<int>(kCommandPollIntervalMs));   // :821
```

**开源库等价实现**：**libuv 1.53.0** `src/win/poll.c:514 uv_poll_start`（`WSAPoll`）。

**等价性**：`27`/`28` 不需（头，但无条件 → 编译失败）；`821` 近似（`WSAPoll`，Win7 bug）。

**迁移方案**：`poll` → `WSAPoll`；`<signal.h>` 的用途需核对（本文件可能只用 `SIGPIPE` 忽略——
Windows 无 `SIGPIPE`，整段可删）。

### 12.3 本文件合计

**合计**：3 点 = **等价 0 / 近似 1 / 不可能 0 / 不需迁移 2**。

---

## 13. `src/bento/net/http_server.cpp`（3 点）

### 13.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **E1** 头与 `pread` | 15, 16, 697 | 3 | `<fcntl.h>` / `<unistd.h>` / `pread` | 不需 ×2 / 近似 ×1 |
| **合计** | — | **3** | — | **0 / 1 / 0 / 2** |

### 13.2 E1 头与 `pread`（15, 16, 697：3 点）

**原代码**

```cpp
 #include <fcntl.h>   // :15
 #include <unistd.h>  // :16
 ...
 const ssize_t got = ::pread(file_fd, file_buffer.data(), body_size,
                             static_cast<off_t>(response.file->offset));   // :697
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:3292 uv_fs_read`（`req->fs.info.offset`，
Windows 侧用 `OVERLAPPED.Offset`/`ReadFile` 定位）；**CPython 3.8.2** `os.pread`
**在 Windows 上不存在**（`Modules/posixmodule.c` 的 `os_pread` 只在 POSIX 编）。

**等价性**：`近似等价`——`pread` 的「读指定偏移、不改文件指针」语义在 Windows 上要靠
`ReadFile` + `OVERLAPPED{Offset, OffsetHigh}`（**同步句柄 + OVERLAPPED 的 offset 部分可用**）
或 `SetFilePointerEx` + `ReadFile`（**非原子**，多线程会串）。**必须用 OVERLAPPED**。

**迁移方案**：

```cpp
#if defined(_WIN32)
    OVERLAPPED ov{};
    ov.Offset = static_cast<DWORD>(offset & 0xFFFFFFFFu);
    ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
    DWORD got = 0;
    if (!::ReadFile(handle, buf, static_cast<DWORD>(body_size), &got, &ov)) { ... }
#else
    ... pread
#endif
```

### 13.3 本文件合计

**合计**：3 点 = **等价 0 / 近似 1 / 不可能 0 / 不需迁移 2**。

---

## 14. `src/bento/net/coap.cpp`（1 点）

### 14.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **A1** `<unistd.h>` | 12 | 1 | 只为 `getpid` | 不需 ×1 |
| **合计** | — | **1** | — | **0 / 0 / 0 / 1** |

### 14.2 A1 `<unistd.h>`（12：1 点）

**原代码**

```cpp
 #include "go2cpp/bento/net/coap.hpp"
 #include <unistd.h>      // :12 —— 本文件只用到 getpid()（:556）
```

**开源库等价实现**：**CPython 3.8.2** `Modules/posixmodule.c:6855 os_getpid_impl`
（Windows 走 `GetCurrentProcessId`）；**libuv 1.53.0** `uv_os_getpid`（同源）。

**等价性**：`不需迁移`——`getpid()` 在 Windows 上是 `_getpid()`（`<process.h>`），
或 `GetCurrentProcessId()`（更正确，同 §4.2 的 `debug_dump` 讨论）。

**迁移方案**：删掉 `<unistd.h>`，`getpid()` → `GetCurrentProcessId()`（经 `platform` 封装）。

### 14.3 本文件合计

**合计**：1 点 = **等价 0 / 近似 0 / 不可能 0 / 不需迁移 1**。

---

## 15. `src/bento/app/backup.cpp`（1 点）

### 15.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **D1** `<unistd.h>` | 39 | 1 | 只为 `getpid`（:662/:883） | 不需 ×1 |
| **合计** | — | **1** | — | **0 / 0 / 0 / 1** |

### 15.2 D1 `<unistd.h>`（39：1 点）

**原代码**

```cpp
 #include "go2cpp/os/proc.hpp"
 #include <unistd.h>      // :39 —— 本文件只用到 getpid()（:662、:883 的临时文件名）
```

**开源库等价实现**：同 §14.2。

**等价性**：`不需迁移`（同上）。注意 :957 的 `fs::rename` 与 `debug_dump.cpp:836` 同型
（Windows 上不覆盖），但**不在本文件 1 点内**（INVENTORY 只算 `<unistd.h>` 这一行）——
这是 `INVENTORY` 的漏扫，记在 §16.4 P1。

**迁移方案**：删 `<unistd.h>` + `GetCurrentProcessId`；`fs::rename` 同 §5.4 的处理。

### 15.3 本文件合计

**合计**：1 点 = **等价 0 / 近似 0 / 不可能 0 / 不需迁移 1**。

---

## 16. 模块总表

### 16.1 逐文件对账（点数 + 三档分解）

| # | 文件 | 点数 | 等价 | 近似 | 不可能 | 不需迁移 | 行号清单出处 |
|---|---|---:|---:|---:|---:|---:|---|
| 1 | `src/bento/net/link.cpp` | 16 | 0 | 7 | 7 | 2 | §1.1 表 |
| 2 | `src/bento/net/udp_batch.cpp` | 15 | 0 | 6 | 1 | 8 | §2.1 表 |
| 3 | `src/bento/app/file_browser.cpp` | 21 | 0 | 13 | 0 | 8 | §3.1 表 |
| 4 | `src/bento/app/capability.cpp` | 20 | 0 | 7 | 2 | 11 | §4.1 表 |
| 5 | `src/bento/app/fetch.cpp` | 10 | 0 | 3 | 0 | 7 | §5.1 表 |
| 6 | `src/bento/net/keystore.cpp` | 6 | 0 | 0 | 0 | 6 | §6.1 表 |
| 7 | `src/bento/net/socks5.cpp` | 6 | 0 | 4 | 0 | 2 | §7.1 表 |
| 8 | `src/bento/net/tcp_proxy.cpp` | 5 | 0 | 3 | 0 | 2 | §8.1 表 |
| 9 | `src/bento/net/udp_transport.cpp` | 5 | 0 | 3 | 0 | 2 | §9.1 表 |
| 10 | `src/bento/net/tcp_transport.cpp` | 4 | 0 | 2 | 0 | 2 | §10.1 表 |
| 11 | `src/bento/net/peer_hub.cpp` | 3 | 0 | 2 | 0 | 1 | §11.1 表 |
| 12 | `src/bento/net/command.cpp` | 3 | 0 | 1 | 0 | 2 | §12.1 表 |
| 13 | `src/bento/net/http_server.cpp` | 3 | 0 | 1 | 0 | 2 | §13.1 表 |
| 14 | `src/bento/net/coap.cpp` | 1 | 0 | 0 | 0 | 1 | §14.1 表 |
| 15 | `src/bento/app/backup.cpp` | 1 | 0 | 0 | 0 | 1 | §15.1 表 |
| **合计** | — | **119** | **0** | **52** | **10** | **57** | — |

**逐列求和校验**：0+52+10+57 = **119**；逐文件求和 = 16+15+21+20+10+6+6+5+5+4+3+3+3+1+1 = 119。

### 16.2 三档分布（合计 119）

| 判定 | 点数 | 占比 | 主要构成 |
|---|---:|---:|---|
| **等价** | **0** | 0% | — |
| **近似等价** | **52** | 43.7% | `stat`/`open`/`read`/`close`/`unlink` 族（`file_browser` 13 + `fetch` 3 + `capability` 3）、socket 建链族（`socks5` 4 + `tcp_proxy` 3 + `udp_transport` 3 + `tcp_transport` 2 + `peer_hub` 2）、`sendmmsg`/`recvmmsg`（`udp_batch` 3 + `link` 2）、`renameat2(NOREPLACE)`（`file_browser` 1 + `fetch` 1） |
| **不可能等价** | **10** | 8.4% | `link` 7（`<linux/errqueue.h>`、`<sys/eventfd.h>`、`SO_REUSEPORT`、`MSG_ERRQUEUE`、`eventfd`×3）、`udp_batch` 1（`SO_REUSEPORT`）、`capability` 2（`/proc/self/fd`、`epoll`） |
| **不需迁移** | **57** | 47.9% | 45 个 Linux 头（无条件/条件）+ 12 个平台门/`_WIN32` 分支 |
| **合计** | **119** | 100% | — |

**怎么读这张表**：
- **47.9% 是「头」**——这暴露了真实情况：bento 的 119 点里**近一半只是 `#include`**。
  这不代表迁移工作量小：**45 个头在 Windows 上全部 fatal error**（§0.4），
  「不需迁移」= 「不需要为它写等价实现」，**不等于**「不用改」——它们要改成 `#if !defined(_WIN32)`；
- **10 个「不可能」全部集中在三个模型缺失**：错误队列（`MSG_ERRQUEUE`/`errqueue.h`）、
  事件计数器（`eventfd`）、内核分发（`SO_REUSEPORT`），外加 `/proc` 与 `epoll`（capability）；
- **52 个「近似」里 40 个是同一批 API 的重复出现**（`socket`/`bind`/`accept`/`connect`/`open`/
  `read`/`write`/`unlink`）——**改一次封装层，40 个点一起消**。这是本模块最划算的切入点：
  把 `net_types.hpp` 补成「socket + fs」双封装，而不是逐文件 `#ifdef`。

### 16.3 引用最多的开源库

| 排名 | 项目 | 版本 | 主要被引点 |
|---|---|---|---|
| 1 | **libuv** | **1.53.0** | `src/win/udp.c:188 uv__udp_maybe_bind`（`UV_ENOTSUP`）、`:1152 WSASendTo`、`:467 WSARecvFrom`、`src/win/tcp.c:703 uv__tcp_accept`、`src/win/fs.c:444 fs__open`、`:2305 fs__stat`、`:2311 fs__lstat`、`:2340 fs__rename`、`:2993 fs__readlink`、`:1137 fs__unlink_rmdir`、`:1626 fs__opendir`、`:3807 uv_fs_statfs`、`:3292 uv_fs_read`、`src/win/util.c:650 uv_interface_addresses`、`:1564 uv_os_uname`、`:486 uv_resident_set_memory`、`src/win/poll.c:514 uv_poll_start`、`src/win/async.c:71 uv__async_notify`、`src/win/core.c:236 CreateIoCompletionPort` |
| 2 | **curl** | **8.5.0** | `lib/rename.c:41 Curl_rename`、`lib/nonblock.c:67 ioctlsocket(FIONBIO)`、`lib/system_win32.c:196`（`/` 与 `\` 都可用的注释） |
| 3 | **CPython** | **3.8.2** | `Modules/posixmodule.c:8473 _wopen`、`:4210 internal_rename`、`:2612 os_stat_impl`、`:3869 os_listdir_impl` |
| 4 | **boost** | **1.83** | 本模块**未被引用**（bento 不用 Asio；只用 `platform` 的薄封装） |
| 5 | **SQLite** | **3.8.2** | 反证：`os_win.c` 的 `winIoMethod` **无 `xRename`**（§5.4 的 `renameat2` 论证） |

### 16.4 仍需改写的点（按优先级）

| 优先级 | 点 | 现状 | 动作 | 验收 |
|---|---|---|---|---|
| **P0** | `src/bento/**` 全部 13 个文件的无条件 POSIX 头（§0.4） | Windows 构建 **fatal error**（`<linux/errqueue.h>`/`<sys/eventfd.h>`/`<unistd.h>`） | 逐个包进 `#if !defined(_WIN32)`；`cmake/Go2CppBento.cmake` 加 `if (WIN32)` 分支或整模块排除 | Windows 上 `cmake --build` 能过（哪怕只是空实现） |
| **更正（2026-11-09，`P0-5` 实测）** | **不是「头不存在」**——MinGW **本身有** `<unistd.h>`/`<fcntl.h>`；真实根因是**头里没有的符号**：`SHUT_*`、`fcntl()`、`lstat`、`SOCK_*`、`setsockopt` 的参数类型、`sendmmsg`。**机械替换 include 只能消掉一部分**，必须补**符号级适配层** | 已落地 `include/go2cpp/bento/net/platform_compat.hpp`（**207 行**，真实等价映射，注明待上移 `net_types.hpp`）；交叉失败 **12 → 3** | 剩 3 个是 Linux 专有能力（`link.cpp`/`capability.cpp`/`file_browser.cpp`），等 `platform/` 能力下沉 |
| **P0** | `udp_batch.cpp:201`（★重点 1） | `SO_REUSEPORT` 无 `_WIN32` 分支；靠 `:164` 整函数禁用回避 | 按 `link.cpp:322` 补 `_WIN32` 分支：`reuse_port` 强制 `false` + 显式错误 | Windows 上 `Open(reuse_port=true)` 返回明确错误或 `queues==1`；**不得**出现「多绑但只有一个收包」 |
| **P0** | `fetch.cpp:1562-1567` | 非 Linux 上 `CommitNoReplace` **空实现**，恒 `false` 且 `status` 未设 | 补 `MoveFileExW(...,0)` + `kTargetExists`/`kIoError` | 非 Linux 上 `overwrite=false` 到新目标**成功**，到已存在目标报 `kTargetExists` |
| **P1** | `tcp_proxy.cpp:346` | `errno != EINPROGRESS` 判 connect | `WSAGetLastError` + `WSAEWOULDBLOCK`（**02 §5.1 #2**） | Windows 上代理 100 个目标（含不可达）全部得到正确结果 |
| **P1** | `socks5.cpp:737`、`tcp_proxy.cpp:300`、`tcp_transport.cpp:360` | `accept` 结果存 `int`（`SOCKET` 是 64 位） | 全链路 `socket_t` | 32/64 位构建无截断告警 |
| **P1** | `backup.cpp:957` `fs::rename` | 与 `debug_dump.cpp:836` 同型（Windows 不覆盖） | `MoveFileExW(REPLACE_EXISTING)` | 连续备份到同一路径第二次成功 |
| **P2** | `channel.cpp:304/311` `std::getenv` | 非 ASCII 环境变量乱码（**11 §1**） | `_wgetenv` + 转 UTF-8 | 环境变量设中文值，读到正确 UTF-8 |
| **P2** | `capability.cpp:348` `epoll_create1` | Windows 上能力项应报「不支持」 | 换 `ProbeIocp`，能力 key 改名 | 报告里出现 `iocp` 而非 `epoll=false` |
| **P3** | `command.cpp:27` `<signal.h>` | 需核实用途（可能是 `SIGPIPE` 忽略，Windows 无） | 确认后删/条件化 | Windows 上无信号相关编译错误 |

### 16.5 核实结论（2026-11-10 逐项复核）

- ✅ **已核实（2026-11-10）**：`src/bento` 在 Windows 上「一个文件都编不过」的结论 → **不成立**。MinGW 13 交叉 `-std=c++20 -fsyntax-only -D_WIN32_WINNT=0x0A00`：`src/bento/app/capability.cpp`、`src/bento/app/session.cpp`、`src/bento/net/udp_batch.cpp` **均零错误**。准确表述应为「部分文件已能过编译，整模块未做 Windows 构建验证」。
- ✅ **已核实（2026-11-10）**：`udp_batch.cpp:201` 是否真的「被预处理剔除」 → MinGW 交叉编译 `udp_batch.cpp` **零错误**；且 `grep -n SO_REUSEPORT include/go2cpp/platform/net_types.hpp` **0 命中**（Windows 侧无该宏定义）→ 证明 `setsockopt(SO_REUSEPORT)` 所在块在 `_WIN32` 下确实被预处理剔除。原文推断成立（且现在有编译实证）。
- ✅ **已核实（2026-11-10）**：审计 §2.5「udp_batch:201 Windows 编译失败」的原始上下文 → 实读 `docs/reports/windows-semantics-audit.md:36`（表中 #5）：「`bento/net/udp_batch.cpp:201` 无平台分支 → Windows 编译失败」。它描述的是**当时状态**；该结论已被上一条实测**推翻**（现在能编过），审计条目属过时。
- ✅ **已核实（2026-11-10）**：`file_browser.cpp:308` 的 `syscall(SYS_renameat2)` → 行号**漂移**：真实位置 `src/bento/app/file_browser.cpp:483`（`#if defined(__linux__) && defined(SYS_renameat2)`）、`:486`（`::syscall(SYS_renameat2, ...)`）、`:497`（`::link` 兜底）。「有 fallback」成立；3.10 内核 `ENOSYS` 路径未实测（无旧内核）。
- ✅ **已核实（2026-11-10）**：`fetch.cpp` 的 `CommitNoReplace` 在非 Linux 上「恒 false」是否被上层感知 → **被感知且已降级**：`CommitNoReplace` 定义在 `src/bento/app/fetch.cpp:1642`，实现整体在 `#if defined(__linux__)` 内；唯一调用点 `:1961` 拿到 `false` 后走 `if (!committed) { std::filesystem::rename(temp_path, target, rename_ec); ... }`（约 `:1971`），并检查 `rename_ec`。不存在「false 悬空」。
- ✅ **已核实（2026-11-10）**：`channel.cpp` 的 `getenv` 是否真的影响非 ASCII → **不影响**：`src/bento/net/channel.cpp:304` 只做 `strcmp(filter_text,"0") != 0` 的开关判断（`BENTO_REORDER_FILTER`），`:311` 的 `BENTO_ADAPTIVE_FEC` 同样只判 `"0"`；环境变量**内容不进入任何字符串语义**，「设成中文会乱码」的假设不成立。

### 16.6 与 `01`/`02`/`11` 的分工（避免重复）

| 问题 | 去哪看 |
|---|---|
| `sendmsg`/`sendmmsg`/`recvmmsg` 的映射表 | **02 §2.1** |
| `iovec ↔ WSABUF`、`WSAEMSGSIZE → MSG_TRUNC` | **02 §2.3 / §2.4** |
| `SO_REUSEADDR` 语义相反、`SO_REUSEPORT` 不存在 | **02 §4.1 / §4.2** |
| `errno` vs `WSAGetLastError` 的 23 条映射 | **02 §5.1** |
| `MSG_NOSIGNAL`/`MSG_DONTWAIT` 的数值差异 | **02 §6** |
| `SOCKET` 是 64 位、`int fd` 截断 | **02 §1** |
| `epoll` vs IOCP、`WSAPoll` 的 Win7 bug | **01 §0 / §1 / §6** |
| `eventfd` ↔ `PostQueuedCompletionStatus` 的合并语义 | **01 §3** |
| 路径编码、`O_NOFOLLOW` 的 Windows 表达 | **11 §1** |
| **某个 `文件:行` 对应哪个库函数、怎么改** | **本文档** |

### 16.7 验收自检

| 验收项 | 结果 |
|---|---|
| 119 点全部出现（行号清单可逐行数） | ✅ 15 个文件、32 组，每组表内列全行号；逐文件求和 = 119 |
| 每个点有「项目名 + 版本 + `文件:函数`」 | ✅ 组级四件覆盖组内全部行号；5 个库全部带版本（§0.3） |
| 每文件一个合计行（点数 + 三档） | ✅ §1.7 / §2.5 / §3.7 / §4.4 / §5.5 / §6 末 / §7.4 / §8.4 / §9.4 / §10.4 / §11.3 / §12.3 / §13.3 / §14.3 / §15.3 |
| 模块总表 + 三档分布 | ✅ §16.1 / §16.2（0+52+10+57 = 119） |
| 「不需迁移」给理由 | ✅ 45 个头（分「无条件/条件」两类，§0.4）+ 12 个门，逐条说明 |
| 重点问题 1（`udp_batch.cpp:201`）有精确定位与修法 | ✅ §2.3（含「审计口径 vs 实测口径」对照 + 两套修法 + 3 条验收） |
| 核实清单如实列出 | ✅ §16.5（6 项） |

<!-- END -->

