# debug 模块三阶段审查（大任务 3 · 重做版）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> **审查对象**：`include/go2cpp/debug/`（14 个头文件，5,835 行）、`src/debug/`（4 个实现，
> 11,364 行）、`tests/debug/`（25 个 `.cpp` + 6 个 `.sh` + 2 个 `.py`，合计 11,907 行）、
> `docs/modules/debug.md`（审查前 471 行，修正后 476 行）、`docs/replay-service.md`（修正后 591 行）。
> **真树**：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）。
> **分支 / HEAD**：`feat/isolated`；审查与全部实测在 `a59b17f`（2026-11-17）工作树上完成。
> **独立构建**：`.build-t3-debug`（Release + tests；完整命令见 §1.4），1103 个目标全部构建成功，
> 生成 295 个 ctest 用例；另建 `.build-t3-debug-on`（`-DGO2CPP_DEBUG_DUMP=ON`，只编译
> `go2cpp_debug_event`）用于开/关对照。**未使用** `.build-p204`，**未 commit**。
> **代码所有权**：`src/debug` 与 `include/go2cpp/debug` **只读**；本次只改报告、两份模块文档，
> 未改源码、未改 CMake、未新增 examples。

---

> **时效（2026-11-26）**：本文为 2026-11-17 / `a59b17f` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-tools-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论摘要

| # | 项 | 结论 | 关键数字 |
|---|---|---|---|
| 1 | 默认配置 | **达标**：默认 5 个开关全 OFF，热路径零开销；进程内 dump/断点/信号/资源历史仍可用，事件环/DebugServer/Doctor/REPLAY/迁移默认关闭 | 5 个 option 默认 `OFF`；容量 256/64；采样 8/8/16/8/16/16；OFF 构建 `EventRing::Enabled()==false`、`TotalCountAll()==0`、`Start()==false`+`debug-dump-disabled` |
| 2 | 扩展性 | **达标（有明确计数）**：新增 sink 实现 **0 处**库代码；新增 dump 目标 **4 处**、CLI 子命令 **5 处**、只读视图 **5 处**、事件码 **5 处**、DebugServer 组件 **1 处** | 单槽 sink（一个进程只能装一个 replay sink）是已知限制，§2.2 |
| 3 | 性能 | **达标（本轮实测）**：单线程 27.55 ns/事件、OFF 空调用 1.96 ns（14.1×）；4 线程 14.19 ns/事件（70.5M ops/s） | 5 轮 `taskset -c 2,3`，N=1e6，CV 1.28% / 6.8% / 2.1%；历史 19.65–22.47 ns 仅作量级参照 |
| 4 | public API 面 | **达标**：脚本口径 281 条/159 唯一；含自由函数共 326 条/约 190 唯一；tests-only 23 个候选 **0 条真实泄漏** | 23 = 6 个类型名误报 + 1 个显式 `ForTest` 钩子 + 16 个调试观测/控制 API；内部候选 8 组逐条判定 |
| 5 | 用法演示 | **达标**：25 个测试源 + 6 个脚本 + 4 个 demo 覆盖全部能力；`examples/debug` 缺失但不修（§5.3） | 13 个 `go2cpp_tests` filter 全过；4 个独立 ctest 全过；replay-sink 回归 `failures=0 callbacks=3193` |
| 6 | 文档时效 | **已改进**：两份模块文档逐段核对 | `debug.md` 修改 **71 行 + 5 行追加**（26 条事实项），`replay-service.md` 修正 **3 处**（版本/CMake 接入状态/格式说明） |
| 7 | 结论 | **达标 + 已改进** | 明确不修 5 条，均给理由（§7.2） |

---

## 1. 默认配置

### 1.1 构建开关：默认全部 OFF

5 个与 debug 直接相关的 option 全部默认 `OFF`，`GO2CPP_BUILD_ENHANCED` 是唯一的一键预设
（`cmake/Go2CppOptions.cmake`）：

| option | 默认 | 位置 | 打开后的效果 |
|---|---|---|---|
| `GO2CPP_BUILD_ENHANCED` | `OFF` | `Go2CppOptions.cmake:6-7` | **强制**把 DEBUG_DUMP/DIAGNOSTIC/REPLAY/MIGRATION_API 改为 `ON`（`:8-18`，`FORCE` 覆盖缓存）；`GO2CPP_WITH_CLI` 未被用户显式指定时一并打开（`:15-17`） |
| `GO2CPP_DEBUG_DUMP` | `OFF` | `Go2CppOptions.cmake:30` | 事件环记录 + Unix socket 服务；定义 `GO2CPP_DEBUG_DUMP=1` 与两段容量（`:66-72`） |
| `GO2CPP_DEBUG_SOCKET` | `OFF` | `Go2CppOptions.cmake:38-39` | per-fd 计数 + 256 条 SocketDebug 环；只给 `go2cpp_network` 与专项测试注入宏 |
| `GO2CPP_REPLAY` | `OFF` | `Go2CppOptions.cmake:53` | 资源事件转发给 replay sink（不写环、不启服务）；定义 `GO2CPP_REPLAY=1` |
| `GO2CPP_MIGRATION_API` | `OFF` | `Go2CppOptions.cmake:79-80` | 跨进程 Fiber/Channel 迁移 API；定义 `GO2CPP_MIGRATION_API=1` |
| `GO2CPP_DIAGNOSTIC`（Doctor） | `OFF` | `Go2CppOptions.cmake:91` | 编译 `diagnostic_agent.cpp` 并注册 Doctor 测试 |

容量与采样同样是编译期/运行期默认：

- 普通区 `GO2CPP_DEBUG_EVENT_CAPACITY` 默认 **256**、关键区
  `GO2CPP_DEBUG_EVENT_CRITICAL_CAPACITY` 默认 **64**（`Go2CppOptions.cmake:62-69`；
  头文件兜底宏 `debug_event_ring.hpp:104-116`）。
- 汇总库 `go2cpp_debug_event` **无条件构建**（`cmake/Go2CppModules.cmake:483-486`），
  `go2cpp_debug` 也无条件构建（`:499-516`）；开关只控制**宏**与实现分支，因此默认构建里
  `libgo2cpp_debug_event.so` / `libgo2cpp_debug.so` 都存在、符号齐全、调用安全。

### 1.2 运行时默认值

| 项 | 默认值 | 证据 |
|---|---|---|
| `DebugConfig` 各类别 | `lifecycle/sched/park/primitives/timer/io/stacks/chains` **全 `true`**，`sample_shift=0` | `debug_config.hpp:98-107` |
| 事件环普通区/关键区 | 256 / 64，`kTotalCapacity=320`，`kMaxThreads=128` | `debug_event_ring.hpp:538-545` |
| 调度高频事件采样 | **1/8**（`kDefaultSchedEventSampleEvery=8`） | `src/debug/debug_event_ring.cpp:1434-1435` |
| 资源事件采样 | **1/8**（`kDefaultResourceEventSampleEvery=8`） | `src/debug/debug_event_ring.cpp:1433` |
| 线程栈样本采样 | **1/16**（`kDefaultStackSampleEvery=16`） | `src/debug/debug_event_ring.cpp:1430` |
| Fiber 链样本采样 | **1/8**（`kDefaultChainSampleEvery=8`） | `src/debug/debug_event_ring.cpp:1431` |
| 资源栈/链样本采样 | **1/16 / 1/16** | `src/debug/debug_event_ring.cpp:1437-1438` |
| `DebugServer` HTTP 端口 | `39101`（`GO2CPP_DEBUG_HTTP_PORT` 优先，`0`=禁用） | `src/debug/debug_server.cpp:2238-2253` |
| 信号 dump 用的信号 | `SIGUSR1`（`DebugSignalDumper::kSignal`） | `src/debug/debug_server.cpp`/`debug_signal_dump.hpp:93` 域内常量 |

**OFF 构建的「空壳」语义**（任务已知点的实证）：

- 宏层：`GO2CPP_DEBUG_EVENT` / `_SAMPLED` / `_TIMER_EVENT` / `_BIND_*` / `_PARK_HINT` 全部展开为
  `((void)0)`，参数**不求值**（`debug_event_ring.hpp:718-737`）。
- 实现层：`EventRing::Enabled()` 直接返回 `false`；`Record/RecordTimer/RecordSampled` 的
  `#else` 分支只做 `(void)参数`（`src/debug/debug_event_ring.cpp:860-865`、`868-922`、`925-956`、
  `990-1022`）；`TotalCount`/`TotalCountAll` 返回 0（`:1025-1052`）；`Snapshot`/`ReadSince` 返回空
  （`:1056-1093`）。**`EventRing` 的类接口仍可调用，但没有任何数据** —— 即「空壳」。
- 服务层：`DebugServer::Start()` 在 OFF 构建直接返回 `false` 并写
  `m_last_error="debug-dump-disabled"`（`src/debug/debug_server.cpp:637-648`）；HTTP 的
  `StartHttp()` 返回 `false`、`HandleHttpRequest()` 返回
  `{"ok":false,"error":"debug-dump-disabled"}`（`:2255-2262`）。
- 测试契约：`tests/debug/test_debug_dump.cpp:624-627` 断言 OFF 构建
  `!EventRing::Enabled()` + `enabled=false` + `Snapshot().empty()`；`:682-684` 断言
  `!server.Start()` 且 `last_error()=="debug-dump-disabled"`。

### 1.3 默认构建（全 OFF）的实际可用能力

下表由 `.build-t3-debug`（默认选项，`GO2CPP_DEBUG_DUMP=OFF`）实测得出：

| 能力 | 默认状态 | 证据 |
|---|---|---|
| 进程内只读 dump（`DebugScheduler`/`DumpFiber`/`DumpChannel`/`DumpMutex`/`DumpTimer`/`DumpEvents`/`DumpRuntimeInfo`） | **可用** | `DumpEvents` 在 OFF 构建返回合法 payload（`capacity=256`、`enabled=false`）；`test_debug_dump` 全过 |
| `debug_cli` 进程内 CLI（解析/序列化/原子写文件） | **可用** | `test_debug_cli` 全过（含 follow/output/unsupported 分支） |
| `DebugEventCollector` + `FollowEvents` | **可用**（由调度器 observer 事件驱动，不依赖事件环） | `test_debug_events` 全过；`FollowEvents` 1000 批 50 µs |
| 协作式断点（`DebugBreakpoints`） | **可用** | `test_debug_breakpoints` 全过；`Checkpoint` 5.992 ns/次（1e6 次 5992 µs） |
| 信号驱动 dump（`DebugSignalDumper`） | **可用**（写出的 `events` 段是空环） | `test_debug_signal_dump` 全过；`PollOnce` 无请求 11 ns/次 |
| 资源注册表 / 资源历史视图 | **可用**（注册表不依赖宏） | `go2cpp_resource_history_test`、`go2cpp_resource_history_stress` 全过 |
| 事件环记录/订阅 | **不可用（空壳）** | §1.2；`EventRing::Enabled()==false` |
| `DebugServer` Unix socket / `SUBSCRIBE` / HTTP 探针 | **不可用** | `Start()==false`、`debug-dump-disabled` |
| Doctor（`GO2CPP_DIAGNOSTIC`） | **不编译** | `Go2CppOptions.cmake:91`；`diagnostic_agent.cpp` 只在 `NOT WIN32 AND GO2CPP_DIAGNOSTIC` 时加入（`cmake/Go2CppModules.cmake:504-507`） |
| replay 录制（`GO2CPP_REPLAY`） | **不录制** | `Go2CppOptions.cmake:53-56` |
| 跨进程迁移（`GO2CPP_MIGRATION_API`） | **不编译** | `Go2CppOptions.cmake:79-83` |
| SocketDebug | **不编译** | `Go2CppOptions.cmake:38-43` |

### 1.4 默认构建的验证命令与结果

```bash
# 构建（独立目录，不与其它 agent 共用）
cmake -B .build-t3-debug -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
cmake --build .build-t3-debug -j 16        # [1103/1103]，exit 0
ctest --test-dir .build-t3-debug -N | tail -1   # Total Tests: 295
```

`go2cpp_tests` 逐模块（`GO2CPP_TEST_FILTER=<module>`）实测：

| 模块 | 结果 | 模块 | 结果 |
|---|---|---|---|
| `debug_a2` | all checks passed（**打印 SKIP socket 段**：`GO2CPP_DEBUG_DUMP=OFF`） | `debug_dump` | all checks passed |
| `debug_cli` | all checks passed | `debug_signal_dump` | all checks passed（`PollOnce` 11 ns/次） |
| `debug_events` | all checks passed（`FollowEvents` 50 µs/1000 批） | `debug_config` | all checks passed |
| `debug_sync` | all checks passed（`DebugMutex::Snapshot` 15.8 ns/次） | `debug_fiber` | all checks passed |
| `debug_breakpoints` | all checks passed（5.992 ns/次） | `debug_scheduler` | all checks passed |
| `debug_lock_selector` | all checks passed | `resource_replay` | all checks passed |
| `timer_debug` | all checks passed | | |

独立 ctest：

```bash
ctest --test-dir .build-t3-debug -R "resource_history|park_wake_pair|debug_record_correctness"
# 4/4 Passed (go2cpp_park_wake_pair / go2cpp_resource_history_stress /
#           go2cpp_debug_record_correctness / go2cpp_resource_history_test)
```

**结论**：默认配置下「不花一分钱」（宏消除、无 socket、无后台线程）但仍保留进程内观测能力，
这是正确的默认取舍；代价是默认构建排障时**没有可回看的事件环**，需要重编译 —— 由
`GO2CPP_BUILD_ENHANCED=ON` 一键补齐（`Go2CppOptions.cmake:6-18`）。

---

## 2. 扩展性

### 2.1 扩展点与「需改几处」总表

计数口径：**库代码**（`src/`、`include/`）中必须修改的位置数；头文件内联函数按文件内位置计。

| 扩展动作 | 需改处数 | 具体位置（file:line） |
|---|---:|---|
| 用户新增一个 **replay sink 实现**（自定义录制目标） | **0 处**库代码 | 实现一个 `void(void*, const ResourceEventRecord&)` 函数；调用 `SetResourceReplaySink(sink, user)`（`debug_resources.hpp:406-424`）。参考实现 `tools/replay/src/recorder.cpp:111-130`（`ResourceSinkThunk`）+ `:326`（安装） |
| 新增**第二类 sink**（如事件/IO sink，非资源） | **≥5 处** | ① typedef（仿 `debug_resources.hpp:406-410`）；② `Set/Get` 声明（仿 `:421-424`）；③ 全局原子（仿 `src/debug/debug_event_ring.cpp:2181-2185`）；④ 写路径派发 + 二次复核（仿 `:2326-2345`）；⑤ 卸载等待在途（仿 `:2245-2260`） |
| 新增一个**事件码** | **5 处** | ① `enum SchedEventCode`（`debug_event_ring.hpp:163-296`）；② `DebugCategoryOf`（`:298-395`）；③ `SchedEventCodeIsCritical`（`:397` + `src/debug/debug_event_ring.cpp` 实现）；④ 采样归类（`IsSchedHotEventCode`/`IsWakeCodeValue`，`src:150-220`）；⑤ 名称/文本序列化 |
| 新增一个**事件类别** | **5 处** | ① `DebugCategory` 位（`debug_config.hpp:62-74`）；② `DebugConfig` 字段（`:98-107`）；③ `ParseCategories` token 表（`src/debug/debug_event_ring.cpp:1700+`）；④ `DebugCategoryName`（`src:1600+`）；⑤ `DebugCategoryOf` 映射 |
| 新增 **EventRing 字段** | **6 处** | ① `EventRecord`（`debug_event_ring.hpp:438-460`）；② `Record` 填充（`src:905-916`）；③ `RecordTimer` 填充（`src:935-949`）；④ `DumpText`（`src:1270-1288`）；⑤ `DumpJson`（`src:1320-1397`）；⑥ 视图消费（`debug_dump.cpp`） |
| 新增**只读视图** | **5 处** | ① `IsKnownViewName`（`debug_dump.cpp:2888-2893`）；② `BuildViewJson` 分派（`:2983-2997`）；③ 视图构建代码（同文件）；④ `DebugServer` 的 `VIEW/VIEWS` 与 HELP（`debug_server.cpp:1232-1312`）；⑤ 模块文档视图表 |
| 新增 **debug_cli dump 目标** | **4 处** | ① `DumpTarget` 枚举（`debug_cli.hpp:70-73`）；② `ParseDumpCommand` 目标名匹配（`:123-137`）；③ `RunDump` 分派（`:453-462`）；④ `RunDumpCli` 透传（`:490-523`） |
| 新增 **tools/cli 子命令** | **5 处 / 4 个文件** | ① `main.cpp:40-70`（`PrintCommandHelp`）；② `main.cpp:106-125`（分派）；③ `commands.hpp:19-23`（声明）；④ `commands.cpp`（实现）；⑤ `help.cpp:38-56`（总帮助）+ 子命令帮助段 |
| 新增 **DebugServer 组件** | **1 处** | 调用 `Register(name, desc, provider)`（`debug_server.hpp:135-136`）；provider 是 `std::function`，无需改库 |
| 新增**资源历史结构**（插桩新原语） | **3-4 处** | `ResourceKind` 枚举（`debug_resources.hpp:86-99`）+ `ResourceKindName`/`ParseResourceKind`（`:102-104`）+ 在 `resources` 视图 `add_kind` 表（`debug_dump.cpp:2859-2885`）+ 原语内事件记录点 |

