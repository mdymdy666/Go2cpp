#!/usr/bin/env python3
"""examples 索引一致性校验（零依赖，仅标准库）。

校验对象：examples/README.md 的两节：
  1. 「## 单文件直编」：modules / titles / rows / cmds 四个计数必须相等；
  2. 「## 需要链接或平台依赖的示例」：表列目录必须等于
     examples/*/README.md 去掉「单文件直编」模块后的差集。

口径：
  modules : 表行指向、且 examples/<模块>/README.md 真实存在的模块数；
  titles  : 单文件直编节标题括号内用「/」分隔的模块数；
  rows    : 单文件直编表格数据行数（每行第一列形如 `模块/源文件.cpp`）；
  cmds    : 代码块中每条 `# 模块：...` 命令块数；
  direct  : 单文件直编模块数（= modules）；
  link    : 链接类表格的目录数；
  total   : examples/*/README.md 总数（direct + link 必须覆盖且不重叠）。

出现以下任一情况都以 exit 1 结束，并打印具体差集：
  - 缺少任一节标题；
  - 单文件直编节标题、表行、命令块三者集合不一致（有行无标题 / 有标题无行 /
    有行无命令 / 有命令无行），或任一名单内模块重复；
  - 表行指向的 examples/<模块>/README.md 或源文件不存在；
  - 某条命令块内没有 g++ / clang++；
  - 链接类表的目录集合与「全部 README 目录 − 单文件直编模块」不一致（缺/多）；
  - 链接类表格行不足 4 列或有空单元格；
  - direct + link 未覆盖全部 examples/*/README.md（重叠或遗漏）。

用法：
    python3 examples/check_index.py
退出码：0 一致；1 不一致。
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EXAMPLES = ROOT / "examples"
INDEX = EXAMPLES / "README.md"

TITLE_RE = re.compile(r"^##\s+单文件直编")
LINK_TITLE_RE = re.compile(r"^##\s+需要链接或平台依赖的示例")
HEADING_RE = re.compile(r"^#{2,3}\s")
FENCE_RE = re.compile(r"^\s*```")
CMD_RE = re.compile(r"^#\s*([A-Za-z0-9_]+)\s*[：:]")
ROW_RE = re.compile(r"^\|\s*`([^`]+)`")


def split_section(lines, title_re):
    """返回 (标题行, 本节行列表)；找不到标题返回 (None, [])。"""
    start = None
    for i, line in enumerate(lines):
        if title_re.match(line):
            start = i
            break
    if start is None:
        return None, []

    in_fence = False
    end = len(lines)
    for j in range(start + 1, len(lines)):
        stripped = lines[j].strip()
        if stripped.startswith("```"):
            in_fence = not in_fence
            continue
        if not in_fence and HEADING_RE.match(lines[j]):
            end = j
            break
    return lines[start], lines[start:end]


def parse_titles(heading):
    """解析标题括号内的模块清单，按「/」拆分。"""
    match = re.search(r"[（(]([^）)]*)[）)]", heading)
    if not match:
        return []
    return [part.strip() for part in match.group(1).split("/") if part.strip()]


def parse_rows(section):
    """解析表格数据行，返回 [(模块名, 相对 examples/ 的路径)]。"""
    rows = []
    for line in section:
        stripped = line.lstrip()
        if not stripped.startswith("|"):
            continue
        match = ROW_RE.match(stripped)
        if not match:
            continue  # 表头「| 示例 |」与分隔行「| --- |」
        rel_path = match.group(1).strip()
        rows.append((rel_path.split("/")[0], rel_path))
    return rows


def parse_link_rows(section):
    """解析链接类表格，返回 [(目录名, 单元格列表)]。"""
    rows = []
    for line in section:
        stripped = line.lstrip()
        if not stripped.startswith("|"):
            continue
        match = ROW_RE.match(stripped)
        if not match:
            continue
        directory = match.group(1).strip().rstrip("/")
        cells = [cell.strip() for cell in stripped.strip().strip("|").split("|")]
        rows.append((directory, cells))
    return rows


def parse_cmds(section):
    """按 `# 模块：` 注释切分代码块，返回 [(模块名, 块内是否含编译命令)]。"""
    cmds = []
    in_fence = False
    current = None
    body = []

    def flush():
        nonlocal current
        if current is None:
            return
        text = "\n".join(body)
        has_compile = ("g++" in text) or ("clang++" in text)
        cmds.append((current, has_compile))
        current = None
        body.clear()

    for line in section:
        if FENCE_RE.match(line):
            in_fence = not in_fence
            if not in_fence:
                flush()
            continue
        if not in_fence:
            continue
        match = CMD_RE.match(line)
        if match:
            flush()
            current = match.group(1)
            body.append(line)
        elif current is not None:
            body.append(line)
    flush()
    return cmds


def duplicates(items):
    seen = set()
    dups = []
    for item in items:
        if item in seen and item not in dups:
            dups.append(item)
        seen.add(item)
    return dups


def order_diff(left, right):
    """left 中有、right 中没有的项，保持 left 的原始顺序。"""
    right_set = set(right)
    return [item for item in left if item not in right_set]


def main():
    if not INDEX.is_file():
        print("FAIL 缺少 examples/README.md")
        return 1

    lines = INDEX.read_text(encoding="utf-8").splitlines()

    heading, section = split_section(lines, TITLE_RE)
    if heading is None:
        print("FAIL 找不到 '## 单文件直编' 小节")
        return 1

    link_heading, link_section = split_section(lines, LINK_TITLE_RE)
    if link_heading is None:
        print("FAIL 找不到 '## 需要链接或平台依赖的示例' 小节")
        return 1

    titles = parse_titles(heading)
    rows = parse_rows(section)
    cmds = parse_cmds(section)
    link_rows = parse_link_rows(link_section)

    row_mods = [mod for mod, _ in rows]
    cmd_mods = [mod for mod, _ in cmds]
    link_mods = [mod for mod, _ in link_rows]

    index_readmes = sorted(path.parent.name for path in EXAMPLES.glob("*/README.md"))
    readme_set = set(index_readmes)

    # 模块数只统计「表行指向、且 README 真实存在」的模块，缺失项单独报错。
    modules = [mod for mod in row_mods if mod in readme_set]

    # 链接类应为「全部顶层 README − 单文件直编模块」，顺序按目录名排序。
    expected_link = [mod for mod in index_readmes if mod not in set(row_mods)]

    problems = []

    for label, items in (("标题", titles), ("表行", row_mods), ("命令块", cmd_mods)):
        dups = duplicates(items)
        if dups:
            problems.append(f"{label}重复: " + ", ".join(dups))

    missing_titles = order_diff(row_mods, titles)
    if missing_titles:
        problems.append("有行无标题: " + ", ".join(missing_titles))

    extra_titles = order_diff(titles, row_mods)
    if extra_titles:
        problems.append("有标题无行: " + ", ".join(extra_titles))

    missing_cmds = order_diff(row_mods, cmd_mods)
    if missing_cmds:
        problems.append("有行无命令: " + ", ".join(missing_cmds))

    extra_cmds = order_diff(cmd_mods, row_mods)
    if extra_cmds:
        problems.append("有命令无行: " + ", ".join(extra_cmds))

    no_readme = [mod for mod in row_mods if mod not in readme_set]
    if no_readme:
        problems.append("表行指向的模块缺 README: " + ", ".join(no_readme))

    missing_src = [rel for _, rel in rows if not (EXAMPLES / rel).is_file()]
    if missing_src:
        problems.append("表行指向的源文件不存在: " + ", ".join(missing_src))

    no_compile = [mod for mod, ok in cmds if not ok]
    if no_compile:
        problems.append("命令块内无编译命令: " + ", ".join(no_compile))

    link_dups = duplicates(link_mods)
    if link_dups:
        problems.append("链接类目录重复: " + ", ".join(link_dups))

    link_missing = order_diff(expected_link, link_mods)
    if link_missing:
        problems.append("链接类缺少示例: " + ", ".join(link_missing))

    link_extra = order_diff(link_mods, expected_link)
    if link_extra:
        problems.append("链接类多出示例: " + ", ".join(link_extra))

    link_no_readme = [mod for mod in link_mods if mod not in readme_set]
    if link_no_readme:
        problems.append("链接类目录缺 README: " + ", ".join(link_no_readme))

    bad_cells = [
        mod
        for mod, cells in link_rows
        if len(cells) < 4 or any(not cell for cell in cells)
    ]
    if bad_cells:
        problems.append("链接类表格列不足（需目录/用途/构建方式/README）: " + ", ".join(bad_cells))

    uncovered = [
        mod for mod in index_readmes if mod not in set(row_mods) and mod not in set(link_mods)
    ]
    overlap = [mod for mod in link_mods if mod in set(row_mods)]
    if uncovered or overlap:
        detail = []
        if uncovered:
            detail.append("未覆盖: " + ", ".join(uncovered))
        if overlap:
            detail.append("重复分类: " + ", ".join(overlap))
        problems.append("direct/link 未覆盖全部 README（" + "；".join(detail) + "）")

    counts = (
        f"modules={len(modules)} titles={len(titles)} "
        f"rows={len(rows)} cmds={len(cmds)}"
    )

    print(f"examples 索引校验: {INDEX.relative_to(ROOT)}")
    print(
        f"  examples/*/README.md: {len(index_readmes)} 个；"
        f"单文件直编 {len(set(row_mods))} + 链接类 {len(set(link_mods))}"
    )
    print(f"  单文件直编: {counts}")
    print(f"  链接类: rows={len(link_rows)} expected={len(expected_link)}")
    print()

    if problems:
        print(f"FAIL 索引不一致（{len(problems)} 类问题）")
        for problem in problems:
            print("  - " + problem)
        return 1

    if not (len(titles) == len(rows) == len(cmd_mods) == len(modules)):
        print("FAIL 单文件直编计数不一致")
        return 1

    if len(set(link_mods)) != len(expected_link):
        print("FAIL 链接类计数不一致")
        return 1

    print(
        f"OK direct={len(modules)} link={len(link_mods)} "
        f"total={len(index_readmes)}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
