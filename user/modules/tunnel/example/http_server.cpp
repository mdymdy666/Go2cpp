// tunnel 集成示例：用 go2cpp::http 起一个最小本地 HTTP 服务。
//
// 端点：
//   GET  /health  -> 200 JSON {"status":"ok",...}
//   GET  /hello   -> 200 text/plain
//   POST /echo    -> 200，原样回显请求体
//   GET  /        -> 200，端点清单（方便 run_pair.py --local 探测）
//
// 用 net::ListenTCP + http::Server 的 accept 循环；每条连接一个线程，
// 连接内 keep-alive 由 http::Server::serve_connection 处理。只依赖项目
// 的 go2cpp_network 库，不额外引入第三方依赖。
//
// 用法：./tunnel-example-http [--host 127.0.0.1] [--port 0]
// 端口 0 表示由内核分配；启动后打印一行 `LISTEN <host>:<port>`。

#include "go2cpp/network/http.hpp"
#include "go2cpp/network/socket.hpp"

#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace {

volatile std::sig_atomic_t g_stop = 0;

void HandleSignal(int) { g_stop = 1; }

go2cpp::http::Response MakeResponse(go2cpp::http::Status status,
                                    std::string body,
                                    std::string content_type) {
    go2cpp::http::Response response;
    response.status = status;
    response.header.set("Content-Type", std::move(content_type));
    response.header.set("Cache-Control", "no-store");
    response.body = std::move(body);
    return response;
}

go2cpp::http::Response Health(const go2cpp::http::Request&) {
    return MakeResponse(
        go2cpp::http::Status::OK,
        R"({"status":"ok","service":"tunnel-example","endpoints":["/health","/hello","POST /echo"]})"
        "\n",
        "application/json; charset=utf-8");
}

go2cpp::http::Response Hello(const go2cpp::http::Request&) {
    return MakeResponse(go2cpp::http::Status::OK,
                        "hello from go2cpp::http via tunnel\n",
                        "text/plain; charset=utf-8");
}

go2cpp::http::Response Echo(const go2cpp::http::Request& request) {
    auto response = MakeResponse(go2cpp::http::Status::OK, request.body,
                                 "application/octet-stream");
    response.header.set("X-Tunnel-Example", "echo");
    return response;
}

go2cpp::http::Response Index(const go2cpp::http::Request&) {
    return MakeResponse(go2cpp::http::Status::OK,
                        "tunnel example server\n"
                        "GET /health\nGET /hello\nPOST /echo\n",
                        "text/plain; charset=utf-8");
}

bool ParsePort(const std::string& text, std::uint16_t* port) {
    char* end = nullptr;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0' || value < 0 || value > 65535) {
        return false;
    }
    *port = static_cast<std::uint16_t>(value);
    return true;
}

void PrintUsage(const char* program) {
    std::cout << "用法: " << program << " [--host 127.0.0.1] [--port 0]\n"
              << "  --host <addr>  监听地址，默认 127.0.0.1\n"
              << "  --port <n>     监听端口（0 = 内核分配），默认 0\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::string host = "127.0.0.1";
    std::uint16_t port = 0;
    for (int index = 1; index < argc; ++index) {
        const std::string arg = argv[index];
        if (arg == "-h" || arg == "--help") {
            PrintUsage(argv[0]);
            return 0;
        }
        if (arg == "--host" && index + 1 < argc) {
            host = argv[++index];
            continue;
        }
        if (arg == "--port" && index + 1 < argc) {
            if (!ParsePort(argv[++index], &port)) {
                std::cerr << "端口非法: " << argv[index] << "（期望 0..65535）\n";
                return 2;
            }
            continue;
        }
        std::cerr << "未知参数: " << arg << "\n";
        PrintUsage(argv[0]);
        return 2;
    }

    auto listener = go2cpp::net::ListenTCP(host, port);
    if (!listener) {
        std::cerr << "监听失败: " << host << ":" << port
                  << "（端口被占用或无权限）\n";
        return 1;
    }
    const auto address =
        std::dynamic_pointer_cast<go2cpp::net::IPAddress>(listener->local_address());
    if (!address) {
        std::cerr << "无法获取监听端口\n";
        return 1;
    }

    auto server = std::make_shared<go2cpp::http::Server>(listener);
    server->route(go2cpp::http::Method::Get, "/", Index);
    server->route(go2cpp::http::Method::Get, "/health", Health);
    server->route(go2cpp::http::Method::Get, "/hello", Hello);
    server->route(go2cpp::http::Method::Post, "/echo", Echo);
    server->set_fallback([](const go2cpp::http::Request& request) {
        return MakeResponse(go2cpp::http::Status::NotFound,
                            "404 not found: " + request.path() + "\n",
                            "text/plain; charset=utf-8");
    });

    std::signal(SIGINT, HandleSignal);
    std::signal(SIGTERM, HandleSignal);

    std::mutex workers_mutex;
    std::condition_variable workers_done;
    std::size_t workers = 0;
    std::thread accept_thread([&]() {
        while (g_stop == 0) {
            auto connection = listener->accept(std::chrono::milliseconds(100));
            if (!connection) {
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(workers_mutex);
                ++workers;
            }
            try {
                std::thread([server, connection, &workers, &workers_mutex,
                             &workers_done]() {
                    server->serve_connection(connection, 100);
                    (void)connection->close();
                    {
                        std::lock_guard<std::mutex> lock(workers_mutex);
                        --workers;
                    }
                    workers_done.notify_all();
                }).detach();
            } catch (const std::exception& error) {
                std::cerr << "创建连接线程失败: " << error.what() << "\n";
                (void)connection->close();
                std::lock_guard<std::mutex> lock(workers_mutex);
                --workers;
            }
        }
    });

    std::cout << "LISTEN " << host << ":" << address->port() << std::endl;
    std::cout << "[example] GET /health | GET /hello | POST /echo" << std::endl;

    while (g_stop == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    (void)listener->close();
    if (accept_thread.joinable()) {
        accept_thread.join();
    }
    bool drained = false;
    {
        std::unique_lock<std::mutex> lock(workers_mutex);
        drained = workers_done.wait_for(lock, std::chrono::seconds(5), [&]() {
            return workers == 0;
        });
    }
    if (!drained) {
        std::cerr << "[example] 仍有连接未退出，直接结束进程\n";
        std::_Exit(0);
    }
    return 0;
}
