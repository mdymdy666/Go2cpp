# io 模块工业真源码调研（阶段①）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp` @ `9e328d7`（feat/isolated）
- 读法：本地已安装真源码（Asio 头文件 `/usr/include/boost/asio/detail/impl/epoll_reactor.ipp`）；
  libuv/liburing/Seastar 由 Windows 侧 `urllib` 拉取官方 master/v1.x 原文到 `.dsh_tmp/iosrc/` 后逐段读，
  行号即该次快照行号；内核 UAPI 用 `/usr/include/linux/io_uring.h`（6.6.87 WSL2，`io_uring_disabled=0`）。
- 现状对照：`src/network/io.cpp`（3713 行，`IOManager` + `process_events_batch` + 单 poller 队列）、
  `src/network/io_backend.cpp`（299 行，epoll/wsa_poll 后端）。

## 1. libuv（事件循环与 epoll 批处理）

- 源码：`src/unix/linux.c:1418 uv__io_poll`（https://github.com/libuv/libuv/blob/v1.x/src/unix/linux.c）
- 关键结构：
  - `epoll_event events[1024]` + `prep[256]`；`count = 48`（注释「Benchmarks suggest this gives the best throughput」）——
    单次 `epoll_wait` 返回后**每轮只处理 48 个事件**，防止单个热 fd 独占事件循环。
  - `loop->watcher_queue`：注册/改兴趣先进队列，poll 前统一 `epoll_ctl`（ADD/MOD），把「每 watcher 一次 ctl」
    合并到事件循环边界；`ctl->ringfd != -1` 时改用 io_uring 提交 `IORING_OP_EPOLL_CTL`（`uv__epoll_ctl_prep/flush`），
    一次 `io_uring_enter` 提交整批 ctl。
  - `epoll_pwait(epfd, events, ARRAY_SIZE(events), timeout, sigmask)`；`nfds==0||-1` 时 `goto update_timeout` 重算。
  - `uv__platform_invalidate_fd:754` 把已 close fd 在事件数组中的项置 `fd=-1`，`uv__io_poll` 循环里 `if (fd == -1) continue` 跳过。
- 抄什么：**批量 ctl 队列 + 事件数组失效跳过 + 单轮事件预算**。io.cpp 已有 token 代际等价失效，
  缺「批量 ctl 队列」与「显式每轮事件预算」（现在是 256 全处理）。
- 不抄什么：单线程 `uv_run` 模型（Go2Cpp 是多 worker 共享 IOManager）；失败路径 `abort()`（库不适合进程级终止）。

## 2. Boost.Asio（reactor 与定时器）

- 源码：`/usr/include/boost/asio/detail/impl/epoll_reactor.ipp:486 epoll_reactor::run`（本地安装）；
  https://github.com/boostorg/asio/blob/develop/include/boost/asio/detail/impl/epoll_reactor.ipp
- 关键结构：
  - `epoll_event events[128]; epoll_wait(epoll_fd_, events, 128, timeout)`；注册统一 `EPOLLIN|EPOLLERR|EPOLLHUP|EPOLLPRI|EPOLLET`。
  - `interrupter_`（eventfd/pipe）注册为 `EPOLLIN|EPOLLERR|EPOLLET`，`interrupt()` 只做 `EPOLL_CTL_MOD` 重 arm，
    **不 read**——靠「保持可读 + ET 仅在注册更新时再触发」消除每次唤醒的 read syscall（`run` 内注释明说）。
  - `timer_fd_`（`do_timerfd_create:641`，`timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC)`）：有 timerfd 时
    `usec` 直接换算 timeout，不再进 `mutex_` 调 `get_timeout()`；否则每次 `run` 都要锁定时器队列算最近 deadline。
  - 定时器到期由 timerfd 可读事件驱动（`timerfd_settime`），而非每轮 poll 后扫描堆。
- 抄什么：**wake 的 ET 免 read**（io.cpp 每次 `saw_wake` 都 `drain_wake_fd()`，即每轮一次 read syscall）；
  **可选 timerfd 驱动超时**（io.cpp 每轮 `poll_timeout_ms()` 取堆 + `expire_timers()` 扫堆）。
