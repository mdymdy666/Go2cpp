# 02 · Socket 全生命周期

> **覆盖**：`socket`/`bind`/`listen`/`accept`/`connect`/`send`/`recv`/**`sendmsg` 族**/`shutdown`/`close`/`setsockopt`/`MSG_*`
> **判定标准**：见 [`00-method.md`](00-method.md)
> **本项目最痛的坑**：`sendmsg`/`recvmsg` 被返回 `ENOSYS` → **Windows 上 TCP 与 UDP 收发全部不可用**
> （因为 `Socket::send/recv` 都走 `sendv → send_impl`）

---

## 0. 一句话结论

Windows **有** `sendmsg`/`recvmsg` 的等价物（`WSASendMsg`/`WSARecvMsg`，经 `WSAIoctl` 取扩展函数指针），
**没有** `sendmmsg`/`recvmmsg` 的等价物（只能循环，**近似等价**：语义可保持、性能不同）。
把它们判成「无法实现」是**既有分析的遗漏**——`docs/plans/cross-platform-plan.md` §1.3 与
`docs/reports/cross-platform-syscall-audit.md` 对该族的 `grep` 命中均为 **0**。

---

## 1. 句柄类型：`int fd` vs `SOCKET`

| 项 | Linux | Windows | 差异 |
|---|---|---|---|
| 类型 | `int`（与文件 fd 同一空间） | `SOCKET` = `UINT_PTR`（**64 位**，与文件 `HANDLE` 不同空间） | 宽度不同；**`static_cast<int>` 会截断** |
| 无效值 | `-1` | `INVALID_SOCKET` (`~0`) | 判定方式不同 |
| 关闭 | `close(fd)` | **必须** `closesocket(s)` | 用 `close()` 关 socket 是错的 |
| 错误码 | `errno` | `WSAGetLastError()`（**另一套错误域**） | 见 §5 |

**反模式**：`pollfd{static_cast<int>(fd)}` 把 64 位 `SOCKET` 截断成 32 位——本项目已修
（`socket.cpp:626` 的 `WSAPOLLFD` 直接赋 `SOCKET`），但**所有 `int fd` 的中间变量都要审**。

---

> **口径说明（与 `13-equivalence-matrix.md` 的差异）**：本章判 `sendmsg` **「等价」**，指的是**语义层面**——`WSASendMsg` 取不到时降级 `WSASend`/`WSASendTo`，**仍一次提交多个 `WSABUF`、按序合并、保 UDP 消息边界**。`13` 判 **「近似等价（须论证）」**，指的是**实现层面**——`WSASendMsg` 需要 `WSAIoctl(SIO_GET_EXTENSION_FUNCTION_POINTER)` **运行时取指针**、取不到要降级。**两者不矛盾**：`02` 说「能力可达」，`13` 说「实现有前提」。

## 2. `sendmsg` 族（本章核心）

### 2.1 语义映射表

| 调用 | Linux 契约 | Windows 对应 | 契约差异 | 判定 |
|---|---|---|---|---|
| `sendmsg` | 一次提交 iovec 数组；UDP 拼成一个数据报；返回提交字节数；`EAGAIN` 可等待；段数受 `UIO_MAXIOV` | **`WSASendMsg`**（扩展指针）→ 降级 `WSASend`（多 WSABUF）/`WSASendTo`（单 WSABUF） | `dwBufferCount` 是 `DWORD`；单段 `ULONG` ≤ 4 GiB−1；`WSASendTo` **只收 1 段** | **等价**（降级时按序合并、一次拷贝、保边界） |
| `recvmsg` | 一次一个数据报；缓冲不足返回**已复制字节数** + `msg_flags` 置 `MSG_TRUNC`；`EAGAIN` | **`WSARecvMsg`** → 降级 `WSARecv`/`WSARecvFrom` | `WSAEMSGSIZE` 原本是**错误码**，需归一成「成功 + `MSG_TRUNC` + 已复制字节数」；`MSG_TRUNC` **数值不同**（Linux `0x20` / Winsock `0x0100`）；拿不到真实数据报长度 | **等价** |
| `sendmmsg` | 一次发 N 个；**返回已发送条数**（部分成功）；首包 `EAGAIN` 才等待 | **无** → 循环 `WSASendMsg` | 性能：N 次系统调用 vs 1 次；部分成功语义可保持、不重试已入内核的包 | **近似等价**（语义可保持、性能不同） |
| `recvmmsg` | 一次收 N 个；`MSG_DONTWAIT` 非阻塞；返回已收条数 | **无** → 循环 `WSARecvMsg` | 同上；一包一槽位，边界不变 | **近似等价**（语义可保持、性能不同） |

