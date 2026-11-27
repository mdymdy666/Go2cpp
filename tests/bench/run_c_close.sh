#!/usr/bin/env bash
# D10 收口采集：distributed(p50/p99+固定迭代) / storage(fill/Get-only/mixed) /
# platform(隔离 vs 非隔离)。每模块 1 轮弃用预热 + 5 轮正式，逐轮记录 loadavg。
# 用法：bash tests/bench/run_c_close.sh distributed|storage|platform [outdir]
set -euo pipefail
cd /UserData/CodexWorkSpace/Go2cpp
MODULE="${1:?usage: run_c_close.sh <distributed|storage|platform> [outdir]}"
OUT="${2:-.build-cclose/results}"
mkdir -p "$OUT"

round_header() {
  local round="$1" extra="$2"
  local load
  load=$(head -1 /proc/loadavg)
  echo "== module=$MODULE round=$round loadavg=$load $extra =="
}

case "$MODULE" in
  distributed)
    # 固定迭代见源码：register 20000 / renew 20000 / lookup 2000 / tcp 2000。
    taskset -c 2 ./.build-cclose/go2cpp_distributed_bench >/dev/null 2>&1 || true
    for r in 1 2 3 4 5; do
      round_header "$r" "taskset=2"
      taskset -c 2 ./.build-cclose/go2cpp_distributed_bench \
        > "$OUT/distributed_r${r}.log" 2>&1
      grep -E '^RESULT distributed' "$OUT/distributed_r${r}.log" || true
    done
    ;;
  storage)
    # n=1e6 对齐 C-4.1 主指标；--layered 只跑分层 KV（fill / Get-only / mixed）。
    taskset -c 2 ./.build-cclose/go2cpp_kv_bench --layered --n=1000000 --skip-disk \
      >/dev/null 2>&1 || true
    for r in 1 2 3 4 5; do
      round_header "$r" "taskset=2 n=1000000 layered"
      taskset -c 2 ./.build-cclose/go2cpp_kv_bench --layered --n=1000000 --skip-disk \
        > "$OUT/storage_r${r}.log" 2>&1
      grep -E '^RESULT storage' "$OUT/storage_r${r}.log" || true
    done
    ;;
  platform)
    # chrt -f 50 与 nice -n -10 在本机均因无 CAP_SYS_NICE 失败（见报告），
    # 隔离手段只剩 taskset；另跑一组不绑核作「非隔离」对照。
    taskset -c 2 ./.build-cclose/go2cpp_bench_platform 1 50 >/dev/null 2>&1 || true
    for r in 1 2 3 4 5; do
      round_header "$r" "taskset=2 隔离组"
      taskset -c 2 ./.build-cclose/go2cpp_bench_platform 7 100 \
        > "$OUT/platform_r${r}.log" 2>&1
      grep -E '^RESULT platform' "$OUT/platform_r${r}.log" || true
    done
    for r in 1 2 3 4 5; do
      round_header "$r" "no-taskset 非隔离组"
      ./.build-cclose/go2cpp_bench_platform 7 100 \
        > "$OUT/platform_free_r${r}.log" 2>&1
      grep -E '^RESULT platform' "$OUT/platform_free_r${r}.log" || true
    done
    ;;
  *)
    echo "unknown module: $MODULE" >&2
    exit 2
    ;;
esac
echo "DONE $MODULE"
