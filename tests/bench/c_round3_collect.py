#!/usr/bin/env python3
"""D10-R3 统计：distributed 7 项 warm/cold 各 5 轮的 ops/s、p50、CV。

用法：python3 tests/bench/c_round3_collect.py <results_dir>
输入：<results_dir>/<case>_<mode>_r<N>.log 中的 `RESULT distributed` 行。
口径：ops/s = 1e9 / mean_ns；CV = 总体标准差/均值（与 c_round2_collect.py 一致）。
"""
import glob
import os
import re
import statistics
import sys

RX = re.compile(
    r"^RESULT distributed\s+(\S+)\s+n=(\d+)\s+mean_ns=([\d.]+)\s+"
    r"p50_ns=([\d.]+)\s+p95_ns=([\d.]+)\s+p99_ns=([\d.]+)")


def cv(values):
    return statistics.pstdev(values) / statistics.fmean(values) * 100.0


def load_loadavg(root):
    path = os.path.join(root, "loadavg.txt")
    values = []
    if os.path.exists(path):
        with open(path, encoding="utf-8", errors="replace") as fh:
            for line in fh:
                parts = line.split()
                if len(parts) >= 4:
                    values.append(float(parts[3]))
    return values


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else ".build-cc3/results/round3"
    groups = {}
    for path in sorted(glob.glob(os.path.join(root, "*_r*.log"))):
        base = os.path.basename(path)[:-4]
        try:
            case, mode, tag = base.rsplit("_", 2)
            round_index = int(tag[1:])
        except (ValueError, IndexError):
            continue
        with open(path, encoding="utf-8", errors="replace") as fh:
            for line in fh:
                match = RX.match(line)
                if match:
                    groups.setdefault((case, mode), []).append(
                        dict(round=round_index, n=int(match.group(2)),
                             mean=float(match.group(3)), p50=float(match.group(4))))
                    break

    print("| case | mode | 5 轮 ops/s | median | CV | p50 median ns | <5% |")
    print("|---|---|---|---|---|---|---|")
    summary = {}
    for (case, mode) in sorted(groups):
        rounds = sorted(groups[(case, mode)], key=lambda item: item["round"])
        if len(rounds) != 5:
            print(f"| {case} | {mode} | MISSING {len(rounds)}/5 | - | - | - | - |")
            continue
        ops = [1e9 / item["mean"] for item in rounds]
        p50s = [item["p50"] for item in rounds]
        c = cv(ops)
        ok = c < 5.0
        summary[(case, mode)] = (c, ok)
        print(f"| {case} | {mode} | " + "/".join(f"{v:.0f}" for v in ops) +
              f" | {statistics.median(ops):.0f} | {c:.2f}% | "
              f"{statistics.median(p50s):.1f} | {'PASS' if ok else 'FAIL'} |")

    loads = load_loadavg(root)
    if loads:
        print(f"\nloadavg: min={min(loads):.2f} max={max(loads):.2f} "
              f"median={statistics.median(loads):.2f} n={len(loads)}")
    warm = [v for (case, mode), v in summary.items() if mode == "warm"]
    cold = [v for (case, mode), v in summary.items() if mode == "cold"]
    print(f"warm PASS={sum(1 for _, ok in warm if ok)}/{len(warm)}  "
          f"cold PASS={sum(1 for _, ok in cold if ok)}/{len(cold)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
