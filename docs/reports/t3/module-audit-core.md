# 核心运行时模块组审计（T3 · 只读）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **真树**：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）。
> **分支 / HEAD**：`feat/isolated` / `d39f6600c52e01d06b6adca4b49333e5f1be9807`（`git log -1`，2026-11-26）。
> **审计范围（按实际树修正）**：`src/runtime/`、`tests/runtime/`、`bench_fiber_channel` **在本树不存在**；
> 实际核心组 = `src/concurrency/`（15 个 .cpp）+ `include/go2cpp/concurrency/**`（25 个头，含
> `select.hpp`/`channel_base.hpp`/`fiber_channel.hpp`）+ `include/go2cpp/container/k_inline_*.hpp`（9 个）
> + `tests/concurrency/`（101 个文件）+ `tests/bench/bench_kinline.cpp`。
> **纪律**：未改任何源码、未 commit；仅 `grep`/`read` 与已有构建产物；本报告为唯一新增文件。

## 1. 正确性

- **测试盘子**：`go2cpp_tests` 聚合 20 个核心源（`cmake/Go2CppTests.cmake:90-113,137-140`），另有 45 处
  `tests/concurrency/` 目标注册（含 bench）；`tests/concurrency` 101 个文件。
- **最近通过数字**：全量 ctest **373 项 = 370 通过 + 3 skipped + 0 failed**（`docs/reports/t3/acceptance-2026-11-24.md:159-166`，
  `.build-p204`，2026-11-26 00:25）；`go2cpp_fiber_channel_test` **337,427 checks / 0 failures**（同文件 `:133`）；
  `go2cpp_kinline_test` **376,906 checks / 0 failures**（`:141`）；Channel 重命名回归 **400,361 checks**（`:112`）。
- **边界覆盖**：空/满/关闭排空在 `test_fast_channel.cpp`、`test_channel.cpp`、`test_fiber_channel.cpp`；
  超时/取消在 `test_primitives_cancel.cpp`、`test_sync_cancel_stress.cpp`、`test_timer_stress.cpp`；
  单赢家/锁序在 `test_select_lockorder.cpp`、`test_select_value_first.cpp`；批量在 `test_channel_batch.cpp`。
- **TSan 覆盖不足**：`tests/concurrency/run_tsan.sh:1-20` 只跑 4 个线程级测试（smoke/channel_stress/primitives/pc_stress），
  **显式排除 Fiber/Scheduler**（自定义栈假阳性）；未注册 ctest，CI 只在 `scripts/ci.sh:236` 排除 `relay_hub_tsan`，
  `/tmp` 无最近报告 → **无持续 race 检测证据**。
- **已知 flaky（核心组 2 个）**：`go2cpp_future_audit`（`tests/concurrency/test_future_audit.cpp:349,374`，3s 调度时序；
  MinGW 材料失败、复核 rc=0，`mingw-common-failures.md:26`）；`go2cpp_park_wake_pair`
  （`tests/concurrency/test_park_wake_pair.cpp:232`，Fiber 唤醒 5s 看门狗，同文件 `:32`）。Linux 单跑绿，MinGW 红。
- 结论：**功能覆盖强、race 检测弱**；flaky 已定性但未消除。

## 2. 默认配置

- `SchedulerConfig` 默认（`scheduler.hpp:250-322`）：栈 **128 KiB**（`Fiber::DefaultStackSize()`）、预留 **8 MiB**、
  可增长、`local_queue_limit=256`、`fiber_bin_capacity=128`、`collect_metrics=false`、`allow_worker_oversubscription=true`、
  `allow_idle_shrink=false`、`idle_wait=10ms`、`wake_policy=kRunNext`。128 KiB 已替代旧 2048 页默认，避免“稍大栈帧踩穿”，安全。
- 容量默认：`Channel<T,Cap=0>`（`fast_channel.hpp:2549-2550`）与 `ContextChannel::Create(cap=0)`（`context_channel.hpp:3293`）
  都是 **rendezvous 无缓冲**，不预分配、无危险大缓冲；`FiberChannel` 无默认 Cap，必须显式给出（`fiber_channel.hpp:257`）。
- 默认无超时：`ContextChannel::Send/Recv` 的 `ctx={}`、`Channel::Send/Recv` 无 deadline（`context_channel.hpp:1752,1859`；
  `fast_channel.hpp:718,757`），永久 park 是 Go 语义，但部署需文档警示。
- **两项安全硬化默认关闭（P2）**：`GO2CPP_CONCURRENCY_HOT_FLAGS=ON`（`cmake/Go2CppModules.cmake:128-129`）对 6 个并发库
  加 `-fno-stack-protector`（`:154-156`，注释称省 2–5 ns/任务）；`GO2CPP_TLS_INITIAL_EXEC=ON`（`:238-239`）使
  `dlopen()` 场景不安全（注释已要求显式关闭）。
