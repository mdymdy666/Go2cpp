# T3 模块审查：p2p（三阶段重做版）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本；开工已 `ls src/p2p include/go2cpp/p2p` 确认）
- **分支 / HEAD**：`feat/isolated` / `d23a921`
- **审查时间**：2026-11-17 19:00–19:20（Asia/Shanghai）
- **构建**：独立目录 `.build-t3-p2p`（`cmake -B .build-t3-p2p -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF`，configure 7.9s，P2P 相关 51 个构建步骤全部成功）；**未使用** `.build-p204`
- **只读范围**：`src/p2p/**`、`include/go2cpp/p2p/**` 未改动（`git status` 中无这两个目录）
- **写入范围**：本报告、`docs/modules/{p2p-nat-traversal,ice-switchover}.md`、`examples/p2p/`（新建 2 文件）
- **未 commit**（按要求）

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
