# Logging 示例

演示 `go2cpp::log` 的三件事：

1. **默认配置**：`LoggerManager::Instance().Configure(level, stdout, dir, file, pattern)`
   一行配置「控制台 + 文件」输出；
2. **级别过滤**：`Level::Info` 下 `GO2CPP_LOG_DEBUG` 不输出；
3. **自定义 worker**：`LogItemWorker(MinimumLevelFilter, PatternFormatter, StdoutSink)`
   + `ConfigureLogger(name, level, propagate, {worker})`。

## 运行

```bash
BUILD_DIR=.build-p204 examples/logging/build_and_run.sh
```

预期输出（控制台）：

```
<time> [info] demo hello logging
[custom] [warn] custom warn line
logging demo done; file=/tmp/go2cpp_log_demo/demo.log
```

同一行 info 也会写入 `/tmp/go2cpp_log_demo/demo.log`；debug/info（custom）按级别被过滤。