### 2.2 扩展函数指针的获取（关键前提）

`WSASendMsg`/`WSARecvMsg` **不是导出函数**，必须运行时取：

```cpp
LPFN_WSASENDMSG send_msg = nullptr;
GUID guid = WSAID_WSASENDMSG;
DWORD bytes = 0;
if (::WSAIoctl(sock, SIO_GET_EXTENSION_FUNCTION_POINTER,
               &guid, sizeof(guid), &send_msg, sizeof(send_msg),
               &bytes, nullptr, nullptr) != 0) {
    // 取不到 → 必须降级（WSASend/WSARecv），绝不能返回 ENOSYS
}
```

**三个要点**：
1. **进程级缓存**（`std::atomic`），只取一次；
2. 取不到指针 / 非 IP 族 / 流式套接字 → **降级**到 `WSASend`/`WSARecv`/`WSASendTo`/`WSARecvFrom`
   （仍一次提交全部 WSABUF，UDP 仍是一个数据报）；
3. **不要静态链接 `mswsock`**——运行时指针没有静态依赖，也避开版本差异。

### 2.3 `iovec` ↔ `WSABUF`：**必须逐项搬运，禁止 `reinterpret_cast`**

```cpp
struct iovec  { void*  iov_base; size_t iov_len; };   // Linux
struct WSABUF { ULONG  len;      char*  buf;     };   // Windows
```

**两者大小相同（都是 16 字节）但字段顺序相反**——`reinterpret_cast` 会把指针当长度读，
必崩。正确做法：

```cpp
static_assert(sizeof(iovec) == sizeof(WSABUF));
static_assert(offsetof(iovec, iov_base) != offsetof(WSABUF, buf));  // 钉死「首字段不同」

buf = static_cast<char*>(iov_base);
len = static_cast<ULONG>(iov_len);       // 还要校验 ≤ 4GiB-1，否则 ULONG 溢出
```

**实现细节**：≤16 段用栈数组，超过才堆分配（避免热路径分配）。

### 2.4 消息边界：UDP 必须「一个数据报一个消息」

| 路径 | 保证方式 |
|---|---|
| 单发 `send`（单 iovec） | `WSASendTo` 一次一个数据报 |
| 单发 `sendmsg`（多 iovec） | `WSASendMsg` 的**整个 WSABUF 数组 = 一个数据报** |
| 批量 `send_batch` | 循环 `WSASendMsg`，**一 entry 一数据报**，绝不合并/拆分 |
| 接收 `recv`/`recvmsg` | `WSARecvMsg` **一次一个完整数据报** |
| 批量 `recv_batch` | 循环 `WSARecvMsg`，**一包一槽位** |

**截断语义**（最易错）：
- Linux：缓冲区不足 → `recvmsg` 返回**已复制字节数**，`msg_flags` 置 `MSG_TRUNC`（**不是错误**）；
- Windows：缓冲区不足 → `WSARecvMsg` 返回 **`WSAEMSGSIZE` 错误**；
- **归一方式**：把 `WSAEMSGSIZE` 转成「成功 + `MSG_TRUNC` + 已复制字节数」，
  否则调用方会把它当错误处理，与 Linux 行为分叉。

### 2.5 现状（本项目，2026-11-09）

