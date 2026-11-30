# fiber TLS 方案 B 详细设计（T3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 日期：2026-11-23 ｜ 分支 `feat/isolated` ｜ HEAD `3ce9410`（`git log -1` 复核；父提交 `f37fd2ec` 即回滚 C 后的 HEAD，开工时复核为此值）｜ 工作树 43 项（42 项他人改动 + 本报告未跟踪文件），**未提交、未触碰他人改动**。
- 方式：只读侦察 `src/concurrency/{fiber,scheduler,channel,parking_condition,sync}.cpp`、`include/go2cpp/concurrency/{fast_channel,channel}.hpp`、`scheduler/scheduler.hpp`、`fiber.hpp`、`context_backend_win32.cpp`；**未构建、未改源码**。输入：`fiber-tls-design.md`（三方案）、`fiber-tls-mingw-result.md`（C：cap0 3.12×→3.47×，净回归 +10.6%，exe 仍有 128 个 emutls 调用点）。
- 目标：MinGW 热路径 **0 次 C++ TLS/emutls**（仅保留 Win32 后端 2 次 `TlsGetValue`/往返），cap0 3.11× → **≤1.5×**；公开 API 不变。

## 1. B 的核心设计：显式上下文，`t_current` 归零

C 的失败给 B 三条硬约束：① 不新增/不导出任何 TLS 符号（C 的 `ThreadContext()` 在 MinGW 仍走 `__emutls_get_address` + guard + call）；② exe 侧模板（`fast_channel.hpp`）每次 park 只能查 1 次上下文；③ 身份只在 worker 边界取一次，沿调用链显式传递。

**三个载体**
1. **`WorkerContext`**（`worker_loop` 栈上，每 worker 一份）：`Scheduler* scheduler; Fiber* current; MId machine; PId processor; Task* task; std::size_t thread_hash; int* errno_slot;`。`Task::run(WorkerContext&)` 传入，park/resume/wake 全链路使用。
2. **`Task::m_fiber_ptr`**（`scheduler.hpp:835`）：`task → Fiber*` 映射，`park_wait` 用 acquire 读取，零 TLS、零原子增量；即设计文档方案 B 的既有资产。
3. **显式 from/to**：`JumpContextFast(target, data)`（`fiber.cpp:284`）增加 `Fiber* from, Fiber* to`；`resume_fast/resume_slow` 的 `original_caller` 已是 from、`this` 已是 to（`fiber.cpp:2369-2392/2396-2463`），`switch_to_fiber` 不再写全局 `s_current_fiber`。

**澄清（真树事实）**：`MakeContext`（`fiber.cpp:2732`）只在 fiber 创建时执行（冷），不是切换点；`::SwitchToFiber` 是 Win32 后端内部 API（`context_backend_win32.cpp:252`），无 from/to 参数；项目真正承载 from/to 的是 `switch_to_fiber` + `JumpContextFast`。B 只改后者，不动 `detail::JumpContext`/`MakeContext` 公共 detail 签名。

**一次 park/wake 往返的 TLS 归零表**（原 ~33 次/往返）

