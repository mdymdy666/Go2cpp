# T3 模块审查：p2p（三阶段重做版）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本；开工已 `ls src/p2p include/go2cpp/p2p` 确认）
- **分支 / HEAD**：`feat/isolated` / `d23a921`
- **审查时间**：2026-11-17 19:00–19:20（Asia/Shanghai）
- **构建**：独立目录 `.build-t3-p2p`（`cmake -B .build-t3-p2p -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF`，configure 7.9s，P2P 相关 51 个构建步骤全部成功）；**未使用** `.build-p204`
- **只读范围**：`src/p2p/**`、`include/go2cpp/p2p/**` 未改动（`git status` 中无这两个目录）
- **写入范围**：本报告、`docs/modules/{p2p-nat-traversal,ice-switchover}.md`、`examples/p2p/`（新建 2 文件）
- **未 commit**（按要求）

> **时效（2026-11-26）**：本文为 2026-11-17 / `d23a921` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-network-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 项 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 默认配置 | **达标** | `GO2CPP_WITH_P2P`/`GO2CPP_P2P_TESTS` 默认 ON（`cmake/Go2CppP2P.cmake:15-16`）；默认配置零 STUN/TURN 时只收集 host 候选，同机/局域网直连可用（示例 0.20s 连通）；公网 srflx/relay 必须显式配置 |
| 2 | 扩展性 | **部分达标** | 新增候选类型**必修 4 处、完整 8 处**（`candidate.hpp:42-47`、`candidate.cpp:89/102/118`、`p2p_channel.cpp:423/445/459/580/1039/1242`）；新增传输 = 1 个类实现 3 个纯虚（`transport.hpp:45/55/59`）+ 0 处必需改动；`P2PChannel` 无虚接口（pimpl）是架构债 |
| 3 | 性能 | **达标（绝对值有环境偏差）** | 5 场景 + 裸 UDP 参照各 5 轮绑核：CV 全部 <5%（STUN 0.359%、TURN 中继 2.405%、ICE 2.255%、punch 0.044%/2.801%）；绝对值比历史报告高 3–13%（WSL2 无锁频），比值稳定（STUN/裸 UDP 1.0385× vs 历史 1.0428×；中继/直连 4.444× vs 4.4145×） |
| 4 | public API | **达标** | 14 个头文件、脚本识别 189 处 public 段方法（去重名 139）；tests-only 候选 **0**；1 个死 API `set_server`（0 src / 0 tests）→ 判定不修（§4.3） |
| 5 | 用法演示 | **已改进** | `tests/p2p` 实测 10 个 ctest 全过（45.15s，1,041,108 checks）；新增 `examples/p2p/local_handshake.cpp` + README，**0.20s 跑通**、无需公网 STUN / 双进程 / root |
| 6 | 文档时效 | **已改进** | 两篇文档 **16 处**过期/缺失已修（`git diff --stat`：p2p-nat-traversal +65/−24，ice-switchover +16/−3）；无残留矛盾 |
| 7 | 总结论 | **达标 + 已改进** | 明确不修 6 项见 §7.3（死 API、脚本过期、未复测吞吐、examples 索引、绝对性能差异），均不影响模块可用性 |

---

## 1. 默认配置与默认可用能力

### 1.1 CMake option

| option | 默认 | 位置 | 说明 |
|---|---|---|---|
| `GO2CPP_WITH_P2P` | **ON** | `cmake/Go2CppP2P.cmake:15` | 编译 `go2cpp_p2p`（14 个 TU，`:19-41`）、9 个 `p2p_test_*`（`:71-111`）、3 个基准（`:115-132`） |
| `GO2CPP_P2P_TESTS` | **ON** | `cmake/Go2CppP2P.cmake:16` | **独立于** `GO2CPP_BUILD_TESTS`：可以只构建 p2p 与其测试（注释 `:9-11`） |

`GO2CPP_WITH_P2P=OFF` 时：不创建 `go2cpp_p2p`，`go2cpp_simulated_network_test` 跳过（`cmake/Go2CppTests.cmake:1588/1598`），media 的 P2P ICE interop 关闭（`cmake/Go2CppMedia.cmake:153`）。`GO2CPP_P2P_TESTS=OFF` 时只跳过 p2p 测试/基准，库仍编译（`Go2CppP2P.cmake:71`）。

### 1.2 关键默认值

`P2PConfig`（`include/go2cpp/p2p/p2p_channel.hpp:133-188`）：

| 字段 | 默认 | 行 |
|---|---|---|
| `bind_endpoint` | `0.0.0.0:0`（内核分配） | 135 |
| `stun_servers` | **空**（不产生 srflx） | 137 |
| `turn_server` | **无效**（不启用 relay） | 139 |
| `signaling` | `nullptr`（需手动 `AddRemoteCandidate`） | 141 |
| `transport` | 空（内部 `UdpTransport`） | 147 |
| `gather_timeout` | **800ms** | 149 |
| `connect_timeout` | **5000ms** | 151 |
| `check_interval` | **100ms** | 153 |
| `keepalive_interval` | **15000ms**（0 关闭） | 155 |
| `peer_timeout` | **30000ms** | 157 |
| `gather_host_candidates` | `true` | 159 |
| `gather_loopback_candidates` | `true` | 161 |
| `enable_relay` | `true`（但 `turn_server` 默认无效，等于不降级） | 163 |
| `auto_exchange_candidates` | `true` | 165 |
| `receive_buffer_bytes` | 4 MiB | 167 |
| `max_local_candidates` | 16 | 169 |
| `ice_role` | `kControlling` | 173 |
| `tie_breaker` | `0`（构造时安全随机，`p2p_channel.cpp:331-335`） | 180 |
| `ice_switchover` | 默认启用（见下） | 187 |

`IceSwitchoverConfig`（`include/go2cpp/p2p/ice_pair.hpp:208-236`）：`enabled=true`、`no_receive_timeout=1000ms`（:215）、`allow_switch_back=false`、`switch_cooldown=2000ms`（:219）、`probe_interval=500ms`（:221）、`max_check_failures=3`、`failed_probe_backoff=2`、`max_pairs=32`（:227）、`role=kControlling`、`tie_breaker=0`、`nomination_mode=kAggressive`（:233）、`checklist.enabled=false`（`:188`，显式打开才启用 RFC 8445 checklist）。

**STUN 服务器**（`include/go2cpp/p2p/stun_server.hpp:42-57`）：`primary=127.0.0.1:3478`（:44）、`alternate` 无效（:50；默认只开 1 个 socket，配同 IP 备用端口开 2 个、双 IP 开 4 个，`stun_server.cpp:103-150`）、`support_change_request=true`（:54）。
**简化中继**（`include/go2cpp/p2p/turn.hpp`）：`allocation_lifetime=60000ms`（:54）、`max_allocations=256`（:56）、客户端 `request_timeout=500ms`（:115）、`allocate_attempts=5`（:117）、`requested_lifetime_ms=60000`（:119）。

**中继续租节奏**（`src/p2p/p2p_channel.cpp:288-300`）：服务端 lifetime 的 1/3；lifetime 未知（0）时 **20s** 保守值；下限 **100ms**（`kRelayRefreshMinInterval`）；失败计数写 `P2PStats::relay_refresh_failed` 与 `LastError()`。

### 1.3 默认可用能力（判定）

`stun_servers` 为空时 `CollectLocalCandidatesLocked()` 只走 host 分支（`p2p_channel.cpp:405-431`），`turn_server` 无效时 relay 分支不进入（`:454`）。因此**零配置的默认能力是「host 候选同机/局域网直连」**；公网 srflx 需要显式配 `stun_servers`，中继降级需要显式配 `turn_server` 且 `enable_relay=true`。

实测（`examples/p2p/local_handshake.cpp`，默认配置 + 只关 relay + `LoopbackSignaling`）：`REAL=0.20 s`，`state=connected`、`peer=127.0.0.1:57021`、`recv 9 字节`。证明默认开关下「库能链接、双端能连通、数据能收发」。

---

## 2. 扩展性：扩展点与「新增需改几处」

### 2.1 传输扩展点（`DatagramTransport`）

| 项 | 证据 |
|---|---|
| 抽象接口 | 3 个纯虚：`SendTo`（`transport.hpp:45`）、`RecvFrom`（:55）、`LocalEndpoint`（:59）；可选覆写 `SetReceiveBufferSize`（:62-65） |
| 注入方式 | `P2PConfig::transport`（`p2p_channel.hpp:147`）；构造时直接 `InstallTransport`（`p2p_channel.cpp:340`），**0 处 p2p_channel 改动** |
| 内置实现 | `UdpTransport`（`transport.hpp:87-137`） |

**新增一种传输需改几处**：
- **必需 0 处**：实现 1 个 `DatagramTransport` 子类（3 个纯虚）后从 `P2PConfig::transport` 注入即可；
- **+1 处可选**：若要 `RebindLocalSocket()` 支持新传输，改 `RetireCurrentTransport()` 的 `dynamic_cast<UdpTransport*>`（`p2p_channel.cpp:1083`）——否则旧 socket 不会被 `Stop()`；
- **+1 处可选**：`RestoreTransportBinding()` 硬编码 `make_unique<UdpTransport>`（`p2p_channel.cpp:1098`），非 UDP 传输的「绑定失败回滚」不可用。

结论：**传输层是真正的扩展点（接口 + 注入），新传输 = 1 类 + 0 处必需改动；换绑/回滚是 UDP 专属，属于已知限制。**

### 2.2 候选类型扩展点

| 位置 | 作用 | 新增类型是否必改 |
|---|---|---|
| `candidate.hpp:42-47` | `enum class CandidateType` 4 个值 | **是**（枚举） |
| `candidate.cpp:89-100` | `CandidateTypeName()` switch（无 default） | **是**（`-Werror` 下漏改即构建失败，`Go2CppP2P.cmake:52`） |
| `candidate.cpp:102-115` | `ParseCandidateType()` 4 个 if | **是** |
| `candidate.cpp:118-130` | `CandidateTypePreference()` switch | **是**（决定优先级） |
| `p2p_channel.cpp:423` | host 候选生成 | 否（新类型不产生候选时） |
| `p2p_channel.cpp:445` | srflx 候选生成 | 否 |
| `p2p_channel.cpp:459` | relay 候选生成 | 否 |
| `p2p_channel.cpp:580` | 远端候选按 relay/直连分流 | 否（除非新类型不是直连） |
| `p2p_channel.cpp:1039` | `RebindLocalSocket` 后重建直连目标（排除 relay） | 否 |
| `p2p_channel.cpp:1242` | 注册候选对时排除 relay 本地候选 | 否 |

**计数**：
- **最小必修 4 处**（枚举 + 3 个映射函数）——只增加「可解析/可序列化」的类型（如当前 `prflx`：`grep -rn 'kPrflx' src/p2p/` 只命中 `candidate.cpp:94/110/122`，**没有生成路径**）；
- **要能产生候选 +1 处**（在 `CollectLocalCandidatesLocked` 加分支）；
- **要参与选路 +3 处**（580/1039/1242 的分流/过滤）；
- **完整新增一种参与连接的候选类型 = 8 处生产代码**；另外 `tests/p2p` 有 **45 处** `CandidateType::k*` 引用需要补测试。

### 2.3 通道 / ICE 扩展点

- `P2PChannel` 是**唯一入口**，无虚函数、pimpl（`p2p_channel.hpp:341-343`）——通道级扩展只能改 `src/p2p/p2p_channel.cpp`（2272 行）新增方法，**没有继承点**；
- `IcePairController` 是可独立组合的决策层（`ice_pair.hpp` 35 个 public 方法，含 `AddPair/EvaluateNomination/NextChecklistCheck/Evaluate`），测试可单独构造；`P2PChannel` 组合它而不是继承；
- 结论：候选/传输扩展成本已量化；**通道扩展无接口缝**，这是架构债（与 network 模块的 IO 后端注册表相比差一层），本轮只读不修。

---

## 3. 性能

### 3.1 方法与环境

- 源码：`tests/bench/a3_p2p_bench.cpp`（唯一 A3 基准）；历史报告：`docs/reports/a3-p2p-bench.md`（HEAD `b207fc5`）
- 本树 HEAD `d23a921` 与历史基准 HEAD 之间 p2p 生产代码有 4 个修复提交（`git log b207fc5..HEAD -- src/p2p include/go2cpp/p2p`：`fe7b91e`/`75dd351`/`2465baf`/`dda27d7`），因此**必须复跑**，不能只引用历史数字
- 构建：`.build-t3-p2p`（Release，`-DGO2CPP_P2P_TESTS=ON` 默认），`cmake --build .build-t3-p2p --target a3_p2p_bench -j 12`
- 绑核：`taskset -c 1`（`scripts/wait_low_load.sh` 选出的空闲核，`LOW_LOAD_OK core=1`；历史用核 2）
- 轮次：每个场景**先预热 1 轮**（不计入），再跑 **5 轮**取中位/CV（基准自带 `SUMMARY ... cv_pct`）
- 测量时 load average：0.86–0.98（12 vCPU）

