# 模块矩阵（终版对齐 · E-4）

> 基线：真树 `/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本），HEAD `8185e19`。
> 性质：只读核对既有报告/台账；**未重跑测试、未改代码、未 commit**。
> 路径说明：`docs/30-module-matrix.md` 在本仓库 git 历史中不存在（HEAD `8185e19` 时无此路径）；
> 原有矩阵实际位于 `docs/longrun/30-module-matrix.md`（35 行，**本次未改动**）。按任务
> 「不删除原有内容、原矩阵结构不同则保留并其后追加终版」的要求：§1 原样保留旧矩阵全文，
> §2 为终版矩阵，§3 为口径说明。

## 1. 历史原矩阵（`docs/longrun/30-module-matrix.md` 全文，未改动）

```markdown
# 模块 × 四维矩阵

> 四维：**跨平台**（Windows 是否真实工作/显式能力位）· **测试增强**（大数据/随机/多场景/混合）
> · **性能**（CV<5% 数字 + 工业对比）· **正确性**（≥3 次独立审查、无 P1+）
> 状态：✅ 达标 ｜ 🟡 部分 ｜ ⏳ 未开始 ｜ ❌ 有缺口
> 末尾「证据」列只写**可复跑命令或提交 hash**，不写「应该没问题」。

| 模块 | 跨平台 | 测试增强 | 性能 | 正确性 | 证据 / 备注 |
|---|---|---|---|---|---|
| platform | ✅ | 🟡 | ⏳ | 🟡 | `d5f2377`；R3 收敛；测试有边界与变异，缺大数据量 |
| network | ✅ | 🟡 | ⏳ | 🟡 | `5bd655a`；Windows 4 个测试全过；缺压测 |
| concurrency | ✅ | 🟡 | ⏳ | 🟡 | `d34bb18`（跨 M resume、asm 守卫、MXCSR）；R3 未起 |
| io | ✅ | 🟡 | ⏳ | 🟡 | 随 network |
| storage/kv | ✅ | 🟡 | 🟡 | ✅ | `adb83dc`；68702 checks；R3 收敛；`2924169` 补 Close/Options/Flush 回归；性能 CV 5–9% 未达 <5% |
| tunnel | ✅ | 🟡 | 🟡 | ✅ | `7f5d906`；Linux 216 / Windows 215 checks；R3 收敛 |
| p2p | ✅ | 🟡 | ⏳ | 🟡 | `39f2379` 拆门；8 测试全绿；R3 未起 |
| rpc | ✅ | 🟡 | ⏳ | 🟡 | `845db09`；双平台全绿；R3 未起 |
| os | ✅ | 🟡 | ⏳ | 🟡 | `959f75f`；Linux 17/17；Windows 链接通过 |
| bento | 🟡 | 🟡 | ⏳ | 🟡 | transport ✅；ws_server ✅ 双平台 83/0（`f6228da`）；link_server Windows **1469/0 PASS** 但偶发卡死（1/2）+ case8 52.8s（Linux 2.4s，22×）；omni_server_m1 Linux 273/0、Windows `failures=2`（966 请求失败 + 967/968 计数，待明细） |
| media | 🟡 | 🟡 | ⏳ | ⏳ | `04e68bb` 拆门；Windows 是桩（X11/SDL2/ALSA 能力为 0） |
| debug | ✅ | 🟡 | ⏳ | ⏳ | `ab027d6`；DebugServer 显式失败 |
| logging | 🟡 | ⏳ | ⏳ | ⏳ | 有 `_WIN32` 分支但无平台断言 |
| distributed | 🟡 | ⏳ | ⏳ | ⏳ | 1 个跨平台测试，覆盖弱 |
| tools | 🟡 | ⏳ | ⏳ | ⏳ | 纯头文件层，0 跨平台测试 |
| app | ❌ | ⏳ | ⏳ | ⏳ | 依赖 bento，默认 OFF |
| path / rd_net / relay / frame / json / error / … | ✅ | 🟡 | — | — | 随底座，无独立跨平台缺口 |

## 下一步优先级（按 ROI）

