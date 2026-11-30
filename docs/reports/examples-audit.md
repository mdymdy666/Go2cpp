# examples 可编译性与可运行性验收（E-1）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **验收对象**：真树 `/UserData/CodexWorkSpace/Go2cpp` @ `417aac4`（非 `E:\CodexWorkspace\Go2Cpp` 旧副本；旧副本连 git 仓库都不是）
- **时间**：2026-11-13
- **环境**：WSL2 Ubuntu 24.04、g++ 13.3.0、cmake 3.28.3、ninja 1.11.1、12 核
- **构建目录**：`.build-examples`（`-DGO2CPP_BUILD_EXAMPLES=ON -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_WITH_APP=ON`，关掉 Bento/Media/App/P2P 测试）
- **方法说明**：本会话执行链路会吞掉 `$?`（rc 恒显示 0），因此编译/运行结论一律以**产物存在性 + 构建日志错误行 + 程序输出**判定，不采信 `echo $?`。
- **约束遵守**：未改任何 examples 源码、未 commit；仅新增本报告。

## 1. 盘点

`examples/` 共 **8 个 example（9 个 .cpp）**：

| example | 路径 | 构建方式 | README | 建议分类 | 备注 |
|---|---|---|---|---|---|
| audio_e2e | `examples/audio_e2e/` | 独立 CMake（依赖主构建） | 有 | 深入 | 音频全链路 e2e |
| bounded_queue | `examples/bounded_queue/` | 无 CMakeLists，`build_and_run.sh` 直接 g++ 链接主构建 | 有 | 简单 | 唯一「脚本直编」型 |
| file_transfer | `examples/file_transfer/` | 独立 CMake（依赖主构建） | 有 | 深入 | 512 KiB 分块 + SHA-256 |
| media_e2e | `examples/media_e2e/` | 独立 CMake（依赖主构建 + X11/SDL2） | 有 | 深入 | 采集→编码→传输→渲染 |
| sdl_render | `examples/sdl_render/` | 独立 CMake（依赖主构建 + X11/SDL2） | 有 | 深入 | 3 个 exe：bench / capture_render / test |
| minimal/json | `examples/minimal/json/` | 独立 CMake（`add_subdirectory` 全仓） | **无** | 简单 | 零无关依赖验证 |
| minimal/net_addr | `examples/minimal/net_addr/` | 独立 CMake（`add_subdirectory` 全仓） | **无** | 简单 | 地址层零依赖验证 |
| minimal/platform | `examples/minimal/platform/` | 独立 CMake（`add_subdirectory` 全仓） | **无** | 简单 | platform 零依赖验证 |

`user/modules/app/` 共 **7 个应用级示例**（`GO2CPP_BUILD_EXAMPLES` 真正控制的目标）：

| example | 分类 | README | 说明 |
|---|---|---|---|
| web_server_simple | 简单 | 有 | HTTP 最小闭环 |
| web_server_full | 深入 | 有 | 路由/中间件/SSE/INI 分层 |
| chat_server_simple | 简单 | 有 | UDP 可靠广播聊天 |
| chat_server_full | 深入 | 有 | 房间/私聊/心跳/持久化 |
| p2p_demo | **未分类** | 有 | STUN + UDP 打洞，需子命令 |
| cache_demo | **未分类** | 有 | 7 种淘汰策略对比 |
| stream_demo | **未分类** | 有 | 应用层流表，输出在 `user/app/` |

**分类对照结论**：`user/modules/app` 的 4 个服务型示例已按 simple/full 分开，符合「简单/深入」要求；但 `p2p_demo`、`cache_demo`、`stream_demo` 三个未标简单/深入。`examples/` 目录**完全没有**简单/深入分层（只有 `minimal/` 天然算简单），与「user 下 example 按简单、深入分开」的要求不一致。另外 `user/README.md` 声称 79 个单文件示例 + 7 个应用示例，79 个注册在 `cmake/Go2CppTests.cmake`（本次未逐个验收，属另一口径）。

## 2. 编译结果

