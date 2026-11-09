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
本项目选它是**错误决策**。**2026-11-09 用户拍板：直上 IOCP**（不走 `WSAEventSelect` 过渡），详见 §6。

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

### 2.3 AFD 的实现细节（`src/win/poll.c` 逐行）

> **依据**：libuv 1.53 `src/win/poll.c`（582 行全文 `read` 核验）、`src/win/winsock.c:463` `uv__msafd_poll`、`src/win/winsock.h:116-175`（AFD 常量 / `IOCTL_AFD_POLL`）。

**一句话**：AFD 不是「Windows 版 epoll」，而是**在完成模型上伪造就绪**——每个 `uv_poll_t` 常驻 **2 个** `IOCTL_AFD_POLL`，谁先回来就用谁报就绪，另一个继续挂着。

**`AFD_POLL_INFO`**——每次请求的载体（`poll.c:106-123`）：

| 字段 | 取值 | 作用 |
|---|---|---|
| `Timeout` | `INT64_MAX` | 相对时间（100 ns 单位），给最大值 = 无限等 |
| `NumberOfHandles` | `1` | 一次只 poll 一个 socket（数组长度 1 的柔性结构） |
| `Exclusive` | `TRUE` | **新请求一提交，同 socket 上的在途请求立即以 `WSAEINTR` 返回** |
| `Handles[0].Handle` | `handle->socket` | **被 poll 的目标**（不是发起 IOCTL 的句柄，见下） |
| `Handles[0].Events` | 见下表 | 关心的 AFD 事件位（`winsock.h:116-140`，`AFD_POLL_ALL = (1<<11)-1`） |

| 用户兴趣 | 提交的 `Events`（`poll.c:113-123`） |
|---|---|
| `UV_READABLE` | `AFD_POLL_RECEIVE \| AFD_POLL_DISCONNECT \| AFD_POLL_ACCEPT \| AFD_POLL_ABORT` |
| `UV_DISCONNECT`（无 READABLE） | `AFD_POLL_DISCONNECT` |
| `UV_WRITABLE` | `AFD_POLL_SEND \| AFD_POLL_CONNECT_FAIL` |

> `UV_READABLE` 顺带订了 `ACCEPT`/`ABORT`——**监听 socket 的就绪也走同一个 watcher**，`WSAPoll` 的 `POLLIN` 覆盖不到。

**双请求 + mask 去重**（`uv__fast_poll_submit_poll_req:77`、`uv_poll_init_socket:470-477`）：
选槽时若 `submitted_events_1 == 0` 用槽 1 并置 `mask_events_1=0 / mask_events_2=handle->events`，否则用槽 2；
**两个都在途就什么都不做**（等其中一个回来）。原因：只有一个请求时「返回 → 处理 → 重新提交」之间有**无请求窗口**，
窗口内到达的事件会丢（内核不保存兴趣）；2 个请求保证**始终有一个在途**，而 `mask_events_*` 保证
「另一个请求已注册的事件位不重复报」（`:180` `events &= handle->events & ~mask_events`）。

**发起句柄是 `peer_socket` 而不是目标 socket**（`:127`）：

```c
uv__msafd_poll((SOCKET) handle->peer_socket, afd_poll_info, afd_poll_info, &req->u.io.overlapped);
```

`IOCTL_AFD_POLL` 的完成包**只投给已 `CreateIoCompletionPort` 的句柄**，而用户交来的 socket 未必注册过
（`uv_poll` 可作用任意 socket）。于是 libuv 为**每个 loop × 每个 MSAFD provider** 建一个已绑 IOCP 的 peer socket
（`uv__fast_poll_create_peer_socket:205`，槽位 `loop->poll_peer_sockets[4]`），复用它发起所有 poll；
provider 是 4 个硬编码 GUID（`:31-40`），不在名单 → 慢路径。`uv_poll_init_socket:430` 还先做
`WSAIoctl(SIO_BASE_HANDLE)` 取 base handle，**绕过 LSP/分层 provider** 提高命中率。

