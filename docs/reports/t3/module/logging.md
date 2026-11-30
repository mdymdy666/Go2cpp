# logging 模块三阶段审查（大任务 3 · 重做版）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **审查对象**：`src/logging/log.cpp`（1470 行）、`include/go2cpp/logging/log.hpp`（1187 行）、
> `include/go2cpp/logging/rotate.hpp`（1025 行）、`include/go2cpp/logging/redact.hpp`（261 行），
> 以及 `tests/logging/`、`examples/logging/`、`docs/modules/{logging,ops-log-config}.md`。
> **真树**：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）。
> **分支 / HEAD**：`feat/isolated`；审查开始时 `71b8286`，结束时 `329f3e9`。期间提交
> （`2f000fe`、`e11dbb4`、`329f3e9`）只改 `docs/longrun` 与 storage 模块；
> `git log 71b8286..HEAD -- src/logging include/go2cpp/logging docs/modules/logging.md
> docs/modules/ops-log-config.md examples/logging` **零命中**，故本文行号与实测在
> `329f3e9` 工作树上仍有效。**未 commit**。
> **独立构建**：`.build-t3-logging`（`cmake -B .build-t3-logging -G Ninja
> -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF
> -DGO2CPP_WITH_BENTO=OFF`）；基准复用 `.build-bench`（其中 `GO2CPP_BUILD_BENCHMARKS=ON`）。
> **代码所有权**：`src/logging` 与 `include/go2cpp/logging` **只读**；本次只改报告、
> 两份模块文档与 `examples/logging/`，**未 commit**。

> **时效（2026-11-26）**：本文为 2026-11-17 / `71b8286`→`329f3e9` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-core-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论摘要

| # | 项 | 结论 | 关键数字 |
|---|---|---|---|
| 1 | 默认配置 | **达标**：无需配置即可用（Warn+ → `log/go2cpp.log`）；轮转/缓冲默认关闭且是正确取舍 | 级别 `Warn`、stdout `false`、`log/go2cpp.log`、默认 pattern；`RotationOptions` 10 MiB / 5 份 / gzip 开 / fsync 开 |
| 2 | 扩展性 | **达标**：Sink/Filter/Formatter/Worker 四处真抽象 | 新增 Sink/Filter/Formatter **各 0 处**库代码；Sink 具体派生 **8 个**（t1 表「9 个」是笔误）；新增格式项 = 1 次运行期 `AddFormat` |
| 3 | 性能 | **达标**：管线 28 ns/条；文件 Sink 118 ns/条；缓冲不降 CPU、轮转默认 4× | 管线中位 **28.27 ns/条**；FileSink **118.33**；BufferedSink **123.28**（+4.2%）；RotatingLogSink **123.94**；默认轮转（gzip+fsync）**496.55**（4.01×） |
| 4 | public API 面 | **达标**：无真实 tests-only 泄漏 | public 方法 **145 条/去重 101**；tests-only 候选 **14 组** = 9 用户/运维 API + 1 兼容别名 + 4 类型名误报 + 1 内部辅助 |
| 5 | 用法演示 | **已改进**：测试充分、示例偏薄 → 补自定义 Sink 与轮转 | 5 个测试源 3258 行 / 5 项 ctest 级覆盖；示例 34 行→**78 行**，4 场景 rc=0 |
| 6 | 文档时效 | **已改进**：两份模块文档逐段核对 | 两份文档 diff **281 行**（logging.md 262 / ops-log-config 19），修正 ≥30 处行号/默认值/行为/测试表；1 处矛盾（§9 锁内刷盘）、1 处「无基准」已过期 |
| 7 | 结论 | **达标 + 已改进** | 不修项 4 条，均给理由（§7.3） |

---

## 1. 默认配置

### 1.1 构建开关：logging 无模块总开关

`grep -rn -i "WITH_LOGGING\|logging" cmake/Go2CppOptions.cmake` **零命中**；
`go2cpp_log` 在 `cmake/Go2CppModules.cmake:269` **无条件**构建：

```text
add_library(go2cpp_log ${CMAKE_CURRENT_SOURCE_DIR}/src/logging/log.cpp)   # :269
set_target_properties(go2cpp_log PROPERTIES EXPORT_NAME log)              # :433
add_library(go2cpp::log ALIAS go2cpp_log)                                  # :459
```

`rotate.hpp` 是 header-only，消费方需额外链接 `go2cpp_compress`（`RotationOptions::compress`
默认 true 依赖 `compress::Gzip`，`rotate.hpp:80-81`）；主库 `go2cpp_log` 本身只依赖 C++17 标准库
（`log.cpp:1-24` 文件头）。

### 1.2 `LoggerManager::Configure` 默认值

`Configure` 的签名没有默认实参（`log.hpp:901-902`），但**空串会回退**，且单例构造时就按成员
初值调用一次（`log.cpp:1156-1158`）。两处默认值完全一致：

| 项 | 默认值 | 证据 |
|---|---|---|
| 级别 | `Level::Warn` | `log.hpp:921`（`Level m_level{Level::Warn}`）、`log.hpp:866`（`Logger::m_level`） |
| stdout | `false`（只写文件） | `log.hpp:922` |
| 目录 | `"log"` | `log.hpp:924`；空串回退 `log.cpp:1216` |
| 文件 | `"go2cpp.log"` | `log.hpp:926`；空串回退 `log.cpp:1217` |
| 格式 | `"{time} [{level}] {logger} ({file}:{line}) {message}\n"` | `log.hpp:928` 为空 → `log.cpp:1217` 回退；`PatternFormatter` 内置默认同值（`log.hpp:388-390`） |
| 默认 worker | 同步 `FileSink`；`stdout_enabled` 时追加 `StdoutSink` | `log.cpp:1221-1225` |

关键行为：**单例构造即创建 root 的默认 worker**（`log.cpp:1157` → `:1211-1228`），
`FileSink` 构造时立即 `Reopen()` 并 `create_directories(parent)`（`log.cpp:724-726`、`:767-780`）。
因此「不写任何配置」也会在进程 cwd 下创建 `log/go2cpp.log`（`log.hpp:921-928` 的成员初值就是
默认约定）。实测仓库根已有 `log/go2cpp.log`（`.gitignore:9` 忽略）。

### 1.3 `RotationOptions` 默认值

`rotate.hpp:133-153`（结构体成员初值，构造后只读）：

| 字段 | 默认值 | 含义 |
|---|---|---|
| `max_bytes` | **10 MiB**（`10u*1024u*1024u`） | 单文件上限；0 关闭按大小轮转 |
| `max_files` | **5** | 归档份数（不含当前文件）；0 = 轮转后删光 |
| `period` | `kNone` | 默认不按时间轮转 |
| `compress` | **true** | 归档 gzip |
| `compression_level` | `Gzip::DefaultCompression` | 非法值 → `compress_errors`，原文件保留 |
| `write_buffer_bytes` | **64 KiB** | 攒够才 `fwrite` |
| `max_pending_bytes` | **64 MiB** | 磁盘不可写时的安全阀，超过拒收并计入 `dropped_bytes` |
| `fsync_on_rotate` | **true** | 轮转前 fsync 旧文件（崩溃一致性优先） |
| `create_dirs` | **true** | 自动建父目录 |
| `clock` | 空 → `system_clock::now()` | 可注入，测试用 |

### 1.4 默认可用能力矩阵

| 能力 | 默认是否可用 | 说明 |
|---|---|---|
| 级别过滤 | ✅ | `MinimumLevelFilter`（`log.cpp:665-668`），`Warn+` 才输出 |
| 文件输出 | ✅ | 同步 `FileSink`，Warn+ 逐条 `flush`（`log.cpp:741-752`） |
| stdout | ❌（需 `stdout_enabled=true`） | `Configure(..., true, ...)` |
| 缓冲批量 | ❌（需手动包 `BufferedSink`） | `log.hpp:489`「`LoggerManager` 默认不启用，调用方按需包装」 |
| 轮转 / gzip | ❌（需手动装 `RotatingLogSink`） | header-only，见 §1.3 |
| 异步写 | ❌（无异步 Sink） | 只有同步 `Submit` + 后台压缩线程；见 §7.3 |
| 脱敏 | ❌（需 `redact.hpp`） | 独立头，不在默认 worker 链路内 |
| 热更新 | ✅（需 `BindLoggingConfig`） | `config.cpp:873-900` 绑定 5 项 → 单次 `Configure` |

**结论**：默认配置的定位是「零配置可用的、安全的错误日志」（只落 Warn+、同步、文件），
高性能/轮转/压缩全部显式开启——与 §3 实测吻合（缓冲默认不启用是正确取舍）。

---

## 2. 扩展性

### 2.1 四个扩展点

| 扩展点 | 位置 | 契约 | 注入方式 |
|---|---|---|---|
| `LogSink` | `log.hpp:428-448` | `Write` 纯虚；`WriteRaw`/`Flush`/`Reopen` 有默认实现 | `LogItemWorker(..., sink)` 或 `SetSink` |
| `LogFilter` | `log.hpp:145-160` | `Accept(const LogRecord&)` 纯虚、只读、可并发 | `LogItemWorker(filter, ...)` / `SetFilter` |
| `LogFormatter` | `log.hpp:191-354` | `Format` 纯虚（`FormatTo` 默认转调） | `LogItemWorker(..., formatter, ...)` / `SetFormatter` |
| `LogItemWorker` | `log.hpp:743-777` | 组合 Filter+Formatter+Sink 的最小单元 | `ConfigureLogger(name, level, propagate, {workers})`（`log.cpp:1231-1238`） |
| 格式项 `Item` | `log.hpp:291-352` | `Format` 或小写 `format`；运行期注册表 | `LogFormatter::AddFormat<Item>(key)` 1 次 |

### 2.2 「新增 Sink / Formatter 需改几处」计数

| 动作 | 需改库代码 | 证据 |
|---|---|---|
| 新增一个 `LogSink` | **0 处** | 实现 `Write` 即可；`tests/bench/perf_uncovered/bench_log.cpp:19-31` 的 `CountingSink` 只 include 公共头、已随 `go2cpp_bench_perf_log` 编译通过；t1 的 `CountingSink` `-fsyntax-only` rc=0（`docs/reports/t1-extensibility.md:15-27`） |
| 新增一个 `LogFormatter` | **0 处** | `LogFormatter` 是抽象基类（`log.hpp:191-354`），直接传给 worker；`PatternFormatter` 是 `final`（`log.hpp:385`）但不影响新类 |
| 新增一个 `LogFilter` | **0 处** | 同上（`log.hpp:145-160`）；内置 `MinimumLevelFilter` 只是默认值 |
| 新增一个格式项 `{xxx}` | **0 处库改动，1 次注册** | `AddFormat` 系列（`log.hpp:301-352`，实现 `log.cpp:598`），注册表 `EnsureBuiltinFormats()`（`log.cpp:404-490`） |
| 新增一种日志级别 | **2 处**（枚举 + 文本映射） | `Level`（`log.hpp:68-77`）+ `ToString`/`ParseLevel`（`log.cpp:573-597`、`645-663`）；这是枚举固有成本 |
| 让 `LoggerManager` 默认使用某新 Sink | **1 处**（`Configure`/`Get` 的 `make_defaults`） | `log.cpp:1174-1206`、`1211-1228` |

### 2.3 派生类计数核实：8 个具体 Sink（不是 9 个）

`grep -rnE "class [A-Za-z_]+.*Sink" include/go2cpp/logging/*.hpp src/logging/*.cpp`：

```text
log.hpp:428   LogSink（基类，不算派生）
log.hpp:500   BufferedSink   : LogSink      （装饰器）
log.hpp:579   FileSink       : LogSink
log.hpp:617   RotatingFileSink : FileSink   （间接派生）
log.hpp:649   StdoutSink     : LogSink
log.hpp:668   StderrSink     : LogSink
log.hpp:688   MemorySink     : LogSink
log.hpp:713   CallbackSink   : LogSink
rotate.hpp:447 RotatingLogSink : LogSink
```

