# 大任务 1 完成度审查（阶段 A–D + 终局）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）｜分支 `feat/isolated`｜HEAD `09b5ecc`｜审查日期 2026-11-27。
> 性质：**只读审查**，未改源码/测试/其它文档，未提交。Windows 证据时点为 `8889c9b`（`windows-host-verify`），与当前 HEAD 相差 2 个仅 docs 提交。
> 判据：`docs/longrun/00-master-plan.md` §0。判定只有三档：完成 / 部分 / 未做；“有报告”不等于“已达成”，无数字写“无证据”。

## 1. 逐阶段对照表

### 阶段 A · 跨平台

| 目标 | 证据（现状） | 判定 | 缺口 |
|---|---|---|---|
| A1 所有模块 Windows 真实工作或显式能力位+文档 | MinGW 13.2.0：**937/937 目标**、0 error；ctest **269 = 266 通过 + 2 失败 + 1 跳过（98.9%）**（`windows-host-verify-2026-11-27.md:13,16`） | 部分 | 2 失败：`scenario-channel-deadlock`（demo 缺失）与 `tunnel_public_tls`（测试自身 `_WIN32` 分支缺陷）（同文 `:17-21`）；wss 仅静态证据、无运行时入口（`:28`） |
| A2 不存在“从未编译过”的模块 | 文档口径 **67 个库目标**（`99-handoff-full.md:32,57`）；MinGW `build.ninja` 实际 **43 个 `go2cpp_*.a`**，**无 `go2cpp_bento*`**；Windows `CTestTestfile.cmake` 中 bento 测试数 **0**；leveldb 默认 OFF 且 `NOT UNIX` 直接 return（`cmake/Go2CppLevelDb.cmake:19,26`） | 未完成 | bento 未进入本轮 Windows 构建/ctest；leveldb 在 Windows 从未编译（仅能力位/文档可接受，但“全部编译过”不成立）；矩阵 A1 仍标 5 个“待核”：io/tools/bento/rd_net/error（`30-module-matrix.md:99`） |
| A3 差异处理顺序（Go 1.4 源码 → ≥2 工业库 → 记差异并写文档） | 跨平台差异集中在 platform 层：`_WIN32` 分支 67 处（`docs/reports/t3/module/platform.md:70`），`cmake/*.cmake` 中 `_WIN32/NOT WIN32` 共 **83 处**；`81-windows-build-status.md:29-33` 列 platform 缺能力（WriteV/WaitFd/eventfd…） | 部分 | 未逐项留下“先查 Go 1.4、再查 ≥2 工业库”的对照记录；platform 能力缺口仍在，tunnel/bento 各剩 1 个 `#ifdef` |
| A4 每模块至少一层抽象把差异关在底层 | platform 模块承担 socket/file/error/wake 抽象；业务层调用点已无 `#if`（`module/platform.md` §3）；`81:29-33` 明确下沉方案 | 部分 | p2p `int m_fd` 截断 SOCKET 曾为 P0（`81:23`，需完整重构）；wss 仍以 `kUnimplemented` 关闭而非抽象实现 |

### 阶段 B · 测试增强

| 目标 | 证据（现状） | 判定 | 缺口 |
|---|---|---|---|
| B1 大数据量（≥1e6 或按规模给数字） | platform **1,026,916 checks/0**（90 万原语）；storage **100 万混合**；io **5,134,258 checks/0**；media **1e6 帧分片 / 1e7 采样**（409,355 checks）；network **372,500 次/1.33 s**；app 最大 1000 并发流（<1e6）（`task1-acceptance.md:75-91`；`a2-gaps.md:35-36,240`） | 部分 | network 未达 1e6；app ① 缺；bento 无四类数字 |
| B2 随机数据压力（≥10 万，固定种子） | platform 10 万、network 12 万决策/178,777 操作、storage 10 万；`grep -c '随机'` 在 31 篇模块报告中 14 篇为 0（app/bufio/compress/concurrency/config/…） | 部分 | 底座 7 模块未纳入 A2；部分模块报告无“随机”记录 |
| B3 多场景 ≥3 | A2 15 模块中 **12/15 四类齐全**；media 8 个端到端场景；app 3 场景（`30-module-matrix.md:100`；`a2-gaps.md:35-36`） | 部分 | media 3/4、app 1/4、bento 待核；仅 15/31 模块被 A2 覆盖 |
| B4 混合真实情况 + 变异门禁 | 12/15 有“并发+慢+断连+部分失败”数字；31 篇报告中 `变异/Mutation` 命中 **85 处**，但 **8 篇为 0**（app/compress/config/metrics/net/path/relay/tools）；media 缺 ④ 与变异，app 缺 ①②④（`a2-gaps.md:35-36`） | 部分 | 按 31 模块计：完整四类 **12/31 = 39%**；变异未做到模块全覆盖 |