| 阶段 | 原 TLS（file:line） | 新载体 |
|---|---|---|
| park 入口校验 | `current_scheduler()`+`current_task_ptr()`（`scheduler.cpp:4608-4609`，2 次） | `task->m_fiber_ptr` + `task->owned_by()`；debug 断言 `Fiber::Current()==f`（NDEBUG 消除） |
| park 挂起 | `s_current_fiber`（`fiber.cpp:3038`）+ `t_errno_slot`（`2643`），2 次 | `Fiber::SuspendForScheduler(Fiber* current, reason)`；errno 批 3 移 `WorkerContext` |
| 切回/恢复 | `s_current_fiber` 写 4 处（`2515/2533/2563/2589`）+ growable 读 2 写 4（`2372/2402/2541/2555/2683/2705`） | `worker->current`；MinGW 用 `#if defined(GO2CPP_FIBER_GROWABLE_STACK)` 编译剔除（Windows 不启用，`fiber.cpp:41`）；Linux 保留（SIGSEGV handler `1453` 必须读） |
| 恢复 | `t_thread_hash`（`2517`）+ `s_main_execution.machine_id`（`2510/2276`），3 次 | `worker->thread_hash`（worker 启动算一次）/ `worker->machine_id`（binding 参数） |
| 恢复 | `resume_from_scheduler` 读 `s_current_fiber`（`2260/2295`，2 次） | 参数 `Fiber* caller = worker->current` |
| 唤醒 | `t_machine_id`/`t_processor_id`（`scheduler.cpp:5201-5202`，2 次） | `WakeSource{this, machine, processor}` 参数；未知时用 `task->last_machine_id()`（5202 已有） |
| 每轮 | `t_task_raw`（`6283/6346` 写，`4609/1457` 读，共 4 次）+ `t_scheduler`/`t_in_idle_poll`（`229/338`） | 删除 `t_task_raw`；`WorkerContext::{task,scheduler,in_idle_poll}` 替代 |
| 后端 | `TlsGetValue`（`context_backend_win32.cpp:70`，`JumpContext` 2 次/往返） | **保留**：Win32 TLS 非 emutls，~2ns/次 |

净效果（cap0，每 message 2 个 park 往返）：~60 次 emutls → **0 次 C++ TLS**；705.6ns → ~260ns ≈ 1.15×（MSVC 223ns），留 0.35× 余量。

## 2. 逐文件改造清单（原 TLS 读取 → 新显式参数）

### 2.1 `src/concurrency/fiber.cpp`（~120 行）
| 原（file:line） | 新 |
|---|---|
| `236` 定义 `thread_local Fiber* s_current_fiber`；`251` `FiberTlsRestore::~` 写 | 保留定义（公开 API 兼容）；有 worker 时写 `w->current = previous`，热路径不再读写 |
| `2243/2249` `resume()` 读 `s_current_fiber`；`2260/2295` `resume_from_scheduler` 读；`2276` `s_main_execution.machine_id`；`2349` `bind_caller` 回退 binding | 公开 `resume()` 保留 1 次（冷）；`resume_from_scheduler(Fiber* caller, const FiberExecutionBinding&)`，binding 来自 `WorkerContext` |
| `2372/2402` growable 快照；`2390/2398/2401/2415/2422/2427/2436/2461/2491/2533/2563/2589` `s_current_fiber` | `worker->growable`（MinGW 恒 nullptr）；`worker->current`；无 worker 分支保留 TLS |
| `2500-2593` `switch_to_fiber`：`2510` machine、`2514` errno、`2515/2563/2589` current、`2517` hash、`2541/2555` growable、`2553` JumpContextFast | 新增 `Fiber* from, Fiber* to, WorkerContext* w`；machine/hash 取 w；errno 批 3；growable 编译剔除；`JumpContextFast(from,to,w)` |
| `2643/2683/2684` `suspend()`；`2140-2181` `entry()` 收尾（`2180/2181`） | `load_errno()` 批 3；growable 剔除；`JumpContextFast` 带 from/to |
| `284` `JumpContextFast(target,data)` | `(target, data, Fiber* from, Fiber* to, WorkerContext*)`；更新 `w->current` |
| `3030-3043` `Suspend/SuspendForScheduler/Current`；`3075-3077` `BindCurrentExecution`；`3136/3152/3161` `LockToCurrentM` 等 | 新增 `static bool SuspendForScheduler(Fiber* current, reason)`，旧无参重载转调 `Current()`（公开 API 保留，标 deprecated）；`Current()`/`BindCurrentExecution`/锁绑定 API 不变（冷） |

