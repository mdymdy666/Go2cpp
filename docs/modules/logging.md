# 模块文档：日志（logging）

> 适用基线：`HEAD 71b8286`（2026-11-17，`feat/isolated`；其后提交未触及本模块，行号在
> `329f3e9` 上有效），WSL 工作树 `/UserData/CodexWorkSpace/Go2cpp`。
> 源码：`include/go2cpp/logging/log.hpp`（1187 行）、`src/logging/log.cpp`（1470 行）、
> `include/go2cpp/logging/rotate.hpp`（1025 行）、`include/go2cpp/logging/redact.hpp`（261 行）；
> 公开入口别名 `go2cpp/log.hpp`（`go2cpp::Logger`/`LoggerManager`/`LogLevel`）。
> 引用约定：`log.hpp` 指 `include/go2cpp/logging/log.hpp`，`log.cpp` 指
> `src/logging/log.cpp`；行号只标**起始行**（代码增删后仍可 grep 定位）。
> 状态：**现行**。本次（2026-11-17 大任务 3 · T3）已按 `71b8286` 逐段核对行号与行为；
> 审查证据见 [`docs/reports/t3/module/logging.md`](../reports/t3/module/logging.md)。
> 历史快照在 `docs/history/logging.md`（`docs/logging.md` 已是 stub）。

## 1. 概述

日志模块是独立目标 `go2cpp_log`，只依赖 C++17 标准库，不绑定 spdlog/fmt。一次日志
按 **Filter → Formatter → Sink** 三段处理，`LogItemWorker` 把三段组装成一个可替换的
工作单元，`Logger` 持有多个 worker，`LoggerManager` 管进程级注册表与默认配置
（`log.hpp:8`）。

```
GO2CPP_LOG_INFO(logger) << ...
        │ LogLine（构造抓时间/线程/位置，析构提交）
        ▼
Logger::Log(record) ──► 逐个 LogItemWorker::Submit
                              │ 1) Filter::Accept（不过滤就不格式化）
                              │ 2) Formatter::Format
                              ▼ 3) Sink::Write
                        FileSink / StdoutSink / MemorySink / CallbackSink ...
```

默认行为（`log.hpp:921-928`、`log.cpp:1216-1225`）：级别 `Warn`、写
`log/go2cpp.log`、**不写 stdout**、格式
`{time} [{level}] {logger} ({file}:{line}) {message}\n`。`LoggerManager` 单例构造时
就按这组默认值建 root 的默认 worker（`log.cpp:1156-1158`），因此「零配置」也会创建
`log/` 目录与文件（`FileSink::Reopen` 的 `create_directories`，`log.cpp:767`）。

### 1.1 最小示例

```cpp
#include "go2cpp/log.hpp"

static auto g_log = GO2CPP_LOG_NAME("SchedulerModule");

void report() {
    GO2CPP_LOG_INFO(g_log) << "只有级别 >= info 且配置允许时才输出";
    GO2CPP_LOG_WARN(g_log) << "默认会写入 log/go2cpp.log";
}
```

要立刻看到 stdout 并提高详细度：

```cpp
go2cpp::LoggerManager::Instance().Configure(
    go2cpp::LogLevel::Debug, /*stdout_enabled=*/true,
    "log", "go2cpp.log");
```

## 2. 级别与记录

### 2.1 级别

`Level` 是 `uint8_t` 枚举，数值从详细到严重递增（`log.hpp:68`）：

| 级别 | 数值 | 文本 |
|---|---:|---|
| `Trace` | 0 | `TRACE` |
| `Debug` | 1 | `DEBUG` |
| `Info` | 2 | `INFO` |
| `Notice` | 3 | `NOTICE` |
| `Warn` | 4 | `WARN` |
| `Error` | 5 | `ERROR` |
| `Crit` | 6 | `CRIT` |
| `Alert` | 7 | `ALERT` |
| `Critical` | 8 | `CRITICAL` |
| `Off` | 9 | `OFF`（拒绝一切） |
| `Fatal` | = `Critical` | 兼容别名 |

`ToString` 输出大写名、未知值返回 `UNKNOWN`（`log.cpp:573`）；`ParseLevel`
大小写不敏感，接受 `warning`→Warn、`fatal`→Critical 等别名（`log.cpp:645`）。
`MinimumLevelFilter::Accept` 的规则是 `record.level >= minimum && minimum != Off`
（`log.cpp:665`）。

