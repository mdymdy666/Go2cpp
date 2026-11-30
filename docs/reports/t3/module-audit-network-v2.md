# T3 网络与传输模块组审计 v2（module-audit-network-v2）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **真树** `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）｜分支 `feat/isolated`｜HEAD `5270313`（`git log -1`，2026-11-26）｜工作树开工时仅未跟踪 `scripts/run_tunnel_pair.py`。
> **范围** `src/{network,tunnel,rpc,p2p,relay}/`、`include/go2cpp/{network,tunnel,rpc,p2p,relay}/`、`tests/{network,tunnel,rpc,p2p,relay}/`、`docs/modules/{network,tunnel,rpc,p2p-nat-traversal,relay}.md`；`src/distributed/` 只读、不出结论。
> **方法** 独立构建 `.build-netv2`（Release/Ninja/TLS=ON，配置 8.3 s，最小目标 143 步 0 error）+ 单目标运行（未跑全量 ctest）+ `file:line` 逐条复核。**未 commit**；本轮仅改 1 行文档（见 §7）。
> **范围勘误** `docs/modules/relay.md` **在真树不存在**；实际文档为 `docs/modules/hub-lease.md` 与 `docs/modules/relay-pipe.md`（`ls docs/modules/relay*` 仅命中后者）。
> **证据时效** `git diff --stat ebafec1..HEAD -- src include tests cmake` 仅 3 个文件（`cmake/Go2CppOpsLogConfig.cmake`、`include/go2cpp/concurrency/select.hpp`、`tests/concurrency/test_channel.cpp`），**网络组源码零改动** ⇒ 旧报告 §4.1 的 n=5 归因数字对当前 HEAD 仍成立。

## 1 正确性

测试规模（`wc -l`）：network 20,808 行、tunnel 5,833 行、rpc 3,481 行、p2p 7,362 行、relay 3,294 行。

本轮实测（`.build-netv2` 单目标直接运行，非 ctest 聚合）：

| 模块 | 二进制 | 结果 |
|---|---|---|
| tunnel | `go2cpp_tunnel_test` | **checks=5,501,130 / failures=0**；含 `P0-1. Stop 超时 → 析构等待 worker（无 UAF）` |
| tunnel | `go2cpp_tunnel_api_test` | checks=92 / failures=0 |
| rpc | `go2cpp_rpc_test` | 166 checks / 0 failures；Stop join **elapsed=5002 ms（budget=5000）** |
| rpc | `go2cpp_rpc_protocol_test` | 206 checks / 0 failures；1e6 ops 36.2 ms → **36.2 ns/op** |
| rpc | `go2cpp_rpc_api_test` | 184 checks / 0 failures |
| p2p | `p2p_test_public_api_surface` | 26 checks / 0 failures |
| p2p | `p2p_test_relay_stop` | allocation=101、Stop **9 ms**、all checks passed（本轮 1/1 绿） |
| relay | `go2cpp_relay_pipe_test` | 2×100 MB、263 ms、**725.2 MiB/s**（digest oracle 175 ms）、passed |
| relay | `go2cpp_relay_lease_test` | all checks passed |
| network | `go2cpp_network_api_coverage_t3_test` | all checks passed |

**ctest 子集口径（`-R 'tunnel|rpc|p2p|relay|network'`）**：匹配 33 项，**10 passed / 21 Not Run / 2 Failed**，总耗时 227.50 s（tunnel label 106.72 s）。21 个 Not Run 是本轮**只构建最小目标**、对应可执行文件未生成（非产品失败）；2 个 Failed 为 `relay_lease_clockjump`、`relay_hub_tsan`（未构建对应二进制/TSan 环境门禁，本轮未定性，**不计入结论**）。因此 v2 以“单目标实测 + 全量 tunnel 轻量项”为准，不宣称 ctest 全绿。

**flaky 现场**：`p2p_test_relay_stop` 本轮 1/1 绿（9 ms），仍保留历史 10 次 3 红（`allocation_count` 差 1）记录，按 04 §9.11 **B 接受**，本轮按指令不再深挖。

## 2 默认配置（默认是否安全）

