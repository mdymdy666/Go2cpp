# Windows 侧统一跑批（MinGW + MSVC）验证（2026-11-25）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **真树** `/UserData/CodexWorkSpace/Go2cpp`（非 `E:\CodexWorkspace\Go2Cpp` 旧副本）；分支 `feat/isolated`；HEAD `06dfd5c8`（`git log -1`，含 C1 `f446047` / C2 `a1fdbfe` / B2 `b6937a2`）。
- **同步**：rsync 真树 → `E:\CodexWorkspace\Go2Cpp-sync`（28 文件/11 新增；排除 `.git`、`build*`、`.build*`、log/temp），沿用既有 `build-mingw13b`（MinGW Makefiles）与 `build-msvc`（VS 2022）缓存。
- **MinGW 构建**：`cmake --build build-mingw13b -j4 -- -k` → rc=2、81s；**6 个 tunnel 目标链接失败**（tunnel-server/tunnel-client/go2cpp_tunnel_test/go2cpp_tunnel_api_test/go2cpp_mux_session_test/bench_tunnel），根因 `undefined reference to __imp_Cert*/AcquireCredentialsHandleA/InitializeSecurityContextA`：C1 仅用 `#pragma comment(lib, "secur32.lib"/"crypt32.lib")`（`src/tunnel/tls_schannel.hpp:55-56`，只对 MSVC 生效），`cmake/Go2CppTunnel.cmake` 未给 MinGW 加 `-lsecur32 -lcrypt32`（其 :66 注释仍写「不调用 SSPI」）。其余 200+ 目标重建成功（`go2cpp_tests.exe` @18:22）。
- **MinGW 跑批**：`python scripts/run_platform_tests.py --build-dir ...\build-mingw13b --suffix .exe --jobs 4` → **pass=202 skip=10 fail=0 total=212**（136s）；总数比 Linux 262 少 50（6 个 tunnel 目标链接失败 + 44 个 Windows 构建不含的 Linux-only/示例目标）。
- **MSVC 构建**：`cmake --build build-msvc --config Release -j4 --target go2cpp_tunnel tunnel_server tunnel_client go2cpp_tunnel_test go2cpp_tunnel_api_test go2cpp_mux_session_test bench_tunnel` → **rc=0、28s、0 error**；产物 @18:26（`#pragma comment` 在 MSVC 生效，链接通过）。
- **MSVC 跑批**：同脚本（`--build-dir ...\build-msvc\Release`）→ **pass=205 skip=12 fail=1 total=218**（263s）。唯一 FAIL `tunnel-server.exe`（token=00e6cd… rc=1）。
- **fail 定性：非产品失败（跑批判定/Windows 管道缓冲）**。`run_platform_tests.py` 的 `run_server_special` 起 server 2s 后 terminate，以输出含 listen/control 或 rc∈{0,-15} 判绿；Windows 上 stdout 管道全缓冲、TerminateProcess rc=1 → 误判。手工探针（固定端口、sleep 2.5s）确认 control 端口 **listening=True**（stdout 空、rc=1），与判定逻辑一致。
- **C1（Windows TLS）**：实现未闭环。①MinGW 链接失败（见上）；②MSVC 链接通过，但 CLI 仍被 `_WIN32` 守卫拒绝：`tunnel-server.exe --tls` → rc=2「--tls* 仅在 POSIX 构建可用（Windows TLS 未实现）」（`src/tunnel/server_main.cpp:449-455`、`client_main.cpp:283-287`）；③`tests/tunnel/run_pair.py --tls` 硬编码拒绝（`:586`，rc=2）；④绕过 CLI 设 `GO2CPP_TUNNEL_TLS=1`+证书可进入 Schannel 路径，但报 `CryptAcquireContextW(server key) failed: 5/5`（沙箱 CAPI 限制，`tls_schannel.hpp:419/427`），明文连接收到 EOF——**E2E 不通过**，与 C1 提交自述「E2E NOT verified / ~1-1.5d remaining」一致。
- **C2（ACL/多租户）**：MSVC `go2cpp_tunnel_test.exe` → **rc=0、checks=5,501,114 failures=0**（含「16. C2 ACL 配置校验」）；`run_pair.py` 带 `--token` 明文配对 **PASS rc=0**（server/client 正常注册、公网 200 透传）。MinGW 侧因链接失败未覆盖。
- **清理**：删除 `.tls_probe` 临时证书与构建日志；`taskkill` 清理 3 个残留 MSBuild，复查构建/测试进程 **0**；未 commit，只写本文件。
- **结论**：MinGW 跑批 202/202 绿（fail=0，但缺 6 个 tunnel 目标）；MSVC 跑批 205 pass/1 fail（fail 为脚本判定问题，非产品）；**C1 端到端不通过（MinGW 链接缺库 + CLI 未接线）**，C2 单测与明文配对通过。A1 收口前需补 MinGW `-lsecur32 -lcrypt32` 与 CLI/脚本 `--tls` 的 Windows 分支。
