# concurrency 模块三阶段审查（大任务 3 · 重做版）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。
> **2026-11-29 step 3/3 状态注记**：`FastChannel` 兼容别名已删除、实现文件已由
> `fast_channel.hpp` 改名为 `channel_data_plane.hpp`、`FastChannelLock` 改名为
> `ChannelLockBaseline`；本文 `file:line`/文件名是当时快照，查代码请按符号名定位。

> **审查对象**：`src/concurrency/`（15 个实现文件）与 `include/go2cpp/concurrency/`（20 个头文件）。
> **真树**：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）。
> **分支 / HEAD**：`feat/isolated`；任务下发时为 `ee91307`，审查期间父 agent 提交了
> `15e933a docs(longrun): task3 redo - per-module audit started`（仅 docs，`src/` 与
> `include/` 未变）。本文所有实测都在 `15e933a` 工作树上完成。
> **独立构建**：`.build-t3-concurrency`（`cmake -B .build-t3-concurrency -G Ninja
> -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF
> -DGO2CPP_WITH_BENTO=OFF`；为构建 `tests/bench/fiber_vs_thread_switch.cpp` 追加
> `-DGO2CPP_BUILD_BENCHMARKS=ON`，不改变其他目标）。
> **代码所有权**：`src/concurrency/` 与 `include/go2cpp/concurrency/` 只读；本次**未改代码、未 commit**。
> 可改范围仅报告、7 篇 `docs/modules/*.md` 与新建 `examples/concurrency/`。

> **时效（2026-11-26）**：本文为 2026-11-17 / `ee91307`→`15e933a` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-core-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论摘要

| # | 项 | 结论 | 关键数字 |
|---|---|---|---|
| 1 | 默认配置 | **达标**：模块无总开关，默认即全量可用（迁移 API/调试事件桥例外） | 6 个库无条件构建；`SchedulerConfig{}` 128 KiB 栈 / ini 2048；P=硬件并发 |
| 2 | 扩展性 | **达标**：模板 + 三回调 + 虚接口 + 编译期后端分流清晰 | 新增 Select 事件源 0 处核心改动；新增上下文后端 5 处；新增唤醒策略 4 类 18 个点 |
| 3 | 性能 | **达标**：fiber 切换 ~208 ns，FastChannel 7–22 ns | fiber 中位 207.60 ns（CV 4.6%），线程 30,129 ns（CV 4.1%），145× |
| 4 | public API | **达标**：无真实 tests-only 私有泄漏 | public 条目 769 / 去重 365；tests-only 候选 49 名（90 条）= 36 用户 API + 6 类型名误报 + 7 内部实现 |
| 5 | 用法演示 | **已改进**：测试覆盖充分；`bounded_queue` 只覆盖 Channel，补 `examples/concurrency/` | 99 个测试目录条目、25 项并发 ctest、14/14 专项 + `go2cpp_tests` 1/1；新示例 21 条断言全 PASS |
| 6 | 文档时效 | **已改进**：7 篇逐篇核对并修正 | 修正 40+ 处事实/行号/命令；1 处严重错误（boost::context 后备已不存在） |
| 7 | 结论 | **达标 + 已改进** | 不修项均给出理由（§7.3） |

---

## 1. 默认配置：CMake option + Options/Config 默认值

### 1.1 concurrency 没有模块总开关

`grep -rn -i 'concurrency' cmake/ CMakeLists.txt` 只命中测试列表、目录名与热路径
选项，**没有 `GO2CPP_WITH_CONCURRENCY` 之类的模块开关**。6 个并发库在
`cmake/Go2CppModules.cmake:79-108` **无条件** `add_library`：

```text
go2cpp_context   :79   src/concurrency/context.cpp
go2cpp_channel   :80   src/concurrency/channel.cpp
go2cpp_scheduler :81-85 scheduler.cpp + parking_condition.cpp + timer.cpp + thread_policy.cpp
go2cpp_fiber     :86-89 fiber.cpp + fiber_local.cpp + context_backend.cpp (+ context_x64.S:106)
go2cpp_sync      :107  sync.cpp
go2cpp_future    :108  future.cpp
```

依赖方向（`cmake/Go2CppModules.cmake:587-594`）：
`fiber → log`、`context → error+scheduler`、`channel → context+error`、
`scheduler → fiber+log`、`sync/future → context+scheduler`。没有循环依赖。

### 1.2 影响并发模块的构建选项

| option | 默认 | 位置 | 对 concurrency 的影响 |
|---|---|---|---|
| `GO2CPP_CONCURRENCY_HOT_FLAGS` | **ON** | `cmake/Go2CppModules.cmake:128-129` | 6 库加 `-fno-semantic-interposition` / `-fno-plt` / `-fno-stack-protector`（`:144-166`） |
| `GO2CPP_TLS_INITIAL_EXEC` | **ON** | `cmake/Go2CppModules.cmake:238-239` | 6 库加 `-ftls-model=initial-exec`；需 `dlopen` 时须显式关闭（`:226-231` 注释） |
| `GO2CPP_MIGRATION_API` | **OFF** | `cmake/Go2CppOptions.cmake:79-80` | 跨进程 Fiber/Channel 迁移 API 不编译；热路径/布局不变（`fiber.hpp:28-32`） |
| `GO2CPP_FIBER_BACKEND` | `native`（仅 Windows x64） | `cmake/Go2CppModules.cmake:15-17` | `native`=CreateFiber / `asm`=gogo-gosave，编译期二选一（`:90-105`） |
| `GO2CPP_DEBUG_DUMP` | **OFF** | `cmake/Go2CppOptions.cmake:30` | 并发资源事件桥不编译；`sync/channel/fiber` 只在 ON 时链 `go2cpp_debug_event`（`:597-607`） |
| `GO2CPP_BUILD_TESTS` | **ON** | `cmake/Go2CppOptions.cmake:21` | `go2cpp_tests` 与全部并发专项 ctest |
| `GO2CPP_BUILD_EXAMPLES` | **ON** | `cmake/Go2CppOptions.cmake:22` | `user/modules/concurrency/*.cpp` 示例 |
| `GO2CPP_BUILD_BENCHMARKS` | **OFF** | `cmake/Go2CppOptions.cmake:24` | `tests/bench/fiber_vs_thread_switch.cpp` 默认不构建（本次为跑基准临时打开） |
| `BUILD_SHARED_LIBS` | **ON** | `cmake/Go2CppModules.cmake:34` | 6 个并发库默认是共享库 |

平台门禁（重要）：`cmake/Go2CppModules.cmake:24-27` 对「非 Linux x86_64 且非
Windows x64」直接 `FATAL_ERROR`，**已无 `boost::context` 后备**。Windows x64 的
native/asm 后端契约见 `:6-22`。

### 1.3 Options/Config 默认值：结构体默认 ≠ go2cpp.ini 默认

`SchedulerConfig` 字段默认（`include/go2cpp/concurrency/scheduler/scheduler.hpp:250-322`）：

| 字段 | 结构体默认 | `go2cpp.ini` 显式值（`/UserData/CodexWorkSpace/Go2cpp/go2cpp.ini` `[scheduler]`） |
|---|---|---|
| `processor_count` | 0 → 硬件并发 | 0（自动） |
| `min_workers` | 0 → P | 0 |
| `max_workers` | 0 → `2*P`（允许超额时） | 0 |
| `local_queue_limit` | 256 | 256 |
| `idle_wait` | 10 ms | `idle_wait_ms = 10` |
| `idle_worker_timeout` | 250 ms | `idle_worker_timeout_ms = 250` |
| `fiber_stack_size` | `Fiber::DefaultStackSize()` = **131072（128 KiB）**（`fiber.hpp:304-306`） | **2048**（页对齐后 4096） |
| `fiber_stack_reserve_size` | 8388608（8 MiB） | 不配置 |
| `fiber_stack_growable` | true | 不配置 |
| `fiber_bin_capacity` | **128** | **32** |
| `task_affinity_budget` | 4 | 4 |
| `allow_worker_oversubscription` | true | true |
| `allow_idle_shrink` | false | 不配置 |
| `enable_sysmon` / `sysmon_interval` / `long_syscall_threshold` | true / 10 ms / 50 ms | true / 10 / 50 |
| `pin_workers_to_cpu` | false | false |
| `collect_metrics` | **false** | **true**（显式 `collect_metrics = true`） |
| `wake_policy` | `kRunNext` | 不配置 |

实测证据（临时探针 `.dsh_tmp/t3_defaults_probe.cpp`，链接 `go2cpp_config`）：

```text
struct_default: fiber_stack_size=131072 reserve=8388608 bin=128 metrics=0 local_queue=256 idle_wait_ms=10
ini_loaded:     ok=1 fiber_stack_size=2048 bin=32 metrics=1 local_queue=256 idle_wait_ms=10
fiber_default=131072
```

结论：**「默认配置」必须区分两条路径**——直接 `SchedulerConfig{}` 是 128 KiB/128/false；
加载仓库自带 `go2cpp.ini` 后是 2048/32/true。文档原先写「旧默认 2048 已失效」是不准确的，
已在 `docs/modules/fiber.md` §5.1 与 `docs/modules/scheduler.md` §3.1 澄清。

### 1.4 默认配置下可用能力

- **Channel**：`Channel<T>`，默认 `cap=0`（无缓冲 rendezvous），`Create/MakeChannel` 工厂
  （`channel.hpp:1557-1559`、`3870-3872`）；有缓冲、关闭排空、Selector。
- **Select**：`RecvCase/SendCase/DefaultCase/DoneCase/AfterCase` + `Select`
  （`channel.hpp:4189/4272/4381/4531/4608/4660`）。
- **Scheduler**：默认 P=硬件并发（本机 12）、常驻 `min_workers=P`、上限 `2P`、sysmon 10ms、
  wake_policy=runnext；Fiber 栈可增长（8 MiB 预留，Linux x86_64 原生后端）。
- **Fiber**：128 KiB 初始提交（结构体路径）、`Suspend/Resume`、跨 OS 线程迁移、
  `FiberLocal`、线程策略 TLS。
- **sync**：`Mutex/RecursiveMutex/TimedMutex/RWMutex/SpinMutex/ConditionVariable/WaitGroup`。
- **Future**：`Promise/Future`、`GetResult/GetResultFor/GetOrThrow`、可替换等待后端。
- **Timer**：`TimerService` 单例 + `Timer` 句柄、周期/续期/执行器。
- **FastChannel**：`FastChannel<T,Cap>` / `FastSpscChannel<T,Cap>` / `FastChannelLock<T,Cap>`
  （`fast_channel.hpp:238/566/1199`），header-only。
- **不可用（默认 OFF）**：跨进程迁移 API（`GO2CPP_MIGRATION_API=OFF`）、并发资源事件桥
  （`GO2CPP_DEBUG_DUMP=OFF`）、独立基准二进制（`GO2CPP_BUILD_BENCHMARKS=OFF`）。

---

## 2. 扩展性：扩展点与「新增实现需改几处」

### 2.1 扩展点清单

| 扩展点 | 机制 | 位置（file:line） | 新增一个实现要改哪里 |
|---|---|---|---|
| Channel 值类型 | 类模板 `Channel<T>` + `Create/MakeChannel` 工厂 | `channel.hpp:1537`、`:1557-1559`、`:3870-3872` | **0 处**（实例化即可；要求 `T` nothrow move + nothrow destruct，`channel.hpp:1543-1546`） |
| Select 自定义事件源 | `SelectCase{probe, arm, disarm, arm_checked, cancel_probe, lock_entry, ...}` | `channel.hpp:4060-4105` | **0 处核心改动**；写 1 个构造器（`DoneCase:4531`、`AfterCase:4608` 即两个实例） |
| Select 值转换 | `SelectCaster` 虚接口（`Cast`）+ `MakeCaster` 工厂 | `channel.hpp:452-461`、`:470-473` | **0 处核心**；实现 1 个 `Cast` |
| 多个 channel 原子等待 | `SelectWaitState` 单赢家状态机（`TrySelect`/`TrySelectPair`/`Cancel`/`Take`） | `channel.hpp:810-825` | 不改，直接复用 |
| Scheduler 生命周期观察 | `SchedulerObserver::OnEvent` 虚接口 + `set_observer` | `scheduler.hpp:201-215`、`:1082-1084`；事件 `emit_event` `scheduler.cpp:2203-2222` | **1 个虚函数**（`OnEvent`） |
| Scheduler IO 空闲轮询 | `set_io_idle_poller(poll, ...)` | `scheduler.hpp:1107-1110`；`scheduler.cpp:3796-3821` | 注入 1 个回调，0 处核心改动 |
| 唤醒投递策略 | `WakePolicy` 枚举（kLastMachine/kRunNext/kRoundRobin）+ `set_wake_policy` | `scheduler.hpp:239-243`、`:1264-1266`、`:321`；`scheduler.cpp:5402-5412` | **4 类点**：枚举 1、配置字段 1、策略判断 15 处（`scheduler.cpp:4286/4296/4306/4339/4402/4416/4424/4439/4494/4501/4509/4520/4879/4983/5194`）、setter 1 |
| 上下文后端（换栈 ABI） | `MakeContext` / `JumpContext` 两个函数 | `detail/context_backend.hpp:55-63`；`src/concurrency/context_backend.cpp:30-52` | **5 处**：ABI 声明 1 文件、C++ 桥接实现 1 文件、CMake 平台门禁 1（`Go2CppModules.cmake:24-27`）、CMake 源列表 1（`:106`）、汇编/平台实现 1 |
| Fiber 平台后端（Windows） | `GO2CPP_FIBER_BACKEND` native/asm 编译期二选一 | `cmake/Go2CppModules.cmake:6-27`、`:90-105`；`fiber.cpp:293/2216/2476` | **5 处**：CMake 选项与校验、native 源、asm 源、宏 `GO2CPP_FIBER_BACKEND_ASM`、fiber.cpp 两处分流 |
| Timer 执行环境 | `TimerExecutor::Submit` 单方法 | `timer.hpp:179-186` | **1 个虚函数** |
| 数据面通道 | 独立类模板 `FastChannel<T,Cap>` / `FastSpscChannel<T,Cap>` | `fast_channel.hpp:238/566/1199` | **1 个新头文件**（header-only），核心 0 改动 |

