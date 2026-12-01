#!/usr/bin/env bash
# GC 证据脚本（Go2Cpp 转译器 · GC 所有权模型 PoC）。
#
# 一次性产出三类可复跑证据：
#   1. 分配计数：全局 operator new/delete 计数桩，统计 -gc-model 生成的
#      shared_ptr 程序与手写值语义程序在一次完整运行里的堆分配次数；
#   2. ASan/LSan：-fsanitize=address,leak 编译并运行 gc_ptrs / gc_cycle 产物；
#   3. 吞吐：同一段逻辑的 shared_ptr 版 vs 值语义版，taskset 绑核跑 5 轮取中位。
#
# 用法（工作目录不限，脚本自己定位真树）：
#   bash tools/go2cpp-transpile/scripts/gc_perf.sh
#   GC_PERF_MUTATION=bare-new     bash tools/go2cpp-transpile/scripts/gc_perf.sh
#   GC_PERF_MUTATION=value-shared bash tools/go2cpp-transpile/scripts/gc_perf.sh
#   GC_PERF_ITERS=200000 GC_PERF_ROUNDS=5 bash tools/go2cpp-transpile/scripts/gc_perf.sh
#   GC_PERF_KEEP=1 ...   # 保留 .dsh_tmp/gc-perf 产物
#
# 退出码：0 = 全部通过；1 = 有检查失败；2 = 负载过高（>1.5）拒绝测量。

set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
TRANS=$(cd "$HERE/.." && pwd)
ROOT=$(cd "$TRANS/../.." && pwd)

GC_ALLOC="$TRANS/testdata/gc_alloc"
GC_PTRS="$TRANS/testdata/gc_ptrs"
GC_CYCLE="$TRANS/testdata/gc_cycle"

CXX=${CXX:-g++}
GO_BIN=${GO_BIN:-/usr/local/go/bin/go}
WORK=${GC_PERF_WORK:-"$ROOT/.dsh_tmp/gc-perf"}
ITERS=${GC_PERF_ITERS:-500000}
ROUNDS=${GC_PERF_ROUNDS:-5}
MUT=${GC_PERF_MUTATION:-none}
KEEP=${GC_PERF_KEEP:-0}
LOAD_LIMIT=1.5

FAILS=0
CHECKS=0

say() { printf '%s\n' "$*"; }
pass() { CHECKS=$((CHECKS + 1)); say "PASS  $*"; }
fail() { CHECKS=$((CHECKS + 1)); FAILS=$((FAILS + 1)); say "FAIL  $*"; }

cleanup() {
  if [ "$KEEP" != "1" ]; then
    rm -rf "$WORK"
  fi
}
trap cleanup EXIT

# ---------- 0. 环境与负载 ----------
say "== 环境 =="
LOAD1=$(awk '{print $1}' /proc/loadavg)
say "loadavg: $(cat /proc/loadavg)"
say "cxx: $("$CXX" --version 2>/dev/null | head -n1)"
say "go:  $("$GO_BIN" version 2>/dev/null || echo 'missing')"
say "iters=$ITERS rounds=$ROUNDS mutation=$MUT"
if awk -v v="$LOAD1" -v l="$LOAD_LIMIT" 'BEGIN{exit !(v > l)}'; then
  say "ERROR: loadavg 1min=$LOAD1 > $LOAD_LIMIT，按约定不测（GC_PERF_FORCE=1 可强制）"
  if [ "${GC_PERF_FORCE:-0}" != "1" ]; then
    exit 2
  fi
  say "WARN: GC_PERF_FORCE=1，继续测量，数字仅作参考"
fi

rm -rf "$WORK"
mkdir -p "$WORK/gen/ptrs" "$WORK/gen/cases"

# ---------- 构建转译器 ----------
if ! (cd "$TRANS" && "$GO_BIN" build -o "$WORK/g2c" . >"$WORK/build.log" 2>&1); then
  cat "$WORK/build.log"
  fail "go build tools/go2cpp-transpile"
  exit 1
fi
pass "go build tools/go2cpp-transpile"