### 3.2 5 轮结果（中位 / CV / 历史中位 / 偏差）

| 场景 | 中位 | CV | 历史中位（`a3-p2p-bench.md`） | 偏差 | 成功数 |
|---|---|---|---|---|---|
| STUN 往返（6000 次/轮） | **16,309.857 ns** | **0.359%** | 14,994.839 ns | +8.8% | 30,000/30,000 |
| 裸 UDP 参照（同进程交替） | 15,705.438 ns | 2.736% | 14,379.255 ns | +9.2% | 30,000/30,000 |
| **STUN / 裸 UDP 比值** | **1.0385×** | — | 1.0428× | 同向 | — |
| STUN 解析（10M/轮） | 23.352 ns | 2.329% | 22.558 ns | +3.5% | 50,000,000 |
| STUN 构造（10M/轮） | 33.567 ns | 2.409% | 32.643 ns | +2.8% | 50,000,000 |
| TURN 中继数据面（512B×12000） | 46,774.642 ns | 2.405% | 42,483.240 ns | +10.1% | 60,000/60,000 |
| TURN 直连参照 | 10,525.291 ns | 3.176% | 9,623.649 ns | +9.4% | 60,000/60,000 |
| **中继 / 直连比值** | **4.444×** | — | 4.4145× | 同向 | — |
| TURN Allocate（3000/轮） | 45,983.428 ns | 3.206% | 40,569.726 ns | +13.3% | 15,000/15,000 |
| ICE 收敛（8 对，200k/轮） | 1,089.625 ns | 2.255% | 969.790 ns | +12.4% | 1,000,000/1,000,000 |
| punch 直连建链（100 次/轮） | 60.737 ms | 0.044% | 60.717 ms | +0.03% | 500/500 |
| punch 中继建链（100 次/轮） | 0.334 ms | 2.801% | 0.446 ms | −25.1% | 500/500 |
| 进程 RSS（STUN 基准） | 4,292 KB | — | 4,220 KB | +1.7% | — |
| RSS 对照（`--ref-echo` 独立进程） | 4,164 KB | — | 4,180 KB | — | — |
| **RSS 比** | **1.031×** | — | 1.0096× | 同向（<1.5） | — |
| 线上数据量（TURN 中继） | 64,200,000 B / 载荷 61,440,000 B | — | 同 | **1.0449×**（<1.5） | 120,000 包 |

**复跑命令**（原样可复现）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-t3-p2p -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON \
      -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
