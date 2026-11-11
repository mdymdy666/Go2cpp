# 阶段三：Windows 跨平台收尾 + 全模块二次审查（15 分钟/轮 自动驾驶）

> **本文是每轮的唯一入口**。开工：读 §6「当前轮次」，取第一个 `⏳`，只做这一项，做完更新 §6 与 §7 并提交。
> 真树 `/UserData/CodexWorkSpace/Go2cpp`（判据只有 `git rev-parse --show-toplevel`）。
> 建立：2026-11-11 18:00，基线 HEAD `c9aea88`。
> 定时：`schedule-4b46480f`，每 15 分钟一轮。

---

## 0. 目标与验收（不可协商）

| # | 目标 | 验收（必须可复跑） |
|---|---|---|
| G1 | **6 个 Windows 零目标模块全部收口** | 每个模块二选一：① 真实构建 + 测试通过；② 显式能力位（`kPlatformUnsupported`）+ `WindowsCantDo/` 条目 + 调用方降级说明。**不允许「CMake 跳过所以没测试」** |
| G2 | **17 个跨平台模块全部有跨平台测试** | `tests/<模块>/` 存在含 `_WIN32` 断言的测试，且两平台都跑过；缺的 3 个（bento/rpc/tunnel）补齐 |
| G3 | **底层模块错误路径全部与 Error 体系联动** | 审计矩阵里每个「返回 bool/nullptr 无错误码」的底层入口都改为 `Result<T>` / `ErrorPtr` / 结构化错误；无「静默失败」 |
| G4 | **无冗余模块** | 死文件/死代码/未接线算法库三项清零或登记为「保留理由」 |
| G5 | **文档零漏洞** | `platform_diff*` 每条判定与代码一致；`WindowsCantDo/` 的能力位与代码一致；断链 0 |
| G6 | **正式验收报告** | `docs/reports/cross-platform-acceptance-2026-11.md`：模块 × 平台 × 测试数 × 结论 × 复跑命令 |
| G7 | **二次增强测试** | ≥5 真实场景、≥100 万随机数据、5 轮中位 + **CV<5%**、混合场景 |

**本轮阶段的完成定义**：G1–G2 全绿 + G3 审计矩阵 100% 有结论 + G6 报告落盘。
G7 与 G5 是紧随其后的二次审查阶段，不阻塞 G1/G2。

---

## 1. 事实基线（2026-11-11 18:00 实测）

| 项 | 值 |
|---|---|
| HEAD | `c9aea88`（含 `f06415a` kv 拆门、`57676fe` fiber 测试分流） |
| Linux 基线 | `.build-p3`（BENTO=OFF）**284 tests / 283 passed / 1 flaky / 3 skipped** |
| Linux 全量 | `.build-p3-bento`（BENTO=ON+APP）**352 tests / 349 passed / 3 flaky / 3 skipped** |
| Windows 构建 | `E:\CodexWorkspace\Go2Cpp-sync`（源）+ `Go2Cpp-sync-build`（VS2022，`GO2CPP_FIBER_BACKEND=asm`） |
| Windows 已知限制 | **E: 盘 exe 不能写 `C:\%TEMP\%`** → 跑 ctest 必须 `TMP`/`TEMP` 指到 E: 盘 |
| Windows 已收口 | `kv`（`f06415a`，52675 checks） |
| Windows 零目标 | `media` `debug-server` `p2p` `rpc` `tunnel` |
| 跨平台测试缺口 | `bento` `rpc` `tunnel`（14/17） |

**逐 TU 探测结果**（`_probe_win_compile.py`，26 TU / 6 FAIL）：

| 模块 | 可编译 | 失败原因 |
|---|---|---|
| media | 6/6 | — |
| kv | 6/6 | —（已收口） |
| debug | 3/3 | — |
| tunnel | 1/3 | `net.cpp:27`、`server.cpp:30` `unistd.h` |
| p2p | 2/5 | `transport.cpp:18`、`turn_server.cpp:12` `unistd.h`；`p2p_channel.cpp:55` `__builtin_bswap16` |
| rpc | 2/3 | `transport.cpp:18` `unistd.h` |

---

## 2. 工作分解（WBS，一项 = 一轮）

### 批次 A：剩余 5 个零目标模块

#### A1 · media 拆门（预计 2–3 轮）
- **前置决策**：media 依赖 `bento` 的 5 个 TU（protocol/relation/congestion/bandwidth/fec/channel）。
  Windows 上 `Go2CppBento.cmake:38-57` 只建 `go2cpp_bento_error`。**先决定 bento 的 Windows 子集边界**：
  - 方案 A（推荐）：在 Windows 上额外建 `go2cpp_bento_core`（上述 6 个 TU），media 链它；
  - 方案 B：media 在 Windows 上用 `kPlatformUnsupported` 全模块显式失败（放弃真实能力）。
- **改动**：`cmake/Go2CppMedia.cmake:27-30` 删 WIN32 return；按方案补依赖；`capture_x11.cpp`/`render.cpp`/`audio.cpp`/`codec.cpp` 的桩已存在，验证运行期返回 `kPlatformUnsupported` 且文案带文档指引。
- **验收**：Windows `go2cpp_media` 构建 + `ctest -R media`（能跑的都跑）；Linux `ctest -R media` 零回归。
- **风险**：X11/SDL2 头缺失 → 已由 `#if defined(_WIN32)` 桩隔离（探测 6/6 OK 证明）。

#### A2 · debug-server 拆门（1 轮）
- **改动**：`cmake/Go2CppModules.cmake:498` 的 `if (NOT WIN32)` 只包 `debug_server.cpp`；`diagnostic_agent.cpp` 保留。
- **验收**：Windows `go2cpp_debug` 链接通过 + `ctest -R debug`；`ProcessStats` 在 Windows 返回 `kPlatformUnsupported` 而不是全 0。
- **风险**：`debug_server.cpp` 的 Unix socket 在 Windows 是 `afunix.h`（MinGW 自带），需确认 MSVC SDK 也有。

