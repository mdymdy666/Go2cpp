#!/usr/bin/env bash
# D10 round2 采集口径（2026-11-28）：
#   distributed -> 吞吐口径 ops/s（db_bench 惯例：抖动环境报吞吐不报延迟），5 轮；
#   storage     -> best-of-N（lmbench/STREAM 惯例：10 轮取 min/中位），10 轮。
# 用法：bash tests/bench/run_c_round2.sh <distributed|storage> [outdir]
set -euo pipefail
cd /UserData/CodexWorkSpace/Go2cpp
MODULE="${1:?usage: run_c_round2.sh <distributed|storage> [outdir]}"
OUT="${2:-.build-cc2/results}"
mkdir -p "$OUT"

case "$MODULE" in
  distributed)
    # 固定迭代见源码：register/renew 20000，lookup 2000，tcp 2000；1 轮弃用预热。
    taskset -c 2 ./.build-cc2/go2cpp_distributed_bench >/dev/null 2>&1 || true
    for r in 1 2 3 4 5; do
      echo "== module=distributed round=$r loadavg=$(head -1 /proc/loadavg) taskset=2 =="
      taskset -c 2 ./.build-cc2/go2cpp_distributed_bench > "$OUT/distributed_r${r}.log" 2>&1
      grep -E '^RESULT distributed' "$OUT/distributed_r${r}.log" || true
    done
    ;;
  storage)
    # n=1e6 对齐 C-4.1 主指标；--layered 只跑分层 KV（fill / Get-only / mixed）。
    taskset -c 2 ./.build-cc2/go2cpp_kv_bench --layered --n=1000000 --skip-disk >/dev/null 2>&1 || true
    for r in $(seq 1 10); do
      echo "== module=storage round=$r loadavg=$(head -1 /proc/loadavg) taskset=2 n=1000000 layered =="
      taskset -c 2 ./.build-cc2/go2cpp_kv_bench --layered --n=1000000 --skip-disk > "$OUT/storage_r${r}.log" 2>&1
      grep -E '^RESULT storage' "$OUT/storage_r${r}.log" || true
    done
    ;;
  *)
    echo "unknown module: $MODULE" >&2
    exit 2
    ;;
esac
echo "DONE $MODULE"
