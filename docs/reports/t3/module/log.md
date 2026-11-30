# log 模块报告（九阶段重滚，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（`git rev-parse --show-toplevel` 核对，**非** `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，开工 HEAD `c359751`，本报告对应 `d3ad2d0`（开发+测试已提交）。
> 对象界定：`log`（编译期门面 `go2cpp::clog`，本轮新建）与 `logging`（运行期四层，`81206bc` 已完成）是**不同模块**。`include/go2cpp/log.hpp` 保持 4 行兼容转发，**零改动**（16 个包含点）。
> 本轮范围：阶段 1–4 全部 + ⑤部分（架构 4 + objdump + L1/L2/L3/L5/L6 + 18 类前 5）；未做项见 §8。

## 1. 正确性缺陷清单（P0–P3）

| 级别 | 缺陷 | 位置 | 说明 |
|---|---|---|---|
| P0 | 无 | — | 未发现内存/线程/协议级缺陷 |
| P1 | **未接入 CMake**：无 `go2cpp_log` 目标，测试/bench 只能直编 | `cmake/Go2CppModules.cmake`（未改，共享文件未授权） | 下游若 `target_link_libraries(... go2cpp_log)` 会失败；本轮验证均用 `g++ -I include src/log/log.cpp ...` |
| P2 | `Sink::Write` 抛异常会外泄到日志调用点 | `src/log/log.cpp:97` `Dispatch` 无 `try/catch` | logging 的 `LogLine` 析构有 `try/catch(...)`；log 未做。修法：`Dispatch` 包 `try/catch(...)` 或 Sink 契约标 `noexcept`（下轮） |
| P2 | 运行期过滤仍求值实参 | `include/go2cpp/log/log.hpp` 宏 | C++ 语义：`G2C_LOG_INFO("x %d", ++i)` 在 `MinLevel=Off` 时 `++i` 仍执行；只有**编译期**裁剪才零求值。已在测试 `TestRuntimeStillEvaluates` 固化，文档明示 |
| P3 | 默认 Sink 替换后旧实例进程级保活（不释放） | `log.cpp:139-146` `g_default_held` | 有界（仅 `SetDefaultSink` 调用次数），换取热路径无锁原子读；文档已注明 |
| P3 | 格式串未强制字面量 | `Log()` `fmt` 参数 | `format(printf)` 属性只对字面量告警；动态格式串由调用方负责 |

## 2. 默认配置

| 项 | 默认值 | 影响 |
|---|---|---|
| `GO2CPP_LOG_COMPILE_LEVEL` | `0`（全级别保留） | 发布版可 `-DGO2CPP_LOG_COMPILE_LEVEL=2` 裁掉 Trace/Debug |
| 运行期 `MinLevel` | `Level::Trace` | 与 logging 默认一致；`SetMinLevel` 原子热更新 |
| 默认 Sink | `StderrSink`（`level file:line msg`） | 首次 `Log` 时惰性创建；之后无锁 |
| 格式化缓冲 | 线程局部 `std::vector<char>` 1024 B | 常规消息零堆分配；超长按需扩容后复用 |
| 单条上限 | 无（`vsnprintf` 需要多少扩多少） | 不会截断 |

## 3. 扩展性

| 扩展点 | 成本 | 证据 |
|---|---|---|
| 新增 Sink | **1 个类 + 0 行库代码**（实现 `Write`/可选 `Flush`），再用 `SinkRegistry::Register`/`Replace` 挂上 | `include/go2cpp/log/sink.hpp:99-118`、`test_log.cpp` `TestRegistry` |
| 新增级别 | 改 `Level` 枚举 + 1 个宏分支（编译期契约变化） | `sink.hpp:44-56` |
| 换默认输出 | `SetDefaultSink(ptr)` 一次调用 | `log.cpp:148-153` |
| 桥接 logging | `Record` 字段与 `log::LogRecord` 同构，`static_cast<Level>` 直接可用 | `logging/log.hpp:71-82` 数值对齐 |
| 按名从配置建 Sink | `SinkRegistry::Create(name)`（工厂），补 `logging.md:745` 的 backlog | `sink.hpp:130-170` |

## 4. 性能分析（WSL2，`-O2`，1e6 条，CountingSink，无绑核）