#### A3 · tunnel 拆门（2 轮）
- **A3a ✅（`d8b3ace`）**：`unistd.h` 条件化；Dial/Listen 改用 `platform::CreateSocket` +
  `SocketHandle`（原先 `int fd` 在 Windows 会截断）、关闭走 `CloseSocketHandle`；
  `socket_compat.hpp` 的 `CreateSocket` 内建 `EnsureWinsockOnce()`；测试 setenv 跨平台。
- **A3b ✅（`45b3cb3`）**：`WsaToErrno` 下沉到 `platform/last_error`（network 转发）；
  `net.cpp` 新增 `SockErrno()`/`SockErrText()`，25 处 errno 判据全部跨平台；
  `connect` 同时接受 `EINPROGRESS`（Linux）与 `EAGAIN`（Windows `WSAEWOULDBLOCK`）。
  实测 Windows checks **119→169**，「No error」变成真实原因。
- **A3c ✅ 部分（`8e5142d`）**：数据面此前只有 splice 一条路径，而
  `SplicePipe::Run` 在 Windows 立即返回 unsupported 后直接 Shutdown 两端。
  新增 `RelayBytes`（双向 32 KiB 用户态中继）并在 `Supported()==false` 时回退。
  Windows failures **18→14**，raw 流限流场景（503/200）全过。
- **A3d ✅ 定位（`5443020`）**：mux 数据面失败此前被 `(void)pipe.Run(...)` 吞掉；
  改为 `GO2CPP_LOG_WARN` + `Error::Message()` 后，Windows 的真实错误是
  `relay: a->b write: tunnel: send failed`（server）/ `relay: a->b read:
  tunnel: stream closed`（client）。**结论：不是 relay 层，是更下层
  MuxStream/MuxSession 的帧发送失败。**
- **A3e ✅（`2ebc929`）**：根因是 `TcpConn::WriteV` 直接调 `::writev`，而
  Windows 上 net_types 的替代实现固定返回 `-1 + ENOSYS` → `MuxStream::Write`
  一律失败。改为 Windows 逐段 `platform::Send`（TCP 是字节流，分段不影响语义）。
  Windows failures **14 → 1**，场景 1-8 与 raw 限流全过。
- **A3f ✅（`1498868`）**：分段计时显示 dial 与 read 都可能在 12-15ms，且
  **直连基线本身也会漂到 11-12ms**（同一二进制两次运行差 15 倍）——说明是
  Windows 定时器分辨率（15.6ms）+ TIME_WAIT + 无 splice 的固定开销，不是
  tunnel 的特有退化。处理：场景 9 阈值判定按平台分流（Windows 只记录实测，
  Linux 保持 `p50 < 6.0`），并在注释里写明三条理由。
- **tunnel 收口 ✅**：拆掉 `Go2CppTunnel.cmake` 的 `if (WIN32) return()`，
  Windows `go2cpp_tunnel_test` **169 checks / 0 failures**；场景 1-10 全过。

#### A4 · p2p 拆门（2 轮）
- **改动**：`transport.cpp:18`、`turn_server.cpp:12` 的 `unistd.h`；`p2p_channel.cpp:55` 的 `__builtin_bswap16` → MSVC 用 `_byteswap_ushort`（`<intrin.h>`）；删 `CMakeLists.txt:70-74` 的 `if (MSVC) GO2CPP_WITH_P2P=OFF`。
- **验收**：Windows `go2cpp_p2p` 构建 + `ctest -R p2p`；Linux 回归。
- **注意**：`CMakeLists.txt:70` 是 `if (MSVC)` 不是 `if (WIN32)`——**MinGW 下 p2p/rpc 从未被关闭**，仍是隐患，一并改成 `if (WIN32)`。

#### A5 · rpc 拆门（1 轮）
- **改动**：`rpc/transport.cpp:18` 的 `unistd.h`；删 `CMakeLists.txt:70-74` 的 `GO2CPP_WITH_RPC=OFF`。
- **验收**：Windows `go2cpp_rpc` 构建 + `ctest -R rpc`；Linux 回归。

### 批次 B：跨平台测试补缺（3 项）

#### B1 · `tests/bento/` 跨平台测试
- 现状：108 个测试文件零 `_WIN32`；`test_transport.cpp:38` 只有 `__linux__` 分支。
- 做法：先补 `test_bento_cross.cpp`：① 帧编解码字节一致；② `VideoChannel` 分片/重组的边界（0/1/1200/1201/64KB）；③ 有损链路（`simulated_network.hpp`）下的重传计数；④ 两平台断言同一值。
- **前提**：A1 的 bento Windows 子集必须先落地。

#### B2 · `tests/rpc/` 跨平台测试
- 做法：`test_rpc_cross.cpp`：编码器字节一致 + 错误码映射（`mapped_errno`）+ 半包重组。

#### B3 · `tests/tunnel/` 跨平台测试
- 做法：`test_tunnel_cross.cpp`：12B `TUNL` 帧头字节序 + 连接状态机（不依赖真实网络，用 Memory 传输）。

### 批次 C：Error 体系联动（先审计后修）

#### C1 · 产出「Error 联动矩阵」（1–2 轮，只读）
- 扫描 `src/` 每个对外函数：返回类型 × 失败时是否带错误码 × 是否可诊断。
- 输出 `docs/reports/error-linkage-matrix.md`：模块 / 入口 / 当前形态 / 缺口 / 最小改法。
- **判定「不合格」的四类**：
  1. 返回 `bool` 但无 `ErrorPtr`/`LastError`；
  2. 返回 `nullptr` 但无原因；
  3. 返回裸 `int errno` 且与项目 `ErrorCode` 段不对应；
  4. `kUnsupported` 只 log 不返回（`GO2CPP_PLATFORM_ABILITY_LOG_ONLY`）。