# ---------- 生成 C++ 产物 ----------
gen() {  # $1=src $2=out $3=log
  "$WORK/g2c" -gc-model "$1" -o "$2" >"$3" 2>&1
}
if ! gen "$GC_PTRS" "$WORK/gen/ptrs" "$WORK/gen_ptrs.log"; then
  cat "$WORK/gen_ptrs.log"
  fail "generate gc_ptrs"
  exit 1
fi
pass "generate gc_ptrs"

for c in ptr_local ptr_param ptr_return ptr_field; do
  if ! gen "$GC_ALLOC/cases/$c" "$WORK/gen/cases/$c" "$WORK/gen_$c.log"; then
    cat "$WORK/gen_$c.log"
    fail "generate case $c"
  fi
done

# gc_cycle 是负向用例：必须在生成期被拒绝，且不落盘半成品。
if gen "$GC_CYCLE" "$WORK/gen/cycle" "$WORK/gen_cycle.log"; then
  fail "gc_cycle 本应在生成期被拒绝"
else
  if grep -q 'unsupported' "$WORK/gen_cycle.log"; then
    pass "gc_cycle rejected: $(head -n1 "$WORK/gen_cycle.log")"
  else
    fail "gc_cycle 拒绝信息缺少 unsupported"
  fi
  if [ -d "$WORK/gen/cycle" ]; then
    fail "gc_cycle 拒绝后仍落盘半成品"
  else
    pass "gc_cycle no half output"
  fi
fi

# ---------- 变异体 ----------
SHARED_SRC="$WORK/gen/ptrs/gc_model.cpp"
if [ "$MUT" = "bare-new" ]; then
  sed -e 's/std::make_shared<\([A-Za-z_][A-Za-z0-9_]*\)>(\([A-Za-z_][A-Za-z0-9_]*\){/std::shared_ptr<\1>(new \1{/g' \
    "$SHARED_SRC" >"$WORK/gen/ptrs/gc_model.mut.cpp"
  SHARED_SRC="$WORK/gen/ptrs/gc_model.mut.cpp"
  say "mutation: make_shared<T>(T{...}) -> shared_ptr<T>(new T{...})（每对象 1 次变 2 次分配）"
elif [ "$MUT" = "value-shared" ]; then
  say "mutation: 值语义版改用 shared_ptr（value_shared_variant.cpp）"
elif [ "$MUT" != "none" ]; then
  say "ERROR: 未知 GC_PERF_MUTATION=$MUT（none|bare-new|value-shared）"
  exit 2
fi

# ---------- 编译：计数版 ----------
build_count() {  # $1=src.cpp $2=out
  "$CXX" -std=c++20 -O2 -I"$ROOT/include" "$1" "$GC_ALLOC/new_counter.cpp" -o "$2" \
    >"$WORK/build_count.log" 2>&1 || {
    cat "$WORK/build_count.log"
    return 1
  }
}

build_count "$GC_ALLOC/baseline.cpp" "$WORK/cnt_baseline" || { fail "build baseline"; exit 1; }
build_count "$SHARED_SRC" "$WORK/cnt_shared" || { fail "build shared counter"; exit 1; }
build_count "$GC_ALLOC/value_semantics.cpp" "$WORK/cnt_value" || { fail "build value counter"; exit 1; }
build_count "$GC_ALLOC/value_shared_variant.cpp" "$WORK/cnt_value_shared" || { fail "build value_shared variant"; exit 1; }
for c in ptr_local ptr_param ptr_return ptr_field; do
  build_count "$WORK/gen/cases/$c/gc_model.cpp" "$WORK/cnt_$c" || { fail "build counter $c"; exit 1; }
done

new_count() {  # $1=binary -> 打印 [gc_alloc] new=N 的 N
  "$1" 2>&1 | sed -n 's/.*\[gc_alloc\] new=\([0-9][0-9]*\).*/\1/p' | head -n1
}

BASE=$(new_count "$WORK/cnt_baseline")
BASE=${BASE:-0}

# ---------- 1. 分配计数 ----------
say ""
say "== 1. 分配计数（全局 operator new 次数，baseline 已单列） =="
if [ "$MUT" = "value-shared" ]; then
  VALUE_CNT=$(new_count "$WORK/cnt_value_shared")
else
  VALUE_CNT=$(new_count "$WORK/cnt_value")
