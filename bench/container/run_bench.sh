#!/usr/bin/env bash
# container 架构容器基准：5 轮 taskset 绑核 + objdump 指令数。可复跑：
#   bash bench/container/run_bench.sh
set -eu
cd "$(dirname "$0")/../.."
OUT=.build-cnt9
mkdir -p "$OUT"
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude \
    bench/container/bench_container.cpp -o "$OUT/bench_container"
for i in 1 2 3 4 5; do
    echo "ROUND $i"
    taskset -c 2 "$OUT/bench_container" || "$OUT/bench_container"
done
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude \
    bench/container/asm_flat_map.cpp -o "$OUT/asm_flat_map"
objdump -d --no-show-raw-insn "$OUT/asm_flat_map" > "$OUT/asm_flat_map.txt"
python3 - "$OUT/asm_flat_map.txt" <<'PY'
import re
import sys

cur = None
counts = {}
with open(sys.argv[1], encoding="utf-8") as handle:
    for line in handle:
        match = re.match(r"^[0-9a-f]+ <(.+)>:$", line)
        if match:
            cur = match.group(1)
            counts[cur] = 0
            continue
        if cur and re.match(r"^\s+[0-9a-f]+:", line):
            counts[cur] += 1
for name, count in counts.items():
    if "Asm" in name:
        print("ASM", name, count)
PY