**完成包 → 就绪位**（`uv__fast_poll_process_poll_req:139`）：

| 回来的 `Handles[0].Events` | 翻译成 |
|---|---|
| `RECEIVE`/`DISCONNECT`/`ACCEPT`/`ABORT` 任一 | `UV_READABLE`；含 `DISCONNECT` 再加 `UV_DISCONNECT` |
| `SEND`/`CONNECT_FAIL` 任一 | `UV_WRITABLE` |
| `LOCAL_CLOSE` | **停 watcher**（`handle->events=0` + `uv__handle_stop`），不回调 |
| 请求失败且错误 = `WSAEINTR` | **静默丢弃**（被 `Exclusive` 顶回的正常现象，`:160`） |
| 其他失败 | 停 watcher + `poll_cb(err, 0)` |

翻译完再 `events &= handle->events & ~mask_events` 去重，然后 `poll_cb(handle, 0, events)`；若仍有未注册的兴趣位
→ 立即补提交（`:194-196`）；若正在 close 且两个请求都已归零 → `uv__want_endgame`。

**取消 = 发新请求把在途请求顶回来**（`uv__poll_close:533`）：
`WSAPoll` 的取消是「从数组拿掉」，AFD 没有这个动作（请求已交给内核）。libuv 的做法是：
① 先 `handle->events=0` + `uv__handle_closing` 断掉回调；② 若两请求都已回来 → 直接 endgame；
③ 否则发一个 `Events = AFD_POLL_ALL`、`Exclusive = TRUE`、`Timeout = INT64_MAX` 的请求（`:552-562`），
**`Exclusive` 让在途两个请求立刻返回**（`WSAEINTR`，按正常中断处理）；④ 这个「顶人」的请求自己**不产生完成包**——
输出用静态 dummy（`uv__get_afd_poll_info_dummy`），`OVERLAPPED` 是 `overlapped_dummy_` 且 `hEvent = event | 1`（tag 位，`:62`）；
`uv__msafd_poll` 见 tag 位就把 `ApcContext` 置 `NULL`（`winsock.c:477-483`），**`ApcContext` 为 `NULL` 时内核不投递完成包**（只 signal event）。

**fallback**（`uv__slow_poll_submit_poll_req:334`）：协议不在 GUID 白名单 → 设 `UV_HANDLE_POLL_SLOW`，改用
`QueueUserWorkItem(uv__slow_poll_thread_proc, req, WT_EXECUTELONGFUNCTION)`（`:353-355`），线程里
`select(1, &rfds, &wfds, &efds, &timeout)`（`:298`），超时 **3 分钟**（`:295`，防「socket 被关后 select 永久挂住」），
结果写 `overlapped.InternalHigh` 后 `POST_COMPLETION_FOR_REQ` 投回 IOCP（`:326-328`）。
**代价**：每个 watcher 占 **2 个线程池线程**（阻塞最长 3 min）→ 高并发下线程池耗尽。

**代价与可靠性**：

| 项 | 代价 |
|---|---|
| 每 fd 内核态 | **2 个** in-flight `AFD_POLL_INFO`（每个 ~40 B + 内核对象） |
| 每 fd 用户态 | 2 个 `uv_req_t` + 2 个 `AFD_POLL_INFO` + 4 个 bookkeeping 字段 |
| 每 loop | 最多 4 个 peer socket（按 provider 分）+ 1 个 dummy `OVERLAPPED`/`AFD_POLL_INFO` |
| 依赖 | **未文档化**：`IOCTL_AFD_POLL`、`NtDeviceIoControlFile`、`SIO_BASE_HANDLE`、4 个 provider GUID |

比 `WSAPoll` 可靠的关键是三条**内核级**能力：① `AFD_POLL_LOCAL_CLOSE`（`:182`）补上 Win7「socket 被关不通知」；
② `AFD_POLL_CONNECT_FAIL` 补上 Win7「连接失败不报 `POLLOUT`」；③ 请求生命周期在内核、且恒有 2 个在途，
不存在 `WSAPoll` 那种「用户态数组快照 ↔ 内核状态」不一致的窗口。

