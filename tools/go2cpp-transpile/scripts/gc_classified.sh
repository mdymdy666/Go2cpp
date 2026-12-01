#!/usr/bin/env bash
# 分类内存模型（M1/M2/M3/M4/M5/M9）的分配计数 + ASan/LSan 证据脚本。
#
# 复用 D1 的 operator new 计数桩（testdata/gc_alloc/new_counter.cpp），对每个
# mem_* 用例做：-gc-model 生成 -> g++ 编译 -> 与 go run 逐字节 diff ->
# 计数版运行（输出分配次数）-> ASan/LSan 版运行（输出泄漏报告）。
#
# 用法：
#   bash tools/go2cpp-transpile/scripts/gc_classified.sh
#   GC_CLASSIFIED_KEEP=1 bash ...      # 保留 .dsh_tmp/gc-classified 产物
#   GC_CLASSIFIED_FORCE=1 bash ...     # 负载超限也强制测量
#
# 退出码：0 = 全部通过；1 = 有检查失败；2 = 负载过高（>1.5）拒绝测量。

set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
TRANS=$(cd "$HERE/.." && pwd)
ROOT=$(cd "$TRANS/../.." && pwd)

CXX=${CXX:-g++}
GO_BIN=${GO_BIN:-/usr/local/go/bin/go}
WORK=${GC_CLASSIFIED_WORK:-"$ROOT/.dsh_tmp/gc-classified/evidence"}
NC="$TRANS/testdata/gc_alloc/new_counter.cpp"
LOAD_LIMIT=1.5
KEEP=${GC_CLASSIFIED_KEEP:-0}

CHECKS=0
FAILS=0
say() { printf '%s\n' "$*"; }
pass() { CHECKS=$((CHECKS + 1)); say "PASS  $*"; }
fail() { CHECKS=$((CHECKS + 1)); FAILS=$((FAILS + 1)); say "FAIL  $*"; }

cleanup() { if [ "$KEEP" != "1" ]; then rm -rf "$WORK"; fi; }
trap cleanup EXIT

say "== 环境 =="
say "loadavg: $(cat /proc/loadavg)"
say "cxx: $("$CXX" --version 2>/dev/null | head -n1)"
say "go:  $("$GO_BIN" version 2>/dev/null || echo missing)"
LOAD1=$(awk '{print $1}' /proc/loadavg)
if awk -v v="$LOAD1" -v l="$LOAD_LIMIT" 'BEGIN{exit !(v > l)}'; then
  say "ERROR: loadavg 1min=$LOAD1 > $LOAD_LIMIT，按约定不测（GC_CLASSIFIED_FORCE=1 可强制）"
  if [ "${GC_CLASSIFIED_FORCE:-0}" != "1" ]; then exit 2; fi
fi

rm -rf "$WORK"
mkdir -p "$WORK/gen" "$WORK/bin"

say ""
say "== 构建转译器 =="
if ! (cd "$TRANS" && "$GO_BIN" build -o "$WORK/g2c" . >"$WORK/build.log" 2>&1); then
  cat "$WORK/build.log"
  fail "go build tools/go2cpp-transpile"
  exit 1
fi
pass "go build tools/go2cpp-transpile"

new_count() {  # $1=binary
  "$1" 2>&1 | sed -n 's/.*\[gc_alloc\] new=\([0-9][0-9]*\).*/\1/p' | head -n1
}

# ---------- 1. 六类用例：生成 / diff / 分配计数 / LSan ----------
say ""
say "== 1. 六类分配次数（全局 operator new 计数桩） =="
say "   -O0 是策略定义值（编译器无法消除 unique_ptr 分配）；-O2 列给出优化后的实际值。"
printf '%-6s %-10s %-28s %7s %7s %7s %s\n' "类" "用例" "策略" "new@O0" "new@O2" "delete" "go-diff"
printf '%-6s %-10s %-28s %7s %7s %7s %s\n' "-----" "----------" "----------------------------" "-------" "-------" "-------" "-------"

CLASS_OF="mem_m1 M1 mem_m2 M2 mem_m3 M3 mem_m4 M4 mem_m5 M5"
POLICY_M1="栈上值（M1）"
POLICY_M2="栈上值（M2）"
POLICY_M3="unique_ptr + move"
POLICY_M4="写捕获 shared / 只读值拷贝"
POLICY_M5="pmr arena"