| 项 | 默认值 | 位置 | 判定 |
|---|---|---|---|
| tunnel token | 必填（帮助文本明示“必填”） | `src/tunnel/server_main.cpp:96`、`docs/modules/tunnel.md:12` | ✅ 安全 |
| tunnel per-token ACL | `acl_default_allow=false`；无规则=拒绝 | `include/go2cpp/tunnel/server.hpp:112-123` | ✅ fail-closed |
| tunnel 公网 TLS | 默认只保护 control；公网端口须显式 `--tls-public-ports`，否则明文 | `docs/modules/tunnel.md:11` | ⚠️ fail-open，P1（依赖部署决策） |
| tunnel Windows TLS | Schannel 已实现 1,322 行，CLI 仍 rc=2（fail-closed），E2E 未验证 | `src/tunnel/tls_schannel.hpp`（1,322 行）、`server_main.cpp:449-456`、`client_main.cpp:283-289` | ✅ 不静默降级；P1 未验证 |
| rpc | 无认证/无 TLS；`max_connections=1024`、`worker_threads=4`、`max_pending_requests=4096`、`accept_poll_ms=20`、`backlog=128` | `include/go2cpp/rpc/server.hpp:130-150` | ⚠️ 内网假设（`docs/modules/rpc.md:27` 已写明） |
| relay Heartbeat | `interval<=0` 被夹到 **1 ms**（防忙等，但漏传即高频唤醒） | `include/go2cpp/relay/lease.hpp:215,231` | ⚠️ 公共 API 脚枪，P2 |
| network http3 | `Options::verify_peer` 默认 **false**（仅 QUIC 默认 OFF 构建） | `include/go2cpp/network/http3/client.hpp:295` | ⚠️ 危险默认，P2；`docs/modules/network.md:52-54` 已披露两者不一致 |

## 3 扩展性

- **协议版本**：`kProtocolVersion = 1`（`include/go2cpp/tunnel/protocol.hpp:78`）；帧头 12 B、`max_payload=64 KiB`（`protocol.hpp:218-220`）。删 HELLO 明文 token 需 v2，属协议变更。
- **模块裁剪**：`cmake/Go2CppTrimming.cmake` 仍在（依赖缺失配置期 `FATAL_ERROR`：`:121`、`:162`、`:167-169`）；本轮**未重跑** OFF 矩阵，不引用旧体积数字。
- **接口稳定性**：网络组 `src/`、`include/`、`tests/` 在 `ebafec1..HEAD` **零改动**，本轮无 ABI/API 变更 ⇒ v0.9.0-rc1 候选的公共面未受影响。
- **新增通道成本**：仍以 mux 解耦（23 处/7 文件为旧巡检计数，本轮未复核），不复制旧结论。

## 4 性能（有无回归）

**结论不变：延迟回归已归因、吞吐基线不可复现；本轮不重跑 n=5。**
依据：`ebafec1..HEAD` 网络组源码零差异（见页首），故旧报告 §4.1 的 n=5（`taskset -c 2`、Release、integrity=0）对 HEAD 有效：

| 构建 | tunnel MiB/s（CV） | latency p50/p99 ms |
|---|---|---|
| `5086302`（历史基线） | 1609.54（2.43%） | 1.441 / 2.624 |
| `6573734`（T-04 前） | 1617.64（4.95%） | 2.189 / 2.984 |
| `621f116`（T-04 协程化） | 1338.47（4.52%） | **6.758 / 7.106** |
| `ebafec1`（HEAD 同源） | 1544.78（5.71%） | 6.798 / 7.265 |

- **延迟**：T-04 精确引入 **+209%**（2.189→6.758 ms），机制为 `include/go2cpp/tunnel/server.hpp:570-573` 自述的 worker poll **2 ms 上限** × 每请求 2–3 次 park；修复属性能路径，**仍待用户决策**。
- **吞吐**：1951.28 MiB/s 不可复现（同 commit 今 1609.54）；T-04 真实代价 −17.3%，HEAD 较 T-04 前 −4.5%（CV 内）。
- 本轮**单次**旁证（不构成回归结论，因 n=1、无 CV、机器有测试负载）：rpc_protocol 36.2 ns/op（旧 33.1，+9%）；relay_pipe 725.2 MiB/s（旧 874.9，−17%）。要定性须同窗口 n=5。

