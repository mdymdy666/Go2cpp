package main

import (
	"strings"
	"testing"
)

const testSrcDir = "/src"

func mkPkg(importPath string, imports ...string) listPackage {
	return listPackage{
		ImportPath: importPath,
		Name:       "pkg",
		Dir:        testSrcDir + "/" + strings.TrimPrefix(importPath, "example.com/m/"),
		GoFiles:    []string{"a.go"},
		Imports:    imports,
		DepOnly:    false,
	}
}

func TestTopoOrderChain(t *testing.T) {
	// c 无依赖，b import c，a import b；go list 顺序故意是 a,b,c。
	pkgs := []listPackage{
		mkPkg("example.com/m/a", "example.com/m/b"),
		mkPkg("example.com/m/b", "example.com/m/c"),
		mkPkg("example.com/m/c"),
	}
	g := NewPkgGraph(testSrcDir, pkgs)
	order, err := g.TopoOrder()
	if err != nil {
		t.Fatalf("拓扑排序失败: %v", err)
	}
	want := []string{"example.com/m/c", "example.com/m/b", "example.com/m/a"}
	if strings.Join(order, ",") != strings.Join(want, ",") {
		t.Fatalf("order=%v，期望 %v", order, want)
	}
}

func TestTopoOrderCycle(t *testing.T) {
	pkgs := []listPackage{
		mkPkg("example.com/m/a", "example.com/m/b"),
		mkPkg("example.com/m/b", "example.com/m/a"),
	}
	g := NewPkgGraph(testSrcDir, pkgs)
	_, err := g.TopoOrder()
	if err == nil {
		t.Fatal("期望环错误")
	}
	msg := err.Error()
	if !strings.Contains(msg, "循环 import") || !strings.Contains(msg, "example.com/m/a -> example.com/m/b -> example.com/m/a") {
		t.Fatalf("环错误信息=%q", msg)
	}
}

func TestImportMapResolution(t *testing.T) {
	pkgs := []listPackage{
		mkPkg("example.com/m/a", "old.example/x"),
		mkPkg("example.com/m/x"),
	}
	pkgs[0].ImportMap = map[string]string{"old.example/x": "example.com/m/x"}
	g := NewPkgGraph(testSrcDir, pkgs)
	if got := g.Edges["example.com/m/a"]; len(got) != 1 || got[0] != "example.com/m/x" {
		t.Fatalf("ImportMap 未生效：Edges=%v", got)
	}
}

func TestNewPkgGraphFilters(t *testing.T) {
	std := listPackage{ImportPath: "fmt", Dir: "/usr/local/go/src/fmt", Standard: true}
	dep := listPackage{ImportPath: "example.com/dep", Dir: "/gomodcache/example.com/dep", Standard: false, DepOnly: true}
	outside := listPackage{ImportPath: "example.com/outside", Dir: "/elsewhere/pkg"}
	pkgs := []listPackage{mkPkg("example.com/m/a"), std, dep, outside}
	g := NewPkgGraph(testSrcDir, pkgs)
	if len(g.Nodes) != 1 {
		t.Fatalf("节点数=%d，期望 1：%v", len(g.Nodes), g.Order)
	}
	if g.Nodes["example.com/m/a"].Root != true {
		t.Fatalf("根包标记错误")
	}
}

func TestStableOrder(t *testing.T) {
	pkgs := []listPackage{mkPkg("example.com/m/y"), mkPkg("example.com/m/x")}
	g := NewPkgGraph(testSrcDir, pkgs)
	order, err := g.TopoOrder()
	if err != nil {
		t.Fatalf("拓扑排序失败: %v", err)
	}
	if strings.Join(order, ",") != "example.com/m/y,example.com/m/x" {
		t.Fatalf("稳定顺序=%v", order)
	}
}

