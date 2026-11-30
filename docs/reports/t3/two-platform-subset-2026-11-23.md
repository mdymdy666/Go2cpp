# MinGW/MSVC 最新 HEAD 子集复跑（2026-11-23）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **基准**：真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `f8a5e92`（23:30，docs-only；源码与 `ff644d4` 一致，≥`e5875c6`）。
- **同步**：`E:\CodexWorkspace\Go2Cpp-sync`；rsync `src/ include/ tests/ cmake/ scripts/` + `CMakeLists.txt`（--delete），23 个文件；工作树 36 项遗留改动（24 M + 12 ??）**未提交**、按原样带入（含 MSVC 兼容守卫补丁）。
- **构建**（均 34 个 target，`--parallel 4`）：
  - MinGW（`build-mingw13b`，MinGW Makefiles，非 ninja）：rc=0，181.9s，**0 error**，16 warning 行（fiber `#warning`、unused、sign-compare；无新增错误级）。
  - MSVC（`build-msvc`，VS 2022，Release）：rc=0，130.6s，**0 error**，138 warning 行（C4324×122 alignas 设计接受、C4244×9 来自 MSVC `xutility`、C4456×1；项目侧无新增）。
  - MinGW configure 复核：`hardening: 24 parsing TUs -> -fstack-protector-strong;-fcf-protection=full`（栈保护扩展生效）。
- **子集**（`ctest -R 'tunnel|fiber|relay|rpc|distributed'`，34 项 = tunnel 2 / fiber 7 / relay 7 / rpc 5 / distributed 11 / p2p-relay 2，单测 `--timeout 180`）：

| 平台 | 结果 | 耗时 | 失败项 |
|---|---|---|---|
| MinGW | **33/34（97%）** | 320.9s | `go2cpp_fiber_growable_stack` 0.20s |
| MSVC | **33/34（97%）** | 316.1s | 同上 0.03s |

- **失败定性：非本轮回归（平台条件失配/跑法）**。`tests/test_main.cpp:130` 用 `#if !defined(_WIN32)` 排除 `run_fiber_growable_stack_tests()`，`cmake/Go2CppTests.cmake:457` 却无条件 `add_test(... ENVIRONMENT GO2CPP_TEST_FILTER=fiber_growable)`；Windows 的 `go2cpp_tests` 无该模块 → 输出「未匹配任何测试模块」→ 退出码 2。注册自 `17a43cc`（2026-11-07）既有，Linux 侧通过（历史 371/371）。
- **重点验证（CloseKey inline）**：relay 7/7、distributed 11/11 全过；`nm` 查 `go2cpp_relay_hub_test` / `go2cpp_distributed_transport_test` / `distributed_api_test` / `tunnel_test`，`CloseKey` 符号 0、undefined 0 → FORCE_INLINE 已内联，依赖方不再需要旧外部符号（此前 undefined symbol 回归消除）。产物 mtime 23:14–23:24 晚于 `hub.hpp` 16:09，重建生效。
- **残留进程**：结束时 3 个 MSBuild NodeReuse 节点，`taskkill /IM MSBuild.exe /F` 后 **0**；cl.exe/g++/ctest 均 0。
- **剩余风险**：①`go2cpp_fiber_growable_stack` 的 ctest 注册缺 `NOT WIN32` 守卫，Windows 会持续报红（既有问题，建议后续加条件跳过）；②工作树 36 项遗留改动被带入同步目录但未提交，不影响本轮结论；③本轮只跑子集，未跑全量/bench，历史全量数字（MinGW 255/259、MSVC 271/275）未重验。
- **结论**：本轮全部改动（OOM/status/公网 TLS/栈保护/warning/宏迁移/CloseKey inline）在 MinGW/MSVC 子集**无功能回归**；唯一失败为既有平台条件失配。
