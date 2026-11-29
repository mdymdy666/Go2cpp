#!/usr/bin/env bash
# 四档 A/B：自研 fca_own_map vs std::unordered_map（findshuf，5 轮 taskset -c 2）。
# 可复跑（真树根目录）：bash bench/container/run_fca_own_ab.sh
# 输出：每轮 `ROUND <i> load=<loadavg>` + `RESULT ...`，末尾 SUMMARY 与是否全 <=1.1x。
set -eu
cd "$(dirname "$0")/../.."
OUT=.build-fca-own
mkdir -p "$OUT"
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude \
    bench/container/bench_fca_own_ab.cpp -o "$OUT/bench_fca_own_ab"
if nm -C "$OUT/bench_fca_own_ab" | grep -q "boost::"; then
    echo "FAIL: bench 产物含 boost:: 符号"
    exit 1
fi
echo "OK: bench 产物无 boost:: 符号（编译命令无 Boost include 路径）"

LOG="$OUT/fca_ab.log"
: > "$LOG"
for i in 1 2 3 4 5; do
    echo "ROUND $i load=$(cut -d' ' -f1 /proc/loadavg)" | tee -a "$LOG"
    if ! taskset -c 2 "$OUT/bench_fca_own_ab" >> "$LOG" 2>&1; then
        "$OUT/bench_fca_own_ab" >> "$LOG"
    fi
done
grep -E "^(ROUND|RESULT)" "$LOG"
python3 - "$LOG" <<'PY'
import statistics
import sys

rounds = []
rows = {}
with open(sys.argv[1], encoding="utf-8") as handle:
    for line in handle:
        line = line.strip()
        if line.startswith("ROUND"):
            rounds.append(line)
        elif line.startswith("RESULT"):
            _, tag_n, value = line.split()
            tag, n, metric = tag_n.rsplit("_", 2)
            rows.setdefault((int(n), metric), {}).setdefault(tag, []).append(float(value))

ok = True
for (n, metric), by_tag in sorted(rows.items()):
    fca = statistics.median(by_tag["fca_own"])
    std = statistics.median(by_tag["std"])
    ratio = fca / std
    flag = "OK" if ratio <= 1.10 else "OVER"
    ok = ok and ratio <= 1.10
    print(f"SUMMARY n={n:<8} {metric:<9} fca={fca:8.2f} std={std:8.2f} ratio={ratio:.3f} {flag}")
print("ROUNDS", len(rounds))
print("ALL_WITHIN_1.1X", "YES" if ok else "NO")
PY
