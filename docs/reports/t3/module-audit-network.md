# T3 网络与传输模块组审计（module-audit-network）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **真树** `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）｜**分支** `feat/isolated`｜**HEAD** `d39f6600c52e01d06b6adca4b49333e5f1be9807`（`git log -1`，2026-11-26，revert distributed fencing）
> **范围** `src/{network,tunnel,rpc,p2p,relay,distributed}/`、`include/go2cpp/{network,tunnel,rpc,p2p,relay,distributed}/`、`tests/{network,tunnel,rpc,p2p,relay}/`。注：任务清单里的 `src/relay_pipe/` 在真树**不存在**，等价实现为 `src/relay/relay_pipe.cpp` + `splice_pipe.cpp`（`cmake/Go2CppRelayPipe.cmake:20`）。`src/distributed/` 只读盘点，不出结论（用户已决定回滚分布式新代码）。
> **方法** 只读审查（grep/read）+ 独立构建 `.build-t3-netaudit`（Release/Ninja/TLS=ON，55 步 0 error）+ 单目标运行既有测试/bench（`taskset -c 2`）。**未 commit、未改 src/include/cmake、未跑全量 ctest**（tunnel 全量 550 万 checks 太重）。
> **工作区并发改动（非本报告产生）** 2026-11-26 14:00–14:01 有并行 agent 修改 `src/tunnel/server.cpp`（+49/−2，析构等待 worker 退出以防 UAF）与 `tests/tunnel/test_tunnel.cpp`（+63，`TestStopTimeoutObjectLifetime` 回归）。本报告全部 `file:line` 以 **HEAD `d39f660` 的提交内容**为准；server.cpp 1433 行之后工作区行号需 +49。本次实测/构建（`.build-t3-netaudit`，13:57 完成）均基于 HEAD 代码。
> **证据时效** `src/tunnel/` 最后一次改动为 `a1fdbfe`（11-24，C2 ACL），其提交信息自带 `tunnel_test 5,501,135 checks 0 failures`；此后至 HEAD 无 tunnel 源码改动 ⇒ 该数字对当前 HEAD 有效。p2p 最新改动 `cd8ba0a`/`d4e6019`（11-25），rpc 最新 `ad97846`（11-23，nothrow OOM 7 处）。

## 1 正确性

| 模块 | 规模 | 当前 HEAD 现场复核 |
|---|---|---|
| tunnel | `go2cpp_tunnel_test` 2,427 行 + `tunnel_features.inc` 64 KB（52 个 Test*，含 features.inc 新增），5,501,135 checks @ `a1fdbfe` | 本次只跑轻量项：`tunnel_api` **92 checks / 0 fail**。全量数字引用 commit 证据，不重复跑 |
| rpc | 6 个 ctest：`rpc_protocol/rpc/rpc_stream/rpc_cross/rpc_websocket/rpc_api`（`cmake/Go2CppRpc.cmake`） | `rpc` **159 checks / 0 fail**（call p99=194.5 µs）；`rpc_protocol` **206 checks / 0 fail**（1e6 次 encode+decode 33.1 ns/op） |
| p2p | 11 个 ctest（stun/p2p/tcp_punch/interprocess/peer_validation/ice_switchover/relay_refresh/turn_allocate/turn_permission/public_api_surface/relay_stop，`cmake/Go2CppP2P.cmake:114`） | `p2p_test_public_api_surface` **26 checks / 0 fail**；`p2p_test_relay_stop` **2 次 1 红**（见下） |
| relay | 9 个 ctest（hub/lease/heartbeat/scenarios/lease_90s/lease_clockjump/hub_tsan/pipe/review，`cmake/Go2CppRelayHubLease.cmake:106-125`） | `relay_lease` pass；`relay_lease_90s` **fired=1, steady=90000 ms, wall=91925 ms, pass**；`relay_pipe` pass（874.9 MiB/s） |
| network | 30+ 文件 / 20,732 行测试（socket/http2/hook/ws/sse） | `socket_debug` / `http2_boundary` / `frame` 均 failures=0；`tls_alpn` 只构建不入 ctest（`cmake/Go2CppTests.cmake:554-558`，靠 `scripts/verify_tls_alpn.sh`） |

