# 核心组模块审计 v2（T3 · 8 节标准）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **真树** `/UserData/CodexWorkSpace/Go2cpp`（WSL2，**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）。
> **分支** `feat/isolated`｜**HEAD** `5270313`（审计起点；本轮 P2 修复未提交，见 §8.2）。
> **日期** 2026-11-26 15:00–15:40。
> **范围** `src/concurrency/`（15 个 .cpp，22,284 行）、`include/go2cpp/concurrency/**`（17,121 行，含
> `scheduler/scheduler.hpp` 真身）、`tests/concurrency/`（101 文件，53,637 行）；KInline 容器归数据组。
> **方法** 只读审计 + 现场复跑（ctest 子集 43/43、ASan channel 子集、`go2cpp_fast_channel_bench` n=5）+ 修 P2。
> **纪律** 未跑全量 ctest；未提交；工作树仅本章 P2 修复 + 未跟踪 `scripts/run_tunnel_pair.py`。

## 1 正确性

| 项 | 现场复核（2026-11-26） |
|---|---|
| 核心子集 ctest | `-R 'select|channel|fiber|sync|future|scheduler|park|timer|worker|primitives|context'` → **43/43 通过，23.38 s** |
| `go2cpp_fast_channel_test` | **400,361 checks / 0 failures** |
| `go2cpp_fiber_channel_test` | **337,434 checks / 0 failures** |
| 改动后回归（select.hpp 排序） | 4 个目标重编 **20/20、0 error**；`fast_channel/fiber_channel/fiber_select/select_lockorder` **4/4 通过** |
| **新增 `ForceWakeWaiters` 用例**（`test_channel.cpp`） | `go2cpp_tests` → `[test] all checks passed`；**变异**（删两处 `++woken;`）→ `[test] failures=1` 红 → 还原 → 绿 |
| **TSan ON 配置**（`TSAN_DEBUG_DUMP=ON`） | 修复前 `race warnings: 3` / `status: RACES_OR_ERRORS`（CV `:2602/2704/2837`、WaitGroup `:2975/3147`）；修复后 **`race warnings total: 0` / `status: CLEAN`** |
| 边界覆盖 | 空/满/关闭排空（`test_fast_channel`/`test_channel`/`test_fiber_channel`）、超时/取消（`test_primitives_cancel`/`test_sync_cancel_stress`）、单赢家与锁序（`test_select_lockorder`）、批量（`test_channel_batch`） |
| 并发门禁 | `run_tsan.sh` 已扩为 7 个用例（`2816db6`：`tsan_select_stress` + fast/fiber 变体），默认 `TSAN_DEBUG_DUMP=OFF`、失败非零退出 |
| 已知 flaky | `future_audit`/`park_wake_pair`（MinGW 时序，Linux 绿，旧记录）；本次 Linux 43/43 未见 |

- **P1 修复复核**（`2816db6`）：`fiber_channel.hpp` 普通接收者分支已改为「先 `T local(value)` 拷贝 → `TrySelect` 提交 →
  nothrow move assign」，抛异常路径 `Unlink + closed + WakeWaiter + rethrow`（`fiber_channel.hpp:649-668`）；
  `DisarmSelect`/`DisarmSelectLocked` 均 `noexcept`（`:527-531`、`:700-704`）。与提交说明一致，未见回退。
- **结论：稳定（强）**。测试盘子大、固定断言充分；race 检测已从「无门禁」提升为脚本门禁（仍非 CI 阻塞项，P3）。

## 2 默认配置

| 项 | 默认值 | 位置 | 评价 |
|---|---|---|---|
| `SchedulerConfig` | 栈 **128 KiB**、预留 8 MiB、`local_queue_limit=256`、`fiber_bin_capacity=128`、`collect_metrics=false`、`idle_wait=10 ms`、`allow_worker_oversubscription=true`、`allow_idle_shrink=false` | `concurrency/scheduler/scheduler.hpp`（`250-322` 附近，未变） | 安全：128 KiB 已替代旧 2048 页默认 |
| `Channel<T,Cap=0>` | rendezvous（无缓冲、不预分配） | `fast_channel.hpp` | 安全 |
| `ContextChannel::Create(cap=0)` | rendezvous | `context_channel.hpp` | 安全 |
| `FiberChannel` | 无默认 Cap（必须显式） | `fiber_channel.hpp` | 安全 |
| 阻塞语义 | `Send/Recv` 无默认 deadline（Go 语义，永久 park） | `fast_channel.hpp`、`context_channel.hpp` | 非缺陷；部署文档需警示（已在 `channel.md` 写明） |
| **安全硬化开关（默认 ON/OFF 组合）** | `GO2CPP_CONCURRENCY_HOT_FLAGS=ON` → 6 个并发库加 `-fno-stack-protector`；`GO2CPP_TLS_INITIAL_EXEC=ON` → `dlopen()` 不安全 | `cmake/Go2CppModules.cmake:128-129,154-156,238-239` | **P2 记录**：性能优先默认，安全基线需显式声明（本轮未改，避免性能回归） |

