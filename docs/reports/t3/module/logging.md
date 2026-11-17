# logging 模块三阶段审查（大任务 3 · 重做版）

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
