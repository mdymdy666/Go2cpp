# 文档清洁度验收报告（E-3 · doc-staleness）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 任务给定 HEAD：`d81f48a`。**扫描时真树 HEAD 为 `2f0e99d`**（`d81f48a` 之后仅 2 个 docs-only 提交：`3424851`、`2f0e99d`，未触及 `src/`/`include/`）。
> 真树：WSL `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本）。
> 扫描时间：2026-11-13 16:35–16:55（Asia/Shanghai）。**只读**，未改任何文档、未 commit；唯一新增文件为本报告。
> 扫描文件：**368 个唯一文件**（= `README.md` 1 + `docs/**/*.md` 287〔已排除 `docs/longrun/**`、`docs/reports/**`〕+ `important_docs/**/*.md` 80）。`docs/modules/*.md` 66 篇已含在 `docs/**` 内，不去重时口径为 434 次引用。

## 0. 判定基线（G 系列当前事实）

| 事实 | 提交 | 可复现命令 | 结果 |
|---|---|---|---|
| G5 NACK/RTX 已实现 | `8858f76` | `git log --oneline -1 -- include/go2cpp/media/rtx.hpp` | `8858f76 feat(webrtc): G5 RTP RTX + NACK——RFC 4585/4588 完整实现` |
| G7+G9 RTCP 复合包 / SRTCP / RTT 调度已实现 | `245c6b5` | `git log --oneline -1 -- include/go2cpp/media/rtcp_packet.hpp` | `245c6b5 feat(webrtc): G7+G9 RTCP 复合包 + SRTCP + NACK 与 RTCP + RTT 调度` |
| 文件实体存在 | — | `wc -l src/media/rtcp_packet.cpp src/media/srtcp.cpp src/media/srtp.cpp src/media/rtp_packet.cpp` | `598 / 388 / 729 / 92` 行 |
| G15 音频去 4B 私有头 | `94c74fa` | `git log --oneline -1 -- src/media/audio.cpp` | `94c74fa feat(webrtc): G15 音频去 4B 私有分片头——改标准 RTP + PT 旧格式兼容` |
| 测试存在 | — | `ls tests/media/test_rtcp.cpp tests/media/test_rtx.cpp tests/media/test_srtp.cpp` | 三文件均存在 |

> **关于任务举例中的两个「已知过时」**：`1.232×` 在**扫描范围内 0 命中**（`grep -rn '1\.232' README.md docs important_docs --include='*.md'` 仅命中 `docs/longrun/90-checkpoint.md`、`docs/longrun/10-progress.md`、`docs/reports/tunnel-a3-benchmark.md`，三者均在排除范围，且报告内已自标「复测 1.102×」）；`4B 私有头`在 `docs/modules/media-audio.md` 已按 G15 更新为「新发送路径不再写」，不算过时。**故二者不作为结论条目，避免误报。**

---

## 1. 必须改（与当前代码矛盾 / 文档间硬冲突）

| # | 文件:行 | 过时内容摘要 | 依据（命令 + 结果） | 建议动作 |
|---|---|---|---|---|
| M1 | `important_docs/webRTC/04-rtp-rtcp-nack-fec.md:481` | 「**RTCP 复合包（G7）未落地**；本文基线 HEAD 无 `rtcp_packet.*`」 | `git log --oneline -1 -- include/go2cpp/media/rtcp_packet.hpp` → `245c6b5 feat(webrtc): G7+G9 RTCP 复合包…`；`wc -l src/media/rtcp_packet.cpp` → `598` | 更新：改为「G7 已于 `245c6b5` 落地」，保留「基线 47b4adc 时未落地」作为历史注 |
| M2 | `important_docs/webRTC/04-rtp-rtcp-nack-fec.md:22` | 「本项目缺什么：**无 RTCP 复合包/SRTCP**」 | `ls src/media/rtcp_packet.cpp src/media/srtcp.cpp` → 两文件均存在（598/388 行） | 更新缺口表：删「RTCP 复合包/SRTCP」，仅保留「NACK/RTX 未接发送路径」「视频无 RTP」 |
| M3 | `important_docs/webRTC/03-dtls-srtp.md:240` | 「**没有 RTCP**，因此**没有 SRTCP**」 | 同 M1；`grep -n 'class SrtpSession' include/go2cpp/media/srtp.hpp` → `:380` | 更新：SRTCP 已实现（`src/media/srtcp.cpp`，`ProtectRtcp` 见 `include/go2cpp/media/srtcp.hpp`） |
| M4 | `important_docs/webRTC/03-dtls-srtp.md:349` | 差距表「SRTCP \| 无 RTCP \| 无 SRTCP」 | 同 M3 | 更新状态列为「已实现（G9，`245c6b5`）」 |
| M5 | `important_docs/webRTC/05-jitter-buffer-pacer.md:23` | 「本项目缺什么：…**无 RTCP 复合包（G7）**」 | 同 M1 | 更新：G7 已落地；GCC/Pacer 未接线部分保留 |
| M6 | `important_docs/webRTC/08-gap-plan.md:129` | 「S8 SRTCP E-flag \| **无 RTCP，因此无 SRTCP**」 | 同 M1、M3 | 更新状态；若 08 是历史计划快照，则在文首明确「完成状态见 `docs/longrun/`」 |
| M7 | `important_docs/webRTC/01-overview.md:212` | 「**没有 RTP 层 NACK**…也没有 RTX 流」 | `git log --oneline -1 -- include/go2cpp/media/rtx.hpp` → `8858f76`；`wc -l include/go2cpp/media/rtx.hpp` → `459` | 更新：NACK/RTX 媒体面原语已实现（未接发送路径） |
| M8 | `important_docs/webRTC/01-overview.md:269` | 差距矩阵「丢包恢复 … \| 中 \| **无 RTX/NACK**」 | 同 M7 | 更新为「NACK/RTX 原语已实现、发送路径未接线」 |
| M9 | `important_docs/webRTC/01-overview.md:288` | 差距矩阵「NACK/RTX \| … \| **无**（SACK 在 `protocol.hpp:23`）」 | 同 M7；`grep -n 'class NackGenerator' include/go2cpp/media/rtx.hpp` → `:396` | 更新；「最小复现路径」可改为「接 `NackGenerator::OnPacket` 到 pump tick」 |
| M10 | `important_docs/webRTC/01-overview.md:329` | 「『无 SRTP（明文）』…复跑 `grep` 仍成立：`srtp`、`nack` 在 `src/`、`include/` 的媒体路径均无实现命中」 | `grep -rn 'srtp' src/media/*.cpp \| wc -l` → **19**；`wc -l src/media/srtp.cpp` → `729`；`ls src/media/rtx.cpp` → 存在 | **删除该句**：grep 结果已与当前代码相反（SRTP/SRTCP/NACK 均有实现文件） |
| M11 | `important_docs/webRTC/04-rtp-rtcp-nack-fec.md:51-53` | 「P 未实现 / X 未实现 / CC 未实现（要求 P=0、X=0、CC=0）」 | `grep -n 'padding\\|csrc_count\\|payload_bytes' include/go2cpp/media/rtp_packet.hpp` → `:64 padding`、`:66 csrc_count`、`:77 payload_bytes`（`RtpPacketView` 已解析 P/X/CC） | 更新：G1 的 `RtpPacketView` 已支持 P/X/CC |
| M12 | `important_docs/webRTC/08-gap-plan.md:135`（R5 行） | 现状列把「音频 4B 私有分片头」当现存差距 | `docs/modules/media-audio.md:32` 自述「G15 后**不再写** 4B 私有分片头」；`git log --oneline -1 -- src/media/audio.cpp` → `94c74fa …G15` | 更新：改为「已去（G15，`94c74fa`），旧 PT 仅兼容读取」 |
| M13 | `docs/INDEX.md:117` | testing.md 条目写 ctest 数「`bento+mcp+runtime` **230** / `bento+mcp` **80** / `mcp+osmon` **20**」 | 同仓库 `README.md:319` 写「**294** / **81** / **21**」；`docs/testing.md:11` 写「实测 ctest 总数 **294**」→ **三处互相矛盾** | 统一口径：以 `ctest -N` 实测为准，三处同步（见 §4 待确认） |

---

## 2. 应改（数字 / 基准过时，不影响结论但会误导读者）

| # | 文件:行 | 过时内容摘要 | 依据（命令 + 结果） | 建议动作 |
|---|---|---|---|---|
| S1 | `docs/INDEX.md:4` | 「`docs/` 下 **77 篇**主题文档（不含本索引）」 | `ls docs/*.md \| wc -l` → **81**（含 INDEX.md；主题文档 = **80**） | 更新为 80 |
| S2 | `docs/INDEX.md:5` | 「`modules/` **58** 篇、`reports/` **50** 篇、`audit/` **37** 篇、`plans/` **3** 篇」 | `ls docs/modules/*.md \| wc -l` → **66**；`docs/reports/*.md` → **130**；`docs/audit/*.md` → **37**；`docs/plans/*.md` → **16** | 更新为 66 / 130 / 37 / 16（或改为「以 `ls` 为准，不写死」） |
| S3 | `docs/INDEX.md:4` | 「**8** 篇 research」 | `ls docs/research/*.md \| wc -l` → **11**（review 24、state-machines 19 两项与实盘一致，无需改） | research 改 11 |
| S4 | `docs/INDEX.md:3` | 盘点基准「`HEAD eaf5889`，2026-11-03」 | `git log -1 --format='%h %ad %s' --date=short -- docs/INDEX.md` → `0051096 2026-11-09`；`git log --oneline -1` → `2f0e99d`（2026-11-13）→ 基准落后 4 天（相对 INDEX 自身最后修改） | 更新基准 HEAD/日期，或改为「统计以脚本实时生成」 |
| S5 | `docs/INDEX.md:272`、`:289` | 两处复述「reports（50 篇）、audit（37 篇）、plans（3 篇）」 | 同 S2 | 与 S2 一并改 |
| S6 | `docs/testing.md:11`、`README.md:319` | ctest 数 294 / 81 / 21，采集于 2026-11-04～11-08 | `grep -rn 'Total Tests' docs/reports/` → 仅 `capability-gap.md` 有 **278**（2026-11-04 快照，更旧）；**没有更新的实测** | **待人工确认**：跑 `ctest --test-dir .build-bento-wsl -N \| tail -3` 后再定稿；在此之前保留但标注采集日期 |
| S7 | `docs/plans/todo.md:1` | 「# TODO（**2026-11-08** 更新）」 | `docs/HANDOFF-2026-11-08.md:246` 自述「`docs/plans/todo.md` … **J2/W12/W13 状态已过时**，见附录 B」；`git log -1 --format=%ad -- docs/plans/todo.md` → 2026-11-08 | 更新或标注「历史快照，现行 TODO 见 `docs/longrun/`」 |
| S8 | `docs/plans/phase2-plan.md:98` | 「测试数（隔离跑）**175**」 | `grep -rn 'ctest -N' docs/testing.md` → 当前口径 294（且 175 采集期更早） | 标注采集 HEAD/日期，或删除写死数字 |
| S9 | `README.md:319` | `bento+mcp` 81 / `mcp+osmon` 21 与 INDEX 的 80/20 冲突 | 同 M13 | 与 M13 一起统一 |

---

## 3. 可改（失效引用 / 措辞 / 合并）

| # | 文件:行 | 过时内容摘要 | 依据（命令 + 结果） | 建议动作 |
|---|---|---|---|---|
| C1 | `docs/HANDOFF-2026-11-08.md:37`、`:164`、`:365` | 三处引用 `docs/optimizations/numbers.md` | `test -e docs/optimizations/numbers.md` → 不存在（`ls docs/optimizations` → No such directory） | 删除引用或改为「原 `docs/optimizations/numbers.md`，已并入 `docs/metrics-ledger.md`（待人工确认归属）」 |
| C2 | `docs/prompts/autopilot-round.md:62` | 同上引用 `docs/optimizations/numbers.md` | 同 C1 | 同 C1 |
| C3 | `docs/plans/todo.md:104` | 引用 `docs/modules/dependency-graph.md` | `test -e docs/modules/dependency-graph.md` → 不存在 | 删除或改指实际文档 |
| C4 | `docs/plans/todo.md:128` | 引用 `docs/modules/cuttable.md` | `test -e docs/modules/cuttable.md` → 不存在 | 同上 |
| C5 | `docs/modules/os.md:8` | 引用 `docs/os-final-report.md` | `test -e docs/os-final-report.md` → 不存在 | 改指 `docs/reports/` 下实际报告 |
| C6 | `docs/annotation-progress.md:25`、`:26` | 引用 `docs/state-machines/Scheduler.md`、`FdSlot.md` | `ls docs/state-machines/` → 无这两个文件 | 删除失效链接 |
| C7 | `docs/plans/phase3-plan.md:19`、`:126`、`:142`、`:154`、`:164` | 引用 4 个不存在的 `docs/reports/*.md`（`cross-platform-acceptance-2026-11.md`、`error-linkage-matrix.md`、`dead-code-audit-2026-11.md`、`second-review-2026-11.md`） | 逐个 `test -e` → 全部不存在 | 标注「计划产出，尚未生成」 |
| C8 | `docs/plans/douyin-progress.md:149`、`:574`、`:729` | 引用 `include/douyin_home_page.hpp` | `test -e include/douyin_home_page.hpp` → 不存在 | 标注失效或移除 |
| C9 | `docs/modules/portability-plan.md:158` | 引用 `cmake/Go2CppPlatform.cmake` | `test -e cmake/Go2CppPlatform.cmake` → 不存在（`ls cmake/` 无此文件） | 改为实际 CMake 模块名 |
| C10 | `docs/network.md:1`、`docs/sse.md:3` | 两篇自述「已并入 `docs/modules/…`，保留作历史」 | 头 3 行原文 | **合并/归档**：移入 `docs/history/` 或在 INDEX 状态列标「历史」；避免与模块文档双写 |
| C11 | `docs/INDEX.md:117`、`docs/testing.md` | 索引与正文对同一 ctest 数字不一致（同 M13） | 同 M13 | 一处定义、其余引用 |
| C12 | `docs/modules/sfu-signaling.md:433` | 「无 RTCP 反馈」——**经核实仍准确**（SFU 未接 RTCP） | `grep -n 'rtcp\\|Rtcp' src/media/sfu.cpp` → **0 命中**（注意：`grep 'pli'` 会误命中 `explicit`，不能用含 PLI 的宽模式判定） | **不改**（列为已核实样本，避免误改） |

---

## 4. 待人工确认（不满足「可验证」门槛，禁止当结论使用）

| # | 事项 | 原因 |
|---|---|---|
| U1 | `README.md:319` / `docs/testing.md:11` 的 294/81/21 是否为当前值 | 需跑 `ctest --test-dir .build-bento-wsl -N \| tail -3` 实测；本次只读且未构建，`docs/reports/` 最新只有 278（更旧） |
| U2 | `docs/INDEX.md:117` 的 230/80/20 来自哪次构建 | 无采集 HEAD；与 README 矛盾但无法判定哪个「当时」正确 |
| U3 | `docs/modules/mcp.md` 中 `Application::Create`、`Registry::RegisterTool` 等是否真实存在 | 首次扫描只查 `include/`、`src/`，而 mcp 在顶层 `mcp/` 目录；`mcp/include/mcp/app/application.hpp:62` 确认 `class Application` 存在。**需按 `mcp/` 目录重跑符号校验后才可下结论** |
| U4 | `docs/replay-service.md:285/299` 的 `ReplayOptions::drop_wake_at`、`stop_at_seq` | `grep -rn 'drop_wake_at\|stop_at_seq' include/ src/` → 0 命中；可能是设计草案或名称已变，需人工确认 |
| U5 | `docs/modules/*.md` 66 篇中约 180 条「未实现/尚未落地」表述 | 多数是**准确的边界声明**（如 `sfu` 无 RTCP、`ws` 无 HTTP/2），不能批量判过时；需按模块逐个对照代码 |

---

## 5. 按模块汇总的清理工作量估计

| 模块 / 文件组 | 条目数 | 需改文件数 | 预估工作量 | 说明 |
|---|---:|---:|---|---|
| `important_docs/webRTC/`（01–08） | M1–M12 共 12 条 | 5 篇 | **3.0–4.0 人时** | 主要在 04（G7/G5 状态回填）、01（NACK/RTX/SRTP 段）、03/05/08（SRTCP 状态）；建议统一加「完成状态表」一次性收口 |
| `docs/INDEX.md` | M13 + S1–S5 共 6 条 | 1 篇 | **1.0–1.5 人时** | 统计数字改为脚本生成 + 状态列校正；是文档入口，优先级最高 |
| `docs/testing.md` + `README.md` | S6/S9 共 2 条 | 2 篇 | **0.5–1.0 人时**（含实测 `ctest -N`） | 需先获得一次可信实测值 |
| `docs/plans/`（16 篇） | S7/S8 + C3/C4/C7/C8 共 6 条 | 5 篇 | **1.0–1.5 人时** | 计划类文档建议统一加「历史/现行」标记，失效报告链接集中标注 |
| `docs/*.md` 历史文档 | C1/C2/C5/C6/C10 共 5 条 | 6 篇 | **1.0–1.5 人时** | 失效引用删除 + `network.md`/`sse.md` 归档 |
| `docs/modules/`（66 篇） | C9/C12 + U5 待核 | 2 篇确认 + 66 篇待核 | **1.0 人时**（已核部分）+ **4–6 人时**（全量「未实现」复核） | 已核 `sfu-signaling` 无误；其余「未实现」表述需逐篇验证，不建议批量改 |
| `important_docs/` 其他（platform_diff 等 77 篇） | 0 条确认过时 | 0 | **0**（仅 U3 一项待重跑） | 多为「待实现接口」的设计文档，自标日期，未发现与代码硬矛盾 |
| **合计** | **必须改 13 + 应改 9 + 可改 12 = 34 条** | **约 22 篇** | **约 8–12 人时（1–1.5 人日）** | 不含 U5 全量复核；若做全量复核再加 4–6 人时 |

### 优先级建议（按修复收益排序）

1. **P0（半天）**：`docs/INDEX.md` 统计与状态列（S1–S5、M13/M14）——文档唯一入口，错数字影响所有新读者。
2. **P0（半天）**：`important_docs/webRTC/04` 的 G7 状态（M1/M2/M11）——直接与已落地代码矛盾，会误导后续排期。
3. **P1（1 天）**：`webRTC/01`、`03`、`05`、`08` 的 NACK/SRTP/SRTCP 状态（M3–M10）。
4. **P2（半天）**：历史文档失效链接清理（C1–C9）与 `network.md`/`sse.md` 归档（C10）。

---

## 6. 复现说明

本报告所有命令均在真树根目录执行：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
# 文件数
ls docs/*.md | wc -l; ls docs/modules/*.md | wc -l; ls docs/reports/*.md | wc -l; ls docs/plans/*.md | wc -l
# G 系列落地
git log --oneline -1 -- include/go2cpp/media/rtcp_packet.hpp
git log --oneline -1 -- include/go2cpp/media/rtx.hpp
git log --oneline -1 -- src/media/srtp.cpp src/media/srtcp.cpp
# 符号/实现
grep -n 'class SrtpSession' include/go2cpp/media/srtp.hpp
grep -n 'padding\|csrc_count\|payload_bytes' include/go2cpp/media/rtp_packet.hpp
grep -rn 'srtp' src/media/*.cpp | wc -l
# 失效路径（逐个）
test -e docs/optimizations/numbers.md; echo $?
```

> 未使用的判定：任何没有「命令 + 结果」支撑的观察均已归入 §4「待人工确认」，未写入 §1–§3 结论。
