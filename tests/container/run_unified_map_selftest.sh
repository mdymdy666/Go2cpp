#!/usr/bin/env bash
# adaptive_map selftest：Release 一档 + ASan/UBSan 一档（两档都必须 0 failures、sanitizer 干净）。
# 可复跑（真树根目录）：bash tests/container/run_unified_map_selftest.sh
# 输出：`MIGRATE_NS <ns>`、`[unified] checks=<N> failures=0`（两遍）。
set -eu
cd "$(dirname "$0")/../.."
OUT=.build-stitch-cnt
mkdir -p "$OUT"

echo "== Release (-O2 -DNDEBUG) =="
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude \
    tests/container/unified_map_selftest.cpp -o "$OUT/unified_map_selftest"
taskset -c 2 "$OUT/unified_map_selftest"

echo "== ASan + UBSan (-O1 -g) =="
g++ -std=c++17 -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined \
    -Wall -Wextra -Iinclude tests/container/unified_map_selftest.cpp \
    -o "$OUT/unified_map_selftest_san"
ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
    taskset -c 2 "$OUT/unified_map_selftest_san"