cmake --build .build-t3-p2p --target a3_p2p_bench -j 12
# 预热 1 轮 + 正式 5 轮（核 1 由 wait_low_load.sh 选出）
taskset -c 1 .build-t3-p2p/a3_p2p_bench --bench stun       --rounds 5 --iters 6000   --size 128
taskset -c 1 .build-t3-p2p/a3_p2p_bench --bench stun-codec --rounds 5 --iters 10000000
taskset -c 1 .build-t3-p2p/a3_p2p_bench --bench turn       --rounds 5 --iters 12000 --alloc-iters 3000 --size 512
taskset -c 1 .build-t3-p2p/a3_p2p_bench --bench ice        --rounds 5 --iters 200000
taskset -c 1 .build-t3-p2p/a3_p2p_bench --bench punch      --rounds 5 --attempts 100
taskset -c 1 .build-t3-p2p/a3_p2p_bench --ref-echo         --rounds 5 --iters 6000   --size 128
```

原始输出：`/tmp/t3p2p-bench2/{stun,stun-codec,turn,ice,punch,punch100}.log`。

### 3.3 首轮/样本量问题（如实记录）

- **第一次无预热**在 load 2.08 下跑 5 轮：STUN 中位 20,570.760 ns、**CV 13.261%**、max 26,292.995（首轮冷启动离群）；预热后同一场景 CV 降到 **0.359%**。报告采用预热后口径，原始数据保留在 `/tmp/t3p2p-bench/stun.log`。
- **punch 中继 20 次/轮**首测 CV **16.983%**（0.484/0.352/0.324/0.477/0.358 ms，单次建链是事件型样本）；按历史报告同样做法**加样本重测 100 次/轮**（500 次/路径）后 CV **2.801%**、中位 0.334 ms。
- 绝对值比历史高 3–13%，但**比值（STUN/裸 UDP、中继/直连）与历史同向且几乎一致**；WSL2 无 `cpufreq` 锁频，宿主频率/调度差异无法进一步归因。历史报告自己也写明「绝对值不能与独立进程直接比，同窗口 A/B 的比值才是有效结论」。

### 3.4 无基准/未复测部分与理由

| 项 | 处理 | 理由 |
|---|---|---|
| 中继 512B×5000 包限速吞吐、中继 RTT（200 轮） | 文档中标注「历史值，未复测」 | 这两项由 `tests/p2p/bench_p2p.cpp`（`p2p_bench`，只构建不注册 ctest，`Go2CppP2P.cmake:113-118`）覆盖；本次 A3 口径跑 `a3_p2p_bench` 的 `turn` 场景（中继往返/XOR 头/Allocate），不与旧场景重复 |
| ICE / TURN / 打洞的工业对照 | 沿用历史报告「无对照物，不判定」 | 环境无 libwebrtc ICE、coturn、stunserver、aiortc（历史报告 §5 实测）；唯一可对照的 Pion STUN 编解码本次未重跑（Go 模块未安装），历史结论「解析 1.229× 未达标、构造 0.0589× 达标」保留在 `a3-p2p-bench.md` |
| `p2p_bench_fixed_tax` / `p2p_bench_memory` | 未跑 | 分别测 1e7 包固定税与内存 transport 微基准，属于模块内部回归；A3 审查口径只要求 5 场景 + 参照 |

---

## 4. public API 面

### 4.1 统计口径与结果

- 命令：`python3 scripts/scan_public_api.py --max 400`（全仓库 `public_methods=2969 tests_only=394`）
- 该脚本按 `public:` 段 + 名字正则统计，**不统计 struct 默认 public 成员**、**重载同名去重**；p2p 的 tests-only 候选在全仓库输出中 **0 行**（`grep 'include/go2cpp/p2p/' /tmp/t3p2p-api-all.txt` 为空）
- p2p 专用过滤（复用同一函数）：`include/go2cpp/p2p/**` **14 个头文件**（含 `detail/socket_compat.hpp`），**189 处 public 段方法出现**，**去重方法名 139**

| 头文件 | 识别数 | 头文件 | 识别数 |
|---|---|---|---|
| `endpoint.hpp` | 22 | `p2p_channel.hpp` | 25 |
| `ice_pair.hpp` | 35 | `signaling.hpp` | 7 |
| `stun_client.hpp` | 8 | `stun_message.hpp` | 13 |
| `stun_server.hpp` | 9 | `tcp_punch.hpp` | 10 |
| `transport.hpp` | 13 | `turn.hpp` | 22 |
| `turn_rfc.hpp` | 25 | `candidate.hpp` / `random.hpp` / `detail/*` | 0（无 `public:` 段） |

### 4.2 tests-only 判定

- `src/p2p` 中引用数为 0 且 `tests` 中 >0 的方法：**0 个**。
- 结论：**没有「只在测试里用、生产代码不用」的 public API**；`P2PChannel` 的每个方法都在 `src/p2p/p2p_channel.cpp` 有实现/调用，测试只是额外覆盖。

### 4.3 死 API / private 候选逐条判定

| 候选 | 位置 | src/p2p 引用 | tests 引用 | 判定 |
|---|---|---|---|---|
| `set_server` | `include/go2cpp/p2p/stun_client.hpp:64` | **0** | **0** | **死 API**。与 `server()`（:63）成对存在，但全仓库无调用；删掉会破坏 setter/getter 对称、且它是 inline 空成本。**明确不修**；若后续清理 API，可连同 `server()` 一起删（`server()` 有 125 次 src 引用，不在本次范围） |

**private 候选**：脚本只扫 `public:`，p2p 的私有实现集中在：
- `P2PChannel::Impl`（`p2p_channel.hpp:341-343` 只有前置声明，定义在 `src/p2p/p2p_channel.cpp`）——未泄漏到公共头；
- 各 `*::Impl`（`StunServer`/`RelayServer`/`TurnServer`/`TcpPuncher`）同样 pimpl；
- `relay_protocol.hpp` 被 CMake 标为 `PRIVATE`（`Go2CppP2P.cmake:47-49`），不在安装导出集合里。

### 4.4 噪声说明

`scan_public_api.py` 是**名字级**匹配，`size`/`config`/`state`/`stats` 这类通用名会把「测试里的同名局部变量」计进来（如 `size` src=3808/test=7418）。上表的 tests-only 判定用的是 **p2p 范围 + 0 引用**，不受该噪声影响；报告不据此宣称「所有 139 个方法都被测试覆盖」。

---

## 5. 用法演示

### 5.1 `tests/p2p` 实测覆盖（HEAD d23a921，`.build-t3-p2p`）

| 测试 | checks | 结果 | 耗时 |
|---|---|---|---|
| `p2p_test_stun` | **2,340** | failures=0 skips=0 | 2.67s |
| `p2p_test_p2p` | **111** | failures=0 skips=0 | 4.45s |
| `p2p_test_tcp_punch` | 1 | failures=0 skips=0 | 2.16s |
| `p2p_test_p2p_interprocess` | 4 | failures=0 skips=0 | 0.17s |
| `p2p_test_peer_validation` | 15 个断言点（无 checks 汇总） | PASS | 0.51s |
| `p2p_test_ice_switchover` | **3,920** | failures=0 skips=0 | 1.22s |
| `p2p_test_relay_refresh` | 46 | failures=0 skips=0 | 5.26s |
| `p2p_test_turn_allocate` | 254 | failures=0 skips=0 | 3.22s |
| `p2p_test_turn_permission` | 246 | failures=0 skips=0 | 5.62s |
| `go2cpp_p2p_cross_test` | **1,034,171** | failures=0 skips=0 | 19.86s |
| **合计** | **1,041,108** | **0 失败** | — |

`ctest -R p2p --output-on-failure` → **10/10 passed，45.15s**（`/tmp/t3p2p-ctest2.log`）。任务里写的「111 checks + stun 2289」在本 HEAD 实测为 **111 + 2340**（stun 增加了 51 个断言；`checks=2340` 见 `/tmp/t3p2p-tests/p2p_test_stun.log`）。

### 5.2 `examples/p2p` 最小本地示例（新增，60 秒内可跑通）

新增：
- `examples/p2p/local_handshake.cpp`：同进程双端 `P2PChannel` + `LoopbackSignaling::CreatePair()`，双线程 `Connect()`，`Send`/`Recv` 一次数据并打印 `state/peer/session/stats`；
- `examples/p2p/README.md`：构建/运行命令、预期输出、边界说明。

实测命令与结果：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
g++ -std=c++17 -O2 -I include examples/p2p/local_handshake.cpp \
    -L .build-t3-p2p -lgo2cpp_p2p -pthread -o /tmp/p2p_local_handshake
LD_LIBRARY_PATH=.build-t3-p2p /tmp/p2p_local_handshake
# [OK] A connect: state=connected peer=127.0.0.1:57021 session=11079076727777098772
# [OK] B recv 9 字节: hello p2p (session=11079076727807835157, relayed=false)
# [OK] stats: sent=1 bytes=9 recv=0 rtt=0.000ms
# REAL=0.20 s（/usr/bin/time）
```

**为什么这个示例不需要公网 STUN / 双进程**：默认 `P2PConfig` 的 `gather_loopback_candidates=true`，`bind_endpoint=127.0.0.1:0` 时 `CollectLocalCandidatesLocked()` 只把该回环地址收作 host 候选（`p2p_channel.cpp:407-430`）；`LoopbackSignaling` 在进程内交换候选串（`signaling.hpp:55-85`），所以打洞检查、数据面都在本机回环完成，无外部依赖。

**说明**：`examples/README.md` 的分类索引把「p2p 应用示例」指向 `user/modules/app/README.md`，本次新增的是**模块级最小用法**，未改 `examples/README.md`（不在文件所有权内）；若维护者希望索引收录，需要在该文件加一行。

---

## 6. 文档时效

### 6.1 `docs/modules/p2p-nat-traversal.md`（修正 11 处）

| # | 位置 | 过期/缺失内容 | 代码证据 | 修正 |
|---|---|---|---|---|
| 1 | §1 能力表 | 缺 ICE 角色/提名、热切换、`RebindLocalSocket`、标准 TURN | `ice_pair.hpp:98-124/186-236`、`p2p_channel.hpp:260/309-336`、`turn_rfc.hpp` | 补 4 行；弱网行改为「检查包按 `check_interval` 重发」 |
| 2 | §2.6 | 「没有角色/nomination」 | `p2p_channel.cpp:1289-1296/1726-1750`、`ice_pair.cpp` 提名实现 | 改为「2026-11 已补角色与提名；仍无 MESSAGE-INTEGRITY/Trickle/ICE restart」 |
| 3 | §3.1 文件表 | 缺 `ice_pair`、`turn_rfc`、`detail/socket_compat.hpp` | `ls include/go2cpp/p2p` | 补 3 行，简化 TURN 与标准 TURN 分开描述 |
| 4 | §3.2 接口块 | 缺 8 个 public 方法、`IsRelayed()` 少 `const` | `p2p_channel.hpp:200-344` | 按头文件重写（含 `RebindLocalSocket/SessionId/CandidatePairs/...`） |
| 5 | §3.2 配置表 | 缺 `gather_timeout`、`gather_*_candidates`、`receive_buffer_bytes`、`ice_role`、`tie_breaker`、`ice_switchover` | `p2p_channel.hpp:149-187` | 补 7 行 |
| 6 | §3.6 | 「keepalive 由 `Recv()` 驱动」 | `p2p_channel.cpp:648-658`（`Send()` 也驱动） | 改为「`Recv()` 与 `Send()` 共同驱动」 |
| 7 | §5.1 | 测试清单只有 4 个 | `cmake/Go2CppP2P.cmake:96-111` + `Go2CppTests.cmake:2009` | 补 5 个 `p2p_test_*` + `go2cpp_p2p_cross_test` |
| 8 | §5.3 | 断言 2030+94+1+4；直连 190–210MB/s | 实测 1,041,108；100.54MB/s | 更新为 2026-11-17 实测；无法复测的中继行标「历史值」 |
| 9 | §6.5 | 「没有 controlling/controlled 角色与 nomination」 | 同 #2 | 改为「已实现角色/提名，但无 MESSAGE-INTEGRITY/凭据」 |
| 10 | §6.7 | 「单路径…对端换网/端口变化会导致连接失效（需要重新 Connect）」 | `p2p_channel.hpp:226-260`、`ice_pair.hpp` 热切换 | 改为「热切换 + `RebindLocalSocket` 覆盖地址变化；换端口/映射过期仍需重建」 |
| 11 | §8 | 变更记录停在 2026-10-31 | — | 补 2026-11-17 校正记录 |

补充精修：`prflx` 的表述从「只作为兜底」改为「只有枚举/文本解析支持、没有生成路径」（`grep -rn 'kPrflx' src/p2p/` 只命中 `candidate.cpp:94/110/122`）。

### 6.2 `docs/modules/ice-switchover.md`（修正 5 处）

| # | 位置 | 过期/缺失内容 | 代码证据 | 修正 |
|---|---|---|---|---|
| 1 | §3 参数表 | 缺 `role`/`tie_breaker`/`nomination_mode`/`checklist` | `ice_pair.hpp:228-235/186-197` | 补一张 4 行子表 |
| 2 | §5 提名行 | 「无提名；`Connect()` 第一个成功的对即选定」 | `p2p_channel.cpp:2069-2080`、`ice_pair.cpp` `EvaluateNomination/OnUseCandidate` | 改为「已实现 aggressive/regular 提名；初始选对与提名解耦」 |
| 3 | §7 场景表 | 缺 G10 checklist/随机不变量 | `p2p_test_ice_switchover` 输出 `[G10] checklist freeze/activate` / `randomized invariants` | 补场景 11 |
| 4 | §7 实测 | `checks=145` | 实测 `checks=3920 failures=0` | 更新并注明 HEAD/构建目录，保留 145 的历史说明 |
| 5 | §7 | `ctest -R p2p：6/6` | 实测 10/10 | 改为 10/10、45.15s |

### 6.3 校验

- 替换脚本逐条断言「唯一命中」：每条 `text.count(old) == 1` 才 `replace`，命中数 ≠1 时退出非零、不写回（临时脚本已按仓库规范清理，方法可复现）；
- `git diff --stat`：`p2p-nat-traversal.md` +65/−24，`ice-switchover.md` +16/−3；
- 未发现修正后仍与代码矛盾的段落；历史性能数字明确标注「历史值，未复测」，不与本次实测混用。

---

## 7. 结论

### 7.1 判定

| 项 | 判定 | 说明 |
|---|---|---|
| 默认配置 | **达标** | 两个 option 默认 ON 且测试开关独立；默认零配置 = host/局域网直连可用；公网能力需显式配置（与文档 §1/§3.2 一致） |
| 扩展性 | **部分达标** | 传输是真扩展点（1 类 + 0 必需）；候选类型完整新增 8 处（编译器 `-Werror` 强制映射，不会静默漏改）；通道无虚接口属架构债 |
| 性能 | **达标** | 5 场景 + 参照 CV 全部 <5%；绝对值 +3–13% 有环境解释、比值稳定；无工业对照部分沿用历史「不判定」 |
| public API | **达标** | 0 tests-only；1 个死 API 已判定不修；私有实现全部 pimpl，无泄漏 |
| 用法演示 | **已改进** | `tests/p2p` 10/10（1,041,108 checks）+ 新增 `examples/p2p`（0.20s） |
| 文档时效 | **已改进** | 16 处过期/缺失已修，无残留矛盾 |
| 总结论 | **达标 + 已改进** | 无阻断项；遗留见 §7.3 |

### 7.2 已改进清单

1. `examples/p2p/local_handshake.cpp` + `examples/p2p/README.md`（新文件，实测 0.20s）；
2. `docs/modules/p2p-nat-traversal.md`（+65/−24，11 处）；
3. `docs/modules/ice-switchover.md`（+16/−3，5 处）；
4. 本报告（7 项证据、复现命令、原始日志路径）。
5. #16 句柄宽度（C47，2026-11-27）：`UdpTransport::m_fd` 与 `turn_server` 内部全部 fd 改 `SocketHandle`
   （Windows 64 位 `SOCKET` 不截断；`IsValidSocket` 取代 `>= 0`）；新增 `UdpTransport::handle()`，
   旧 `fd()` 保留 int 兼容并标注截断。回归：`tests/p2p/test_public_api_surface.cpp` 的
   `TestUdpTransportHandleWidth` + 编译期 `static_assert`（`handle()` 必须返回 `SocketHandle`）；
   Linux `.build-affix` ctest `platform|p2p` 15/15；Windows MinGW 13 `p2p_test_public_api_surface` 33/0、
   `p2p_test_relay_stop`（101 allocations）all checks passed；变异 `handle()`→int 编译期 `static_assert` 红。

### 7.3 明确不修（附理由）

| # | 项 | 理由 |
|---|---|---|
| 1 | `StunClient::set_server()` 死 API（`stun_client.hpp:64`，0 src / 0 tests） | 与 `server()` 成对，inline 零成本；删除会破坏 setter/getter 对称，且不在「测试专用 API」风险范围内。若后续做 API 清理，建议与 `server()` 一并评估 |
| 2 | `tests/p2p/run_p2p_tests.sh` 只列 4 个测试（缺 peer_validation/ice_switchover/relay_refresh/turn_allocate/turn_permission + cross） | 该脚本不在本次文件所有权内；`ctest -R p2p` 已覆盖 10 个，脚本仅是人肉入口。建议后续单独修（一行加 5 个名字） |
| 3 | 中继 512B×5000 吞吐 / 中继 RTT 未复测 | 由 `p2p_bench`（只构建不注册 ctest）覆盖，本次 A3 口径用 `a3_p2p_bench`；重复跑会与 A3 报告口径混淆。文档已标「历史值，未复测」 |
| 4 | 绝对值比历史慢 3–13% | WSL2 无锁频、宿主频率不可控；比值（1.0385× / 4.444×）与历史同向，无法归因到代码，不做「优化」 |
| 5 | `examples/README.md` 未收录 `examples/p2p` | 该文件不在写入范围；新增目录自带 README，用法可独立发现 |
| 6 | `P2PChannel` 无虚接口/扩展点 | 改动需动 `src/p2p/p2p_channel.cpp`（只读），且会引入 ABI/设计变更；本轮只读不修 |

---

## 8. 复现命令汇总

```bash
# 环境
cd /UserData/CodexWorkSpace/Go2cpp
git rev-parse --abbrev-ref HEAD && git rev-parse --short HEAD   # feat/isolated / d23a921

# 1) 构建（独立目录，禁用 .build-p204）
cmake -B .build-t3-p2p -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON \
      -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF
cmake --build .build-t3-p2p --target p2p_test_stun p2p_test_p2p p2p_test_tcp_punch \
  p2p_test_p2p_interprocess p2p_test_peer_validation p2p_test_ice_switchover \
  p2p_test_relay_refresh p2p_test_turn_allocate p2p_test_turn_permission \
  go2cpp_p2p_cross_test a3_p2p_bench -j 12

# 2) 测试
cd .build-t3-p2p && ctest -R p2p --output-on-failure    # 10/10 passed, 45.15s

# 3) 基准（详见 §3.2）
taskset -c 1 .build-t3-p2p/a3_p2p_bench --bench stun --rounds 5 --iters 6000 --size 128
# ...（其余 4 个场景同 §3.2）

# 4) 示例
g++ -std=c++17 -O2 -I include examples/p2p/local_handshake.cpp \
    -L .build-t3-p2p -lgo2cpp_p2p -pthread -o /tmp/p2p_local_handshake
LD_LIBRARY_PATH=.build-t3-p2p /tmp/p2p_local_handshake    # REAL=0.20s

# 5) API 统计
python3 scripts/scan_public_api.py --max 400 | head -1     # public_methods=2969 tests_only=394
```

**原始证据位置**：`/tmp/t3p2p-bench2/*.log`、`/tmp/t3p2p-tests/*.log`、`/tmp/t3p2p-ctest2.log`、`/tmp/t3p2p-api-all.txt`。

---

## 9. 代码正确性缺陷清单（补审：STUN/TURN 解析、ICE 状态机、pimpl 生命周期、UDP 换绑）

> **补审基线**：`feat/isolated` @ `cca9cea`（上一版报告为 `d23a921`）；**大任务 4 收尾基线** `feat/isolated` @ `c1d56d2`。下列行号均为 `cca9cea` 的 `nl -ba` 结果，修复行号以收尾提交为准。**收尾轮已修 D2/D3/D7**（见 §9.3），其余条目保留待办并给出不修理由。
> **静态分析**：`cppcheck --enable=warning,style,performance,portability --std=c++17 --inline-suppr -I include -I src/p2p src/p2p/*.cpp` → **0 error / 0 warning**，仅 1 条 style（`src/p2p/turn_server.cpp:145` `entry` 可声明为 const 引用）与 1 条「多 #ifdef 配置只检查 12 组」提示。静态分析未发现未初始化读、越界或资源泄漏。

### 9.1 缺陷清单（按 P 级、区域排序）

| # | 区域 | 位置（file:line） | 缺陷 | 影响 | 建议修法 | P |
|---|---|---|---|---|---|---|
| D1 | ICE 状态机 | `src/p2p/ice_pair.cpp:603-630`（`DueProbeTargets`）+ `:240-255`（`OnCheckSent`）+ `src/p2p/p2p_channel.cpp:1292-1298` | 周期探测只按 `probe_interval` 遍历**全部**候选对，不检查 `checklist.enabled`/`kFrozen`/`max_in_progress`；`OnCheckSent` 又把 Frozen/Failed 直接转 `kInProgress` | 同时开启 checklist 与热切换时，低优先级 Frozen 对被提前探测，RFC 8445 §6.1.2.4 的顺序推进失效；`max_in_progress` 只约束 `NextChecklistCheck()`，探测路径可突破上限，最坏形成 N 对探测风暴（默认 `max_pairs=32`） | `DueProbeTargets()` 在 `checklist.enabled` 时只返回 `kWaiting` 且已轮到/已 pacing 放行的对；或 `P2PChannel` 改用 `NextChecklistCheck()` 驱动探测 | **P2** |
| D2 | pimpl 生命周期 | `src/p2p/p2p_channel.cpp:894-907`（`Close`）、`:2177`（`~P2PChannel` = default） | `Close()` 只发布 `kClosed` 并 `Relay` 释放 allocation，**不 `Stop()`/释放当前 UDP socket**；fd 与本地端口保留到 `Impl` 析构 | `Close()` 后 `LocalEndpoint()` 仍返回有效地址，端口仍被占用；固定端口反复「构造→Close→再构造」可能 `EADDRINUSE`（`reuse_address` 只缓解、不保证）；长生命周期对象忘记析构时 fd 不归还 | `Close()` 在确认无并发 `Send/Recv` 后 `RetireCurrentTransport()`（或 `transport->Stop()`）；若为并发安全刻意保留，应在 `Close()` 文档中明确「fd 到析构才释放」 | **P2** |
| D3 | 生命周期 / UDP 换绑 | `src/p2p/p2p_channel.cpp:1081-1090`（`RetireCurrentTransport`）、`:2109-2114`（`m_retired_transports` / `m_retired_relays`） | 退役容器**无上限**：每次走过 `RebindLocalSocket` step3（含回滚分支）后，旧 transport 都移入 vector 并保留到析构（为防并发 UAF 的有意设计） | 每次网络切换泄漏 1 个 fd + 1 个 socket 对象；移动端「WiFi↔4G」频繁切换 100 次即 100 个 fd，长时间运行会耗尽 `RLIMIT_NOFILE`；`m_retired_relays` 同理持有旧 transport 裸指针 | 按「代数 + 宽限期」回收（例如只保留最近 2 代，超过宽限期后释放）；或给 Rebind 增加频率/代数上限并文档化 | **P2** |
| D4 | UDP 换绑 / 错误处理 | `src/p2p/p2p_channel.cpp:1095-1104`（`RestoreTransportBinding` 失败静默 `return`）+ `:1009-1020`（回滚分支） | 新 socket 探测失败后回滚「尽力而为」：若旧端点重新 bind 失败（端口已被占用等），函数仍返回 false，但**状态仍是 `kConnected`、`m_transport_raw == nullptr`**，`Send()` 全部失败且 `LastError()` 只描述原始换绑失败 | 上层看到 `state()==connected` 会继续投递数据，实际「连接假活」；与函数文档「要么旧路径原样可用，要么已回滚」不一致 | 回滚失败时 `PublishState(kFailed)` 或设置独立 `rollback_failed` 错误码；至少在 `LastError()` 拼接「回滚失败」；更稳妥是保留旧 socket 到新 socket 验证成功后再 `Stop()` | **P2** |
| D5 | UDP 换绑 | `src/p2p/p2p_channel.cpp:1002-1021` | 换绑后的「可达性验证」只检查 `SendTo()` 是否成功；UDP `sendto` 成功仅代表数据报入队，异步 ICMP 不可达/黑洞路径仍返回 true | 注释声称可避免「能收不能发」的半死通道，但只覆盖同步错误（Windows `WSAEADDRNOTAVAIL`/`WSAENETUNREACH`）；单向外发可达、回程被防火墙丢弃时 API 仍报成功 | 发送 keepalive 后等待一个 ACK（复用现有帧协议）再提交，超时则回滚；或把 API 文档改成「仅验证 send 路径可用」，由上层用业务 ACK 兜底 | **P3** |
| D6 | pimpl 生命周期 | `src/p2p/p2p_channel.cpp:1135-1143`（`PublishLocked`）、`:2120-2122`（`m_snapshot_history`） | 每次状态发布都 `make_unique<ConnectionSnapshot>` 并永久存入 `m_snapshot_history`，无回收 | 状态迁移次数 × 快照大小（含 Endpoint/vector 字段）线性增长；反复 `Connect()` 失败/重试、或上层循环 `GatherCandidates()` 时内存单调上涨，属「只增不减」的慢性泄漏 | 只保留最近 N 份（读路径持有引用是短时的，可 N=2~4）；或改用 `shared_ptr` + 读者计数，旧快照在最后一个读者释放后回收 | **P3** |
| D7 | ICE 状态机 / 错误处理 | `src/p2p/p2p_channel.cpp:1255`（`(void)m_ice.AddPair(...)`）、`include/go2cpp/p2p/ice_pair.hpp:227`（`max_pairs=32`） | `AddPair()` 在重复/超过 `max_pairs` 时返回 false，但调用点强制丢弃返回值；注册失败无统计、无 `LastError` | 远端候选 >32（或多本地候选组合）时，多余路径被静默丢弃；上层只能看到「某些候选永远不参与选路」，排障困难 | 检查返回值并累加 `pairs_dropped` 统计；若因 `max_pairs` 丢弃，写 `LastError()` 或降级日志 | **P3** |
| D8 | ICE 状态机 | `src/p2p/ice_pair.cpp:489-499`（事务耗尽转 `kFailed`）、`:526-554`（只调度 Frozen/Waiting）、`include/go2cpp/p2p/ice_pair.hpp:90`（枚举注释「降频重试，不永久放弃」） | `NextChecklistCheck()` 从不重新调度 `kFailed`，与枚举注释矛盾；`kFailed` 的重试只发生在 `DueProbeTargets()`，而它受 `m_ice_active`（≥2 对且 switchover 开启，`p2p_channel.cpp:1262-1264`）门控 | 只开 checklist、不开 `ice_switchover` 时，一对检查失败达阈值后永久不再检查；RFC 8445 允许 Failed 对在后续 pacing 中重试，当前实现等于永久放弃 | `NextChecklistCheck()` 为 `kFailed` 增加 `failed_probe_backoff` 降频重试分支；或修正枚举注释、明确「checklist 模式下 Failed 即终态」 | **P3** |
| D9 | STUN 解析边界 | `src/p2p/stun_message.cpp:321-347`（`ValidateStunWireHeader`）、`:802-829`（`ParseStunMessage`）、`:1017-1045`（`ParseStunMessageView`） | 只校验长度字段、magic cookie，**未校验消息类型最高 2 位必须为 0**（RFC 5389 §6：`0b00`），也未校验 method 是否在已知集合 | 最高位为 1 的非法/扩展消息被当作合法 STUN 解码；服务端可能对畸形请求回包，客户端可能把非 STUN 流量误判为响应（事务 ID 仍能挡住大部分误配） | 头部校验增加 `(ReadU16(bytes) & 0xC000U) == 0`；对未知 method 返回「不支持的方法」而不是静默按位解码 | **P3** |
| D10 | TURN/中继解析边界 | `src/p2p/relay_protocol.cpp:125` | `message->type = static_cast<RelayMessageType>(bytes[5])` 把任意字节直接转枚举，未校验是否为已知消息类型 | 未知 type 进入上层 `switch`；若 handler 无 `default` 分支会既不回包也不计数，客户端只能等超时；统计口径被污染 | 解析时校验 `type` 在 `RelayMessageType` 已知值范围内，非法值返回 false + 明确 error | **P3** |
| D11 | TURN 解析/转发 | `src/p2p/turn_rfc.cpp:1329-1360`（`HandleSend`） | DATA 属性长度直接作为 `sendto` 长度，未按 UDP 载荷上限（65507）截断/拒绝；`kStunMaxMessageSize=65535` 允许 `DATA` 长达 65531 | 超大 Send indication 触发 `EMSGSIZE`，仅 `++m_dropped_packets`，客户端无任何反馈，表现为「大包静默丢失」 | 解析后校验 `payload_length <= 65507`，超限回 400（Allocate 类请求）或计入专门 `oversize_dropped`；文档注明最大载荷 | **P3** |

### 9.2 判定与不修理由

- **无 P0/P1**；P2 共 **4 项**（D1–D4），P3 共 **7 项**（D5–D11）。**大任务 4 收尾（`c1d56d2`）已修 D2/D3/D7**；其余条目的处置结论与理由见 §9.3。
- **设计取舍，不计缺陷**：
  1. `RebindLocalSocket` 只允许 `kConnected`、拒绝 `kRelayed`（`src/p2p/p2p_channel.cpp:946-953`）——中继态换 socket 会让 allocation 失去意义，属 API 语义约束；
  2. `Close()` 不销毁 `RelayClient`（`:901-906`）——与 `Send/Recv` 并发时销毁是 UAF，保留到析构是有意为之（与 D2 的 fd 保留是同一权衡的两面）；
  3. `ComputePairPriority` 对 >2^31 的候选优先级按模 2^64 截断（`src/p2p/ice_pair.cpp:93-104`）——输入上限由 RFC 8445 §5.1.2.1 约束，且注释已明示。
- **建议优先级**：D1（探测越权）→ D4（假 connected）→ D2/D3（fd 生命周期）→ D7/D9/D10（静默丢弃/校验缺口）。

---

### 9.3 处置结论表（大任务 4 收尾，任务编号 §9.1）

> **基线**：`feat/isolated` @ `c1d56d2`。**build**：`.build-t4-p2pp23`
> （Release，`-DGO2CPP_BUILD_TESTS=ON`）。**验收**：`ctest --test-dir .build-t4-p2pp23 -R p2p`。
> **验证数字**：`p2p_test_ice_switchover` 3937 checks / 0 failures（修复后，含新增 2 例）；
> `p2p_test_p2p` 112 checks / 0 failures（含新增 1 例）；D2/D3/D7 三处均完成
> 「变异红 → 还原绿」。
>
> 说明：本节即任务要求的「§9.1 处置结论表」；§9.1/§9.2 已被缺陷清单与判定占用，故顺延编号为 9.3。

| # | P | 处置 | 修复/证据 | 变异 |
|---|---|---|---|---|
| D1 | P2 | **不修**（下一轮专项） | 探测越权同时牵动 `DueProbeTargets`/`OnCheckSent`/pacing 三处语义，并与 D8 的 Failed 重试共用调度面；单改一处会让 checklist 顺序推进与 `max_in_progress` 再次不一致，需连同 §10 的 checklist 测试矩阵一起设计。本轮 45 分钟预算优先 D2/D3/D7。 | — |
| D2 | P2 | **已修** | `Close()` 增加 `RetireCurrentTransport()`：立即 `Stop()` 当前 UDP socket（fd 与本地端口归还），对象留在退役容器防并发 UAF；`Close()` 后 `LocalEndpoint()` 返回无效端点。头文件 `Close()` 文档已同步。<br>测试：`tests/p2p/test_ice_switchover.cpp:1023` `TestCloseReleasesSocket`（关闭后用 `reuse_address=false` 独占重绑原端点）。 | 注释掉 `Close()` 内的 `RetireCurrentTransport()` → 红：`failures=2`（端点仍有效 + `bind 0.0.0.0:41528 失败: Address already in use`）；还原 → `failures=0`。 |
| D3 | P2 | **已修** | 新增 `kMaxRetiredGenerations = 2` 与 `TrimRetired()`：退役 transport / relay 只保留最近 2 代，更早的立即释放（关闭 fd）；`P2PStats::retired_transports` 暴露当前代数（`include/go2cpp/p2p/p2p_channel.hpp:132-134`）。<br>测试：`tests/p2p/test_ice_switchover.cpp:1062` `TestRetiredTransportsBounded`（连续 4 次 `RebindLocalSocket` 后每轮 ≤ 2）。 | 上限由 2 改为 64 → 红：`failures=2`（`退役传输超过上限: 3/4`）；还原 → `failures=0`。 |
| D4 | P2 | **不修**（记录待办） | 回滚失败仍报 connected：需在 `RestoreTransportBinding` 失败时 `PublishState(kFailed)` 并区分「原始换绑失败 / 回滚失败」两条错误文本，还要新增「旧端点被抢占」双分支测试（现有 `TestRebindFailureKeepsOldPath` 只覆盖回滚成功路径）。本轮预算用于 D2/D3/D7，按 §9.2 建议优先级留到下一轮（D4 为第二优先）。 | — |
| D5 | P3 | **不修** | 需要新增「keepalive + ACK 往返」才能判定回程可达，属协议路径改造；当前 API 文档已明示只验证发送路径，上层有业务 ACK 兜底。收益小于改动面。 | — |
| D6 | P3 | **不修** | `CurrentSnapshot()` 返回 `const ConnectionSnapshot&`，裁剪历史必须先把读路径改成 `shared_ptr` + 读者计数（或返回值语义），否则 UAF；属 API 语义改造，非本轮小修。 | — |
| D7 | P3 | **已修** | `RegisterCandidatePairs` 检查 `AddPair` 返回值：失败逐条累加 `P2PStats::pairs_dropped` 并写 `LastError()`（不再静默丢弃）。<br>测试：`tests/p2p/test_p2p.cpp:707` `TestAddPairOverflowReported`（1 本地候选 × 33 远端候选，`max_pairs=32`）。 | 恢复 `(void)m_ice.AddPair(...)` → 红：`failures=1`（`pairs_dropped == 0`）；还原 → `failures=0`（`pairs_dropped=1`）。 |
| D8 | P3 | **不修** | 与 D1 同一调度面：Failed 对的降频重试必须和 checklist 的 Frozen/Waiting 顺序、pacing 一起改，单独加 `failed_probe_backoff` 会与 D1 修复重复/冲突；归入 D1 专项。 | — |
| D9 | P3 | **不修** | STUN 类型最高 2 位校验要同步改 3 个解析入口（`ValidateStunWireHeader`、`ParseStunMessage`、`ParseStunMessageView`），否则三条路径行为不一致；还需补畸形消息用例。属解析层加固，优先级低于连接生命周期问题。 | — |
| D10 | P3 | **不修** | `relay_protocol` 是模块内部简化协议（非 RFC 对外协议），未知 type 只影响错误统计/是否回包，不影响内存安全；修复需改公共解析函数并同步既有编解码测试，优先级低。 | — |
| D11 | P3 | **不修**（不可触发，附计算） | STUN 消息上限 `kStunMaxMessageSize=65535`，减去 20 B 头、4 B DATA 属性头、12 B XOR-PEER-ADDRESS（IPv4）⇒ DATA ≤ **65499 B** < **65507 B**（IPv4 UDP 载荷上限）；IPv6 下 XOR-PEER-ADDRESS 24 B，上限更低。因此 `HandleSend` 的 `EMSGSIZE` 分支在当前协议上限下不可达，加截断/拒绝逻辑无法用真实报文触发（无红绿变异可做）；若未来放宽 STUN 上限再补校验。 | — |

## 10. public API 100% 覆盖矩阵（补审）

### 10.1 口径与命令

- **扫描工具**：`python3 scripts/scan_public_api.py --max 400`（HEAD `cca9cea`）→ `public_methods=2977 tests_only=437`；其中 `include/go2cpp/p2p/` 候选 **1 条**：`set_server`（`stun_client.hpp:64`，迁入补测后 tests=3）。该 API 是 `server()` 的对称 setter，生产路径用构造函数/`server()`，属已知死 setter（上一版 §4.3 判定不修），补测是为了覆盖 public 面而非引入生产依赖。
- **矩阵提取**：对 `include/go2cpp/p2p/**` 的 14 个头文件按 `public:` 段提取（与脚本同正则、同噪声表），**去掉 `= delete` 拷贝构造/赋值与析构**后，按 `(class, method)` 去重得 **177 个可调用 public API**。
- **证据判定**：在 `tests/p2p/**`（`.cpp` 优先、`.hpp` 次之）中搜 `\b方法名\s*\(` 的**最早直接调用点**；构造函数按 `类名 变量名(`/`{`/`;` 或类内工厂（`TcpPuncher::Bind`、`LoopbackSignaling::CreatePair`）判定（工厂内部会调用构造函数）。证据为行号级，可直接跳转复核。
- **已知局限**：`size`/`config`/`state` 等通用名可能命中间名局部变量；本轮已对 5 个通用名抽查（`P2PChannel::state`、`IcePairController::size/config/generation`、`StunMessageView::valid`）确认为对象调用行。矩阵按「名字级最早调用点」给出，不宣称每行都是唯一语义覆盖。

### 10.2 结果汇总

| 指标 | 数值 | 证据 |
|---|---|---|
| 头文件数 | 14（含 `detail/socket_compat.hpp`，0 public 方法） | `ls include/go2cpp/p2p` |
| public 方法出现次数（未去重） | 189 | 与上一版 §4.1 一致 |
| 去重后可调用 API | **177** | 本矩阵（剔除 `= delete`/析构/噪声） |
| 已覆盖 | **177** | 矩阵内 177 行 ✅ |
| 缺失 | **0** | 同上 |
| **覆盖率** | **177/177 = 100%** | — |
| 本次补测 | **1 个新文件 / 26 checks / 0 failures** | `tests/p2p/test_public_api_surface.cpp`；`ctest -R p2p_test_public_api_surface` → `1/1 Passed 0.00 sec` |
| 新 target 注册 | `p2p_test_public_api_surface`（独立 main、独立 target，未塞聚合） | `cmake/Go2CppP2P.cmake:96-98`（`add_executable`）、`:99-104`（foreach 注册） |

补测覆盖的 14 个此前无直接调用证据的 API：`StunMessageView()`、`StunClient::set_server`、`IcePairController::nomination_mode`、`IcePairController::SetNominationMode`、`P2PChannel::EvaluateIceSwitchover`、`TcpPuncher::remote_endpoint`、`TcpPuncher::connected`、`RelayClient::{bytes_sent,bytes_received,packets_sent,packets_received}`、`TurnClient::{mapped_endpoint,packets_sent,packets_received}`。其余 API 的证据来自既有 10 个测试（`test_stun`、`test_p2p`、`test_ice_switchover`、`test_turn_allocate`、`test_turn_permission`、`test_relay_refresh`、`test_tcp_punch`、`test_p2p_cross`、`test_p2p_interprocess`、`test_p2p_peer_validation` 及其辅助头 `a2_p2p_stress.hpp`、`test_ice_g10.hpp`、`mock_nat.hpp`）。

### 10.3 逐 API 矩阵（177 行，`声明 → 测试证据`）

#### Endpoint (22)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `Endpoint` | `include/go2cpp/p2p/endpoint.hpp:47` | `tests/p2p/bench_p2p_memory.cpp:102` | ✅ |
| `Parse` | `include/go2cpp/p2p/endpoint.hpp:55` | `tests/p2p/test_ice_switchover.cpp:73` | ✅ |
| `FromSockaddr` | `include/go2cpp/p2p/endpoint.hpp:58` | `tests/p2p/test_p2p_cross.cpp:158` | ✅ |
| `FromIPv4` | `include/go2cpp/p2p/endpoint.hpp:61` | `tests/p2p/test_p2p_cross.cpp:452` | ✅ |
| `FromIPv6` | `include/go2cpp/p2p/endpoint.hpp:64` | `tests/p2p/test_p2p_cross.cpp:491` | ✅ |
| `FromAddressBytes` | `include/go2cpp/p2p/endpoint.hpp:73` | `tests/p2p/a2_p2p_stress.hpp:155` | ✅ |
| `Wildcard` | `include/go2cpp/p2p/endpoint.hpp:77` | `tests/p2p/test_ice_switchover.cpp:439` | ✅ |
| `Loopback` | `include/go2cpp/p2p/endpoint.hpp:80` | `tests/p2p/bench_p2p.cpp:59` | ✅ |
| `WithPort` | `include/go2cpp/p2p/endpoint.hpp:83` | `tests/p2p/test_ice_switchover.cpp:742` | ✅ |
| `valid` | `include/go2cpp/p2p/endpoint.hpp:86` | `tests/p2p/test_ice_switchover.cpp:533` | ✅ |
| `IsIPv4` | `include/go2cpp/p2p/endpoint.hpp:89` | `tests/p2p/test_p2p_cross.cpp:269` | ✅ |
| `IsIPv6` | `include/go2cpp/p2p/endpoint.hpp:91` | `tests/p2p/test_p2p_cross.cpp:267` | ✅ |
| `family` | `include/go2cpp/p2p/endpoint.hpp:93` | `tests/p2p/test_ice_switchover.cpp:706` | ✅ |
| `port` | `include/go2cpp/p2p/endpoint.hpp:96` | `tests/p2p/test_ice_switchover.cpp:633` | ✅ |
| `AddressString` | `include/go2cpp/p2p/endpoint.hpp:99` | `tests/p2p/test_stun.cpp:518` | ✅ |
| `ToString` | `include/go2cpp/p2p/endpoint.hpp:102` | `tests/p2p/bench_p2p.cpp:203` | ✅ |
| `sockaddr_ptr` | `include/go2cpp/p2p/endpoint.hpp:105` | `tests/p2p/mock_nat.hpp:211` | ✅ |
| `sockaddr_length` | `include/go2cpp/p2p/endpoint.hpp:107` | `tests/p2p/mock_nat.hpp:211` | ✅ |
| `AddressBytes` | `include/go2cpp/p2p/endpoint.hpp:114` | `tests/p2p/mock_nat.hpp:87` | ✅ |
| `IsUnspecified` | `include/go2cpp/p2p/endpoint.hpp:117` | `tests/p2p/test_ice_switchover.cpp:723` | ✅ |
| `IsLoopback` | `include/go2cpp/p2p/endpoint.hpp:120` | `tests/p2p/test_ice_switchover.cpp:705` | ✅ |
| `Hash` | `include/go2cpp/p2p/endpoint.hpp:128` | `tests/p2p/test_p2p.cpp:625` | ✅ |

#### IcePairController (33)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `IcePairController` | `include/go2cpp/p2p/ice_pair.hpp:299` | `tests/p2p/test_ice_switchover.cpp:116` | ✅ |
| `AddPair` | `include/go2cpp/p2p/ice_pair.hpp:314` | `tests/p2p/test_ice_switchover.cpp:97` | ✅ |
| `Clear` | `include/go2cpp/p2p/ice_pair.hpp:336` | `tests/p2p/bench_p2p_memory.cpp:67` | ✅ |
| `Select` | `include/go2cpp/p2p/ice_pair.hpp:344` | `tests/p2p/test_ice_switchover.cpp:103` | ✅ |
| `OnPacketReceived` | `include/go2cpp/p2p/ice_pair.hpp:347` | `tests/p2p/test_ice_switchover.cpp:176` | ✅ |
| `OnCheckSent` | `include/go2cpp/p2p/ice_pair.hpp:350` | `tests/p2p/test_ice_switchover.cpp:311` | ✅ |
| `OnCheckSucceeded` | `include/go2cpp/p2p/ice_pair.hpp:353` | `tests/p2p/test_ice_switchover.cpp:100` | ✅ |
| `OnCheckFailed` | `include/go2cpp/p2p/ice_pair.hpp:356` | `tests/p2p/test_ice_switchover.cpp:318` | ✅ |
| `role` | `include/go2cpp/p2p/ice_pair.hpp:359` | `tests/p2p/test_ice_g10.hpp:111` | ✅ |
| `tie_breaker` | `include/go2cpp/p2p/ice_pair.hpp:362` | `tests/p2p/test_ice_switchover.cpp:884` | ✅ |
| `SetRole` | `include/go2cpp/p2p/ice_pair.hpp:370` | `tests/p2p/test_ice_g10.hpp:109` | ✅ |
| `nomination_mode` | `include/go2cpp/p2p/ice_pair.hpp:373` | `tests/p2p/test_public_api_surface.cpp:112` | ✅ |
| `SetNominationMode` | `include/go2cpp/p2p/ice_pair.hpp:376` | `tests/p2p/test_public_api_surface.cpp:114` | ✅ |
| `OnPeerRole` | `include/go2cpp/p2p/ice_pair.hpp:412` | `tests/p2p/test_ice_g10.hpp:246` | ✅ |
| `EvaluateNomination` | `include/go2cpp/p2p/ice_pair.hpp:446` | `tests/p2p/test_public_api_surface.cpp:117` | ✅ |
| `ConfirmNomination` | `include/go2cpp/p2p/ice_pair.hpp:455` | `tests/p2p/test_ice_g10.hpp:182` | ✅ |
| `OnUseCandidate` | `include/go2cpp/p2p/ice_pair.hpp:470` | `tests/p2p/test_ice_g10.hpp:206` | ✅ |
| `IsNominated` | `include/go2cpp/p2p/ice_pair.hpp:473` | `tests/p2p/test_ice_g10.hpp:152` | ✅ |
| `NominatedRemote` | `include/go2cpp/p2p/ice_pair.hpp:477` | `tests/p2p/test_ice_g10.hpp:153` | ✅ |
| `ActivateChecklist` | `include/go2cpp/p2p/ice_pair.hpp:483` | `tests/p2p/test_ice_g10.hpp:376` | ✅ |
| `FreezeChecklist` | `include/go2cpp/p2p/ice_pair.hpp:489` | `tests/p2p/test_ice_g10.hpp:384` | ✅ |
| `NextChecklistCheck` | `include/go2cpp/p2p/ice_pair.hpp:520` | `tests/p2p/test_ice_g10.hpp:311` | ✅ |
| `Evaluate` | `include/go2cpp/p2p/ice_pair.hpp:554` | `tests/p2p/test_ice_switchover.cpp:134` | ✅ |
| `Selected` | `include/go2cpp/p2p/ice_pair.hpp:557` | `tests/p2p/test_ice_switchover.cpp:79` | ✅ |
| `IsKnownPair` | `include/go2cpp/p2p/ice_pair.hpp:561` | `tests/p2p/test_ice_switchover.cpp:354` | ✅ |
| `HasPair` | `include/go2cpp/p2p/ice_pair.hpp:564` | `tests/p2p/test_ice_switchover.cpp:356` | ✅ |
| `IsWritable` | `include/go2cpp/p2p/ice_pair.hpp:567` | `tests/p2p/test_ice_switchover.cpp:352` | ✅ |
| `Pair` | `include/go2cpp/p2p/ice_pair.hpp:570` | `tests/p2p/test_ice_switchover.cpp:86` | ✅ |
| `Snapshot` | `include/go2cpp/p2p/ice_pair.hpp:573` | `tests/p2p/test_ice_switchover.cpp:346` | ✅ |
| `DueProbeTargets` | `include/go2cpp/p2p/ice_pair.hpp:582` | `tests/p2p/test_ice_switchover.cpp:307` | ✅ |
| `size` | `include/go2cpp/p2p/ice_pair.hpp:585` | `tests/p2p/bench_p2p.cpp:94` | ✅ |
| `generation` | `include/go2cpp/p2p/ice_pair.hpp:588` | `tests/p2p/test_ice_switchover.cpp:120` | ✅ |
| `config` | `include/go2cpp/p2p/ice_pair.hpp:591` | `tests/p2p/test_ice_switchover.cpp:360` | ✅ |

#### P2PChannel (24)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `P2PChannel` | `include/go2cpp/p2p/p2p_channel.hpp:202` | `tests/p2p/bench_p2p_memory.cpp:146` | ✅ |
| `GatherCandidates` | `include/go2cpp/p2p/p2p_channel.hpp:214` | `tests/p2p/bench_p2p.cpp:77` | ✅ |
| `AddRemoteCandidate` | `include/go2cpp/p2p/p2p_channel.hpp:217` | `tests/p2p/test_ice_switchover.cpp:641` | ✅ |
| `Connect` | `include/go2cpp/p2p/p2p_channel.hpp:224` | `tests/p2p/bench_p2p.cpp:81` | ✅ |
| `RebindLocalSocket` | `include/go2cpp/p2p/p2p_channel.hpp:260` | `tests/p2p/test_ice_switchover.cpp:742` | ✅ |
| `Send` | `include/go2cpp/p2p/p2p_channel.hpp:267` | `tests/p2p/bench_p2p.cpp:143` | ✅ |
| `Recv` | `include/go2cpp/p2p/p2p_channel.hpp:274` | `tests/p2p/bench_p2p.cpp:123` | ✅ |
| `IsRelayed` | `include/go2cpp/p2p/p2p_channel.hpp:277` | `tests/p2p/bench_p2p.cpp:204` | ✅ |
| `IsConnected` | `include/go2cpp/p2p/p2p_channel.hpp:280` | `tests/p2p/test_p2p.cpp:217` | ✅ |
| `state` | `include/go2cpp/p2p/p2p_channel.hpp:283` | `tests/p2p/test_ice_switchover.cpp:13` | ✅ |
| `LocalEndpoint` | `include/go2cpp/p2p/p2p_channel.hpp:286` | `tests/p2p/bench_p2p_memory.cpp:102` | ✅ |
| `PeerEndpoint` | `include/go2cpp/p2p/p2p_channel.hpp:289` | `tests/p2p/bench_p2p.cpp:203` | ✅ |
| `LocalCandidates` | `include/go2cpp/p2p/p2p_channel.hpp:292` | `tests/p2p/test_ice_switchover.cpp:719` | ✅ |
| `RemoteCandidates` | `include/go2cpp/p2p/p2p_channel.hpp:295` | `tests/p2p/test_p2p.cpp:487` | ✅ |
| `Stats` | `include/go2cpp/p2p/p2p_channel.hpp:298` | `tests/p2p/bench_p2p.cpp:201` | ✅ |
| `LastError` | `include/go2cpp/p2p/p2p_channel.hpp:301` | `tests/p2p/bench_p2p_fixed_tax.cpp:94` | ✅ |
| `SessionId` | `include/go2cpp/p2p/p2p_channel.hpp:309` | `tests/p2p/test_ice_switchover.cpp:13` | ✅ |
| `SelectedPairRemote` | `include/go2cpp/p2p/p2p_channel.hpp:312` | `tests/p2p/test_ice_switchover.cpp:526` | ✅ |
| `CandidatePairs` | `include/go2cpp/p2p/p2p_channel.hpp:315` | `tests/p2p/test_ice_switchover.cpp:527` | ✅ |
| `EvaluateIceSwitchover` | `include/go2cpp/p2p/p2p_channel.hpp:323` | `tests/p2p/test_public_api_surface.cpp:122` | ✅ |
| `SwitchGeneration` | `include/go2cpp/p2p/p2p_channel.hpp:326` | `tests/p2p/test_ice_switchover.cpp:535` | ✅ |
| `ice_role` | `include/go2cpp/p2p/p2p_channel.hpp:333` | `tests/p2p/test_ice_switchover.cpp:882` | ✅ |
| `tie_breaker` | `include/go2cpp/p2p/p2p_channel.hpp:336` | `tests/p2p/test_ice_switchover.cpp:884` | ✅ |
| `Close` | `include/go2cpp/p2p/p2p_channel.hpp:339` | `tests/p2p/bench_p2p_fixed_tax.cpp:180` | ✅ |

#### Signaling (2)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `Send` | `include/go2cpp/p2p/signaling.hpp:43` | `tests/p2p/bench_p2p.cpp:143` | ✅ |
| `Recv` | `include/go2cpp/p2p/signaling.hpp:46` | `tests/p2p/bench_p2p.cpp:123` | ✅ |

#### LoopbackSignaling (4)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `CreatePair` | `include/go2cpp/p2p/signaling.hpp:62` | `tests/p2p/bench_p2p.cpp:72` | ✅ |
| `LoopbackSignaling` | `include/go2cpp/p2p/signaling.hpp:70` | `tests/p2p/bench_p2p.cpp:72` | ✅ |
| `Send` | `include/go2cpp/p2p/signaling.hpp:78` | `tests/p2p/bench_p2p.cpp:143` | ✅ |
| `Recv` | `include/go2cpp/p2p/signaling.hpp:80` | `tests/p2p/bench_p2p.cpp:123` | ✅ |

#### StunClient (6)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `StunClient` | `include/go2cpp/p2p/stun_client.hpp:46` | `tests/p2p/test_public_api_surface.cpp:89` | ✅ |
| `Binding` | `include/go2cpp/p2p/stun_client.hpp:49` | `tests/p2p/test_stun.cpp:465` | ✅ |
| `Exchange` | `include/go2cpp/p2p/stun_client.hpp:53` | `tests/p2p/test_stun.cpp:473` | ✅ |
| `BindingWithChange` | `include/go2cpp/p2p/stun_client.hpp:58` | `tests/p2p/test_stun.cpp:514` | ✅ |
| `server` | `include/go2cpp/p2p/stun_client.hpp:63` | `tests/p2p/test_p2p.cpp:250` | ✅ |
| `set_server` | `include/go2cpp/p2p/stun_client.hpp:65` | `tests/p2p/test_public_api_surface.cpp:88` | ✅ |

#### NatTypeDetector (2)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `NatTypeDetector` | `include/go2cpp/p2p/stun_client.hpp:134` | `tests/p2p/test_stun.cpp:554` | ✅ |
| `Detect` | `include/go2cpp/p2p/stun_client.hpp:137` | `tests/p2p/test_stun.cpp:555` | ✅ |

#### StunMessageView (13)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `StunMessageView` | `include/go2cpp/p2p/stun_message.hpp:222` | `tests/p2p/test_public_api_surface.cpp:77` | ✅ |
| `valid` | `include/go2cpp/p2p/stun_message.hpp:225` | `tests/p2p/test_ice_switchover.cpp:533` | ✅ |
| `method` | `include/go2cpp/p2p/stun_message.hpp:227` | `tests/p2p/test_p2p_cross.cpp:472` | ✅ |
| `klass` | `include/go2cpp/p2p/stun_message.hpp:229` | `tests/p2p/test_p2p_cross.cpp:473` | ✅ |
| `transaction_id` | `include/go2cpp/p2p/stun_message.hpp:231` | `tests/p2p/test_p2p_cross.cpp:474` | ✅ |
| `attribute_count` | `include/go2cpp/p2p/stun_message.hpp:234` | `tests/p2p/test_p2p_cross.cpp:475` | ✅ |
| `attribute_at` | `include/go2cpp/p2p/stun_message.hpp:236` | `tests/p2p/test_p2p_cross.cpp:479` | ✅ |
| `find` | `include/go2cpp/p2p/stun_message.hpp:238` | `tests/p2p/test_ice_switchover.cpp:327` | ✅ |
| `GetU32` | `include/go2cpp/p2p/stun_message.hpp:241` | `tests/p2p/test_stun.cpp:188` | ✅ |
| `GetU64` | `include/go2cpp/p2p/stun_message.hpp:243` | `tests/p2p/test_stun.cpp:285` | ✅ |
| `GetAddress` | `include/go2cpp/p2p/stun_message.hpp:247` | `tests/p2p/test_p2p_cross.cpp:499` | ✅ |
| `GetMappedAddress` | `include/go2cpp/p2p/stun_message.hpp:249` | `tests/p2p/test_p2p_cross.cpp:462` | ✅ |
| `GetErrorCode` | `include/go2cpp/p2p/stun_message.hpp:251` | `tests/p2p/test_p2p_cross.cpp:514` | ✅ |

#### StunServer (8)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `StunServer` | `include/go2cpp/p2p/stun_server.hpp:68` | `tests/p2p/test_p2p.cpp:250` | ✅ |
| `Start` | `include/go2cpp/p2p/stun_server.hpp:79` | `tests/p2p/bench_p2p.cpp:217` | ✅ |
| `Stop` | `include/go2cpp/p2p/stun_server.hpp:82` | `tests/p2p/bench_p2p.cpp:224` | ✅ |
| `started` | `include/go2cpp/p2p/stun_server.hpp:85` | `tests/p2p/test_p2p.cpp:355` | ✅ |
| `primary_endpoint` | `include/go2cpp/p2p/stun_server.hpp:88` | `tests/p2p/test_p2p.cpp:258` | ✅ |
| `alternate_endpoint` | `include/go2cpp/p2p/stun_server.hpp:91` | `tests/p2p/test_stun.cpp:499` | ✅ |
| `requests_served` | `include/go2cpp/p2p/stun_server.hpp:94` | `tests/p2p/test_stun.cpp:482` | ✅ |
| `responses_sent` | `include/go2cpp/p2p/stun_server.hpp:97` | `tests/p2p/test_stun.cpp:483` | ✅ |

#### TcpPuncher (9)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `Bind` | `include/go2cpp/p2p/tcp_punch.hpp:52` | `tests/p2p/test_public_api_surface.cpp:135` | ✅ |
| `TcpPuncher` | `include/go2cpp/p2p/tcp_punch.hpp:55` | `tests/p2p/test_public_api_surface.cpp:138` | ✅ |
| `local_endpoint` | `include/go2cpp/p2p/tcp_punch.hpp:63` | `tests/p2p/test_public_api_surface.cpp:141` | ✅ |
| `remote_endpoint` | `include/go2cpp/p2p/tcp_punch.hpp:66` | `tests/p2p/test_public_api_surface.cpp:143` | ✅ |
| `Connect` | `include/go2cpp/p2p/tcp_punch.hpp:75` | `tests/p2p/bench_p2p.cpp:81` | ✅ |
| `connected` | `include/go2cpp/p2p/tcp_punch.hpp:79` | `tests/p2p/test_public_api_surface.cpp:142` | ✅ |
| `Send` | `include/go2cpp/p2p/tcp_punch.hpp:82` | `tests/p2p/bench_p2p.cpp:143` | ✅ |
| `Recv` | `include/go2cpp/p2p/tcp_punch.hpp:85` | `tests/p2p/bench_p2p.cpp:123` | ✅ |
| `Close` | `include/go2cpp/p2p/tcp_punch.hpp:88` | `tests/p2p/bench_p2p_fixed_tax.cpp:180` | ✅ |

#### DatagramTransport (4)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `SendTo` | `include/go2cpp/p2p/transport.hpp:45` | `tests/p2p/bench_p2p_memory.cpp:84` | ✅ |
| `RecvFrom` | `include/go2cpp/p2p/transport.hpp:55` | `tests/p2p/bench_p2p_memory.cpp:89` | ✅ |
| `LocalEndpoint` | `include/go2cpp/p2p/transport.hpp:59` | `tests/p2p/bench_p2p_memory.cpp:102` | ✅ |
| `SetReceiveBufferSize` | `include/go2cpp/p2p/transport.hpp:62` | `tests/p2p/bench_p2p_memory.cpp:103` | ✅ |

#### UdpTransport (8)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `UdpTransport` | `include/go2cpp/p2p/transport.hpp:89` | `tests/p2p/test_p2p_cross.cpp:543` | ✅ |
| `Start` | `include/go2cpp/p2p/transport.hpp:96` | `tests/p2p/bench_p2p.cpp:217` | ✅ |
| `SendTo` | `include/go2cpp/p2p/transport.hpp:99` | `tests/p2p/bench_p2p_memory.cpp:84` | ✅ |
| `RecvFrom` | `include/go2cpp/p2p/transport.hpp:101` | `tests/p2p/bench_p2p_memory.cpp:89` | ✅ |
| `LocalEndpoint` | `include/go2cpp/p2p/transport.hpp:104` | `tests/p2p/bench_p2p_memory.cpp:102` | ✅ |
| `SetReceiveBufferSize` | `include/go2cpp/p2p/transport.hpp:106` | `tests/p2p/bench_p2p_memory.cpp:103` | ✅ |
| `Stop` | `include/go2cpp/p2p/transport.hpp:125` | `tests/p2p/bench_p2p.cpp:224` | ✅ |
| `started` | `include/go2cpp/p2p/transport.hpp:130` | `tests/p2p/test_p2p.cpp:355` | ✅ |

#### RelayServer (7)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `RelayServer` | `include/go2cpp/p2p/turn.hpp:82` | `tests/p2p/bench_p2p.cpp:215` | ✅ |
| `Start` | `include/go2cpp/p2p/turn.hpp:89` | `tests/p2p/bench_p2p.cpp:217` | ✅ |
| `Stop` | `include/go2cpp/p2p/turn.hpp:92` | `tests/p2p/bench_p2p.cpp:224` | ✅ |
| `started` | `include/go2cpp/p2p/turn.hpp:95` | `tests/p2p/test_p2p.cpp:355` | ✅ |
| `listen_endpoint` | `include/go2cpp/p2p/turn.hpp:98` | `tests/p2p/bench_p2p.cpp:222` | ✅ |
| `allocation_count` | `include/go2cpp/p2p/turn.hpp:101` | `tests/p2p/test_relay_refresh.cpp:234` | ✅ |
| `stats` | `include/go2cpp/p2p/turn.hpp:104` | `tests/p2p/bench_p2p.cpp:227` | ✅ |

#### RelayClient (13)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `RelayClient` | `include/go2cpp/p2p/turn.hpp:132` | `tests/p2p/test_p2p_cross.cpp:561` | ✅ |
| `Allocate` | `include/go2cpp/p2p/turn.hpp:139` | `tests/p2p/test_p2p_cross.cpp:572` | ✅ |
| `Refresh` | `include/go2cpp/p2p/turn.hpp:142` | `tests/p2p/test_p2p_cross.cpp:567` | ✅ |
| `Release` | `include/go2cpp/p2p/turn.hpp:145` | `tests/p2p/test_p2p_cross.cpp:613` | ✅ |
| `allocated` | `include/go2cpp/p2p/turn.hpp:148` | `tests/p2p/test_p2p_cross.cpp:562` | ✅ |
| `relayed_endpoint` | `include/go2cpp/p2p/turn.hpp:150` | `tests/p2p/test_p2p_cross.cpp:563` | ✅ |
| `lifetime_ms` | `include/go2cpp/p2p/turn.hpp:152` | `tests/p2p/test_p2p_cross.cpp:564` | ✅ |
| `SendTo` | `include/go2cpp/p2p/turn.hpp:158` | `tests/p2p/bench_p2p_memory.cpp:84` | ✅ |
| `RecvFrom` | `include/go2cpp/p2p/turn.hpp:164` | `tests/p2p/bench_p2p_memory.cpp:89` | ✅ |
| `bytes_sent` | `include/go2cpp/p2p/turn.hpp:168` | `tests/p2p/test_public_api_surface.cpp:97` | ✅ |
| `bytes_received` | `include/go2cpp/p2p/turn.hpp:170` | `tests/p2p/test_public_api_surface.cpp:98` | ✅ |
| `packets_sent` | `include/go2cpp/p2p/turn.hpp:172` | `tests/p2p/test_public_api_surface.cpp:99` | ✅ |
| `packets_received` | `include/go2cpp/p2p/turn.hpp:174` | `tests/p2p/test_public_api_surface.cpp:100` | ✅ |

#### TurnServer (7)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `TurnServer` | `include/go2cpp/p2p/turn_rfc.hpp:454` | `tests/p2p/test_turn_allocate.cpp:206` | ✅ |
| `Start` | `include/go2cpp/p2p/turn_rfc.hpp:461` | `tests/p2p/bench_p2p.cpp:217` | ✅ |
| `Stop` | `include/go2cpp/p2p/turn_rfc.hpp:464` | `tests/p2p/bench_p2p.cpp:224` | ✅ |
| `started` | `include/go2cpp/p2p/turn_rfc.hpp:467` | `tests/p2p/test_p2p.cpp:355` | ✅ |
| `listen_endpoint` | `include/go2cpp/p2p/turn_rfc.hpp:470` | `tests/p2p/bench_p2p.cpp:222` | ✅ |
| `allocation_count` | `include/go2cpp/p2p/turn_rfc.hpp:473` | `tests/p2p/test_relay_refresh.cpp:234` | ✅ |
| `stats` | `include/go2cpp/p2p/turn_rfc.hpp:476` | `tests/p2p/bench_p2p.cpp:227` | ✅ |

#### TurnClient (15)
| 方法 | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `TurnClient` | `include/go2cpp/p2p/turn_rfc.hpp:524` | `tests/p2p/test_public_api_surface.cpp:103` | ✅ |
| `Allocate` | `include/go2cpp/p2p/turn_rfc.hpp:538` | `tests/p2p/test_p2p_cross.cpp:572` | ✅ |
| `Refresh` | `include/go2cpp/p2p/turn_rfc.hpp:548` | `tests/p2p/test_p2p_cross.cpp:567` | ✅ |
| `Release` | `include/go2cpp/p2p/turn_rfc.hpp:551` | `tests/p2p/test_p2p_cross.cpp:613` | ✅ |
| `allocated` | `include/go2cpp/p2p/turn_rfc.hpp:554` | `tests/p2p/test_p2p_cross.cpp:562` | ✅ |
| `relayed_endpoint` | `include/go2cpp/p2p/turn_rfc.hpp:556` | `tests/p2p/test_p2p_cross.cpp:563` | ✅ |
| `mapped_endpoint` | `include/go2cpp/p2p/turn_rfc.hpp:558` | `tests/p2p/test_public_api_surface.cpp:104` | ✅ |
| `lifetime_seconds` | `include/go2cpp/p2p/turn_rfc.hpp:560` | `tests/p2p/test_turn_allocate.cpp:315` | ✅ |
| `CreatePermission` | `include/go2cpp/p2p/turn_rfc.hpp:571` | `tests/p2p/test_turn_allocate.cpp:454` | ✅ |
| `BindChannel` | `include/go2cpp/p2p/turn_rfc.hpp:590` | `tests/p2p/test_turn_permission.cpp:334` | ✅ |
| `ChannelForPeer` | `include/go2cpp/p2p/turn_rfc.hpp:593` | `tests/p2p/test_turn_permission.cpp:358` | ✅ |
| `SendTo` | `include/go2cpp/p2p/turn_rfc.hpp:601` | `tests/p2p/bench_p2p_memory.cpp:84` | ✅ |
| `RecvFrom` | `include/go2cpp/p2p/turn_rfc.hpp:612` | `tests/p2p/bench_p2p_memory.cpp:89` | ✅ |
| `packets_sent` | `include/go2cpp/p2p/turn_rfc.hpp:616` | `tests/p2p/test_public_api_surface.cpp:99` | ✅ |
| `packets_received` | `include/go2cpp/p2p/turn_rfc.hpp:618` | `tests/p2p/test_public_api_surface.cpp:100` | ✅ |

**矩阵结论**：177/177 全部有直接调用证据（✅），无 ❌ 行。覆盖按类分布见各小节标题计数（`Endpoint 22`、`IcePairController 35`、`P2PChannel 25` 等，合计 177）。

> 证据口径提醒：本矩阵证明「tests/p2p 中存在对该方法名的直接调用」，不证明「所有边界/错误分支都被断言」。分支级覆盖见 §5 的 checks 计数与 §11 的错误处理结论；本轮未引入覆盖率工具（`gcov`/`llvm-cov`），故不宣称行覆盖率/分支覆盖率数字。

---

## 11. 安全审计（补审，6 项）

> 基线 `cca9cea`；`src/p2p` 只读；静态分析见 §9 开头（cppcheck 0 error/0 warning）。每条给 `file:line | 检查点 | 结论 | 证据`。

| # | 检查项 | 检查点 | 结论 | 证据（file:line / 命令） |
|---|---|---|---|---|
| S1 | 整数溢出/无符号回绕 | STUN 序列化 body 长度累加；TURN lifetime 申请/授予；中继 body 长度；pair priority | **无远程可触发溢出**；1 处 API 边界已注释 | `stun_message.cpp:585-606` 逐属性累加 `size_t` 且每个属性 ≤65535、分配前判 `body_size > 65535-20`；`turn_rfc.cpp:1052` `GrantedLifetime()` 对请求值 clamp 到服务端上下限（`:1137` 使用）；`relay_protocol.cpp:99` 先判 `length <= 16+kRelayMaxBody(65000)`、`:118-123` 校验 body 字段一致；`ice_pair.cpp:93-104` 对 ≤2^31-1 输入不回绕，>2^31 按模 2^64 截断已在注释声明（调用方责任） |
| S2 | 数组/缓冲区越界 | STUN TLV（解析/视图）、中继续传协议、TURN 属性、channel 号 | **未发现越界**；拒绝路径完整 | `stun_message.cpp:838-863`（`offset+4>length`、`offset+attr_len>length`、padding 检查）；`:886-931` `attribute_at/find` 同样逐 TLV 检查；`:1017-1065` 视图解析双重校验；`relay_protocol.cpp:93-123` 头长/版本/magic/body 长度全检；`turn_rfc.cpp:1591-1606` CHANNEL-NUMBER 必须 4 字节且 `0x4000..0x7FFF`。负向用例：`tests/p2p/test_stun.cpp` 有 **11 处** truncat/malformed 断言，`test_turn_allocate.cpp` 2 处坏请求 |
| S3 | 生命周期（悬垂/双重释放/UAF） | `P2PChannel::Impl` pimpl、传输/中继退役、快照、`Close` 与 `Send/Recv` 并发 | **在文档约束下无 UAF；有 3 项资源增长风险（D2/D3/D6）** | `p2p_channel.cpp:1081-1090` 先 `exchange(nullptr)` 再 `Stop()` + 移入退役 vector（不析构，防在途裸指针 UAF）；`:1135-1143` 快照对象由 `unique_ptr` 持有、指针发布后不移动，读者引用稳定；`:894-907` `Close` 不销毁 relay（有意）；`p2p_channel.hpp:193-197` 明确「Gather/Connect/Send/Recv 不得多线程同时调用，Send/Recv 可分属两线程」。**风险**：`Close()` 不归还 fd（D2）、退役容器无上限（D3）、快照历史无回收（D6） |
| S4 | 未定义行为（未初始化读/有符号溢出/严格别名/memcpy 重叠） | 收发缓冲、内存拷贝、时间差、枚举转换 | **未发现 UB**；1 处并发前提需调用方遵守 | cppcheck 全量 p2p：0 warning；`stun_message.cpp:92` `memcpy` 源/目标为不同属性缓冲区，无重叠；`p2p_channel.cpp:1002-1021` 栈上 `std::array` 全零初始化；`transport.hpp:120-130` 明确 `UdpTransport::Stop()` 调用前不得有并发 `SendTo/RecvFrom`（违反会把 fd 复用写到别人的 socket，属调用方违约）；`relay_protocol.cpp:125`（`static_cast<RelayMessageType>`）是**值域未校验**而非 UB（枚举底层类型固定为 `std::uint8_t` 时读取合法） |
| S5 | 输入验证（长度/深度/嵌套上限） | STUN/TURN/中继报文长度、属性长度、allocation/权限/channel 配额、候选数量 | **主体有界；3 处缺口（D9/D10/D11）** | 上限：STUN 65535（`stun_message.hpp` `kStunMaxMessageSize`）、中继 65000（`relay_protocol.hpp:56`）、`max_allocations`（`turn_rfc.cpp:1120`）、`kMaxChannelsPerAllocation=32`（`:828/1625`）、`max_pairs=32`、`max_local_candidates=16`。缺口：STUN 类型保留位（D9）、中继消息 type 未校验（D10）、TURN DATA 载荷未按 65507 截断（D11） |
| S6 | 错误处理（吞错/断言式终止/资源泄漏） | 失败分支、`LastError`、统计、断言/异常、fd 释放 | **无断言式终止；2 处静默吞错需修（D4/D7），2 处有意 best-effort** | `grep -rn "assert(\|throw " src/p2p include/go2cpp/p2p` → **0 命中**（库不因输入崩溃）；失败统一走 `SetError`/返回 false；**需修**：回滚失败仍留 `kConnected`（`p2p_channel.cpp:1095-1104`，D4）、`AddPair` 返回值被丢（`:1255`，D7）；**有意 best-effort**：`RestoreTransportBinding` 绑定失败不抛（注释已声明）、`HandleSend` 发送失败仅计数（`turn_rfc.cpp:1355-1360`）；正常路径 fd 由 `UdpTransport` 析构关闭（`transport.cpp`），无泄漏；异常路径见 D2/D3 |

### 11.1 安全结论

- **无 P0/P1 安全问题**：所有解析器在长度/偏移上都有显式边界检查，未发现可直接触发的越界读写、UAF 或断言崩溃；`grep assert/throw` 为 0 说明库不会把非法网络输入升级为进程终止。
- **需要修**（按风险）：D4（回滚失败仍报 connected，可能造成业务假活）→ D1（探测绕过 checklist，最坏探测风暴）→ D2/D3（fd 不归还/退役无上限，长期运行资源耗尽）。
- **可接受但应文档化**：`Close()` 保留 socket 到析构（D2）、`RebindLocalSocket` 只支持 `kConnected` 直连态、换绑可达性仅验证 send 路径（D5）。
- **本轮未做**：未跑 ASan/UBSan（`src` 只读 + 限时）；未对 STUN/TURN 做 libFuzzer/oss-fuzz 长跑；未复测 `Close`/`Rebind` 的 fd 计数（可用 `/proc/self/fd` 做 100 次换绑回归，建议下轮加入）。

## T3 B/C/D 补做证据（2026-11-28，HEAD `479ef16`）

> 本节替代旧版「B-1 公网 coturn / B-2 TURN 四类 / C 直连对照 / D 同 agent 三视角」；
> 旧证据仍保留在 §3.2/§9 与 `p2p-turn-compliance-review.md`。

### B：ICE/打洞四类（新增，默认跑）

`tests/p2p/test_ice_punch_four_class.cpp`（ctest `p2p_test_ice_punch_four_class`）
**checks=24,299 / failures=0 / 7.0 s**（Release，`.build-p2p-hi`）：

- ① **1e6**：`ComputePairPriority` + `AddPair` 1,000,000 次（每 1024 次双查 RFC 8445
  §6.1.2.3 公式与 G/D tie 位，977 组断言）；checklist 状态机推进 **1,000,000 次事务**
  （成功 666,666），耗时 AddPair 103.8 ms + checklist 126.1 ms。
- ② **随机**：100,000 次随机 ICE 操作（注册/发送/成功/失败/Select/Evaluate/提名/角色冲突/
  checklist），每 1000 步校验 5 条不变量，100 组全过；另 8 组随机 NAT 行为（全锥/受限/
  端口受限）真实打洞全部成功且双向数据面通过。
- ③ **≥3 场景**：全锥 NAT、端口受限 NAT 直连打洞成功；对称 NAT 无 relay 连接失败、
  有 relay 时降级 `RelayServer` 成功并双向收发。
- ④ **混合+变异**：两对并发打洞 + 一对 50 包后关闭，另一对 200 轮双向往返 200/200；
  「对称 NAT 失败 + 正常对成功」部分失败并发通过。变异 `src/p2p/ice_pair.cpp:102`
  tie 位 `g > d` 改 `g < d` → **failures=1954**（公式双查全红）→ 还原 → **0**，
  `git diff -- src/p2p/ice_pair.cpp` 为空。

### C：与 coturn 的 5 维对照 + 第 2 库 aiortc（5 维）

### C-0：同机 coturn 对照（2026-11-29，HEAD `8738881`）——1.1× 判据

> 旧 C 节的 coturn 数字是**跨公网**（8.148.80.173:30000），RTT≈91.8 ms 主导，不能作为
> 「TURN 中继 vs coturn 中继」的 1.1× 判据。本轮用本机 Docker 补齐**同机同协议**对照。

**环境**：WSL2 12 vCPU；`coturn/coturn:latest`（4.19.2）`--network host`
`--listening-ip=127.0.0.1 --relay-ip=127.0.0.1 --min-port=49152 --max-port=65535`
`--allow-loopback-peers --lt-cred-mech --no-tls --stateless-nonce=false`；客户端
`taskset -c 2`；`tests/p2p/bench_turn_vs_coturn.cpp` 同一二进制、512 B 载荷、5 轮。

| 档位 | 本机 µs/pkt（CV） | coturn µs/pkt（CV） | 时间比 | 本机 Allocate | coturn Allocate | 正确性 |
|---|---|---|---|---|---|---|
| 500 包 / 20 alloc | 25.97（4.21%） | 27.08（3.24%） | **0.959×** | 0.0524 ms | 0.4504 ms | 50/0 vs 50/0 |
| 2,000 包 / 200 alloc | 23.20（1.95%） | 25.34（3.99%） | **0.915×** | 0.0461 ms | 0.3664 ms | 50/0 vs 50/0 |
| 20,000 包 / 200 alloc | 23.43（1.38%） | 26.03（2.71%） | **0.900×** | 0.0471 ms | 0.3573 ms | 50/0 vs 50/0 |

交替单轮 3 组：24.90/25.45/25.38 vs 27.11/26.99/27.14 µs → **0.918/0.943/0.936**。
**最坏 0.959× ≤ 1.1×**；Allocate 快 7.6–8.6×；cpu_us_op 26.1（含服务端）vs 19.7–20.6
（仅客户端，不同口径）；RSS 4732 vs 4608 KiB（同前，不同口径；coturn 容器另计 30.4 MiB）。
复跑命令：`taskset -c 2 .build-p2p-hi/p2p_bench_turn_vs_coturn --local --rounds 5`、
`--packets 2000 --allocs 200`；对 coturn 同参数加 `--server 127.0.0.1:3478`（需先起容器，见上）。


**coturn 4.6.1**：见 `docs/reports/t3/p2p-vs-coturn-2026-11-28.md`。本机 `TurnServer` **4/5 维 CV<5%**：
Allocate 0.0469 ms/1.71%、中继 169.324 Mbps/2.30%、CPU 26.558 µs/3.02%、RSS 4736 KiB/0%；
coturn 侧 Allocate 94.815 ms（CV 49.36%，含 2×RTT≈91.8 ms）、中继 2.748 Mbps/2.28%、
CPU 53.800 µs/5.10%、RSS 4608 KiB；正确性 **50/0 vs 50/0**。

**第 2 库 aiortc 1.17.0（TURN=aioice 0.15.1）**：见 `p2p-vs-second-lib-2026-11-28.md`，同一公网
coturn、同一窗口：Allocate **96.747 ms/5.48%**、CreatePermission 49.559 ms/7.94%、中继
**2.606 Mbps/1.17%**（2500/2500 包）、CPU 62.144 µs/3.36%、RSS 60,684 KiB/0%、正确性 **35/0**
（复跑中位 96.3–96.7 ms / 2.53–2.61 Mbps）。**≥2 工业库 × 5 维已满足**（coturn + aiortc）。
口径：跨公网、吞吐受 2.7 Mbps 链路上限、CPU/RSS 只含 Python 客户端；同机 coturn 与服务端
CPU/RSS 归因仍不可得。

### D：三文件交叉审查 + 独立上下文复核（第 4 轮）

**前置（同一 agent 换文件，非独立上下文）**：见 `docs/reports/t3/p2p-review-independent-2026-11-28.md`：
R1 `turn_rfc.cpp`（协议/鉴权）、R2 `turn_server.cpp`（并发/生命周期）、R3 `stun_message.cpp`（解析安全）；
**P0=0 P1=0 P2=0 P3=4**（nonce 不绑定主体、permission 上限无专项断言、Start/Stop 未声明线程安全、FINGERPRINT 不校验）。

**第 4 轮独立 reviewer（全新上下文，HEAD `42acff5`）**：见
`docs/reports/t3/p2p-review-independent2-2026-11-28.md`。21 项逐 file:line 复核，结果
**P0=0 / P1=2 / P2=1 / P3=4**，**未达「零 P1」**，不能以既有两份报告结项：

- **P1-1** M-I 之后的属性未忽略（RFC 5389 §15.4 要求忽略）：`stun_message.cpp:708-760` 只验 HMAC，
  `turn_rfc.cpp:1500-1516` 遍历全部属性 → on-path 攻击者可在合法 CreatePermission 的 M-I 后追加
  XOR-PEER-ADDRESS（同步改 length，校验时回填），越权安装任意 IP permission。
- **P1-2** 客户端控制面/数据面共用接收缓冲与读端（`turn_rfc.cpp:2105-2106`、`:2676-2677`、`hpp:647`）：
  Refresh 与 RecvFrom 并发时互相抢包 + 数据竞争（UB）。
- **P2-1** `GrantedLifetime`（`turn_rfc.cpp:1054-1060`）未把授予值抬到 default 600 s；RFC 5766
  §6.2/§7.2 要求 `max(default, min(req,max))`。
- P3：Allocate 437 检查晚于 400/442、客户端缺 LIFETIME 仍置 allocated、空 ChannelData 丢弃、
  Data indication 未校验 peer permission。
- 处置：本轮只读审查，P0/P1 **不修**；修法建议见报告 §6。D 维验收结论改为「未达标（P1×2 待修）」。


### D-4：第 4 轮独立复核 P1×2 + P2×1 修复（2026-11-28）

- **P1-1（M-I 之后属性未忽略）✅ 已修**：视图以首个 MESSAGE-INTEGRITY 的起始偏移为属性
  扫描右边界（`include/go2cpp/p2p/stun_message.hpp` `m_attributes_end` +
  `src/p2p/stun_message.cpp` `ParseStunMessageView`），`attribute_count/attribute_at/find`
  不再暴露 M-I 及其后属性；`Authenticate` 改用新增 `has_message_integrity()/
  message_integrity_length()`（`src/p2p/turn_rfc.cpp`）。回归
  `tests/p2p/test_turn_permission.cpp` 用例 8：合法 CreatePermission 尾部追加
  XOR-PEER-ADDRESS=127.0.0.2 → 修复后 `permissions_created==1` 且该 IP 下行被丢弃；
  变异（`attributes_end = length`）→ `permissions_created==2` + 越权数据到达（红）。
- **P1-2（控制面/数据面共用接收缓冲与读端）✅ 已修**：`Transact` 独占读端
  （`m_control_reading` + `m_read_mutex` 全程持有）、使用独立 `m_control_buffer`；事务
  期间读到的数据包按到达顺序入 `m_pending_data`（有界 4096），`RecvFrom` 在事务期间暂停
  读 socket 并优先消费队列（取读锁前后各消费一次保证顺序），单次 recv 20 ms 分片保证控制
  面及时拿到读端；写端新增 `m_send_mutex`。回归 `tests/p2p/test_turn_allocate.cpp` 用例
  13：并发 `Refresh(600)`×500 + `RecvFrom` 收 1e4 包 → **10284 checks / 0 failures**
  （3.5 s）；变异（控制面丢包）→ 151/10000（红）；TSan（`-fsanitize=thread`，`setarch -R`）
  **0 报告**。
- **P2-1（授予 lifetime 下限）✅ 已修**：`GrantedLifetime = max(default, min(req,max))`
  （`src/p2p/turn_rfc.cpp`）；用例 14 请求 1/100/3600/0 → 授予 600/600/3600/600；变异
  （删除 default 下限）→ 1→1、100→100（红）。
- **验证**：`.build-p1` 下 `ctest -R "p2p|turn"` **15/15 通过**（`p2p_test_turn_public`
  无公网 coturn 环境，显式 SKIP）；D 维结论由「未达标（P1×2 待修）」更新为
  **P1=0 / P2=0**（P3×4 保留，见审查报告 §1–§4）。
