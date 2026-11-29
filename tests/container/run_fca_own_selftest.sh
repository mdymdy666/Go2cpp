#!/usr/bin/env bash
# fca_own_map selftest：Release 一档 + ASan/UBSan 一档 + 无 Boost 依赖验证。
# 可复跑（真树根目录）：bash tests/container/run_fca_own_selftest.sh
# 期望：两档都输出 `[fca_own] checks=<N> failures=0`；末尾两条 OK。
set -eu
cd "$(dirname "$0")/../.."
OUT=.build-fca-own
mkdir -p "$OUT"

echo "== Release (-O2 -DNDEBUG) =="
g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Werror -Iinclude \
    tests/container/fca_own_selftest.cpp -o "$OUT/fca_own_selftest"
taskset -c 2 "$OUT/fca_own_selftest" || "$OUT/fca_own_selftest"

echo "== ASan + UBSan (-O1 -g) =="
g++ -std=c++17 -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined \
    -Wall -Wextra -Iinclude tests/container/fca_own_selftest.cpp \
    -o "$OUT/fca_own_selftest_san"
ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
    taskset -c 2 "$OUT/fca_own_selftest_san" || \
    ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
    "$OUT/fca_own_selftest_san"

echo "== 无 Boost 依赖验证 =="
if grep -n "boost/" include/go2cpp/container/fca_own.hpp; then
    echo "FAIL: fca_own.hpp 出现 boost/ 路径"
    exit 1
fi
echo "OK: grep boost/ fca_own.hpp = 0"
if grep -n '#include <boost' include/go2cpp/container/fca_own.hpp; then
    echo "FAIL: fca_own.hpp 包含 boost 头文件"
    exit 1
fi
echo "OK: fca_own.hpp 无 boost 头文件"
if nm -C "$OUT/fca_own_selftest" | grep -q "boost::"; then
    echo "FAIL: 链接产物存在 boost:: 符号"
    nm -C "$OUT/fca_own_selftest" | grep "boost::" | head -5
    exit 1
fi
echo "OK: nm -C 链接产物无 boost:: 符号"