### 2.2 replay sink：真扩展点，但只支持单槽

`SetResourceReplaySink(ResourceReplaySink sink, void* user)` 是**函数指针 + user 指针**的单槽
注册（`debug_resources.hpp:406-424`；全局原子 `src/debug/debug_event_ring.cpp:2181-2185`）。
对「实现一个录制器」而言这是干净的扩展点：

- 用户只需实现一个 C 函数并调用一次 `Set`，**库代码 0 处改动**；
- 卸载语义完整：先清 sink → 等待在途回调归零 → 清 user
  （`src/debug/debug_event_ring.cpp:2245-2260`），返回后保证不再有回调；
- `Recorder` 析构只卸载「自己装的那个」（`tools/replay/src/recorder.cpp:332-338`），
  不会误清另一个录制器。

限制（已知、记录为 P3 级）：

1. **单槽**：一个进程同时只能有一个资源 sink。第二个 `Recorder` 构造会直接覆盖第一个的注册
   （`SetResourceReplaySink` 无「已占用」检查），先装者此后收不到资源事件；没有多 sink 注册表。
   修法（如需）：把单槽改成小数组/链表 + 每槽 user，并在卸载时逐槽等待 —— 约 5 处、M 级，
   当前无并发多录制器需求，不修。
2. **`Recorder` 不是抽象接口**：它直接写文件（`tools/replay/include/replay/recorder.hpp:134-238`）。
   要把录制写到网络/内存需另写 sink（可行）或在 `Recorder` 上加目标抽象（2 文件、S 级）。

### 2.3 EventRing / 视图：读侧稳定，写侧需要同步改 6 处

`EventRing` 的**读侧**接口（`Snapshot`/`ReadSince`/`DumpText`/`DumpJson`/`WriteToFile`，
`debug_event_ring.hpp:621-651`）是纯函数式只读面，新增消费端**0 处**库改动。写侧新增字段则
必须同步 6 处（见 §2.1），因为 `EventRecord` 是 POD、序列化是手写 text/JSON（`src:1230-1397`），
没有反射/自动 schema。

视图扩展是「数据驱动」的：`IsKnownViewName` 是字符串白名单（`debug_dump.cpp:2888-2893`），
`BuildViewJson` 是 if/else 链（`:2983-2997`）。新增视图 **5 处**，但**新增字段**到已有视图
只需改对应构建代码 1 处。

### 2.4 CLI：进程内 CLI 与外部 CLI 两层

- `debug_cli.hpp` 是**进程内** CLI（头文件、9 个 inline 函数，`debug_cli.hpp:117-523`），
  不是独立可执行；新增 `dump` 目标 4 处（§2.1）。头文件顶部明确声明「不提供跨进程 dump 能力」
  （`debug_cli.hpp:3-14`）。
- `tools/cli` 是**跨进程** CLI（Unix socket 客户端）：子命令分派在 `main.cpp:106-125`，
  帮助在 `help.cpp:38-56`。新增子命令 5 处 / 4 文件。
- 跨进程 dump 的实际入口是 `DebugServer` 协议（`debug_server.hpp:16-27`），新增命令要改
  `HandleCommand` 的分派（`debug_server.cpp:1232-1400`，含 `VIEW/VIEWS`/`SUBSCRIBE`）。

### 2.5 结论

**达标**：四处真抽象（事件码/类别、只读视图、DebugServer 组件、replay sink 函数指针）都存在，
新增 sink 实现零库改动；主要成本在「写侧结构体/序列化手工同步」（6 处）和「单槽 sink」限制。
没有为扩展性引入反射或插件框架，属于合理的最小设计。

---

## 3. 性能

### 3.1 基准与 target 核实（先纠正一个假设）

任务假设存在 `.build-bench` target `go2cpp_bench_debug_overhead`。核实结果：**不存在**。

- `grep -rn "go2cpp_bench_debug_overhead" .build-bench/build.ninja` **零命中**；
  `grep -rn "debug_overhead" cmake/` 只命中一条注释（`cmake/Go2CppTests.cmake:1845`），
  明确说明 `debug_overhead` 属于「需外部脚本组织多进程/多配置对照」的 10 个未注册用例之一。
- `.build-bench` 的缓存是 `GO2CPP_BUILD_BENCHMARKS=ON` + **`GO2CPP_DEBUG_DUMP=OFF`**
  （`CMakeCache.txt:285/310`）—— 即使有 target，该目录也只能测 OFF。
- 端到端基准的实际入口是 `tests/bench/run_debug_overhead.sh`：它从两个构建目录读 `CMakeCache.txt`
  取出宏，用 `g++` 现场编译三份二进制（`run_debug_overhead.sh:126-151`），再按
  「每场景 × 配置 × 轮次」独立进程跑（`:180-235`）。
- 历史数字在 `docs/history/debug-overhead.md`（v5 基线，2026-10-21）与
  `docs/history/debug-reliability.md`（单事件 19.65–22.47 ns）。

本轮采用 `tests/debug/debug_asm_bench.cpp` 的 `emit` 模式，因为它是仓库里唯一直接给
**ns/事件**口径、且能分别链接 OFF/ON 两个库的程序（`debug_asm_bench.cpp:1-30`）；编译命令与
`tests/debug/run_debug_asm.sh:31-47` 一致。

### 3.2 方法

```bash
# ON：只编译 debug_event 零依赖库（宏与库必须一致）
cmake -B .build-t3-debug-on -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_BUILD_TESTS=OFF -DGO2CPP_DEBUG_DUMP=ON
cmake --build .build-t3-debug-on --target go2cpp_debug_event -j 4

g++ -std=c++17 -O3 -DNDEBUG -pthread -I include \
  -DGO2CPP_DEBUG_DUMP=1 -DGO2CPP_DEBUG_EVENT_CAPACITY=256 \
  -DGO2CPP_DEBUG_EVENT_CRITICAL_CAPACITY=64 tests/debug/debug_asm_bench.cpp \
  -L .build-t3-debug-on -lgo2cpp_debug_event -Wl,-rpath,$PWD/.build-t3-debug-on -o /tmp/debug-asm/bin/asm_on
g++ -std=c++17 -O3 -DNDEBUG -pthread -I include tests/debug/debug_asm_bench.cpp \
  -L .build-t3-debug -lgo2cpp_debug_event -Wl,-rpath,$PWD/.build-t3-debug -o /tmp/debug-asm/bin/asm_off

# 5 轮，固定 2 个核（机器 12 核；构建完成后 loadavg 3.4–7.3）
for i in 1 2 3 4 5; do taskset -c 2,3 /tmp/debug-asm/bin/asm_on  emit --n=1000000 --threads=4; done
for i in 1 2 3 4 5; do taskset -c 2,3 /tmp/debug-asm/bin/asm_off emit --n=1000000 --threads=4; done
```

口径：`single_ns_per_event` = 单线程 1e6 次 `EventRing::Record(kMutexUnlock)` 的墙钟/条数
（预热 1000 条）；`multi_ns_per_event` = 4 线程各 25 万条、屏障同时起跑的墙钟/条数；
`loop_ns_per_iter` 是同次数空循环的物理下限。

### 3.3 结果（5 轮，中位数）

| 配置 | 轮次（single ns/事件） | 中位 | 均值 | CV |
|---|---|---:|---:|---:|
| **ON**（`GO2CPP_DEBUG_DUMP=ON`） | 28.078 / 27.553 / 27.029 / 27.271 / 27.571 | **27.553** | 27.500 | 1.28% |
| **OFF**（`GO2CPP_DEBUG_DUMP=OFF`） | 1.955 / 1.889 / 1.905 / 2.046 / 2.263 | **1.955** | 2.012 | 6.8% |
| **ON 4 线程**（ns/事件） | 14.940 / 14.148 / 14.140 / 14.437 / 14.192 | **14.192** | 14.371 | 2.1% |
| **OFF 4 线程**（ns/事件） | 1.211 / 1.540 / 1.350 / 1.259 / 1.151 | **1.259** | 1.302 | — |

- 开/关对照：**27.553 / 1.955 = 14.1×**；记录一条事件的净成本 **≈25.6 ns**。
- ON 4 线程吞吐 **70.46 M ops/s**（`multi_ops_per_sec`），每事件 14.19 ns —— 比单线程更快，
  直接验证 v6「每线程 seq + 分片计数」的无争用设计（`debug_event_ring.hpp:18-26`、
  `src/debug/debug_event_ring.cpp:905-916`）。
- OFF 的 1.955 ns 是「直接调用空实现 `Record`」的成本（PLT 调用 + 返回），**不是**正常 OFF
  构建的事件成本：正常 OFF 构建里宏展开为 `((void)0)`，调用点根本不产生代码
  （`debug_event_ring.hpp:718-737`）。因此「关闭 DEBUG_DUMP 的每事件开销」实际为 **0**，
  1.955 ns 只是本次对照构造的上界。
- 空循环下限 0.104–0.116 ns/iter，说明测量本身没有被计时器噪声主导。

### 3.4 与历史数字的关系

| 来源 | 数字 | 说明 |
|---|---|---|
| `docs/history/debug-reliability.md` | 单事件 **19.65–22.47 ns** | v2–v5 实现、不同机器/编译器；本轮 27.55 ns 高 22.6%–40.2%，**差异来源未隔离**（本轮未在历史机器上复测同一提交），只能作量级参照 |
| `docs/history/debug-overhead.md`（2026-10-21，v5） | channel 20.0×、mutex 18.9×、spawn 4.09×、timer 3.60×、resources 40.3×、select 9.34× | v5 基线含**进程级 `seq` 原子**；v6 已改每线程自增（`debug_event_ring.hpp:18-24`），该表只能当**最坏上界** |
| 本轮 | 单事件 27.55 ns；4 线程 14.19 ns/事件 | 与历史单事件同量级；v6 改善需要「端到端 6 场景 + 两套全量构建」才能定量，本轮未做 |

**为什么没跑端到端 6 场景**：`run_debug_overhead.sh` 要求两个**全量**构建目录
（`BUILD_ON` 默认 `build-debug-full`，当前不存在），而本任务的独立构建只配置了 OFF 与
`debug_event` 单库 ON。为 6 个场景各跑 3 轮需要再全量编译一次 ON（约 20+ 分钟）并写
`tests/bench/results/`，超出本轮预算；§3.3 的单事件数字已能回答「开/关每事件成本」，
端到端倍数的历史值已有文献（上表），故不再重复构建。**这是本轮唯一未做的性能项**，
在 §7.2 记为「环境/预算所限」。

### 3.5 结论

**达标（有实测）**：OFF 构建每事件 0 成本（宏消除）；ON 构建单线程 ≈27.6 ns/事件、
4 线程 ≈14.2 ns/事件且吞吐随核数上升（无全局争用）。与历史 19.65–22.47 ns 同量级，
差异未隔离、不作回归结论。

---

## 4. public API 面

### 4.1 统计口径与数字

用 `scripts/scan_public_api.py` 的 `public_methods()` 对 `include/go2cpp/debug/*.hpp` 扫描
（该函数只采集**类/结构体显式 `public:` 区段**，自由函数不计）：

```text
headers=14 methods_total=281 methods_unique=159
FILE debug_breakpoints.hpp        methods=32
FILE debug_cli.hpp                methods=0      <- 全是自由 inline 函数，脚本口径外
FILE debug_config.hpp             methods=0      <- struct 默认 public，无显式 public:
FILE debug_dump.hpp               methods=5
FILE debug_event_ring.hpp         methods=37
FILE debug_events.hpp             methods=34
FILE debug_fiber.hpp              methods=25
FILE debug_resources.hpp          methods=0      <- 自由函数，脚本口径外
FILE debug_scheduler.hpp          methods=27
FILE debug_server.hpp             methods=19
FILE debug_signal_dump.hpp        methods=15
FILE debug_sync.hpp               methods=17
FILE diagnostic_agent.hpp         methods=61
FILE diagnostic_protocol.hpp      methods=9
```

手工补齐脚本口径外的自由函数：`debug_cli.hpp` **9** 个 inline 函数
（`debug_cli.hpp:117/242/272/333/424/453/464/490/513`）、`debug_config.hpp` **7** 个静态方法
（`:114-140`）、`debug_resources.hpp` **29** 个自由函数（`:102-465`）。合计
**326 条 / 去重约 190 条**。全仓同脚本输出 `public_methods=2969 tests_only=394`，debug 模块
占 public 面约 **11%**、tests-only 候选 **23/394 ≈ 5.8%**。

### 4.2 tests-only 候选逐条判定（23 条，0 条真实泄漏）

脚本判据是「`src/**.cpp` 中出现 0 次、`tests/**.cpp` 中出现 >0 次」。逐条：

| # | 符号（定义位置） | 判定 | 理由 |
|---:|---|---|---|
| 1 | `Held`（`debug_sync.hpp:70`） | **保留** | `DebugMutex` 的只读观测访问器；调试设施的公开观测面，生产不调用 ≠ 应删 |
| 2 | `DebugEventCollector`（`debug_events.hpp:256`） | **类型名误报** | 构造函数名，不是方法 |
| 3 | `Uninstall`（`debug_signal_dump.hpp:160`） | **保留** | 信号 dump 生命周期 API（运维/嵌入方可用），仓库内暂无生产调用点 |
| 4 | `RegisterChannel`（`diagnostic_agent.hpp`） | **非候选** | `tools/cli` 有 2 处调用（Doctor 注册），脚本只看 `src/` |
| 5 | `DebugMutex`（`debug_sync.hpp:54`） | **类型名误报** | 同上 |
| 6 | `ScopedCheckpoint`（`debug_breakpoints.hpp`） | **类型名误报** | RAII 类名 |
| 7 | `EventBuffer`（`debug_events.hpp:109`） | **类型名误报** | 类名 |
| 8 | `Hits`（`debug_breakpoints.hpp:268`） | **保留** | 断点命中计数（测试断言/人读） |
| 9 | `TotalHits`（`debug_breakpoints.hpp:262`） | **保留** | 同上 |
| 10 | `DumpCount`（`debug_signal_dump.hpp:240`） | **保留** | dump 次数计数 |
| 11 | `Dropped`（`debug_events.hpp:208/343`） | **保留** | 背压/丢弃观测（诊断设施的核心语义） |
| 12 | `ResumeAll`（`debug_breakpoints.hpp:226`） | **保留** | 批量恢复控制 API（生产可用的断点控制） |
| 13 | `Pushed`（`debug_events.hpp:206`） | **保留** | 入队计数 |
| 14 | `debug_id`（`debug_fiber.hpp:143`） | **保留** | Fiber 调试元数据访问器 |
| 15 | `Waiters`（`debug_sync.hpp:72/102/135`） | **保留** | 等待者数观测 |
| 16 | `DebugConditionVariable`（`debug_sync.hpp:87`） | **类型名误报** | 类名 |
| 17 | `Captured`（`debug_events.hpp:338`） | **保留** | 捕获计数 |
| 18 | `http_port`（`debug_server.hpp:177`） | **保留** | HTTP 探针端口查询（运维 API） |
| 19 | `SetSignalInstallerForTest`（`debug_signal_dump.hpp:153`） | **可接受（显式测试钩子）** | 名字带 `ForTest`，注释明确「仅供测试：覆盖安装失败回滚路径」；用于 P2-09 #3 的失败注入 |
| 20 | `DebugWaitGroup`（`debug_sync.hpp:118`） | **类型名误报** | 类名 |
| 21 | `SetEnabled`（`debug_breakpoints.hpp:162`） | **保留** | 断点开关控制 API |
| 22 | `set_description`（`debug_fiber.hpp:134`） | **保留** | Fiber 调试描述设置（元数据） |
| 23 | `SignalNumber`（`debug_signal_dump.hpp:274`） | **保留** | 信号编号常量查询（运维） |