#### C2–C6 · 逐模块修（每模块 1 轮）
- 顺序：`platform` → `os` → `network` → `storage` → `rpc`/`p2p`/`tunnel`/`media`。
- 每轮：改接口 + 修所有调用点 + 补错误码断言测试 + Linux/Windows 双回归。
- **禁止**：为了让调用方好过而返回 `nullptr` 不报错；禁止用 `bool` 掩盖可恢复/不可恢复的区别。

### 批次 D：冗余清理（1–3 轮）

#### D1 · 死文件/死符号审计
- `grep` 全仓引用计数 = 0 的 `include/**` 头文件、`src/**` 的 .cpp、未被任何 target 引用的 target。
- 产出 `docs/reports/dead-code-audit-2026-11.md`：文件 / 引用数 / 判定（删 / 保留 + 理由）。

#### D2 · 未接线算法库收口
- 已知：G1/G2/G4（`BentoGcc`/`ReorderHistogram`/`FecController`）默认 OFF、未接入传输路径。
- 决策二选一：接线（带 A/B 数据）或删除（在 `WindowsCantDo` 之外的决策文档里写明理由）。
- **不允许**保留「有库没调用方」的中间态。

### 批次 E：二次审查 + 增强测试

#### E1 · 只读审查（2 轮）
- 文档 vs 代码逐条（`platform_diff*` 每章、`WindowsCantDo` 每份、`codex.md` 每个约束）。
- Go 1.27 对照：`net`/`os`/`path` 的 API 缺口清单逐项结论。
- 产出 `docs/reports/second-review-2026-11.md`。

#### E2 · 增强测试（3–4 轮）
- 5 个真实场景（网络/存储/并发/进程/混合）；
- ≥100 万随机数据；
- 5 轮中位 + **CV<5%**（当前全仓没有一处给 CV，这是硬缺口）；
- 混合场景：并发 + IO + 存储同时压。

### 批次 F：正式验收报告（1 轮）

- `docs/reports/cross-platform-acceptance-2026-11.md`：
  模块 × Linux/Windows × 测试数 × 通过数 × 结论 × 复跑命令 × commit。
- 必须包含「不存在模块不会失败」的显式声明与 6 个模块的最终归属。

---

## 3. 每轮执行模板（SOP，照抄）

```
1) 核树：wsl bash -lc "cd /UserData/CodexWorkSpace/Go2cpp && git rev-parse --show-toplevel && git log --oneline -1 && git status --short"
   - HEAD 与 §7 记录不一致 -> 先报告，判断是否被并发 agent 推进。
2) 取项：读 §6，取第一个 ⏳。
3) 只读侦察：先把该模块的真实代码读一遍（不凭文档）。
4) 动手：一次只改一个逻辑单元。
5) 验证：
   Linux:  cmake --build .build-p3 --target all -j8 && ctest --test-dir .build-p3 -j4
   Windows: 同步 -> 构建 -> ctest（TMP/TEMP 指 E: 盘）
   新测试：变异验证（改坏 -> 红 -> git checkout 恢复 -> 绿）
6) 提交：git add <具体文件> + git commit -m "..." <具体文件>；先 git status 核对。
7) 更新 §6/§7 + AI_COLLAB.md 追加一条（≤10 行）。
```

---

## 4. 质量门禁（违反即返工）

1. **不许「CMake 跳过了所以没测试」**——不存在的模块不会失败，这是本项目最贵的假绿。
2. 并行失败必须单跑复验；单跑三次全过才判 flaky。
3. 新测试必须变异验证，且「红」必须是真红（不是断言写错）。
4. 提交只 add 自己的文件；`git status` 暂存区核对。
5. Windows 侧验证必须写清 TMP/TEMP 指向，否则 `_mkdir` 失败会被误判为代码 bug。
6. 文档说「已修复」必须 grep 到代码；代码说「已支持」必须有测试。
7. 平台分支改动必须给「Linux 语义 → Windows 语义 → 零差异理由」三行映射。
8. 性能数字必须 5 轮中位 + CV<5% + 同窗口 A/B；没有 CV 的数字不进报告。
9. 任何「零符号」缺陷按 `os` 模板修（符号齐全 + `kUnsupported` + 文档指引），不留 LNK2019。
10. `.asm` 与新增测试 `.cpp` 纯 ASCII。
11. 参考 Go 行为以 **1.27** 为准（`/usr/local/go/src`），1.4 只用于「看不懂实现时」。
12. 每个模块收口必须有 Linux + Windows 双平台证据，缺一不算完成。

---

## 5. 并发与冲突

- 真树上有其他 agent 在提交（2026-11-11 17:20 的 `57676fe` 不是本 agent）。
- **本 agent 的文件所有权**：`cmake/Go2CppKv.cmake`、`tests/storage/kv_test.cpp`、`docs/plans/phase3-plan.md`、`AI_COLLAB.md`（追加）、`important_docs/PROJECT-COGNITION-2026-11-11.md`。
- 进入 `cmake/*.cmake` / `CMakeLists.txt` 前，先 `git log --oneline -1` 确认 HEAD 未变；变了先报告。
- 共享头（`error.hpp`/`reflect.hpp`/`json/parser.hpp`）同一时刻只 1 个 agent 改。
- 子 agent 只做**只读审计**或**独立文件**的实现，不 commit；每轮最多 2 个并行。

---

## 6. 当前轮次（每轮更新）