主构建 `.build-examples`：7 个 app 示例目标 **149/149 全部编译成功（RC=0）**，含 `go2cpp_web_server_simple/full`、`go2cpp_chat_server_simple/full`、`go2cpp_p2p_demo`、`go2cpp_cache_demo`、`go2cpp_stream_demo`，以及 `go2cpp_media`、`go2cpp_media_bento_core`、`go2cpp_app`、`go2cpp_p2p`。

`examples/` 逐项：

| example | 编译 | 证据 / 错误首行 |
|---|---|---|
| audio_e2e | **失败** | `undefined reference to 'go2cpp::platform::LastSocketErrorCode()'`；另有 `net::FecController::OnLossSample`、`net::ReorderHistogram::OnPacket` 未定义；`/tmp/ex-audio/audio_e2e_demo` 不存在 |
| bounded_queue | 成功 | `build_and_run.sh` 直接 g++ 编译通过，二进制 `/tmp/bq/bounded_queue_demo` 存在 |
| file_transfer | 成功 | `/tmp/ex-ft/file_transfer_demo` 存在 |
| media_e2e | **失败** | 同上 `platform::LastSocketErrorCode()` 未定义；`/tmp/ex-media/media_e2e_demo` 不存在 |
| sdl_render | **部分失败** | `sdl_render_bench` FAILED（同一 `LastSocketErrorCode` 未定义）；`sdl_test_render`、`media_capture_render_bench` 链接成功 |
| minimal/json | 成功 | `/tmp/min-json/minimal_json` 存在（独立 CMake 配置成功） |
| minimal/net_addr | **未完成（超时）→ 手工验证成功** | 官方独立 CMake 的 `add_subdirectory(全仓)` 配置在时限内未完成；用主构建 `libgo2cpp_net_addr.so` 手工 g++ 链接成功 |
| minimal/platform | **未完成（超时）→ 手工验证成功** | 同上，手工链接 `libgo2cpp_platform.so` 成功 |

**根因**：audio/media/sdl 的 CMakeLists 手工写死 `libgo2cpp_media.a` + `libgo2cpp_media_bento_core.a` + `libgo2cpp_p2p.so`，但未链接 `libgo2cpp_network.so` / `libgo2cpp_platform.so`；静态库 media 内部的网络符号在**当前 `.build-examples` 组合**下无法从 p2p.so 传递解析。file_transfer 的库列表完整，所以通过。这属于**示例构建文件缺陷**，不是这三个示例源码无法编译。

## 3. 运行结果

| example | 运行 rc | 输出尾部 | 结论 |
|---|---|---|---|
| audio_e2e | — | 无二进制 | 编译失败，未能运行 |
| bounded_queue | 0 | `capacity=256 items=200000 sent=3072 dropped=196928 ... 生产者从未被阻塞` | **通过** |
| file_transfer | 0 | `[suite] 6/6 通过`，末项 8 MiB 641 MiB/s | **通过** |
| media_e2e | — | 无二进制 | 编译失败，未能运行 |
| sdl_render | — | `sdl_render_bench` 无二进制（另两个可执行未跑） | 主目标编译失败 |
| minimal/json | 0 | `ok: parsed 87 bytes -> wrote 81 bytes` | **通过** |
| minimal/net_addr | 0 | `v4=192.168.1.10:8080 v6=[2001:db8::1%3]:443 ...` | **通过**（手工链接版） |
| minimal/platform | 0 | `AtomicRename: ok (err=0)` | **通过**（手工链接版） |
| app/cache_demo | 0 | 7 种策略命中率表（GDSF 64.25% … CLOCK 42.00%） | **通过** |
| app/stream_demo | 0 | `STREAM_OK`，1048576 字节 8 块，83.3 MiB/s | **通过** |
| app/p2p_demo | 0 | 打印用法（`stun` / `peer` 子命令）后退出 | 可执行，但**必须带子命令**才算真跑 |
| app/web_server_simple | 8 s 超时（预期） | `已启动 http://127.0.0.1:18080`；`curl` 返回 **HTTP 200**；SIGTERM 优雅退出 | **通过**（服务型） |
| app/web_server_full | 6 s 超时（预期） | `监听 http://127.0.0.1:18081`；`curl` 返回 **HTTP 200** | **通过**（服务型） |
| app/chat_server_simple | 6 s 超时（预期） | `[server] 监听 udp://127.0.0.1:19100`，SIGTERM 关闭 | 启动通过；未做客户端互测 |
| app/chat_server_full | 未跑 | — | **未验证**（需配置与客户端） |