**8 个具体派生**（7 个直接 + `RotatingFileSink` 经 `FileSink` 间接）。`docs/reports/t1-extensibility.md:10`
写「9 个派生」但只列 8 个名字，属计数笔误；本文以代码为准。派生数量本身说明抽象被真实使用，
不是「为扩展而扩展」。

---

## 3. 性能

### 3.1 可跑基准

`tests/bench/perf_uncovered/bench_log.cpp` 存在，注册为 `go2cpp_bench_perf_log`
（`cmake/Go2CppTests.cmake:1869`，需 `GO2CPP_BUILD_BENCHMARKS=ON`），`.build-bench` 中已构建。

口径：`LogItemWorker::Submit()` 一次 = 1 条，含 `MinimumLevelFilter` + `PatternFormatter("{message}\n")`
+ `CountingSink`（原子计数，**不落盘**）——测管线本身，不含磁盘 IO（`bench_log.cpp:3-6`）。

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake --build .build-bench --target go2cpp_bench_perf_log -j12
taskset -c 2 .build-bench/go2cpp_bench_perf_log    # 重复 5 轮
```

### 3.2 实测：管线 28 ns/条，文件 Sink 118 ns/条

`go2cpp_bench_perf_log` 5 轮（taskset 绑核 2）：

| 轮次 | ns/条 |
|---|---:|
| 1 | 28.995 |
| 2 | 30.776 |
| 3 | 28.271 |
| 4 | 27.644 |
| 5 | 25.849 |
| **中位** | **28.271** |

为补「同步 / 缓冲 / 轮转」三段，另写**临时**基准（不入库，仅本任务，命令见附录 A）：
同一 worker 链路 × 4 种 Sink，各 3 轮 × 20 万条，整套重复 5 次取中位：

| 场景 | Sink 形态 | 5 次运行中位（ns/条） | 相对同步 |
|---|---|---:|---:|
| 同步文件 | `FileSink`（默认配置的形态，Info 不逐条 flush） | **118.33** | 1.00× |
| 缓冲 | `BufferedSink(FileSink, kBySize 64 KiB)` | **123.28** | **1.04×（+4.2%）** |
| 轮转（裸） | `RotatingLogSink`，256 KiB 上限、`compress=false`、`fsync=false` | **123.94** | 1.05× |
| 轮转（默认） | 同上但 `compress=true`、`fsync=true`（gzip 73 个归档） | **496.55** | **4.01×** |

原始 5 次中位：File 118.33/116.01/119.05/120.64/115.95；Buffered 126.01/122.41/123.28/126.25/122.81；
RotateRaw 128.04/136.76/118.11/123.94/121.03；RotateDefault 496.55/491.47/541.73/497.25/476.94。
轮转场景均为 `rotations=73`、`compress_errors=0`、`dropped=0`。

### 3.3 解释与既有数字

1. **BufferedSink 在 CPU 侧不降反升**：`FileSink` 的 `std::ofstream` 本身有 8 KiB 流缓冲，
   `BufferedSink` 多一次字符串拼接 + 拷贝 + 锁 + `swap`，实测 +4.2%。它的收益在
   **慢介质 / 多线程 / 每条都 flush** 的场景，不在「内存页缓存 + 单线程」；这修正了
   `docs/modules/logging.md` §10 原先「系统调用次数降为 1/N」给人「默认更快」的暗示。
2. **轮转默认 4.01× 是压缩 + fsync 的代价**：该场景 20 万条只写 6.4 MiB 就触发 73 次轮转
   （`max_bytes` 压到 256 KiB 才能在小样本内打出轮转）。生产默认 10 MiB 下轮转频次低约 40 倍，
   摊销后影响远小于此数——但「高频轮转 + gzip」确实贵，运维应避免把 `max_bytes` 设得过小。
3. **既有数字（不同口径，仅作对照）**：
   - `tests/logging/test_logging_a2.cpp` 压测：10 万条、4 个 Sink 并行（Memory+File+Buffered+Callback）
     → **0.061 s / 1,646,380 条/s（607 ns/条）**，有效 79.11 MiB/s；8 线程并发 **1,097,271 条/s**
     （`[throughput]`/`[concurrent]` 行，A2 脚本 rc=0）。口径是「4 个 Sink + 更重格式化」，不能与
     §3.2 的单 Sink 数字直接比。
   - `test_log_rotate` 1e6 条 / 12 次轮转：整项 ctest **8.23 s**（含 gzip 与逐行校验），
     未单独拆出 ns/条；`docs/modules/ops-log-config.md` §1.5 的 0.160 s/12 次轮转是历史单次数字。
   - 脱敏：`1e5 次 Redact = 84 ns/次`（`tests/logging/build_and_run_redact.sh` 实测）。

---

## 4. public API 面

### 4.1 统计

用 `scripts/scan_public_api.py` 的同一套 `public:` 区段解析逻辑（复用其 `public_methods()`，
仅把范围限定到 `include/go2cpp/logging/**`；临时脚本见附录 A）：

| 文件 | public 方法条目 |
|---|---:|
| `log.hpp` | 97 |
| `rotate.hpp` | 35 |
| `redact.hpp` | 13 |
| **合计** | **145**（去重方法名 101） |

全仓扫描基线：`public_methods=2969 tests_only=394`（`python3 scripts/scan_public_api.py`）。
logging 占 145/2969 ≈ 4.9%，对一个「头文件即接口」的模块属正常。

### 4.2 tests-only 候选逐条判定（14 组）

判定口径：`src/**/*.cpp` 零引用、`tests/**/*.cpp` 有引用。注意扫描器把构造函数按类名捕获，
会产生类型名误报。

| # | 候选 | 位置 | tests 引用 | 判定 |
|---|---|---|---:|---|
| 1 | `Redactable::redacted` | `redact.hpp:144` | 20 | **保留**：面向用户的脱敏基类契约（派生类/宏调用），库内不直接调用是正常的 |
| 2 | `RotatingLogFile::rotations` | `rotate.hpp:308` | 12 | **保留**：运维可观测计数（与 §1.3 的 `dropped_bytes` 同族），测试是当前唯一读者 |
| 3 | `RotatingLogFile::RotatingLogFile` | `rotate.hpp:239` | 8 | **误报**：构造函数（类名被当方法名） |
| 4 | `FileWriter::IoErrShortWrite` | `rotate.hpp:182` | 7 | **内部实现**：位于 `rotate_detail` 命名空间，header-only 被迫暴露；不建议动（改了会破坏 detail 契约，收益为零） |
| 5 | `RotatingLogSink::RotatingLogSink` | `rotate.hpp:454` | 5 | **误报**：构造函数 |
| 6 | `Item::addFormat` | `log.hpp:340` | 4 | **保留**：spdlog 风格小写别名（与 `AddFormat` 同义），兼容性接口 |
| 7 | `RotatingLogFile::compress_errors` | `rotate.hpp:320` | 4 | **保留**：压缩失败可观测（与 #2 同族） |
| 8 | `RotatingLogFile::unflushed_bytes` | `rotate.hpp:342` | 4 | **保留**：`Close()` 完整性指标，运维契约 |
| 9 | `Redactable::Redactable` | `redact.hpp:122` | 4 | **误报**：构造函数 |
| 10 | `RotatingLogFile::pruned_files` | `rotate.hpp:316` | 2 | **保留**：清理计数（同族） |
| 11 | `RotatingLogFile::flush_errors` | `rotate.hpp:324` | 2 | **保留**：写失败计数（同族） |
| 12 | `RotatingLogFile::accepted_bytes` | `rotate.hpp:332` | 1 | **保留**：吞吐/丢字节对照（同族） |
| 13 | `RotatingLogSink::sink_errors` | `rotate.hpp:488` | 1 | **保留**：Sink 层吞异常计数（同族） |
| 14 | `RedactedField::RedactedField` | `redact.hpp:179` | 1 | **误报**：构造函数 |

**结论**：无「应当私有却暴露」的真实泄漏。9 个可观测计数/别名是刻意的运维契约；4 个类型名是扫描器
噪声；1 个 `rotate_detail` 辅助属 header-only 的必然暴露。**不建议**为压数字把它们改私有——
会破坏已发布的运维观测面，且 `FileWriter` 改名会牵动压缩路径。

### 4.3 任务点名的已知项核实

- `LogLine`（`log.hpp:1137`）与 `LogStream`（`log.hpp:1020`）：**宏实现细节**，只经
  `GO2CPP_LOG_*`（`log.hpp:1178-1187`）展开使用；src 中有引用（`log.cpp:1254-1290`），
  因此**不在** tests-only 候选里，与任务描述一致。
- `SetSignalInstallerForTest`：`grep -rn` 在 `include/go2cpp/logging` 与 `src/logging` **零命中**
  （属于 debug 模块），确认不在本模块审查范围。
- `internal`/`detail` 目录：logging 三个头文件均无 `detail/` 子目录；`rotate_detail` 是命名空间
  （`rotate.hpp:159`），已按内部实现处理。

---

## 5. 用法演示

### 5.1 测试覆盖（够用）

`tests/logging/` 共 5 个源文件 **3258 行** + 2 个手工脚本：

| 源 | 行数 | 覆盖 | 本次结果 |
|---|---:|---|---|
| `test_log_buffer.cpp` | 440 | 缓冲三策略、bypass、并发 8×500、重入、批量路径 | ctest `go2cpp_log_buffer_test` **Passed 0.07 s** |
| `test_log_rotate.cpp` | 706 | 8 场景：大小/日轮转、保留、并发、失败恢复、1e6 压测、随机 | ctest `go2cpp_log_rotate_test` **Passed 8.23 s** |
| `test_log_config.cpp` | 331 | 格式化、并发写、动态配置热加载、级别边界 | `go2cpp_tests` + `GO2CPP_TEST_FILTER=log` → **all checks passed** |
| `test_logging_a2.cpp` | 1368 | 压测/随机/三场景/混合/变异靶子 | 脚本 rc=0；100k 条 0.061 s |
| `test_log_redact.cpp` | 413 | 明文扫描、流安全、并发脱敏、1e5 次开销 | 脚本 rc=0；84 ns/次 |

脚本需 `bash` 显式调用（文件无可执行位）：`bash tests/logging/build_and_run_a2.sh`；
`BUILD_DIR=.build-t3-logging bash tests/logging/build_and_run_redact.sh`。

### 5.2 示例现状与缺口

`examples/logging/logging_demo.cpp` 原 34 行，只演示「默认配置 + 级别过滤 + 自定义 worker」，
**未覆盖自定义 Sink、轮转**；且注释写「目录不存在时自动创建」——这一点是对的
（`log.cpp:771-774`），但 README 的输出示例写小写 `[info]`，实际是 `[INFO]`（见 §6.1）。

### 5.3 已补场景（本次修改）

`examples/logging/logging_demo.cpp` 扩为 4 个场景、78 行：

1. 默认配置（`Info` + stdout + 文件）；
2. 自定义 worker（`Warn` 过滤 + 自定义 pattern + `StdoutSink`）；
3. **自定义 Sink**：`CallbackSink` 把日志收进 `std::vector`，演示「无需继承即可接第三方」；
4. **轮转**：`RotatingLogSink` + `RotationOptions{max_bytes=4 KiB, compress=false}`，写 200 行触发
   `RotateNow()` 并打印 `rotations()`/`accepted_bytes()`。

验证（`BUILD_DIR=.build-t3-logging ./examples/logging/build_and_run.sh`）：

```text
2026-11-17 19:20:31.719 [INFO] demo hello logging
[custom] [WARN] custom warn line
[callback] collect callback sink line
[rotate] rotations=3 accepted=10090 pending=0
logging demo done; file=/tmp/go2cpp_log_demo/demo.log
```

`rc=0`。`rotations=3` = 200 行（约 6.4 KiB）跨过 4 KiB 阈值 + 显式 `RotateNow()`；`pending=0`
表示无滞留数据。

**异步未补**：模块没有异步 Sink（`LogItemWorker::Submit` 同步调用 Sink；`RotatingLogFile` 的后台线程
只做压缩/清理，`rotate.hpp:36`）。要演示异步只能临时写一个「队列 + 线程」的自定义 Sink，
那是示例代码而非模块能力，容易误导——按 §7.3 记为明确不补。

---

## 6. 文档时效

### 6.1 过期清单（核对结果）

`docs/modules/logging.md`（顶部标注基线 `HEAD 27e892b`，声称 `log.hpp` 855 行 / `log.cpp` 1,057 行；
当前 1187 / 1470）：

| 位置 | 过期内容 | 实际 |
|---|---|---|
| 顶部 | 基线 `27e892b`、行数 855/1057 | `71b8286`、1187/1470 |
| §1 默认行为 | `log.cpp:836-854`、`config.hpp:676-680` | `log.cpp:1211-1228`、`include/go2cpp/config/config.hpp:664-668` |
| §2.1 | `log.hpp:61-73`、`log.cpp:335-349`/`407-425`/`427-430` | `log.hpp:68-77`、`log.cpp:573-597`/`645-663`/`665-668` |
| §2.2 | `message`「析构时从 ostringstream 取出」 | 已是 `LogStreamBuf` 自管缓冲（`log.hpp:945`、`log.cpp:1277-1290`），无 `ostringstream` |
| §3.1 | `log.cpp:590-614`/`599-606`/`616-623` | `log.cpp:955-1000` 附近 |
| §3.2 | `log.cpp:782-785`/`787-819`/`823-854`/`864-871` | `log.cpp:1156-1158`/`1174-1206`/`1211-1228`/`1246` |
| §3.3 | `log.hpp:846-855`、`log.cpp:879-898`、`log.hpp:810-813` | `log.hpp:1178-1187`、`log.cpp:1254-1290`、`log.hpp:1137-1176` |
| §4.1 表 | 7 个 Sink 的行号全部偏移 60–100 行 | 见 §2.3 |
| §5 | `log.cpp:432-442`、`log.cpp:173-217`、`log.hpp:279-280` | `log.cpp:670-672`、`404-490`、`log.hpp:404-410` |
| §7 API 表 | 全部行号 | 见本报告 §4 |
| §9 | 「Sink 在锁内只做 write，刷盘放到锁外」 | **与 §4.1 矛盾**：`FileSink::Write` 对 Warn+ 在**锁内** flush（`log.cpp:741-752`）；「刷盘放锁外」只适用于 `BufferedSink`（`log.cpp:1326-1422`） |
| §10 | 「模块没有随代码提交的独立微基准」 | **已过期**：`bench_log.cpp` + `go2cpp_bench_perf_log` 存在（§3.1） |
| §11 | 只列 3 个 ctest | 漏 `go2cpp_log_rotate_test`、redact/A2 脚本；`cmake/Go2CppTests.cmake:579-586` 实为 `:826-833` |
| §12 | 「合并 `docs/logging.md`…正文保留为历史快照」 | `docs/logging.md` 已是 stub，正文在 `docs/history/logging.md` |

`docs/modules/ops-log-config.md`：

| 位置 | 过期内容 | 实际/处理 |
|---|---|---|
| 顶部 | 「状态：已实现，未 commit。报告：/tmp/ops_log_config.md」 | 已 commit（HEAD 71b8286）；临时报告路径失效 → 改指本报告 |
| §3.1 | 文件列表未提 `CMakeLists.txt:195 include(cmake/Go2CppOpsLogConfig.cmake)` | 补上；`cmake/Go2CppOpsLogConfig.cmake` 存在 |
| §1.5 | 实测数字未标基线与「单次运行」 | 标注为历史单次数字，并补本报告 §3.2 的可复现口径 |
| §3.2 | 构建目录 `.build-bento-wsl` | 保留为示例，注「当前基线用 `.build-t3-logging`」 |

`examples/logging/README.md`：输出示例写 `[info]`（实际 `[INFO]`）；运行命令写 `.build-p204`。
`examples/logging/build_and_run.sh`：默认 `BUILD=$ROOT/.build-p204`（本任务禁止使用），需显式
`BUILD_DIR` 才能跑。

### 6.2 已修正

- 修正 `docs/modules/logging.md`（diff 262 行）：顶部基线与行数、§1–§12 的行号与函数名、
  §2.2 的 `ostringstream` 改为 `LogStreamBuf`、§9 的「锁内刷盘」矛盾、§10 改为「有基准 +
  实测数字 + 口径说明」、§11 测试表补 `log_rotate`/redact/A2/bench、§12 指向历史快照。
- `docs/modules/ops-log-config.md`（diff 19 行）：顶部状态/报告链接；§3.1 补 CMake 接入行；
  §1.5 标注历史口径；§3.3 补本次 8.23 s / 2.99 s 实测。
- `examples/logging/`：示例扩到 4 场景；`build_and_run.sh` 默认目录改为 `.build`
  （不再指向被禁的 `.build-p204`）；README 更新输出与命令。

---

## 7. 结论

### 7.1 达标项

1. **默认配置**：零配置即「Warn+ → log/go2cpp.log」，默认值在 `log.hpp:921-928` 与
   `log.cpp:1216-1217` 双处一致；`RotationOptions` 默认 10 MiB/5 份/gzip/fsync 定义清楚。
2. **扩展性**：新增 Sink / Filter / Formatter **0 处库代码**；`bench_log.cpp` 的 `CountingSink`
   与 t1 的最小后端验证都是活证据；`LogItemWorker` 提供组合注入点。
3. **性能**：管线 28.27 ns/条、文件 Sink 118.33 ns/条、轮转裸 123.94 ns/条、默认轮转 496.55 ns/条
   （5 轮 taskset 中位），可复现。
4. **public API**：145 条 / 去重 101；14 组 tests-only 候选逐条判定，无真实泄漏。
5. **文档**：两份模块文档与示例说明已对齐代码。

### 7.2 已改进

- 补示例 2 个场景（自定义 Sink、轮转），示例从「3 件事」变为「4 件事」，实际运行 rc=0。
- 重写 `docs/modules/logging.md` 的过期/矛盾段（diff 262 行：行号、`ostringstream`、锁内刷盘、无基准、测试表）。
- 修正 `docs/modules/ops-log-config.md` 的状态头、CMake 接入与数字口径。
- 修正示例脚本默认构建目录与 README 输出。

### 7.3 明确不修项与理由

1. **不把 `BufferedSink` 设为默认**：实测比 `FileSink` 慢 4.2%（§3.2），默认启用只会增加内存与
   延迟；保持「调用方按需包装」。
2. **不给日志模块加异步 Sink**：需要队列 + 生命周期 + 丢弃策略，工作量 L；现有
   `BufferedSink`（同步批量）+ `RotatingLogFile` 后台压缩已覆盖「降系统调用」与「不阻塞轮转」，
   真异步应由使用方按 `CallbackSink` 自建（§5.3）。
3. **不把 9 个可观测计数改为 private**：它们是运维契约（`dropped_bytes`/`compress_errors` 等），
   测试只是当前唯一读者；改私有会破坏已发布观测面。
4. **不改 `t1-extensibility.md` 的「9 个派生」笔误**：该文档属 t1 产出、不在本任务所有权内；
   本报告 §2.3 已给出正确计数（8 个），建议 t1 后续自行更正。

---

## 附录 A：复现命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 1) 独立构建
cmake -B .build-t3-logging -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
cmake --build .build-t3-logging --target go2cpp_log_buffer_test go2cpp_log_rotate_test -j8
ctest --test-dir .build-t3-logging -R 'go2cpp_log_(buffer|rotate)_test' --output-on-failure

# 2) go2cpp_tests 的 log 模块
cmake --build .build-t3-logging --target go2cpp_tests -j8
GO2CPP_TEST_FILTER=log .build-t3-logging/go2cpp_tests

# 3) 手工脚本（无 exec 位，用 bash）
OUT_DIR=/tmp/t3log/a2 bash tests/logging/build_and_run_a2.sh
BUILD_DIR=.build-t3-logging OUT_DIR=/tmp/t3log/redact bash tests/logging/build_and_run_redact.sh

# 4) 示例
BUILD_DIR=.build-t3-logging OUT_DIR=/tmp/t3log/example examples/logging/build_and_run.sh

# 5) 管线基准（5 轮）
cmake --build .build-bench --target go2cpp_bench_perf_log -j12
taskset -c 2 .build-bench/go2cpp_bench_perf_log   # ×5

# 6) Sink 基准（临时程序，本次用后已删；源码见附录 B）
g++ -std=c++17 -O2 -DNDEBUG -Iinclude -Itests/bench/perf_uncovered \
    .dsh_tmp/t3_bench_log_sinks.cpp -L.build-bench \
    -Wl,-rpath,$PWD/.build-bench -lgo2cpp_log -lgo2cpp_compress \
    -lgo2cpp_error -lgo2cpp_sync -lgo2cpp_io -lgo2cpp_context -pthread \
    -o /tmp/t3log/bench_log_sinks
LD_LIBRARY_PATH=$PWD/.build-bench taskset -c 2 /tmp/t3log/bench_log_sinks   # ×5

# 7) public API 统计
python3 scripts/scan_public_api.py --max 400
#    日志模块明细：复用其 public_methods() 限定 include/go2cpp/logging/**（145 条）
```