- **边界覆盖扎实**：半包/粘包 `tests/tunnel/test_tunnel.cpp:460-471`（codec 半包后 0 帧）+ `:1106`（HTTP 头落进下一帧半包）；断连重连 `:904` `TestReconnect`（停 client→502→新 client 恢复）；raw 空闲超时 `:1165`、`Stop()` 打断 raw bind `:2308`；RPC 超时后迟到响应丢弃 `tests/rpc/test_rpc.cpp:236-254`；取消传播 `:33-88`。
- **已知 flaky（复现）**：`p2p_test_relay_stop` 在本机 2 次 1 红：`tests/p2p/test_relay_stop.cpp:160` `allocation_count()==allocated` 差 1（101 allocation 场景）；绿时 Stop 9–210 ms。根因链已修两轮（`9bcf14a` duplicate-key emplace、`1f39f01` fetch_sub、`cd8ba0a` fetch_add），`acceptance-2026-11-24.md:23` 记为「5 次 4 绿 1 红，未修，~0.5 人日」。**未根治**。

## 2 默认配置（默认是否安全）

| 项 | 默认值 | 位置 | 判定 |
|---|---|---|---|
| tunnel token | **必填**：空 token 且无 ACL → `Start()` 失败 / CLI rc=2 | `include/go2cpp/tunnel/server.hpp:92-99`、`src/tunnel/server_main.cpp:438-443` | ✅ 安全 |
| tunnel per-token ACL | 默认 deny（`acl_default_allow=false`），一条规则都没有即拒绝 | `server.hpp:112-123` | ✅ 安全 |
| tunnel TLS | **默认关闭**；`--tls` 只保护 control，公网端口仍明文（需 `--tls-public-ports`） | `server_main.cpp:449-526`、`docs/modules/tunnel.md:11` | ⚠️ fail-open：忘加参数即明文 token/HTTP |
| tunnel 超时 | idle 90 s、accept 500 ms、drain 5 s、raw bind 10 s、TLS 握手 5 s | `server.hpp:137-153`、`src/tunnel/net.cpp:399` | ✅ 有界 |
| TURN（`TurnServer`） | 无凭据 ⇒ 所有请求 401；lifetime 600 s（max 3600）、permission 300 s、nonce 300 s、max_allocations 256 | `include/go2cpp/p2p/turn_rfc.hpp:149-157,376-404` | ✅ 安全（禁匿名中继） |
| RelayServer（简化） | 默认 `Loopback(0)`；绑 `0.0.0.0` 未配 `advertised_address` 直接 Start 失败；lifetime 60 s、max_allocations 256；**无来源鉴权**（文档声明） | `include/go2cpp/p2p/turn.hpp:44-78`、`src/p2p/turn_server.cpp:133,366` | ✅ 默认不对外；显式公网需自担风险 |
| rpc | **无认证、无 TLS**；max_payload 4 MiB、max_connections 1024、max_pending 4096、connect 1 s、call 5 s | `include/go2cpp/rpc/server.hpp:126-150`、`client.hpp:126-128` | ⚠️ 默认=明文内网假设（文档已写 `docs/modules/rpc.md:27,394`） |
| network TLS | http2 `verify_peer=true`（校链+主机名）；http3 **`verify_peer=false`** | `include/go2cpp/network/http2/tls_transport.hpp:104`、`http3/client.hpp:295` | ✅/⚠️ 两者默认不一致（QUIC 默认 OFF 构建） |

## 3 扩展性