func TestCheckInternalRules(t *testing.T) {
	// 有 Dir：/work/other 不在 internal 父目录 /work/example 的目录树内 -> 跨 module 违规。
	bad := &PkgGraph{
		Nodes: map[string]*PkgNode{
			"other.com/a":              {ImportPath: "other.com/a", Dir: "/work/other/a"},
			"example.com/m/internal/x": {ImportPath: "example.com/m/internal/x", Dir: "/work/example/internal/x"},
		},
		Edges: map[string][]string{"other.com/a": {"example.com/m/internal/x"}},
	}
	if err := bad.CheckInternalRules(); err == nil {
		t.Fatal("期望 internal 违规错误")
	}

	// 同 module：引用方在 internal 父目录树内 -> 合法。
	good := &PkgGraph{
		Nodes: map[string]*PkgNode{
			"example.com/m/cmd/app":    {ImportPath: "example.com/m/cmd/app", Dir: "/work/example/cmd/app"},
			"example.com/m/internal/x": {ImportPath: "example.com/m/internal/x", Dir: "/work/example/internal/x"},
		},
		Edges: map[string][]string{"example.com/m/cmd/app": {"example.com/m/internal/x"}},
	}
	if err := good.CheckInternalRules(); err != nil {
		t.Fatalf("合法 internal 引用被拒: %v", err)
	}

	// 嵌套 module 的目录与 import 前缀不一致时，目录规则优先（Go 实际语义）。
	nested := &PkgGraph{
		Nodes: map[string]*PkgNode{
			"example.com/m/plugin":     {ImportPath: "example.com/m/plugin", Dir: "/work/othermod/plugin"},
			"example.com/m/internal/x": {ImportPath: "example.com/m/internal/x", Dir: "/work/example/internal/x"},
		},
		Edges: map[string][]string{"example.com/m/plugin": {"example.com/m/internal/x"}},
	}
	if err := nested.CheckInternalRules(); err == nil {
		t.Fatal("同 import 前缀但不同目录树的 module 应被拒绝")
	}

	// 无 Dir 信息时退回 import 前缀判定。
	fallback := &PkgGraph{
		Nodes: map[string]*PkgNode{
			"other.com/a":              {ImportPath: "other.com/a"},
			"example.com/m/internal/x": {ImportPath: "example.com/m/internal/x"},
		},
		Edges: map[string][]string{"other.com/a": {"example.com/m/internal/x"}},
	}
	if err := fallback.CheckInternalRules(); err == nil {
		t.Fatal("无 Dir 时期望按前缀拒绝跨 module 引用")
	}
}

func TestNamespace(t *testing.T) {
	tests := []struct {
		module, importPath, want string
	}{
		{"example.com/m", "example.com/m/util", "example::com::m::util"},
		{"example.com/m", "example.com/m", "example::com::m"},
		{"example.com/m", "example.com/m/sub/pkg", "example::com::m::sub::pkg"},
	}
	for _, tt := range tests {
		if got := Namespace(tt.module, tt.importPath); got != tt.want {
			t.Errorf("Namespace(%q,%q)=%q，期望 %q", tt.module, tt.importPath, got, tt.want)
		}
	}
}

func TestCMakeTargetName(t *testing.T) {
	tests := []struct {
		module, importPath, want string
	}{
		{"example.com/m", "example.com/m/util", "go2cpp_pkg_util"},
		{"example.com/m", "example.com/m", "go2cpp_pkg_root"},
		{"", "foo/bar", "go2cpp_pkg_foo_bar"},
	}
	for _, tt := range tests {
		if got := CMakeTargetName(tt.module, tt.importPath); got != tt.want {
			t.Errorf("CMakeTargetName(%q,%q)=%q，期望 %q", tt.module, tt.importPath, got, tt.want)
		}
	}
}

func TestCMakeTargetNameMulti(t *testing.T) {
	tests := []struct {
		module, importPath, want string
	}{
		{"example.com/mm/app", "example.com/mm/app", "go2cpp_pkg_app_root"},
		{"example.com/mm/lib", "example.com/mm/lib/util", "go2cpp_pkg_lib_util"},
		{"example.com/mm/lib", "example.com/mm/lib", "go2cpp_pkg_lib_root"},
	}
	for _, tt := range tests {
		if got := CMakeTargetNameMulti(tt.module, tt.importPath); got != tt.want {
			t.Errorf("CMakeTargetNameMulti(%q,%q)=%q，期望 %q", tt.module, tt.importPath, got, tt.want)
		}
	}
}
