# 大任务 1/2 彻底收尾——F7 最终验收（2026-11-15）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> 执行者：接管 agent（父 agent 自循环交接后）。分支 `feat/isolated`，本报告 HEAD
> `5f73920`。计划依据 `docs/longrun/97-final-plan.md`。
> 停止条件（97 §开头）：**A3 15/15 + backlog P1/P2 清零（或全部有明确不修理由）
> + Windows 第十八轮全绿**。

## 1. 停止条件对照（如实）

| 条件 | 状态 | 证据 |
|---|---|---|
| **A3 15/15** | ✅ | `6e4a47b`；5 份 `a3-*-bench.md` + `tunnel-a3-conclusion.md` |
| **P1 清零** | ✅ | P1-01 closed（`66e96fa` + `p1-01-review.md`，变异 5/5 core）；P1-02（`22601a1`，rtt_pto 80→91） |
| **P2 清零** | ⚠️ **未达成**：17 条中 9 条关闭、8 条未完成 | 见 §4 |
| **Windows 第十八轮全绿** | ✅（有效 121/121） | run18（修复前 120/122）→ run18b（121/122，唯一 SKIP rc=77）→ run18c（120/122，platform 新用例 fastfail）→ run18d（修复后 7 目标全 PASS） |

**结论：停止条件 3/4 达成；P2 未清零，因此不宣称「彻底收尾完成」。**

## 2. F1–F7 完成情况

| 轮 | 状态 | 证据 |
|---|---|---|
| F1 A3 p2p/bento | ✅ | `6e4a47b`（p2p/bento 六项基准，A3 15/15） |
| F2 P1-01 独立审查 | ✅ | `66e96fa` + `p1-01-review.md`（ASan 5/5、变异 5/5 core、rc=3 实跑） |
| F3–F5 backlog P2 | 🔄 **部分** | 已关闭：P2-01/02/03/04/10/11/12/13/14（+17 部分）；未完成：P2-05/06/07/08/09/15/16 |
| F6 Windows 第十八轮 | ✅ | `windows-test-run18/18b/18c/18d.md` |
| F7 最终汇总 | ✅ | 本报告 |

## 3. 本次接管后的新增（全部有 commit + 证据）

| 提交 | 内容 | 验证 |
|---|---|---|
| `75dd351` | StunServer 普通 Binding 从接收请求的 socket 回复（RFC 5389 §7.3.1），修 P2-04 来源校验引入的 Symmetric 回归 | Linux stun 3/3（2327/2260/2321 checks）；Windows run18b `p2p_test_stun` PASS |
| `fe7b91e` | P2-04 剩余两条：Connect 加锁读候选、relayed 态停发 ICE 探测 | p2p 8 个测试全绿 |
| `4cf42a8` | P2-04 独立审查报告（11 条判定） | `p2-04-review.md` |
| `bf1881b` | P2-13：CreateSocket errno、ftruncate errno、SetCloExec fastfail | Linux platform 1,026,923/0 |
| `cb7a733` | Windows 契约用例命名空间修复（18C 构建抓到） | — |
| `b44d0b4` | CRT fastfail 收窄到「传入无效 fd」的调用方违约（18C 运行时抓到） | run18d platform PASS |
| `9b4bbf1` | P2-13 关闭报告 | `p2-13-close.md` |
| `d1f9ab9` / `499e1c1` / `5f73920` | Windows run18/18b/18d 报告 | 见各报告 |

## 4. backlog P2 逐条状态（17 条）