1. **P0 收尾**：bento 剩余 3 项 → 44 个测试全绿/全 SKIP；
2. **P1 跨平台**：logging / tools / distributed 的 Windows 断言；media 能力位文档化；app 随 bento；
3. **P2 测试增强**：先从 storage / tunnel / p2p（已有大量测试的）补大数据与随机；
4. **P3 性能**：先做 storage（已有 kv_bench）与 tunnel（已有场景 9）；
5. **P4 正确性**：每模块 ≥3 次 R3，按 `docs/plans/audit-loop-paradigm.md` 执行；
6. **P5 WebRTC**：见 master plan §0 大任务 2。
```

## 2. 终版矩阵（22 模块 × 5 个数据列）

> 模块集合 = 旧矩阵 16 行（16 个核心模块，含 os）+ 旧矩阵末行合并的 6 个底座模块拆行
> （path / rd_net / relay / frame / json / error）。
> 符号：✅ 有证据；🟡 部分；**待核** = 无文档可核对；未测 = 无 A3 基准；未纳入 = 不在该项目名单内。
> A1 的「编译」为全量构建口径（checkpoint §12/§13：Windows 编译 0 错误、311/311 目标 0 error），
> **不是逐模块单独构建**；表中 A1 只列 run15 的**运行**证据。

### 2.1 红黄绿总览

| 维度 | 结论 | 依据（一句话 + 来源） |
|---|---|---|
| A1 跨平台 | 🟢 | run15 **119/121**；2 个未 PASS = `go2cpp_tests` rc=1（known flaky）+ `p2p_interprocess` rc=77（合规 SKIP）；有效 **120/120**（checkpoint §13） |
| A2 四类 | 🟡 | 台账称「**15/15**」；逐模块可核对 **12/15** 四类齐全，media **3/4**、app **1/4**、bento **待核** → 台账与逐模块记录不一致（task1 §3.1 + a2-gaps） |
| A3 性能 | 🟡 | 台账称「**10/10**」；原始报告多项未回写/未达标（os 1.093× 待核、tools 原始 3.38×、debug 3/5 场景 CV>5%、p2p 无对照、bento 不作基准）（task1 §2.1/§2.3） |
| A4 正确性 | 🟢 | §9 矩阵 **15/15 判定收敛**；tunnel 留 1 条未决 P1 转 backlog（本表该行记 🟡）；正文「16/16」第 16 个模块待核（checkpoint §9） |
| API 覆盖率 | 🟢 | **37 模块 / 8,434 API / 73.71%** 直接引用（下限估计，api-coverage §0） |
| **整体** | 🟡 | A1/A4/API 硬证据齐全；A2/A3 的台账结论未逐条落地到模块 |

### 2.2 逐模块矩阵

| 模块 | A1 跨平台（Windows 编译+运行） | A2 四类 | A3 性能（倍数） | A4 收敛（轮数 + P1） | API 覆盖率 | 备注 |
|---|---|---|---|---|---|---|
| platform | ✅（run15：`platform_test`、`platform_cross_test` PASS） | ✅ 4/4（90 万原语；10 万随机；3 场景；8 线程混合；1,026,916 checks/0；变异 3 有效） | ✅ 1.020–1.063×（对 syscall；指令 13,108） | ✅ 3 轮 / P1=0 | 90.14% | 旧矩阵 `d5f2377`；A2 明细 task1 §3.1 |
| network | ✅（`network_cross_test`、`simulated_network_test`、`hpack_test`、`connection_test`、`socket_debug_test` PASS） | ✅ 4/4（372,500 次/1.33s；12 万决策/178,777 操作；3 场景；160 轮混合；变异 2） | 未测 | ✅ 3 轮 / P1=0 | 62.14% | 旧矩阵 `5bd655a`；A3 不在 10/10 |
| concurrency | ✅（`fast_channel_test`、`fiber_select_test`、`select_lockorder_test` PASS） | ✅ 4/4（channel 156k、mutex 100k 对、fiber 100k 个；12 万随机；3 场景；4,332 收发；变异 2） | ✅ mutex 0.853× / fiber 0.182× / channel 2.275×（有缓冲）、15.7×（无缓冲） | ✅ 3 轮 / P1=0 | 66.33% | 5 库合计 96,268 指令；`7a9c2e8` 后 channel CV 2.39% |
| io | 待核（无独立 exe；聚合 `go2cpp_tests` rc=1，明细未录） | ✅ 4/4（5,134,258 checks/0；变异 1,000,001 红；`66ff891` 补齐） | 未测 | ✅ 6 轮 / P1=0（修复链 96668a0→…→0d6b5db；4 P2 待办） | 待核（`io.hpp` 在顶层，并入 root 81.63%，无 io 单列） | A2 为 15 模块中最晚补齐项 |
| storage/kv | ✅（`kv_test`、`kv_concurrent_test`、`kv_recovery_test`、`storage_cross_test`、`storage_audit_test`、`memcache_test` PASS） | ✅ 4/4（100 万混合；2,411,092 checks/0；变异 601 红） | ✅ 1.114×（Get，SIMD；get_ext4 CV 6.59%） | ✅ 3 轮 / P1=0 | 75.99%（api-coverage 模块名 storage，含 kv.hpp） | 旧矩阵 `adb83dc`/`2924169`；`000bf76` +11.4% |
| tunnel | ✅（`tunnel_test` 55.6s PASS） | ✅ 4/4（100 万 DATA 帧；5,500,413 checks；10 万随机；变异有效） | ✅ 1.102×（书面结论；基线 CV 9.40% ≫ 差异 0.2%） | 🟡 3 轮 / 未决 P1=1（握手错误分支转 backlog） | 47.55%（全库最低） | A3 见 tunnel-a3-conclusion §1/§4 |
| p2p | ✅（8 个 `p2p_test_*` PASS；`p2p_interprocess` rc=77 为合规 SKIP） | ✅ 4/4（STUN 20 万+candidate 20 万；cross 1,031,671/0；变异 143,489 红） | 未测（STUN 864–889 ns/op；无同口径工业数据，未纳入 10/10） | ✅ 3 轮 / P1=0 | 82.69% | A3 见 task1 §2.1/§2.3 |
| rpc | ✅（`rpc_test` 69.0s、`rpc_cross_test`、`rpc_protocol_test`、`rpc_stream_test` PASS） | ✅ 4/4（编解码 20 万+同步 RPC 10 万；cross 2,728,879/0；变异 9 处） | ✅ 0.918×（17.13 vs 18.66 µs） | ✅ 3 轮 / P1=0（1 P1 已修；4 P2 转 backlog） | 72.95% | 每调用 12,272 指令（-4.7%） |
| os | ✅（`os_test`、`os_dir_test`、`os_proc_test`、`os_platform_contract_test` PASS） | 未纳入（不在 A2 15 模块名单） | 待核（1.093× 仅见 checkpoint §10，原始报告未回写；原始报告 2/5 达标） | 待核（§9 无 os 行；「16/16」第 16 个模块身份未核对） | 71.93% | 旧矩阵 `959f75f`；原始报告 pipe 1.802×、spawn 1.533× |
| bento | 待核（run15 无 bento 命名 exe；fec/reorder 为独立组件，不属 bento） | 待核（仅「link_server A2 ✅」声明，无四类数字） | 未测（端到端 CV 106%，报告声明不可作基准；纯通道 CV 1.95%） | ✅ 3 轮 / P1=0（Karn 反向转 backlog） | 83.14% | 旧矩阵：link_server 1469/0 但偶发卡死、omni failures=2（非 run15 口径） |
| media | ✅（15 个 `media_test_*` PASS；X11/SDL2/ALSA 能力位显式为 0） | 🟡 3/4（①409,355 checks ②282 checks ③359 checks；缺④混合+变异） | 未测 | ✅ 2 轮 / P1=0（3 新 P2） | 75.06% | 旧矩阵 `04e68bb`；A2 见 a2-gaps §2 |
| debug | ✅（`debug_platform_test` PASS） | ✅ 4/4（32.5 万次+10 万随机+3 场景+混合 527,364；③④需 DEBUG_DUMP=ON） | 🟡 1.077×（Record；3/5 场景 CV>5%） | ✅ 2 轮 / P1=0（8 P2） | 71.35% | A2 见 a2-gaps §5；变异为 commit `cea944f` 记录 |
| logging | ✅（`log_buffer_test`、`log_rotate_test` PASS） | ✅ 4/4（1,646,569 条/s；10 万随机；8×2 万并发；混合 reopen 16 次；变异 2 处） | 🟡 0.89–1.03×（File/Buffered/Rotating；MemorySink 4.63× 为异语义） | ✅ 3 轮 / P1=0 | 60.36% | 4 目标场景 3 个达标 |
| distributed | ✅（10 个 `distributed_*` PASS） | ✅ 4/4（67.5 万操作/2.68s；10 万随机；3 场景；1600 成功/9279 冲突） | ✅ 1.049×（trace vs OTel，-76.7%） | ✅ 2 轮 / P1=0（6 P2） | 77.87% | `37995af` 修 O_BINARY 真 bug（原误记 flaky） |
| tools | 待核（无独立 exe；聚合 `go2cpp_tests` rc=1，明细未录） | ✅ 4/4（72 万次；10 万随机 mismatch=0；3 场景；60 万混合；变异 2） | 🟡 0.572×（ParseInt）/1.015×（Sprintf）；原始报告 3.38×/1.542× | ✅ 4 轮 / P1=0（4 P2） | 67.84% | 纯头文件层；`4dce914` 后 ParseInt 0.572× |
| app | ✅（`app_test_frame_bits` PASS） | 🟡 1/4（仅③场景 202/78/52/737；缺①②④） | 未测 | ✅ 2 轮 / P1=0（10+2 P2） | 63.76% | 默认 OFF；A2 台账 15/15 的主要缺口之一 |
| path | ✅（`path_cross_test`、`path_filepath_test`、`path_test` PASS） | 未纳入（无 A2 记录） | 未测 | 待核（无 A4 记录） | 88.57% | 旧矩阵并入末行，本次拆行 |
| rd_net | 待核（run15 无独立 exe） | 未纳入（无 A2 记录） | 未测 | 待核（无 A4 记录） | 80.77% | 旧矩阵并入末行，本次拆行 |
| relay | ✅（6 个 `relay_*` PASS，`lease_90s` 91.3s） | 未纳入（无 A2 记录） | 未测 | 待核（无 A4 记录） | 76.67% | 旧矩阵并入末行，本次拆行 |
| frame | ✅（`frame_test`、`frame_codec_test` PASS） | 未纳入（无 A2 记录） | 未测 | 待核（无 A4 记录） | 95.00% | 旧矩阵并入末行，本次拆行 |
| json | ✅（19 个 `json_*` PASS） | 未纳入（无 A2 记录） | 未测 | 待核（无 A4 记录） | 73.48% | 旧矩阵并入末行，本次拆行 |
| error | 待核（run15 无独立 exe） | 未纳入（无 A2 记录） | 未测 | 待核（无 A4 记录） | 82.16% | 旧矩阵并入末行，本次拆行 |

### 2.3 填充统计（22 模块 × 5 个数据列 = 110 格）

- **模块数**：22（16 个核心模块 + 6 个底座模块）。
- **A1**：✅ 17 ／ **待核 5**（io、tools、bento、rd_net、error）。
- **A2**：4/4 共 **12**；部分 **2**（media 3/4、app 1/4）；**待核 1**（bento）；未纳入 7（os + 6 个底座）。
- **A3**：有倍数 **9**；**待核 1**（os，1.093× 仅见 checkpoint）；未测 12。
- **A4**：有审查轮数 **15**；**待核 7**（os + 6 个底座）。
- **API**：有百分比 **21**；**待核 1**（io）。
- **待核合计 15 格**（A1 5 + A2 1 + A3 1 + A4 7 + API 1），占 110 个数据格的 13.6%；其余 95 格
  均有可回溯来源，或明确标注「未测 / 未纳入」。

## 3. 口径说明

### 3.1 各列来源与最后更新 commit

| 列 | 来源文件（真树相对路径） | 数字时点 / 收录 commit |
|---|---|---|
| A1 跨平台 | `docs/reports/windows-test-run15.md`（121 个 exe 明细）；`docs/longrun/90-checkpoint.md` §13 | run15 收录于 `ab0e684`；§13 为 HEAD `8185e19` |
| A2 四类 | `docs/reports/acceptance/task1-acceptance.md` §3.1 + 文末更新；`docs/reports/acceptance/a2-gaps.md` §1/§5/§6/更新段 | 主体基于 `bd0e9ce`；io 4/4 更新 `66ff891`，文档收录 `a9036c8` |
| A3 性能 | `docs/reports/acceptance/task1-acceptance.md` §2.1（转引各模块 `*-a3-benchmark.md`）；`docs/longrun/90-checkpoint.md` §10/§11；`docs/reports/tunnel-a3-conclusion.md` | tunnel 结论收录于 `a4afc2e`；汇总为 `8185e19` |
| A4 收敛 | `docs/longrun/90-checkpoint.md` §9（该节时点 HEAD `5443afb`） | 收录于 `8185e19` |
| API 覆盖率 | `docs/reports/api-coverage.md` §0/§2 | 扫描 HEAD `a70dd8b`；文档提交 `314b2ed` |
| 备注 / 对照 | `docs/longrun/30-module-matrix.md`（旧矩阵）；Doxygen 三层提交见 §3.4 | 旧矩阵文件未改 |
| **本文件** | `docs/30-module-matrix.md` | **最后更新 commit：`8185e19`**（2026-11-13，核对基线） |

### 3.2 关键数字逐条溯源

- **119/121**：`windows-test-run15.md` 第 3 行；2 个 FAIL = `go2cpp_tests.exe` rc=1（第 99 行）、
  `p2p_test_p2p_interprocess.exe` rc=77（第 121 行）；**有效 120/120** 见 checkpoint §13。
- **A2 各模块 checks**：task1-acceptance §3.1；io **5,134,258** 见 a2-gaps 更新段；
  media 409,355/282/359、app 202/78/52/737、debug 325,000/527,364、logging 1,646,569 条/s 见 a2-gaps §2/§3/§5/§6。
- **A3 倍数**：task1-acceptance §2.1 表（其「来源」列逐项指向各模块 `*-a3-benchmark.md`）；
  tunnel **1.102×** 见 tunnel-a3-conclusion §1/§4；os **1.093×** 仅见 checkpoint §10。
- **A4 轮数 / P1**：checkpoint §9 矩阵（platform 3、network 3、concurrency 3、kv 3、tunnel 3、p2p 3、
  rpc 3、logging 3、debug 2、bento 3、distributed 2、media 2、tools 4、io 6、app 2）。
- **API**：api-coverage §0（8,434 / 6,217 / 73.71%）；逐模块百分比见该报告 §2 表。
- **Doxygen**：见 §3.4（`c4ab68e` / `a9cfc02`+`86e88a8` / `7d6d338`）。

### 3.3 已知矛盾 / 口径缺口（不掩盖）

1. **目标路径原本不存在**：`docs/30-module-matrix.md` 在 HEAD `8185e19` 的 git 历史中无记录；
   原矩阵在 `docs/longrun/30-module-matrix.md`。本文件为**新建**（旧文件一字未改），§1 全文保留旧矩阵。
2. **A4「16/16」与 §9 的 15 行不一致**：checkpoint 正文称 16/16，矩阵只列 15 个模块；
   第 16 个模块（task1 §8-11 提到「含 security 等」）身份无法核对 → os 的 A4 只能标**待核**。
3. **A2「15/15」与逐模块记录不一致**：a2-gaps 明确 media **3/4**（缺④）、app **1/4**（缺①②④）、
   bento 仅「link_server A2 ✅」声明；且 `66ff891..8185e19` 对 tests/media、tests/app 的提交只有
   G7/G14 的 WebRTC 测试（`97cae45`、`2fc7fc8`），无 A2 四类补齐 → 台账「15/15」不能当作逐模块 4/4。
4. **run15 未记录被测 HEAD**：与 task1 §1⑥ 指出的 run14 问题相同；本矩阵按 checkpoint §13 的
   `18cc71b` 时点关联 run15，**精确 hash 对应待核**。
5. **API 覆盖率快照非纯 HEAD**：api-coverage 基于 `a70dd8b` 扫描时的工作区（另有 96 个未提交头文件修改），
   不是 HEAD `8185e19` 的精确快照；且报告自述为**下限估计**，不宜当精确门禁。
6. **os A3 数字回写缺口**：checkpoint §10 记 1.093×，但原始报告明写 2/5 达标（pipe 1.802×、
   spawn 1.533×、mq RSS 2.23× > 1.5）→ 1.093× 标待核。
7. **tunnel A4 的「P1=0」是未决口径**：§9 括号写明 P1-1 握手错误分支未修、记 backlog，
   故本矩阵把 tunnel A4 记 🟡（未决 P1=1），不写 P1=0。
8. **media 的 A1 ✅ 不等于能力可用**：Windows 上测试可跑，但 X11/SDL2/ALSA 能力位显式为 0
   （`kPlatformUnsupported`，task1 §1④）；「显式不支持」合规，但不是功能可用。
9. **旧矩阵末行的合并口径被拆开**：path/rd_net/relay/frame/json/error 原合并标 ✅；
   run15 无 rd_net、error 的独立 exe → 拆行后这两行 A1 标待核，其余保留 ✅。

### 3.4 Doxygen 三层（易用性佐证，非本矩阵列）

- 第 1 层：`c4ab68e` 结构错误 **1110 → 106**（三类清零）。
- 第 2 层：`a9cfc02`（network+concurrency 230 函数）+ `86e88a8`（storage+rd_net 330 函数），合计 **560 函数**。
- 第 3 层：`7d6d338` 完全无注释公开函数 **894 → 383**、按口径必须补的 **512 → 1**。
- 口径：以上只证明注释/结构完成，不等于 API 行为验收；API 覆盖率仍按下限估计（§3.1）。

### 3.5 未重跑声明

本次只读汇总：`90-checkpoint.md`（§8/§9/§11/§12/§13）、`windows-test-run15.md`、
`task1-acceptance.md`、`a2-gaps.md`、`api-coverage.md`、`tunnel-a3-conclusion.md`、
旧矩阵 `docs/longrun/30-module-matrix.md`，并用只读 `git log` 核对 commit。
**未构建、未运行任何测试/基准、未改代码、未 commit**；`docs/longrun/30-module-matrix.md` 保持原样。
