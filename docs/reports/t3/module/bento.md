# T3 模块审查：bento（三阶段重做版）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本；开工先 `ls src/bento include/go2cpp/bento` 确认存在）
- **分支 / HEAD**：`feat/isolated` / `a59b17f`（审查基线，`git rev-parse --short HEAD` 实测）；
  审查期间 HEAD 前进到 `0a26f8f`（`docs(t3): module audit index`，只新增 `docs/reports/t3/README.md`；
  `git diff a59b17f..0a26f8f -- src/bento include/go2cpp/bento docs/modules/bento-*.md` 为空）
- **审查时间**：2026-11-17 19:24–19:36（Asia/Shanghai）
- **构建**：`.build-t3-bento`（`cmake -B .build-t3-bento -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_TLS=OFF`；本次新建）
- **只读范围**：`src/bento/**`、`include/go2cpp/bento/**` 未改动（`git status --porcelain src/bento include/go2cpp/bento` 为空）
- **写入范围**：本报告、`docs/modules/bento-{foundation,transport,session,servers,modules,security,scenarios,roadmap,app}.md`、`examples/bento/`（新建）
- **引用约定**：`file:line` 指当前 HEAD；性能数字全部标注测量条件（负载、绑核、轮数）

> **时效（2026-11-26）**：本文为 2026-11-17 / `a59b17f`→`0a26f8f` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-network-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 项 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 默认配置 | **达标（有开箱缺口）** | `GO2CPP_WITH_BENTO` 默认 **OFF**（`cmake/Go2CppBento.cmake:17`）；`GO2CPP_BENTO_TESTS` 默认 **ON**（`:363`）；`OmniNetConfig` 默认 `kTcp+kHttp+kBlocking+kGmp+127.0.0.1:0`（`omni_server.hpp:218-226`）；默认 OFF 时**无任何 bento 目标**，开箱零影响，但也没有「一条命令试跑」的示例（§1.4） |
| 2 | 扩展性 | **部分达标** | 新增 `TransportKind` = **1 枚举 + 10 个分派点**（`omni_server.cpp` 31 处引用）；新增 `ProtocolKind` = **1 枚举 + 7 个分派点**（26 处引用）；新增 Link 帧类型 = **66 处 `case FrameType::`**（protocol.cpp 33 / peer_hub.cpp 22 / link.cpp 11）；`PeerHub`/`Relay` 是 `final` 类、无虚接口（§2） |
| 3 | 性能 | **达标（比值）/ 绝对值受负载污染** | 本次：`omni_server_m1` 273 checks、5 轮 **0.20–0.22 s，中位 0.22 s，CV≈3.7%**；S3 帧 5 轮比值 **2.61×/2.59×**（历史 2.688×/2.543×；对 protobuf 无 CRC，异口径——同 CRC 0.80×/0.81× ✅，§3.7）；S2 WS/HTTP **1.516×**（历史 1.089×）；S1 引用历史 **1.0158×**（§3） |
| 4 | public API | **达标（0 删除）** | `include/go2cpp/bento/**` 50 头文件 **434 个 public 方法**，**39 个 tests-only 候选**逐条判定：0 删除、5 条标注「测试辅助」、1 条脚本假阳性（§4） |
| 5 | 用法演示 | **已改进** | `tests/bento` 108 文件 / ctest **58 项**（`.build-t3-bento` 实测）；无 examples → 新增 `examples/bento/README.md`；P2-15 stop-context 修复在 `http_server.hpp:302` + `http_server.cpp:359/415/760`；B/L 明细引用 `p2-17-details.md`（§5） |
| 6 | 文档时效 | **已改进（9 篇全部复核）** | 9 篇全部带旧基线（`afc135a`/`046d39f`）；过期 7 类、**修正 15 处**（含 58 vs「6/48 个测试」、`bento-security.md` 反向引用、MTU/CRC 缺口、默认 OFF 开箱体验）（§6） |
| 7 | 总结论 | **达标 + 已改进** | 遗留项见 §7.3：`PeerHub`/`Relay` 非插件式、行号全量漂移、S1 未复测（均为只读或环境限制，本轮不修生产代码） |
| 8 | 第 6 批补审（§8–§10） | **已完成** | 8 条缺陷（4×P2 + 4×P3，均 file:line）；public API 435 个名字 100% 分类（直接调用 325 = 74.7%）；安全审计 6 项逐条；补测 `tests/bento/test_bento_hardening.cpp` **65 checks / 0 failures**（`ctest -R bento_hardening` 1/1 通过） |

---

## 1. 默认配置与默认可用能力

### 1.1 CMake option 默认值

| option | 默认 | 定义位置 | 影响 |
|---|---|---|---|
| `GO2CPP_WITH_BENTO` | **OFF** | `cmake/Go2CppBento.cmake:17` `option(GO2CPP_WITH_BENTO "Build the Bento minimal UDP transport" OFF)` | 不进入子目录，`go2cpp_bento*` 全部目标不存在；主工程其余模块零影响 |
| `GO2CPP_BENTO_TESTS` | **ON** | `cmake/Go2CppBento.cmake:363` `option(GO2CPP_BENTO_TESTS "Build Bento transport tests" ON)` | 只在 `GO2CPP_WITH_BENTO=ON` 的 `if` 块内求值（`:24`），可独立于 `GO2CPP_BUILD_TESTS` 打开（`:12-16` 注释） |
| 组合行为 | — | `cmake/Go2CppBento.cmake:889-891` | `message(STATUS "Bento transport: ON (tests=${GO2CPP_BENTO_TESTS})")` / OFF 分支打印启用提示 |

实测配置输出（`.build-t3-bento`）：

```
-- Bento transport: ON (tests=ON)
-- TLS transport: OFF (TlsTransport stubs; OpenSSL not linked)
```

### 1.2 `OmniNetConfig` 默认值（`include/go2cpp/bento/net/omni_server.hpp:218-226`）

| 字段 | 默认 | 含义 |
|---|---|---|
| `mode` | `IoMode::kBlocking`（`:219`） | M1 只做校验，实际语义由后端决定 |
| `transport` | `TransportKind::kTcp`（`:220`） | 默认 TCP |
| `protocols` | `{ProtocolKind::kHttp}`（`:221`） | 默认 HTTP/1.1 |
| `concurrency` | `ConcurrencyKind::kGmp`（`:222`） | 映射为后端内置线程 |
| `bind` | `{"127.0.0.1", 0}`（`:204-206`） | 回环 + 内核分配端口（`Port()` 可取） |
| `link_psk` | 空（`:224`） | **空 = 明文**；`BuildLinkConfig` 据此把 `require_encryption` 置 `false`（`omni_server.cpp:225`） |
| `limits` | 见 §1.3 表 | `max_connections=1024`、`inbound/outbound_capacity=256`、`max_message_bytes=1 MiB`、`idle_timeout=60 s`、`write_timeout=30 s`、`close_timeout=5 s`、`worker_threads=0`（HTTP 后端用 4） |

`Limits` 全部默认值：`omni_server.hpp:179-194`（`max_connections_per_peer=64`、`read_buffer_bytes=64 KiB`、`per_connection_budget_bytes=2 MiB`、`max_accept_per_tick=64`、`max_requests_per_connection=100`、`http_max_header_bytes=64 KiB`、`accept_timeout=1000 ms`）。

### 1.3 传输层默认阈值（MTU / 重传 / 窗口 / 心跳）

| 参数 | 默认 | 位置 |
|---|---|---|
| 单帧载荷上限 | `kMaxFramePayload = 1300` B，帧头 `16` B（总 1316 B） | `protocol.hpp:175`、`:107` |
| STREAM 分片 | 每片 1292 B（`kStreamFragmentHeaderBytes=8`），单消息上限 256 片 ≈ 330 KB | `protocol.hpp:417-418`、`channel.hpp:153-157` |
| VIDEO 分片 | 1200 B/片 | `channel.hpp:836` |
| 路径 MTU | `PathMtu()` 无探测/无 ICMP 时保守 **1200**；PMTUD **默认关闭**，开启后上限 1500 | `link.hpp:476-477`、`:147`、`:149` |
| 重传 | 快速重传门限 **3** 个重复 ACK；PTO 下限 **50 ms**、上限 **2000 ms**；初始 RTT **200 ms**；PTO/快速重传批量 8/16 | `channel.hpp:251-271`、`:342-350`、`:95-107` |
| 发送/接收窗口 | `kSendWindow=256`、`kReceiveWindow=512` 条；流控 `initial_max_data=1 MiB`、刷新 200 ms | `channel.hpp:251-253`、`:355` |
| 心跳 | Link/PeerHub `heartbeat_interval_ms=500`、`peer_timeout_ms=3000`（PeerHub 5000）、独立 ACK 20 ms | `link.hpp:88-92`、`peer_hub.hpp:110-112` |
| 握手 | `handshake_timeout_ms=5000`、HELLO PTO 200→2000 ms、最多 **16** 次（Link）/ **10** 次（PeerHub）、每轮冗余 2 份 | `link.hpp:88-99`、`peer_hub.hpp:113-116` |
| 独立 `Heartbeat` 类 | 30 s / 90 s（连续丢 3 个心跳判死） | `heartbeat.hpp:74-76` |
| 安全默认 | `require_encryption=true`、`enable_x25519=true`、`allow_legacy_peer=false`、重放窗口 30 s、0-RTT 票据 60 s | `link.hpp:118-145`、`peer_hub.hpp:126-136` |

> 两套心跳不要混：`LinkConfig`/`PeerHubConfig` 的数据面心跳是 **500 ms/3–5 s**；`bento::Heartbeat` 是旁路通用定时器（30 s/90 s）。`bento-transport.md` §3.5 写的 30 s/90 s 只适用于后者（已复核，正确）。

### 1.4 默认可用能力与开箱体验

**默认构建（`GO2CPP_WITH_BENTO=OFF`）**：`if (GO2CPP_WITH_BENTO)` 整块跳过（`cmake/Go2CppBento.cmake:24-893`），**没有任何 `go2cpp_bento*` 目标、也不注册 bento 测试**；主工程体积/构建时间零影响。这是「默认 OFF」的设计目标（`:10` 注释）。

**显式打开（本构建）**：`-DGO2CPP_WITH_BENTO=ON` → 58 个 `bento_*` ctest + 6 个服务端 + OmniNetServer。

**开箱即可用的能力**：
1. `NetServer::Create(OmniNetConfig{})` + `Start()` 即得 HTTP 服务（TCP + HTTP/1.1，回环、内核端口），零额外配置；
2. UDP 需显式 `transport=kUdp, protocols={kLink}`，且默认 `link_psk` 为空 → **明文**（`omni_server.cpp:225`），仅限本机/测试；要加密必须配 32B PSK（`ValidateConfig` V9 校验长度，`omni_server.cpp:1208-1214`）；
3. 直接用 `Link`/`PeerHub` 时默认 **要求加密**（`link.hpp:118`、`peer_hub.hpp:126`），没有 PSK 会得到 `SecurityError::kEncryptionRequired`——与 Omni 层的明文默认相反，文档已分别写明。

**缺口**：没有 `examples/bento/` 可执行示例（§5.2），默认 OFF 的用户无法「一条命令看到效果」；已用 README 索引改善（§5.2）。

---

## 2. 扩展性：扩展点与「新增需改几处」

### 2.1 扩展点清单

| 扩展点 | 形态 | 位置 | 是否插件式 |
|---|---|---|---|
| `Link` 帧类型 | `enum class FrameType`（8 种 + P2 扩展） | `protocol.hpp:196-217` | 否：新增需改 3 个文件的 66 处 `case` |
| Link 通道语义 | 固定 3 个通道常量（move/click/video）+ `kMaxChannels=8` | `protocol.hpp:191-193`、`peer_hub.hpp:327` | 否：通道号是协议常量，新增视频类通道要改 `VideoChannel` |
| `TransportKind` | 枚举 4 值（TCP/UDP/TLS/Memory） | `omni_server.hpp:120-125` | 半插件：新增值要改 10 个分派点 + 写后端 |
| `ProtocolKind` | 枚举 5 值（HTTP/SSE/WS/Link/Raw） | `omni_server.hpp:128-135` | 半插件：新增值要改 7 个分派点 + 写 handler 适配 |
| `PeerHub` | `final` 类，配置 + 4 个回调 + `LogHook*` | `peer_hub.hpp:202-207`、`:115-121` | 否：无虚接口，扩展靠改类或组合 |
| `Relay` | `final` 类 + `RelayOptions`（8 个可调字段） | `relay.hpp:124-151`、`:208` | 否：无传输抽象缝，只能改 `Relay` 内部 |

### 2.2 新增一个 `TransportKind` 需要改几处 = **1 + 10**

`TransportKind::` 全仓 **32 处**：`omni_server.hpp:1`（枚举定义）+ `omni_server.cpp:31`。按函数去重后 10 个分派点：

| # | 位置 | 作用 |
|---|---|---|
| 1 | `omni_server.hpp:120-125` | 枚举值 |
| 2 | `omni_server.cpp:87-95` | `IsKnown(TransportKind)` 白名单 |
| 3 | `omni_server.cpp:120-131` | `TransportName()`（日志/诊断） |
| 4 | `omni_server.cpp:153-164` | `TransportSupportsProtocol()` 兼容矩阵 |
| 5 | `omni_server.cpp:451-486` | `Start()` 后端启动分支（UDP/TCP 各一段） |
| 6 | `omni_server.cpp:755-792` | `Stats()` 映射（UDP/TCP 分支） |
| 7 | `omni_server.cpp:782-792` | `ConnectionCount()` |
| 8 | `omni_server.cpp:1157-1205` | V5 TLS 拒绝 + V7 实现门（`switch` 4 个 case）+ V8 Poll 检查 |
| 9 | `omni_server.cpp:1224-1243` | `Create()` 后端构造 `switch` |
| 10 | `omni_server.cpp:563/594` | Memory 专属路径判断 |

