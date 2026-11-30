package main

// net/http 的模式化转译（Phase D 起点）。
//
// 只识别以下精确模式，命中后生成 bento::HttpServer 程序：
//
//	http.HandleFunc("/path", func(w http.ResponseWriter, r *http.Request) {
//		fmt.Fprint(w, "body")            // 或 fmt.Fprintf(w, "body") / w.Write([]byte("body"))
//	})
//	http.ListenAndServe(":30010", nil)
//
// 其它 http 用法一律 unsupported（带 file:line），不做猜测式生成。
// 这是「接口级等价」的诚实实现：契约（路径 -> 响应体）等价，流式写/中间件等不支持。

import (
	"fmt"
	"go/ast"
	"go/token"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

type httpRoutePattern struct {
	Pattern string
	Body    string
	Pos     Pos
}

type httpProgram struct {
	Host   string
	Port   int
	Routes []httpRoutePattern
	Pos    Pos
}

// TranspileHTTPPackage 扫描 main 包并生成 main.cpp / CMakeLists.txt；返回路由数。
func TranspileHTTPPackage(project *Project, module, outDir string) (int, error) {
	prog, err := scanHTTPProgram(project)
	if err != nil {
		return 0, err
	}
	files := map[string]string{
		"main.cpp":       buildHTTPMain(project, prog),
		"CMakeLists.txt": buildHTTPCMake(module),
	}
	if err := os.MkdirAll(outDir, 0o755); err != nil {
		return 0, fmt.Errorf("创建输出目录 %s 失败: %w", outDir, err)
	}
	for name, content := range files {
		if err := os.WriteFile(filepath.Join(outDir, name), []byte(content), 0o644); err != nil {
			return 0, fmt.Errorf("写入 %s 失败: %w", name, err)
		}
	}
	return len(prog.Routes), nil
}

func scanHTTPProgram(project *Project) (*httpProgram, error) {
	prog := &httpProgram{}
	var mainDecl *ast.FuncDecl
	for _, f := range project.Files {
		for _, decl := range f.Decls {
			d, ok := decl.(*ast.FuncDecl)
			if !ok || d.Recv != nil {
				continue
			}
			if d.Name.Name == "main" {
				mainDecl = d
			}
		}
	}
	if mainDecl == nil || mainDecl.Body == nil {
		return nil, fmt.Errorf("%s: 缺少 func main", project.ImportPath)
	}
	prog.Pos = posOf(project.Fset, project.SrcDir, mainDecl.Pos())

	for _, st := range mainDecl.Body.List {
		exprStmt, ok := st.(*ast.ExprStmt)
		if !ok {
			return nil, unsupported(posOf(project.Fset, project.SrcDir, st.Pos()), "http 模式下 main 只允许 http.HandleFunc / http.ListenAndServe 语句")
		}
		call, ok := exprStmt.X.(*ast.CallExpr)
		if !ok {
			return nil, unsupported(posOf(project.Fset, project.SrcDir, st.Pos()), "http 模式下 main 只允许函数调用语句")
		}
		sel, ok := call.Fun.(*ast.SelectorExpr)
		if !ok {
			return nil, unsupported(posOf(project.Fset, project.SrcDir, call.Pos()), "http 模式下只允许 http.* 调用")
		}
		pkgIdent, ok := sel.X.(*ast.Ident)
		if !ok || pkgIdent.Name != "http" {
			return nil, unsupported(posOf(project.Fset, project.SrcDir, call.Pos()), "http 模式下只允许 http.* 调用（包别名暂不支持）")
		}
		at := posOf(project.Fset, project.SrcDir, call.Pos())
		switch sel.Sel.Name {
		case "HandleFunc":
			if len(call.Args) != 2 {
				return nil, unsupported(at, "http.HandleFunc 需要 2 个参数")
			}
			pattern, err := stringLit(call.Args[0])
			if err != nil {
				return nil, unsupported(at, "http.HandleFunc 的 pattern 必须是字符串字面量")
			}
			lit, ok := call.Args[1].(*ast.FuncLit)
			if !ok {
				return nil, unsupported(at, "http.HandleFunc 的 handler 必须是函数字面量（Phase D 限制）")
			}
			body, err := scanHandlerBody(project, lit)
			if err != nil {
				return nil, err
			}
			prog.Routes = append(prog.Routes, httpRoutePattern{Pattern: pattern, Body: body, Pos: at})
		case "ListenAndServe":
			if len(call.Args) != 2 {
				return nil, unsupported(at, "http.ListenAndServe 需要 2 个参数")
			}
			addr, err := stringLit(call.Args[0])
			if err != nil {
				return nil, unsupported(at, "http.ListenAndServe 的地址必须是字符串字面量")
			}
			host, port, err := splitListenAddr(addr)
			if err != nil {
				return nil, unsupported(at, "http.ListenAndServe 地址 %q: %v", addr, err)
			}
			prog.Host, prog.Port = host, port
		default:
			return nil, unsupported(at, "http.%s（Phase D 只支持 HandleFunc / ListenAndServe）", sel.Sel.Name)
		}
	}
	if len(prog.Routes) == 0 {
		return nil, unsupported(prog.Pos, "http 模式要求至少一个 http.HandleFunc")
	}
	if prog.Port == 0 {
		return nil, unsupported(prog.Pos, "http 模式要求 http.ListenAndServe 指定端口")
	}
	return prog, nil
}

// scanHandlerBody 从 handler 里提取响应体（fmt.Fprint / fmt.Fprintf / w.Write([]byte)）。
func scanHandlerBody(project *Project, lit *ast.FuncLit) (string, error) {
	at := posOf(project.Fset, project.SrcDir, lit.Pos())
	if lit.Type.Params == nil || len(lit.Type.Params.List) != 2 {
		return "", unsupported(at, "http handler 必须是 func(w, r)")
	}
	if len(lit.Body.List) != 1 {
		return "", unsupported(at, "http handler 只支持单条响应写入语句（Phase D 限制）")
	}
	st, ok := lit.Body.List[0].(*ast.ExprStmt)
	if !ok {
		return "", unsupported(posOf(project.Fset, project.SrcDir, lit.Body.List[0].Pos()), "http handler 只支持响应写入语句")
	}
	call, ok := st.X.(*ast.CallExpr)
	if !ok {
		return "", unsupported(posOf(project.Fset, project.SrcDir, st.Pos()), "http handler 只支持函数调用")
	}
	sel, ok := call.Fun.(*ast.SelectorExpr)
	if !ok {
		return "", unsupported(posOf(project.Fset, project.SrcDir, call.Pos()), "http handler 只支持 fmt.Fprint / w.Write")
	}
	switch sel.Sel.Name {
	case "Fprint", "Fprintf":
		if len(call.Args) < 2 {
			return "", unsupported(posOf(project.Fset, project.SrcDir, call.Pos()), "fmt.Fprint 缺少响应体参数")
		}
		return stringLit(call.Args[1])
	case "Write":
		if len(call.Args) != 1 {
			return "", unsupported(posOf(project.Fset, project.SrcDir, call.Pos()), "w.Write 需要 1 个参数")
		}
		conv, ok := call.Args[0].(*ast.CallExpr)
		if !ok || len(conv.Args) != 1 {
			return "", unsupported(posOf(project.Fset, project.SrcDir, call.Pos()), "w.Write 只支持 []byte(\"...\") 字面量")
		}
		return stringLit(conv.Args[0])
	default:
		return "", unsupported(posOf(project.Fset, project.SrcDir, call.Pos()), "http handler 不支持 %s（Phase D 只支持 fmt.Fprint / w.Write）", sel.Sel.Name)
	}
}

func stringLit(e ast.Expr) (string, error) {
	lit, ok := e.(*ast.BasicLit)
	if !ok || lit.Kind != token.STRING {
		return "", fmt.Errorf("不是字符串字面量")
	}
	return strconv.Unquote(lit.Value)
}

// splitListenAddr 解析 ":30010" / "127.0.0.1:30010" / "[::1]:30010"。
func splitListenAddr(addr string) (string, int, error) {
	idx := strings.LastIndex(addr, ":")
	if idx < 0 {
		return "", 0, fmt.Errorf("缺少端口")
	}
	host := strings.TrimSpace(addr[:idx])
	portStr := addr[idx+1:]
	port, err := strconv.Atoi(portStr)
	if err != nil || port <= 0 || port > 65535 {
		return "", 0, fmt.Errorf("端口 %q 非法", portStr)
	}
	if host == "" {
		host = "0.0.0.0"
	}
	host = strings.Trim(host, "[]")
	return host, port, nil
}

func buildHTTPMain(project *Project, prog *httpProgram) string {
	var b strings.Builder
	fmt.Fprintf(&b, "// 由 tools/go2cpp-transpile 生成（net/http -> bento HttpServer），请勿手改。\n")
	fmt.Fprintf(&b, "// 源包: %s\n", project.ImportPath)
	fmt.Fprintf(&b, "#include \"go2cpp/bento/net/http_server.hpp\"\n")
	fmt.Fprintf(&b, "#include \"go2cpp/network/http.hpp\"\n\n")
	fmt.Fprintf(&b, "#include <chrono>\n#include <csignal>\n#include <iostream>\n#include <string>\n#include <thread>\n\n")
	fmt.Fprintf(&b, "namespace {\nvolatile std::sig_atomic_t g_stop = 0;\nvoid on_signal(int) { g_stop = 1; }\n}  // namespace\n\n")
	fmt.Fprintf(&b, "int main() {\n")
	fmt.Fprintf(&b, "  go2cpp::bento::HttpServer server;\n")
	for i, r := range prog.Routes {
		body, err := cppStringLiteral(strconv.Quote(r.Body))
		if err != nil {
			body = `""`
		}
		fmt.Fprintf(&b, "  auto handler_%d = [](const go2cpp::http::Request&) {\n", i)
		fmt.Fprintf(&b, "    go2cpp::http::Response resp;\n")
		fmt.Fprintf(&b, "    resp.status = go2cpp::http::Status::OK;\n")
		fmt.Fprintf(&b, "    resp.header.set(\"Content-Type\", \"text/plain; charset=utf-8\");\n")
		fmt.Fprintf(&b, "    resp.body = %s;\n", body)
		fmt.Fprintf(&b, "    return resp;\n")
		fmt.Fprintf(&b, "  };\n")
		fmt.Fprintf(&b, "  server.Route(go2cpp::http::Method::Get, %s, handler_%d);\n", strconv.Quote(r.Pattern), i)
		fmt.Fprintf(&b, "  server.Route(go2cpp::http::Method::Post, %s, handler_%d);\n", strconv.Quote(r.Pattern), i)
	}
	fmt.Fprintf(&b, "  auto listen_result = server.Listen(%s, %d);\n", strconv.Quote(prog.Host), prog.Port)
	fmt.Fprintf(&b, "  if (!listen_result.ok()) {\n")
	fmt.Fprintf(&b, "    std::cerr << \"listen failed: \" << listen_result.message << std::endl;\n")
	fmt.Fprintf(&b, "    return 1;\n  }\n")
	fmt.Fprintf(&b, "  auto start_result = server.Start();\n")
	fmt.Fprintf(&b, "  if (!start_result.ok()) {\n")
	fmt.Fprintf(&b, "    std::cerr << \"start failed: \" << start_result.message << std::endl;\n")
	fmt.Fprintf(&b, "    return 1;\n  }\n")
	fmt.Fprintf(&b, "  std::cout << \"listening on \" << server.LocalAddress() << std::endl;\n")
	fmt.Fprintf(&b, "  std::signal(SIGINT, on_signal);\n  std::signal(SIGTERM, on_signal);\n")
	fmt.Fprintf(&b, "  while (!g_stop) {\n    std::this_thread::sleep_for(std::chrono::milliseconds(50));\n  }\n")
	fmt.Fprintf(&b, "  server.Stop();\n  return 0;\n}\n")
	return b.String()
}

func buildHTTPCMake(module string) string {
	var b strings.Builder
	fmt.Fprintf(&b, "# 由 tools/go2cpp-transpile 生成（net/http，CMake >= 3.20）。\n")
	fmt.Fprintf(&b, "cmake_minimum_required(VERSION 3.20)\nproject(go2cpp_http LANGUAGES CXX)\n\n")
	fmt.Fprintf(&b, "set(CMAKE_CXX_STANDARD 20)\nset(CMAKE_CXX_STANDARD_REQUIRED ON)\nset(CMAKE_CXX_EXTENSIONS OFF)\n\n")
	fmt.Fprintf(&b, "set(GO2CPP_ROOT \"$ENV{GO2CPP_ROOT}\" CACHE PATH \"Go2Cpp 仓库根目录\")\n")
	fmt.Fprintf(&b, "set(GO2CPP_BUILD_DIR \"$ENV{GO2CPP_BUILD_DIR}\" CACHE PATH \"含 libgo2cpp_*.so/.a 的构建目录\")\n\n")
	fmt.Fprintf(&b, "add_executable(go2cpp_http main.cpp)\n")
	fmt.Fprintf(&b, "target_include_directories(go2cpp_http PRIVATE \"${GO2CPP_ROOT}/include\")\n\n")
	fmt.Fprintf(&b, "if(GO2CPP_BUILD_DIR)\n")
	fmt.Fprintf(&b, "  target_link_directories(go2cpp_http PRIVATE \"${GO2CPP_BUILD_DIR}\")\n")
	fmt.Fprintf(&b, "  target_link_libraries(go2cpp_http PRIVATE\n")
	fmt.Fprintf(&b, "    go2cpp_bento_http go2cpp_bento go2cpp_bento_error\n")
	fmt.Fprintf(&b, "    go2cpp_network go2cpp_scheduler go2cpp_fiber go2cpp_io go2cpp_channel\n")
	fmt.Fprintf(&b, "    go2cpp_context go2cpp_error go2cpp_log go2cpp_config go2cpp_hash\n")
	fmt.Fprintf(&b, "    go2cpp_sync go2cpp_platform go2cpp_net_addr go2cpp_hook pthread)\n")
	fmt.Fprintf(&b, "  set_target_properties(go2cpp_http PROPERTIES\n")
	fmt.Fprintf(&b, "    BUILD_RPATH \"${GO2CPP_BUILD_DIR}\"\n    INSTALL_RPATH \"${GO2CPP_BUILD_DIR}\")\n")
	fmt.Fprintf(&b, "endif()\n")
	return b.String()
}
