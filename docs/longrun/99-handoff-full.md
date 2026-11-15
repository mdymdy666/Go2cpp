# 99 完整交接文档（Go2Cpp，2026-11-15 14:35）

> 本文档是**完整版**交接说明：项目总结构、每个目录的作用、模块清单、当前任务、卡点、进度、恢复入口。
> 前一份简版见 `docs/longrun/98-handoff.md`。

---

## §1 项目总览

- **名称**：Go2Cpp —— 把 Go 的核心能力（并发/网络/IO/序列化/工具库）用 C++23 复刻，**Go 风格 API + C++ 性能**；
- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL，**唯一真树**；`E:\CodexWorkspace\Go2Cpp` 是**过期副本**，只有 `log/`、`.dsh_tmp/`，**改了不生效**）；
- **git**：分支 `feat/isolated`，HEAD `e07398f`（约 760+ commits）；
- **规模**：`src/` 31 个模块目录、`include/go2cpp/` 45+ 个头目录、`tests/` 36 个测试目录、**8,434 个公开 API**（API 覆盖率 73.71%，下限）；
- **语言/标准**：C++23（GCC 13.3 / MSVC 14.44），CMake 3.20+，Ninja（WSL）/ VS 2022 生成器（Windows）；
- **双平台**：Linux（WSL2，主开发/测试）+ Windows 10 x64（MSVC，本机运行验证）。

---

## §2 根目录总结构（17 个目录 + 关键文件）

| 目录 | 作用 |
|---|---|
| **`src/`** | **全部实现**（31 个模块子目录，见 §3）|
| **`include/go2cpp/`** | **公共头文件**（与 `src/` 模块一一对应；根路径 `.hpp` 是兼容转发头）|
| **`tests/`** | **测试**（36 个子目录按模块分；`test_main.cpp` 是统一入口；`common/` 是测试基建，含 `temp_dir.hpp` 的 `MakeTempDir`）|
| **`cmake/`** | **36 个 CMake 模块文件**：`Go2CppModules.cmake`（24 个常驻 target 与别名）、`Go2CppOptions.cmake`（`GO2CPP_WITH_*` 开关）、`Go2CppTests.cmake`（测试注册，DEFER 机制）、各模块的 `Go2Cpp<Module>.cmake`、`Go2CppA3Bench.cmake`（A3 基准）、`toolchains/` |
| **`docs/`** | **设计与过程文档**（120+ 文件）：`modules.md`（模块索引）、`design.md`、`compatibility.md`、`extensibility.md`（可扩展性契约）、`INDEX.md`（总索引）、`longrun/`（长任务台账：`90-checkpoint.md` 等）、`reports/`（验收与审计报告）、`perf/`（性能）、`plans/`（计划）、`review/`（评审）|
| **`scripts/`** | **13 个运维/验证脚本**：`check_test_temp.sh`（测试临时目录规范检查，当前 0 违规）、`check_build_freshness.sh`、`ci.sh`、`run_bench_scale_5rounds.sh`（5 轮基准）、`run_concurrency_audit.sh`、`verify_tls_alpn.sh`、`windows/`（Windows 验证脚本）|
| **`examples/`** | **15 个可编译可运行的示例**（A1 易用性验收要求 examples 15/15）|
| **`benchmarks/`** | 基准程序（与 `tests/bench/` 互补；A3 的 `a3_*_bench.cpp` 在 `tests/bench/`）|
| **`tools/`** | 辅助工具（代码生成、迁移脚本等）|
| **`third_party/`** | 第三方依赖（如 picoquic 薄封装相关）|
| **`bpf/`** | eBPF 相关（Linux hook 模块用）|
| **`DebugTooling/`** | 调试工具（debug 模块的配套）|
| **`ArchitectureDiagram/`** | 架构图源文件 |
| **`mcp/`** | MCP 相关（模型上下文协议工具）|
| **`collab/`** | 协作相关（agent 协作的辅助文件）|
| **`NextStep/`** | 下一步计划草稿 |
| **`user/`** | 用户侧内容 |
| **`app/`** | 应用层示例/集成 |
| **`log/`、`temp/`、`Testing/`** | 运行时产物（**不提交**）|

**关键根文件**：`CMakeLists.txt`（主构建，`include(cmake/Go2CppTests.cmake)` 在第 109 行）、`README.md`、`AGENTS.md`（项目级 agent 规则）。

---

## §3 模块清单（`src/` 31 个目录 → 职责 + CMake target）

### 3.1 基础层（Go 语义复刻）