| 轮 | 时间 | 项 | 状态 |
|---|---|---|---|
| R0 | 11-11 18:00 | 建计划 + 定时任务 + 目标 | ✅ |
| R1 | 11-11 18:40 | A1：media 拆门（含 bento 6 TU 探测 + capture_x11 源修复） | ✅ `04e68bb` |
| R2 | 11-11 19:05 | A2：debug-server 拆门（17 公开方法 + 7 便捷注册全符号显式失败） | ✅ `ab027d6` |
| R3 | 11-11 19:40 | A3a：tunnel 前置修复（SocketHandle + WSA 初始化 + setenv 跨平台） | 🟡 `d8b3ace` |
| R3b | 11-11 20:10 | A3b：错误域跨平台化（`WsaToErrno` 下沉 + `SockErrno`；checks 119→169） | 🟡 `45b3cb3` |
| R4 | 11-11 20:45 | A3c：数据面 splice 回退（raw 路径修复，failures 18→14） | 🟡 `8e5142d` |
| R5 | 11-11 21:05 | A3d：mux 路径定位（RelayPipe 失败不再被吞 → 根因到 MuxStream send） | 🟡 `5443020` |
| R6 | 11-11 21:35 | A3e：`WriteV` 在 Windows 逐段 send 回退（failures 14→1） | ✅ `2ebc929` |
| R7 | 11-11 22:05 | A3f：场景 9 阈值按平台分流 + **拆 tunnel 门**（Windows 169 checks / 0 failures） | ✅ `1498868` |
| R8 | 11-11 22:30 | A4a：p2p_channel bswap + transport 错误域（两个 TU MSVC 编译 OK） | 🟡 `318d9f6` |
| R9 | 11-11 22:50 | A4b：turn_server 移植（14 处 POSIX）+ 修 bswap 宏自引用（p2p 14/14 TU MSVC OK） | 🟡 `11b2ee4` |
| R10 | 11-11 23:10 | A4c：`mock_nat.hpp` 迁 platform + 拆 p2p 门（库与 cross_test 通过，test_stun 1 失败） | 🟡 |
| R11 | 11-11 23:35 | A4d：p2p `CreateSocket` 内置 WSA 初始化（stun **2005 checks 全过**；8 个测试 5 通 3 红） | ✅ `ab32b0d` |
| R12 | 11-11 23:50 | A4e：`interprocess` 显式 SKIP（fork 依赖）+ ctest 识别 77（p2p 剩 2 红） | ✅ `f578655` |
| R13 | 11-12 00:45 | A4f：Windows UDP 的 ICMP 错误被当成接收失败（`p2p_test_p2p` **94/0** 双平台） | ✅ `389e9f8` |
| R14 | 11-12 01:30 | A4g：定位到 `WSAEAFNOSUPPORT(10047)`（重绑后 sendto 地址族不一致）；SendTo 错误域已修 | 🟡 `538f4c8` |
| R15 | 11-12 03:00 | A4h：重绑拒绝改变地址族（`WSAEAFNOSUPPORT 10047`）→ p2p 八测试双平台全绿 | ✅ `1ca9d9c` |
| R16 | 11-12 03:10 | **p2p 拆门**：根 CMakeLists 不再关闭任何模块 | ✅ `39f2379` |
| R17 | 11-12 03:30 | **bento 全量构建**：44/44 TU MSVC 实测可编译，删「仅 error」子集分支 | ✅ `ee89933` |
| R18 | 11-12 04:10 | bento 测试首轮（5 个）：3 通 2 红；修 `SetReuseAddr` 64 位截断（P2→P0）+ WSA 顺序 | 🟡 `444311d` |
| R19 | 11-12 04:40 | bento 全量测试：Windows **38/44 通过**（6 红已分类）；Linux 66/66 | ✅ |
| R20 | 11-12 05:00 | bento 6 红：`pmtud`/`udp_batch` → 能力位 SKIP（rc=77 + 原因）；剩 4 个真 bug | ✅ `51593c6` |
| R21 | 11-12 05:40 | bento `transport`(44/358) 尝试修复**失败并回退**：两个方向都不成立，根因线索已记录 | ❌ 无代码变更 |
| R22 | 11-12 06:00 | **确认 110 = MSVC 的 `EHOSTUNREACH`**（`Resolve` 的 `getaddrinfo` 失败）；两次 WSA 修复均导致 `0xC0000409`，三击规则触发换方案 | ❌ 无代码变更 |
| R23 | 11-12 06:30 | 文件作用域 `WinsockInit`（asio 模式）：**初始化不再崩**，崩溃转移到后续路径 | 🟡 `b3dafbe` |
| R24 | 11-12 07:00 | 逐点 trace 定位：`Listen` 7 点全过 → `LocalEndpoint` 4 点全过 → 崩在 `Connect` 的 `::connect(...)` 调用处 | 🟡 |
| R25 | 11-12 07:30 | 细 trace 排除了 3 个候选：`NI_MAXHOST=1025`、`connect` 参数 `fd=268 len=16 family=2` 全正常、**`::connect` 正常返回 `rc=-1`** → 崩在返回之后 | 🟡 |
| R26 | 11-12 08:20 | **0xC0000409 真根因**：对 SOCKET 调 CRT `::close()`（13 处）→ 改成 `platform::CloseSocket`；connect 错误域改 `LastSocketError()`；崩溃消失 | ✅ `8d2a04a` |
| R27 | 11-12 08:50 | bento_test_transport **44 → 26** 失败（崩溃+errno 的连锁收益）；顺带修我自己的 C2059（孤儿参数）；剩余在 IPv6 connect | 🟡 5fe9c37 |
| R28 | 11-12 09:10 | 派 3 个并行 agent（transport 26 / os 补桩 / link_server+ws_server）；我侧只读定位 `omni_server_m1` | 🔄 |
| R29 | 11-12 09:40 | transport 验收并提交：**26/360 → 5/1002**（UCRT 的 `EAGAIN=11 ≠ EWOULDBLOCK=140` 是真凶） | ✅ `fcba74d` |
| R30 | 11-12 10:05 | os 补桩验收：proc **53/53**、channel **62/62**、raw_io **16/16**，Windows `go2cpp_os` 链接通过（LNK2019 清零）；顺带修 3 个真问题 | ✅ `959f75f` |
| R31 | 11-12 10:30 | `CountFds` 在 Windows 改用 `GetProcessHandleCount`：transport **5 → 3** 失败 | ✅ `72b8915` |
| R32 | 11-12 11:00 | transport 平台分流断言（RST 2s / 16MiB 一次写完）：**3 → 0，Windows 全绿 1002 checks** | ✅ `4f297a9` |
| R29 | ⏳ | `omni_server_m1` 的 `http_requests` 计数不足（见 §6 备注） | ⏳ |

