# config 最小示例：`ConfigVar<T>` + INI 加载 + 热更新

`config_hot_reload.cpp` 注册 `demo.port`（带校验器）与 `demo.name`，从临时 INI 加载，
再调用 `Config::StartWatcher()` 监听同一文件；改写文件后约 100 ms 内监听器打印
`demo.port 9301 -> 9311`，进程不重启。

## 编译运行（单文件直编，不加入根 CMake）

```bash
cd /UserData/CodexWorkSpace/Go2cpp   # 仓库根目录
mkdir -p .build-example-config
g++ -std=c++17 -O2 -Iinclude examples/config/config_hot_reload.cpp \
  src/config/config.cpp src/reflect/type.cpp src/reflect/json.cpp \
  src/reflect/compress.cpp src/reflect/codec.cpp \
  -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread \
  -o .build-example-config/config_hot_reload
./.build-example-config/config_hot_reload
```

期望输出（rc=0）：

```
listener: demo.port 1 -> 9301
loaded: demo.name=go2cpp demo.port=9301
listener: demo.port 9301 -> 9311
reloaded: demo.port=9311 ok=1
```

## 为什么要 `--gc-sections`

`src/config/config.cpp` 是整模块的单个 TU，其中 `BindLoggingConfig`/`BindRuntimeConfig`
会引用 scheduler/log。示例只用到 `IniFile`、`Config`、`ConfigVar`，用
`-ffunction-sections -fdata-sections -Wl,--gc-sections` 丢弃未引用函数，即可在不引入
scheduler/log 目标的情况下独立链接。直接跑 `g++` 不加这三个参数会报
`LoggerManager::Configure` 等未定义引用（属预期，不是示例缺陷）。
