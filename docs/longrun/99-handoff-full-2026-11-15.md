# 99 完整交接文档（Go2Cpp，v2 加强版，2026-11-15 15:15）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> 本文档是**唯一权威交接说明**：项目总结构、每个目录的作用、模块清单、当前任务、卡点、进度、历史陷阱、
> 验证命令与期望输出、恢复入口。前一份简版 `98-handoff.md` 已过时（P2-11 已于 `e07398f` 修复）。

---

## §0 三分钟速览（给赶时间的接手者）

1. **真树** `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，HEAD **`20479f1`**；
2. **两个大任务已完成**：大任务 1（A1–A4 四阶段 + 0 问题）、大任务 2（WebRTC 16 个 G）；
3. **正在做**：`97-final-plan.md` 的**彻底收尾 F1–F7**，F1/F2 完成，F3–F5 已清 13 条 P2，**F6（Windows 第十八轮）未跑**，F7 未做；
4. **下一步**：跑 `python .dsh_tmp/win_round18_keep.py`（Windows 第十八轮）→ 依结果做 F7；或先做 P2-04 独立审查；
5. **三条铁律**：真树路径写死、提交指名文件、**不许把失败写成通过**。

---

## §1 项目总览

| 项 | 值 |
|---|---|
| **名称** | Go2Cpp —— 把 Go 的核心能力（并发/网络/IO/序列化/工具库）用 C++23 复刻，**Go 风格 API + C++ 性能** |
| **真树** | `/UserData/CodexWorkSpace/Go2cpp`（WSL2，**唯一真树**）|
| **旧副本（陷阱）** | `E:\CodexWorkspace\Go2Cpp`（只有 `log/`、`.dsh_tmp/`，**改了不生效**）|
| **git** | 分支 `feat/isolated`，HEAD `20479f1`，约 760+ commits |
| **规模** | `src/` 31 个模块目录；`include/go2cpp/` 45+ 头目录；`tests/` **40 个子目录**；**8,434 个公开 API**（直接引用覆盖率 **73.71%**，下限）|
| **标准** | C++23（GCC 13.3 / MSVC 14.44）、CMake 3.20+、Ninja（WSL）/ VS 2022（Windows）|
| **平台** | Linux（WSL2，主开发/测试）+ Windows 10 x64（MSVC，本机运行验证）|
| **文档** | 120+ 文件，`docs/` 下 **11 个子目录** |

---

## §2 根目录总结构（17 个目录 + 关键文件）

| 目录 | 作用 | 备注 |
|---|---|---|
| **`src/`** | 全部实现（31 个模块子目录，见 §3）| 每个模块一个子目录 |
| **`include/go2cpp/`** | 公共头（与 `src/` 一一对应）| 根路径 `.hpp` 是**兼容转发头**；真实定义在模块子目录 |
| **`tests/`** | 测试（**40 个子目录** + `test_main.cpp` + `common/`）| 见 §2.1 |
| **`cmake/`** | **36 个 CMake 模块文件** | `Go2CppModules.cmake`（24 常驻 target）、`Go2CppOptions.cmake`（`GO2CPP_WITH_*`）、`Go2CppTests.cmake`（DEFER 注册）、`Go2CppA3Bench.cmake`、`toolchains/` |
| **`docs/`** | 设计与过程文档（**11 子目录** + 120+ 文件）| 见 §2.2 |
| **`scripts/`** | 13 个运维/验证脚本 | 见 §2.3 |
| **`examples/`** | **15 个可编译可运行示例** | A1 易用性验收要求 examples 15/15 |
| **`benchmarks/`** | 基准程序（与 `tests/bench/` 互补）| A3 的 `a3_*_bench.cpp` 在 `tests/bench/` |
| **`tools/`** | 辅助工具（代码生成、迁移）| |
| **`third_party/`** | 第三方依赖 | picoquic 薄封装相关 |
| **`bpf/`** | eBPF（Linux hook 模块用）| |
| **`DebugTooling/`** | 调试工具（debug 模块配套）| |
| **`ArchitectureDiagram/`** | 架构图源文件 | |
| **`mcp/`** | MCP（模型上下文协议）工具 | |
| **`collab/`** | 协作辅助文件 | |
| **`NextStep/`** | 下一步计划草稿 | |
| **`user/`** | 用户侧内容 | |
| **`app/`** | 应用层示例/集成 | ⚠️ 与 `src/app/`（模块）不同，**别混** |
| **`log/`、`temp/`、`Testing/`** | 运行时产物 | **不提交** |

**关键根文件**：`CMakeLists.txt`（第 109 行 `include(cmake/Go2CppTests.cmake)`）、`README.md`、`AGENTS.md`（项目级 agent 规则）。

### §2.1 `tests/` 40 个子目录

`app/ bench/ bento/ bufio/ cache/ common/ compress/ concurrency/ config/ container/ debug/ distributed/ encoding/ enhanced/ error/ frame/ go_api/ hash/ json/ logging/ math/ media/ metrics/ net/ network/ os/ p2p/ path/ platform/ rd_net/ reflect/ relay/ replay/ resilience/ rpc/ scenarios/ storage/ tools/ tunnel/ windows/`

- `common/`：测试基建（`temp_dir.hpp` 的 `MakeTempDir`/`TempDir`——**所有临时目录必须用它**）；
- `bench/`：A3 基准（`a3_{network,app,media,bento,p2p}_bench.cpp`）；
- `windows/`：Windows 专属测试（`go2cpp_windows_smoke_test` 等）；
- `enhanced/`、`scenarios/`、`replay/`、`resilience/`：跨模块场景测试。

### §2.2 `docs/` 11 个子目录

| 子目录 | 作用 |
|---|---|
| `docs/longrun/` | **长任务台账**：`90-checkpoint.md`（总台账）、`97-final-plan.md`（收尾计划）、`98-handoff.md`、`99-handoff-full.md`（本文）、`82-test-temp-rules.md` |
| `docs/reports/` | **验收与审计报告**：`backlog.md`（56→32 条）、`acceptance/task1-acceptance.md`、`a3-*-bench.md`（5 份）、`api-coverage.md`、`doxygen-audit.md`、`doc-staleness.md`、`windows-test-run17.md`、`p1-01-review.md` |
| `docs/audit/` | 审计（并发/正确性/状态机）|
| `docs/perf/` | 性能分析 |
| `docs/plans/` | 计划草稿 |
| `docs/prompts/` | 提示词模板 |
| `docs/review/` | 评审记录 |
| `docs/modules/` | 分模块文档 |
| `docs/research/` | 调研（quic/coost 对比等）|
| `docs/state-machines/` | 状态机图 |
| `docs/exam/` | 考试/教学材料（非核心）|

### §2.3 `scripts/` 13 个脚本

`check_test_temp.sh`（**临时目录规范，当前 0 违规**）、`check_build_freshness.sh`、`ci.sh`、`go2cpp_commit.sh`、`run_bench_scale_5rounds.sh`（5 轮基准）、`run_concurrency_audit.sh`、`run_worker_lifecycle_test.sh`、`verify_tls_alpn.sh`、`wait_low_load.sh`、`check_infra_usage.sh`、`minimal_h2c_server.py`、`shop/`、`windows/`。

---

## §3 模块清单（`src/` 31 个目录 → 职责 + target + 关键文件）

### 3.1 基础层（Go 语义复刻）

| 目录 | 职责 | target | 关键文件 |
|---|---|---|---|
| `tools` | 错误链、`defer/panic/recover`、`SelectLoop`/`EventBatch`、默认调度器入口 | `go2cpp::error`、`control_flow` | `error.hpp`、`control_flow.hpp` |
| `concurrency` | **Scheduler（G/M/P）**、Fiber 与栈、FiberLocal、Context、Channel、同步原语、Future、Timer | `scheduler`/`fiber`/`context`/`channel`/`sync`/`future` | `scheduler.hpp`、`fiber.hpp`、`channel.hpp`、`sync.hpp`、`future.hpp` |
| `os` | `os::File`、目录遍历、符号链接、环境变量、`Args` | `go2cpp::os` | `os/file.hpp`、`os/dir.hpp`、`os/os.hpp` |
| `path` | 路径处理（`filepath` 语义）| `go2cpp::path` | `path/` |
| `math` | 数学函数 | `go2cpp::math` | `math/` |
| `container` | 容器（slice/map 语义靠拢）| `go2cpp::container` | `container/` |
| `encoding` | 编码（base64/hex）| `go2cpp::encoding` | `encoding/` |
| `compress` | 压缩 | `go2cpp::compress` | `compress/` |
| `hash` | 哈希（**SHA-1 已 SHA-NI，9.9×**）| `go2cpp::hash` | `hash/sha1.cpp` |
| `bufio` | 缓冲 IO | （并入 network）| `bufio/` |
| `json` | JSON（17 个测试，含 number contract）| `go2cpp::json` | `json/` |
| `reflect` | 反射（codec/crossplatform）| `go2cpp::reflect` | `reflect/` |

### 3.2 网络与 IO

| 目录 | 职责 | target | 关键文件 |
|---|---|---|---|
| `network` | **IOManager + epoll**、FD、Socket、Address、ByteArray、Framer、**HTTP/1.1 + HTTP/2 全栈**、SSE、WebSocket、Hook | `io`/`network`/`hook`（Linux）| `network/io.cpp`、`http2/{hpack,frame,stream_state,connection,transport}.hpp` |
| `net` | 地址/端口工具 | `go2cpp::net` | `net/` |
| `rd_net` | RD 网络扩展 | `rd_net` | `rd_net/` |
| `relay` | 中继（心跳/租约/hub/pipe）| `relay` | `relay/` |
| `tunnel` | **隧道/多路复用**（`TunnelClient`/`TunnelServer`/mux）| `tunnel` | `tunnel/client.cpp`、`mux.cpp`、`server.cpp` |
| `p2p` | **STUN（RFC 5389 子集）、四类 NAT、ICE 候选/信令、UDP 打洞、简化 TURN、TCP 同时打开、`P2PChannel`** | `p2p`（默认 ON）| `p2p/p2p_channel.cpp`、`stun_client.cpp`、`turn_client.cpp`、`turn_rfc.cpp` |
| `storage` | 存储（审计/cross）| `storage` | `storage/` |
| `frame` | 帧编解码（9B 帧头）| `frame` | `frame/` |

### 3.3 应用与分布式

| 目录 | 职责 | target | 关键文件 |
|---|---|---|---|
| `app` | **应用层流表框架**：9B 帧头、流状态机、两级窗口、依赖树+WFQ、资源分块/校验/续传、KV 流、Bento/HTTP 传输适配 | `app`（默认 OFF）| `app/connection.cpp`、`stream_table.cpp` |
| `bento` | **HTTP/WS 服务 + 帧编解码 + PeerHub**（`omni_server`）| `bento` | `bento/net/channel.cpp`、`omni_server` |
| `rpc` | RPC（协议/流/cross）| `rpc` | `rpc/` |
| `distributed` | **选主/锁/注册/追踪**（含跨进程 trace）| `distributed` | `distributed/coordinator_snapshot.cpp`、`metadata_store.cpp` |
| `kv` | 内存 KV（并发/恢复）| `kv` | `kv/` |
| `config` | `ConfigVar<T>`、INI 快照、变更监听与热加载 | `config` | `config/watch.hpp` |
| `metrics` | 指标（Prometheus 适配）| `metrics` | `metrics/` |
| `logging` | 日志等级、Formatter/Item、Sink、父级传播 | `log` | `logging/` |

### 3.4 垂直领域

| 目录 | 职责 | target | 关键文件 |
|---|---|---|---|
| `media` | **WebRTC 全家桶**：RTP/RTCP/SRTCP/**SRTP（AES-NI+SHA-NI，0.742× OpenSSL）**、DTLS、jitter、pacer、GCC/TWCC、FEC、transport、pipeline、audio | `media` | `media/srtp.cpp`、`dtls_transport.cpp`、`transport.cpp`、`audio.cpp`、`rtcp_packet.hpp` |
| `debug` | 调试（CLI、信号 dump、平台测试）| `debug` | `debug/debug_cli.hpp`、`debug_signal_dump.hpp` |
| `platform` | **跨平台抽象**（`WaitFd`/`FileIO`）| `platform` | `platform/file_io.hpp` |

**header-only 模块**：`go2cpp/cache`（LRU/2Q/W-TinyLFU/GDSF/ARC/CLOCK）、`go2cpp/core`（`parking_condition`/`status`/`timer`，**非稳定 API**）。

---

## §4 构建与验证（含期望输出）

### 4.1 WSL（主开发环境）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-bento-wsl -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON
cmake --build .build-bento-wsl -j8          # 期望：[100%] Built target go2cpp_tests
./.build-bento-wsl/go2cpp_tests             # 期望：[test] all checks passed（约 50s）
GO2CPP_TEST_FILTER=io ./.build-bento-wsl/go2cpp_tests   # 期望：all checks passed
```

