package main

// 多包加载：`go list -json -deps [-e]` -> 项目包过滤 -> cgo/asm 拒绝 ->
// go.mod/go.work 解析 -> 包图拓扑排序 + internal/环检测 -> AST 解析 -> 按拓扑序 go/types 检查。
//
// 关键约束（Phase A 实测结论）：
//   - 文件清单只信 go list 的 GoFiles（构建标签已由 go list 处理）；
//   - CGO_ENABLED=1 必须显式设置，否则 cgo 文件从 CgoFiles 消失；
//   - import 只允许项目内包（标准库/第三方待 Phase D 的映射表）；
//   - 类型检查按拓扑序，importer 命中已检查的项目包，保证跨包调用有类型信息。
//
// workspace（go.work）模式：根目录没有 go.mod，`go list ./...` 会报
// "directory prefix . does not contain modules listed in go.work"，因此按 use 目录
// 逐个拼 `./<dir>/...` 模式；每个包的 module 归属取 go list 的 Module.Path，
// 命名空间与 CMake target 都按「包自己的 module」计算。

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"go/ast"
	"go/importer"
	"go/parser"
	"go/token"
	"go/types"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"sort"
	"strconv"
	"strings"
)

// listPackage 是 `go list -json` 的子集；只取转译器真正需要的字段。
type listPackage struct {
	Dir        string
	ImportPath string
	Name       string
	GoFiles    []string
	CgoFiles   []string
	SFiles     []string
	Imports    []string
	Standard   bool
	DepOnly    bool
	ImportMap  map[string]string
	Module     *struct {
		Path string
	}
	Error *struct {
		Err string
	}
}

// Project 是加载后的单包输入：已解析的 AST + 完整 types.Info。
type Project struct {
	SrcDir     string
	ImportPath string
	Name       string
	Fset       *token.FileSet
	Files      []*ast.File
	Info       *types.Info
}

// ProjectSet 是一次加载得到的全部项目包（多包 MVP 的输入）。
type ProjectSet struct {
	SrcDir     string
	Module     string              // 单 module 的 go.mod 路径；workspace 模式下为空
	WorkFile   string              // 非空表示 go.work workspace 模式
	Modules    map[string]string   // importPath -> 所属 module 路径（每包独立）
	Order      []string            // 拓扑序：依赖在前
	Pkgs       map[string]*Project // importPath -> 单包
	Deps       map[string][]string // importPath -> 项目内依赖
	Files      map[string]string   // importPath -> 输出文件基名（包名）
	StdImports map[string][]string // importPath -> 引用的标准库包（sync/context/time）
}