**真实 tests-only 泄漏 = 0 条**。唯一带测试意图的是 `SetSignalInstallerForTest`，但它显式命名、
显式注释、只为一个失败注入路径服务，属于可接受的测试钩子；若将来加 ABI 稳定性检查，可把它
移到 `tests/` 的友元/注入层（S 级，不阻塞）。

### 4.3 private / 内部候选逐条判定

这些符号在 public 头里、但语义上是「内部/宏专用」。逐条判定「是否应移出 public」：

| 符号 | 位置 | 判定 | 理由 |
|---|---|---|---|
| `EventRing::Record/RecordSampled/RecordTimer` | `debug_event_ring.hpp:556-577` | **必须 public** | `GO2CPP_DEBUG_EVENT` 等宏在 `namespace` 外展开并调用它们（`:661-716`）；私有化会让宏无法编译 |
| `EventRing::BindProcessor/BindTask/...` | `:585-600` | **必须 public** | 调度器/channel 在其它 TU 调用（`src` 有引用），跨 TU 需要外部链接 |
| `PrimitiveHintScope` 构造函数 | `:514-533` | **必须 public** | `GO2CPP_DEBUG_PARK_HINT`/`_WAKE_HINT` 宏直接构造它（`:700-716`） |
| `ParseDumpCommand`/`ParseDumpCliArgs`/`RunDumpCli` | `debug_cli.hpp:117/464/490` | **可接受（进程内 CLI 接口）** | 头文件顶部明确「进程内 CLI」；调用方（测试/工具）需要解析与执行；不是跨进程协议 |
| `WriteDumpFile`（debug_cli 版） | `debug_cli.hpp:272` | **可接受** | 原子写文件工具，测试与 demo 直接用；与 `debug_dump.hpp:270` 的同名函数是不同层 |
| `SetResourceReplaySink/GetResourceReplaySink` | `debug_resources.hpp:421-424` | **必须 public** | 跨库接口：`tools/replay` 的 `Recorder` 在另一个库里调用它（`recorder.cpp:326/334`） |
| `SetDebugEventSampleEvery/SetDebugCaptureSampleEvery/SetDebugResourceCaptureSampleEvery` | `debug_event_ring.hpp:434-436`、`debug_resources.hpp:462-466` | **可接受（测试/工具覆盖）** | 注释写明「测试用」；生产通过环境变量配置，函数只用于测试固定采样 |
| `ResetTotals/Reset/ResetResourceRegistry/ResetStackSamples/ResetFiberChains` | 各头文件 | **可接受（测试/会话切换）** | 注释均写「测试与重放会话切换用」；无并发写入时才可调用，已在注释声明 |
| `DebugServer::HandleJsonCommand` | `debug_server.hpp:160` | **可接受** | CLI 占位协议兼容层，`tools/cli` 使用；不是内部实现细节 |
| `DebugServer::HandleHttpRequest` | `:196` | **可接受** | 注释明确「测试与嵌入方可直接调用（不需要真实 socket）」 |

### 4.4 结论

**达标**：public 面 326 条/约 190 唯一，无真实 tests-only 泄漏；`ForTest` 钩子 1 个且显式标注；
内部候选 10 组全部有明确保留理由（宏展开、跨 TU、跨库、测试覆盖）。若做 API 收敛，唯一
可选动作是把 3 个 `SetDebug*SampleEvery` 与 5 个 `Reset*` 归入「测试专用」注释分组（文档级，
不改签名）。

---

## 5. 用法演示

### 5.1 `tests/debug/` 盘点

| 类型 | 文件 | 覆盖能力 |
|---|---|---|
| 单元/契约测试 | `test_debug_a2.cpp`（61 KB）、`test_debug_dump.cpp`、`test_debug_cli.cpp`、`test_debug_events.cpp`、`test_debug_config.cpp`、`test_debug_signal_dump.cpp`、`test_debug_breakpoints.cpp`、`test_debug_sync.cpp`、`test_debug_fiber.cpp`、`test_debug_scheduler.cpp`、`test_debug_lock_selector.cpp`、`test_debug_platform.cpp`、`test_debug_record_correctness.cpp`、`test_resource_history.cpp`、`test_resource_history_stress.cpp`、`test_timer_debug.cpp`、`test_ctx_cancel.cpp`、`test_replay_sink_lifetime.cpp` 等 25 个 `.cpp` | 事件环/配置/CLI/信号/断点/资源历史/并发正确性 |
| 可执行 demo | `category_filter_demo.cpp`（类别白名单）、`debug_subscribe_demo.cpp`（SUBSCRIBE 推送）、`resource_history_demo.cpp`（资源历史时间线）、`diagnostic_deadlock_demo.cpp`（Doctor 死锁闭环） | 4 个真实进程 demo |
| 驱动脚本 | `run_category_filter_demo.sh`、`run_subscribe_demo.sh`、`run_resource_history_demo.sh`、`run_diagnostic_e2e.sh`（14 项断言）、`run_debug_asm.sh`（事件环指令级基准）、`run_replay_sink_lifetime.sh`（P2-09 回归） | 6 个脚本 |
| 客户端 | `subscribe_client.py`、`doctor_client.py` | socket 协议客户端 |
| 基准 | `debug_asm_bench.cpp`（emit/dump/write/off）、`debug_replay_bench.cpp`（record/decode/replay/bytes） | 单事件与 replay 开销 |

合计 **25 个 `.cpp` + 6 个 `.sh` + 2 个 `.py` = 11,907 行**。

### 5.2 本轮运行证据

```text
# 13 个 go2cpp_tests filter：全部 "all checks passed"（见 §1.4 表）
# 4 个独立 ctest：100% tests passed, 0 tests failed out of 4
# replay-sink 生命周期回归（release）：
[replay-sink-lifetime] scenario1-uninstall-wait: 62 ms
[replay-sink-lifetime] scenario4-churn-stress: 1987 ms
[replay-sink-lifetime] failures=0 callbacks=3193 bad_magic=0 null_user=0
```

`run_diagnostic_e2e.sh` 与 `run_subscribe_demo.sh` 依赖 `GO2CPP_DEBUG_DUMP=ON` /
`GO2CPP_DIAGNOSTIC=ON`，本轮默认构建未跑（需要另一套 ON+DIAGNOSTIC 构建）；它们的存在与
断言内容已在脚本中核实（`run_diagnostic_e2e.sh` 14 项断言，见脚本头部）。

### 5.3 `examples/debug` 缺失：不补，理由

`examples/` 下没有任何 debug 示例（`ls examples/ | grep -i debug` 零命中）。判定**不补**：

1. **演示已充分**：4 个可执行 demo + 6 个驱动脚本覆盖了类别过滤、实时订阅、资源历史、
   Doctor 死锁四类主用法，且都带真实断言；这比一个「打印 dump」的示例信息量大。
2. **示例的天然门槛**：debug 的主用法（socket 订阅、SIGUSR1、跨进程 Doctor）依赖 Unix domain
   socket / POSIX 信号，Windows 上不可用（`debug_server.cpp:17-45` 明确 `platform-unsupported`）；
   放进 `examples/` 会变成「在 Windows 上编译过、运行失败」的陷阱。
3. **跨平台示例可写但价值低**：进程内 `DumpEvents` + `DumpScheduler` 的示例是纯 C++、可跨平台，
   但 `tests/debug/test_debug_dump.cpp` 已经是它的完整版本；再加一份会重复。
4. 既有的 P3×4 不修理由（采样计数偏大、`.tmp` 并发、`dead_count` 不清、server Stop 不等订阅线程）
   已记录在 `docs/reports/p2-09-remaining.md:84-93`，本轮**不重复论证**，也不因补示例而改变。

### 5.4 结论

**达标**：测试/演示覆盖全部 6 类能力，脚本可一键复现；examples 缺失属「已充分覆盖后的取舍」，
不修并给理由。

---

## 6. 文档时效

### 6.1 核对方法

1. 提取 `docs/modules/debug.md` 中所有 `file:line` 引用（148 处），先做「文件存在 + 行号不越界」
   检查：**146 处直接有效、2 处需人工解析路径**（`scheduler.hpp` / `scheduler.cpp` 在
   `include/go2cpp/concurrency/scheduler/`），人工确认均在范围内。
2. 再用「引用行 ±4 行窗口是否包含文档描述的符号名」做语义抽查，自动标记 **22 处可疑**；
   逐条人工核对后确认 **26 条事实性修正**（落地为 71 行替换 + 5 行追加）。
3. `docs/replay-service.md` 无 `file:line` 引用，按内容与 `tools/replay/**` 逐项对照。

### 6.2 过期清单（已修正）

| # | 位置 | 文档原文 | 实际（`a59b17f`） | 处理 |
|---:|---|---|---|---|
| 1 | `debug.md` 顶部 | 基线 `HEAD 27e892b`（2026-10-26） | `a59b17f`（2026-11-17） | 已改 |
| 2 | `debug.md` 顶部 | 14 个头文件 5,565 行；4 个实现 9,862 行 | 5,835 行；11,364 行 | 已改 |
| 3 | `debug.md` §2.3 表 | `ResourceEventSampleEvery()` 默认 **4** | **8**（`src/debug/debug_event_ring.cpp:1433`） | 已改 |
| 4 | `debug.md` §3.1 | 资源记录周期默认 **1/4** | **1/8**（同上） | 已改 |
| 5 | `debug.md` §1 | `DebugScheduler` 在 `debug_scheduler.hpp:97-118` | `:139-...`（`:97` 是 `SchedulerDebugSnapshot`） | 已改 |
| 6 | `debug.md` §1 | `DebugEventCollector` 在 `debug_events.hpp:89` | `:256`（`:89` 是 `kDefaultFlushBatch`） | 已改 |
| 7 | `debug.md` §1 | `DebugBreakpoints` 在 `debug_breakpoints.hpp:73-97` | `:123`（`:73-97` 是文件头注释） | 已改 |
| 8 | `debug.md` §1 | `DebugSignalDumper` 在 `debug_signal_dump.hpp:88-120` | `:93` 起（类定义） | 已改 |
| 9 | `debug.md` §4.3 表 | `IsKnownViewName` `debug_dump.cpp:2707-2712` | `:2888-2893` | 已改 |
| 10 | `debug.md` §4.3 表 | `gmp/timeline/sched/park/timer/primitives` 分派 `:2755-2782` | `:2942-2982` | 已改 |
| 11 | `debug.md` §4.3 表 | `history/locks/channels/resources` 实现 `:2783-2792`、`:2490-2702` | `:2983-2997`、`:2826-2885` | 已改 |
| 12 | `debug.md` §4.3 表 | `resources` 覆盖矩阵 `debug_dump.cpp:2677-2701` | `:2859-2885`（`coverage` 在 `:2859`） | 已改 |
| 13 | `debug.md` §5.1 | OFF 构建 `Start()` 在 `debug_server.cpp:398-407` | `:637-648` | 已改 |
| 14 | `debug.md` §5.1 | `VIEW/VIEWS` 协议入口 `debug_server.cpp:1028-1064` | `:1285-1312`（`:1028` 是订阅 gap 统计） | 已改 |
| 15 | `debug.md` §5.1 | HELP 六视图 `debug_server.cpp:979-981` | `:1232-1240` 附近 | 已改 |
| 16 | `debug.md` §5.2 表 | `stats` `diagnostic_agent.cpp:3157-3231`；死锁判定 `:3375-3382`；等待图 `:2352-2390` | `:3660-3684`；`:3525-3600`；`:2475-2477` | 已改 |
| 17 | `debug.md` §5.2 表 | `auto_force_wake` 在 `diagnostic_agent.hpp:259-263` | `:304-310`（`DiagnosticAgentStats` 结构） | 已改 |
| 18 | `debug.md` §6 表 | `scheduler.hpp:298-315` 的 M 字段；`debug_dump.cpp:232-233` sysmon | `scheduler.hpp:363-364` 附近；`debug_dump.cpp:245-246` | 已改 |
| 19 | `debug.md` §10 表 | 全表行号（config `98-141`、ring `551-579/620-651`、resources `124-155/188-225`、dump `191-221/169-176/227-255`、server `116-152`、Doctor `349-484/369-436/453-468`） | 实际：config `114-140`、ring `556-577/621-650`、resources `132-155/200-225`、dump `208-237/182-186/247-270`、server `121-148`、Doctor `371-383/...` | 已改（逐行重定位） |
| 20 | `debug.md` §11 | 「15 个 debug/诊断子模块」 | **16 个**（含 `debug_a2`；`tests/test_main.cpp:166-184`） | 已改 |
| 21 | `debug.md` §11 | `tests/test_main.cpp:114-129` | `:166-184` | 已改 |
| 22 | `debug.md` §11 表 | `cmake:112`（ctx_cancel）、`:152`（park_wake）、`:162`（stress）、`:263`（deadlock）、`:274`（record）、`:844`（resource_history_test） | `:153`、`:193`、`:203`、`:360`、`:372`、`:1192` | 已改 |
| 23 | `debug.md` §12 | 变更记录止于 2026-10-26 | 追加 2026-11-17 审查记录 | 已改 |
| 24 | `replay-service.md` 顶部 | 「状态：**v2**（2026-10-20）」 | 代码 `kFormatVersion = 5`（`tools/replay/include/replay/format.hpp:66`），读端兼容 v1–v5 | 已改 |
| 25 | `replay-service.md` 顶部 | 「独立工程，**不接入顶层 CMake**」 | 已接入：`go2cpp_replay_core` 静态库（`cmake/Go2CppTests.cmake:33-51`），测试目标 `:117-122`；`tools-replay` ctest `:1283` | 已改 |
| 26 | `replay-service.md` §3 | 描述 v2 的 40 字节 `RecordHeader` | 实现是 v5，v4/v5 在 payload 追加资源字段（`format.hpp:94-104`）；v2 描述保留为设计基线并加注 | 已加注 |

其余 22 处「窗口不含符号」的可疑项经人工核对属于**同句多引用**（例如 `debug_breakpoints.hpp:73-97`
与 `SIGUSR1` 同句），不是错误，未改。

### 6.3 修正量

- `docs/modules/debug.md`：**71 行替换 + 5 行追加**（26 条事实性修正，其余为同行行号/表述随动），
  顶部加「行号基线 `a59b17f`，优先按符号名检索」的说明。
- `docs/replay-service.md`：**3 处**（版本、CMake 接入、v2 格式注记）。
- 未改：`src/debug` 与 `include/go2cpp/debug` 里的**源码注释**也有一处与实现不一致 ——
  `debug_event_ring.hpp:409/419` 注释写「资源事件记录周期（默认 4）」，实现是 8
  （`src/debug/debug_event_ring.cpp:1433`）。源码只读，**本轮只记录不修**（§7.2 第 5 条）。

### 6.4 结论

**已改进**：两份文档的基线、默认值、行号、测试表、变更记录全部对齐 `a59b17f`；`replay-service.md`
的「独立工程」错误陈述已纠正。剩余风险是「行号会继续漂移」——已在文档顶部写明以符号名为准。

---

## 7. 结论

### 7.1 总评

| 项 | 评级 | 一句话 |
|---|---|---|
| 1 默认配置 | **达标** | 默认全 OFF、零开销；进程内观测仍可用；EventRing/DebugServer 空壳语义明确且有测试契约 |
| 2 扩展性 | **达标** | 4 处真抽象；sink 实现零库改动；写侧字段/序列化需 6 处手工同步；单槽 sink 是已知限制 |
| 3 性能 | **达标** | 新测 27.55 ns/事件（ON）vs 1.96 ns（OFF 空调用）；4 线程 14.19 ns/事件；端到端 6 场景未复测（预算） |
| 4 public API | **达标** | 326 条/约 190 唯一；0 真实 tests-only 泄漏；1 个显式 ForTest 钩子可接受 |
| 5 用法演示 | **达标** | 25 测试源 + 6 脚本 + 4 demo；examples 缺失不修并给理由 |
| 6 文档时效 | **已改进** | 71 行 + 3 处修正；源码注释 1 处矛盾只记录 |
| 7 结论 | **达标 + 已改进** | 不修 5 条，均给理由 |

