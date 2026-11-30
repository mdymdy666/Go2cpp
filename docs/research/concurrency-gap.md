# concurrency 差距矩阵（代码核对版，2026-11-29，HEAD 9e328d7）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 方法：只读 `src/concurrency/**`、`include/go2cpp/concurrency/**`、`tests/concurrency/**`，
> 逐机制定位 `file:line`；不采信旧报告结论。工作量 S≤0.5 天 / M 0.5–2 天 / L>2 天。

## 1. 机制 × 现状 × 差距 × 最小实现

| # | 机制 | 现状（file:line） | 差距 | 最小实现 | 量 |
|---|---|---|---|---|---|
| M1 | 数据面 MPMC 环 | `fast_channel.hpp:2047-2061` Vyukov 环（enqueue/dequeue 独立 cacheline，slot.seq） | 只能逐条 `TrySend/TryRecv`，每元素一次 CAS | 环上批量 CAS：一次占 n 槽、一次唤醒 | S |
| M2 | SPSC 无锁环 | `fast_channel.hpp:257-430` `FastSpscChannel`，逻辑计数 + 单侧写 | 无批量 API，上层要自己循环 | `TrySendBatch/TryRecvBatch` 循环 Push/Pop + 批末唤醒 | S |
| M3 | 旧门面批量 | `context_channel.hpp:1086`、`:1130` 已有一批一锁 | 仅旧 `ContextChannel`；新数据面无；要求可复制/可移动赋值 | 复用 M1/M2；旧门面不动 | — |
| M4 | select 随机轮询 | `channel.cpp:528` `NextSelectOffset` 线程本地随机；`channel.cpp:640+` closed 延迟返回（D1 有值优先） | 无（已对齐 Go pollorder 意图） | 不实现 | — |
| M5 | select 调用开销 | `select.hpp:693` `SelectCase` 用 4 个 `std::function`；`channel.cpp:524` 每次构造 `vector` | 每次 select 堆分配 + 多次间接调用；Go 用栈数组 | 小对象内联（≤8 case）+ 函数指针化 | M |
| M6 | 调度器 runnext | `scheduler.cpp:605-660` `RunNextSlot`；`:2842` 优先取 | 无 | 不实现 | — |
| M7 | 工作窃取 | `scheduler.cpp:567` `steal(out,max)`；`:6085-6148` 照抄 Go runqgrab 偷一半 + CAS | 无 | 不实现 | — |
| M8 | fiber 栈池 | `fiber.cpp:359` `StackCache`、`:371` 全局兜底、`:377` 线程本地 | 无 | 不实现 | — |
| M9 | 上下文切换 | `context_x64.S` / `ctx_switch_win64.asm`；`fiber.cpp` 自研 | 无 | 不实现 | — |
| M10 | Future 组合子 | `future.hpp:118 Future`、`:989 Promise`；`grep WhenAll/collectAll` 0 命中 | 无批量汇聚，用户手写循环 | `WhenAll(vector<Future<T>>)` 保序 + 一次唤醒 | M |
| M11 | 批量观测 | `scheduler.hpp:415` metrics 有 local/steal；channel 无 batch 计数 | 无法证明批量收益 | 批 API 返回实际条数即可，不加全局计数器 | — |
| M12 | 18 类/指令/变异证据 | `concurrency.md:50` 仅 1 行依赖；`:670` 自认未变异；无 checks/1e6/10 万 | 三件套证据缺口（非代码） | 本轮补 objdump/L2/变异/比值 | M |

## 2. 二次滚动（对照代码复核，修正任务书/盘点的误判）

| 任务书/盘点假设 | 代码事实 | 判定 |
|---|---|---|
| 「fiber 池缺失」 | `fiber.cpp:359-377` 线程本地 StackCache + 全局有界池已存在 | **误判，不补** |
| 「无锁队列缺失」 | `fast_channel.hpp:2047` Vyukov MPMC + `:257` SPSC 均已在 | **误判，不补** |
| 「select 未随机、会饿死低下标」 | `channel.cpp:528` 线程本地随机起点；`:640+` 已做 closed 延迟 | **误判，不补** |
| 「调度器偷取是逐任务」 | `scheduler.cpp:6085` 偷一半 + CAS，注释明写照抄 runqgrab | **误判，不补** |
| 「channel 批量已有，不算缺口」 | 仅旧 `ContextChannel` 有；新数据面 `Channel<T,Cap>`/SPSC 无 | **真缺口 M1/M2** |
| 「Future 只需修 bug」 | 无 `WhenAll/WhenAny/collectAll`，与 folly 差距明确 | **真缺口 M10** |
| 「依赖方向只有 1 行」 | `cmake/Go2CppModules.cmake:587-594` 实际 6 库 DAG 无环 | 报告文字缺口，非代码 |

## 3. 本轮实施选择与理由

- **做 M1+M2**：唯一「架构级、可量化、低风险」缺口；批量把每元素一次
  `CAS` 摊到每批一次，且必须保持 FIFO、关闭排空、等待者优先、唤醒一次。
- **不做 M5/M10**：M5 要改 `SelectCase` 公共布局（多 agent 共享树，
  旧库+新头会 ABI 崩溃，`channel.cpp:655` 注释有实测记录）；M10 是 M 级
  新 API，时间预算内无法同时给 L2/变异/比值证据。
- **不碰 M4/M6-M9**：已实现且已有测试，重写只增加回归面。

## 4. 验收映射（本轮）

| 缺口 | 验收 |
|---|---|
| M1 | `test_fast_channel.cpp` 追加批量用例（FIFO/部分批/关闭排空/等待者回退/多线程）全绿 |
| M2 | 同上 SPSC 用例；1e6 条批量收发 bench |
| M12 | `objdump -d` 指令数、L2 1e6、L6 变异红→绿、vs Go channel 比值 |
