package main

// 项目内包图：从 go list -json -deps 的结果构造 DAG，提供拓扑排序与环检测。
//
// 约定：
//   - 只有「非标准库且位于源目录下」的包进入图（与 loader.go 的过滤一致）；
//   - 边的方向是 pkg -> 依赖；TopoOrder 返回「依赖在前」的顺序；
//   - import 路径先过 ImportMap（vendor/replace 重映射），否则会找不到节点。

import (
	"fmt"
	"sort"
	"strings"
)

// PkgNode 是包图中的一个项目包。
type PkgNode struct {
	ImportPath string
	Name       string
	Dir        string
	GoFiles    []string
	Imports    []string
	Root       bool // DepOnly=false，即被 ./... 匹配到
}

// PkgGraph 是项目内包的 DAG。
type PkgGraph struct {
	Nodes  map[string]*PkgNode
	Order  []string            // go list 输出顺序（用于稳定拓扑序）
	Edges  map[string][]string // pkg -> 项目内依赖（去重、按字典序）
	Module string              // go.mod 的 module 路径（可能为空）
}

// NewPkgGraph 过滤 go list 结果并建图。srcDir 已是绝对路径。
func NewPkgGraph(srcDir string, pkgs []listPackage) *PkgGraph {
	g := &PkgGraph{Nodes: map[string]*PkgNode{}, Edges: map[string][]string{}}
	importMaps := make(map[string]map[string]string, len(pkgs))
	for _, p := range pkgs {
		if p.Standard || !isWithin(srcDir, p.Dir) || p.ImportPath == "" {
			continue
		}
		g.Nodes[p.ImportPath] = &PkgNode{
			ImportPath: p.ImportPath,
			Name:       p.Name,
			Dir:        p.Dir,
			GoFiles:    p.GoFiles,
			Imports:    p.Imports,
			Root:       !p.DepOnly,
		}
		g.Order = append(g.Order, p.ImportPath)
		importMaps[p.ImportPath] = p.ImportMap
	}

	for _, path := range g.Order {
		n := g.Nodes[path]
		seen := map[string]bool{}
		var deps []string
		for _, imp := range n.Imports {
			if mapped, ok := importMaps[path][imp]; ok {
				imp = mapped
			}
			if imp == path || g.Nodes[imp] == nil || seen[imp] {
				continue
			}
			seen[imp] = true
			deps = append(deps, imp)
		}
		sort.Strings(deps)
		g.Edges[path] = deps
	}
	return g
}

// TopoOrder 做 Kahn 拓扑排序，返回依赖在前的包路径序列。
// 有环时返回错误（附环路径）。
func (g *PkgGraph) TopoOrder() ([]string, error) {
	pending := make(map[string]int, len(g.Nodes)) // 尚未处理的依赖数
	reverse := make(map[string][]string, len(g.Nodes))
	for path, deps := range g.Edges {
		pending[path] = len(deps)
		for _, d := range deps {
			reverse[d] = append(reverse[d], path)
		}
	}
	// 反向邻接也排序，保证多次运行结果一致。
	for d := range reverse {
		sort.Strings(reverse[d])
	}

	queue := make([]string, 0, len(g.Nodes))
	for _, path := range g.Order {
		if pending[path] == 0 {
			queue = append(queue, path)
		}
	}
	out := make([]string, 0, len(g.Nodes))
	for len(queue) > 0 {
		path := queue[0]
		queue = queue[1:]
		out = append(out, path)
		for _, dependent := range reverse[path] {
			pending[dependent]--
			if pending[dependent] == 0 {
				queue = append(queue, dependent)
			}
		}
	}
	if len(out) != len(g.Nodes) {
		return nil, g.cycleError()
	}
	return out, nil
}

// cycleError 用三色 DFS 找出一条具体环路径，便于用户定位循环 import。
func (g *PkgGraph) cycleError() error {
	const (
		white = 0
		gray  = 1
		black = 2
	)
	color := make(map[string]int, len(g.Nodes))
	var stack, cycle []string

	var dfs func(path string) bool
	dfs = func(path string) bool {
		color[path] = gray
		stack = append(stack, path)
		for _, dep := range g.Edges[path] {
			switch color[dep] {
			case gray:
				start := 0
				for i, s := range stack {
					if s == dep {
						start = i
						break
					}
				}
				cycle = append(append([]string{}, stack[start:]...), dep)
				return true
			case white:
				if dfs(dep) {
					return true
				}
			}
		}
		stack = stack[:len(stack)-1]
		color[path] = black
		return false
	}

	for _, path := range g.Order {
		if color[path] == white {
			if dfs(path) {
				break
			}
		}
	}
	if len(cycle) == 0 {
		return fmt.Errorf("包图存在循环 import（无法定位具体路径）")
	}
	return fmt.Errorf("包图存在循环 import: %s", strings.Join(cycle, " -> "))
}

// CheckInternalRules 校验 /internal/ 包只被同一 module 内的包引用。
// 注意：go list 本身会拒绝跨 module 的 internal 引用，这里是转译器侧的兜底。
func (g *PkgGraph) CheckInternalRules(modulePath string) error {
	if modulePath == "" {
		return nil
	}
	for path, deps := range g.Edges {
		for _, dep := range deps {
			if !strings.Contains(dep, "/internal/") && !strings.HasPrefix(dep, "internal/") {
				continue
			}
			if path != modulePath && !strings.HasPrefix(path, modulePath+"/") {
				return fmt.Errorf("包 %s 引用了 internal 包 %s：只允许同一 module（%s）内引用", path, dep, modulePath)
			}
			if dep != modulePath && !strings.HasPrefix(dep, modulePath+"/") {
				return fmt.Errorf("包 %s 引用了 internal 包 %s：该包不属于 module %s", path, dep, modulePath)
			}
		}
	}
	return nil
}

// CMakeTargetName 把 Go 包路径转成 CMake 目标名（/ 与 . 换成 _）。
func CMakeTargetName(modulePath, importPath string) string {
	rel := importPath
	if modulePath != "" && strings.HasPrefix(importPath, modulePath) {
		rel = strings.TrimPrefix(importPath, modulePath)
		rel = strings.TrimPrefix(rel, "/")
	}
	if rel == "" {
		rel = "root"
	}
	repl := strings.NewReplacer("/", "_", ".", "_", "-", "_")
	return "go2cpp_pkg_" + repl.Replace(rel)
}

// Namespace 把 module 路径 + 包相对路径映射为 C++ 命名空间（Phase B 的 module→命名空间规则）。
// 例：module example.com/m，包 example.com/m/util -> example::com::m::util。
func Namespace(modulePath, importPath string) string {
	rel := ""
	if modulePath != "" && strings.HasPrefix(importPath, modulePath) {
		rel = strings.TrimPrefix(importPath, modulePath)
	} else {
		rel = importPath
	}
	full := strings.Trim(modulePath, "/")
	if rel != "" {
		full = strings.Trim(full+"/"+strings.Trim(rel, "/"), "/")
	}
	parts := strings.FieldsFunc(full, func(r rune) bool { return r == '/' || r == '.' })
	for i, p := range parts {
		parts[i] = sanitizeIdent(p)
	}
	return strings.Join(parts, "::")
}
