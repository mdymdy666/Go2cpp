#!/usr/bin/env python3
"""统计 public 区段方法 + production/tests 引用，输出 tests-only 候选。

用法：python3 scripts/scan_public_api.py [--max N]
退出码：0 正常（有无候选都算成功），2 解析失败。
"""
import argparse
import re
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HDRS = [p for p in (ROOT / "include/go2cpp").rglob("*.hpp")
        if "/detail/" not in str(p) and "/internal/" not in str(p)]
NOISE = {"if", "for", "while", "switch", "return", "sizeof", "static_assert", "catch",
         "assert", "defined", "decltype", "noexcept", "throw", "do", "else", "operator",
         "auto", "void", "bool", "int", "char", "unsigned", "signed", "const", "struct",
         "class", "const_cast", "static_cast", "dynamic_cast", "reinterpret_cast", "move",
         "forward", "using", "typedef", "template", "typename", "delete", "new"}
NAME_RE = re.compile(
    r"^\s*(?:\[\[[^\]]*\]\]\s*)*(?:virtual\s+|static\s+|inline\s+|constexpr\s+|explicit\s+|friend\s+)*"
    r"[\w:<>,\s\*&]+?\b(\w+)\s*\(")


def public_methods(text):
    out = []
    state = "none"
    for line in text.splitlines():
        s = line.strip()
        if s.startswith(("public:", "private:", "protected:")):
            state = s.split(":")[0]
            continue
        if s.startswith(("class ", "struct ")):
            state = "none"
            continue
        if state != "public":
            continue
        m = NAME_RE.match(line)
        if not m:
            continue
        name = m.group(1)
        if name in NOISE or len(name) < 4 or name.startswith("~"):
            continue
        out.append(name)
    return out


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--max", type=int, default=80)
    args = parser.parse_args()
    api = {}
    for h in HDRS:
        for name in public_methods(h.read_text(encoding="utf-8", errors="replace")):
            api.setdefault(name, str(h.relative_to(ROOT)))
    src_text = "\n".join(p.read_text(encoding="utf-8", errors="replace")
                         for p in (ROOT / "src").rglob("*.cpp"))
    test_text = "\n".join(p.read_text(encoding="utf-8", errors="replace")
                          for p in (ROOT / "tests").rglob("*.cpp"))
    word = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
    src_c = Counter(word.findall(src_text))
    test_c = Counter(word.findall(test_text))
    cand = [(n, f, test_c[n]) for n, f in api.items() if src_c[n] == 0 and test_c[n] > 0]
    print(f"public_methods={len(api)} tests_only={len(cand)}")
    for n, f, t in sorted(cand, key=lambda x: -x[2])[: args.max]:
        print(f"{n}\t{f}\ttest={t}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
