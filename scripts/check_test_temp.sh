#!/usr/bin/env bash
# 检查测试代码是否绕过了统一的临时目录入口。
#
# 背景：DSH 沙箱把工作区标为 Low 完整性，%TEMP%（Medium）对低 IL 进程不可写；
# 历史上测试各自拼 %TEMP%/temp_directory_path，Windows 上批量崩溃后才被发现。
# 统一入口是 tests/common/temp_dir.hpp（GO2CPP_TEST_TMP -> 当前目录 -> GetTempPathA）。
#
# 豁免：bench_* 是性能基准，固定路径属于测量设置、不参与断言，不强制走 TempDir。
#
# 用法：bash scripts/check_test_temp.sh
# 退出码：0 = 干净；1 = 发现违规（输出 file:line）。
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT" || exit 1

ALLOW="tests/common/temp_dir.hpp"

violations=0
while IFS= read -r path; do
  rel="${path#./}"
  if [ "$rel" = "$ALLOW" ]; then
    continue
  fi
  case "$rel" in
    *bench_*) continue ;;
  esac
  while IFS=: read -r line text; do
    printf '%s:%s: 禁止直接使用临时目录 API（改用 go2cpp_test::TempDir / MakeTempDir）\n  %s\n' \
      "$rel" "$line" "$text"
    violations=$((violations + 1))
  done < <(grep -nE 'temp_directory_path|getenv\("TEMP"\)|getenv\("TMP"\)|"/tmp/' "$path" 2>/dev/null)
done < <(find tests -name '*.cpp' -o -name '*.hpp' | sort)

if [ "$violations" -gt 0 ]; then
  printf '\n共 %d 处违规。统一入口：tests/common/temp_dir.hpp（带回退链与 [skip] 语义）。\n' "$violations"
  exit 1
fi
echo "OK: tests/ 下没有绕过 temp_dir.hpp 的临时目录用法"
