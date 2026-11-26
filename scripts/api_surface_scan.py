#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""go2cpp 公开 API 表面扫描器（只读，不编译）。

扫描 include/go2cpp/**/*.hpp，解析 namespace go2cpp 下的**命名空间级**公开声明，
按「函数 / 类结构体 / 类型别名 / 常量 / 变量 / 枚举」分类，按模块聚合，
并按 (命名空间, 名字, 参数类型) 去重（同一函数的「声明 + 内联定义」只算 1 个 API）。

统计口径：
- 只统计 namespace go2cpp 及其嵌套命名空间（排除 detail/internal/impl/private/testing/
  kinline_detail/kinline_test_hook——后两者是公开头内的实现细节/测试钩子，见 INTERNAL_NS）；
- 类/结构体/枚举整体算 1 个符号，其成员随类型冻结，不单列；
- 函数按重载分别计数，声明与定义合并；
- 排除目录 detail/、internal/、impl/、private/ 与 *_internal.hpp / *_detail.hpp。

用法:
  python3 api_surface_scan.py --root /UserData/CodexWorkSpace/Go2cpp \
      [--json /tmp/api-surface.json] [--dump MODULE]

退出码: 0 正常；2 解析/IO 失败。
"""

import argparse
import json
import re
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

INTERNAL_NS = {"detail", "internal", "impl", "private", "_detail", "testing",
               # KInline 系列的 sds 实现细节（KInlineSdsType 等只在内部使用）与
               # 仅宏 GO2CPP_KINLINE_TEST_ALLOC_INJECTION 下声明的测试钩子；
               # 扫描器不求解宏条件（只删 # 行），故按命名空间排除。
               "kinline_detail", "kinline_test_hook"}
EXPORT_MACRO_RE = re.compile(r"^[A-Z][A-Z0-9_]*_(API|EXPORT|VISIBILITY)$")
IDENT_RE = re.compile(r"^[A-Za-z_]\w*$")
BUILTIN = {"void", "bool", "char", "short", "int", "long", "float", "double",
           "signed", "unsigned", "auto", "size_t", "wchar_t", "char8_t",
           "char16_t", "char32_t"}
QUALIFIERS = {"inline", "constexpr", "consteval", "constinit", "extern", "static",
              "volatile", "const", "mutable", "thread_local", "virtual", "explicit",
              "friend", "typename", "class", "struct", "enum", "union"}

TOKEN_RE = re.compile(
    r"(?P<ws>\s+)"
    r"|(?P<ident>[A-Za-z_]\w*)"
    r"|(?P<num>\d[\w.']*)"
    r'|(?P<string>"(?:\\.|[^"\\])*")'
    r"|(?P<char>'(?:\\.|[^'\\])*')"
    r"|(?P<punct>::|->|\.\.\.|[{}()\[\];,<>=\-+*/%&|\^!~?:.#])"
)


# ---------------------------------------------------------------- 预处理

def strip_comments(text):
    """去掉 // 与 /* */ 注释，保留换行以维持行号；跳过字符串/字符字面量。"""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            j = text.find("\n", i)
            if j < 0:
                break
            i = j
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            j = text.find("*/", i + 2)
            seg = text[i:n if j < 0 else j + 2]
            out.append("\n" * seg.count("\n"))
            i = n if j < 0 else j + 2
        elif c in "\"'":
            quote = c
            j = i + 1
            while j < n:
                if text[j] == "\\":
                    j += 2
                    continue
                if text[j] == quote:
                    j += 1
                    break
                j += 1
            out.append(text[i:j])
            i = j
        else:
            out.append(c)
            i += 1
    return "".join(out)


def strip_preprocessor(text):
    """把 # 开头的预处理行替换为空行（含反斜杠续行）。"""
    res, cont = [], False
    for line in text.split("\n"):
        if cont:
            cont = line.rstrip().endswith("\\")
            res.append("")
            continue
        if line.lstrip().startswith("#"):
            cont = line.rstrip().endswith("\\")
            res.append("")
        else:
            res.append(line)
    return "\n".join(res)