// LoadProjectSet 加载 srcDir 下的全部项目包。任何范围外输入在落盘前拒绝。
func LoadProjectSet(srcDir string) (*ProjectSet, error) {
	absSrc, err := filepath.Abs(srcDir)
	if err != nil {
		return nil, fmt.Errorf("解析源目录失败: %w", err)
	}
	// worktree 常通过符号链接访问（如 /tmp/wt-org -> 真实目录）；go list 返回真实路径，
	// 不解析符号链接会让下面的 isWithin 过滤掉全部包。
	if resolved, rerr := filepath.EvalSymlinks(absSrc); rerr == nil {
		absSrc = resolved
	}
	st, err := os.Stat(absSrc)
	if err != nil {
		return nil, fmt.Errorf("源目录不可用: %w", err)
	}
	if !st.IsDir() {
		return nil, fmt.Errorf("源路径不是目录: %s", absSrc)
	}

	// workspace 模式：go.work 存在时按 use 目录生成多个包模式；否则单 module 用 ./...
	var work *GoWork
	var patterns []string
	if _, statErr := os.Stat(filepath.Join(absSrc, "go.work")); statErr == nil {
		work, err = ParseGoWork(absSrc)
		if err != nil {
			return nil, err
		}
		patterns, err = work.PackagePatterns()
		if err != nil {
			return nil, err
		}
	} else {
		patterns = []string{"./..."}
	}

	pkgs, err := runGoList(absSrc, patterns)
	if err != nil {
		return nil, err
	}

	byPath := make(map[string]listPackage, len(pkgs))
	var projectPkgs []listPackage
	for _, p := range pkgs {
		if p.Standard || !isWithin(absSrc, p.Dir) || p.ImportPath == "" {
			continue
		}
		byPath[p.ImportPath] = p
		projectPkgs = append(projectPkgs, p)
	}
	if len(projectPkgs) == 0 {
		return nil, fmt.Errorf("%s 下没有找到 Go 包（需要 go.mod/go.work 与 .go 文件）", absSrc)
	}

	// cgo / 汇编：读完 go list 立即拒绝，带 file:line。
	for _, p := range projectPkgs {
		if len(p.CgoFiles) > 0 {
			at := relPos(absSrc, filepath.Join(p.Dir, p.CgoFiles[0]))
			return nil, unsupported(at, "cgo（%s 使用了 CgoFiles）", p.ImportPath)
		}
		if len(p.SFiles) > 0 {
			at := relPos(absSrc, filepath.Join(p.Dir, p.SFiles[0]))
			return nil, unsupported(at, "汇编文件（%s 含 %d 个 .s，平台相关机器码，无法静态转译）", p.ImportPath, len(p.SFiles))
		}
	}

	// go.mod 仍要解析（单 module 的命名空间/校验依赖它）；workspace 模式没有根 go.mod。
	mf := &ModFile{}
	if work == nil {
		mf, err = ParseModFile(absSrc)
		if err != nil {
			return nil, err
		}
	} else {
		mf.File = work.File
	}

	// 包图与图级检查必须在拒绝 go list 包错误之前：
	// go list -e 会把「循环 import」「use of internal package」记在包 Error 里，
	// 但 Imports 仍然完整，正好让转译器给出带环路径 / file:line 的诊断。
	graph := NewPkgGraph(absSrc, pkgs)
	if verr := graph.CheckInternalRules(); verr != nil {
		var iv *InternalViolation
		if errors.As(verr, &iv) {
			if at, ok := findImportPos(absSrc, byPath[iv.Importer], iv.Imported); ok {
				return nil, fmt.Errorf("%s: %w", at.String(), verr)
			}
		}
		return nil, verr
	}
	order, err := graph.TopoOrder()
	if err != nil {
		return nil, err
	}
	if len(order) != len(projectPkgs) {
		return nil, fmt.Errorf("包图节点数 %d 与 go list 项目包数 %d 不一致", len(order), len(projectPkgs))
	}

	// -e 容忍的包错误：internal 类已由图检查覆盖，其余（缺依赖/语法/约束）照旧拒绝。
	for _, p := range projectPkgs {
		if p.Error == nil {
			continue
		}
		if isInternalImportError(p.Error.Err) {
			continue
		}
		return nil, fmt.Errorf("go list 报告包 %s 错误: %s", p.ImportPath, p.Error.Err)
	}
	for _, p := range projectPkgs {
		if len(p.GoFiles) == 0 {
			return nil, fmt.Errorf("包 %s 没有可编译的 .go 文件", p.ImportPath)
		}
	}

	// 输出基名 = 包名；同名包会让生成文件互相覆盖，直接拒绝。
	files := make(map[string]string, len(order))
	seenBase := make(map[string]string, len(order))
	for _, path := range order {
		name := byPath[path].Name
		if prev, ok := seenBase[name]; ok {
			return nil, fmt.Errorf("包 %s 与 %s 的包名都是 %q，生成文件会冲突（Phase B 限制）", prev, path, name)
		}
		seenBase[name] = path
		files[path] = name
	}

	// 每包的 module 归属：workspace 下不同包可能属于不同 module。
	modules := make(map[string]string, len(order))
	for _, path := range order {
		mod := mf.Module
		if p := byPath[path]; p.Module != nil && p.Module.Path != "" {
			mod = p.Module.Path
		}
		if mod == "" {
			return nil, fmt.Errorf("包 %s 缺少 module 信息（workspace 模式要求每个包都属于一个 module）", path)
		}
		modules[path] = mod
	}

	fset := token.NewFileSet()
	filesByPath := make(map[string][]*ast.File, len(order))
	for _, path := range order {
		p := byPath[path]
		for _, name := range p.GoFiles {
			full := filepath.Join(p.Dir, name)
			f, perr := parser.ParseFile(fset, full, nil, parser.ParseComments|parser.SkipObjectResolution)
			if perr != nil {
				return nil, fmt.Errorf("解析 %s 失败: %w", full, perr)
			}
			filesByPath[path] = append(filesByPath[path], f)
		}
	}

	// import 映射（vendor/replace）：同一个原始路径不允许冲突映射。
	aliases := make(map[string]string)
	for _, path := range order {
		for from, to := range byPath[path].ImportMap {
			if prev, ok := aliases[from]; ok && prev != to {
				return nil, fmt.Errorf("import 映射冲突：%s -> %s / %s", from, prev, to)
			}
			aliases[from] = to
		}
	}

	// import 检查：项目内包与 sync/context/time 允许；C/reflect/unsafe 与其他标准库仍拒绝。
	stdImports := make(map[string][]string, len(order))
	for _, path := range order {
		for _, f := range filesByPath[path] {
			for _, spec := range f.Imports {
				imp, uerr := strconv.Unquote(spec.Path.Value)
				if uerr != nil || imp == "" {
					imp = spec.Path.Value
				}
				at := posOf(fset, absSrc, spec.Path.Pos())
				switch imp {
				case "C":
					return nil, unsupported(at, "cgo（import \"C\"）")
				case "reflect":
					return nil, unsupported(at, "reflect 反射（无法静态转译）")
				case "unsafe":
					return nil, unsupported(at, "unsafe 指针/内存操作（无法静态转译）")
				}
				real := imp
				if mapped, ok := aliases[imp]; ok {
					real = mapped
				}
				if allowedStdlib[real] {
					stdImports[path] = append(stdImports[path], real)
					continue
				}
				if byPath[real].ImportPath == "" {
					return nil, unsupported(at, "import %q（Phase C 只放行 sync/context/time，其余待 Phase D）", imp)
				}
			}
		}
	}

	// 类型检查：拓扑序（依赖在前），把每个 *types.Package 喂给后续包。
	imp := &setImporter{pkgs: make(map[string]*types.Package), aliases: aliases, std: importer.Default()}
	set := &ProjectSet{
		SrcDir:     absSrc,
		Module:     mf.Module,
		Modules:    modules,
		Pkgs:       make(map[string]*Project, len(order)),
		Deps:       graph.Edges,
		Files:      files,
		StdImports: stdImports,
	}
	if work != nil {
		set.WorkFile = work.File
	}
	for _, path := range order {
		info := &types.Info{
			Types:      make(map[ast.Expr]types.TypeAndValue),
			Defs:       make(map[*ast.Ident]types.Object),
			Uses:       make(map[*ast.Ident]types.Object),
			Selections: make(map[*ast.SelectorExpr]*types.Selection),
			Scopes:     make(map[ast.Node]*types.Scope),
		}
		var typeErrs []error
		conf := types.Config{
			Importer: imp,
			Sizes:    types.SizesFor("gc", runtime.GOARCH),
			Error:    func(err error) { typeErrs = append(typeErrs, err) },
		}
		tpkg, cerr := conf.Check(path, fset, filesByPath[path], info)
		if cerr != nil {
			return nil, typeCheckError(cerr, typeErrs)
		}
		if len(typeErrs) > 0 {
			return nil, typeCheckError(typeErrs[0], typeErrs)
		}
		imp.pkgs[path] = tpkg
		set.Pkgs[path] = &Project{
			SrcDir:     absSrc,
			ImportPath: path,
			Name:       byPath[path].Name,
			Fset:       fset,
			Files:      filesByPath[path],
			Info:       info,
		}
	}
	set.Order = order
	// 去重并排序，保证生成的头文件 include 顺序稳定。
	for path, list := range set.StdImports {
		seen := make(map[string]bool, len(list))
		uniq := make([]string, 0, len(list))
		for _, p := range list {
			if !seen[p] {
				seen[p] = true
				uniq = append(uniq, p)
			}
		}
		sort.Strings(uniq)
		set.StdImports[path] = uniq
	}
	return set, nil
}