> **对本项目的含义**：AFD 证明「Windows 上做就绪语义」可行，但成本是每 fd 2 个内核请求 + 未文档化依赖。
> 已拍板直上 IOCP（§6）；AFD 只在「必须保留 `poll()` 探测语义」时当最后手段。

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

## 6. 改造路径：**直上 IOCP**（2026-11-09 用户决策）

> **决策**：不做 `WSAEventSelect` 的短期过渡，直接换 IOCP。
> **理由**：`WSAEventSelect` 是 `O(n)` 遍历（大规模连接不可接受），且最终仍要换 IOCP——
> 两次迁移的成本高于一次做对。IOCP 从 NT 3.5 就有，Win7 可用。
> **代价**：这是**架构级变更**（`IOManager` 的 `add_or_modify(interest) + wait()` 是就绪形状，
> IOCP 无法实现），必须一次拆对。

### 6.1 现状问题（改造前的基线）

| 问题 | 位置 | 后果 |
|---|---|---|
| 只轮询**前 N 个** fd | `io_backend_wsa_poll.cpp:88-129` `batch = min(capacity, entries.size())` | 超出容量的连接**永不唤醒**（静默饿死） |
| 唤醒靠 10 ms 轮询 | 同上 | CPU 空转 + 最高 10 ms 延迟 |
| 用 `WSAPoll` | 全文件 | Win7 已知 bug（连接失败不报 `POLLOUT`） |

### 6.2 接口拆分（照 Asio 的分层）

**现状（就绪形状，IOCP 无法实现）**：
```cpp
backend->add_or_modify(fd, interest);   // 登记兴趣
int n = backend->wait(timeout);         // 返回「哪些 fd 就绪」
```

**目标（照 Asio）**：
```cpp
// 1) 调度器：只管完成包，不碰 IO
class IOManager {
 public:
  void run();                 // 循环 GetQueuedCompletionStatus 并 dispatch
  bool poll_one();            // 取一个已完成 op（语义降级，见 §6.6）
  void post(std::function<void()>);   // 跨线程投递
  void stop();                // 停止（限流，见 §6.5）
  void work_started();        // 防 run 提前退出
  void work_finished();
};

// 2) 各族 Service：由 IOManager 在编译期绑定（不是虚函数）
class SocketService {
 public:
  void AsyncRead(SocketHandle, MutableBuffer, Handler);
  void AsyncWrite(SocketHandle, ConstBuffer, Handler);
  void Cancel(SocketHandle);            // 语义见 §6.7
};
class HandleService { /* 管道/console：RegisterWaitForSingleObject 线程池 */ };
class TimerService  { /* 独立线程 + CreateWaitableTimer + PQS */ };
```

**关键点**：
- `IOManager` 自己**不含任何 `#ifdef`**，只做 run/poll/post/stop/work 计数；
- 平台差异由 **`Service` 的编译期 typedef** 决定（Asio 的做法：`io_context.hpp:53-58`）；
- 上层 `AsyncRead`/`AsyncWrite` 完全不感知平台（Asio 的 `impl/read.hpp` 里 `BOOST_ASIO_HAS_IOCP` 零命中）。

### 6.3 `OVERLAPPED` 与缓冲区的生命周期（**最容易错的地方**）

```cpp
struct Op : OVERLAPPED {          // OVERLAPPED 必须是第一个成员（或用 container_of）
  WSABUF bufs[2];
  Handler handler;
  std::size_t bytes = 0;
  DWORD error = 0;
};
```

**四条铁律**：
1. **缓冲区必须活到 completion**——不能在 `WSARecv` 返回后释放；
2. **禁止栈上缓冲区**（`OVERLAPPED` 是内核对象，指向它的内存必须稳定）；
3. **禁止在 submit 返回后立即复用缓冲区**（内核可能还在写）；
4. **释放点唯一**：在 `do_complete` 回调里（Asio：`op::ptr::allocate` + placement new，
   `do_complete` 里 `p.reset()`，`win_iocp_socket_service.hpp:359-362`）。

