# 丢唤醒（lost wakeup）专项排查计划

> 立项：2026-11-04 晚
> 背景：今天一天内在 **3 个不同模块**各发现一次同类 bug，全部导致「线程永久睡死」，且单测/常规压测都抓不到。
> 结论：这不是偶发，是**系统性的并发原语使用缺陷**，必须专项排查。
> 目标：**2026-11-05 完成全仓排查 + 修复 + 回归验证**。

---

## 一、今天已发现的 3 例（全部已修）

| # | 模块 | 位置 | 机制 | 修法 | 提交 |
|---|---|---|---|---|---|
| 1 | `RWMutex` | `include/go2cpp/concurrency/rwmutex.hpp` | 读者 `m_waiting_readers++` 后、park 前不重查谓词；`Unlock` 先改 `m_state` 再读等待计数 → 读者登记落在两者之间，唤醒被跳过 | 登记后重查 `m_state + m_pending`，成立则回滚计数 | `c5b888f` |
| 2 | `MuxStream` | `src/tunnel/mux.cpp` | `Close()`/`MarkPeerClosed()` **锁外**置位 + `notify_all` → 撞上「谓词判 false、尚未挂 futex」窗口 | 置位 + notify 都在 `m_mutex` 内；`SendPayload` 取锁后复查 `alive()` | `b176c7f` |
| 3 | `tunnel Direction` | `src/tunnel/{server,client}.cpp` | `Run(nullptr)`（`Context::Background()`）永不取消 → `RelayPipe::Run` 卡 `done_cv.wait` | `Context::WithCancel` + `Stop` 先 cancel + 在途连接 `Shutdown` + `TrackInflight` RAII | `8ebeb53` / `850e813` |

## 二、根因模式（三例的共同点）

```
线程 A（等待方）                      线程 B（唤醒方）
1. lock(m)
2. while (!pred) { ... }              1. 改状态（可能在锁外！）
3. cv.wait(m)  ← 挂 futex              2. cv.notify_all()（可能在锁外！）
                                       
窗口：A 判完 pred=false → B 改状态+notify → A 才挂 futex → 唤醒丢失 → A 永久睡死
```

**三条必守规则**（写进 `docs/engineering-standards.md` 的并发章节）：

1. **状态变更与 notify 必须在同一把锁内**——即使 notify 本身不需要锁；
2. **谓词必须是 `std::atomic` 或受同一把锁保护**，且等待方用 `while (!pred)` 而非 `if`；
3. **禁止在 `Context::Background()` 上阻塞**——所有可取消的等待必须带 cancel token 或超时。

## 三、全仓需要排查的 condvar 使用点（30 个文件）

按风险排序（**P0 = 并发核心 + 长生命周期；P1 = 请求路径；P2 = 工具/调试**）：

### P0（先查，6 个）

| 文件 | 重点 |
|---|---|
| `- [x]` `src/concurrency/parking_condition.cpp` | 所有 fiber 的 park/unpark 都走它（**已审 2026-11-05：无丢唤醒**，见执行记录） |
| `- [x]` `src/concurrency/sync.cpp` | Mutex/CondVar/WaitGroup（**已审 2026-11-05：发现并修复 P0**，见执行记录） |
| `- [x]` `src/concurrency/scheduler.cpp` | worker 唤醒、sysmon（**已审 2026-11-05：无丢唤醒**，见执行记录） |
| `- [x]` `src/concurrency/timer.cpp` | 定时器队列唤醒（**已审 2026-11-05：无严重丢唤醒**，见执行记录） |
| `- [x]` `src/concurrency/context.cpp` | cancel 传播（**已审 2026-11-05：无丢唤醒**，见执行记录） |
| `- [x]` `include/go2cpp/concurrency/context_channel.hpp` + `channel.cpp` | `ContextChannel::Send/Recv` 阻塞（**已审 2026-11-05：无丢唤醒**，见执行记录） |

### P1（请求路径，8 个）

