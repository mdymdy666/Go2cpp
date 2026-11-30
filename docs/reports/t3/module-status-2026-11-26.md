# Go2Cpp 模块达标状态汇总（2026-11-26，T3 v2 基线）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **真树** `/UserData/CodexWorkSpace/Go2cpp`（WSL2，唯一真树）｜**分支** `feat/isolated`｜**HEAD** `fd2a80d`（+ `7a4606c` 文档）。
> **口径**：T3 8 节标准（正确性/默认配置/扩展性/性能/API 覆盖/安全 6 项/文档/结论）+ 四维（稳定/性能/扩展/可用）。
> **状态定义**：✅ 达标（8 节无 P0/P1，仅 P2/P3 记录）｜🟡 有条件达标（存在未闭 P1 或跨组 P2 缺口）｜⏳ 未验证/未覆盖（本轮未在 HEAD 复测）｜❌ 未达标。
> **依据**：`acceptance-2026-11-24.md`（有条件通过）、四份 v2 巡检（`module-audit-{core,network,data,tools}-v2.md`）、`availability-audit.md`、`99-handoff-full.md` §5.6、旧矩阵 `docs/30-module-matrix.md`（**仅参照**，11-13 时点，未在本轮复测）。

## 1 覆盖边界（先声明，避免过度解读）

- T3 v2 实际**逐模块审计**覆盖四组约 30 个模块：核心（concurrency/channel/select/fiber/sync/future/scheduler/context/error/log/config/reflect/os/math/rand/path/io/platform）、网络（network/tunnel/rpc/p2p/relay）、数据（container/json/storage/encoding/hash/compress/metrics）、工具（tools/debug）。
- **未纳入本轮四组巡检**：media、app、bento、frame、go_api、monitor、rd_net、leveldb、cache、bufio、distributed（暂停）。其状态只能引用旧矩阵/验收材料，**不代表 HEAD 实测**。
- 全量 ctest 基线（2026-11-27 15:30，`.build-p204`）：**378 项 = 375 passed + 3 Skipped（tools-migration/cli/replay）+ 0 failed**（新增 `error_deep_join`；p2p relay_stop 修复后复核）（`p2p_test_relay_stop` 本轮通过，flaky 未复现）。较 16:05 的 374 新增 `go2cpp_tls_alpn` 与 `go2cpp_tools_k_inline_test`。

## 2 已达标模块（✅）

| 模块 | 关键证据（本轮或同源） | 残余 P2（不改变结论） |
|---|---|---|
| **concurrency / channel / select / fiber / sync / future / scheduler** | 核心子集 **43/43**；fast **400,361**、fiber **337,434** checks/0；ASan channel 干净；**TSan ON CLEAN**（0 race）；FiberChannel cap0 **119.2 ns**（-18.6%）；CRTP/Select 唯一 | `sync.md` 66 处、`scheduler.md` 55 处行号待批量符号化；硬化默认（`-fno-stack-protector`/initial-exec TLS）；无独立 fiber bench；分配失败注入缺失 |
| **container（KInline 9 容器）** | **376,940 checks / 0**（ASan+UBSan，HEAD 同源）；大档 deque 1.02 / string 1.14 / map 1.09 / set 1.12 / pq 0.96；区间 erase P1 修复在位 | `insert(first,last)` 未测；无 OOM 注入；文档行号未全核 |
| **storage / kv** | kv **2,438,133 checks / 0**；storage 子集 ctest 全过 | `sync_writes=false` 默认（耐久性取舍）；storage bench 基线 2026-10-21 未复跑 |
| **json** | **27,634 checks**，ctest 20 目标全过 | 无统一 API 覆盖矩阵 |
| **encoding / hash / compress / metrics** | 均 `all checks passed`（compress 1,540、metrics 2,293/0） | 测试不打印 checks 数，无法量化 |
| **tools（fmt/strconv/strings/bytes/time/sort/control_flow）** | `go2cpp_tests` 过滤通过；`KInlineVector` pq 场景通过 | `streams` 过滤 >180 s 未定性；3 个脚本测试默认 SKIP |
| **debug** | 4 个独立 ctest 通过；`tests/debug` 20 个 test_*.cpp、19 注册（旧 P2-7 被证伪） | overhead 仅 v5 数据；`test_replay_sink_lifetime.cpp` 未注册；注释 `409/419` 写"默认 4" vs 实现 8 |
| **error / log / config / reflect / os / math / rand / path / platform / io / runtime** | 随核心组 43/43 与全量基线通过；无独立 8 节审计（组内底座） | 未单列（P3 记录） |

