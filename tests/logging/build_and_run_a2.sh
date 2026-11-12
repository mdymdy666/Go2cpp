#!/usr/bin/env bash
# logging 模块 A2 测试（压测 / 随机 / 三场景 / 混合 / 变异靶子）：编译 + 运行。
#
# 本脚本只编译 tests/logging/test_logging_a2.cpp 与 src/logging/log.cpp，
# 不依赖主构建产物，也不修改 CMake（与 test_log_rotate.cpp 的既有做法一致）。
#
# 用法：
#   tests/logging/build_and_run_a2.sh                 # 默认规模（≥10 万条）
#   GO2CPP_TEST_SCALE=0.05 tests/logging/build_and_run_a2.sh   # 快速冒烟
#   GO2CPP_TEST_SEED=12345 tests/logging/build_and_run_a2.sh   # 复现随机失败
#
# 环境变量：
#   OUT_DIR   输出目录（默认 /tmp/go2cpp_log_a2）
#   CXX       编译器（默认 g++）
set -uo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
OUT=${OUT_DIR:-/tmp/go2cpp_log_a2}
CXX=${CXX:-g++}
SRC="$ROOT/tests/logging/test_logging_a2.cpp"
LOG_SRC="$ROOT/src/logging/log.cpp"
BIN="$OUT/test_logging_a2"

mkdir -p "$OUT" || exit 2

echo "[build] $SRC"
"$CXX" -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -Werror \
  -I"$ROOT/include" -pthread "$SRC" "$LOG_SRC" -o "$BIN" || exit 3

echo "[run] $BIN $*"
exec "$BIN" "$@"
