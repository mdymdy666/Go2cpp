#!/usr/bin/env bash
# Logging 示例：编译 + 运行（与 examples/bounded_queue 同一模式，不修改 CMake）。
set -uo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
BUILD=${BUILD_DIR:-$ROOT/.build}
OUT=${OUT_DIR:-/tmp/go2cpp_logging_example}
CXX=${CXX:-g++}
SRC="$ROOT/examples/logging/logging_demo.cpp"
BIN="$OUT/logging_demo"
mkdir -p "$OUT" || exit 2
if [[ ! -d "$BUILD" ]]; then
  echo "构建目录不存在：$BUILD（先 cmake -B \"$BUILD\" ...，或用 BUILD_DIR 指定已有构建树）" >&2
  exit 2
fi
LIBS=(
  -Wl,--no-as-needed -Wl,-rpath,"$BUILD" -L"$BUILD"
  -lgo2cpp_log -lgo2cpp_network -lgo2cpp_sync -lgo2cpp_io -lgo2cpp_context
  -lgo2cpp_error -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_debug
  -lgo2cpp_debug_event -lgo2cpp_hash -lgo2cpp_math -lgo2cpp_rand -lgo2cpp_path
  -lgo2cpp_container -lgo2cpp_compress -lgo2cpp_encoding -lgo2cpp_metrics
  -lz -ldl -lm
)
echo "[build] $SRC"
"$CXX" -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Wpedantic \
  -I"$ROOT/include" -pthread "$SRC" -o "$BIN" "${LIBS[@]}" || exit 3
echo "[run] $BIN $*"
exec "$BIN" "$@"