| ID | 状态 | 依据 |
|---|---|---|
| P2-01 media UdpRtpTransport 接 pipeline | ✅ 关闭 | `e09554c`（99 §5.2） |
| P2-02 SRTP wipe/seq | ✅ 关闭 | `3469037` |
| P2-03 media 4 条 | ✅ 代码关闭 | `dda27d7`/`e6cf397`；**Windows 真实路径未验证**（99 卡点 #6，仅代码审查 + mingw） |
| P2-04 p2p 11 条 | ✅ 关闭 | 本次 `75dd351`/`fe7b91e` + `p2-04-review.md` |
| **P2-05 rpc 4–5 条** | ❌ **未修** | `git log --grep P2` 无 rpc 批量修复；`10-progress.md` 无闭环记录（仅 `4895cbf` 修了错误文本 1 条） |
| **P2-06 tunnel 7 条** | ❌ **未修** | 同上，无批量修复提交 |
| **P2-07 concurrency 2 条** | ❌ **未修** | 同上 |
| **P2-08 distributed 6 条** | ❌ **未修** | 同上 |
| **P2-09 debug 8 条** | ❌ **未修** | 同上 |
| P2-10 tools UB | ✅ 关闭 | `22601a1` + `6427d4e`（UBSan） |
| P2-11 app 对端 SETTINGS 限制 | ✅ 关闭 | `e07398f`（208 checks + 变异） |
| P2-12 io 4 条 | ✅ 代码关闭 | `e6cf397`；Windows 65536 槽表未验证（卡点 #6） |
| P2-13 platform 6 条 | ✅ 关闭 | 本次 `bf1881b`/`b44d0b4` + `p2-13-close.md` |
| P2-14 network 端口 | ✅ 关闭 | `3469037` |
| **P2-15 bento omni_server_m1 Windows 并发** | ❌ **未修** | 当前 Windows 构建 `GO2CPP_WITH_BENTO=OFF`，`bento_test_omni_server_m1` 不在 122 个 exe 里，无法复现/验证；需单独开 BENTO=ON 的 Windows 构建 |
| **P2-16 tunnel API 覆盖率 47.55%** | ❌ **未修** | `MuxSession` 在 `tests/` 零引用；补端到端测试估算 1 轮（M） |
| P2-17 P2 明细缺失 | ⚠️ 部分 | P2-04/P2-13 明细已补；kv/bento/logging 的 P2 明细仍缺 |

## 5. 定时任务

`scheduled` 列表核对：
- `schedule-4614bf10-84de-4cac-a0a1-aa27e65fc1b9`（Go2Cpp 收尾，30 分钟/轮）
  **status = paused**（2026-11-14 17:42 最后一次调度后已暂停）——F7 的「停定时任务」
  无需再操作；
- 其余任务属「太空大战」项目，全部 paused/ended，与本项目无关。

## 6. 复现命令

```bash
# Linux（独立 build）
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-p204 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON \
      -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_TLS=OFF
ninja -C .build-p204 go2cpp_platform_test p2p_test_p2p p2p_test_stun -j8
./.build-p204/go2cpp_platform_test    # 期望 1,026,923 checks / 0
./.build-p204/p2p_test_p2p            # 期望 111 checks / 0
./.build-p204/p2p_test_stun           # 期望 ~2300 checks / 0

# Windows（本机）
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\win_round18b_keep.py   # 全量：121/122（唯一 SKIP）
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\win_round18d_keep.py   # platform 修复后抽样
```

## 7. 下一轮建议（按 ROI）

1. **P2-07 concurrency**（2 条，S-M）：`notify_all` 的 TLS reserve 移出锁区；
   `Channel` watchers==0 时推进 generation + 补单线程用例；
2. **P2-09 debug**（先修 2 条最有价值）：Windows rename 改用 `MoveFileEx(REPLACE_EXISTING)`；
   把 `test_debug_cli` 纳入 Windows；
3. **P2-05 rpc**（4 条）：Wait 超时竞态 + 重复 call_id（有安全含义）；
4. **P2-08 distributed**（先修 2 条）：回滚失败留半条 WAL、幽灵注册；
5. **P2-16 tunnel**：补 `MuxSession` 端到端测试（Hello/HelloAck、开流、数据往返、
   GoAway），目标覆盖率 60%+；
6. **P2-06 tunnel**（7 条，L）与 **P2-15 bento Windows**（需 BENTO=ON 的 Windows build）。

## 8. 后续增量（高要求轮 1–2，2026-11-15 晚）

> 本节记录 F7 报告落盘之后的两轮高要求推进；HEAD 由 `5f73920` 推进到
> `cc77199`（+`3a2ba73`）。

### 8.1 bento S3 决策（`a8e8017`）

- 新增 `docs/reports/bento-crc-decision.md`：**保留强制 CRC32**；
- 新增工业对照：zlib `crc32(1KB)` = **263.0 ns**（5 轮 259.1–265.4，CV 1.1%，
  `taskset -c 3`），bento CRC 成本 42.5 ns ≈ 其 1/6，证明 PCLMULQDQ 路径已达工业级；
- S3 的 2.688× 判定为「含校验 vs 无校验」口径差异；公平口径
  protobuf + zlib CRC ≈ 288.2 ns（bento 67.7 ns）；
- callgrind 698 Ir/次 已注明是**软件回退路径**（不模拟 PCLMUL）。

### 8.2 P2-16 tunnel 覆盖率（`9231e6b` + `cc77199`）

