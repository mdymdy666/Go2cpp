#!/usr/bin/env bash
# 统一入口 UnifiedMap（= std::unordered_map 别名）四档 find A/B：5 轮 taskset 绑核。
# 可复跑：bash bench/container/run_unified.sh
# 输出：每轮 ROUND/loadavg + MODE 行 + 24 行 RESULT <tag>_<n>_<find|findshuf|miss> <ns>。
set -eu
cd "$(dirname "$0")/../.."
OUT=.build-cnt-unify
mkdir -p "$OUT"
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude \
    bench/container/bench_unified.cpp -o "$OUT/bench_unified"
for i in 1 2 3 4 5; do
    echo "ROUND $i load=$(cat /proc/loadavg)"
    taskset -c 2 "$OUT/bench_unified"
done
