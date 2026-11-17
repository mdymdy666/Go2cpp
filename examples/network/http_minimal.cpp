/**
 * @file http_minimal.cpp
 * @brief network 模块最小可运行示例：HTTP/1.1 服务端 + 客户端。
 *
 * ## 为什么需要它
 * `docs/modules/http1.md` 曾引用 `example/network/http_demo.cpp`，但该目录在
 * 真树中不存在（2026-11-17 核实）。本文件补上「10 行内能跑」的入口：
 * 一个进程内起服务端 + 客户端，或分别以 `--server` / `--client` 运行。
 *
 * ## 用法
 * ```
 * # 一体演示（默认）：起服务端，请求 /hello 与 /echo 后退出
 * ./http_minimal
 * # 只起服务端（前台，接受 8 条连接或空闲 5s 后退出）
 * ./http_minimal --server 28080
 * # 指定最多接受 N 条连接
 * ./http_minimal --server 28080 1
 * # 只发客户端请求
 * ./http_minimal --client http://127.0.0.1:28080/hello
 * ```
 *
 * ## 覆盖的公开 API
 * `net::ListenTCP`、`Socket::accept`、`http::Server::{route,serve_connection}`、
 * `http::Get`、`http::Response` 序列化（自动补 Content-Length）。
 * 不覆盖 TLS/HTTP2/WS/SSE —— 它们各有独立示例位置说明（见 README）。
 */

#include "go2cpp/network/http.hpp"
#include "go2cpp/network/socket.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

namespace {

using namespace std::chrono_literals;

constexpr std::uint16_t kDefaultPort = 28080;

/// 服务端路由：GET /hello。
go2cpp::http::Response Hello(const go2cpp::http::Request& request) {
    go2cpp::http::Response response;
    response.status = go2cpp::http::Status::OK;
    response.header.set("Content-Type", "text/plain; charset=utf-8");
    response.body = "hello, " + request.path() + "\n";
    return response;
}

/// 服务端路由：POST /echo，回显请求体。
go2cpp::http::Response Echo(const go2cpp::http::Request& request) {
    go2cpp::http::Response response;
    response.status = go2cpp::http::Status::OK;
    response.header.set("Content-Type", "text/plain; charset=utf-8");
    response.body = request.body;
    return response;
}

/// 解析端口参数；非法返回 kDefaultPort。
std::uint16_t ParsePort(const char* text) {
    if (text == nullptr) {
        return kDefaultPort;
    }
    const long value = std::strtol(text, nullptr, 10);
    if (value <= 0 || value > 65535) {
        return kDefaultPort;
    }
    return static_cast<std::uint16_t>(value);
}

/// 起监听并处理 max_connections 条连接（每条连接串行处理 keep-alive 请求）。
int RunServer(std::uint16_t port, int max_connections) {
    auto listener = go2cpp::net::ListenTCP("127.0.0.1", port);
    if (!listener) {
        std::fprintf(stderr, "listen 127.0.0.1:%u failed\n",
                     static_cast<unsigned>(port));
        return 1;
    }
    go2cpp::http::Server server(listener);
    server.route(go2cpp::http::Method::Get, "/hello", Hello);
    server.route(go2cpp::http::Method::Post, "/echo", Echo);
    std::printf("server listening on http://127.0.0.1:%u\n",
                static_cast<unsigned>(port));

    for (int accepted = 0; accepted < max_connections; ++accepted) {
        // accept 带超时：没有新连接就退出，避免示例永久挂住。
        auto connection = listener->accept(std::chrono::seconds(5));
        if (!connection) {
            std::fprintf(stderr, "accept timeout after %d connection(s)\n", accepted);
            return 0;
        }
        // 所有权移交 serve_connection；参数 100 = 单连接最多 100 个 keep-alive 请求。
        server.serve_connection(std::move(connection), 100);
    }
    return 0;
}
/// 发一次 GET 请求并打印响应。
int RunClient(const std::string& url) {
    const auto result = go2cpp::http::Get(url);
    if (!result.ok()) {
        std::fprintf(stderr, "request failed: error=%d message=%s\n",
                     static_cast<int>(result.error), result.message.c_str());
        return 1;
    }
    std::printf("GET %s -> %d, body=%zu bytes\n%s", url.c_str(),
                static_cast<int>(result.response->status),
                result.response->body.size(), result.response->body.c_str());
    return 0;
}

/// 一体演示：后台线程起服务端，主线程发两个请求。
int RunDemo() {
    std::atomic<bool> started{false};
    std::thread server_thread([&started] {
        started.store(true, std::memory_order_release);
        RunServer(kDefaultPort, 1);
    });
    while (!started.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(10ms);
    }

    const std::string base = "http://127.0.0.1:" + std::to_string(kDefaultPort);
    int rc = 1;
    for (int attempt = 0; attempt < 100; ++attempt) {
        const auto result = go2cpp::http::Get(base + "/hello");
        if (result.ok()) {
            std::printf("server ready after %d attempt(s)\n", attempt + 1);
            std::printf("GET /hello -> %d %s", static_cast<int>(result.response->status),
                        result.response->body.c_str());
            rc = 0;
            break;
        }
        std::this_thread::sleep_for(20ms);
    }
    if (rc != 0) {
        std::fprintf(stderr, "server did not become ready\n");
    }
    server_thread.join();
    return rc;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--server") == 0) {
        const int max_connections = argc >= 4 ? std::atoi(argv[3]) : 8;
        return RunServer(argc >= 3 ? ParsePort(argv[2]) : kDefaultPort,
                         max_connections > 0 ? max_connections : 1);
    }
    if (argc >= 3 && std::strcmp(argv[1], "--client") == 0) {
        return RunClient(argv[2]);
    }
    return RunDemo();
}