### 7.2 明确不修项与理由

| # | 项 | 理由 |
|---:|---|---|
| 1 | replay sink 单槽（无多 sink 注册表） | 无并发多录制器需求；改为多槽需 5 处 + M 级重构（`Set/Get`/原子/卸载等待/Recorder 逻辑），收益低于风险 |
| 2 | `EventRing` 写侧新增字段需 6 处手工同步（无反射/schema） | 事件记录是热路径，反射/自动序列化会引入运行期成本；手工同步是性能取舍，且 `EventRecord` 有注释约束 |
| 3 | `SetSignalInstallerForTest` 留在 public 头 | 显式 `ForTest` 命名 + 注释；只服务失败注入，移动需要拆测试友元层（S 级但无必要） |
| 4 | `examples/debug` 不补 | 演示已由 4 个 demo + 6 个脚本覆盖；socket/信号示例在 Windows 不可用，跨平台示例与 `test_debug_dump` 重复（§5.3） |
| 5 | 源码注释「资源事件默认 4」与实现 8 不一致 | `include/go2cpp/debug` **只读**，本轮不能改；已在报告与模块文档记录，建议后续源码轮次修（S 级） |

另：`docs/reports/p2-09-remaining.md:84-93` 的 P3×4（采样计数偏大、`.tmp` 并发、`dead_count`
不清、server Stop 不等订阅线程）**已记录不修理由，本轮不重复论证、不改变结论**。

### 7.3 后续建议（非本轮）

1. 源码轮次修 `debug_event_ring.hpp:409/419` 的注释默认值（4→8），并核对 `debug_config.hpp`
   示例环境变量是否也过期。
2. 若要量化 v6/v7 的端到端收益：用 `tests/bench/run_debug_overhead.sh` + 两个全量构建
   （OFF / ON+REPLAY）跑 3 轮，把结果写回 `docs/modules/debug.md` §8，替换 v5 上界表。
3. 若出现多录制器需求，再把 `SetResourceReplaySink` 升级为固定 2–4 槽注册表（保持 API 兼容：
   旧 `Set/Get` 映射到槽 0）。

---

## 附录 A：本轮命令与结果索引

| 用途 | 命令 | 结果 |
|---|---|---|
| 独立构建 | `cmake -B .build-t3-debug ... && cmake --build .build-t3-debug -j 16` | 1103/1103，exit 0 |
| ctest 规模 | `ctest --test-dir .build-t3-debug -N` | Total Tests: 295 |
| 默认构建 debug 测试 | `GO2CPP_TEST_FILTER=debug_a2 ./.build-t3-debug/go2cpp_tests` 等 13 个 | 全部 `all checks passed` |
| 独立 ctest | `ctest -R "resource_history\|park_wake_pair\|debug_record_correctness"` | 4/4 Passed |
| 单事件基准（ON） | `taskset -c 2,3 /tmp/debug-asm/bin/asm_on emit --n=1000000 --threads=4` ×5 | 27.029–28.078 ns/事件 |
| 单事件基准（OFF） | `taskset -c 2,3 /tmp/debug-asm/bin/asm_off emit --n=1000000 --threads=4` ×5 | 1.889–2.263 ns/事件（空调用） |
| replay sink 回归 | `bash tests/debug/run_replay_sink_lifetime.sh release` | `failures=0 callbacks=3193` |
| API 扫描 | `python3 scripts/scan_public_api.py` | `public_methods=2969 tests_only=394`（全仓）；debug 模块 281/159 |
| 文档引用检查 | `/tmp/check_doc_refs.py`（本轮临时脚本） | 148 处引用：146 直接有效 / 2 需路径解析（人工确认有效） |

## 附录 B：与旧版报告的差异

- 任务给的已知点「DEBUG_DUMP 默认 OFF 时 EventRing 是空壳」已用**代码 + 测试契约**双重证实
  （§1.2），不是转述。
- 任务假设的 `.build-bench` target `go2cpp_bench_debug_overhead` **不存在**（§3.1）；
  本轮改用 `debug_asm_bench` 的单事件口径，并说明为什么不是「没跑」。
- 任务提到的 `parse_dump_command` 实际符号名是 `ParseDumpCommand`（`debug_cli.hpp:117`），
  已按实际名判定（§4.3）。

---

## 8. 代码正确性缺陷清单（大任务 4 追加，2026-11-18）

> **A 组收尾状态（2026-11-30，HEAD `fe48a60`）**：P1 = 0 条未闭（#1 已修）。11 条 = 修 8（#1/#2/#3/#5/#6/#8/#9/#10）+ 不修 3（#4/#7/#11），其中 5 条带变异红绿（#1/#3/#5/#8/#9）；#2/#6/#10 为代码级修复但 OFF 构建无红绿证据（如实保留）。本轮未改 `src/debug`，仅复核 §8.4 处置表。
>
> | ID | 级别 | 最终状态 | 证据 / 理由 |
> |---|---|---|---|
> | #1 | P1 | **已修** | `debug_events.hpp` Push/PushBatch 生产者互斥；`test_debug_events.cpp` 场景 7（8×8000）64000 守恒；变异删锁 → `popped == seen.size()` 红 |
> | #2 | P2 | **已修（ON 构建未验证）** | `m_detached_threads` + Stop 3s 有界等待 + `active_subscribers()`；默认 `GO2CPP_DEBUG_DUMP=OFF` 不编译该路径，遗留 ON 回归 |
> | #3 | P2 | **已修** | `poll_mutex`/`active_dumps`/`poll_cv`；场景 9 断言 Uninstall 阻塞 ≥80ms；变异删 wait → 2 条红 |
> | #4 | P2 | **不修** | 环形覆盖 dropped 计数需改 EventRing 热路径 + 导出 + SUBSCRIBE 协议字段，协议兼容评审后单独做 |
> | #5 | P2 | **已修** | waiting 键改 `(id, task_id)`；场景 8 `Waiting().size()==2`；变异改回 `(id,0)` → 1 条红 |
> | #6 | P3 | **已修（未验证）** | `m_lifecycle_mutex` 串行 Start/Stop；需 ON+TSAN 并发启停用例 |
> | #7 | P3 | **不修** | `Start()==true` 是既有契约，HTTP 为附加能力，`http_last_error()` 已可诊断 |
> | #8 | P3 | **已修** | `NormalizeCapacity`（1..2^18）；场景 8；变异恒等返回 → 3 条红 |
> | #9 | P3 | **已修** | 同 #3 的 poll_mutex；场景 8 `max_in_dump==1`；变异删锁 → 红 |
> | #10 | P3 | **已修（无自动化）** | events 段失败并入 error + `DumpIni` try/catch；缺「仅事件段失败」注入点 |
> | #11 | P3 | **不修** | 线程局部暂存跨线程排空是设计代价，头文件已声明 |


> **审查基线**：`feat/isolated` / `cca9cea`（真树 `/UserData/CodexWorkSpace/Go2cpp`）。
> `src/debug` 与 `include/go2cpp/debug` **只读**，本节只记录缺陷与建议，不改源码。
> 行号以 `cca9cea` 为准；本轮没有全量重建（§9.2 说明），缺陷结论来自代码阅读 + 已有测试证据。

### 8.1 缺陷总表

| # | P | 位置 | 缺陷 | 影响 | 建议 |
|---:|---|---|---|---|---|
| 1 | **P1** | `include/go2cpp/debug/debug_events.hpp:57`、`:172-205`、`:283-294` | `EventBuffer` 声明为「单生产者多消费者」，但 `DebugEventCollector::OnEvent` 被多个 worker 线程同时调用（`:270` 明说「可能来自多个 worker 线程」），`FlushStaging()`（`:470-479`）并发调用 `PushBatch`；`PushBatch` 的 head 是「读-算-写」非原子序列，无 CAS/锁 | 多生产者并发时两个线程可能读到同一 head、覆盖同一槽位：**事件丢失 + `Pushed`/`Dropped` 计数错乱 + 数据竞争（UB）**；TSAN 构建可复现 | 二选一：① head 改为 CAS 预留槽位；② `OnEvent` 的暂存只允许单线程提交（按线程分 `EventBuffer`）。当前注释与实现语义不一致，至少要先改注释 |
| 2 | **P2** | `src/debug/debug_server.cpp:905`（`detach`）、`:957`（`ServeSubscription`）、`:714-748`（`Stop`） | `Stop()` 只 `join` accept 线程与 HTTP 线程，**不等待** `detach` 的 SUBSCRIBE 线程；订阅线程在 `Stop()` 返回后仍会读 `m_stop`/`m_subscribers` 并可能写 socket | 单例堆常驻掩盖了 UAF；但 `~DebugServer()` 是 public（`:619`），嵌入方一旦析构服务对象，订阅线程持有 `this` → **use-after-free**；`Stop()` 的「已停止」契约也不成立 | `Stop()` 增加订阅线程计数等待（`m_subscribers==0` 或 join 线程池）；或把 detach 改成可 join 的线程数组 |
| 3 | **P2** | `include/go2cpp/debug/debug_signal_dump.hpp:196-209`、`:220` | `PollOnce()` 在锁内只快照 `scheduler` 指针，解锁后才用它 dump；并发 `Uninstall()` 会清空绑定，调用方随后销毁 `Scheduler` → 悬垂指针 | signal dump 与卸载并发时 UAF；注释只写「不支持并发 PollOnce」，未约束 Uninstall | 用 `shared_ptr`/引用计数保活，或持锁完成 dump 期间的绑定引用（文档至少明确 Install/Uninstall 与 PollOnce 的同步契约） |
| 4 | **P2** | `src/debug/debug_server.cpp:1000-1010`、`src/debug/debug_event_ring.cpp:868-925` | 环形覆盖导致的事件丢失**没有全局 dropped 计数**：订阅端只能从同线程 `local_seq` 跳号推断，跨线程丢失无法统计（注释 `:1000` 自认「无法从时间戳游标反推」） | 排障时「订阅端少事件」与「本来就没发生」不可区分，违反「没显示 ≠ 没有」的诚实性要求 | `EventRing` 增加每线程 `overwritten` 原子计数并导出到 `SUBSCRIBE` 头/`stats` |
| 5 | **P2** | `include/go2cpp/debug/debug_breakpoints.hpp:209-217`（`m_waiting[id] = std::move(record)`） | 同一断点在被 `Resume` 前再次命中会**覆盖** waiting 记录；多个 G 并发命中同一断点只保留最后一个等待者 | `Waiting()` 丢失「谁在等」；`sequence` 全局唯一的注释（`:259` 附近）在覆盖后不再成立；排查死锁时少证据 | waiting 改为 `multimap<id, HitRecord>` 或按 `(id, task_id)` 存；或在 `ShouldStop` 中对已 waiting 的 id 追加记录 |
| 6 | **P3** | `src/debug/debug_server.cpp:668`、`:714-748` | `m_listen_fd` 由 `Start` 写、`Stop` 读，**无互斥**；`running()` 是原子但不足以保护 fd/路径状态 | 两线程同时 Start/Stop（运维误用）时可能 double-close 或泄漏 fd | 加 `m_lifecycle_mutex` 串行化 Start/Stop，并在头文件注明二者必须串行 |
| 7 | **P3** | `src/debug/debug_server.cpp:686-688`、`:1806`（`StartHttp`） | HTTP 绑定失败只写 `http_last_error`，`Start()` 仍返回 true；`http_port()` 保持 0 | 调用方以 `Start()==true` 判断「探针可用」会误判 | 文档已写「附加能力」；建议 `Start()` 返回值语义或 `http_last_error()` 的检查写入 CLI 帮助 |
| 8 | **P3** | `include/go2cpp/debug/debug_events.hpp:111-112` | `EventBuffer(capacity)` 不校验上限：`capacity + 1U` 在 `capacity==SIZE_MAX` 时回绕为 0，`m_slots` 空 → `Push` 里 `% 0` 除零；`EventBuffer(0)` 则 `Push` 恒 false | 极端参数下除零崩溃（构造参数来自测试/工具，非热路径默认） | 构造时 `capacity = max(1, min(capacity, kMaxCapacity))` 并断言 |
| 9 | **P3** | `include/go2cpp/debug/debug_signal_dump.hpp:190-238` | `PollOnce()` 无互斥：两个线程同时调用会并发 `BuildPath`（同名路径）+ 同时 `++dump_count`（原子但读-改-写非原子整体）+ 同时写同一文件 | 两次 dump 互相截断；计数与实际文件数不一致 | 加 `state.poll_mutex` 串行化 PollOnce（文档已写不支持并发，代码未防） |
| 10 | **P3** | `include/go2cpp/debug/debug_signal_dump.hpp:227-231` | 事件 ini 写失败被 `(void)` 吞掉，只保留主 dump 的失败；`collector->DumpIni(0)` 抛异常也会穿透 `PollOnce`（无 catch） | 排障时误以为「事件段为空」而不是「写失败」 | 把 `events_error` 合并进 `error` 返回；`PollOnce` 外层加 `try/catch` |
| 11 | **P3** | `include/go2cpp/debug/debug_events.hpp:285-292`、`:294-296` | 线程局部暂存：析构只排空**当前线程**，其它线程不足一批的事件永久丢失（头文件 `:70-73` 已如实声明） | 进程退出前最后 < batch 条事件丢失，且无计数 | 析构时无法跨线程排空是设计代价；建议给 `StagedOnThisThread` 加「进程级暂存总数」观测或文档显著提示 |

### 8.2 重点条目展开（任务点名的 4 个方向）

#### 8.2.1 DebugServer Unix socket 生命周期

- **正常路径**：`Start()`（`debug_server.cpp:635-688`）依次做「路径长度校验 → socket → unlink 旧文件 → bind → chmod 0600 → listen → 记录 path → 起 accept 线程 → StartHttp」；每条失败分支都 `close` 并（bind 之外）`unlink`，**没有 fd 泄漏**；线程创建失败也回滚 `m_running` 与 socket 文件（`:670-680`）。这部分是干净的。
- **缺口在停止路径**：`Stop()`（`:714-748`）只 `join` accept 线程，`SUBSCRIBE` 走 `std::thread(...).detach()`（`:899-908`），`Stop()` 无法等待。`ServeSubscription` 循环条件是 `m_stop`（`:1015` 附近），`Stop()` 置真后它会在下一轮退出，但**退出前仍访问 `this`**。单例 `Instance()` 是堆上常驻（`:110`），进程级使用不会 UAF；**嵌入方析构 `DebugServer`（析构函数 public，`:619`）才是真实风险**。→ P2（#2）。
- **次生问题**：`m_listen_fd` 无锁（#6）；HTTP 失败静默（#7）。
- **已有测试覆盖**：`tests/debug/test_debug_platform.cpp` 覆盖 OFF 构建 `Start()==false` + `debug-dump-disabled`；`run_subscribe_demo.sh` 覆盖 ON 构建的订阅推送，但**没有「Stop 时仍有订阅连接」的回归**——建议补一条（本轮未做，见 §9.4）。

#### 8.2.2 事件 ring 满/丢失

- 普通区 256 / 关键区 64（`debug_event_ring.hpp:538-545`），写满后**覆盖最旧**（`debug_event_ring.cpp:868-925` 的 ring 推进）；`Snapshot(max)` 只返回最近 `max` 条（`:1129`）。
- 丢失分三层：① 写侧覆盖（无计数，见 #4）；② `EventBuffer` 满丢弃（`Dropped()` 有计数，`debug_events.hpp:196-210`）；③ 采集器线程暂存未提交（析构丢失，见 #11）。
- `DebugEventCollector` 的 `Dropped()` 只统计 ②；`EventRing` 的覆盖 ① 没有任何导出。订阅协议的注释（`debug_server.cpp:1000`）明确「跨线程事件的丢失无法从时间戳游标反推」——这是**已知且诚实**的局限，但没有补计数，排障时不可量化。→ P2（#4）。
- 测试证据：`test_debug_events.cpp` 场景 2/4 断言「满则 dropped 增长、captured 不增长」；`test_debug_platform.cpp` 在 ON 构建断言 256/64 覆盖语义（`GO2CPP_DEBUG_DUMP` 两个分支都跑）。