fi
SHARED_CNT=$(new_count "$WORK/cnt_shared")
say "baseline（仅 iostream/string 初始化） : $BASE"
say "gc_ptrs / -gc-model shared_ptr       : $SHARED_CNT"
say "value_semantics（手写值语义）        : $VALUE_CNT"
if [ "$MUT" = "value-shared" ]; then
  say "  ↑ 变异模式：值语义版已被替换为 shared_ptr 实现"
fi
for c in ptr_local ptr_param ptr_return ptr_field; do
  say "case $c                           : $(new_count "$WORK/cnt_$c")"
done

if [ "$SHARED_CNT" = "3" ] && [ "$BASE" = "0" ] && [ "$VALUE_CNT" = "0" ] && [ "$MUT" = "none" ]; then
  pass "分配计数基线（shared=3, value=0）"
elif [ "$MUT" = "bare-new" ] && [ "$SHARED_CNT" = "6" ]; then
  pass "变异 red：shared_ptr 分配 3 -> 6"
elif [ "$MUT" = "value-shared" ] && [ "$VALUE_CNT" != "0" ]; then
  pass "变异 red：值语义分配 0 -> $VALUE_CNT"
else
  fail "分配计数与预期不符（shared=$SHARED_CNT value=$VALUE_CNT base=$BASE mut=$MUT）"
fi

# ---------- 2. ASan / LSan ----------
say ""
say "== 2. ASan/LSan（-fsanitize=address,leak） =="
build_asan() {  # $1=src $2=out
  "$CXX" -std=c++20 -g -O1 -fsanitize=address,leak "$1" -o "$2" >"$WORK/build_asan.log" 2>&1 || {
    cat "$WORK/build_asan.log"
    return 1
  }
}

build_asan "$SHARED_SRC" "$WORK/asan_shared" || { fail "build asan shared"; exit 1; }
build_asan "$GC_ALLOC/value_semantics.cpp" "$WORK/asan_value" || { fail "build asan value"; exit 1; }
build_asan "$GC_ALLOC/cycle_leak.cpp" "$WORK/asan_cycle" || { fail "build asan cycle_leak"; exit 1; }

asan_out=$(ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 "$WORK/asan_shared" 2>&1)
asan_rc=$?
if [ "$asan_rc" -eq 0 ] && ! printf '%s' "$asan_out" | grep -qE 'LeakSanitizer|AddressSanitizer'; then
  pass "gc_ptrs shared_ptr: 0 leaked（exit 0，无 sanitizer 报告）"
else
  printf '%s\n' "$asan_out"
  fail "gc_ptrs shared_ptr: sanitizer 报告（exit $asan_rc）"
fi

asan_out=$(ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 "$WORK/asan_value" 2>&1)
asan_rc=$?
if [ "$asan_rc" -eq 0 ] && ! printf '%s' "$asan_out" | grep -qE 'LeakSanitizer|AddressSanitizer'; then
  pass "value_semantics: 0 leaked（exit 0，无 sanitizer 报告）"
else
  printf '%s\n' "$asan_out"
  fail "value_semantics: sanitizer 报告（exit $asan_rc）"
fi

# 负向对照：shared_ptr 环。LSan 判定依据是「不可达」，环整体不可达 -> 应报 leak。
asan_out=$(ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 "$WORK/asan_cycle" 2>&1)
cycle_leak_line=$(printf '%s' "$asan_out" | grep -E 'SUMMARY: (AddressSanitizer|LeakSanitizer)' | head -n1)
if [ -n "$cycle_leak_line" ]; then
  pass "cycle_leak: LSan 检出 RC 环 -> $cycle_leak_line"
else
  fail "cycle_leak: 预期 LSan 报 leak，实际无报告（说明 LSan 对 RC 环不敏感）"
fi

# ---------- 3. 吞吐 ----------
say ""
say "== 3. 吞吐（taskset -c 2，$ROUNDS 轮中位，$ITERS 次/轮） =="
build_opt() {  # $1=src $2=out $3=extra include dir
  if [ -n "${3:-}" ]; then
    "$CXX" -std=c++20 -O2 -I"$3" "$1" -o "$2" >"$WORK/build_opt.log" 2>&1
  else
    "$CXX" -std=c++20 -O2 "$1" -o "$2" >"$WORK/build_opt.log" 2>&1
  fi || {
    cat "$WORK/build_opt.log"
    return 1
  }
}

