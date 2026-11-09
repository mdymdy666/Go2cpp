# 01 · IO 事件模型：就绪 vs 完成

> **覆盖**：`epoll` / `poll` / `select` / `eventfd` / `timerfd` / IOCP / AFD / `WSAEventSelect`
> **判定标准**：见 [`00-method.md`](00-method.md)
> **本项目最痛的坑**：`io_backend_wsa_poll.cpp` 只轮询**前 N 个** fd，其余永不唤醒（高并发静默饿死）

---

## 0. 一页结论（**四个工业项目，没有一家用 WSAPoll**）

| 项目 | Windows 上的 IO 事件方案 | 关键证据 |
|---|---|---|
| **libuv** 1.53 | **AFD 双请求**（未文档化的 `\\.\AFD` 设备） | `src/win/poll.c:uv__fast_poll_submit_poll_req`：每个 `uv_poll_t` 常驻 **2 个** in-flight `AFD_POLL_INFO` |
| **curl** 8.5 | **`WSAEventSelect` + `WSAWaitForMultipleEvents` + `WSAEnumNetworkEvents`** | **全仓库 0 处 `WSAPoll`**；`lib/multi.c:1239-1370` |
| **boost.Asio** 1.83 | **IOCP**（`win_iocp_io_context`） | `detail/impl/win_iocp_io_context.ipp:437` |
| **CPython 3.8** | **`select`**（`FD_SETSIZE` 抬到 512） | **全树 0 处 `WSAPoll`**；`Modules/selectmodule.c:29-37` |

**结论**：`WSAPoll` 在工业实践里被普遍认为**不可靠**（Win7 上有「连接失败不报 `POLLOUT`」「被删 socket 不通知」等 bug），
本项目选它是**错误决策**，应改为 **`WSAEventSelect`（短期，保 reactor）→ IOCP（长期）**。

---

## 1. 就绪 vs 完成：两种模型的本质差异

| 维度 | 就绪模型（epoll/poll/select） | 完成模型（IOCP） |
|---|---|---|
| 内核告诉你什么 | 「**现在可以做**」 | 「**已经做完**」 |
| 谁执行业务逻辑 | 调用方（拿到就绪后自己 `recv`） | 内核（投递 `WSARecv` 后，完成包带结果） |
| 缓冲区 | 调用方准备，随时可换 | **必须随操作一起提交**，且**活到完成回调** |
| 一个操作的生命周期 | 无（只是登记兴趣） | 有（`OVERLAPPED` 是内核对象） |
| 取消 | 从兴趣集移除（数据仍在缓冲区） | `CancelIoEx`（**已取走的数据会丢**） |
| `poll()` 语义 | 返回「哪些 fd 就绪」 | **无法实现**（只能「取一个已完成 op」） |

> **Asio 官方承认**（`doc/overview/implementation.qbk:312`）：Windows Runtime 下 `cancel()` 不支持，只能 close。
> **取消语义不等价**是本项目若换 IOCP 必须写进文档的第一条。

---

## 2. 四种方案对比（含本项目该选哪个）

| 方案 | 语义 | 复杂度 | 并发上限 | Win7 | 适用 |
|---|---|---|---|---|---|
| `WSAPoll` | 就绪 | 低 | 无（但只 socket） | ⚠️ **有 bug** | ❌ **不推荐** |
| `select` | 就绪 | 低 | **`FD_SETSIZE`**（默认 64，可抬到 512） | ✅ | 小并发兜底 |
| **`WSAEventSelect`** | 就绪（事件聚合） | 中 | **无**（一个 event 可关联多个 socket） | ✅ | ✅ **短期主方案** |
| **AFD** | 就绪（每 fd 2 请求） | **高**（未文档化设备） | 无 | ✅ | libuv 的选择，风险高 |
| **IOCP** | 完成 | 高（`OVERLAPPED` 生命周期） | 无 | ✅ | ✅ **长期正路** |

### 2.1 为什么 `WSAEventSelect` 能绕开所有坑

`WSAEventSelect(s, hEvent, lNetworkEvents)` 把 socket 的网络事件**关联到一个 event 对象**：

- **一个 event 可以关联多个 socket** → **没有 `FD_SETSIZE` 上限**；
- event 变为 signaled 表示「**至少有一个**关联 socket 有事件」；
- `WSAEnumNetworkEvents(s, hEvent, &events)` 取走**该 socket** 的待处理事件并重置 event；
- 逐 socket 枚举即可知道是谁 → **O(n) 遍历**（代价：不如 epoll 的 O(就绪数)）。