#### 8.2.3 断点命中竞态

- `ShouldStop()` 全表加锁（`debug_breakpoints.hpp:185-219`），逐个过滤 enabled/name/task_id，命中后 `++hits`、`++m_total_hits`、`once` 失效、`m_waiting[id]=record`。
- **竞态 1（覆盖）**：同一 id 未 `Resume` 前被再次命中 → `m_waiting[id]` 被覆盖（#5）。多 G 同时经过同一 `Checkpoint` 时，`Waiting()` 只剩最后一个 G 的证据。
- **竞态 2（设计性非阻塞）**：`Checkpoint()` 命中后**不停**（注释 `:355-362` 明说「不阻塞，调用方自行等待」），所以「命中」与「G 实际停住」是两件事；`hits` 会随轮询快速增长，不是「停顿次数」。这是设计取舍，不是缺陷，但报告与文档必须写清（本轮矩阵把 `Checkpoint` 归入已覆盖）。
- **`once` 语义**：命中后 `enabled=false` 但条目保留（`:203-205`），`Hits` 仍可读；`Remove` 前一直占表。长时间运行 + 大量一次性断点会缓慢增长（#8 的 P3 邻域，未单列）。
- 测试证据：`test_debug_breakpoints.cpp` 覆盖 skip/once/task_id/Resume；本轮补测新增 `ShouldStop`/`ScopedCheckpoint`/`Checkpoint` 的直接调用（§9.2）。

#### 8.2.4 signal dump 重入

- 设计是**正确方向**的：信号处理器只做一次 `requested` 原子置位（`debug_signal_dump.hpp:300-302`），真正的 dump 在 `PollOnce()`（普通上下文）执行；头文件 `:20-49` 明确「绝不能在信号上下文里 dump」。这一点没有 async-signal-safety 违规（无 malloc/stdio/锁进入 handler）。
- 缺口：① `PollOnce` 自身**不可重入/不可并发**（#9）；② 与 `Uninstall` 的绑定竞态（#3）；③ 事件写失败吞错（#10）。
- 测试证据：`test_debug_signal_dump.cpp` 覆盖 Install/Uninstall/PollOnce 无请求 11 ns；`run_diagnostic_e2e.sh` 未覆盖并发 PollOnce（本轮未补，见 §9.4）。

### 8.3 与旧报告的关系

- 旧报告 §5.3 记录的 P3×4（采样计数偏大、`.tmp` 并发、`dead_count` 不清、server Stop 不等订阅线程）里，「server Stop 不等订阅线程」本轮**升级为 P2**（#2），并补了 `detach` 的具体位置与 UAF 触发条件；其余三条维持 P3，不重复论证。
- 新增 P1 一条（#1 多生产者 `PushBatch`），这是旧报告 §4.2 把 `EventBuffer` 判为「无锁安全」时**没有区分单/多生产者**的空白。

---

### 8.4 处置结论表（P1/P2/P3 逐条，大任务 4 收尾）

> **处置基线**：`feat/isolated` @ `8fbe420`（真树 `/UserData/CodexWorkSpace/Go2cpp`）。
> 处置与验证期间他人并行提交使 HEAD 前进到 `c5ca331`；本轮改动始终是**工作区未提交修改**，验收跑在包含该提交的工作树上（未 commit）。
> §8.1 的行号基于 `cca9cea`，本轮按 `8fbe420` 复核；源码已修改，行号会继续漂移，以符号名为准。
> §8 开头的「`src/debug` / `include/go2cpp/debug` 只读」是上一轮（审查）的约束；本轮为**处置轮**，
> 已按任务授权修改这两个目录，其余文件（含他人未提交的 `net_types.hpp`）未触碰。
>
> **验收命令**：`ctest --test-dir .build-t4-debugp23 -R debug --output-on-failure` → **5/5 passed**（连续 3 次）。
> 说明：曾有一次 `go2cpp_debug_module_demo` 瞬时失败，单跑及随后连续 3 次均通过；未能定位到与本次改动的
> 因果关系（demo 自带 SIGUSR1/跟随时限，属已知时序敏感），如实记录，不写成「从未失败」。
> 分模块：`GO2CPP_TEST_FILTER=debug_events|debug_breakpoints|debug_signal_dump` → 均 `all checks passed`。

| # | P | 缺陷（§8.1） | 处置 | 修复点 / 不修理由 | 测试覆盖 | 变异（改坏→红→还原→绿） |
|---:|---|---|---|---|---|---|
| 1 | **P1** | 多生产者 `PushBatch` 数据竞争（head 读-算-写非原子） | **修** | `debug_events.hpp`：`Push`/`PushBatch` 增加生产者互斥 `m_push_mutex`，把 head 的「读-算-写」整体串行化（每批只取一次锁，批量化后开销摊到 1/32）；类注释由「单生产者」改为「多生产者」，并声明消费者侧仍无锁 | `test_debug_events.cpp` 场景 7：8 线程 × 8000 条并发 `PushBatch`，断言 `Pushed()==64000`、64k 个 `task_id` 无重复、`Pop` 数量守恒 | 删除两处 `push_lock` → `test_debug_events.cpp:446 popped == seen.size()` 失败（build 21.4s）；还原后绿 |
| 2 | **P2** | `Stop()` 不等 detach 的 SUBSCRIBE 线程（UAF 风险） | **修（代码）/ 未验证** | `debug_server.hpp/cpp`：新增 `m_detached_threads`（accept 循环在**线程创建前** +1、线程退出 -1，覆盖「已创建未进函数」窗口）；`Stop()` 在拆监听资源前做 3s 有界等待，超时写 `stop-subscriber-timeout`（不静默）；新增 `active_subscribers()` 观测 | **无**：默认 `GO2CPP_DEBUG_DUMP=OFF` 构建不编译 socket/订阅路径，本构建无法红绿 | 未做（OFF 构建无该路径）。**遗留**：需 ON 构建补「Stop 时仍有订阅连接」回归 |
| 3 | **P2** | `PollOnce()` 与 `Uninstall()` 竞态（悬垂 Scheduler） | **修** | `debug_signal_dump.hpp`：`State` 增 `poll_mutex` / `active_dumps` / `poll_cv`；`PollOnce` 持锁登记在途计数（RAII 撤销），`Uninstall` 解绑后 `wait` 到计数归零才返回；新增 `SetDumpHookForTest` 测试钩子；文件头补同步契约 | `test_debug_signal_dump.cpp` 场景 9：dump 进行中调用 `Uninstall()` 必须阻塞 ≥80ms，且返回时 dump 已完成 | 删除 `poll_cv.wait(...)` → `test_debug_signal_dump.cpp:363 waited_ms >= 80` + `:364 dump_done` 失败（10.1s）；还原后绿 |
| 4 | **P2** | 环形覆盖无全局 dropped 计数 | **不修** | 需同时改 EventRing 写路径（热路径加原子）、头文件导出、`SUBSCRIBE` 头/`stats` 协议字段三处；本轮预算内无法完成「改+测+变异」闭环，且涉及订阅协议兼容。不是「不值得修」，是**本轮未做**（建议下一轮单项处理） | — | — |
| 5 | **P2** | 断点 waiting 覆盖（只留最后一个 G） | **修** | `debug_breakpoints.hpp`：`m_waiting` 键改为 `(断点 id, task_id)`，多 G 命中各留一条；同一 G 重复命中只刷新自己的记录（不会无界增长）；`Resume(id)` 清除该断点全部等待记录，`Waiting()` 返回全部等待者 | 场景 8：两个 G 命中同一断点 → `Waiting().size()==2`；同一 G 重复命中后仍为 2 | 键改回 `(id, 0)`（复刻旧覆盖行为）→ `test_debug_breakpoints.cpp:298 waiting.size() == 2` 失败（11.5s）；还原后绿 |
| 6 | **P3** | `m_listen_fd` 无互斥（Start/Stop 并发） | **修（代码）/ 未验证** | `debug_server.hpp/cpp`：新增 `m_lifecycle_mutex`，`Start`/`Stop` 全程串行；`Stop` 注释写清「会等待订阅线程」 | 无（OFF 构建不进入 socket 路径；并发 Start/Stop 的竞争需 ON+TSAN 才能证伪） | 未做。**遗留**：ON+TSAN 并发启停用例 |
| 7 | **P3** | HTTP 绑定失败静默（`Start()` 仍 true） | **不修** | `Start()==true` 是既有契约：HTTP 在文档中明确为「附加能力」，失败原因由 `http_last_error()` 提供；改返回值语义会破坏 CLI/测试/嵌入方的现有判断 | — | — |
| 8 | **P3** | `EventBuffer(capacity)` 未校验（回绕除零） | **修** | `debug_events.hpp`：新增 `NormalizeCapacity`（0→1，上限 `2^18`）并用于构造，杜绝 `SIZE_MAX+1` 回绕成 0 后 `%0` | `test_debug_events.cpp` 场景 8：`EventBuffer(0)` 与 `EventBuffer(SIZE_MAX)` 均可构造并 Push，`Capacity()` 落在 [1, 2^18] | `NormalizeCapacity` 改为 `return capacity;` → `:452`/`:453`/`:456` 三条断言失败（8.3s）；还原后绿 |
| 9 | **P3** | `PollOnce()` 不可并发（同名文件互相截断） | **修** | 同 #3：`State::poll_mutex` 覆盖整个 dump，两线程不再并发 `BuildPath`/写文件/递增计数 | 场景 8：4 线程 × 12 轮 `raise(SIGUSR1)`+`PollOnce`，钩子内并发计数 `max_in_dump==1` | 删除 `poll_lock` → `test_debug_signal_dump.cpp:329 max_in_dump.load() == 1` 失败（9.8s）；还原后绿 |
| 10 | **P3** | events ini 写失败被吞 / `DumpIni` 异常穿透 | **修（代码）/ 无自动化测试** | `debug_signal_dump.hpp`：事件段失败写回 `error`（`events: ...`），`DumpIni` 包 `try/catch`（含 `std::exception` 与 `...`） | 无可控的「仅事件段失败」注入点：需构造 ~4KB 路径使主 dump 成功、`path + ".events.ini"` 超限，测试成本高于收益，本轮不加 | 未做（无测试则不做变异，避免「假变异」） |
| 11 | **P3** | 线程局部暂存：析构只排空当前线程，其余线程 < batch 条丢失 | **不修** | 头文件已如实声明该代价；进程退出时丢失的条数在进程内不可观测（析构后已无法读计数）；加「进程级暂存总数」会给 `OnEvent` 引入跨线程原子争用，违背「回调不阻塞/不争夺」的设计前提 | — | — |

**汇总**：11 条 = 修 8（#1/#2/#3/#5/#6/#8/#9/#10）+ 不修 3（#4/#7/#11）；8 条修复中 **5 条带「测试+变异红绿」**（#1/#3/#5/#8/#9），3 条为代码级修复但受构建配置或注入点限制**未验证**（#2/#6/#10）。未做项不写成已完成。

### 8.5 变异证据（改坏 → 测试红 → 还原 → 绿）

统一命令（真树、独立 build `.build-t4-debugp23`，Release）：

```bash
cmake --build .build-t4-debugp23 -j8 --target go2cpp_tests
GO2CPP_TEST_FILTER=<module> .build-t4-debugp23/go2cpp_tests
```

| 变异点 | 改坏方式 | 红输出（摘要） | 还原后 |
|---|---|---|---|
| P1 #1 | 删除 `Push`/`PushBatch` 两处 `push_lock` | `test_debug_events.cpp:446: check failed: popped == seen.size()`；`[test] failures=1` | 绿 |
| P2 #3 | 删除 `Uninstall` 的 `poll_cv.wait(...)` | `:363 waited_ms >= 80`、`:364 dump_done` 失败；`failures=2` | 绿 |
| P2 #5 | `make_pair(id, task_id)` → `make_pair(id, 0)`（复刻覆盖） | `test_debug_breakpoints.cpp:298 waiting.size() == 2`；`failures=1` | 绿 |
| P3 #8 | `NormalizeCapacity` 改为 `return capacity;` | `:452 Capacity() >= 1`、`:453 Push`、`:456 Capacity() <= 2^18` 失败 | 绿 |
| P3 #9 | 删除 `PollOnce` 的 `poll_lock` | `test_debug_signal_dump.cpp:329 max_in_dump.load() == 1`；`failures=1` | 绿 |

还原后最终验证：上述三个 filter 全部 `all checks passed`；`ctest -R debug` 连续 3 次 **5/5 passed**。

**覆盖缺口（如实声明）**：本轮验收构建是默认配置（`GO2CPP_DEBUG_DUMP=OFF`），`DebugServer` 的
socket/订阅路径不参与编译，因此 #2（Stop 等订阅线程）与 #6（lifecycle mutex）只有代码修复、没有
红绿证据；#10 缺少「仅事件段失败」的可控注入点。三者列为遗留项，建议后续用
`-DGO2CPP_DEBUG_DUMP=ON` 的独立构建（配合 `tests/debug/run_subscribe_demo.sh` 与新的
「Stop 时仍有订阅连接」用例）补齐，再补 #2/#6 的变异。

### 8.6 D 阶段 r1 新增 P1（C41）处置：暂存槽 owner 悬垂（2026-11-27）

> 来源：`docs/reports/t3/audit-debug-r1.md` D-1（审查为代码级论证，未跑 ASan）。本节记录修复 + ASan 复现证据。

- **缺陷**：`DebugEventCollector` 的线程局部暂存槽 `StagingSlot::owner` 是**裸指针**；实例 A 销毁后，
  同线程用 B 触发 `OnEvent` 时走 `staging.owner != this` 分支，执行 `staging.owner->m_buffer.PushBatch(...)`，
  解引用已析构的 A → heap-use-after-free（`debug_events.hpp:293-299` 原实现）。
- **修复（方案 A，保 API/ABI 语义）**：`StagingSlot` 改存 64 位实例 ID（`m_instance_id`，构造时由全局原子
  计数器分配）；新增存活注册表（构造注册、析构注销）；切换 owner 时先 `FindLiveInstance(owner_id)`：
  仍存活则按原语义排空旧暂存，已销毁则**丢弃**并重绑。`OnEvent` 热路径只多一次 uint64 比较（无锁、零分配）；
  注册表仅在实例切换分支加锁。公开 API 签名不变。
- **测试**：`test_debug_events.cpp` 场景 9（A 写入暂存 → `delete A` → 同线程 B.OnEvent，断言
  `StagedOnThisThread()==1`、`Pending()==1`、事件 `task_id==2002` 且不串入 A）；独立复现
  `tests/debug/asan_c41_stale_owner_repro.cpp`（手工 ASan 编译，不加入 ctest 显式源列表）。
- **ASan 红→绿**：修复前 `heap-use-after-free`（栈 `EventBuffer::PushBatch` ← `OnEvent`，freed by
  `~DebugEventCollector`）→ 修复后 `OK`；变异（删析构注销）再次 UAF → 还原绿。
- **回归与开销**：`.build-p204` `ctest -R debug` **6/6 passed**（`GO2CPP_TEST_FILTER=debug_events`
  all checks passed）；`OnEvent` 热路径 5 轮中位 6.208→5.858 ns/event（−5.6%，在测量噪声内，满足 <5% 预算）。
- **遗留**：注册表只防「同线程顺序销毁后复用」；并发析构与 `OnEvent` 重叠仍属调用方生命周期契约
  （对象必须比注册它的 Scheduler 活得久），未扩大修复范围。

## 9. public API 100% 覆盖矩阵（大任务 4 追加）

### 9.1 口径

- 扫描：`scripts/scan_public_api.py` 的 `public_methods()` 过滤 `include/go2cpp/debug/*.hpp`（14 个头），只采集**类/结构体显式 `public:` 区段**；
- 脚本口径：**281 条 / 159 唯一**（与旧报告 §4.1 一致）；
- 手工补齐脚本口径外的自由函数与静态方法：`debug_cli.hpp` 9 个、`debug_config.hpp` 7 个、`debug_resources.hpp` 29 个（含重载）；
- 去重后本矩阵共 **197 条目**（含类型名/构造/表达式误报 19 条、`GO2CPP_DIAGNOSTIC=OFF` 条件未编译 17 条、private 辅助 3 条）；
- 证据判据：`tests/debug/*.cpp|*.sh|*.py` 中出现**直接调用**（`Name(` / `obj.Name(` / `Type::Name(`），不是间接路径。