- **结论：无语义危险默认**；两项硬化开关是「性能 vs 安全」的显式取舍，建议部署文档单列（P2）。

## 3 扩展性

- **CRTP 契约**：`channel_base.hpp`（207 行）6 个 `void_t` trait + `ChannelBase<Derived,T>`，三族通道继承；EBO、零虚函数、零数据成员。
- **Select 全局唯一**：`select.hpp` 仅一个 `Select` 入口，`Channel`/`FiberChannel` 复用同一 `SelectCase`/`SelectWaitState`（`grep FastSelect|ContextSelect` = 0）。
- **裁剪依赖闭合**：`Go2CppTrimming.cmake` 的 core 链（channel→context,error；scheduler→fiber,log；sync/future→context,scheduler）与 target 链接一致；`GO2CPP_MODULE_<X>=OFF` 配置期校验。
- **扩展点**：新增 Select 事件源只需 `arm/disarm/cancel_probe`；新增通道需满足 5 项能力 trait。
- **结论：强**。

## 4 性能（n=5，`taskset -c 2,3`，`go2cpp_fast_channel_bench 200000 5`）

> ⚠️ **本轮测量期间有 2 个并行审计 agent 在编译/跑测试**（环境非空载），数字仅作现场记录，**不作为回归判据**。
> 空载基线引用 `tests/bench/results/bench-suite-20261122T093500Z-fast2`（15 轮）与验收 §9.4（`86b7d75`）。

| 指标 | 本轮（负载下） | 空载基线（引用） | 说明 |
|---|---|---|---|
| `fast-cap0`（1P1C 线程） | 373.21 ns（min 259.31） | **151.12 ns**（CV 24.0%，15 轮） | 负载污染，不可比 |
| `fast-cap64` | 83.16（min 19.80） | 8.57（CV 41%） | 抖动极大，同上 |
| `fiber-fast-cap0` | 156.13 | 143.56（CV 2.5%） | 同区间 |
| `fiber-fc-cap0`（FiberChannel） | **125.59**（min 123.59） | **119.2**（`86b7d75`，-18.6% vs 146.5） | +5.4%，仍在 CV 外但同量级；需空载复测 |
| `fiber-fc-cap64` | 8.83–9.09 | 9.22 | 一致 |
| `fast-try-1T` | 4.87 | 4.49 | 一致 |
| `fc-try-1T` | 4.42 | 4.17 | 一致 |
| `spsc-try-1T` | 1.28 | 1.23 | 一致 |

- **结论**：单线程快路径（try）与 cap64 路径与基线一致；**cap0 阻塞路径在本轮负载下不可用**，`fast-cap0` 的 CV 历史已达 24%，
  本就不适合 ≤5% 判据。无「无争议的性能回归」证据；**空载 5 轮复测列为待办**（P2，需独占机器）。
- **已补（2026-11-27）**：新增独立 `go2cpp_fiber_channel_bench`（`tests/concurrency/bench_fiber_channel.cpp`），空载 5 轮 `fiber-fc-cap0` 107.97 ns（CV 1.2%）、`fiber-fc-cap64` 8.89 ns（CV 10.6%）、`fc-try-1T` 3.66 ns，`bad=0`；与同窗口 `go2cpp_fast_channel_bench` 的 `fiber-fc-*` 行一致（108.73 / 8.82）。

## 5 API 覆盖（public 符号 → 测试）

