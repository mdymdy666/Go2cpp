#!/usr/bin/env bash
# go2cpp-transpile P1 golden 回归。
#
# 用法（在任意目录）：
#   tools/go2cpp-transpile/run_golden.sh
#   GO2CPP_BUILD_DIR=/UserData/CodexWorkSpace/Go2cpp/.build-fix-a \
#     tools/go2cpp-transpile/run_golden.sh    # 额外做链接 + 运行 + 与 Go 输出 diff
#
# 依赖：Go 1.27.1、g++ 13（-std=c++20）、timeout、diff。
# 输出：checks=N failures=M；失败时打印日志，退出码 1。
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${OUT:-/tmp/go2cpp-transpile-golden}"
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

positive() {
  name="$1"
  work="$OUT/$name"
  mkdir -p "$work"
  if "$OUT/go2cpp-transpile" "$HERE/testdata/$name" -o "$work/gen" >"$work/transpile.log" 2>&1; then
    pass "transpile $name"
  else
    fail "transpile $name"
    cat "$work/transpile.log"
    return
  fi
  if "$CXX" -std=c++20 -I"$ROOT/include" -fsyntax-only "$work/gen/main.cpp"; then
    pass "syntax-only $name"
  else
    fail "syntax-only $name"
  fi
  if [ -z "${GO2CPP_BUILD_DIR:-}" ]; then
    return
  fi
  if "$CXX" -std=c++20 -I"$ROOT/include" "$work/gen/main.cpp" \
      "$GO2CPP_BUILD_DIR"/libgo2cpp_*.so -Wl,-rpath,"$GO2CPP_BUILD_DIR" -pthread \
      -o "$work/gen/bin"; then
    pass "link $name"
  else
    fail "link $name"
    return
  fi
  if (cd "$HERE/testdata/$name" && "$GO_BIN" run . 2>"$work/go.stderr"); then
    pass "go-run $name"
  else
    fail "go-run $name"
    return
  fi
  if timeout 10 "$work/gen/bin" >"$work/cpp.stdout" 2>"$work/cpp.stderr"; then
    pass "run $name"
  else
    fail "run $name"
    return
  fi
  if diff -q "$work/cpp.stderr" "$work/go.stderr" >/dev/null; then
    pass "output-match $name"
  else
    fail "output-match $name"
    diff -u "$work/go.stderr" "$work/cpp.stderr" || true
  fi
}

negative() {
  name="$1"
  want="$2"
  work="$OUT/$name"
  mkdir -p "$work"
  if "$OUT/go2cpp-transpile" "$HERE/testdata/$name" -o "$work/gen" >"$work/transpile.log" 2>&1; then
    fail "expected-rejection $name"
    return
  fi
  if grep -q "unsupported" "$work/transpile.log" && grep -q "$want" "$work/transpile.log"; then
    pass "reject $name ($want)"
  else
    fail "reject $name ($want)"
    cat "$work/transpile.log"
  fi
  if [ -d "$work/gen" ]; then
    fail "no-half-output $name"
  else
    pass "no-half-output $name"
  fi
}

positive mvp
positive chan2
positive select_doc
positive multipkg
negative neg_reflect "main.go:3"
negative neg_cgo "main.go:1"
negative neg_select "main.go:4"
negative neg_time_after 'import "time"'
negative neg_asm "main.s:1"

# Phase B：多包产物检查（两个包文件、CMake 依赖、命名空间、跨包调用）。
MP="$OUT/multipkg/gen"
if [ -f "$MP/util.hpp" ] && [ -f "$MP/util.cpp" ]; then
  pass "multipkg two-package files"
else
  fail "multipkg two-package files"
fi
if grep -q "target_link_libraries" "$MP/CMakeLists.txt" 2>/dev/null; then
  pass "multipkg cmake link"
else
  fail "multipkg cmake link"
fi
if grep -q "namespace example::com::multipkg::util" "$MP/util.hpp" 2>/dev/null; then
  pass "multipkg namespace"
else
  fail "multipkg namespace"
fi
if grep -q "example::com::multipkg::util::" "$MP/main.cpp" 2>/dev/null; then
  pass "multipkg cross-package call"
else
  fail "multipkg cross-package call"
fi

echo "checks=$checks failures=$failures"
if [ "$failures" -ne 0 ]; then
  exit 1
fi