### 9.2 本轮补测

新增 `tests/debug/test_debug_api_extra.cpp`（**293 行 / 112 个 `CHECK`，纯 ASCII**，独立 `main`），覆盖脚本口径外/现有测试未直接调用的 public API：

| 类别 | 覆盖 API |
|---|---|
| `EventBuffer` | `PushBatch` / `PeekAt` / `Capacity` / `Size` / `Pushed` / `Dropped` / `Clear` |
| `DebugEventCollector` | `SetFlushBatch` / `FlushBatch` / `StagedOnThisThread` / `Flush` / `OnEvent` / `Peek` / `Drain` / `Clear` / `DumpText` |
| `TextDump` | `Head` / `Key` / `KeyHex` / `Raw` / `str` / `Take` |
| `DebugBreakpoints` / `ScopedCheckpoint` | `Add` / `ShouldStop` / `Hits` / `TotalHits` / `Waiting` / `Resume` / `ResumeAll` / `SetEnabled` / `Size` / `Snapshot` / `DumpText` / `ResetStats` / `Clear` / `Remove` / `Checkpoint` / `id` / `hit` |
| 同步代理 | `DebugMutex` / `DebugConditionVariable` / `DebugWaitGroup` 的空指针构造 + `Held`/`Waiters`/`Count`/`Snapshot`/`Dump` |
| `DebugServer` | `running` / `http_running` / `http_port` / `DefaultPath` / `DefaultHttpPort` |
| `EventRing` | `BindProcessor` / `UnbindProcessor` / `BoundProcessor` / `BindTask` / `UnbindTask` / `BoundTask` / `ThreadCount` / `DroppedThreads` / `PublishedEvents` |
| 资源自由函数 | `ResourceKindName` / `ParseResourceKind` / `ResourceResultName` / `ResourceValueDigest` / `StackSampleEvery` / `FiberChainSampleEvery` / `ResourceStackSampleEvery` / `ResourceChainSampleEvery` / `FiberStateNameForDebug` / `GetResourceReplaySink` / `LookupResourceAddress` / `ResetStackSamples` / `ResetFiberChains` / `ResetResourceRegistry` / `StackSampleCount` / `StackSampleDropped` / `FiberChainCount` / `FiberChainDropped` / `ResourceAliveCount` |

注册：`cmake/Go2CppTests.cmake:1254-1263` 新增独立 target `go2cpp_debug_api_extra`（独立 `main`，不并入 `go2cpp_tests`；`add_test` 注册，TIMEOUT 120）。

验证证据（`cca9cea` 工作树，未 commit）：
- `g++ -std=c++20 -O2 -Iinclude -Itests -fsyntax-only tests/debug/test_debug_api_extra.cpp` → **通过**；
- 链接运行（复用 `.build-p204` 既有库，见 §9.5 说明）：`debug api extra: all checks passed`（112 个 `CHECK`，0 failure，exit 0）。

### 9.3 完整矩阵（197 条目）

状态说明：✅ = 已有 `tests/debug` 直接调用；✅(补) = 本轮补测；⚠️ = `GO2CPP_DIAGNOSTIC=OFF` 条件未编译；➖ = 类型名/构造/表达式/private 辅助，不是可调用 API；❌ = 真实缺失。