| 函数 | 位置 | 实现 |
|---|---|---|
| `send_impl` | `socket.cpp:1461`（Windows 1461-1495） | `WSASendMsg` + 降级 |
| `recv_impl` | `socket.cpp:1521`（1524-1552） | `WSARecvMsg` + `WSAEMSGSIZE` 归一 |
| `recv_batch_impl` | `socket.cpp:1777`（1780-1836） | 循环 `WSARecvMsg` |
| `send_batch_impl` | `socket.cpp:1904`（1907-1960） | 循环 `WSASendMsg` |
| 辅助层 | `socket.cpp:149-620` | `WsaToErrno`:238、`ResolveWsaMsgFunctions`:310、`WsaBufferArray`:353、`SendMsgOnce`:410、`RecvMsgOnce`:506 |

**验收**：Linux `ctest -R 'net_batch|socket|p2p|bento'` **77/77**；
`go2cpp_net_batch_test` **46156 checks / 0 failures**（含「一次发 32 包 / 一次收 32 包、逐包逐字节校验」、
`game broadcast 64×500`、`telemetry burst 10000 datagrams`）；
Windows 侧 MinGW 13 与 MSVC 14.44 均编译通过（运行时批量收发**未测**，如实记录）。

> **提交说明**：该实现随 `2425e2d`（MSVC 适配批次）一并进入历史，父 agent 的提交信息未提及 UDP——
> 这是「按文件分批」时的夹带，已在 AI_COLLAB 记录。

---

## 3. `shutdown` / `close`

| 项 | Linux | Windows | 差异 |
|---|---|---|---|
| `shutdown` | `SHUT_RD`=0 / `SHUT_WR`=1 / `SHUT_RDWR`=2 | `SD_RECEIVE`=0 / `SD_SEND`=1 / `SD_BOTH`=2 | **值相同、名字不同**；Windows SDK 无 `SHUT_*` 宏 |
| `close` | `close(fd)` | `closesocket(s)` | 用错函数会泄漏或崩溃 |

**做法**：在 `net_types.hpp` 补
`#define SHUT_RD SD_RECEIVE / SHUT_WR SD_SEND / SHUT_RDWR SD_BOTH`（或 `constexpr`），
然后代码里统一写 `SHUT_*`。

---

## 4. `setsockopt` 的语义陷阱

### 4.1 `SO_REUSEADDR`：**语义相反**

| 平台 | 行为 |
|---|---|
| Linux | **只**允许复用 `TIME_WAIT`；与已 `LISTEN` 的同一 `addr:port` **不能**共存（要 `SO_REUSEPORT`） |
| Windows | **允许绑定到已被使用的地址**——可**静默抢占**正在监听的端口 |

**后果**：Linux 上第二个实例会 `EADDRINUSE` 失败；Windows 上会**成功**，两个进程同时监听 →
请求被随机分流，测试与线上都极难排查。

**做法**：监听 socket **额外设 `SO_EXCLUSIVEADDRUSE`**，并在 `Listen` 前显式探测端口占用。

### 4.2 `SO_REUSEPORT`：**Windows 没有**

| 平台 | 行为 |
|---|---|
| Linux | 多 socket 绑同一端口，**内核按流哈希分发** |
| Windows | **无此选项**（`setsockopt` 返回 `WSAENOPROTOOPT`） |

**做法**：退化为 `SO_REUSEADDR` + **用户态分发**（单接收线程按 flow hash 派发），
文档标注吞吐/延迟与 Linux 不可比；或直接返回 `ENOTSUP`（**不要假装成功**）。

### 4.3 `SO_ERROR`：connect 完成的判定

`WSAPoll` **在连接失败时不一定报 `POLLOUT`/`POLLERR`**（Win7 尤其）——所以
`POLLOUT` 之后**必须** `getsockopt(SO_ERROR)` 确认。

本项目已在 `socket.cpp:1239`、`tunnel/net.cpp:235`、`rd_net/socket.cpp:1937` 处理。

---

## 5. 错误域：`errno` vs `WSAGetLastError`

