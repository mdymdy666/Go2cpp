#!/usr/bin/env bash
# 四档验收 A/B：UnifiedMap（Boost FCA 单后端）vs std vs 纯 flat vs 纯 Boost FCA。
# 四档 1k/10k/100k/1M，每档每口径 20M 次 find（find / findshuf / miss）；
# 5 轮 taskset -c 2，每轮打印 loadavg（> 1.5 的轮次作废重跑）。
# 可复跑（真树根目录）：bash bench/container/run_adaptive_4way.sh
# 输出：.build-stitch-cnt/final_4way.log（ROUND/RESULT 行）。
set -eu
cd "$(dirname "$0")/../.."
OUT=.build-stitch-cnt
mkdir -p "$OUT"
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude \
    bench/container/bench_adaptive_4way.cpp -o "$OUT/bench_adaptive_4way"
LOG="$OUT/final_4way.log"
: > "$LOG"
for i in 1 2 3 4 5; do
    echo "ROUND $i load=$(cut -d' ' -f1-3 /proc/loadavg)" | tee -a "$LOG"
    taskset -c 2 "$OUT/bench_adaptive_4way" | tee -a "$LOG"
done
echo "LOG=$LOG"