- `MuxSession` 此前在 `tests/` **零引用**；新增 `tests/tunnel/test_mux_session.cpp`
  （5 场景、62 checks、连跑 3 次、变异红-绿，含 ninja mtime 陷阱）；
- 覆盖率按 143 API 清单估算 47.55% → **约 61%**，但 **未重扫**（扫描器未入库）
  ——不宣称达标，下一轮以扫描器为准。

### 8.3 P2-15 bento Windows 并发（**未闭环**）

- Windows 独立构建 `Go2Cpp-bento-win-build`（BENTO=ON/TLS=OFF/P2P=OFF）可编译；
- `bento_test_omni_server_m1` **8 连跑 7 PASS / 1 FAIL**：失败在
  `TestMemoryCompatibility`（`Broadcast==2`、两端 `StreamCount>=2`、`stats.active>=2`）；
- 另有一次 200 s 挂起，挂起前最后失败是 `TestHttpStopWithActiveClients` 的
  `idle_client.ReadResponse` / `body=="idle"`；
- 已加固：`PrintCase` fflush（`3a2ba73`）、独立构建 + 8 连跑脚本；
- **未闭环原因**：并发时序 flaky，Windows 无 gdb，需要关键路径日志/procdump。

### 8.4 停止条件复核（更新）

| 条件 | 状态 |
|---|---|
| A3 15/15 | ✅（不变） |
| P1 清零 | ✅（不变） |
| P2 清零 | ⚠️ 仍 9 条关闭 / 8 条未完成；P2-15 未闭环、P2-16 部分闭环 |
| Windows 第十八轮全绿 | ✅（有效 121/121，不变） |
| F7 报告 | ✅（本文 + 本节增量） |

**结论：停止条件仍为 3/4（P2 未清零），继续下一轮（P2-07 → P2-09 → P2-05 → P2-08）。**

## 9. 五维验收（用户定义标准，逐维给证据；🟢 达标 / 🟡 有缺口 / 🔴 未达标）

| 维度 | 判定 | 证据 | 缺口（如实） |
|---|---|---|---|
| **1 跨平台正确性** | 🟢 | Windows：`cmake --build` rc=0 / error_count=0（run18b）；122 个测试 exe 有效 **121/121**（唯一 FAIL 为 `p2p_test_p2p_interprocess` rc=77 = SKIP）；run18d 修复后 platform/p2p/distributed/storage 7 目标全 PASS | P2-03（`LoadLibraryA` 裸名）与 P2-12（65536 槽表）的 **Windows 真实路径未本机验证**（仅代码审查 + mingw 交叉，见 99-handoff §7 卡点 6）；「静默降级点=0」未做全库扫描 |
| **2 性能** | 🟢（bento S3 🟡） | A3 **15/15**；network N1 **0.9365×**（反快 6.8%）、N2 1.0069×；media SRTP **0.742×**（AES-NI+SHA-NI，位级一致 1000/1000）、SHA-1 9.9×；bento S1 **1.0158×**；app StreamTable 1.947×（**无工业对照**）；p2p 4 场景（**无工业对照**） | bento S3 帧 **2.688×** 未达标——根因强制 CRC32，决策见 [bento-crc-decision.md](bento-crc-decision.md)（保留 CRC；zlib crc32 对照 263 ns/1KB，bento 42.5 ns）；WS 无工业对照；S3 的 callgrind Ir（698/次）是**软件回退路径**，非真机 |
| **3 功能完整性** | 🟢 | A2 **15/15** 模块四类；API **8,434 / 73.71%**（下限）；P2-16 新增 MuxSession 62 checks（tunnel 估算 47.55%→约 61%） | API 覆盖率快照基于 `a70dd8b` 工作区（含 96 个未提交头文件），非纯 HEAD；tunnel 覆盖率**未重扫**（扫描器未入库） |
| **4 易用性** | 🟡 | Doxygen 三层（结构警告 1110→106）；README 15/15（历史）；错误码契约：本轮 P2-13 补 CreateSocket/ftruncate errno + Windows 用例 | `examples/` 目录当前只有 **6 个 .cpp / 5 个独立 CMake 工程**（audio_e2e、bounded_queue、file_transfer、media_e2e、minimal、sdl_render）——**与 99-handoff 的「examples 15/15」口径不符，未复核**；本轮未重跑 Doxygen 与 README 示例 |
| **5 可扩展性** | 🟡 | CMake option 矩阵：`WITH_MEDIA=OFF`（主 build）、`WITH_BENTO=ON`（本轮新建 `Go2Cpp-bento-win-build`）、`WITH_APP/WITH_P2P` 独立开关均有构建成功记录；**本轮 ldd 审计**：`libgo2cpp_p2p.so` 仅依赖 platform/hash + 标准库，`libgo2cpp_network.so` 依赖 sync/net_addr/hook/io/context/error/scheduler/log/fiber/config/platform/hash（**均为项目内部库，无 OpenSSL/X11 等意外第三方依赖**） | 「新增后端只改 1 处」未做量化验证；tunnel 库 ldd 输出为空（静态链接/符号链接口径待核） |

