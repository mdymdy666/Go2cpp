#!/usr/bin/env bash
# Go2Cpp 转译器「项目组织」（线 B · 阶段 1）独立验证脚本。
#
# 用法（在任意目录）：
#   bash tools/go2cpp-transpile/run_org.sh
#   OUT=/tmp/my-org bash tools/go2cpp-transpile/run_org.sh    # 换输出目录
#
# 覆盖（不依赖 Go2Cpp 运行时库：用例都没有 goroutine/channel）：
#   1. testdata/multimodule      go.work + 2 个 go.mod -> CMake 多 target -> cmake --build -> 运行
#   2. testdata/internal_ok      同 module 引用 internal -> 转译成功 -> 构建 -> 运行
#   3. testdata/internal_violation 跨 module 引用 internal -> 非 0 + internal 关键字 + file:line
#   4. testdata/cycle_import     a<->b 循环 import -> 非 0 + 环路径
#
# 不监听任何端口（30110–30119 预留给本线其他验证）。
# 与 run_golden.sh 完全独立：独立的构建产物与输出目录，互不影响。
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${OUT:-/tmp/go2cpp-transpile-org}"
CXX="${CXX:-g++}"

GO_BIN="${GO_BIN:-}"
if [ -z "$GO_BIN" ]; then
  if command -v go >/dev/null 2>&1; then
    GO_BIN="$(command -v go)"
  else
    GO_BIN=/usr/local/go/bin/go
  fi
fi

rm -rf "$OUT"
mkdir -p "$OUT"

checks=0
failures=0
pass() { checks=$((checks + 1)); echo "[PASS] $1"; }
fail() { checks=$((checks + 1)); failures=$((failures + 1)); echo "[FAIL] $1"; }

if ! (cd "$HERE" && "$GO_BIN" build -o "$OUT/go2cpp-transpile" .); then
  echo "构建转译器失败" >&2
  exit 1
fi
BIN="$OUT/go2cpp-transpile"

# ---------- 1. go.work 多模块 ----------
MM="$OUT/multimodule"
mkdir -p "$MM"
if "$BIN" "$HERE/testdata/multimodule" -o "$MM/gen" >"$MM/transpile.log" 2>&1; then
  pass "multimodule transpile"
else
  fail "multimodule transpile"
  cat "$MM/transpile.log"
fi
if grep -q "add_executable(go2cpp_pkg_app_root" "$MM/gen/CMakeLists.txt" 2>/dev/null; then
  pass "multimodule cmake executable target"
else
  fail "multimodule cmake executable target"
fi
if grep -q "add_library(go2cpp_pkg_lib_root" "$MM/gen/CMakeLists.txt" 2>/dev/null &&
  grep -q "add_library(go2cpp_pkg_lib_util" "$MM/gen/CMakeLists.txt" 2>/dev/null; then
  pass "multimodule cmake library targets"
else
  fail "multimodule cmake library targets"
fi
if command -v cmake >/dev/null 2>&1 &&
  cmake -S "$MM/gen" -B "$MM/build" -DGO2CPP_ROOT="$ROOT" >"$MM/cmake.log" 2>&1 &&
  cmake --build "$MM/build" >>"$MM/cmake.log" 2>&1; then
  pass "multimodule cmake build"
else
  fail "multimodule cmake build"
  tail -20 "$MM/cmake.log" 2>/dev/null
fi
if [ -x "$MM/build/go2cpp_pkg_app_root" ]; then
  CPPOUT="$("$MM/build/go2cpp_pkg_app_root" 2>&1)"
  GOOUT="$(cd "$HERE/testdata/multimodule" && "$GO_BIN" run ./app 2>&1)"
  if [ "$CPPOUT" = "$GOOUT" ]; then
    pass "multimodule output ($CPPOUT)"
  else
    fail "multimodule output cpp=$CPPOUT go=$GOOUT"
  fi
else
  fail "multimodule binary missing"
fi

# ---------- 2. 同 module 的 internal 可见（正向） ----------
OK="$OUT/internal_ok"
mkdir -p "$OK"
if "$BIN" "$HERE/testdata/internal_ok" -o "$OK/gen" >"$OK/transpile.log" 2>&1; then
  pass "internal_ok transpile"
else
  fail "internal_ok transpile"
  cat "$OK/transpile.log"
fi
if grep -q "example::com::iok::internal::mathx::Double" "$OK/gen/main.cpp" 2>/dev/null; then
  pass "internal_ok same-module call"
else
  fail "internal_ok same-module call"
fi
if "$CXX" -std=c++20 -I"$ROOT/include" -fsyntax-only "$OK/gen/main.cpp"; then
  pass "internal_ok syntax-only"
else
  fail "internal_ok syntax-only"
fi
if command -v cmake >/dev/null 2>&1 &&
  cmake -S "$OK/gen" -B "$OK/build" -DGO2CPP_ROOT="$ROOT" >"$OK/cmake.log" 2>&1 &&
  cmake --build "$OK/build" >>"$OK/cmake.log" 2>&1; then
  pass "internal_ok cmake build"
  OKOUT="$("$OK/build/go2cpp_pkg_root" 2>&1)"
  if [ "$OKOUT" = "42" ]; then
    pass "internal_ok output ($OKOUT)"
  else
    fail "internal_ok output=$OKOUT"
  fi
else
  fail "internal_ok cmake build"
  tail -20 "$OK/cmake.log" 2>/dev/null
fi

# ---------- 3/4. 负向：必须非 0 退出且错误信息定位明确 ----------
expect_reject() {
  name="$1"
  keyword="$2"
  shift 2
  work="$OUT/$name"
  mkdir -p "$work"
  if "$BIN" "$HERE/testdata/$name" -o "$work/gen" >"$work/transpile.log" 2>&1; then
    fail "expected-rejection $name（返回 0，静默通过）"
    return
  fi
  pass "reject $name"
  if grep -qi -- "$keyword" "$work/transpile.log"; then
    pass "reject message $name（$keyword）"
  else
    fail "reject message $name（缺少 $keyword）"
    cat "$work/transpile.log"
  fi
  for pat in "$@"; do
    if grep -q -- "$pat" "$work/transpile.log"; then
      pass "reject detail $name（$pat）"
    else
      fail "reject detail $name（缺少 $pat）"
    fi
  done
  if [ -d "$work/gen" ]; then
    fail "no-half-output $name"
  else
    pass "no-half-output $name"
  fi
}

expect_reject internal_violation "internal" "app/main.go:3"
expect_reject cycle_import "循环 import" "example.com/cy"

echo "checks=$checks failures=$failures"
if [ "$failures" -ne 0 ]; then
  exit 1
fi