- 主 build `.build-bento-wsl`：`GO2CPP_WITH_MEDIA=OFF`、`WITH_APP=ON`、`WITH_P2P=ON`、`WITH_BENTO=ON`；
- **media 用 `.build-media-nox11`**（`WITH_MEDIA=ON`、X11 关）；
- 其他历史 build：`.build-p202`/`.build-p101`/`.build-p210`/`.build-examples`/`.build-a2-gaps`/`.build-g10wire`/`.build-f18-*`。

### 4.2 Windows（**唯一合法的本机验证路线**）

```powershell
# 1) 同步真树 -> E:\CodexWorkspace\Go2Cpp-sync（robocopy 增量）
# 2) 构建
& "D:\Program Files\CMake\bin\cmake.exe" --build E:\CodexWorkspace\Go2Cpp-sync-build --config Release -- /m:8
# 3) 逐 exe 跑（150s 超时，汇总 docs/reports/windows-test-run18.md）
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\win_round18_keep.py
```

- 源 `E:\CodexWorkspace\Go2Cpp-sync`；build `E:\CodexWorkspace\Go2Cpp-sync-build`；`-G "Visual Studio 17 2022" -A x64 -DGO2CPP_WITH_TLS=OFF`；
- **期望**：`build_rc=0 error_count=0`，`SUMMARY pass=120/122`（第十七轮基准）。

