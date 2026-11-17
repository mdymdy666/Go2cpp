# concurrency 模块三阶段审查（大任务 3 · 重做版）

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
| 修正 7 篇文档的基线/默认值/API 名称/示例/测试命令/性能口径 | `docs/modules/channel.md`、`fiber.md`、`scheduler.md`、`sync.md`、`timer.md`、`select-semantics.md`、`concurrency-usage.md` | `git diff -- docs/modules`（仅这 7 篇；同目录 network 系文档改动属于并行任务，未触碰） |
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