| 模式 | ns/条 | emitted | 说明 |
|---|---:|---:|---|
| `compile_on`（level 0，MinLevel=Trace） | **47.47** | 1,000,000 | 含 `vsnprintf` + 时间 + Dispatch 原子读 |
| `runtime_off`（level 0，MinLevel=Off） | **2.00** | 0 | 宏展开、实参求值，但 `Log` 在 `vsnprintf` 前返回 |
| `compile_off`（`-DGO2CPP_LOG_COMPILE_LEVEL=9`） | **0.00** | 0 | 循环被编译器整体删除 |

**objdump 指令数（单 TU `void LogProbe(){ G2C_LOG_INFO("hello %d %s", 42, "world"); }`，`-O2 -c`）**

| 编译期阈值 | `.text` 大小 | 反汇编 | 宏路径指令 |
|---|---:|---|---:|
| 9（关闭） | 85 B | `endbr64; ret` | **0** |
| 0（开启） | 198 B | 14 条指令 | 12（不含 endbr64/ret） |

复跑：`g++ -O2 -std=c++17 -DGO2CPP_LOG_COMPILE_LEVEL=9 -I include -c /tmp/probe_tu.cpp -o /tmp/off.o && objdump -d --no-show-raw-insn /tmp/off.o`。

## 5. 架构自检 4 项

| # | 项 | 结论 | 证据 |
|---|---|---|---|
| ① | 分层图 + 依赖方向 | **三层单向**：宏（编译期）→ `Log()`（格式化/运行期过滤）→ `Sink`（Dispatch）；`log.hpp` 只依赖 `sink.hpp` + 标准库，**不依赖 logging** | `include/go2cpp/log/log.hpp:36-56`、`src/log/log.cpp:58-95` |
| ② | 所有权/生命周期 | `Record` 只读视图（`message` 仅在 `Write` 内有效）；`Sink::ptr` 强引用；默认 Sink 进程级保活；`SinkRegistry` 持强引用 | `sink.hpp:64-80`、`log.cpp:139-146` |
| ③ | 热路径拷贝次数 | 开启态 **1 次**（`vsnprintf` 写入线程局部缓冲，Sink 读视图，无中间 `std::string`）；关闭态 **0 次** | `log.cpp:58-95` |
| ④ | 扩展点 | 新增 Sink 0 行库代码；`SinkRegistry` 按名注册（logging 缺的那件）；级别编译期可裁 | `sink.hpp:120-172` |

## 6. public API 覆盖矩阵（L1，35 checks）

| API | 测试 | 断言 |
|---|---|---|
| `ToString`/`IsLoggable` | `test_log.cpp::TestLevelUtilities` | 9 个枚举值 + Off 不可写 |
| `SetMinLevel`/`MinLevel`/`ShouldLog` | 同上 + `TestRuntimeFilter` | 运行期过滤精确 |
| `G2C_LOG_{TRACE..CRITICAL}` | `TestAllLevels` | 7 级各 1 条 |
| `G2C_LOG_IF` | `TestIf` | cond 假 0 条 / 真 1 条 |
| `G2C_LOG_EVERY_N` | `TestEveryN` | 7 次调用 → 3 条（0/3/6） |
| `G2C_LOG_ONCE` | `TestOnce` | 3 次 → 1 条 |
| `G2C_LOG_ENABLED` | `TestLevelUtilities` | 与 `ShouldLog` 一致 |
| `SinkRegistry::{Register,Create,Get,Replace,Contains,Clear,Size}` | `TestRegistry` | 重名拒绝/工厂新建/实例覆盖/缺失返回空 |
| `Sink::Write`/`Flush`（StderrSink） | `main` 末尾 | stderr 冒烟 + Flush |
| `CountingSink::{count,Reset}` | 全部用例 | 原子计数精确 |
| `SetDefaultSink`/`DefaultSink`/`Dispatch` | `main`、`TestRuntimeFilter` | 替换后计数落在新 Sink |

## 7. L1–L6 与三件套①