- 结论：**无语义危险默认**；两项硬化开关与“默认无超时”需在部署基线中显式声明。

## 3. 扩展性

- **public 契约稳定**：`channel_base.hpp` 207 行，6 个 `void_t` trait + `is_channel_like` 五项能力（`:44-146`）+ 空基类
  `ChannelBase`（`:176-205`，EBO、零虚函数、零数据成员，`self()` 内 `static_assert`）；三族通道均继承。
- **Select 单一实现**：全库仅 `select.hpp:1296,1301` 两个 `Select` 入口；`grep FastSelect|ContextSelect` = 0；
  `Channel`/`FiberChannel` 的 `RecvCase/SendCase` 是同名重载，复用同一 `SelectCase`/`SelectWaitState`。
- **模块依赖清晰**：裁剪依赖链 `Go2CppTrimming.cmake:122-129`：`channel→context,error`、`scheduler→fiber,log`、
  `sync/future→context,scheduler`、`context→error,scheduler`；与 `Go2CppModules.cmake` 的 target 链接一一对应。
- **裁剪开关覆盖核心组**：`GO2CPP_TRIM_CORE_MODULES` 含 context/channel/scheduler/fiber/sync/future（`:25-30`），
  `GO2CPP_MODULE_<NAME>` 默认 ON、`=OFF` 不编译/不注册测试，依赖冲突配置期 FATAL（`:108-118`）。
- 新增 Select 事件源只需 `arm/disarm/cancel_probe`（`select.hpp:691-728`），核心 0 改动；新增通道需满足 5 项能力即可。
- 结论：**强**。

## 4. 性能

- **最近数字（Linux WSL2，15 轮，`tests/bench/results/bench-suite-20261122T093500Z-fast2/summary.md`）**：
  `fast-cap0 151.12 ns`（CV 24.0%）、`fast-cap64 8.57`（41.0%）、`fast-cap1024 15.31`（11.5%）、
  `fast-try-1T 4.49`（3.4%）、`fiber-fast-cap0 143.56`（2.5%）、`fiber-fast-cap64 11.01`（9.7%）、`spsc-try 1.23`。
- **对基线（05-PERF §6，`important_docs/compiler_diff/MinGW_With_MSVC/05-PERF.md:316`）**：Linux A/B `cap0 654.82→149.05`
  （`47039f2`，4.4×）；当前 151.12 与 149.05 差 **+1.4%**，在 CV 内 → **无回归**；cap64/1024/try 与 11-17 复测
  （`docs/modules/context-channel.md:404-411`：7.27/15.36/1.02）同量级。`fast-cap0` 的 CV 24% 说明它**不可用于 ≤5% 判据**。
- **FiberChannel（新）**：`cap0 119.2 ns vs 基线 146.5（-18.6%）`、`cap64 9.22 vs 10.50`、`try 4.17 vs 4.50`
  （`acceptance-2026-11-24.md:131-133`；`docs/modules/fiber-channel.md:190-195`）；验收同时诚实标注“侵入式只省 1.7–2.3%，
  两次 fiber 切换约 100 ns 是硬成本”。
- **KInline**：大档 `deque 1.04×、string 1.11×`（修复前 0.88/0.93），中档 ≥1.01×，小档 >1.2×
  （`docs/modules/k-inline-containers.md:49-60`；`acceptance:143-144`）→ 无回归，且修复了 `Assign` UAF。
- **缺失 bench**：无 `bench_fiber_channel` 目标（`Go2CppTests.cmake:1661-1670` 只有 `go2cpp_fiber_channel_test`）；
  `bench_kinline` 有目标（`:971-976`）；fiber channel 只能借 `bench_fast_channel` 的 `fiber-fast-*` 指标。
- **热点浪费**：`Select` 对“只 probe、不 arm”的自定义 case 每 2 ms 轮询一次（`channel.cpp:928-933`）；
  `Channel::TrySend(T value)` 传值（`fast_channel.hpp:641`）对大对象多一次复制/移动；其余快路径无锁/无系统调用，
  `NextSelectOffset` 为 TLS xorshift（`channel.cpp:126-147`，已消除全局游标争用）。
- 结论：**强**（有数字、无回归），但 fast-cap0 抖动大、缺独立 fiber channel bench。

## 5. API 覆盖

