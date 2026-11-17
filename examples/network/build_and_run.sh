#!/usr/bin/env bash
# network 最小示例：编译 + 运行（不修改主工程 CMake 文件）。
#
# 用法：
#   examples/network/build_and_run.sh                 # 一体演示
#   examples/network/build_and_run.sh --server 28080  # 只起服务端
#   examples/network/build_and_run.sh --client http://127.0.0.1:28080/hello
#
# 环境变量：
#   BUILD_DIR  主构建目录（默认 <root>/.build-t3-network）
#   OUT_DIR    输出目录（默认 /tmp/go2cpp_network_example）
#   CXX        编译器（默认 g++）
#
# 前置：主构建目录里已有 libgo2cpp_network 等共享库：
#   cmake -S <root> -B <root>/.build-t3-network -G Ninja \
#         -DCMAKE_BUILD_TYPE=Release -DGO2CPP_WITH_TLS=OFF
#   cmake --build <root>/.build-t3-network --target go2cpp_network -j
set -uo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
BUILD=${BUILD_DIR:-$ROOT/.build-t3-network}
OUT=${OUT_DIR:-/tmp/go2cpp_network_example}
CXX=${CXX:-g++}
SRC="$ROOT/examples/network/http_minimal.cpp"
BIN="$OUT/http_minimal"

mkdir -p "$OUT" || exit 2

if [[ ! -d "$BUILD" ]]; then
    echo "构建目录不存在：$BUILD" >&2
    echo "先构建（Release）：cmake -S \"$ROOT\" -B \"$BUILD\" -G Ninja -DCMAKE_BUILD_TYPE=Release" >&2
    exit 2
fi
if [[ ! -e "$BUILD/libgo2cpp_network.so" && ! -e "$BUILD/libgo2cpp_network.a" ]]; then
    echo "缺少 libgo2cpp_network：先 cmake --build \"$BUILD\" --target go2cpp_network -j" >&2
    exit 2
fi

# 只列 go2cpp_network 的链接闭包（--start-group 容忍库间循环依赖）。
LIBS=(
    -Wl,--no-as-needed
    -Wl,-rpath,"$BUILD"
    -L"$BUILD"
    -Wl,--start-group
    -lgo2cpp_network -lgo2cpp_net_addr -lgo2cpp_sync -lgo2cpp_io
    -lgo2cpp_context -lgo2cpp_error -lgo2cpp_scheduler -lgo2cpp_fiber
    -lgo2cpp_log -lgo2cpp_hook -lgo2cpp_hash -lgo2cpp_config -lgo2cpp_platform
    -Wl,--end-group
    -lz -ldl -lm -lpthread
)

"$CXX" -std=c++20 -O2 -Wall -Wextra -I"$ROOT/include" "$SRC" "${LIBS[@]}" -o "$BIN" || exit 2
exec "$BIN" "$@"
