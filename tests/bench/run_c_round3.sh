#!/usr/bin/env bash
# D10-R3 低负载采集（2026-11-28）：distributed 7 项，warm/cold 各 5 轮。
# warm 组：每轮独立进程内先固定预热 20000 次再测量；cold 组：新实例直接测量。
# 用法：bash tests/bench/run_c_round3.sh [outdir]
set -euo pipefail
cd /UserData/CodexWorkSpace/Go2cpp
OUT="${1:-.build-cc3/results/round3}"
BIN="./.build-cc3/go2cpp_distributed_bench"
if [[ ! -x "$BIN" ]]; then
  echo "missing $BIN (build: cmake --build .build-cc3 --target go2cpp_distributed_bench)" >&2
  exit 2
fi
mkdir -p "$OUT"
CASES=(
  register_release_service
  lookup_10_instances
  lookup_1000_instances
  tcp_register_release
  tcp_renew
  tcp_lookup_2001_instances
  tcp_acquire_release
)
: > "$OUT/loadavg.txt"
for mode in warm cold; do
  if [[ "$mode" == "warm" ]]; then WARM=20000; else WARM=0; fi
  for case_name in "${CASES[@]}"; do
    for round in 1 2 3 4 5; do
      load=$(cut -d' ' -f1-3 /proc/loadavg)
      echo "== case=${case_name} mode=${mode} round=${round} warmup=${WARM} loadavg=${load} taskset=2 =="
      echo "${case_name} ${mode} ${round} ${load}" >> "$OUT/loadavg.txt"
      taskset -c 2 "$BIN" --only="$case_name" --warmup="$WARM" \
        > "$OUT/${case_name}_${mode}_r${round}.log" 2>&1
      if ! grep -qE '^RESULT distributed' "$OUT/${case_name}_${mode}_r${round}.log"; then
        echo "MISSING RESULT: ${case_name}_${mode}_r${round}" >&2
        exit 1
      fi
      grep -E '^RESULT distributed' "$OUT/${case_name}_${mode}_r${round}.log"
    done
  done
done
echo "DONE round3 -> $OUT"