### 2.2 LogRecord

`LogRecord` 是四层之间唯一的数据契约（`log.hpp:101`）：

| 字段 | 语义 | 谁写 |
|---|---|---|
| `level` / `logger` | 级别与记录器名 | `LogLine` 构造时 |
| `message` | 消息正文 | `LogLine` 析构时从 `LogStreamBuf` 取出（无 `ostringstream`） |
| `file` / `function` / `line` | 调用点 | `GO2CPP_LOG_*` 宏传入 |
| `file_literal` / `function_literal` | 调用点静态字面量（省每条一次 `std::string` 分配） | 宏传入；可空 |
| `timestamp_ms` | Unix epoch 毫秒 | `LogLine` 构造时 |
| `thread_id` | 线程 id 哈希 | `LogLine` 构造时 |
| `fiber_id` | Fiber id；未填为 0 | 调用方 |
| `elapse_ms` / `thread_name` | 业务可选 | 调用方 |

所有字符串字段都是**自有拷贝**，不引用调用方临时内存（`log.hpp:97`），因此
异步/批量 Sink 可以安全持有记录副本。自定义 Sink 需要完整路径时调用
`record.File()` / `record.Function()`（`log.hpp:125-129`），不要直接读 `file`：
`file_literal` 非空时 `file` 为空。

## 3. 处理流水线

### 3.1 LogItemWorker

`Submit` 的热路径只做一次 `atomic_load` 读配置快照，然后依次过滤、格式化、写 Sink；
过滤失败直接返回，不构造格式化字符串（`log.cpp:955`）。用户 Formatter/Sink 在
**不持任何 Worker 锁**的情况下被调用，因此自定义 Sink 内部再次打日志不会递归锁死
（`log.cpp:955` 的临时快照 + 线程局部重入守卫）。

配置变更走「复制-替换」：`SetFilter`/`SetFormatter`/`SetSink` 在 `m_mutex` 内复制
当前快照、替换一个字段、再原子发布新快照（`log.hpp:743` 的不变量说明）。因此日志线程
永远看到一致的三元组，不会出现「新 Filter + 旧 Sink」的中间态。

重入保护：在 Sink/Formatter 内再次打日志会被**直接丢弃**并计入
`LogItemWorker::ReentrantDropCount()`（`log.hpp:759-764`），绝不沿调用栈递归。

### 3.2 Logger 与传播

`Logger` 持有默认 worker 与自定义 worker 两套列表，日志热路径读的是原子快照
（`log.hpp:819`）。`ShouldLog` 只读 `m_level` 原子量（`log.cpp:1038`）；`Log` 先按
级别分发，再按 `m_propagate` 与父记录器 `weak_ptr` 决定是否上抛（`log.cpp:1142`）。
默认只有 `root` 之外的新 Logger 以 root 为父，且 `propagate` 默认关闭
（`log.cpp:1174-1206`、`log.hpp:872`）。

`LoggerManager` 是进程级单例（`log.cpp:1156`）：

- `Get(name)` 查找或创建；新 Logger 继承当前默认级别、共享一个 `PatternFormatter`、
  建 FileSink（可选再加 StdoutSink）（`log.cpp:1174`）；
- `Configure(level, stdout, directory, file, pattern)` 遍历**所有** Logger，同步级别
  并整体替换默认 worker；自定义 worker 保留（`log.cpp:1211`）。代价是每次
  Configure 都重新打开文件，热更新频率应远低于写日志频率；
- `Remove("root")` 被忽略；`Flush()` 遍历所有 Logger（`log.cpp:1239`、`1245`）。

### 3.3 LogLine 与宏

`GO2CPP_LOG_INFO(logger) << ...` 展开成 `LogLine(...).stream()`（`log.hpp:1178-1187`）。
构造时判断级别是否通过；未通过则 `m_enabled=false`，流仍可写但析构不提交
（`log.cpp:1254`）。析构是 `noexcept` 且整体 `try/catch(...)`，日志失败绝不影响
业务（`log.cpp:1277`）；这也意味着**不要**在日志表达式里做有副作用且可能抛异常的重要操作。

## 4. 输出层（Sink）

### 4.1 内置 Sink