另需：新后端类（如 TLS 需 `TlsTransport`/`HttpServer` 的 TLS 变体）+ CMake 目标 + 视图 API（`AsXxxServer()`）。结论：**非插件式，新增传输是「枚举 + 10 点 + 后端」的侵入式改动**。

### 2.3 新增一个 `ProtocolKind` 需要改几处 = **1 + 7**

`ProtocolKind::` 全仓 **27 处**（`omni_server.hpp:1` + `omni_server.cpp:26`）。去重后 7 个点：

| # | 位置 | 作用 |
|---|---|---|
| 1 | `omni_server.hpp:128-135` | 枚举值 |
| 2 | `omni_server.cpp:97-107` | `IsKnown(ProtocolKind)` |
| 3 | `omni_server.cpp:133-152` | `ProtocolName()` |
| 4 | `omni_server.cpp:153-164` | 每个 transport 的协议白名单（4 个 case） |
| 5 | `omni_server.cpp:1144-1150` | V3 兼容矩阵校验（自动遍历 `protocols`） |
| 6 | `omni_server.cpp:1165-1200` | V7 各 transport 的实现门（UDP 只 Link、TCP 只 HTTP/SSE、Memory 只 Raw） |
| 7 | `omni_server.cpp:1290-1310`、`:1380-1420`、`:1500` | 协议分派/嗅探/视图（`kHttp`/`kSse`/`kLink`/`kRaw` 分支） |

另需：handler 适配层（HTTP/SSE 共用 `HttpServer`，WS 需 `WsServer` 但目前 M1 未接）+ 视图 API。结论：**与传输同级的侵入式改动**。

### 2.4 新增一个 Link 帧类型 = **66 处 `case FrameType::`**

- `protocol.cpp` **33 处**（帧长度校验、`BuildFrame`、`ParseFrame`、`FrameSize`、各类型边界检查）
- `peer_hub.cpp` **22 处**（`DispatchFrame` 分派 + 各通道路由）
- `link.cpp` **11 处**（`OnFrame` 分派 + 发送路径）

新增帧类型还要改 `FrameType` 枚举 + 线格式文档 `tests/bento/PROTOCOL.md`（v2 定义）。结论：**帧类型是最贵的扩展点**（66 处 + 文档）。

### 2.5 `peer_hub` / `relay` 的扩展性

- `PeerHub final`（`peer_hub.hpp:202`）：无虚函数、无传输注入；每 peer 独立密钥（`SetPeerPreSharedKey`）、4 个回调、`LogHook*`、`reliable`/`fec` 配置可调，但**新增传输/新帧类型必须改类内 `DispatchFrame`**（22 处 case）。
- `Relay final`（`relay.hpp:208`）：`RelayOptions` 有 8 个可调字段（`relay.hpp:124-151`），但两条 `ITransport` 是唯一缝合点；无回调/中间件扩展。

**扩展性判定：部分达标**。`ITransport`/`AsXxxServer()` 是有效的组合缝，但 `OmniNetServer` 的分派点是「switch 列表」而非注册表，`PeerHub`/`Relay` 是封闭类——新增能力是「改 N 处 + 写后端」，不是「加一个插件」。

---

## 3. 性能基准

### 3.1 方法与环境

| 项 | 值 |
|---|---|
| 构建 | `.build-t3-bento`，Release（`-O2 -DNDEBUG`），g++ 13.3.0，Ninja |
| 绑核 | `omni_server_m1`/服务端 `taskset -c 2`，客户端 `-c 4`，帧基准 `-c 3` |
| 机器 | WSL2，AMD Ryzen 9 8945HX（12 vCPU），19 GiB；**测量期间 `load average 7.88–12.44`**（并行 agent 干扰，无法锁频：WSL2 无 `cpufreq`） |
| 基准源码 | `tests/bench/a3_bento_bench.cpp`（历史报告 `docs/reports/a3-bento-bench.md`） |
| 本次命令 | `taskset -c 3 .build-t3-bento/a3_bento_bench --frame --rounds 5 --iters 5000000`；`--client-ab 28501 28503 --rounds 5 --ops 3000`；`bento_test_omni_server_m1` 5 连跑 |

### 3.2 `bento_test_omni_server_m1` 时序（5 轮）

| 轮 | 1 | 2 | 3 | 4 | 5 | 中位 | 均值 | CV |
|---|---|---|---|---|---|---|---|---|
| 耗时（s） | 0.22 | 0.22 | 0.21 | 0.22 | 0.20 | **0.22** | 0.214 | **≈3.7%** |
| checks | 273 | 273 | 273 | 273 | 273 | — | — | 0 failures |

- 另一次首轮实测出现 **5.15 s 离群值**（8 轮中 1 次，12.5%），无失败；怀疑是 SSE/HTTP 关闭路径的调度长尾（与 P2-15 同族，Windows 侧已修 stop-context，Linux 未复现失败）。如实记录：**该测试有偶发长尾，但不是失败**。

### 3.3 S3 帧编解码（5 轮 × 5,000,000 次，1 KB 载荷）

| 实现/操作 | 中位 ns | CV | 与历史（2026-11-14）对比 |
|---|---|---|---|
| bento encode | 129.47 | 10.25% | 历史 67.70 ns（CV 0.819%） |
| bento decode | 110.08 | 6.70% | 历史 63.38 ns（CV 1.147%） |
| protobuf encode | 49.52 | 19.10% | 历史 25.18 ns |
| protobuf decode | 42.56 | 13.53% | 历史 24.92 ns |
| **比值 encode** | **2.6147×** | — | 历史 **2.688×** |
| **比值 decode** | **2.5865×** | — | 历史 **2.543×** |

**判读**：绝对值约为历史的 1.7–1.9 倍，但**比值与历史一致（2.61 vs 2.69、2.59 vs 2.54，偏差 <3%）**；CV 升高（10.25% vs 0.82%）与 `load average 12.44` 同向。即：**本次数据证明「比值口径」稳定，绝对值不可与低负载历史横比**。CRC 成本与决策引用 `docs/reports/bento-crc-decision.md`（强制 CRC32，保留；zlib 对照 263.0 ns/1 KB，bento CRC ≈42.5 ns）。

**2026-11-27 低负载复测（台账 P2）**：`taskset -c 2 .build-p204/a3_bento_bench --frame --rounds 3 --iters 200000`，n=3 个进程取中位，`load average 0.54`（1 min，三次进程期间稳定）：

| 实现/操作 | 中位 ns | 进程内 CV | 三次进程范围 |
|---|---:|---:|---:|
| bento encode | **69.97** | 0.90–1.37% | 66.97–70.22 |
| bento decode | **65.06** | 0.19–0.81% | 63.05–66.43 |
| protobuf encode | 24.47 | 0.53–2.00% | 24.28–27.14 |
| protobuf decode | 24.91 | 0.72–3.07% | 24.86–25.10 |
| **比值 encode** | **2.74×** | — | 2.58–2.89× |
| **比值 decode** | **2.61×** | — | 2.54–2.65× |

与历史（2.688×/2.543×）偏差 +1.9%/+2.7%，与 §3.3 受污染轮（2.6147×/2.5865×）同向；绝对 ns 比 §3.3 低约 45%（129.47→69.97）是负载从 12.44 降到 0.54 的结果，不是代码变化（二进制 mtime 2026-11-26 17:38，早于 docs-only 的 HEAD `8889c9b`）。结论：**帧编解码比值稳定在 2.6–2.7×，低负载复测与历史一致，无退化**。

### 3.4 S2 路径对照（HTTP vs WS echo，5 轮 × 3000 操作）

| 路径 | 中位 µs/次 | CV | 历史（低负载） |
|---|---|---|---|
| HTTP 1 KB | 112.10 | 8.15% | 120.88 µs（CV 1.108%） |
| WS 1 KB echo | 169.91 | 4.66% | 130.56 µs |
| **WS/HTTP** | **1.516×** | — | **1.089×** |

绝对 HTTP 与历史同量级（112 vs 121 µs），说明 HEAD 上 HTTP 路径未退化；WS 比值偏高（1.52 vs 1.09）与高负载下多一层帧封装/`TCP_QUICKACK` 的调度放大一致，**不是回归证据**（无低负载复测，不下结论）。

### 3.5 S1 HTTP 1 KB vs nginx：未复测，引用历史

- **理由**：(1) 需要 nginx 同窗口 A/B（`--serve` + nginx 同核、客户端交替），本次环境 `load average 12.44`，A/B 比值会被调度噪声放大；(2) 历史已有 5 轮低负载数据（CV 1.108%/0.559%），且本次 S2 的 HTTP 绝对值（112 µs vs 121 µs）与历史一致，无退化迹象。
- **历史结论（引用，不重复实验）**：bento **120.882 µs/请求** vs nginx **119.002 µs** = **1.0158×**（≤1.1 达标）；RSS **1.350×**（≤1.5 达标），Pss 1.809× 超副口径；数据量 0.936×；`libgo2cpp_bento.a` 指令数 144,546。

### 3.6 性能结论

- **达标（比值口径）**：S3 2.61×/2.59×（历史 2.69×/2.54×）、S2 HTTP 绝对值同量级、S1 引用 1.0158×；
- **不可判定/受污染**：本次所有 CV 偏高（S3 encode 10.25%、S2 HTTP 8.15%），原因是并行负载 12.44，不是代码问题；
- **缺失项**：S1 本次未跑（理由见 §3.5）；WS 仍无工业对照物（`websocat`/`wscat` 未安装，历史已如实标注）；WSL2 无锁频。

---

### 3.7 口径复核：2.61× 的对照物、payload 与 CRC 口径（R8，2026-11-29）

**对照物与口径（读源码确认）**：`tests/bento/bench_bento_bc.cpp` 的
`GO2CPP_BENCH_INDUSTRY_FRAME` 入口对 protobuf 3.21.12 / FlatBuffers 2.0.8 / msgpack 4.0.0
做同窗口 A/B。bento 帧 = 20 B 头 + 1 KiB payload + **强制 CRC-32**（覆盖头 16 B + payload）；
三个库**原生都不做应用层校验**。因此 §3.3 的 **2.61×/2.59× 是「bento（含 CRC）/ protobuf（无 CRC）」
的异口径比值**，不是「同功能实现」的对照。

**对等口径 = 同 payload + 同一 CRC-32**。本轮在 `HEAD f4599c3` 上用
`.build-caliber/bench_bento_industry`（`-O3 -DNDEBUG -std=c++20`、`taskset -c 2`、5 轮 median+CV）
复测，**主测窗口 `loadavg 1.22–1.32`（满足 <1.5 门禁）**，WSL2 12 vCPU：

| 实现（1 KiB） | median ns | CV | bento / 该实现 | 口径 |
|---|---:|---:|---:|---|
| bento EncodeInto / DecodeView | **62.904 / 59.691** | 0.25% / 0.20% | — | 头 + CRC |
| bento CRC-only | 57.010 | 0.16% | — | 仅校验 |
| protobuf encode / decode | 23.862 / 24.278 | 0.67% / 0.98% | **2.636× / 2.459×** | ❌ 无校验 |
| protobuf + 同 CRC-32 | 78.459 / 73.340 | 0.89% / 0.33% | **0.802× / 0.814× ✅** | ✅ 同校验 |
| FlatBuffers + 同 CRC-32 | 76.563 / 54.672 | 1.59% / 0.62% | **0.821× / 1.092× ✅** | ✅ 同校验（decode 逼近 1.1 上限） |
| msgpack + 同 CRC-32 | 65.104 / 103.929 | 0.47% / 0.35% | **0.966× / 0.574× ✅** | ✅ 同校验 |

与 2026-11-29 低负载轮（`HEAD 8738881`、loadavg 0.52/1.42/0.90、5 轮）对比：
2.633/2.517、0.802/0.806、0.844/1.092、0.966/0.632 → **除 msgpack decode（0.574 vs 0.632，差 9%，绝对 103.9 vs 94.2 ns）外，其余七项偏差 ≤2.7%**。
另在 `loadavg 3.15–3.38` 的高负载窗口复测一轮：2.631/2.471、0.801/0.810、0.822/1.094、
0.964/0.629；除 msgpack decode（0.574 vs 0.629）外，其余七项与低负载轮差 ≤0.012 → **比值对负载不敏感，绝对 ns 才敏感**。

**0.09 的差值（2.61 vs T2 2.68/2.52）来源**：不是 payload 或 CRC 口径变化——同一 bench、同一
1 KiB 语义载荷（wire 1027–1044 B，四库一致）、同一 CRC 覆盖范围；而是**负载窗口**：T2 轮
loadavg 12.44（CV 10.25%）、11-27 低负载 CV 0.9%、本轮主测 CV 0.2–1.6%。同窗口下
2.636/2.459 与历史（2.688/2.543）差值分别为 −0.052/−0.084。

**结论**：**2.61× 不是「对 protobuf 的 ≤1.1× 达标线」失败项，而是「强制 CRC vs 无校验」的
异口径**；同功能口径 **0.80×/0.81×（protobuf）、0.82×/1.09×（FlatBuffers）、0.96×/0.57×（msgpack）
全部 ≤1.1×，同口径达标**。R8-bento 结论：**关闭（口径错误）**。对外引用 2.6–2.7× 时必须同时标注
「对方无 CRC、bento 强制 CRC」，否则会得出错误结论。

> 口径边界（如实）：主测 loadavg 1.22–1.32；`taskset -c 2` 单核、5 轮 median+CV；WSL2 无
> `cpufreq` 不可锁频。本轮未改任何 `src/**`、`tests/**`、`include/**` 代码。

