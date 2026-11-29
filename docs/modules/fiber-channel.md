# `FiberChannel<T, Cap>` 设计文档

> 状态：已实现并验证（177+ 行设计 + §11 实现对照；测试与 bench 见汇报）
> 目标：同 Scheduler 线程内的零锁、零原子数据面通道；继承 `ChannelBase`；
> 复用同一个 `Select`；C++17；不新增 Select API。

## 0. 约束与目标

- **使用范围**：同一 Scheduler 的同一 worker 线程（构造时记录，之后不迁移）。
- **热路径零校验**：`Send`/`Recv`/`TrySend`/`TryRecv`/Select 协议方法在
  release 构建下**没有断言、没有 scheduler/thread 比对、没有原子、没有锁**。
  线程一致性只在构造时记录；可选 debug 宏下才逐次校验（默认关闭）。
- **阻塞**：同线程 `Scheduler::park_wait(task)` / `Wake(task)`，不跨线程唤醒。
- **目标**：cap0 < 140 ns/op（对照 `fiber-fast-cap0` 基线），cap64 快路径
  接近 `Channel<T,64>` 的单线程 Try 开销（基线约 10.3 ns/op）。

## 1. 成熟实现对比

| 实现 | 等待结构 | 交接方式 | select 集成 | 关键开销 |
|---|---|---|---|---|
| **Go runtime `hchan`**（`runtime/chan.go`） | `sendq`/`recvq`：`waitq{first,last}` 侵入式链表，节点 `waitingG`（sudog）来自池 | 锁内直接 `typedmemmove` 到等待者 `elem`；无缓冲绕过环；有缓冲时"环满"分支把 sender 值放 tail | `sudog.selectdone` 原子 CAS（`casgstatus`/`goready`）+ `selectgo` 先 sellock 再登记；每 case 一个 sudog | 每 hchan 一把 mutex；`gopark`/`goready`；sudog 池 |
| **Boost.Fiber `unbuffered_channel`** | `waiting_producers_`/`waiting_consumers_`（`wait_queue`），但交接主要靠 `slot{value,waker}` 原子指针 | push 把 slot 发布后**自己 suspend 等消费**；pop 取走 slot 后 `waker.wake()` | 无 Go 式 select；用 `wait_queue` + 超时/条件变量组合 | 每端 spinlock + `atomic<slot*>`；context switch |
| **Boost.Fiber `buffered_channel`** | 单 `spinlock` + 两个 `wait_queue` | 环（`pidx/cidx`）+ 满/空 `suspend_and_wait`，被唤醒方自己重试 | 同上 | spinlock 全程；wait_queue 节点在栈/堆 |
| **seastar `channel`** | `std::deque` + `promise<>` 等待者 | 同 shard 无锁（单 reactor），push/pop 直接交接；满时挂 promise | future 组合（`when_all`），无 Go 式 select | 无锁；但每次阻塞创建 promise/future（堆分配） |
| **libco `co_cond_t`** | `stCoCondItem_t` 双向链表 | `co_yield`/`co_resume` 直接切换，单线程无锁 | 无 select | 无锁；链表节点池 |
| **tokio / crossbeam mpsc** | crossbeam 有界数组/链表（原子 head/tail）+ `AtomicWaker`/`Notify` | 跨线程必须原子 CAS；唤醒通过 waker 注册 | 无 Go 式 select（`select!` 编译期展开 + waker） | 原子 RMW、cacheline 抖动、waker 注册 |
| **本方案 `FiberChannel`** | **`Task` 内嵌 `TaskWaitNode{prev,next,user}`（24B/G）**；通道只持有 head/tail；Select 每 case 一个池化节点（冷路径） | **唤醒即交付**：服务方直接把值写进 out / 入环后再 `Wake`；同线程无锁 | 复用 `SelectWaitState::TrySelect/TrySelectPair`（Go `selectdone` 的等价物），Select 零修改 | **零原子/零锁/普通收发零 malloc**；无 sudog 池、无 spinlock |

**结论**：Go 的语义最完整（尤其 select 与 close），Boost/libco 证明了"同线程
直接交接 + 链表等待者"足够；seastar/tokio 的原子只服务于跨线程，我们的前提
下可以整体删除。**唯一必须保留的协议是"单赢家提交"**（Go 用 `selectdone`
CAS，我们用既有 `SelectWaitState::TrySelect/TrySelectPair`）。

## 2. 我们的元信息带来哪些简化

- **`Task::TaskWaitNode` 内嵌（24B/G）→ 普通收发零分配**：阻塞时把当前 G 的
  `TaskWaitNode` 挂到通道链表，`Wake(task)` 直接拿 `Task*` 摘链 + park 唤醒。
  对比 Go：`sudog` 需要 `acquireSudog` 池（全局池 + `sudogcache`）与
  `gopark`/`goready` 的 g 状态机；对比 Boost.Fiber：仍需在每端
  `spinlock` 下维护 `wait_queue`，`push` 还要构造 `slot{value,waker}`。
  我们既没有池分配，也没有锁；
