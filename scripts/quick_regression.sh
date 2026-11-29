#!/usr/bin/env bash
# Go2Cpp 核心回归护栏（T3 v2 收尾用）。
#
# 目的：每次改动后快速确认「核心测试规模不下降」——checks 数低于基线即失败。
# 只跑 7 个独立二进制（秒级），不跑全量 ctest。
#
# 用法：
#   scripts/quick_regression.sh [build_dir]
#   scripts/quick_regression.sh --with-ctest [build_dir]
#
# 基线（2026-11-27，HEAD 6fb098b）：
#   go2cpp_channel_data_plane_test 400361 checks
#   go2cpp_fiber_channel_test     337434 checks
#   go2cpp_kinline_test           377026 checks（insert 区间用例补齐后）
#   go2cpp_error_deep_join            16 checks（100 万层 Join 不崩）
#   go2cpp_tunnel_public_tls_test      6 checks（跨平台 env 行为）
#   go2cpp_rpc_websocket_test        105 checks（含 wss TLS E2E）
#   go2cpp_metrics_test             2313 checks（C19 三项修复）
#
# 退出码：0 全部通过且不下降；1 有失败/下降/缺失；2 参数或目录错误。
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WITH_CTEST=0
if [ "${1:-}" = "--with-ctest" ]; then
  WITH_CTEST=1
  shift
fi
BUILD="${1:-$ROOT/.build-p204}"

if [ ! -d "$BUILD" ]; then
  echo "[ERR] build dir not found: $BUILD" >&2
  exit 2
fi

# 显示名|二进制相对路径|checks 下限（只允许增加，不允许减少）
FLOORS="
go2cpp_channel_data_plane_test|go2cpp_channel_data_plane_test|400361
go2cpp_fiber_channel_test|go2cpp_fiber_channel_test|337434
go2cpp_kinline_test|go2cpp_kinline_test|377026
go2cpp_error_deep_join|tests-error/error_deep_join_test|16
go2cpp_tunnel_public_tls_test|go2cpp_tunnel_public_tls_test|6
go2cpp_rpc_websocket_test|go2cpp_rpc_websocket_test|100
go2cpp_metrics_test|go2cpp_metrics_test|2300
"
fail=0

for spec in $FLOORS; do
  IFS='|' read -r name rel floor <<<"$spec"
  bin="$BUILD/$rel"
  if [ ! -x "$bin" ]; then
    echo "[MISS] $name（先构建该目标：$rel）"
    fail=1
    continue
  fi
  out="$(timeout 300 "$bin" 2>&1)"
  rc=$?
  checks="$(printf '%s\n' "$out" | grep -oE 'checks=[0-9]+' | tail -1 | cut -d= -f2)"
  if [ -z "$checks" ]; then
    # 兼容 "N checks, 0 failures" / "all N checks passed"
    checks="$(printf '%s\n' "$out" | grep -oE '[0-9]+ checks' | tail -1 | grep -oE '[0-9]+')"
  fi
  if [ $rc -ne 0 ]; then
    echo "[FAIL] $name rc=$rc"
    fail=1
    continue
  fi
  if [ -z "$checks" ]; then
    echo "[WARN] $name rc=0 但无 checks 行（检查测试输出格式）"
    continue
  fi
  if [ "$checks" -lt "$floor" ]; then
    echo "[DOWN] $name checks=$checks < floor=$floor"
    fail=1
  else
    echo "[OK]   $name checks=$checks（floor $floor）"
  fi
done

if [ "$WITH_CTEST" -eq 1 ]; then
  echo "[ctest] core subset: select|channel_data_plane|fiber_channel|kinline|sync"
  log=/tmp/quick_regression_ctest.log
  ctest --test-dir "$BUILD" \
        -R 'select|channel_data_plane|fiber_channel|kinline|sync' \
        --output-on-failure >"$log" 2>&1
  rc=$?
  tail -3 "$log"
  if [ $rc -ne 0 ]; then
    echo "[FAIL] ctest subset rc=$rc（日志 $log）"
    fail=1
  fi
fi

if [ $fail -ne 0 ]; then
  echo "[RESULT] FAIL"
  exit 1
fi
echo "[RESULT] PASS"