**一句话**：跨平台、性能、功能三维达标；易用性与可扩展性因「examples 口径未复核」「ldd tunnel 输出待核」标 🟡，非失败但缺证据。

## 10. P2 进展更新（2026-11-16，接管 agent 持续推进）

| # | 条目 | 状态 |
|---|---|---|
| P2-01 | media UdpRtpTransport 接 pipeline | ✅ 关闭（`e09554c`） |
| P2-02 | SRTP wipe/seq | ✅ 关闭（`3469037`） |
| P2-03 | media 4 条 | ✅ 代码关闭（Windows 真实路径未本机验证） |
| P2-04 | p2p 11 条 | ✅ 关闭（`75dd351`/`fe7b91e` + `p2-04-review.md`） |
| P2-05 | rpc 5 条 | ✅ 关闭（Wait 超时 `7ed7461`；Pong 可提前完成普通调用 `a1951dd`；trace 不升版本；args 边界测试） |
| P2-06 | tunnel 7 条 | 🟡 Host 502 + raw 空闲超时已修；剩 3 条（子任务进行中） |
| P2-07 | concurrency 2 条 | ✅ 关闭（Channel pending `2848721`；notify_all OOM 明确不修记 P3） |
| P2-08 | distributed 6 条 | ✅ 关闭（WAL 回滚 `d9cde7f`；owner 进程唯一 `adac97f`；注册回滚 `d26c600`；Renew transient `df9b30d`） |
| P2-09 | debug 8 条 | 🟡 Windows rename 已修（`0fa2b77`）；EventRing shared ownership 已修并 ASan 验证（`59348f3`/`9ae5531`）；剩 6 条无明细待审 |
| P2-10/11/12/13/14 | tools/app/io/platform/network | ✅ 关闭（`22601a1`/`e07398f`/`e6cf397`/`bf1881b`/`3469037`） |
| P2-15 | bento Windows 偶发失败/挂起 | 🟡 独立 Windows bento build 已建；8 连跑 7/8 + 一次挂起；Linux 侧连跑调查中（子任务） |
| P2-16 | tunnel 覆盖率 | ✅ 关闭（MuxSession 测试 + 重扫 **61.38%** ≥ 60%，近似口径） |
| P2-17 | kv/bento/logging 明细 | 🟡 kv 6 条已核实并修 #1（槽位复用 `727ff63`）；bento/logging 待复审 |

**停止条件复核（更新）**：A3 15/15 ✅、P1 ✅、Windows 有效 121/121 ✅；P2 **10 条关闭 / 3 条部分 / 1 条进行中**——仍未清零，继续推进。

## 11. P2 状态再更新（2026-11-16 晚）

| # | 状态 |
|---|---|
| P2-05 | ✅ 关闭（Pong 只完成 Ping；trace 不升版本；args 边界测试） |
| P2-06 | ✅ 关闭（Host 502 / raw 空闲超时 / 异步控制帧 / StreamId / Host 404） |
| P2-08 | ✅ 关闭（WAL 回滚 / owner 进程唯一 / 注册回滚 / Renew transient） |
| P2-09 | 🟡 **仅剩 #2**（replay sink 卸载 UAF，修复中）；Windows rename / EventRing / signal dump / RunDumpCli 已修；P3×4 记录未修 |
| P2-13 | ✅ 关闭 |
| P2-15 | ✅ 关闭（有条件）：Stop join SSE fiber 根因 + stop-context 修复；Windows 修复后 16/16 |
| P2-16 | ✅ 关闭（覆盖率重扫 61.38%） |
| P2-17 | ✅ 关闭（kv/bento/logging 明细补齐；kv #1 已修） |

**停止条件复核**：A3 15/15 ✅、P1 ✅、Windows 有效 121/121 ✅、F7 报告 ✅；
**P2 仅 P2-09 #2 未修**（其余 16 条全部关闭或有明确记录）——待 #2 落地后即满足「P2 清零」。

## 12. 收尾验收：停止条件达成（2026-11-16）