build_opt "$GC_ALLOC/bench_shared.cpp" "$WORK/bench_shared" "$WORK/gen/ptrs" || { fail "build bench_shared"; exit 1; }
build_opt "$GC_ALLOC/bench_value.cpp" "$WORK/bench_value" "" || { fail "build bench_value"; exit 1; }
build_opt "$GC_ALLOC/bench_core_shared.cpp" "$WORK/bench_core_shared" "" || { fail "build bench_core_shared"; exit 1; }
build_opt "$GC_ALLOC/bench_core_value.cpp" "$WORK/bench_core_value" "" || { fail "build bench_core_value"; exit 1; }

PIN=""
if command -v taskset >/dev/null 2>&1; then
  PIN="taskset -c 2"
else
  say "WARN: 无 taskset，未绑核"
fi

median() {
  sort -n | awk '{a[NR]=$1} END{if(NR==0){print "nan";exit} if(NR%2)printf "%.4f\n",a[(NR+1)/2]; else printf "%.4f\n",(a[NR/2]+a[NR/2+1])/2}'
}

bench_ns() {  # $1=bin
  $PIN "$1" "$ITERS" "$ROUNDS" | awk '{print $3}'
}

SHARED_NS=$(bench_ns "$WORK/bench_shared" | median)
VALUE_NS=$(bench_ns "$WORK/bench_value" | median)
CORE_SHARED_NS=$(bench_ns "$WORK/bench_core_shared" | median)
CORE_VALUE_NS=$(bench_ns "$WORK/bench_core_value" | median)

RATIO_A=$(awk -v a="$VALUE_NS" -v b="$SHARED_NS" 'BEGIN{if(b>0)printf "%.3f",a/b; else print "nan"}')
RATIO_B=$(awk -v a="$CORE_VALUE_NS" -v b="$CORE_SHARED_NS" 'BEGIN{if(b>0)printf "%.3f",a/b; else print "nan"}')
SLOWDOWN_B=$(awk -v a="$CORE_VALUE_NS" -v b="$CORE_SHARED_NS" 'BEGIN{if(a>0)printf "%.1f",b/a; else print "nan"}')

say "A 组（含 5 次 println，端到端）:"
say "  shared_ptr(生成版) : $SHARED_NS ns/op"
say "  value(手写值语义)  : $VALUE_NS ns/op"
say "  比值 value/shared  : $RATIO_A"
say "B 组（纯所有权，无 I/O）:"
say "  shared_ptr_core : $CORE_SHARED_NS ns/op"
say "  value_core      : $CORE_VALUE_NS ns/op"
say "  比值 value/shared : $RATIO_B（shared_ptr 慢 ${SLOWDOWN_B}x）"

if [ "$SHARED_NS" != "nan" ] && [ "$CORE_VALUE_NS" != "nan" ]; then
  pass "吞吐测量完成（A 组 $SHARED_NS vs $VALUE_NS；B 组 $CORE_SHARED_NS vs $CORE_VALUE_NS）"
else
  fail "吞吐测量失败"
fi

# ---------- 4. 峰值 RSS ----------
say ""
say "== 4. 峰值 RSS（/usr/bin/time -v） =="
if [ -x /usr/bin/time ]; then
  for b in cnt_baseline cnt_shared cnt_value; do
    rss=$(/usr/bin/time -v "$WORK/$b" 2>&1 | sed -n 's/.*Maximum resident set size (kbytes): \([0-9]*\).*/\1/p')
    say "  $b: ${rss:-na} KB"
  done
else
  say "  无 /usr/bin/time，跳过"
fi

# ---------- 汇总 ----------
say ""
say "== 汇总 =="
say "checks=$CHECKS failures=$FAILS"
if [ "$FAILS" -ne 0 ]; then
  exit 1
fi
say "RESULT: PASS（mutation=$MUT，复跑命令见 docs/plans/gc-perf-evidence-2026-12-01.md）"
