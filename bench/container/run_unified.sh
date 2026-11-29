#!/usr/bin/env bash
# 统一入口 UnifiedMap（= std::unordered_map 别名）四档 find A/B：
# 双向各 5 轮（unified 先 / std 先交替），taskset 绑核；每轮打印 loadavg。
# 两个标签是同一类型（A/A 对照），四档 1.0× 由类型同一性 + 10 轮中位确认。
# 可复跑：bash bench/container/run_unified.sh
set -eu
cd "$(dirname "$0")/../.."
OUT=.build-std-final
mkdir -p "$OUT"
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude \
    bench/container/bench_unified.cpp -o "$OUT/bench_unified"
for i in 1 2 3 4 5; do
    echo "ROUND ${i}a load=$(cat /proc/loadavg)"
    taskset -c 2 "$OUT/bench_unified"
    echo "ROUND ${i}b load=$(cat /proc/loadavg)"
    taskset -c 2 "$OUT/bench_unified" std-first
done
