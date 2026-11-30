# tunnel Windows（MinGW + MSVC）构建与运行验证

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`；验证快照 `4f0b6c6`（20:30 rsync 的 Windows 构建树，含工作树未提交改动），落盘时 `git log -1` = `a2819bd`（20:33 另一 agent 的测试提交，≥ `4eb7af2`）。只读 `src/include/tests`，只写本文件，**未 commit**。

## 构建（0 error）
| 工具链 | 生成器 / 构建目录 | 结果 | 产物（mtime） |
|---|---|---|---|
| MinGW GCC 13.2 | MinGW Makefiles / `build-mingw13b` | rc=0、**errors=0**、22.9 s | `tunnel-server.exe` 4.75 MB @20:30:27；`tunnel-client.exe` 4.63 MB @20:30:29 |
| MSVC 2022 | Visual Studio 17 2022 / `build-msvc` | rc=0、**errors=0**、14.3 s | `Release\tunnel-server.exe` 814 KB @20:30:48；`tunnel-client.exe` 706 KB @20:30:49 |

命令：`cmake --build <dir> [--config Release] -j 8 --target tunnel_server tunnel_client go2cpp_tunnel_test go2cpp_mux_session_test`；复用既有 cache（`GO2CPP_WITH_TLS=OFF`、`GO2CPP_BUILD_TESTS=ON`）。仅 1 条 warning：`server_main.cpp:176 EnvOrEmpty 未使用`。

## 明文（一条命令）
`python tests/tunnel/run_pair.py --build-dir E:\CodexWorkspace\Go2Cpp-sync\build-mingw13b --mingw-bin D:\mingw64-13\mingw64\bin`
→ **PASS 0.55 s**：control=55745、public=55746、local=55744；`GET /shop/ -> 200`（curl 0.03 s，body `tunnel-pair-ok`），未知路径 404 正确透传；两端由 launcher 终止（rc=1 属预期）。

## TLS fail-closed（不是假加密）
- `run_pair.py --tls` → **returncode=2**：`FAIL --tls 仅支持 Linux 构建（Windows 侧 TLS 未实现，见 docs/reports/t3/tunnel-tls.md）`。
- CLI：`tunnel-client --tls`、`tunnel-server --tls --tls-cert ...` 均 **rc=2**：`--tls* 仅在 POSIX 构建可用（Windows TLS 未实现，拒绝静默降级为明文）`。
- 绕过 CLI 直接设 env：`GO2CPP_TUNNEL_TLS=1` 起 server（启动 OK），明文 TCP 连接 control → **EOF(0B)**（accept 后立即关闭，不返回任何明文数据）；client 带 `GO2CPP_TUNNEL_TLS=1` → 5 s 后 `registrations=0`、`GET /t4tls/ -> 404`，同 server 的明文对照 client 正常注册（`t4plain`）。
- 代码：`src/tunnel/net.cpp:1026`（WinClientTlsRequired）、`:1315`（Dial fail-closed）、`:1768`（Accept fail-closed）、`:943`（`Windows TLS 未实现...` 稳定错误文本）。

## 1000 并发 + 线程数（Windows 侧，psutil `Process().num_threads()`）
- **1000 并发 = 8 client × 125（每个独立 asyncio 本地目标，避开 Python listen 队列约 200 的上限）：200=1000/1000（100.0%）**，耗时 24.12 s；**server 峰值 6032 线程**，8 个 client 合计峰值 **6066 线程**；压力结束 1 s 后回落到 38 + 8×9。
- 单 client / 单目标 1000 并发：**200=404/1000（40.4%）**，失败 589 笔全为 `local service unreachable: connect 127.0.0.1:<port>: Connection refused`（本地目标 accept 队列溢出，非 tunnel 协议错误），另 7 笔 `RemoteDisconnected`（server public listen backlog=512，`src/tunnel/net.hpp:251`）；server 峰值 6010 线程。
- 100 并发对照：**200=100/100（100.0%）**，0.52 s；server 峰值 610、client 609 线程。

## 协程回落（T-04 在 Windows 自动回退线程模式）
- 代码：`include/go2cpp/tunnel/server.hpp:177` 的 `#if !defined(_WIN32)` 把 `FiberRuntime`（ucontext）整体排除；`src/tunnel/server.cpp:1303-1304`、`src/tunnel/client.cpp:249-250` 在 Windows 下 `m_fiber_mode=false`，连接走 `Spawn` 每连接线程（`server.cpp` 的 `if (!dispatched && !m_fiber_mode)` 分支）。
- 行为：1000 并发 server 峰值 **6032 线程 ≈ 6.0 线程/连接**（连接 + relay 2 读 + 2 写 + watchdog），100 并发 **610 ≈ 6.1 线程/连接**，随并发线性增长；协程模式应为固定 4 worker（约 10–12 线程），故确认已回落线程模式，不是协程。

## ctest（MinGW 构建目录）
`ctest --test-dir E:\CodexWorkspace\Go2Cpp-sync\build-mingw13b -L tunnel --output-on-failure` → **3/3 passed**（`tunnel` 95.89 s、`mux_session` 0.33 s、`tunnel_api` 0.06 s）；`-R tunnel` 为 2/2（`tunnel`、`tunnel_api`）。

## 结论
Windows 上 MinGW 13.2 与 MSVC 2022 均可 0 error 构建 tunnel 并通过明文端到端；TLS 在 CLI 与 env 两条路径都 fail-closed（rc=2 / 连接立即 EOF / 不注册），不存在假加密。1000 并发在 8 个本地目标分摊时可 100% 成功，但 server 线程数随连接线性增长（约 6 线程/连接、峰值 6032），单目标 1000 并发会先撞本地目标 accept 队列与 listen backlog，属 T-04 线程回落模型的容量上限，非协议缺陷。
