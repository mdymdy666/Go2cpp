// Command go2cpp-transpile 把单个 Go 包转译为 Go2Cpp 运行时上的 C++20 代码。
//
// 用法：
//
//	go2cpp-transpile <src-dir> -o <out-dir>
//
// 本轮（P1 第一刀）只支持单包、无 import、无泛型/反射/cgo 的输入；
// 遇到范围外语法时输出 `<file>:<line>: unsupported: <feature>` 并以非 0 退出，
// 不落盘任何半成品。
package main

import (
	"fmt"
	"os"
	"strings"
)

func main() {
	if err := run(os.Args[1:]); err != nil {
		fmt.Fprintf(os.Stderr, "go2cpp-transpile: %v\n", err)
		os.Exit(1)
	}
}

func run(args []string) error {
	var srcDir, outDir string
	for i := 0; i < len(args); i++ {
		a := args[i]
		switch {
		case a == "-o" || a == "--out":
			i++
			if i >= len(args) {
				return fmt.Errorf("-o 需要一个输出目录参数")
			}
			outDir = args[i]
		case a == "-h" || a == "--help":
			usage()
			return nil
		case strings.HasPrefix(a, "-"):
			return fmt.Errorf("未知参数 %q（用法：go2cpp-transpile <src-dir> -o <out-dir>）", a)
		default:
			if srcDir != "" {
				return fmt.Errorf("只接受一个源目录，多余参数 %q", a)
			}
			srcDir = a
		}
	}
	if srcDir == "" {
		usage()
		return fmt.Errorf("缺少 <src-dir>")
	}
	if outDir == "" {
		outDir = "go2cpp-out"
	}

	project, err := LoadProject(srcDir)
	if err != nil {
		return err
	}
	pkg, err := BuildIR(project)
	if err != nil {
		return err
	}
	cpp, err := LowerPackage(pkg)
	if err != nil {
		return err
	}
	cpp.SrcDir = project.SrcDir
	if err := EmitPackage(cpp, outDir); err != nil {
		return err
	}
	fmt.Printf("go2cpp-transpile: %s -> %s（包 %s，%d 个函数，%d 个输出文件）\n",
		srcDir, outDir, cpp.Name, len(cpp.Funcs), 3)
	return nil
}

func usage() {
	fmt.Fprintln(os.Stderr, "用法: go2cpp-transpile <src-dir> -o <out-dir>")
	fmt.Fprintln(os.Stderr, "示例: go2cpp-transpile /tmp/go-transpile/mvp -o /tmp/go-transpile/out")
}