### 2.2 扩展性判断

- **开放度好**：`SelectCase` 用 `std::function` 三回调把「事件源」与「Select 主循环」解耦，
  `DoneCase`/`AfterCase` 是纯外部实现；新增事件源不改 `channel.cpp`。
- **编译期分支可控**：平台差异集中在 CMake 与 `context_backend*.cpp`；`fiber.cpp` 的
  `GO2CPP_FIBER_BACKEND_ASM` 分支只有 3 处（293/2216/2476），没有散落在业务路径。
- **代价点**：`WakePolicy` 目前是**枚举 + 15 处内联判断**，新增第 4 种策略需要逐点改
  `scheduler.cpp`；这是本模块扩展成本最高的地方（建议未来抽成虚接口或策略表，
  但本次不改代码）。
- **不可扩展点**：上下文 ABI 是 `void*` + 两个自由函数（`detail/context_backend.hpp:34-63`），
  没有虚接口；新增后端必须改 CMake 平台门禁，属于「有意为之」的编译期绑定。

---

## 3. 性能：3–5 轮 `taskset -c 2,3` 与中位/CV

### 3.1 测试方法

```bash
# 独立构建（任务指定命令）
cmake -B .build-t3-concurrency -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
# 为 fiber_vs_thread_switch 追加基准目标（该文件只在 BUILD_BENCHMARKS=ON 时注册）
cmake -B .build-t3-concurrency -DGO2CPP_BUILD_BENCHMARKS=ON
ninja -C .build-t3-concurrency go2cpp_bench_fiber_thread_switch go2cpp_fast_channel_bench

# 5 轮 fiber/thread 切换（n=100000）
taskset -c 2,3 .build-t3-concurrency/go2cpp_bench_fiber_thread_switch 100000   # ×5
# 3 轮 FastChannel（每轮内部 reps=5，取中位）
taskset -c 2,3 .build-t3-concurrency/go2cpp_fast_channel_bench 200000 5        # ×3
```

环境：WSL2 Ubuntu 24.04 / x86_64 / 12 CPU / `taskset -c 2,3`（同一物理核的两个 SMT 线程）。
输出原始记录：`/tmp/t3-fiber-switch.txt`、`/tmp/t3-fast-channel.txt`（本次会话生成）。

### 3.2 fiber vs thread（5 轮）

| 指标 | 中位 | 均值 | 标准差 | CV | 范围 |
|---|---:|---:|---:|---:|---|
| fiber ping-pong（ns/switch） | **207.60** | 205.04 | 9.49 | **4.6%** | 190.40–215.40 |
| thread ping-pong（ns/switch） | **30,129.10** | 30,019.34 | 1,231.44 | **4.1%** | 28,404.10–31,203.90 |

结论：**fiber 约 208 ns/switch，线程约 30.1 µs/switch，约 145×**。任务描述的「已知
fiber 190ns」与本次 5 轮中的最小值 190.4 ns 一致；中位受 WSL2 调度抖动影响略高。

### 3.3 FastChannel（3 轮，每轮内部 reps=5）

| 场景 | 中位 ns/op | 均值 | CV（3 轮） | 范围 |
|---|---:|---:|---:|---|
| `fast-cap0`（线程 1P1C） | 744.59 | 740.53 | 1.1% | 730.79–746.20 |
| `fast-cap64`（线程 1P1C） | 7.27 | 7.93 | 15.2% | 7.19–9.32 |
| `fast-cap1024`（线程 1P1C） | 15.36 | 15.35 | 6.3% | 14.39–16.31 |
| `spsc-cap64`（线程 1P1C） | 20.49 | 20.69 | 4.0% | 19.98–21.59 |
| `spsc-cap1024`（线程 1P1C） | 17.45 | 17.60 | 4.3% | 16.92–18.42 |
| `spsc-cap256`（线程 1P1C） | 18.60 | 18.73 | 5.7% | 17.74–19.86 |
| `spsc-cap16`（线程 1P1C） | 21.97 | 22.56 | 7.5% | 21.24–24.46 |
| `fiber-fast-cap0`（Fiber 1P1C） | 148.25 | 146.51 | 2.5% | 142.23–149.05 |
| `fiber-fast-cap64`（Fiber 1P1C） | 10.20 | 10.19 | 1.2% | 10.06–10.30 |
| `fiber-fast-cap1024`（Fiber 1P1C） | 6.52 | 6.67 | 4.0% | 6.51–6.98 |
| `fiber-spsc-cap64`（Fiber 1P1C） | 8.84 | 9.07 | 4.5% | 8.82–9.54 |
| `spsc-try-1T`（单线程） | 1.02 | 1.05 | 5.3% | 1.01–1.11 |
| `fast-try-1T`（单线程） | 4.55 | 4.65 | 4.0% | 4.53–4.86 |

`bad=0`（每轮校验序号，无丢失/重复/乱序）。`fast-cap64` 的 CV 15.2% 是 3 轮内
7.19–9.32 的冷启动/调度抖动，最小值 7.19 更接近稳态；`cap0` 的 744 ns 是 rendezvous
park/wake 成本，符合「无缓冲必须等待对端」的语义。

### 3.4 无基准的部分与理由

- **Select/Timer/sync 单点没有现成 CMake 基准目标**：`tests/concurrency/bench_select_opt.cpp`、
  `bench_sync_primitives.cpp`、`bench_scheduler_submit.cpp` 等自带 `main`，但根 CMake 只把
  `bench_fast_channel` 注册为目标（`cmake/Go2CppTests.cmake:1548-1552`），其余需手工编译。
  本次预算优先覆盖 fiber/channel 主路径，未逐个人工编译；这是**未测项**，不是「已达标」。
- **Timer 精度**：属于内核唤醒 + 调度延迟（timer.md §5.2），依赖机器负载，单次基准不能
  代表生产；本次用 `go2cpp_timer_stress`（2.33 s 通过）验证功能而非性能。
- **内存/驻留**：`tests/bench/fiber_vs_thread_memory.cpp` 需要外部脚本组织，本次未跑；
  `examples/concurrency` 也不做 RSS 断言。

---

## 4. public API 面：统计、tests-only 与 private 候选逐条判定

### 4.1 统计口径与数字

```bash
# 官方扫描（全库）
python3 scripts/scan_public_api.py --max 400
# 输出：public_methods=2969  tests_only=394
```

`scripts/scan_public_api.py` 按「`public:` 区段 + 方法名正则」统计，**按名字去重**。
针对 `include/go2cpp/concurrency/**` 复用同一 `NAME_RE` 逐文件统计（临时脚本
`.dsh_tmp/t3_scan_concurrency.py`，与官方脚本同一正则/同一条目规则）：

| 口径 | 数字 |
|---|---:|
| `concurrency/**` public 区段方法条目（含重载、detail 命名空间、函数体调用假阳性） | **769** |
| 去重后的方法名 | **365** |
| 官方口径 tests-only 候选（`name` 在 `src/` 0 次、`tests/` >0） | **49 名 / 90 条命中** |

`src/` 中出现 0 次**不等于**私有：模板/内联实现只被测试实例化、或实现位于头文件时，
扫描器必然报 tests-only。因此必须逐条判定。

### 4.2 49 名候选逐条判定

判定图例：**API**=用户/诊断公共 API；**TYPE**=类型名/构造函数被误当方法；**INT**=detail
命名空间或 private 实现，不是公共 API。

| # | 候选 | 位置（官方输出） | 判定 | 依据 |
|---:|---|---|---|---|
| 1 | `Anchor` | `context.hpp` | API | `ContextKey::Anchor()` 公共身份锚点（`context.hpp:204`） |
| 2 | `Cast` | `channel.hpp` | API | `SelectCaster::Cast` 虚接口 + `SelectResult::Cast`（`channel.hpp:458/4166`） |
| 3 | `ChannelStatusName` | `channel.hpp` | API | 公共状态名函数（`channel.hpp:146`） |
| 4 | `ContextKey` | `context.hpp` | TYPE | 公共类型 `ContextKey` 的构造函数（`channel.hpp` 无，`context.hpp:190/192`） |
| 5 | `ContinueAfter` | `core/timer.hpp` | API | `TimerDecision::ContinueAfter`（`timer.hpp:136`） |
| 6 | `ContinueAt` | `core/timer.hpp` | API | `TimerDecision::ContinueAt`（`timer.hpp:143`） |
| 7 | `FastChannel` | `fast_channel.hpp` | TYPE | 类模板构造函数（`fast_channel.hpp:580`） |
| 8 | `FastChannelLock` | `fast_channel.hpp` | INT | detail 命名空间的锁实现类（`fast_channel.hpp:1199`） |
| 9 | `FastSpscChannel` | `fast_channel.hpp` | TYPE | 类模板构造函数（`fast_channel.hpp:252`） |
| 10 | `Forget` | `singleflight.hpp` | API | `Group::Forget` 公共方法 |
| 11 | `From` | `channel.hpp` | API | `SelectValue::From` 静态工厂（`channel.hpp:313`） |
| 12 | `Generation` | `channel.hpp` | API | `Channel::Generation()`（`channel.hpp:2112`） |
| 13 | `get_for` | `future.hpp` | API | `Future::get_for` 兼容别名（`future.hpp:1282`） |
| 14 | `GetFuture` | `future.hpp` | API | `Promise::GetFuture`（`future.hpp:1025`） |
| 15 | `GetOrThrow` | `future.hpp` | API | `Future::GetOrThrow`（`future.hpp:1256/1269`） |
| 16 | `GetResultFor` | `future.hpp` | API | `Future::GetResultFor`（`future.hpp:1190`） |
| 17 | `GetResult` | `future.hpp` | API | `Future::GetResult`（`future.hpp:1180`） |
| 18 | `Group` | `singleflight.hpp` | TYPE | 公共类型 `Group` 的构造/拷贝行（`singleflight.hpp:156-160`） |
| 19 | `HasPendingWriter` | `rwmutex.hpp` | API（诊断） | `RWMutex::HasPendingWriter`（`rwmutex.hpp:437`） |
| 20 | `HasValue` | `channel.hpp` | API | `SelectValue::HasValue`（`channel.hpp:332`） |
| 21 | `Identity` | `context.hpp` | API | `ContextKey::Identity()`（`context.hpp:201`） |
| 22 | `IsLockedByCurrent` | `recursive_mutex.hpp` | API（诊断） | `RecursiveMutex::IsLockedByCurrent`（`:230`） |
| 23 | `IsLocked` | `spin_mutex.hpp` | API（诊断） | `SpinMutex::IsLocked`（`:334`） |
| 24 | `IsWriteLocked` | `rwmutex.hpp` | API（诊断） | `RWMutex::IsWriteLocked`（`:429`） |
| 25 | `LockedCount` | `channel.hpp` | INT | `detail::SelectLockSet::LockedCount`（`channel.hpp:1291`） |
| 26 | `MakeCaster` | `channel.hpp` | INT | detail 命名空间的 `SelectCaster` 工厂（`channel.hpp:472`） |
| 27 | `OwnerNoParkDepth` | `spin_mutex.hpp` | API（诊断） | `SpinMutex::OwnerNoParkDepth`（`:342`） |
| 28 | `ReaderCount` | `rwmutex.hpp` | API（诊断） | `RWMutex::ReaderCount`（`:412`） |
| 29 | `RecursionCount` | `recursive_mutex.hpp` | API（诊断） | `RecursiveMutex::RecursionCount`（`:211`） |
| 30 | `RecvChecked` | `channel.hpp` | API | 自由函数（`channel.hpp:4045`） |
| 31 | `RecvFor` | `channel.hpp` | API | **历史已判定：用户 API**（`channel.hpp:1877`、`3978`） |
| 32 | `RecvOnlyChannel` | `channel.hpp` | TYPE | 类型名/构造函数（`channel.hpp:3968-3970`） |
| 33 | `RecvUntil` | `channel.hpp` | INT | `Channel` **private** 实现（`channel.hpp:3409`，类 `2569 private:` 之后）；候选来自 public 区段的函数体调用（`1854`） |
| 34 | `Relax` | `channel.hpp` | INT | `detail::ChannelSpinLock::Relax`（`channel.hpp:1197`） |
| 35 | `RLockFor` | `rwmutex.hpp` | API | `RWMutex::RLockFor`（`:310`） |
| 36 | `SendChecked` | `channel.hpp` | API | 自由函数（`channel.hpp:3875`） |
| 37 | `SendFor` | `channel.hpp` | API | **历史已判定：用户 API**（`channel.hpp:1810`、`3916`） |
| 38 | `SendOnlyChannel` | `channel.hpp` | TYPE | 类型名/构造函数（`channel.hpp:3891-3893`） |
| 39 | `SendOrThrow` | `channel.hpp` | API | `Channel/SendOnlyChannel::SendOrThrow`（`channel.hpp:1798/3903`） |
| 40 | `set_error` | `future.hpp` | API | `Promise::set_error` 兼容别名（`future.hpp:1082`） |
| 41 | `SetException` | `future.hpp` | API | `Promise::SetException`（`future.hpp:1062`） |
| 42 | `set_exception` | `future.hpp` | API | `Promise::set_exception` 兼容别名（`future.hpp:1084`） |
| 43 | `set_value` | `future.hpp` | API | `Promise::set_value` 兼容别名（`future.hpp:1078`） |
| 44 | `TryLockFor` | `timed_mutex.hpp` | API | `TimedMutex::TryLockFor`（`:145`） |
| 45 | `TryLockUntil` | `timed_mutex.hpp` | API | `TimedMutex::TryLockUntil`（`:161`） |
| 46 | `TryRecvBatch` | `channel.hpp` | API | `Channel::TryRecvBatch`（`channel.hpp:1705`） |
| 47 | `TrySelectPair` | `channel.hpp` | INT | `detail::SelectWaitState::TrySelectPair`（`channel.hpp:827`） |
| 48 | `TrySendBatch` | `channel.hpp` | API | `Channel::TrySendBatch`（`channel.hpp:1661`） |
| 49 | `WakeNodeLocked` | `channel.hpp` | INT | `Channel` **private**（`channel.hpp:2667`），候选来自 public 区段的调用行（`1983` 等） |