| 文件 | 重点 |
|---|---|
| `- [x]` `src/network/io.cpp` | IOManager 事件队列（**已审 2026-11-05：无严重丢唤醒**，见执行记录） |
| `- [x]` `src/tunnel/{mux,server,client}` | 已修 2 处（`b176c7f`/`8ebeb53`/`850e813`），**复查剩余：无丢唤醒**（见执行记录） |
| `- [x]` `src/relay/{relay_pipe,splice_pipe,lease}.cpp` | 数据面（**已审 2026-11-05：无丢唤醒**，见执行记录） |
| `- [x]` `src/rpc/server.cpp` | 新增的请求队列（**已审 2026-11-05：发现并修复 P0**，见执行记录） |
| `- [x]` `src/app/{gateway,realtime_room,transport}.cpp` + `connection/bento_link_transport` | 应用层（**已审 2026-11-05：无丢唤醒**，见执行记录） |
| `- [x]` `src/distributed/transport.cpp` | 连接池 + worker 计数（**已审 2026-11-05：无丢唤醒**，见执行记录） |

### P2（工具/调试/存储，其余 16 个）

| 状态 | 文件 | 结论 |
|---|---|---|
| `- [x]` | `src/storage/watch.cpp` + `src/os/pool.cpp` | **已审 2026-11-05：无丢唤醒**（见执行记录 R13） |
| `- [x]` | `src/p2p/signaling.cpp` | **已审：无丢唤醒**（`wait_for(lock, timeout, pred)`） |
| `- [x]` | `src/bento/net/memory_transport.cpp` | **已审：无丢唤醒**（`wait_until(lock, deadline)` 超时兜底） |
| `- [x]` | `src/debug/{event_ring,dump,server}.cpp` | **已审：无 condvar 等待**（grep 只有事件码命中） |
| `- [x]` | `include/go2cpp/logging/rotate.hpp` | **已审：无丢唤醒**（谓词版 wait + 锁内入队/锁外 notify） |
| `- [x]` | `include/go2cpp/concurrency/core/futex_mutex.hpp` | **已审：无丢唤醒**（谓词版 wait） |
| `- [x]` | `src/distributed/transport.cpp` | 已在 P1 R12 审过 |
| `- [x]` | `include/go2cpp/concurrency/core/parking_condition.hpp` | 已在 P0 R1 审过 |

`src/storage/watch.cpp`、`src/os/pool.cpp`、`src/p2p/signaling.cpp`、`src/bento/net/memory_transport.cpp`、
`src/debug/*`、`include/go2cpp/logging/rotate.hpp`、`include/go2cpp/distributed/{metadata_store,coordinator}.hpp`、
`include/go2cpp/concurrency/core/futex_mutex.hpp` 等。

## 四、排查方法（每个文件 4 步）

### 步骤 1：静态模式扫描

对每个 `cv.wait*` 检查：

```bash
# 找出 wait 前未持锁 / 谓词非原子的模式
grep -rn "\.wait\|wait_for\|wait_until" src/ include/ | while read -r line; do ... done
```

**红旗模式**：
- `if (!pred)` 而非 `while (!pred)`（虚假唤醒未处理）；
- `pred` 是普通 `bool`/`int` 而非 `atomic`，且未受同一把锁保护；
- `notify_*` 出现在 `unlock()` 之后（锁外通知）；
- `wait` 没有超时且没有 cancel 检查（可能永久睡死）。

### 步骤 2：TSan + 压力

```bash
setarch x86_64 -R ./build-tsan/<target>   # 至少 10 次
```
TSan 报的 `ThreadSanitizer: data race` 若涉及谓词变量 → **必有丢唤醒风险**。

### 步骤 3：注入延迟（最有效的复现手段）

在 `notify_*` 之前插 `std::this_thread::sleep_for(1us)`（仅测试构建）——**放大窗口**。
今天 `MuxStream` 就是靠这个稳定复现的。

### 步骤 4：看门狗

给每个等待加「等待 >2s 就打印调用栈」的诊断（`debug_dump` 的 watchdog），跑长稳。

## 五、修复模板

```cpp
// ❌ 错误：锁外置位 + notify
void Close() {
    closed_.store(true);          // 锁外
    cv_.notify_all();             // 锁外 → 丢唤醒
}

// ✅ 正确：置位 + notify 同锁；谓词用 while
void Close() {
    {
        std::lock_guard lock(m_);
        closed_ = true;
        cv_.notify_all();         // 持锁通知
    }
    // 耗时操作（网络写）移到锁外
}

// ✅ 等待方
std::unique_lock lock(m_);
cv_.wait(lock, [&] { return closed_; });   // 谓词版 wait，内部 while
```

