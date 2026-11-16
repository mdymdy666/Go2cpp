#!/usr/bin/env bash
# Build and run the P2-09 #2 replay-sink lifetime regression test in isolation.
#
# The test is not registered in cmake/Go2CppTests.cmake on purpose: this
# subtree only needs the debug event ring / resource recording translation
# unit, so it can be built in a few seconds without the full go2cpp_runtime.
#
# Usage:
#   tests/debug/run_replay_sink_lifetime.sh [release|asan]
#
# Outputs (per mode):
#   .build-sub-debug3/go2cpp_replay_sink_lifetime_test
#   .build-sub-debug3-asan/go2cpp_replay_sink_lifetime_test
set -euo pipefail

MODE="${1:-release}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

case "$MODE" in
    release)
        OUT="$ROOT/.build-sub-debug3"
        FLAGS=(-O2 -g)
        ;;
    asan)
        OUT="$ROOT/.build-sub-debug3-asan"
        FLAGS=(-O1 -g -fsanitize=address -fno-omit-frame-pointer)
        ;;
    *)
        echo "usage: $0 [release|asan]" >&2
        exit 2
        ;;
esac

mkdir -p "$OUT"
BIN="$OUT/go2cpp_replay_sink_lifetime_test"

echo "[run_replay_sink_lifetime] mode=$MODE bin=$BIN"
g++ -std=c++17 -DGO2CPP_DEBUG_DUMP=1 \
    -I"$ROOT/include" -I"$ROOT/tests" \
    "${FLAGS[@]}" \
    "$ROOT/tests/debug/test_replay_sink_lifetime.cpp" \
    "$ROOT/src/debug/debug_event_ring.cpp" \
    -pthread -o "$BIN"
"$BIN"