| # | API | 声明 file:line | tests/debug 证据 | 状态 |
|---:|---|---|---|---|
| 1 | `AddWakeTarget` | `include/go2cpp/debug/diagnostic_agent.hpp:441` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 2 | `BindProcessor` | `include/go2cpp/debug/debug_event_ring.hpp:585` | tests/debug/test_debug_api_extra.cpp:224 | ✅(补) |
| 3 | `BindTask` | `include/go2cpp/debug/debug_event_ring.hpp:596` | tests/debug/test_debug_api_extra.cpp:233 | ✅(补) |
| 4 | `BoundProcessor` | `include/go2cpp/debug/debug_event_ring.hpp:589` | tests/debug/test_debug_api_extra.cpp:226 | ✅(补) |
| 5 | `BoundTask` | `include/go2cpp/debug/debug_event_ring.hpp:600` | tests/debug/test_debug_api_extra.cpp:235 | ✅(补) |
| 6 | `Capacity` | `include/go2cpp/debug/debug_events.hpp:198` | tests/debug/test_debug_events.cpp:95 | ✅ |
| 7 | `CaptureFiberChain` | `include/go2cpp/debug/debug_resources.hpp:269` | — | ❌ |
| 8 | `CaptureStackSample` | `include/go2cpp/debug/debug_resources.hpp:200` | tests/debug/test_resource_history.cpp:158 | ✅ |
| 9 | `Captured` | `include/go2cpp/debug/debug_events.hpp:338` | tests/debug/test_debug_events.cpp:159 | ✅ |
| 10 | `Clear` | `include/go2cpp/debug/debug_breakpoints.hpp:149` | tests/debug/test_debug_breakpoints.cpp:46 | ✅ |
| 11 | `Components` | `include/go2cpp/debug/debug_server.hpp:140` | tests/debug/test_debug_a2.cpp:707 | ✅ |
| 12 | `Count` | `include/go2cpp/debug/debug_sync.hpp:133` | tests/debug/test_debug_sync.cpp:200 | ✅ |
| 13 | `CurrentCursor` | `include/go2cpp/debug/debug_event_ring.hpp:627` | tests/debug/test_debug_dump.cpp:849 | ✅ |
| 14 | `DebugCategoryName` | `include/go2cpp/debug/debug_config.hpp:82` | tests/debug/category_filter_demo.cpp:83 | ✅ |
| 15 | `DebugCategoryOf` | `include/go2cpp/debug/debug_event_ring.hpp:663` | tests/debug/category_filter_demo.cpp:69 | ✅ |
| 16 | `DebugConditionVariable` | `include/go2cpp/debug/debug_sync.hpp:89` | type/ctor/expr, not an API | ➖ |
| 17 | `DebugEventCollector` | `include/go2cpp/debug/debug_events.hpp:258` | type/ctor/expr, not an API | ➖ |
| 18 | `DebugFiber` | `include/go2cpp/debug/debug_fiber.hpp:111` | type/ctor/expr, not an API | ➖ |
| 19 | `DebugMutex` | `include/go2cpp/debug/debug_sync.hpp:56` | type/ctor/expr, not an API | ➖ |
| 20 | `DebugScheduler` | `include/go2cpp/debug/debug_scheduler.hpp:141` | type/ctor/expr, not an API | ➖ |
| 21 | `DebugServer` | `include/go2cpp/debug/debug_server.hpp:113` | tests/debug/test_debug_platform.cpp:6 | ✅ |
| 22 | `DebugWaitGroup` | `include/go2cpp/debug/debug_sync.hpp:120` | type/ctor/expr, not an API | ➖ |
| 23 | `DefaultDumpFileName` | `include/go2cpp/debug/debug_cli.hpp:242` | tests/debug/test_debug_cli.cpp:113 | ✅ |
| 24 | `DefaultHttpPort` | `include/go2cpp/debug/debug_server.hpp:171` | tests/debug/test_debug_platform.cpp:344 | ✅ |
| 25 | `DefaultPath` | `include/go2cpp/debug/debug_server.hpp:158` | tests/debug/resource_history_demo.cpp:65 | ✅ |
| 26 | `DefaultSocketPath` | `include/go2cpp/debug/diagnostic_agent.hpp:520` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 27 | `DiagnosticAgent` | `include/go2cpp/debug/diagnostic_agent.hpp:363` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 28 | `Drain` | `include/go2cpp/debug/debug_events.hpp:318` | tests/debug/test_debug_events.cpp:216 | ✅ |
| 29 | `Dropped` | `include/go2cpp/debug/debug_events.hpp:208` | tests/debug/test_debug_events.cpp:133 | ✅ |
| 30 | `DroppedThreads` | `include/go2cpp/debug/debug_event_ring.hpp:612` | tests/debug/test_debug_api_extra.cpp:243 | ✅(补) |
| 31 | `Dump` | `include/go2cpp/debug/debug_scheduler.hpp:193` | tests/debug/test_debug_a2.cpp:735 | ✅ |
| 32 | `DumpChannel` | `include/go2cpp/debug/diagnostic_agent.hpp:438` | tests/debug/test_debug_dump.cpp:389 | ✅ |
| 33 | `DumpCount` | `include/go2cpp/debug/debug_signal_dump.hpp:240` | tests/debug/test_debug_signal_dump.cpp:136 | ✅ |
| 34 | `DumpIni` | `include/go2cpp/debug/debug_events.hpp:400` | tests/debug/test_debug_events.cpp:241 | ✅ |
| 35 | `DumpJson` | `include/go2cpp/debug/debug_event_ring.hpp:648` | tests/debug/debug_asm_bench.cpp:282 | ✅ |
| 36 | `DumpText` | `include/go2cpp/debug/debug_breakpoints.hpp:286` | tests/debug/debug_asm_bench.cpp:281 | ✅ |
| 37 | `Enabled` | `include/go2cpp/debug/debug_event_ring.hpp:643` | tests/debug/category_filter_demo.cpp:108 | ✅ |
| 38 | `EnsureDebugConfigEnv` | `include/go2cpp/debug/debug_config.hpp:153` | type/ctor/expr, not an API | ➖ |
| 39 | `EventBuffer` | `include/go2cpp/debug/debug_events.hpp:111` | type/ctor/expr, not an API | ➖ |
| 40 | `Execute` | `include/go2cpp/debug/diagnostic_agent.hpp:510` | tests/debug/test_ctx_cancel.cpp:42 | ✅ |
| 41 | `Fail` | `include/go2cpp/debug/diagnostic_protocol.hpp:333` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 42 | `Feed` | `include/go2cpp/debug/diagnostic_protocol.hpp:325` | tests/debug/test_diagnostic.cpp:186 | ✅ |
| 43 | `Fiber` | `include/go2cpp/debug/debug_fiber.hpp:113` | type/ctor/expr, not an API | ➖ |
| 44 | `FiberChainCount` | `include/go2cpp/debug/debug_resources.hpp:286` | tests/debug/test_resource_history.cpp:175 | ✅ |
| 45 | `FiberChainDropped` | `include/go2cpp/debug/debug_resources.hpp:288` | tests/debug/test_debug_api_extra.cpp:272 | ✅(补) |
| 46 | `FiberChainSampleEvery` | `include/go2cpp/debug/debug_resources.hpp:455` | tests/debug/test_debug_api_extra.cpp:257 | ✅(补) |
| 47 | `FiberFunctions` | `include/go2cpp/debug/diagnostic_agent.hpp:470` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 48 | `FiberStateNameForDebug` | `include/go2cpp/debug/debug_resources.hpp:293` | tests/debug/test_debug_api_extra.cpp:260 | ✅(补) |
| 49 | `FindResourceByAddress` | `include/go2cpp/debug/debug_resources.hpp:143` | tests/debug/resource_history_demo.cpp:98 | ✅ |
| 50 | `Flush` | `include/go2cpp/debug/debug_events.hpp:294` | tests/debug/test_debug_api_extra.cpp:124 | ✅(补) |
| 51 | `FlushBatch` | `include/go2cpp/debug/debug_events.hpp:305` | tests/debug/test_debug_api_extra.cpp:103 | ✅(补) |
| 52 | `FlushStaging` | `include/go2cpp/debug/debug_events.hpp:285` | type/ctor/expr, not an API | ➖ |
| 53 | `GO2CPP_DEBUG_CONCAT` | `include/go2cpp/debug/debug_event_ring.hpp:704` | type/ctor/expr, not an API | ➖ |
| 54 | `GetResourceReplaySink` | `include/go2cpp/debug/debug_resources.hpp:424` | tests/debug/test_debug_api_extra.cpp:263 | ✅(补) |
| 55 | `HandleCommand` | `include/go2cpp/debug/debug_server.hpp:148` | tests/debug/test_debug_a2.cpp:713 | ✅ |
| 56 | `HandleHttpRequest` | `include/go2cpp/debug/debug_server.hpp:190` | tests/debug/test_debug_platform.cpp:346 | ✅ |
| 57 | `HandleJsonCommand` | `include/go2cpp/debug/debug_server.hpp:155` | tests/debug/test_debug_a2.cpp:1341 | ✅ |
| 58 | `Head` | `include/go2cpp/debug/debug_dump.hpp:98` | tests/debug/test_debug_api_extra.cpp:135 | ✅(补) |
| 59 | `Held` | `include/go2cpp/debug/debug_sync.hpp:70` | tests/debug/test_debug_sync.cpp:142 | ✅ |
| 60 | `HelpText` | `include/go2cpp/debug/diagnostic_agent.hpp:525` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 61 | `Hits` | `include/go2cpp/debug/debug_breakpoints.hpp:268` | tests/debug/test_debug_breakpoints.cpp:64 | ✅ |
| 62 | `Info` | `include/go2cpp/debug/debug_fiber.hpp:128` | — | ❌ |
| 63 | `Install` | `include/go2cpp/debug/debug_signal_dump.hpp:111` | tests/debug/test_debug_signal_dump.cpp:109 | ✅ |
| 64 | `InstallDiagnosticFiber` | `include/go2cpp/debug/diagnostic_agent.hpp:497` | tests/debug/test_diagnostic.cpp:726 | ✅ |
| 65 | `Instance` | `include/go2cpp/debug/debug_breakpoints.hpp:126` | tests/debug/debug_subscribe_demo.cpp:68 | ✅ |
| 66 | `KeyHex` | `include/go2cpp/debug/debug_dump.hpp:142` | tests/debug/test_debug_api_extra.cpp:137 | ✅(补) |
| 67 | `Lookup` | `include/go2cpp/debug/debug_fiber.hpp:197` | tests/debug/test_debug_fiber.cpp:74 | ✅ |
| 68 | `LookupFiberChain` | `include/go2cpp/debug/debug_resources.hpp:284` | — | ❌ |
| 69 | `LookupResource` | `include/go2cpp/debug/debug_resources.hpp:141` | tests/debug/test_resource_history.cpp:80 | ✅ |
| 70 | `LookupResourceAddress` | `include/go2cpp/debug/debug_resources.hpp:149` | tests/debug/test_debug_api_extra.cpp:264 | ✅(补) |
| 71 | `LookupStackSample` | `include/go2cpp/debug/debug_resources.hpp:217` | tests/debug/test_resource_history.cpp:161 | ✅ |
| 72 | `MachineStateName` | `include/go2cpp/debug/debug_scheduler.hpp:402` | type/ctor/expr, not an API | ➖ |
| 73 | `Next` | `include/go2cpp/debug/diagnostic_protocol.hpp:344` | tests/debug/test_diagnostic.cpp:187 | ✅ |
| 74 | `OnEvent` | `include/go2cpp/debug/debug_events.hpp:270` | tests/debug/test_debug_cli.cpp:244 | ✅ |
| 75 | `ParseDumpCommand` | `include/go2cpp/debug/debug_cli.hpp:117` | tests/debug/test_debug_cli.cpp:92 | ✅ |
| 76 | `ParseResourceKind` | `include/go2cpp/debug/debug_resources.hpp:104` | tests/debug/test_debug_api_extra.cpp:251 | ✅(补) |
| 77 | `Peek` | `include/go2cpp/debug/debug_events.hpp:351` | tests/debug/test_debug_events.cpp:158 | ✅ |
| 78 | `PeekAt` | `include/go2cpp/debug/debug_events.hpp:143` | tests/debug/test_debug_api_extra.cpp:80 | ✅(补) |
| 79 | `Pending` | `include/go2cpp/debug/debug_events.hpp:331` | tests/debug/test_debug_cli.cpp:246 | ✅ |
| 80 | `PollOnce` | `include/go2cpp/debug/debug_signal_dump.hpp:190` | tests/debug/test_debug_signal_dump.cpp:100 | ✅ |
| 81 | `PopResponse` | `include/go2cpp/debug/diagnostic_agent.hpp:184` | tests/debug/test_diagnostic.cpp:128 | ✅ |
| 82 | `PrimitiveHintScope` | `include/go2cpp/debug/debug_event_ring.hpp:516` | type/ctor/expr, not an API | ➖ |
| 83 | `ProcessorStateName` | `include/go2cpp/debug/debug_scheduler.hpp:392` | type/ctor/expr, not an API | ➖ |
| 84 | `PublishSeq` | `include/go2cpp/debug/debug_event_ring.hpp:619` | tests/debug/test_resource_history.cpp:96 | ✅ |
| 85 | `PublishedEvents` | `include/go2cpp/debug/debug_event_ring.hpp:614` | tests/debug/test_debug_platform.cpp:219 | ✅ |
| 86 | `Push` | `include/go2cpp/debug/debug_events.hpp:115` | tests/debug/test_debug_events.cpp:101 | ✅ |
| 87 | `PushBatch` | `include/go2cpp/debug/debug_events.hpp:172` | tests/debug/test_debug_api_extra.cpp:71 | ✅(补) |
| 88 | `PushRequest` | `include/go2cpp/debug/diagnostic_agent.hpp:182` | tests/debug/test_diagnostic.cpp:121 | ✅ |
| 89 | `Pushed` | `include/go2cpp/debug/debug_events.hpp:206` | tests/debug/test_debug_events.cpp:132 | ✅ |
| 90 | `ReadSince` | `include/go2cpp/debug/debug_event_ring.hpp:635` | tests/debug/debug_asm_bench.cpp:355 | ✅ |
| 91 | `Record` | `include/go2cpp/debug/debug_event_ring.hpp:556` | tests/debug/debug_asm_bench.cpp:146 | ✅ |
| 92 | `RecordResourceEvent` | `include/go2cpp/debug/debug_resources.hpp:374` | tests/debug/test_debug_record_correctness.cpp:91 | ✅ |
| 93 | `RecordSampled` | `include/go2cpp/debug/debug_event_ring.hpp:565` | tests/debug/test_debug_platform.cpp:216 | ✅ |
| 94 | `RecordTimer` | `include/go2cpp/debug/debug_event_ring.hpp:577` | tests/debug/test_debug_platform.cpp:217 | ✅ |
| 95 | `Recv` | `include/go2cpp/debug/diagnostic_agent.hpp:166` | tests/debug/debug_subscribe_demo.cpp:94 | ✅ |
| 96 | `Register` | `include/go2cpp/debug/debug_fiber.hpp:184` | tests/debug/test_debug_a2.cpp:1329 | ✅ |
| 97 | `RegisterChannel` | `include/go2cpp/debug/diagnostic_agent.hpp:411` | tests/debug/diagnostic_deadlock_demo.cpp:77 | ✅ |
| 98 | `RegisterContext` | `include/go2cpp/debug/diagnostic_agent.hpp:461` | tests/debug/test_ctx_cancel.cpp:90 | ✅ |
| 99 | `RegisterFiberFunction` | `include/go2cpp/debug/diagnostic_agent.hpp:467` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 100 | `RegisterMutex` | `include/go2cpp/debug/diagnostic_agent.hpp:445` | tests/debug/diagnostic_deadlock_demo.cpp:98 | ✅ |
| 101 | `RegisterParkingCondition` | `include/go2cpp/debug/diagnostic_agent.hpp:403` | tests/debug/diagnostic_deadlock_demo.cpp:87 | ✅ |
| 102 | `RegisterScheduler` | `include/go2cpp/debug/diagnostic_agent.hpp:401` | tests/debug/debug_subscribe_demo.cpp:69 | ✅ |
| 103 | `Remove` | `include/go2cpp/debug/debug_breakpoints.hpp:142` | tests/debug/test_debug_breakpoints.cpp:270 | ✅ |
| 104 | `Reset` | `include/go2cpp/debug/debug_event_ring.hpp:641` | tests/debug/category_filter_demo.cpp:109 | ✅ |
| 105 | `ResetFiberChains` | `include/go2cpp/debug/debug_resources.hpp:290` | tests/debug/test_resource_history.cpp:174 | ✅ |
| 106 | `ResetRegistrations` | `include/go2cpp/debug/diagnostic_agent.hpp:483` | tests/debug/test_ctx_cancel.cpp:48 | ✅ |
| 107 | `ResetResourceRegistry` | `include/go2cpp/debug/debug_resources.hpp:155` | tests/debug/test_resource_history.cpp:73 | ✅ |
| 108 | `ResetStackSamples` | `include/go2cpp/debug/debug_resources.hpp:225` | tests/debug/test_resource_history.cpp:155 | ✅ |
| 109 | `ResetStats` | `include/go2cpp/debug/debug_breakpoints.hpp:252` | tests/debug/test_debug_breakpoints.cpp:47 | ✅ |
| 110 | `ResetTotals` | `include/go2cpp/debug/debug_event_ring.hpp:607` | tests/debug/category_filter_demo.cpp:11 | ✅ |
| 111 | `ResolveSocketPath` | `include/go2cpp/debug/diagnostic_agent.hpp:522` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 112 | `ResolveStackSample` | `include/go2cpp/debug/debug_resources.hpp:219` | tests/debug/test_resource_history.cpp:165 | ✅ |
| 113 | `ResourceAliveCount` | `include/go2cpp/debug/debug_resources.hpp:153` | tests/debug/test_resource_history.cpp:86 | ✅ |
| 114 | `ResourceChainSampleEvery` | `include/go2cpp/debug/debug_resources.hpp:460` | tests/debug/test_debug_api_extra.cpp:259 | ✅(补) |
| 115 | `ResourceKindName` | `include/go2cpp/debug/debug_resources.hpp:102` | tests/debug/test_resource_history_stress.cpp:349 | ✅ |
| 116 | `ResourceResultName` | `include/go2cpp/debug/debug_resources.hpp:326` | tests/debug/test_debug_api_extra.cpp:253 | ✅(补) |
| 117 | `ResourceStackSampleEvery` | `include/go2cpp/debug/debug_resources.hpp:457` | tests/debug/test_debug_api_extra.cpp:258 | ✅(补) |
| 118 | `ResourceValueDigest` | `include/go2cpp/debug/debug_resources.hpp:428` | tests/debug/test_debug_api_extra.cpp:255 | ✅(补) |
| 119 | `Resume` | `include/go2cpp/debug/debug_breakpoints.hpp:220` | tests/debug/test_debug_breakpoints.cpp:69 | ✅ |
| 120 | `ResumeAll` | `include/go2cpp/debug/debug_breakpoints.hpp:226` | tests/debug/test_debug_breakpoints.cpp:146 | ✅ |
| 121 | `SampleShift` | `include/go2cpp/debug/debug_config.hpp:170` | tests/debug/test_debug_config.cpp:171 | ✅ |
| 122 | `ScopedCheckpoint` | `include/go2cpp/debug/debug_breakpoints.hpp:372` | type/ctor/expr, not an API | ➖ |
| 123 | `Send` | `include/go2cpp/debug/diagnostic_agent.hpp:169` | tests/debug/debug_subscribe_demo.cpp:126 | ✅ |
| 124 | `SetEnabled` | `include/go2cpp/debug/debug_breakpoints.hpp:162` | tests/debug/test_debug_breakpoints.cpp:104 | ✅ |
| 125 | `SetFlushBatch` | `include/go2cpp/debug/debug_events.hpp:300` | tests/debug/test_debug_api_extra.cpp:102 | ✅(补) |
| 126 | `SetNextFiberName` | `include/go2cpp/debug/debug_resources.hpp:305` | — | ❌ |
| 127 | `SetResourceReplaySink` | `include/go2cpp/debug/debug_resources.hpp:421` | tests/debug/test_replay_sink_lifetime.cpp:8 | ✅ |
| 128 | `SetSignalInstallerForTest` | `include/go2cpp/debug/debug_signal_dump.hpp:153` | tests/debug/test_debug_signal_dump.cpp:248 | ✅ |
| 129 | `ShouldStop` | `include/go2cpp/debug/debug_breakpoints.hpp:185` | tests/debug/test_debug_api_extra.cpp:162 | ✅(补) |
| 130 | `SignalNumber` | `include/go2cpp/debug/debug_signal_dump.hpp:274` | tests/debug/test_debug_signal_dump.cpp:92 | ✅ |
| 131 | `Size` | `include/go2cpp/debug/debug_breakpoints.hpp:156` | tests/debug/test_debug_a2.cpp:884 | ✅ |
| 132 | `Snapshot` | `include/go2cpp/debug/debug_breakpoints.hpp:275` | tests/debug/debug_asm_bench.cpp:239 | ✅ |
| 133 | `SnapshotResources` | `include/go2cpp/debug/debug_resources.hpp:151` | tests/debug/test_resource_history.cpp:102 | ✅ |
| 134 | `SnapshotWith` | `include/go2cpp/debug/debug_scheduler.hpp:184` | tests/debug/test_debug_scheduler.cpp:252 | ✅ |
| 135 | `StackSampleCount` | `include/go2cpp/debug/debug_resources.hpp:221` | tests/debug/test_resource_history.cpp:156 | ✅ |
| 136 | `StackSampleDropped` | `include/go2cpp/debug/debug_resources.hpp:223` | tests/debug/test_debug_api_extra.cpp:270 | ✅(补) |
| 137 | `StackSampleEvery` | `include/go2cpp/debug/debug_resources.hpp:453` | tests/debug/test_debug_api_extra.cpp:256 | ✅(补) |
| 138 | `StagedOnThisThread` | `include/go2cpp/debug/debug_events.hpp:310` | tests/debug/test_debug_api_extra.cpp:106 | ✅(补) |
| 139 | `StagingConst` | `include/go2cpp/debug/debug_events.hpp:306` | type/ctor/expr, not an API | ➖ |
| 140 | `Start` | `include/go2cpp/debug/debug_server.hpp:121` | tests/debug/debug_subscribe_demo.cpp:70 | ✅ |
| 141 | `StartWatcher` | `include/go2cpp/debug/debug_signal_dump.hpp:248` | tests/debug/test_debug_signal_dump.cpp:162 | ✅ |
| 142 | `Stop` | `include/go2cpp/debug/debug_server.hpp:123` | tests/debug/debug_subscribe_demo.cpp:154 | ✅ |
| 143 | `StopDiagnosticFiber` | `include/go2cpp/debug/diagnostic_agent.hpp:501` | tests/debug/test_diagnostic.cpp:740 | ✅ |
| 144 | `StopWatcher` | `include/go2cpp/debug/debug_signal_dump.hpp:265` | tests/debug/test_debug_signal_dump.cpp:175 | ✅ |
| 145 | `Take` | `include/go2cpp/debug/debug_dump.hpp:152` | tests/debug/test_debug_api_extra.cpp:145 | ✅(补) |
| 146 | `TakeNextFiberName` | `include/go2cpp/debug/debug_resources.hpp:307` | — | ❌ |
| 147 | `TextDump` | `include/go2cpp/debug/debug_dump.hpp:95` | type/ctor/expr, not an API | ➖ |
| 148 | `ThreadCount` | `include/go2cpp/debug/debug_event_ring.hpp:610` | tests/debug/test_debug_api_extra.cpp:242 | ✅(补) |
| 149 | `TotalCount` | `include/go2cpp/debug/debug_event_ring.hpp:603` | tests/debug/category_filter_demo.cpp:64 | ✅ |
| 150 | `TotalCountAll` | `include/go2cpp/debug/debug_event_ring.hpp:605` | tests/debug/debug_asm_bench.cpp:148 | ✅ |
| 151 | `TotalHits` | `include/go2cpp/debug/debug_breakpoints.hpp:262` | tests/debug/test_debug_breakpoints.cpp:52 | ✅ |
| 152 | `Unavailable` | `include/go2cpp/debug/diagnostic_agent.hpp:436` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 153 | `UnbindProcessor` | `include/go2cpp/debug/debug_event_ring.hpp:587` | tests/debug/test_debug_api_extra.cpp:230 | ✅(补) |
| 154 | `UnbindTask` | `include/go2cpp/debug/debug_event_ring.hpp:598` | tests/debug/test_debug_api_extra.cpp:239 | ✅(补) |
| 155 | `Uninstall` | `include/go2cpp/debug/debug_signal_dump.hpp:160` | tests/debug/test_debug_signal_dump.cpp:97 | ✅ |
| 156 | `UnixSocketDiagnosticTransport` | `include/go2cpp/debug/diagnostic_agent.hpp:223` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 157 | `Unregister` | `include/go2cpp/debug/debug_fiber.hpp:191` | tests/debug/debug_subscribe_demo.cpp:153 | ✅ |
| 158 | `UnregisterContext` | `include/go2cpp/debug/diagnostic_agent.hpp:464` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 159 | `UnregisterMutex` | `include/go2cpp/debug/diagnostic_agent.hpp:481` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 160 | `UnregisterResource` | `include/go2cpp/debug/debug_resources.hpp:136` | tests/debug/test_resource_history.cpp:91 | ✅ |
| 161 | `UnregisterResourceByAddress` | `include/go2cpp/debug/debug_resources.hpp:138` | tests/debug/test_resource_history_stress.cpp:251 | ✅ |
| 162 | `UnregisterScheduler` | `include/go2cpp/debug/diagnostic_agent.hpp:479` | tests/debug/test_diagnostic.cpp:313 | ✅ |
| 163 | `UnregisterTarget` | `include/go2cpp/debug/diagnostic_agent.hpp:477` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 164 | `Waiters` | `include/go2cpp/debug/debug_sync.hpp:72` | tests/debug/test_debug_scheduler.cpp:267 | ✅ |
| 165 | `Waiting` | `include/go2cpp/debug/debug_breakpoints.hpp:232` | tests/debug/test_debug_breakpoints.cpp:70 | ✅ |
| 166 | `WriteToFile` | `include/go2cpp/debug/debug_event_ring.hpp:650` | tests/debug/debug_asm_bench.cpp:398 | ✅ |
| 167 | `config` | `include/go2cpp/debug/diagnostic_agent.hpp:392` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 168 | `deadlock_verdict` | `include/go2cpp/debug/diagnostic_agent.hpp:515` | tests/debug/test_diagnostic.cpp:531 | ✅ |
| 169 | `debug_id` | `include/go2cpp/debug/debug_fiber.hpp:143` | tests/debug/test_debug_fiber.cpp:62 | ✅ |
| 170 | `description` | `include/go2cpp/debug/debug_fiber.hpp:130` | tests/debug/test_debug_fiber.cpp:60 | ✅ |
| 171 | `diagnostic_fiber_installed` | `include/go2cpp/debug/diagnostic_agent.hpp:499` | tests/debug/test_diagnostic.cpp:727 | ✅ |
| 172 | `error` | `include/go2cpp/debug/diagnostic_protocol.hpp:366` | tests/debug/debug_replay_bench.cpp:249 | ✅ |
| 173 | `failed` | `include/go2cpp/debug/diagnostic_protocol.hpp:364` | tests/debug/test_diagnostic.cpp:193 | ✅ |
| 174 | `http_last_error` | `include/go2cpp/debug/debug_server.hpp:181` | tests/debug/test_debug_platform.cpp:345 | ✅ |
| 175 | `http_port` | `include/go2cpp/debug/debug_server.hpp:177` | tests/debug/test_debug_api_extra.cpp:217 | ✅(补) |
| 176 | `http_running` | `include/go2cpp/debug/debug_server.hpp:173` | tests/debug/test_debug_api_extra.cpp:216 | ✅(补) |
| 177 | `info` | `include/go2cpp/debug/debug_fiber.hpp:126` | tests/debug/test_debug_fiber.cpp:59 | ✅ |
| 178 | `last_error` | `include/go2cpp/debug/debug_server.hpp:132` | tests/debug/debug_subscribe_demo.cpp:72 | ✅ |
| 179 | `lock` | `include/go2cpp/debug/debug_breakpoints.hpp:133` | tests/debug/diagnostic_deadlock_demo.cpp:110 | ✅ |
| 180 | `m_id` | `include/go2cpp/debug/debug_breakpoints.hpp:373` | type/ctor/expr, not an API | ➖ |
| 181 | `m_slots` | `include/go2cpp/debug/debug_events.hpp:112` | type/ctor/expr, not an API | ➖ |
| 182 | `name` | `include/go2cpp/debug/debug_fiber.hpp:132` | tests/debug/test_debug_fiber.cpp:61 | ✅ |
| 183 | `no_progress_ms` | `include/go2cpp/debug/diagnostic_agent.hpp:517` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 184 | `path` | `include/go2cpp/debug/debug_server.hpp:130` | tests/debug/debug_subscribe_demo.cpp:76 | ✅ |
| 185 | `pending_requests` | `include/go2cpp/debug/diagnostic_agent.hpp:201` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |
| 186 | `running` | `include/go2cpp/debug/debug_server.hpp:126` | tests/debug/test_debug_a2.cpp:754 | ✅ |
| 187 | `set_description` | `include/go2cpp/debug/debug_fiber.hpp:134` | tests/debug/test_debug_fiber.cpp:66 | ✅ |
| 188 | `set_name` | `include/go2cpp/debug/debug_fiber.hpp:136` | — | ❌ |
| 189 | `set_source_location` | `include/go2cpp/debug/debug_fiber.hpp:138` | — | ❌ |
| 190 | `signal` | `include/go2cpp/debug/debug_signal_dump.hpp:126` | tests/debug/debug_subscribe_demo.cpp:58 | ✅ |
| 191 | `sleep_for` | `include/go2cpp/debug/debug_signal_dump.hpp:258` | tests/debug/debug_subscribe_demo.cpp:112 | ✅ |
| 192 | `socket_path` | `include/go2cpp/debug/diagnostic_agent.hpp:388` | tests/debug/diagnostic_deadlock_demo.cpp:185 | ✅ |
| 193 | `stats` | `include/go2cpp/debug/diagnostic_agent.hpp:513` | tests/debug/test_ctx_cancel.cpp:84 | ✅ |
| 194 | `string` | `include/go2cpp/debug/debug_scheduler.hpp:263` | tests/debug/debug_asm_bench.cpp:91 | ✅ |
| 195 | `string_view` | `include/go2cpp/debug/debug_dump.hpp:123` | tests/debug/test_debug_platform.cpp:118 | ✅ |
| 196 | `to_string` | `include/go2cpp/debug/debug_events.hpp:385` | tests/debug/debug_replay_bench.cpp:205 | ✅ |
| 197 | `transport_name` | `include/go2cpp/debug/diagnostic_agent.hpp:395` | GO2CPP_DIAGNOSTIC=OFF (default) | ⚠️ |