**实现建议**：
- 用 `std::unique_ptr<Op>` + 自定义 deleter（deleter 里 `delete`）；
- 缓冲区用**对象池**（按大小分档），池只在 completion 归还；
- 用 ASAN（`/fsanitize=address` 不可用于 MSVC，改用 `/RTC1` + Application Verifier）验证无 UAF。

### 6.4 `ready_` 握手（Asio 的 `win_iocp_io_context.ipp:353-367`）

**问题**：发起函数（`async_read`）返回前，如果 `run()` 线程立刻取到同一个 `OVERLAPPED` 的完成包，
就会出现「回调先于发起函数返回」——调用方还没拿到 `Operation` 句柄就被回调，逻辑错乱。

**Asio 的做法**：
- `do_one()` 先检查 `ready_`（CAS 标志）；
- 未就绪则 `Sleep(0)` / 重试，**不 dispatch**；
- 发起函数在**所有准备完成后**才设 `ready_`。

**本项目必须复刻**，否则上层会出现「回调里用未初始化的句柄」。

### 6.5 `stop()` 的限流（PQS 耗 non-paged pool）

`PostQueuedCompletionStatus` **每次消耗 non-paged pool**（Asio 注释：`win_iocp_io_context.hpp:266-269`）。
唤醒 N 个 `run()` 线程不能简单投 N 个包：

| 步骤 | 做法 |
|---|---|
| 1 | CAS `stop_event_posted_`（只让第一个线程投包） |
| 2 | 投一个空包 |
| 3 | **收到空包的线程级联转发**给下一个（Asio `:514`） |

否则高并发 `stop()` 会耗尽内核 non-paged pool（系统级故障）。

### 6.6 `poll_one()` 的语义降级（**必须文档化**）

| 平台 | `poll()` 语义 |
|---|---|
| epoll | `epoll_wait(timeout=0)` → 返回**就绪 fd 列表** |
| IOCP | `do_one(0)` → **只能「取一个已完成 op」**；**探测不到「未提交但数据已到」** |

**影响**：任何依赖「`poll()` 能发现未提交数据」的代码在 IOCP 上都会行为不同。
**对策**：上层**不要**用 `poll()` 做「探测」；只用它做「非阻塞取一个完成」。

### 6.7 取消语义（**不等价，必须写进 API 文档**）

| 平台 | `Cancel()` 做了什么 | 数据会丢吗 |
|---|---|---|
| epoll | 从兴趣集移除 + 标记 `operation_aborted` | **不丢**（数据仍在 socket 缓冲区，下次还能读） |
| IOCP | `CancelIoEx(handle, NULL)` | **会丢**（已完成的 op 可能已把数据取走） |

**Asio 只统一了「回调收到 `operation_aborted`」**，没统一数据语义（官方文档 `implementation.qbk:312`
也承认 Windows Runtime 下 `cancel()` 不支持）。

**本项目必须在 API 文档写明**：`Cancel()` 之后**不能假设「数据还在、可重试」**。

### 6.8 非 socket 句柄（管道 / console / 文件）

IOCP **只收 overlapped 句柄**。普通 `HANDLE` 的处理：

| 对象 | 做法 |
|---|---|
| 文件（`FILE_FLAG_OVERLAPPED` 打开） | 直接 `ReadFile/WriteFile` + `OVERLAPPED` → IOCP |
| 管道的**命名管道**（`PIPE_ACCESS_...OVERLAPPED`） | 同上 |
| console / 普通 `HANDLE` | **不能**用 IOCP → `RegisterWaitForSingleObject` 线程池 + `PostQueuedCompletionStatus` 回主循环（Asio `win_object_handle_service.ipp:381`） |

### 6.9 定时器

IOCP **没有「超时完成」**这个概念。Asio 的做法（`win_iocp_io_context.ipp:63-80`）：

- **一个独立线程** + `CreateWaitableTimer` + `WaitForSingleObject`；
- 超时到了 → `PostQueuedCompletionStatus(wake_for_dispatch)` 唤醒主循环；
- 高精度（Win10 1607+）用 `CreateWaitableTimerEx(HIGH_RESOLUTION)`；
  **Win7** 用普通 timer + `timeBeginPeriod(1)`（全局副作用，见 `05-time.md`）。

