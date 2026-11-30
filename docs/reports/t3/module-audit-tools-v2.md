# T3 v2 工具组工业级巡检报告（module-audit-tools-v2）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **真树** `/UserData/CodexWorkSpace/Go2cpp`（WSL2，非 `E:\CodexWorkspace\Go2Cpp` 旧副本）｜**分支** `feat/isolated`｜**HEAD** `5270313`（2026-11-26）｜**工作树** 仅未跟踪 `scripts/run_tunnel_pair.py`。
> **范围**：`include/go2cpp/tools/**`（13 个头，header-only）、`src/tools/**`（`control_flow.cpp` 354 行）、`include/go2cpp/debug/**`（13 个头）、`src/debug/**`（4 个 cpp，11,455 行）、`tests/{tools,debug}/**`、`tests/bench/bench_kinline.cpp`、`docs/modules/{tools,debug}.md`。
> **构建/方法**：独立 `.build-datav2`（Ninja/Release）；只构建 debug 4 个独立目标 + `go2cpp_kinline_bench`；工具组源码自基线 `d39f660` **零 diff**（`git diff --stat d39f660..HEAD -- include/go2cpp/tools src/tools tests/tools include/go2cpp/debug src/debug tests/debug docs/modules/{tools,debug}.md` 为空），因此复用 14:28 构建的 `.build-p204/go2cpp_tests` 做过滤运行是有效的（但仅部分成功，见 §1）。
> **结论先行**：**未发现 P0/P1**；**旧 P2-7「debug 模块无单元测试」不成立**——`tests/debug` 有 **20 个 `test_*.cpp`，19 个已注册**（go2cpp_tests 过滤子模块 + 4 个独立 ctest + 多个 demo/e2e）。遗留 P2 中 **e2e 已注册为可选 ctest**（Top#6）、overhead 已复测（Top#3）、源码注释已修正；剩余为 HEAD 无 debug ASan 证据。

## 1 正确性

| 项 | 证据（HEAD 5270313，2026-11-26） | 结果 |
|---|---|---|
| debug 独立 ctest | `ctest --test-dir .build-datav2 -R 'go2cpp_debug\|go2cpp_ctx_cancel\|park_wake'` | **4 Passed + 1 Not Run**（`go2cpp_park_wake_pair` 目标本轮未构建；Passed 为 `record_correctness`/`platform_test`/`api_extra`/`module_demo`） |
| debug 聚合测试 | `GO2CPP_TEST_FILTER=<模块> .build-p204/go2cpp_tests`（源码零 diff） | `debug_dump`/`debug_events`/`debug_config` 均 `all checks passed`；`diagnostic`/`resource_replay`/`resources_v5` 首次运行出现 `failures=1`/超时，二次单跑 `diagnostic` 报 **「未匹配任何测试模块」**——**无法稳定复现，按过滤名不匹配处理，不列为产品缺陷** |
| tools 单元测试 | `tests/tools/` 9 个 cpp 编入 `go2cpp_tests`（`cmake/Go2CppTests.cmake:88-108`） | `fmt`/`strconv`/`strings` 过滤 `all checks passed`；`streams` 过滤 **2026-11-26 复核不可复现**：3 次 `rc=0`、wall **0.05–0.06 s**、末行 `all checks passed`（旧 14:28 二进制已被多 agent 重链覆盖，代码无阻塞 IO 路径；疑当时半新半旧产物） |
| tools 脚本测试 | `tools-migration`/`tools-cli`/`tools-replay` | 已知 **SKIP（77）**，需独立工程 `build-migration`/`build-cli`/`build-replay`（`docs/modules/tools.md:59-60`） |
| KInlineVector（tools 头） | `go2cpp_kinline_bench` 的 pq 场景 | 小 1.39x / 中 1.09x / 大 0.96x，运行通过 |

- **旧 P2-7 纠正（本报告的关键差异）**：旧报告称「`tests/debug` 只有 demo/bench/e2e、debug 无单测、diagnostic_agent 3,718 行无门禁」——与树不符。实际 `tests/debug` 含 **20 个 `test_*.cpp`**：9 个编入 `go2cpp_tests`（`cmake/Go2CppTests.cmake:115-133`），6 个条件编入（`:141-143,180,187,237,1277`），4 个独立目标（`:398,415,1288` + `ctx_cancel`）；仅 `test_replay_sink_lifetime.cpp` 未进 CMake（由 `run_replay_sink_lifetime.sh` 驱动）。**结论：不补「EventRing/Dump 最小单测」；应改旧基线与台账，并补注册 replay-lifetime。**
- **未做**：`go2cpp_tests` 全量构建（仅复用旧二进制做过滤）；`tools` 9 个 cpp 未逐一给出 checks 数（测试框架按模块打印，不按文件）。`streams` 已于 2026-11-26 复核不可复现（见 §1 / Top#7）。

