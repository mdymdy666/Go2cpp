#!/usr/bin/env bash
# 五维对标（UnifiedMap vs std::unordered_map）：5 轮、taskset -c 2、每轮打印 loadavg。
# 硬门槛：loadavg 1 分钟值 >= 1.5 直接中止（不产出噪声数据）。
# 可复跑：bash bench/container/run_5dim.sh
# 输出：.build-5dim/5dim.log（逐轮 RESULT/SPACE）+ 汇总表（stdout）。
set -eu
cd "$(dirname "$0")/../.."
OUT=.build-5dim
mkdir -p "$OUT"

g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude -I/usr/include \
    bench/container/bench_5dim.cpp -o "$OUT/bench_5dim"

: > "$OUT/5dim.log"
for i in 1 2 3 4 5; do
    load=$(cut -d' ' -f1 /proc/loadavg)
    echo "ROUND $i load=$load" | tee -a "$OUT/5dim.log"
    awk -v l="$load" 'BEGIN{exit !(l < 1.5)}' || {
        echo "ABORT: loadavg $load >= 1.5" >&2
        exit 1
    }
    taskset -c 2 "$OUT/bench_5dim" | tee -a "$OUT/5dim.log"
    taskset -c 2 "$OUT/bench_5dim" --space | tee -a "$OUT/5dim.log"
done

python3 bench/container/summarize_5dim.py "$OUT/5dim.log"
