#!/usr/bin/env bash
# concurrency 模块可运行示例：编译 + 运行（不修改任何现有 CMake 文件）。
#
# 用法：
#   examples/concurrency/build_and_run.sh
#
# 环境变量：
#   BUILD_DIR  构建目录（默认 <root>/.build-t3-concurrency，可用 .build-* 覆盖）
#   OUT_DIR    输出目录（默认 /tmp/go2cpp_concurrency_example）
#   CXX        编译器（默认 g++）
#
# 说明：根 CMake 没有 examples/concurrency 目标；本脚本按共享库依赖直接编译，
# 与 examples/bounded_queue/build_and_run.sh 的「纯示例、不改构建文件」约定一致。
set -uo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
BUILD=${BUILD_DIR:-$ROOT/.build-t3-concurrency}
OUT=${OUT_DIR:-/tmp/go2cpp_concurrency_example}
CXX=${CXX:-g++}
SRC="$ROOT/examples/concurrency/concurrency_demo.cpp"
BIN="$OUT/concurrency_demo"

mkdir -p "$OUT" || exit 2

if [[ ! -d "$BUILD" ]]; then
  echo "构建目录不存在：$BUILD" >&2
  echo "先构建（Release）：cmake -S \"$ROOT\" -B \"$BUILD\" -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF -DGO2CPP_WITH_BENTO=OFF" >&2
  exit 2
fi

# 并发 6 库 + 它们的运行时依赖；-Wl,--no-as-needed 保留纯符号依赖的库。
LIBS=(
  -Wl,--no-as-needed
  -Wl,-rpath,"$BUILD"
  -L"$BUILD"
  -lgo2cpp_channel -lgo2cpp_future -lgo2cpp_sync -lgo2cpp_context
  -lgo2cpp_scheduler -lgo2cpp_fiber -lgo2cpp_error -lgo2cpp_log
  -lgo2cpp_platform
  -pthread -ldl -lm
)

echo "[build] $SRC"
"$CXX" -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Wpedantic \
  -I"$ROOT/include" -pthread "$SRC" -o "$BIN" "${LIBS[@]}" || exit 3

echo "[run] $BIN $*"
exec "$BIN" "$@"