def tokenize(text):
    toks, line, pos, n = [], 1, 0, len(text)
    while pos < n:
        m = TOKEN_RE.match(text, pos)
        if not m:
            if text[pos] == "\n":
                line += 1
            pos += 1
            continue
        kind = m.lastgroup
        s = m.group(0)
        if kind == "ws":
            line += s.count("\n")
        else:
            toks.append((kind, s, line))
            line += s.count("\n")
        pos = m.end()
    return toks


# ---------------------------------------------------------------- 扫描

def is_internal_path(rel: Path) -> bool:
    parts = [p.lower() for p in rel.parts]
    if any(p in ("detail", "internal", "impl", "private", "tests", "test") for p in parts[:-1]):
        return True
    name = parts[-1]
    return ("_internal." in name or name.endswith("_detail.hpp")
            or "_detail." in name or ".inc" in name)


def module_of(rel: Path) -> str:
    return rel.stem if len(rel.parts) == 1 else rel.parts[0]


def norm_params(toks):
    """参数列表归一化：去参数名、去空白差异，保留类型与个数。"""
    segs, cur, depth = [], [], 0
    for t in toks:
        if t in ("(", "<", "[", "{"):
            depth += 1
        elif t in (")", ">", "]", "}"):
            depth -= 1
        if t == "," and depth == 0:
            segs.append(cur)
            cur = []
        else:
            cur.append(t)
    if cur:
        segs.append(cur)
    out = []
    for seg in segs:
        seg = list(seg)
        # 只在「末尾 ident 明显是参数名」时去掉：前一个 token 是 &/*/>/] 或类型 ident
        # （`const std::string&` 末尾是 &，不是 ident，保留类型）
        if (len(seg) >= 2 and IDENT_RE.match(seg[-1]) and seg[-1] not in BUILTIN
                and seg[-2] != "::"
                and (seg[-2] in ("&", "&&", "*", ">", "]") or IDENT_RE.match(seg[-2]))):
            seg = seg[:-1]
        out.append(" ".join(seg))
    return ",".join(out)