| 目录 | 职责 | target |
|---|---|---|
| `tools` | 错误链、`defer/panic/recover`、`SelectLoop`/`EventBatch`、默认调度器入口 | `go2cpp::error`、`go2cpp::control_flow` |
| `concurrency` | **Scheduler（G/M/P）**、Fiber 与栈、FiberLocal、Context、Channel、同步原语、Future、Timer | `go2cpp::scheduler`、`fiber`、`context`、`channel`、`sync`、`future` |
| `os` | `os::File`（Open/Create/Read/Write/Seek/Stat/Sync/Truncate）、目录遍历、符号链接、环境变量、`Args` | `go2cpp::os` |
| `path` | 路径处理（`filepath` 语义）| `go2cpp::path` |
| `math` | 数学函数 | `go2cpp::math` |
| `container` | 容器（与 Go 的 slice/map 语义靠拢）| `go2cpp::container` |
| `encoding` | 编码（base64/hex 等）| `go2cpp::encoding` |
| `compress` | 压缩 | `go2cpp::compress` |
| `hash` | 哈希（**SHA-1 已用 SHA-NI 优化，9.9×**）| `go2cpp::hash` |
| `bufio` | 缓冲 IO | （header-only 或并入 network）|
| `json` | JSON（17 个测试文件，含 number contract）| `go2cpp::json` |
| `reflect` | 反射（codec/crossplatform 测试）| `go2cpp::reflect` |

### 3.2 网络与 IO

| 目录 | 职责 | target |
|---|---|---|
| `network` | **IOManager + epoll 后端**、FD 管理、Socket、Address、ByteArray、Framer、**HTTP/1.1 + HTTP/2 全栈**（hpack/frame/stream_state/connection/transport）、SSE、WebSocket、Hook | `go2cpp::io`、`go2cpp::network`、`go2cpp::hook`（仅 Linux 共享库）|
| `net` | 地址/端口工具 | `go2cpp::net` |
| `rd_net` | RD 网络扩展 | `go2cpp::rd_net` |
| `relay` | 中继（心跳/租约/hub/pipe）| `go2cpp::relay` |
| `tunnel` | **隧道/多路复用**（`TunnelClient`/`TunnelServer`、mux、握手 fatal 已修 `c74f5d9`）| `go2cpp::tunnel` |
| `p2p` | **STUN（RFC 5389 子集）、四类 NAT 检测、ICE 候选/信令、UDP 打洞、简化 TURN、TCP 同时打开、`P2PChannel`** | `go2cpp::p2p`（默认 ON）|
| `storage` | 存储（审计/cross 测试）| `go2cpp::storage` |
| `frame` | 帧编解码（9B 帧头相关）| `go2cpp::frame` |

### 3.3 应用与分布式

| 目录 | 职责 | target |
|---|---|---|
| `app` | **应用层流表框架**：9B 帧头、流状态机、两级窗口、依赖树+WFQ、资源分块/校验/续传、KV 流、Bento/HTTP 传输适配 | `go2cpp::app`（默认 OFF）|
| `bento` | **HTTP/WS 服务 + 帧编解码 + PeerHub**（`omni_server`）| `go2cpp::bento`（见 `Go2CppBento.cmake`）|
| `rpc` | RPC（协议/流/cross 测试）| `go2cpp::rpc` |
| `distributed` | **选主/锁/注册/追踪**（election/lock/registry/trace，含跨进程 trace）| `go2cpp::distributed` |
| `kv` | 内存 KV（并发/恢复测试）| `go2cpp::kv` |
| `config` | `ConfigVar<T>`、INI 快照、变更监听与热加载事务 | `go2cpp::config` |
| `metrics` | 指标（Prometheus 适配）| `go2cpp::metrics` |
| `logging` | 日志等级、Formatter/Item、Sink、Logger 父级传播 | `go2cpp::log` |

### 3.4 垂直领域

| 目录 | 职责 | target |
|---|---|---|
| `media` | **WebRTC 全家桶**：RTP/RTCP/SRTCP/SRTP（**AES-NI + SHA-NI，0.742× OpenSSL**）、DTLS、jitter buffer、pacer、GCC/TWCC、FEC、transport（`UdpRtpTransport`）、pipeline、audio | `go2cpp::media` |
| `debug` | 调试（CLI、信号 dump、平台测试）| `go2cpp::debug` |
| `platform` | **跨平台抽象**（`WaitFd`/`FileIO` 等；P2-13 的 `EBADF` 已修）| `go2cpp::platform` |

