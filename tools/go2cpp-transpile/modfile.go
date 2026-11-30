package main

// go.mod 子集解析：只解析影响 C++ 目标生成与依赖图的指令。
//
// 为什么手写：WSL 无外网、x/tools/x/mod 不可用；go.mod 语法是行导向的，
// 本解析器覆盖 module / go / require / replace / exclude，其余指令（toolchain、
// retract、godebug、tool）显式忽略，未知指令报错（避免静默漏依赖）。
//
// 行号约定：报错与 Require/Replace/Exclude 记录的行号都是 go.mod 的 1-based 行号。

import (
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

// ModFile 是 go.mod 的转译器视图。
type ModFile struct {
	File    string // go.mod 的绝对路径
	Module  string // module 路径，C++ 命名空间前缀的来源
	Go      string // go 指令的版本串（如 "1.27"）
	Require []ModRequire
	Replace []ModReplace
	Exclude []ModExclude
}

// ModRequire 是一条 require。
type ModRequire struct {
	Path     string
	Version  string
	Indirect bool
	Line     int
}

// ModReplace 是一条 replace；NewVersion 为空表示本地目录替换。
type ModReplace struct {
	OldPath    string
	OldVersion string
	NewPath    string
	NewVersion string
	Line       int
}

// ModExclude 是一条 exclude。
type ModExclude struct {
	Path    string
	Version string
	Line    int
}

// ParseModFile 读取并解析 dir/go.mod。目录或文件缺失时返回错误（Phase B 只支持 module 模式）。
func ParseModFile(dir string) (*ModFile, error) {
	path := filepath.Join(dir, "go.mod")
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, fmt.Errorf("读取 %s 失败（Phase B 只支持 module 模式）: %w", path, err)
	}
	return parseModFile(path, string(data))
}

func parseModFile(path, text string) (*ModFile, error) {
	mf := &ModFile{File: path}
	lines := strings.Split(stripBlockComments(text), "\n")
	block := ""
	blockStart := 0
	for i, raw := range lines {
		lineNo := i + 1
		code, comment := cutLineComment(raw)
		code = strings.TrimSpace(code)
		if code == "" {
			continue
		}
		if block != "" {
			if code == ")" {
				block = ""
				continue
			}
			if err := parseDirective(mf, block, code, comment, lineNo); err != nil {
				return nil, err
			}
			continue
		}
		fields := strings.Fields(code)
		switch fields[0] {
		case "module":
			if len(fields) != 2 {
				return nil, fmt.Errorf("%s:%d: module 指令需要 1 个参数", path, lineNo)
			}
			if mf.Module != "" {
				return nil, fmt.Errorf("%s:%d: module 重复定义", path, lineNo)
			}
			mf.Module = unquoteToken(fields[1])
			if mf.Module == "" {
				return nil, fmt.Errorf("%s:%d: module 路径为空", path, lineNo)
			}
		case "go":
			if len(fields) < 2 {
				return nil, fmt.Errorf("%s:%d: go 指令需要版本号", path, lineNo)
			}
			if mf.Go != "" {
				return nil, fmt.Errorf("%s:%d: go 指令重复定义", path, lineNo)
			}
			mf.Go = unquoteToken(fields[1])
		case "require", "replace", "exclude":
			if len(fields) == 2 && fields[1] == "(" {
				block = fields[0]
				blockStart = lineNo
				continue
			}
			if err := parseDirective(mf, fields[0], strings.TrimSpace(code[len(fields[0]):]), comment, lineNo); err != nil {
				return nil, err
			}
		case "toolchain", "retract", "godebug", "tool":
			// 与转译无关：块形式整体跳过，单行忽略。
			if len(fields) == 2 && fields[1] == "(" {
				block = "ignore"
				blockStart = lineNo
			}
		default:
			return nil, fmt.Errorf("%s:%d: 未知 go.mod 指令 %q", path, lineNo, fields[0])
		}
	}
	if block != "" && block != "ignore" {
		return nil, fmt.Errorf("%s:%d: %s 块未闭合", path, blockStart, block)
	}
	return mf, nil
}