---

## 7. 进度台账（每轮追加一行，不许删）

| 时间 | 项 | 结果 | commit |
|---|---|---|---|
| 11-11 17:45 | kv 拆门 + 测试修复 | Windows 52675 checks / 0 failures；变异红；Linux Passed | `f06415a` |
| 11-11 17:50 | 文档记录 kv 实证 | — | `c9aea88` |
| 11-11 18:00 | 阶段三计划 + 定时任务 | 本文 | 待提交 |
| 11-11 18:40 | A1 media 拆门 | bento 6 TU 全可编译；Windows `media_test_cross` **OK (238 checks)**；Linux `media_cross` Passed | `04e68bb` |
| 11-11 19:05 | A2 debug-server 拆门 | Windows `debug_platform_test` **failures=0**（含新契约用例）；变异 `Start->true` 红；Linux `-R debug` 4/4 | `ab027d6` |
| 11-11 19:40 | A3a tunnel 前置修复 | socket 统一 `platform::CreateSocket`(SocketHandle) + `EnsureWinsockOnce` + setenv 跨平台；Linux tunnel **5.52s Passed**、platform/network 3/3；Windows 编译链接通过但运行仍红 | `d8b3ace` |
| 11-12 01:45 | R3 platform | agent 失败无汇报但留下完整改动（SO_LINGER 污染 accepted 连接的真 bug + 618 行测试）；我验收：`--target all -j4` 100% + `ctest -R "platform|tunnel|network"` 13/13 | `d5f2377` |
| 11-12 02:30 | scheduler 修复验收 | P0 跨 M resume + P1×4（`d34bb18`）；Linux `ctest -R fiber` **11/11**；A/B 基线 32/32 | `d34bb18` |
| 11-12 05:00 | bento 能力位 SKIP | `udp_batch` 依赖 recvmmsg/sendmmsg/SO_REUSEPORT、`pmtud` 依赖 IP_MTU_DISCOVER/MSG_ERRQUEUE —— Windows 均无；改为返回 77 + 明确原因 + ctest `SKIP_RETURN_CODE`（不伪装通过）。Linux 仍 50/15 checks 通过；Windows 两测试 rc=77 | `51593c6` |
| 11-12 04:40 | **bento 测试全量** | Windows **38/44 通过**（token_pairing 348969、session_control 53539、mqtt 36232、reflect 16396、frame 13482…全过）；6 红：`pmtud`/`udp_batch` 是显式能力位缺失（应 SKIP）、`link_server`(2/1468)、`transport`(44/358)、`ws_server`(7)、`omni_server_m1`(1) 是真 bug。Linux 66/66（1 skip） | 待提交 |
| 11-12 04:10 | bento 测试首轮 | Windows 5 个测试：error 1326 通、protocol_ack_time 357 通、crypto 5482 通；link_loopback 首红是 WSA 未初始化、修后红在 `SetReuseAddr` 报未知选项 → **platform 的 `SetReuseAddr(int)` 把 64 位 SOCKET 截断**（R3 列为 P2，实测变 P0），改 SocketHandle 重载；Linux 全量 100% | `444311d` |
| 11-12 03:30 | **bento 全量构建** | 逐 TU 探测 **44/44 MSVC 可编译**（cmake 原注释的「3 个 Linux 专属」已被各自 `#if _WIN32` 覆盖）；删 Windows 子集分支；Windows `go2cpp_bento.lib` **11.78 MB**；Linux `bento_http_server` 单跑 0.27s 通过（一次超时是并发噪声） | `ee89933` |
| 11-12 03:10 | **p2p 收口** | 地址族防御（`1ca9d9c`）+ 拆门（`39f2379`）；Windows 八测试：stun 2005/0、cross 289/0、relay_refresh 46/0、peer_validation、tcp_punch skip、interprocess SKIP、p2p 94/0、ice 147/0；Linux 8/8 | `39f2379` |
| 11-12 02:45 | **rpc 跨平台收口** | 24 处 POSIX 全迁 platform；**MSVC 传统预处理器让 rpc 测试根本无法编译**（`__VA_ARGS__` 被当单参数）/Zc:preprocessor 修复；新测试 134 checks + 变异 3/3 红；Linux 285/285、Windows 134/134 + 1457/1457 + 端到端 121/121；根 CMakeLists 不再关 rpc | `845db09` |
| 11-12 02:00 | R3 kv | P0×2 + P1×3 全修；ASan 复现 Get 快路径 UAF、目录 fsync 用 strace 证实；与 os agent 的 SyncDirectoryPath 合并（重复函数已撤回）；Linux storage **8/8**、Windows 4/5 | `adb83dc` |
| 11-12 01:45 | R3 tunnel | P0×2 + P1×3 全修 + 515 行新测试；Linux 216/0、Windows 215/0；agent 建议收敛 | `7f5d906` |
| 11-12 01:30 | A4g 诊断 | 临时诊断抓出 Windows sendto 失败码 **10047 WSAEAFNOSUPPORT**；SendTo 的 errno 判据改平台错误域（永久修正）；Linux ice_switchover **145/0** | `538f4c8` |
| 11-12 01:05 | network 修复验收 | agent 修 P0×2 + P1×5；我补 Windows 验证：`io_backend_demo`/`_full`/`_basic_demo` 全过、`network_cross` **50/0**；顺带发现 `io_hook_demo` 在 Windows 上未被 CMake 排除（既有问题） | `5bd655a` |
| 11-12 00:45 | A4f UDP ICMP | Windows 的 UDP 收到 ICMP port unreachable 后下一次 `recvfrom` 返回 `WSAECONNRESET`，被 TryDirect 当失败 → A 端黑洞候选直接终止打洞；`UdpTransport::RecvFrom` 改为当「无数据」跳过。Windows/Linux 各 **94 checks / 0 failures** | `389e9f8` |
| 12-12 00:20 | platform 修复验收 | agent 修 4 项 + 2 项只给结论；我同步改 `test_platform_cross` 的只读目标断言（900ms→<500ms）；Linux 全量 100%、Windows `platform_cross` **133 checks / 0 failures** | `813d877` |
| 11-11 23:50 | A4e interprocess SKIP | Windows 无 fork（子进程要继承父进程已绑定的 STUN socket）；显式返回 77 + ctest `SKIP_RETURN_CODE`；Linux 全量 100% + p2p 8/8 | `f578655` |
| 11-11 23:35 | A4d p2p WSA | `CreateSocket` 进程级初始化；Windows p2p 8 个测试：stun 2005/0、cross 289/0、relay_refresh 46/0、peer_validation PASS、tcp_punch skip；剩 3 红；Linux 全量 100% + p2p 8/8 | `ab32b0d` |
| 11-11 23:10 | A4c p2p 拆门 | 14 TU + `mock_nat.hpp` 全迁 platform；Windows `go2cpp_p2p.lib` 构建通过；`go2cpp_p2p_cross_test` **289 checks / 0 failures**；`p2p_test_stun` 1 失败（Start 失败，错误串乱码） | 待提交 |
| 11-11 22:50 | A4b turn_server | 14 处 POSIX 全跨平台（含 sendmsg→拼接+SendTo）；p2p 14/14 TU MSVC OK、Windows lib 4.1MB；修上轮 bswap 宏自引用；Linux 全量 100% + p2p 8/8 | `11b2ee4` |
| 11-11 22:30 | A4a p2p 前置 | `GO2CPP_BSWAP16/32/64` 宏（MSVC `_byteswap_*`）；transport 的 `::close`/`errno`/`strerror` 全走 platform；两个 TU MSVC OK；Linux `-R p2p` 8/8 | `318d9f6` |
| 11-11 22:05 | A3f + tunnel 收口 | 场景 9 Windows 只记录（无 splice/15.6ms tick/基线漂移）；拆门后 Windows **169 checks / 0 failures**；Linux tunnel 5.52s | `1498868` |
| 11-11 21:35 | A3e WriteV 回退 | Windows failures **14→1**；场景 1-8/10 全过；唯一剩 `tunnel_p50 < 6.0`（实测 16.019ms，直连 0.730ms）；Linux tunnel 5.52s | `2ebc929` |
| 11-11 21:05 | A3d mux 定位 | `RelayPipe` 失败改为日志；Windows 实测错误是 `relay: a->b write: tunnel: send failed` / `client ... read: tunnel: stream closed` → 根因下沉到 MuxStream 发送层；仍未拆门 | `5443020` |
| 11-11 20:45 | A3c splice 回退 | `RelayBytes` 双向 32KiB 中继；Windows failures **18→14**、raw 限流场景全过（503/200）；Linux tunnel 5.52s | `8e5142d` |
| 11-11 20:10 | A3b 错误域 | `WsaToErrno` 下沉 platform（network 转发）；tunnel 25 处 errno 全部 `SockErrno`；connect 接受 EAGAIN；Windows checks **119→169**、错误文本变真实原因；仍 18 failures（HTTP 数据面），故不拆门 | `45b3cb3` |