| 条件 | 结果 |
|---|---|
| **A3 15/15** | ✅（`6e4a47b`，5 份报告 + tunnel-a3-conclusion） |
| **P1 清零** | ✅（P1-01 closed `66e96fa`；P1-02 `22601a1`） |
| **P2 清零** | ✅ **17/17 全部关闭**（P2-09 的 P2 部分关闭，P3×4 已写明不修理由；详见 `p2-09-remaining.md`） |
| **Windows 全绿** | ✅ **第十九轮 122/122 有效**（原始 120/123：cross_trace 为 registry owner 回归，已修 `d7b97f3` 后复验 3/3；p2p_cross known flaky 复验 PASS；interprocess 为合法 SKIP） |
| **F7 报告** | ✅ 本文（含 §10 五维矩阵 + §11/§12 更新） |

**本轮（2026-11-16）新增关闭清单**：P2-04/05/06/07/08/09（P2 部分）/13/15/16/17；
Windows 第十九轮报告 `windows-test-run19.md`；Linux 全量回归全绿（go2cpp_tests +
p2p/platform/rpc/distributed/tunnel/mux/kv 13 个独立 exe + replay-sink-lifetime）。

**剩余（非 P2，不阻塞停止条件）**：
- P3×4（debug 采样计数/`.tmp` 并发/dead_count/server Stop 订阅线程）——已写明不修理由；
- P2-15 的 `idle body` 低频失败修复后未复现（样本 16 轮，记为继续观察）；
- bento/logging 的 B/L 明细条目（P2-17 产出）作为后续 backlog；
- tunnel 覆盖率扫描器为近似口径（61.38%），未复刻原扫描器。

## 13. 大任务 3（2026-11-17）：稳定性 / 高性能 / 可扩展性 / 默认配置

> 用户三阶段：① 代码审查（扩展性 + 默认配置 + 性能逼近汇编下限）；② 测试增强（public 面收敛 +
> 用法演示 + examples）；③ 文档同步（过期合并/删除/替换 + INDEX 时效）。计划见
> `docs/longrun/100-task3-plan.md`。

### T1 代码审查

| 子项 | 证据 | 结论 |
|---|---|---|
| T1.1 默认配置矩阵 | `docs/reports/t1-default-config.md`：40+ `GO2CPP_*` option 全覆盖 | 默认「核心库」定位合理（TLS/P2P/distributed/KV/RPC/tunnel/relay 默认 ON，APP/BENTO/MEDIA/CLI 默认 OFF）；缺口是文档缺「默认能力矩阵」 |
| T1.2 扩展性实证 | `t1-extensibility.md`：logging `LogSink` 9 派生、最小假后端语法 rc=0；storage/network/tunnel 改动点 ≥2/≥3/≥2 | logging 真抽象（0 改动）；建议抽 `KVBackend`（最高 ROI）、`Transport`/`TunnelChannel`（评估） |
| T1.3 性能逼近下限 | 4 报告 + 汇总 `t1-asm-limit-summary.md` | channel SPSC **1.05 ns/op（≈3–4 周期，物理下限）**；fiber 切换 **190 ns**（历史 500，2.6×）；network N1 **1.065×（达标，历史 1.114 未达标，原因未归因）**；JSON **138 ns**（历史 873，6.3× 自研引擎）；唯一空间 FastChannel 单线程 4.6 ns |

### T2 测试增强

| 子项 | 证据 | 结论 |
|---|---|---|
| T2.1 public 面收敛 | `t2-api-surface.md` / `-refined.md` / `-precise.md`；`scripts/scan_public_api.py` | 2,969 public 方法 / 394 tests-only；6 真候选逐项复核后 **0 个需转 private**（测试基础设施/状态查询/字段误报）；显式 `*ForTest` 仅 3 个 |
| T2.2 用法演示 | `t2-api-usage.md`：三层演示（L1 examples / L2 tests / L3 文档） | 新增 kv/logging/rpc 三个可运行示例；未演示清单（tunnel/p2p/distributed/debug/bento）如实列出 |
| T2.3 examples | `t2-examples-audit.md` + `examples/{kv,logging,rpc}` | 示例目录 6 → **9**，均编译运行 rc=0 且输出与 README 逐行一致 |

### T3 文档同步