| Sink | 行为 | 引用 |
|---|---|---|
| `FileSink` | 一把 `m_mutex` 串行化同一文件；锁内只做一次 `write`；`Warn` 及以上立即 `flush`，低级别留在流缓冲 | `log.hpp:579`、`log.cpp:741` |
| `RotatingFileSink` | 超 `max_bytes` 后关闭流、从高到低重命名备份、重建文件；`m_bytes` 构造时用 `file_size` 初始化 | `log.hpp:617`、`log.cpp:787` |
| `StdoutSink` | 实例内互斥；`std::cout` 跨实例仍可能交错 | `log.hpp:649`、`log.cpp:877` |
| `StderrSink` | 同 Stdout，用于错误分流 | `log.hpp:668`、`log.cpp:882` |
| `MemorySink` | 保存格式化文本供测试断言；丢结构化字段 | `log.hpp:688`、`log.cpp:887` |
| `CallbackSink` | 转发给 spdlog/fmt 或测试回调；回调线程安全自负 | `log.hpp:713`、`log.cpp:902` |
| `BufferedSink` | 装饰器：把 N 条合并成一次批量写 | `log.hpp:500` |
| `RotatingLogSink` | `rotate.hpp` 的完整轮转器适配器（缓冲/压缩/保留/fsync） | `rotate.hpp:447` |

`LogSink` 基类**不承诺**线程安全；`WriteRaw` 默认返回 false，表示不支持批量，
缓冲层会退化成逐条 `Write`（`log.hpp:428`）。派生计数：**8 个具体 Sink**
（7 直接 + `RotatingFileSink` 经 `FileSink` 间接），见审查报告 §2.3。

### 4.2 BufferedSink 的刷新策略

| 策略 | 触发条件 | 备注 |
|---|---|---|
| `kImmediate` | 每条直接写并 flush | 等价不缓冲，便于对照测试 |
| `kBySize` | 缓冲 ≥ `capacity_bytes`（默认 64 KiB） | 高频场景主用 |
| `kByTime` | 距上次刷新 ≥ `flush_interval`（默认 1000 ms） | **惰性检查**：没有新日志就不会刷 |
| `kBySizeOrTime` | 任一满足 | — |

配置字段见 `log.hpp:511-521`。`bypass_threshold > 0` 时，单条超过阈值的记录绕过缓冲
直接写并 flush（`log.cpp:1354`）。缓冲 `Write` 的常见路径是：锁内 append（补换行）、
判断是否该刷、把缓冲 `swap` 到局部变量、**释放锁后**才做 IO（`log.cpp:1326`
`FlushBatch`）。`m_mutex` 与 `m_io_mutex` **不嵌套**：先释放 `m_mutex` 再取
`m_io_mutex`，因此不存在锁序死锁（`log.hpp:470`）。

批量写时 `WriteRaw` 收到的 `LogRecord` 上下文是**最后一条**记录；依赖每条 record
字段的 Sink 应覆写 `WriteRaw` 或不要包缓冲（`log.hpp:492`）。

**性能提醒**（本次实测，见审查报告 §3）：在「内存页缓存 + 单线程」下
`BufferedSink(FileSink)` 比直写 `FileSink` **慢 4.2%**（123.28 vs 118.33 ns/条）——
`std::ofstream` 自带 8 KiB 缓冲，缓冲层多出的拼接/拷贝/加锁不划算。它的收益在慢介质、
多线程或逐条 flush 的场景。`LoggerManager` **默认不启用**它（`log.hpp:489`）。

## 5. 格式化

`PatternFormatter` 在构造时把模式解析成 Item 链，热路径只顺序调用
`Item::Format`，不再解析字符串、不再访问注册表（`log.hpp:385`、`log.cpp:670`）。
`FormatTo` 走栈缓冲 `FormatToRaw`，整行一次覆盖写，失败才回退逐项 append
（`log.cpp:698`）。

内置占位符：`{time}`、`{level}`、`{logger}`、`{thread}`、`{fiber}`、`{file}`、
`{line}`、`{function}`、`{message}`（`log.hpp:373-374`，注册表在
`log.cpp:404` 的 `EnsureBuiltinFormats()`）。同时兼容 Sylar 风格的
`%d{%Y-%m-%d %H:%M:%S}%T...%n`（旧文档 §“格式器兼容”），未知/未闭合占位符不抛异常，
而是原样保留并把 `HasError()` 置 true，便于配置加载阶段拒绝拼写错误
（`log.hpp:401`、`log.cpp:488`）。