## 3 有条件达标（🟡，存在未闭 P1 或跨组 P2）

| 模块 | 证据 | 未闭 P1 | 主要 P2 |
|---|---|---|---|
| **tunnel** | **5,501,130 checks / 0**；P0-1 UAF 用例绿；ACL fail-closed；metrics 仅回环（已修） | 明文 token 上公网（`client.cpp:577-583`）；Windows Schannel **E2E 未验证**（1,322 行零测试，需实机）；公网 TLS 默认 fail-open（`tunnel.md:11`） | 延迟 p50 **6.80 vs 1.44 ms**（T-04，2 ms poll，归因已闭环）；`public_tls()` 无断言 |
| **rpc** | 166 + 206 + 184 checks/0；Stop join **5002 ms** 有界；handler try/catch | — | 无 TLS/无认证（`server.hpp:130-150`，内网假设）；`WebSocketTransport` 无 wss；自定义 Transport Close 契约无测试 |
| **p2p** | public_api 26 checks/0；E2E 21/21 passed（2026-11-27 回归） | ~~`relay_stop` flaky~~ **已修（`881a73b`：ephemeral UDP 端口 `SO_REUSEADDR` 复用，30 轮 0 红）** | 文档 §6.4 已限定 RelayServer；`SignalingClient` 无网络 E2E |
| **relay** | `relay_pipe` **725.2 MiB/s**、lease 绿 | — | `docs/modules/relay.md` **不存在**（实际 hub-lease.md + relay-pipe.md）；`Heartbeat(interval<=0)` 夹到 1 ms 脚枪 |
| **network** | API 覆盖测试绿；http 读写预算；ws/sse 默认超时已修（30 s / 10 s） | — | `http3 verify_peer` 默认 **false**（`client.hpp:295`）；`tls_alpn` 仅构建不入 ctest；`/__tunnel__/*` 无 Host 约束 |

## 4 未验证/未覆盖（⏳）

| 模块/范围 | 现状（来源） | 原因 |
|---|---|---|
| **media** | 旧矩阵 🟡：Windows 是桩（X11/SDL2/ALSA 能力位 0） | 未纳入 T3 四组巡检；Windows 媒体栈无实现 |
| **app** | 旧矩阵 ❌：依赖 bento，默认 OFF | 同上；非 T3 验收主体 |
| **bento** | 旧矩阵 🟡：link_server Windows 偶发卡死（1/2）、omni_server_m1 Windows failures=2 | 未在 HEAD 复测；Windows 稳定性证据缺 |
| **frame / go_api** | go_api 覆盖 **28.37%**（常用集 818/818 = 100%）；frame 无独立巡检 | 未纳入本轮；Go API 全量 80% 不可行（325–670 人日） |
| **monitor / rd_net / leveldb / cache / bufio** | 随核心/数据底座测试；无 8 节审计 | 未纳入本轮 |
| **distributed** | 新代码**暂停**（FencingGuard revert `d39f660`）；旧巡检记 P0-4 已修、架构问题未闭 | 用户指令暂停新代码，仅存量维护 |
| **Windows 整机** | **2026-11-27 MinGW GCC 13.2.0 复跑：269 = 266 passed + 2 failed + 1 skipped（98.9%，170 s）**；失败 1 环境性（bash 解析到 WSL bash.exe + demo 缺失）、失败 2 测试适配已修（`2a95d78`）；MSVC 未复跑；GCC 8.1.0 不可用（缺浮点 charconv） | 仍缺：Windows TLS/ Schannel E2E（需证书与实机配置）；wss 无 Windows 运行入口（`NOT WIN32`，socketpair 依赖） |

## 5 全项目横向缺口（不属于单模块）

