/**
 * @file main.cpp
 * @brief demo 06 进程入口：监听 30306，accept 连接并分发给固定 worker 池。
 *
 * ## 为什么需要连接池
 * 基座 `http::Server::serve_connection()` 的契约是「一条连接只在一个
 * Fiber/线程中串行处理」。这里用 1 个 accept 线程 + 4 个 worker 线程：
 * accept 到的 `net::Socket::Ptr` 投递到队列，worker 各自调用
 * `serve_connection()`，因此浏览器的 keep-alive 连接与压测日志 API 可以
 * 并发处理，而每条连接内部仍是串行语义。
 *
 * ## 退出
 * SIGINT/SIGTERM 只置 `g_stop`；accept 循环退出后停止 worker、等待正在
 * 跑的基准线程（最多 2s）再返回，避免后台线程访问已析构的静态状态。
 */

#include "common.hpp"
#include "handlers.hpp"

#include "go2cpp/network/http.hpp"
#include "go2cpp/network/socket.hpp"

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

namespace {

namespace http = go2cpp::http;
namespace net = go2cpp::net;

using namespace std::chrono_literals;

/// @brief 信号处理：只置原子标记，不做任何 IO。
void OnSignal(int /*signo*/) { demo06::g_stop.store(true, std::memory_order_relaxed); }

/**
 * @brief 极简连接池：accept 线程投递，N 个 worker 各跑 serve_connection。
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

    /// @brief 投递一条已 accept 的连接；池已停止时返回 false。
    bool Submit(net::Socket::Ptr connection) {
        {
            std::lock_guard<std::mutex> lock(m_mu);
            if (m_stop) {
                return false;
            }
            m_queue.push_back(std::move(connection));
        }
        m_cv.notify_one();
        return true;
    }

    /// @brief 停止：唤醒 worker、处理完队列后 join。
    void Stop() {
        {
            std::lock_guard<std::mutex> lock(m_mu);
            m_stop = true;
        }
        m_cv.notify_all();
        for (auto& worker : m_workers) {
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
                // 一条连接只在一个 worker 线程里串行处理，符合 Server 契约。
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

}  // namespace

int main(int argc, char** argv) {
    std::uint16_t port = demo06::kPort;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0) {
            const long value = std::strtol(argv[i + 1], nullptr, 10);
            if (value > 0 && value <= 65535) {
                port = static_cast<std::uint16_t>(value);
            }
        }
    }

    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
#if defined(SIGPIPE)
    std::signal(SIGPIPE, SIG_IGN);
#endif

    auto listener = net::ListenTCP("127.0.0.1", port);
    if (!listener) {
        std::fprintf(stderr,
                     "[demo06] ListenTCP(127.0.0.1:%u) 失败（端口被占？）\n",
                     static_cast<unsigned>(port));
        return 1;
    }

    http::Server server(listener);
    demo06::RegisterRoutes(server);
    ConnectionPool pool(&server, 4);

    std::printf("[demo06] 网络 + 存储演示台已启动\n");
    std::printf("[demo06] UI:     http://127.0.0.1:%u/\n",
                static_cast<unsigned>(port));
    std::printf("[demo06] 健康检查: http://127.0.0.1:%u/healthz\n",
                static_cast<unsigned>(port));
    std::printf("[demo06] 默认压测目标: %s（只读 GET）\n",
                demo06::kDefaultTarget);
    std::printf("[demo06] Ctrl+C 停止\n");
    std::fflush(stdout);

    while (!demo06::g_stop.load(std::memory_order_relaxed)) {
        auto connection = listener->accept(200ms);
        if (!connection) {
            continue;
        }
        if (!pool.Submit(std::move(connection))) {
            break;
        }
    }

    pool.Stop();
    // 给 detach 的基准线程一点收尾时间（它们会检查 g_stop）。
    for (int i = 0; i < 100 && demo06::g_busy.load(std::memory_order_relaxed);
         ++i) {
        std::this_thread::sleep_for(20ms);
    }
    std::printf("[demo06] 已停止\n");
    return 0;
}
