# Windows 主机侧构建与测试验证（MinGW，2026-11-27）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 1. 环境
- 源码真树：WSL `/UserData/CodexWorkSpace/Go2cpp`，HEAD `8889c9b`，工作树仅未跟踪 `scripts/run_tunnel_pair.py`。
- Windows 快照：`E:\CodexWorkspace\Go2Cpp`。同步命令 `rsync -a --delete --exclude=.git --exclude=.build-* --exclude=.dsh_tmp`（先 `-n --itemize-changes` dry-run）：共 55 项删除，全部为 E: 侧历史垃圾文件/旧布局残留（含 `""`、`;`、`*.obj`、`READ-ME-FIRST.md` 等），**不含 `.build-*`**（7 个旧构建目录均保留）；`CMakeLists.txt` 两侧 sha256 一致 `4057d572…`。
- 工具链：CMake（`D:\Program Files\CMake\bin`）、Ninja（`D:\mingw64-13\mingw64\bin`）、MinGW-w64 GCC **13.2.0**（`D:\mingw64-13`）；另有 GCC 8.1.0（`D:\MinGW_win64`），不可用（见 §2）。
- 配置：`-G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON`；OpenSSL 未找到 → TLS transport OFF（TlsTransport 桩）；tunnel TLS 走 Windows Schannel。

## 2. 配置与构建
- 按要求先用 `D:\MinGW_win64\...\g++.exe`（8.1.0）配置：**成功**（6.5s）。
- 构建（8.1.0）失败于 `src/reflect/json.cpp` / `src/reflect/codec.cpp`：`'std::chars_format' has not been declared`、`no matching function for call to 'from_chars(..., double&)'` —— GCC<11 的 libstdc++ 无浮点 `<charconv>`。属工具链能力不足，非源码缺陷。
- 最小修正（**只改 CMake 参数，未改源码**）：`-DCMAKE_C_COMPILER/-DCMAKE_CXX_COMPILER` 指向 `D:/mingw64-13/mingw64/bin/{gcc,g++}.exe`（13.2.0），删除并重建 `.build-win-verify`。
- 结果：configure 5.0s 通过；`cmake --build .build-win-verify -j8` **937/937 目标成功，exit 0**，0 error；仅 warning（`-Werror` 未全局启用），如 `-Wsign-compare`、`__readgsqword` 的 `-Warray-bounds`（系统头）。

## 3. 测试统计（`ctest --test-dir .build-win-verify --output-on-failure -j8`）
- 注册 **269**，通过 **266**，失败 **2**，跳过 **1**（`p2p_test_p2p_interprocess`，需多进程 POSIX）；通过率 **98.9%**（ctest 显示 99%），总耗时 170.1s。
- 失败 1：`scenario-channel-deadlock`
  - 输出：`/bin/bash: E:/CodexWorkspace/Go2Cpp/tests/scenarios/channel_deadlock/run_channel_deadlock.sh: No such file or directory`
  - 根因：PATH 中 `bash` 首先解析到 `C:\Windows\System32\bash.exe`（WSL），无法访问 `E:` 路径；且本构建未产出 `go2cpp_channel_deadlock.exe`（检查为 `DEMO_MISSING`）。
  - 复跑：用 Cygwin bash 直接执行脚本仍 `FAIL: 缺少 .../go2cpp_channel_deadlock`（exit 1）。定性：**环境/构建目标缺失**，非源码逻辑失败。
- 失败 2：`tunnel_public_tls`
  - 输出：`checks=6 failures=1`，`FAIL tests/tunnel/test_public_tls.cpp:80: tls`。
  - 根因：`TestEnabledAllPorts()` 在 Windows 用 `#if !defined(_WIN32)` 跳过 `setenv("GO2CPP_TUNNEL_TLS","1")`，但第 80 行仍 `CHECK(tls)`；默认 TLS 为 false（case1 已通过）。定性：**测试自身 Windows 适配缺陷（P2）**，非运行时回归。

## 4. TLS / wss 专项
- `go2cpp_tls_alpn_test`：**构建成功**（`go2cpp_tls_alpn_test.exe` 存在）。ctest 未注册该用例——`cmake/Go2CppTests.cmake:597` 限定 `UNIX AND openssl`。直接运行输出：`[tls-alpn] 连接失败`、`[tls-alpn] failures=0`、exit 0（无 `openssl s_server` 对端；不崩、错误信息明确）。
- `go2cpp_rpc_websocket_test`：**未构建**。`cmake/Go2CppRpc.cmake:122` 为 `if (TARGET go2cpp_network AND NOT WIN32)`，注释说明该测试依赖 `AF_UNIX socketpair`，Windows 无此能力。
- wss 行为：`include/go2cpp/rpc/websocket_transport.hpp:475-481`，`_WIN32` 下 `Connect` 直接返回 `StatusCode::kUnimplemented("wss: TLS bridge requires POSIX socketpair")`，不进入 TLS/WS 握手。Windows 侧无可执行测试入口，本轮仅有静态证据，**未做运行时验证**。

## 5. 与旧数据对比
| 数据源 | 总数 | 通过 | 失败 | 跳过 |
|---|---|---|---|---|
| MSVC（旧） | 275 | 271 | 4 | — |
| MinGW（旧） | 259 | 255 | 4 | — |
| **本轮 MinGW GCC 13.2.0** | **269** | **266** | **2** | **1** |
- 总数 259→269（+10）：快照同步到 WSL HEAD `8889c9b`，测试清单随源码更新。
- 失败 4→2，且两条均为环境/测试适配问题（bash 解析 + demo 缺失；test_public_tls Windows 分支），未见源码回归迹象；MSVC 本轮未复跑。

## 6. 结论
- 结论：**部分完成**。MinGW GCC 13.2.0 下配置/构建全绿（937/937），全量 ctest 266/269（1 跳过），剩余 2 个失败已定位到环境与测试适配，不阻塞 Windows 主机侧可构建/可测试结论。
- 遗留：①GCC 8.1.0 不可作为本仓库 Windows 工具链（浮点 `<charconv>` 缺失）；②`go2cpp_rpc_websocket_test`/wss 无 Windows 的运行入口，仅静态确认 `kUnimplemented`；③MSVC 本轮未跑。
- 证据：`E:\CodexWorkspace\Go2Cpp\.build-win-verify`（保留）；WSL 真树仅新增本报告，`git status` 除 `?? scripts/run_tunnel_pair.py` 外无变化。
- 补充（批次 2a，2026-11-27）：Windows 全库目标覆盖（67 口径）详见 [windows-coverage-2026-11-27.md](windows-coverage-2026-11-27.md)（基线 52/67；本批修复 5 处 `-Werror` / 3 个 TU 后 **60/67**，56 个库目标 **55 成功**，仅 `storage` 缺 sqlite3.h；`migration_format` 的 install 导出缺陷已修（Windows 重配不再失败），但该目标为 **POSIX-only**（`elf.h`/`dlfcn.h`），MinGW 不可编，**61/67 不成立**，仍为 60/67）。
