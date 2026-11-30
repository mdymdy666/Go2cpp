package main

// net TCP 客户端模式化转译（Phase D 第四刀）：
//
//	conn, _ := net.Dial("tcp", "127.0.0.1:30012")
//	conn.Write([]byte("ping-tcp"))
//	n, _ := conn.Read(buf)
//	println(string(buf[0:n]))
//	conn.Close()
//
// -> network::Socket::CreateTCP / connect / send / recv / close。

import (
	"go/ast"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

type tcpClientPattern struct {
	Host string
	Port int
	Msg  string
}

// scanTCPClient 识别 net.Dial("tcp", addr) + conn.Write([]byte("msg"))。
func scanTCPClient(project *Project) (tcpClientPattern, bool) {
	pat := tcpClientPattern{}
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
			if ok && pkg.Name == "net" && sel.Sel.Name == "Dial" && len(call.Args) == 2 {
				network, nerr := stringLit(call.Args[0])
				addr, aerr := stringLit(call.Args[1])
				if nerr == nil && aerr == nil && network == "tcp" {
					host, port, serr := splitDialAddr(addr)
					if serr == nil {
						pat.Host, pat.Port = host, port
						found = true
					}
				}
			}
			if sel.Sel.Name == "Write" && len(call.Args) == 1 {
				if conv, ok := call.Args[0].(*ast.CallExpr); ok && len(conv.Args) == 1 {
					if msg, err := stringLit(conv.Args[0]); err == nil {
						pat.Msg = msg
					}
				}
			}
			return true
		})
	}
	if pat.Msg == "" {
		pat.Msg = "ping-tcp"
	}
	return pat, found
}

// splitDialAddr 解析 "host:port"。
func splitDialAddr(addr string) (string, int, error) {
	idx := strings.LastIndex(addr, ":")
	if idx <= 0 {
		return "", 0, &addrError{addr}
	}
	port, err := strconv.Atoi(addr[idx+1:])
	if err != nil || port <= 0 || port > 65535 {
		return "", 0, &addrError{addr}
	}
	return addr[:idx], port, nil
}

type addrError struct{ addr string }

func (e *addrError) Error() string { return "地址非法: " + e.addr }

// EmitTCPClient 生成 TCP echo 客户端程序。
func EmitTCPClient(project *Project, pat tcpClientPattern, outDir string) error {
	var b strings.Builder
	b.WriteString("// 由 tools/go2cpp-transpile 生成（net.Dial -> Socket::connect），请勿手改。\n")
	b.WriteString("// 源包: " + project.ImportPath + "\n")
	b.WriteString("#include \"go2cpp/network/address.hpp\"\n")
	b.WriteString("#include \"go2cpp/network/socket.hpp\"\n\n")
	b.WriteString("#include <arpa/inet.h>\n\n#include <cstdio>\n#include <cstring>\n\n")
	b.WriteString("int main() {\n")
	b.WriteString("  auto conn = go2cpp::net::Socket::CreateTCP();\n")
	b.WriteString("  if (!conn) {\n    std::fprintf(stderr, \"create failed\\n\");\n    return 1;\n  }\n")
	b.WriteString("  go2cpp::net::IPv4Address addr(inet_addr(" + strconv.Quote(pat.Host) + "), " + strconv.Itoa(pat.Port) + ");\n")
	b.WriteString("  if (!conn->connect(addr)) {\n    std::fprintf(stderr, \"connect failed: %d\\n\", conn->last_error());\n    return 1;\n  }\n")
	b.WriteString("  const char msg[] = " + strconv.Quote(pat.Msg) + ";\n")
	b.WriteString("  conn->send(msg, sizeof(msg) - 1);\n")
	b.WriteString("  char buf[128];\n")
	b.WriteString("  auto r = conn->recv(buf, sizeof(buf) - 1);\n")
	b.WriteString("  if (r.ok() && r.transferred > 0) {\n")
	b.WriteString("    std::fwrite(buf, 1, static_cast<std::size_t>(r.transferred), stdout);\n")
	b.WriteString("    std::fputc('\\n', stdout);\n")
	b.WriteString("  } else {\n    std::fprintf(stderr, \"recv failed\\n\");\n    return 1;\n  }\n")
	b.WriteString("  conn->close();\n  return 0;\n}\n")

	files := map[string]string{
		"main.cpp": b.String(),
		"CMakeLists.txt": "# 由 tools/go2cpp-transpile 生成（tcp 客户端）。\n" +
			"cmake_minimum_required(VERSION 3.20)\nproject(go2cpp_tcp_client LANGUAGES CXX)\n" +
			"set(CMAKE_CXX_STANDARD 20)\nset(CMAKE_CXX_STANDARD_REQUIRED ON)\n\n" +
			"set(GO2CPP_ROOT \"$ENV{GO2CPP_ROOT}\" CACHE PATH \"Go2Cpp 仓库根目录\")\n" +
			"set(GO2CPP_BUILD_DIR \"$ENV{GO2CPP_BUILD_DIR}\" CACHE PATH \"运行时库目录\")\n\n" +
			"add_executable(go2cpp_tcp_client main.cpp)\n" +
			"target_include_directories(go2cpp_tcp_client PRIVATE \"${GO2CPP_ROOT}/include\")\n" +
			"if(GO2CPP_BUILD_DIR)\n" +
			"  target_link_directories(go2cpp_tcp_client PRIVATE \"${GO2CPP_BUILD_DIR}\")\n" +
			"  target_link_libraries(go2cpp_tcp_client PRIVATE\n" +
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