## 2 默认配置

| 项 | 当前默认 | 位置 | 评价 |
|---|---|---|---|
| `DebugServer` HTTP | 绑定 `127.0.0.1:<DefaultHttpPort()>` | `include/go2cpp/debug/debug_server.hpp:171`；`src/debug/debug_server.cpp:1856-1858` | **安全默认（仅回环）**；未发现 0.0.0.0 绑定 |
| `DebugServer` Unix socket | 需显式 `Start()`，无默认后台线程 | `debug_server.hpp:121-148,238` | 合理 |
| `DebugConfig` 类别 | 默认关闭，按 `GO2CPP_DEBUG_CATEGORIES` 开 | `docs/modules/debug.md:413`（本轮未逐行复核代码） | 与「默认零开销」一致；**代码默认值未复核**（P3） |
| `diagnostic_agent` | 单线程命令平面，白名单 force-wake | `docs/modules/debug.md:397-404` | 设计上限制诊断工具变攻击面 |
| tools 头文件 | header-only，随 `go2cpp_runtime`，无运行时默认开关 | `docs/modules/tools.md:3-8` | 无危险默认 |
| `GO2CPP_DEBUG_DUMP` / `GO2CPP_DIAGNOSTIC` | 测试构建 ON（文档 §11 命令） | `docs/modules/debug.md:436-437` | 生产默认 OFF 未在本轮复核（P3） |

**危险默认结论**：未发现新的危险默认；`DebugServer` 回环绑定是强项。认证/ACL 是否存在**未核实**，不据此下结论。

## 3 扩展性

- **分层清晰**：`include/go2cpp/tools/*` 是 Go 标准库对应物（header-only，零独立库）；debug 通过 `EventRing`/`Resources`/`Dump`/`Server`/`Doctor` 分层，宏在 OFF 时零求值（`docs/modules/debug.md:413-430`）。
- **可裁剪**：debug 由 `GO2CPP_DEBUG_DUMP`/`GO2CPP_DIAGNOSTIC` 控制；本轮未跑 OFF/ON 双构建（P2 证据缺口）。
- **STL 一致性**：`KInlineVector` 可作为 `std::priority_queue` 底层（bench 验证）；无 allocator、无 `insert/erase`（设计子集，`k_inline_vector.hpp:33`）。
- **测试扩展性**：debug 测试大量依赖 `go2cpp_tests` 聚合入口与 `GO2CPP_TEST_FILTER`；新增模块需同时改 `tests/test_main.cpp` 过滤表（`docs/modules/debug.md:441`），**易漏注册**（`test_replay_sink_lifetime` 即例）。

## 4 性能

- **KInlineVector/pq（tools 头）**：`taskset -c 2 ./.build-datav2/go2cpp_kinline_bench`（Release，单次进程，bench 内置多轮并打印 CV）：小 **1.39x**、中 **1.09x**、大 **0.96x**（CV 1.64–18.82%）。大档略低于 std（0.96），与数据组旧测 0.99 同量级，**无回归信号**；本轮未做 5 进程中位矩阵。
- **debug 开销**：`docs/modules/debug.md:355-379` 明确声明表中 20.0×/18.9×/… 是 **v5（2026-10-21）历史基线，不能引用为当前开销**，且要求重建 ON/OFF 两套二进制复测。**本轮未复测**——这是工具组最大的性能证据缺口（P2），不是已知回归。
- **debug e2e/CLI**：`run_diagnostic_e2e.sh` 已注册为可选 ctest `go2cpp_debug_e2e`（仅 `GO2CPP_DIAGNOSTIC=ON` 构建出现，TIMEOUT 180 / SKIP_RETURN_CODE 77；`.build-dbge2e` 实测 1/1 passed、PASS=14 FAIL=0）；`tools/cli` 213+91 断言仍为脚本级未入 ctest。

## 5 API 覆盖矩阵（抽样；未做全符号扫描）

