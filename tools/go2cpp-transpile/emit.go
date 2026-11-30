package main

import (
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"
)

// EmitPackage 生成每包一个 .hpp/.cpp 与 CMakeLists.txt 模板。
// 只有全部内容准备成功后才创建目录并落盘，负向用例不会留下半成品。
func EmitPackage(pkg *CppPackage, outDir string) error {
	files := map[string]string{
		pkg.FileBase + ".hpp": pkg.buildHeader(),
		pkg.FileBase + ".cpp": pkg.buildSource(),
		"CMakeLists.txt":      pkg.buildCMake(),
	}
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

func (p *CppPackage) buildHeader() string {
	var b strings.Builder
	guard := "GO2CPP_GENERATED_" + strings.ToUpper(sanitizeIdent(p.FileBase)) + "_HPP"
	fmt.Fprintf(&b, "// 由 tools/go2cpp-transpile 生成，请勿手改。\n")
	fmt.Fprintf(&b, "// 源包: %s\n", p.ImportPath)
	fmt.Fprintf(&b, "#pragma once\n\n")
	fmt.Fprintf(&b, "#ifndef %s\n#define %s\n\n", guard, guard)
	fmt.Fprintf(&b, "#include \"go2cpp/go/chan.go.hpp\"\n")
	fmt.Fprintf(&b, "#include \"go2cpp/scheduler.hpp\"\n\n")
	fmt.Fprintf(&b, "#include <cstddef>\n#include <cstdint>\n#include <string>\n#include <tuple>\n\n")
	fmt.Fprintf(&b, "namespace %s {\n", p.Namespace)
	fmt.Fprintf(&b, "namespace go = go2cpp::go;\n\n")
	for _, fn := range p.Funcs {
		fmt.Fprintf(&b, "%s;\n", fn.decl())
	}
	fmt.Fprintf(&b, "\n}  // namespace %s\n\n", p.Namespace)
	fmt.Fprintf(&b, "#endif  // %s\n", guard)
	return b.String()
}

func (p *CppPackage) buildSource() string {
	var b strings.Builder
	fmt.Fprintf(&b, "// 由 tools/go2cpp-transpile 生成，请勿手改。\n")
	fmt.Fprintf(&b, "// 源包: %s\n", p.ImportPath)
	fmt.Fprintf(&b, "#include %q\n\n", p.FileBase+".hpp")
	fmt.Fprintf(&b, "#include <chrono>\n#include <functional>\n#include <iostream>\n")
	fmt.Fprintf(&b, "#include <tuple>\n#include <utility>\n\n")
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

func (p *CppPackage) buildCMake() string {
	var b strings.Builder
	target := "go2cpp_generated_" + sanitizeIdent(p.FileBase)
	fmt.Fprintf(&b, "# 由 tools/go2cpp-transpile 生成（CMake >= 3.20）。\n")
	fmt.Fprintf(&b, "cmake_minimum_required(VERSION 3.20)\n")
	fmt.Fprintf(&b, "project(%s LANGUAGES CXX)\n\n", target)
	fmt.Fprintf(&b, "set(CMAKE_CXX_STANDARD 20)\nset(CMAKE_CXX_STANDARD_REQUIRED ON)\n")
	fmt.Fprintf(&b, "set(CMAKE_CXX_EXTENSIONS OFF)\n\n")
	fmt.Fprintf(&b, "set(GO2CPP_ROOT \"$ENV{GO2CPP_ROOT}\" CACHE PATH \"Go2Cpp 仓库根目录（含 include/go2cpp）\")\n")
	fmt.Fprintf(&b, "set(GO2CPP_BUILD_DIR \"$ENV{GO2CPP_BUILD_DIR}\" CACHE PATH \"可选：含 libgo2cpp_*.so 的构建目录，设置后链接运行时\")\n\n")
	if p.HasMain {
		fmt.Fprintf(&b, "add_executable(%s %s.cpp)\n", target, p.FileBase)
	} else {
		fmt.Fprintf(&b, "add_library(%s STATIC %s.cpp)\n", target, p.FileBase)
	}
	fmt.Fprintf(&b, "target_include_directories(%s PRIVATE \"${GO2CPP_ROOT}/include\")\n\n", target)
	fmt.Fprintf(&b, "if(GO2CPP_BUILD_DIR)\n")
	fmt.Fprintf(&b, "  target_link_directories(%s PRIVATE \"${GO2CPP_BUILD_DIR}\")\n", target)
	fmt.Fprintf(&b, "  file(GLOB GO2CPP_RUNTIME_LIBS \"${GO2CPP_BUILD_DIR}/libgo2cpp_*.so\")\n")
	fmt.Fprintf(&b, "  target_link_libraries(%s PRIVATE ${GO2CPP_RUNTIME_LIBS})\n", target)
	fmt.Fprintf(&b, "  set_target_properties(%s PROPERTIES\n", target)
	fmt.Fprintf(&b, "    BUILD_RPATH \"${GO2CPP_BUILD_DIR}\"\n")
	fmt.Fprintf(&b, "    INSTALL_RPATH \"${GO2CPP_BUILD_DIR}\")\n")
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