### 阶段 C · 性能

| 目标 | 证据（现状） | 判定 | 缺口 |
|---|---|---|---|
| C1 100ms–1s、5 轮中位 + CV<5%、绑核、同窗口 A/B | 5 份 A3 报告满足方法学：network CV 0.974–1.434%、media 1.000–1.941%、app 0.458–2.456%，均 `taskset` + 同窗口交替 + objdump 指令数（`a3-network-bench.md:17-22`、`a3-media-bench.md:17-22`、`a3-app-bench.md:16-21`） | 部分 | 覆盖仅 5 个模块（5/22）；今日新增 8 个 bench（`docs/modules.md:80-90`）中仅 frame/bento-link/config 3 个全部场景 CV<5%；fiber cap0 1.2%、cap64 10.6%（`module-audit-core-v2.md:69`、`five-dim-app-bento-frame.md:17,27`）；rd_net CV 4.4–8.8%；net-protocols/p2p-relay/debug 为 3 轮（debug CV 最高 38.7%） |
| C2 ≥2 工业库 × 5 维对比 | network：N1 **1.114×**（慢 nginx 11.4%，未达 1.1×）、N2 **0.968×**（达标）；bento：HTTP **1.0158×** 达标、帧 **2.688×/2.543×** 未达标；media：SRTP **10.964×** 未达标；p2p：STUN 解析 **1.229×** 未达标、构造 0.0589× 达标；app **无工业对照**（`a3-network-bench.md:20`、`a3-bento-bench.md:24`、`a3-media-bench.md:20`、`a3-p2p-bench.md:24`、`a3-app-bench.md:20`） | 未完成 | 无一份“≥2 工业库 × 5 维”完整对照表；多数指标未达 ≤1.1×；ICE/TURN/WS 无对照物 |
| C3 指令数 / IPC / cache-miss | 指令数有：network 5,872 Ir/请求、media 174.2k Ir/protect、app 96,126 条静态指令；IPC 仅按频率折算估计（`a3-network-bench.md:221`） | 部分 | **无 cache-miss / 无 perf stat**（WSL2 无 perf_event）；IPC 非实测 |
| C4 收益<5% 且增复杂度→拒绝 | 已知大差距未闭合：media SRTP 10.96×、json 对 simdjson 慢 **1.85×**（`a3-media-bench.md:200`、`docs/perf/bench-json-vs-industry.md:11`）；本轮无新增优化被接受 | 部分 | 性能差距多为“只测不改”；拒绝/接受决策未逐项落档 |

### 阶段 D · 正确性

| 目标 | 证据（现状） | 判定 | 缺口 |
|---|---|---|---|
| D1 每模块 ≥3 次不同 agent 审查（新 agent、不共享上下文） | `90-checkpoint.md:173-191`：15 模块中 **11 个 ≥3 轮**（platform/network/concurrency/kv/tunnel/p2p/rpc/logging/bento 各 3，tools 4，io 6）；debug/distributed/media/app 仅 **2 轮** | 部分 | 4/15 未达 3 轮；全库检索 `不同 agent|不共享上下文|独立 agent` 仅 5 处，其中仅 `10-progress.md:236` 一次具体独立 agent 记录 → **逐模块“不同 agent”无证据** |
| D2 收敛=连续一轮无 P1+ | checkpoint 声称 15/15 收敛 P1=0（`90-checkpoint.md:191,204`），但同表 tunnel 明写 **P1-1 握手未修**（`:179`）；当前五维仍列 **P1=2**（tunnel 明文 token、Windows TLS E2E）（`five-dim-acceptance-2026-11-27.md:72,85`） | 未完成 | 收敛结论自相矛盾；P1 未清零，不能称“连续无 P1” |
| D3 ISSUES-LEDGER 关闭证据 | 47 项复核：**46 已闭环 / 0 仍存 / 1 待复现**（`ISSUES-LEDGER.md:4`）；唯一 ⚠️ 为 tunnel C21（示例挂起未复现，`:47,140`） | 部分 | 台账口径与五维 P1 清单不一致；P1 未纳入同一关闭门禁 |

### 终局验收

| 目标 | 证据（现状） | 判定 | 缺口 |
|---|---|---|---|
| 各模块流程测试打败大部分工业标准库，用数字说话 | 胜项仅：bento HTTP **1.0158×**、network N2 **0.968×**、p2p STUN 构造 **0.0589×**；负项：network N1 1.114×、media 10.964×、p2p 解析 1.229×、bento 帧 2.69×、json 1.85×；app 无对照 | **未达成** | 无任何模块在“大部分流程/维度”上打败工业库；多处仅组件级或不可判定 |

## 2. 结论与完成度