| 层 | 要求 | 结果 | 证据 |
|---|---|---|---|
| L1 | API 覆盖 | ✅ 35 checks/0 failures | `./.build-log9b/test_log` |
| L2 | ≥1e6 | ✅ 1e6 条 47.47 ns/条（开启）、2.00 ns/条（运行期关） | §4 |
| L3 | 10 万固定种子 | ✅ `mt19937(20261129)` 10 万条,计数精确 100000 | `TestL3FixedSeed` |
| L4 | ≥3 场景 | 🟡 2 场景（stderr / CountingSink）+ 注册表场景；独立 example 未建 | `main` |
| L5 | 混合 | ✅ 8 线程 × 2 万 = 160,000 条,`CountingSink` 精确无丢失 | `TestL5Threads` |
| L6 | 变异红→绿 | ✅ `ShouldLog` 的 `>=` 改 `>` → **failures=4** → 还原 → **failures=0** | 见 §9 |

**18 类优化对照（前 5 类）**

| # | 类别 | 工业界 | log | 物理下限 |
|---|---|---|---|---|
| 1 | 构造期解析 | spdlog `compile_pattern_` | ✅ 无格式解析（printf 直通）+ 编译期裁剪 | 每行 0 次解析 |
| 2 | 预分配/复用 | spdlog `memory_buf_t` | ✅ 线程局部 1024 B 复用 | 常规 0 次分配 |
| 3 | 零拷贝/一次成型 | glog `fwrite` 直写 | ✅ 1 次 `vsnprintf` + 视图（0 次中间串） | 拷贝 = 消息长度 1 次 |
| 4 | 批量/syscall | AsyncSink | ❌ 本模块同步逐条（批量在 logging 侧） | 每批 1 次 write（下轮） |
| 5 | 虚调用/内联 | spdlog 模板 flag | 🟡 `Sink::Write` 1 次间接调用 | ≈2–4 ns |

**架构 4 项**见 §5。**⑥ perf/IPC/cachegrind：未做**（WSL2 无 `perf_event` 权限；cachegrind 下轮补）。**⑮ 2 库×5 维：未做**（时间预算，见 §8）。

## 8. 未做项（每条给理由）

| 未做 | 理由 |
|---|---|
| ⑮ vs glog/spdlog ×5 维、≤1.1× | 60 min 预算耗尽；bench 单点 47.47 ns 已有基线，第 2 库对照需编译 glog 0.6/spdlog 1.12（下轮） |
| ⑭ CV + 同窗口 | 同上；bench 未跑 5 轮/未 `taskset` |
| ⑥ cachegrind | 环境无 perf，cachegrind 需另跑 1e6（下轮）；本轮 objdump 已给指令数 |
| ⑦ 18 类余 13 | 时间；前 5 类已给 |
| L4 独立 example | example 目录属 `examples/`（未授权），下轮建 `examples/log/` |
| CMake 目标 | `cmake/Go2CppModules.cmake` 是共享文件（未授权改），需父 agent 统一加 `go2cpp_log` |
| 矩阵 log 行 | 主矩阵（`three-piece-audit-2026-11-29.md` 32 行）**无 log 行**；新增会改 32 模块口径，未擅自插入，行文本见 §10 |

## 9. 变异记录（L6）

- 改坏点：`src/log/log.cpp:50` `static_cast<unsigned>(level) >= static_cast<unsigned>(MinLevel())` → `>`。
- 红：`./.build-log9b/test_log_mut` → `checks=35 failures=4`（`TestRuntimeFilter`、`TestL3FixedSeed`、`TestL5Threads`、`TestRuntimeStillEvaluates`）。
- 还原：`cp /tmp/log.cpp.bak src/log/log.cpp` → 重编 → `checks=35 failures=0`。

## 10. 结论与矩阵行（建议，待父 agent 合并）

**结论：部分达标。** 阶段 1–4 完成（①`38a326c` ②`029e2c2` ③`76f4ee5` ④`d3ad2d0`），⑤完成架构 4/objdump/L1/L2/L3/L5/L6/18 类前 5；未做 ⑭⑮⑥、18 类余 13、CMake 集成。

建议矩阵行（15 维口径，✅=0/🟡=0.5/❌=1）：

`| log | 8.0 / 15 | ①✅ ②✅ ③✅ ④✅ ⑤✅ ⑥❌ ⑦🟡 ⑧✅ ⑨✅ ⑩✅ ⑪🟡 ⑫✅ ⑬✅ ⑭❌ ⑮❌ | A+E | ⑥ perf 无权限、⑭ 未做 5 轮、⑮ 未做 2 库；⑪ 无独立 example；⑦ 前 5/18 | P2 |`

缺口 7.0 分 = ⑥❌ + ⑭❌ + ⑮❌ + ⑦🟡 + ⑪🟡。