## 附录 B：证据文件与产物

| 内容 | 位置 |
|---|---|
| 审查报告（本文） | `docs/reports/t3/module/logging.md` |
| 独立构建 | `.build-t3-logging/`（未提交） |
| 基准可执行 | `.build-bench/go2cpp_bench_perf_log` |
| 临时 Sink 基准源码 | 工作区 `.dsh_tmp/t3_bench_log_sinks.cpp`（任务结束即删） |
| 临时 API 统计脚本 | 工作区 `.dsh_tmp/t3_scan_logging.py`（任务结束即删） |
| 模块文档 | `docs/modules/logging.md`、`docs/modules/ops-log-config.md` |
| 示例 | `examples/logging/{logging_demo.cpp,README.md,build_and_run.sh}` |

---

> **以下 3 节为「大任务 4」追加**（2026-11-18）。审查树 `/UserData/CodexWorkSpace/Go2cpp`，
> 分支 `feat/isolated`；本轮开始时 HEAD `cca9cea`，验证时 HEAD `112f523`
> （`112f523` 只改 `docs/agents` 协作契约，`git diff --stat cca9cea..112f523 -- src/logging
> include/go2cpp/logging` 零命中）。`src/logging` 与 `include/go2cpp/logging` **只读**，
> 本轮**未修任何实现**（缺陷只记录）；只新增 `tests/logging/test_logging_api.cpp` 与
> `cmake/Go2CppOpsLogConfig.cmake` 的 12 行目标注册。**未 commit**。
> 构建：`.build-t3-logging`（Release，`GO2CPP_BUILD_TESTS=ON`）。

## 8. 代码正确性缺陷清单

审查范围：`src/logging/log.cpp`（1471 行）+ 三个头（2473 行）。重点四类：**Sink 生命周期/线程安全**、
**轮转边界（rename 竞态）**、**缓冲刷盘**、**格式化截断**。`src` 只读，下列缺陷**全部未修**，
按 P 级给修法建议；每条都有 file:line 与触发条件。