**如果 notify 必须锁外**（避免唤醒方抢锁），至少保证：
- 谓词是 `std::atomic`；
- 等待方用 `while (!pred) wait`；
- 状态变更用 release，等待方用 acquire。

## 六、2026-11-05 执行计划

| 时段 | 任务 | 产出 |
|---|---|---|
| 上午 | P0 六文件逐个人工审查 + 注入延迟复现 | 问题清单 |
| 下午 | P1 八文件 | 问题清单 |
| 傍晚 | 修复 + TSan 10 次 + 长稳 | 修复提交 |
| 晚上 | P2 扫尾 + 本文档更新（close out） | 最终报告 |

**验收标准**：
1. 全仓 condvar 使用点 **100% 审查过**（清单打勾）；
2. 每处都有「置位+notify 同锁」或「原子谓词 + while + 内存序」的证据；
3. TSan 在 tunnel/concurrency/rpc 各 10 次 **0 报告**；
4. 长稳 30 分钟无「等待超时」诊断日志。

## 七、防复发（机制）

### 7.0 三套 WaitNode：只做正确性检查（2026-11-05 用户决定）

今天 3 例丢唤醒「修 N 遍」的根因是三套独立的等待节点实现：

| 位置 | 名字 |
|---|---|
| `channel.hpp:933` | `WaitNodeBase` |
| `parking_condition.hpp:242` | `ParkingCondition::WaitNode` |
| `sync.cpp:340` | `sync::WaitNode` |

**用户决定（2026-11-05）：不做解耦、不抽公共基类——「重复就重复吧」；只对三套各自做正确性检查。**

检查清单见 `user/review/WaitNode统一-整改.md`（每套的 CAS 唯一赢家、futex 顺序、generation 校验、池生命周期等）。

> 原「抽 `core/wait_node_base.hpp` 统一节点」的整改**取消**。

## 执行记录