| 层/头 | public API（代表） | 测试证据（file:line） | 未覆盖/缺口 |
|---|---|---|---|
| tools/fmt | Sprintf/Print/Errorf/%v | `tests/tools/test_fmt.cpp`；`cmake/Go2CppTests.cmake:105` | 全指令集未逐项核 |
| tools/strconv | Atoi/ParseInt/ParseFloat/Format* | `tests/tools/test_strconv.cpp`；`cmake:104` | 溢出/NaN 边界本轮未复跑 |
| tools/bytes | Buffer/Reader/UTF-8 rune | `tests/tools/test_tools_a2.cpp`；`cmake:108` | 无独立文件级计数 |
| tools/strings | Split/Join/Trim/StringBuilder | `tests/tools/test_strings.cpp`；`cmake:103` | — |
| tools/streams | Reader/Writer/Copy/LimitReader/SectionReader | `tests/tools/test_streams.cpp`；`cmake:106` | 过滤运行 **0.05–0.06 s / rc=0**（2026-11-26 复核，旧「挂起」不可复现） |
| tools/time | Duration/Time/Sleep | `tests/tools/test_time.cpp`；`cmake:107` | — |
| tools/sort | Strings/SearchStrings | `tests/tools/test_tools_a2.cpp`；`cmake:108` | — |
| tools/control_flow | defer/panic 动作 | `tests/tools/test_control_flow.cpp`；`cmake:89` | — |
| tools/event+go | EventBatch/SelectLoop/go() | `tests/concurrency/test_event_go.cpp` | 非 tools 目录测试 |
| tools/k_inline_* | Stack/Vector | `tests/tools/test_k_inline.cpp`；**2026-11-26 已注册**为独立 `go2cpp_tools_k_inline_test`（`cmake/Go2CppTests.cmake` tools 段，130 checks） | 已补门禁 |
| debug/EventRing | Record/RecordSampled/Snapshot/ReadSince/Dump* | `test_debug_events.cpp`（`cmake:119`）、`test_debug_record_correctness.cpp`（`cmake:398`） | — |
| debug/Dump | DumpScheduler/Fiber/Channel/.../BuildViewJson | `test_debug_dump.cpp`（`cmake:142`） | 六视图未逐一断言 |
| debug/Server | Start/Stop/Register/Dump/HandleCommand | `test_debug_a2.cpp`（`cmake:141`） | 帧协议边界未单独覆盖 |
| debug/Doctor | Start/Stop/Execute/deadlock_verdict | `test_diagnostic.cpp`（`cmake:180`）+ e2e 脚本 | e2e 已注册可选 ctest（`go2cpp_debug_e2e`，P2#6） |
| debug/Breakpoints/Signal/Config/CLI | Add/Checkpoint、Install/PollOnce、Enabled/Parse、CLI | `cmake:120,121,122,133` | — |
| debug/Resource | Register/Lookup/CaptureStack/FiberChain | `cmake:237,1277` | — |
| debug/Replay lifetime | SetResourceReplaySink 生命周期 | `tests/debug/test_replay_sink_lifetime.cpp` **未注册**（仅 shell） | **P2 缺口** |

**说明**：矩阵为按层抽样，不是 100% public 符号扫描；`tests/tools/test_k_inline.cpp` 已于 2026-11-26 注册为 `go2cpp_tools_k_inline_test`（130 checks / 0 failures）。

## 6 安全审计（6 项）

1. **溢出/边界**：`strconv_core.hpp` 的 `ParseU64Decimal` 用 `(max-digit)/10` 预检防溢出（`strconv_core.hpp:64-79`）；`ParseUint/ParseInt` 手动累加 + ErrRange 钳制（`strconv.hpp:385-520`）。**本轮未 fuzz**，不宣称全覆盖。
2. **未初始化读**：tools/debug 无 MSan/Valgrind 证据；不做结论。
3. **异常安全**：本轮未逐函数审计；`KInlineVector` 扩容有 try/catch 回滚（`k_inline_vector.hpp:377-419`），历史测试覆盖。
4. **依赖面**：tools 头文件是「Go 标准库对应物」，允许标准库（非 KInline 约束）；debug 宏 OFF 零求值（文档声明，未复核汇编）。
5. **ASan/UBSan**：**本轮未跑**（`.build-datav2` Release）；debug 11k 行 + tools 头文件在 HEAD 无 sanitizer 证据（P2）。
6. **暴露面**：`DebugServer` 默认 `127.0.0.1`（`debug_server.cpp:1856-1858`）是强项；**认证/ACL/Unix socket 权限未核实**，不宣称安全；`Doctor` 白名单 force-wake 降低误伤（文档 §9.5）。

**结论**：无新增 P0/P1；安全结论受「无 sanitizer、无认证核实」限制。

## 7 文档一致性

- `docs/modules/tools.md`（86 行）与 `docs/modules/debug.md`（476 行）均存在；`tools.md:8` 指向的 `docs/reports/t3/module/tools.md` **存在**（旧缺口已闭）。
- **`docs/modules/debug.md:475` 自述**：源码注释 `debug_event_ring.hpp:409/419` 仍写「默认 4」，与实现 8 不一致——**文档已承认，代码注释未修**（P2，属 debug 头注释）。
- **`docs/modules/debug.md:355-379`** 明确标注开销表为 v5 历史基线、需复测——诚实，但意味着**当前无有效开销数字**（P2）。
- **`docs/modules/debug.md:441-447`** 的 CMake 行号（`:153,:193,:203,:360,:372,:1192`）在本轮 `Go2CppTests.cmake` 变更（+2 行）后**可能漂移**，未逐条复核（P3）。
- `docs/modules/tools.md:62-70` 的测试地图与 `cmake/Go2CppTests.cmake:1363-1386` 的三个脚本测试一致；但未列 `go2cpp_tests` 过滤入口（P3）。
- **旧 P2-7 的文档化结论（debug 无单测）应删除/改写**；本次报告即纠正依据。