### 4.3 质量门禁

| 检查 | 命令 | 期望 |
|---|---|---|
| 临时目录规范 | `bash scripts/check_test_temp.sh` | **0 违规** |
| 构建新鲜度 | `bash scripts/check_build_freshness.sh` | 通过 |
| 全量 ctest | `ctest --test-dir .build-bento-wsl -j8` | 全绿（除 flaky）|

---

## §5 两个大任务的完成状态（更细）

### 5.1 大任务 1（四阶段）

| 维度 | 状态 | 关键证据 |
|---|---|---|
| **A1 跨平台** | ✅ | Windows 编译 0 错；**第十七轮 120/122**（有效 120/120）|
| **A2 测试增强** | ✅ **15/15** | 每模块四类；media ④ 60 checks、app ①②④ 214,597 checks |
| **A3 性能** | ✅ **15/15** | **5 份报告**：`a3-network/app/media/bento/p2p-bench.md`；其余 10 模块在 `tunnel-a3-conclusion.md` / 各模块台账 |
| **A4 正确性** | ✅ | 15 模块全收敛（P1=0）；**P1-01 closed**（`66e96fa`）|
| **工程质量** | ✅ | `check_test_temp` 0；全量构建 0 error |
| **易用性** | ✅ | Doxygen 三层（1,110→106）；examples 15/15；README 15/15 |
| **API 覆盖率** | ✅（下限）| **8,434 API / 73.71%** |