// isInternalImportError 判断 go list 的包错误是否由 internal 可见性引起。
func isInternalImportError(msg string) bool {
	return strings.Contains(msg, "use of internal package")
}

// findImportPos 在 importer 的源文件里定位 import imported 的那一行（只解析 import 段）。
func findImportPos(absSrc string, p listPackage, imported string) (Pos, bool) {
	fset := token.NewFileSet()
	for _, name := range p.GoFiles {
		f, err := parser.ParseFile(fset, filepath.Join(p.Dir, name), nil, parser.ImportsOnly)
		if err != nil {
			continue
		}
		for _, spec := range f.Imports {
			imp, uerr := strconv.Unquote(spec.Path.Value)
			if uerr != nil {
				imp = spec.Path.Value
			}
			if imp == imported {
				return posOf(fset, absSrc, spec.Path.Pos()), true
			}
		}
	}
	return Pos{}, false
}

// setImporter 让 go/types 在拓扑序中解析项目内包。
type setImporter struct {
	pkgs    map[string]*types.Package
	aliases map[string]string
	std     types.Importer // 标准库（sync/context/time）的 gc importer
}

func (i *setImporter) Import(path string) (*types.Package, error) {
	if real, ok := i.aliases[path]; ok {
		path = real
	}
	if p, ok := i.pkgs[path]; ok {
		return p, nil
	}
	if allowedStdlib[path] {
		return i.std.Import(path)
	}
	return nil, fmt.Errorf("依赖包 %s 尚未类型检查（拓扑序或 import 检查有误）", path)
}