### 5.1 自定义格式项

`LogFormatter::Item` 是插件边界：派生类覆写 `Format` 或 Sylar 风格的小写 `format`
之一即可（`log.hpp:191`）。注册接口有四种形态（带选项/无选项/模板/小写别名），
都落到同一张注册表；重复 key 返回 false，不会静默覆盖（`log.hpp:301`、
`log.cpp:598`）。工厂在释放注册表锁后执行，因此工厂内部可以安全加载其它插件；
`PatternFormatter` 构造后固定 Item 链，注销格式项不影响已创建实例
（旧文档 §“自定义格式项”、`log.hpp:349`）。

## 6. 动态配置

`BindLoggingConfig` 把 `log.level`/`log.stdout`/`log.directory`/`log.file`/
`log.format` 注册为 `ConfigVar`，并用 `weak_ptr` 捕获避免
`ConfigVar → Listener → ConfigVar` 引用环；任一项变化都读取全部五项后调用一次
`LoggerManager::Configure`，避免「新级别 + 旧格式」的中间态（`config.cpp:873`）。
配置文件热加载与编辑锁协议见 [config.md](config.md) §6。

`RuntimeConfig` 里对应的默认值是 `log_level=Warn`、`log_stdout=false`、
`log_directory="log"`、`log_file="go2cpp.log"`、`log_format` 为默认模式
（`include/go2cpp/config/config.hpp:664-668`）；`ApplyLogging()` 只改全局
LoggerManager，不触碰调度器（`config.cpp:558`）。

## 7. API 一览

| API | 位置 | 说明 |
|---|---|---|
| `Level` / `ToString` / `ParseLevel` | `log.hpp:68`；`log.cpp:573`、`645` | 级别与稳定文本 |
| `LogFilter::Accept` / `MinimumLevelFilter` | `log.hpp:145`；`log.cpp:665` | 过滤在格式化之前 |
| `LogFormatter` / `Item` / `PatternFormatter` | `log.hpp:191`、`385` | 占位符模式 + 插件项 |
| `LogFormatter::AddFormat/RemoveFormat/HasFormat/Formats` | `log.hpp:301`；`log.cpp:598` | 全局格式项注册表 |
| `LogSink` / `Write` / `WriteRaw` / `Flush` / `Reopen` | `log.hpp:428` | 输出抽象；默认不批量 |
| `BufferedSink(inner, Config)` / `FlushCount` / `BufferedBytes` | `log.hpp:500`；`log.cpp:1354` | 批量装饰器与诊断计数 |
| `FileSink(path)` / `RotatingFileSink(path, max_bytes, max_files)` | `log.hpp:579`、`617` | 文件与滚动 |
| `StdoutSink` / `StderrSink` / `MemorySink` / `CallbackSink` | `log.hpp:649`、`668`、`688`、`713` | 其余内置输出 |
| `LogItemWorker(filter, formatter, sink)` / `Submit` / `Set*` | `log.hpp:743`；`log.cpp:955` | 一次流水线 |
| `Logger(name)` / `SetLevel` / `ShouldLog` / `Log` / `AddWorker` / `Flush` | `log.hpp:819`；`log.cpp:1027`、`1038`、`1142` | 记录器与传播 |
| `LoggerManager::Instance/Get/Root/Configure/ConfigureLogger/Remove/List/Flush` | `log.hpp:892`；`log.cpp:1156`、`1174`、`1211`、`1231` | 进程级注册表 |
| `LogLine(logger, level, file, line, function)` | `log.hpp:1137`；`log.cpp:1254` | 流式临时对象 |
| `GO2CPP_LOG_NAME/TRACE/DEBUG/INFO/WARN/ERROR/CRITICAL/FATAL` | `log.hpp:1178` | 宏入口 |
| `RotatingLogFile` / `RotationOptions` / `RotatingLogSink` | `rotate.hpp:232`、`133`、`447` | 完整轮转（独立头，需链 `go2cpp_compress`） |

公开方法总数 145（`log.hpp` 97 / `rotate.hpp` 35 / `redact.hpp` 13），逐条判定见审查报告 §4。

