# Logging 示例

演示 `go2cpp::log` 的四件事：

1. **默认配置**：`LoggerManager::Instance().Configure(level, stdout, dir, file, pattern)`
   一行配置「控制台 + 文件」输出；
2. **级别过滤**：`Level::Info` 下 `GO2CPP_LOG_DEBUG` 不输出；
3. **自定义 worker**：`LogItemWorker(MinimumLevelFilter, PatternFormatter, StdoutSink)`
   + `ConfigureLogger(name, level, propagate, {worker})`；
4. **自定义 Sink + 轮转**：`CallbackSink` 把日志收进内存（不继承 `LogSink` 即可接第三方），
   `RotatingLogSink`（`go2cpp/logging/rotate.hpp`）按 4 KiB 轮转并手动 `RotateNow()`。

## 运行

```bash
# 独立构建树（本仓库审查用 .build-t3-logging）
BUILD_DIR=.build-t3-logging examples/logging/build_and_run.sh
```

脚本默认 `BUILD_DIR=$ROOT/.build`；用其它构建树时显式传入。示例不需要 CMake 目标，
只用 `g++ -std=c++17` 链接已有共享库。

## 预期输出

```text
2026-11-17 19:20:18.740 [INFO] demo hello logging
[custom] [WARN] custom warn line
[callback] collect callback sink line
[rotate] rotations=3 accepted=10090 pending=0
logging demo done; file=/tmp/go2cpp_log_demo/demo.log
```

- 时间戳与 `rotations` 的具体数字随运行时刻/行数变化，其余行固定；
- `[INFO]`/`[WARN]` 是 `ToString()` 的稳定大写文本（不是小写）；
- 同一行 `hello logging` 也会写入 `/tmp/go2cpp_log_demo/demo.log`；
- debug（demo）与 info（custom）按级别被过滤，不会出现在任何输出里；
- 轮转产物：`/tmp/go2cpp_log_demo/rotate.log` 与
  `rotate.log.<本地时间>-NNNNN` 归档，最多保留 `max_files=3` 份（示例关掉 gzip 便于阅读）。

## 说明

- `FileSink` 在打开文件时会 `create_directories`，所以目录不存在也能跑；
- **没有异步 Sink**：`LogItemWorker::Submit` 同步调用 Sink；需要异步时在 `CallbackSink`
  的回调里把文本交给自己的队列/线程（示例 3 已展示接管点），不要假设模块内置异步。