for name in mem_m1 mem_m2 mem_m3 mem_m4 mem_m5; do
  case "$name" in
    mem_m1) cls="M1"; pol="$POLICY_M1" ;;
    mem_m2) cls="M2"; pol="$POLICY_M2" ;;
    mem_m3) cls="M3"; pol="$POLICY_M3" ;;
    mem_m4) cls="M4"; pol="$POLICY_M4" ;;
    mem_m5) cls="M5"; pol="$POLICY_M5" ;;
  esac
  src="$TRANS/testdata/$name"
  gen="$WORK/gen/$name"
  if ! "$WORK/g2c" -gc-model "$src" -o "$gen" >"$gen.log" 2>&1; then
    cat "$gen.log"
    fail "生成 $name"
    continue
  fi

  # go run 对照
  (cd "$src" && "$GO_BIN" run . 2>"$WORK/bin/$name.go.err") || { fail "$name go run"; continue; }

  # 普通构建 + 输出 diff
  if ! "$CXX" -std=c++20 -O2 -I"$ROOT/include" "$gen/gc_model.cpp" -o "$WORK/bin/$name" >"$WORK/bin/$name.build.log" 2>&1; then
    cat "$WORK/bin/$name.build.log"
    fail "$name 编译"
    continue
  fi
  "$WORK/bin/$name" 2>"$WORK/bin/$name.cpp.err"
  if diff -q "$WORK/bin/$name.go.err" "$WORK/bin/$name.cpp.err" >/dev/null; then
    dif="空"
    pass "$name 输出与 go run 一致"
  else
    dif="不一致"
    fail "$name 输出与 go run 不一致"
    diff -u "$WORK/bin/$name.go.err" "$WORK/bin/$name.cpp.err" || true
  fi

  # 计数版：-O0 反映策略定义（unique_ptr 分配不会被编译器消除），-O2 给优化后实际值。
  cnt0=""; cnt2=""; del=""
  for opt in O0 O2; do
    if ! "$CXX" -std=c++20 -"$opt" -I"$ROOT/include" "$gen/gc_model.cpp" "$NC" -o "$WORK/bin/$name.cnt.$opt" >"$WORK/bin/$name.cnt.log" 2>&1; then
      cat "$WORK/bin/$name.cnt.log"
      fail "$name 计数版编译（-$opt）"
      continue 2
    fi
    c=$(new_count "$WORK/bin/$name.cnt.$opt")
    c=${c:-0}
    if [ "$opt" = "O0" ]; then
      cnt0=$c
      del=$("$WORK/bin/$name.cnt.$opt" 2>&1 | sed -n 's/.*delete=\([0-9][0-9]*\).*/\1/p' | head -n1)
      del=${del:-0}
    else
      cnt2=$c
    fi
  done
  pass "$name 分配计数（-O0 new=$cnt0，-O2 new=$cnt2）"
  printf '%-6s %-10s %-28s %7s %7s %7s %s\n' "$cls" "$name" "$pol" "$cnt0" "$cnt2" "$del" "$dif"

  # LSan
  if ! "$CXX" -std=c++20 -g -O1 -fsanitize=address,leak -I"$ROOT/include" "$gen/gc_model.cpp" -o "$WORK/bin/$name.asan" >"$WORK/bin/$name.asan.log" 2>&1; then
    cat "$WORK/bin/$name.asan.log"
    fail "$name ASan 编译"
    continue
  fi
  asan_out=$(ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 "$WORK/bin/$name.asan" 2>&1)
  asan_rc=$?
  if [ "$asan_rc" -eq 0 ] && ! printf '%s' "$asan_out" | grep -qE 'LeakSanitizer|AddressSanitizer'; then
    pass "$name LSan 0 报告"
  else
    printf '%s\n' "$asan_out" | tail -20
    fail "$name LSan 有报告（exit $asan_rc）"
  fi
done

# M9：生成期拒绝，没有可运行产物。
say ""
say "== 2. M9（循环引用） =="
if "$WORK/g2c" -gc-model "$TRANS/testdata/mem_m9" -o "$WORK/gen/mem_m9" >"$WORK/gen/mem_m9.log" 2>&1; then
  fail "mem_m9 本应在生成期被拒绝"
else
  if grep -q 'unsupported' "$WORK/gen/mem_m9.log" && grep -q '循环引用 M9' "$WORK/gen/mem_m9.log"; then
    pass "mem_m9 生成期拒绝：$(head -n1 "$WORK/gen/mem_m9.log")"
  else
    fail "mem_m9 拒绝信息缺少 M9 标记"
  fi
  if [ -d "$WORK/gen/mem_m9" ]; then fail "mem_m9 拒绝后仍落盘"; else pass "mem_m9 无半成品"; fi
fi
printf '%-6s %-10s %-28s %7s %7s %7s %s\n' "M9" "mem_m9" "生成期拒绝（无产物）" "-" "-" "-" "不适用"

# 刻意泄漏对照：手工 shared_ptr 环，LSan 必须报（单独标注，不算六类失败）。
say ""
say "== 3. 刻意泄漏对照（不计入六类 LSan 0 报告） =="
if "$CXX" -std=c++20 -g -O1 -fsanitize=address,leak "$TRANS/testdata/gc_alloc/cycle_leak.cpp" -o "$WORK/bin/cycle_leak" >"$WORK/bin/cycle_leak.log" 2>&1; then
  leak_out=$(ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 "$WORK/bin/cycle_leak" 2>&1)
  leak_line=$(printf '%s' "$leak_out" | grep -E 'SUMMARY: (AddressSanitizer|LeakSanitizer)' | head -n1)
  if [ -n "$leak_line" ]; then
    pass "cycle_leak 刻意泄漏被 LSan 检出（单独标注）：$leak_line"
  else
    fail "cycle_leak 预期 LSan 报泄漏，实际无报告"
  fi
else
  cat "$WORK/bin/cycle_leak.log"
  fail "cycle_leak 编译"
fi

say ""
say "== 汇总 =="
say "checks=$CHECKS failures=$FAILS"
if [ "$FAILS" -ne 0 ]; then exit 1; fi
say "RESULT: PASS（六类分配/LSan 证据；复跑命令见 docs/plans/gc-classified-poc-2026-12-01.md）"
