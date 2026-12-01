// Command go2cpp-transpile 把 Go 包（单包或多包/workspace）转译为 Go2Cpp 运行时上的 C++20 代码。
//
// 用法：
//
//	go2cpp-transpile <src-dir> -o <out-dir>
//
// 输入必须是 module（含 go.mod）或 workspace（含 go.work）；Phase B 支持多包与项目内 import，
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
	var srcDir, outDir, gcModel string
	for i := 0; i < len(args); i++ {
		a := args[i]
		switch {
		case a == "-o" || a == "--out":
			i++
			if i >= len(args) {
				return fmt.Errorf("-o 需要一个输出目录参数")
			}
			outDir = args[i]
		case a == "-gc-model":
			gcModel = GCModelClassified
		case strings.HasPrefix(a, "-gc-model="):
			gcModel = strings.TrimPrefix(a, "-gc-model=")
			if gcModel == "" {
				return fmt.Errorf("-gc-model 的值不能为空")
			}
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

	set, err := LoadProjectSet(srcDir)
	if err != nil {
		return err
	}

	// GC 所有权模型 PoC：独立 lowering，不进入既有 IR/lower 路径。
	if gcModel != "" {
		if err := EmitGCModel(set, outDir, GCModelOptions{Model: gcModel}); err != nil {
			return err
		}
		fmt.Printf("go2cpp-transpile: %s -> %s（GC 所有权模型 %s）\n", srcDir, outDir, gcModel)
		return nil
	}

	// Phase D：import net/http 的包走模式化转译（bento HttpServer），不经过通用 IR。
	// 该模式按单包处理，workspace 多 module 输入不支持（见 docs/plans/transpiler-project-org-2026-12-01.md §6）。
	for _, path := range set.Order {
		for _, imp := range set.StdImports[path] {
			switch imp {
			case "net/http":
				if url, ct, body, ok := scanHTTPPost(set.Pkgs[path]); ok {
					if err := EmitHTTPPostClient(set.Pkgs[path], url, ct, body, outDir); err != nil {
						return err
					}
					fmt.Printf("go2cpp-transpile: %s -> %s（http.Post 客户端）\n", srcDir, outDir)
					return nil
				}
				if url, ok := scanHTTPClient(set.Pkgs[path]); ok {
					if err := EmitHTTPClient(set.Pkgs[path], url, outDir); err != nil {
						return err
					}
					fmt.Printf("go2cpp-transpile: %s -> %s（http.Get 客户端）\n", srcDir, outDir)
					return nil
				}
				routes, err := TranspileHTTPPackage(set.Pkgs[path], set.Module, outDir)
				if err != nil {
					return err
				}
				fmt.Printf("go2cpp-transpile: %s -> %s（net/http 模式，%d 路由）\n", srcDir, outDir, routes)
				return nil
			case "net":
				if pat, ok := scanTCPClient(set.Pkgs[path]); ok {
					if err := EmitTCPClient(set.Pkgs[path], pat, outDir); err != nil {
						return err
					}
					fmt.Printf("go2cpp-transpile: %s -> %s（tcp 客户端 %s:%d）\n", srcDir, outDir, pat.Host, pat.Port)
					return nil
				}
				port, err := TranspileTCPPackage(set.Pkgs[path], set.Module, outDir)
				if err != nil {
					return err
				}
				fmt.Printf("go2cpp-transpile: %s -> %s（net echo 模式，端口 %d）\n", srcDir, outDir, port)
				return nil
			}
		}
	}

	// 命名空间在整组包内统一计算：包自己的 module 路径 + 包相对路径。
	// workspace 下不同包属于不同 module，必须逐个包取 module（不能用 set.Module）。
	namespaces := make(map[string]string, len(set.Order))
	seenNS := make(map[string]string, len(set.Order))
	modules := make(map[string]bool, len(set.Order))
	for _, path := range set.Order {
		module := set.Modules[path]
		modules[module] = true
		ns := Namespace(module, path)
		if ns == "" {
			ns = "g2c_" + sanitizeIdent(path)
		}
		if prev, ok := seenNS[ns]; ok {
			return fmt.Errorf("包 %s 与 %s 映射到同一 C++ 命名空间 %s（Phase B 限制）", prev, path, ns)
		}
		seenNS[ns] = path
		namespaces[path] = ns
	}
	multiModule := len(modules) > 1

	cpps := make([]*CppPackage, 0, len(set.Order))
	funcCount := 0
	for _, path := range set.Order {
		pkg, err := BuildIR(set.Pkgs[path])
		if err != nil {
			return err
		}
		cpp, err := LowerPackage(pkg, namespaces)
		if err != nil {
			return err
		}
		cpp.Module = set.Modules[path]
		cpp.Deps = set.Deps[path]
		cpp.StdImports = set.StdImports[path]
		funcCount += len(cpp.Funcs)
		cpps = append(cpps, cpp)
	}

	if err := EmitProject(cpps, multiModule, outDir); err != nil {
		return err
	}
	fmt.Printf("go2cpp-transpile: %s -> %s（包 %d，函数 %d，module %d，输出文件 %d）\n",
		srcDir, outDir, len(cpps), funcCount, len(modules), len(cpps)*2+1)
	return nil
}

func usage() {
	fmt.Fprintln(os.Stderr, "用法: go2cpp-transpile <src-dir> -o <out-dir>")
	fmt.Fprintln(os.Stderr, "示例: go2cpp-transpile testdata/multipkg -o /tmp/go2cpp-transpile-golden/multipkg/gen")
	fmt.Fprintln(os.Stderr, "GC PoC: go2cpp-transpile -gc-model <src-dir> -o <out-dir>")
}