**关键细节**（curl 的实战经验）：
1. `FD_WRITE` **只在成功 `send()` 之后才复位**——连接建立后如果没发数据，`FD_WRITE` 会一直挂着假就绪；
   curl 用 `send(s, NULL, 0, 0)` 复位（`multi.c:1118-1131`）；
2. `FD_CLOSE` 同时映射到 `POLLIN` 和 `POLLOUT`（读端看到 EOF、写端看到断开）；
3. `WSAEnumNetworkEvents` **会重置 event**，所以必须**枚举完所有 socket** 再重新等待，否则会丢事件。

### 2.2 IOCP 的代价（换之前必须知道）

| 项 | 内容 |
|---|---|
| 缓冲区生命周期 | 必须活到完成回调 → 需要对象池/引用计数 |
| 内存分配 | Asio 用 `op::ptr::allocate(handler)` + placement new，不是对象池（可注入） |
| `run()` 握手 | 发起函数返回前**绝不能 dispatch 同一 `OVERLAPPED`**（`ready_` 式握手，`win_iocp_io_context.ipp:353-367`） |
| `stop()` | `PostQueuedCompletionStatus` 耗 non-paged pool，**必须限流**（CAS 计数 + 级联转发） |
| `poll()` | 语义降级为「取一个已完成 op」 |
| 非 socket 句柄 | IOCP 只收 overlapped 句柄；`HANDLE` 要走 `RegisterWaitForSingleObject` 线程池 |

---

## 3. 跨线程唤醒（`eventfd` 的等价物）

| 方案 | Linux | Windows | 差异 |
|---|---|---|---|
| **libuv** | `eventfd`/pipe 注册进 epoll | **IOCP 伪完成包** `PostQueuedCompletionStatus` | Windows 版**根本不是 fd**，不能被 `uv_poll` 等待 |
| **curl** | `socketpair`/pipe | **`WSACreateEvent` + `WSASetEvent`**（单 event，不需 socketpair） | event 可被 `WSAWaitForMultipleEvents` 等 |
| **Asio** | `eventfd` + `EPOLL_CTL_MOD` 重 arm（**不 write**） | `PostQueuedCompletionStatus`（`op` 指针即消息体） | Asio 的 epoll 侧不 write，靠边沿重触发 |

**本项目该用哪个**：
- 若保 reactor（`WSAEventSelect` 方案）→ **`WSACreateEvent` + `WSASetEvent`**（curl 的做法，最简单）；
- 若换 IOCP → `PostQueuedCompletionStatus`。

**`CreateEvent` 为什么不行**：`WSAPoll`/`WSAEventSelect` 等的是 **Winsock 事件对象**，`CreateEvent` 的 `HANDLE`
**不能**被 `WSAPoll` 等（但它**能**被 `WaitForMultipleObjects` 等——所以混合方案里可以用）。

---

## 4. 定时器

| 平台 | 机制 | 备注 |
|---|---|---|
| Linux | `timerfd`（可进 epoll） | 与 fd 统一 |
| Windows reactor | `CreateWaitableTimer` + **独立等待线程** 或 `WaitForSingleObject` 超时 | **IOCP 没有「超时完成」**（Asio 用独立线程 + `PQS`） |
| Windows IOCP | `CreateWaitableTimer` + `PostQueuedCompletionStatus(wake_for_dispatch)` | `win_iocp_io_context.ipp:63-80` |

**高精度**（Win10 1607+）：`CreateWaitableTimerEx(HIGH_RESOLUTION)`；
**Win7**：普通 `CreateWaitableTimer` + `timeBeginPeriod(1)`（**全局副作用**，见 `05-time.md`）。

---

## 5. 取消语义（**最容易被忽略的不等价**）

| 平台 | 取消做了什么 | 数据会丢吗 |
|---|---|---|
| epoll | 从兴趣集移除，标记 `operation_aborted` | **不丢**（数据还在 socket 缓冲区，下次还能读） |
| IOCP | `CancelIoEx(handle, NULL)` | **会丢**（已完成的 op 可能已把数据取走） |

**Asio 只统一了「回调收到 `operation_aborted`」**，没统一数据语义。
本项目若换 IOCP，必须在文档里写明：**取消后数据可能已丢失，调用方不能假设「取消后可重试」**。

---

## 6. 本项目的改造路径

### 6.1 现状（`io_backend_wsa_poll.cpp`）

| 问题 | 位置 | 后果 |
|---|---|---|
| 只轮询**前 N 个** fd | `:88-129` `batch = min(capacity, entries.size())` | 超出容量的连接**永不唤醒**（静默饿死） |
| 唤醒靠 10 ms 轮询 | 同上 | CPU 空转 + 最高 10 ms 延迟 |
| 用 `WSAPoll` | 全文件 | Win7 的已知 bug |