### 2.2 `src/concurrency/scheduler.cpp`（~140 行）
| 原（file:line） | 新 |
|---|---|
| `229/264/265/266/338` 五个 TLS 定义；`5711-5730 worker_loop` 绑定（`5716-5719`） | 定义保留供 `current_*` 公开 API；`WorkerContext w{this, nullptr, machine->id, machine->processor, nullptr, hash, &errno}` 为唯一真源 |
| `4605-4643 park_wait`（`4608-4609` 校验、`4635` Suspend） | `Fiber* f = task->m_fiber_ptr.load(acquire)`；校验 `f && task->owned_by(...) && task->StateValue()==kRunning`（debug 加 `Fiber::Current()==f`）；`Fiber::SuspendForScheduler(f, Park)` |
| `4651-4672 park_wait_for_cleanup`（`4652-4653/4665`）、`4674-4709 park_io`（`4677-4678/4701`）、`4738-4778 park_with_reason`（`4747-4748/4770`）、`4563-4583 yield`（`4564-4565/4573`） | 同 park_wait 改造（Yield 用 Yield reason） |
| `5167-5230 wake_or_cancel`（`5201-5202`） | `wake_or_cancel(task, const WakeSource&)`；无 source 用 `task->last_machine_id()/last_processor_id()` |
| `6281-6290/6344-6350`（`t_task/t_task_raw/t_machine_id/t_processor_id`）、`6295` `run()` | `w.task/w.machine/w.processor`；事件字段同步；`task->run(w)` |
| `6755-6760` 退出清理；`1740-1939 Task::run()` | 清 `WorkerContext` + 保留 TLS 清理；`Task::run(WorkerContext& w)`，`1826-1834/1843-1851/1860-1887` 用 w，`1854 fiber->resume_from_scheduler(w.current, binding)` |

### 2.3 `include/go2cpp/concurrency/fast_channel.hpp`（~20 行）
- `303-390 Send/Recv`、`984-1175 ParkAsSender/ParkAsReceiver`：`CanSpinWait()`（`314/364`）与 `ChannelBindManaged`（`320/370/1019/1118`）各自读 TLS；改为入口一次 `detail::QueryExecution()`（返回 `{Scheduler*, shared_ptr<Task>}`），把结果传给 `ChannelBindManaged(node, scheduler, task)` 与 `FastWaitNode(node, fiber)`；`197-226 FastWaitNode` 新增可选 `Fiber* self = nullptr`，`ChannelParkOnce(node)` 内用 `node->task->m_fiber_ptr` 兜底。不新增模板参数、不改公开 API。

### 2.4 `include/go2cpp/concurrency/channel.hpp` + `src/concurrency/channel.cpp`（~40 行）
| 原 | 新 |
|---|---|
| `channel.cpp:153-160 CanSpinWait()`（2 次 TLS）、`410-420 ChannelBindManaged`（2 次 TLS） | `ChannelBindManaged(node, Scheduler*, shared_ptr<Task>)`（调用点 6：`fast_channel.hpp:320/370/1019/1118`、`channel.hpp:3186/3567`）；新增 `QueryExecution()` 一次快照，`CanSpinWait` 保留作门禁 |
| `channel.cpp:422-450 ChannelParkOnce`（`436` park_wait、`442-445` 复核） | `park_wait(task)` 签名不变；复核改 `task->m_fiber_ptr` 非空 + `task->owned_by`（debug 保留 `Fiber::Current()`） |
| `channel.hpp:3136-3190/3519-3567 SendUntil/RecvUntil`；`channel.cpp:159 Fiber::Current()` | 前者让 `CanSpinWait` 与 `ChannelBindManaged` 共用一次查询（兑现 `3138-3140` 注释承诺）；后者保留（非受管/手写 Fiber 分流，冷） |

### 2.5 `src/concurrency/parking_condition.cpp`（~30 行）
| 原 | 新 |
|---|---|
| `748 scheduler->park_wait(task)`；`755-756 current_scheduler()/current_task()` 复核 | 签名不变，内部取 fiber；`task/scheduler` 已是局部（`726-727`）；复核改 `m_scheduler->owns(*task)` + `task->m_fiber_ptr` 非空（debug `Fiber::Current()==fiber`） |
| `894 wake_or_cancel(m_task)` | 传 `WakeSource{m_scheduler, m_machine, m_processor}`；无则 `task->last_*` 兜底 |
| `1009/1015/1233/1235 Fiber::Current()` | 保留（冷路径分流） |