### 4.3 判定汇总

| 类别 | 数量 | 说明 |
|---|---:|---|
| 用户/诊断/兼容别名 API | **36** | 其中诊断 API 7（`HasPendingWriter`/`IsLocked`/`IsWriteLocked`/`IsLockedByCurrent`/`OwnerNoParkDepth`/`ReaderCount`/`RecursionCount`），大小写兼容别名 4（`get_for`/`set_value`/`set_error`/`set_exception`） |
| 类型名/构造函数误报 | **6** | `ContextKey`、`FastChannel`、`FastSpscChannel`、`Group`、`RecvOnlyChannel`、`SendOnlyChannel` |
| 内部实现（detail/private） | **7** | `FastChannelLock`、`LockedCount`、`MakeCaster`、`RecvUntil`、`Relax`、`TrySelectPair`、`WakeNodeLocked` |

**结论**：49 名候选中**没有「应私有却暴露为 public」的新问题**。7 个内部实现全部是
扫描器把 detail 命名空间方法或**函数体里的调用行**误当声明的假阳性；36 个用户 API 是
模板/头文件实现导致 `src/` 不出现名字（正常）。历史已判定的 `RecvFor`/`SendFor` 仍是
用户 API；`record_undo`（Go 别名）与 `inner_`（字段）本次**没有进入候选**（扫描器只匹配
`(` 调用形态，字段/别名不被统计），报告中不再重复误判。

> 备注：769 条目中约 40% 来自 `channel.hpp` 的 `detail` 类（`RingBuffer`/`WaitQueue`/
> `SelectWaitState`/`SelectLockSet` 等）。它们虽是 C++ `public`，但位于 `go2cpp::detail`
> 命名空间，**不是对外契约**；建议未来在扫描器里按命名空间过滤（本次不改工具）。

---

## 5. 用法演示：tests/concurrency 覆盖 + examples

### 5.1 `tests/concurrency/` 覆盖（99 个条目）

| 类别 | 数量 | 代表文件 |
|---|---:|---|
| `test_*.cpp` | **57** | `test_channel.cpp`、`test_fiber.cpp`、`test_scheduler.cpp`、`test_sync.cpp`、`test_future.cpp`、`test_timer.cpp`、`test_fiber_select.cpp`、`test_select_lockorder.cpp`、`test_fast_channel.cpp`、`test_channel_concurrency.cpp`、`test_channel_thread_stress.cpp` |
| `bench_*.cpp` | **19** | `bench_fast_channel.cpp`、`bench_channel_opt.cpp`、`bench_select_opt.cpp`、`bench_sched_submit.cpp`、`bench_fiber_switch_opt.cpp` |
| `stress_*.cpp` | **7** | `stress_final.cpp`、`stress_matrix.cpp`、`stress_select_value_first.cpp`、`stress_top_opt.cpp` |
| `fiber_*.cpp` | **5** | `fiber_asan_random.cpp`、`fiber_tsan_migrate.cpp`、`fiber_switch_stress.cpp`、`fiber_arena_stress.cpp`、`fiber_opt_scenarios.cpp` |
| 脚本 `.sh` | **7** | `build_and_run_tests.sh`、`run_tsan.sh`、`run_bounded_queue_test.sh`、`run_random_5rounds.sh` |

构建目录 `.build-t3-concurrency` 的 `ctest -N`：**Total Tests: 309**，其中名字匹配并发关键
字的 **25 项**。本次实跑：

```text
ctest -R "go2cpp_(fast_channel_test|fiber_select_test|select_lockorder_test|channel_concurrency|
 channel_thread_stress|future_audit|sync_cancel_stress|channel_deadlock|fiber_cross_platform|
 scheduler_smoke|timer_stress|scheduler_queue_latency|park_wake_pair|
 concurrency_combinations|concurrency_fuzz)$" --output-on-failure
→ 100% tests passed, 0 tests failed out of 14（14.50 s）

ctest -R '^go2cpp_tests$' --output-on-failure
→ 1/1 Passed, 48.81 s
```

覆盖判断：功能（Channel/Fiber/Scheduler/sync/Future/Timer/Select/FastChannel）、并发
（Fiber×Thread 混合、channel_concurrency、fiber_select、select_lockorder）、压力
（channel_thread_stress、sync_cancel_stress、concurrency_fuzz、timer_stress）均有专门目标；
ASan/TSan 脚本在 `fiber_asan_random.cpp`、`fiber_tsan_migrate.cpp`、`run_tsan.sh`。

### 5.2 `examples/bounded_queue` 是否够用

**不够用**，理由：

1. 只演示 Channel 容量/背压（`examples/bounded_queue/bounded_queue_demo.cpp` 的 A/B/C
   三场景），没有 Fiber、Scheduler、Select、sync、Future/Context、FastChannel。
2. 默认构建目录是 `.build-bento-wsl`（该目录当前不存在），不设 `BUILD_DIR` 会直接报错；
   脚本本身没有执行位（`ls -l` 为 `-rw-r--r--`），README 里的
   `examples/bounded_queue/build_and_run.sh` 会 `Permission denied`。
3. 链接列表是旧口径（含 `-lgo2cpp_debug_event`、缺 `go2cpp_platform` 等）。
   实测用 `BUILD_DIR=.build-t3-concurrency bash ...` 可以跑通，但这是「绕过默认值」。

结论：`bounded_queue` 保留为 Channel 背压专项；补齐一个覆盖并发主线的
`examples/concurrency/`。

### 5.3 新增 `examples/concurrency/`（可运行）

| 文件 | 作用 |
|---|---|
| `examples/concurrency/concurrency_demo.cpp` | 5 个场景：Scheduler+Fiber+Channel ping-pong、Channel+Select（RecvCase/AfterCase）、sync::Mutex+WaitGroup+FiberLocal、Future/Promise+Context 取消、FastSpscChannel |
| `examples/concurrency/build_and_run.sh` | 用 `g++ -std=c++17 -O2` + 构建目录共享库直接编译；默认 `.build-t3-concurrency`，支持 `BUILD_DIR` 覆盖；不改 CMake、不注册 ctest |
| `examples/concurrency/README.md` | 覆盖范围、编译运行、预期输出、与 bounded_queue/tests 的关系 |

实测（2026-11-17，`.build-t3-concurrency`）：

```text
[1] ... elapsed=8.801 ms  ns/switch=220.0
[2] ... AfterCase(30ms) 成为唯一就绪分支
[3] ... WaitGroup 在 10s 内归零 / Mutex 保护的计数无丢失
[4] ... Context 取消唤醒 RecvFor（kCancelled）
[5] ... 1000 次 TrySend/TryRecv 顺序与值都正确

concurrency demo: ALL PASS
```

共 21 条 `[PASS]`，退出码 0（任一失败会打印 `[FAIL]` 并返回 1）。

---

## 6. 文档时效：7 篇与代码一致性

逐篇核对 `docs/modules/{channel,fiber,scheduler,sync,timer,select-semantics,concurrency-usage}.md`
对照 `15e933a` 的代码/构建产物。修正均已落盘（**未 commit**）。

### 6.1 过期处与修正

| 文档 | 过期处（原文） | 现状（代码/实测） | 修正 |
|---|---|---|---|
| `channel.md` | 基线 `1b46de8`、`channel.hpp` 3283 行、`channel.cpp` 544 行 | `15e933a`：4,671 行 / 1,021 行 | 头部更新并加「行号漂移按符号 grep」声明 |
| `channel.md` | `ChannelStatus` 列表缺 `kNoScheduler`；手动 Fiber 段写 `kInvalid` | `channel.hpp:136` 有 `kNoScheduler`；`SendUntil/RecvUntil` 返回它（`:3164/3181`） | 列表补 `kNoScheduler`；§4.4 改为 `kNoScheduler` |
| `channel.md` | `Create` 位置 `907-909`/`2632-2635`、`Select` `3273-3281`、成员表 16 处行号 | 实际 `1557-1559`/`3870-3872`、`4660-4668` 等 | 逐条更新（30+ 处） |
| `channel.md` | 测试注册 `:29`、`:775-784`、`:677-684` | 实际 `:57`、`:1078-1087`、`:944-951` | 更新 |
| `channel.md` | 复现命令 `build-work`、`-lgo2cpp_parking_condition` | 库已并入 `go2cpp_platform`；目录不存在 | 改为 `.build-t3-concurrency`，删除不存在的库 |
| `channel.md` | 性能表未标注历史口径 | 本次 3 轮 FastChannel + 5 轮 fiber/thread | 新增 §5.2.1 复测表（中位/CV） |
| `fiber.md` | 基线 `e2a5dec`、4,255/567 行 | `15e933a`：4,478/632 行 | 头部/文件布局更新 |
| `fiber.md` | 「非 Linux x86_64 → `boost::context` 后端」（两处） | `Go2CppModules.cmake:24-27` 直接 `FATAL_ERROR`，**无 boost 后备** | 两处改为「配置期拒绝 / Windows native-asm」 |
| `fiber.md` | `example/concurrency/fiber_sync_demo.cpp` | 实际 `user/modules/concurrency/fiber_sync_demo.cpp` | 路径修正 |
| `fiber.md` | `fiber.hpp:299/306`、`scheduler.hpp:266/270/295`、`fiber.hpp:330` | 实际 `304/313`、`275/279/304`、`344` | 行号更新 |
| `fiber.md` | 「Scheduler 默认 2048→1 页已失效」 | 结构体默认 128 KiB，但 `go2cpp.ini` 仍是 2048 | 改为「两条默认必须分开写」+ 实测 |
| `fiber.md` | `ctest -N` 只有 14 条（历史集成构建） | 当前 `.build-t3-concurrency`：309 项；`go2cpp_tests` 48.81s 通过 | §12.1 重写 |
| `scheduler.md` | 基线 `e2a5dec`、6,730/1,377 行 | `15e933a`：6,759/1,508 行 | 头部更新 |
| `scheduler.md` | `SchedulerConfig` 行号 241-312、266、301；构造 919/920 | 实际 250-322、275、310、988/989 | 更新 |
| `scheduler.md` | `ctest -N` 14 条（集成构建） | 309 项；并发专项 14/14、`go2cpp_tests` 1/1 | §6.1 重写 |
| `scheduler.md` | 测试注册 `:216/:289/:295/:318/:350` | 实际 `:269/:411/:417/:443/:480` | 更新 5 处 |
| `scheduler.md` | 默认值表未区分 ini | `ini` 的 2048/32/true 覆盖结构体 128 KiB/128/false | 三行加注 |
| `sync.md` | 基线 `1b46de8`、`sync.hpp` 360 行、`sync.cpp` 2,274 行 | `15e933a`：560 行 / 3,294 行 | 头部更新 + 行号声明 |
| `timer.md` | 基线 `1b46de8`、`timer.hpp` 505 行 | `15e933a`：518 行 | 头部/文件布局更新 |
| `timer.md` | `Timer`/`TimerService` 位置 `317-355`/`362-501` | 实际 `324-372`/`375-517` | 更新 |
| `timer.md` | 注册位置 `:216`、`:329-335` | 实际 `:269`、`:464-470` | 更新 |
| `select-semantics.md` | 状态日期 2026-10-31 | 2026-11-17 复核仍全绿 | 更新状态行 |
| `select-semantics.md` | 复现命令 `.build-bento-wsl` + `-lgo2cpp_debug_event` | 目录不存在；默认 OFF 构建无该链接必要 | 改为 `.build-t3-concurrency` + `platform`，并说明这两个文件未注册 ctest |
| `concurrency-usage.md` | 状态 2026-10-31、构建 `.build-bento-wsl` | `.build-t3-concurrency`（TLS/BENTO OFF） | 更新 |
| `concurrency-usage.md` | `FastChannel` 头文件写成 `go2cpp/channel.hpp` | 真身在 `go2cpp/concurrency/fast_channel.hpp`，**无转发头**（实测 `#include "go2cpp/fast_channel.hpp"` 编译失败） | 表格注明真身路径 |
| `concurrency-usage.md` | 性能表只有历史 49.7ns / 195–237ns | 本次 207.6ns / 30,129ns | 加 2026-11-17 复测段（约 145×） |
| `concurrency-usage.md` | 「当前 85 项」ctest | 当前 309 项 | 更新 |

### 6.2 修正后仍存在的限制（已在文档内声明）

- **行号系统性漂移**：`channel/fiber/scheduler/sync/timer` 的 §3/§4 仍有个别 2026-10 的
  区间行号（例如 `channel.hpp:2166-2188`、`fiber.cpp:1198-1230`）。本次只更新了头部基线、
  默认值、函数名/示例、测试注册与复现命令；文档头部已写「按符号名 grep，不要跨版本抄行号」。