| 项 | Linux | Windows |
|---|---|---|
| 域 | `errno`（线程局部 `int`） | **两套**：`WSAGetLastError()`（WSA*）与 `GetLastError()`（系统） |
| `EINTR` | 普遍（信号打断） | **不存在**——重试循环在 Windows 永不命中 |
| `EAGAIN`/`EWOULDBLOCK` | 同一值 | `WSAEWOULDBLOCK` |

**做法**：`platform::LastSocketErrorCode()` 统一收口 + **WSA→errno 映射表**；
现有资产见 §5.1（入口 `last_error.cpp:25-31`、主表 `socket.cpp:238-289`），
但 `socket.cpp` 仍有多处直接读 `errno`——**收口清单与完整映射见 §5.1**。

### 5.1 错误域收口清单（必须改的位置 + 完整映射）

**判定标准**（任一不满足 = 未收口）：① **单一入口**——Windows 上只从 `WSAGetLastError()` 取错误（经 `LastSocketErrorCode()` 或 `WsaToErrno()`），**禁止直接读 `errno`**；② **返回值契约是 errno**——对外返回错误码的路径（`SocketResult::error`、`wait_ready` 返回值）必须已映射，调用方不必再判平台；③ **不吞错**——`default` 落 `EIO` 并把原始 WSA 码打进日志，不许返回 0、不许透传 WSA 数值。

**现有资产**：`src/platform/last_error.cpp:30-35`（`LastSocketErrorCode()`）；`src/network/socket.cpp:285-292` 附近的 `WsaToErrno()`（23 条 + `default`；原引用 `238-289` 现主要是 `WSAID_*` GUID 常量，行号已漂移）；`p2p/detail/socket_compat.hpp:73-102`（P2P 专用精简版，10 条，**不要**给 socket 层复用）。

**必须改的位置**（行号按 2026-11-09 的 `src/network/socket.cpp`；漂移后按函数名定位）：

| # | 位置 | 函数 | 现状 | Windows 上的后果 | 判定 |
|---|---|---|---|---|---|
| 1 | `socket.cpp:1155-1156` | `Socket::accept` | 失败后读 `errno` 判 `EINTR`/`EAGAIN` | `::accept` 失败只写 `WSAGetLastError()`，`errno` 是**陈旧值** → 非阻塞 accept **永不进入等待**，直接返回空 | **必须重做（P0）** |
| 2 | `socket.cpp:1229` | `Socket::connect` | `errno != EINPROGRESS && errno != EALREADY` | 非阻塞 connect 返回 `WSAEWOULDBLOCK`，`errno` 未写 → **判定为立即失败**，连接永远走不通 | **必须重做（P0）** |
| 3 | `socket.cpp:991` | `Socket::last_error` | `get_option` 失败时 `return errno` | `getsockopt` 失败只写 WSA 码 → 返回**陈旧 errno**，违背「返回 SO_ERROR」契约 | 必须改 |
| 4 | `socket.cpp:1039-1054` | `Socket::bind` / `listen` | 失败日志读 `saved_errno = errno` | 日志里是上次残留值，Windows 排障被误导（`net_types.hpp:281-282` 自己就注明过） | 必须改 |
| 5 | `socket.cpp:1248-1253` | `Socket::connect` 的 `SO_ERROR` 收尾 | `getsockopt` 自身失败且 `error==0` 时未设 errno | 返回 `false` 但 `errno` 未定义，调用方拿到随机值 | 必须改 |
| 6 | `socket.cpp:664` | `poll_wait`（Linux 分支） | `if (errno != EINTR) return errno;` | 在 `#else` 内；Windows 走 627-649，已用 `WsaToErrno` | 不需改（确认边界） |
| 7 | `socket.cpp:1488/1547/1831/1955` | `send_impl`/`recv_impl`/批量 | 已用 `WsaToErrno(error)` | 正确 | 不需改 |
| 8 | `socket.cpp:1507/1565/1866/1985/2044` | Linux 重试分支 | `errno == EINTR/EAGAIN` | 全部在 `#else` 内 | 不需改 |

**改法**（#1/#2 的正确形态，可直接抄）：

