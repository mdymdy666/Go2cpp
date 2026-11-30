# log 模块工业调研（九阶段 ①，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（`git rev-parse --show-toplevel` 核对，非 `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`，开工 HEAD `c359751`。
> 对象界定：`log` 与 `logging` 是**不同模块**。`logging`（`include/go2cpp/logging/log.hpp` 1319 行 + `src/logging/log.cpp` 1795 行）已于 `81206bc` 完成九阶段重滚；`log` 现状只有 4 行兼容转发头 `include/go2cpp/log.hpp`（`#include "go2cpp/logging/log.hpp"`），被 20+ 编译单元包含（`src/network/socket.cpp:16`、`src/concurrency/scheduler.cpp:40`、`include/go2cpp/runtime.hpp:33`、`include/go2cpp/config/config.hpp:47` 等）。
> 因此 log 的缺口不在「再写一个运行期日志库」，而在 logging 缺的三件事：**编译期 level 裁剪**、**宏展开零开销（level 关闭 0 指令）**、**sink 注册表**。下文只抄这三件，其余不抄。

## 1. glog（Google，C++）

| 项 | 内容 |
|---|---|
| 源码 | `https://github.com/google/glog/blob/master/src/logging.cc` |
| 关键函数 | `LogMessage::Init`（构造时 `VLOG_IS_ON`/severity 预判，未启用直接置 `FLAGS_logtostderr` 后的早退）；`LogMessage::~LogMessage`→`Flush()`（只在析构写盘一次）；`LogDestination::LogToAllLogfiles`（多 destination 链式分发）；`VLOG_IS_ON(n)` 宏（`FLAGS_v >= n`，**先判后求值**）；`LOG_EVERY_N`/`LOG_FIRST_N`（原子计数节流） |
| 抄什么 | ① `VLOG_IS_ON` 的「先判 level 再格式化」顺序——这正是参数不求值的来源；② `LOG_EVERY_N` 的 `std::atomic<uint32>` 计数节流，可做成 `G2C_LOG_EVERY_N`；③ `LogDestination` 多 sink 链式分发（对应 sink 注册表的「按名 fan-out」） |
| 不抄什么 | ✗ `CHECK`/`FATAL` 的 `abort()` 语义（与 Go2Cpp 错误模型 `error/error.hpp` 冲突）；✗ 全局 `FLAGS_*` 变量与 `gflags` 依赖；✗ 3400 行单文件单体（`logging.cc`），职责不可拆；✗ 文件名/行号拼接走 `snprintf` 而非编译期 `__builtin_FILE()` |

## 2. spdlog（C++，header-only 起家）

| 项 | 内容 |
|---|---|
| 源码 | `https://github.com/gabime/spdlog/blob/v1.x/include/spdlog/details/log_msg.h` |
| 关键结构 | `struct log_msg`（`level`、`logger_name`、`source_loc`、`payload` 四字段，**只读契约**）；`struct log_msg_buffer`（在 `log_msg` 外包一层 `memory_buf_t` 拥有 payload）；`include/spdlog/details/log_msg-inl.h` 的 `log_msg::log_msg(log_clock::time_point, source_loc, level, string_view logger_name, string_view msg)` |
| 关键宏 | `include/spdlog/common.h`：`SPDLOG_ACTIVE_LEVEL`；`include/spdlog/logger.h`：`SPDLOG_LOGGER_TRACE` … 当 `SPDLOG_ACTIVE_LEVEL > SPDLOG_LEVEL_TRACE` 时该宏展开为 **`(void)0`**（参数完全不求值）；开启时展开为 `SPDLOG_LOGGER_CALL(logger, level, __VA_ARGS__)` |
| 抄什么 | ① **`(void)0` 裁剪范式**：编译期常量 + 单向 `#if`，关闭态零代码；② `log_msg` 的「source_loc 只存指针/整数、payload 单独拥有」只读契约；③ `logger_name` 用 `string_view` 不拷贝 |
| 不抄什么 | ✗ header-only 全模板（编 1 个 TU 1.5s→4s，且 `fmt` 模板实例爆炸）；✗ 全局 `registry` 单例 + `mutex`（每进程一把锁，DLL 卸载不安全）；✗ `SPDLOG_*` 两级命名空间宏再包一层的 `SPDLOG_LOGGER_CALL` 间接（多一层 `do{}while(0)` 会破坏 `else` 绑定） |

## 3. Rust log（facade crate）

| 项 | 内容 |
|---|---|
| 源码 | `https://github.com/rust-lang/log/blob/master/src/lib.rs` |
| 关键函数/宏 | `macro_rules! log`（先 `if level <= max_level() { ... }`，运行期过滤 + **参数在分支内**所以关闭不求值）；`macro_rules! log_enabled`（`cfg!(...)` 走编译期）；`static_max_level` / `max_level_off` feature（`STATIC_MAX_LEVEL = LevelFilter::Off` 时整个宏体被 `#[cfg]` 裁掉）；`trait Log::log(&self, record: &Record)` + `set_logger`/`set_boxed_logger`（OnceCell，**facade 只定 trait，后端自由插拔**） |
| 抄什么 | ① **facade/实现分离**：log 只定 `Logger` 接口与宏，实现（sink 后端）由注册表注入；② `LevelFilter` 数值序比较（`level <= max_level` 单条无分支比较）；③ `log_enabled!` 让调用点可写 `if G2C_LOG_ENABLED(Info) { 昂贵准备 }` |
| 不抄什么 | ✗ `macro_rules!` 的 `$($arg)+` 语法展开（C++ 预处理器做不到同等可读性，且 `format!` 依赖 `alloc`）；✗ `set_logger` 只能设一次（`OnceCell`）——Go2Cpp 需要测试可重置，用「注册表 + 可覆盖默认项」代替；✗ feature 组合爆炸（`max_level_off`/`release_max_level_*` 四选一，编译矩阵翻倍） |

## 4. 对本模块的取舍（一句话）

取 glog 的「先判后算 + 节流」、spdlog 的「`(void)0` 编译期裁剪 + 只读 record」、Rust log 的「facade/后端分离 + 注册表」，合成 `log` 的三件架构：**`G2C_LOG_COMPILE_LEVEL` 编译期裁剪**、**函数式宏零开销**、**`SinkRegistry` 按名注册/查找**；不引入全局 flags、不 header-only、不做 FATAL abort。这三件均不修改 `logging`（只读），log 以独立 TU 实现并复用 `logging` 的 `Level` 数值序约定。