def scan_tokens(toks, rel, symbols):
    scopes = []
    n = len(toks)
    i = 0
    mod = module_of(rel)

    def skip_paren(j):
        depth = 0
        while j < n:
            t = toks[j][1]
            if t == "(":
                depth += 1
            elif t == ")":
                depth -= 1
                if depth == 0:
                    return j + 1
            j += 1
        return n

    def skip_braces(j):
        depth = 0
        while j < n:
            t = toks[j][1]
            if t == "{":
                depth += 1
            elif t == "}":
                depth -= 1
                if depth == 0:
                    return j + 1
            j += 1
        return n

    def skip_angle(j):
        depth = 0
        while j < n:
            t = toks[j][1]
            if t == "<":
                depth += 1
            elif t == ">":
                depth -= 1
                if depth == 0:
                    return j + 1
            j += 1
        return n

    def skip_attr(j):
        j += 2
        while j + 1 < n and not (toks[j][1] == "]" and toks[j + 1][1] == "]"):
            j += 1
        return j + 2

    def visible():
        if not scopes:
            return False
        first = scopes[0]
        if first["kind"] != "ns" or not first["parts"] or first["parts"][0] != "go2cpp":
            return False
        for s in scopes:
            if s["kind"] in ("class", "enum", "block"):
                return False
            if s["kind"] == "ns" and any(p in INTERNAL_NS for p in s["parts"]):
                return False
        return True

    def cur_ns():
        return "::".join(s["name"] for s in scopes if s["kind"] == "ns")

    def add(kind, name, line, params=""):
        if not name:
            return
        symbols.append({"module": mod, "file": str(rel), "kind": kind, "name": name,
                        "ns": cur_ns(), "params": params, "line": line})

    while i < n:
        kind, text, line = toks[i]

        if text == "}":
            if scopes:
                scopes.pop()
            i += 1
            continue

        if text == "[" and i + 1 < n and toks[i + 1][1] == "[":
            i = skip_attr(i)
            continue

        # namespace / inline namespace（无论可见与否都要跟踪）
        if text == "namespace" or (text == "inline" and i + 1 < n and toks[i + 1][1] == "namespace"):
            j = i
            if text == "inline":
                j += 1
            j += 1  # skip 'namespace'
            parts = []
            while j < n:
                if toks[j][0] == "ident":
                    parts.append(toks[j][1])
                    j += 1
                    if j < n and toks[j][1] == "::":
                        j += 1
                        continue
                    break
                break
            while j < n and toks[j][1] not in ("{", ";"):
                j += 1
            if j < n and toks[j][1] == "{":
                scopes.append({"kind": "ns", "name": "::".join(parts), "parts": parts})
                i = j + 1
            else:
                i = j + 1
            continue

        if not visible():
            if text == "{":
                scopes.append({"kind": "block", "name": "", "parts": []})
            i += 1
            continue

        if text == "static_assert":
            j = i
            while j < n and toks[j][1] != ";":
                j += 1
            i = j + 1
            continue

        if text == "template":
            j = i + 1
            if j < n and toks[j][1] == "<":
                j = skip_angle(j)
            i = j
            continue

        if text == "using":
            j = i + 1
            if j < n and toks[j][1] == "namespace":
                while j < n and toks[j][1] != ";":
                    j += 1
                i = j + 1
                continue
            name, has_eq = "", False
            while j < n and toks[j][1] not in (";", "{", "}"):
                if toks[j][1] == "[" and j + 1 < n and toks[j + 1][1] == "[":
                    j = skip_attr(j)
                    continue
                if toks[j][1] == "=":
                    has_eq = True
                    break
                if not name and toks[j][0] == "ident":
                    name = toks[j][1]
                j += 1
            if has_eq and name:
                add("alias", name, line)
            while i < n and toks[i][1] not in (";", "{", "}"):
                i += 1
            if i < n and toks[i][1] == ";":
                i += 1
            continue

        if text == "typedef":
            j, last, depth_p = i, "", 0
            while j < n and toks[j][1] != ";":
                t = toks[j][1]
                if t == "(":
                    depth_p += 1
                elif t == ")":
                    depth_p -= 1
                elif toks[j][0] == "ident" and depth_p == 0:
                    last = t
                j += 1
            # 函数指针：取 (*Name) 里的 Name
            if "(*" in " ".join(toks[k][1] for k in range(i, j)):
                for k in range(i, j - 1):
                    if toks[k][1] == "*" and toks[k + 1][0] == "ident":
                        last = toks[k + 1][1]
                        break
            if last:
                add("alias", last, line)
            i = j + 1
            continue

        if text in ("class", "struct", "union", "enum"):
            j = i + 1
            if text == "enum" and j < n and toks[j][1] in ("class", "struct"):
                j += 1
            name = ""
            while j < n and toks[j][1] in ("alignas",):
                j = skip_paren(j + 1) if j + 1 < n and toks[j + 1][1] == "(" else j + 1
            if j < n and toks[j][1] == "[" and j + 1 < n and toks[j + 1][1] == "[":
                j = skip_attr(j)
            if j < n and toks[j][0] == "ident":
                name = toks[j][1]
                if EXPORT_MACRO_RE.match(name) and j + 1 < n and toks[j + 1][0] == "ident":
                    j += 1
                    name = toks[j][1]
                j += 1
            while j < n and toks[j][1] not in ("{", ";"):
                if toks[j][1] == "(":
                    j = skip_paren(j)
                    continue
                j += 1
            if j < n and toks[j][1] == ";":
                i = j + 1
                continue
            if j < n and toks[j][1] == "{":
                add("enum" if text == "enum" else "class", name, line)
                scopes.append({"kind": "class", "name": name, "parts": []})
                i = j + 1
                continue
            i = j + 1
            continue

        # 普通声明
        j, paren, decl = i, 0, []
        ended = "eof"
        while j < n:
            t = toks[j][1]
            if t == "[" and j + 1 < n and toks[j + 1][1] == "[":
                j = skip_attr(j)
                continue
            if t == "(":
                paren += 1
            elif t == ")":
                paren -= 1
            if paren == 0 and t == ";":
                decl.append(t)
                ended = "semi"
                j += 1
                break
            if paren == 0 and t == "{":
                if "=" in decl or "(" not in decl:
                    j = skip_braces(j)
                    continue
                ended = "body"
                break
            if paren == 0 and t == "}":
                ended = "unbalanced"
                break
            decl.append(t)
            j += 1

        classify_decl(decl, ended, line, add)
        if ended == "body":
            scopes.append({"kind": "block", "name": "", "parts": []})
            i = j + 1
        elif ended == "semi":
            i = j
        else:
            i = j + 1


