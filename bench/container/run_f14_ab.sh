#!/usr/bin/env bash
# F14 四档 A/B 复跑脚本（同进程同窗口，5 轮，taskset -c 2）。
#
# 依赖：FOLLY_ROOT 指向 folly 源码树（含 folly/container/F14Map.h 与
# folly/container/detail/F14Table.cpp）。本机默认 /tmp/folly_f14_full，
# 该目录由 folly v2024.01.15.00 的 F14 依赖闭包（64 头 + F14Table.cpp）组成；
# 若已 vendor 到 third_party/folly，可令 FOLLY_ROOT=third_party/folly。
set -euo pipefail
cd "$(dirname "$0")/../.."

FOLLY_ROOT="${FOLLY_ROOT:-/tmp/folly_f14_full}"
OUT="${OUT:-.build-f14/bench_f14_ab}"
CXX="${CXX:-g++}"
mkdir -p "$(dirname "$OUT")"

"$CXX" -std=c++17 -O3 -DNDEBUG -msse4.2 -DFOLLY_NO_CONFIG \
  -Wall -Wextra \
  -I"$FOLLY_ROOT" -Iinclude \
  bench/container/bench_f14_ab.cpp \
  "$FOLLY_ROOT/folly/container/detail/F14Table.cpp" \
  bench/container/f14_safe_assert_shim.cpp \
  -pthread -o "$OUT"

echo "== build ok: $OUT"
echo "== loadavg: $(cat /proc/loadavg)"
taskset -c 2 "$OUT"
