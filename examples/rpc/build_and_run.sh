#!/usr/bin/env bash
# RPC 示例：编译 + 运行（本地 127.0.0.1，不依赖外部网络）。
set -uo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
BUILD=${BUILD_DIR:-$ROOT/.build}
OUT=${OUT_DIR:-/tmp/go2cpp_rpc_example}
CXX=${CXX:-g++}
SRC="$ROOT/examples/rpc/rpc_demo.cpp"
BIN="$OUT/rpc_demo"
mkdir -p "$OUT" || exit 2
if [[ ! -d "$BUILD" ]]; then
  echo "构建目录不存在：$BUILD（先 cmake -B .build -DGO2CPP_BUILD_TESTS=ON ...）" >&2
  exit 2
fi
# go2cpp_rpc 的实际依赖：frame/reflect/log/platform（见 cmake/Go2CppRpc.cmake）。
LIBS=(
  -Wl,--no-as-needed -Wl,-rpath,"$BUILD" -L"$BUILD"
  -lgo2cpp_rpc -lgo2cpp_frame -lgo2cpp_reflect -lgo2cpp_log -lgo2cpp_platform -lgo2cpp_hash
  -lz -ldl -lm
)
echo "[build] $SRC"
"$CXX" -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Wpedantic \
  -I"$ROOT/include" -pthread "$SRC" -o "$BIN" "${LIBS[@]}" || exit 3
echo "[run] $BIN $*"
exec "$BIN" "$@"