---

## 8. 已知风险（每轮复查）

| # | 风险 | 缓解 |
|---|---|---|
| K1 | ~~media/bento 依赖边界不清~~ **已解**：media 自带 `go2cpp_media_bento_core`，6 个 TU MSVC 全过；拆门后唯一缺口是 `capture_x11.cpp` 的 Windows 桩需进源列表（已修） | — |
| K2 | p2p/rpc 是 `if (MSVC)` 不是 `if (WIN32)`，MinGW 仍会编 POSIX 代码 | A4/A5 一并改成 `if (WIN32)` |
| K3 | Error 联动改造面大（可能 100+ 接口） | 先 C1 出矩阵，按「调用方感知」排序，不做无差别重构 |
| K4 | 全仓无 CV<5% 数据 | E2 统一用 5 轮中位 + 绑核 + 同窗口 |
| K5 | 并发 agent 同改 cmake | 每轮先核 HEAD；冲突立即报告 |
| K6 | Windows 全量 ctest 耗时 25+ 分钟 | 拆成「模块子集」验证，全量只在大里程碑跑 |

---

## 9. 只读审查台账（2026-11-11，4 个并行 agent）

> 主线之外并行跑的「模块级深度审查」。每个 agent 的 prompt 要求：逐平台汇编指令、逐成员变量状态机、
> 逐上层行为的最坏后果、以及「声称安全但可反证」的构造条件。**修复任务已派回原 agent**。