## 4. public API 面

### 4.1 统计口径

官方脚本 `scripts/scan_public_api.py` 扫全部 `include/go2cpp/**`（2969 个 public 方法 / 394 个 tests-only），bento 子集用同口径复跑（只扫 `include/go2cpp/bento/**`，`/detail/` 已排除）：

```
headers=50 public_methods=434 tests_only=39 nonpublic_or_unused=49
```

- **50** 个 public 头文件（`include/go2cpp/bento/{app,error,net,reflect}`）
- **434** 个 public 区段方法名（脚本口径：`public:` 后的函数声明）
- **39** 个「src 零引用、tests 有引用」候选（逐条判定见 §4.2）
- **49** 个「src 零引用」方法（其中 39 个被 tests 用，10 个仅声明未用——多为枚举/类型名误入，见 §4.3）

### 4.2 tests-only 39 条逐条判定

| # | 方法 | 头文件 | test 引用 | 判定 | 理由 |
|---|---|---|---|---|---|
| 1 | `resumed` | `link.hpp:498` | 67 | 保留 | 0-RTT 会话恢复的公开状态查询，调用方必须能区分首连/恢复 |
| 2 | `Info` | `log_hook.hpp:263` | 63 | 保留 | `LogHook` 公共日志级别便捷方法（生产用 `Emit`，但注入方需要） |
| 3 | `Trace` | `log_hook.hpp:253` | 49 | 保留 | 同上 |
| 4 | `sample_count` | `bwe_gcc.hpp:174` | 31 | **标注测试辅助** | GCC 内部采样计数，生产无消费；private 候选 |
| 5 | `outbound_size` | `pairing.hpp:317` | 28 | **标注测试辅助**（已知） | 出站队列长度断言用；private 候选 |
| 6 | `m_inner` | `error/bridge.hpp:289` | 26 | **假阳性** | 成员变量出现在构造初始化列表，被正则误判为方法 |
| 7 | `Beats` | `heartbeat.hpp` | 18 | 保留 | 文档 §3.5 已列为观测 API（心跳计数） |
| 8 | `IsTimedOut` | `heartbeat.hpp` | 18 | 保留 | 同上（超时状态） |
| 9 | `session_established` | `link.hpp:393` | 18 | 保留 | 握手完成状态查询（与 `LinkState` 互补） |
| 10 | `NextBeatMs` | `heartbeat.hpp` | 14 | 保留 | 观测（下次心跳时刻） |
| 11 | `SetSink` | `log_hook.hpp:193` | 14 | 保留 | 日志注入的唯一入口 |
| 12 | `Warn` | `log_hook.hpp:268` | 12 | 保留 | 级别便捷方法 |
| 13 | `TimeoutsFired` | `heartbeat.hpp` | 11 | 保留 | 观测 |
| 14 | `Debug` | `log_hook.hpp:258` | 10 | 保留 | 级别便捷方法 |
| 15 | `security_error` | `link.hpp:402` | 10 | 保留 | 安全失败原因（`kEncryptionRequired`/`kLegacyPeerRejected`）必需 |
| 16 | `TimeoutMs` | `heartbeat.hpp` | 9 | 保留 | 观测 |
| 17 | `ResetStats` | `log_hook.hpp:297` | 8 | 保留 | 测试隔离；也便于运行期重置统计 |
| 18 | `IntervalMs` | `heartbeat.hpp` | 6 | 保留 | 观测 |
| 19 | `ToBentoCode` | `error/bridge.hpp` | 6 | 保留 | 错误码桥接公开函数 |
| 20 | `LastActivityMs` | `heartbeat.hpp` | 5 | 保留 | 观测 |
| 21 | `SetOnTimeout` | `heartbeat.hpp` | 5 | 保留 | 超时回调注入 |
| 22 | `connection_count` | `socks5.hpp:341` | 5 | 保留 | 服务端观测（测试用于并发断言，生产监控也需要） |
| 23 | `has_sink` | `log_hook.hpp:199` | 4 | 保留 | 注入状态查询 |
| 24 | `watermark` | `relation.hpp:79` | 4 | 保留 | 因果序观测（BARRIER 语义调试必需） |
| 25 | `Inner` | `error/bridge.hpp:286` | 3 | 保留 | `BentoAdapter` 取原错误的唯一途径 |
| 26 | `SetMinLevel` | `log_hook.hpp:205` | 3 | 保留 | 运行期调级 |
| 27 | `VerifyKey` | `pairing.hpp:187` | 3 | 保留 | `PairingAuthPolicy` 的 `virtual` 扩展点（不是死 API） |
| 28 | `MaxPayload` | `frame.hpp:354` | 2 | 保留 | `FrameDecoder` 配置读取 |
| 29 | `accumulated_delay_ms` | `bwe_gcc.hpp:150` | 2 | **标注测试辅助** | GCC 梯度观测，生产无消费 |
| 30 | `min_level` | `log_hook.hpp:211` | 2 | 保留 | 观测 |
| 31 | `session_count` | `mqtt.hpp:555` | 2 | 保留 | broker 观测 |
| 32 | `BentoAdapter` | `error/bridge.hpp:199` | 1 | 保留 | 错误桥接类型构造 |
| 33 | `BentoErrorDepth` | `error/registry.hpp` | 1 | 保留 | 深度上限常量 |
| 34 | `IsHolding` | `bwe_gcc.hpp:253` | 1 | **标注测试辅助** | GCC hold 状态，生产无消费 |
| 35 | `IsStopping` | `http_server.hpp:237` | 1 | 保留 | **必需**：文档要求 SSE 长循环观察它（`bento-servers.md` §2） |
| 36 | `hold_until_ms` | `bwe_gcc.hpp:249` | 1 | **标注测试辅助** | 同上 |
| 37 | `latest_bytes_per_sec` | `congestion.hpp:221` | 1 | 保留 | 拥塞控制器观测 |
| 38 | `pending_connect_nonce` | `pairing.hpp:313` | 1 | **标注测试辅助** | 测试断言辅助（与 `outbound_size` 同族） |
| 39 | `rate_bytes_per_sec` | `congestion.hpp:273` | 1 | 保留 | 带宽估算观测 |

**汇总**：0 删除；**5 条标注测试辅助**（`sample_count`、`outbound_size`、`accumulated_delay_ms`、`IsHolding`/`hold_until_ms`、`pending_connect_nonce`）；1 条假阳性（`m_inner`）；其余 33 条是真实公共观测/注入 API（文档已写入的 `heartbeat`/`log_hook`/`security_error` 等）。

**关于 `PushInbound`/`TakeOutbound`**（任务已知项）：**它们不在 bento 的 public API 面**——定义在 `include/go2cpp/network/http2/transport.hpp:195` 与配套 `TakeOutbound`，是 **network 模块 HTTP/2 的测试模拟传输**（`tests/network/test_connection.cpp:112-231` 使用）。bento 的 `MemoryTransport`（`memory_transport.hpp:59`）只有 `CreatePair/Connect/Read/Write/ShutdownWrite/Close`，没有这两个方法。判定：**不计入 bento；network 报告已覆盖**。

### 4.3 private 候选与建议

由于 `src/bento` 与 `include/go2cpp/bento` **只读**，本轮只判定不改。建议（下一轮可执行）：

1. **5 条测试辅助**：保留签名，但加 `/// @note 测试辅助（生产无消费者）` 注释；或迁到 `detail/` 命名空间（会破坏现有测试，需同步改 tests）；
2. **`LogHook` 的 `Info/Trace/Warn/Debug`**：`src/bento` 当前只用 `Emit`，这四个便捷方法实际只有测试调用——判定为「公共日志接口，保留」，因为注入方（用户代码）需要；
3. **`m_inner` 假阳性**：脚本改进项（在 `scan_public_api.py` 里排除初始化列表行），不影响 API 面。

---

## 5. 用法演示

### 5.1 `tests/bento` 覆盖（108 文件 / 58 个 ctest）

`ctest -N` 实测 **58 个 `bento_*` 测试**（另 `app_bento` 1 个 app 层）。按模块分组：

| 组 | ctest 名 | 数量 |
|---|---|---|
| 传输/帧/心跳/退避 | `bento_transport`、`bento_frame`、`bento_heartbeat`、`bento_backoff`、`bento_udp_batch`、`bento_ipv6` | 6 |
| 可靠通道/QoS/统计 | `bento_rtt_pto`、`bento_fast_retransmit`、`bento_stream_fragment`、`bento_unreliable_dropstale`、`bento_video_fragment`、`bento_congestion`、`bento_flow_control`、`bento_bandwidth`、`bento_protocol_ack_time`、`bento_stats_json` | 10 |
| FEC/PMTUD/0-RTT/迁移/并发 | `bento_fec`、`bento_fec_codec`、`bento_fec_adaptive`、`bento_pmtud`、`bento_zero_rtt`、`bento_conn_migration`、`bento_concurrent_send` | 7 |
| Link/PeerHub | `bento_link_loopback`、`bento_link_server` | 2 |
| 安全 | `bento_crypto`、`bento_secure_link`、`bento_secure_injection`、`bento_x25519`、`bento_x25519_handshake`、`bento_keystore` | 6 |
| 服务端/协议基准 | `bento_http_server`、`bento_ws_server`、`bento_mqtt`、`bento_coap`、`bento_socks5`、`bento_omni_server`、`bento_omni_server_m1`、`bento_bench_protocols` | 8 |
| 应用层 | `bento_command`、`bento_file_transfer`、`bento_zip`、`bento_backup`、`bento_upload`、`bento_fetch`、`bento_file_browser`、`bento_session`、`bento_session_control`、`bento_session_table`、`bento_pairing`、`bento_token_pairing` | 12 |
| 基础/弱网/诊断 | `bento_error`、`bento_reflect`、`bento_bwe_gcc`、`bento_log_hook`、`bento_bench_weaknet`、`bento_weaknet_proxy`、`bento_netem` | 7 |

**但**：这些都是单测/基准可执行文件，**不是「给第一次接触的人看的最小示例」**——`tests/bento` 有 `PROTOCOL.md`（线格式）与 `bento_tuning2.md`（调参记录），没有 examples。

### 5.2 examples 现状与已改进

- **现状**：`examples/` 下 14 个目录（audio/media/network/p2p/...），**没有 `bento/`**（`ls examples | grep bento` 为空）。
- **已改进**：新增 `examples/bento/README.md`——把「最小可跑入口」收敛到 3 条：`OmniNetServer` HTTP（默认配置，10 行）、`Link` 双端回环、`Relay` 字节转发；每条指向 `tests/bento/` 的对应可执行测试与模块文档片段，并给出构建命令。**不新建可执行 .cpp 的理由**：独立 CMake 需要 `add_subdirectory` 主工程并链接 `go2cpp_bento_omni`（会重复构建 network/bento 全套），而 `tests/bento` 已提供 58 个可运行入口；新增二进制会把维护面翻倍（示例需跟随 API 改动）。若后续要求「零测试依赖的演示」，可加 `examples/bento/hello_omni.cpp`（方案已写在 README）。

### 5.3 P2-15 修复（stop-context）与 B/L 明细

- **P2-15 已闭环（有条件）**：`HttpServer` 新增 stop-context——`http_server.hpp:302`（`ContextPtr m_stop_context`）+ `http_server.cpp:359`（Start 时重建）、`:415`（Stop 时 reset/cancel）、`:760`（注入 SSE `Stream`）。修复提交 `0995d62`，Windows 修复后 8+8 连跑 **16/16 通过**。细节见 `docs/reports/p2-15-bento.md`，本报告不重复。
- **B/L 明细**：bento 6 条 `B-01`–`B-06`、logging 6 条 `L-01`–`L-06`，行号与优先级见 `docs/reports/p2-17-details.md` §5/§6（建议优先级 `L-03 → L-02 → B-04 → B-01 → L-01`）。本报告**不重复**，只确认：本轮只读复核，未修这些条。

### 5.4 用法演示的不足与方案

| 不足 | 影响 | 方案 |
|---|---|---|
| 无 `examples/bento/` 可执行 demo | 默认 OFF 的用户无法 30 秒看到效果 | 已加 `examples/bento/README.md`（3 条最小路径 + 构建命令）；若要可执行版，按 README 的方案加 `hello_omni.cpp`（需接受额外构建时间） |
| 文档片段分散在 9 篇 | 新人不知道从哪开始 | README 做「入口索引」：默认 HTTP → Link → Relay → 安全（PSK） |
| 无「从零配置 PSK 加密」的端到端示例 | 安全默认（Link/PeerHub 要求加密）容易踩坑 | 文档已在 `bento-security.md` §3.6 给迁移步骤，README 指向它 |

---

## 6. 文档时效（9 篇全量复核，修正 15 处）

### 6.1 复核清单