- `Scheduler::current_task()`/`current_task_ptr()` 直接给出当前 G，节点无需
  保存栈上下文；
- `Scheduler::current_scheduler()` 在构造时记录即可，**同线程模型下不需要
  hchan.lock**：环与等待链的每次修改天然是临界区；
- select 的等待状态（`SelectWaitState`）已实现"单赢家 + 结果搬运"，FiberChannel
  只提供 probe/arm/disarm，**select 主循环零修改**；
- 无 work-stealing 迁移：同一 Scheduler 线程内 park/wake 不涉及跨 M 投递，
  因此没有 Go 的 `runnext`/netpoll 交接复杂度。

## 3. 数据结构

```text
Task (328B → 352B)
└─ TaskWaitNode wait_node  {prev, next, user}   // 24B，普通收发零分配挂链

FiberChannel<T, Cap>
├─ Scheduler* owner            // 构造时记录（可空 = 无调度器）
├─ std::thread::id owner_tid   // 构造时记录
├─ bool closed
├─ 环: array<Slot<T>, Cap> + head + tail + count   // Cap==0 时零大小
├─ 等待链: FiberWaiterList senders / receivers     // 只持 TaskWaitNode* head/tail
└─ 节点池: deque<FiberWaiter<T>> + free-list       // 仅 Select 节点（冷路径）
```

`FiberWaiter`（操作上下文：普通收发在栈上，Select 在池中）：

| 字段 | 普通节点 | Select 节点 |
|---|---|---|
| `node` | 指向 `Task::wait_node()` | 指向池内 `node_storage` |
| `kind` | `kSend`/`kRecv` | `kSelectSend`/`kSelectRecv` |
| `task`+`scheduler` | 有（用于 park/wake） | 空（对端 `TrySelect` 唤醒） |
| `out` | 接收者：指向调用方栈变量 | — |
| `value` | 发送者：待发送值 | 发送者：副本 |
| `select_state`+`index` | — | 有 |

**普通节点零分配**：栈上 `FiberWaiter` 只作操作上下文；链表节点是
`Task::wait_node()`，挂在通道链表上的地址始终有效（Task 存活）。
**Select 节点池化**：一次 select 可能有多个 case，一个 `TaskWaitNode` 不够，
所以每 case 从 `deque` 池取一个节点（冷路径）。

### 3.1 为什么不用 SBO 512B 内联 deque

备选方案：`std::deque` 换成"内联 512B 存储 + 溢出到堆"的 SBO 小队列，
试图省掉池的首次分配。

| 对比项 | SBO 512B 内联 deque | `Task::WaitNode` 内嵌（本方案） |
|---|---|---|
| 每通道 `sizeof` | +512B（即使从不阻塞） | +0（无内联缓冲） |
| 每协程 `sizeof` | 0 | **+24B**（328 → 352，10^6 G 约 +24MB） |
| 阻塞时分配 | 首次阻塞后仍在栈/内联区内拷贝/移动 | **永不分配**（节点在 G 里） |
| 多 case Select | 仍需每 case 一个节点（SBO 只能放有限个） | Select 走池，普通收发零分配 |
| 实现复杂度 | SBO 的移动/溢出/异常安全 | 两个指针 + `user`，O(1) 摘链 |

结论：SBO 会把"空通道对象的体积"变成 512B（`FiberChannel` 常被大量创建），
而 `TaskWaitNode` 只按协程数线性增加 24B，且**普通收发路径彻底零分配**。
因此选 `TaskWaitNode` 内嵌。

## 4. 交接协议

### 4.1 不变量（对照 Go 的 hchan 注释）

1. 单线程下，`count > 0` ⇒ receiver 链为空；`count < Cap` ⇒ sender 链为空
   （正常操作路径维持；closed 后例外由 Close 清空）；
2. **等待者被唤醒时数据必须已经交付**：普通接收者的 `out` 已写、普通发送
   者的值已入环、select 节点的 `TrySelect` 已提交。禁止"唤醒后让对方重新
   取环"——那会留下"返回 kOk 但 out 未写"的语义缺口（实现中曾出现，已由
   `CompleteWaitingReceivers` 先写 out 再 Wake 修复，并有回归测试）；
3. select 的一次调用最多一个 case 赢（`TrySelect`/`TrySelectPair` 保证）。

### 4.2 cap0（rendezvous）

- `Send`：有等待接收者 → 直接写 `*out` + `ready=true` + `Wake`；
  否则登记 sender 节点（值入节点）并 `park_wait`；