## 8. 设计说明

1. **为什么分四层**：Filter 在格式化前拒绝可以省掉整条字符串构造；Formatter 与 Sink
   分离使「同一格式、多个输出」共享一个 Formatter；Worker 把组合固定成不可变快照，
   热路径不加锁。
2. **为什么用原子 snapshot 而不是读写锁**：日志热路径的读远多于配置写；
   `atomic_load(shared_ptr)` 一次读即可拿到一致三元组，配置写频率极低，复制成本可忽略
   （`log.hpp:819`、`log.cpp:955`）。
3. **为什么 Warn 及以上立即 flush**：错误日志需要被外部收集器马上看到；Info/Debug
   留在流缓冲，避免高吞吐退化成每条一次 `write(2)`。确定性落盘由显式 `Flush()` 负责
   （`log.cpp:741`）。
4. **为什么缓冲层用两把锁**：锁内 append + swap 让持锁时间与批量大小无关；IO 在锁外，
   慢磁盘不会阻塞其它线程的 append；两把锁不嵌套，消除锁序死锁（`log.hpp:470`）。
5. **为什么日志异常必须吞掉**：日志是旁路设施，不能让磁盘满/回调抛异常把业务打崩；
   `LogLine` 析构与监听器回调都在边界处 catch（`log.cpp:1277`）。

## 9. 边界与陷阱

- **不自动 Flush**：`BufferedSink` 与 `bufio::Writer` 语义一致，只在容量/时间条件或
  显式 `Flush()` 时刷盘；进程崩溃前必须 `LoggerManager::Flush()`
  （`log.hpp:27-37`）；
- **不要在持锁期间打日志**：`fprintf`/`std::ostream` 自身会加锁并可能触发刷盘，
  在业务锁内打日志会把「业务锁 → stdio 锁 → 磁盘 IO」串成一条链
  （`log.hpp:31-34`）；
- **`FileSink` 的 Warn+ flush 在锁内**：这与「刷盘放锁外」不矛盾——`BufferedSink`
  的批量 IO 在锁外，但 `FileSink` 为保证错误日志立即可见，对 Warn+ 在写锁内
  `flush()`（`log.cpp:741`）；只有 Info/Debug 依赖流缓冲；
- **`kByTime` 是惰性检查**：长时间没有日志时缓冲不会自动刷出
  （`log.hpp:463`、`log.hpp:516`）；
- **批量写丢 record 上下文**：`WriteRaw` 的 `LogRecord` 只保留最后一条
  （`log.hpp:492`）；
- **stdout 跨实例可能交错**：每个 `StdoutSink` 只有自己的锁，`std::cout` 是进程级
  共享资源（`log.hpp:649`）；
- **日志表达式不要放关键副作用**：`LogLine` 析构吞掉所有异常
  （`log.hpp:1137`、`log.cpp:1277`）；
- **Configure 会重开文件**：热更新频率过高会放大 `open` 成本（`log.cpp:1211`）；
- **零配置也会建文件**：单例构造即建 root worker → cwd 下 `log/go2cpp.log`
  （`log.cpp:1156`、`767`）。

## 10. 性能特征

**有可跑基准**：`tests/bench/perf_uncovered/bench_log.cpp` → target
`go2cpp_bench_perf_log`（需 `-DGO2CPP_BUILD_BENCHMARKS=ON`，见
`cmake/Go2CppTests.cmake:1869`）。本次 5 轮 `taskset -c 2` 实测（`71b8286`）：

| 链路 | ns/条（中位） | 说明 |
|---|---:|---|
| Filter+PatternFormatter+CountingSink | **28.27** | 纯管线，不落盘 |
| 同步 `FileSink`（Info） | **118.33** | 含流缓冲，非每条 syscall |
| `BufferedSink(FileSink, 64 KiB)` | **123.28** | 比直写慢 4.2% |
| `RotatingLogSink`（关压缩/fsync） | **123.94** | 64 KiB 批量 fwrite |
| `RotatingLogSink`（默认 gzip+fsync） | **496.55** | 高频轮转（256 KiB）下 4.01× |

口径、5 轮原始值与既有 A2 数字见
[`docs/reports/t3/module/logging.md`](../reports/t3/module/logging.md) §3。结构上的成本：