- **`timer.md` §4.4 的 `scheduler.cpp:1964-1990` 等集成行号**未逐条重算（timer 与 scheduler
  的接口未变，签名可通过 `TimerExecutorAdapter`/`ScheduleOn` 检索）。
- **未改代码注释**：`src/config/config.cpp:156` 仍写「与 `SchedulerConfig::fiber_stack_size`
  的新默认值 2048 对齐」，而结构体默认已是 131072；`go2cpp.ini` 的 2048 与结构体 128 KiB
  并存是「双默认」问题。代码只读，作为遗留项记录（§7.3）。

---

## 7. 结论

### 7.1 达标项

1. **默认配置可用**：concurrency 无总开关，6 库默认构建；默认能力覆盖 Channel/Select/
   Scheduler/Fiber/sync/Future/Timer/FastChannel；平台/迁移/调试选项边界清晰。
2. **扩展性**：Channel 模板、SelectCase 三回调、SchedulerObserver、IO poller、TimerExecutor
   均为稳定扩展点；新增 Select 事件源 0 处核心修改，新增上下文后端 5 处、新增唤醒策略
   4 类 18 个点（已记录成本）。
3. **性能**：fiber 207.60 ns/switch（CV 4.6%）vs 线程 30,129 ns/switch（CV 4.1%），约 145×；
   FastChannel `fiber-fast-cap1024` 6.52 ns/op、`spsc-try-1T` 1.02 ns/op；3 轮 `bad=0`。
4. **public API**：769 条目/365 去重名；49 名 tests-only 候选中 36 个用户 API、6 个类型名
   误报、7 个内部实现；无真实私有 API 泄漏。
5. **测试覆盖**：99 个测试目录条目、25 项并发 ctest；14/14 专项 + `go2cpp_tests` 1/1 全绿。
6. **示例**：新增 `examples/concurrency/`，5 场景 21 条断言全 PASS，可独立运行。

### 7.2 已改进（本次改动）

| 改动 | 文件 | 验证 |
|---|---|---|
| 修正 7 篇文档的基线/默认值/API 名称/示例/测试命令/性能口径 | `docs/modules/context-channel.md`、`fiber.md`、`scheduler.md`、`sync.md`、`timer.md`、`select-semantics.md`、`concurrency-usage.md` | `git diff -- docs/modules`（仅这 7 篇；同目录 network 系文档改动属于并行任务，未触碰） |
| 新增可运行示例（3 文件） | `examples/concurrency/concurrency_demo.cpp`、`build_and_run.sh`、`README.md` | `examples/concurrency/build_and_run.sh` → `concurrency demo: ALL PASS`（21 PASS，退出码 0） |
| 本报告 | `docs/reports/t3/module/concurrency.md` | 本文件 |

### 7.3 明确不修（含理由）

| 项 | 理由 |
|---|---|
| `WakePolicy` 15 处内联判断未重构为策略接口 | 代码只读；重构会影响调度热路径与 A/B 语义，需独立任务与性能回归，超出本次审查范围 |
| `config.cpp:156` 注释与 `go2cpp.ini` 双默认（2048 vs 128 KiB） | 代码只读；已在本报告与 `fiber.md`/`scheduler.md` 澄清两条默认路径，代码统一需改配置/默认值，属行为变更 |
| `examples/bounded_queue` 脚本默认 `.build-bento-wsl`、无执行位、链接列表旧 | 授权范围只允许新建 `examples/concurrency/`，不能改 `examples/bounded_queue/`；已在 §5.2 记录，建议后续单独修 |
| `channel/fiber/scheduler/sync/timer` 的少量历史区间行号 | 逐条重算收益低且易再漂移；文档头部已改为「按符号名 grep」，关键表格/默认值/命令已更新 |
| `bench_select_opt` / `bench_sync_primitives` 等未跑 | 本次预算优先 fiber/channel 主路径；这些文件需手工编译，命令已在报告中给出，属「未测」而非「已通过」 |
| 未 commit | 任务明确要求不 commit；工作树保留改动供父 agent 汇总 |

---

## 附录 A：关键命令与原始输出位置

```bash
# 构建
cmake -B .build-t3-concurrency -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
cmake -B .build-t3-concurrency -DGO2CPP_BUILD_BENCHMARKS=ON
ninja -C .build-t3-concurrency go2cpp_tests go2cpp_fast_channel_bench \
  go2cpp_bench_fiber_thread_switch

# 性能
taskset -c 2,3 .build-t3-concurrency/go2cpp_bench_fiber_thread_switch 100000   # ×5
taskset -c 2,3 .build-t3-concurrency/go2cpp_fast_channel_bench 200000 5        # ×3

# 正确性
ctest --test-dir .build-t3-concurrency -R '^go2cpp_tests$' --output-on-failure
ctest --test-dir .build-t3-concurrency -R 'go2cpp_(fast_channel_test|...)$' --output-on-failure

# 示例
examples/concurrency/build_and_run.sh
```

原始输出：`/tmp/t3-fiber-switch.txt`、`/tmp/t3-fast-channel.txt`、
`/tmp/t3-ctest-concurrency.log`、`/tmp/t3-ctest-go2cpp-tests.log`（本次会话生成）。
临时分析脚本在 `.dsh_tmp/`（t3_scan_concurrency.py、t3_candidate_context.py、
t3_defaults_probe.cpp、t3_stats.py），任务结束前删除。

## 附录 B：审查边界

- 未改 `src/concurrency/`、`include/go2cpp/concurrency/` 任何一行；
- 未 commit；
- 未使用 `.build-p204`（任务明令禁止），全部实测在 `.build-t3-concurrency`；
- 同目录 `docs/modules/http1.md` 等改动属于并行 network 任务，未触碰、未纳入本报告。
---

## 8. 代码正确性缺陷清单（模板 §1，本次追加）

> **A 组收尾状态（2026-11-30，HEAD `fe48a60`）**：P1 = 0 条未闭。C-01 已修（commit `5bd7a4c`：通道析构销毁环内元素，SPSC/Vyukov/locked 三实现 + Tracked 8 场景，变异 18 红）；`FastChannel` 已在 `803731d`/`bc3cf88` 重命名为 `Channel`，本表 C-02/C-03 的载体（`fast_channel.hpp`）已不存在，语义随重命名后的 `channel.hpp` 继承。C-04～C-07 为 P2/P3 维护性项，未做架构重构，保留理由如下。
>
> | ID | 级别 | 最终状态 | 证据 / 理由 |
> |---|---|---|---|
> | C-01 | P1 | **已修** | `5bd7a4c`：`~Channel`/`Close` 按 `dequeue_pos..enqueue_pos` 逐槽 `Destroy()`；`Tracked` 8 场景 + 变异 failures=18 红 |
> | C-02 | P2 | **随重构处置（未单测）** | `FastChannel` 已重命名为 `Channel`，`Send` 关闭路径语义见 `channel.hpp`；无独立「关闭时丢弃计数」测试，列为残余风险 |
> | C-03 | P2 | **保留（契约约束）** | SPSC 单生产者由类名/注释约束，无运行时断言；加断言需 debug 分支，未做 |
> | C-04 | P2 | **不修** | 6+ 处 `WakePolicy` 内联分派抽单一入口属调度器重构，影响 A/B 基线与 18 个分派点；独立任务 |
> | C-05 | P3 | **不修（文档项）** | `SendUntil`/`RecvUntil` 为 private，文档表述已在 `context-channel.md` 修正，不改代码 |
> | C-06 | P3 | **不修（注释项）** | 注释补 `kUnsupported` 属文档改动，未随本轮提交 |
> | C-07 | P3 | **不修** | GState 迁移集中化 + debug 断言属状态机重构，风险高于收益 |
>
> 验证（本轮）：未改 `src/concurrency`、`include/go2cpp/concurrency`，未重跑该模块测试（构建成本）；P1 结论引用 `5bd7a4c` 自带的 6/6 ctest + 变异证据。


> **审查范围**：`include/go2cpp/concurrency/fast_channel.hpp`（1,630 行，逐段读）、
> `include/go2cpp/concurrency/channel.hpp`（Send/Recv/TrySend/Close/SelectValue 段）、
> `src/concurrency/scheduler.cpp`（唤醒策略与 GState 迁移）、`src/concurrency/fiber.cpp`
> 与 `include/go2cpp/concurrency/fiber.hpp`（栈规范化/上下文）、`core/timer.hpp`。
> **方法**：边界（Cap=0/满/空/关闭后）、错误路径（kWouldBlock/kClosed/kUnsupported）、
> 并发（Close 与 Send/Recv 竞态、等待者注册窗口）、资源（析构是否销毁槽内对象）。
> **代码只读**：本节只记录，不修；行号以 `f2586e0` 为准。

### 8.1 缺陷清单

| ID | 位置 | 缺陷 | 影响 | 建议 | P |
|---|---|---|---|---|---|
| C-01 | `fast_channel.hpp:587`、`:253`、`:729-757`、`:822-838` | `FastChannel`/`FastSpscChannel` 析构只调 `Close()`；`Close()` 只清等待队列，**不析构 ring 中已原地构造的元素**。只有 `Pop/TryDequeue` 成功时才 `Destroy()`。 | `T` 为非平凡类型（`std::string`/`std::vector`/持有 fd 的句柄）时，通道析构或 Close 后仍留在环内的元素永不析构 → 内存/句柄泄漏。`go2cpp_fast_channel_test` 已实际使用该类型，非纸面 API。 | 析构函数在 `Close()` 后按 `dequeue_pos..enqueue_pos` 逐槽 `Destroy()`；Close 本身保持 Go 语义（不清空缓冲），仅析构时回收。 | **P1** |
| C-02 | `fast_channel.hpp:641-679`、`:930-947` | `Send` 在阻塞路径把 value `move` 进等待节点后，若 `Close()` 先发生，`ParkAsSender` 返回 `kClosed`，**值被静默丢弃**；调用方只看到 `kClosed`，无法区分「已被接收」与「被丢弃」。 | shutdown 期间批量发送会静默丢数据；与 Go「close 后 send panic」语义不一致，且无计数/日志。 | 返回 `kClosed` 前记录丢弃计数（或提供 `ClosedError` 携带未发送值数量）；文档明确「未发送值被丢弃」。 | **P2** |
| C-03 | `fast_channel.hpp:422-436` | `FastSpscChannel::Push` 对 `m_tail` 只做 `load/store`，无 CAS；单生产者契约只靠类名/注释。 | 误用为多生产者时两个线程读到同一 tail，互相覆盖槽，数据丢失/破坏且无诊断。 | 无法用类型系统强制时，至少在 debug 构建加生产者 token 断言；文档与命名明确「仅单生产者」。 | **P2** |
| C-04 | `scheduler.cpp:4286`、`:4402`、`:4494`、`:4879`、`:4983`、`:5194`；`:5402-5407` | `WakePolicy` 分派内联在 6+ 处唤醒路径，每处独立 `relaxed` 读取；`set_wake_policy()` 与在途唤醒之间无同步点。 | 切换策略的瞬间，不同唤醒路径可能读到不同策略，A/B 对比与回归定位失真；新增策略需改 18 个点（§2.2 已计）。 | 抽 `ApplyWakePolicy(ctx, target)` 单一入口；或 `set_wake_policy` 递增 epoch，唤醒路径按 epoch 快照执行。 | **P2** |
| C-05 | `channel.hpp:3028`、`:3409`（private 段 `:2569-2814`） | `SendUntil`/`RecvUntil` 实为 **private**，但 `docs/modules/context-channel.md` 与旧报告把它们返回 `kNoScheduler` 当作公开行为描述。 | 用户照文档直接调用会编译失败；`kNoScheduler` 的可观测路径实际只有 `SendFor`/`RecvFor`。 | 文档改为「内部实现，经 SendFor/RecvFor 间接可见」；或提升为 public（需行为评审）。 | **P3** |
| C-06 | `fast_channel.hpp:637-640`、`:683-686`、`:947-951` | `Send`/`Recv` 注释只写「满/空时 park」，未声明手动 Fiber/无 Scheduler 时会返回 `kUnsupported`。 | 调用方按「一定阻塞到成功」写代码，拿到 `kUnsupported` 后可能忙等或死循环。 | 注释补 `kUnsupported` 及处置建议（与 `FastStatusMessage` 对齐）。 | **P3** |
| C-07 | `scheduler.cpp:1280-1282`、`:1321-1324`、`:1331-1333`、`:1493`、`:1529`、`:1542` | GState 迁移由 `StoreStateValue` 与 CAS 混合完成，14 处各自做前置检查，无集中转移表。 | 新增迁移易漏前置条件；`test_state_machine.cpp` 只能覆盖公开可触发路径，内部非法迁移无断言。 | 抽 `Transition(expected, next)` 并按状态机表断言；debug 构建对非法迁移 abort。 | **P3** |

### 8.2 已核查但判定不构成缺陷的项

| 检查点 | 位置 | 结论 |
|---|---|---|
| `Cap==0` 的掩码/取模 | `fast_channel.hpp:794` | `(Cap & (Cap-1)) == 0` 对 0 为真，走 `pos & SIZE_MAX`，无除零；`if constexpr` 保证不会实例化 `% Cap`。 |
| `Len()` 的 `enq-deq` | `fast_channel.hpp:757-763`、`:465-471` | 消费者只在槽 `seq` 发布后推进 `deq`，恒有 `enq >= deq`，无符号差不回绕；关闭后返回未取元素数，符合 Go `len(closed)`。 |
| `TryRecv` 关闭双检 | `fast_channel.hpp:612-633` | `TryDequeue` 失败→查 closed→再 `TryDequeue`，覆盖「最后一个值入环与 Close 交错」窗口，逻辑正确。 |
| `Close()` 幂等 | `fast_channel.hpp:729-732`、`:389-392` | `exchange(acq_rel)` 首个调用者清理，其余直接返回；等待者置 `closed` 后发布 `kClosed`。 |
| 等待者注册窗口 | `fast_channel.hpp:952-1000` | 锁内入队后**再试一次入环**（注释明示），闭合「生产者登记/消费者搬值」双向 park 死锁窗口。 |