**A3 关键数字**（15 模块中已报告的部分）：

| 模块 | 指标 | 前 | 后 | 判定 |
|---|---|---|---|---|
| network | N1 静态 1KB（vs nginx）| 1.1362× | **0.9365×** | ✅ 反快 6.8% |
| network | N2 内存 1KB | 1.0115× | 1.0069× | ✅ 无退化 |
| media | SRTP protect（vs OpenSSL）| 10.964× | **0.742×** | ✅ 13.3× 提速 |
| media | SHA-1 吞吐 | 288.82 MiB/s | **2,861.73 MiB/s** | ✅ 9.9× |
| bento | S1 HTTP 1KB（vs nginx）| — | **1.0158×** | ✅ |
| bento | S3 帧（vs protobuf）| — | **2.688×** | ❌ **未达标**（根因强制 CRC32）|
| app | StreamTable（代码级下限）| — | 1.947× | ⚠️ 无工业对照 |
| p2p | 4 场景 | — | — | ⚠️ 无工业对照 |

### 5.2 大任务 2（WebRTC）

✅ **16 个 G 全部完整**（G1–G11 + G13–G15，G12 由 G5 覆盖）：
- G1 DTLS / G2 证书 / G3 STUN / G4 SDP / G5 SRTP（RTCP/SRTCP **70,511 checks**）/ G6 指纹 / G7 transport（**281 checks**）/ G8 SRTP / G9 RTCP 调度 / G10 ICE / G11 TURN（**254/246 checks**）/ G13 UdpRtpTransport / G14 pacer（**2,504 checks**）/ G15 audio（**409,355 checks**）；
- jitter buffer **17,476 checks**；
- `UdpRtpTransport` 接 pipeline（`e09554c`，默认 `use_udp_rtp_transport=false`）。

