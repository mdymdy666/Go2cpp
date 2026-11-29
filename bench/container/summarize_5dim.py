#!/usr/bin/env python3
"""汇总 bench_5dim 的 5 轮日志：中位 / CV（总体标准差÷均值）/ unified÷std 比值。

输入：run_5dim.sh 产出的日志（ROUND / RESULT / SPACE 行）。
输出：可直接粘进 docs/reports/t3/module/container.md 的 markdown 表。

用法：python3 bench/container/summarize_5dim.py .build-5dim/5dim.log
"""

import re
import statistics
import sys
from collections import defaultdict

DIMS = [
    ("find_hit", "find 命中（findshuf）"),
    ("find_miss", "find 未命中"),
    ("insert_res", "insert（reserve）"),
    ("insert_grow", "insert（不 reserve，含扩容）"),
    ("erase_key", "erase(key)"),
    ("erase_iter", "erase(iterator)"),
    ("iterate", "iterate（ns/元素）"),
]
SIZES = [1000, 10000, 100000, 1000000]

ROUND_RE = re.compile(r"^ROUND (\d+) load=([\d.]+)")
RESULT_RE = re.compile(r"^RESULT (unified|std)_(\d+)_([a-z_]+) ([\d.]+)")
SPACE_RE = re.compile(
    r"^SPACE (unified|std)_(\d+) sizeof=(\d+) rss_kb=(-?\d+) heap=(\d+) per_elem=(-?\d+)"
)


def cv(values):
    mean = statistics.fmean(values)
    return 0.0 if mean == 0 else statistics.pstdev(values) / mean * 100.0


def median(values):
    return statistics.median(values)


def fmt_ratio(u, s):
    return f"{u / s:.2f}×" if s else "-"


def main(path):
    results = defaultdict(list)  # (tag, n, dim) -> [values]
    space = defaultdict(list)  # (tag, n) -> [(rss_kb, heap, per_elem)]
    loads = []
    with open(path, encoding="utf-8") as fh:
        for line in fh:
            line = line.strip()
            m = ROUND_RE.match(line)
            if m:
                loads.append(m.group(2))
                continue
            m = RESULT_RE.match(line)
            if m:
                results[(m.group(1), int(m.group(2)), m.group(3))].append(float(m.group(4)))
                continue
            m = SPACE_RE.match(line)
            if m:
                space[(m.group(1), int(m.group(2)))].append(
                    (int(m.group(4)), int(m.group(5)), int(m.group(6)))
                )

    rounds = len(loads)
    print(f"# 五维对标汇总（{rounds} 轮，loadavg={', '.join(loads)}）\n")

    # ---- 表 1：比值（unified/std），格内附 CV ----
    print("## 表 1 比值（unified ÷ std，括号 = 两容器 5 轮 CV）\n")
    header = "| 维度 | " + " | ".join(f"{n:,}" for n in SIZES) + " |"
    print(header)
    print("|---|" + "---|" * len(SIZES))
    for dim, label in DIMS:
        cells = []
        for n in SIZES:
            u = results.get(("unified", n, dim), [])
            s = results.get(("std", n, dim), [])
            if len(u) < rounds or len(s) < rounds:
                cells.append("缺失")
                continue
            ratio = median(u) / median(s)
            flag = " ❌" if ratio > 1.1 else ""
            cells.append(
                f"{ratio:.2f}×{flag} (CV {cv(u):.1f}%/{cv(s):.1f}%)"
            )
        print(f"| {label} | " + " | ".join(cells) + " |")

    # ---- 表 2：绝对 ns/op 中位 ----
    print("\n## 表 2 绝对中位（ns/op，空间为 B/元素）\n")
    print("| n | 维度 | unified | std | 比值 | CV unified | CV std |")
    print("|---|---|---|---|---|---|---|")
    for n in SIZES:
        for dim, label in DIMS:
            u = results.get(("unified", n, dim), [])
            s = results.get(("std", n, dim), [])
            if len(u) < rounds or len(s) < rounds:
                continue
            print(
                f"| {n:,} | {label} | {median(u):.3f} | {median(s):.3f} | "
                f"{fmt_ratio(median(u), median(s))} | {cv(u):.1f}% | {cv(s):.1f}% |"
            )
        su = space.get(("unified", n), [])
        ss = space.get(("std", n), [])
        if len(su) >= rounds and len(ss) >= rounds:
            pu = median([x[2] for x in su])
            ps = median([x[2] for x in ss])
            print(
                f"| {n:,} | 空间（RSS） | {pu} | {ps} | "
                f"{fmt_ratio(pu, ps)} | - | - |"
            )

    # ---- 表 3：空间明细（RSS / heap / sizeof）----
    print("\n## 表 3 空间明细（5 轮中位）\n")
    print("| n | unified RSS KB | std RSS KB | unified heap B | std heap B | RSS B/elem | heap B/elem |")
    print("|---|---|---|---|---|---|---|")
    for n in SIZES:
        su = space.get(("unified", n), [])
        ss = space.get(("std", n), [])
        if len(su) < rounds or len(ss) < rounds:
            continue
        ru = median([x[0] for x in su])
        rs = median([x[0] for x in ss])
        hu = median([x[1] for x in su])
        hs = median([x[1] for x in ss])
        print(
            f"| {n:,} | {ru} | {rs} | {hu} | {hs} | "
            f"{ru * 1024 // n} / {rs * 1024 // n} | {hu // n} / {hs // n} |"
        )

    # ---- 超 1.1× 维（如实标红）----
    print("\n## 超 1.1× 维度（如实标红，不隐藏）\n")
    bad = []
    for dim, label in DIMS:
        for n in SIZES:
            u = results.get(("unified", n, dim), [])
            s = results.get(("std", n, dim), [])
            if len(u) < rounds or len(s) < rounds:
                continue
            ratio = median(u) / median(s)
            if ratio > 1.1:
                bad.append(f"{label} @ {n:,}: {ratio:.2f}×")
    print("\n".join(f"- {x}" for x in bad) if bad else "- 无（全部 ≤1.1×）")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else ".build-5dim/5dim.log")