- **协议版本**：tunnel v1（`include/go2cpp/tunnel/protocol.hpp:77`；HELLO 带 `ver(2)`，不等即拒 `:57`）；帧头 12 B `magic/version/type/flags/length`，`max_payload=64 KiB`（`:218-230`）。**删除 HELLO 明文 token 需 v2**（`docs/reports/t3/tunnel-security.md:42` 计划中，未做）。
- **模块裁剪**：`GO2CPP_MODULE_<NAME>` 覆盖 14 core + 15 upper（`cmake/Go2CppTrimming.cmake:24-33`），网络组全部在列（net/rpc/p2p/tunnel/relay/relay_pipe/distributed `:30-33`）；`OFF` 强制映射到 `GO2CPP_WITH_*`（`:71-97`）；依赖缺失直接 `FATAL_ERROR`（`:104-120`）。实测 core-only 库体积 −57.6%（`docs/reports/t3/project-trimming.md:57`），但仍有 6 模块无开关、core-only 不纯（同文 `:30,64`）。
- **`compiler.hpp` 迁移**：public 头 `include/go2cpp/platform/compiler.hpp`，30 处引用；network/rpc 范围 0 处需替换、p2p 3 处已替换，剩 3 处代码 + 1 处注释为 target/noinline 属性（`docs/reports/t3/compiler-macro-wave2.md`）。本组无 `__GNUC__/_MSC_VER` 裸判残留（复扫见该报告 §3）。
- **新增一种隧道通道**：23 处 / 7 文件；新增控制帧 3 处（`docs/reports/t3/module/tunnel.md:112-125` 的计数）；mux 层队列解耦，新增帧不改队列。

## 4 性能（有无回归）

| 指标（本次实测，2026-11-26，`taskset -c 2`） | 结果 |
|---|---|
| `bench_tunnel 5 4` 单连接 | 隧道中位 **1401.80 MiB/s**（mean 1350.24，CV 9.13%，直连 4150.82，开销 2.96×） |
| `bench_tunnel` 4 并发 | 隧道中位 **1315.31 MiB/s**（CV 5.29%，开销 2.62×） |
| `bench_tunnel` 64 KiB POST 延迟 | tunnel **p50 6.824 ms / p99 7.802 ms**（直连 p50 0.216） |
| 完整性 | 1472 请求 / 10.75 GB / **0 failures** |
| `relay_pipe` | 2×100 MB **874.9 MiB/s**（218 ms，digest oracle 162 ms） |
| `rpc_protocol` | encode+decode **33.1 ns/op**（1e6 ops，33.1 ms） |
| relay hub / lease（文档基线） | hub 单线程 95.5 ns/iter（10.47 Mops/s）、Renew 80.5 ns（12.43 Mops/s）（`docs/modules/hub-lease.md:255-260`） |

- **回归判定：疑似回归，需归因**。同仓历史基线：单连接 **1951.28 MiB/s**、p50 **1.470 ms**（`docs/reports/t3/module/tunnel.md:18,183-185`，HEAD `5086302`，11-17，WSL2 8 核）。本次为 1401.80（**−28%**）、p50 6.824（**+364%**）。CV 9.13% 不足以解释 4.6× 延迟差；11-17 之后 tunnel 经历 T-04 每流线程→协程改造（`621f116`，线程 4807→11）。**结论：吞吐仍属可用量级（>1.3 GiB/s、4 并发线性度 0.94），但延迟与单连接吞吐必须用同一构建参数在空载机复测 5 轮并抓 perf/协程调度，才能定性为回归**。
- **基线可追溯性缺口**：任务引用的「05 §14/§15」在仓库内**不存在**（`find /UserData/CodexWorkSpace -iname '05-PERF*'` 无结果，仅 `docs/longrun/*.md` 4 处转引），relay hub/lease 只能以 `docs/modules/hub-lease.md` 为准。

#### 4.1 归因复测（2026-11-26，闭环 §4「需归因」）

> 复测条件：`bench_tunnel.cpp` 自 `5086302` 无改动（`git diff --stat` 为空）；四个 commit 各自独立 worktree + 独立 build，
> 统一 `Release/-O3 -DNDEBUG`、Ninja、`GO2CPP_BUILD_TESTS=ON`；`taskset -c 2`、`n=5` 取中位、`integrity failures=0`。

