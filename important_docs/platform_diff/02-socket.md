# 02 · Socket 全生命周期

> **覆盖**：`socket`/`bind`/`listen`/`accept`/`connect`/`send`/`recv`/**`sendmsg` 族**/`shutdown`/`close`/`setsockopt`/`MSG_*`
> **判定标准**：见 [`00-method.md`](00-method.md)
> **本项目最痛的坑**：`sendmsg`/`recvmsg` 被返回 `ENOSYS` → **Windows 上 TCP 与 UDP 收发全部不可用**
> （因为 `Socket::send/recv` 都走 `sendv → send_impl`）

---

## 0. 一句话结论

Windows **有** `sendmsg`/`recvmsg` 的等价物（`WSASendMsg`/`WSARecvMsg`，经 `WSAIoctl` 取扩展函数指针），
**没有** `sendmmsg`/`recvmmsg` 的等价物（只能循环，语义等价、性能不同）。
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

## 2. `sendmsg` 族（本章核心）

### 2.1 语义映射表

| 调用 | Linux 契约 | Windows 对应 | 契约差异 | 判�� |
|---|---|---|---|---|
| `sendmsg` | 一次提交 iovec 数组；UDP 拼成一个数据报；返回提交字节数；`EAGAIN` 可等待；段数受 `UIO_MAXIOV` | **`WSASendMsg`**（扩展指针）→ 降级 `WSASend`（多 WSABUF）/`WSASendTo`（单 WSABUF） | `dwBufferCount` 是 `DWORD`；单段 `ULONG` ≤ 4 GiB−1；`WSASendTo` **只收 1 段** | **等价**（降级时按序合并、一次拷贝、保边界） |
| `recvmsg` | 一次一个数据报；缓冲不足返回**已复制字节数** + `msg_flags` 置 `MSG_TRUNC`；`EAGAIN` | **`WSARecvMsg`** → 降级 `WSARecv`/`WSARecvFrom` | `WSAEMSGSIZE` 原本是**错误码**，需归一成「成功 + `MSG_TRUNC` + 已复制字节数」；`MSG_TRUNC` **数值不同**（Linux `0x20` / Winsock `0x0100`）；拿不到真实数据报长度 | **等价** |
| `sendmmsg` | 一次发 N 个；**返回已发送条数**（部分成功）；首包 `EAGAIN` 才等待 | **无** → 循环 `WSASendMsg` | 性能：N 次系统调用 vs 1 次；部分成功语义一致、不重试已入内核的包 | **语义等价，性能不同** |
| `recvmmsg` | 一次收 N 个；`MSG_DONTWAIT` 非阻塞；返回已收条数 | **无** → 循环 `WSARecvMsg` | 同上；一包一槽位，边界不变 | **语义等价，性能不同** |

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
| `send_impl` | `socket.cpp:1458`（Windows 1460-1495） | `WSASendMsg` + 降级 |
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
本项目 `last_error.cpp:17-31` 有入口、`socket_compat.hpp:73-102` 有完整表，
但 `socket.cpp` 仍有多处直接读 `errno`（**待收口**）。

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
| `WSAPoll` | Vista+ | ⚠️ **可用但有已知 bug**（连接失败不报 `POLLOUT`；被删 socket 不通知） | 必须补 `getsockopt(SO_ERROR)`；参见 §4.3 |
| `WSASendMsg`/`WSARecvMsg` | Vista+（经 `WSAIoctl`） | ✅ | 运行时取指针，无静态依赖 |
| `WSASendMsg` 的降级路径 | 全版本 | ✅ | `WSASend`/`WSARecv`/`WSASendTo`/`WSARecvFrom` |
| `AF_UNIX` | **Win10 1803+** | ❌ | Win7 无；Unix socket 必须条件化 |
| `GetAdaptersAddresses` | Win2000+ | ✅ | 本地地址枚举 |
| `SO_EXCLUSIVEADDRUSE` | Win2000+ | ✅ | 必须用 |

> **本节待 curl/CPython 调研补充**：`WSAPoll` 的 Win7 bug 在 curl 里怎么规避、
> CPython 3.8 的 `selectmodule.c` 是否直接回退到 `select`。

---

## 8. 参考项目索引

| 项目 | 文件 | 内容 |
|---|---|---|
| libuv | `src/win/udp.c:uv__process_udp_recv_req` | UDP 截断：`WSAEMSGSIZE`→`partial=1`，余下由 OS 丢弃 |
| libuv | `src/unix/udp.c:uv__udp_recvmsg` | Linux 侧 `MSG_TRUNC`→`UV_UDP_PARTIAL` |
| libuv | `include/uv.h:675-677` | 原文 "remainder was discarded by the OS" |
| libuv | `src/win/udp.c:uv__udp_maybe_bind` | 无 `SO_REUSEPORT` → `UV_ENOTSUP` |
| SQLite | `src/os_win.c:2751-2762` | `LockFileEx` 的 mandatory 锁 |
| （待补） | curl `lib/select.c`、CPython `Modules/selectmodule.c` | WSAPoll 的 Win7 兜底 |

---

## 9. 本章状态

| 节 | 状态 |
|---|---|
| §1 句柄 | ✅ |
| §2 `sendmsg` 族 | ✅ **完整**（映射表/扩展指针/iovec 转换/边界/截断归一/现状/验收） |
| §3 shutdown/close | ✅ |
| §4 SO_* | ✅（`SO_REUSEADDR`/`SO_REUSEPORT`/`SO_ERROR`） |
| §5 错误域 | 🟡 差异清楚，收口清单待补 |
| §6 `MSG_*` | ✅ |
| §7 Win7 | 🟡 已列能力矩阵，WSAPoll bug 的规避方案待 curl 调研 |