def classify_decl(decl, ended, line, add):
    toks = [t for t in decl if t != ";"]
    if not toks or toks[0] in ("static_assert", "friend"):
        return
    if len(toks) < 2:
        return

    assign_idx = -1
    for k, t in enumerate(toks):
        if t == "=":
            nxt = toks[k + 1] if k + 1 < len(toks) else ""
            if nxt not in ("0", "delete", "default"):
                assign_idx = k
                break

    if assign_idx >= 0:
        # 变量/常量：取 = 前最后一个 ident
        name = ""
        for k in range(assign_idx - 1, -1, -1):
            t = toks[k]
            if IDENT_RE.match(t) and t not in QUALIFIERS and t not in BUILTIN:
                name = t
                break
        if not name:
            return
        is_const = any(t in ("constexpr", "consteval", "const", "constinit") for t in toks[:assign_idx])
        add("constant" if is_const else "variable", name, line)
        return

    if "(" in toks:
        first = toks.index("(")
        # 平衡括号
        depth, end = 0, -1
        for idx in range(first, len(toks)):
            if toks[idx] == "(":
                depth += 1
            elif toks[idx] == ")":
                depth -= 1
                if depth == 0:
                    end = idx
                    break
        if end < 0:
            return
        # 名字：'(' 前最近 ident（跳过模板闭合 >、::、*、&）
        k = first - 1
        while k >= 0 and toks[k] in (">", "::", "*", "&", "&&", ")", "]", "const", "volatile"):
            k -= 1
        name = ""
        if k >= 0 and IDENT_RE.match(toks[k]) and toks[k] not in QUALIFIERS and toks[k] not in BUILTIN:
            name = toks[k]
        else:
            # operator 重载：向前找 operator 关键字并拼符号
            m = first - 1
            while m >= 0 and toks[m] != "operator" and first - m <= 4:
                m -= 1
            if m >= 0 and toks[m] == "operator":
                if m >= 1 and toks[m - 1] == "::":
                    add("__qualified_skip__", "operator", line)
                    return
                name = "operator" + "".join(toks[m + 1:first]) if m + 1 < first else "operator()"
        if not name:
            return
        if name in ("noexcept", "decltype", "sizeof", "alignas", "return", "new", "delete"):
            return
        # 限定名（Class::Method / ns::func）：类外成员定义或重复定义，不计命名空间级 API
        if k >= 1 and toks[k - 1] == "::":
            add("__qualified_skip__", name, line)
            return
        trail = toks[end + 1:]
        # ) 后若直接是 ident（无 ->），多为函数指针变量/宏拼接，跳过
        if trail and IDENT_RE.match(trail[0]) and trail[0] not in (
                "const", "volatile", "noexcept", "override", "final", "mutable"):
            return
        params = norm_params(toks[first + 1:end])
        add("function", name, line, params)
        return

    # 无 =、无 ( ：extern int x; 之类的变量声明
    name = ""
    for k in range(len(toks) - 1, -1, -1):
        t = toks[k]
        if IDENT_RE.match(t) and t not in QUALIFIERS and t not in BUILTIN:
            name = t
            break
    if name:
        is_const = any(t in ("constexpr", "const", "extern") for t in toks)
        add("constant" if is_const else "variable", name, line)