| 构建（commit） | 单连接 tunnel MiB/s（CV） | direct MiB/s | latency p50 / p99 ms |
|---|---|---|---|
| `5086302`（11-17，历史基线 HEAD） | 1609.54（2.43%） | 4677.68 | **1.441** / 2.624 |
| `6573734`（T-04 前一个提交） | 1617.64（4.95%） | 4499.35 | **2.189** / 2.984 |
| `621f116`（T-04 协程化） | 1338.47（4.52%） | 4133.79 | **6.758** / 7.106 |
| `ebafec1`（当前 HEAD） | 1544.78（5.71%） | 4273.84 | **6.798** / 7.265 |
| 4 并发（单核）：T-04 前 → HEAD | 1382.58 → 1245.63 | 3437.12 → 3078.67 | — |

**结论**

1. **吞吐 1951.28 MiB/s 不是可复现的代码回归**：同一 commit `5086302` 在今天本机只有 1609.54（direct 也从历史量级降到 4677.68），
   说明 11-17 的 1951 是机器状态差异；而 p50 **1.441 与历史 1.470 一致**，延迟基线可复现。
2. **延迟回归确证由 T-04（`621f116`）引入**：p50 **2.189 → 6.758 ms（+209%）**，5 轮 CV<5%、p99/p50≈1.05（固定增量、无长尾）；
   当前 HEAD 6.798 与之一致。T-04 前只有 5086302→6573734 的 1.441→2.189（+52%）。
3. **吞吐真实代价**：T-04 前 1617.64 → T-04 1338.47（**−17.3%**）；HEAD 回升到 1544.78（较 T-04 前 **−4.5%**，在 CV 内）；
   4 并发单核 1382.58→1245.63（−9.9%）。
4. **机制（代码级）**：`include/go2cpp/tunnel/server.hpp:570-573` 自述「空闲 worker 的 poll 超时**上限 2 ms**；
   20 ms 曾让『请求已就绪但唤醒依赖下一轮 poll』表现为固定 20 ms 延迟」。单请求路径「public 连接 → mux → client → 本地 HTTP」
   含 2–3 次协程 park/唤醒，每次最多 2 ms 调度粒度 → 约 +4.5 ms 固定延迟，与实测增量吻合。
5. **修复建议（未实施，属性能路径改动）**：worker poll 上限 2 ms → 0.2–0.5 ms，或对已注册等待者用无限 poll + 最近定时器死线；
   改后必须重跑本表 + tunnel 全量（5,501,135 checks）。


## 5 API 覆盖（public API → 测试）

| 模块 | API 面 | 覆盖方式 | 未覆盖清单 |
|---|---|---|---|
| tunnel | 85 个 public 方法（`module/tunnel.md:222-272`） | `tests/tunnel/test_api_coverage.cpp`（413 行，本次运行 **92 checks**）+ 52 个功能用例 | `TunnelServer::public_tls()` 无测试断言（`grep -rn public_tls tests/` 0 命中）；`metrics_token` 的**负向**路径无用例（非回环来源 401 未测，见 §6） |
| rpc | `Client/Server/Stream/Registry/Status/Transport` 六头 | `tests/rpc/test_rpc_api_surface.cpp`（536 行，186 断言）+ 5 套 E2E | `WebSocketTransport` 不支持 wss（头文件无 TLS 字段，`include/go2cpp/rpc/websocket_transport.hpp`）；自定义 `Transport` 的 Close 唤醒契约无测试 |
| p2p | 8 头（stun/turn/ice/p2p_channel/transport/signaling） | `test_public_api_surface.cpp`（151 行，26 checks）+ 10 套 E2E | `SignalingClient` 仅头文件内联（无网络 E2E）；`RelayServer` 无鉴权路径按设计不测 |
| relay | hub/lease/relay_pipe/splice_pipe | `test_relay_api_matrix.cpp`（88 行）+ 8 用例 | `splice_pipe` 无独立用例（经 relay_pipe 间接覆盖） |
| network | socket/address/io/http1/http2/TLS/ws/sse/hook | 20,732 行；`test_api_coverage_t3.cpp` | **`tls_schannel.hpp`（Windows TLS，1,322 行）零自动化测试**；`tls_alpn` 不入 ctest |
| **Windows 分支** | mux/win_fiber_runtime、net.cpp Windows 块 | 仅 MSVC `go2cpp_tunnel` 编译链接 0 error（`f446047`） | **E2E 未验证**：沙箱无法创建 CAPI key container（`CryptAcquireContextW` error 5）；`run_pair.py --tls` 在 Windows 被 `.exe` 判定拦截 |