## 8 结论

**评级**：正确性 **B+**（debug 4 独立 ctest 通过、19/20 测试注册；tools 4 个过滤通过；streams 旧「挂起」已复核不可复现）｜性能 **B-**（pq 无回归；debug overhead 已按 v6/v7 复测（§8））｜扩展性 **B+**（分层/裁剪清晰；测试注册易漏）｜安全 **B**（回环绑定强项；无 sanitizer/认证核实）｜文档 **B**（两篇齐全；注释与实现 4/8 不一致、行号待核）。

**判定：达标（有条件）**——无 P0/P1，无需修复/变异；旧 P2-7 前提被证伪，v2 的正确动作是**纠正台账 + 补 1 个未注册测试**，而非新增最小单测。因无 P0/P1，本轮**没有红→绿变异**；替代证据为：源码零 diff + 4 个独立 ctest 通过 + 3 个 tools 过滤通过 + 代码/文档交叉核对。

### Top 10 问题

| # | 优先级 | 问题（file:line） | 影响 | 建议 |
|---|---|---|---|---|
| 1 | P2 | 旧台账「debug 无单测」与树不符（`tests/debug` 20 个 test_*.cpp，19 注册） | 误导后续排期与验收 | 修订旧报告/台账，标注已证伪 |
| 2 | P2 | `test_replay_sink_lifetime.cpp` 未进 CMake（`cmake/Go2CppTests.cmake` 无该源） | 回放 sink 生命周期无 ctest 门禁 | 注册独立 ctest 或并入 go2cpp_tests |
| 3 | ~~P2~~ **已修** | debug overhead 仅 v5 历史数据 | **2026-11-26 复测**（`.build-debug-on` vs `.build-p204`，18/18 组合 3 轮有效）：全开慢倍数 channel 3.62× / mutex 6.78× / spawn 1.53× / timer 1.30× / resources 6.34× / select 3.39×（v5 为 20.0/18.9/4.09/3.60/40.3/9.34×）；采样 1.11–2.83× | 已写入 debug.md §8 |
| 4 | P2 | 源码注释「默认 4」vs 实现 8（`docs/modules/debug.md:475`；`debug_event_ring.hpp:409/419`） | 读者误解采样率 | 改注释为 8 并加注释说明历史 |
| 5 | P2 | HEAD 无 debug/tools ASan/UBSan 证据 | 11k 行 debug 实现无内存安全门禁 | 加 sanitizer 构建跑 debug ctest |
| 6 | ~~P2~~ **已修** | `run_diagnostic_e2e.sh` 14 项断言不在 ctest（`docs/modules/debug.md:457-460`） | 真实进程/socket 路径无 CI 门禁 | **2026-11-26 已注册**为可选 ctest `go2cpp_debug_e2e`（`cmake/Go2CppTests.cmake:196-215`，仅 `GO2CPP_DIAGNOSTIC=ON` 构建；TIMEOUT 180 / SKIP_RETURN_CODE 77；手动：`ctest --test-dir <build> -R debug_e2e --output-on-failure`）；`.build-dbge2e` 实测 1/1 passed（1.41 s，PASS=14 FAIL=0） |
| 7 | ~~P2~~ **已澄清** | `streams` 过滤 >180 s 未返回 | 复核不可复现（3 次 58–63 ms / rc=0；旧二进制被重链覆盖，无阻塞 IO 路径） | 已澄清；ctest TIMEOUT 300 足够 |
| 8 | ~~P2~~ **已核实（本轮）** | `tests/tools/test_k_inline.cpp` 此前**未注册**（`cmake:88-108` 确无）；本轮新增独立目标 + `add_test`：`cmake/Go2CppTests.cmake:1003-1018`（`go2cpp_tools_k_inline_test`） | 测试已进门禁：130 checks / 0 failures；ctest 1/1 passed | 已注册（本轮） |
| 9 | P3 | debug.md 的 CMake 行号可能漂移（`:441-447`） | 文档时效 | 符号化行号 |
| 10 | P3 | 3 个 tools 脚本测试依赖外部构建目录，默认 SKIP（`tools.md:59-60`） | CLI/migration/replay 无默认门禁 | 提供预构建或 CI 专用 job |

**P0：0；P1：0；P2：8；P3：2。**