- `Recv`：有等待发送者 → 移出值 + `ready=true` + `Wake`；
  否则登记 receiver 节点并 park；
- 被唤醒后：`ready` → `kOk`；`closed` → `kClosed`；否则（spurious）取回值
  重试。
- select 收发节点由对端直接 `TrySelect` 完成；cap0 下双方 select 节点用
  `TrySelectPair` 一次性提交，避免"一边赢、一边输"。

### 4.3 capN（环缓冲）

- 快路径：未满入环 / 非空出环，随后服务对端等待链；
- 满/空：登记节点并 park；
- **服务接收者（入环后）**：普通接收者 → `TryDequeue(*out)` 后 `ready` +
  `Wake`；select 接收者 → 复制环头值构造 probe，`TrySelect` 成功后才出环；
- **服务发送者（出环后）**：普通发送者 → 把其值 `Enqueue` 到 tail（FIFO 正确：
  环里剩余值都比它老）后 `ready` + `Wake`；select 发送者 → `TrySelect` 成功
  后才入环；
- 每次只服务一个普通等待者（Go 的 FIFO 唤醒语义），避免惊群。

### 4.4 Close / 析构

- `Close` 幂等；先 `closed=true`，再清 senders（普通节点 `closed=true`+Wake；
  select 发送节点 `TrySelect(kClosed)`），最后清 receivers（select 接收节点先
  尝试从环取剩余值，确实无值才 `kClosed`；普通节点 `closed=true`+Wake）；
- 接收者语义：**先排空缓冲，再看到 `kClosed`**（Go 一致），`kClosed` 时写零；
- 析构 = `Close` + 销毁环内剩余元素。

## 5. Select 集成（不新增 API）

- 复用 `select.hpp` 的 `SelectCase`/`SelectProbe`/`SelectResult`/
  `detail::SelectWaitState`/`SelectLockSet` 与 `Select` 主循环；
- 提供与 `Channel` 同名的方法：`SelectLockKey`/`SelectLock`/`SelectUnlock`
  （同线程下锁为空操作）、`NotifySelectChange`（空）、`ArmSelectRecv/Send`、
  `DisarmSelect` 及 `*Locked` 版本；
- 文件末尾追加 `RecvCase`/`SendCase` 的 `shared_ptr<FiberChannel<T,Cap>>`
  重载，语义与 `channel_data_plane.hpp` 的版本逐条一致（nil→kNil、closed→kClosed、
  不可复制 T→unsupported）；
- **arm_locked 协议**：重验 → 就绪则 `TrySelect` 并直接完成 → 否则登记
  select 节点，`*notify=true`；`disarm_locked` 摘除本 state 的全部节点；
- **wait 语义**：受管 G 中 `Select` 的等待由既有 `ParkingCondition` 完成
  （fiber 感知），FiberChannel 只负责"对端交接时 `TrySelect`"。

## 6. 边界与错误

| 场景 | 行为 |
|---|---|
| `TrySend` 满 / `TryRecv` 空 | `kWouldBlock`（不写 out） |
| 关闭后发送 | `kClosed` |
| 关闭且排空后接收 | `kClosed` + 写零 |
| 非受管 G（无 Scheduler/手工 Fiber）阻塞 | `kUnsupported`（不忙等） |
| 取消/迁移导致 park 中断 | `kUnsupported` |
| 跨线程误用 | release：**不检查**（契约由构造绑定保证）；debug 宏：诊断 + abort |
| nil channel 的 Select case | `kNil` |
| 析构时仍有元素 | 全部析构（不泄漏） |

## 7. 与 `Channel<T, Cap>` 的差异

- 无原子、无锁、无 futex；不提供 `FastSpscChannel` 等价物；
- 不能跨线程/跨 Scheduler 使用（构造绑定）；
- `Len`/`IsClosed` 为非原子读取（调用方须同线程）；
- `FastStatus` 复用（签名风格与 `Channel` 一致）；
- Select 的等待节点没有自己的 park 线程，交接由对端在同一线程内完成。

## 8. 热路径校验策略

- 构造时记录 `Scheduler*` 与 `std::thread::id`（一次）；
- release 编译：`TrySend/TrySend/Recv/Select 协议`路径 **零校验**；
- 可选 `GO2CPP_FIBER_CHANNEL_CHECK=1`（或 `GO2CPP_DEBUG`）时，在入口比对
  线程/Scheduler，不一致则 `std::abort()`；
- 测试 target 单独定义该宏以覆盖跨线程 abort；bench/生产不定义。

## 9. 实测性能（Release，`-O3 -DNDEBUG`）

口径：`taskset -c 10,11`、每轮 20 万条、每窗口 5 轮取中位/min；下表是两个
独立窗口（同窗口与 `Channel` 基线对照）。