```cpp
#if defined(_WIN32)
    const int wsa = ::WSAGetLastError();             // 不是 errno
    if (wsa == WSAEINTR) continue;                   // 对齐 Linux 的 EINTR 重试
    if (wsa == WSAEWOULDBLOCK) { /* 转入等待 */ }     // 对齐 EAGAIN，但不能写成 errno==EAGAIN
    return {-1, WsaToErrno(wsa)};
#else
    if (errno == EINTR) continue;
    if (errno != EAGAIN && errno != EWOULDBLOCK) return {-1, errno};
#endif
```

**WSA→errno 完整映射（`socket.cpp:238-289` 现值，23 条 + 兜底）**：

| WSA 码 | 数值 | errno | 备注 |
|---|---|---|---|
| `WSAEWOULDBLOCK` | 10035 | `EAGAIN` | **不能映成 `EWOULDBLOCK`**：Windows `<cerrno>` 里 11 ≠ 140，上层统一按 `EAGAIN` 判 |
| `WSAEINTR` | 10004 | `EINTR` | Windows 无信号，正常不出现；防 LSP 注入 |
| `WSAECONNRESET` | 10054 | `ECONNRESET` | 对端 RST / 写已关闭连接 |
| `WSAECONNABORTED` | 10053 | `ECONNABORTED` | 本端中止 |
| `WSAECONNREFUSED` | 10061 | `ECONNREFUSED` | 端口未监听 |
| `WSAETIMEDOUT` | 10060 | `ETIMEDOUT` | 连接超时（不是 `SO_RCVTIMEO`） |
| `WSAENOTSOCK` / `WSAEBADF` | 10038 / 10009 | `EBADF` | 句柄无效/已关闭；文件句柄号错 |
| `WSAEINVAL` | 10022 | `EINVAL` | 含「传了 Linux 的 `MSG_*` 数值」 |
| `WSAEMSGSIZE` | 10040 | `EMSGSIZE` | **接收路径先归一成「成功 + `MSG_TRUNC`」**（§2.4） |
| `WSAEAFNOSUPPORT` | 10047 | `EAFNOSUPPORT` | Win7 上的 `AF_UNIX` |
| `WSAENOBUFS` | 10055 | `ENOBUFS` | 内核缓冲耗尽，高并发常见，应退避 |
| `WSAEADDRINUSE` | 10048 | `EADDRINUSE` | 绑定冲突 |
| `WSAEADDRNOTAVAIL` | 10049 | `EADDRNOTAVAIL` | 地址不可用 |
| `WSAENETUNREACH` | 10051 | `ENETUNREACH` | 网络不可达 |
| `WSAEHOSTUNREACH` | 10065 | `EHOSTUNREACH` | 主机不可达 |
| `WSAEACCES` | 10013 | `EACCES` | 权限 / 广播被拒 |
| `WSAEOPNOTSUPP` | 10045 | `EOPNOTSUPP` | `SO_REUSEPORT` 之类 |
| `WSAENOTCONN` | 10057 | `ENOTCONN` | 未连接就收发 |
| `WSAESHUTDOWN` | 10058 | `EPIPE` | 对齐 Linux `EPIPE`（Windows 无 SIGPIPE） |
| `WSAEFAULT` / `WSAEMFILE` | 10014 / 10024 | `EFAULT` / `EMFILE` | 地址非法 / 句柄耗尽 |
| 其他 | — | `EIO` | 兜底；**必须**把原始 WSA 码打进日志 |

**现表还缺 5 个常用码（收口时必须补）**：`WSAEINPROGRESS`(10036)→`EINPROGRESS`、`WSAEALREADY`(10037)→`EALREADY`、`WSAEISCONN`(10056)→`EISCONN`、`WSAENETDOWN`(10050)→`ENETDOWN`、`WSAENETRESET`(10052)→`ENETRESET`——不补则 #2 修完仍分不清「进行中」和「真失败」，只会落到 `EIO`。

> **判定**：差异分析没错，但**收口未完成**（#1–#5 + 缺 5 码）；其中 **#1 `accept`、#2 `connect` 是 P0**——
> 静态读码即可确认 Windows 非阻塞连接/接受不可用，与 §2.5「Windows 运行时未测」一致。**本轮只补文档，未改代码。**