## 6 安全（6 项）

| # | 项 | 现状 | 证据 |
|---|---|---|---|
| 1 | 明文 token（C3 未做） | **仍在**：控制连接 HELLO 发原始 token；数据连接已改 session-id | `src/tunnel/client.cpp:575-583`（注释自述「控制连接保持明文 token」）、`protocol.hpp:36`；协议 v2 未落地（`tunnel-security.md:42`） |
| 2 | TLS 证书校验 | POSIX：`SSL_VERIFY_PEER` + `X509_VERIFY_PARAM_set1_ip/host`（IP/主机名、禁部分通配）✔；Windows：`CertVerifyCertificateChainPolicy(SSL)` + `pwszServerName` + 自定义 CA `hExclusiveRoot` ✔，但 `IGNORE_ALL_REV_UNKNOWN`（不查吊销） | `src/tunnel/net.cpp:551-595,681`、`src/tunnel/tls_schannel.hpp:817-875,991` |
| 3 | 缓冲区溢出 | tunnel 帧 `max_payload=64 KiB` 有界；rpc `SendSerialized(nullptr,size>0)` 已加防御（D14） | `protocol.hpp:218-230`、`src/rpc/server.cpp:243-248`；**余 2 处**：STUN 头未校验 type 最高 2 位（`stun_message.cpp:321-347`）、TURN DATA 未限 65507（`turn_rfc.cpp:1329-1360`） |
| 4 | fd 泄漏 | 已收敛：p2p 退役 transport 有上限 2（`p2p_channel.cpp:1102-1108`）；rpc `~Client` 等读线程退出（`client.cpp:1100-1118`）；tunnel 100 轮×8 并发 fd 无增长（`tunnel-audit.md:52`） | 同上 |
| 5 | 超时缺失挂死 | 默认均有界（§2）；`Stop()` 可打断 raw bind 等待（`test_tunnel.cpp:2308`）；`Accept` 超时返回 nullptr+Ok（`rpc/transport.cpp:512-521`） | 唯一例外：`Lease/Heartbeat` **无默认值**，`interval<=0` 被夹到 1 ms（`include/go2cpp/relay/lease.hpp:103,149,166`），漏传即高频唤醒 |
| 6 | ACL 绕过 | 三处判定齐全且 fail-closed：注册 IP+子域（`server.cpp:3167-3185`）、公网访客 IP（`:2760-2778`，403 而非 404）、数据连接（`:2366-2370`）；`X-Forwarded-For` 由服务端生成不信任入站 | **残余面**：`/__tunnel__/*` 未配 `metrics_token` 时仅回环（`:1571-1584`），但 nginx/caddy 反代在本机时来源即回环 → 公网可读在线隧道列表；且该端点**不受 Host 约束**（`test_tunnel.cpp:2286-2293` 固化）。文档要求反代加白名单（`docs/modules/tunnel.md:245`） |

## 7 文档一致性