| 项 | 本实现（中位/最小，ns/op） | 同窗口基线 | 结论 |
|---|---|---|---|
| `FiberChannel<T,0>` Fiber 1P1C | **119.24 / 116.68**；**118.10 / 116.74** | `fiber-fast-cap0` 146.51 / 145.99；148.46 / 144.84 | 低约 19–20%，<140 目标达成 |
| `FiberChannel<T,64>` Fiber 1P1C | **9.22 / 8.38**；**8.77 / 8.56** | `fiber-fast-cap64` 10.50 / 10.19；10.71 / 10.49 | 低约 12–18%，低于 10.3 ns |
| 单线程 Try 快路径（cap1024） | **4.17 / 4.10**；**4.15 / 4.09** | `fast-try-1T` 4.50 / 4.50；4.64 / 4.63 | 低约 7–10%，符合 2–5 ns 预期 |
| 每次 park 的堆分配 | **0 次** | Go `sudog` 池 / Boost 队列 | `Task::WaitNode` 内嵌 |

cap0 的剩余成本主要是每消息两次 Fiber 切换（约 100 ns 量级，与 `Channel`
共用同一调度路径）加一次 `current_task()` 的 shared_ptr 引用计数；未达到
80–110 ns 预估的原因即在此（切换本身占主导，`Channel` 的 146 ns 里也只有
约 25 ns 是原子/锁/futex）。cap64 的 8.8 ns 已低于 10.3 ns 对照。

### 9.1 独立 bench：`go2cpp_fiber_channel_bench`（2026-11-27 新增）

`tests/concurrency/bench_fiber_channel.cpp` → `go2cpp_fiber_channel_bench`
（`cmake/Go2CppTests.cmake:1771`，**不注册 ctest**）：

```bash
ninja -C .build-fcbench go2cpp_fiber_channel_bench -j4
taskset -c 2 ./.build-fcbench/go2cpp_fiber_channel_bench 200000 5
```

空载 5 轮（2026-11-27）：`fiber-fc-cap0` **107.97 ns**（CV 1.2%）、`fiber-fc-cap64` **8.89 ns**
（CV 10.6%）、`fc-try-1T` **3.66 ns**，`bad=0`；与同窗口 `go2cpp_channel_data_plane_bench` 的
`fiber-fc-*` 行一致（108.73 / 8.82）。

## 10. 风险与边界

1. `Task` 体积 328 → 352（+24B，+7.3%）：10^6 G 约 +24MB，可接受；
2. 普通收发依赖"同一 G 同时只挂一条链表"；Select 多 case 用池化节点；
3. Select 的 arm 路径只在"probe 未就绪"时触发；受管 G 中 `Select` 会 park
   当前 fiber（既有行为），对端 `TrySelect` 唤醒——已以集成测试覆盖；
4. `m_waiter_pool` 的 `deque` 上限等于并发 Select 等待者数量，长期运行稳定。

## 11. 实现对照（落地记录）

| 设计点 | 实现 | 状态 |
|---|---|---|
| 继承 `ChannelBase`、零虚函数、EBO | `class FiberChannel final : public ChannelBase<...>` | 已落地 |
| **`Task::WaitNode` 内嵌（零分配）** | `TaskWaitNode{prev,next,user}` 24B；普通收发链表节点直接复用 | 已落地（`sizeof(Task)` 328→352） |
| 环 + 两条侵入式等待链 | `FiberWaiterList` 只持 `TaskWaitNode* head/tail` | 已落地 |
| 普通节点零分配、Select 节点池化 | 栈 `FiberWaiter` + `Task::wait_node()`；Select 用 `deque` | 已落地 |
| cap0 直接交接 | `TryHandoffSend/TryHandoffRecv` | 已落地 |
| capN 快路径 + 满/空 park | `Enqueue/TryDequeue` + `CompleteWaiting*` | 已落地 |
| **唤醒即交付** | `CompleteWaitingReceivers` 先从环 `TryDequeue` 写 out 再 Wake | 已修复；回归 `TestCap64WakeDeliversOut` |
| Select 复用（同一 `SelectCase`/`Select`） | 文件末尾 `RecvCase`/`SendCase` 重载 + `Arm*/Disarm*` | 已落地 |
| 热路径零校验 | `GO2CPP_FIBER_CHANNEL_CHECK` 默认 0，仅测试 target 定义 | 已落地（release 无 `CheckOwner` 调用） |
| release park 用当前 Scheduler | `ParkWaiter` 用当前 Scheduler，不读 `m_owner_*` | 已落地（`main` 预构造后可在 G 内 park） |
| 跨线程诊断 | 宏开启时 `ReportMisuse()` 打印 + abort | 已落地（release 不检查，符合 §8） |