---

## §6 任务演化路径（最近 25 提交，帮助理解上下文）

```
20479f1 docs: 99 完整交接（本文）
e07398f fix(app): P2-11 对端 SETTINGS MAX_FRAME_SIZE 限制出站 DATA（208 checks + 变异）
fae7049 docs: 98 交接文档
2e17802 docs(backlog): 记 P2-11 回滚与 P2-04 待审查
2465baf fix(p2p): P2-04 剩余子项（agent 被中断，改动通过验收）
e6cf397 fix(media/network): P2 第 2 批 7 条
66e96fa docs(review): P1-01 独立审查——closed
dda27d7 fix(media/p2p/platform): P2 第 1 批 5 条
6e4a47b docs(A3): 补 p2p 与 bento 六项基准——A3 15/15
b207fc5 docs(longrun): 97 彻底收尾计划
6427d4e test(tools): 补 P2-10 的 UBSan 用例
a8cd1e5 docs(A1): 第十七轮 120/122
7b720e9 fix(test): 两个 Windows 用例条件编译
d818973 docs(checkpoint): 15 收尾验收
bbf5516 fix(test): ProcThreadCount 在 Windows 返回 0
9456c03 fix(test): dirent.h 加 _WIN32 守卫
d1c1fe1 perf(network): N1 1.1362× → 0.9365×
28bd237 perf(media/hash): SRTP AES-NI + SHA-NI
80a6ad8 docs(A3): 补 network/app/media 三模块基准
007f726 test(A2): 补 media④ + app①②④
22601a1 fix(tools/bento): P2-10 UB + P1-02 Karn
c74f5d9 fix(tunnel): P1-01 握手 fatal
734e32d docs: 大任务3 标记已取消
48ac01e docs: 大任务3 规划（已取消）
3469037 fix(media/network): P2-02 + P2-14
```

---

## §7 卡点（8 条，含精确位置）