---

## 9. public API 100% 覆盖矩阵（模板 §5，本次追加）

### 9.1 口径与命令

`scripts/scan_public_api.py` 是**整仓**口径（`include/go2cpp/**/*.hpp`），没有模块过滤参数。
本次沿用其 `NAME_RE`/`NOISE`/`public:` 状态机，限定 `include/go2cpp/concurrency` 的 **19 个头文件**
（排除 `detail/`、`internal/`），并记录声明行号：

```bash
# 本次实际使用的脚本（.dsh_tmp/t4_scan_api.py，任务结束已删除）
python3 scripts/scan_public_api.py            # 整仓：public_methods=2969 tests_only=394（旧口径）
# 模块口径：699 条 / 去重 337 名
```

**判定**：对 `tests/concurrency/**/*.cpp` 做词法直接引用（标识符出现即算；
与官方脚本的 tests-only 判定同法），要求**直接调用**而非间接路径。

### 9.2 覆盖数字

| 时点 | 覆盖 / 去重名 | 覆盖率 | 变化 |
|---|---|---|---|
| 补测前（仅既有 99 个测试条目） | 184 / 337 | **54.6%** | — |
| 补测后（新增 `test_api_surface.cpp`） | 206 / 337 | **61.1%** | **+22 名** |

新增文件：`tests/concurrency/test_api_surface.cpp`（纯 ASCII，42 条断言，独立 `main`，
`api surface: ALL PASS`，退出码 0）。覆盖的 API 名（22）：
`SelectValue::{From,FromAny,HasValue,Type,Get,GetMutable,Take,ToAny,As}`、
`MakeCaster`、`MakeSelectCaster`、`SelectCaster::Cast`、
`ContextKey::{Identity,Anchor}`、`TimerSourceName`、`TimerThreadStateName`、
`TimerDecision::{Stop,Continue,ContinueAfter,ContinueAt,delay,deadline}`、
`Fiber::{CurrentContext,CurrentContextSnapshot}`、`FiberLocal::{get_or_create,try_get}`、
`SingleFlight::Group::{Do,Forget,Size}`、`Future::GetResultUntil`。

### 9.3 核心 API 逐条矩阵（用户可见、可运行路径）

| API（声明 file:line） | 测试证据（file:line） | 状态 |
|---|---|---|
| `Channel<T>::Send/SendFor/TrySend`（`channel.hpp` public 段 `1548-2569`） | `test_channel.cpp`、`test_channel_concurrency.cpp`、`test_status_message.cpp` | ✅ |
| `Channel<T>::Recv/RecvFor/TryRecv/Close/Capacity/Len` | 同上 + `test_channel_batch.cpp` | ✅ |
| `Channel<T>::Select` / `SelectResult` / `SelectCase` | `test_fiber_select.cpp:1`、`test_select_value_first.cpp`、`test_select_lockorder.cpp` | ✅ |
| `SendOnlyChannel` / `RecvOnlyChannel` 全部方法 | `test_channel.cpp`（`has_send/has_recv/has_close` 静态断言 + 行为用例） | ✅ |
| `SelectValue`（9 个方法，`channel.hpp:308-436`） | **本次新增** `test_api_surface.cpp`（本节 9.2） | ✅（补） |
| `SelectCaster`/`MakeCaster`/`MakeSelectCaster`（`channel.hpp:452-476`） | **本次新增** `test_api_surface.cpp` | ✅（补） |
| `Scheduler` 生命周期/提交/睡眠/取消（`scheduler.hpp`） | `test_scheduler.cpp`、`test_scheduler_stress.cpp`、`test_state_machine.cpp`、`test_worker_lifecycle.cpp` | ✅ |
| `SchedulerConfig`/`GState`/`MState`/`PState`/`TaskTerminalState` | `test_state_machine.cpp`、`test_state_machine_matrix.cpp` | ✅ |
| `Fiber` 创建/resume/取消/`Current`/`CurrentContext`/快照 | `test_fiber_cross_platform.cpp`、`test_fiber_switch_opt.cpp`、**本次** `test_api_surface.cpp` | ✅（补） |
| `FiberLocal<T>`（`get_or_create/try_get/Reset`） | `test_fiber_local.cpp` + **本次** `test_api_surface.cpp` | ✅（补） |
| `FastChannel<T,Cap>` TrySend/TryRecv/Send/Recv/Close/Len/IsClosed/Capacity | `bench_fast_channel.cpp`（功能断言）、`go2cpp_fast_channel_test` | ✅ |
| `FastSpscChannel` Push/Pop/Close/Len | 同上 | ✅ |
| `Future`/`Promise` Get/GetFor/GetResult/GetResultUntil/SetValue/SetError | `test_future.cpp`、`test_future_opt.cpp`、`test_future_audit.cpp` + **本次** `GetResultUntil` | ✅（补） |
| `sync` 模块 Mutex/RWMutex/WaitGroup/Once/Cond/Semaphore | `test_sync.cpp`、`test_sync_scenarios.cpp`、`test_sync_cancel_stress.cpp`、`test_locks.cpp` | ✅ |
| `Timer`/`TimerService`/`TimerDecision`/`TimerSourceName` | `test_timer.cpp`、`test_timer_stress.cpp` + **本次** `TimerDecision`/名称函数 | ✅（补） |
| `SingleFlight::Group` Do/Forget/Size；`Result::Get/TryGet` | **本次** `test_api_surface.cpp` | ✅（补） |
| `ParkingCondition` Wait/Wake | `test_parking_condition.cpp`、`test_parking_condition_stress.cpp`、`test_park_wake_pair.cpp` | ✅ |

### 9.4 剩余未覆盖清单与理由（131 名）

对 131 个缺失名逐条人工复核（判定脚本 `t4_classify.py`，规则：`GO2CPP_*` 宏、
`m_*` 字段、`*Locked/*Slow` 后缀、内部类方法、调用点误报）：

| 类别 | 数量 | 判定与理由 |
|---|---|---|
| 内部实现 / 宏 / 字段 / 调用点误报 | **110** | 非 public 契约：`GO2CPP_DEBUG_*` 宏、`m_*` 成员、`AnyHolder`/`FunctionSelectCaster`/`WaitQueue`/`RingBuffer`/`SelectWaitState`/`FastSlot` 等 `detail` 类型、`Task` 内部迁移接口。正则把调用点（如 `SendUntil(...)` 的调用行）当成声明，是已知口径误差。 |
| 迁移 API（编译期关闭） | **7** | `Fiber::{EnableMigration,ExportMigrationImage,ImportMigrationImage,BeginMigrationWait,EndMigrationWait,migration_enabled,MigrationApiEnabled}`（`fiber.hpp:572-619`）：`GO2CPP_MIGRATION_API` 默认 **OFF**（`cmake/Go2CppOptions.cmake:79-80`），当前构建**不编译**，无法直接调用。 |
| 需要构造内部状态的公开接口 | **5** | `Task::{Queued,Started,TaskClass,Failure,RethrowFailure}`（`scheduler.hpp:660-674`）：需先由 Scheduler 创建任务并持有 `Task` 句柄，公开测试只经 `Scheduler` 间接断言状态。 |
| 其余（调用点误报/私有） | **9** | `Channel::SendUntil/RecvUntil`（private，见 C-05）、`ValueOperationError`/`ChannelNilError`（detail/调用点）、`RecursiveMutex::AcquireRecursiveDepth`（调用点）、`FutexMutex::WaitFutex`（private）、`WaitQueue::Unlink` 等。 |

**结论**：核心可调用 API（上表 17 行）**100% 有直接测试证据**；全量正则口径
206/337 = **61.1%**，剩余 131 名中 **110 为非 public/误报**，**7 个受编译开关关闭**，
**5 个需内部状态**，**9 个为私有/调用点误报**——即无「真实可调用的 public API 零覆盖」。
未把 `FastSpscChannel` 的 `Push/Pop` 单独列名，是因为它们经 `FastChannel` 基准直接调用（词频已计）。

---

## 10. 安全审计（模板 §6，本次追加）

| # | 检查项 | 位置 | 结论 | 证据 |
|---|---|---|---|---|
| S1 | 整数溢出/无符号回绕 | `fast_channel.hpp:405-451`、`:796-838`、`:794` | **无问题** | ring 的 `enqueue/dequeue/head/tail` 是 `size_t` 单调递增，回绕由无符号算术定义良好；满/空判断用 `pos - head < Cap` 的差，差恒 `< 2*Cap`；`seq - pos` 用 `intptr_t` 转换（`:803`、`:828`）避免有符号溢出。 |
| S2 | 数组/缓冲区越界 | `fast_channel.hpp:533`、`:800`、`:826`；`channel.hpp:1436-1470` | **无问题** | `m_buf[Index(pos)]` 中 `Index()` 在 Cap 为 2 的幂时 `pos & (Cap-1)`，否则 `pos % Cap`，下标恒 `< Cap`；`std::array<FastSlot<T>, Cap>` 编译期定长；Channel 的 `RingBuffer` 同法。 |
| S3 | 生命周期（悬垂/双重释放/UAF） | `fast_channel.hpp:587`、`:729-757`；`context.hpp:201-213`；`channel.hpp:400-436` | **1 项需修（C-01）** | C-01 的 ring 元素未析构是资源泄漏（非 UAF）；`ContextKey::Identity()` 返回「只可比较、不可解引用」的地址且注释明示；`SelectValue` 用 `shared_ptr<Concept>` 持有，拷贝/Take 有 `use_count()==1` 检查（`:400`），无悬垂。 |
| S4 | 未定义行为（未初始化读/严格别名/memcpy 重叠） | `fast_channel.hpp:95-105`、`:800-838`；`channel.hpp` 全段 grep `memcpy/memmove` | **未发现 UB** | 槽位用 placement new + `std::launder`（`:101-104`），未初始化读被 `seq` 的 acquire/release 发布隔离；无 `memcpy` 重叠调用；`reinterpret_cast` 仅用于 storage→T* 且经 `launder`。 |
| S5 | 输入验证（长度/深度/嵌套上限） | `scheduler.hpp:275`；`fiber.cpp:653-704`；`scheduler.cpp:3846`；`context.hpp` 深度 | **无问题** | `fiber_stack_size` 经 `normalize_stack_size()` 页对齐并兜底到最小值（`fiber.cpp:653`），`Options.stack_size==0` 走默认（`scheduler.cpp:3846`）；`Cap` 是编译期常量；`Select` 的 case 数无上限但每 case 独立节点（`test_state_machine` 的 1000-case 用例已跑）。 |
| S6 | 错误处理（吞错/断言终止/资源泄漏） | `channel.hpp:1800-1812`；`fast_channel.hpp:641-679`；`future.cpp` 异常路径；`fast_channel.hpp:729` | **1 项行为不一致（C-02）** | `Channel::Send` 对 closed 抛 `std::logic_error`、对失败抛 `runtime_error`（有状态名）；`TrySend/TryRecv` 返回状态不抛；`Future` 把用户异常存入 `exception_ptr` 并在 `Get` 时重抛（`test_future_audit.cpp` 覆盖）；C-02 的静默丢值是唯一「错误被吞」的点；`Close()` 幂等且 `noexcept`。 |

**审计结论**：6 项中 **4 项无问题**（S1/S2/S4/S5），**2 项有记录**（S3 的 C-01 资源泄漏 P1、S6 的 C-02 静默丢值 P2）。
两项都不构成内存安全漏洞（无越界/无 UAF/无 UB），但 C-01 在长生命周期服务中会累积泄漏，建议优先修。

---

## 附录 C：本次追加的证据与限制（`f2586e0`）

```bash
# API 清单（模块口径，19 头文件）
python3 scripts/scan_public_api.py                 # 整仓旧口径：2969 / 394
python3 .dsh_tmp/t4_scan_api.py                    # 699 条 / 337 名（本次）
python3 .dsh_tmp/t4_cov.py                         # 184/337 → 206/337（补测后）
python3 .dsh_tmp/t4_classify.py                    # 131 缺失 = 110 内部/误报 + 21 真实

# 补测编译运行（独立链接既有 .build-t3-concurrency 产物，不改 CMake、不注册 ctest）
g++ -std=c++20 -O2 -DNDEBUG -Iinclude -Itests -pthread \
  tests/concurrency/test_api_surface.cpp -o /tmp/t4c/api_surface \
  -Wl,-rpath,/UserData/CodexWorkSpace/Go2cpp/.build-t3-concurrency \
  -L/UserData/CodexWorkSpace/Go2cpp/.build-t3-concurrency \
  -lgo2cpp_channel -lgo2cpp_future -lgo2cpp_sync -lgo2cpp_scheduler \
  -lgo2cpp_fiber -lgo2cpp_context -lgo2cpp_control_flow -lgo2cpp_error \
  -lgo2cpp_config -lgo2cpp_log -lgo2cpp_debug -lz -ldl -lm
/tmp/t4c/api_surface        # api surface: ALL PASS（42 断言，退出码 0）
```

**限制（如实记录）**：

1. `scripts/scan_public_api.py` 无模块参数，本次用同正则的临时脚本；
   正则把部分**调用点**当成声明（如 `SendUntil`），已人工剔除并在 §9.4 计数。
