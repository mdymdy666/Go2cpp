# platform 差距矩阵（阶段②）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`，`feat/isolated`，HEAD `adc9eb9`（调研已提交）。
- 方法：读 `include/go2cpp/platform/*.hpp`（13）、`src/platform/*.cpp`（5）、`tests/platform/*`；
  统计命令 `grep -r "defined(_WIN32)" include/go2cpp/platform src/platform | wc -l` = **70**。
- 对照基准：`docs/research/platform-industry.md`（libuv / Boost.Asio / Rust std pal）。

## 1. 九维差距矩阵

| # | 维度 | 现状（file:line 证据） | 差距 | P | 动作 |
|---|---|---|---|---|---|
| 1 | API 面完整性 | 13 头 / 5 cpp；`test_platform_api_gaps.cpp` 覆盖 49 项 | 无缺口；但 `net_types.hpp` 与 `socket_compat.hpp` 存在**同名双实现**（`net_types.hpp:733 Send` vs `socket_compat.hpp:330 Send`） | P1 | ④ 抽象表统一入口，`net_types` 旧包装标注 deprecated 并委托 |
| 2 | 平台分发 | 70 处 `#if defined(_WIN32)`，散在 12 文件：net_types 20、socket_compat 12、last_error.cpp 8、wake_event.cpp 6、file_io 5、atomic_file.cpp 4、futex 3、socket_option 3+2、steady_clock.cpp 3、compiler 2、sigpipe 1 | **无抽象表**：新增平台要改 8 文件 / 约 60 处；业务层无法「查表」 | P1 | ④ 新增 `platform_ops.hpp`（函数指针表 + 编译期选表） |
| 3 | 能力位 | 能力缺口只写在注释与文档（`file_io.hpp:17/193/269`、`error_support.hpp:20`）；无枚举、无 `constexpr` 查询 | **无集中声明**：调用方只能 `#if` 或试调用；Windows 4 项缺口（文件非阻塞/文件 poll/futex/原生 wake handle）不可查询 | P1 | ④ 新增 `platform_capabilities.hpp`（`uint32_t` 位掩码 + `constexpr`） |
| 4 | 错误码归一 | `WsaToErrno()`（`last_error.cpp:79`）已有 24 个 WSA 码；`LastSocketErrorCode()`（`last_error.hpp:29`）已被 5 处调用 | 缺 `WSAENETDOWN/WSAENOTINITIALISED/WSAEPROTONOSUPPORT`（落 `EIO`）；`SetNonBlockingSocket/SetBlockingSocket/SetCloExecSocket/SetSocketOptionInt/GetSocketOptionInt` 失败**不回写 errno**（D1–D3，`socket_compat.hpp:208/230/257/283/309`） | P2 | ④ 补 3 码 + 5 个失败分支统一 `errno = WsaToErrno(...)`；D9/D10 的 `INT_MAX` 检查已由 `platform::Send` 具备 |
| 5 | 类型 / ABI | `SocketHandle` 全宽（`net_types.hpp` 用 `intptr_t`，C46/C47 已修）；`socklen_t`/`ssize_t` 垫片齐 | `readv/writev` Windows 返回 `ENOSYS`（显式，非缺陷）；`SetCloExecSocket` 对无效句柄返回 false（文档已更正） | P3 | ④ 能力位登记为 `kVectorIo=0`，保留 ENOSYS |
| 6 | 测试覆盖 | 4 个测试目标：`go2cpp_platform_test`、`_cross_test`、`_length_guard_test`（`tests/platform/CMakeLists.txt:36/75/101`）；A2 压测 `test_platform_a2_stress.hpp` | A2 `iterations=125000` × 6 + 映射 100000 = **约 85 万原语**（`test_platform_a2_stress.hpp:206/211-256`），硬断言只到 `iterations*6`（`:260`），**未达 1e6**；无独立 bench | P1 | ⑤ 新增 `bench/platform/bench_platform.cpp`（L1/L2 1e6），A2 硬断言抬到 1e6 |
| 7 | 性能证据 | 报告 §4 称 POSIX 热路径 6 条指令（2026-11-18 汇编）；无复跑脚本 | 无「指令数」可复跑产物；无跨库 5 维对照 | P1 | ⑤ `objdump -d` 统计 `CreateSocket/SetNonBlockingSocket/CloseSocket`，写数值 |
| 8 | 文档 | `docs/reports/t3/module/platform.md`（209 行，HEAD `3da0a94` 历史巡检）；`docs/research/platform-industry.md` 新增 | 报告数字过时：67 处（现 70）、12 头/6 cpp（现 13/5）、「1,100,000 原语」（实测口径需重跑） | P2 | ⑥ 更新报告 + 矩阵 platform 行 |
| 9 | 构建集成 | `cmake/Go2CppModules.cmake:69-73` 注册 5 个 cpp；`cmake/Go2CppTests.cmake:1893-1964` 注册 3 个测试 | 新增 `platform_ops.cpp` 需注册；bench 不注册可独立编译（避免动共享 cmake） | P2 | ④ 只改 `Go2CppModules.cmake` 一行；bench 独立脚本 |

## 2. 差距汇总（与「缺 7.5 项」对齐）

| 项 | 内容 | 归属 | 估时 |
|---|---|---|---|
| G1 | 无平台抽象表（70 处 `#if` 无单一入口） | ④ | 0.5d |
| G2 | 无能力位集中声明（4 项 Windows 缺口不可查询） | ④ | 0.3d |
| G3 | 错误码映射未统一调用（5 个失败分支漏 errno + 3 个 WSA 码缺失） | ④ | 0.3d |
| G4 | A2 原语约 85 万 < 1e6 硬门槛，断言未锁定 1e6 | ⑤ | 0.2d |
| G5 | 无独立 bench / 无 L1–L6 全套数据 | ⑤ | 0.5d |
| G6 | objdump 指令数无复跑证据 | ⑤ | 0.2d |
| G7 | 报告与矩阵数字过时（67→70、12/6→13/5、原语口径） | ⑥ | 0.2d |
| G7.5 | 跨平台性能无法同机对比 → 需以「能力位 + 功能覆盖」维度替代 | ⑤ | 0.3d |

## 3. 与工业实现的差距定位

| 工业做法 | go2cpp 现状 | 差距性质 |
|---|---|---|
| libuv：单点 `uv__nonblock` + 集中 error 表 | `SetNonBlockingSocket` 已单点；`WsaToErrno` 已集中，但失败分支漏调用 | **调用纪律**，非架构 |
| Asio：`detail/config.hpp` 集中能力宏 | 能力散在注释 | **缺声明**，非实现 |
| Rust：pal 同名 API + 显式 Unsupported | 有 `ENOTSUP`，无能力查询 | **缺查询**，非语义 |

## 4. 判定

- 架构方向正确（差异全在 platform 层，业务层无 `#if`），差距集中在**可查询性**与**证据新鲜度**。
- 本轮（④⑤⑥）目标：G1–G3 代码化、G4–G6 数据化、G7 校正；G7.5 用能力位矩阵如实标注。
- 不做：拆 `net_types.hpp`（四职责，815 行→963 行）——影响全项目包含面，超出本轮 60 分钟预算，
  列入下一轮（风险：公共头全量重编 + 调用点迁移）。