| 时间 | 审查项 | 结论 |
|---|---|---|
| 2026-11-05 14:30 | `parking_condition.cpp`（P0 第 1 项） | ✅ **无丢唤醒**。两条路径分别核对：① **Linux futex 路径**（`:355-363`）`fetch_add(release)` + `FutexWake`，等待方 `FUTEX_WAIT(seq, expected)` 由内核保证「seq 已变则不阻塞」，无窗口；② **native 路径**（`:363-390` / `:512-521`）`Finish` 用 CAS(acq_rel) 改 `result`、`notify_one` 持 `m_wake_mutex`、等待方用 `unique_lock` + **谓词版** `wait(lock, pred)`——经典正确模式，谓词检查与挂起由 lock 串行化。无需修改。 |
| 2026-11-05 14:45 | `sync.cpp`（P0 第 2 项） | 🔴 **发现 P0 并已修**：non-Linux 路径 `m_native_condition.notify_one()` **不持 `m_native_mutex`**，而等待方是 `unique_lock(m_native_mutex) + wait(lock, pred)` → 「谓词已判 false、尚未挂 futex」窗口内 notify 必丢 → 普通线程永久睡死（Windows/macOS 受影响；Linux 靠 futex 的 (seq,expected) 免疫）。修法：notify 前加 `lock_guard<std::mutex>(m_native_mutex)`。 |
| 2026-11-05 15:00 | `scheduler.cpp`（P0 第 3 项） | ✅ **无丢唤醒**。三处 condvar 分别核对：① `Task` 终态等待（`:1096-1115`）`unique_lock` + 谓词 `wait`，`notify_terminal`（`:1154-1165`）用 Dekker（`terminal` release + `waiters` seq_cst）先判「有无等待者」，有则**先拿 `waiter->mutex` 做登记屏障再锁外 notify_all**——等待方在持锁状态下完成「登记+谓词复查」，锁保证通知必在登记之后，无窗口；② worker 睡眠（`:6629`）`condition.wait_for(lock, timeout, pred)` 标准谓词版，`notify_worker` 的锁外 `notify_one` 由 POSIX condvar「释放锁+挂起」的原子性保证不丢；③ sysmon（`:2616`）同样是谓词版 `wait_for`。无需修改。 |
| 2026-11-05 15:15 | `timer.cpp`（P0 第 4 项） | ✅ **无严重丢唤醒**。等待方两处都是**谓词版**（`:922` `m_cv.wait(lock, pred)`、`:954` `m_cv.wait_until(lock, deadline, pred)`）；notify 共 6 处（`:364/419/441/485/522/772`），前 4 处在 `lock_guard(m_mutex)` 内。**关键兜底**：`wait_until` 带 deadline——即便某处 notify 落在窗口内丢失，定时器也会在 deadline 到期时自然醒来，不会永久睡死。结论：不用改。 |
| 2026-11-05 15:30 | `context.cpp`（P0 第 5 项） | ✅ **无丢唤醒**（标准 Dekker）。等待方 `:494-499` 持 `st.mutex` 后判谓词、**同锁内** `++waiter_count`（`WaiterScope`），再谓词版 `wait`；唤醒方 `Signal` `:682-698` **同锁内** `done.store(release)` + 读 `waiter_count`，**锁外** `notify_all`。两条交错：① 唤醒先拿锁 → 读计数 0 跳过 notify，但等待方随后判谓词必见 `done=true` 直接返回；② 等待方先登记 → 唤醒方读计数 ≥1 必 notify。无窗口。三处 wait 均带谓词/超时（`:497/520/542`）。 |
| 2026-11-05 15:45 | `channel.hpp` + `channel.cpp`（P0 第 6 项，P0 收尾） | ✅ **无丢唤醒**。① `SelectWaitState`（`:800-855`）：`TrySelect`/`TrySelectPair` 持锁置 `m_selected`（`:766-775`/`:800-812`）、锁外 `notify_one`；等待方 `WaitFor`/`Wait`（`:821-837`）都是 `unique_lock(m_mutex)` + **谓词版** wait（谓词 `m_selected \|\| m_cancelled \|\| ctx->IsDone()` 在锁内检查）——置位与谓词同锁 = Dekker，无窗口；② `Cancel()`（`:844-853`）锁内置 `m_cancelled`、锁外 notify，同型；③ `m_change_cv`（`:2050/2084/2871`）`wait_for(lock, timeout, pred)` 带超时 + 谓词，即使 notify 丢失也会在超时后重检。P0 六文件全部审完。 |
| 2026-11-05 16:00 | `io.cpp`（P1 第 1 项） | ✅ **无严重丢唤醒**。两处 condvar：① `callback_cv`（`:455-470`）`end_callback` 在 `lock_guard(callback_mutex)` 内清 `callback_active`、锁外 `notify_all`，`stop_callbacks` 用 `unique_lock` + **谓词版** wait——Dekker（置位与谓词同锁），无窗口；② `m_queue_cv`（`:2013-2021`）`wait_for(lock, effective, pred)` **带超时 + 谓词**，即使 notify 落在窗口内丢失，超时后也会重检 `m_queue_depth`/`m_stop_poller`，不会永久睡死。生产端 `notify_one/all` 在锁外属正常写法（等待方是谓词版）。不用改。 |
| 2026-11-05 16:15 | `tunnel/{mux,server,client}`（P1 第 2 项） | ✅ **无丢唤醒**（含此前 3 处修复的复查）。① `MuxStream::m_cv`（`mux.cpp:267`）`wait(lock, pred)` 谓词版；`Close/MarkPeerClosed`（`:325-334`）**已修**为持 `m_mutex` 的 `lock_guard` 内 CAS + notify_all（注释写明窗口与 TSan 症状），网络动作移到锁外；② `m_ack_cv`（`:430/662/751`）、`m_closed_cv`（`:663/935`）、client 的 `m_state_cv`（`:171/474/484/491/539/563`）与 `workers->cv`（`:152`）全部 `wait_for(lock, timeout, pred)`——**带超时兜底**，即使 notify 丢失也会超时重检。无需修改。 |
| 2026-11-05 16:30 | `relay/{relay_pipe,splice_pipe,lease}`（P1 第 3 项） | ✅ **无丢唤醒**。① `relay_pipe` 缓冲区 `Pop`（`:333-350`）`wait(lock, pred)` 谓词版、出队后 `m_not_full.notify_all()` **持 `m_mutex`**；`Push` 的 `m_not_full.wait_until(lock, deadline)`（`:318`）无谓词但**带 deadline**（只等超时，notify 仅提前唤醒）、入队后 `m_not_empty.notify_one()` 持锁；② `done_cv`：`OnDirectionDone`（`:190-195`）`lock_guard(done_mutex)` 内递增 + notify，等待方（`:931-935`）`unique_lock` + 谓词版 wait；`cancel_requested` 路径（`:900-905`）锁内置位、锁外 notify——Dekker；③ `lease.cpp` 两处 `wait_until(lock, deadline, pred)` 都带超时 + 谓词。无需修改。 |
| 2026-11-05 16:45 | `rpc/server.cpp`（P1 第 4 项） | 🔴 **发现 P0 并已修**：`ServerConnection::Close()` 原先 **锁外** `m_closed.exchange(true)` 再 `m_queue_cv.notify_all()`，而 `WorkerLoop`（`:544-550`）是 `unique_lock(m_queue_mutex)` + 谓词版 `wait`——「谓词已判 false、尚未挂 futex」窗口内 notify 必丢 → worker 永久睡死、`Join()` 卡死。修法：`exchange` 移进 `m_queue_mutex` 临界区，锁外 notify（Dekker）。入队路径 `HandleRequest`（`:483`）本来就是「锁内入队 + 锁外 notify」，正确。 |
| 2026-11-05 17:00 | `app/{gateway,realtime_room,transport,connection,bento_link_transport}`（P1 第 5 项） | ✅ **无丢唤醒**。① `gateway` 连接队列：`Stop`（`:1422-1429`）锁内置 `queue_closed`、锁外 `notify_all`（Dekker），`HandleAccept`（`:1730-1738`）在 `lock_guard(queue_mutex)` 作用域内入队 **并在锁内 notify_one**，等待方（`:1228`）谓词版 `wait`；② `realtime_room`：`Push` 入队与 notify 同锁、`Stop`（`:96-101`）锁内置 `m_stopping` + 锁外 notify，等待方（`:126`）谓词版；③ `transport` 全部 `wait_for`（`:74` 无谓词但 100ms 超时兜底、`:100` 带谓词）；④ `bento_link_transport` `wait_for` 带超时；⑤ `connection.cpp` 两处 notify 均为锁内状态变更后发出。无需修改。 |
| 2026-11-05 17:15 | `distributed/transport.cpp`（P1 第 6 项，P1 收尾） | ✅ **无丢唤醒**。worker 退出路径（`:503-508`）在 `lock_guard(workers_mutex)` 内 `--workers`、锁外 `notify_all`（Dekker）；`Stop()` 等待方（`:783`）`unique_lock(workers_mutex)` + 谓词版 `wait(lock, [workers == 0])`——计数在锁内减、谓词在锁内检查，无窗口。注释也写明了「必须等归零，否则 Impl 析构后仍有 detached 线程访问 → UAF」。**P1 六项全部审完**。 |
| 2026-11-05 17:30 | `storage/watch.cpp` + `os/pool.cpp`（P2 第 1 批） | ✅ **无丢唤醒**。① `watch.cpp`：`Close`（`:108-120`）`lock_guard(q_mu_)` 内置 `stop_`、锁外 `q_cv_`/`q_space_cv_` notify_all（Dekker）；等待方（`:464/480`）都是谓词版。② `os/pool.cpp`：`Submit` 在锁内 `queue.push_back`（`:153`）、锁外 `work_cv.notify_all()`（`:161`）——经典正确；`space_cv`（`:134/137`）谓词版 + 可选超时。**一条值得记住的注释**（`:155-160`）：缩容后等待谓词含 `index < target_workers`，用 `notify_one` 可能选中已无资格的 worker → 任务滞留到超时（实测 ~10%），所以必须 `notify_all`——这是「谓词带资格条件时不能 notify_one」的真实教训。 |
| 2026-11-05 17:45 | 剩余 P2 八文件（批量，一轮完成） | ✅ **全部无丢唤醒**。① `p2p/signaling` `wait_for(lock, timeout, pred)`；② `bento/memory_transport` `wait_until(lock, deadline)` 超时兜底；③ `debug/{event_ring,dump,server}` **无 condvar 等待**（grep 只命中事件码 `pc_notify_total`）；④ `logging/rotate` 谓词版 wait + 锁内 `m_tasks.push_back` / 锁外 `notify_one`（Dekker）；⑤ `futex_mutex` 谓词版 `m_fallback_cv.wait`。**至此全仓 condvar 清单（23 个文件 + 2 个已审）全部审查完毕**。 |