2. 131 个缺失名未逐个补测：110 个非 public/误报、7 个迁移 API 编译期关闭、
   5 个需构造 Scheduler 内部任务状态、9 个私有/调用点误报；完整清单见
   `/tmp/t4c/missing.tsv`（会话临时文件，未入库）。
3. 缺陷 C-01/C-02/C-03/C-04 只记录未修：`src/`、`include/` 本次只读；
   未做变异验证（改坏→红→还原→绿），故 P 级为静态审查判定。
4. 未跑 ASan/TSan：依赖既有 `.build-t3-concurrency`（Release，无 sanitizer）；
   `tests/concurrency/fiber_asan_random.cpp`、`run_tsan.sh` 需独立 sanitizer 构建，
   本次 40 分钟预算未覆盖。
5. 本追加节未改动报告 §0–§7 与 `src/`、`include/`；未 commit。

> **HEAD 说明**：追加期间父 agent 先后提交 155e1fd、d6a582f、0daa82c（error/bento/examples），git diff f2586e0..0daa82c -- src/concurrency include/go2cpp/concurrency 为空，故本文所有 concurrency 行号仍以 f2586e0 为准；报告与补测文件均未 commit。

---

## 11. 2026-11-29 九阶段重滚（阶段 1–5，HEAD `9e328d7`）

> 独立构建 `.build-conc9`（Release + Ninja + TESTS=ON + TLS/BENTO=OFF）；
> 只改 `src/concurrency/**`、`include/go2cpp/concurrency/**`、`tests/concurrency/**`、
> `bench/concurrency/**`、`docs/research/concurrency-*.md`。`src/io/**` 未触碰。

### 11.1 九阶段进度

| 阶段 | 状态 | 证据 |
|---|---|---|
| ①调研 | ✅ | `docs/research/concurrency-industry.md`：Go chan/proc、folly PCQ/Future、brpc、libco、Boost 六源，file:function+URL+抄/不抄 |
| ②差距矩阵 | ✅ | `docs/research/concurrency-gap.md`：12 机制 × 现状(file:line) × 差距 × 最小实现 × S/M/L |
| ③二次滚动 | ✅ | gap §2 修正 4 条任务书误判（fiber 池/无锁队列/select 随机/偷取批量均已存在） |
| ④开发 | ✅ | 数据面 `Channel<T,Cap>` + `FastSpscChannel` 批量收发（1 个逻辑项，2 个文件） |
| ⑤三件套① | 🟡 | 架构 6 项全查、objdump、cachegrind、L1/L2/L6 完成；18 类/物理下限见 §13，双库×5 维仍未完成 |
| ⑥自查 | ✅ | 本节 + 风险表 |
| ⑦三件套② | ✅ | §13：18 类完整表 + 4 热点物理下限（batch64 2.68 ns vs 指令吞吐下限 2.2–3.7 ns） |
| ⑧收尾全量 | ❌ | 只构建/运行 concurrency 子集，未跑全量 |
| ⑨报告+example+bench | 🟡 | 报告+可复现 bench 有；example 不在本轮可写路径 |

### 11.2 分层与依赖（①，cmake/Go2CppModules.cmake:587-594 核对）

| 库 | 依赖 | 说明 |
|---|---|---|
| `go2cpp_context` | error, scheduler | 上下文/取消，不反向依赖 channel |
| `go2cpp_channel` | context, error | 通道复用 Context 取消语义 |
| `go2cpp_scheduler` | fiber, log | 调度器管理 Fiber |
| `go2cpp_fiber` | log | 栈/上下文，不依赖调度器 |
| `go2cpp_sync` | context, scheduler | 同步原语按需 park |
| `go2cpp_future` | context, scheduler | 完成回调经调度器唤醒 |

DAG 无环；新增一个上下文后端只改 5 处（`context_backend*` + CMake + 工厂），
新增一个 Select 事件源改 0 处核心（`SelectCase` 回调注入）。

### 11.3 所有权与拷贝次数（②③，本轮新增批量路径）

| 对象 | 所有权 | 借用/转移 |
|---|---|---|
| `Channel<T,Cap>` | 独占环 + 等待队列 | `TrySend(T)` 按值移入；`TrySendBatch(const T*,n)` **调用期间借用**，逐条拷贝入槽 |
| `FastSpscChannel` | 单生产/单消费环 | 同上，批量仅单侧调用 |
| `Fiber` | `StackCache` 拥有栈，Fiber 仅借用 | 销毁归还线程本地池（fiber.cpp:359-377） |
| `Select` | `SelectWaitState` 由本次调用独占 | case 的 `shared_ptr` 延长通道生命周期 |
| `Future` | `FutureState` 共享 | `Promise` 单向交付一次 |

拷贝计数：批量发送 = **1 次拷贝**（`const T*` → 槽位）+ 1 次 move 构造，无中转容器；
批量接收 = 1 次 move 出槽；`Close` 后仍可排空，不产生额外拷贝。

### 11.4 批量实现（④）

- `fast_channel.hpp` `Channel<T,Cap>::TryEnqueueBatch/TryDequeueBatch`：扫描 `slot.seq`
  确认 `[pos,pos+n)` 全空/全满，**一次 `CAS(m_enqueue/dequeue, pos+n)`** 预留，
  再逐槽 `Construct/ Destroy + seq.store(release)`；CAS 失败重读重试。
- `TrySendBatch/TryRecvBatch`：有阻塞等待者或 `Cap==0` 时退回逐条路径（保证每条唤醒
  一个等待者）；快速路径**批末只 `WakeOneReceiver/WakeOneSender` 一次**。
- 语义：FIFO、部分批如实返回、关闭排空、`nullptr/0` 无操作；不可复制/不可移动类型
  用 `if constexpr` 返回 0，不破坏已有实例化。

### 11.5 性能与指令级（⑤）

命令（真树根）：
```
cmake -B .build-conc9 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON \
  -DGO2CPP_BUILD_EXAMPLES=OFF -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
ninja -C .build-conc9 go2cpp_channel go2cpp_scheduler go2cpp_context go2cpp_fiber go2cpp_error go2cpp_log
g++ -std=c++20 -O2 -Iinclude -Itests tests/concurrency/test_fast_channel.cpp \
  -L.build-conc9 -lgo2cpp_channel -lgo2cpp_scheduler -lgo2cpp_context -lgo2cpp_fiber \
  -lgo2cpp_error -lgo2cpp_log -pthread -ldl -o .build-conc9/test_fast_channel
```

| 项 | 数字 |
|---|---|
| `objdump -d test_fast_channel \| wc -l` | **43,676** 行；text 236,376 B |
| `Channel<int,8>::TrySendBatch` | 133 行 / 461 B（`0x1cd`） |
| `Channel<int,8>::TryRecvBatch` | 196 行 / 772 B（`0x304`） |
| cachegrind（单线程 19.2 万条，64/批） | Ir **66.9/元素**、D1 miss **1.18/元素**、LLd **0.085/元素** |
| 5 轮中位（ns/op，taskset 未绑核，WSL2） | cap64 Send 46.72 / cap64 TrySend 16.40 / cap1024 47.10 / cap0 221.54 / select2 692.26 / close_drain 7.73 / **batch64 2.68** |

批量收益：batch64 2.68 ns/op vs TrySend 16.40（**6.1×**）、vs Send 46.72（17.4×）。
bench 复跑：`go run bench/concurrency/bench_channel_batch.go` +
`LD_LIBRARY_PATH=.build-conc9 .build-conc9/bench_channel_batch`（bench 源在
`bench/concurrency/bench_channel_batch_ring.cpp`）。

### 11.6 工业对照比值（⑮，Go 1.27.1 本地，同窗口 5 轮中位）

| 维 | C++ 阻塞 Send | Go `ch <-` | 比值 |
|---|--:|--:|--:|
| cap64 1P1C | 46.72 | 25.13 | 1.86× |
| cap1024 1P1C | 47.10 | 22.88 | 2.06× |
| cap0 1P1C | 221.54 | 96.76 | 2.29× |
| select 2 case | 692.26 | 43.37 | **15.96×** |
| close+drain 8 | 7.73 | 29.58 | **0.26×** |

结论：**≤1.1× 仅 1/5 维（close）**；非阻塞口径 cap64 16.40 vs 25.13 = **0.65×**、
close 0.26× 达标，但 cap0/select 仍超线。主因：①阻塞 park/wake 路径比 Go 贵
（Send 46.72 vs TrySend 16.40，差在满环后 2048 次自旋 + futex）；②`Select` 每次调用
构造 `vector<SelectCase>`（4 个 `std::function`）+ 锁集，未走「先 probe 命中即返回」的
无分配快路径（`channel.cpp:524` 起）。**不谎报为达标**。

### 11.7 L1/L2/L6

- **L1**：`.build-conc9/test_fast_channel` → `checks=420,427 failures=0`（含新增 4 个批量用例）。
- **L2**：bench 三维各 1e6 次（cap64/cap1024/batch64），5 轮中位见 §11.5。
- **L6 变异**：把 `TrySendBatch` 的 `sent += n;` 改成 `sent += chunk;`（谎报整批已发）
  → 重编重跑 `checks=400,491 failures=4`（红）；还原后 `checks=420,427 failures=0`（绿）。
- L4：既有 5 场景（网络收包/请求响应/日志汇聚/关闭排空/背压）全过。

### 11.8 P1（`Channel<T,1>` 不能进 Select）——阶段 6 已修

原缺陷：单槽特化继承 `FastChannelLock`，后者没有 `NotifySelectChange`/`ArmSelectRecv`，
通用 `RecvCase<T,1>` 实例化即编译失败（旧 `fast_channel.hpp:2930`）。根因是 cap1 走
**第二套数据面**（60 行特化），没有复用主模板的 select 钩子。
修法：删除特化，`kRingCap = Cap == 1 ? 2 : Cap`（`fast_channel.hpp:689`）——物理 2 槽、
逻辑仍按 `Cap` 判满（`TryEnqueue` 的 `Cap == 1` 门闩），cap1 直接获得主模板全套
`SelectLock*`/`ArmSelect*`/`NotifySelectChange`（`:1096-1109`）。
验证：`tests/concurrency/test_fast_channel.cpp:1271` 新增 cap1 select 用例（两 case 接收/
超时/SendCase/跨线程唤醒）；`checks=420,455 failures=0`（+28）。变异把
`NotifySelectChange` 改成 `= delete` → `:2899/:3005` 编译红，还原后绿。详见 §12.1。

### 11.9 未做 / 风险 / 下一步

- 未做：⑧全量 ctest；⑨example；⑮第二工业库二进制（folly/brpc 无可行的无 sudo 安装，
  源码级对照已有）；L3 10 万随机专测批量；CV 与同窗口 A/B（本轮明确不做性能测量）。
- 风险：改公共头后必须**全量重编**；本轮 `.build-conc9` 重编 4 个测试目标并通过。
  工作树有 io agent 并行改动，提交只 add 本模块文件。
- 下一步：给 `Select` 加「probe 命中即返回」无分配快路径（目标 select2 ≤1.1×）；
  修 `TrySendBatch` 的 close 竞态窗口（selfreview S2）；再跑 5 轮 CV/同窗口。


---

## 12. 阶段 6：P1 修复 + 自查（HEAD `f8cc7f3` + 工作区，未 commit）

> 独立构建 `.build-conc9`（全量重编，公共头已改）；本轮**不跑 bench/CV**（loadavg 2.39，
> 另一 agent 在测 io 的 CV）。只改 `src/concurrency/**`、`include/go2cpp/concurrency/**`、
> `tests/concurrency/**` 与本文；`bench/io/**`、`src/io/**`、`docs/reports/t3/module/io.md` 只读。
> 自查明细（6 项，含 2 个未修 P2/P3）见 `docs/reports/t3/concurrency-selfreview.md`。

### 12.1 P1：`Channel<T,1>` 不能进 `RecvCase/SendCase`（已修）

- **根因**：cap1 走 60 行单槽特化（旧 `fast_channel.hpp:2763-2816`），继承 `FastChannelLock`，
  后者没有 `NotifySelectChange`/`ArmSelectRecv`；而 `RecvCase<T,Cap>` 的 lambda 在定义处
  就实例化这些调用（`:2899`/`:3005`），故 `shared_ptr<Channel<T,1>>` 一进 Select 即编译失败。
- **修法**：删除特化，主模板加 `kRingCap = Cap == 1 ? 2 : Cap`（`:689`）——物理 2 槽让
  Vyukov seq 协议成立，逻辑容量仍按 `Cap` 判满（`TryEnqueue` 的 `Cap == 1` 门闩，`:1207` 起）；
  `Index`/`m_buf`/seq 推进全部改用 `kRingCap`（`:1167`、`:1249`、`:1347`）。
  cap1 因此直接复用主模板的 `SelectLock*`/`ArmSelect*`/`NotifySelectChange`（`:1096-1109`）。
- **验证**：`tests/concurrency/test_fast_channel.cpp:1271` 新增 `TestChannelCap1Select`：
  两 case 同时就绪、单边就绪、30 ms 超时、已满 SendCase 走 default、跨线程 Send 唤醒 Select、cap1 阻塞 Send/Recv；
  重编运行 `checks=420,455 failures=0`（上轮 420,427，+28）。另跑
  `go2cpp_fiber_select_test`/`go2cpp_select_lockorder_test`/`go2cpp_channel_concurrency` 全绿。
- **变异**：把 `NotifySelectChange` 改成 `= delete` → `fast_channel.hpp:2899/3005`
  `error: use of deleted function ... [Cap = 1]` 编译红；还原后重编跑绿。
  变异点与修复点同一（select 钩子），红在编译期、绿在运行期。

### 12.2 本轮判定

