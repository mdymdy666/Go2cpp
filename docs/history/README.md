# docs/history/：历史快照索引

> **定位**：历史文档的归档区，**不作为权威**。权威来源：
> - 长任务台账：`docs/longrun/`（97-final-plan / 99-handoff-full / 100-task3-plan / 90-checkpoint / 10-progress）
> - 验收报告：`docs/reports/`
> - 模块文档：`docs/modules/`
>
> 迁移规则（2026-11-17，T3.2 B1）：根目录历史文档移入本目录，原路径保留 **stub** 以兼容旧链接。

| 文件 | 原路径 | 说明 |
|---|---|---|
| HANDOFF.md | docs/HANDOFF.md | 旧交接文档（已被 99-handoff-full 取代） |
| HANDOFF-2026-11-08.md | docs/HANDOFF-2026-11-08.md | 2026-11-08 交接 |
| NEXT-STEPS.md | docs/NEXT-STEPS.md | 旧下一步清单 |
| PROGRESS-ROUND2.md | docs/PROGRESS-ROUND2.md | 第二轮进度 |
| AGENT-HANDOFF.md | docs/AGENT-HANDOFF.md | agent 交接说明 |
| bug-report-2026-10-20.md | docs/bug-report-2026-10-20.md | 2026-10-20 bug 报告 |
| module-audit-2026-10-20.md | docs/module-audit-2026-10-20.md | 2026-10-20 模块审计 |
| test-audit-2026-10-21.md | docs/test-audit-2026-10-21.md | 2026-10-21 测试审计 |
| performance-baseline-2026-10-19.md | docs/performance-baseline-2026-10-19.md | 2026-10-19 性能基线 |
| state_machine_audit_2026-10-18.md | docs/state_machine_audit_2026-10-18.md | 2026-10-18 状态机审计 |
| concurrency_audit_2026-10-18.md | docs/concurrency_audit_2026-10-18.md | 2026-10-18 并发审计 |
| gmp-vs-thread-epoll-2026-10-18.md | docs/gmp-vs-thread-epoll-2026-10-18.md | 2026-10-18 GMP 对比 |
| project-cognition-2026-11-08.md | docs/plans/project-cognition-2026-11-08.md | 项目认知快照 |
| handoff-next-agent.md | docs/prompts/handoff-next-agent.md | 交接提示词 |

## T3.2 B2 增补（2026-11-17）

已合并至 `docs/modules/` 的根目录文档（原路径保留 stub）：

| 文件 | 权威模块文档 |
|---|---|
| logging.md | modules/logging.md |
| network.md | modules/network.md |
| cli.md | modules/tools.md |
| channel-hang.md | modules/context-channel.md |
| concurrency-5rounds.md | modules/context-channel.md |
| concurrency-baseline.md | modules/context-channel.md |
| concurrency-park-points.md | modules/sync.md |
| configuration.md | modules/config.md |
| correctness_audit.md | modules/sync.md |
| debug-overhead.md | modules/debug.md |
| debug-reliability.md | modules/debug.md |
| diagnostic-channel.md | modules/debug.md |
| persistence-benchmark.md | modules/persistence.md |
