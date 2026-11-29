#!/usr/bin/env bash
# find 分档微基准：5 轮 taskset 绑核；每轮打印 loadavg。可复跑：
#   bash bench/container/run_find_sizes.sh
# 输出：每轮 ROUND 行 + 16 行 RESULT <tag>_<n>_<find|miss> <ns>；中位/CV 见报告。
set -eu
cd "$(dirname "$0")/../.."
OUT=.build-cnt-inter
mkdir -p "$OUT"
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude \
    bench/container/bench_find_sizes.cpp -o "$OUT/bench_find_sizes"
for i in 1 2 3 4 5; do
    echo "ROUND $i load=$(cut -d' ' -f1-3 /proc/loadavg)"
    taskset -c 2 "$OUT/bench_find_sizes"
done