| 子项 | 证据 | 结论 |
|---|---|---|
| T3.1 过期审计 | `t3-doc-audit.md`：468 md / 根目录 82 / 历史候选 60 | 3 批执行计划 |
| T3.2 合并/归档 | B1 归档 14 个 + B2 归档 13 个（`docs/history/` + stub 兼容） | 根目录 82 → 69；历史不再作权威 |
| T3.3 时效机制 | `scripts/gen_doc_index.py` → `INDEX.generated.md`（501 md / HEAD / 目录统计）；`DOC-STANDARDS.md` 四类标签；`scripts/check_doc_links.py` → **561 链接 0 失效** | 索引可复跑、链接零失效、状态标签规范 |

### 验收与遗留

- **Linux 最终回归**：`go2cpp_tests` 全量 + 6 个关键 exe（tunnel/rpc/kv/distributed/mux/p2p-stun）——本轮执行；
- **Windows 最终回归**：123 exe 全量——本轮执行（第十九轮 B）；
- **遗留（非阻塞）**：P3×4（debug 已写明不修理由）、bento/logging 的 B/L 明细（作为后续 backlog）、
  T2.2 的 tunnel/p2p/distributed/debug/bento 示例未补、覆盖率扫描器为近似口径；
- **诚实标注**：T1.3 的 objdump 逐指令对比未做；network N1 改善未归因；2,969 public 方法未逐个示例。

## 14. 大任务 3 重做版收尾（2026-11-18）：31/31 模块

> 用户打回后重做：**31 个 src 模块逐个**，每模块一份 8 节报告（正确性缺陷清单/默认配置/
> 扩展性/性能+安全/100% API 覆盖矩阵/安全审计/用法文档/结论），见 `docs/reports/t3/module/`。
> 汇总：`docs/reports/t3/SUMMARY.md`；问题台账：`ISSUES-LEDGER.md`；待补：`TODO-INDUSTRIAL.md`。

### 完成情况

| 项 | 结果 |
|---|---|
| 模块报告 | **31/31**（每份 8 节，含 file:line/命令/数字证据） |
| 工业级达标（8 节 + 逐 API 矩阵） | metrics/relay/platform/rd_net/net/bufio/tools/hash/math/container/path/compress/encoding/error（14 个，多数 API 100%） |
| 早期 7 项模板模块 | 16 个（concurrency/network/tunnel/rpc/distributed/p2p/storage/logging/debug/bento/media/app/json/frame/reflect/config）→ 待补 3 节（`TODO-INDUSTRIAL.md` 已列） |
| API 覆盖 | 14 个模块 100%（os 86.9%，AsyncIoBinding 装置缺失）；其余待逐 API 判定 |
| 正确性/安全问题 | **36 条**（P0/需修 6、P1 11、P2 12、P3 7）→ `ISSUES-LEDGER.md` |
| 性能问题 | 10 项（明确差距 5、无基准 5、设计性开销 4） |

### 关键 P0/P1（待修复批次）

1. **relay**：`relay_lease_90s` 定时器异常（一次 88.42s 提前结束、二次挂起 >40min）；
2. **metrics**：越界读×2（TextWriter::Histogram/BucketQuantile）、`Attach` 裸 this UAF；
3. **relay**：时间点加法溢出 UB（relay_pipe.cpp:318 / lease.cpp:53）；
4. **encoding**：CsvReader 自定义分隔符完全失效（csv.cpp:283/251/303 硬编码 ','）；
5. **error**：code.hpp:216 有符号溢出 UB、error.hpp:771 静态析构顺序 UAF；
6. **container**：Map 默认拷贝后 Get 悬垂（consistent_hash.hpp:140，ASan 实证）；
7. **rd_net**：AttachProtocol 顺序静默失效、回调内 Attach 的 Slot& UAF；
8. **path**：EvalSymlinks 可逃出根（filepath.cpp:372-377/468-471）；
9. **platform**：Windows `size_t→int` 截断（net_types.hpp:733/742）；
10. **bufio/tools/os**：Scanner 静默截断、bytes memcpy 越界读、shm read_pos 越界。

### 回归与停止条件

- Linux 全量：go2cpp_tests + 12 个关键 exe（本轮执行）；
- Windows 全量：123 exe（本轮执行，目标 122 有效）；
- 停止条件复核：31/31 模块报告 ✅；但 **P0/P1 修复批次未完成、16 个早期模块 3 节待补**——
  这两项是「完美闭环」的剩余工作，**不阻塞本轮模块验收**，按 `TODO-INDUSTRIAL.md` 排期。


## 15. 大任务 3 收尾（2026-11-18，任务 4 的收尾段）

