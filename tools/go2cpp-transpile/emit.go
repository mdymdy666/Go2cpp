package main

import (
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"
)

// EmitProject 生成多包 C++ 工程：每包一个 .hpp/.cpp，加上一个顶层 CMakeLists.txt。
// multiModule 为真时 target 名附加 module 基名（两个 module 的根包都叫 root）。
// 全部内容准备成功后才创建目录并落盘，负向用例不会留下半成品。
func EmitProject(pkgs []*CppPackage, multiModule bool, outDir string) error {
	if len(pkgs) == 0 {
		return fmt.Errorf("没有可输出的包")
	}
	depFiles := make(map[string]string, len(pkgs))
	for _, p := range pkgs {
		depFiles[p.ImportPath] = p.FileBase
	}
	files := make(map[string]string, len(pkgs)*2+1)
	for _, p := range pkgs {
		hpp, err := p.buildHeader(depFiles)
		if err != nil {
			return fmt.Errorf("包 %s: %w", p.ImportPath, err)
		}
		files[p.FileBase+".hpp"] = hpp
		files[p.FileBase+".cpp"] = p.buildSource()
	}
	files["CMakeLists.txt"] = buildProjectCMake(pkgs, multiModule)

	names := make([]string, 0, len(files))
	for name := range files {
		names = append(names, name)
	}
	sort.Strings(names)

	if err := os.MkdirAll(outDir, 0o755); err != nil {
		return fmt.Errorf("创建输出目录 %s 失败: %w", outDir, err)
	}
	for _, name := range names {
		path := filepath.Join(outDir, name)
		if err := os.WriteFile(path, []byte(files[name]), 0o644); err != nil {
			return fmt.Errorf("写入 %s 失败: %w", path, err)
		}
	}
	return nil
}

func (p *CppPackage) buildHeader(depFiles map[string]string) (string, error) {
	var b strings.Builder
	guard := "GO2CPP_GENERATED_" + strings.ToUpper(sanitizeIdent(p.FileBase)) + "_HPP"
	fmt.Fprintf(&b, "// 由 tools/go2cpp-transpile 生成，请勿手改。\n")
	fmt.Fprintf(&b, "// 源包: %s\n", p.ImportPath)
	fmt.Fprintf(&b, "#pragma once\n\n")
	fmt.Fprintf(&b, "#ifndef %s\n#define %s\n\n", guard, guard)
	fmt.Fprintf(&b, "#include \"go2cpp/go/chan.go.hpp\"\n")
	fmt.Fprintf(&b, "#include \"go2cpp/scheduler.hpp\"\n")
	stdHeaders := map[string]string{
		"sync":    "go2cpp/go/sync.go.hpp",
		"context": "go2cpp/go/context.go.hpp",
		"time":    "go2cpp/go/time.go.hpp",
	}
	for _, pkg := range p.StdImports {
		if h, ok := stdHeaders[pkg]; ok {
			fmt.Fprintf(&b, "#include %q\n", h)
		}
	}
	fmt.Fprintf(&b, "\n")
	seen := make(map[string]bool, len(p.Deps))
	for _, dep := range p.Deps {
		base, ok := depFiles[dep]
		if !ok || base == p.FileBase || seen[base] {
			continue
		}
		seen[base] = true
		fmt.Fprintf(&b, "#include \"%s.hpp\"\n", base)
	}
	if len(seen) > 0 {
		fmt.Fprintf(&b, "\n")
	}
	fmt.Fprintf(&b, "#include <cstddef>\n#include <cstdint>\n#include <string>\n#include <tuple>\n\n")
	fmt.Fprintf(&b, "namespace %s {\n", p.Namespace)
	fmt.Fprintf(&b, "namespace go = go2cpp::go;\n\n")
	for _, st := range p.Structs {
		fmt.Fprintf(&b, "struct %s {\n", st.Name)
		for _, f := range st.Fields {
			ft, err := cppType(f.Type, Pos{})
			if err != nil {
				// 不支持的类型必须让转译失败：静默回退成 int64_t 会生成能编译但语义错误的 C++。
				return "", fmt.Errorf("结构体 %s 字段 %s: %w", st.Name, f.Name, err)
			}
			fmt.Fprintf(&b, "  %s %s;\n", ft, cppIdent(f.Name))
		}
		for _, m := range p.Methods {
			if m.RecvType != st.Name {
				continue
			}
			fmt.Fprintf(&b, "  %s {\n", m.Fn.decl())
			for _, line := range m.Fn.Body {
				fmt.Fprintf(&b, "  %s\n", line)
			}
			fmt.Fprintf(&b, "  }\n")
		}
		fmt.Fprintf(&b, "};\n\n")
	}
	for _, fn := range p.Funcs {
		fmt.Fprintf(&b, "%s;\n", fn.decl())
	}
	fmt.Fprintf(&b, "\n}  // namespace %s\n\n", p.Namespace)
	fmt.Fprintf(&b, "#endif  // %s\n", guard)
	return b.String(), nil
}

