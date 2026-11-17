#!/usr/bin/env python3
"""检查 docs/**/*.md 中的本地 Markdown 链接（只查文件类目标，过滤代码误报）。"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1] / "docs"
LINK = re.compile(r'\[[^\]]*\]\(([^)\s]+)')
SUFFIXES = (".md", ".cpp", ".hpp", ".h", ".c", ".sh", ".png", ".jpg", ".svg", ".json", ".txt")
missing = []
checked = 0
for md in ROOT.rglob("*.md"):
    text = md.read_text(encoding="utf-8", errors="replace")
    for m in LINK.finditer(text):
        target = m.group(1)
        if target.startswith(("http://", "https://", "mailto:", "#")):
            continue
        if not target.endswith(SUFFIXES) and "/" not in target:
            continue
        checked += 1
        path = (md.parent / target).resolve()
        if not path.exists():
            missing.append(f"{md.relative_to(ROOT.parent)} -> {target}")
print(f"links_checked={checked} missing={len(missing)}")
for item in missing[:80]:
    print("MISSING", item)
sys.exit(1 if missing else 0)