| 文档 | 原基线 | 复核结论 | 修正 |
|---|---|---|---|
| `bento-foundation.md` | `afc135a` / 2026-10-28 | 内容有效；行号 `app/session.hpp:268` 漂移；基线过期 | 头注 + 行号 → `:271-273` |
| `bento-transport.md` | `afc135a` / 2026-10-28 | frame 20B+CRC 准确；行号 146/162 漂移；**缺 CRC 决策与 MTU 入口** | 头注加复核基线、行号说明、CRC/MTU 速查 |
| `bento-session.md` | `afc135a` / 2026-10-28 | 默认值（PeerHub 16 peer/8 通道/10 次 PTO）与代码一致；`session.hpp:272` → 278 | 头注 + 行号 |
| `bento-servers.md` | `7fc4952` / 2026-10-31 | **「自动注册 6 个测试」过期（实际 58）**；缺默认 OFF 开箱体验、缺 MTU/PMTUD 默认值；**2 处「UDP 默认加密」与代码相反** | 6 处（测试数、开箱体验、MTU 段、UDP 明文×2） |
| `bento-modules.md` | `046d39f` / 2026-10-28 | **「ctest 48 项」过期（实际 58）**；X25519 行已更新（✅） | 验证口径 1 处 |
| `bento-security.md` | `afc135a` / 2026-10-28 | 安全默认准确；**「modules.md 第 51 行仍写旧记录」已不成立**（modules 已改） | 反向引用句 1 处 |
| `bento-scenarios.md` | v1.0 / 2026-10-27 | 24 条「部分」、0 条「缺」，矩阵结论仍成立 | 版本注记 1 处 |
| `bento-roadmap.md` | 2026-10-30 | **「6 个测试目标全部注册」不完整（实际 58）**；「验收进行中」状态过期 | 构建/现状 1 处 |
| `bento-app.md` | `afc135a` / 2026-10-28 | 内容有效；基线过期 | 头注 1 处 |

### 6.2 过期项（修正前，逐条证据）

1. **测试注册数**：`bento-servers.md:59-60` 与 `bento-modules.md` 写「6 个测试 / 48 项」，`.build-t3-bento` 的 `ctest -N` 实测 **58** 个 `bento_*`。→ 已改为 58 并注明旧数字日期。
2. **默认 OFF 的开箱体验缺失**：`bento-servers.md` 只写「默认 OFF」，未说明「OFF 时无任何目标」「打开后一条命令跑 58 项」「Omni 默认 kTcp+HTTP 开箱可用」「UDP 空 PSK = 明文」。→ 已补 6 行 bullet。
3. **MTU/CRC 决策缺口**：9 篇都没有把「`kMaxFramePayload=1300` + 16B 头、PMTUD 默认关、无探测 1200、CRC 强制保留」写成可检索的决策入口。→ `bento-transport.md` 头注补 CRC/MTU 速查；`bento-servers.md` §4 补「MTU 与分片默认值」段落。
4. **反向引用失效**：`bento-security.md` 称 `bento-modules.md` 第 51 行仍写「X25519 后续可选」，实际 modules 已写「✅ 已接线」。→ 修正为「已同步」。
5. **行号漂移**：`transport.hpp:146/162`（实际 145–169）、`session.hpp:272`（实际 278）、`app/session.hpp:268`（实际 271–273）。→ 修正 3 处 + 各篇头注加「按符号名检索」。
6. **基线/日期过期**：9 篇全部是 `afc135a`/`046d39f`/`7fc4952` 基线。→ 各篇头注加「2026-11-17 复核，HEAD a59b17f」。
7. **UDP 明文默认写反**：`bento-servers.md` §4 写「Omni 的 UDP 路径默认要求加密，无 PSK 需显式允许明文」、
   §8.3 写「UDP 明文需显式允许」；而 `BuildLinkConfig` 是 `require_encryption = !link_psk.empty()`
   （`omni_server.cpp:225`）——空 PSK 即**默认明文**，不需要显式允许。→ 两处均改为
   「Omni 默认明文 / `Link`·`PeerHub` 默认加密」，并把 `link.hpp:118`/`peer_hub.hpp:126` 写进证据。

### 6.3 修正动作（脚本可复现）

15 处替换由脚本完成（每处校验唯一匹配、失败即中止），涉及 9 个文件：

```
bento-servers.md      ×6（测试数、开箱体验、MTU 段、构建开关、UDP 默认明文×2）
bento-transport.md    ×1（头注：复核基线 + 行号说明 + CRC/MTU）
bento-modules.md      ×1（48→58）
bento-security.md     ×1（反向引用）
bento-session.md      ×2（头注、session.hpp 行号）
bento-foundation.md   ×2（头注、session.hpp 行号）
bento-app.md          ×1（头注）
bento-scenarios.md    ×1（版本注记）
bento-roadmap.md      ×1（测试数 + 现状）
```

### 6.4 未修正项（如实）

- **行号未全量重排**：9 篇里数百处 `file:line`，逐条重排会引入二次错误；已在各篇头注声明「行号按符号名检索」，只修了我核对过的 3 处高风险引用。
- **历史性能数字未改**：`bento-servers.md` §2–§7 的 2026-10-30 基准数字（7,695 req/s 等）保留原日期/commit，不作为当前结论；`bento-transport.md` 的 `test_frame` 12 用例/5511 断言也保留（文档已自带「实测 10 函数/27 CHECK」的差异说明）。
- **`bento-modules.md`「三遍审查 52/20/16 条」**：历史审查计数，未找到对应报告的当前状态，保留原样。

---

## 7. 结论

### 7.1 达标项

1. **默认配置**：`GO2CPP_WITH_BENTO` 默认 OFF、`BENTO_TESTS` 默认 ON（`cmake/Go2CppBento.cmake:17/363`），默认构建零侵入；OmniNetServer 默认 kTcp+HTTP 开箱可用；传输默认阈值（1300 B 载荷/16 B 头、PTO 50–2000 ms、窗口 256/512、心跳 500 ms/3 s、PMTUD 关/1200 保守）全部有 header 证据。
2. **性能（比值口径）**：`omni_server_m1` 273 checks、5 轮中位 0.22 s、CV≈3.7%；S3 比值 2.61×/2.59× 与历史 2.69×/2.54× 一致；S1 引用历史 1.0158×。
3. **public API**：434 个 public 方法、39 个 tests-only 候选逐条判定、0 删除；`PushInbound/TakeOutbound` 澄清属 network 模块、不在 bento。
4. **用法演示**：58 个 ctest 覆盖 6 服务端 + Link/PeerHub/通道/安全/应用层；新增 `examples/bento/README.md`。
5. **文档时效**：9 篇全部复核，13 处修正，6 类过期项有证据。
6. **第 6 批补测**：`bento_test_hardening` 65 checks / 0 failures（HTTP 重启生命周期、keep-alive 上限关闭、WS 帧上限透传、PeerHub/Relay 封闭契约、error bridge 叶子化）；见 §8–§10。

### 7.2 已改进

- **文档**：15 处（测试数 6/48→58、默认 OFF 开箱体验、MTU/PMTUD 决策入口、CRC 保留决策链接、security 反向引用、UDP 默认明文 2 处、3 处行号、5 篇基线/日期）。
- **示例**：新增 `examples/bento/README.md`（3 条最小路径 + 构建命令 + 「为什么没有可执行 demo」的方案）。
- **报告**：本报告（7 项、每项 file:line/命令/数字）。

### 7.3 明确不修理由

| 项 | 理由 |
|---|---|
| `PeerHub`/`Relay` 非插件式（final 类、无虚接口） | 改造成本 = 改生产代码 + 回归 22 处 `FrameType::` 分派；本轮 `src/bento` 只读，且没有可验证的失败（现状功能完整），属架构债记录 |
| 39 条 tests-only 中 5 条测试辅助的签名调整 | 需要改 `include/go2cpp/bento`（只读）+ 同步 tests；本轮只判定并给建议 |
| 9 篇文档数百处 `file:line` 全量重排 | 只读审查窗口内无法逐条验证，强行改会引入错误；已在头注声明「按符号名检索」 |
| S1 HTTP vs nginx 本次复测 | 需 nginx 同窗口 A/B，当前 `load average 12.44` 会使比值失真；历史 5 轮 CV 1.108% 已达标，且本次 S2 HTTP 绝对值无退化 |
| S3 帧编解码「未达标」的修复 | 决策已关闭（`bento-crc-decision.md`：保留强制 CRC32，口径差异非缺陷）；本轮不改生产代码 |
| `bento-modules.md` 审查计数（52/20/16） | 历史记录，找不到当前对应报告；保留并标注（本轮只读） |

### 7.4 复现命令汇总

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 1) 配置 + 构建（独立目录；TLS 关闭）
cmake -B .build-t3-bento -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_TLS=OFF
cmake --build .build-t3-bento --target bento_test_omni_server_m1 a3_bento_bench -j12

# 2) 58 个 bento 测试计数
cd .build-t3-bento && ctest -N | grep -c 'bento'

# 3) omni_server_m1 5 轮时序
for i in 1 2 3 4 5; do
  /usr/bin/time -f 'elapsed=%e' taskset -c 2 .build-t3-bento/bento_test_omni_server_m1
done

# 4) S3 帧编解码 5 轮（5M 次/轮，1 KB）
taskset -c 3 .build-t3-bento/a3_bento_bench --frame --rounds 5 --iters 5000000

# 5) S2 HTTP vs WS echo 5 轮（先起两个服务端）
.build-t3-bento/a3_bento_bench --serve 28501 &
.build-t3-bento/a3_bento_bench --serve-ws 28503 &
taskset -c 4 .build-t3-bento/a3_bento_bench --client-ab 28501 28503 --rounds 5 --ops 3000
kill %1 %2

# 6) public API 统计（bento 子集，同官方脚本口径）
python3 /mnt/e/CodexWorkspace/Go2Cpp/.dsh_tmp/scan_bento_api.py   # 一次性脚本，已删除

