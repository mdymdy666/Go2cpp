# Go2Cpp 文档索引

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `4f39aed`。
> 本文件是 `docs/` 的**入口索引**：按目录分类，每个目录一句话，关键文件给链接。
> 模块的逐行清单见 [`modules.md`](modules.md)；四维证据见
> [`longrun/30-module-matrix.md`](longrun/30-module-matrix.md)。

## 1. 目录地图

| 目录 | 一句话 | 入口 |
|---|---|---|
| `docs/longrun/` | **长任务运行态**：主计划、模块矩阵、进度流水、交接/检查点 | [`longrun/00-master-plan.md`](longrun/00-master-plan.md) |
| `docs/plans/` | **计划与需求基线**：抖音需求、九阶段后 TODO、强制达标计划、模块拆分 | [`plans/douyin-requirements-2026-11-30.md`](plans/douyin-requirements-2026-11-30.md) |
| `docs/reports/t3/` | **大任务 1 的验收报告**：终局报告、缺口审计、依赖分级、逐模块 8 节报告 | [`reports/t3/task1-final-2026-11-30.md`](reports/t3/task1-final-2026-11-30.md) |
| `docs/reports/split/` | **9 个 standalone 项目**的拆分与同步报告（json/hash/error/frame/net/concurrency/p2p/media/bento） | [`reports/split/stitch-whole-archive-2026-11-30.md`](reports/split/stitch-whole-archive-2026-11-30.md) |
| `docs/research/` | **工业库研究**：`<module>-industry.md`（对照实现/源码证据）、`<module>-gap.md`（差距） | [`research/`](research/) |
| `docs/modules/` | 模块级补充材料（非 8 节报告） | [`modules/`](modules/) |
| `docs/perf/` | 性能基准原始数据与复跑记录 | [`perf/`](perf/) |
| `docs/review/`、`docs/audit/` | 代码审查与审计记录 | [`review/`](review/)、[`audit/`](audit/) |

## 2. 关键文档（按用途）

### 2.1 上手与规范

| 主题 | 文件 |
|---|---|
| 新手入门 | [`getting_started.md`](getting_started.md) |
| 设计边界与取舍 | [`design.md`](design.md)、[`compatibility.md`](compatibility.md) |
| 扩展契约 | [`extensibility.md`](extensibility.md) |
| 测试地图与分层 | [`testing.md`](testing.md) |
| 性能台账（每项带命令/环境/日期） | [`metrics-ledger.md`](metrics-ledger.md) |
| API 变更记录 | [`API-CHANGELOG.md`](API-CHANGELOG.md) |
| 文档规范 | [`DOC-STANDARDS.md`](DOC-STANDARDS.md) |

### 2.2 长任务与验收

| 主题 | 文件 |
|---|---|
| 主计划（大任务 1–4 与口径） | [`longrun/00-master-plan.md`](longrun/00-master-plan.md) |
| 模块 × 四维矩阵（33 行） | [`longrun/30-module-matrix.md`](longrun/30-module-matrix.md) |
| 进度流水（按轮追加） | [`longrun/10-progress.md`](longrun/10-progress.md) |
| 恢复检查点（2026-11-30） | [`longrun/99-checkpoint-2026-11-30.md`](longrun/99-checkpoint-2026-11-30.md) |
| 终局报告（D2 9 项达标 + 未达标如实） | [`reports/t3/task1-final-2026-11-30.md`](reports/t3/task1-final-2026-11-30.md) |
| 缺口审计（6 必须修/10 可降级/11 待复核） | [`reports/t3/task1-gap-audit-2026-11-30.md`](reports/t3/task1-gap-audit-2026-11-30.md) |
| 依赖分级（CORE_ONLY 近零依赖） | [`reports/t3/dependencies-2026-11-30.md`](reports/t3/dependencies-2026-11-30.md) |
| 九阶段后 TODO（A 裁剪 / B 攻坚 / C 文档级 / D P1） | [`plans/todo-after-nine-stage-2026-11-30.md`](plans/todo-after-nine-stage-2026-11-30.md) |
| 强制达标计划（D1–D10 口径决策） | [`plans/task1-forced-completion-plan.md`](plans/task1-forced-completion-plan.md) |

### 2.3 应用示例

| 主题 | 文件 |
|---|---|
| 抖音需求基线（10 业务方面 + S1–S11 + UI 矩阵 + 数据契约） | [`plans/douyin-requirements-2026-11-30.md`](plans/douyin-requirements-2026-11-30.md) |
| 抖音使用说明（目录/构建/运行） | [`../user/modules/app/douyin/README.md`](../user/modules/app/douyin/README.md) |
| 抖音实现状态 | 见需求基线 §「本轮实现状态」 |

## 3. 时效约定

- **数字以最新报告为准**：`task1-final-2026-11-30.md` → `30-module-matrix.md` → 各
  `reports/t3/module/<m>.md`；旧报告保留历史值，不覆盖。
- **文件头标注**：`docs/reports/**` 与 `docs/research/**` 的文件头应有
  `> 时效：...` 一行（2026-11-30 起）；缺标注的视为待复核。
- **链接校验**：本次同步用 Python 脚本校验所有 Markdown 链接的目标存在；CI 中可复用
  `tools/` 下的文档检查脚本（如 `docs_consistency` 测试）。

## 4. 旧索引

`INDEX.md` 与 `INDEX.generated.md` 为历史自动索引，可能滞后；**以本文件为准**。