- 未通过级别检查时，热路径只有一次 `ShouldLog` 原子读 + 一次 `LogLine` 构造，
  不构造格式化字符串、不碰 Sink（`log.cpp:1038`、`1254`）；
- 通过检查后每条日志一次 `atomic_load` 快照 + 一次 `Formatter::Format`（栈缓冲/append）
  + 一次 `Sink::Write`；`FileSink` 在锁内一次 `write`，Warn+ 额外一次 `flush`
  （`log.cpp:741`）；
- `BufferedSink` 把 N 条合并为一次 `WriteRaw`/`Write`，系统调用次数降为 1/N，
  代价是最多一个 `capacity_bytes` 的延迟与内存（`log.hpp:470-498`）；CPU 侧不保证更快；
- 格式项注册与模式解析只发生在 `PatternFormatter` 构造时，日志热路径不访问注册表
  （`log.hpp:385`）。

需要新数字时用 `go2cpp_bench_perf_log`（`tests/bench` 已提供 `RunAdaptive` 脚手架），
不要引用旧文档里没有出处的数字。

## 11. 测试

| ctest / 脚本 | 覆盖 | 源码 |
|---|---|---|
| `go2cpp_log_buffer_test` | `BufferedSink` 三种策略、bypass、`FlushCount`/`BufferedBytes`、并发刷新不丢不撕裂 | `tests/logging/test_log_buffer.cpp`；注册 `cmake/Go2CppTests.cmake:826-833` |
| `go2cpp_log_rotate_test` | 8 场景：大小/日轮转、保留 N、不压缩、并发、失败恢复、1e6 压测、随机 | `tests/logging/test_log_rotate.cpp`；注册 `cmake/Go2CppOpsLogConfig.cmake:35-42` |
| `go2cpp_tests`（`GO2CPP_TEST_FILTER=log`） | 格式化、并发写入、动态配置热加载、级别边界 | `tests/logging/test_log_config.cpp`；入口 `tests/test_main.cpp:99` |
| `bash tests/logging/build_and_run_a2.sh` | 压测/随机/缓冲四路径/8 线程并发/混合 | `tests/logging/test_logging_a2.cpp`（无 exec 位，需 `bash`） |
| `bash tests/logging/build_and_run_redact.sh` | 明文扫描、流安全、并发脱敏、1e5 次开销 | `tests/logging/test_log_redact.cpp`（`BUILD_DIR` 必填） |
| `go2cpp_bench_perf_log` | 管线 ns/条（基准，非断言） | `tests/bench/perf_uncovered/bench_log.cpp` |

```bash
ctest --test-dir .build-t3-logging -R 'go2cpp_log_(buffer|rotate)_test' --output-on-failure
GO2CPP_TEST_FILTER=log .build-t3-logging/go2cpp_tests
OUT_DIR=/tmp/a2 bash tests/logging/build_and_run_a2.sh
BUILD_DIR=.build-t3-logging bash tests/logging/build_and_run_redact.sh
```

本次结果：`log_buffer` Passed 0.07 s、`log_rotate` Passed 8.23 s、
`go2cpp_tests` filter log `all checks passed`、A2/redact rc=0。

## 12. 合并说明与变更记录

- 合并 `docs/logging.md`：默认级别/路径、最短用法、PatternFormatter 占位符、
  Sylar 兼容、自定义 Item 的两种写法、动态配置示例；正文保留为历史快照
  （现位于 `docs/history/logging.md`，`docs/logging.md` 为 stub）。
- 2026-10-26：按 `HEAD 27e892b` 核对行号；补 `BufferedSink` 两把锁与惰性刷新、
  `LogItemWorker` 的不可变快照、`LoggerManager::Configure` 的重建代价、边界清单。
- 2026-11-17（大任务 3 · T3）：按 `HEAD 71b8286` 重核全文——更新全部行号与行数、
  补 `file_literal`/`function_literal`、把「message 从 ostringstream 取出」改为
  `LogStreamBuf`、修正 §9 的「刷盘放锁外」与 `FileSink` 锁内 flush 的矛盾、
  §10 从「没有基准」改为「有基准 + 5 轮实测」、§11 补全 `log_rotate`/redact/A2/bench；
  审查证据见 `docs/reports/t3/module/logging.md`。