| # | 卡点 | 状态 | 精确位置 / 说明 |
|---|---|---|---|
| 1 | **P2-11** `PeerMaxFramePayloadIsHonored` 2 failures | ✅ **已修**（`e07398f`，**208 checks + 变异**）| `src/app/connection.cpp:1696`（SendData）、`:1231`（HandleSettings）、`EffectiveMaxFramePayload()` `:1422` |
| 2 | **P2-04** p2p 4 子项 | ⚠️ **改动已入库未逐条核对**（`2465baf`，p2p 111/0）| 需独立审查：TryDirect/STUN source、keepalive 驱动、Connect 候选读取、kRelayed 探测 |
| 3 | **P2-15** bento `omni_server_m1` Windows 并发失败 | ⬜ 未开始（L）| |
| 4 | **P2-16** tunnel API 覆盖率 **47.55%** | ⬜ 未开始（M）| **最低覆盖模块**（唯一 <50%）|
| 5 | **P2-13 剩 5 子项**（platform）| ⬜ 未开始（S）| |
| 6 | **P2-03-1** LoadLibraryA / **P2-12-2** 65536 槽表 | ⚠️ Windows 真实路径未验证 | 仅代码审查 + mingw 交叉（需 `-D_PID_T_DEFINED` 绕过 `net_types.hpp:795` 的已知缺陷）|
| 7 | **bento S3 帧 2.688×**（vs protobuf）| ⚠️ **未达标** | 根因：**强制 CRC32 占 encode 77.6%/decode 90.6% Ir**；扣除后 202/72 Ir **反低于 protobuf 501/411**；需决定「是否取消强制 CRC」|
| 8 | **`Delegation depth` 已满** | ⚠️ 环境限制 | 子 agent 不能再派孙子 agent；父 agent 交接后只能单层 |

---

## §8 历史陷阱（**踩过的坑，必须避开**）

| # | 陷阱 | 教训 |
|---|---|---|
| 1 | **旧副本陷阱** | `E:\CodexWorkspace\Go2Cpp` 是过期副本（只有 `log/`、`.dsh_tmp/`，**没有 `src/`**）；子 agent 拿到 `E:` 路径会「编译全失败」。**路径必须写 `/UserData/CodexWorkSpace/Go2cpp`** |
| 2 | **`git add -A` 事故** | 2026-11-08 实测：`git add` 只加了 1 个文件，裸 `git commit` 把另一个 agent 暂存的 5 个一起提交。**必须 `git commit -m "..." <file>` 指名** |
| 3 | **`subagent_fork` 传染自循环** | 2026-11-14 实测：fork 把父 agent 的 40+ 轮「执行。快。省 token」喂给子 agent，**子 agent 复刻了循环**。**交接必须用 `subagent`（全新上下文）** |
| 4 | **Windows 测试层条件编译薄弱** | 第十七轮连挂两次：`dirent.h`（POSIX）、`ProcThreadCount` 的 `opendir("/proc/self/task")`。**新增测试必须考虑 `_WIN32`** |
| 5 | **`distributed_cross_process_trace` 0xC0000409** | 不是 flaky！根因是 `coordinator_snapshot.cpp` 的 `::open` 缺 `O_BINARY`（Windows CRT 文本模式把 0x0A 写成 CRLF）→ "short read" → `Restore()` 失败 → `std::abort()`。**已修 `37995af`** |
| 6 | **`trunc.bin` 磁盘炸弹** | `Truncate(INT64_MAX)` 在 NTFS 上会真扩展文件。**已加 POSIX-only 守卫 `e77fbd3`** |
| 7 | **`edit` 工具在 `\\wsl$\` UNC 路径上失败** | `GetFileSecurityW EIO`。**改用 Python `Path.read_text/write_text` 或 `wsl bash -lc`** |
| 8 | **bash heredoc 里的 `\r`** | 用 `wsl bash -lc "printf ..."` 会破坏引号。**写 Python 脚本或 `cat > file << 'EOF'`（注意 LF）** |
| 9 | **后台脚本自删** | `win_round17.py` 的 `finally` 里 `SELF.unlink()` 导致重跑时找不到。**长期脚本文件名带 `keep`**（如 `win_round18_keep.py`）|
| 10 | **定时任务投递到已沉默的父 session** | 父 agent 交接后若不迁移定时任务，投递会空转。**6.2b：子 agent 重建自己的 + 停父的** |

---

## §9 验证命令与期望输出（照抄即可）

```bash
# 1) 工作树干净度（应有 3 个 ?? 未跟踪，无 M）
git status --porcelain