# 7) 文档修正复现（13 处精确替换，每处唯一匹配校验）
python3 /mnt/e/CodexWorkspace/Go2Cpp/.dsh_tmp/patch_bento_docs.py  # 一次性脚本，已删除
```

---

## 8. 正确性缺陷清单（第 6 批，2026-11-18，审查基线 `489e7e4`）

> **A 组收尾状态（2026-11-30，HEAD `fe48a60`）**：§8 的 8 条逐条复核；P1 = 0 条，P2 已修 3 条 / 不修 2 条，P3 已修 1 条 / 不修 2 条。本轮未改 `src/bento`（前序轮次已完成），只复核证据。
>
> | ID | 级别 | 最终状态 | 证据 |
> |---|---|---|---|
> | B-01 | P2 | **已修**（前序） | `ws_server.hpp` 全限定 `::go2cpp::net::`；`test_bento_hardening.cpp` include 顺序回归；变异还原 1 处 → 编译失败 |
> | B-02 | P2 | **已修**（前序） | `http_server.cpp:677` 末条响应置 `close`；回归断言 `Connection: close`（`test_bento_hardening.cpp:228`）；变异删判定块 → 1/89 红 |
> | B-03 | P2 | **不修** | 每连接读超时/连接级限流需 IOManager 定时器 + socket deadline 统一改造，波及 keep-alive/SSE/背压；`http_server.hpp:26` 已自述未实现 |
> | B-04 | P2 | **已修（默认值）/ 子项不修** | `ws_server.hpp:144-152` 默认收紧 1 MiB 帧 / 8 MiB 消息（回归 `:291-294`）；「先 resize 后读」与连接级记账属 base `network`，超出本模块所有权 |
> | B-05 | P2 | **不修** | 抽 `IPeerTransport`/`IRelayLink` 是架构重构（改 22 处 case + 全部真 socket 测试），非缺陷修复；现状由 `static_assert` 锁定（`test_bento_hardening.cpp:300-316`） |
> | B-06 | P3 | **已修**（前序） | 新增 `ToGo2CppPreservingChain()`（`bridge.hpp:367-457`），旧入口兼容；回归 `test_bento_hardening.cpp:380-457`；变异 → 3 条红 |
> | B-07 | P3 | **不修** | 删死代码 + `worker_threads`→`io_threads` 改名属 public API 破坏，需迁移说明与评审 |
> | B-08 | P3 | **不修** | handler/fiber 内 `Stop()` 防护需 `io::IOManager` 暴露「当前是否在事件循环」查询，跨模块所有权 |


> 审查期间 HEAD 前进到 `ec603b4`（其他模块提交）；`git diff 489e7e4..ec603b4 -- src/bento include/go2cpp/bento` **为空**，故本报告全部 file:line 与 435 的 API 统计不受影响。

- **审查范围**：`src/bento/**`（44 个 .cpp）+ `include/go2cpp/bento/**`（50 个头文件）；`src`/`include` 本轮**只读**，缺陷只记录不修。
- **方法**：读实现 → 用补测复现（`tests/bento/test_bento_hardening.cpp`，2026-11-18 新增）→ 编译期反证（include 顺序）。
- **严重度**：P0 不可用 / P1 数据错误或崩溃 / P2 协议或资源缺陷 / P3 维护性/文档化风险。

| # | P | 缺陷 | 证据（file:line） | 影响 | 建议 |
|---|---|---|---|---|---|
| B-01 | **P2** | `ws_server.hpp` 不是自包含头：在 `namespace go2cpp::bento` 内用 `net::WebSocketConfig`/`net::WebSocketResult`，一旦 `go2cpp::bento::net` 已被声明，`net::` 解析到 `bento::net` 而非 `::go2cpp::net` | `include/go2cpp/bento/net/ws_server.hpp:144`、`:208`、`:211`、`:214`、`:217`；`include/go2cpp/bento/net/relay.hpp:96`（`namespace go2cpp::bento::net {`）；复现见 §8.2 | 下游任何「先 relay.hpp 再 ws_server.hpp」的包含顺序即编译失败；头文件不满足自包含 | 全部改为 `::go2cpp::net::X` 全限定（2 个类型、5 处），或把 `WebSocketConfig` 别名提到 `bento` 层 |
| B-02 | **P2** | HTTP keep-alive 达到 `max_requests_per_connection` 后直接关连接，**末条响应不写 `Connection: close`** | `src/bento/net/http_server.cpp:602`（`for (served < max_requests_per_connection)`）、`:750-755`（只有 `request.close \|\| response.close` 才标记关闭，循环结束仅 `flush_out()` 后 return） | 第 N 条响应仍宣告 keep-alive；客户端据 RFC 7230 §6.6 继续复用连接 → 收到 FIN/RST，表现为偶发「连接被重置」；流水线客户端更易命中 | 在 `served + 1 == max` 时置 `response.close = true`（或补 `Connection: close` 头）；补 100 条 keep-alive 回归测试 |
| B-03 | **P2** | HTTP 无「每连接读超时 / 连接级限流」：`ServeConnection` 里 `recv` 阻塞且不设超时；`max_queued_connections` 只约束 accept 队列，不约束已建立连接 | `include/go2cpp/bento/net/http_server.hpp:26`（文档自述未实现「每连接读超时、连接级限流」）、`:135`（`max_queued_connections` 语义）；`src/bento/net/http_server.cpp:626`（`connection->recv(read_buffer.data(), ...)`） | slowloris：慢速滴灌请求头可让一条 Fiber/fd 长期占用；默认 header 64 KiB 上限（`:563-565`）不阻止「1 字节/分钟」；N 个空闲 keep-alive 连接同样常驻 | `set_recv_timeout`/idle 计时（如 30 s）或 IOManager 定时器；增加 `max_connections` 硬上限；文档补「当前无读超时」告警 |
| B-04 | **P2** | WsServer 继承 base 的 **16 MiB 帧 / 64 MiB 消息**默认预算且无聚合预算；帧解析按「声明长度」先 `resize` 再读 body | `include/go2cpp/bento/net/ws_server.hpp:144`（`net::WebSocketConfig websocket{}` 原样透传）；`include/go2cpp/network/websocket.hpp:91-92`（默认值）；`src/network/websocket.cpp:712`（`frame.payload.resize(length)` 在 `read_exact` 之前） | 单连接一条 16 MiB 声明即预分配 16 MiB；1000 个连接 ≈ 16 GiB，未发 1 字节 body 即可 OOM；bento 层无「每 server/每连接总预算」 | WsServer 默认下调（如 1 MiB 帧 / 8 MiB 消息）并在注释写明；读前按 `min(length, 预算余量)` 分块读；加连接级内存记账 |
| B-05 | **P2** | `PeerHub`/`Relay` 为 `final` 封闭类，**0 个虚函数**，无传输/时钟注入缝 | `include/go2cpp/bento/net/peer_hub.hpp:202`（`class PeerHub final`）；`include/go2cpp/bento/net/relay.hpp:208`（`class Relay final`）；`grep -c virtual` 两文件均为 **0**；扩展计数见 §2.4（新增帧类型 66 处 case） | 单测/故障注入只能起真实 UDP 回环（`tests/bento/audit_peer_hub_stress.cpp` 全走真 socket）；无法替换传输/时钟/随机源；新增传输要改类内 `DispatchFrame` 22 处 | 抽 `IPeerTransport`（send/recv/now）与 `IRelayLink` 两个窄接口，构造注入；或至少给 `PeerHub` 加 `std::function` 缝（send/now） |
| B-06 | **P3** | error bridge 把包装链**叶子化**：`ToGo2Cpp` 对非 Join 链一律产出单个 `NewError(展平文本, 最内层码)`；`ResolveLeafCode` 只取 `causes.front()` | `include/go2cpp/bento/error/bridge.hpp:314-329`（`ResolveLeafCode` 取 `causes.front()`）、`:349-352`（注释「叶子与包装链都按文本叶子化」+ `NewError(error->Message(), ResolveLeafCode(error))`）；补测 `tests/bento/test_bento_hardening.cpp:313-350` | 跨体系后 `UnwrapAll()` 为空、`TypeName`/`InheritanceDepth` 丢失；多 cause 包装只保留首 cause 的错误码（其余静默丢弃）；按结构化原因分类的调用方退化 | 增加 `ToGo2CppPreservingChain()`（逐层 Wrap）或保留 `BentoAdapter` 元数据；至少在文档标注「有损」；补多 cause 用例 |
| B-07 | **P3** | Fiber 重写后遗留死代码：`WorkerLoop` 只有定义无调用，`m_workers`/`m_queue`/`m_queue_cv` 不再使用；`worker_threads` 注释仍写「worker 线程数」但实际映射为 IOManager 的 `processor_count` | `src/bento/net/http_server.cpp:494`（`WorkerLoop` 唯一出现）、`:368`（`config.processor_count = m_config.worker_threads`）；`include/go2cpp/bento/net/http_server.hpp:133`（注释）、`:322`（`m_workers`）、`:328-330`（`m_queue`） | 调参误导（`worker_threads=4` 不再是 4 个连接线程）；死代码增加维护面/覆盖率噪声 | 删除 `WorkerLoop`/`m_queue`/`m_workers`/`JoinWorkers`，或注释标记 legacy；`worker_threads` 改名为 `io_threads`（API 破坏需评审） |
| B-08 | **P3** | `Stop()` 无「在 handler/fiber 内调用」的运行时防护：文档禁止，但实现仍会在调用线程执行 `manager->shutdown()` | `include/go2cpp/bento/net/http_server.hpp:36-37`（文档禁令）；`src/bento/net/http_server.cpp:430-433`（`m_manager.reset(); manager->shutdown();`）；对照 `JoinWorkers` 的 detach 兜底（`:801-824`） | 用户误在 handler 内 Stop 时，调度器在自己 Fiber 上等待自身退出 → 挂起/超时；文档约束无法被测试强制 | `Stop()` 检测 `io::IOManager` 当前线程，若在 Fiber 内则置停止标记并延后 shutdown（或返回 `WouldDeadlock`）；补负向测试 |

### 8.1 处置结论表（2026-11-18 收尾批，基线 `c1d56d2` + 本地修改）

> 范围：§8 的 5 条 P2 与 3 条 P3 逐条处置。验收命令：
> `ctest --test-dir .build-t4-bentop23 -R bento --output-on-failure`（独立目录，
> `-DGO2CPP_WITH_BENTO=ON`）。回归测试集中在
> `tests/bento/test_bento_hardening.cpp`（`bento_test_hardening`）。

| # | P | 处置 | 修复与证据 | 变异（改坏 → 红 → 还原 → 绿） |
|---|---|---|---|---|
| B-01 | P2 | **已修** | `ws_server.hpp` 的 22 处代码级 `net::` 全部改为 `::go2cpp::net::`（含 5 处 `WebSocketConfig`/`WebSocketResult`）；回归测试把 `relay.hpp` 调到 `ws_server.hpp` 之前（`test_bento_hardening.cpp:42-43`），锁死自包含 | 还原 1 处全限定 → 编译失败 `ws_server.hpp:147: 'WebSocketConfig' in namespace 'go2cpp::bento::net' does not name a type`；还原后构建通过 |
| B-02 | P2 | **已修** | `http_server.cpp:671-679` 在 `Response::to_string()` 之前判 `served + 1 >= max_requests_per_connection` 并置 `response.close = true`；回归断言 `Connection: close`（`test_bento_hardening.cpp:228`） | 删除该判定块 → `[FAIL] ...:228: wire.find("Connection: close") != npos`（1/89）；还原后 `[PASS] 89 checks` |
| B-03 | P2 | **明确不修** | 每连接读超时/连接级限流需要 `io::IOManager` 定时器 + socket deadline，并与 keep-alive、SSE 长流、背压及 `Stop()` 语义统一改造；`http_server.hpp:26` 已自述未实现。改 `ServeConnection` 阻塞读语义会波及全部 HTTP 用例，需独立任务与专项回归，45 min 限时内风险高于收益 | —（不修） |
| B-04 | P2 | **修默认值；分块读/记账不修** | `ws_server.hpp:144-152` 默认收紧为单帧 1 MiB、单消息 8 MiB（仍可按 server 配置调高），消除 16 MiB 声明帧的连接级放大面；回归断言 `test_bento_hardening.cpp:291-294`。**不修子项**：`src/network/websocket.cpp:712` 的「按声明长度先 resize 再 read_exact」与连接级内存记账属 base network 模块，超出本轮文件所有权（只改 `src/bento`、`include/go2cpp/bento`），且改 base 会波及其他模块 | 默认值改回 16 MiB → `[FAIL] ...:291: max_frame_payload == 1 MiB`（1/89）；还原后 `[PASS] 89 checks` |
| B-05 | P2 | **明确不修** | 抽 `IPeerTransport`/`IRelayLink` 是架构重构：`PeerHub`/`Relay` 为 `final`、0 虚函数，新增注入缝需改 `DispatchFrame` 22 处 case 与全部真实 socket 测试；属扩展性改进而非本轮缺陷修复，现状已由 `static_assert` 锁定并记录（`test_bento_hardening.cpp:300-316`） | —（不修） |
| B-06 | P3 | **已修（新增入口，旧入口兼容）** | `bridge.hpp:367-457` 新增 `ToGo2CppPreservingChain()`：按展平文本反推层文本、逐层 `Wrap()` 保留包装链，`JoinError` 递归保留多 cause，深度超 64 层或差分失败时退回带文本的叶子化；`ToGo2Cpp()` 原语义不变。回归 `test_bento_hardening.cpp:380-457`（文本逐字节一致、2 层链、多 cause、Wrap+Join 混合、200 层深链） | 入口改为直接调 `ToGo2CppImpl`（叶子化）→ `[FAIL] ...:397: bridged->IsWrapping()`、`:398 TypeName`、`:400 direct.size()==1`；还原后 `[PASS] 89 checks` |
| B-07 | P3 | **明确不修** | 删除 `WorkerLoop`/`m_workers`/`m_queue` 与 `worker_threads` → `io_threads` 改名属重构 + public API 破坏，需要迁移说明与评审；本轮目标是 §8 缺陷修复，不夹带无关重构 | —（不修） |
| B-08 | P3 | **明确不修** | 在 handler/fiber 内调用 `Stop()` 的运行时防护需要 `io::IOManager` 暴露「当前线程是否在事件循环/fiber 内」的查询，当前无此 API；延后 shutdown 还需新增生命周期状态机。跨 `src/bento` 与 `include/go2cpp/io` 所有权边界，超出本轮可改路径 | —（不修） |

**结论**：4 条已修（B-01/B-02/B-04 默认值/B-06），每条都有回归测试与变异红/还原绿；4 条明确不修并给出理由（B-03/B-05/B-07/B-08），B-04 的分块读与连接级记账作为 base network 后续项记录。

**验证（2026-11-18，独立目录 `.build-t4-bentop23`）**：全量构建 1259 targets 通过；`ctest --test-dir .build-t4-bentop23 -R bento --output-on-failure` = **60 tests / 59 passed / 1 skipped（bento_netem）/ 0 failed**，92.1 s；`bento_test_hardening` 89 checks 全过。工作区未提交（遵守禁止 commit 约定），HEAD 仍为 `c1d56d2`。

### 8.2 B-01 复现（编译期反证）

把 `relay.hpp` 放在 `ws_server.hpp` 之前，GCC 13.3 + `-Werror` 实测：

```
include/go2cpp/bento/net/ws_server.hpp:144:10: error: 'WebSocketConfig' in namespace
'go2cpp::bento::net' does not name a type
include/go2cpp/bento/net/ws_server.hpp:208:10: error: 'WebSocketResult' in namespace
'go2cpp::bento::net' does not name a type
```

收尾批已把该测试的包含顺序固定为 `relay.hpp` → `ws_server.hpp`（`tests/bento/test_bento_hardening.cpp:42-43`），并把 `ws_server.hpp` 内全部 `net::` 改为 `::go2cpp::net::` 全限定（见 §8.1 B-01）。生产 TU 恰好先包含 `ws_server.hpp`，所以旧构建不暴露该缺陷——属于「隐藏的包含顺序地雷」。

### 8.3 本轮补测与缺陷对应

| 缺陷 | 补测证据 | 结果 |
|---|---|---|
| B-02 | `tests/bento/test_bento_hardening.cpp:203-231`（`max_requests_per_connection=1`，`WaitForEof` + `[OBS]` 打印 `Connection: close`） | `[OBS] limit-close advertises Connection: close: no`（复现 B-02） |
| B-04 | `:260-284`（`max_frame_payload=64`，65 B 帧必须被断开）+ `:286-295`（默认 16 MiB/64 MiB 写入断言） | 65 B 帧连接被关；默认值断言通过 |
| B-05 | `:297-311`（`static_assert(is_final)` + `!has_virtual_destructor`） | 编译期锁定，类改动即失败 |
| B-06 | `:313-350`（叶子化 `UnwrapAll().empty()`、Join 结构保留、200 层深链） | 通过（记录当前有损语义） |
| B-03/B-08 | 未直接补测（需要超时/自停止时序），仅文档记录 | 见「未做」 |

---

## 9. public API 100% 覆盖矩阵（第 6 批）

### 9.1 统计口径

- **脚本**：与 `scripts/scan_public_api.py` 相同的 `public:` 状态机 + `NAME_RE` 规则，只扫 `include/go2cpp/bento/**`（排除 `/detail/`、`/internal/`）；本批用约 50 行包装脚本调用原模块函数，未改官方脚本。
- **规模**：**50 个头文件、435 个 public 方法名**。
- **与 §4.1 的 434 差异**：`a59b17f..HEAD` 在 `include/go2cpp/bento` 内**唯一变更**是 `error/error.hpp` +38 行（`git diff --stat`），新增 `Error::AddError`（`include/go2cpp/bento/error/error.hpp:108`，测试 `tests/bento/test_error.cpp:895`）→ **434 + 1 = 435**。
- **口径限制（如实）**：脚本按「方法名」去重，同名方法（如 `Listen`/`Start`/`Stop` 分属 HttpServer/WsServer/Link/Heartbeat）合并计数，`file:line` 取首个声明 + 首个直接调用点；因此下表是「名字级」矩阵，不是「重载级」矩阵。
- **分类规则**：`direct` = `tests/bento/**` 出现 `name(` 调用；`indirect` = 仅出现 `name` 标识符（类型使用/成员访问/回调注册），无直接调用；`zero` = 测试目录零出现。

### 9.2 汇总（435 / 435 = 100% 已分类）

| 分类 | 数量 | 占比 | 说明 |
|---|---|---|---|
| 直接调用（direct） | **325** | **74.7%** | 有 `tests/bento/**` 的 `name(` 证据（核心 30 条见 §9.3，全量 JSON 见 §9.1） |
| 间接使用（indirect） | 57 | 13.1% | 类型/成员/回调使用，无直接调用点 |
| 零引用（zero） | 53 | 12.2% | 逐条清单 + 理由见 §9.5 |
| 合计 | **435** | **100%** | 无「未分类」项 |

**书面 100% 判定**：435 个 public 名字**全部**落入 direct/indirect/zero 三类，零引用 53 条**逐条**给出 file:line 与不补测理由（§9.5）；**直接调用覆盖率 74.7%**（本批补测把 direct 从 324 提到 **325**，新增 `HttpServer::Route` 的直接调用点；另有 5 个名字此前已被其他测试覆盖，但本批新增了「生命周期/上限」语境下的直调点）。**不宣称 100% 直调**——剩余 53 条是下一批的补测输入。

### 9.3 核心 API 逐条（先补核心；测试 file:line 为直接调用点）

| API | 声明 file:line | 测试 file:line | 状态 |
|---|---|---|---|
| `HttpServer::Listen(host, port, config)` | `include/go2cpp/bento/net/http_server.hpp:201` | `tests/bento/test_bento_hardening.cpp:213` | ✅ |
| `HttpServer::Listen(address)` | `http_server.hpp:198` | `tests/bento/test_bento_hardening.cpp:160`、`:192`（重启） | ✅ |
| `HttpServer::OnRequest` | `http_server.hpp:206` | `tests/bento/test_bento_hardening.cpp:153` | ✅ |
| `HttpServer::Route` | `http_server.hpp:215` | `tests/bento/test_bento_hardening.cpp:163` | ✅（本批新增直调） |
| `HttpServer::AsSse` | `http_server.hpp:218` | `tests/bento/bench_protocols.cpp:419` | ✅ |
| `HttpServer::Start` | `http_server.hpp:225` | `tests/bento/test_bento_hardening.cpp:170`、`:194` | ✅ |
| `HttpServer::Stop` | `http_server.hpp:231` | `tests/bento/test_bento_hardening.cpp:186`、`:198` | ✅ |
| `HttpServer::IsRunning` | `http_server.hpp:234` | `tests/bento/test_bento_hardening.cpp:171` | ✅ |
| `HttpServer::IsStopping` | `http_server.hpp:237` | `tests/bento/test_http_server.cpp:405` | ✅ |
| `HttpServer::Port` | `http_server.hpp:240` | `tests/bento/test_bento_hardening.cpp:161`、`:188` | ✅ |
| `HttpServer::LocalAddress` | `http_server.hpp:243` | `tests/bento/test_bento_hardening.cpp:172`、`:189` | ✅ |
| `HttpServer::ActiveConnections` | `http_server.hpp:246` | `tests/bento/test_bento_hardening.cpp:274` | ✅ |
| `HttpServer::config` | `http_server.hpp:251` | `tests/bento/test_bento_hardening.cpp:214` | ✅ |
| `WsServer::Listen(host, port, config)` | `include/go2cpp/bento/net/ws_server.hpp:294` | `tests/bento/test_bento_hardening.cpp:265` | ✅ |
| `WsServer::OnConnection` | `ws_server.hpp:301` | `tests/bento/test_ws_server.cpp:328` | ✅ |
| `WsServer::OnMessage` | `ws_server.hpp:304` | `tests/bento/bench_protocols.cpp:818` | ✅ |
| `WsServer::Start`／`Stop` | `ws_server.hpp:311`／`:317` | `tests/bento/test_bento_hardening.cpp:266`／`:283` | ✅ |
| `WsServer::Port`／`ActiveConnections`／`Stats` | `ws_server.hpp:326`／`:332`／`:337` | `tests/bento/test_bento_hardening.cpp:269`／`:274`／`:281` | ✅ |
| `WsConnection::SendText`／`SendBinary`／`Ping` | `ws_server.hpp:208`／`:211`／`:214` | `tests/bento/test_ws_server.cpp:500`、`bench_protocols.cpp:819-820` | ✅ |
| `WsConnection::close_code` | `ws_server.hpp:203` | —（零引用，§9.5） | ❌ 列清单 |
| `Link::RunOnce` | `link.hpp:423` | `tests/bento/audit_crypto_stress.cpp:856` | ✅ |
| `Link::RunFor`／`SendBarrier`／`SendVideoFrame`／`video_stats` | `link.hpp:426`／`:451`／`:448`／`:525` | —（零引用，§9.5） | ❌ 列清单（需真 UDP/视频通道） |
| `PeerHub::AddPeer` | `peer_hub.hpp:219` | `tests/bento/audit_peer_hub_stress.cpp:342` | ✅ |
| `PeerHub` 封闭契约（`final`/无虚析构） | `peer_hub.hpp:202` | `tests/bento/test_bento_hardening.cpp:297-305` | ✅（本批新增） |
| `Relay` 封闭契约（`final`/无虚析构） | `relay.hpp:208` | `tests/bento/test_bento_hardening.cpp:297-311` | ✅（本批新增） |
| `error::NewError`／`Wrap`／`Join` | `error/error.hpp:262`／`:265`／`:268` | `tests/bento/test_error.cpp:121`、`test_bento_hardening.cpp:317-341` | ✅ |
| `error::ToGo2Cpp` | `error/bridge.hpp:362` | `tests/bento/test_bento_hardening.cpp:319` | ✅ |
| `error::FromGo2Cpp` | `error/bridge.hpp:297` | `tests/bento/test_bento_hardening.cpp:330` | ✅ |
| `error::ToBentoCode`／`BentoAdapter`／`Inner`／`Insert` | `bridge.hpp:236`／`:202`／`:286`；`error.hpp:312` | —（零引用，§9.5） | ❌ 列清单（跨体系边界，需专门用例） |

> 完整 435 行矩阵（每行 `name | decl | direct | word`）由 `/tmp/bento_cov2.json` 生成；生成脚本逻辑 = 官方 `public_methods()` + 测试目录全文正则，可复跑。报告只内联「核心 30 条 + 头文件聚合 + 零引用 53 条」，避免 400+ 行表格淹没审查。

### 9.4 按头文件聚合（35 个有 public 方法的头；其余 15 个头只有枚举/聚合类型，脚本不可见）

| 头文件 | public | direct | indirect | zero |
|---|---|---|---|---|
| `bento/net/link.hpp` | 45 | 35 | 2 | 8 |
| `bento/net/mqtt.hpp` | 26 | 19 | 5 | 2 |
| `bento/net/bwe_gcc.hpp` | 22 | 1 | 2 | **19** |
| `bento/net/congestion.hpp` | 21 | 16 | 4 | 1 |
| `bento/net/file_transfer.hpp` | 21 | 16 | 2 | 3 |
| `bento/app/session.hpp` | 19 | 17 | 2 | 0 |
| `bento/net/session_control.hpp` | 19 | 18 | 1 | 0 |
| `bento/net/fec.hpp` | 18 | 8 | 5 | 5 |
| `bento/net/omni_server.hpp` | 18 | 14 | 3 | 1 |
| `bento/net/log_hook.hpp` | 17 | 12 | 1 | 4 |
| `bento/net/pairing.hpp` | 17 | 16 | 1 | 0 |
| `bento/net/heartbeat.hpp` | 16 | 15 | 1 | 0 |
| `bento/error/registry.hpp` | 16 | 14 | 2 | 0 |
| `bento/net/coap.hpp` | 16 | 14 | 2 | 0 |
| `bento/net/link_server.hpp` | 13 | 11 | 2 | 0 |
| `bento/net/ws_server.hpp` | 12 | 7 | 4 | 1 |
| `bento/error/bridge.hpp` | 12 | 9 | 0 | 3 |
| `bento/net/token_pairing.hpp` | 11 | 10 | 1 | 0 |
| `bento/net/peer_hub.hpp` | 10 | 9 | 1 | 0 |
| `bento/app/zip.hpp` | 10 | 7 | 2 | 1 |
| `bento/net/http_server.hpp` | 9 | 9 | 0 | 0 |
| `bento/net/session_table.hpp` | 9 | 8 | 1 | 0 |
| `bento/net/relation.hpp` | 8 | 5 | 1 | 2 |
| `bento/net/frame.hpp` | 8 | 7 | 1 | 0 |
| `bento/error/error.hpp` | 7 | 2 | 3 | 2 |
| `bento/app/file_browser.hpp` | 6 | 5 | 1 | 0 |
| `bento/net/crypto.hpp` | 5 | 5 | 0 | 0 |
| `bento/net/keystore.hpp` | 5 | 5 | 0 | 0 |
| `bento/net/memory_transport.hpp` | 5 | 4 | 1 | 0 |
| `bento/net/command.hpp` | 3 | 1 | 2 | 0 |
| `bento/net/tcp_transport.hpp` | 3 | 1 | 1 | 1 |
| `bento/net/transport.hpp` | 3 | 2 | 1 | 0 |
| `bento/net/relay.hpp` | 2 | 2 | 0 | 0 |
| `bento/net/socks5.hpp` | 2 | 1 | 1 | 0 |
| `bento/net/tcp_proxy.hpp` | 1 | 0 | 1 | 0 |

### 9.5 零引用 53 条：清单 + 不补理由（按族分组）

| 族 | 数量 | 条目（file:line） | 不补理由 / 下批动作 |
|---|---|---|---|
| BWE-GCC 内部估计器 | 19 | `SetConfig`(`bwe_gcc.hpp:136`)、`Update`(`:147`)、`accumulated_delay_ms`(`:150`)、`smoothed_delay_ms`(`:154`)、`trend`(`:158`)、`modified_trend`(`:162`)、`dropped_feedback`(`:178`)、`GccTrendlineEstimator`(`:133`)、`GccAimdRateController`(`:232`)、`OnState`(`:244`)、`TargetBitrate`(`:247`)、`IsHolding`(`:253`)、`hold_until_ms`(`:249`)、`increase_count`(`:257`)、`decrease_count`(`:261`)、`hold_block_count`(`:265`)、`BweGcc`(`:308`)、`OnPacketFeedback`(`:323`)、`target_bitrate_bytes_per_sec`(`:329`) | 设计为 GCC 内部观测/状态机，现有 `tests/bento/test_bwe_gcc.cpp` 通过控制器整体行为覆盖（word 命中 2 处）；逐 getter 直调收益低。**下批**：给 `test_bwe_gcc.cpp` 加 1 个「状态快照」用例即可一次覆盖 12 个 getter（预计 +12 direct） |
| Link 观测/扩展 | 8 | `ConfigurePathMtu`(`link.hpp:207`)、`ReceiveMtuError`(`:213`)、`IsValidSocket`(`:220`)、`family`(`:231`)、`RunFor`(`:426`)、`SendVideoFrame`(`:448`)、`SendBarrier`(`:451`)、`video_stats`(`:525`) | 需要真 UDP 双端或非法 fd/视频通道注入；`RunFor`/`SendBarrier` 在 `test_link_loopback.cpp` 的 `RunOnce`/发送路径中语义等价但未直调。**下批**：`test_link_loopback.cpp` 增 2 个用例（RunFor 1 ms、Barrier round-trip） |
| FEC 观测 | 5 | `parity_bytes`(`fec.hpp:109`)、`shard_count`(`:152`)、`has_parity`(`:172`)、`has_source`(`:174`)、`MaxPayloadFor`(`:116`) | `test_fec_codec.cpp` 走 AddSource/AddParity 主路径（§9.4 direct=8）；这 5 个是布局查询。**下批**：1 个「FEC 布局断言」用例覆盖 5 条 |
| error 桥/错误图 | 5 | `BentoAdapter`(`bridge.hpp:202`)、`ToBentoCode`(`:236`)、`Inner`(`:286`)、`Insert`(`error.hpp:312`)、`m_message`(`error.hpp:153`) | 前 4 条是跨体系边界 API（本批只测 `ToGo2Cpp`/`FromGo2Cpp`）；`m_message` 是**脚本假阳性**（public 区段内的成员变量，非方法）。**下批**：`test_error.cpp` 加桥接用例；`scripts/scan_public_api.py` 修假阳性 |
| LogHook 便捷级别 | 4 | `Debug`(`log_hook.hpp:258`)、`Trace`(`:253`)、`EmitDepthGuard`(`:168`)、`m_sink`(`:187`) | `Debug`/`Trace` 已被 `Info/Warn` 同族覆盖（`test_log_hook.cpp:89` 走 `Emit`）；`m_sink` 假阳性；`EmitDepthGuard` 是 RAII 类型名。**下批**：`test_log_hook.cpp` 补 2 行 `Debug`/`Trace` 调用 |
| file_transfer | 3 | `target_path`(`file_transfer.hpp:360`)、`Rewind`(`:313`)、`MakeAck`(`:392`) | `test_file_transfer.cpp` 覆盖 ApplyChunk/ApplyChunkFrame 主路径；这 3 条是断点续传/应答构造辅助。**下批**：1 个续传用例 |
| relation | 2 | `IsReady`(`relation.hpp:54`)、`Enqueue`(`:67`) | 因果序 BARRIER 辅助，`test_unreliable_dropstale.cpp` 走 `AdvanceUnreliable`；**下批**：BARRIER 用例 |
| mqtt | 2 | `connect_options`(`mqtt.hpp:414`)、`ConsumeWill`(`:434`) | broker 遗嘱/连接参数；`bento_mqtt` 测试未用遗嘱路径。**下批**：遗嘱用例（含断连触发） |
| 其他 | 5 | `AddExclusion`(`zip.hpp:221`)、`RawServer`(`omni_server.hpp:399`)、`is_listening`(`tcp_transport.hpp:145`)、`close_code`(`ws_server.hpp:203`)、`latest_rtt_ms`(`congestion.hpp:163`) | `AddExclusion` 是 zip 排除规则；`RawServer` 是类型名（脚本误入）；`is_listening` 需在 listen 失败态断言；`close_code` 需对端 Close 帧。**下批**：各 1 条小用例 |

> 合计 19+8+5+5+4+3+2+2+5 = 53，与 §9.2 一致（无遗漏、无重复计数之外的隐藏项）。

---

## 10. 安全审计（6 项，第 6 批）

| # | 检查项 | 关键证据（file:line） | 结论 | 说明 |
|---|---|---|---|---|
| S-01 | 整数溢出 / 无符号回绕 | `src/bento/net/protocol.cpp:305`（`size < kAckBytes \|\| size > kMaxFramePayload` 先拒）、`:634`（FEC `total > kMaxFramePayload` 先拒）、`:661`（`size != FecPayloadBytes(header)` 精确匹配）；`src/network/websocket.cpp:707-710`（64 位长度先判 `> SIZE_MAX`） | **无问题（有界）** | 所有线长先与 `kMaxFramePayload=1300`（`protocol.hpp:175`）或 `max_frame_payload` 比较再做 `size_t` 转换/分配；FEC 头字段为 `uint16_t`，`FecPayloadBytes` 的乘积上界可证（≤ 256×1300） |
| S-02 | 数组/缓冲区越界 | `src/bento/net/channel.cpp:180`（`frag_count==0 \|\| > kMaxStreamFragments \|\| frag_index>=frag_count`）、`:413`；`include/go2cpp/bento/net/channel.hpp:153`（256 片上限）；`src/network/websocket.cpp:702-704`（控制帧 FIN+≤125）、`:746-747`（写方向同校验）；`protocol.cpp:642`（`lengths[i] > header.max_len` 拒） | **无问题** | 分片索引/数量、控制帧长度、FEC 分片长度均有显式上界；实测补测 `65 B > 64 B` 帧被断开 |
| S-03 | 生命周期（悬垂/UAF/双释放） | `src/bento/net/http_server.cpp:469`、`:513`（登记活动表时值持 `shared_ptr`）、`:402-438`（Stop 顺序：取消 context → shutdown 连接 → shutdown listener → shutdown scheduler → 复扫）；`src/bento/net/ws_server.cpp:461-468`（Windows 改可 join 线程，注释记录 A4 P1-1 ASan UAF） | **已修主体，余 P3** | 活动表以裸指针为 key 但值持 `shared_ptr`（`http_server.hpp:332-334`），地址在表内不会复用；残余：B-08（handler 内 Stop 无防护） |
| S-04 | 未定义行为（未初始化读/有符号溢出/严格别名/重叠 memcpy） | `http_server.cpp:469`/`:513` 写入前构造 `shared_ptr`；`protocol.cpp` 无 `memcpy` 重叠（全为显式偏移读写，`grep memcpy` 0 命中）；`m_active_count`/`m_write_*` 全 `std::atomic`（`http_server.hpp:311-317`）；`NowMs()` 返回 `uint64_t`（无符号回绕定义良好） | **无问题（本轮范围）** | 未发现未初始化读或有符号溢出；`network/websocket.cpp:712` 的 `resize` 有大 `bad_alloc` catch（`:713-717`） |
| S-05 | 输入验证（长度/深度/嵌套上限） | `http_server.cpp:563-565`（header 64 KiB / body 8 MiB 来自 config）、`:48-53`（0 值回落默认）；`src/bento/net/omni_server.cpp:1210-1215`（PSK 非空必须 32 B）；`ws_server.hpp:141-145`（帧/消息上限透传 base）；`network/websocket.cpp` `ValidateUpgradeRequest`（GET+HTTP/1.1+Upgrade 校验） | **部分需修** | 长度/结构上限齐备；**缺连接级读超时/速率限制**（B-03），慢速滴灌不在现有上限覆盖内；`max_queued_connections` 只保护 accept 队列 |
| S-06 | 错误处理（吞错/断言式终止/资源泄漏） | `http_server.cpp:661-665`（handler 异常→500+close，不穿透线程）、`:402`（`Stop() noexcept`，系统调用错误有意吞掉）、`:679-757`（写失败计数并 return，连接由 Fiber 收尾关闭）；`bridge.hpp:349-352`（叶子化有损） | **已记录（P3）** | 无 `assert` 式终止；没有 fd 泄漏路径（活动表/Fiber 闭包均 close）；B-06 的「错误码失真」是语义层面的有损转换，非资源泄漏 |

### 10.1 安全结论

- **无 P0/P1**：溢出/越界/UB/生命周期未发现可利用缺陷；WS 帧上限、HTTP 解析上限、PSK 长度校验均有效。
- **需修 P2（2 条，本轮只记录）**：B-03（无读超时/连接级限流，slowloris）、B-04（WS 默认 16 MiB/64 MiB 预算 + 读前 resize，内存放大）；建议下一批优先于 B-01/B-02。
- **P3（1 条）**：B-06 错误桥叶子化导致跨体系错误码/原因丢失；属「设计取舍」，需文档标注或提供保留链式 API。

### 10.2 本批验证命令（可复跑）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 目录 .build-t4-bento 已存在（Unix Makefiles）；-G Ninja 会报 generator 不匹配，故复用既有生成器
cmake -B .build-t4-bento -DCMAKE_BUILD_TYPE=Release \
      -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_BENTO=ON
cmake --build .build-t4-bento --target bento_test_hardening -j12
./.build-t4-bento/bento_test_hardening            # [PASS] test_bento_hardening (65 checks)
ctest --test-dir .build-t4-bento -R bento_hardening --output-on-failure
# 100% tests passed, 0 tests failed out of 1
ctest --test-dir .build-t4-bento -N -R bento      # Total Tests: 60（58 + app_bento + hardening）
```

- **验证基线**：审查 HEAD `489e7e4`（`feat/isolated`；跑测试时 HEAD 已前进到 `ec603b4`，但 `git diff 489e7e4..ec603b4 -- src/bento include/go2cpp/bento` 为空，代码行号不变），2026-11-18；`git status --porcelain` 本批只新增/修改
  `tests/bento/test_bento_hardening.cpp`、`cmake/Go2CppBento.cmake`、本报告；未 commit。
- **未改**：`src/bento/**`、`include/go2cpp/bento/**`（只读，缺陷全部只记录）。

## B4 阶段补测（2026-11-27，HEAD `5162afa`）

> 本轮只改 `tests/bento/bench_frame_stress.cpp`（随机档位 1,500 → 100,000）与本报告；`src/bento`、`cmake/` 未改。

| 类别 | 状态 | 证据（命令 + 数字） |
|---|---|---|
| ① 1e6 压测 | ✅ | `bench_frame_stress` 全量（quick=0）：Encode/Decode/EncodeInto/DecodeView 各 payload（0/64/512/1400/8192/64KiB/1MiB）**1e6 帧**；100 万帧长稳（RSS 6,276 KiB 不变，allocs_delta=5）。 |
| ② 10 万随机 | ✅ | `ScenarioRandom(100000)`：**100,000** 随机用例 → 626,576 好帧 / 35,051 截断流 / 23,970 错误流，7.39s，与独立参考模型逐帧对拍。 |
| ③ ≥3 场景 | ✅ | 5 个真实场景：粘包+半包、1 MiB 边界、非法帧族（6 类错误+恢复）、并发编解码（4×10 万 + 12×5 万）、100 万帧长稳；既有 58 个 bento ctest 本轮未全量重跑。 |
| ④ 混合+变异 | ✅（B6 补齐） | B4 时降级：帧层已有并发压测（4/12 线程）与错误流部分失败，但**未新增 link 级**「并发 link + 慢 peer + 断连」端到端装置。**B6 已补齐**（见下节）：`bento_link_server` **2446 checks / 0 failures**，变异 `PeerKnown` 红（6/2446）→ 还原绿。 |

- 复跑命令：`g++ -O2 -std=c++17 -pthread -Iinclude -Itests/bento tests/bento/bench_frame_stress.cpp src/bento/net/frame.cpp src/hash/crc32.cpp -o .build-b4/frame_bench && ./.build-b4/frame_bench` → **checks=2,807,120 failures=0**（exit 0）。
- 未做：bento 自身变异；link 级混合+变异（降级原因见上）。

## B5 阶段补测（2026-11-28，P2 修复，基线 `7009f01`）

> 本轮只改 `src/bento/net/memory_transport.cpp`、`src/bento/net/session_control.cpp`、上述两个 public 头、
> `tests/bento/test_transport.cpp`、`tests/bento/test_session_control.cpp` 与
> `tests/bento/audit_transport_stress.cpp`（压测显式保留旧的无上限语义）；未提交。

| # | 处置 | 修复与证据 | 变异（改坏 → 红 → 还原 → 绿） |
|---|---|---|---|
| C50（P2-1 写队列无字节上限） | **已修** | `MemoryTransport::SharedState` 新增每方向未读字节计数 `to_a_bytes`/`to_b_bytes` 与 `max_queued_bytes`；`CreatePair()` 默认 4 MiB（`kDefaultQueueCapacity`），新增 `CreatePair(max_queued_bytes)` 重载（`0`=不限制）；`Write` 在 `AppendBytes` 前判 `size > limit - queued` → `Result{Code::kQueueFull, ENOBUFS, 0}`，**整次拒绝、不阻塞、不部分写、不丢已入队字节**；`Code` 尾部新增 `kQueueFull`（`CodeName`="QueueFull"），旧枚举值不变。 | 上限判断改 `if (false && ...)`：`bento_test_transport` 至少 8 条断言红（`kQueueFull`/`ENOBUFS`/`bytes==0`/原子拒绝期望 `kTimeout`）；还原后 **1045 checks / 0 failures**。 |
| C51（P2-2 持锁 Decide 无重入防护） | **已修（轻量检测）** | `session_control.cpp` 新增匿名命名空间 `thread_local` 标记（`t_deciding_owner`/`t_decide_reentered`）+ `PolicyDecideScope`；`RequestControl` 仍在锁内调 `Decide`（保证 context 与状态一致），但所有公开方法入口先查 `RejectPolicyReentrancy(this)`：重入调用返回安全默认值（false/kNone/空快照，不取锁、不改状态）；`Decide` 返回后若检测到重入，本次请求按拒绝处理。 | 删外层 `if (policy_reentered) approved = false`（保留安全返回以避免死锁）：`bento_test_session_control` **7/53559 checks failed**（`!granted`、controller/mode/participants）；还原后 **53559 checks / 0 failures**。 |

- 验证命令：`cmake -S . -B .build-bp2 -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_BENTO_TESTS=ON -DGO2CPP_WITH_BENTO=ON` → `cmake --build .build-bp2 --target bento_test_transport bento_test_session_control bento_test_omni_server -j$(nproc)` → `ctest --test-dir .build-bp2 -R '^bento_(transport|session_control|omni_server)$' --output-on-failure`。
- 结果：`bento_transport` **1045 checks / 0 failures**、`bento_test_session_control` **53559 checks / 0 failures**、`bento_omni_server` 由 ctest 汇总（见下）。
- API/ABI：`Code` 枚举只在尾部追加值（4）；`CreatePair` 以**重载**扩展（原无参符号与签名保留）；`SessionControl` 公开签名不变（仅内部防护与文档）。


## B6 阶段补测（2026-11-28，④ link 级混合+变异，HEAD `b5878ba`）

> 本轮只改 `tests/bento/test_link_server.cpp`（用例 13 新增 + flaky 修复）、本报告与 B 阶段缺口矩阵的 bento 行；
> `src/bento/**` 仅在变异时临时改坏，已还原（`git diff -- src/bento` 为空）。

| 项 | 证据（命令 + 数字） |
|---|---|
| 场景 | `TestLinkMixedSlowPeerAndMidwayDisconnect`：**3 个并发 PeerHub 客户端**（各一线程驱动 `RunOnce`）+ **慢 peer**（暖机 300ms 后停读 2.5s，再按「每 100ms 读 40ms」消费 800×1000B）+ **中途断连**（3 个 peer 映射齐全后 300ms `hub.Close()`）+ 正常 peer。 |
| flaky 修复 | 原失败点 `BENTO_CHECK(would_block > 0)`：它假设停读窗口内 256 帧发送窗口必被 `Send` 撞满；实测 800 条 `Send` 共约 6s（pacing/PTO 重传），停读 2.5s 只覆盖约 2xx 条，`kWouldBlock` 是否出现取决于调度（观测 0~4 次）→ 1/2446 flaky。修复：① 该断言降级为 stderr 观测（`[c13] slow send would_block=… send_ms=…`），核心语义改由「停读丢包 → 恢复后 800 条全量按序」验证；② 慢 peer 恢复节律 700ms/30ms → 100ms/40ms；③ 800 条到达与 fd 回收从固定 sleep 改为条件轮询（`WaitFor` 1ms / fd 50ms，最长 10s/3s）；④ `peer_timeout` 显式保留 4000ms（停读 2.5s + 1.5s 边际；压到 1000ms 会误踢停读中的慢 peer）。 |
| 部分恢复 | 慢 peer 停读期间接收缓冲溢出丢包，恢复后 800 条单播**全量按序到达**（逐条 `VerifyPayload` seq 0..799，0 丢失 / 0 重复）；`kWouldBlock` 实测 0~4 次（仅观测，不再断言）。 |
| 断连错误 | UDP 无 bye 帧，服务端按 `peer_timeout_ms=4000` 发现断连：`OnPeerDisconnected` 收到该 peer，随后 `Send(dead_peer)` 返回 **kNotConnected**，`active_peers` 3→2（`link_server.cpp:480` 先更新状态再回调）。 |
| 其余完成 | 正常 peer 50 条单播全部按序；断连后向剩余 2 peer 广播 30 条，`Broadcast` 每次返回 2，两个客户端各收到 30 条且 seq 0..29 连续。 |
| 无泄漏 | `Stop()` 后 `active_peers=0`、`peer_count()=0`、`peers_disconnected=3`；`/proc/self/fd` 轮询到 **base=6/7 → after=同值**（≤base+2）。 |
| 稳定性 | 修复版连跑 **10 次：10/10 通过**（`[PASS] bento_link_server (2446 checks)` ×10；混合用例每轮 5,607–14,154ms，整轮 16.2–29.2s）；`ctest --test-dir .build-c13 -R '^bento_link_server$'` **1/1 Passed**（15.87s）。 |
| 变异 | `src/bento/net/link_server.cpp` 两处 `!PeerKnown(peer)` → `false && !PeerKnown(peer)`：混合用例 `dead_result == kNotConnected` 红（整体 **6/2446 checks failed**，另 5 条为用例 5/10 同类断言）；还原（`touch` 强制重编）后 **2446/0 绿**、ctest 1/1。 |

- 复跑命令：`cmake -S . -B .build-c13 -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_BENTO=ON && cmake --build .build-c13 --target bento_test_link_server -j8 && ./.build-c13/bento_test_link_server`。
- 未做：未在 Windows 侧跑（UDP 时序用例，Linux 验证）；未跑全量 ctest（按任务约束）。

## B/C 补做（2026-11-28，HEAD `54e939b`）

> 只补 `t2-module-4dim-gap.md §4` 指出的 BWE/帧专项，其余子模块未复测；明细见 `../bento-bc-2026-11-28.md`。

| 维度 | 补做前 | 补做后（证据） |
|---|---|---|
| B | BWE 无 4 类专项 | `tests/bento/test_bwe_frame_bc.cpp`：①1e6 ②10 万随机 ③3 场景（稳定/高丢包/突发）④3 流混合+Reset+丢反馈；帧 10 万随机 + 1e6 编解码 + 粘包/半包/坏帧混合 → **106,214 checks / 0 failures** |
| C | BWE 无 5 轮 CV/对照 | `taskset -c 2` 5 轮：BWE **25.794 ns/次，CV 0.84%**（BBR `OnAck` 1,237.025 ns，**47.96×**）；1 KiB 帧编/解 **62.959 / 60.554 ns，CV 1.89% / 1.96%**（memcpy 12.422 ns → 5.07×/4.87×；protobuf 对照 2.68×/2.52× 引自 `c45-cv`）；**2026-11-29 同口径三库实测**：对 protobuf/FlatBuffers/msgpack「同载荷 + 同 CRC-32」分别 **0.802×/0.806×、0.844×/1.092×、0.966×/0.632×**（全部 ≤1.1× ✅，见本节末「帧编解码同口径工业库对照」） |
| 变异 | — | `bwe_gcc.cpp:418` `beta` → 1.0：106,214 checks **2 failures** 红；还原后 **0 failures**，`git diff -- src/bento` 为空 |
| 裁剪 | — | `bento_core` 独立包 `bento-standalone`（g2cbento）：干净目录 build + **ctest 5/5** + 3 examples；`#include "go2cpp/` = 0（见 `docs/reports/split/bento-standalone-2026-11-28.md`） |

- 复跑：`g++ -std=c++17 -O2 -I include tests/bento/test_bwe_frame_bc.cpp src/bento/net/{bwe_gcc,frame}.cpp src/hash/crc32.cpp -o .build-bento4/bento_bwe_frame_bc && ./.build-bento4/bento_bwe_frame_bc`
- 边界：新测试未注册进主仓 ctest（`cmake/Go2CppTests.cmake` 为共享文件，本轮无写权限）；Windows 侧未复跑。

### 全模块 B/C 补做（2026-11-28，HEAD `479ef16`）

> 核心 link/http/ws/omni/peer_hub + socks5/session_control；明细见 `../bento-bc-full-2026-11-28.md`。

| 维度 | 缺口 | 补做 | 结果 |
|---|---|---|---|
| B | 此前只覆盖 BWE/帧 | `tests/bento/test_bento_bc_full.cpp`：7 子模块 × 4 类（①1e6 ②10 万随机 ③≥3 场景 ④混合+变异） | **33,648,043 checks / 0 failures**（9.82 s） |
| C | 无逐子模块 5 轮 CV | `tests/bento/bench_bento_bc.cpp`，`taskset -c 2` n=5 | 帧头编/解 **1.158 / 2.083 ns**（CV 1.40% / 2.52%）、HTTP 解析 **264.006 ns**（0.29%）、SOCKS5 **78.511 ns**（1.00%）；对照 memcpy64 0.752 ns |
| 变异 | — | 7 条：protocol/http/ws/omni/peer_hub/socks5/session 各 1 | 红 1–5 failures，还原后全 0；`git diff -- src/bento` 为空 |

### 剩余 4 子模块 B/C 补做（2026-11-28，HEAD `66572f4`）

> keystore / capability / transport / session_table；新增 `tests/bento/test_bento_bc_rest.cpp`，扩展 `tests/bento/bench_bento_bc.cpp`，在 `cmake/Go2CppBento.cmake` 注册 `bento_bc_rest`（Linux，TIMEOUT 300）与 `bento_bench_bc`（EXCLUDE_FROM_ALL + LABELS bench，TIMEOUT 900）。

| 维度 | 缺口 | 补做 | 结果 |
|---|---|---|---|
| B | 4 子模块只有普通单测，无 4 类 | keystore：1e5 加载+接受（1e6 次超 10s，按允许的 1e5 口径）+ 2 万随机长度（1..40B，仅 16/32B 合法）+ 3 场景（轮换窗口/窗口 0/失败保留）+ 2 万混合编码与输入变异；capability：1e6 矩阵判定 + 假 /proc、极高 rlimit 阈值的降级/超时预算 + 500 随机配置；transport：1e5 内存单字节往返 + 2000 随机长度 + 半关闭/恰界背压/TCP 重连/Close 幂等 + 混合变异；session_table：1e6 增删查改 + 3000 随机操作 oracle + 租约/上限/RemoveServer 场景 + key/id 变异 | **5,210,669 checks / 0 failures**（ctest 0.26 s） |
| C | 4 子模块无 5 轮 CV | `bento_bench_bc` 扩展 8 项：keystore 加载/接受/常量时间比较、capability Find/Count、transport 内存往返、session_table 查/增删，`taskset -c 2` 5 轮 | keystore.load_32b **101.079 ns（CV 2.58%）**、accepts **26.857 ns（21.48%）**、ct_equals **26.828 ns（25.24%）**；capability.find **9.986 ns（30.92%）**、count **8.946 ns（21.90%）**；transport.mem_1b_rt **63.742 ns（7.25%）**；session.find_shared **13.770 ns（10.63%）**、add_remove **49.457 ns（23.29%）**；对照 memcpy64 1.238 ns。**CV 偏高**：采样窗口内同机有其它 agent 的构建/测试并发（未独占），中位值在 3 次复测间一致 |
| 变异 | — | 输入变异：hex 字符替换、密钥位翻转、key 后缀、server_id 篡改、队列超限；另修既有 flaky | 变异输入均未被 Accepts/Find 接受；`tests/bento/test_session_table.cpp:645` 活性断言在 Release 下 reads==0 假失败，加 2s 活性等待后 388/388 通过 |
| 注册 | 无 ctest 入口 | 见上 | `ctest -R bento`：**64/64 通过**（1 skipped：bento_netem 无 CAP_NET_ADMIN）；`ctest -L bench -N` 含 **bento_bench_bc** |
| 边界 | — | 编译级变异未做（`src/bento` 目录本轮只读），用输入变异替代；同机并发使 CV 高于既往 0.3–2.5% 水平 | — |

- 复跑：`ctest --test-dir .build-bento-rest -R bento -j4`；`taskset -c 2 .build-bento-rest/bento_bench_bc`。
- 构建：`cmake -S . -B .build-bento-rest -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_WITH_BENTO=ON -DGO2CPP_BENTO_TESTS=ON -DGO2CPP_BUILD_TESTS=OFF`。


### 帧编解码同口径工业库对照（2026-11-29，HEAD `8738881`）

> 回应「memcpy 不是同类对照」：补 **protobuf 3.21.12 / FlatBuffers 2.0.8 / msgpack 4.0.0** 同窗口实测。
> 环境：WSL2、g++ 13.3 `-O3 -DNDEBUG -std=c++20`、`taskset -c 2`、每轮 300,000 次 × 5 轮 median+CV、
> loadavg 0.52/1.42/0.90。基准：`tests/bento/bench_bento_bc.cpp` 的 `GO2CPP_BENCH_INDUSTRY_FRAME` 独立入口；
> 明细 `../t2-4dim-final-2026-11-29.md §7`。

bento 帧 = 20 B 头 + 强制 CRC-32（覆盖头 16 B + payload）；三个库原生都不做应用层校验，
故同时给「原生（无校验）」与「库 + 同一 CRC-32（功能对等）」两种口径。

| 实现（1 KiB payload） | median ns | CV | bento / 该实现 | 口径 |
|---|---|---|---|---|
| **bento EncodeInto / DecodeView** | **63.042 / 59.572** | 1.65% / 2.41% | — | 头 + CRC |
| bento CRC-only（16 B 头 + 1 KiB） | 56.891 | 2.50% | — | 仅校验 |
| protobuf encode / decode | 23.943 / 23.670 | 0.28% / 0.56% | 2.633× / 2.517× | ❌ 无校验 |
| protobuf + 同 CRC encode / decode | 78.601 / 73.880 | 2.29% / 2.43% | **0.802× / 0.806× ✅** | ✅ 同校验 |
| FlatBuffers encode / decode | 25.173 / 0.188 | 1.37% / 1.27% | 2.505× / 317× | ❌ 无校验/零拷贝 |
| FlatBuffers + 同 CRC encode / decode | 74.676 / 54.571 | 1.22% / 1.59% | **0.844× / 1.092× ✅** | ✅ 同校验 |
| msgpack encode / decode | 8.842 / 41.207 | 1.17% / 1.15% | 7.130× / 1.446× | ❌ 无校验 |
| msgpack + 同 CRC encode / decode | 65.257 / 94.225 | 1.52% / 1.56% | **0.966× / 0.632× ✅** | ✅ 同校验 |
| `memcpy` 1 KiB | 12.246 | 1.60% | 5.148× | 非同类 |

**结论**：功能对等口径（同样载荷 + 同样 CRC-32）bento 对 protobuf/FlatBuffers/msgpack 全部 **≤1.1×**
（0.802–1.092×），**同口径达标**；原生无校验口径 protobuf 2.633×/2.517× 的差值 90% 来自强制 CRC
（CRC-only 56.891 ns），bento 净序列化仅 **6.151 / 2.681 ns**（protobuf 的 0.257×/0.113×）。
FlatBuffers decode 0.188 ns 是零拷贝取根、无字段验证，不可与「解析 + 全帧校验」直接比。

复跑：
```
g++ -O3 -DNDEBUG -std=c++20 -Iinclude -DGO2CPP_BENCH_INDUSTRY_FRAME \
  tests/bento/bench_bento_bc.cpp src/bento/net/frame.cpp src/hash/crc32.cpp \
  -I$HOME/bento11-deps/root/usr/include \
  -L$HOME/bento11-deps/root/usr/lib/x86_64-linux-gnu \
  -Wl,-rpath,$HOME/bento11-deps/root/usr/lib/x86_64-linux-gnu \
  -lprotobuf -lflatbuffers -lmsgpackc -o /tmp/bench_bento11
taskset -c 2 /tmp/bench_bento11
```
依赖获取（无 sudo）：`apt-get download libmsgpack-dev libmsgpackc2 libflatbuffers-dev libflatbuffers2 && dpkg -x *.deb ~/bento11-deps/root`。

## 测试回滚（2026-11-29）：link_server 看门狗 + bench_protocols 负载余量

**C66 `bento_link_server`（Test #205）**：矩阵记录偶发卡死/39.93 s 超时，单跑 14.8–33.2 s。根因未定位（`.build-flaky` `-j2` 全量 21–33 s 通过，未复现挂起）；按「有界失败」降级：`tests/bento/test_link_server.cpp` main 起 55 s detached 看门狗（超时打印并以 59 退出，保留 `[begin]/[step]` 探针），`cmake/Go2CppBento.cmake` 加 `TIMEOUT 60`。**证据**：10 连跑 **10/10**（14.75–33.22 s，每轮 2446 checks）；变异（看门狗 55→1 s）rc=59 红 → 还原 2446 checks 绿。

**C67 `bento_bench_protocols`（Test #174）**：`-j2` 全量偶发 12.19 s 失败、单跑 4.2–10.0 s 通过，属负载敏感的等待不足。修：HTTP `Client` 连接/收发超时 5000→15000 ms（`tests/bento/bench_protocols.cpp:303`）、SSE 读 3000→10000 ms（`:557`）；`cmake/Go2CppBento.cmake:714` 在 UNIX 下失败重试 1 次（稳定失败仍红）。**证据**：10 连跑 **10/10**（4.16–9.99 s）。