// parseDirective 解析块内的一行或单行指令；comment 是 // 之后的内容（用于 indirect）。
func parseDirective(mf *ModFile, kind, code, comment string, lineNo int) error {
	if kind == "ignore" {
		return nil
	}
	fields := strings.Fields(code)
	switch kind {
	case "require":
		if len(fields) != 2 {
			return fmt.Errorf("%s:%d: require 需要 <module-path> <version>", mf.File, lineNo)
		}
		if !isVersion(fields[1]) {
			return fmt.Errorf("%s:%d: require 的版本 %q 不以 v 开头", mf.File, lineNo, fields[1])
		}
		mf.Require = append(mf.Require, ModRequire{
			Path:     fields[0],
			Version:  fields[1],
			Indirect: strings.Contains(comment, "indirect"),
			Line:     lineNo,
		})
	case "exclude":
		if len(fields) != 2 {
			return fmt.Errorf("%s:%d: exclude 需要 <module-path> <version>", mf.File, lineNo)
		}
		if !isVersion(fields[1]) {
			return fmt.Errorf("%s:%d: exclude 的版本 %q 不以 v 开头", mf.File, lineNo, fields[1])
		}
		mf.Exclude = append(mf.Exclude, ModExclude{Path: fields[0], Version: fields[1], Line: lineNo})
	case "replace":
		arrow := -1
		for i, f := range fields {
			if f == "=>" {
				arrow = i
				break
			}
		}
		if arrow < 0 {
			return fmt.Errorf("%s:%d: replace 缺少 =>", mf.File, lineNo)
		}
		left, right := fields[:arrow], fields[arrow+1:]
		if len(left) < 1 || len(left) > 2 {
			return fmt.Errorf("%s:%d: replace 左侧需要 <path> [version]", mf.File, lineNo)
		}
		if len(left) == 2 && !isVersion(left[1]) {
			return fmt.Errorf("%s:%d: replace 左侧版本 %q 不以 v 开头", mf.File, lineNo, left[1])
		}
		if len(right) < 1 || len(right) > 2 {
			return fmt.Errorf("%s:%d: replace 右侧需要 <path> [version]", mf.File, lineNo)
		}
		if len(right) == 2 && !isVersion(right[1]) {
			return fmt.Errorf("%s:%d: replace 右侧版本 %q 不以 v 开头", mf.File, lineNo, right[1])
		}
		rep := ModReplace{OldPath: left[0], NewPath: right[0], Line: lineNo}
		if len(left) == 2 {
			rep.OldVersion = left[1]
		}
		if len(right) == 2 {
			rep.NewVersion = right[1]
		}
		mf.Replace = append(mf.Replace, rep)
	default:
		return fmt.Errorf("%s:%d: 未知 go.mod 指令 %q", mf.File, lineNo, kind)
	}
	return nil
}

// isVersion 判断 go.mod 中的版本串（主版本路径 v2+ 的模块路径与版本都以 v 开头）。
func isVersion(s string) bool {
	return len(s) > 1 && s[0] == 'v' && s[1] >= '0' && s[1] <= '9'
}

// cutLineComment 在第一个 // 处切成代码与注释；go.mod 的 token 不含 //。
func cutLineComment(s string) (code, comment string) {
	if i := strings.Index(s, "//"); i >= 0 {
		return s[:i], s[i+2:]
	}
	return s, ""
}

// stripBlockComments 把 /* ... */ 替换为等长空白（保留换行，行号不偏移）。
func stripBlockComments(s string) string {
	var b strings.Builder
	inBlock := false
	for i := 0; i < len(s); i++ {
		if !inBlock && i+1 < len(s) && s[i] == '/' && s[i+1] == '*' {
			inBlock = true
			b.WriteString("  ")
			i++
			continue
		}
		if inBlock {
			if i+1 < len(s) && s[i] == '*' && s[i+1] == '/' {
				inBlock = false
				b.WriteString("  ")
				i++
				continue
			}
			if s[i] == '\n' {
				b.WriteByte('\n')
			} else {
				b.WriteByte(' ')
			}
			continue
		}
		b.WriteByte(s[i])
	}
	return b.String()
}

// unquoteToken 去掉 go.mod token 两侧的双引号（go.mod 允许给路径加引号）。
func unquoteToken(s string) string {
	if len(s) >= 2 && s[0] == '"' && s[len(s)-1] == '"' {
		if u, err := strconv.Unquote(s); err == nil {
			return u
		}
	}
	return s
}
