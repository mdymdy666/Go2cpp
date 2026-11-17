# debug 模块三阶段审查（大任务 3 · 重做版）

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