| # | P | 位置 | 缺陷 | 影响 | 建议修法 |
|---|---|---|---|---|---|
| D-01 | **P1** | `rotate.hpp:631-641`（`NextArchivePathLocked`）、`rotate.hpp:670`（`std::rename`） | **跨进程轮转 rename 覆盖竞态**：归档名 = 时间戳 + 每进程从 0 起的 `m_archive_seq`，`exists()` 检查与 `rename()` 之间是 TOCTOU；POSIX `rename(2)` 对已存在目标**原子覆盖** | 两个进程/实例写同一日志路径时，同一秒内双方都能通过 `exists()` 检查，第二个 `rename` 静默覆盖第一个归档：**整份归档日志丢失且 `rotations()` 仍 +1**，运维看不到任何错误 | 用 `renameat2(RENAME_NOREPLACE)`（Linux）/ `MoveFileEx` 不带 `MOVEFILE_REPLACE_EXISTING`（Windows）；或先 `link()` 占名再 `unlink` 原文件；归档名加 pid/随机后缀并保留重试 |
| D-02 | **P1** | `log.cpp:1174-1193`（`Get` 每个 logger 建独立 `FileSink`）、`log.cpp:1219-1228`（`Configure`）、`log.cpp:741-747`（每实例独立 `ofstream` 缓冲 + 实例私有锁） | **同一路径被多个 `FileSink` 实例并发追加**：每个 logger 一个 `FileSink`，各自 8 KiB 流缓冲、各自 `m_mutex`；锁不跨实例 | `Warn+` 立即 flush 时单条一般不撕裂，但 `Info` 级批量缓冲在两条 logger 同时 flush 时，**行与行可交错、同一行可被拆成两段**（缓冲边界落在行中间）——日志解析器读到半条记录 | 共享一个 `FileSink`（按路径注册表）；或改为 `FILE*` + `O_APPEND` 整行 `fwrite`（单次 `write` ≤ PIPE_BUF 不交错）+ 进程级锁；至少给 `FileSink` 加进程级路径锁 |
| D-03 | **P1** | `log.cpp:856-874`（`RotatingFileSink::Write` 轮转成功分支） | **轮转后重开失败 → 永久静默丢日志**：`remove(m_path)` 后新建 `ofstream`，`is_open()` 失败只把 `m_file_stream` 置空、`m_bytes=0`；后续 `Write` 只在 `m_bytes+len > max_bytes` 时才再进轮转分支，常规长度记录**永远不会重试 open** | 一次 `ENOSPC`/`EMFILE`/权限抖动（`remove` 后、`open` 前）就让该 Sink **此后所有日志静默消失**，无错误计数、无 `last_error` | `Write` 入口若 `m_file_stream==nullptr` 先限频重开（如每秒一次）；加 `write_errors` 原子计数；重开失败保留 `m_bytes` 不归零 |
| D-04 | **P1** | `log.cpp:1047-1049`（`PublishLoggerWorkers`）、`log.hpp:877`（`m_worker_versions` 只增）、`log.cpp:1228`（`Configure` 每次重建默认 worker） | **热更新泄漏文件描述符**：为保证无锁读者指针不悬空，旧 worker 列表全部保留到 Logger 析构；而 `Configure` 每次给每个 logger 新建 `FileSink`（重新 `open`） | 配置热加载 N 次 × M 个 logger ⇒ **M×N 个 fd 与旧 Sink 常驻**；`config` watch 高频触发时可把进程 fd 耗尽（默认 1024），后续 `FileSink::Reopen` 失败即 D-03 | 路径/参数未变时复用 `FileSink`，只换 formatter/level；或引入 epoch/RCU 回收（读者计数归零后释放旧版本）；至少给版本数设上限并告警 |
| D-05 | **P2** | `rotate.hpp:630-636`（`%05llu` 只是**最小**宽度）、`rotate.hpp:973-985`（按文件名 `std::sort` 后删最旧） | **归档序号溢出 5 位后字典序失真**：轮转 10 万次后序号变为 6 位（`100000`），字符串比较时 `"...-100000" < "...-99999"`，排序把**最新**归档当成最旧 | 长跑 + 小 `max_bytes`（高频轮转）场景，保留策略**删掉最新归档、留下最旧**；`pruned_files` 正常递增，无异常信号 | 序号用固定 10 位零填充（`%010llu`），或解析文件名中的时间戳+序号做数值排序；轮转次数上限写进文档 |
| D-06 | **P2** | `redact.hpp:121-139`（默认构造 `Redactable() = default` 未初始化 `m_redacted`） | **默认构造的 `Redactable` 输出空串**，与头文件契约 `key_id=empty` / `tok_empty` 不符；只有 `(secret, kind)` 构造函数走空值占位分支 | `LogRedacted("api_key", Redactable{})` 输出 `api_key=`（字段存在但值为空），下游可能当成"已脱敏/未提供"；安全日志里出现无法区分的空值 | 把占位逻辑放进 `m_redacted` 的成员初值（`std::string m_redacted{std::string(kEmptyKeyId)}`），或默认构造委托给 `Redactable("", Kind::kKey)` |
| D-07 | **P2** | `log.cpp:1402-1406`（缓冲路径补 `\n`）vs `log.cpp:1360-1377`（bypass）、`log.cpp:1381-1395`（`kImmediate`） | **换行归一化只在缓冲路径生效**：`bypass_threshold` 命中或 `kImmediate` 时，`formatted` 原样写出；缓冲路径会补 `\n` | 同一个 Sink 在"大记录/立即策略"下与普通记录**输出格式不一致**：自定义 pattern 不以 `\n` 结尾时，大记录与相邻记录粘连成一行，行数统计/采集器解析错位 | 三条路径统一走 `AppendNormalized()`：拷贝 `formatted`，不足结尾补 `\n` 再写；同时保持 bypass 的顺序语义 |
| D-08 | **P2** | `log.cpp:63-68`（`AppendSlow`：`if (!Grow(count)) return;`）、`log.cpp:46-52`（`Grow` 的 `used + needed` 无溢出检查） | **扩容失败静默截断**：`Grow` 返回 false 时 `AppendSlow` 直接丢弃本次追加，`LogStream` 不感知，`LogLine` 照常提交**半条消息**；`used+needed` 在极端长度下可回绕 | OOM/超长消息（`LogStream` 无上限）时日志被截断且**无标记、无计数**，事后无法区分"业务只打了半句"与"日志系统截断" | 加 `bool m_overflowed`；失败后 `LogLine` 追加固定后缀（如 `...[truncated]`）或拒绝提交并计数；`Grow` 用 `needed > SIZE_MAX - used` 提前返回 |
| D-09 | **P2** | `rotate.hpp:658-660`（`(void)SyncFile(m_file)`） | **`fsync_on_rotate` 的 fsync 失败被忽略**：默认 true 的语义是"崩溃一致性优先"，但返回值被丢弃，不加 `flush_errors`、不写 `last_error` | `ENOSPC`/`EIO` 下归档可能只到页缓存，崩溃/掉电后**归档残缺或丢失**，而运维侧 `flush_errors()==0`，误判为健康 | 检查返回值：失败时 `m_flush_errors++` + `SetErrorLocked("轮转 fsync 失败: ...")`，并继续轮转（数据已在文件里，但必须可观测） |
| D-10 | **P2** | `rotate.hpp:996-1005`（`Close`：`(void)SyncFile`、`(void)fclose`） | **关闭路径吞掉 `fclose` 失败**：`fclose` 会把 `FILE` 内部缓冲刷盘，失败时那部分字节既不在 `m_pending`（`unflushed_bytes` 统计不到）也没有错误计数 | 进程正常退出时最后一段日志**静默丢失**，`unflushed_bytes()==0` 给人"全部落盘"的错误结论 | `fclose` 返回值参与统计：失败 `m_flush_errors++`；把 `FILE` 缓冲字节也计入 `m_unflushed_bytes`（可在 close 前 `fflush` 判定） |
| D-11 | **P2** | `rotate.hpp:938-962`（前缀匹配收集归档）、`rotate.hpp:964-985`（按 `max_files` 删除） | **保留策略会删除同目录同前缀的非归档文件**：任何 `<logfile>.` 开头且非 `.tmp` 的普通文件都会被当成归档计数/删除（压缩开启时只收 `.gz`，关闭时收任意后缀） | 运维放在同目录的 `go2cpp.log.keep`、`go2cpp.log.2026-notes` 等**会被静默删除**；`compress=false` 时风险更大 | 只接受可解析的文件名（正则 `^<name>\.\d{8}-\d{6}-\d{5,}(\.gz)?$`），解析失败的文件跳过；文档写明目录独占约定 |
| D-12 | **P2** | `rotate.hpp:868-876`（`input + ".gz.tmp"` + `fopen(tmp,"wb")`） | **压缩临时文件名固定且跟随符号链接**：两个实例/进程压缩同一归档写同一 tmp；日志目录若可被他人写，可预置 `xxx.gz.tmp` 符号链接 | 并发压缩 ⇒ tmp 内容交错、`.gz` 损坏（随后原文件被删，D-05 之外的**真实日志丢失**）；符号链接 ⇒ `fopen("wb")` **截断任意可写文件**（本地提权/破坏） | tmp 名加 `pid + 序号`；Linux 用 `open(O_CREAT\|O_EXCL\|O_NOFOLLOW)` + `fdopen`；失败即 `compress_errors++` 并保留原文件 |
| D-13 | **P2** | `log.cpp:741-752`（`FileSink::Write` 的 `stream==nullptr || !stream->good()` 直接 return） | **写失败后永久丢弃且无计数**：磁盘满/EIO 后 `ofstream::good()` 持续 false，`FileSink` 不再尝试 `Reopen`，也不报错 | 生产环境磁盘满一次后，**该 logger 直到下次 `Configure` 前全部日志丢失**；`LoggerManager::Flush()` 也救不回来 | `Write` 失败时置脏标志并限频 `Reopen()`；增加 `write_errors` 计数（`FileSink` 目前没有任何可观测量） |
| D-14 | **P3** | `log.cpp:1038-1041`（`ShouldLog`） | **`Level::Off` 作为记录级别仍会通过过滤**：`value >= minimum && minimum != Off`，当 `minimum=Trace` 时 `Off >= Trace` 为真 | 手工构造 `LogRecord{level=Off}` 或未来把 `Off` 当"不记录"传入时，记录会被输出，与 `Level::Off` 的语义相反 | 改为 `minimum != Level::Off && value != Level::Off && value >= minimum` |
| D-15 | **P3** | `rotate.hpp:288-291`（文档）vs `rotate.hpp:645-690`（实现） | **`RotateNow()` 空文件返回值自相矛盾**：`@return` 写"文件为空…返回 false"，`@note` 写"空文件也会生成空归档"，实现返回 true（rename 成功） | 调用方按 `@return` 写 `if (!RotateNow())` 重试逻辑会**永远重试**；按 `@note` 写则正常。文档与实现二选一必须先定 | 以实现为准修文档（空文件也轮转、返回 true），或实现改成空文件直接返回 false；本报告 §9 的测试**钉住实现行为（true）** |
| D-16 | **P3** | `log.cpp:1334-1337`（`FlushBatch`：`WriteRaw` 返回 false 后回退 `Write`） | **批量写回退契约未定义"false 是否已写部分数据"**：若自定义 Sink 的 `WriteRaw` 部分写入后返回 false，回退 `Write` 会把整批**再写一遍** | 自定义 Sink 出现重复日志行；内置 `RotatingLogSink::WriteRaw` 只返回 0/全量，当前不触发 | 在 `log.hpp:443` 契约里明确"false = 一个字节都没写"；内置实现已满足，文档补一句即可 |
| D-17 | **P3** | `log.cpp:1174-1193`（`Get` 线性查找 + 无界入表） | **Logger 名字无上限**：每个不同名字都新建 Logger + `FileSink`（打开文件），`m_loggers` 只增（`Remove` 需显式调用） | 若 logger 名来自请求/租户 ID（动态命名），**fd 与内存无界增长**，等价于资源耗尽 DoS | 文档写明"logger 名必须是有限静态集合"；或 `Get` 对动态名走无 Sink 的路径/加注册上限与 LRU |