| API | 测试证据（file:line / 目标） |
|---|---|
| `Channel::{TrySend,Send,TryRecv,Recv,Close,IsClosed,Len,Capacity}` | `tests/concurrency/test_fast_channel.cpp`（400,361 checks） |
| `Channel` 批量 `TrySendBatch/TryRecvBatch` | `tests/concurrency/test_channel_batch.cpp` |
| `ContextChannel::{Send,Recv,Close,MakeChannel}` | `test_channel.cpp`、`stress_matrix.cpp` |
| `Select/RecvCase/SendCase/DefaultCase/DoneCase/AfterCase` | `test_fiber_select.cpp`、`test_select_lockorder.cpp`（43 项子集内） |
| `FiberChannel::{TrySend,Send,TryRecv,Recv,Close}` | `test_fiber_channel.cpp`（337,434 checks） |
| `sync::{Mutex,RWMutex,ConditionVariable,WaitGroup}` | `test_sync*.cpp`、`test_locks.cpp`、`test_rwmutex_opt.cpp` |
| `Future/Promise/GetResultFor` | `test_future.cpp`、`test_future_audit.cpp` |
| `Scheduler::{start,shutdown,Go}` / `BlockingRegion` | `test_scheduler.cpp`、`test_worker_lifecycle.cpp` |
| **未覆盖/弱覆盖** | ~~`ForceWakeWaiters`（0 命中）~~ → **已补**（`test_channel.cpp`：spurious wake 不返回、随后 `SendFor` 正常交付；变异红→绿）；`SelectValue/SelectCaster` 仅 `test_api_surface.cpp`；`set_wake_policy` 仅 2 文件 |

- **结论：核心收发全覆盖，诊断/策略/边界 API 有缺口**（与旧报告一致；本轮未新增覆盖）。

## 6 安全（6 项）

| # | 项 | 结论 | 证据 |
|---|---|---|---|
| 1 | 整数溢出 | **PASS** | `SaturatingDeadline` 饱和加法（`select.hpp:398-411`）；KInline 归数据组 |
| 2 | UAF | **PASS（主路径）** | `2816db6`：fiber 拷贝抛路径先摘节点再抛（`fiber_channel.hpp:649-668`）；`ReleaseWaiter` 清空后回池；`Channel` 等待节点返回前 `Unlink` |
| 3 | 双重释放 | **PASS** | `FiberChannelSlot::Destroy` 按 `m_count` 单次调用 |
| 4 | 未初始化读 | **PASS** | `SelectProbe` 字段默认初始化（`select.hpp:422-428`）；slot `Construct/Destroy` 配对 |
| 5 | 资源泄漏 | **PASS（仅已知 TLS pool）** | 本轮 ASan：`GO2CPP_TEST_FILTER=channel .build-p1core-asan/go2cpp_tests` **exit 0**，无 UAF/越界；LSan 报 `111,816 B in 1,218 allocs`，栈为 Scheduler worker/TLS WaitNodePool **常驻池**（与旧记录同源，非本次缺陷） |
| 6 | 异常安全 | **PASS（P1 已修）** | P1-1 拷贝抛 → 摘节点 + closed + Wake + rethrow；`DisarmSelect` 全 `noexcept`（编译期变异红→绿，`2816db6`）；分配失败注入仍不可控（P2，旧记录） |

- **结论：6 项达标**；唯一未决是「分配失败注入」与「LSan TLS pool 常驻」两项记录项。

## 7 文档一致性（本轮现场发现并修复）

| 问题 | 事实 | 处置 |
|---|---|---|
| **`sync.md` 行号系统性过期** | `include/go2cpp/concurrency/sync.hpp` 已是 **21 行转发头**，真身为 `include/go2cpp/sync.hpp`（560 行）；文档写 `sync.cpp:1143-1179` 等旧行号 | 修复表格 5 行（Mutex/Lock/LockFor/TryLock/Unlock → `sync.hpp:297/299/314/336/362/366/369` + `sync.cpp:1569/1603/1696/2037/2052/2118`） |
| **`scheduler.md` 行号系统性过期** | `concurrency/scheduler.hpp` 是 728 B 转发头，真身 `concurrency/scheduler/scheduler.hpp`；构造函数 988/989 → **1024/1025**，`start` 946 → **1051**、`shutdown` 973 → **1079**、`shutdown_for` 978 → **1085**、`is_running` 979 → **1087**、`BlockingRegion` 898 → **1001**；实现行号 `scheduler.cpp:3327/3471/3690/5239/5253` → **3362/3506/3725/5287/5301** | 修复表格 7 行 |
| **`select.hpp` 锁集排序** | `const void*` 的 `<` 为实现定义全序（标准不承诺跨对象比较） | 改 `std::less<const void*>{}(...)`（`select.hpp:646-650`）；变异不可观测（行为等价），替代证据=20/20 重编 + 4/4 测试 |
| **剩余** | `sync.md` 仍有 **66 处**、`scheduler.md` **55 处** `*.cpp:`/`*.hpp:` 行号引用未逐一重算 | P2：建议按 `context-channel.md`（`2816db6`）的「符号化」方式批量替换 |

- **结论**：两篇文档从「看起来一致」变为「关键 API 表准确」，但整篇行号仍系统性漂移（P2）。

## 8 结论

### 8.1 四维评级