func (p *CppPackage) buildSource() string {
	var b strings.Builder
	fmt.Fprintf(&b, "// 由 tools/go2cpp-transpile 生成，请勿手改。\n")
	fmt.Fprintf(&b, "// 源包: %s\n", p.ImportPath)
	fmt.Fprintf(&b, "#include %q\n\n", p.FileBase+".hpp")
	fmt.Fprintf(&b, "#include <chrono>\n#include <functional>\n#include <iostream>\n#include <stdexcept>\n")
	fmt.Fprintf(&b, "#include <algorithm>\n#include <any>\n#include <tuple>\n#include <unordered_map>\n#include <utility>\n#include <vector>\n")
	if p.NeedsStdlib {
		fmt.Fprintf(&b, "#include <algorithm>\n#include <cctype>\n#include <cmath>\n#include <cstdlib>\n#include <filesystem>\n#include <sstream>\n#include <string>\n#include <vector>\n")
	}
	fmt.Fprintf(&b, "\n")
	if p.NeedsStdlib {
		fmt.Fprintf(&b, "%s\n", stdlibHelpers)
	}
	fmt.Fprintf(&b, "namespace %s {\n", p.Namespace)
	if p.HasGo {
		fmt.Fprintf(&b, "\nnamespace detail {\n")
		fmt.Fprintf(&b, "go2cpp::Scheduler* g_sched = nullptr;\n\n")
		fmt.Fprintf(&b, "template <typename Fn>\nvoid go_spawn(Fn&& fn) {\n")
		fmt.Fprintf(&b, "  g_sched->spawn(std::function<void()>(std::forward<Fn>(fn)));\n}\n")
		fmt.Fprintf(&b, "}  // namespace detail\n")
	}
	for _, fn := range p.Funcs {
		fmt.Fprintf(&b, "\n%s {\n", fn.decl())
		for _, line := range fn.Body {
			fmt.Fprintf(&b, "%s\n", line)
		}
		fmt.Fprintf(&b, "}\n")
	}
	fmt.Fprintf(&b, "\n}  // namespace %s\n", p.Namespace)

	if p.HasMain {
		fmt.Fprintf(&b, "\nint main() {\n")
		if p.HasGo {
			fmt.Fprintf(&b, "  go2cpp::Scheduler sched(1);\n")
			fmt.Fprintf(&b, "  sched.start();\n")
			fmt.Fprintf(&b, "  %s::detail::g_sched = &sched;\n", p.Namespace)
			fmt.Fprintf(&b, "  auto main_task = sched.spawn([]() { %s::go_main(); });\n", p.Namespace)
			fmt.Fprintf(&b, "  (void)main_task->wait_for(std::chrono::seconds(2));\n")
			fmt.Fprintf(&b, "  (void)sched.shutdown_for(std::chrono::seconds(2));\n")
		} else {
			fmt.Fprintf(&b, "  %s::go_main();\n", p.Namespace)
		}
		fmt.Fprintf(&b, "  return 0;\n}\n")
	}
	return b.String()
}