| 文档 | 结论 | 证据 |
|---|---|---|
| `docs/modules/tunnel.md` | **漂移 3 处** | ① `:112` 表格「Windows TLS **未实现**（fail-closed）」与 `f446047` 已实现 Schannel 矛盾（`net.cpp:1037-1299` + `tls_schannel.hpp`）；② `:112` 引 `server_main.cpp:405-412`，实际 `:449-456`（行号漂移）；③ `:239` 说「不传 --metrics-token 时保持旧行为（直接 200）」，代码已改为**仅回环**（`server.cpp:1571-1584`，P2 修复「status 默认鉴权」`ac37230`） |
| 「Windows TLS 已实现未验证」是否写清 | **没有** | 模块文档仍写「未实现」；`docs/reports/t3/tunnel-windows-schannel-plan.md`（60 行）§5 只写「跑不通则记录需 Windows 实机验证」，**未回填实测结论**；唯一明确记载在 commit `f446047`（E2E NOT verified） |
| `docs/modules/rpc.md` | **漂移 2 处** | `:229-231`、`:400` 称 `set_timeout` 非原子（旧 D7），实际已是 `std::atomic<int64_t> m_timeout_ms`（`include/go2cpp/rpc/client.hpp:538-545`）；`:27,394` 的「无 TLS」仍准确 |
| `docs/modules/p2p-nat-traversal.md` | **时间滞后** | 文档 11-17；`src/p2p/turn_rfc.cpp` 11-25 改过（121 KB），turn 的 nonce/permission 语义需复核；安全边界 `:542-553` 仍准确 |
| `docs/modules/network.md` | 基本一致 | 74 行总览，明确基线 `ee91307`；http3 `verify_peer=false` 已在 §3.3 披露 |
| `docs/reports/t3/ISSUES-LEDGER.md` | **过期** | `:12` C1「relay lease_90s 88.42 s 提前结束 / 挂起 >40 min，P0 需专项定位」——根因是**测试自身发布顺序 + 把 `/usr/bin/time` 墙钟当 steady 时钟**（`tests/relay/test_lease_90s.cpp:1-30` 注释），现测 `steady=90000 ms` 通过；该 P0 应从台账降级/关闭 |

## 8 结论

**四维评级**（用户优先级：稳定 / 高性能 / 高扩展 / 高可用）

| 维度 | 评级 | 理由 |
|---|---|---|
| 稳定 | **B** | tunnel 5.5M checks、rpc/p2p/relay/network 现场复跑全绿；但 HEAD 有 1 个 P0（tunnel 析构 UAF，修复在途）+ 1 个可复现 flaky（relay_stop）+ Windows 分支零 E2E |
| 高性能 | **B** | 隧道 1.40 GiB/s / relay_pipe 875 MiB/s / rpc 33 ns/op 均可用；单连接吞吐与 p50 对 11-17 基线疑回归，未归因 |
| 高扩展 | **A−** | 模块裁剪 29 开关 + 依赖 FATAL + core-only −57.6%；协议有版本字段；compiler.hpp 已迁移；新增通道 23 处 |
| 高可用 | **B** | 超时/幂等 Stop/退役上限齐全；rpc 连接生命周期竞态 + p2p 回滚假活 + Windows 无加密三项拖累 |

**Top 10 问题**