- **补充 `sync.cpp`（任务书未列，2 个调用点）**：`203 park_wait(task)`、`207-209` 复核、`251 park_wait_for_cleanup(task)` 同 §2.2 等价断言替换。

## 3. 签名变更影响面（6 个核心 + 调用点统计）

| # | 函数（file:line） | 新签名 | 调用点（grep） |
|---|---|---|---|
| 1 | `Fiber::SuspendForScheduler(SuspendReason)`（`fiber.cpp:3037`；声明 `fiber.hpp:406`） | `(Fiber* current, SuspendReason)` | **5**：`scheduler.cpp:4573/4635/4665/4701/4770` |
| 2 | `Fiber::Impl::resume_from_scheduler()`（`fiber.cpp:2255`；公开包装 `3011`） | `(Fiber* caller, const FiberExecutionBinding&)` | **1**：`scheduler.cpp:1854`（+ 内部 2） |
| 3 | `Task::run()`（`scheduler.cpp:1740`；声明 `scheduler.hpp:792`） | `(WorkerContext&)` | **1**：`scheduler.cpp:6295` |
| 4 | `Scheduler::wake_or_cancel(task)`（`scheduler.cpp:5167`；声明 `scheduler.hpp:1207`） | `(task, const WakeSource&)` | **4**：`channel.cpp:460`、`parking_condition.cpp:894`、`scheduler.cpp:4785`、`scheduler.hpp:1254`（`WakeOrCancel` 内联） |
| 5 | `detail::JumpContextFast(target,data)`（`fiber.cpp:284`） | `(target, data, Fiber* from, Fiber* to, WorkerContext*)` | **4**：`fiber.cpp:2181/2553/2684` + 定义 |
| 6 | `detail::ChannelBindManaged(WaitNodeBase*)`（`channel.cpp:410`；声明 `channel.hpp:1321`） | `(node, Scheduler*, shared_ptr<Task>)` | **6**：`fast_channel.hpp:320/370/1019/1118`、`channel.hpp:3186/3567` |
| 附 | `park_wait/park_io/park_wait_for_cleanup/park_with_reason/yield` 与 `Fiber::Current()/Suspend()/BindCurrentExecution()` | **签名/公开 API 不变**（fiber 从 task 取） | park 系列 3/1/1/1/1 个外部调用点；`Current()` 15 处、`Suspend()` 2 处 |

grep 口径 `grep -rn --include='*.cpp' --include='*.hpp' <sym> src include`：`SuspendForScheduler` 8 次出现、`park_wait` 5、`wake_or_cancel` 6、`JumpContextFast` 5、`ChannelBindManaged` 8（含声明/定义/注释）。

## 4. 迁移步骤（3 批，可独立构建/回滚）

1. **批 1 切 `t_current`（最热，~70% 收益）**：改 §3 的 #1/#2/#5 + `switch_to_fiber`/`resume_fast`/`resume_slow`/`entry`；`park_wait` 从 `task->m_fiber_ptr` 取 fiber；MinGW 编译剔除 growable TLS。构建单 target → `ctest -R 'fiber|concurrency'` → **Windows cap0 n=5 同窗口 A/B**（门槛 ≤2.0×；>2.0× 停损，转查 channel/调度）。
2. **批 2 切 `t_scheduler/t_task_raw/t_machine_id/t_processor_id`（每往返 ~14 次）**：`WorkerContext` + `Task::run(w)` + `wake_or_cancel(WakeSource)` + channel/parking 复核替换。验证 ctest + cap0 ≤1.5×、cap64 ≤1.5× + `fiber_switch_stress`/`fiber_asan_random` 冒烟。
3. **批 3 清冷路径（`t_errno_slot/t_in_idle_poll/s_main_execution` 热读）**：errno slot 移入 `WorkerContext`；`t_in_idle_poll` 移入；`s_main_execution` 仅保留 main fiber/公开 API。可保留 TLS 项：`Fiber::Current()`（公开 API）、Win32 后端 `TlsGetValue`、Linux growable handler 的 `t_current_growable_stack`。每批一个独立 commit（指名文件，不用 `git add -A`；他人 42 项改动不入库）。

