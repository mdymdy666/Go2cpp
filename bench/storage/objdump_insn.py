#!/usr/bin/env python3
"""统计 Go2Cpp KV 热路径符号的指令条数（objdump 静态证据）。

用法：
    python3 bench/storage/objdump_insn.py <binary> [pattern ...]

默认 pattern 覆盖 put/get/write_batch 路径。输出两段：
1. 匹配符号的指令条数（按条数降序）；
2. 全二进制 .text 指令总数与匹配占比。

口径说明（写进报告时必须带上）：
- 只统计 `objdump -d` 里**独立存在**的符号；被内联进调用方的函数不计入。
- 指令数 = `objdump` 反汇编中以 `<addr>:` 开头的行数（含 nop/对齐填充）。
"""
import re
import subprocess
import sys

DEFAULT_PATTERNS = [
    "KV::Put",
    "KV::Get",
    "WriteBatch::Append",
    "WriteBatch::Put",
    "WriteBatch::Delete",
    "DBImpl::Put",
    "DBImpl::Get",
    "WAL::Append",
    "WAL::Sync",
    "GroupSync",
]


def disassemble(binary: str) -> str:
    proc = subprocess.run(
        ["objdump", "-d", "-C", "--no-show-raw-insn", binary],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if proc.returncode != 0:
        sys.stderr.write(proc.stderr)
        raise SystemExit(proc.returncode)
    return proc.stdout


def main() -> int:
    if len(sys.argv) < 2:
        sys.stderr.write(__doc__)
        return 2
    binary = sys.argv[1]
    patterns = sys.argv[2:] or DEFAULT_PATTERNS

    counts = {}
    current = None
    total = 0
    for line in disassemble(binary).splitlines():
        header = re.match(r"^[0-9a-f]+ <(.+)>:$", line)
        if header:
            current = header.group(1)
            counts.setdefault(current, 0)
            continue
        if current is not None and re.match(r"^\s+[0-9a-f]+:\s", line):
            counts[current] += 1
            total += 1

    rows = []
    for name, insns in counts.items():
        if insns == 0:
            continue
        if any(p in name for p in patterns):
            rows.append((insns, name))
    rows.sort(reverse=True)

    print(f"# binary: {binary}")
    print(f"# .text instructions: {total}")
    print("| symbol | insns |")
    print("|---|---:|")
    for insns, name in rows:
        print(f"| `{name}` | {insns} |")
    matched = sum(insns for insns, _ in rows)
    print(f"\n# matched total: {matched} insns "
          f"({100.0 * matched / total:.2f}% of .text)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