- **阶段 A：部分（约 60%）**——构建/ctest 主链路可跑（937/937、266/269），能力位与 platform 抽象存在；但 bento 缺席本轮 Windows 验证、leveldb 从未在 Windows 编译、2 个 ctest 失败、wss 无运行时验证、A1 5 个模块“待核”。
- **阶段 B：部分（约 40%）**——按 31 模块计仅 12 个四类齐全（12/31）；按 15 个 A2 目标模块计 12/15（80%），media 3/4、app 1/4、bento 待核；变异门禁 8 篇模块报告无记录。
- **阶段 C：部分（约 30%）**——5/22 模块有 A3 报告，方法学基本达标；工业对照仅 3 项胜出，核心差距（SRTP 10.96×、STUN 1.229×、bento 帧 2.69×、json 1.85×）未闭合；无 cache-miss、无实测 IPC；仅 3 个（frame/bento-link/config）全部场景 CV<5%（fiber cap64 10.6%）。
- **阶段 D：部分（约 45%）**——11/15 模块 ≥3 轮，但“不同 agent”无逐模块证据；4 个模块仅 2 轮；tunnel P1 与 Windows TLS E2E 仍未关闭。
- **终局：未达成**——没有任何模块满足“流程测试中打败大部分工业标准库”。

## 3. 未完成项清单（可执行）

1. **Windows 补 bento**：MinGW 配置加 `-DGO2CPP_WITH_BENTO=ON`，跑 `ctest -R '^bento_'`（Linux 基线 59 条）；当前 `E:\CodexWorkspace\Go2Cpp\.build-win-verify\CTestTestfile.cmake` 中 bento=0，`build.ninja` 无 `libgo2cpp_bento*.a`。
2. **leveldb 定级**：要么在 Windows/Linux 构建 `-DGO2CPP_WITH_LEVELDB=ON` 并留数字，要么补显式能力位+文档；现状 `cmake/Go2CppLevelDb.cmake:19,26` + `untested-modules-panorama-2026-11-27.md` 的 0 注册。
3. **修 2 个 MinGW 失败**：`scenario-channel-deadlock` 需产出 demo 或改用可执行脚本；`tunnel_public_tls` 第 80 行 `CHECK(tls)` 在 `_WIN32` 下应跳过/改断言（`windows-host-verify-2026-11-27.md:17-21`）。
4. **wss 运行时入口**：`include/go2cpp/rpc/websocket_transport.hpp:475-481` 当前 `kUnimplemented`；需 Windows 可执行测试或文档明确“不支持”（`windows-host-verify...:28`）。
5. **A1 五个“待核”模块**：io/tools/bento/rd_net/error 需独立 exe 或 ctest 证据（`30-module-matrix.md:99`）。
6. **A2 三缺口**：media 补 ④ 混合+变异；app 补 ①②④；bento 补四类数字（`a2-gaps.md:35-36,231-240`）。
7. **A2 底座 7 模块**：os/path/rd_net/relay/frame/json/error 未纳入四类（`30-module-matrix.md:100`）。
8. **变异门禁补齐**：app/compress/config/metrics/net/path/relay/tools 8 篇报告 0 处变异记录；按“改坏→红→还原→绿”逐模块补。
9. **C 工业对照补齐/判定**：network N1 1.114×、media 10.964×、p2p 1.229×、bento 帧 2.688× 均未达 1.1×；要么优化后复测，要么在报告中明确“未达标”（对应 A3 报告 §0）。
10. **C 证据缺口**：补 `perf stat` 的 cache-miss 或书面声明 WSL2 不可用；当前只有 objdump 指令数 + 估算 IPC（`a3-network-bench.md:221`）。
11. **8 个新 bench 收口**：frame/bento-link/config 已 n=5+CV<5%；fiber cap0 1.2%、cap64 10.6%；rd_net CV 4.4–8.8%；net-protocols/p2p-relay/debug 为 3 轮（debug CV 最高 38.7%）（`docs/modules.md:80-90`）。
12. **D 审查补齐**：debug/distributed/media/app 各补第 3 次**新 agent** 审查并记录 agent/上下文隔离；关闭 tunnel P1-1 与 Windows TLS E2E（`90-checkpoint.md:179`、`five-dim...:72`）。

## 4. 审查边界

- 本次未构建、未跑测试/基准、未改任何源码或既有文档；所有数字均转引报告，并保留其 HEAD 时点。
- Windows 报告基于 `8889c9b`，当前 `09b5ecc` 仅新增 docs 注册（`git show --stat 09b5ecc`：8 个 docs 文件，+86/−2），不影响代码结论。
- 复算命令：`ctest -N`（269）、`grep -c 'bento' .build-win-verify/CTestTestfile.cmake`（0）、`grep -o 'libgo2cpp_[a-z0-9_]*\.a' build.ninja | sort -u | wc -l`（43）、`grep -rn '变异\|Mutation' docs/reports/t3/module/*.md | wc -l`（85）、`grep -L ...`（8 篇为 0）。
