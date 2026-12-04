#pragma once

/**
 * @file http_server.hpp
 * @brief 单文件最小 HTTP/1.1 服务器（GET/HEAD，短连接，线程隔离）。
 *
 * @details 为什么不用基座的 bento HttpServer：
 *          - demo 04 的依赖面刻意压到最小（只链接 go2cpp_p2p），这样 P2P
 *            的 socket/poll 行为不会被 runtime hook 干扰；
 *          - 演示只需要 5 个只读/触发端点 + 一个内嵌 HTML，不需要路由树、
 *            keep-alive、chunked、TLS；
 *          - 自带的 accept 循环会把每个连接丢进独立线程，某个慢请求
 *            （例如公网 TCP 探测 2s）不会阻塞 500ms 轮询。
 *
 *          安全边界：
 *          - 只解析请求行与少量头，不解析 body；`Content-Length > 0` 的
 *            非 GET/HEAD 请求直接 405/413；
 *          - 请求行上限 16 KiB，超时 5 s；
 *          - 响应统一 `Connection: close`，不做 keep-alive，避免半关闭状态；
 *          - 路径中的 `%XX` 会解码后再交给 handler（仅用于 API 参数）。
 *
 * @author go2cpp demo suite
 * @date 2026-12-04
 * @copyright MIT License
 */

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace demo04 {

struct HttpRequest {
    std::string method;
    std::string path;   ///< 已去掉 query，已 URL 解码。
    std::string query;  ///< 原始 query（未解码），交给 QueryParam 处理。
    std::string version;
};

struct HttpResponse {
    int status = 200;
    std::string content_type = "application/json; charset=utf-8";
    std::string body;
    std::string extra_headers;
};

using HttpHandler = std::function<HttpResponse(const HttpRequest&)>;

/// 从 query string 取参数（支持 `a=1&b=2`，自动 URL 解码，空值返回空串）。
std::string QueryParam(const std::string& query, const std::string& name);

/// URL 百分号解码；非法 `%` 序列原样保留。
std::string UrlDecode(const std::string& text);

/// 标准 HTTP 原因短语。
const char* HttpStatusText(int status);

class HttpServer {
public:
    HttpServer(std::string host, std::uint16_t port, HttpHandler handler);
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    /// 创建 socket、bind、listen 并启动 accept 线程。
    bool Start(std::string* error = nullptr);

    /// 关闭监听 socket 并 join accept 线程；可重复调用。
    void Stop();

    bool running() const noexcept { return m_running.load(); }
    std::uint16_t port() const noexcept { return m_port; }
    std::string endpoint() const;

private:
    void AcceptLoop();
    void ServeClient(int fd);
    HttpResponse Dispatch(const HttpRequest& request);
    void SendAll(int fd, const std::string& data);

    std::string m_host;
    std::uint16_t m_port = 0;
    HttpHandler m_handler;
    int m_listen_fd = -1;
    std::atomic<bool> m_running{false};
    std::thread m_accept_thread;
    std::mutex m_client_mutex;
    std::condition_variable m_client_cv;
    int m_active_clients = 0;
};

}  // namespace demo04
