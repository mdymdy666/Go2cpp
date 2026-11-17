# 文档状态标签规范（2026-11-17，大任务 3 · T3.3）

> 目的：让每篇文档的「时效与权威性」一眼可见，避免把历史结论当现状。

## 1. 四类状态

| 标签 | 含义 | 位置 |
|---|---|---|
| **权威** | 当前有效、可作结论依据 | `docs/longrun/`（台账）、`docs/modules/`（模块契约）、`docs/reports/`（最新验收报告）、`docs/state-machines/` |
| **历史** | 已被取代或仅作快照，**不作结论依据** | `docs/history/`、根目录 stub |
| **计划** | 未完成的目标/路线 | `docs/plans/`、`docs/longrun/100-task3-plan.md` |
| **自动生成** | 脚本产物，禁止手改 | `docs/INDEX.generated.md`、`docs/DOC-INDEX.md` |

## 2. 书写约定

1. 每篇「历史」文档首行必须有：`> **状态：历史快照（YYYY-MM-DD），权威版本见 …**`；
2. 每篇「计划」文档首行必须有：`> **状态：计划（未完成）**`；
3. 自动生成文件首行必须有：`> **自动生成，勿手改；生成脚本：scripts/xxx.py**`；
4. 权威文档不强制标签，但必须能通过 `docs/INDEX.generated.md` 找到。

## 3. 执行机制

- 生成索引：`python3 scripts/gen_doc_index.py`（每次文档批量变更后跑）；
- 链接校验：`python3 scripts/check_doc_links.py`（CI 可接入）；
- 历史迁移：移到 `docs/history/` + 原路径 stub，并更新 `docs/history/README.md` 索引。
