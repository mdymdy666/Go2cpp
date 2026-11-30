# log 二次滚动：① 结论反证与设计定稿（九阶段 ③，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，基线 HEAD `029e2c2`（②矩阵已落盘）。
> 目的：对 ① 的三条关键结论做**反证**，只有反证失败的结论才允许进 ④ 设计。全部命令可复跑。

## 1. 反证一：logging 是否已有编译期裁剪？——结论成立（无裁剪）

- 宏体（`include/go2cpp/logging/log.hpp:1310-1319`）：
  `GO2CPP_LOG_LEVEL(logger, level)` → `::go2cpp::log::LogLine((logger), (level), __FILE__, __LINE__, __func__).stream()`，
  **没有** `#if`/`#ifdef` 条件编译，任何 level 都先构造 `LogLine`、再 `<<` 求值实参。
- `LogLine` 只在**运行期**判级别：`log.hpp:1073`「级别被过滤时 `m_enabled == false`，流仍可写但析构不提交」→ 早退发生在构造之后。
- 汇编实证（`-O2 -I include -S`，5 行探针，`GO2CPP_LOG_INFO(logger) << "hello " << 42`，logger 取自 `LoggerManager::Get("probe")`）：
  `main` 帧 **672 B**、`.s` 内 `call` **22 条**、`LogLine` 符号引用 **3 处**；即使用户把 logger 级别调成 `Off`，这些构造/析构/`Get` 仍在。
- **反证失败 → ① 结论保留**：log 的编译期裁剪是真实缺口，不能用 logging 现状冒充。

## 2. 反证二：log 是否只是转发头、是否有人依赖？——结论成立

- `include/go2cpp/log.hpp` 4 行（`#pragma once` + 1 条 `#include "go2cpp/logging/log.hpp"`）。
- 包含面：`grep -rl "go2cpp/log.hpp" --include=*.cpp --include=*.hpp src include tests examples user` = **16 个文件**，横跨 `src/network/socket.cpp:16`、`src/concurrency/scheduler.cpp:40`、`include/go2cpp/runtime.hpp:33`、`include/go2cpp/config/config.hpp:47`、`src/logging/log.cpp:26`。
- **推论（约束 ④）**：不能改这 4 行去「顺手加裁剪」——`src/logging/log.cpp` 自己包含它，改宏体会波及 logging 的 114 API。新能力必须放新头 `include/go2cpp/log/log.hpp`，旧头保持零改动。

## 3. 反证三：① 说 spdlog 关闭态 `(void)0`，能否直接照搬？——只能照搬「范式」

- spdlog 的裁剪是**函数式宏**（`SPDLOG_LOGGER_TRACE(logger, ...)` → `(void)0`），参数是 `__VA_ARGS__`，关闭时**整条语句消失**。
- 照搬到流式 `<<` 不可行：`G2C_LOG_INFO() << x` 关闭时若展开 `(void)0`，`<< x` 变成 `(void)0 << x` 语法错误。
- **定稿**：log 新 API **只做函数式（printf/fmt 风格）**，关闭态 `(void)0`；流式旧宏（`GO2CPP_LOG_*`）不动、继续走 logging 运行期路径。两套并存、零迁移成本。

## 4. ④ 设计定稿（进开发前锁定）

| 决策 | 内容 | 理由 |
|---|---|---|
| 裁剪粒度 | `GO2CPP_LOG_COMPILE_LEVEL`（0=Trace…5=Critical，6=Off），默认 **0（全开）** | 默认不改行为；发布版 `-DGO2CPP_LOG_COMPILE_LEVEL=2` 裁掉 Trace/Debug |
| 裁剪机制 | 预处理器 `#if` + `(void)0`，**不用** `if constexpr` | 关闭态真 0 指令；`if constexpr` 仍要求表达式可编译、且 `else` 绑定坑 |
| 参数求值 | 关闭态**完全不求值**（宏体消失） | 与 glog `VLOG_IS_ON`/spdlog 同语义；`SideEffect()` 不得被调用 |
| 格式 | `G2C_LOG_INFO(fmt, ...)` 用 `std::snprintf` 到线程局部缓冲，**不引 fmt 依赖** | 与项目「零第三方」一致；printf 风格可编译期查格式（`__attribute__((format))`） |
| sink 注册表 | `SinkRegistry::Register(name, factory)` / `Create(name)` / `Replace` | 补 `logging.md:745` 明写的 backlog；按名从配置建 sink |
| 与 logging 关系 | 独立实现、只复用 `Level` 数值约定；默认 sink 可选桥接 `logging` | 不碰只读路径；用户可只用 log、也可桥接 |

## 5. 二次滚动的量化补充（进 ⑤ 做基线）

- 探针汇编 `main` 帧 672 B / 22 calls 是**运行期路径**基线；④ 交付后同一探针改用 `G2C_LOG_INFO` 且 `GO2CPP_LOG_COMPILE_LEVEL=2`，目标：`main` 帧 ≤ 16 B、`call` ≤ 2（仅 `puts`/return）、宏路径 **0 指令**。
- 复跑：`g++ -std=c++17 -O2 -I include -S -o /tmp/p.s probe.cpp && sed -n "/^main:/,/\.size/p" /tmp/p.s | grep -c call`。