---

## 6. `MSG_*` 标志

| 标志 | Linux | Windows | 差异 |
|---|---|---|---|
| `MSG_NOSIGNAL` | 抑制 `SIGPIPE` | **无此 flag**（Windows 无 `SIGPIPE`） | 传未知 flag 会 `WSAEINVAL` → 定义 `kNoSignalFlag = 0` |
| `MSG_DONTWAIT` | 单次非阻塞 | **无**（只有 socket 级的 `FIONBIO`） | 需在调用前临时设非阻塞或降级 |
| `MSG_TRUNC` | `0x20` | `0x0100` | **数值不同**，不能直接用 Linux 常量 |
| `MSG_PEEK` | 有 | 有（`MSG_PEEK`） | 一致 |

---

## 7. Win7 兼容要点（用户要求支持 Win7）

| 能力 | 最低版本 | Win7 上是否可用 | 备注 |
|---|---|---|---|
| `WSAPoll` | Vista+ | ⚠️ **可用但有已知 bug**（连接失败不报 `POLLOUT`；被删 socket 不通知） | 本项目**不应依赖**（§7.1）；若保留必须补 `getsockopt(SO_ERROR)`（§4.3） |
| `WSASendMsg`/`WSARecvMsg` | Vista+（经 `WSAIoctl`） | ✅ | 运行时取指针，无静态依赖 |
| `WSASendMsg` 的降级路径 | 全版本 | ✅ | `WSASend`/`WSARecv`/`WSASendTo`/`WSARecvFrom` |
| `AF_UNIX` | **Win10 1803+** | ❌ | Win7 无；Unix socket 必须条件化 |
| `GetAdaptersAddresses` | Win2000+ | ✅ | 本地地址枚举 |
| `SO_EXCLUSIVEADDRUSE` | Win2000+ | ✅ | 必须用 |

> **调研结论（已补，见 §7.1）**：curl 8.5.0 与 CPython 3.8.2 全树 **0 处 `WSAPoll`**——
> 两家都不用，所以「`WSAPoll` 的 Win7 兜底」这个问题不存在；做法是换掉默认后端。

### 7.1 WSAPoll 的 Win7 兜底：工业界的答案是「不用它」

> 原问题「`WSAPoll` 在 Win7 有 bug，怎么兜底？」——调研结论是**这个问题不存在**：
> 主流实现根本不用 `WSAPoll`，而是换掉整套等待后端。

| 项目 | `grep -rn WSAPoll` 全树 | Windows 上实际用什么 | 源码位置 |
|---|---|---|---|
| **curl 8.5.0** | **0 命中** | `Curl_poll` → `select()`（`our_select`）；`curl_multi_wait` → `WSAEventSelect` + `WSAWaitForMultipleEvents` + `WSAEnumNetworkEvents` | `lib/select.c:272-403`；`lib/multi.c:1239-1370` |
| **CPython 3.8.2** | **0 命中** | `select.select()`（Winsock `select`）；`select.poll` **整块编译掉**（Windows 无 `poll.h`，`HAVE_POLL` 未定义） | `Modules/selectmodule.c:29-37`、`:389`、`:2203`、`:244-387` |

**curl 的事件模型**（`multi.c:1294-1370` 压缩，可对照实现）：

```cpp
for (i = 0; i < nfds; ++i)                       // 注册：绑到同一个 WSA event（不是 poll）
    ::WSAEventSelect(sock[i], event, (ev[i] & POLLIN  ? FD_READ|FD_ACCEPT|FD_CLOSE : 0)
                                    | (ev[i] & POLLOUT ? FD_WRITE|FD_CONNECT|FD_CLOSE : 0));
if (::select(0, &rd, &wr, &ex, &zero) == 0)      // 0 超时预检（rd/wr/ex 由 Curl_poll 填好）
    ::WSAWaitForMultipleEvents(1, &event, FALSE, timeout_ms, FALSE);
for (i = 0; i < nfds; ++i) {                     // 收割 + 解绑（不解绑会持续触发）
    WSANETWORKEVENTS ne{};
    ::WSAEnumNetworkEvents(sock[i], nullptr, &ne);   // ne.lNetworkEvents = FD_*
    ::WSAEventSelect(sock[i], event, 0);
}
::WSAResetEvent(event);
```

