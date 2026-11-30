package main

// net/http 客户端模式化转译（Phase D 第四刀）：
//
//	resp, err := http.Get("http://127.0.0.1:30010/hello")
//	body, _ := io.ReadAll(resp.Body)
//	println(string(body))
//
// -> go2cpp::http::Client::get + 打印 response->body。
// 只识别 http.Get（Post 暂不生成，显式 unsupported）。

import (
	"go/ast"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

// scanHTTPClient 识别 http.Get("http://...")，返回 URL。
func scanHTTPClient(project *Project) (string, bool) {
	var url string
	found := false
	for _, f := range project.Files {
		ast.Inspect(f, func(n ast.Node) bool {
			call, ok := n.(*ast.CallExpr)
			if !ok {
				return true
			}
			sel, ok := call.Fun.(*ast.SelectorExpr)
			if !ok {
				return true
			}
			pkg, ok := sel.X.(*ast.Ident)
			if !ok || pkg.Name != "http" || sel.Sel.Name != "Get" || len(call.Args) < 1 {
				return true
			}
			if u, err := stringLit(call.Args[0]); err == nil {
				url = u
				found = true
			}
			return true
		})
	}
	return url, found
}

// EmitHTTPClient 生成最小 HTTP 客户端程序。
func EmitHTTPClient(project *Project, url, outDir string) error {
	var b strings.Builder
	b.WriteString("// 由 tools/go2cpp-transpile 生成（http.Get -> http::Client），请勿手改。\n")
	b.WriteString("// 源包: " + project.ImportPath + "\n")
	b.WriteString("#include \"go2cpp/network/http.hpp\"\n\n")
	b.WriteString("#include <iostream>\n#include <string>\n\n")
	b.WriteString("int main() {\n")
	b.WriteString("  go2cpp::http::Client client;\n")
	b.WriteString("  auto result = client.get(" + strconv.Quote(url) + ");\n")
	b.WriteString("  if (!result.ok()) {\n")
	b.WriteString("    std::cerr << \"get failed: \" << result.message << \"\\n\";\n    return 1;\n  }\n")
	b.WriteString("  std::cout << result.response->body << \"\\n\";\n")
	b.WriteString("  return 0;\n}\n")

	files := map[string]string{
		"main.cpp": b.String(),
		"CMakeLists.txt": "# 由 tools/go2cpp-transpile 生成（http 客户端）。\n" +
			"cmake_minimum_required(VERSION 3.20)\nproject(go2cpp_http_client LANGUAGES CXX)\n" +
			"set(CMAKE_CXX_STANDARD 20)\nset(CMAKE_CXX_STANDARD_REQUIRED ON)\n\n" +
			"set(GO2CPP_ROOT \"$ENV{GO2CPP_ROOT}\" CACHE PATH \"Go2Cpp 仓库根目录\")\n" +
			"set(GO2CPP_BUILD_DIR \"$ENV{GO2CPP_BUILD_DIR}\" CACHE PATH \"运行时库目录\")\n\n" +
			"add_executable(go2cpp_http_client main.cpp)\n" +
			"target_include_directories(go2cpp_http_client PRIVATE \"${GO2CPP_ROOT}/include\")\n" +
			"if(GO2CPP_BUILD_DIR)\n" +
			"  target_link_directories(go2cpp_http_client PRIVATE \"${GO2CPP_BUILD_DIR}\")\n" +
			"  target_link_libraries(go2cpp_http_client PRIVATE\n" +
			"    go2cpp_network go2cpp_scheduler go2cpp_fiber go2cpp_io go2cpp_channel\n" +
			"    go2cpp_context go2cpp_error go2cpp_log go2cpp_config go2cpp_hash\n" +
			"    go2cpp_sync go2cpp_platform go2cpp_net_addr go2cpp_hook pthread)\n" +
			"endif()\n",
	}
	if err := os.MkdirAll(outDir, 0o755); err != nil {
		return err
	}
	for name, content := range files {
		if err := os.WriteFile(filepath.Join(outDir, name), []byte(content), 0o644); err != nil {
			return err
		}
	}
	return nil
}
