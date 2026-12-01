package main

// go.work 子集解析：只解析 use 指令，用于把一个 workspace 里的多个 module
// 一次性交给 `go list`（workspace 根目录没有 go.mod，`./...` 不匹配任何包，
// 必须按 use 目录逐个生成 `./<dir>/...` 模式——见 docs/plans/transpiler-project-org-*）。
//
// 明确不做的：
//   - `replace`：会改变 import 解析路径，本轮要求先在 modfile/loader 里落地映射，否则静默按错路径转译；
//   - use 目录必须在 workspace 根目录之内（跨出根目录的 use 需要额外的目录越界处理）。
//
// 嵌套 go.mod：go list 在 `./<module-dir>/...` 匹配时不会进入子模块目录，因此天然被排除；
// 需要显式转译子模块时必须把它写进 go.work 的 use。

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

// GoWork 是 go.work 的转译器视图。
type GoWork struct {
	File string   // go.work 绝对路径
	Go   string   // go 指令版本（仅记录）
	Use  []string // use 目录的绝对路径，按声明顺序
}

// ParseGoWork 读取并解析 dir/go.work。
func ParseGoWork(dir string) (*GoWork, error) {
	path := filepath.Join(dir, "go.work")
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, fmt.Errorf("读取 %s 失败: %w", path, err)
	}
	absDir, err := filepath.Abs(dir)
	if err != nil {
		return nil, fmt.Errorf("解析 workspace 根目录失败: %w", err)
	}
	w := &GoWork{File: path}
	lines := strings.Split(stripBlockComments(string(data)), "\n")
	block := ""
	blockStart := 0
	for i, raw := range lines {
		lineNo := i + 1
		code, _ := cutLineComment(raw)
		code = strings.TrimSpace(code)
		if code == "" {
			continue
		}
		if block != "" {
			if code == ")" {
				block = ""
				continue
			}
			if err := w.directive(block, strings.Fields(code), absDir, lineNo); err != nil {
				return nil, err
			}
			continue
		}
		fields := strings.Fields(code)
		switch fields[0] {
		case "go":
			if len(fields) != 2 {
				return nil, fmt.Errorf("%s:%d: go 指令需要 1 个参数", path, lineNo)
			}
			w.Go = unquoteToken(fields[1])
		case "toolchain":
			// 与转译无关：只影响工具链选择。
		case "use", "replace":
			if len(fields) == 2 && fields[1] == "(" {
				block = fields[0]
				blockStart = lineNo
				continue
			}
			if err := w.directive(fields[0], fields[1:], absDir, lineNo); err != nil {
				return nil, err
			}
		default:
			return nil, fmt.Errorf("%s:%d: 未知 go.work 指令 %q", path, lineNo, fields[0])
		}
	}
	if block != "" {
		return nil, fmt.Errorf("%s:%d: %s 块未闭合", path, blockStart, block)
	}
	if len(w.Use) == 0 {
		return nil, fmt.Errorf("%s: go.work 没有 use 指令（workspace 至少要包含一个 module）", path)
	}
	return w, nil
}

// directive 解析块内的一行；kind 是 use / replace。
func (w *GoWork) directive(kind string, fields []string, workDir string, lineNo int) error {
	switch kind {
	case "use":
		if len(fields) != 1 {
			return fmt.Errorf("%s:%d: use 需要 1 个目录", w.File, lineNo)
		}
		dir := unquoteToken(fields[0])
		if dir == "" {
			return fmt.Errorf("%s:%d: use 目录为空", w.File, lineNo)
		}
		if !filepath.IsAbs(dir) {
			dir = filepath.Join(workDir, dir)
		}
		st, err := os.Stat(dir)
		if err != nil || !st.IsDir() {
			return fmt.Errorf("%s:%d: use 目录 %s 不存在或不是目录", w.File, lineNo, dir)
		}
		w.Use = append(w.Use, dir)
	case "replace":
		return fmt.Errorf("%s:%d: go.work 的 replace 尚未支持（会改变 import 解析路径，需先实现 import 映射）", w.File, lineNo)
	default:
		return fmt.Errorf("%s:%d: 未知 go.work 指令 %q", w.File, lineNo, kind)
	}
	return nil
}

// PackagePatterns 生成 go list 的包模式：每个 use 目录一个 `./<dir>/...`。
// workspace 根目录没有 module，`go list ./...` 会报
// "directory prefix . does not contain modules listed in go.work"，因此不能直接用它。
func (w *GoWork) PackagePatterns() ([]string, error) {
	root := filepath.Dir(w.File)
	patterns := make([]string, 0, len(w.Use))
	for _, dir := range w.Use {
		rel, err := filepath.Rel(root, dir)
		if err != nil {
			return nil, fmt.Errorf("%s: 计算 use 目录 %s 的相对路径失败: %w", w.File, dir, err)
		}
		if rel == ".." || strings.HasPrefix(rel, ".."+string(filepath.Separator)) {
			return nil, fmt.Errorf("%s: use 目录 %s 不在 workspace 根目录 %s 内（本轮不支持跨出根目录）", w.File, dir, root)
		}
		rel = filepath.ToSlash(rel)
		if rel == "." {
			patterns = append(patterns, "./...")
		} else {
			patterns = append(patterns, "./"+rel+"/...")
		}
	}
	return patterns, nil
}