| API | 测试证据（file:line） |
|---|---|
| `Channel::{TrySend,Send,TryRecv,Recv,Close,IsClosed,Len,Capacity}` | `tests/concurrency/test_fast_channel.cpp`（契约/1P1C/4P3C/关闭排空） |
| `Channel` 批量 `TrySendBatch/TryRecvBatch` | `tests/concurrency/test_channel_batch.cpp:3` |
| `ContextChannel::{Send,Recv,Close,MakeChannel}` | `tests/concurrency/test_channel.cpp`、`stress_matrix.cpp:120` |
| `Select/RecvCase/SendCase/DefaultCase/DoneCase/AfterCase` | `tests/concurrency/test_fiber_select.cpp:128`、`stress_matrix.cpp:779,780,1711` |
| `FiberChannel::{TrySend,Send,TryRecv,Recv,Close}` | `tests/concurrency/test_fiber_channel.cpp:417`（337,427 checks） |
| `SelectValue/SelectCaster` | 仅 `tests/concurrency/test_api_surface.cpp:28,67`（弱） |
| `sync::{Mutex,RWMutex,ConditionVariable,WaitGroup}` | `test_sync.cpp`、`test_locks.cpp`、`test_rwmutex_opt.cpp` |
| `Future/Promise/GetResultFor` | `test_future.cpp`、`test_future_audit.cpp` |
| `Scheduler::{start,shutdown,Go}` / `BlockingRegion` | `test_scheduler.cpp`、`test_worker_lifecycle.cpp:6`（各 2–3 文件，弱） |
| KInline 9 容器 | `tests/container/test_kinline.cpp`（376,906 checks） |

- **未覆盖/弱覆盖清单**：`ForceWakeWaiters`（`context_channel.hpp:1504`，Doctor 专用）测试命中 **0**；
  `set_wake_policy`（`scheduler.hpp:1300`）仅 `test_m_affinity.cpp`/`bench_m_affinity.cpp`；`Once` 仅
  `test_scheduler.cpp:199`；`SelectValue/SelectCaster` 仅 api_surface；`BlockingRegion` 仅 2 文件。
- 结论：**核心收发全覆盖，诊断/策略/边界 API 有缺口**（旧全库扫描口径：131 名未覆盖 @ `15e933a`，本次抽样 43 符号中 2 个 0 命中）。

## 6. 安全（6 项）

| # | 项 | 结论 | 证据 / 说明 |
|---|---|---|---|
| 1 | 整数溢出 | **PASS** | `SaturatingDeadline` 饱和加法（`select.hpp:398-411`）；KInline string 长度 `length_error`（`k_inline_string.hpp:268,330`）；vector 扩容检查（`k_inline_vector.hpp:379-387`） |
| 2 | UAF | **PASS（主路径）** | `FiberChannel::ReleaseWaiter` 清空 `select_state/value/task` 后回池（`fiber_channel.hpp:1166-1188`）；`Channel` 等待节点在栈上且返回前 `Unlink`（`channel.cpp:1095,1137`）；风险见第 6 项 |
| 3 | 双重释放 | **PASS** | `FiberChannelSlot::Destroy` 只在 `TryDequeue/DestroyBuffered` 中按 `m_count` 单次调用（`fiber_channel.hpp:823-844`） |
| 4 | 未初始化读 | **PASS** | slot 用 `Construct/Destroy` 配对（`:106-110`）；`SelectProbe` 字段全部默认初始化（`select.hpp:422-428`）；wait 节点 `prev/next/user` 在 `PushBack` 设置（`:176-188`） |
| 5 | 资源泄漏 | **PASS** | FiberBin 析构 `munmap`（`fiber.cpp:357-363`）；`AfterCase` Timer 由 registry 持有到 disarm（`select.hpp:1258-1275`）；Select 异常路径全部 `disarm`（`channel.cpp:797-807,853-857,893-940`） |
| 6 | 异常安全（T 抛异常） | **部分 PASS** | 三族通道要求 nothrow move/dtor（`fiber_channel.hpp:260-268`、`fast_channel.hpp:610-620`）；**缺陷**：`ArmSelectSendLocked` 在 `TrySelect` 提交后执行可抛的 `*receiver->out = value`（`fiber_channel.hpp:649-657`），异常使普通接收者永久 park；`Select` 正常返回路径 `disarm` 未捕获 `SelectLockSet` 分配失败（`channel.cpp:826,980`），节点残留可被他人唤醒 → 潜在 UAF |

## 7. 文档

