package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func writeTestFile(t *testing.T, path, content string) {
	t.Helper()
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		t.Fatalf("创建目录失败: %v", err)
	}
	if err := os.WriteFile(path, []byte(content), 0o644); err != nil {
		t.Fatalf("写入 %s 失败: %v", path, err)
	}
}

func TestParseGoWorkUseBlock(t *testing.T) {
	dir := t.TempDir()
	for _, m := range []string{"app", "lib"} {
		writeTestFile(t, filepath.Join(dir, m, "go.mod"), "module example.com/"+m+"\n\ngo 1.27\n")
	}
	writeTestFile(t, filepath.Join(dir, "go.work"), "go 1.27\n\nuse (\n\t./app\n\t./lib\n)\n")

	w, err := ParseGoWork(dir)
	if err != nil {
		t.Fatalf("解析 go.work 失败: %v", err)
	}
	if len(w.Use) != 2 {
		t.Fatalf("use 数量=%d，期望 2：%v", len(w.Use), w.Use)
	}
	patterns, err := w.PackagePatterns()
	if err != nil {
		t.Fatalf("生成包模式失败: %v", err)
	}
	want := "./app/...,./lib/..."
	if got := strings.Join(patterns, ","); got != want {
		t.Fatalf("patterns=%q，期望 %q", got, want)
	}
}

func TestParseGoWorkSingleUse(t *testing.T) {
	dir := t.TempDir()
	writeTestFile(t, filepath.Join(dir, "app", "go.mod"), "module example.com/app\n\ngo 1.27\n")
	writeTestFile(t, filepath.Join(dir, "go.work"), "go 1.27\n\nuse \"./app\"\n")

	w, err := ParseGoWork(dir)
	if err != nil {
		t.Fatalf("解析 go.work 失败: %v", err)
	}
	patterns, err := w.PackagePatterns()
	if err != nil || len(patterns) != 1 || patterns[0] != "./app/..." {
		t.Fatalf("patterns=%v err=%v", patterns, err)
	}
}

func TestParseGoWorkRejectReplace(t *testing.T) {
	dir := t.TempDir()
	writeTestFile(t, filepath.Join(dir, "app", "go.mod"), "module example.com/app\n\ngo 1.27\n")
	writeTestFile(t, filepath.Join(dir, "go.work"),
		"go 1.27\n\nuse ./app\n\nreplace example.com/x => ../x\n")
	_, err := ParseGoWork(dir)
	if err == nil || !strings.Contains(err.Error(), "replace") {
		t.Fatalf("期望 replace 未支持错误，实际 err=%v", err)
	}
}

func TestParseGoWorkNoUse(t *testing.T) {
	dir := t.TempDir()
	writeTestFile(t, filepath.Join(dir, "go.work"), "go 1.27\n")
	if _, err := ParseGoWork(dir); err == nil || !strings.Contains(err.Error(), "use") {
		t.Fatalf("期望缺少 use 错误，实际 err=%v", err)
	}
}

func TestParseGoWorkUseOutsideRoot(t *testing.T) {
	root := t.TempDir()
	outside := t.TempDir()
	writeTestFile(t, filepath.Join(outside, "go.mod"), "module example.com/out\n\ngo 1.27\n")
	rel, err := filepath.Rel(root, outside)
	if err != nil {
		t.Fatalf("计算相对路径失败: %v", err)
	}
	writeTestFile(t, filepath.Join(root, "go.work"), "go 1.27\n\nuse "+rel+"\n")

	w, err := ParseGoWork(root)
	if err != nil {
		t.Fatalf("解析 go.work 失败: %v", err)
	}
	if _, err := w.PackagePatterns(); err == nil || !strings.Contains(err.Error(), "不在 workspace 根目录") {
		t.Fatalf("期望 use 越界错误，实际 err=%v", err)
	}
}