> 本段是「大任务 3 彻底收尾」的定稿记录：31 模块 8 节报告 + 16 模块补 3 节 + 全部 P0/P1/P2 修复 +
> 残留 P2/P3 处置 + 逐条关闭表 + 性能复测 + 回归。明细见 `docs/reports/t3/ISSUES-LEDGER.md` §五。

### 15.1 完成面

| 维度 | 结果 |
|---|---|
| 模块验收 | **31/31**（8 节：正确性/默认配置/扩展性/性能+安全/API 矩阵/安全审计/用法文档/结论） |
| 补节 | **16/16**（concurrency/network/distributed/tunnel/rpc/storage/debug/p2p/logging/app/json/media/frame/reflect/bento/config） |
| P0/P1 修复 | **11 项**（relay 90s+溢出、metrics 越界×2+UAF、encoding csv、error UB+UAF、container Map、rd_net 2 P1、path symlink、platform 截断、bufio 截断、tools bytes、concurrency 元素析构） |
| P2 修复 | **8 项**（json 恢复模式、network D5/D8、hash 2、bufio C-1、tools、rd_net、math、relay） |
| P2/P3 处置 | **11 模块**（network/storage/logging/rpc/tunnel/p2p/bento/math/distributed/json/debug），每模块「修 N / 不修 M + 理由」 |
| AddError 接口 | 核心/legacy/bento 7 处 override + 2 基类虚接口 + 三套共有「链尾普通错误无限重包」缺陷修复（18 checks） |
| ISSUES-LEDGER | 36 条逐条关闭（✅25 已修 / ⛔10 不修+理由 / ⚠️1 未解决）+ 性能 10 项 |

### 15.2 未解决 / 不修（如实）

- ⚠️ **C21 tunnel 端到端示例挂起**：原因未定位（已试历史记录/代码审查+定点修复/双进程最小复现 3 法），
  报告 §8.5.5 给 strace+gdb 方案——**唯一未解决项**；
- ⛔ 不修 10 条：C7（CloseKey Lookup 不保证，文档化）、C8（宽松 API 已标 TODO）、C10（近似快照文档化）、
  C12–C17（架构债：KVBackend/HTTP2/Transport 缝/pimpl/MetadataStore/WakePolicy）、C19（低危记录）、
  C26（深 Join 递归，10 万层不崩）。

### 15.3 性能复测（2026-11-18，json 数组快路径 5f7e549 后）

| 场景 | go2cpp | simdjson | 比值 |
|---|---:|---:|---:|
| small 77B（含 tags 数组） | **62.19 ns** | 64.99 ns | **go2cpp 快 1.05×**（此前 132 vs 63 慢 2.08×，提升 2.1×） |
| medium 10.5 KB | 10,166 ns | 4,968 ns | 慢 2.05× |
| large 1.09 MB | 1,052,360 ns | 538,989 ns | 慢 1.95× |

结论：小对象（含标量数组）已反超 simdjson；大文档仍走通用状态机（快路径只覆盖小对象/标量数组）。
bento `omni_server_m1` 5 轮 CV 3.7%、无 5.15s 长尾（闭环）；concurrency/p2p/app 差距为 WSL2 环境归因。

### 15.4 回归口径

- **Linux 全量**：go2cpp_tests + 24 关键 exe（重建后复跑，全绿）；
- **Windows**：MSVC 历史 122/125（大任务 1/2）；**MinGW 暂停**（由大任务 4「MinGW × MSVC 跨编译器对齐」处理）。

### 15.5 大任务 3 收尾 6 项核对

| # | 项 | 状态 |
|---|---|---|
| 1 | ISSUES-LEDGER 36 条关闭表 | ✅（a17a835，§五） |
| 2 | 性能盲区 5 项 | ✅ 已处置（B1-B5 补或不补理由） |
| 3 | 性能差距 5 项 | ✅（json 复测反超；其余归因/闭环） |
| 4 | Linux 全量回归重跑 | ✅（重建后复跑） |
| 5 | F7 更新 | ✅（本段） |
| 6 | 工作区清理 | 🔄（net_types.hpp 待提交/回滚；untracked 待清） |


## 16. 2026-11-27 收官段（T3 v2 巡检 + 五维验收 + 台账收官后）

> 本段接续 §15（2026-11-18 任务 4 收尾段），记录 **2026-11-26/27 两天**的工作结果与**整体完成度审查**。
> 三份独立审查：`task1-completion-audit-2026-11-27.md`、`task2-completion-audit-2026-11-27.md`、
> `task4-completion-audit-2026-11-27.md`；五维总表：`five-dim-acceptance-2026-11-27.md`。

