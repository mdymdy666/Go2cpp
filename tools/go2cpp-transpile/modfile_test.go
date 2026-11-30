package main

import (
	"strings"
	"testing"
)

func TestParseModFileFull(t *testing.T) {
	text := `// 注释行
module example.com/m

go 1.27.1

require (
	golang.org/x/text v0.23.0
	github.com/pkg/errors v0.9.1 // indirect
)

require github.com/stretchr/testify v1.10.0

replace golang.org/x/text => ./third_party/text

replace (
	github.com/old v1.0.0 => github.com/new v1.2.0
	example.com/local => /tmp/local
)

exclude github.com/bad v1.0.1

toolchain go1.27.1

retract (
	v1.0.0
)

/* 块注释
   多行 */
`
	mf, err := parseModFile("go.mod", text)
	if err != nil {
		t.Fatalf("解析失败: %v", err)
	}
	if mf.Module != "example.com/m" {
		t.Errorf("Module=%q", mf.Module)
	}
	if mf.Go != "1.27.1" {
		t.Errorf("Go=%q", mf.Go)
	}
	if len(mf.Require) != 3 {
		t.Fatalf("Require 数=%d，期望 3：%+v", len(mf.Require), mf.Require)
	}
	wantReq := []ModRequire{
		{Path: "golang.org/x/text", Version: "v0.23.0", Indirect: false, Line: 7},
		{Path: "github.com/pkg/errors", Version: "v0.9.1", Indirect: true, Line: 8},
		{Path: "github.com/stretchr/testify", Version: "v1.10.0", Indirect: false, Line: 11},
	}
	for i, want := range wantReq {
		if mf.Require[i] != want {
			t.Errorf("Require[%d]=%+v，期望 %+v", i, mf.Require[i], want)
		}
	}
	if len(mf.Replace) != 3 {
		t.Fatalf("Replace 数=%d，期望 3：%+v", len(mf.Replace), mf.Replace)
	}
	wantRep := []ModReplace{
		{OldPath: "golang.org/x/text", NewPath: "./third_party/text", Line: 13},
		{OldPath: "github.com/old", OldVersion: "v1.0.0", NewPath: "github.com/new", NewVersion: "v1.2.0", Line: 16},
		{OldPath: "example.com/local", NewPath: "/tmp/local", Line: 17},
	}
	for i, want := range wantRep {
		if mf.Replace[i] != want {
			t.Errorf("Replace[%d]=%+v，期望 %+v", i, mf.Replace[i], want)
		}
	}
	if len(mf.Exclude) != 1 || mf.Exclude[0].Line != 20 {
		t.Fatalf("Exclude=%+v", mf.Exclude)
	}
}

func TestParseModFileErrors(t *testing.T) {
	tests := []struct {
		name string
		text string
		want string
	}{
		{"module 缺参数", "module\n", "module 指令需要 1 个参数"},
		{"module 重复", "module a\nmodule b\n", "module 重复定义"},
		{"require 块未闭合", "module a\nrequire (\n\tx v1.0.0\n", "require 块未闭合"},
		{"require 缺版本", "module a\nrequire x\n", "require 需要"},
		{"require 版本非法", "module a\nrequire x 1.2.3\n", "不以 v 开头"},
		{"replace 缺箭头", "module a\nreplace x v1.0.0\n", "缺少 =>"},
		{"未知指令", "module a\nbogus x\n", "未知 go.mod 指令"},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			_, err := parseModFile("go.mod", tt.text)
			if err == nil {
				t.Fatalf("期望错误，实际通过")
			}
			if !strings.Contains(err.Error(), tt.want) {
				t.Errorf("错误=%q，期望包含 %q", err.Error(), tt.want)
			}
			if !strings.Contains(err.Error(), "go.mod:") {
				t.Errorf("错误缺少 file:line 前缀: %q", err.Error())
			}
		})
	}
}

func TestStripBlockCommentsKeepsLines(t *testing.T) {
	in := "a\n/* x\ny */\nb\n"
	out := stripBlockComments(in)
	if strings.Count(out, "\n") != strings.Count(in, "\n") {
		t.Fatalf("行数变化：in=%q out=%q", in, out)
	}
	if strings.Contains(out, "x") || strings.Contains(out, "y") {
		t.Fatalf("块注释未剥离：%q", out)
	}
}

func TestParseModFileQuotedModule(t *testing.T) {
	mf, err := parseModFile("go.mod", "module \"example.com/quoted\"\n")
	if err != nil {
		t.Fatalf("解析失败: %v", err)
	}
	if mf.Module != "example.com/quoted" {
		t.Errorf("Module=%q", mf.Module)
	}
}

func TestIsVersion(t *testing.T) {
	for _, s := range []string{"v0.0.1", "v1.2.3-rc1", "v0.0.0-20240101000000-abcdef"} {
		if !isVersion(s) {
			t.Errorf("isVersion(%q)=false", s)
		}
	}
	for _, s := range []string{"", "v", "1.2.3", "version"} {
		if isVersion(s) {
			t.Errorf("isVersion(%q)=true", s)
		}
	}
}
