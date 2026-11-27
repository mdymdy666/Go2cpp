#!/usr/bin/env python3
"""D10 采集统计：p50/p99 跨轮 CV（LevelDB/db_bench 口径）。

用法：
  python3 tests/bench/c_close_collect.py <module> <logdir> [prefix]
  module ∈ distributed / storage / platform
  prefix 默认 "<module>_r"，例如 platform 非隔离组用 "platform_free_r"。

日志约定：<dir>/<prefix>{1..5}.log，每轮一个进程。
- distributed: "RESULT distributed <case> n=.. mean_ns=.. p50_ns=.. p95_ns=.. p99_ns=.."
- storage:     "RESULT storage <case> n=.. mean_ns=.. p50_ns=.. p99_ns=.."
- platform:    "RESULT platform <case> iters=.. median_ns=.. min_ns=.. cv_pct=.."
统计：逐 case 取每轮 p50（platform 取 median_ns），跨轮 median、CV（总体标准差/均值），
p99 跨轮 min-max。CV 是**跨 5 个进程**的离散度，不是轮内 sample 的 CV。
"""

import glob
import os
import re
import statistics
import sys

NUM = r"[\d.]+"
PATTERNS = {
    "distributed": re.compile(
        rf"RESULT distributed (?P<case>.+?) n=(?P<n>\d+)\s+mean_ns=\s*(?P<mean>{NUM}) "
        rf"p50_ns=\s*(?P<p50>{NUM}) p95_ns=\s*(?P<p95>{NUM}) p99_ns=\s*(?P<p99>{NUM})"
    ),
    "storage": re.compile(
        rf"RESULT storage (?P<case>.+?) n=(?P<n>\d+)\s+mean_ns=\s*(?P<mean>{NUM}) "
        rf"p50_ns=\s*(?P<p50>{NUM}) p99_ns=\s*(?P<p99>{NUM})"
    ),
    "platform": re.compile(
        rf"RESULT platform (?P<case>\S+) iters=(?P<n>\d+) median_ns=\s*(?P<p50>{NUM}) "
        rf"min_ns=\s*(?P<min>{NUM}) cv_pct=\s*(?P<cv>{NUM})"
    ),
}


def cv_percent(values):
    mean = statistics.fmean(values)
    return statistics.pstdev(values) / mean * 100.0 if mean else 0.0


def load(module, logdir, prefix):
    pattern = PATTERNS[module]
    rounds = sorted(glob.glob(os.path.join(logdir, f"{prefix}*.log")))
    if not rounds:
        raise SystemExit(f"没有日志: {logdir}/{prefix}*.log")
    series = {}
    for path in rounds:
        with open(path, encoding="utf-8", errors="replace") as handle:
            for line in handle:
                match = pattern.search(line)
                if not match:
                    continue
                row = match.groupdict()
                case = row["case"].strip()
                series.setdefault(case, {"n": int(row["n"]), "p50": [], "p99": []})
                series[case]["p50"].append(float(row["p50"]))
                if row.get("p99"):
                    series[case]["p99"].append(float(row["p99"]))
    return series, len(rounds)


def main():
    if len(sys.argv) not in (3, 4) or sys.argv[1] not in PATTERNS:
        raise SystemExit(__doc__)
    module, logdir = sys.argv[1], sys.argv[2]
    prefix = sys.argv[3] if len(sys.argv) == 4 else f"{module}_r"
    series, rounds = load(module, logdir, prefix)
    print(f"# {module} ({prefix}*): {rounds} rounds（p50 跨轮 CV）\n")
    print("| case | n/轮 | 5 轮 p50/median (ns) | 跨轮 median | CV | p99 min–max |")
    print("|---|---|---|---|---|---|")
    for case, data in series.items():
        p50 = data["p50"]
        p99 = data["p99"]
        p99_text = f"{min(p99):.1f}–{max(p99):.1f}" if p99 else "-"
        values = "/".join(f"{v:.2f}" for v in p50)
        print(
            f"| {case} | {data['n']} | {values} | {statistics.median(p50):.2f} | "
            f"**{cv_percent(p50):.2f}%** | {p99_text} |"
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