**注**：`include/go2cpp/` 另有 **header-only** 模块：`cache`（LRU/2Q/W-TinyLFU/GDSF/ARC/CLOCK）、`core`（`parking_condition`/`status`/`timer`，**非稳定 API**）。

---

## §4 构建与验证

### 4.1 WSL（主开发环境）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-bento-wsl -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON
cmake --build .build-bento-wsl -j8
./.build-bento-wsl/go2cpp_tests          # 全量单体（约 50s）
GO2CPP_TEST_FILTER=io ./.build-bento-wsl/go2cpp_tests   # 按模块过滤
```

- **主 build `.build-bento-wsl`**：`GO2CPP_WITH_MEDIA=OFF`、`GO2CPP_WITH_APP=ON`、`GO2CPP_WITH_P2P=ON`、`GO2CPP_WITH_BENTO=ON`；
- **media 用 `.build-media-nox11`**（`GO2CPP_WITH_MEDIA=ON`、X11 关）；
- 其他历史 build：`.build-p202`、`.build-p101`、`.build-p210`、`.build-examples`、`.build-a2-gaps`、`.build-g10wire`、`.build-f18-*`（收尾专用）。

### 4.2 Windows（本机运行验证，**唯一合法路线**）

```powershell
# 1) 同步真树到 Windows（robocopy 增量）
# 2) 构建
& "D:\Program Files\CMake\bin\cmake.exe" --build E:\CodexWorkspace\Go2Cpp-sync-build --config Release -- /m:8
# 3) 逐 exe 跑（150s 超时，汇总 docs/reports/windows-test-runNN.md）
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\win_round18_keep.py
```

- **源**：`E:\CodexWorkspace\Go2Cpp-sync`（从 WSL 真树 sync）；
- **build**：`E:\CodexWorkspace\Go2Cpp-sync-build`，`-G "Visual Studio 17 2022" -A x64 -DGO2CPP_WITH_TLS=OFF`；
- **已知 flaky**：`debug_scheduler:272/283`、`test_locks`、`test_timer_replay`、`test_dynamic_scheduler:358`（`worker_count() >= 3`）、`go2cpp_p2p_cross_test`（15% 丢包断言）；
- **SKIP 合法**：`p2p_test_p2p_interprocess` rc=77（Chromium `GTEST_SKIP` 惯例）。

### 4.3 质量门禁

| 检查 | 命令 | 当前 |
|---|---|---|
| 临时目录规范 | `bash scripts/check_test_temp.sh` | **0 违规** |
| 构建新鲜度 | `bash scripts/check_build_freshness.sh` | 通过 |
| 全量测试 | `ctest --test-dir <build> -j8` | Linux 通过 |

---

## §5 两个大任务的完成状态

### 大任务 1（四阶段验收）

| 维度 | 状态 | 证据 |
|---|---|---|
| **A1 跨平台** | ✅ | Windows 编译 0 错；**第十七轮 120/122**（有效 120/120，剩 SKIP + known flaky）|
| **A2 测试增强** | ✅ **15/15** | 每模块四类（≥1M 压测 / ≥10 万随机固定种子 / ≥3 场景 / 混合+变异）；media ④ 60 checks、app ①②④ 214,597 checks |
| **A3 性能** | ✅ **15/15** | 六项齐全；关键：**network-N1 0.9365×**（vs nginx，反快 6.8%）、**SRTP 0.742×**（vs OpenSSL）、bento S1 1.0158×；**app 无工业对照（代码级 1.947×）**、bento S3 帧 2.688×（**未达标，根因强制 CRC32**）|
| **A4 正确性** | ✅ | 15 模块全收敛（P1=0）；**P1-01 独立审查 closed**（`66e96fa`，5/5 ASan 无 UAF、变异 5/5 复现 core）|
| **工程质量** | ✅ | `check_test_temp` 0 违规；全量构建 0 error |
| **易用性** | ✅ | Doxygen 三层（1,110 警告 → 106 首层）；examples 15/15；README 15/15 |
| **API 覆盖率** | ✅（下限）| 8,434 API / **73.71%** 直接引用 |

### 大任务 2（WebRTC）

✅ **16 个 G 全部完整**：G1–G11 + G13–G15（G12 由 G5 覆盖），含 RTCP/SRTCP（70,511 checks）、jitter（17,476）、TURN（254/246）、pacer（2,504）、transport（281）、audio（409,355），以及 `UdpRtpTransport` 接 pipeline（`e09554c`）。

---

## §6 当前正在进行的任务

**「大任务 1/2 彻底收尾」**（`docs/longrun/97-final-plan.md`，30 分钟/轮）：

| 轮 | 阶段 | 状态 |
|---|---|---|
| **F1** | A3 补 p2p / bento | ✅ `6e4a47b` |
| **F2** | P1-01 独立审查 | ✅ `66e96fa`（**closed**）|
| **F3–F5** | backlog P2 清零 | 🔄 **进行中**：已清 **13 条**（P2 第 1 批 5 条 `dda27d7`、第 2 批 7 条 `e6cf397`、**P2-11 `e07398f`**）|
| **F6** | Windows 第十八轮 | ⬜ 未跑（脚本 `.dsh_tmp/win_round18_keep.py` 已备）|
| **F7** | 最终汇总 + 停定时任务 | ⬜ 未做 |

**停止条件**：A3 15/15 ✅ + backlog P1/P2 清零（或全部有明确不修理由）+ Windows 第十八轮全绿。

---

## §7 卡点（截至 HEAD `e07398f`）

| # | 卡点 | 状态 | 说明 |
|---|---|---|---|
| 1 | **P2-11** `PeerMaxFramePayloadIsHonored` 2 failures | ✅ **已修**（`e07398f`，**208 checks + 变异验证**）| 改为「对端 SETTINGS MAX_FRAME_SIZE 限制出站 DATA」；`connection.hpp +3 / connection.cpp +11 / test +32` |
| 2 | **P2-04** p2p 4 子项 | ⚠️ **改动已入库但未逐条核对**（`2465baf`，p2p 111/0）| **需一次独立审查**：是否真的覆盖了 TryDirect/STUN source 校验、keepalive 驱动、Connect 候选读取、kRelayed 探测 |
| 3 | **P2-15** bento `omni_server_m1` Windows 并发失败 | ⬜ 未开始 | L 级 |
| 4 | **P2-16** tunnel API 覆盖率 47.55% | ⬜ 未开始 | M 级（最低覆盖模块）|
| 5 | **P2-13 剩 5 子项**（platform）| ⬜ 未开始 | S 级 |
| 6 | **P2-03-1**（LoadLibraryA）/ **P2-12-2**（65536 槽表）| ⚠️ Windows 真实路径未验证 | 仅代码审查 + mingw 交叉 |
| 7 | **bento S3 帧编解码 2.688×**（vs protobuf）| ⚠️ **未达标**，根因强制 CRC32（扣除后 202/72 Ir 反低于 protobuf）| 需决定「是否取消强制 CRC」|
| 8 | **`Delegation depth` 已满** | ⚠️ 环境限制 | 子 agent 可能不能再派孙子 agent |

---

## §8 恢复入口

1. **先读**：`docs/longrun/97-final-plan.md`（收尾计划）+ 本文档 + `90-checkpoint.md` §15（5 项如实保留）+ `docs/reports/backlog.md`（56 条，含最新更新）+ `10-progress.md` 最后 100 行；
2. **再跑**：`bash scripts/check_test_temp.sh`（应 OK）+ `cmake --build .build-bento-wsl --target go2cpp_tests -j8`（应 0 error）；
3. **确认状态**：`git log --oneline -3` + `git status --porcelain`（工作树应有 3 个未跟踪：`.dsh_tmp_p2c/`、`tests/bench/gen/tools_bench.pb.cc`、`tests/bench/tools_bench.proto`、`tests/network/http_loadgen.go`——**不要提交它们**）；
4. **下一动作**：F6（跑 Windows 第十八轮）→ 依结果决定 F7；或先做 §7 的 #2（P2-04 独立审查）。

---

## §9 硬规则（必须遵守）

1. **真树路径写死**：`/UserData/CodexWorkSpace/Go2cpp`，**不是** `E:\CodexWorkspace\Go2Cpp`（旧副本）；
2. **禁 PowerShell 写代码**：WSL 用 `wsl bash -lc`；Windows 杂务写 Python 到 `.dsh_tmp/` 再 `python xxx.py`；
3. **git 网络操作在 Windows 侧**（WSL 内 DNS 返回 `::1`，push 必失败）；
4. **提交指名文件**：`git commit -m "..." <file1> <file2>`，**禁止 `git add -A` / 裸 commit**；
5. **不许把失败写成通过**；跑不出来写「未测 + 原因」；
6. **每模块 ≥3 次独立审查**才收敛；性能改动后复测正确性，正确性改动后复测性能；
7. **新测试纯 ASCII**；临时目录用 `tests/common/temp_dir.hpp` 的 `MakeTempDir`；
8. **≤2 子 agent 并发**；独立 build；文件所有权先声明。