# 2) 提交历史
git log --oneline -3        # 期望 HEAD = 20479f1

# 3) 临时目录规范
bash scripts/check_test_temp.sh    # 期望：0 violations

# 4) 构建
cmake --build .build-bento-wsl --target go2cpp_tests -j8   # 期望：[100%] Built target

# 5) 全量测试
./.build-bento-wsl/go2cpp_tests   # 期望：[test] all checks passed

# 6) 关键模块抽查
./.build-bento-wsl/go2cpp_tunnel_test      # 期望：checks=5500459 failures=0
./.build-bento-wsl/go2cpp_hash_test        # 期望：all checks passed
./.build-media-nox11/media_test_srtp       # 期望：OK (250 checks)
./.build-bento-wsl/app_test_connection     # 期望：checks=208 failures=0（P2-11 修复后）

# 7) Windows 第十八轮
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\win_round18_keep.py   # 期望：SUMMARY pass=120/122
```

---

## §10 恢复入口（按顺序）

1. **读**（15 分钟）：本文档 → `97-final-plan.md`（收尾计划）→ `90-checkpoint.md` §15（5 项如实保留）→ `docs/reports/backlog.md`（32 条）→ `10-progress.md` 最后 100 行；
2. **跑**（5 分钟）：`scripts/check_test_temp.sh` + `cmake --build .build-bento-wsl --target go2cpp_tests -j8` + `./.build-bento-wsl/go2cpp_tests`；
3. **确认**（1 分钟）：`git log --oneline -3`（HEAD 应为 `20479f1`）+ `git status --porcelain`（3 个 `??`，**不要提交**：`.dsh_tmp_p2c/`、`tests/bench/gen/tools_bench.pb.cc`、`tests/bench/tools_bench.proto`、`tests/network/http_loadgen.go`）；
4. **下一动作**（二选一）：
   - **F6 优先**：跑 Windows 第十八轮 → 依结果做 F7（最终汇总 + 停定时任务）；
   - **P2-04 优先**：独立审查 `2465baf` 的 4 个 p2p 文件（是否真覆盖 4 子项）。

---

## §11 硬规则（必须遵守，违反即事故）

1. **真树路径写死**：`/UserData/CodexWorkSpace/Go2cpp`，**不是** `E:\CodexWorkspace\Go2Cpp`；
2. **禁 PowerShell 写代码**：WSL 用 `wsl bash -lc`；Windows 杂务写 Python 到 `.dsh_tmp/` 再 `python xxx.py`；**禁止 `python -c` 行内**；
3. **git 网络操作在 Windows 侧**（WSL 内 `getent hosts github.com` 返回 `::1`，push 必失败）；WSL 内只做本地 git + 编译测试；
4. **提交指名文件**：`git commit -m "..." <file1> <file2>`，**禁止 `git add -A` / 裸 commit**；
5. **不许把失败写成通过**；跑不出来写「未测 + 原因」；A3 六项缺一不算；
6. **每模块 ≥3 次独立审查**才收敛；性能改动后复测正确性，正确性改动后复测性能；
7. **新测试纯 ASCII**；临时目录用 `tests/common/temp_dir.hpp` 的 `MakeTempDir`；
8. **≤2 子 agent 并发**；独立 build（`.build-f18-*`）；文件所有权先声明；**交接用 `subagent` 不用 `subagent_fork`**；
9. **每轮必须有工具调用或文件改动**——禁止「时间 XX:XX——执行」「执行。快。省 token」这类空话（自循环标志）；
10. **完成必须有证据**（测试/命令/文件/数值），没有证据只能报「未完成」。
