# platform 差距矩阵（阶段② + ③二次滚动）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`，`feat/isolated`，HEAD `4847632`（阶段②已提交）。
- 方法：读 `include/go2cpp/platform/*.hpp`（13）、`src/platform/*.cpp`（5）、`tests/platform/*`；
  统计 `grep -r "defined(_WIN32)" include/go2cpp/platform src/platform | wc -l` = **70**。
- 对照基准：`docs/research/platform-industry.md`（libuv / Boost.Asio / Rust std pal）。

## 1. 九维差距矩阵

| # | 维度 | 现状（file:line 证据） | 差距 | P | 动作 |
|---|---|---|---|---|---|
| 1 | API 面完整性 | 13 头 / 5 cpp；`test_platform_api_gaps.cpp` 覆盖 49 项 | 无缺口；但 `net_types.hpp:733 Send` 与 `socket_compat.hpp:330 Send` 同名双实现 | P1 | ④ 抽象表统一入口；旧包装委托 |
| 2 | 平台分发 | 70 处 `#if defined(_WIN32)`，散在 12 文件：net_types 20、socket_compat 12、last_error.cpp 8、wake_event.cpp 6、file_io 5、atomic_file.cpp 4、futex 3、socket_option 3+2、steady_clock.cpp 3、compiler 2、sigpipe 1 | **无抽象表**：新增平台要改 8 文件 / 约 60 处 | P1 | ④ 新增 `platform_ops.hpp`（函数指针表 + 编译期选表） |
| 3 | 能力位 | 能力缺口只写在注释与文档（`file_io.hpp:17/193/269`、`error_support.hpp:20`）；无枚举、无 `constexpr` 查询 | **无集中声明**：Windows 4 项缺口（文件非阻塞/文件 poll/futex/原生 wake handle）不可查询 | P1 | ④ 新增 `platform_capabilities.hpp` |
| 4 | 错误码归一 | `WsaToErrno()`（`last_error.cpp:79`）24 个 WSA 码；`LastSocketErrorCode()`（`last_error.hpp:29`）5 处调用 | 缺 `WSAENETDOWN/WSAENOTINITIALISED/WSAEPROTONOSUPPORT`（落 `EIO`）；5 个失败分支不回写 errno（`socket_compat.hpp:208/230/257/283/309`） | P2 | ④ 补码 + 统一 `errno = WsaToErrno(...)` |
| 5 | 类型 / ABI | `SocketHandle` 全宽（C46/C47 已修）；`socklen_t`/`ssize_t` 垫片齐 | `readv/writev` Windows 返回 `ENOSYS`（显式，非缺陷） | P3 | ④ 能力位登记 `kVectorIo=0` |
| 6 | 测试覆盖 | 3 个测试目标（`tests/platform/CMakeLists.txt:36/75/101`）；A2 压测 `test_platform_a2_stress.hpp` | A2 原语**静态口径 850,000**（`iterations=125000` × 6 次 `++primitive_calls` + 映射 100,000，`:206/211-256`），硬断言仅 `iterations*6`（`:260`），**未达 1e6**；无独立 bench | P1 | ⑤ `bench/platform/` 1e6；A2 断言抬到 1e6 |
| 7 | 性能证据 | 报告 §4 称 POSIX 热路径 6 条指令（2026-11-18）；无复跑脚本 | 无指令数可复跑产物；无跨库 5 维对照 | P1 | ⑤ `objdump -d` 统计 3 个函数 |
| 8 | 文档 | `docs/reports/t3/module/platform.md`（209 行，`3da0a94` 历史巡检） | 报告数字过时：67 处（现 70）、12 头/6 cpp（现 13/5）、1,100,000 原语（实为断言数） | P2 | ⑥ 更新报告 + 矩阵 platform 行 |
| 9 | 构建集成 | `cmake/Go2CppModules.cmake:69-73` 注册 5 cpp；`cmake/Go2CppTests.cmake:1893-1964` 注册 3 测试 | 新增 `platform_ops.cpp` 需注册；bench 独立编译避免动共享 cmake | P2 | ④ 只改 `Go2CppModules.cmake` 一行 |

## 2. 差距汇总（与「缺 7.5 项」对齐）

| 项 | 内容 | 归属 | 估时 |
|---|---|---|---|
| G1 | 无平台抽象表（70 处 `#if` 无单一入口） | ④ | 0.5d |
| G2 | 无能力位集中声明 | ④ | 0.3d |
| G3 | 错误码映射未统一调用（5 分支漏 errno + 3 码缺失） | ④ | 0.3d |
| G4 | A2 原语静态 850,000 < 1e6，断言未锁定 | ⑤ | 0.2d |
| G5 | 无独立 bench / 无 L1–L6 全套数据 | ⑤ | 0.5d |
| G6 | objdump 指令数无复跑证据 | ⑤ | 0.2d |
| G7 | 报告与矩阵数字过时 | ⑥ | 0.2d |
| G7.5 | 跨平台性能无法同机比 → 用「能力位 + 功能覆盖」维度 | ⑤ | 0.3d |

## 3. 与工业实现的差距定位

| 工业做法 | go2cpp 现状 | 差距性质 |
|---|---|---|
| libuv：单点 `uv__nonblock` + 集中 error 表 | `SetNonBlockingSocket` 已单点；`WsaToErrno` 已集中，失败分支漏调用 | **调用纪律**，非架构 |
| Asio：`detail/config.hpp` 集中能力宏 | 能力散在注释 | **缺声明**，非实现 |
| Rust：pal 同名 API + 显式 Unsupported | 有 `ENOTSUP`，无能力查询 | **缺查询**，非语义 |

## 4. 阶段③二次滚动：修正的 4 处误判

| # | 原判断（来源） | 实测/复算 | 修正 |
|---|---|---|---|
| R1 | 「A2 原语 1,100,000 / 0.98s」（`docs/reports/t3/b-phase-gap-matrix.md:35` B1 记录） | 代码静态：`125000×6 + 100000 = 850,000`；1,176,384 是 **A2_CHECK 断言数**，不是原语调用数 | 原语 = 850,000；断言 ≠ 原语，两口径分开写 |
| R2 | 「现有 90 万原语循环常量加到 1000000」（同文件 `:64`） | A2 中 `iterations` 已是 125,000（B1 改过），但**没有**把常量加到 1,000,000 | 不是「改常量」而是「加 150,000 原语负载 + 硬断言 1e6」 |
| R3 | 「12 个头 + 6 个 cpp」（`platform.md` 头部） | `find` 实测 13 头 / 5 cpp（`socket_option.cpp` 已并入，`error_support.hpp` 是内部头） | 13 / 5 |
| R4 | 「67 处 `_WIN32` 分支」 | `grep -r ... | wc -l` = 70（`socket_option.cpp` 新增 2 处、`sigpipe.hpp` 1 处） | 70 |

## 5. 判定

- 架构方向正确（差异全在 platform 层，业务层无 `#if`），差距集中在**可查询性**与**证据新鲜度**。
- 本轮目标：G1–G3 代码化、G4–G6 数据化、G7 校正；G7.5 用能力位矩阵如实标注。
- 不做：拆 `net_types.hpp`（963 行、四职责）——影响全项目包含面，超出本轮预算，列入下一轮。