**小结**：P1 × 4（D-01 跨进程 rename 覆盖、D-02 多 Sink 行交错、D-03 轮转后永久丢日志、
D-04 热更新 fd 泄漏），P2 × 9，P3 × 4。四类重点各有命中：Sink 生命周期/线程安全 = D-02/D-03/D-04/D-13，
轮转边界 = D-01/D-05/D-09/D-11/D-12，缓冲刷盘 = D-07/D-10，格式化截断 = D-08（+D-06 脱敏空值）。
`src` 只读，本轮**未修**；建议排期顺序 D-01 → D-02 → D-03 → D-04 → D-05/D-06。
原始清单的逐条处置见 §8.1（大任务 4 收尾）。

### 8.1 处置结论表（大任务 4 收尾）

> **基线**：真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`；本轮开始 `c1d56d2`，验证时 HEAD `7a71ee6`（他人 network 提交，logging 零命中）；
> P1×4 已由 `2016bcc` 修复。本轮可改 `src/logging`、`include/go2cpp/logging`、
> `tests/logging`、本报告；**未 commit**。构建 `.build-t4-logp23`
> （`-DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`）。
> **验收**：`ctest --test-dir .build-t4-logp23 -R log --output-on-failure` → **6/6 通过**。

| 编号 | 原级别 | 决定 | 证据 / 理由 |
|---|---|---|---|
| D-05 | P2 | **修** | `rotate.hpp` 归档序号 `%05llu`→`%010llu`（固定 10 位）；`test_log_rotate.cpp ScenarioArchiveSequenceWidth` 断言归档名末 10 位全数字。**变异**：还原 `%05llu` → `sequence.find_first_not_of("0123456789")` 失败、exit=1；还原后绿。 |
| D-06 | P2 | **修** | `redact.hpp` 默认构造委托 `Redactable("", Kind::kKey)`；新增 `TestRedactableDefault`，并把 `TestRedact` 中两处「空串」旧断言改为 `key_id=empty`。**变异**：还原 `= default` → 4 条断言红（含 `copied.value().redacted()=="key_id=empty"`）；还原后绿。 |
| D-07 | P2 | **修** | `log.cpp` 新增 `NormalizedLine()`，缓冲/绕过/立即三条路径统一补 `\n`；`TestBufferedSinkNewlineNormalization` 用 `MemorySink` 断言 `BIG!\n` / `NOW\n`。**变异**：两处改回裸 `formatted` → 2 条红；还原后绿。 |
| D-08 | P2 | **不修** | 触发需让 `Grow()` 分配失败（OOM），`LogStream` 无分配失败注入点；在热路径加 `m_overflowed` + 截断后缀属结构性改动。**影响**：OOM 时提交半条消息且无标记，事后无法区分业务截断与日志截断。**建议**：下轮加溢出状态位与 `truncated` 计数，用故障注入 allocator 测。 |
| D-09 | P2 | **不修** | `fsync` 失败需 EIO/ENOSPC 或平台 mock；`SyncFile` 无注入点，POSIX/Windows 双实现替换成本高且测试不可复现。**影响**：归档可能只到页缓存，`flush_errors()==0` 造成健康误判（数据已写入文件，不丢内容）。**建议**：检查返回值→`m_flush_errors++`+`SetErrorLocked`，单测用 `#ifdef` 失败钩子。 |
| D-10 | P2 | **不修** | 同 D-09：`fclose` 失败需故障注入；`fflush` 预检只能覆盖部分场景。**影响**：正常退出时最后一段日志可能静默丢失、`unflushed_bytes()==0`。**建议**：`fclose` 返回值计入 `m_flush_errors`，`Close()` 前 `fflush` 把 `FILE` 缓冲字节计入 `unflushed_bytes`。 |
| D-11 | P2 | **修** | `rotate.hpp` 新增 `rotate_detail::IsArchiveName()`，`PruneArchives` 只接受 `<log>.<YYYYMMDD>-<HHMMSS>-<5+位序号>[.gz]`；`ScenarioPruneIgnoresForeignFiles` 造 `keep.log.keep`/`keep.log.2026-notes`，`max_files=0` 下断言两者保留且只剩 2 个运维文件。**变异**：还原前缀匹配（`if (false)`）→ keep 存在性断言红；还原后绿。 |
| D-12 | P2 | **不修** | 需 `open(O_CREAT\|O_EXCL\|O_NOFOLLOW)`/Windows `CREATE_NEW` 平台分支 + 并发/符号链接复现；仅改 tmp 名不能消除竞态。**影响**：并发压缩可损坏 `.gz`，预置符号链接可截断任意可写文件。**建议**：tmp 名加 pid+序号，`O_EXCL\|O_NOFOLLOW` 打开，失败 `compress_errors++` 并保留原文件。 |
| D-13 | P2 | **已修（本轮复核）** | `2016bcc` 随 D-03 同根修复：`FileSink::Write` 入口 100 ms 限频重开，`write_errors()`/`last_error()` 可观测；`TestRotationReopenRecovery` 断言 `write_errors()>0`、`last_error()` 非空、障碍移除后恢复写入。本轮 `go2cpp_log_api_test` 通过。 |
| D-14 | P3 | **修** | `log.cpp` 的 `Logger::ShouldLog` 与 `MinimumLevelFilter::Accept` 均排除 `Level::Off`；`TestOffLevelFiltering` 断言 `Trace` 下限时 `Off` 不通过、`Trace` 通过。**变异**：去掉两处 `!= Level::Off` → 2 条红；还原后绿。 |
| D-15 | P3 | **修（文档）** | 以现有实现（空文件也生成空归档并返回 true）为准修正 `RotateNow()` 的 `@return`，并注明「空文件不是失败，调用方不应重试」。行为未变，**无变异**；既有轮转场景继续钉住 true。 |
| D-16 | P3 | **修（文档）** | `log.hpp` 的 `LogSink::WriteRaw` 不变量补一句：返回 false 必须保证**一个字节都未写**，否则缓冲层整批重写会产生重复日志。无代码变更，**无变异**。 |
| D-17 | P3 | **不修** | 建议的落点是 `docs/modules/logging.md`，不在本轮文件所有权（仅 `src/logging`、`include/go2cpp/logging`、`tests/logging`、本报告），不得越权修改。**影响**：动态 logger 名仍可造成 fd/内存无界增长；**建议**：由文档 owner 在 §3.2 写明「logger 名必须是有限静态集合」，或后续加注册上限/LRU（API 行为变更，单独排期）。 |

**处置统计**：代码修复 **5** 条（D-05/D-06/D-07/D-11/D-14，均测试+变异红/还原绿），
文档修复 **2** 条（D-15/D-16），复核确认已修 **1** 条（D-13），明确不修 **5** 条
（D-08/D-09/D-10/D-12/D-17，均给出影响评估与建议）。

**变异记录（M1–M5）**：M1 D-06（api test，4 红）→ M2 D-14（api test，2 红）→
M3 D-07（api test，2 红）→ M4 D-05（rotate test，1 红）→ M5 D-11（rotate test，
keep 两项 + 既有场景连带红）；每次还原后重编并全绿，最终 `ctest -R log` 6/6 通过。

## 9. public API 100% 覆盖矩阵

### 9.1 口径与统计

- 扫描：`scripts/scan_public_api.py` 的 `public:` 区段解析（复用其 `public_methods()` 正则），
  范围限定 `include/go2cpp/logging/{log,rotate,redact}.hpp`；
- 归并：**class::method 去重**（同一方法的多个重载/默认参数只占一行；构造函数按类名单独成行）；
- 剔除 3 条扫描器误报：`LogStreamBuf::AppendSlow`、`LogStream::PutSigned`、`LogStream::PutUnsigned`
  ——它们是 public 方法体内的调用，声明在随后的 `private:` 区段（扫描器按行状态判断，无法回看）；
- 另修正 1 处嵌套类归属：`Item` 内部类结束后，`LogFormatter::AddFormat/Formats/...` 仍被记在
  `Item` 名下（状态机不跟踪嵌套深度），矩阵中已归回 `LogFormatter`。

| 口径 | 数值 |
|---|---:|
| public 方法条目（§4.1 扫描器原始口径） | 145 |
| 去重方法名 | 101 |
| **class::method 矩阵行（本表）** | **114** |
| 补测前 tests/logging 直接调用覆盖 | 75 / 114 = **65.8%** |
| **补测后覆盖** | **114 / 114 = 100.0%** |
| 缺失项 | **0** |

### 9.2 补测内容与验证

新增 `tests/logging/test_logging_api.cpp`（526 行，**纯 ASCII**，独立 `main`），
按「独立 main → 独立 target」注册为 `go2cpp_log_api_test`
（`cmake/Go2CppOpsLogConfig.cmake:44-56`，链接 `go2cpp_log` + `go2cpp_compress` + `go2cpp_hash`）。
共 **111 个 CHECK**，覆盖 39 个补测前缺失入口 + 原有入口的直接调用：

