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

**结论**：Go 的语义最完整（尤其 select 与 close），Boost/libco 证明了"同线程
直接交接 + 链表等待者"足够；seastar/tokio 的原子只服务于跨线程，我们的前提
下可以整体删除。**唯一必须保留的协议是"单赢家提交"**（Go 用 `selectdone`
CAS，我们用既有 `SelectWaitState::TrySelect/TrySelectPair`）。

## 2. 我们的元信息带来哪些简化

- `Scheduler::current_task()`/`current_task_ptr()` 直接给出当前 G；等待节点
  只需存 `std::shared_ptr<Task>`，`Wake(task)` 直接入队，**无需 Go 的
  "g 状态 + 栈扫描"与 sudog 池**；
- `Scheduler::current_scheduler()` 在构造时记录即可，**同线程模型下不需要
  hchan.lock**：环与等待链的每次修改天然是临界区；
- `Task`/`Fiber` 已绑定栈与执行权，节点**不需要保存栈上下文**；
- select 的等待状态（`SelectWaitState`）已实现"单赢家 + 结果搬运"，FiberChannel
  只提供 probe/arm/disarm，**select 主循环零修改**；
- 无 work-stealing 迁移：同一 Scheduler 线程内 park/wake 不涉及跨 M 投递，
  因此没有 Go 的 `runnext`/netpoll 交接复杂度。

## 3. 数据结构

```text
FiberChannel<T, Cap>
├─ Scheduler* owner            // 构造时记录（可空 = 无调度器）
├─ std::thread::id owner_tid   // 构造时记录
├─ bool closed
├─ 环: array<Slot<T>, Cap> + head + tail + count   // Cap==0 时零大小
├─ 等待链: FiberWaiterList senders / receivers     // 侵入式 prev/next
└─ 节点池: deque<FiberWaiter<T>> + free-list       // 地址稳定，无 malloc/次
```

`FiberWaiter`（普通与 select 节点同构）：

| 字段 | 普通节点 | Select 节点 |
|---|---|---|
| `kind` | `kSend`/`kRecv` | `kSelectSend`/`kSelectRecv` |
| `task`+`scheduler` | 有（用于 park/wake） | 空（对端 `TrySelect` 唤醒） |
| `out` | 接收者：指向调用方栈变量 | — |
| `value` | 发送者：待发送值 | 发送者：副本 |
| `select_state`+`index` | — | 有 |

**为什么节点池化**：普通节点若放栈上，异常路径会让栈地址留在通道链表里
（悬空风险，编译器 `-Wdangling-pointer` 也会告警）；`deque` 地址稳定，池化
后 `Acquire/Release` 只是指针操作，比 malloc 快且无悬空。

## 4. 交接协议

### 4.1 不变量（对照 Go 的 hchan 注释）

1. 单线程下，`count > 0` ⇒ receiver 链为空；`count < Cap` ⇒ sender 链为空
   （正常操作路径维持；closed 后例外由 Close 清空）；
2. **等待者被唤醒时数据必须已经交付**：普通接收者的 `out` 已写、普通发送
   者的值已入环、select 节点的 `TrySelect` 已提交。禁止"唤醒后让对方重新
   取环"——那会留下"返回 kOk 但 out 未写"的语义缺口（当前实现的 bug 即此）；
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
  重载，语义与 `fast_channel.hpp` 的版本逐条一致（nil→kNil、closed→kClosed、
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

## 9. 预期性能与依据

| 项 | 预期 | 依据 |
|---|---|---|
| cap0 Fiber 1P1C | **80–110 ns/op**（目标 <140） | `Channel` 的 140 ns 含 per-op 原子/锁/futex 唤醒与节点池原子；本实现只剩 park/wake 两次 fiber 切换（约 60–80 ns）+ 链表 O(1) + 值移动 |
| cap64 快路径 | **2–5 ns/op** | 纯 `head/tail` 自增与一次分支；无 `atomic seq`/CAS（`Channel` 单线程 Try 约 10.3 ns） |
| cap64 满/空 park | 与 cap0 同量级 | 等待链操作无锁，唤醒即交付 |
| 每次 park 分配 | 0 次 malloc | 节点池 `deque` 复用 |

口径：Release（`-O3 -DNDEBUG`）、`taskset -c 2,3`、每轮 20 万条、5 轮取中位
与 min，同窗口与 `fiber-fast-cap0` 对照。

## 10. 待确认与风险

1. **当前实现需修**：capN 服务普通接收者时只 `ready`+`Wake`，未写 `out`
   （Cap64 测试出现"值 -1/整体偏移 1"）；按 §4.3 改为"服务方直接 `TryDequeue`
   写入 out"；
2. **热路径零校验**：移除 `CheckOwner()` 调用，改为构造记录 + 可选 debug 宏；
3. Select 的 arm 路径只在"probe 未就绪"时触发；受管 G 中 `Select` 会 park
   当前 fiber（既有行为），对端 `TrySelect` 唤醒——需以集成测试覆盖；
4. `m_waiter_pool` 的 `deque` 增长上限等于并发等待者数量，长期运行稳定。

## 11. 实现对照（落地记录）

| 设计点 | 实现 | 状态 |
|---|---|---|
| 继承 `ChannelBase`、零虚函数、EBO | `class FiberChannel final : public ChannelBase<...>` | 已落地 |
| 环 + 两条侵入式等待链 + 稳定节点池 | §3 | 已落地（`m_waiter_pool` + free-list） |
| cap0 直接交接 | `TryHandoffSend/TryHandoffRecv` | 已落地 |
| capN 快路径 + 满/空 park | `Enqueue/TryDequeue` + `CompleteWaiting*` | 已落地 |
| **唤醒即交付** | `CompleteWaitingReceivers` 先从环 `TryDequeue` 写 out 再 Wake | 已修复；回归 `TestCap64WakeDeliversOut` |
| Select 复用（同一 `SelectCase`/`Select`） | 文件末尾 `RecvCase`/`SendCase` 重载 + `Arm*/Disarm*` | 已落地 |
| 热路径零校验 | `GO2CPP_FIBER_CHANNEL_CHECK` 默认 0，仅测试 target 定义 | 已落地（release 无 `CheckOwner` 调用） |
| release park 用当前 Scheduler | `CanPark/ParkWaiter` 不再读 `m_owner_*` | 已落地（`main` 预构造后可在 G 内 park） |
| 跨线程诊断 | 宏开启时 `ReportMisuse()` 打印 + abort | 已落地（release 不检查，符合 §8） |
| 偏差：普通节点也池化 | 避免 `-Wdangling-pointer` 与异常路径悬空 | 有意偏差（比栈节点更安全） |