| # | 缺口 | 优先级 | 说明 |
|---|---|---|---|
| 1 | **无熔断器**（circuit breaker） | P2 | 只有拒绝式保护（503/ResourceExhausted/TURN Insufficient Capacity）；上游/DNS/磁盘持续失败只能靠调用方重试 |
| 2 | API **v1.0.0 未冻结** | 决策项 | 当前 v0.9.0-rc1；基线 `symbols_dedup=3978`（`scripts/api_surface_scan.py` 可复现） |
| 3 | Windows TLS 实机 E2E（C1） | P1（外部条件） | 沙箱无法创建 CAPI key container（`CryptAcquireContextW` error 5） |
| 4 | 3 个 tools 脚本测试默认 SKIP | P3 | `tools-migration`/`tools-cli`/`tools-replay` 需独立工程构建 |
| 5 | 6 个文件 F5 注释未授权 | P3 | 历史遗留，已记录在 verification 报告 |
| 6 | docs 行号批量漂移 | P2/P3 | `sync.md` 66 处、`scheduler.md` 55 处、`debug.md:441-447` 等；建议符号化 |

## 6 未达标原因逐条（按优先级）

### P0（0 项）
T3 四份巡检的 4 个 P0（tunnel Stop UAF、rpc Stop 永久挂、accept 忙等、distributed detach terminate）**全部已修复**并有回归（`0a88070`）；本轮 v2 复核无新增 P0。

### P1（3 项，均未闭）
1. **tunnel 明文 token + 公网 TLS 默认 fail-open**：控制连接 HELLO 发原始 token（`src/tunnel/client.cpp:577-583`），数据连接已改 session-id；公网端口需显式 `--tls-public-ports`，忘加即明文（`docs/modules/tunnel.md:11`）。**原因**：协议 v2（去 HELLO token）未落地；部署默认收紧需产品决策。
2. **Windows TLS E2E 未验证**：`tls_schannel.hpp`（1,322 行）+ `net.cpp` Windows 分支已实现（MSVC 构建 0 error），但 CLI 仍 fail-closed（rc=2），沙箱无法创建 CAPI 密钥容器。**原因**：需 Windows 实机跑 cert-store→握手→HTTP 200。
3. ~~**p2p `relay_stop` flaky**~~：**已修（2026-11-27，`881a73b`）**。根因是 `UdpTransport` 对 ephemeral 端口也设 `SO_REUSEADDR`，两个 client 共用源端点导致 TURN 记账合并；修复后 30 轮 0 红、`--repeat until-fail:10` 10/10 绿。

### P2（按组，共约 20 项）
- **核心**：`sync.md`/`scheduler.md` 行号系统性过期（公共头已拆转发头）；`-fno-stack-protector` 与 initial-exec TLS 默认 ON（性能优先）；无独立 `bench_fiber_channel`；分配失败注入缺失。
- **网络**：tunnel 延迟 p50 6.80 vs 1.44 ms（T-04 2 ms poll，修复属性能路径，待决策）；`http3 verify_peer=false`；`/__tunnel__/*` 无 Host 约束；rpc 无 TLS/认证；`Heartbeat(interval<=0)` 夹 1 ms；`docs/modules/relay.md` 缺失。
- **数据**：`insert(first,last)`/`insert(initializer_list)` 未测；无 OOM 注入；json/storage/encoding 未在 HEAD 跑 ASan；`sync_writes=false`；storage bench 基线旧；KInline 文档行号未全核。
- **工具**：`test_replay_sink_lifetime.cpp` 未注册；debug overhead 仅 v5；`debug_event_ring.hpp:409/419` 注释"默认 4" vs 实现 8；`run_diagnostic_e2e.sh` 不在 ctest；`streams` 过滤 >180 s 未定性；`tests/tools/test_k_inline.cpp` 注册位置未核实。
- **横向**：全项目无熔断器。

### P3（记录项）
`fast-cap0` 历史 CV 24%（不适合 ≤5% 判据）；`KInlineString` `sizeof=40B` 未量化；`tls_alpn` 不入 ctest；STUN 头 type 最高 2 位未校验；json/storage 性能未复跑；用户示例/bench 噪音告警等。

## 7 结论

- **按 T3 8 节标准**：四组已审计的约 30 个模块中，**核心/数据/工具三组「达标（P2 记录）」**，**网络组「有条件达标」**（2 个 P1 外部条件 + 1 个已接受 flaky）；**无未闭 P0**。
- **未达标（严格意义）的只有 2 个 P1**：tunnel 明文 token（协议 v2 设计已出）、Windows TLS E2E（需实机）；relay_stop flaky 已于 2026-11-27 真修（`881a73b`）。
- **未覆盖 ≠ 未达标**：media/app/bento/frame/go_api/monitor/rd_net 等未纳入本轮巡检，只能沿用旧矩阵（11-13 时点），**不能宣称达标**；需补测或在验收材料中标注"范围外"。
- **验收结论不变**：**有条件通过**（用户未点头前不宣称通过/冻结）；API 仍 v0.9.0-rc1 候选。