# ---------------------------------------------------------------- 主流程

def dedup_key(s):
    if s["kind"] == "function":
        return (s["module"], s["ns"], s["kind"], s["name"], s["params"])
    return (s["module"], s["ns"], s["kind"], s["name"], "")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", required=True)
    ap.add_argument("--json", default="")
    ap.add_argument("--dump", default="")
    args = ap.parse_args()

    root = Path(args.root).resolve()
    inc = root / "include" / "go2cpp"
    if not inc.is_dir():
        print(f"ERROR: {inc} 不存在", file=sys.stderr)
        return 2

    all_headers = sorted(inc.rglob("*.hpp"))
    scanned, skipped = [], []
    raw = []
    for h in all_headers:
        rel = h.relative_to(inc)
        if is_internal_path(rel):
            skipped.append(str(rel))
            continue
        text = h.read_text(encoding="utf-8", errors="replace")
        toks = tokenize(strip_preprocessor(strip_comments(text)))
        before = len(raw)
        scan_tokens(toks, rel, raw)
        scanned.append((rel, len(raw) - before))

    # 去重：声明 + 内联定义只算 1 个 API
    qualified = [s for s in raw if s["kind"] == "__qualified_skip__"]
    raw = [s for s in raw if s["kind"] != "__qualified_skip__"]
    seen, symbols = set(), []
    for s in raw:
        k = dedup_key(s)
        if k in seen:
            continue
        seen.add(k)
        symbols.append(s)

    files = Counter()
    for rel, _ in scanned:
        files[module_of(rel)] += 1
    mod = defaultdict(Counter)
    for s in symbols:
        mod[s["module"]][s["kind"]] += 1

    def total(c):
        return sum(c.values())

    rows = sorted(mod.items(), key=lambda kv: (-total(kv[1]), kv[0]))
    print(f"root={root}")
    print(f"hpp_total={len(all_headers)} hpp_scanned={len(scanned)} hpp_skipped_internal={len(skipped)}")
    print(f"raw_decls={len(raw)} qualified_skipped={len(qualified)} symbols_dedup={len(symbols)}")
    print(f"{'module':<14}{'files':>6}{'function':>9}{'class':>7}{'enum':>6}{'alias':>7}{'const':>7}{'var':>5}{'total':>7}")
    for name, c in rows:
        print(f"{name:<14}{files[name]:>6}{c['function']:>9}{c['class']:>7}{c['enum']:>6}"
              f"{c['alias']:>7}{c['constant']:>7}{c['variable']:>5}{total(c):>7}")
    kinds = Counter(s["kind"] for s in symbols)
    print("kinds=" + ", ".join(f"{k}={v}" for k, v in kinds.most_common()))

    if args.dump:
        for s in symbols:
            if s["module"] == args.dump:
                print(f"  {s['file']}:{s['line']}\t{s['kind']}\t{s['ns']}::{s['name']}({s['params']})")

    if args.json:
        payload = {
            "root": str(root),
            "hpp_total": len(all_headers),
            "hpp_scanned": len(scanned),
            "hpp_skipped_internal": len(skipped),
            "skipped_files": skipped,
            "raw_decls": len(raw),
            "qualified_skipped": len(qualified),
            "qualified_sample": qualified[:40],
            "symbols_total": len(symbols),
            "kinds": dict(kinds),
            "modules": {name: {"files": files[name], **dict(c), "total": total(c)}
                        for name, c in rows},
            "symbols": symbols,
        }
        Path(args.json).write_text(json.dumps(payload, ensure_ascii=False, indent=1),
                                   encoding="utf-8")
        print(f"json={args.json}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