**代价**：每个 `IOManager` 多一个线程（Asio 官方承认 `implementation.qbk:261-297`「额外线程 timer 1 个」）。

### 6.10 迁移步骤（5 阶段，每阶段可独立验收）

| 阶段 | 内容 | 验收 | 预估 |
|---|---|---|---|
| **1** | 抽出 `IOManager` 接口（run/poll/post/stop/work），**Linux 用 epoll 实现** | Linux 全量回归绿 | 小 |
| **2** | Windows `win_iocp_io_context`（主循环 + 唤醒 + `stop()` 限流 + `ready_` 握手） | 单连接 echo 跑通 | 中 |
| **3** | `SocketService`（`WSARecv/WSASend` + `OVERLAPPED` 池 + 取消） | UDP 批量 + TCP echo + 取消语义测试 | 大 |
| **4** | `HandleService`（文件/管道）+ `TimerService` | 文件异步读写 + 定时器精度测试 | 中 |
| **5** | 全量回归 + 与 epoll 版**对照测试**（同用例、同断言） | 对照表全绿 | 中 |

> **每一步都必须带「Linux 对照测试」**：同一用例在 epoll 后端与 IOCP 后端跑出相同结果
> （对齐 `correctness-standards.md` §六的验收标准）。

### 6.11 风险清单

| 风险 | 后果 | 缓解 |
|---|---|---|
| `OVERLAPPED` 生命周期错误 | **UAF / 内核写已释放内存**（最难查） | `unique_ptr` + 对象池 + Application Verifier |
| 缓冲区泄漏/重复释放 | 内存增长或崩溃 | 引用计数 + 池化 + 压测（≥100 万次操作） |
| `stop()` 耗尽 non-paged pool | **系统级故障** | CAS 限流 + 级联转发（§6.5） |
| 取消后数据丢失 | 上层逻辑错（以为可重试） | **API 文档写明**（§6.7） |
| `poll()` 语义不同 | 上层探测逻辑失效 | 禁用 `poll()` 探测（§6.6） |
| 忘记 `ready_` 握手 | 回调先于发起返回 | 单元测试专测这个顺序 |
| 单 `IOManager` 多线程 | 完成包分发竞争 | 照 Asio：每个 `run()` 线程一个 `GetQueuedCompletionStatus` |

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
| **libuv** | `src/win/poll.c:77` `uv__fast_poll_submit_poll_req` | AFD 双请求（每 fd 2 个 in-flight，§2.3） |
| libuv | `src/win/poll.c:533` `uv__poll_close` | **AFD 取消**：发 `AFD_POLL_ALL` 把在途请求顶回来（§2.3） |
| libuv | `src/win/async.c:uv__async_notify` | IOCP 伪完成包唤醒 |
| libuv | `src/win/core.c` | IOCP 主循环 |
| **Asio** | `detail/impl/win_iocp_io_context.ipp:437`（`do_one()`，`:414`） | IOCP 主循环 `::GetQueuedCompletionStatus` |
| Asio | `detail/impl/win_iocp_socket_service_base.ipp:400,454` | `WSASend/WSARecv` 投递 |
| Asio | `detail/impl/win_iocp_io_context.ipp:311`（`post_deferred_completion()`） | `::PostQueuedCompletionStatus` 回投已就绪 op；**`stop()` 唤醒/级联限流在 `:507-523`**（`:516` PQS + `:514` CAS） |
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
| §6 改造路径 | ✅ **直上 IOCP** 的完整方案（接口拆分/生命周期/`ready_` 握手/限流/取消/定时器/5 阶段迁移/风险清单） |
| §2.3 AFD 实现细节 | ✅ **已补**（§2.3：`poll.c` 582 行逐行——`AFD_POLL_INFO` / 双请求去重 / `Exclusive` 顶回取消 / 慢路径 / 代价） |