## 8 增量更新（2026-11-26 17:45，HEAD `95bb3a9`）

> §2/§3 的行级状态写于 15:30；本节列出之后关闭/收紧的项，**以本节为准**。

### 8.1 已关闭（原 P1/P2/P3）

| 项 | 原状态 | 现证据 |
|---|---|---|
| KInline 区间 erase | P1 已修（`ff1cf42`） | **377,434 checks/0**（insert 区间 + OOM 4 用例）；ASan/UBSan 0 报告 |
| KInline OOM 注入缺失 | P2 | `3891bde`：测试专用宏 + 6 失败用例；`b4f1b90` 修 Rehash `nodes` 泄漏（红→绿，ASan 0） |
| `insert(first,last)` 未测 | P2 | `c5d561b`：4 组用例（+195 行）；checks 376,940 → 377,026 → 377,434 |
| `select.hpp` 锁集排序 | P2 | `0c55625`：`std::less<const void*>` |
| `ForceWakeWaiters` 0 测试 | P2 | `0c55625`：spurious-wake 用例（变异删 `++woken` 红→绿） |
| sync/scheduler 文档行号 | P2 | `f375141` 符号化；`764dbd0`/`507b0ac` 再处理 17 篇（−831 处） |
| sync.cpp DEBUG 数据竞争 | P2（TSan ON 6 处） | `df366b4`：CV/WaitGroup 原子镜像；TSan ON **CLEAN（0 warnings）** |
| tunnel 公网 TLS fail-open | P1 部分 | `c58d1e2`：`--domain` 公网未配 TLS 全套 → **拒绝启动 rc=2** |
| `/__tunnel__/*` 无 Host 约束 | P2 | `614832b`：domain 模式 Host 白名单，外域/空 Host → 403；反代模拟用例 |
| http3 `verify_peer=false` | P2 | `9558449`：默认 **true** |
| `Heartbeat(interval<=0)` 1 ms | P2 | `9558449`：非法值夹到 **100 ms**（正数不变）+ 新用例/变异 |
| `tools/streams` >180 s | P2 | **不可复现**（3 次 0.05–0.06 s；旧二进制被并行重链） |
| `test_replay_sink_lifetime` 未注册 | P2 | `a3b954e`：独立 ctest（1/1 passed，callbacks=3480） |
| `test_k_inline.cpp` 未注册 | P2 | `1d4e35f`：`go2cpp_tools_k_inline_test`（130 checks/0） |
| debug overhead 仅 v5 数据 | P2 | `a4d32aa`：复测全开慢倍数 1.30–6.78×、采样 1.11–2.83×（v5 为 3.60–40.3×） |
| debug 注释「默认 4」vs 实现 8 | P2 | `18a98ab`：注释改为 8 |
| `docs/modules/relay.md` 缺失 | P2 | `347bda5`：34 行索引（relay vs p2p 边界） |
| ISSUES-LEDGER C5 | 台账滞后 | 已核实关闭（`SaturatingAdd` + lease ≤1 天封顶） |

### 8.2 仍开放（以本节为准）

- **P1**：① tunnel 控制连接明文 token（`client.cpp:577-583`，需协议 v2）；② Windows TLS E2E（Schannel 已实现，需实机）；
  ③ ~~`p2p relay_stop` flaky~~ **已修（`881a73b`）**。
- **P2**：tunnel 延迟（T-04 2 ms poll，性能路径待决策）；rpc 无 TLS/认证（内网假设）；`WebSocketTransport` 无 wss；
  storage `sync_writes=false`（耐久性取舍，已补 §4.5 档位文档）；storage bench 5 轮已复跑（无可比基线，见 data-v2 Top#5）；KInline `inline_capacity()` 已补（`962bd98`，377,444 checks）；
  `debug.md` 行号（已核 50+，余为准确项）；tools 3 个脚本测试默认 SKIP。
- **未覆盖组**（范围外，未在 HEAD 复测）：media/app/bento/frame/go_api/monitor/rd_net/leveldb/cache/bufio/distributed。
- **验收**：仍 **有条件通过**；API **v0.9.0-rc1**（冻结待用户点头）。
