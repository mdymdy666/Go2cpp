# T3.1 文档审计（2026-11-17，大任务 3 · 文档同步）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 方法：脚本扫描 `docs/**/*.md`（468 个）——按目录统计、历史/日期候选识别、
> 根目录文件被引用次数（文件名在全部文档中出现次数，粗略）。只读，不改文件。

## 1. 规模现状

| 目录 | md 数 | 说明 |
|---|---:|---|
| `docs/reports/` | 163 | 验收/审计/基准报告；含 40+ 时间戳报告 |
| `docs/` 根目录 | 82 | **维护负担最大**：主题指南 + 历史文档混杂 |
| `docs/modules/` | 66 | 模块文档（权威） |
| `docs/audit/` | 37 | A4 审计记录 |
| `docs/exam/` | 26 | 考试/教程类，非工程文档 |
| `docs/review/` | 24 | 评审记录 |
| `docs/state-machines/` | 19 | 状态机（权威） |
| `docs/longrun/` | 17 | 长任务台账（权威） |
| `docs/plans/` | 16 | 计划草稿 |
| `docs/research/` | 11 | 调研 |
| `docs/perf/` | 5 | 性能分析 |
| `docs/prompts/` | 2 | 提示词模板 |

## 2. 历史候选（60 个，文件名含日期或 HANDOFF/NEXT-STEPS/PROGRESS）

已被 `docs/longrun/99-handoff-full.md`、`97-final-plan.md`、`100-task3-plan.md` 取代的：
- `docs/HANDOFF.md`（refs=20）、`HANDOFF-2026-11-08.md`（refs=5）、`NEXT-STEPS.md`（refs=19）、
  `PROGRESS-ROUND2.md`（refs=3）、`plans/project-cognition-2026-11-08.md`、
  `prompts/handoff-next-agent.md`；
- `docs/reports/2026-10-30-*`、`2026-10-31-*`、`2026-11-01-*`、`2026-11-04-*`、`2026-11-05-*`
  共 40+ 个时间戳报告（部分仍被引用：`final-gate*`、`sanitizer-2026-11-04`、`soak-2026-11-04` 等）。

## 3. 根目录 82 个文件的分层建议

| 类别 | 例子（refs） | 建议 |
|---|---|---|
| **权威主题指南**（保留在根目录） | `design.md`(56)、`network.md`(108)、`scheduler.md`(42)、`testing.md`(61)、`modules.md`(45)、`configuration.md`(32)、`metrics-ledger.md`(41)、`performance.md`(34) | 保留；补「状态标签 + 最后核对 HEAD」 |
| **模块指南**（与 `docs/modules/` 重叠） | `logging.md`、`sse.md`(32)、`websocket.md`、`quic.md`、`replay-service.md`、`timer_usage.md`、`fiber_guide.md`、`cli.md`、`compatibility.md` | 评估：内容并入 `docs/modules/<模块>.md` 或保留为「教程」并在 modules.md 索引 |
| **历史/HANDOFF** | `HANDOFF.md`、`HANDOFF-2026-11-08.md`、`NEXT-STEPS.md`、`PROGRESS-ROUND2.md`、`AGENT-HANDOFF.md`(15) | **移 `docs/history/`** + 更新引用（99-handoff 为唯一权威） |
| **日期型审计**（含过时结论） | `bug-report-2026-10-20.md`、`module-audit-2026-10-20.md`(26)、`test-audit-2026-10-21.md`(9)、`performance-baseline-2026-10-19.md`(12)、`state_machine_audit_2026-10-18.md`(3)、`concurrency_audit_2026-10-18.md`(5)、`gmp-vs-thread-epoll-2026-10-18.md`(8) | 移 `docs/history/`；其仍有效的结论并入对应权威文档 |
| **零引用** | `agent-isolation.md`(0) | 检查内容后删除或合并 |
| **INDEX/导航** | `INDEX.md`(29) | 由脚本重新生成（T3.3） |

## 4. 执行计划（T3.2，分 3 批）

| 批 | 内容 | 验收 |
|---|---|---|
| B1 | 建 `docs/history/` + `README.md`（说明：历史快照，不作权威）；把 HANDOFF/NEXT-STEPS/PROGRESS-ROUND2/日期型审计移入 | 移动后 `grep -rn` 无失效链接（脚本校验） |
| B2 | 模块指南与 `docs/modules/` 重叠的处理：逐篇判定「合并 / 保留教程」，更新 `modules.md` 索引 | 每篇有处置记录（合并/保留+理由） |
| B3 | 零引用文件处理 + `INDEX.md` 脚本重生成 + 文档头部状态标签规范 | `INDEX.md` 与仓库一致；脚本可复跑 |

## 5. 下一步

1. 收 T1.1（默认配置）与 T2.1（API 面）两个审计结果；
2. 按 B1 → B2 → B3 执行 T3.2（每批一个 commit）；
3. 失效链接校验脚本（T3.3 一并落地）。
