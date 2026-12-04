/**
 * @file main.cpp
 * @brief demo 03 入口：启动 HTTP 服务（127.0.0.1:30303）与 6 个场景引擎。
 *
 * 用法：
 * ```
 *   ./demo03_media                 # 默认 127.0.0.1:30303
 *   ./demo03_media --port 30303    # 显式端口
 * ```
 * 浏览器打开 http://127.0.0.1:30303/ （公网前缀 /demo/03/ 也可）。
 */
#include "demo_engine.hpp"
#include "http_api.hpp"
#include "json_util.hpp"
#include "web_ui.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "go2cpp/network/http.hpp"
#include "go2cpp/network/socket.hpp"

namespace {

namespace http = go2cpp::http;
namespace net = go2cpp::net;

using namespace std::chrono_literals;

/// @brief 演示端口（固定 30303）。
constexpr std::uint16_t kDefaultPort = 30303;

/// @brief 进程级停止标记。
std::atomic<bool> g_stop{false};

/// @brief 信号处理：只置位，不做 IO。
void OnSignal(int /*signo*/) {
    g_stop.store(true, std::memory_order_relaxed);
}

/// @brief 404 / favicon / 带尾斜杠的公网前缀兜底。
http::Response HandleFallback(const http::Request& request) {
    const std::string path = request.path();
    if (path == "/favicon.ico") {
        http::Response response;
        response.status = http::Status::NoContent;
        return response;
    }
    // Router 会把 `"/demo/03/"` 规范化成 `"/demo/03"`，导致带尾斜杠的公网
    // 访问落到 fallback。这里补一次精确匹配，保证 `/demo/03/` 与首页一致；
    // 页面里 `./api/...` 因此能解析为 `/demo/03/api/...`。
    if (path == "/demo/03/" || path == "/demo/03") {
        return demo03::HtmlResponse(std::string(demo03::IndexHtml()));
    }
    demo03::JsonWriter json;
    json.BeginObject();
    json.Key("ok");
    json.Bool(false);
    json.Key("error");
    json.String("not found: " + path);
    json.EndObject();
    return demo03::JsonResponse(404, json.str());
}

/**
 * @brief 固定 4 worker 的连接池。
 *
 * 与 demo 05 同款：accept 线程只负责入队，worker 各自 `serve_connection`
 * 串行处理一条连接；队列有上限，防止慢客户端把内存打爆。
 */
class ConnectionPool final {
 public:
    ConnectionPool(http::Server* server, int workers) : m_server(server) {
        m_workers.reserve(static_cast<std::size_t>(workers));
        for (int i = 0; i < workers; ++i) {
            m_workers.emplace_back([this] { WorkerLoop(); });
        }
    }

    ~ConnectionPool() { Stop(); }

    ConnectionPool(const ConnectionPool&) = delete;
    ConnectionPool& operator=(const ConnectionPool&) = delete;

    bool Submit(net::Socket::Ptr connection) {
        {
            std::lock_guard<std::mutex> lock(m_mu);
            if (m_stop || m_queue.size() >= 256) {
                return false;
            }
            m_queue.push_back(std::move(connection));
        }
        m_cv.notify_one();
        return true;
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> lock(m_mu);
            if (m_stop) {
                return;
            }
            m_stop = true;
        }
        m_cv.notify_all();
        for (std::thread& worker : m_workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        m_workers.clear();
    }

 private:
    void WorkerLoop() {
        for (;;) {
            net::Socket::Ptr connection;
            {
                std::unique_lock<std::mutex> lock(m_mu);
                m_cv.wait(lock, [this] { return m_stop || !m_queue.empty(); });
                if (m_queue.empty()) {
                    if (m_stop) {
                        return;
                    }
                    continue;
                }
                connection = std::move(m_queue.front());
                m_queue.pop_front();
            }
            if (connection) {
                m_server->serve_connection(std::move(connection), 100);
            }
        }
    }

    http::Server* m_server;
    std::mutex m_mu;
    std::condition_variable m_cv;
    std::deque<net::Socket::Ptr> m_queue;
    std::vector<std::thread> m_workers;
    bool m_stop{false};
};

/// @brief 解析 `--port N`。
std::uint16_t ParsePort(int argc, char** argv) {
    std::uint16_t port = kDefaultPort;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0) {
            const long value = std::strtol(argv[i + 1], nullptr, 10);
            if (value > 0 && value <= 65535) {
                port = static_cast<std::uint16_t>(value);
            }
        }
    }
    return port;
}

}  // namespace

int main(int argc, char** argv) {
    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
#if defined(SIGPIPE)
    std::signal(SIGPIPE, SIG_IGN);
#endif

    const std::uint16_t port = ParsePort(argc, argv);
    auto listener = net::ListenTCP("127.0.0.1", port);
    if (!listener) {
        std::fprintf(stderr,
                     "[demo03] ListenTCP(127.0.0.1:%u) 失败（端口被占用？）\n",
                     static_cast<unsigned>(port));
        return 1;
    }

    demo03::DemoEngine engine;
    http::Server server(listener);
    demo03::RegisterHttpRoutes(server, &engine, "");
    demo03::RegisterHttpRoutes(server, &engine, "/demo/03");
    server.set_fallback(HandleFallback);
    ConnectionPool pool(&server, 4);

    std::printf("============================================================\n");
    std::printf("[demo03] Go2Cpp demo 03 · WebRTC 媒体栈（%u）\n",
                static_cast<unsigned>(port));
    std::printf("[demo03] UI:      http://127.0.0.1:%u/\n", static_cast<unsigned>(port));
    std::printf("[demo03] 公网前缀: http://<host>/demo/03/\n");
    std::printf("[demo03] API:     /api/status /api/run/{id} /api/run-all /api/reset\n");
    std::printf("[demo03] 复用:    src/media/{rtp_packet,rtcp_packet,srtp,srtcp,\n");
    std::printf("[demo03]                    jitter_buffer,rtx,twcc,gcc_controller,pacer,\n");
    std::printf("[demo03]                    codec,codec_delta,frame}.cpp\n");
    std::printf("[demo03] Ctrl+C 停止\n");
    std::printf("============================================================\n");
    std::fflush(stdout);

    while (!g_stop.load(std::memory_order_relaxed)) {
        auto connection = listener->accept(200ms);
        if (!connection) {
            continue;
        }
        if (!pool.Submit(std::move(connection))) {
            std::fprintf(stderr, "[demo03] 连接队列已满，拒绝一个连接\n");
        }
    }

    pool.Stop();
    engine.RequestStop();
    std::printf("[demo03] 已停止\n");
    return 0;
}
