#!/usr/bin/env python3
"""D10 round2 统计：distributed 吞吐 CV（5 轮）、storage best-of-N（10 轮）。

用法：
  python3 tests/bench/c_round2_collect.py distributed <results_dir>
  python3 tests/bench/c_round2_collect.py storage     <results_dir>

口径：
  - distributed: ops/s = 1e9 / mean_ns（bench 的 mean = 总耗时/迭代数），
    5 轮 ops/s 的总体标准差/均值；p50 仅作参考不判达标。
  - storage: 10 轮 mean_ns；报 median / min / CV_all10 /
    CV_min5（滑动 5 轮窗口 min 的 CV，6 个窗口，best-of-5 可复现性）/
    CV_median5（滑动 5 轮窗口中位数的 CV）/ 分半 min 与 median 相对差。
"""
import glob
import os
import re
import statistics
import sys


def cv(values):
    m = statistics.fmean(values)
    return statistics.pstdev(values) / m * 100.0


def sliding(values, k, fn):
    return [fn(values[i:i + k]) for i in range(0, len(values) - k + 1)]


def parse_distributed(path):
    out = {}
    rx = re.compile(
        r"^RESULT distributed\s+(\S+)\s+n=(\d+)\s+mean_ns=([\d.]+)\s+"
        r"p50_ns=([\d.]+)\s+p95_ns=([\d.]+)\s+p99_ns=([\d.]+)")
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            m = rx.match(line)
            if m:
                out[m.group(1)] = dict(n=int(m.group(2)),
                                       mean=float(m.group(3)),
                                       p50=float(m.group(4)))
    return out


def parse_storage(path):
    out = {}
    rx = re.compile(r"^RESULT storage\s+(.+?)\s+n=\s*(\d+)\s+mean_ns=\s*([\d.]+)"
                    r"\s+p50_ns=\s*([\d.]+)")
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            m = rx.match(line)
            if m:
                out[m.group(1).strip()] = dict(n=int(m.group(2)),
                                               mean=float(m.group(3)),
                                               p50=float(m.group(4)))
    return out


def report_distributed(d):
    files = sorted(glob.glob(os.path.join(d, "distributed_r*.log")))
    rounds = [parse_distributed(f) for f in files]
    print(f"# distributed rounds={len(files)}")
    if not rounds:
        return 1
    names = [k for k in rounds[0] if all(k in r for r in rounds)]
    print(f"{'case':<34} {'ops/s(5轮)':<46} {'CV%':>7}  {'p50CV%':>7}  verdict")
    for name in names:
        ops = [1e9 / r[name]["mean"] for r in rounds]
        p50s = [r[name]["p50"] for r in rounds]
        c = cv(ops)
        print(f"{name:<34} " + "/".join(f"{v:.0f}" for v in ops) +
              f"  {c:7.2f}  {cv(p50s):7.2f}  " +
              ("PASS" if c < 5.0 else "FAIL"))
    return 0


def report_storage(d):
    files = sorted(glob.glob(os.path.join(d, "storage_r*.log")))
    rounds = [parse_storage(f) for f in files]
    print(f"# storage rounds={len(files)}")
    if not rounds:
        return 1
    names = [k for k in rounds[0] if all(k in r for r in rounds)]
    print(f"{'layer':<40} {'stat':<5} {'median':>9} {'min':>9} {'CV_all':>7} "
          f"{'CV_min5':>8} {'CV_med5':>8}  verdict")
    for name in names:
        for key in ("mean", "p50"):
            vals = [r[name][key] for r in rounds]
            med, mn = statistics.median(vals), min(vals)
            c_all = cv(vals)
            if len(vals) >= 5:
                c_min5 = cv(sliding(vals, 5, min))
                c_med5 = cv(sliding(vals, 5, statistics.median))
            else:
                c_min5 = c_med5 = float("nan")
            ok = (c_min5 < 5.0) or (c_med5 < 5.0)
            print(f"{name:<40} {key:<5} {med:9.2f} {mn:9.2f} {c_all:7.2f} "
                  f"{c_min5:8.2f} {c_med5:8.2f}  " + ("PASS" if ok else "FAIL"))
    return 0


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    mod, d = sys.argv[1], sys.argv[2]
    return report_distributed(d) if mod == "distributed" else report_storage(d)


if __name__ == "__main__":
    sys.exit(main())