- 不抄什么：`run()` 单线程独占（one io_context one thread）；handler 分配/调度链（Go2Cpp 用 Fiber 调度器）。

## 3. io_uring / liburing（批量提交）

- 源码：`src/queue.c:511 io_uring_submit` → `__io_uring_submit:480`；
  `__io_uring_flush_sq:250`；`io_uring_peek_batch_cqe`（https://github.com/axboe/liburing/blob/master/src/queue.c）
- 关键结构：
  - `__io_uring_submit`：先 flush SQ（把 `sqe_tail` 发布到 `*sq->ktail`，`io_uring_smp_store_release`），
    仅当 `sq_ring_needs_enter()` 或 CQ 需要进内核时才 `__sys_io_uring_enter(fd, submitted, wait_nr, flags)`；
    **没有新 SQE 时零 syscall**，N 个 SQE 一次 enter。
  - `io_uring_peek_batch_cqe`：一次从 CQ ring 取最多 count 个 CQE（含 `IORING_CQE_F_SKIP` 跳过逻辑）。
  - `io_uring_submit_and_wait(ring, wait_nr)`：提交 + 等待合并为一次 enter（`IORING_ENTER_GETEVENTS`）。
- 抄什么：**批量提交/收割 API 形状**：`submit(pending)` 惰性 enter、一次收割多 CQE；
  io 模块最小切入点是 `IORING_OP_EPOLL_CTL` 批量注册（libuv 已验证）与 `IORING_OP_POLL_ADD` 可选数据面。
- 不抄什么：完整 ring 生命周期（mmap 4 段、SQPOLL、registered files）；这些对小事件循环是负收益复杂度。

## 4. Seastar（reactor 与 poller 顺序）

- 源码：`src/core/reactor.cc:3557 reactor::poll_once`、`:3530 pollers_enter_interrupt_mode`、
  `:3339 reactor::run` / `:3349 do_run`（https://github.com/scylladb/seastar/blob/master/src/core/reactor.cc）
- 关键结构：
  - `poll_once()`：`for (auto c : _pollers) work |= c->poll();`——poller 是注册表，固定顺序执行。
  - `do_run()` 注释明确顺序理由：SMP → reap kernel completions → io submission → …，
    「一个 poller 产生的事件可能喂给后一个 poller，顺序反了要等下一个 task quota」。
  - `pollers_enter_interrupt_mode()`：只有**全部** poller 都能进中断模式才睡眠，否则忙轮询（低延迟模式）。
  - 每 reactor 绑一核（share-nothing），task quota 限每次调度预算。
- 抄什么：**poller 固定顺序 + 「先收割完成、再提交新请求」**；io.cpp 的 `poll_once` 目前是
  「wait → 处理事件 → expire_timers」，可显式化为「收割 → 派发 → 定时器 → 提交 pending ctl」。
- 不抄什么：share-nothing 每核独立 reactor（与共享 IOManager + 条带锁模型冲突，迁移成本极大）；
  task quota 抢占（需 Fiber 抢占式调度，超出 io 模块范围）。

## 5. 对本模块的净结论

| 可抄机制 | 现状 | 最小落地 |
|---|---|---|
| 批量 ctl 队列（libuv watcher_queue / io_uring ctl ring） | 每次注册直接 `epoll_ctl`（`io.cpp:1629`） | 每 poller 待提交队列 + 同一 fd 合并 + poll 前 flush |
| wake 免 read（Asio interrupter ET） | 每次 wake 都 `read(eventfd)`（`io.cpp:2166`） | ET 注册 + MOD 重 arm，省每轮 1 次 read |
| 单轮事件预算（libuv count=48） | 一次处理 256（`io.cpp:2515`） | 预算常量 + 剩余留队列 |
| 批量提交惰性 enter（liburing） | 无 io_uring | 可选后端，默认不启用 |

> 说明：以上为阶段①调研结论，是否全部落地由阶段②差距矩阵按「收益/风险/工作量」裁剪；
> 凡未落地项在 `io.md` 明确标注「不抄理由」，不得写成已实现。