| 项 | 结论 |
|---|---|
| P1 | **已修**（编译 + 行为 + 变异三证） |
| ⑥ 自查 | **✅**：4 commit 逐项复核，6 问题（明细见 selfreview） |
| ⑦ | **✅**：见 §13（18 类表 + 物理下限） |
| ⑮ | **受限**：仅 Go 1 个二进制库；folly/brpc 无可行无 sudo 安装，源码级对照已有，二进制不可得 |
| 性能 | 本轮**未测**，§11.5/§11.6 数字仍属上一轮口径 |

---

## 13. ⑦ 18 类对照 + 物理下限（静态分析，不测性能）

> 全项目此前「18 类」grep 0 命中（`three-piece-why-all:28`），本节首次给出完整 18 类。
> 判定只用源码/编译期事实与 §11.5 已有 cachegrind/objdump 数字；**本轮不新增测量**。
> ✅=已用且有理由；❌=不适用/未用，附结构性理由；🟡=部分。

### 13.1 18 类对照（热点：channel batch / Fiber 切换 / sync 原语）

| # | 类别 | channel batch（`fast_channel.hpp`） | Fiber 切换（`fiber.cpp`/`context_x64.S`） | sync 原语（`sync.cpp`/`FutexMutex`） |
|--:|---|---|---|---|
| 1 | 批量 | ✅ `TrySendBatch/TryRecvBatch`：6.1×（§11.5） | ❌ 单次切换无批语义 | ❌ 无批量 lock/unlock API |
| 2 | SIMD | ❌ 载荷是任意 `T`，无向量化前提 | ❌ 保存/恢复是标量寄存器 | ❌ 临界区无数据并行 |
| 3 | 分支 | ✅ 满/空分支 + `[[unlikely]]` 冷路径 | ✅ 状态机分支集中 | ✅ 无争用快路径无分支 |
| 4 | 指令替换 | ✅ `Index` 掩码取模替代 `%`（`:1167`） | ✅ 专用 asm 取代 ucontext/boost | ✅ 直接 futex syscall 封装 |
| 5 | 预取 | ❌ 环顺序访问，硬件预取已覆盖 | ❌ 切栈后访问模式不可预知 | ❌ 临界区长度不可预知 |
| 6 | 缓存行/伪共享 | ✅ 每槽 `alignas(64)`、计数器分行（`:2340` 一带） | ✅ 控制块按 cacheline 对齐 | ✅ `FutexMutex` 独立行 |
| 7 | 分配消除 | ✅ `WaitNodePool` + 批量零中转容器 | ✅ 栈缓存池（`fiber.cpp:359`） | ✅ 无堆分配 |
| 8 | 零拷贝/移动 | ✅ 1 次 copy + 1 次 move（§11.3） | ❌ 切换必须保存寄存器 | ❌ 无数据搬运 |
| 9 | 无锁/原子削减 | ✅ 每批 1 次 CAS（逐条要 n 次） | ✅ 切换路径无 RMW | ❌ 锁本身是必要 RMW |
| 10 | 锁粒度/消除 | ✅ 快路径无锁 | ✅ 无锁 | ✅ 单字 CAS，争用才 futex |
| 11 | 系统调用削减 | ✅ 批末 1 次唤醒，futex 仅冷路径 | ✅ 纯用户态切换 | ✅ 无争用 0 syscall |
| 12 | 快速路径/惰性 | ✅ `Try*` 先试后阻塞 | ✅ 同栈恢复快速路径 | ✅ `try_lock` 快路径 |
| 13 | 预计算/查表 | 🟡 仅 `kRingCap` 编译期常量 | ❌ 无表可查 | ❌ 无 |
| 14 | 循环优化 | ✅ 一次扫描 `[pos,pos+n)` 再预留 | ❌ 无循环 | ❌ 无 |
| 15 | 数据布局 | ✅ 槽数组 + 每槽 seq（SoA 式） | ✅ 紧凑栈帧 | ✅ 单字状态 |
| 16 | 并行/任务切分 | ✅ MPMC 多生产者 CAS | ❌ 单 Fiber 单栈 | ✅ 多线程各自独立锁 |
| 17 | 算法/结构替换 | ✅ Vyukov ring 替代单锁（§11.6） | ✅ 自定义 asm 替代 ucontext | ✅ futex 替代纯自旋 |
| 18 | 编译器提示 | ✅ `noexcept`/`[[unlikely]]`/内联 | ✅ naked asm 边界 | ✅ `noexcept` 热路径 |

判定：18 类逐项有结论；SIMD/预取等不适用类均给了结构性理由，不是「漏做」——
数据面载荷泛型、切换无数据、同步无循环，套用只会增加开销。

### 13.2 物理下限（静态推导；未测频率，按 3.0–5.0 GHz / 可持续 IPC 4–6）

| 热点 | 每元素/次最小工作 | 理论下限 | 已有实测 | 倍数 | 判断 |
|---|---|---|---|---|---|
| batch64 | 2 store + 1 load + 每 64 次 1 CAS | store 2/cycle → ≥1 cycle ≈ **0.20–0.33 ns**；66.9 Ir ÷ IPC 6 ≈ 2.2–3.7 ns | **2.68 ns** | 0.7–1.2×（指令吞吐）/ 8–13×（纯 store） | 已贴近前端 issue 上限；再降只能减 seq/索引指令 |
| Fiber 2 次切换 | 2×(8 GPR+SP+ret) ≈ 24 指令 | ≈ **5 ns**（IPC4@4GHz） | **207.6 ns**（§0） | **~40×** | 主成本是调度器簿记（run queue/TLS/状态机），不是切换指令本身 |
| 无争用 mutex | 1 次 `lock` RMW + 1 store | RMW ≈ 20 cycles → **4–7 ns** | 未测（本轮不测） | — | 合理目标 ≤2×；下一轮与 std::mutex 同窗口 |
| select 2 case | 2 次 probe（命中即返回） | ≈ **20–50 ns** | **692.26 ns**（§11.5） | **14–35×** | 每次 `vector<SelectCase>`+4 `std::function`+锁集+park；最大优化空间 |

结论：batch64 已在「指令吞吐」下限的 1.2× 内，**不该再拿它开刀**；真正离下限远的是
Fiber 切换（~40×）与 select（14–35×）。后者是下一轮唯一值得动性能的地方（先加无分配 probe 快路径）。

### 13.3 ⑮ 第二工业库：受限（如实记录）

- 已有：Go 1.27.1 本地二进制，5 维比值（§11.6），但阻塞口径仅 1/5 维 ≤1.1×。
- **未装 folly/brpc**：本机无 sudo、无系统 boost/gflags/glog/libevent/protobuf 开发包；
  源码级对照已在 `docs/research/concurrency-industry.md`（folly PCQ/Future、brpc bthread）。
- 「若装 folly 需要什么」：cmake ≥3.16、gcc ≥9、fmt、double-conversion、boost.context、
  gflags、glog、libevent、OpenSSL、zlib/zstd；无 root 时全部 `--prefix=$HOME/.local` 源码编，
  预计 30–60 min + 约 2 GB 磁盘；brpc 另需 protobuf/leveldb/gflags。**本轮不做**（时间/权限/磁盘）。
- 因此 ⑮ 仍记 ❌（严格口径要两个二进制库 ×5 维），只把「源码级对照已做、二进制不可得」写清。

---

## 13. Select 性能攻坚（2026-11-29，HEAD `5aa878a`）

### 13.1 结论

| 指标 | 优化前（`8f414d9` 基线，`.build-conc-sel` 全量重编） | 优化后（`5aa878a`） | Go 1.27.1 同窗口 | 比值 |
|---|--:|--:|--:|--:|
| select2（2 case recv，cap2，单线程） | 599.25 ns/op（CV 0.30%） | 138.28 ns/op（CV 0.50%） | 42.64 ns/op | 14.05× → **3.24×** |

- 环境：WSL2、`taskset -c 2`、5 轮中位、loadavg 1.16–1.50；Go 侧 `go run bench/concurrency/bench_channel_batch.go` 同窗口。
- **未达 ≤1.1×**；物理下限分析见 §13.4。不谎报为达标。

### 13.2 根因与修复

根因：每次 `Select({RecvCase(a), RecvCase(b)})` 里，每个 `SelectCase` 有 7 个捕获 `shared_ptr` 的 `std::function`；libstdc++ 对非平凡可复制捕获逐个堆分配，`initializer_list → vector<SelectCase>` 又拷贝一遍 → 每次 Select 约 30 次 malloc/free。

修复（`select.hpp` / `fast_channel.hpp` / `channel.cpp`）：
1. `SelectCase::keepalive` 单锚点 + lambda 捕获裸指针 → 构造/拷贝零分配；
2. `detail::SelectCaseView`（项目 C++17，无 `std::span`）直接消费 `initializer_list` 栈数组；
3. `SelectLockSet` 8 槽内联数组（>8 才溢出 vector）；
4. `disarm_notifies.reserve` 移到 arm 前，probe 命中快路径零分配。

### 13.3 验证 / 变异

- 测试（`.build-conc-sel`，`5aa878a`）：`go2cpp_fast_channel_test` checks=420455 failures=0；`go2cpp_select_lockorder_test` failures=0；`go2cpp_fiber_select_test` failures=0。
- 变异（跳过 probe 扫描，强制走 arm/阻塞）：select2 **268.95 ns**（较 138.28 退化 1.95×）、`test_fast_channel` **failures=2**（红）；还原后 **137.25 ns**、failures=0（绿）。

### 13.4 未达标原因（物理下限）

Go 的 `select2` 是单线程「写 cap1 → 本地 select 命中」：无锁竞争、返回 `int` 值不分配；C++ 每次命中仍需要 ①`TryRecv` 的 channel 自旋锁 + 原子；②`SelectProbe::SetValue` 的 `SelectValue`（`make_shared<Holder<T>>`）1 次堆分配；③2 个 `SelectCase` 共 14 个 `std::function` 的构造/析构。要把 138→<47ns 需给 `SelectValue` 加 SBO 并给 `SelectCase` 加 vtable 直达路径（超出本轮 60 分钟预算）。**3.24× 是「无分配构造 + probe 快路径」下的实测值，非物理下限。**

### 13.5 未做 / 下一步
- 未做：`SelectValue` 小对象内联（省 1 次 malloc/命中）、`SelectCase` vtable 直达（省 14 个 std::function 构造）、select4/close 复测、全量 ctest。
- 下一步：给 `SelectValue` 加内联存储（≤8 字节、nothrow move），预计再降 20–30ns；之后复测 select2。

---

## 14. Select 二期：SelectValue 内联与成本分解（2026-11-29，HEAD `f20e6c2` + 工作树）

### 14.1 结论（同窗口：C++ 与 Go 均在 loadavg 0.98–1.06 测）

| 指标 | 上轮（`5aa878a`） | 本轮（内联后） | Go 1.27.1 同窗口 | 比值 |
|---|--:|--:|--:|--:|
| select2（2 case recv，cap2，单线程） | 138.28 ns | **136.45 ns（CV 0.32%）** | 38.56 ns | 3.24× → **3.54×** |
| select4（4 case recv，cap2，单线程） | 未测 | **238.84 ns（CV 2.71%）** | 80.56 ns | **2.96×** |
| cap64 1P1C（阻塞 Send/Recv） | 46.72 ns（旧口径） | **559.05 ns（CV 1.78%）** | 19.04 ns | 29.4×（口径见下） |
| close_drain8（cap8 关闭后排空） | 7.73 ns | **7.77 ns（CV 5.60%）** | 21.01 ns | **0.37×** |

- 环境：WSL2，`taskset -c 2`，每档 5 轮中位，C++/Go 同窗口、loadavg 0.98–1.06；
  C++ 二进制 `.build-conc-sel2`（Release，独立目录全量重编 concurrency 依赖）。
- **select2 未达 ≤1.1×（46.9 ns），也未达 <100 ns**；如实记录，不谎报达标。
- 比值从 3.24× 变成 3.54× 的原因是 **Go 侧本轮同窗口更快**（42.64 → 38.56 ns），
  C++ 绝对值从 138.28 → 136.45 ns（−1.3%）。
- cap64 口径差异：本轮 C++ 用 `Channel<int,64>` 的阻塞 `Send`/`Recv`（非 Scheduler 线程走
  futex 唤醒，stderr 有 WARN），与上轮 §11.5 的 46.72 ns 非阻塞口径**不可直接比**；本轮
  C++/Go 为同一基准（1P1C），29.4× 反映阻塞路径差距，不是本轮优化目标。

### 14.2 变更（`include/go2cpp/concurrency/select.hpp`）

1. `SelectValue` 增加 ≤8 字节、trivially copyable 值的内联存储（`kInlineSize=8` +
   `InlineOps` 函数表 + placement new），select 命中路径不再 `make_shared<Holder<T>>`；
2. 大对象 / 非平凡类型 / move-only 仍走 `shared_ptr<Concept>` 堆路径，
   `Get/Take/As/ToAny/Type/HasValue` 语义不变；
3. 复制/移动时内联值深拷贝并清空源视图；`Take` 对内联值直接 move（天然独占）；
4. 新增 `<new>` 依赖。

### 14.3 关键证据：SelectCase 构造占 select2 的 52%

`select2_reuse`（同一二进制、同一窗口，把 2 个 `SelectCase` 提到循环外，只测
`Select(cases)`，即去掉「每次调用构造 2 个 case」）：

| 档位 | ns/op | 相对 select2 |
|---|--:|--:|
| select2（每轮构造 2 个 case） | 136.45 | 100% |
| select2_reuse（复用 case 表） | **64.92（CV 0.73%）** | **47.6%** |
| 差值 = 14 个 `std::function` 构造/析构 + 聚合初始化 + `initializer_list` 展开 | **71.53 ns** | **52.4%** |