### 6.2 短期改造（保 reactor，照 curl）

```
每个 reactor：
  WSAEVENT ev = WSACreateEvent();          // 1 个 event 聚合所有 socket
  for each socket: WSAEventSelect(fd, ev, mask);
  WSAWaitForMultipleEvents(1, &ev, FALSE, timeout_ms, FALSE);
  for each socket: WSAEnumNetworkEvents(fd, ev, &events);  // 逐 socket 收割
                   map FD_READ|FD_ACCEPT|FD_CLOSE -> POLLIN
                       FD_WRITE|FD_CONNECT|FD_CLOSE -> POLLOUT
                       FD_OOB -> POLLPRI
  WSAResetEvent(ev);
```

**要点**：
- 每次 `wait()` 都**重建**注册集合（socket 增删）；
- `FD_WRITE` 假就绪用 `send(fd, NULL, 0, 0)` 复位；
- connect 成败**一律** `getsockopt(SO_ERROR)`（不信事件掩码）；
- 唤醒用同一个 event：`WSASetEvent(ev)`（**不需要 socketpair**）。

### 6.3 长期改造（换 IOCP，照 Asio）

拆成 `IOManager`（run/poll/post/stop/work 计数）+ 各族 `Service`（submit/cancel），
每个 op 自带 `OVERLAPPED` + 缓冲区，生命周期到回调。

---

## 7. Win7 相关

| 项 | Win7 可用 | 备注 |
|---|---|---|
| `WSAPoll` | ⚠️ 有 bug | 不用它就没问题 |
| `WSAEventSelect`/`WSAWaitForMultipleEvents`/`WSAEnumNetworkEvents` | ✅ | **Win7 上可靠** |
| `CreateIoCompletionPort` | ✅ | IOCP 从 NT 3.5 就有 |
| `CancelIoEx` | ✅（Vista+） | Asio 用 `GetProcAddress` 动态取 |
| `CreateWaitableTimerEx(HIGH_RESOLUTION)` | ❌（Win10 1607+） | 用普通 timer + `timeBeginPeriod` |

---

## 8. 参考项目索引

| 项目 | 文件 | 内容 |
|---|---|---|
| **curl** | `lib/multi.c:1239-1370` | **`WSAEventSelect` + `WSAEnumNetworkEvents` 完整流程**（可抄） |
| curl | `lib/multi.c:1118-1131` | `FD_WRITE` 假就绪的复位：`send(s, NULL, 0, 0)` |
| curl | `lib/select.c:272-398` | `Curl_poll` 的 Windows 映射（`POLL*`↔`fd_set`） |
| curl | `lib/socketpair.c:64-191` | loopback TCP 对实现 socketpair（含随机校验） |
| **libuv** | `src/win/poll.c:uv__fast_poll_submit_poll_req` | AFD 双请求（每 fd 2 个 in-flight） |
| libuv | `src/win/async.c:uv__async_notify` | IOCP 伪完成包唤醒 |
| libuv | `src/win/core.c` | IOCP 主循环 |
| **Asio** | `detail/impl/win_iocp_io_context.ipp:437` | IOCP 主循环 `GetQueuedCompletionStatus` |
| Asio | `detail/impl/win_iocp_socket_service_base.ipp:400,454` | `WSASend/WSARecv` 投递 |
| Asio | `detail/impl/win_iocp_io_context.ipp:311` | `PostQueuedCompletionStatus` 唤醒 |
| Asio | `detail/impl/win_iocp_io_context.hpp:266-269` | 注释：PQS 耗 non-paged pool，**必须限流** |
| Asio | `doc/overview/implementation.qbk:261-297` | 官方承认的限制（async_connect 用 select、额外线程数、scatter-gather ≤64） |
| CPython | `Modules/selectmodule.c:29-37` | `FD_SETSIZE` 抬到 512 |

---

## 9. 本章状态

| 节 | 状态 |
|---|---|
| §0 四家对比 | ✅ 完整（libuv/curl/Asio/CPython） |
| §1 就绪 vs 完成 | ✅ |
| §2 四种方案 | ✅ 含「为什么不用 WSAPoll」的源码级证据 |
| §3 唤醒 | ✅ 三种方案对比 |
| §4 定时器 | ✅ |
| §5 取消语义 | ✅（**不等价**，最易忽略） |
| §6 改造路径 | ✅ 短期（curl 方案）+ 长期（IOCP） |
| §7 Win7 | ✅ |
| §8 索引 | ✅ |
| **待补** | AFD 的完整实现细节（libuv 的 `uv__fast_poll_submit_poll_req` 未逐行读） |