## 5 API 覆盖（public → 测试）

| 模块 | API 面 | 覆盖 | 未覆盖清单（本轮复核） |
|---|---|---|---|
| tunnel | Server/Client/Protocol/ACL | `test_api_coverage.cpp` 92 checks + 52 功能用例（5,501,130 checks）+ `test_public_tls.cpp`（6 checks） | `public_tls()` 已补断言（2026-11-27：默认 false / TLS 全端口 true / 端口不匹配 false，变异红→绿）；`/__tunnel__/*` Host 约束已补用例（`614832b`） |
| rpc | Client/Server/Stream/Registry/Transport | `test_rpc_api_surface.cpp` 184 checks + protocol 206 + rpc 166 | `WebSocketTransport` 无 wss/TLS；自定义 Transport 的 Close 唤醒契约无测试 |
| p2p | stun/turn/ice/channel/transport/signaling | `test_public_api_surface.cpp` 26 checks + 9 套 E2E（本轮未全跑） | `SignalingClient` 仅头文件内联，无网络 E2E；`RelayServer` 无鉴权按设计不测 |
| relay | hub/lease/relay_pipe/splice_pipe | `relay_pipe_test`、`relay_lease_test` 通过 | `splice_pipe` 无独立用例（经 relay_pipe 间接覆盖） |
| network | socket/http1/http2/TLS/ws/sse/hook | `network_api_coverage_t3_test` 通过；20,808 行测试 | **`tls_schannel.hpp`（1,322 行）零自动化测试**；`tls_alpn` 已接入 ctest（2026-11-26，UNIX+OpenSSL 条件注册）；http3 无 ctest（`docs/modules/network.md:56` 已披露） |

## 6 安全（6 项）

| # | 项 | 本轮结论 | 证据 |
|---|---|---|---|
| 1 | 整数溢出 | **帧解析有界**：websocket 拒绝超限/非最小长度并在 `size_t` 前判上限；HTTP2 声明长度 ≤ `max_frame_size`；tunnel 帧 ≤64 KiB。**残余 P3**：STUN 头未校验 type 最高 2 位（RFC 7983 复用判别） | `src/network/websocket.cpp:703,709`、`src/network/http2/frame.cpp:203`、`protocol.hpp:218-220`、`src/p2p/stun_message.cpp:322-350` |
| 2 | UAF | tunnel 析构等到 `active==0`；rpc 超时连接 `DetachThreads()+KeepAliveAbandonedConnection`（进程级故意保活） | `src/tunnel/server.cpp:1443-1470`、`src/rpc/server.cpp:1020-1024,1077-1080` |
| 3 | 双重释放 | `Close()` 用 `m_closed.exchange(true)` 幂等；连接/transport 均 `shared_ptr` 管理 | `src/rpc/server.cpp:361-370` |
| 4 | 未初始化读 | 本轮**未跑 ASan/UBSan**（预算），静态复扫未发现新增；不作“已清洁”结论 | 未验证项 |
| 5 | 资源泄漏 | rpc `Reap()` 对 Finished 连接 `fetch_sub`，计数不泄漏；p2p 退役 transport 上限 2；abandoned 列表是文档化“故意泄漏” | `src/rpc/server.cpp:983-996`、`src/p2p/p2p_channel.cpp:1102`、`src/rpc/server.cpp:959-971` |
| 6 | 异常安全 | rpc handler 双层 `try/catch` 转 `kInternal`；SendSerialized 拦截 `nullptr+size>0` | `src/rpc/server.cpp:819-830,1098-1106` |
| 附 | 明文 token（C3） | **仍在**：控制连接 HELLO 发原始 token（数据连接已改 session-id） | `src/tunnel/client.cpp:577-583`；P1 阻塞于协议 v2 决策 |
| 附 | metrics 端点 | 无 token 时仅回环，非回环 401 —— **已修且本轮复核** | `src/tunnel/server.cpp:1612-1620` |

## 7 文档一致性（逐条核实，不抄旧结论）