func typeCheckError(first error, all []error) error {
	if len(all) <= 1 {
		return fmt.Errorf("类型检查失败: %v", first)
	}
	return fmt.Errorf("类型检查失败（%d 个错误，首个）: %v", len(all), first)
}

// goBinary 先查 PATH，再退回本机 Go 1.27.1 的固定安装位置。
func goBinary() string {
	if p, err := exec.LookPath("go"); err == nil {
		return p
	}
	for _, p := range []string{"/usr/local/go/bin/go", "/usr/lib/go/bin/go"} {
		if st, err := os.Stat(p); err == nil && !st.IsDir() {
			return p
		}
	}
	return "go"
}

// runGoList 对 patterns 跑 `go list -e -json -deps`。
// -e：包级错误（循环 import、internal 违规、缺依赖）不中断枚举，交给图检查与
// 包错误分支给出更准确的诊断；没有错误时输出与不带 -e 完全一致。
func runGoList(dir string, patterns []string) ([]listPackage, error) {
	args := append([]string{"list", "-e", "-json", "-deps"}, patterns...)
	cmd := exec.Command(goBinary(), args...)
	cmd.Dir = dir
	cmd.Env = append(os.Environ(), "CGO_ENABLED=1")
	var stderr bytes.Buffer
	cmd.Stderr = &stderr
	out, err := cmd.Output()
	if err != nil {
		msg := strings.TrimSpace(stderr.String())
		if msg == "" {
			msg = err.Error()
		}
		return nil, fmt.Errorf("go list %s 失败（目录 %s）: %s", strings.Join(patterns, " "), dir, msg)
	}

	dec := json.NewDecoder(bytes.NewReader(out))
	var pkgs []listPackage
	for {
		var p listPackage
		if err := dec.Decode(&p); err != nil {
			if err == io.EOF {
				break
			}
			return nil, fmt.Errorf("解析 go list JSON 失败: %w", err)
		}
		pkgs = append(pkgs, p)
	}
	return pkgs, nil
}

func isWithin(root, path string) bool {
	if path == "" {
		return false
	}
	rel, err := filepath.Rel(root, path)
	if err != nil {
		return false
	}
	return rel == "." || (rel != ".." && !strings.HasPrefix(rel, ".."+string(filepath.Separator)))
}

// relPos 构造相对源目录的 file:line 位置（用于 go list 报出的、尚未解析的文件）。
func relPos(root, path string) Pos {
	if rel, err := filepath.Rel(root, path); err == nil &&
		rel != ".." && !strings.HasPrefix(rel, ".."+string(filepath.Separator)) {
		path = rel
	}
	return Pos{File: filepath.ToSlash(path), Line: 1}
}