| 文档 | 结论 | 证据 |
|---|---|---|
| `docs/modules/channel.md`（110 行） | **达标** | 抽查 `fast_channel.hpp` 607/638/641/718/822/2522/2549/2576/2669 行**全部匹配** |
| `docs/modules/context-channel.md`（497 行） | **过期（P1）** | `:75-77` 仍写 `SelectProbe/SelectResult/SelectValue` 在 `context_channel.hpp:644/4113/260`，实际已抽取到 `select.hpp:422/737/111`；`:122-123` 的 `:4620/:4672` **超出文件 3481 行** |
| `docs/modules/fiber-channel.md`（225 行） | **基本一致** | 契约/数字与 `fiber_channel.hpp` 一致；`:13` 写 `Wake(task)`，实现是 `wake_or_cancel(task)`（`:752-761`） |
| `docs/modules/k-inline-containers.md`（138 行） | **基本一致** | 数字与 acceptance 一致；`:38` 说“9 个实体容器”，表格实列 10 类（含 vector） |
| `docs/modules/scheduler.md`（514 行） | **行号漂移（P2）** | `:62-63` 构造写 `scheduler.hpp:988/989`，实际 `1024/1025` |
| `docs/modules/sync.md`（490 行） | **行号漂移（P1）** | `:54` `Mutex()` 写 `sync.cpp:1143-1179`，实际 `1569`；`:56` `sync.hpp:219` 为空行 |

## 8. 结论

**四维评级**：稳定性 **中（偏强）**（337k–400k checks、370/373 全量绿，但无 TSan 门禁、2 个 flaky、2 条 P1 异常安全路径）；
性能 **强**（151.12 vs 149.05，+1.4%；FiberChannel -18.6%；KInline 大档 ≥1.04，无回归）；
扩展性 **强**（CRTP 207 行、Select 唯一、裁剪依赖闭环）；可用性 **中**（6 篇文档 2 篇行号/迁移过期、2 个公开 API 弱覆盖）。
**未达“工业级冻结”门槛**：P1 异常安全 + TSan 持续证据 + 文档行号；数据面代码本身质量高。

### Top 10 问题

| # | 优先级 | 问题（file:line） | 一句修复建议 |
|---|---|---|---|
| 1 | **P1** | `FiberChannel::ArmSelectSendLocked` 提交后执行可抛拷贝赋值（`fiber_channel.hpp:649-657`），普通接收者永久 park | 先复制/移动到局部完成，再 `TrySelect` 提交；或静态要求 nothrow copy assignment |
| 2 | **P1** | `Select` 正常路径 `disarm` 未捕获锁集分配失败（`channel.cpp:826,980`；`SelectLockSet::Add` 可抛），等待节点残留 → 潜在 UAF | 锁集预分配/`reserve`，`disarm` 全 `noexcept` 并保证必达 `Release` |
| 3 | **P1** | `context-channel.md:75-77,122-123` 的 Select API 行号已失效（4113/4620/4672 > 3481 行，实际在 `select.hpp`） | 改为 `select.hpp:422/737/111/1244/1296` 并补“Select 已抽取”说明 |
| 4 | **P1** | TSan 无持续门禁且不覆盖 Fiber/Scheduler（`run_tsan.sh:1-20`；CI 仅排除 `relay_hub_tsan`），最近无报告 | 加夜间 TSan job（线程级 4 测试 + 文档化 Fiber 限制），保留报告产物 |
| 5 | P2 | T 复制失败时静默摘除 select 接收者（`fiber_channel.hpp:982-987`），与文档“降级 kInvalid”不一致 | 返回 false 让 `Select` 报 `kInvalid`，或保留节点并重试 |
| 6 | P2 | 锁集用裸指针 `<` 排序（`select.hpp:645-648`），标准不保证跨对象全序 | 改 `std::less<const void*>` |
| 7 | P2 | 默认 `-fno-stack-protector`（`cmake/Go2CppModules.cmake:154-156`）与 `initial-exec` TLS（`:238-239`，dlopen 不安全） | 在安全基线/部署文档显式声明；dlopen 构建加断言或强制关闭 |
| 8 | P2 | `ForceWakeWaiters`（`context_channel.hpp:1504`）0 测试；`SelectValue/SelectCaster` 仅 api_surface | 各补 1–2 个用例（spurious wake / 类型擦除） |
| 9 | P2 | `sync.md:54,56`、`scheduler.md:62-63` 行号漂移（实际 `sync.cpp:1569`、`scheduler.hpp:1024`） | 重新生成行号或删行号只保留符号名 |
| 10 | P2 | `future_audit`/`park_wake_pair` 在 MinGW 红（`test_future_audit.cpp:349,374`；`test_park_wake_pair.cpp:232`） | 放宽时序/加有界重试并在门禁中标记 flaky，Linux 保留强制通过 |

---

**审计边界**：未重跑全量 ctest/bench（只读约束）；性能引用 2026-11-22 15 轮产物与 2026-11-24 验收记录；
HEAD `d39f660` 仅回滚 `distributed/fencing`（3 文件），未触及 `src/concurrency/` 与 `include/go2cpp/concurrency/`，
故上述数字与当前 HEAD 同源。TSan/ASan 未在本轮重跑。