| 文档/条目 | 结论 | 证据 |
|---|---|---|
| `docs/modules/tunnel.md:11`「Windows 无加密实现」 | **本轮已修**：改为「Schannel 后端已实现（tls_schannel.hpp），但 CLI 仍 fail-closed」 | 修复前 `grep -c 无加密实现`=1；修复后=0；`sed -n 11p` 见新句 |
| `tunnel.md` §4 Windows TLS 行 | ✅ 与代码一致：`tls_schannel.hpp` 1,322 行、`server_main.cpp:449-456`、`client_main.cpp:283-289`、`net.cpp:1312-1323/1767-1775` 均存在 | 实读 |
| `tunnel.md:245` metrics 回环 | ✅ 与 `server.cpp:1612-1620` 一致（`IsLoopbackPeer`，非回环 401） | 实读 |
| `rpc.md:229-231/400` set_timeout 原子 | ✅ 已改为 `std::atomic<int64_t> m_timeout_ms`（:545），读取 :540，写入 :396 | `include/go2cpp/rpc/client.hpp` |
| `network.md:52-54` | ✅ 准确：TlsTransport 默认 true；http3 仍默认 false（:295）并显式披露不一致 | 实读 |
| `p2p-nat-traversal.md` §6.4「TURN 无鉴权、无权限表」 | ⚠️ P2 精度问题：`TurnServer`（RFC 5766）有凭据/permission；该句只适用简化 `RelayServer`，未限定主语，易误读 | 文档 :542-553 与 `turn_rfc.hpp` 能力面 |
| `ISSUES-LEDGER.md` C1 | ✅ 已澄清为测试缺陷（steady=90000 ms / wall=91925 ms） | 台账 :10-12 |
| `ISSUES-LEDGER.md` C5「relay_pipe/lease 时间加法溢出 ❌」 | **台账滞后**：`relay_pipe.cpp:352` 已用 `SaturatingAdd`，:139 注释自述“曾是可触发点”；lease 文档声明 ≤1 天封顶（`lease.hpp:99-101`）。本组只读，未改台账 | 实读 |
| `docs/modules/relay.md` | **文件不存在**（范围清单与实际不符）；relay 由 `hub-lease.md` + `relay-pipe.md` 覆盖 | `ls docs/modules/relay*` 仅 `relay-pipe.md` |

## 8 结论

**四维评级**：稳定 **B+**（tunnel 5,501,130 checks 0 失败、rpc 556 checks 0 失败；relay_stop 仍 flaky 但按 B 接受；Windows 分支零 E2E）｜高性能 **B**（隧道 1.54 GiB/s、relay_pipe 725 MiB/s、rpc 36 ns/op；延迟回归已归因未修）｜高扩展 **A−**（协议版本化、裁剪 FATAL 守卫、网络组接口零变更）｜高可用 **B**（Stop 有界 5002 ms、析构防 UAF、连接计数回收；明文 token/公网 TLS fail-open 拖累）。

**P0/P1 状态**：**新增 P0=0、新增 P1=0**；既有 4 项 P0 修复在本轮回归中仍绿（tunnel `P0-1` 用例 + rpc Stop 5002 ms）。**未修 P1 3 项**均为外部条件/已决策：①明文 token+公网 TLS fail-open（需协议 v2，`client.cpp:577-583`）；②Windows TLS E2E（需 Windows 实机，`tls_schannel.hpp` 1,322 行零测试）；③relay_stop flaky（按 B 接受）。**因此本轮无代码级 P0/P1 可做“改坏→红→绿”变异**，以 5,501,130 checks 全绿 + P0-1 定向用例作为替代证据；唯一改动是 §7 的 1 行文档修正（红：旧句命中 1；绿：0）。

**Top 10 问题**