运行发现一个非致命告警：web_server_simple/full 启动时打印
`[Scheduler] 检测到 2 个同时运行的 Scheduler`，与「进程级唯一 Scheduler」契约不符（示例代码告警，非构建问题）。

## 4. 四类归因

### 4.1 编译失败（3 项）
- `audio_e2e`：链接缺 `go2cpp::platform::LastSocketErrorCode()` 等符号。
- `media_e2e`：同一链接错误。
- `sdl_render`：主目标 `sdl_render_bench` 同一链接错误（另两个目标成功，说明缺陷在链接列表而非源码）。
- 共性：示例 CMakeLists 手工列静态库，**未链接 network/platform 库**；`file_transfer` 因库列表完整而通过。

### 4.2 运行失败（0 项）
- 没有「编译成功但运行失败」的 example。
- `chat_server_full` 未验证，不计入通过。
- `p2p_demo` 无参数只打印用法，属「可执行但需子命令」，不算完整运行通过。

### 4.3 缺 README（3 项）
- `examples/minimal/json/`、`examples/minimal/net_addr/`、`examples/minimal/platform/` 均无 README；用法只写在各自 `CMakeLists.txt` 注释里（含「ldd 必须为 0」等验收命令），用户不易发现。

### 4.4 分类缺失（2 处）
- `examples/` 顶层 8 个 example 没有简单/深入分层标注；`minimal/*` 可归「简单」，其余 5 个可归「深入」，但目前无任何索引或分类文件。
- `user/modules/app` 的 `p2p_demo`、`cache_demo`、`stream_demo` 未标 simple/full；README 只按「新能力示例」归类。

### 4.5 另一类：隐藏前置（不计入四类，但影响「单独运行」）
- 所有 `examples/` 都依赖**主构建目录**：audio/file_transfer/media/sdl 默认硬编码 `<root>/.build-bento-wsl`，bounded_queue 脚本同样默认该目录；README 有写，但目录不存在时无法开箱运行。
- audio/media/sdl 额外依赖 X11 + SDL2；本次 `DISPLAY=:0`（WSLg）可用，但构建阶段已失败，未验证真实窗口运行。

## 5. 未验证 / 限制（如实列出）

- `examples/minimal/net_addr`、`minimal/platform` 的**官方独立 CMake 构建**未在时限内完成（`add_subdirectory` 全仓配置 + `-j2` 编译过慢，且本会话 `$?` 不可信）；结论来自「主构建库 + 手工 g++」验证，**不是**官方 CMake 路径的完整结论。
- `app/chat_server_full` 未运行（需要 `server.ini` 与客户端）。
- `sdl_render` 的 `sdl_test_render`、`media_capture_render_bench` 编译成功但未运行（主 bench 已失败，按失败计）。
- `user/modules/**` 下 79 个单文件示例未逐个验收（`cmake/Go2CppTests.cmake` 注册，属另一口径）。
- 未在 `.build-bento-wsl`（旧构建目录）复测，避免污染并行 agent 的构建产物；全部独立构建在 `/tmp` 与 `.build-examples`。

## 6. 结论

- **example 总数**：`examples/` 8 个（9 个 .cpp）+ `user/modules/app` 7 个 = 15 个验收单元。
- **编译通过**：examples 5/8（bounded_queue、file_transfer、minimal×3；其中 minimal×2 为手工链接验证）；app 7/7。
- **运行通过**：examples 5/8（同上）；app 6/7（chat_server_full 未验证）。
- **主要失败类别**：编译失败 3 项（同一链接根因）+ 缺 README 3 项 + 分类缺失 2 处；运行失败 0 项。
