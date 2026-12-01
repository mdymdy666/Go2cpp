# os 最小示例

验证 `go2cpp::os` 的两条最小路径：环境变量 `Setenv` → `Getenv` 往返（值必须原样取回），
以及整文件 `WriteFile` → `ReadFile` 往返（内容逐字节比对后删除临时文件）。
任一断言失败打印 `MISMATCH` 并返回 1。

## 命令（仓库根目录）

```bash
mkdir -p .build-example-os && g++ -std=c++17 -O2 -Iinclude \
  examples/os/file_env_demo.cpp src/os/file.cpp src/os/config.cpp \
  src/config/config.cpp src/config/config_codec.cpp src/reflect/json.cpp \
  -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread \
  -o .build-example-os/file_env_demo
./.build-example-os/file_env_demo
```

## 期望输出

```
setenv GO2CPP_DEMO=42 ok
getenv GO2CPP_DEMO = 42
writefile /tmp/go2cpp_os_demo.txt: 5 bytes
readfile: hello (5 bytes)
content match
removed /tmp/go2cpp_os_demo.txt
OK
```

退出码 0；任一断言失败打印 `MISMATCH` 并返回 1。

## 依赖说明

一条命令带 6 个源文件，是因为 `os::ReadFile` 有两条**隐藏依赖链**：

| 源文件 | 提供什么 |
| --- | --- |
| `src/os/file.cpp` | `File`/`ReadFile`/`WriteFile`/`Getenv`/`Setenv` 的 POSIX 实现 |
| `src/os/config.cpp` | `ReadFile` 调用的 `ReadBufferSize()`/`MaxFileSize()`，并静态注册 `os.*` 配置项 |
| `src/config/config.cpp` | 配置中心本体（`Config::Instance()`/`Lookup`/`SaveToFile`） |
| `src/config/config_codec.cpp` | `ConfigVar<bool>::DecodeText` 用到的 `DecodeLegacyBool` |
| `src/reflect/json.cpp` | `ConfigVar<T>::ToString`/`DecodeText` 用到的 `JsonWriter`/`JsonParser` |

`Getenv` 本身不额外占一个源文件：它走 `include/go2cpp/config/env.hpp` 里的 inline
`config::GetEnv`，调用点在 `file.cpp` 内。

`-ffunction-sections -fdata-sections -Wl,--gc-sections` 把示例未触达的 config/reflect
函数裁掉。**注意**：`os` 模块并不轻 —— `ReadFile` 的大小上限（`os.max_file_size`）与
读缓冲区（`os.default_read_buffer_size`）走配置中心，所以「只用 os 文件 API」也要把
config 中心链进来；这条依赖在 `file.hpp` 的模块注释里没有写。

## 变异验证

把 `file_env_demo.cpp` 里的 `kExpectedEnvValue` 从 `"42"` 改成 `"43"`，重编译运行：

```
getenv GO2CPP_DEMO = 42
MISMATCH: Getenv(GO2CPP_DEMO) 与写入值不一致
```

退出码 1；改回 `"42"` 后恢复 `OK` / 退出码 0。
