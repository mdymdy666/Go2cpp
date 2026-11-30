# Windows 能力位 + MinGW 实测（A 阶段 D9，2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `37ec047`；E: 快照 `E:\CodexWorkspace\Go2Cpp`。工具链 MinGW-w64 g++ 13.2（`D:/mingw64-13`）、CMake 4.1.0 + Ninja、Release。
> 口径：`.build-win-verify` 269 条 ctest = **266 passed + 2 failed + 1 skipped**（failed：`scenario-channel-deadlock`、`tunnel_public_tls`；skipped：`p2p_test_p2p_interprocess`，SKIP=77）。**2026-11-28 复验**：`tunnel_public_tls` 重编后 6 checks / 0 failures（ctest passed）；按单条推定全量为 267 passed + 1 failed + 1 skipped（未全量复跑）。
> 能力位宏（`include/go2cpp/platform/compiler.hpp`）：MinGW 下 `GO2CPP_PLATFORM_WINDOWS=1`、`GO2CPP_CC_MINGW=1`、`GO2CPP_HAS_POLL=0`、`GO2CPP_CPU_SUPPORTS=0`、`GO2CPP_PID_T_DEFINED=1`。

### app
- 能力位：`GO2CPP_APP_TESTS` 仅 `GO2CPP_WITH_APP AND NOT WIN32` 生效（`cmake/Go2CppApp.cmake:109`），Win 不建业务用例；`libgo2cpp_app.a` 可编，`win32_errno.hpp` 提供 errno 兼容宏。
- 降级：Windows 只编库、无运行期分支；缺业务用例是 A 🟡 的唯一原因。
- MinGW：269 中 app 相关仅 `app_frame_bits` 1 条 passed（Linux 侧 214,597 checks 未在 Win 复跑）。
### debug
- 能力位：`DebugServer` 走 `platform-unsupported`（`src/debug/debug_server.cpp:17-45`，socket/POSIX 信号）；`GO2CPP_DIAGNOSTIC` 默认 OFF（`cmake/Go2CppOptions.cmake:91`、`cmake/Go2CppModules.cmake:504-507`）。
- 降级：`go2cpp_debug`/`debug_event` 库与 dump/replay 可用；DebugServer 直接返回 `PlatformAbilityError`，不静默成功。
- MinGW：269 中 `go2cpp_debug_*` 等 6 条全部 passed。
### distributed
- 能力位：CMake 平台门禁 `cmake/Go2CppDistributed.cmake:157-162`；`metadata_store`/`coordinator_snapshot` 的 POSIX 文件锁与 `fsync` 仅非 Win，`trace` 依赖 Win 默认关闭的 `go2cpp_rpc`。
- 降级：WAL 用 CRT `_commit`（`metadata_store.cpp:375-380`），无文件锁；Windows 少 3 条 ctest。
- MinGW：269 中 `distributed_*` 11 条全部 passed。
### io
- 能力位：`go2cpp_io` 库在 43 `.a`；默认后端 Linux=epoll、Windows=wsa_poll（`src/network/io_backend.cpp` 的 `DefaultBackendName()`），Win 无 epoll/eventfd。
- 降级：网络后端经 `GO2CPP_HAS_POLL` 路由（MinGW=0，见 network 节）；无异步文件 IO。
- MinGW：269 中 `go2cpp_io_backend_*` 3 条全部 passed。
### media
- 能力位：X11/SDL2/ALSA 后端在 Win 全为 0（无头/无库），3 个非 Win 测试不注册（`cmake/Go2CppMedia.cmake:187`）。
- 降级：采集/渲染走合成源与 headless；`platform-unsupported` 不假装成功。
- MinGW：269 中 `media_*` 17 条（14 基础 + `media_cross`/`media_a2_mixed`）全部 passed。
### net
- 能力位：`libgo2cpp_net_addr.a`（NetAddr/FEC 控制器），`src/net/fec_controller.cpp` 无 POSIX 依赖，报告 0 处 Windows 断言。
- 降级：无平台降级路径（纯算法模块）。
- MinGW：269 中 `go_api_net` 1 条 passed。
### network
- 能力位：`wsa_poll` 后端存在（`docs/reports/t3/module/network.md:62`）；`io_backend_wsa_poll.cpp` 按 `GO2CPP_HAS_POLL` 路由（`:60/216/341`），MinGW 下 `GO2CPP_HAS_POLL=0`（`compiler.hpp:288-293`）→ `select` 回退，MSVC 为 1。
- 降级：select 受 `FD_SETSIZE=64` 限制（D15 回归用例已覆盖第 65 个 fd）。
- MinGW：269 中 `go2cpp_network_*` 4 条全部 passed。
### os
- 能力位：进程后端按平台分 TU，Win=`src/os/proc_win.cpp`（`cmake/Go2CppModules.cmake:344`）。
- 降级：`shm` 为 Windows 桩且 `RequiredBytes` 契约与 POSIX 不一致（`os.md:30`，P3）；普通文件异步 IO 不支持。
- MinGW：269 中 `go2cpp_os_*` 4 条全部 passed。
### p2p
- 能力位：`SocketHandle` 已修（Windows 64 位 `SOCKET` 不截断，`p2p.md:334-337`）；`p2p_test_p2p_interprocess` Win 显式 SKIP（`cmake/Go2CppP2P.cmake:116`，fork 依赖）。
- 降级：跨进程用例 Windows 不跑；UDP 换绑仅验证 send 路径（P3）。
- MinGW：269 中 `p2p_test_*` 11 passed + 1 skipped。
### path
- 能力位：仅 `_WIN32` 预定义分支（`filepath.hpp:96-109`）；`CleanWindows`/`WalkRecursiveWin`/弱 canonical 已随 verify 快照真机编译。
- 降级：Windows 分支未与 Go `filepath.Clean` 对拍（`path.md:32` D2）。
- MinGW：269 中 `go2cpp_path_*` 3 条 passed。
### platform
- 能力位：MinGW `GO2CPP_HAS_POLL=0`、`GO2CPP_CPU_SUPPORTS=0`、`GO2CPP_PID_T_DEFINED=1`（`compiler.hpp:268-300`）；`WaitFd`/`SetNonBlocking` 恒 `-1 + ENOTSUP`（`file_io.hpp:272/195`），`readv`/`writev` 恒 `-1 + ENOSYS`（`net_types.hpp:328/334`）。
- 降级：无 eventfd/`recvmmsg`/`MSG_ERRQUEUE`；D9/D10 `Send/Recv` 的 `int` 截断为 Windows-only P1（`net_types.hpp:733/742`）。
- MinGW：269 中 platform 相关 5 条（`go2cpp_platform_test`/`_api_gaps`/`_cross`/`resilience_platform`/`error_platform_ability`）全部 passed。
### rd_net
- 能力位：`event_loop.cpp` 有整段 Windows 分支（`:700-1378`）；Win `SO_REUSEADDR` 语义与 POSIX 不同（`rd_net.md:54`）。
- 降级：多实例绑同端口需显式 `reuse_address=true`；无 TLS/DNS 缓存。
- MinGW：269 中 `rd_net_*` 7 条全部 passed。
### rpc
- 能力位：WebSocket 用例 `TARGET go2cpp_network AND NOT WIN32`（`cmake/Go2CppRpc.cmake:122`）；`caller_read` 在 Win 强制 false（`src/rpc/client.cpp:180-184`，规避 Windows 挂死）。
- 降级：Win 非 pollable 传输改独立读线程；wss/websocket 平台不适用。
- MinGW：269 中 `go2cpp_rpc_*` 5 条全部 passed。
### storage
- 能力位：KV/SST/WAL 的 `_WIN32` 适配已放行（`cmake/Go2CppKv.cmake:25`）；`SyncDirectoryPath` 在 Win 被 `#if !defined(_WIN32)` 排除（`src/storage/kv.cpp:786-791`，P2 R4 未修）。
- 降级：Windows 目录项不 fsync（崩溃窗口可能回滚），数据刷盘走 `_commit`。
- MinGW：269 中 KV 相关 9 条（`go2cpp_kv_*` 等）全部 passed。
### tunnel
- 能力位：`go2cpp_tunnel` 库 + Schannel 后端（约 1,322 行零测试）；Linux 用 splice，Win 回退用户态中继（`server.cpp:1519-1526`）。
- 降级：TLS 能力位已定性 → `.build-win-verify` 重编后 `tunnel_public_tls` **6 checks / 0 failures**（2026-11-28，ctest passed、exe rc=0），A 列升 ✅；Schannel 约 1,322 行零测试仍记 P2（不阻塞 A 列）。
- MinGW：269 中 tunnel 3 条 = 3 passed（`tunnel_public_tls` 由 `2a95d78` 跨平台 `SetEnv/UnsetEnv`/`_putenv_s` 修复，旧 `LastTestsFailed.log:251` 系未重编二进制）。