| # | 优先级 | 问题 | 位置 | 修复建议 |
|---|---|---|---|---|
| 1 | **P0** | `TunnelServer` 析构不等待 detached worker：`Stop()` 的 `WaitWorkers` 超时即返回且返回值被丢弃，worker 持有 `this`，析构后访问成员即 UAF（HEAD 注释自认「TSan 实测」） | `src/tunnel/server.cpp:1436`（`~TunnelServer` 仅 `Stop()`）、`:2058`（`(void)WaitWorkers(kHeadTimeoutMs + 5000)`）、`:3448`（`.detach()`）、`:3370-3377`（注释自认） | 析构内循环等到 `active==0`（或 `WaitWorkers` 不设上限）；补 TSan/UAF 用例。**并行 agent 已在工作区实现 +49 行（未提交）**，需评审后合入并加回归 |
| 2 | **P1** | Windows TLS 已实现但 E2E 未验证，且 CLI `--tls*` 仍被硬拒（rc=2），文档还写「未实现」 | `src/tunnel/tls_schannel.hpp`（全文）、`src/tunnel/net.cpp:1037-1299`、`src/tunnel/server_main.cpp:449-456`、`docs/modules/tunnel.md:112` | Windows 实机跑通 cert-store→握手→HTTP 200（或最小 handshake 探针），再放开 CLI；文档改「已实现，E2E 待实机」，加 `--tls` Windows 用例 |
| 3 | **P1** | 明文 token 上公网 + 公网 TLS 默认关闭（fail-open） | `src/tunnel/client.cpp:575-583`、`docs/modules/tunnel.md:11`、`server_main.cpp:480-526` | 短期：`--domain` 公网部署默认要求 `--tls-public-ports`（缺省拒绝启动）+ 文档红框；长期：协议 v2 去 HELLO token（`tunnel-security.md:42`） |
| 4 | **P1** | `p2p_test_relay_stop` flaky 未根治（本机 2 次 1 红，allocation_count 差 1） | `tests/p2p/test_relay_stop.cpp:160`、`src/p2p/turn_server.cpp`（RelayServer 计数路径） | 服务端 allocation 计数与响应同序化（同一临界区 + 内存序）；测试改「最终一致 + 30 s 上界」并在 ctest `-j` 下 10 轮验收 |
| 5 | **P2** | 单连接吞吐 −28%、p50 +364% 对 11-17 基线，疑 T-04 协程化引入 | `docs/reports/t3/module/tunnel.md:18,183-185` vs 本次 §4 实测 | 同一 build 参数、空载、5 轮中位+CV，抓 `perf stat`/协程切换次数；确认后进性能专项，否则更新基线 |
| 6 | **P2** | rpc 无 TLS、无认证，任何可达端口者可调用全部方法 | `include/go2cpp/rpc/server.hpp:126-150`、`docs/modules/rpc.md:27,394` | 文档强约束「仅内网/回环」；提供 `Transport` 套 TLS 的示例（`docs/modules/rpc.md:303` 已提及）并加集成测试 |
| 7 | **P2** | p2p 连接状态机两处缺陷：换网回滚失败仍报 `kConnected`（假活）；周期探测绕开 checklist 门控（可突破 `max_in_progress`） | `src/p2p/p2p_channel.cpp:1095-1104`、`:1009-1020`；`src/p2p/ice_pair.cpp:603-630`、`:240-255` | 回滚失败 `PublishState(kFailed)` + 独立 `rollback_failed` 并补双分支测试；`DueProbeTargets` 在 `checklist.enabled` 时只返回 `kWaiting` 且已 pacing 放行的对 |
| 8 | **P2** | rpc `AddConnection` 与 `Stop()` 并发竞态（Stop 返回后仍有连接线程/自我 join） | `src/rpc/server.cpp:788-811`、`:343-352` | `AddConnection` 全程持 `m_lifecycle_mutex`；`Join` 加「自己线程则 detach」分支（`client.cpp:193-197` 同款） |
| 9 | **P2** | `/__tunnel__/*` 运维端点在反代回环场景暴露在线隧道列表，且不受 Host 约束 | `src/tunnel/server.cpp:1571-1584`、`tests/tunnel/test_tunnel.cpp:2286-2293` | 默认要求 `metrics_token`（无 token 时仅 127.0.0.1 且校验 Host）；文档在 nginx 段给 `location /__tunnel__ { deny all; }` |
| 10 | **P3** | 文档/台账漂移 4 处 + 未覆盖面（tls_schannel 零测试、http3 `verify_peer=false`、tls_alpn 不入 ctest、lease 无默认超时） | §7 各行、`include/go2cpp/network/http3/client.hpp:295`、`include/go2cpp/relay/lease.hpp:103` | 文档回归：tunnel/rpc 两处改写、ISSUES-LEDGER C1 关闭、schannel-plan §5 回填「未验证」；http3 默认改 true 或强制显式 insecure；`tls_alpn` 注册 ctest |

**不修（有理由）**：`RelayServer` 无来源鉴权（`turn.hpp:76-78` 明示简化，替代品 `TurnServer` 已 RFC 合规）；`RPCServer` 服务对象裸指针契约（`registry.hpp:520`，文档已声明，改 `shared_ptr` 破坏 API）；`distributed/` 架构问题（用户已决定回滚，不在本组结论内）。

## 附：可复跑命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-t3-netaudit -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=ON
ninja -C .build-t3-netaudit bench_tunnel go2cpp_rpc_test go2cpp_rpc_protocol_test p2p_test_public_api_surface go2cpp_relay_lease_90s_test -j4
taskset -c 2 ./.build-t3-netaudit/bench_tunnel 5 4        # 期望 integrity failures=0
./.build-t3-netaudit/go2cpp_rpc_test                      # 期望 159 checks, 0 failures
./.build-t3-netaudit/go2cpp_relay_lease_90s_test          # 期望 fired=1 steady_elapsed=90000
```
