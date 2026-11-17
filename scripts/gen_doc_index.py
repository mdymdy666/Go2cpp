#!/usr/bin/env python3
"""生成 docs/INDEX.generated.md：目录统计 + 权威入口 + HEAD + 日期（自动生成，勿手改）。"""
import datetime
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DOCS = ROOT / "docs"


def head_hash():
    try:
        out = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--short", "HEAD"],
                             capture_output=True, text=True, timeout=30)
        return out.stdout.strip() or "unknown"
    except Exception:
        return "unknown"


def main() -> None:
    files = list(DOCS.rglob("*.md"))
    by_top = {}
    for p in files:
        rel = p.relative_to(DOCS)
        top = rel.parts[0] if len(rel.parts) > 1 else "<root>"
        by_top[top] = by_top.get(top, 0) + 1
    lines = [
        "# Go2Cpp 文档索引（自动生成）",
        "",
        f"> 生成时间：{datetime.date.today().isoformat()}；HEAD：`{head_hash()}`；",
        f"> 文档总数：**{len(files)}** 个 `.md`。",
        "> **本文件由 `scripts/gen_doc_index.py` 生成，禁止手改**；手工索引见 `docs/INDEX.md`。",
        "",
        "## 权威入口",
        "",
        "| 类别 | 路径 |",
        "|---|---|",
        "| 长任务台账 | `docs/longrun/`（97-final-plan / 99-handoff-full / 100-task3-plan / 90-checkpoint / 10-progress） |",
        "| 验收报告 | `docs/reports/` |",
        "| 模块文档 | `docs/modules/` |",
        "| 历史快照（非权威） | `docs/history/` |",
        "| 状态机 | `docs/state-machines/` |",
        "",
        "## 目录统计",
        "",
        "| 目录 | 文档数 |",
        "|---|---:|",
    ]
    for k in sorted(by_top, key=lambda x: (-by_top[x], x)):
        lines.append(f"| `{k}` | {by_top[k]} |")
    lines += ["", "## 文档状态标签规范", "",
              "- **权威**：`docs/longrun/`、`docs/modules/`、`docs/reports/`（最新验收）、`docs/state-machines/`；",
              "- **历史**：`docs/history/` 与根目录 stub——不作结论依据；",
              "- **计划**：`docs/plans/`、`docs/longrun/100-task3-plan.md`——未完成态；",
              "- **自动生成**：本文件、`docs/INDEX.generated.md`——脚本产物，勿手改。", ""]
    target = DOCS / "INDEX.generated.md"
    target.write_text("\n".join(lines), encoding="utf-8", newline="\n")
    print("wrote", target, "docs:", len(files))


if __name__ == "__main__":
    main()
