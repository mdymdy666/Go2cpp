#!/usr/bin/env bash
# find 分档微基准：5 轮 taskset 绑核 + 中位/CV 汇总。可复跑：
#   bash bench/container/run_find_sizes.sh
set -eu
cd ""/bin/../.."
OUT=.build-cnt-layout
mkdir -p ""
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude     bench/container/bench_find_sizes.cpp -o "/bench_find_sizes"
for i in 1 2 3 4 5; do
    echo "ROUND  load=2.19 2.41 2.19 5/489 509797"
    taskset -c 2 "/bench_find_sizes"
done