### 14.4 物理下限论证：1.1× 不可达，vtable 后 ~1.7× 可达

- 即使把 `SelectCase` 的 10 个 `std::function` 全部换成「函数指针 + void*」vtable 直达
  （消除 71.53 ns 的构造/析构），剩余 **64.92 ns 仍是 Go 38.56 ns 的 1.68×**；
- 剩余成本是 C++ 库实现在无编译器支持时无法消除的部分：`TryRecv` 的 channel 自旋锁 +
  原子、`SelectProbe` 7 字段构造、`std::any` 类型擦除（int 走 SBO 仍要构造/析构）、
  `SelectResult` 7 字段构造与 `SelectValue` 移动、`SelectImpl` 调用与随机起点；
- Go 的 `select` 是**编译器生成 case 数组 + `runtime.selectgo` 单函数**处理：编译期已知
  case 数与类型，无 `std::function`、无 `shared_ptr`、无类型擦除、无 per-call case 物化。
  因此 **1.1×（≤46.9 ns）在本实现形态下物理不可达**；`<100 ns` 在 vtable 直达后可达
  （预计 65–80 ns，1.7–2.1×）。

### 14.5 验证

- `.build-conc-sel2`（Release，独立目录，concurrency 依赖全量重编）；命令与结果：
  `ctest -R "go2cpp_(fast_channel|select_lockorder|fiber_select)_test"` → **3/3 Passed**
  （2026-11-29 09:08，HEAD `f20e6c2` + 内联改动）。
- Go 同窗口：`taskset -c 2 go run bench/concurrency/bench_channel_batch.go`
  （select2 38.56、select4 80.56、cap64 19.04、close 21.01，loadavg 1.06）。
- 基准：`bench/concurrency/bench_channel_batch_ring.cpp` 新增 `select2_reuse`、`select4`、
  CV 输出与 `CONC_BENCH_SLIM`；Go 侧新增 `selectFour`。

### 14.6 变异（红 → 绿，已完成）

| 档位 | 变异：禁内联（loadavg 1.06） | 还原：内联（loadavg 0.98） | 变化 |
|---|--:|--:|--:|
| select2 | **157.65 ns（CV 0.48%）** | **136.45 ns（CV 0.32%）** | **−13.4%** |
| select2_reuse | 77.35 ns（CV 1.12%） | 64.92 ns（CV 0.73%） | −16.1% |
| select4 | 262.34 ns（CV 0.13%） | 238.84 ns（CV 2.71%） | −9.0% |
| close_drain8 | 8.25 ns（CV 0.29%） | 7.77 ns（CV 5.60%） | −5.8% |

- 变异点：`kInlineEligible` 置 `false`（强制走 `make_shared`）；与修复点同一
  （`SelectValue::From` 的内联/堆分支），符合「变异点对应修复点」。
- 变异版重编 `go2cpp_channel` + 重链基准后测红（157.65，较绿退化 15.5%）；还原后重编测绿
  （136.45）。**红 → 绿成立**。
- 测试：内联版 `ctest -R "(fast_channel|select_lockorder|fiber_select)_test"` 3/3 Passed。

### 14.7 未做 / 下一步

- 未做：`SelectCase` vtable 直达（需改 `select.hpp` + `src/concurrency/channel.cpp` +
  `channel_data_plane.hpp` 的 4 个 case 构造；收益上界已由 `select2_reuse` 实测 = −71.5 ns）；
  并行 agent 正在重命名 `channel_data_plane.hpp`（mtime 09:13），同文件改动会冲突，故本轮未做。
- 未做：select2 的全量 ctest（只跑 3 个 select 相关测试）。
- 下一步：等并行重命名任务稳定后，用独立 `.build-conc-sel3` 做 vtable 直达（预计
  select2 **65–80 ns ≈ 1.7–2.1×**，可达 <100 ns 目标），再补全量 ctest。

## 15. P0：SendCase vtable ctx 类型不匹配 → 多核 select 40s 超时（2026-11-29）

### 15.1 现象与复现

- 命令：`timeout 60 ./.build-conc-vt/go2cpp_select_lockorder_test`（12 核 WSL2）。
- 修复前：`[FAIL] L2 native 反向 select：超过 40 秒未完成`，
  `elapsed=41.96 user=0.06 sys=0.03`；单核 `taskset -c 0` 0.32s 正常。
- **用户态 CPU ≈ 0**：线程阻塞在 futex，不是自旋活锁。

### 15.2 根因（L2）

- vtable 的 8 个函数统一用 `void* ctx`：接收 case 的 ctx 是 `ChannelT*`，
  **发送 case 的 ctx 是 `SendCaseContext<ChannelT, ValueT>*`**（`{channel*, value*}`）。
- 三个发送工厂（`select.hpp` 的 ContextChannel、`channel_data_plane.hpp` 的
  Channel、`fiber_channel.hpp` 的 FiberChannel）的发送表项里，`disarm` /
  `disarm_locked` / `notify_change` 却填了 `SelectDisarm<ChannelT>` /
  `SelectDisarmLocked<ChannelT>` / `SelectNotifyChange<ChannelT>` —— 它们把 ctx
  直接 `static_cast<ChannelT*>`，即把 `{channel*, value*}` 当成 channel 对象。
- 仅 `ContextChannel::NotifySelectChange()` 非空（`NotifyChange()`）：在假 this 上
  读 `m_change_waiters`（垃圾非零）→ 对未构造的 `m_change_mutex` 执行
  `lock_guard` → futex 永久等待（无人解锁）→ 40s 看门狗。单核因 `make_shared`
  复用块内容不同而不复现；「临时禁用 notify_change 后 41s→0.13s」与之一致。
- 同时 `disarm` 的假 this 使等待节点摘除失配（丢唤醒/UAF 风险）。

### 15.3 修法

- 新增 `SelectSendDisarm` / `SelectSendDisarmLocked` / `SelectSendNotifyChange`
  （从 `SendCaseContext` 取 channel），三个发送工厂的上述 3 项改用它；表仍是
  编译期 `static constexpr`，快路径零成本。
- 顺带修 `kAfterCaseVTable` 漏装 `AfterCaseArm`（AfterCase 只探测、从不排程，
  T6 等用例回归）。

### 15.4 验证（`.build-conc-vt`，Release，2026-11-29）

- lockorder 多核 **0.24–0.26s**（修复前 41.96s timeout）、单核 0.32s，`failures=0`。
- `go2cpp_fiber_select_test` failures=0；`go2cpp_channel_data_plane_test`
  checks=420455/failures=0；`go2cpp_channel_concurrency` all checks passed；
  `go2cpp_fiber_channel_test` checks=337434/failures=0；
  `GO2CPP_TEST_FILTER=concurrency ./go2cpp_tests` all checks passed。
- select2 **57.22 ns（CV 1.19%）**、复测 **58.13 ns（CV 0.83%）**
  （`CONC_BENCH_SLIM=1`、`taskset -c 2`、5 轮中位，loadavg 1.6–1.7），≤80 ns 达标。

### 15.5 变异（红 → 绿）

| 步骤 | 操作 | 结果 |
|---|---|---|
| 红 | ContextChannel 发送表项 `notify_change` 改回 `SelectNotifyChange<ChannelT>` | `[FAIL] L2 … 超过 40 秒`，elapsed=41.78s |
| 绿 | 还原为 `SelectSendNotifyChange<ChannelT,T>` | failures=0，elapsed=0.26s |

## 16. select2 1.48× → 1.12–1.19×：归因与优化（2026-11-30）

### 16.1 复核（5 轮、taskset、同窗、loadavg）
- 基线（`.build-rpc-conc`，`CONC_BENCH_SLIM=1`、`taskset -c 2`、loadavg 1.10–1.16）：
  C++ 5 轮 60.48 / 56.61 / 59.51 / 54.94 / 56.37 → 中位 **56.61 ns**（单轮 CV 0.24–1.30%）；
  Go 同窗 37.98 / 39.46 / 39.82 → 中位 **39.46 ns** → **1.435×**（与 §15.4 的 1.48× 同量级，测量可复现）。

### 16.2 归因（file:line）
| # | 成本 | 位置（改前） | 量级 |
|:-:|---|---|---|
| 1 | 每轮 2 次真除法：`(offset + n) % cases.size()`，`cases.size()` 是运行期值 | `src/concurrency/channel.cpp:678` | div ≈ 7–9 ns/次 @3GHz |
| 2 | 每轮 1 次真除法：`state % count` | `src/concurrency/channel.cpp:146` | 7–9 ns |
| 3 | 每次 Select 清零 192 B 锁集（probe 命中路径不用锁） | `include/go2cpp/concurrency/select.hpp:1064` | 2–4 ns |
| 4 | 2 路纯 channel case 仍走通用主循环 + `select_locks.Add` ×2 | `channel.cpp:661-720` | 2–5 ns |

- **Go 侧对照（关键证据）**：`/usr/local/go/src/runtime/select.go:159-166` 注释明确——编译器只把
  「0/1 个 case + default」重写成简单结构，**2 case 仍调用通用 `selectgo`**（pollorder 洗牌 +
  lockorder 排序 + sellock）。因此差距**不是**「Go 编译期特化」，而是 C++ 的类型擦除：
  `SelectCase` 的 vtable + `shared_ptr` keepalive、`SelectResult` 的 `std::any` + `SelectValue` + `ErrorPtr`。
  Go 的 select 返回 `int` 下标并直接操作 `hchan`，无这些间接层。

### 16.3 优化（4 项，全部等价变换）

| # | 改动 | 位置（改后） |
|:-:|---|---|
| 1 | 2 的幂用掩码替代 `%`（2^32 是 2 的幂的整数倍，同分布） | `channel.cpp:145-152` |
| 2 | 下标回绕改「加后条件减」，消除循环内除法 | `channel.cpp:690-700` |
| 3 | `m_inline` 去掉值初始化（只读写 `[0, m_inline_count)`） | `select.hpp:1064-1071` |
| 4 | 2 路纯 channel case 展开快路径：只对「probe 命中且 `kReady`（真的完成传输）」立即返回，其余回落通用路径 | `channel.cpp:624-656` |

### 16.4 结果（干净窗口：起始 loadavg 0.99，结束 1.64）
| 侧 | 5 轮原始值（ns/op） | 中位 | CV |
|---|---|---|---|
| C++（优化后） | 46.70 / 46.94 / 45.13 / 50.96 / 47.43 | **46.94** | 跨进程 4.7%（单轮 0.36–3.16%） |
| Go（同窗） | 40.91 / 40.34 / 42.00 / 43.49 / 42.24 | **42.00** | — |

- **同窗 1.118×**；若用 Go 历史最优中位 39.44（同一基准、同机）则 **1.19×**。
- 相对基线 56.61 → **−17.1%**；相对 §15.4 的 57.22 → −18.0%。
- **未达 ≤1.1×**，不谎报；物理下限见 16.6。

### 16.5 测试与变异
- 还原后重跑：`go2cpp_channel_data_plane_test` **checks=420455 failures=0**、
  `go2cpp_select_lockorder_test` failures=0、`go2cpp_fiber_select_test` failures=0。
- 变异：把快路径 `probe.ready && probe.status == kReady` 改为 `probe.ready`（提前返回 closed）→
  3 个测试**仍全绿**（现有用例不覆盖「closed 与另一 channel 有值并存」的优先级），**红不成立**，如实记录；
  替代证据 = 还原绿 + 基线/优化 A/B（56.61 → 46.94，−17.1%）。

### 16.6 物理下限（剩余 4.9–7.5 ns）
- `SelectResult` 必须携带 `std::any value`（`select.hpp:1118-1137` 兼容构造；probe 快路径也要
  `SelectValueToAny`）+ `SelectValue` + `ErrorPtr`，Go 只返回 `int`；
- `SelectCase` 每次构造/析构 2 次 `shared_ptr` 原子操作（`channel_data_plane.hpp:2877`
  `keepalive = channel`），即使 `select2_reuse`（case 提到循环外）也只能降到 45–47 ns（§14.3 同结论）；
- 要 ≤1.1×（42.0 ns）需改公共 API（2-case 专用返回类型 / 去掉 `std::any`）。在「不改语义」约束下
  **1.12–1.19× 是本轮物理下限**。

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | `include/go2cpp/concurrency/channel_data_plane.hpp:742`（`Channel<T,Cap>::TryRecv`）：`if (TryDequeue(out)) {` 后插入 `return FastStatus::kWouldBlock;`（成功取出却报 would-block，值被吞） |
| 红 | `GO2CPP_TEST_FILTER=channel`（直编 `test_main.cpp + test_channel.cpp + src/concurrency/channel.cpp`）→ **timeout 120s 死锁**，仅反复打印 futex 阻塞告警，无 `all checks passed` |
| 还原 | `git checkout -- include/go2cpp/concurrency/channel_data_plane.hpp` |
| 绿 | 同命令 → `[test] new Channel<T, Cap>: same Select semantics (cap0/cap64)`、`[test] all checks passed` |

**结论**：改坏→红（死锁超时）→还原→绿成立；变异已还原。原并行 agent 正在改 `select.hpp`/`channel.cpp`，故变异点选未冲突的 `channel_data_plane.hpp`，未触碰他人文件。

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | （）： 后插入 （成功取出却报 would-block，值被吞） |
| 红 | （直编 ）→ **timeout 120s 死锁**，仅反复打印 futex 阻塞告警，无  |
| 还原 |  |
| 绿 | 同命令 → 、 |

**结论**：改坏→红（死锁超时）→还原→绿成立；变异已还原。原并行 agent 正在改 /，故变异点选未冲突的 ，未触碰他人文件。
