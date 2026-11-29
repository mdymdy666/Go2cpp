#!/usr/bin/env bash
# Boost FCA A/B：boost::unordered_flat_map vs 自研 flat_map vs std::unordered_map。
# 四档 1k/10k/100k/1M，每档 20M 次 find（顺序 / findshuf 公平 / miss）。
# 5 轮 taskset -c 2；每轮打印 loadavg。可复跑：
#   bash bench/container/run_boost_ab.sh
# 输出：ROUND 行 + SPACE 行 + RESULT 行（每轮 36 个 RESULT）。
set -eu
cd "$(dirname "$0")/../.."
OUT=.build-boost-cnt
mkdir -p "$OUT"
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude \
    bench/container/bench_boost_ab.cpp -o "$OUT/bench_boost_ab"
for i in 1 2 3 4 5; do
    echo "ROUND $i load=$(cut -d' ' -f1-3 /proc/loadavg)"
    taskset -c 2 "$OUT/bench_boost_ab"
done