// buildProjectCMake 生成顶层 CMakeLists.txt：每个 Go 包一个 target（依赖在前），
// main 包生成可执行文件，其余生成静态库；依赖通过 target_link_libraries 串联。
// target 名按「包自己的 module」计算：workspace 下不同 module 的根包不能同名。
func buildProjectCMake(pkgs []*CppPackage, multiModule bool) string {
	var b strings.Builder
	fmt.Fprintf(&b, "# 由 tools/go2cpp-transpile 生成（CMake >= 3.20）。\n")
	fmt.Fprintf(&b, "cmake_minimum_required(VERSION 3.20)\n")
	fmt.Fprintf(&b, "project(go2cpp_generated LANGUAGES CXX)\n\n")
	fmt.Fprintf(&b, "set(CMAKE_CXX_STANDARD 20)\nset(CMAKE_CXX_STANDARD_REQUIRED ON)\n")
	fmt.Fprintf(&b, "set(CMAKE_CXX_EXTENSIONS OFF)\n\n")
	fmt.Fprintf(&b, "set(GO2CPP_ROOT \"$ENV{GO2CPP_ROOT}\" CACHE PATH \"Go2Cpp 仓库根目录（含 include/go2cpp）\")\n")
	fmt.Fprintf(&b, "set(GO2CPP_BUILD_DIR \"$ENV{GO2CPP_BUILD_DIR}\" CACHE PATH \"可选：含 libgo2cpp_*.so 的构建目录\")\n\n")

	byPath := make(map[string]*CppPackage, len(pkgs))
	for _, p := range pkgs {
		byPath[p.ImportPath] = p
	}
	targetName := func(p *CppPackage) string {
		if multiModule {
			return CMakeTargetNameMulti(p.Module, p.ImportPath)
		}
		return CMakeTargetName(p.Module, p.ImportPath)
	}

	targets := make([]string, 0, len(pkgs))
	for _, p := range pkgs {
		target := targetName(p)
		targets = append(targets, target)
		fmt.Fprintf(&b, "# 包 %s（%s，module %s）\n", p.ImportPath, p.Namespace, p.Module)
		if p.HasMain {
			fmt.Fprintf(&b, "add_executable(%s %s.cpp)\n", target, p.FileBase)
		} else {
			fmt.Fprintf(&b, "add_library(%s STATIC %s.cpp)\n", target, p.FileBase)
		}
		fmt.Fprintf(&b, "target_include_directories(%s PRIVATE\n", target)
		fmt.Fprintf(&b, "  \"${CMAKE_CURRENT_SOURCE_DIR}\"\n  \"${GO2CPP_ROOT}/include\")\n")
		if len(p.Deps) > 0 {
			deps := make([]string, 0, len(p.Deps))
			for _, dep := range p.Deps {
				if dp, ok := byPath[dep]; ok {
					deps = append(deps, targetName(dp))
					continue
				}
				deps = append(deps, CMakeTargetName(p.Module, dep))
			}
			fmt.Fprintf(&b, "target_link_libraries(%s PRIVATE %s)\n", target, strings.Join(deps, " "))
		}
		fmt.Fprintf(&b, "\n")
	}

	fmt.Fprintf(&b, "if(GO2CPP_BUILD_DIR)\n")
	fmt.Fprintf(&b, "  file(GLOB GO2CPP_RUNTIME_LIBS \"${GO2CPP_BUILD_DIR}/libgo2cpp_*.so\")\n")
	fmt.Fprintf(&b, "  foreach(TGT %s)\n", strings.Join(targets, " "))
	fmt.Fprintf(&b, "    target_link_directories(${TGT} PRIVATE \"${GO2CPP_BUILD_DIR}\")\n")
	fmt.Fprintf(&b, "    target_link_libraries(${TGT} PRIVATE ${GO2CPP_RUNTIME_LIBS})\n")
	fmt.Fprintf(&b, "    set_target_properties(${TGT} PROPERTIES\n")
	fmt.Fprintf(&b, "      BUILD_RPATH \"${GO2CPP_BUILD_DIR}\"\n")
	fmt.Fprintf(&b, "      INSTALL_RPATH \"${GO2CPP_BUILD_DIR}\")\n")
	fmt.Fprintf(&b, "  endforeach()\n")
	fmt.Fprintf(&b, "endif()\n")
	return b.String()
}

func (f *CppFunc) decl() string {
	params := make([]string, 0, len(f.Params))
	for _, p := range f.Params {
		params = append(params, p.Type+" "+p.Name)
	}
	return fmt.Sprintf("%s %s(%s)", f.ReturnType, f.Name, strings.Join(params, ", "))
}