| 分组 | 覆盖的缺失 API（补测前 39 项） |
|---|---|
| Filter/Formatter | `LogFilter::Accept`、`MinimumLevelFilter::{ctor,Accept}`、`Item::{FormatTo,FormatToRaw}`、`LogFormatter::Formats`、`PatternFormatter::{ctor,FormatTo}` |
| Sink | `FileSink::FileSink`、`RotatingFileSink::RotatingFileSink`、`CallbackSink::CallbackSink` |
| Worker/Logger | `LogItemWorker::{ctor,Submit,SetFilter,SetMinimumLevel,SetFormatter,SetSink,Sink}`、`Logger::{ctor,ShouldLog,RemoveWorker,AddDefaultWorker,ClearWorkers,propagate}` |
| Manager | `LoggerManager::{Root,Configure,ConfigureLogger,Remove,List}` |
| Stream/Line | `LogStreamBuf::{ctor,Append}`、`LogStream::LogStream`、`LogLine::LogLine` |
| rotate | `FileWriter::FileWriter`、`RotatingLogFile::{ctor,Sync,RotateNow,closed,options,compressed_files,current_file_bytes,last_error}`、`RotatingLogSink::RotatingLogSink` |
| redact | `Redactable::{ctor,kind}`、`RedactedField::{ctor,field,value}` |

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake --build .build-t3-logging --target go2cpp_log_api_test -j8
ctest --test-dir .build-t3-logging -R go2cpp_log_api_test --output-on-failure
# 275: go2cpp_log_api_test ... Passed 0.01 sec
```

**测试钉住的两个现状**（缺陷已在 §8 记录，src 只读未修）：
`Redactable{}` 的 `redacted()` 为空（`D-06`）；`RotateNow()` 对空文件返回 true（`D-15`）。
矩阵状态列因此全部 ✅，但这两行是「有证据 + 记录缺陷」，不是「行为正确」。

### 9.3 逐 API 矩阵

证据列为 `tests/logging/*.cpp:行`（首个直接调用/覆写点；构造亦可用 `Class value(...)` 或
`make_shared<Class>(...)` 形式）。✅ = 有直接调用证据。

| # | API（class::method） | 声明 file:line | tests/logging 证据 | 状态 |
|---:|---|---|---|---|
| 1 | `LogFilter::Accept` | `log.hpp:150` | test_logging_api.cpp:117 | ✅ |
| 2 | `MinimumLevelFilter::MinimumLevelFilter` | `log.hpp:166` | test_logging_api.cpp:113, test_logging_a2.cpp:313 | ✅ |
| 3 | `MinimumLevelFilter::Accept` | `log.hpp:168` | test_logging_api.cpp:117 | ✅ |
| 4 | `MinimumLevelFilter::SetLevel` | `log.hpp:170` | test_logging_api.cpp:121, test_logging_a2.cpp:294 | ✅ |
| 5 | `MinimumLevelFilter::level` | `log.hpp:172` | test_logging_api.cpp:120, test_log_config.cpp:191 | ✅ |
| 6 | `Item::Format` | `log.hpp:224` | test_logging_api.cpp:81, test_log_buffer.cpp:128 | ✅ |
| 7 | `Item::format` | `log.hpp:226` | test_log_config.cpp:101 | ✅ |
| 8 | `Item::FormatTo` | `log.hpp:252` | test_logging_api.cpp:127 | ✅ |
| 9 | `Item::FormatToRaw` | `log.hpp:280` | test_logging_api.cpp:89 | ✅ |
| 10 | `LogFormatter::AddFormat` | `log.hpp:301` | test_log_config.cpp:106 | ✅ |
| 11 | `LogFormatter::RemoveFormat` | `log.hpp:314` | test_log_config.cpp:121 | ✅ |
| 12 | `LogFormatter::HasFormat` | `log.hpp:317` | test_log_config.cpp:105 | ✅ |
| 13 | `LogFormatter::Formats` | `log.hpp:320` | test_logging_api.cpp:141 | ✅ |
| 14 | `LogFormatter::addFormat` | `log.hpp:340` | test_log_config.cpp:112 | ✅ |
| 15 | `PatternFormatter::PatternFormatter` | `log.hpp:388` | test_logging_api.cpp:140, test_logging_a2.cpp:287 | ✅ |
| 16 | `PatternFormatter::Format` | `log.hpp:392` | test_logging_api.cpp:81, test_log_buffer.cpp:128 | ✅ |
| 17 | `PatternFormatter::FormatTo` | `log.hpp:394` | test_logging_api.cpp:127 | ✅ |
| 18 | `PatternFormatter::pattern` | `log.hpp:396` | test_logging_api.cpp:149, test_log_buffer.cpp:385 | ✅ |
| 19 | `PatternFormatter::HasError` | `log.hpp:401` | test_logging_api.cpp:150, test_log_config.cpp:117 | ✅ |
| 20 | `LogSink::Write` | `log.hpp:433` | test_logging_api.cpp:165, test_log_buffer.cpp:50 | ✅ |
| 21 | `LogSink::WriteRaw` | `log.hpp:443` | test_logging_api.cpp:450, test_log_buffer.cpp:57 | ✅ |
| 22 | `LogSink::Flush` | `log.hpp:445` | test_logging_api.cpp:166, test_logging_a2.cpp:322 | ✅ |
| 23 | `LogSink::Reopen` | `log.hpp:447` | test_logging_api.cpp:167, test_logging_a2.cpp:834 | ✅ |
| 24 | `FileSink::FileSink` | `log.hpp:582` | test_logging_api.cpp:163, test_logging_a2.cpp:346 | ✅ |
| 25 | `FileSink::Write` | `log.hpp:584` | test_logging_api.cpp:165, test_log_buffer.cpp:50 | ✅ |
| 26 | `FileSink::Flush` | `log.hpp:586` | test_logging_api.cpp:166, test_logging_a2.cpp:322 | ✅ |
| 27 | `FileSink::Reopen` | `log.hpp:588` | test_logging_api.cpp:167, test_logging_a2.cpp:834 | ✅ |
| 28 | `FileSink::path` | `log.hpp:590` | test_logging_api.cpp:164, test_logging_a2.cpp:1173 | ✅ |
| 29 | `RotatingFileSink::RotatingFileSink` | `log.hpp:625` | test_logging_api.cpp:173, test_logging_a2.cpp:693 | ✅ |
| 30 | `RotatingFileSink::Write` | `log.hpp:628` | test_logging_api.cpp:165, test_log_buffer.cpp:50 | ✅ |
| 31 | `StdoutSink::Write` | `log.hpp:652` | test_logging_api.cpp:165, test_log_buffer.cpp:50 | ✅ |
| 32 | `StderrSink::Write` | `log.hpp:671` | test_logging_api.cpp:165, test_log_buffer.cpp:50 | ✅ |
| 33 | `MemorySink::Write` | `log.hpp:691` | test_logging_api.cpp:165, test_log_buffer.cpp:50 | ✅ |
| 34 | `MemorySink::Snapshot` | `log.hpp:693` | test_logging_api.cpp:193, test_logging_a2.cpp:324 | ✅ |
| 35 | `MemorySink::Clear` | `log.hpp:695` | test_logging_api.cpp:274, test_log_buffer.cpp:76 | ✅ |
| 36 | `CallbackSink::CallbackSink` | `log.hpp:718` | test_logging_api.cpp:227, test_logging_a2.cpp:395 | ✅ |
| 37 | `CallbackSink::Write` | `log.hpp:720` | test_logging_api.cpp:165, test_log_buffer.cpp:50 | ✅ |
| 38 | `LogItemWorker::LogItemWorker` | `log.hpp:747` | test_logging_api.cpp:187, test_logging_a2.cpp:286 | ✅ |
| 39 | `LogItemWorker::Submit` | `log.hpp:753` | test_logging_api.cpp:192 | ✅ |
| 40 | `LogItemWorker::ReentrantDropCount` | `log.hpp:759` | test_logging_api.cpp:222, test_log_buffer.cpp:311 | ✅ |
| 41 | `LogItemWorker::ResetReentrantDropCount` | `log.hpp:764` | test_logging_api.cpp:221, test_log_buffer.cpp:290 | ✅ |
| 42 | `LogItemWorker::SetFilter` | `log.hpp:766` | test_logging_api.cpp:196 | ✅ |
| 43 | `LogItemWorker::SetMinimumLevel` | `log.hpp:768` | test_logging_api.cpp:203 | ✅ |
| 44 | `LogItemWorker::SetFormatter` | `log.hpp:770` | test_logging_api.cpp:207 | ✅ |
| 45 | `LogItemWorker::SetSink` | `log.hpp:772` | test_logging_api.cpp:214 | ✅ |
| 46 | `LogItemWorker::Flush` | `log.hpp:774` | test_logging_api.cpp:166, test_logging_a2.cpp:322 | ✅ |
| 47 | `LogItemWorker::Sink` | `log.hpp:776` | test_logging_api.cpp:194 | ✅ |
| 48 | `Logger::Logger` | `log.hpp:823` | test_logging_api.cpp:249, test_logging_a2.cpp:276 | ✅ |
| 49 | `Logger::name` | `log.hpp:826` | test_logging_api.cpp:250, test_logging_a2.cpp:279 | ✅ |
| 50 | `Logger::SetLevel` | `log.hpp:828` | test_logging_api.cpp:121, test_logging_a2.cpp:294 | ✅ |
| 51 | `Logger::level` | `log.hpp:830` | test_logging_api.cpp:120, test_log_config.cpp:191 | ✅ |
| 52 | `Logger::ShouldLog` | `log.hpp:832` | test_logging_api.cpp:253 | ✅ |
| 53 | `Logger::AddWorker` | `log.hpp:834` | test_logging_api.cpp:263, test_log_buffer.cpp:296 | ✅ |
| 54 | `Logger::RemoveWorker` | `log.hpp:839` | test_logging_api.cpp:273 | ✅ |
| 55 | `Logger::AddDefaultWorker` | `log.hpp:841` | test_logging_api.cpp:262 | ✅ |
| 56 | `Logger::ConfigureDefaults` | `log.hpp:843` | test_logging_api.cpp:283, test_logging_a2.cpp:295 | ✅ |
| 57 | `Logger::ClearWorkers` | `log.hpp:845` | test_logging_api.cpp:278 | ✅ |
| 58 | `Logger::SetParent` | `log.hpp:847` | test_logging_api.cpp:291, test_log_config.cpp:86 | ✅ |
| 59 | `Logger::SetPropagate` | `log.hpp:849` | test_logging_api.cpp:284, test_log_config.cpp:87 | ✅ |
| 60 | `Logger::propagate` | `log.hpp:851` | test_logging_api.cpp:285 | ✅ |
| 61 | `Logger::Flush` | `log.hpp:853` | test_logging_api.cpp:166, test_logging_a2.cpp:322 | ✅ |
| 62 | `LoggerManager::Instance` | `log.hpp:895` | test_logging_api.cpp:299, test_log_config.cpp:171 | ✅ |
| 63 | `LoggerManager::Root` | `log.hpp:899` | test_logging_api.cpp:302 | ✅ |
| 64 | `LoggerManager::Configure` | `log.hpp:901` | test_logging_api.cpp:300 | ✅ |
| 65 | `LoggerManager::ConfigureLogger` | `log.hpp:904` | test_logging_api.cpp:313 | ✅ |
| 66 | `LoggerManager::Remove` | `log.hpp:907` | test_logging_api.cpp:328 | ✅ |
| 67 | `LoggerManager::List` | `log.hpp:909` | test_logging_api.cpp:321 | ✅ |
| 68 | `LoggerManager::Flush` | `log.hpp:911` | test_logging_api.cpp:166, test_logging_a2.cpp:322 | ✅ |
| 69 | `LogStreamBuf::LogStreamBuf` | `log.hpp:952` | test_logging_api.cpp:350 | ✅ |
| 70 | `LogStreamBuf::data` | `log.hpp:959` | test_logging_api.cpp:230, test_log_buffer.cpp:53 | ✅ |
| 71 | `LogStreamBuf::size` | `log.hpp:961` | test_logging_api.cpp:193, test_logging_a2.cpp:164 | ✅ |
| 72 | `LogStreamBuf::Append` | `log.hpp:969` | test_logging_api.cpp:352 | ✅ |
| 73 | `LogStreamBuf::Push` | `log.hpp:978` | test_logging_api.cpp:353 | ✅ |
| 74 | `LogStream::LogStream` | `log.hpp:1023` | test_logging_api.cpp:361 | ✅ |
| 75 | `LogLine::LogLine` | `log.hpp:1140` | test_logging_api.cpp:389 | ✅ |
| 76 | `LogLine::stream` | `log.hpp:1149` | test_logging_api.cpp:82, test_log_config.cpp:102 | ✅ |
| 77 | `FileWriter::FileWriter` | `rotate.hpp:169` | test_logging_api.cpp:458 | ✅ |
| 78 | `RotatingLogFile::RotatingLogFile` | `rotate.hpp:239` | test_logging_api.cpp:421, test_log_rotate.cpp:281 | ✅ |
| 79 | `RotatingLogFile::Write` | `rotate.hpp:264` | test_logging_api.cpp:165, test_log_buffer.cpp:50 | ✅ |
| 80 | `RotatingLogFile::Flush` | `rotate.hpp:270` | test_logging_api.cpp:166, test_logging_a2.cpp:322 | ✅ |
| 81 | `RotatingLogFile::Sync` | `rotate.hpp:276` | test_logging_api.cpp:428 | ✅ |
| 82 | `RotatingLogFile::Reopen` | `rotate.hpp:284` | test_logging_api.cpp:167, test_logging_a2.cpp:834 | ✅ |
| 83 | `RotatingLogFile::RotateNow` | `rotate.hpp:291` | test_logging_api.cpp:434 | ✅ |
| 84 | `RotatingLogFile::Close` | `rotate.hpp:297` | test_logging_api.cpp:436, test_log_rotate.cpp:288 | ✅ |
| 85 | `RotatingLogFile::closed` | `rotate.hpp:300` | test_logging_api.cpp:424 | ✅ |
| 86 | `RotatingLogFile::path` | `rotate.hpp:303` | test_logging_api.cpp:164, test_logging_a2.cpp:1173 | ✅ |
| 87 | `RotatingLogFile::options` | `rotate.hpp:305` | test_logging_api.cpp:423 | ✅ |
| 88 | `RotatingLogFile::rotations` | `rotate.hpp:308` | test_logging_api.cpp:435, test_log_rotate.cpp:292 | ✅ |
| 89 | `RotatingLogFile::compressed_files` | `rotate.hpp:312` | test_logging_api.cpp:431 | ✅ |
| 90 | `RotatingLogFile::pruned_files` | `rotate.hpp:316` | test_log_rotate.cpp:294 | ✅ |
| 91 | `RotatingLogFile::compress_errors` | `rotate.hpp:320` | test_log_rotate.cpp:293 | ✅ |
| 92 | `RotatingLogFile::flush_errors` | `rotate.hpp:324` | test_logging_api.cpp:433, test_log_rotate.cpp:546 | ✅ |
| 93 | `RotatingLogFile::dropped_bytes` | `rotate.hpp:328` | test_logging_api.cpp:432, test_log_rotate.cpp:290 | ✅ |
| 94 | `RotatingLogFile::accepted_bytes` | `rotate.hpp:332` | test_logging_api.cpp:430, test_log_rotate.cpp:619 | ✅ |
| 95 | `RotatingLogFile::current_file_bytes` | `rotate.hpp:336` | test_logging_api.cpp:429 | ✅ |
| 96 | `RotatingLogFile::pending_bytes` | `rotate.hpp:338` | test_logging_api.cpp:427, test_log_rotate.cpp:545 | ✅ |
| 97 | `RotatingLogFile::last_error` | `rotate.hpp:340` | test_logging_api.cpp:425 | ✅ |
| 98 | `RotatingLogFile::unflushed_bytes` | `rotate.hpp:342` | test_logging_api.cpp:439, test_log_rotate.cpp:291 | ✅ |
| 99 | `RotatingLogSink::RotatingLogSink` | `rotate.hpp:454` | test_logging_api.cpp:445, test_log_rotate.cpp:417 | ✅ |
| 100 | `RotatingLogSink::Write` | `rotate.hpp:458` | test_logging_api.cpp:165, test_log_buffer.cpp:50 | ✅ |
| 101 | `RotatingLogSink::WriteRaw` | `rotate.hpp:468` | test_logging_api.cpp:450, test_log_buffer.cpp:57 | ✅ |
| 102 | `RotatingLogSink::Flush` | `rotate.hpp:478` | test_logging_api.cpp:166, test_logging_a2.cpp:322 | ✅ |
| 103 | `RotatingLogSink::Reopen` | `rotate.hpp:481` | test_logging_api.cpp:167, test_logging_a2.cpp:834 | ✅ |
| 104 | `RotatingLogSink::file` | `rotate.hpp:484` | test_logging_api.cpp:421, test_logging_a2.cpp:345 | ✅ |
| 105 | `RotatingLogSink::sink_errors` | `rotate.hpp:488` | test_logging_api.cpp:452, test_log_rotate.cpp:433 | ✅ |
| 106 | `Redactable::Redactable` | `redact.hpp:122` | test_logging_api.cpp:472, test_log_redact.cpp:175 | ✅ |
| 107 | `Redactable::secret` | `redact.hpp:142` | test_logging_api.cpp:474, test_log_redact.cpp:179 | ✅ |
| 108 | `Redactable::redacted` | `redact.hpp:144` | test_logging_api.cpp:479, test_log_redact.cpp:111 | ✅ |
| 109 | `Redactable::kind` | `redact.hpp:146` | test_logging_api.cpp:475 | ✅ |
| 110 | `Redactable::empty` | `redact.hpp:148` | test_logging_api.cpp:142, test_logging_a2.cpp:155 | ✅ |
| 111 | `RedactedField::RedactedField` | `redact.hpp:179` | test_logging_api.cpp:487 | ✅ |
| 112 | `RedactedField::field` | `redact.hpp:183` | test_logging_api.cpp:487 | ✅ |
| 113 | `RedactedField::value` | `redact.hpp:185` | test_logging_api.cpp:489 | ✅ |
| 114 | `RedactedField::ToString` | `redact.hpp:188` | test_logging_api.cpp:490, test_log_redact.cpp:124 | ✅ |

### 9.4 覆盖判定说明与残余风险

1. **判定是「文本级直接调用」**：脚本按 `API名(` / `API名<` / 构造声明匹配源码行，再人工抽查；
   它证明"该入口在 tests/logging 被真正调用/覆写"，不证明边界值全覆盖（边界见 §5 与各测试头注释）。
2. **虚函数以覆写为证据**：`LogFormatter::Item::Format`、`LogSink::Write` 等由派生类覆写，
   矩阵证据指向覆写点，属直接使用。
3. **补测只做"最小可调用 + 可断言行为"**：不做性能/并发（已有 `test_log_buffer` /
   `test_log_rotate` / `test_logging_a2` 覆盖），避免重复与超时。
4. **未覆盖的运行时形态**：`LoggerManager` 单例的进程级并发 `Configure`（需要独立进程编排）、
   跨进程 rename 竞态（`D-01`，需要 fork + 同一路径，未在单测中复现——列为后续 L4 并发用例）。

## 10. 安全审计（6 项）

逐项按模板要求检查；结论分「无问题 / 已记录 / 需修」。`需修` 均已在 §8 有对应编号。

| # | 检查项 | 位置（file:line） | 检查点 | 结论 | 证据/理由 |
|---|---|---|---|---|---|
| 1 | **整数溢出/无符号回绕** | `rotate.hpp:698-702`（`m_bytes + m_pending.size() + incoming`）、`rotate.hpp:732`（`m_pending.size()+incoming`）、`log.cpp:814`（`m_bytes + formatted.size()`） | 大小比较处的 `size_t` 加法是否可回绕 | **无问题（实际不可达）** | `incoming = string_view::size()`，来源是进程内已分配字符串，长度 ≤ 可用地址空间；要使 `a+b` 回绕需单条记录接近 `SIZE_MAX`，在此之前分配已失败。仍建议改成 `incoming > max - already` 形式（防御性，零成本） |
| 1b | 整数溢出（扩容） | `log.cpp:49`（`while (next < used + needed)`） | `used + needed` 回绕后 `Grow` 返回超大 `next` 或死循环 | **需修（P3）** | 与 D-08 同源：加 `needed > SIZE_MAX - used` 判定即可；当前仅超长恶意消息可触发 |
| 2 | **数组/缓冲区越界** | `log.cpp:73-103`（`CopyRaw`/`FormatUnsignedRaw`/`FormatSignedRaw` 均先判 `size > capacity`）；`log.cpp:184-201`（`AppendTimeRaw` 判 `length+4 > capacity`）；`log.cpp:698-722`（512 B scratch + 每项 `capacity = sizeof - used`）；`log.cpp:319/334/350`（`strftime` 128 B 栈缓冲并检查返回值） | 所有裸缓冲区写入是否有容量检查 | **无问题** | 内置 Item 的 `FormatToRaw` 全部先检查容量再写；`PatternFormatter` 任一项失败即整行回退慢路径（不拼接半行）。`DateItem` 的 `strftime` 返回 0 时输出空而非越界 |
| 2b | 越界（截断而非溢出） | `log.cpp:63-68` | `Grow` 失败后 `memcpy` 是否仍执行 | **无问题（但静默丢数据）** | 失败路径直接 `return`，不会越界；数据丢失问题记为 D-08 |
| 3 | **生命周期（悬垂/UAF/双释放）** | `rotate.hpp:825-841`（`StopCompressor` 从压缩线程调用时 `detach`）；`log.hpp:713-724`（`CallbackSink` 保存 `std::function`，可捕获外部 `this`）；`log.cpp:1047-1049` + `log.hpp:877`（旧 worker 版本永不释放）；`rotate.hpp:1006-1008`（`Close` 等压缩线程） | 线程/回调/共享指针的生命周期 | **已记录（1 项需修）** | ① `RotatingLogFile` 析构 `Close()` 会 join 压缩线程，正常路径无 UAF；但**从压缩线程内部 Close 会 detach**，对象随后析构则分离线程仍可访问 `this`（`rotate.hpp:833-840`）——P3 边界，建议改为 `std::terminate` 前 `stop_token` 检查而非 detach。② `CallbackSink` 的回调捕获由调用方保证（头文件已注明），属 API 契约。③ 旧 worker 版本只增不减是**故意**（无锁读者），代价是 D-04 的 fd 泄漏，已记录 |
| 4 | **未定义行为** | `log.cpp:46-68`（`memcpy` 源/目标）；`log.hpp:969-976`（`Append` 公开，允许 `source` 指向自身缓冲）；`log.cpp:112-117`（`to_chars` 不检查 `ec`，但 24 B ≥ 20 位 + 符号）；`log.cpp:1277-1284`（析构 `try/catch(...)`） | memcpy 重叠、有符号溢出、未初始化读、异常穿越 `noexcept` | **无问题（1 条 API 注意项）** | ① 内部 `memcpy` 源均为外部字符串或旧堆块，与目标不重叠；但 **`LogStreamBuf::Append` 是 public**，调用方若传自身区间会 `memcpy` 重叠（UB）——建议文档标注"source 不得指向本缓冲"。② `PutSigned/PutUnsigned` 的 `to_chars` 结果未检查 `ec`：24 B 对 `int64`/`uint64` 十进制/八进制/十六进制都足够（最大 64 位二进制 64 字符仅在 `base=2`，而 `m_base` 只能被 `hex/oct/dec` 设为 16/8/10，不可达）。③ `LogLine::~LogLine` 标 `noexcept` 且内部 `catch(...)`，无 `std::terminate` 路径 |
| 5 | **输入验证（长度/深度/嵌套上限）** | `log.cpp:1174-1193`（logger 名无上限）；`log.cpp:1211-1228`（`directory/file/pattern` 直接使用）；`log.cpp:491`（`ParsePattern` 对模式长度无上限）；`rotate.hpp:133-153`（`RotationOptions` 无校验：`write_buffer_bytes=0` 等价每条刷、`max_pending_bytes=0` 拒收一切、`compression_level` 非法→`compress_errors`） | 外部可控输入是否设上限 | **需修（P2）** | ① logger 名若来自请求 → `m_loggers`/fd 无界（D-17）。② 日志目录/文件名来自配置，未做路径规范化（`../` 可写出工作目录），属"配置可信"假设，建议文档写明。③ 格式模式长度无上限，仅影响首次解析内存。④ `RotationOptions` 的 0 值语义分散在代码里，建议构造时 `clamp` 并文档化（`write_buffer_bytes=0` 当前是"每条 flush"，不是"关闭缓冲"） |
| 6 | **错误处理（吞错/断言/资源泄漏）** | `log.cpp:741-752`（FileSink 丢弃）；`rotate.hpp:658-660`（fsync 忽略）；`rotate.hpp:996-1005`（fclose 忽略）；`rotate.hpp:458-475`（`RotatingLogSink` `catch(...)` 只加 `sink_errors`）；`log.cpp:902-904`（空回调静默 no-op）；`log.cpp:1277-1284`（`LogLine` 吞一切） | 失败是否可观测、是否吞错 | **已记录（多项需修）** | 日志系统的"绝不向业务抛异常"是正确设计（`LogLine`/`RotatingLogSink` 的 catch 均如此），问题在**可观测性**：`FileSink` 无任何错误计数（D-13）、`fsync`/`fclose` 失败不可见（D-09/D-10）、`RotatingLogFile::Write` 返回 0 时调用方常忽略。建议统一"错误计数 + `last_error()`"契约，并在 `LoggerManager::Flush()` 汇总返回失败数 |

**安全结论**：未发现**可直接远程利用**的内存破坏（越界/UB 路径均有边界检查或不可达）；
真实风险集中在**可用性与数据完整性**：跨进程归档覆盖（D-01）、多 Sink 行交错（D-02）、
轮转失败后静默丢日志（D-03）、保留策略误删（D-05/D-11）、压缩临时文件符号链接（D-12）。
其中 D-01/D-12 在"日志目录可被低权限进程写"的部署下可升级为**本地数据破坏**，建议优先修。

## 11. 九阶段重滚（2026-11-29 @ `966fc43` + `379dea7`）

> 本轮执行 ①调研 ②差距 ③二次滚动 ④开发 ⑤三件套①；①–③ 落盘在
> `docs/research/logging-industry.md`、`logging-gap.md`、`logging-roll2.md`。
> 环境：WSL2 12 vCPU、g++ 13.3、`-O2`、`taskset -c 11`、loadavg **5.40**、n=5、1e6 条；
> glog 轮为 `-c 2`、loadavg 8.75（跨轮对照，已在表内标注）。HEAD 见每段。

### 11.1 架构自检 4 项

| # | 项 | 结论 | 证据（file:line） |
|---|---|---|---|
| ① | 分层图 + 依赖方向 | **五层单向**：宏/`LogLine` → `Logger` → `LogItemWorker` 快照 → `Filter`/`Formatter`/`Sink` → OS；`log.hpp` 不依赖 config/compress（`rotate.hpp` 单独头、消费方自链 `go2cpp_compress`） | `log.hpp:848`、`log.hpp:430`、`log.hpp:385`、`cmake/Go2CppModules.cmake:271` |
| ② | 所有权 / 生命周期 | Worker 快照 publish-retain：读者无锁取裸指针，旧版本永不释放（故意）；`FileSink` 按规范化路径共享 fd + 进程级锁（D-02/D-04）；`AsyncSink` 独占 inner + 线程，析构 drain 后 join | `log.cpp:1095-1110`、`log.cpp:1249-1266`、`log.cpp:1623-1636` |
| ③ | 热路径拷贝次数 | **3 跳**：`LogLine` 组装 `message`（1 次堆串）→ `FormatTo` 一次 `assign`（1 次 memcpy）→ `write(2)` 内核拷贝（1 次，不可省）；`Submit` 用线程局部 `std::string` 复用，格式化零分配 | `log.cpp:703-727`、`log.cpp:1075-1088` |
| ④ | 扩展点 | 新增 Sink **0 行库代码**（7 个内置派生）；格式项 `AddFormat` **1 次调用**；异步能力 = `AsyncSink` 包一层；**SinkRegistry 仍缺**（按名从配置建 Sink，backlog） | `log.hpp:301-350`、`log.hpp:430-468`、`log.hpp:591` |

### 11.2 AsyncSink 状态机（本轮新增）

`空 → 累积中（<batch_bytes）→ 就绪（阈值/定时/Flush）→ 写出中 → 空`；容量满时
`kBlock`（`m_space_cv` 反压）或 `kDropNewest`（`dropped_++`）。不变量：持 `m_mutex`
不做 IO；底层调用统一在 `m_io_mutex` 内、锁外；`Flush` 是屏障（返回即已落盘）；
析构 drain 后 join；批量写只保留最后一条的 `level`/`timestamp_ms`（同 `BufferedSink` 限制）。
实现：`log.hpp:591-690`、`log.cpp:1598-1810`；测试：`tests/logging/test_logging_async.cpp`（9 场景 25 checks）。

### 11.3 objdump 指令数（`/tmp/bench_log2`，`-O2`，`--no-show-raw-insn`）

| 函数 | 体积（`nm -S`） | 指令数 | 含义 |
|---|---:|---:|---|
| `PatternFormatter::FormatTo` | 306 B | **93** | 逐 Item 写 512 B 栈缓冲 + 一次 assign |
| `LogItemWorker::Submit` | 362 B | **367** | 重入守卫/快照/过滤/虚调用 FormatTo+Sink |
| `FileSink::Write` | 880 B | **231** | 锁 + 限频重开 + `write` + Warn 刷盘 |
| `AsyncSink::Write` | 629 B | —（本轮新增，未单列） | 容量检查 + append + 阈值封批 + notify |

复跑：`objdump -d --demangle --no-show-raw-insn /tmp/bench_log2 | sed -n '/<go2cpp::log::PatternFormatter::FormatTo/,/^$/p' | grep -cE '^ +[0-9a-f]+:'`。

### 11.4 cachegrind（1e6 条，`--cache-sim=yes`）

| 实现 | Ir/行 | D1 miss/行 | LL miss/行 | D refs |
|---|---:|---:|---:|---:|
| go2cpp `Submit`（计数 Sink） | **284.6** | 0.022 | 0.015 | 129.95 M |
| spdlog 1.12（`%v` + 计数 Sink） | 202.6 | 0.022 | 0.015 | 107.94 M |
| glog 0.6（1e5 条，LOG(INFO)+文件） | 12,171 | 6.49 | 0.157 | 513.25 M（1e5） |

结论：三者 D1/LL 缺失率都 <0.02%（纯内存/缓冲路径），go2cpp 指令数高于 spdlog但
**墙钟更快**（12.4 vs 22.9 ns），说明瓶颈在 spdlog 的 fmt 解析/分配而非指令条数。

### 11.5 L1–L6

| 层 | 要求 | 结果 | 证据 |
|---|---|---|---|
| L1 | API 覆盖 | ✅ 114 条既有 API 100%（§9）；新增 `AsyncSink` 9/10（`config()` 未测） | `tests/logging/test_logging_async.cpp` |
| L2 | ≥1e6 | ✅ 1e6 条 `Submit`（bench）+ 变异后 25 checks | `/tmp/bench_log2`、`test_logging_async` |
| L3 | ≥10 万固定种子 | ✅ `kDefaultSeed` 10 万（既有） | `test_logging_a2.cpp:99` |
| L4 | ≥3 真实场景 | ✅ 文件轮转 8 场景、混合并发、慢 Sink 异步 | `test_log_rotate.cpp`、`test_logging_a2.cpp`、`test_logging_async.cpp` |
| L5 | 混合（多线程+慢 Sink+磁盘满） | 🟡 多线程 8×2 万（559,020 条/s）+ 100 µs 慢 Sink+reopen 19 次；**2 ms 慢 Sink：异步生产 43.5 ns/条 vs 同步 8,338 ns/条（192×）**；**磁盘满未做**（`/dev/full` 注入缺 FileSink 路径） | `test_logging_a2.cpp`、`bench_logging_vs`、本节 11.7 |
| L6 | 变异红→绿 | ✅ 删 `++m_dropped`×2 → **failures=2**（`dropped()>0`、`delivered+dropped==attempted`）→ 还原 → **checks=25 failures=0** | `/tmp/mut.out` |

### 11.6 18 类优化对照（前 5 类给物理下限）

| # | 类别 | 工业界 | 我们 | 结论/下限 |
|---|---|---|---|---|
| 1 | 构造期解析 | spdlog `compile_pattern_` | ✅ `PatternFormatter` 构造即 `ParsePattern` | 每行 0 次解析（下限 0） |
| 2 | 预分配/复用 | spdlog `memory_buf_t` | ✅ 160 B reserve + 512 B 栈缓冲 + 线程局部串 | 每行 0 次分配 |
| 3 | 零拷贝/一次成型 | glog 直接 `fwrite` | 🟡 一次 `assign`（110 B memcpy） | 拷贝下限 ≈110 B/30 GB/s ≈ **3.7 ns** |
| 4 | 批量/syscall | AsyncSink 对照物 | ✅ `BufferedSink` 同步批 + 本轮 `AsyncSink` 异步批 | 每批 1 次 `write`，摊薄后 syscall 下限 ≈100–150 ns/批 |
| 5 | 虚调用/内联 | spdlog 模板 flag | 🟡 `LogFormatter`/`LogSink` 各 1 次间接调用 | 间接调用下限 ≈2–4 ns |
| 6 | 查表 | spdlog level 表 | ✅ `MinimumLevelFilter` 常量比较 + 级别串查表 | — |
| 7 | SIMD/SWAR | fmt Dragonbox | ✅ 数字转字符 SWAR（`log.cpp:73-103`） | — |
| 8 | 分支消除 | — | 🟡 `raw_ok` 失败回退分支 | 未标 `[[unlikely]]` |
| 9 | 缓存行 | — | ✅ 快照单原子指针（8 B） | — |
| 10 | 分配消除 | — | ✅ 线程局部 `std::string` 常驻 | — |
| 11 | 时间格式化 | glog `strftime` | 🟡 `{time}` 仍每行 `strftime`（默认 pattern 含） | 若默认 pattern 换缓存秒可省 ~30 ns |
| 12 | 锁粒度 | glog 全局锁 | ✅ 每 Sink 锁 + 路径锁；锁内不刷盘 | — |
| 13 | 惰性刷盘 | spdlog `flush_on` | ✅ Info/Debug 不刷，Warn+ 刷 | — |
| 14 | 错误路径冷分离 | — | 🟡 `write_errors`/`last_error` 有，但未冷段 | — |
| 15 | 异步解耦 | spdlog `async_logger` | ✅ 本轮 `AsyncSink`（生产 43.5 ns vs 同步 8,338 ns） | — |
| 16 | 有界队列/背压 | spdlog `circular_q` | ✅ byte 配额 + `kBlock`/`kDropNewest` | — |
| 17 | 丢弃可观测 | spdlog overrun 计数 | ✅ `dropped()`/`batches()`/`flushes()` | — |
| 18 | 跨平台 | — | ✅ POSIX/Windows 双实现（`logging.md:510`） | — |

**前 5 类物理下限合计**：3.7（拷贝）+ 2–4（虚调用）+ 0（解析/分配）+ ≈100–150（若落盘 syscall）
→ **纯管线（计数 Sink）下限 ≈6–8 ns/条**；实测 **12.44 ns/条 = 下限的 1.6–2.1×**，
差额主要是 `Submit` 的 367 条指令里重入守卫/快照/容量判断等安全逻辑。

### 11.7 ≥2 工业库 × 5 维（1e6 条，n=5）

| 维度 | go2cpp | spdlog 1.12 | glog 0.6 | 比值（go/库） | ≤1.1× |
|---|---:|---:|---:|---:|---:|
| ① 吞吐 ns/条（5 轮中位） | **12.442**（12.18–12.87，CV **2.08%**） | 22.903（22.66–23.55，CV 1.39%） | 3,379.8（3,242–3,586，CV 4.04%） | **0.543× / 0.0037×** | ✅ / ✅ |
| ② CPU ns/条 | 13.03 | 23.97 | 3,686.8 | 0.544× / 0.0035× | ✅ / ✅ |
| ③ 峰值 RSS KiB | 4,324–4,456 | 4,224–4,352 | 4,480–4,584 | 1.02× / 0.97× | ✅ |
| ④ 正确性（行/字节） | 1,000,000 / 24,000,000 | 1,000,000 / 25,000,000 | 1,000,000 / 23,000,000 | 行数一致，字节差因 pattern 换行 | ✅ |
| ⑤ 指令/行（cachegrind） | 284.6 | 202.6 | 12,171 | 1.40× / 0.023× | ✅（只作信息） |

口径：go2cpp/spdlog 同为「格式化 + 计数 Sink，无磁盘」；glog 只能用自身文件目的地
（`FLAGS_logtostderr=false`、默认 `logbufsecs`），含文件 IO，**不是同语义对照**，仅作数量级参考。
`≤1.1×` 结论：**对 spdlog 0.543×、对 glog 0.0037×，均达标**；代价是 go2cpp 指令数比 spdlog 多 40%。

### 11.8 结论与未做

- **已关闭**：①（本节 11.1 分层图）、③（拷贝计数）、⑤（objdump）、⑥（cachegrind）、
  ⑦ 前 5 类物理下限、⑬（变异改实现）、⑮（2 库 5 维 ≤1.1×）；②④⑧⑨⑩⑪⑭ 维持 ✅。
- **仍缺**：④ `SinkRegistry`（按名建 Sink）、⑦ 后 13 类物理下限、⑫ 磁盘满（`/dev/full`）、
  glog 同核同窗口复测；按 0.5 粒度 **6.5 → 1.5 项**。
- **未做理由**：SinkRegistry 与 `LoggerManager` 配置面耦合、磁盘满需 FileSink 注入路径，
  均超出本轮 60 min；已写进 `logging-roll2.md` §1 backlog。


## B 组正确性收尾复核（2026-11-30）

- **P1×4（D-01～D-04）已由 `2016bcc` 修复**；P2 D-05/06/07/11/13、P3 D-14/15/16 已修（见 §8.1）。
- 剩余 D-08/09/10/12/17 均有明确不修理由（需 OOM/fsync/并发注入或文档 owner 落点）。
- 验证（本轮 Release）：`go2cpp_log_api_test` all checks passed、`go2cpp_log_rotate_test` PASS 6.59s。无新增缺陷。