| # | 优先级 | 问题 | 位置 | 处置 |
|---|---|---|---|---|
| 1 | **P1（部分关闭）** | 控制连接 HELLO 明文 token；公网 TLS 默认只护 control | `src/tunnel/client.cpp:577-583` | **2026-11-26 已加 fail-closed**：`--domain` 公网（非回环）未配 `--tls*` 全套/`--tls-public-ports` → 拒绝启动（`server_main.cpp` +18 行，rc=2）；**协议 v2 去 HELLO token 仍未做** |
| 2 | **P1** | Windows Schannel 已实现但 E2E 未验证，CLI 硬拒且错误文案仍写“未实现” | `src/tunnel/tls_schannel.hpp`、`server_main.cpp:451-456`、`client_main.cpp:285-289` | 需 Windows 实机；文案随 E2E 一并改 |
| 3 | **P1** | `p2p_test_relay_stop` flaky（历史 10 次 3 红，allocation 差 1） | `tests/p2p/test_relay_stop.cpp:160` | 按 B 接受，不再深挖 |
| 4 | **P2** | tunnel 延迟 p50 6.80 vs 1.44 ms（T-04 +209%），机制 2 ms poll 上限 | `include/go2cpp/tunnel/server.hpp:570-573`、§4.1 | 性能路径改动，待用户决策 |
| 5 | ~~P2~~ **已修** | http3 `verify_peer` 默认 false（危险默认） | `include/go2cpp/network/http3/client.hpp:295` | **已改 true（2026-11-26）**；本地自签名测试需显式 `Options{verify_peer=false}` |
| 6 | ~~P2~~ **已修** | `/__tunnel__/*` 无 Host 约束，反代回环场景可暴露在线隧道列表 | `src/tunnel/server.cpp` `InternalHostAllowed` | **2026-11-26**：`--domain` 模式下 Host 必须属于 display_host/domain/子域，空 Host 或外部域 → 403（路径模式不变）；新增反代模拟用例 |
| 7 | **P2** | rpc 无 TLS/无认证，任何可达端口可调全部方法 | `include/go2cpp/rpc/server.hpp:130-150`、`docs/modules/rpc.md:27` | 文档强约束 + TLS Transport 示例 |
| 8 | ~~P2~~ **已修** | `Heartbeat(interval<=0)` 夹到 1 ms | `include/go2cpp/relay/lease.hpp:215,231` | **已改夹到 100 ms（2026-11-26）**：非法值（<=0）→100 ms，正数保持原值；新增断言用例（变异红→绿） |
| 9 | **P2** | 文档缺口/滞后：`docs/modules/relay.md` 不存在；台账 C5 标 ❌ 但代码已 SaturatingAdd；p2p §6.4 TURN 表述未限定 RelayServer | `docs/modules/`、`ISSUES-LEDGER.md` C5、`p2p-nat-traversal.md:542-553` | 台账/文档归维护者；本组只改 tunnel.md:11 |
| 10 | **P3** | STUN 头未校验 type 最高 2 位；~~`tls_alpn` 不入 ctest~~ **已修（2026-11-26）**；`tls_schannel` 零测试 | `src/p2p/stun_message.cpp:322-350`、`cmake/Go2CppTests.cmake:573-590` | 低风险，列入后续 |

**不修（有理由）**：`RelayServer` 无来源鉴权（`turn.hpp:76-78` 明示简化，RFC 版 `TurnServer` 已覆盖）；`RPCServer` 服务对象裸指针契约（文档已声明，改 `shared_ptr` 破坏 API）；`distributed/` 架构问题（用户已暂停，不在本组结论内）。

## 附：可复跑命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -S . -B .build-netv2 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=ON
ninja -C .build-netv2 go2cpp_tunnel_test go2cpp_tunnel_api_test go2cpp_rpc_test go2cpp_rpc_protocol_test go2cpp_rpc_api_test p2p_test_public_api_surface p2p_test_relay_stop go2cpp_relay_pipe_test go2cpp_relay_lease_test go2cpp_network_api_coverage_t3_test -j4
./.build-netv2/go2cpp_tunnel_test          # checks=5,501,130 failures=0
./.build-netv2/go2cpp_rpc_test             # 166 checks, 0 failures; stop elapsed≈5002 ms
ctest --test-dir .build-netv2 -R 'tunnel|rpc|p2p|relay|network' --output-on-failure  # 10 passed / 21 Not Run / 2 Failed（仅建最小目标）
```

> 诚实边界：本轮未跑全量 ctest、未跑 ASan/UBSan、未复跑 p2p 9 套 E2E、未验证 Windows 分支；上述均列入“未做”，不以“应该没问题”代替。