**本项目结论**：
1. **不要用 `WSAPoll`**：`src/network/socket.cpp` 的 `poll_wait`（原引用 `:639` 现为 `msg_namelen` 赋值，行号已漂移）与 `net_types.hpp:285`（`poll()` 包装）仍用它，而 `net_types.hpp:281-282` 自己注明「失败码在 `WSAGetLastError()`，按 POSIX 读 `errno` 会拿到旧值」——这是 §5.1 之外的另一处错误域陷阱；
2. Win7 两条可用路线：**`select()`**（简单，受 `FD_SETSIZE`=64 限制，需按 CPython 重定义）或 **`WSAEventSelect` 事件模型**（curl 路线，无 64 上限，但每 socket 注册/注销 + 手工翻译 `FD_*`→`POLL*`）；
3. 若坚持 `WSAPoll`：必须补 `SO_ERROR` 二次确认（§4.3）并接受「被删 socket 不通知」；**这是把已知缺陷留在热路径，不是兜底**；
4. **工业实践**：libuv、curl、CPython、Asio **都不用 `WSAPoll`**（curl/CPython 已在本机 `refsrc` 全树 grep **0 命中**；libuv 走 IOCP、Asio 的 Windows 反应堆走 `select`/IOCP——这两份源码本机未存，未逐字核实）。

> **判定**：`WSAPoll` 后端在 Win7 目标下**必须重做**（换 `select` 或 `WSAEventSelect`）。

---

## 8. 参考项目索引

| 项目 | 文件 | 内容 |
|---|---|---|
| libuv | `src/win/udp.c:uv__process_udp_recv_req` | UDP 截断：`WSAEMSGSIZE`→`partial=1`，余下由 OS 丢弃 |
| libuv | `src/unix/udp.c:uv__udp_recvmsg` | Linux 侧 `MSG_TRUNC`→`UV_UDP_PARTIAL` |
| libuv | `include/uv.h:675-677` | 原文 "remainder was discarded by the OS" |
| libuv | `src/win/udp.c:uv__udp_maybe_bind` | 无 `SO_REUSEPORT` → `UV_ENOTSUP` |
| SQLite | `src/os_win.c:2751-2762` | `LockFileEx` 的 mandatory 锁 |
| **curl 8.5.0** | `lib/select.c:272-403` `Curl_poll`；`lib/multi.c:1239-1370` `curl_multi_wait` | **全仓库 0 处 `WSAPoll`**：等待走 `select()`（`our_select`）或 `WSAEventSelect` + `WSAWaitForMultipleEvents` + `WSAEnumNetworkEvents`（§7.1） |
| **CPython 3.8.2** | `Modules/selectmodule.c:29-37`、`:389`、`:2203` | **全树 0 处 `WSAPoll`**：Windows 无 `poll.h` → `select.poll` 整块被 `#if defined(HAVE_POLL)` 编译掉，只剩 `select.select`（`FD_SETSIZE` 抬到 512） |

---

## 9. 本章状态

| 节 | 状态 |
|---|---|
| §1 句柄 | ✅ |
| §2 `sendmsg` 族 | ✅ **完整**（映射表/扩展指针/iovec 转换/边界/截断归一/现状/验收） |
| §3 shutdown/close | ✅ |
| §4 SO_* | ✅（`SO_REUSEADDR`/`SO_REUSEPORT`/`SO_ERROR`） |
| §5 错误域 | ✅ **已补**（§5.1：8 处定位 + 23 条映射 + 5 个缺失码，含 2 个 P0） |
| §6 `MSG_*` | ✅ |
| §7 Win7 | ✅ **已补**（§7.1：curl/CPython 均 0 处 WSAPoll，改 `select`/`WSAEventSelect`） |
