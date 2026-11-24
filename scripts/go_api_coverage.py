#!/usr/bin/env python3
"""Go 标准库 API 覆盖率矩阵生成器（可审计版）。

数据来源（真实、可复跑）：
  1. Go 侧：本机 `go list -json <pkg>` 得到编译文件列表，再用 go/parser 解析
     AST，导出「导出函数 / 导出方法 / 导出类型 / 导出 const / 导出 var」。
     不依赖网络，不手写清单。
  2. 项目侧：扫描 `include/go2cpp/**` 中「Go 包 → 项目头文件」映射表覆盖的
     头文件，按行提取类/结构体/枚举、命名空间级函数、类方法、常量/变量声明，
     记录 `file:line` 与原始声明行（供审计抽查）。
  3. 测试侧：在 `TEST_MAP` 限定的 `tests/<模块>` 内查找 `Name(`（方法还要求接收者
     类型名在同一测试文件出现），记录首个 `file:line`。

覆盖率口径（文档 §1 同步说明）：
  - 分母：Go 导出符号数（func + method + type + const + var；接口方法、
    结构体字段不计，因为它们没有可直接对应的 C++ 符号）。
  - 命中：在该包映射的项目头文件集合中，存在同名声明：
      * type   —— 同名 class/struct/enum/using；
      * func   —— 同名函数声明；
      * method —— 同名函数声明，且接收者类型名在同一文件集合中出现；
      * const/var —— 同名标识符声明（含枚举值/常量）。
  - 测试命中：在包限定的 tests/<模块> 内出现 `Name(`（方法要求接收者类型同文件），
    属「文本引用」下限估计，不是运行期覆盖率。
  - 包级覆盖率 = 有 >=1 个 Go 符号命中的包数 / 包总数。
  - API 级覆盖率 = 命中符号数 / 分母符号数。
  - Top20 加权 = Top20 核心包命中总数 / Top20 核心包符号总数。

用法：
  python3 scripts/go_api_coverage.py                 # 控制台摘要
  python3 scripts/go_api_coverage.py --json out.json # 明细 JSON（可审计）
  python3 scripts/go_api_coverage.py --markdown      # 输出矩阵表（md）

退出码：0 正常；2 Go 工具链不可用或符号解析失败。
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import tempfile
from collections import OrderedDict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HDR = ROOT / "include" / "go2cpp"
TESTS = ROOT / "tests"

# 任务给定的 52 个「常用包」。注意：Go 没有 hash/sha256，SHA-256 位于
# crypto/sha256；这里按真实包名统计（文档中注明与任务列表的差异）。
GO_PKGS = [
    "fmt", "os", "io", "bufio", "bytes", "strings", "strconv", "sort", "math",
    "math/rand", "time", "sync", "sync/atomic", "context", "errors", "flag", "log",
    "log/slog", "encoding/json", "encoding/xml", "encoding/csv", "encoding/base64",
    "encoding/hex", "encoding/binary", "hash/crc32", "crypto/sha256", "crypto/rand",
    "crypto/tls", "net", "net/http", "net/url", "net/textproto", "path",
    "path/filepath", "regexp", "reflect", "runtime", "runtime/debug", "container/list",
    "container/heap", "container/ring", "compress/gzip", "compress/flate",
    "database/sql", "io/fs", "os/exec", "os/signal", "os/user", "text/template",
    "unicode", "unicode/utf8", "mime/multipart",
    # 2026-11-24 扩展：Go 1.21+ 泛型标准包（slices/maps）。原 52 包为任务给定集合，
    # 这两包是标准库真实存在的常用包，计入后口径为 54 包（文档同步更新）。
    "slices", "maps",
]

# Go 包 → 项目头文件（相对 include/go2cpp，支持 glob）。空列表 = 未找到对应实现。
# 依据：头文件顶部注释声明的 Go 包（如 `go2cpp/go/crypto_rand.hpp` 写明
# 「Go crypto/rand 的 C++ 对应物」），以及目录语义一一对应。
PKG_MAP = {
    "fmt": ["tools/fmt.hpp", "go/aliases.hpp"],
    "os": ["os/os.hpp", "os/file.hpp", "os/dir.hpp", "os/error_bridge.hpp", "os/proc.hpp", "go/aliases.hpp"],
    "io": ["tools/streams.hpp", "streams.hpp", "go/io.go.hpp", "network/io.hpp", "go/aliases.hpp"],
    "bufio": ["bufio/*.hpp"],
    "bytes": ["tools/bytes.hpp", "bytes.hpp", "go/aliases.hpp"],
    "strings": ["tools/strings.hpp", "go/aliases.hpp"],
    "strconv": ["tools/strconv.hpp", "tools/strconv_core.hpp", "go/aliases.hpp"],
    "sort": ["tools/sort.hpp", "sort.hpp", "go/aliases.hpp"],
    "slices": ["slices.hpp"],
    "maps": ["maps.hpp"],
    "math": ["math/math.hpp"],
    "math/rand": ["math/rand.hpp"],
    "time": ["tools/time.hpp", "go/time.go.hpp", "go/aliases.hpp"],
    "sync": ["go/sync.go.hpp", "concurrency/sync.hpp", "concurrency/locks.hpp",
             "concurrency/rwmutex.hpp", "sync.hpp"],
    "sync/atomic": ["go/sync_atomic.hpp"],
    "context": ["go/context.go.hpp", "context.hpp", "concurrency/context.hpp"],
    "errors": ["error/error.hpp", "error/code.hpp", "error/legacy.hpp", "go/error.go.hpp", "go/aliases.hpp"],
    "flag": ["go/flag.hpp"],
    "log": ["logging/log.hpp", "logging/rotate.hpp", "logging/redact.hpp"],
    "log/slog": [],
    "encoding/json": ["json/*.hpp", "json/core/*.hpp", "json/kstd/*.hpp"],
    "encoding/xml": [],
    "encoding/csv": ["encoding/csv.hpp"],
    "encoding/base64": ["encoding/base64.hpp"],
    "encoding/hex": ["encoding/hex.hpp", "encoding/hex_core.hpp"],
    "encoding/binary": ["encoding/binary.hpp"],
    "hash/crc32": ["hash/crc32.hpp", "go/crc32.hpp"],
    "crypto/sha256": ["hash/sha256.hpp"],
    "crypto/rand": ["go/crypto_rand.hpp"],
    "crypto/tls": [],
    "net": ["go/net.go.hpp", "go/net_error.hpp", "network/socket.hpp", "network/address.hpp"],
    "net/http": ["network/http.hpp", "http.hpp"],
    "net/url": [],
    "net/textproto": [],
    "path": ["path/path.hpp"],
    "path/filepath": ["path/filepath.hpp"],
    "regexp": [],
    "reflect": ["reflect/*.hpp"],
    "runtime": [],
    "runtime/debug": ["debug/*.hpp"],
    "container/list": ["container/list.hpp"],
    "container/heap": ["container/heap.hpp"],
    "container/ring": ["container/ring.hpp"],
    "compress/gzip": ["compress/gzip.hpp"],
    "compress/flate": ["compress/flate.hpp", "compress/level.hpp"],
    "database/sql": ["storage/db.hpp"],
    "io/fs": ["os/file.hpp"],
    "os/exec": ["os/proc.hpp"],
    "os/signal": ["go/os_signal.hpp"],
    "os/user": [],
    "text/template": [],
    "unicode": [],
    "unicode/utf8": ["tools/strings.hpp", "bufio/scanner.hpp", "path/path.hpp"],
    "mime/multipart": [],
}

# Go 包 → tests/ 下的测试目录（按包限定搜索范围，避免 `New`/`Write` 等短名
# 在无关测试里误命中；空列表 = 该包没有专属测试）。
TEST_MAP = {
    "fmt": ["tools", "go_api"], "os": ["os"],
    "io": ["network", "concurrency", "go_api", "tools"], "bufio": ["bufio"],
    "bytes": ["tools", "go_api"], "strings": ["tools", "go_api"],
    "strconv": ["tools", "go_api"], "sort": ["tools", "go_api"],
    "math": ["math"], "math/rand": ["math", "go_api"], "time": ["tools", "go_api"],
    "sync": ["concurrency", "go_api"], "sync/atomic": ["go_api"], "context": ["concurrency", "go_api"],
    "errors": ["error"], "flag": ["go_api"], "log": ["logging"], "log/slog": [],
    "encoding/json": ["json"], "encoding/xml": [], "encoding/csv": ["encoding"],
    "encoding/base64": ["encoding"], "encoding/hex": ["encoding"], "encoding/binary": ["encoding"],
    "hash/crc32": ["hash", "go_api"], "crypto/sha256": ["hash", "go_api"],
    "crypto/rand": ["go_api"], "crypto/tls": [],
    "net": ["network", "net", "go_api"], "net/http": ["network", "net"],
    "net/url": [], "net/textproto": [], "path": ["path"], "path/filepath": ["path"],
    "regexp": [], "reflect": ["reflect"], "runtime": [], "runtime/debug": ["debug"],
    "container/list": ["container"], "container/heap": ["container"],
    "container/ring": ["container"], "compress/gzip": ["compress"],
    "compress/flate": ["compress"], "database/sql": ["storage"],
    "io/fs": ["os"], "os/exec": ["os"], "os/signal": ["go_api"], "os/user": [],
    "text/template": [], "unicode": [], "unicode/utf8": ["tools"], "mime/multipart": [],
}

# Top 20 核心包（按 Go 生态常用度人工排序；用于加权口径）。
TOP20 = [
    "fmt", "os", "io", "strings", "strconv", "bytes", "bufio", "sort", "time", "sync",
    "context", "errors", "encoding/json", "net/http", "net", "path/filepath", "reflect",
    "math", "math/rand", "log",
]

NOISE = {
    "if", "for", "while", "switch", "return", "sizeof", "alignof", "decltype", "static_assert",
    "assert", "catch", "throw", "defined", "do", "else", "case", "new", "delete", "operator",
    "noexcept", "constexpr", "typename", "template", "using", "typedef", "namespace", "class",
    "struct", "enum", "union", "extern", "static", "inline", "virtual", "explicit", "friend",
    "const", "volatile", "unsigned", "signed", "void", "bool", "int", "char", "float", "double",
    "auto", "long", "short", "wchar_t", "char8_t", "char16_t", "char32_t", "size_t",
    "std", "go2cpp", "return", "co_return", "co_await", "co_yield", "requires",
}

FUNC_LINE = re.compile(r"\b([A-Za-z_]\w*)\s*\(")
TYPE_LINE = re.compile(r"\b(?:class|struct|enum\s+class|enum|using)\s+([A-Za-z_]\w*)\b")
CONST_LINE = re.compile(r"\b([A-Za-z_]\w*)\s*(?:=|\{|;|\[)")
QUALIFIER = re.compile(r"^\s*(?:\[\[[^\]]*\]\]\s*)*(?:template\s*<[^;{}]*>\s*)?"
                       r"(?:inline\s+|constexpr\s+|static\s+|virtual\s+|explicit\s+|friend\s+|"
                       r"extern\s+|constexpr\s+)*(?:[\w:]+(?:<[^;{}()]*>)?[\s\*&]+)+\s*$")

GO_PROG = r'''package main

import (
	"encoding/json"
	"go/ast"
	"go/parser"
	"go/token"
	"os"
	"os/exec"
	"path/filepath"
)

type Sym struct {
	Name string `json:"name"`
	Kind string `json:"kind"`
	Recv string `json:"recv,omitempty"`
	File string `json:"file"`
	Line int    `json:"line"`
}

type listPkg struct {
	Dir     string
	GoFiles []string
}

func recvName(e ast.Expr) string {
	switch t := e.(type) {
	case *ast.StarExpr:
		return recvName(t.X)
	case *ast.Ident:
		return t.Name
	case *ast.IndexExpr:
		return recvName(t.X)
	case *ast.IndexListExpr:
		return recvName(t.X)
	}
	return ""
}

func main() {
	out := map[string][]Sym{}
	for _, pkg := range os.Args[1:] {
		out[pkg] = []Sym{}
		cmd := exec.Command("go", "list", "-json", "-e", pkg)
		b, err := cmd.Output()
		if err != nil {
			continue
		}
		var lp listPkg
		if err := json.Unmarshal(b, &lp); err != nil {
			continue
		}
		fset := token.NewFileSet()
		seen := map[string]bool{}
		for _, name := range lp.GoFiles {
			path := filepath.Join(lp.Dir, name)
			f, err := parser.ParseFile(fset, path, nil, parser.SkipObjectResolution)
			if err != nil {
				continue
			}
			add := func(s Sym) {
				key := s.Kind + "|" + s.Recv + "|" + s.Name
				if seen[key] {
					return
				}
				seen[key] = true
				out[pkg] = append(out[pkg], s)
			}
			for _, d := range f.Decls {
				switch d := d.(type) {
				case *ast.FuncDecl:
					if !ast.IsExported(d.Name.Name) {
						continue
					}
					s := Sym{Name: d.Name.Name, Kind: "func", File: name, Line: fset.Position(d.Pos()).Line}
					if d.Recv != nil && len(d.Recv.List) > 0 {
						s.Kind = "method"
						s.Recv = recvName(d.Recv.List[0].Type)
						if !ast.IsExported(s.Recv) {
							continue
						}
					}
					add(s)
				case *ast.GenDecl:
					for _, spec := range d.Specs {
						switch sp := spec.(type) {
						case *ast.TypeSpec:
							if ast.IsExported(sp.Name.Name) {
								add(Sym{Name: sp.Name.Name, Kind: "type", File: name, Line: fset.Position(sp.Pos()).Line})
							}
						case *ast.ValueSpec:
							kind := "var"
							if d.Tok == token.CONST {
								kind = "const"
							}
							for _, n := range sp.Names {
								if ast.IsExported(n.Name) {
									add(Sym{Name: n.Name, Kind: kind, File: name, Line: fset.Position(n.Pos()).Line})
								}
							}
						}
					}
				}
			}
		}
	}
	enc := json.NewEncoder(os.Stdout)
	enc.Encode(out)
}
'''


class Decl:
    __slots__ = ("name", "kind", "file", "line", "raw", "owner")

    def __init__(self, name: str, kind: str, file: str, line: int, raw: str, owner: str = ""):
        self.name, self.kind, self.file, self.line, self.raw, self.owner = (
            name, kind, file, line, raw, owner)

    def as_dict(self) -> dict:
        return {"name": self.name, "kind": self.kind, "file": self.file,
                "line": self.line, "owner": self.owner, "raw": self.raw.strip()[:160]}


def go_available() -> bool:
    try:
        return subprocess.run(["go", "version"], capture_output=True, text=True,
                              timeout=30).returncode == 0
    except (OSError, subprocess.SubprocessError):
        return False


def collect_go_symbols() -> dict:
    """用内嵌 Go 程序（go/parser）导出真实 Go 符号。"""
    with tempfile.TemporaryDirectory(prefix="go_api_cov_") as td:
        prog = Path(td) / "go_syms.go"
        prog.write_text(GO_PROG, encoding="utf-8")
        env = dict(__import__("os").environ)
        env.setdefault("GOCACHE", str(Path(td) / "gocache"))
        r = subprocess.run(["go", "run", str(prog)] + GO_PKGS, capture_output=True,
                           text=True, encoding="utf-8", errors="replace", env=env)
        if r.returncode != 0:
            raise RuntimeError("go run 失败: " + r.stderr[-2000:])
        return json.loads(r.stdout)


def expand(paths: list[str]) -> list[Path]:
    out = []
    for pat in paths:
        out.extend(sorted(HDR.glob(pat)))
    seen, uniq = set(), []
    for p in out:
        if p not in seen:
            seen.add(p)
            uniq.append(p)
    return uniq


def strip_comment(line: str) -> str:
    s = line.strip()
    if s.startswith(("//", "/*", "*", "*/")):
        return ""
    for marker in ("//", "/*"):
        idx = line.find(marker)
        if idx >= 0:
            line = line[:idx]
            break
    return line


CLOSE_RE = re.compile(r"^\s*\}\s*[;)]?")
TYPE_KW = re.compile(r"\b(class|struct|enum\s+class|enum)\s+([A-Za-z_]\w*)")
USING_RE = re.compile(r"\busing\s+([A-Za-z_]\w*)\s*=")
CTRL_RE = re.compile(r"\b(if|for|while|switch|return|catch|assert|sizeof|static_assert|"
                     r"else|case|do)\b")


def scan_header(path: Path) -> list[Decl]:
    """按行提取项目公开声明（启发式；只用于同名匹配，不追求完整 AST）。

    规则（与文档 §1 一致）：
      - type  : class/struct/enum [class] Name 与 using Name = ；
      - func  : 行内第一个 `(` 之前的末位标识符，且前缀不是控制流/赋值；
      - const : 含 const/constexpr 且无 `(`，取 `Name =|{|;` 形式的标识符。
    类的 public/private 未区分（命中行可作为审计抽查依据）。
    """
    decls, owner = [], ""
    rel = str(path.relative_to(ROOT))
    for lineno, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
        code = strip_comment(line)
        if not code.strip() or code.lstrip().startswith("#"):
            continue
        s = code.strip()
        if CLOSE_RE.match(s):
            owner = ""
        tm = TYPE_KW.search(code)
        if tm:
            name = tm.group(2)
            if name not in NOISE:
                decls.append(Decl(name, "type", rel, lineno, line, owner))
                owner = name
            continue
        um = USING_RE.search(code)
        if um:
            decls.append(Decl(um.group(1), "type", rel, lineno, line, owner))
        idx = code.find("(")
        if idx <= 0:
            if re.search(r"\b(?:constexpr|const)\b", code):
                for cm in re.finditer(r"([A-Za-z_]\w*)\s*(?:=|\{|;)", code):
                    name = cm.group(1)
                    if name not in NOISE:
                        decls.append(Decl(name, "const", rel, lineno, line, owner))
            continue
        before = code[:idx]
        nm = re.search(r"([A-Za-z_]\w*)\s*$", before)
        if not nm:
            continue
        name = nm.group(1)
        if name in NOISE:
            continue
        prefix = before[:nm.start(1)]
        if CTRL_RE.search(prefix) or "=" in prefix:
            continue
        decls.append(Decl(name, "method", rel, lineno, line, owner))
    return decls


def build_project_index() -> tuple[dict, dict]:
    """返回 (按包分组的声明索引, 包→文件列表)。"""
    by_pkg, files_by_pkg = OrderedDict(), {}
    for pkg in GO_PKGS:
        decls, files = [], expand(PKG_MAP.get(pkg, []))
        for f in files:
            decls.extend(scan_header(f))
        by_pkg[pkg] = decls
        files_by_pkg[pkg] = [str(p.relative_to(ROOT)) for p in files]
    return by_pkg, files_by_pkg


TEST_SUFFIX = {".cpp", ".hpp", ".h", ".cc", ".cxx"}
TEST_INDEX = {}  # tests/ 一级目录 -> [(relpath, [lines])]


def load_tests() -> None:
    for p in sorted(TESTS.rglob("*")):
        if p.suffix in TEST_SUFFIX and p.is_file():
            rel = p.relative_to(ROOT)
            parts = p.relative_to(TESTS).parts
            top = parts[0] if len(parts) > 1 else "(root)"
            try:
                lines = p.read_text(encoding="utf-8", errors="replace").splitlines()
                TEST_INDEX.setdefault(top, []).append((str(rel), lines, "\n".join(lines)))
            except OSError:
                continue


def find_test(name: str, pkg: str, kind: str = "", recv: str = ""):
    """在包限定测试目录里找符号引用。

    func/method 要求 `Name(`（排除纯注释/字符串式的名字出现）；method 还要求
    接收者类型名出现在同一测试文件。type/const/var 取名字边界匹配。
    """
    pat = re.compile((r"\b" + re.escape(name) + r"\s*\(") if kind in ("func", "method")
                     else (r"\b" + re.escape(name) + r"\b"))
    for d in TEST_MAP.get(pkg, []):
        for rel, lines, text in TEST_INDEX.get(d, []):
            if kind == "method" and recv and recv not in text:
                continue
            for i, line in enumerate(lines, 1):
                if pat.search(line):
                    return rel, i
    return None, 0


def match_pkg(pkg: str, go_syms: list, proj: list[Decl]) -> dict:
    by_type = {}
    by_func = {}
    by_any = {}
    for d in proj:
        by_any.setdefault(d.name, d)
        if d.kind == "type":
            by_type.setdefault(d.name, d)
        elif d.kind in ("func", "method"):
            by_func.setdefault(d.name, d)

    results, matched = [], 0
    for s in go_syms:
        p = None
        if s["kind"] == "type":
            p = by_type.get(s["name"]) or by_any.get(s["name"])
        elif s["kind"] in ("func", "method"):
            p = by_func.get(s["name"])
            if p is not None and s["kind"] == "method" and s.get("recv"):
                # 接收者类型必须在项目符号中出现过，否则视为「类型缺失 → 方法缺失」
                if not any(d.name == s["recv"] and d.kind == "type" for d in proj):
                    p = None
        else:  # const / var
            p = by_any.get(s["name"])
        item = {"name": s["name"], "kind": s["kind"], "recv": s.get("recv", ""),
                "go_file": s["file"], "go_line": s["line"],
                "proj_file": "", "proj_line": 0, "matched": False,
                "test_file": "", "test_line": 0}
        if p is not None:
            item.update(matched=True, proj_file=p.file, proj_line=p.line)
            matched += 1
        results.append(item)
    return {"pkg": pkg, "symbols": results, "total": len(go_syms), "matched": matched}


def core_count(symbols: list) -> tuple[int, int]:
    core = [s for s in symbols if s["kind"] in ("func", "type", "method")]
    return len(core), sum(1 for s in core if s["matched"])


def pct(a: int, b: int) -> float:
    return (100.0 * a / b) if b else 0.0


def render_json(data: dict) -> str:
    return json.dumps(data, ensure_ascii=False, indent=1)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--json", metavar="PATH", help="把明细写到 JSON 文件")
    ap.add_argument("--markdown", action="store_true", help="输出矩阵 markdown 表")
    args = ap.parse_args()

    if not go_available():
        print("错误：本机没有可用的 Go 工具链（go version 失败）。", file=sys.stderr)
        return 2
    go_ver = subprocess.run(["go", "version"], capture_output=True, text=True).stdout.strip()
    go_syms = collect_go_symbols()

    by_pkg, files_by_pkg = build_project_index()
    load_tests()

    rows, total_syms, total_matched = [], 0, 0
    for pkg in GO_PKGS:
        r = match_pkg(pkg, go_syms.get(pkg, []), by_pkg[pkg])
        for s in r["symbols"]:
            if s["matched"]:
                tf, tl = find_test(s["name"], pkg, s["kind"], s.get("recv", ""))
                s["test_file"], s["test_line"] = tf, tl
        core_total, core_matched = core_count(r["symbols"])
        tested = sum(1 for s in r["symbols"] if s["matched"] and s["test_file"])
        r.update(core_total=core_total, core_matched=core_matched, tested=tested,
                 files=files_by_pkg[pkg])
        rows.append(r)
        total_syms += r["total"]
        total_matched += r["matched"]

    core_total = sum(r["core_total"] for r in rows)
    core_matched = sum(r["core_matched"] for r in rows)
    tested = sum(r["tested"] for r in rows)
    pkgs_with_impl = sum(1 for r in rows if r["total"] and r["matched"])
    top_rows = [r for r in rows if r["pkg"] in TOP20]
    top_total = sum(r["total"] for r in top_rows)
    top_matched = sum(r["matched"] for r in top_rows)
    top_core_total = sum(r["core_total"] for r in top_rows)
    top_core_matched = sum(r["core_matched"] for r in top_rows)

    summary = {
        "go_version": go_ver,
        "head": subprocess.run(["git", "log", "-1", "--format=%H"], cwd=ROOT,
                               capture_output=True, text=True).stdout.strip(),
        "branch": subprocess.run(["git", "branch", "--show-current"], cwd=ROOT,
                                 capture_output=True, text=True).stdout.strip(),
        "go_pkgs": len(GO_PKGS),
        "total_symbols": total_syms,
        "matched_symbols": total_matched,
        "api_coverage": round(pct(total_matched, total_syms), 2),
        "core_symbols": core_total,
        "core_matched": core_matched,
        "core_coverage": round(pct(core_matched, core_total), 2),
        "tested_symbols": tested,
        "test_coverage": round(pct(tested, total_matched), 2),
        "pkgs_total": len(GO_PKGS),
        "pkgs_with_symbol": pkgs_with_impl,
        "pkg_coverage": round(pct(pkgs_with_impl, len(GO_PKGS)), 2),
        "top20_symbols": top_total,
        "top20_matched": top_matched,
        "top20_coverage": round(pct(top_matched, top_total), 2),
        "top20_core_symbols": top_core_total,
        "top20_core_matched": top_core_matched,
        "top20_core_coverage": round(pct(top_core_matched, top_core_total), 2),
        "rows": rows,
    }
    data = {"summary": {k: v for k, v in summary.items() if k != "rows"}, "rows": rows}

    if args.json:
        Path(args.json).write_text(render_json(data), encoding="utf-8")
        print(f"[json] {args.json}", file=sys.stderr)

    if args.markdown:
        print("| Go 包 | Go 符号 | 命中 | 覆盖率 | 核心符号命中 | 测试命中 |")
        print("|---|---:|---:|---:|---:|---:|")
        for r in rows:
            print(f"| `{r['pkg']}` | {r['total']} | {r['matched']} | "
                  f"{pct(r['matched'], r['total']):.1f}% | "
                  f"{r['core_matched']}/{r['core_total']} | {r['tested']} |")
        return 0

    s = summary
    print(f"Go 版本: {s['go_version']}")
    print(f"HEAD: {s['head']}  分支: {s['branch']}")
    print(f"包数: {s['go_pkgs']}  符号总数: {s['total_symbols']}  命中: {s['matched_symbols']}  "
          f"API 覆盖率: {s['api_coverage']}%")
    print(f"核心符号(去 const/var): {s['core_symbols']}  命中: {s['core_matched']}  "
          f"覆盖率: {s['core_coverage']}%")
    print(f"测试命中: {s['tested_symbols']} / {s['matched_symbols']} = {s['test_coverage']}%")
    print(f"有实现的包: {s['pkgs_with_symbol']} / {s['pkgs_total']} = {s['pkg_coverage']}%")
    print(f"Top20 加权: {s['top20_matched']}/{s['top20_symbols']} = {s['top20_coverage']}%")
    print(f"Top20 核心加权: {s['top20_core_matched']}/{s['top20_core_symbols']} = "
          f"{s['top20_core_coverage']}%")
    print()
    print(f"{'包':22s} {'Go':>4s} {'命中':>4s} {'覆盖':>6s} {'核心':>9s} {'测试':>4s}")
    for r in sorted(rows, key=lambda x: -pct(x["matched"], x["total"])):
        print(f"{r['pkg']:22s} {r['total']:4d} {r['matched']:4d} "
              f"{pct(r['matched'], r['total']):5.1f}% {r['core_matched']:4d}/{r['core_total']:<4d} "
              f"{r['tested']:4d}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
