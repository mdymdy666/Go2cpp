package main

// net/http POST 客户端模式化转译（Phase D 收尾）：
//
//	resp, err := http.Post(url, "text/plain", strings.NewReader("body"))
//	body, _ := io.ReadAll(resp.Body)
//	println(string(body))
//
// -> http::Client::post(url, body, content_type)。

import (
	"go/ast"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

// scanHTTPPost 识别 http.Post(url, contentType, strings.NewReader("body"))。
func scanHTTPPost(project *Project) (url, contentType, body string, ok bool) {
	for _, f := range project.Files {
		ast.Inspect(f, func(n ast.Node) bool {
			call, isCall := n.(*ast.CallExpr)
			if !isCall {
				return true
			}
			sel, isSel := call.Fun.(*ast.SelectorExpr)
			if !isSel {
				return true
			}
			pkg, isPkg := sel.X.(*ast.Ident)
			if !isPkg || pkg.Name != "http" || sel.Sel.Name != "Post" || len(call.Args) != 3 {
				return true
			}
			u, uerr := stringLit(call.Args[0])
			ct, cerr := stringLit(call.Args[1])
			if uerr != nil || cerr != nil {
				return true
			}
			if reader, isReader := call.Args[2].(*ast.CallExpr); isReader && len(reader.Args) == 1 {
				if b, berr := stringLit(reader.Args[0]); berr == nil {
					url, contentType, body, ok = u, ct, b, true
				}
			}
			return true
		})
	}
	return url, contentType, body, ok
}

// EmitHTTPPostClient 生成 POST 客户端程序。
func EmitHTTPPostClient(project *Project, url, contentType, body, outDir string) error {
	var b strings.Builder
	b.WriteString("// 由 tools/go2cpp-transpile 生成（http.Post -> http::Client::post），请勿手改。\n")
	b.WriteString("// 源包: " + project.ImportPath + "\n")
	b.WriteString("#include \"go2cpp/network/http.hpp\"\n\n")
	b.WriteString("#include <iostream>\n#include <string>\n\n")
	b.WriteString("int main() {\n")
	b.WriteString("  go2cpp::http::Client client;\n")
	b.WriteString("  auto result = client.post(" + strconv.Quote(url) + ", " + strconv.Quote(body) + ", " + strconv.Quote(contentType) + ");\n")
	b.WriteString("  if (!result.ok()) {\n")
	b.WriteString("    std::cerr << \"post failed: \" << result.message << \"\\n\";\n    return 1;\n  }\n")
	b.WriteString("  std::cout << result.response->body << \"\\n\";\n")
	b.WriteString("  return 0;\n}\n")

	files := map[string]string{
		"main.cpp": b.String(),
		"CMakeLists.txt": "# 由 tools/go2cpp-transpile 生成（http POST 客户端）。\n" +
			"cmake_minimum_required(VERSION 3.20)\nproject(go2cpp_http_post LANGUAGES CXX)\n" +
			"set(CMAKE_CXX_STANDARD 20)\nset(CMAKE_CXX_STANDARD_REQUIRED ON)\n\n" +
			"set(GO2CPP_ROOT \"$ENV{GO2CPP_ROOT}\" CACHE PATH \"Go2Cpp 仓库根目录\")\n" +
			"set(GO2CPP_BUILD_DIR \"$ENV{GO2CPP_BUILD_DIR}\" CACHE PATH \"运行时库目录\")\n\n" +
			"add_executable(go2cpp_http_post main.cpp)\n" +
			"target_include_directories(go2cpp_http_post PRIVATE \"${GO2CPP_ROOT}/include\")\n" +
			"if(GO2CPP_BUILD_DIR)\n" +
			"  target_link_directories(go2cpp_http_post PRIVATE \"${GO2CPP_BUILD_DIR}\")\n" +
			"  target_link_libraries(go2cpp_http_post PRIVATE\n" +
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
