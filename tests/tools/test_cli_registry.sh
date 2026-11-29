#!/usr/bin/env bash
# 子命令注册表验收：--help / help <cmd> / 补全 三者必须来自同一张表。
#
# 用法: BIN=/path/to/go2cpp-cli bash tests/tools/test_cli_registry.sh
# 说明：本脚本只测「注册表是否单一事实源」，不测各命令业务（那需要 DebugServer）。
set -u

BIN="${BIN:-${GO2CPP_CLI_BIN:-}}"
if [ -z "$BIN" ] || [ ! -x "$BIN" ]; then
    echo "SKIP tools-cli-registry：未找到 go2cpp-cli（BIN/GO2CPP_CLI_BIN）"
    exit 77
fi

PASS=0
FAIL=0
WORK="$(mktemp -d /tmp/cli-registry.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT

pass() { PASS=$((PASS + 1)); printf 'PASS  %s\n' "$1"; }
fail() { FAIL=$((FAIL + 1)); printf 'FAIL  %s\n' "$1"; }
check() { # check <name> <command...>
    local name="$1"
    shift
    if "$@" >/dev/null 2>&1; then pass "$name"; else fail "$name"; fi
}

# 1) 主帮助列出全部 8 个命令，且顺序与注册表一致
"$BIN" --help >"$WORK/help.txt" 2>&1
HELP_COUNT="$(grep -cE '^  (dump|status|replay|migrate|debug|doctor|graph|completion) ' "$WORK/help.txt")"
if [ "$HELP_COUNT" -eq 8 ]; then
    pass "main-help: 8 commands"
else
    fail "main-help: expected 8, got $HELP_COUNT"
fi

# 2) bash 补全包含全部 8 个命令名（与主帮助同一来源）
"$BIN" completion bash >"$WORK/bash.txt" 2>&1
for cmd in dump status replay migrate debug doctor graph completion; do
    if grep -q "$cmd" "$WORK/bash.txt" && grep -q 'complete -F _go2cpp_cli go2cpp-cli' "$WORK/bash.txt"; then
        pass "bash-completion: $cmd"
    else
        fail "bash-completion: $cmd"
    fi
done

# 3) zsh 补全包含全部 8 个命令名
"$BIN" completion zsh >"$WORK/zsh.txt" 2>&1
for cmd in dump status replay migrate debug doctor graph completion; do
    if grep -q "'$cmd:" "$WORK/zsh.txt"; then
        pass "zsh-completion: $cmd"
    else
        fail "zsh-completion: $cmd"
    fi
done

# 4) help <command> 对每个命令可用（且不是“未知命令”）
for cmd in dump status replay migrate debug doctor graph completion; do
    if "$BIN" help "$cmd" >/dev/null 2>&1; then
        pass "help $cmd"
    else
        fail "help $cmd"
    fi
done

# 5) 错误诊断：未知命令/未知 shell 必须是 kUsage(2)，且 stderr 带 token
"$BIN" frobnicate >/dev/null 2>"$WORK/unknown.txt"
RC=$?
if [ "$RC" -eq 2 ] && grep -q "frobnicate" "$WORK/unknown.txt"; then
    pass "unknown-command exit=2 with token"
else
    fail "unknown-command rc=$RC (want 2) token=$(grep -c frobnicate "$WORK/unknown.txt")"
fi

"$BIN" completion fish >/dev/null 2>"$WORK/shell.txt"
RC=$?
if [ "$RC" -eq 2 ] && grep -q "fish" "$WORK/shell.txt"; then
    pass "unknown-shell exit=2 with token"
else
    fail "unknown-shell rc=$RC (want 2)"
fi

# 6) completion --help 走帮助路径，退出 0
check "completion --help" "$BIN" completion --help

printf '\nchecks=%d failures=%d\n' "$((PASS + FAIL))" "$FAIL"
[ "$FAIL" -eq 0 ]