| 维度 | 评级 | 理由 |
|---|---|---|
| 稳定 | **强** | 43/43 子集、400,361 + 337,434 checks、ASan 干净（仅已知 TLS pool）、TSan 门禁脚本 7 用例 |
| 高性能 | **强（有保留）** | 空载基线 119.2 ns（FiberChannel -18.6%）；本轮 cap0 受并行负载污染，需空载复测 |
| 高扩展 | **强** | CRTP 契约、Select 单一实现、裁剪依赖闭合 |
| 高可用 | **中偏强** | P1 异常安全已修；文档行号系统性漂移（P2）、2 个边界 API 弱覆盖（P2） |

**相对 T3 8 节标准：核心组「达标（P2 有记录、部分已改）」**；未达「工业级冻结」的原因只剩 P2/P3（文档行号批量、边界 API 覆盖、硬化默认声明）。

### 8.2 本轮修复

| # | 级别 | 改动 | 验证 |
|---|---|---|---|
| 1 | P2 | `select.hpp` 锁集排序 `std::less<const void*>` | 20/20 重编 0 error；4/4 测试通过；标准符合性修复（无可观测变异） |
| 2 | P2 | `sync.md` 表格 5 行行号/文件纠偏 | 行号逐个 `grep -n` 核对 |
| 3 | P2 | `scheduler.md` 表格 7 行行号/文件纠偏（含 `scheduler/scheduler.hpp` 真身） | 同上 |
| 4 | P2 | `ForceWakeWaiters`（Doctor spurious wake）补回归用例 | `test_channel.cpp` +22 行；`go2cpp_tests` all passed；变异删 `++woken` → `failures=1` 红 → 还原绿 |
| 5 | P2 | `sync.cpp` DEBUG 事件锁外读非原子 `m_waiters`（CV `:2704`、WaitGroup `:3240`） | 改用原子镜像 `m_waiter_count` / `m_ctr.waiter_count`；TSan ON **3 warnings → 0 / CLEAN** |

### 8.3 Top 问题表

| # | 优先级 | 问题（file:line） | 状态 / 建议 |
|---|---|---|---|
| 1 | **P2** | `sync.md` 66 处 + `scheduler.md` 55 处行号引用系统性过期（转发头拆分后） | **部分修复**；建议批量符号化（照 `context-channel.md` 做法） |
| 2 | **P2** | `ForceWakeWaiters`（`context_channel.hpp:1504`）0 测试 | **已修（本轮）**：spurious-wake 不改变可见行为 + 后续 Send 正常交付；变异红→绿 |
| 3 | **P2** | `GO2CPP_CONCURRENCY_HOT_FLAGS` 默认 `-fno-stack-protector`、`GO2CPP_TLS_INITIAL_EXEC` 默认 ON（`cmake/Go2CppModules.cmake:154-156,238-239`） | 未修；在安全基线/部署文档显式声明（改动会动性能默认，需决策） |
| 4 | P3 | 无独立 `bench_fiber_channel` 目标（只有 `fiber-fc-*` 指标） | **已补（2026-11-27）**：新增 `go2cpp_fiber_channel_bench`（`tests/concurrency/bench_fiber_channel.cpp`）；空载 5 轮 cap0 107.97 ns（CV 1.2%）、cap64 8.89 ns（CV 10.6%）、try 3.66 ns，bad=0，与同窗口 fast_channel `fiber-fc-*` 一致 |
| 5 | P3 | `fast-cap0` 历史 CV 24%，不适合 ≤5% 判据；cap0 阻塞路径测量需独占机器 | 记录；本轮负载下不可用已注明 |
| 6 | **P2（已修）** | TSan ON 的 sync 调试读竞态（CV/WaitGroup） | 已修：原子镜像；ON 配置 `CLEAN`；`run_tsan.sh` 注释同步 |

## 附：可复跑命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
ctest --test-dir .build-p204 -R 'select|channel|fiber|sync|future|scheduler|park|timer|worker|primitives|context' --output-on-failure
./.build-p204/go2cpp_fast_channel_test            # 期望 checks=400361 failures=0
./.build-p204/go2cpp_fiber_channel_test           # 期望 checks=337434 failures=0
GO2CPP_TEST_FILTER=channel ./.build-p1core-asan/go2cpp_tests   # 期望 exit 0（LSan TLS pool 已知）
taskset -c 2,3 ./.build-p204/go2cpp_fast_channel_bench 200000 5  # 必须空载
taskset -c 2,3 ./.build-fcbench/go2cpp_fiber_channel_bench 200000 5  # FiberChannel 独立 bench（空载）
```