## 5. 风险与回滚

| 风险 | 概率/影响 | 缓解 |
|---|---|---|
| 行为不变性：from/to 传错 → 父链绑定/传播位错乱 | 中/高 | 批内先加 debug 断言 `Fiber::Current()==expected`（NDEBUG 消除）；保留 `fiber.cpp:2557/2685` 的 NO-OP 检测；全量 ctest + 切换压力 |
| 兼容性：双 DSO TLS 不可见（C 死因）/ 公开 API 变更 | 低 | **B 不新增、不导出任何 TLS 符号**，天然规避；`Fiber::Current/Suspend/BindCurrentExecution`、`Scheduler::current_*/park_wait/wake` 全保留，只改内部实现/新增重载 |
| Windows native fiber 不能跨线程 `SwitchToFiber` | 低 | 不改 `resume_from_scheduler` 的 pinned_machine 逻辑；`m_context_thread_hash` 校验保留 |
| release 下 park_wait 身份校验弱化（误线程调用） | 低/高 | `task->m_fiber_ptr` + `owned_by` + `kRunning` 断言；debug 保留 TLS 等价校验；park_* 仅 Scheduler 内部使用 |
| 漏改一处 → 回退 TLS | 中/低 | 批 1 后 `objdump -t src/concurrency/*.o \| grep __emutls` 应为 0；exe 剩余调用点 <10 |

回滚：3 个独立 commit（单条 revert 即可）；批 1 内置 `GO2CPP_FIBER_EXPLICIT_CTX` 编译开关（默认 1，0 走旧 TLS），批 2 完成后删除开关。

## 6. 工作量与验收

| 文件 | 估算 |
|---|---|
| `fiber.cpp` / `scheduler.cpp` | ~120 行 / ~140 行 |
| `channel.cpp`+`channel.hpp` / `parking_condition.cpp`+`sync.cpp` / `fast_channel.hpp`+头声明 | ~40 / ~30 / ~20 行 |
| **合计** | **~350 行 / 3–4 天**（含批 1/2 各 1 次 n=5 复测 0.5 天） |

验收（代码基线 `f37fd2ec`，文档基线 `3ce9410`；MinGW 13 Release，绑 SMT 对 [30,31]，CPU<25%，median+CV）：
1. **性能**：`tests/bench/run_win_bench.py --rounds 5 --benches fast`；**cap0 ≤1.5×**（当前 3.11–3.12×；C 后 3.47×），cap64 ≤1.5×（当前 2.15–2.17×）。
2. **功能**：`ctest -R 'fiber|concurrency' --output-on-failure` 100% passed（C 基线 11/11）；`go2cpp_fast_channel_test`、`go2cpp_park_wake_pair`、`go2cpp_fiber_select_test`、`go2cpp_fiber_cross_platform`、`fiber_switch_stress`、`fiber_asan_random` 全过。
3. **变异红绿**：`task->m_fiber_ptr.load()` 改为返回 `nullptr` → park 断言/崩溃（红）；还原 → 全绿；记录命令与输出。
4. **TLS 清零硬证据**：`objdump -t`/`nm` 查 `fiber.cpp.o`/`scheduler.cpp.o` 的 `__emutls_v.*` 引用为 0；exe 侧 emutls 调用点从 128 降至 <10（仅后端常量）。
5. **停损**：批 1 后 cap0 >2.0× → 停止批 2，转查 channel/调度逻辑（与设计文档 §4.5 一致）。
