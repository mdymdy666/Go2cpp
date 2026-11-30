package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"go/ast"
	"go/parser"
	"go/token"
	"go/types"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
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

// LoadProject 执行 go list -> parser -> go/types，并在早期拒绝范围外输入
// （多包、cgo、任何 import）。所有拒绝都带 file:line。
func LoadProject(srcDir string) (*Project, error) {
	absSrc, err := filepath.Abs(srcDir)
	if err != nil {
		return nil, fmt.Errorf("解析源目录失败: %w", err)
	}
	st, err := os.Stat(absSrc)
	if err != nil {
		return nil, fmt.Errorf("源目录不可用: %w", err)
	}
	if !st.IsDir() {
		return nil, fmt.Errorf("源路径不是目录: %s", absSrc)
	}

	pkgs, err := runGoList(absSrc)
	if err != nil {
		return nil, err
	}

	// 只保留位于源目录下、非标准库的包。`-deps` 会把标准库也列出来。
	var projectPkgs []listPackage
	for _, p := range pkgs {
		if p.Standard || !isWithin(absSrc, p.Dir) {
			continue
		}
		if p.Error != nil {
			return nil, fmt.Errorf("go list 报告包 %s 错误: %s", p.ImportPath, p.Error.Err)
		}
		projectPkgs = append(projectPkgs, p)
	}
	if len(projectPkgs) == 0 {
		return nil, fmt.Errorf("%s 下没有找到 Go 包（需要 go.mod 与 .go 文件）", absSrc)
	}
	if len(projectPkgs) > 1 {
		first := projectPkgs[0]
		at := relPos(absSrc, filepath.Join(first.Dir, first.GoFiles[0]))
		return nil, unsupported(at, "多包工程（P1 只支持单包，发现 %d 个项目包）", len(projectPkgs))
	}
	pkg := projectPkgs[0]

	if len(pkg.CgoFiles) > 0 {
		at := relPos(absSrc, filepath.Join(pkg.Dir, pkg.CgoFiles[0]))
		return nil, unsupported(at, "cgo（%s 使用了 CgoFiles）", pkg.ImportPath)
	}
	if len(pkg.SFiles) > 0 {
		at := relPos(absSrc, filepath.Join(pkg.Dir, pkg.SFiles[0]))
		return nil, unsupported(at, "汇编文件（%s 含 %d 个 .s，平台相关机器码，无法静态转译）", pkg.ImportPath, len(pkg.SFiles))
	}
	if len(pkg.GoFiles) == 0 {
		return nil, fmt.Errorf("包 %s 没有可编译的 .go 文件", pkg.ImportPath)
	}

	fset := token.NewFileSet()
	var files []*ast.File
	for _, name := range pkg.GoFiles {
		path := filepath.Join(pkg.Dir, name)
		f, err := parser.ParseFile(fset, path, nil, parser.ParseComments|parser.SkipObjectResolution)
		if err != nil {
			return nil, fmt.Errorf("解析 %s 失败: %w", path, err)
		}
		files = append(files, f)
	}

	// 先扫描 import：P1 没有任何标准库映射，任何 import 都明确拒绝。
	// 这样负向用例（reflect / cgo / unsafe）在读源码阶段就能给出 file:line。
	for _, f := range files {
		for _, spec := range f.Imports {
			path, uerr := strconv.Unquote(spec.Path.Value)
			if uerr != nil {
				path = spec.Path.Value
			}
			at := posOf(fset, absSrc, spec.Path.Pos())
			switch path {
			case "C":
				return nil, unsupported(at, "cgo（import \"C\"）")
			case "reflect":
				return nil, unsupported(at, "reflect 反射（无法静态转译）")
			case "unsafe":
				return nil, unsupported(at, "unsafe 指针/内存操作（无法静态转译）")
			default:
				return nil, unsupported(at, "import %q（P1 只支持无 import 的单包）", path)
			}
		}
	}

	info := &types.Info{
		Types:      make(map[ast.Expr]types.TypeAndValue),
		Defs:       make(map[*ast.Ident]types.Object),
		Uses:       make(map[*ast.Ident]types.Object),
		Selections: make(map[*ast.SelectorExpr]*types.Selection),
		Scopes:     make(map[ast.Node]*types.Scope),
	}
	var typeErrs []error
	conf := types.Config{
		Importer: nil, // 无 import 输入不需要 importer；有 import 已在上面拒绝。
		Sizes:    types.SizesFor("gc", runtime.GOARCH),
		Error:    func(err error) { typeErrs = append(typeErrs, err) },
	}
	if _, err := conf.Check(pkg.ImportPath, fset, files, info); err != nil {
		return nil, typeCheckError(err, typeErrs)
	}
	if len(typeErrs) > 0 {
		return nil, typeCheckError(typeErrs[0], typeErrs)
	}

	name := pkg.Name
	if name == "" && len(files) > 0 {
		name = files[0].Name.Name
	}
	return &Project{
		SrcDir:     absSrc,
		ImportPath: pkg.ImportPath,
		Name:       name,
		Fset:       fset,
		Files:      files,
		Info:       info,
	}, nil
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

func runGoList(dir string) ([]listPackage, error) {
	cmd := exec.Command(goBinary(), "list", "-json", "-deps", "./...")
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
		return nil, fmt.Errorf("go list -json -deps ./... 失败（目录 %s）: %s", dir, msg)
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