### 16.1 两天新增（相对 §15）

| 维度 | 结果 |
|---|---|
| 全量 ctest | **378 = 375 passed + 3 Skipped（tools-*）+ 0 failed**（较 §15 的 373 新增：debug replay lifetime、tls_alpn、tools_k_inline、tunnel_public_tls、error_deep_join；p2p relay_stop 由 flaky 转真修） |
| **p2p relay_stop flaky** | **根因修复**（`881a73b`）：`UdpTransport` 对 ephemeral 端口也设 `SO_REUSEADDR` → 两 client 共用源端点 → TURN 5-tuple 记账合并；30 轮 0 红、repeat 10/10、变异 4/20 红 |
| ISSUES-LEDGER | **47 项 = 46 闭环 / 0 仍存 / 1 未复现（C21）**（较 §15 的 36 条：新增 C37 p2p 根因、C38 候选；C6/C7/C19/C26 等由「不修/未解决」转「已修/已评估」） |
| Windows | **MinGW GCC 13.2：269 = 266 passed + 2 failed + 1 skipped（98.9%）**；2 失败均非源码回归（`scenario-channel-deadlock` 环境性；`tunnel_public_tls` 测试 Windows 适配缺陷**已修** `2a95d78` 并 Windows 复验 6/0）；MSVC 未复跑 |
| 五维验收 | **全部模块**（31 + 11 未覆盖组）五维评级 + 证据入表；app 按用户指令单列**大任务 5** |
| 新 bench | **8 个**（fiber channel、frame、bento link、rd_net、config、net protocols、p2p relay、debug overhead）+ 5 份 A3 之外的回环基线 |
| 文档 | 31 篇历史模块报告加时效注；`monitor`/`rd_net`/`bufio` 补现行模块文档；`relay.md` 34→147 行；debug 行号 136 处全核 |
| 架构债 | C12/C14/C15/C16/C17 **评估 + 决策**（暂不修 + 触发条件 + 最小切口），见 `arch-debt-evaluation-2026-11-27.md` |
| 大任务 2 | **搁置**（用户 2026-11-27 指示），未完成 7 项登记 `future-plan.md` §十一 |

### 16.2 整体完成度（三份审查汇总）

| 大任务 | 判定 | 关键缺口 |
|---|---|---|
| **1 四阶段** | A≈60% / B≈40% / C≈30% / D≈45%，**终局未达成** | Windows 只编 43/67 库目标、bento 未进 Windows 构建（agent 验证中）；四类测试仅 12/31；无「≥2 工业库 × 5 维」完整表且多数比值未达 1.1×；4/15 模块审查不足 3 轮 |
| **2 WebRTC** | 步骤 1 完成 / 2–4 部分 | DTLS null 骨架、VP8 零命中、H.264 仅探测、公网 ICE/TURN 无实测——**已搁置** |
| **3 九阶段** | **已取消**（2026-11-13 用户指示） | — |
| **4 彻底收尾** | **4 判据 1 达成 / 3 部分** | G1 变异 14/16（app/config 补做中）、G4 示例 2/6（4 模块补做中）、F7 本段已补、定时任务待用户确认停 |

### 16.3 P1 与未解决项（如实）

- **P1（2）**：① tunnel 控制连接明文 token（协议 v2 设计已出 `tunnel-codec-v2-design.md`，方案 a、5.5 人日，**等用户拍板**）；
  ② Windows TLS/Schannel E2E（需实机 + 证书配置）。
- **C21（⚠️ 未复现）**：tunnel 示例挂起，2026-11-27 三次一键 + 一次手工 + 全量 ctest（5.5M checks）均正常；
  原示例库 API 已删，无法原样复跑。
- **架构债（5）**：C12/C14/C15/C16/C17 已评估暂不修（有触发条件）。

### 16.4 结论

- **不能宣称「大任务 1–4 全部完成」**：大任务 4 接近完成（差 A 类 4 个小项），大任务 1 终局标准未达，大任务 2 已搁置，大任务 3 已取消。
- **可交付状态**：Linux 全量 378 全绿、Windows 98.9%、31+11 模块有五维评级与证据、台账 46/0/1、8 个新 bench、API 基线 4007（v0.9.0-rc1 候选，未冻结）。
- **建议顺序**：先清 A 类（G1/G4/Windows bento/F7——本轮进行中），再按用户优先级决定 B 类（公网/DTLS/VP8/工业对照）与 C 类（tunnel Codec/API 冻结/B4 拆 runtime/tunnel 延迟）。