### 9.4 汇总与未覆盖清单

| 类别 | 条目数 | 占比 |
|---|---:|---:|
| ✅ 已有直接调用 | 122 | 61.9% |
| ✅ 本轮补测 | 32 | 16.2% |
| **已覆盖合计** | **154** | **78.2%** |
| ⚠️ 条件未编译（Diagnostic/Doctor） | 17 | 8.6% |
| ➖ 误报/private 辅助 | 19 | 9.6% |
| ❌ 真实缺失 | 7 | 3.6% |

按「有效可测 API」口径（扣除 19 条误报 + 17 条条件未编译 = 161 条）：**154/161 = 95.7%**。

**仍缺 7 条（及理由）**：

| API | 声明 | 不补理由 |
|---|---|---|
| `CaptureFiberChain` | `debug_resources.hpp:269` | 需要真实 G + fiber 链采样，只在 `GO2CPP_DEBUG_DUMP=ON` 有数据；OFF 恒 0，补测等于只验证空壳。`test_resource_history.cpp` 已从 `debug_dump` 视图间接覆盖 |
| `LookupFiberChain` | `debug_resources.hpp:284` | 同上（与 `CaptureFiberChain` 成对） |
| `SetNextFiberName` | `debug_resources.hpp:305` | 线程局部「下一次 Fiber 命名」钩子，直接调用会污染当前线程后续 Fiber 命名；生产调用点 `src/concurrency/fiber.cpp:4441`，`test_debug_fiber.cpp` 已覆盖命名链路 |
| `TakeNextFiberName` | `debug_resources.hpp:307` | 同上（配对的消费端） |
| `Info` | `debug_fiber.hpp:128` | 需要构造 `DebugFiber`（真实 `Fiber` 运行时上下文），属集成级测试；`test_debug_fiber.cpp` 已覆盖 `DebugRegistry` 元数据路径 |
| `set_name` | `debug_fiber.hpp:136` | 同上 |
| `set_source_location` | `debug_fiber.hpp:138` | 同上 |

**条件未编译 17 条**：`DiagnosticAgent` / `UnixSocketDiagnosticTransport` / `DumpPayload` 相关方法（`diagnostic_agent.hpp` / `diagnostic_protocol.hpp`），默认 `GO2CPP_DIAGNOSTIC=OFF` 不参与编译（`cmake/Go2CppOptions.cmake:91`）；`test_diagnostic.cpp` 只在 ON 构建注册（`cmake/Go2CppTests.cmake:174`）。本矩阵不把它们算作「缺失」，但也不声称已覆盖——ON 构建的 Doctor 测试是另一套证据。

### 9.5 验证方式说明（诚实记录）

- 本轮尝试全量 `cmake -B .build-t3-api -DGO2CPP_BUILD_TESTS=ON` 失败：`cmake/Go2CppOpsLogConfig.cmake:47` 报 `Cannot find source file: /tests/logging/test_logging_api.cpp`（`CMAKE_CURRENT_SOURCE_DIR` 为空），`cmake -S` 绝对路径同样失败。查 `git status`：该文件与 `tests/logging/test_logging_api.cpp`（未跟踪）是**并行 agent 的未提交改动**，不是本轮引入；本轮只改 `cmake/Go2CppTests.cmake`。为避免误伤，未回滚他人改动。
- 替代验证：用 `.build-p204` 已构建的 30+ 库直接 `g++` 编译链接 `test_debug_api_extra.cpp`；语法检查通过，链接与运行结果见下。
- **未做**：ctest 层面 `go2cpp_debug_api_extra` 的注册未在生成后的构建里验证（configure 未成功）；其余 13 个 `debug_*` filter 未重跑（本轮只追加文档 + 一个独立 target）。

---

## 10. 安全审计（6 项，大任务 4 追加）

| # | 检查点 | 结论 | 证据（file:line） |
|---:|---|---|---|
| 1 | 整数溢出 / 无符号回绕 | **需修 1 处（P3）**：`EventBuffer(capacity+1)` 在 `capacity==SIZE_MAX` 时回绕为 0；其余计数为 `uint64`，实际不可达 | `debug_events.hpp:111-112`；`uint64` 计数 `:196-210`、`debug_event_ring.cpp:868-925` |
| 2 | 数组 / 缓冲区越界 | **无问题**：`PeekAt` 先算 size 再取模（`:143-155`）；`Pop` 判空；socket 路径有 `sun_path` 长度校验后才 `memcpy`；`Snapshot` 用 vector 边界 | `debug_events.hpp:143-155`；`debug_server.cpp:637-648`；`debug_event_ring.cpp:1129` |
| 3 | 生命周期（悬垂/双重释放/UAF） | **需修 2 处（P2）**：① `Stop()` 不等 detach 订阅线程（#2）；② `PollOnce` 锁外使用 `scheduler` 指针，与 `Uninstall` 竞态（#3）。代理类（`DebugMutex` 等）不拥有对象，已在头文件声明 | `debug_server.cpp:905/957/714`；`debug_signal_dump.hpp:196-220`；`debug_sync.hpp:45-140` |
| 4 | 未定义行为 | **需修 1 处（P1）**：多生产者并发 `PushBatch` 对 `m_slots` 的非原子写 + head 读改写 = data race（#1）。其余：`const_cast` 只改线程局部（合法）；无 `memcpy` 重叠；无有符号溢出 | `debug_events.hpp:57/172-205/283-294`；`:294`（`Flush` 的 const 语义） |
| 5 | 输入验证（长度/深度/嵌套上限） | **基本合格，1 处建议**：socket 请求上限 4096 字节（`kMaxRequestBytes`）、响应上限 64 MiB、订阅数上限 `kMaxSubscriptions`、socket 路径长度校验；**HTTP target 无显式长度上限**（走 `HandleHttpRequest` 字符串，受请求行上限间接约束） | `debug_server.cpp:258/265/799-806/637-648`；`HandleHttpRequest` `:2255` 附近（OFF） |
| 6 | 错误处理（吞错/断言终止/泄漏） | **需修 1 处（P3）**：signal dump 的事件 ini 写失败被 `(void)` 吞掉（#10）；其余：`Start()` 每个失败分支都回滚并 `close`/`unlink`；`HandleCommand` 外层 `catch(...)` 隔离 handler 异常；`ServeSubscription` 用 RAII guard 减计数 | `debug_signal_dump.hpp:227-231`；`debug_server.cpp:635-688/905-915`；`:957-975`（guard） |

### 10.1 安全结论

- **无 P0**（无远程可触发的内存破坏、无未认证写文件）。
- **1 个 P1**：多生产者 `PushBatch` 数据竞争（#1）。这是唯一可能被 TSAN/ASAN 直接抓到的 UB；影响面是「开启事件采集 + 多 worker」的常规调试构建。
- **2 个 P2**：订阅线程生命周期（#2）、signal 绑定竞态（#3）；均为「嵌入方非进程级使用」才触发，进程内单例场景下被掩盖。
- 输入验证整体合格（socket 协议、请求/响应上限、路径校验齐全），未发现可溢出/越界的解析路径。

### 10.2 本轮未做

- 未跑 TSAN/ASAN 验证 #1/#2/#3（需要另一套构建，本轮预算外）；建议下一轮用 `.build-t3-asan` 做 `test_debug_api_extra` + `test_debug_events` 的并发复现。
- 未修任何源码（`src/include` 只读）；未 commit。

## 11. 九阶段重滚（2026-11-29）

### 11.1 阶段产出（每步落盘 commit）

| 阶段 | commit | 产物 |
|---|---|---|
| ①调研 | a402ead | `docs/research/debug-industry.md`（68 行：ASan/LSan/Miri 的 file:function + URL + 抄/不抄） |
| ②差距 | 59adc48 | `docs/research/debug-gap.md`（57 行：九阶段矩阵 + 缺 6.5 项） |
| ③滚动 | 95c35ab | `docs/research/debug-roll2.md`（55 行：6 条复核 + 3 项设计定稿） |
| ④开发 | d445c1d / 571e282 / 53aa96e | owner 检查（零开销宏）/ 泄漏批量扫描 / 资源表 TLS 无锁读 |
| ⑤部分 | 本节 + `bench/debug/bench_debug_resources.cpp` | objdump + L1-L5 + ASan/LSan ×5 维 + 变异 |

### 11.2 架构自检（6 项）

| # | 检查点 | 结论 | 证据 |
|---:|---|---|---|
| 1 | 依赖方向 | 通过：debug_event 仍零依赖，debug 单向依赖 scheduler/fiber/sync/io，未新增反向依赖 | cmake/Go2CppModules.cmake:550-590 |
| 2 | OFF 零符号 | 通过：owner 宏关闭时 main 反汇编 7 行，与无宏版本完全相同；ON 为 11 行含 1 次 Assert 调用 | objdump /tmp/probe_on、/tmp/probe_off、/tmp/probe_off_nomacro |
| 3 | 线程安全 | 通过（带约束）：注册表写锁；TLS 缓存用 version(acquire/release) 校验；`SetResourceOwner` 不得在已持有写锁时调用（头文件已注明） | debug_resources.hpp owner 段注释 |
| 4 | 可扩展性 | 通过：ResourceKind 只追加；ResourceInfo 加 4 字段；全仓无 `ResourceInfo{` 聚合初始化，不破坏 ABI 兼容 | grep 结果 0 命中 |
| 5 | API 兼容 | 通过：只增函数/字段，`FindResourceByAddress` 等签名不变 | 53aa96e diff |
| 6 | 跨平台 | 通过：资源表纯 C++ 无 /proc；OFF 构建 Windows 同源，未新增平台分支 | 无新增 #if defined(_WIN32) |

### 11.3 objdump 指令数（资源注册 / owner 检查）

| 对象 | ON（DEBUG_DUMP=1） | OFF（NDEBUG） |
|---|---|---|
| `main` 含 `GO2CPP_DEBUG_OWNER_ASSERT` | 11 行反汇编，1 次 `AssertResourceOwner` 调用 | 7 行，0 次调用 |
| `main` 不含宏 | — | 7 行（与含宏版本逐行相同 → 零开销） |
| `RegisterResource` 函数体 | 891 行反汇编 | OFF 下内联为 `return 0` 空壳 |
| `FindResourceByAddress` 函数体 | 188 行反汇编（含 TLS 快路径） | OFF 下 `return 0` |

命令：`objdump -d --demangle <bin> | sed -n '/<main>:/,/^$/p' | wc -l`。

### 11.4 L1-L5（plain，n=1e6，5 轮，taskset -c 2）

| 场景 | median | CV | 说明 |
|---|---:|---:|---|
| L1 注册+注销 ×1e6 | 2821.8 ns/op | 1.9% | 含墓碑批量回收（每 4096 次） |
| L2 热点地址查找 ×1e6 | 2.3 ns/op | 0.6% | TLS 缓存命中路径（零锁零分配） |
| L3 10 万步固定种子 LCG | 432.2 ns/op | 2.5% | 注册/查找/注销混合，seed=0x9E3779B97F4A7C15 |
| L4a mutex 生命周期 | 4302.5 ns/op | 0.1% | 注册+SetOwner+注销；SetOwner 线性扫墓碑 |
| L4b channel 生命周期 | 2650.3 ns/op | 0.2% | 注册+查找+注销 |
| L4c 泄漏扫描 4096 存活 | 20573.3 ns/次 | 9.6% | 一次读锁 + 拷贝 4096 条 |
| L5 8 线程混合 ×1e5 | 2770.1 ns/op | 1.6% | 多线程注册/查找/注销 |

### 11.5 ≥2 库 × 5 维对照（ASan / LSan，n=2e5，3 轮）

| 维度 | plain | ASan | 比值 | LSan | 比值 |
|---|---:|---:|---:|---:|---:|
| 注册 L1 | 2821.8 | 5112.3 | 1.81× | 3059.7 | 1.08× |
| 查找 L2 | 2.3 | 14.5 | 6.30× | 2.3 | 1.00× |
| 随机 L3 | 432.2 | 810.9 | 1.88× | 461.2 | 1.07× |
| 混合 L5 | 2770.1 | 5296.2 | 1.91× | 2952.1 | 1.07× |
| 泄漏扫描 L4c | 20573.3 | 60058.7 | 2.92× | 23401.5 | 1.14× |

结论：LSan 对照 4/5 维 ≤1.1×（L4c 1.14×，扫描含 4096 次 `ResourceInfo` 拷贝，受分配跟踪影响）；
ASan 因每次注册分配 string 触发 redzone/quarantine，1.8–6.3×，属预期。

### 11.6 零开销口径

- **新增 owner 断言的 overhead = 1.0×**：OFF 时宏展开 `((void)0)`，参数不求值，`main` 指令数与无宏版本完全相同（7 行 vs 7 行）。
- **查找快路径**：TLS 命中 2.3 ns/op，未命中走原 `shared_lock`；注销/地址复用由 version 失效，不返回旧 id。
- **ON 全量诊断路径不承诺 ≤1.1×**：L1 的 2822 ns/op 是「注册 + 注销 + 墓碑回收 + string 分配」的完整诊断成本；
  该路径只在 `GO2CPP_DEBUG_DUMP=ON` 构建启用，Release 默认 OFF。

### 11.7 变异（L6）

| 步骤 | 命令/结果 |
|---|---|
| 改坏 | 删除 `FindResourceByAddress` 缓存命中条件中的 `slot.version == version` |
| 红 | `test_debug_cache` 输出 `checks=14 failures=7998`（并发 8000 次注销后仍返回旧 id） |
| 还原 | `cp /tmp/mut_backup.cpp` 恢复，重编运行 `checks=14 failures=0` |
| 结论 | 版本校验是缓存正确性的必要项，不是冗余判断 |

### 11.8 未做与风险（如实）

- **未改 `cmake/Go2CppTests.cmake`**（共享文件，另一 agent 可能改）：新增 3 个测试与 bench 用 g++ 直编，
  命令见各文件头注释；ctest 未注册，`ctest -R debug` 不会跑到它们。
- 未跑全量 ctest / 24h 稳定性（阶段⑦），未做 Windows 侧重编验证。
- 「真·无锁读」只做了 TLS 快路径；COW 全量快照因 1e6 注册 O(n²) 复制被否决（roll2 §2.3）。
- `SetResourceOwner` 按 id 线性扫 entries，墓碑多时 4.3 µs/次（L4a）；低频路径可接受，
  后续建议加 id→index 映射或复用 `by_address` 反查。
- 泄漏定义为「alive + 年龄阈值」的近似，不是 LSan 可达性分析；报告与头文件均已如实标注。
