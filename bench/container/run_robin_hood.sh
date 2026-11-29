#!/usr/bin/env bash
# Robin Hood 开放寻址 A/B：5 轮 taskset 绑核；每轮打印 loadavg。可复跑：
#   bash bench/container/run_robin_hood.sh
# 输出：每轮 ROUND 行 + 24 行 RESULT <tag>_<n>_<find|miss> <ns> + 4 行 PROBE。
# 判定：100k/1M 的 robin/std ≤ 1.1× 视为成功；否则按探测长度与访存次数给归因。
set -eu
cd "$(dirname "$0")/../.."
OUT=.build-robin
mkdir -p "$OUT"
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude \
    bench/container/bench_robin_hood.cpp -o "$OUT/bench_robin_hood"
for i in 1 2 3 4 5; do
    echo "ROUND $i load=$(cut -d' ' -f1-3 /proc/loadavg)"
    taskset -c 2 "$OUT/bench_robin_hood"
done