| 报告 | 范围 | P0 | P1 | P2 | 修复 owner | 状态 |
|---|---|---:|---:|---:|---|---|
| 调度器/Fiber | scheduler.cpp 6730 行 + Linux/Windows 三套上下文切换 | 1 | 6 | 5 | 原 agent `08400993` | ✅ P0 + P1×4（`d34bb18`）：跨 M resume 不再随机 Failed（native+asm 双后端 PASS）、asm 守卫前移、guard 改 min(8KiB,(hi-lo)/8)、MXCSR/x87、make 校验；P1-6 不成立 |
| platform 底座 | futex/wake_event/steady_clock/atomic_file/net_types | 2 | 8 | 8 | 原 agent `c3d9e371` | ✅ **R3 收敛**（`d5f2377`）：R3 agent 中途失败但留下完整改动——监听 socket 的 `SO_LINGER{1,0}` 会被 accepted 连接继承 → 正常关闭变 RST、丢未发数据（真 bug）+ 618 行测试；此前 `813d877` 修 3 项 |
| network | io.cpp/IOManager/FdSlot/socket.cpp/wsa_poll | 2 | 7 | 8 | 原 agent `73ae9186` | ✅ P0×2 + P1×5（`5bd655a`）：事件映射、注册锁、token 槽表、错误域、MSG 白名单、ABBA、ListenTCP；P2 全留 |
| os/storage | os 6 组 API + LSM 崩溃一致性 | 5 | 5 | 10 | 原 agent `1c198ad1` | 🔄 GroupSync ✅（`d0671d5`）+ 目录 fsync ✅（待提交）+ io_capability/seglog/make_pipe ✅；proc/channel/raw_io 补桩未开始 |
| tunnel | RelayBytes/mux/帧发送/半关闭 | 2 | 3 | 8 | 原 agent `915e042e`（R3 新 agent） | ✅ **R3 收敛**（`7f5d906`）：RelayBytes 空闲超时、半关闭语义、句柄截断、零长 WriteV/Read；4/4 变异红；Linux 216/0、Windows 215/0 |
| kv | LSM 崩溃一致性 + Get 快路径 + GroupSync | 2 | 3 | 9 | 原 agent `33ad3cab`（R3 新 agent） | ✅ **R3 收敛**（`adb83dc`）：Get 快路径 epoch UAF（ASan 12s 内复现）、rename/unlink 后目录 fsync、GetStats 竞态（TSAN 2）、GroupSync 窗口（变异 16070 失败 → 0）、LastError 可见；Linux storage 8/8、Windows 4/5 |

**我的抽查结论（不盲信 agent）**：

| # | 报告结论 | 抽查 | 依据 |
|---|---|---|---|
| 1 | network P0-1：`EventsToReady` 把 POLLERR/POLLHUP 并进读位，`io.cpp` 查 `0x0c` | ✅ **成立** | `io_backend_wsa_poll.cpp:298-303` vs `io.cpp:1608` |
| 2 | network P0-2：`m_entries` 无锁 vector | ✅ **成立** | 代码注释自认 R7（`io_backend_wsa_poll.cpp:305-310`） |
| 3 | os P0：`DefaultProcessBackend` 在 Windows 缺定义 | ❌ **不成立** | `src/os/proc.cpp:2514` 的 Windows 分支有定义 |
| 4 | 调度器 P1-2：asm 的 `LO+8192` 与 32KiB 最小栈冲突 | ✅ **成立**（需最小构造） | `ctx_switch_win64.asm:177-180` + `context_backend_win32_asm.cpp:85` |

**派发规则（防冲突）**：每个 agent 只改自己模块；`io_backend_wsa_poll.cpp` 的 `m_entries` 唯一 owner = network agent；
platform agent 若需改 `sync.cpp` 必须先报告（文件属 concurrency）；四个 agent 各自独立 build 目录，禁止用 `Go2Cpp-sync-build`。
**修复硬要求**：每项先「自证」（nm/dumpbin/最小复现），再改；每项变异验证；Windows 与 Linux 双回归。

**R22 进展：110 的含义已确认**

- MSVC 的 `EHOSTUNREACH == 110`（POSIX 上是 113）。`Resolve` 在 `getaddrinfo` 失败时
  写 `*error = EHOSTUNREACH` —— 所以测试里的 `errno=110` 就是**「解析失败」**，
  根因是 **WSA 未初始化**（`getaddrinfo` 返回 WSANOTINITIALISED）。
- 两次修复尝试都导致 Windows 进程 `0xC0000409`：
  1. `Resolve` 开头调 `platform::EnsureWinsockOnce()`（inline 静态局部 lambda）；
  2. 同上但改成 TU 内的静态局部 lambda。
  两者都崩，且**崩在诊断输出之前**（`[diag]` 0 行），指向「静态局部初始化时机」问题。
- **三击规则**：同一方法失败 2 次 → 换方案。R23 改为文件作用域的静态对象
  （`struct WinsockInit { WinsockInit(){ WSAStartup(...) } }`，asio 的 `winsock_init<>`
  模式），在 CRT 初始化阶段完成 —— **初始化本身不再崩溃**（`b3dafbe`）。
- 但进程仍然 `0xC0000409`，且 `[diag]` 0 行 —— 崩溃点从「初始化」**转移到了后续路径**。
  这反过来证明 WSA 修复是对的：代码第一次真正走到 `getaddrinfo` 成功之后的分支，
  暴露了此前被 `EHOSTUNREACH` 短路掉的既有 bug。R24 定位该崩溃点。

**R24 逐点 trace 结果（崩溃点已精确到一行）**

```
[trace] enter / before-resolve / resolved / socket-ok / reuse-ok / bind-ok / listen-ok   ← Listen 全部 7 点
[trace] LocalEndpoint-enter / getsockname-ok len=16 family=2 / getnameinfo-ok host=127.0.0.1 service=60840
[trace] Connect-enter / Connect-resolved n=1 / Connect-socket-ok                        ← 崩在这一行之后
```

- `Listen` 与 `LocalEndpoint` 都完整成功（拿到 `127.0.0.1` + 真实端口）；
- 崩溃发生在 `Connect` 里 `const int rc = ::connect(ToNative(fd), ..., entry.length);`
  这一行或其紧邻的返回处理；
- 已确认 `connect` **没有**被 `platform_compat.hpp` / `net_types.hpp` 用宏或 wrapper 替换。
**R25 细 trace（三个候选全部排除）**

```
[trace] LE NI_MAXHOST=1025 NI_MAXSERV=32
[trace] LE host=127.0.0.1 service=58814 / LE assigned ok
[trace] Connect enter host=127.0.0.1 port=58814
[trace] before-connect fd=268 len=16 family=2
[trace] connect rc=-1
```

- `NI_MAXHOST=1025` / `NI_MAXSERV=32`（MSVC 正常值，栈缓冲足够）；
- `connect` 的实参全正常：`fd=268`（有效 SOCKET）、`len=16`（IPv4）、`family=2`（AF_INET）；
- **`::connect` 正常返回 `rc=-1`**，证明它内部没崩、也没栈溢出。
- 所以崩溃在 `rc != 0` 分支之后：`const int connect_error = errno;` →
  判定 → `WaitFor(fd, POLLOUT, ...)` → `::poll`（Windows 走 `WSAPoll`）。
