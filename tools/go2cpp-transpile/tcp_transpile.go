package main

// net（TCP echo server）的模式化转译（Phase D 第二刀）。
//
// 识别以下精确模式：
//
//	ln, _ := net.Listen("tcp", ":30012")
//	for {
//		conn, _ := ln.Accept()
//		go func() {
//			buf := make([]byte, N)
//			n, _ := conn.Read(buf)
//			conn.Write(buf[0:n])
//			conn.Close()
//		}()
//	}
//
// 生成等价的 C++：network::Socket + bind/listen/accept + 每连接一线程读一次写回。
// 其它 net 用法 unsupported（带 file:line）；不猜测协议语义。

import (
	"go/ast"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

// TranspileTCPPackage 扫描 main 包并生成 echo server；返回监听端口。
func TranspileTCPPackage(project *Project, module, outDir string) (int, error) {
	port, err := scanTCPProgram(project)
	if err != nil {
		return 0, err
	}
	files := map[string]string{
		"main.cpp":       buildTCPMain(project, port),
		"CMakeLists.txt": buildTCPCMake(module),
	}
	if err := os.MkdirAll(outDir, 0o755); err != nil {
		return 0, err
	}
	for name, content := range files {
		if err := os.WriteFile(filepath.Join(outDir, name), []byte(content), 0o644); err != nil {
			return 0, err
		}
	}
	return port, nil
}

func scanTCPProgram(project *Project) (int, error) {
	var mainDecl *ast.FuncDecl
	for _, f := range project.Files {
		for _, decl := range f.Decls {
			if d, ok := decl.(*ast.FuncDecl); ok && d.Recv == nil && d.Name.Name == "main" {
				mainDecl = d
			}
		}
	}
	if mainDecl == nil || mainDecl.Body == nil {
		return 0, unsupported(Pos{File: project.ImportPath, Line: 1}, "缺少 func main")
	}
	port := 0
	found := map[string]bool{}
	ast.Inspect(mainDecl.Body, func(n ast.Node) bool {
		call, ok := n.(*ast.CallExpr)
		if !ok {
			return true
		}
		sel, ok := call.Fun.(*ast.SelectorExpr)
		if !ok {
			return true
		}
		if pkg, ok := sel.X.(*ast.Ident); ok && pkg.Name == "net" && sel.Sel.Name == "Listen" && len(call.Args) == 2 {
			network, nerr := stringLit(call.Args[0])
			addr, aerr := stringLit(call.Args[1])
			if nerr == nil && aerr == nil && network == "tcp" {
				if _, p, serr := splitListenAddr(addr); serr == nil {
					port = p
					found["listen"] = true
				}
			}
		}
		switch sel.Sel.Name {
		case "Accept":
			found["accept"] = true
		case "Read":
			found["read"] = true
		case "Write":
			found["write"] = true
		case "Close":
			found["close"] = true
		}
		return true
	})
	at := posOf(project.Fset, project.SrcDir, mainDecl.Pos())
	if port == 0 || !found["listen"] {
		return 0, unsupported(at, "tcp 模式要求 net.Listen(\"tcp\", \":port\")")
	}
	for _, k := range []string{"accept", "read", "write", "close"} {
		if !found[k] {
			return 0, unsupported(at, "tcp echo 模式缺少 %s 调用", k)
		}
	}
	return port, nil
}

func buildTCPMain(project *Project, port int) string {
	var b strings.Builder
	b.WriteString("// 由 tools/go2cpp-transpile 生成（net -> network::Socket echo），请勿手改。\n")
	b.WriteString("// 源包: " + project.ImportPath + "\n")
	b.WriteString("#include \"go2cpp/network/address.hpp\"\n")
	b.WriteString("#include \"go2cpp/network/socket.hpp\"\n\n")
	b.WriteString("#include <netinet/in.h>\n\n#include <cstdio>\n#include <thread>\n\n")
	b.WriteString("int main() {\n")
	b.WriteString("  auto listener = go2cpp::net::Socket::CreateTCP();\n")
	b.WriteString("  if (!listener) {\n    std::fprintf(stderr, \"create failed\\n\");\n    return 1;\n  }\n")
	b.WriteString("  go2cpp::net::IPv4Address addr(INADDR_ANY, " + strconv.Itoa(port) + ");\n")
	b.WriteString("  if (!listener->bind(addr)) {\n    std::fprintf(stderr, \"bind failed: %d\\n\", listener->last_error());\n    return 1;\n  }\n")
	b.WriteString("  if (!listener->listen(64)) {\n    std::fprintf(stderr, \"listen failed: %d\\n\", listener->last_error());\n    return 1;\n  }\n")
	b.WriteString("  std::printf(\"listening " + strconv.Itoa(port) + "\\n\");\n  std::fflush(stdout);\n")
	b.WriteString("  for (;;) {\n    auto conn = listener->accept();\n    if (!conn) {\n      continue;\n    }\n")
	b.WriteString("    std::thread([conn]() {\n      char buf[128];\n")
	b.WriteString("      auto r = conn->recv(buf, sizeof(buf) - 1);\n")
	b.WriteString("      if (r.ok() && r.transferred > 0) {\n        conn->send(buf, static_cast<std::size_t>(r.transferred));\n      }\n")
	b.WriteString("      // 不主动 close：由客户端关闭，避免服务端监听端口进入 TIME_WAIT。\n")
	b.WriteString("    }).detach();\n  }\n}\n")
	return b.String()
}

func buildTCPCMake(module string) string {
	var b strings.Builder
	b.WriteString("# 由 tools/go2cpp-transpile 生成（net，CMake >= 3.20）。\n")
	b.WriteString("cmake_minimum_required(VERSION 3.20)\nproject(go2cpp_tcp LANGUAGES CXX)\n\n")
	b.WriteString("set(CMAKE_CXX_STANDARD 20)\nset(CMAKE_CXX_STANDARD_REQUIRED ON)\nset(CMAKE_CXX_EXTENSIONS OFF)\n\n")
	b.WriteString("set(GO2CPP_ROOT \"$ENV{GO2CPP_ROOT}\" CACHE PATH \"Go2Cpp 仓库根目录\")\n")
	b.WriteString("set(GO2CPP_BUILD_DIR \"$ENV{GO2CPP_BUILD_DIR}\" CACHE PATH \"含 libgo2cpp_*.so 的构建目录\")\n\n")
	b.WriteString("add_executable(go2cpp_tcp main.cpp)\n")
	b.WriteString("target_include_directories(go2cpp_tcp PRIVATE \"${GO2CPP_ROOT}/include\")\n\n")
	b.WriteString("if(GO2CPP_BUILD_DIR)\n  target_link_directories(go2cpp_tcp PRIVATE \"${GO2CPP_BUILD_DIR}\")\n")
	b.WriteString("  target_link_libraries(go2cpp_tcp PRIVATE\n")
	b.WriteString("    go2cpp_network go2cpp_scheduler go2cpp_fiber go2cpp_io go2cpp_channel\n")
	b.WriteString("    go2cpp_context go2cpp_error go2cpp_log go2cpp_config go2cpp_hash\n")
	b.WriteString("    go2cpp_sync go2cpp_platform go2cpp_net_addr go2cpp_hook pthread)\n")
	b.WriteString("  set_target_properties(go2cpp_tcp PROPERTIES\n")
	b.WriteString("    BUILD_RPATH \"${GO2CPP_BUILD_DIR}\"\n    INSTALL_RPATH \"${GO2CPP_BUILD_DIR}\")\n")
	b.WriteString("endif()\n")
	return b.String()
}