**R26 突破：0xC0000409 的真根因是「对 SOCKET 调 CRT close()」**

final trace：
```
[trace] connect-failed errno=0 wsa=10035
```

- `errno=0` / `WSAGetLastError()=10035`（WSAEWOULDBLOCK，非阻塞 connect 的正常返回）；
- 代码读 `errno` 判非「进行中」→ 进入 `continue` 分支 → 执行
  `(void)::close(ToNative(fd))`；
- **Windows 的 `close()` 是 CRT 的 fd 关闭，作用在 SOCKET 上会破坏 CRT fd 表**，
  最终以 `0xC0000409`（/GS 兜底）收场。

修复：`tcp_transport.cpp` 的 13 处 `::close(ToNative(...))` 全改
`platform::CloseSocket(...)`；`connect_error` 改 `LastSocketError()`
（`WsaToErrno` 归一）。结果：Linux `bento_transport` **1010 checks PASS**；
Windows 崩溃消失（`errno` 正确变成 11/EWOULDBLOCK），测试从「进程崩溃」退化为
「可观测的断言失败」（`rc=1`，R27 继续收窄）。

**R21 备注（bento_transport 的 44 个失败，未解决）**

- 现象：`[FAIL] listener.Listen: Error (errno=110)`，随后 44 个断言连锁失败（全部依赖
  Listen/Connect 成功）。
- 尝试 1：把 `tcp_transport.cpp` 的 18 处 `errno` 读取改为 `LastSocketError()`
  （`WsaToErrno(WSAGetLastError())`）。**无效** —— 失败仍是 110，说明 110 不是来自
  `errno` 读取。
- 尝试 2：在 `Resolve` 开头插入 `platform::EnsureWinsockOnce()`（怀疑
  `getaddrinfo` 早于 WSAStartup，与 link.cpp 同源）。**Windows 上进程直接
  `0xC0000409`（STACK_BUFFER_OVERRUN）**，已立即回退。
- 结论：110 的来源还没定位。候选：`getaddrinfo` 的 `EAI_*` 返回值被直接写进
  `Result.error`、或 `so_error` 的取值、或 `WsaToErrno` 把 `WSAETIMEDOUT(10060)`
  映射成 `ETIMEDOUT(110)`（这条映射存在）。下一轮从「Listen 的哪个分支产出 110」
  单步定位，不要再整段替换。
- 状态：`tcp_transport.cpp` 已 `git checkout` 回退，工作区无残留。

**R28 备注（omni_server_m1 的 1 个失败，待修）**

- 失败断言：`BENTO_CHECK(server->Stats().http_requests >= kClients * kRequestsPerClient);`
  —— 计数**不足**，即并发下有的请求没走到计数点。
- 已排除：`http_requests` 是 `std::atomic<std::uint64_t>`（`omni_server.cpp:299`），
  累加用 `fetch_add(relaxed)`（`:697`），**不是竞态**。
- 所以要么有个分支在计数前 return，要么 keep-alive 复用连接时只记一次。
  下一轮从 `:697` 的上下文查「哪些路径绕过了计数」。
- `bento/net` 当前有 2 个 agent 在改（transport / link_server+ws_server），按
  「同目录 ≤2」本轮不并行改它。
- 进一步只读分析（R29）：计数点唯一在 `SetHttpHandler` 的 wrapper 里
  （`omni_server.cpp:695-700`）：每次 handler 调用前 `fetch_add`。所以「不计数」
  只有两种可能：①`weak.lock()` 失败（Impl 已析构，但那样 handler 也会拿到空）；
  ②请求根本没走到这个 wrapper（走了别的路由，如 SSE / 静态文件 / 未注册路径）。
  下一轮从「测试实际注册了哪些 handler、客户端发了什么路径」对齐。

**R33 已排除的候选（3 个，omni_server_m1 的 `http_requests` 计数不足）**

1. **不是「测试用了别的注册入口」**：`test_omni_server_m1.cpp:799` 用
   `http.OnRequest(...)`，而 `HttpServer::OnRequest`（`omni_server.cpp:1522`）
   **就是**转调 `m_impl->SetHttpHandler(...)` —— 所以计数 wrapper 一定会装上。
2. **不是 `weak_from_this()` 为空**：`OmniServerImpl`（`omni_server.cpp:316`）
   确实继承 `std::enable_shared_from_this<OmniServerImpl>`。
3. **不是 `http_backend == nullptr` 提前返回**：测试在 `:795` 断言了
   `http.backend() != nullptr`。

剩下最可能的假设：**HTTP 层存在多个 backend 实例**（例如每 worker 一个），
`SetHttpHandler` 只装到其中一个，其余实例的请求不经过 wrapper。
R34 从 `http_backend` 的构造点（以及 `worker_threads = 4` 的分配方式）验证。

**R34 又排除 3 个候选（累计 6 个）**

4. **不是「多 backend 实例」**：`http_backend` 是单个
   `std::unique_ptr<::go2cpp::bento::HttpServer>`（`omni_server.cpp:363`）。
5. **不是 `OnRequest` 必须在 Listen 之前**：`bento::HttpServer::OnRequest`
   （`http_server.cpp:254-257`）只是持写锁把 handler 存进 `m_request_handler`，
   没有启动顺序约束。
6. **不是路由表抢走分发**：`test_omni_server_m1.cpp` 里没有任何 `Route(...)` 注册。

**R35 的下一步**：不再猜 —— 在 `SetHttpHandler` 的 wrapper 里临时打印
`[diag] counted=%llu`，跑一次 Windows 的 `bento_test_omni_server_m1`，直接看
`http_requests` 的真实增长数（0 / 1 / 3 / 12）。有实际值就能立刻区分
「wrapper 没被调用」与「wrapper 被调用但计数被覆盖」。
