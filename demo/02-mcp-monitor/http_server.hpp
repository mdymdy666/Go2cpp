/**
 * @file http_server.hpp
 * @brief 30302 的 HTTP API + Web UI 服务：accept 线程 + 连接 worker 池。
 *
 * ## 端点
 * | 路径 | 鉴权 | 作用 |
 * |---|---|---|
 * | `GET /` | 否 | 暗色 Web UI（内联 HTML/CSS/JS，无外部依赖） |
 * | `GET /healthz` | 否 | 存活探针 |
 * | `GET /api/status` | 否 | 服务状态（不含 key 明文） |
 * | `POST /api/connect` | key | 用 initialize 校验 key，返回协议握手结果 |
 * | `GET /api/tools` | key | `tools/list` |
 * | `POST /api/call` | key | `tools/call`（JSON body：tool/arguments） |
 * | `GET /api/history` | key | 调用历史（UI 历史表） |
 * | `GET /api/gmp` | key | GMP 摘要（30201 可用时） |
 * | `POST /api/error-demo` | key | 错误演示：-32001 / 未知工具 / 白名单拒绝 |
 * | `GET /api/logs` | key | 审计日志（key 已脱敏） |
 * | `POST /api/reset` | key | 清空历史 |
 *
 * 所有相对路径设计：页面里用 `./api/...`，因此 `/demo/02/` 反向代理下也能工作。
 */

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common.hpp"
#include "mcp_session.hpp"

#include "go2cpp/network/http.hpp"
#include "go2cpp/network/socket.hpp"

namespace demo02 {

/// HTTP 服务配置。
struct HttpServerConfig {
    std::string host{"127.0.0.1"};
    std::uint16_t port{kDefaultPort};
    int workers{6};
};

/**
 * @brief 30302 HTTP 服务。
 *
 * 线程模型：1 个 accept 线程把连接投递给 N 个 worker；每个 worker 串行调用
 * `http::Server::serve_connection`（基座契约：一条连接只在一个线程里处理）。
 * 所有 handler 共享同一个 `McpSession`，会话层内部已加锁。
 */
class HttpApiServer final {
public:
    HttpApiServer(McpSession& session, HttpServerConfig config);
    ~HttpApiServer();

    HttpApiServer(const HttpApiServer&) = delete;
    HttpApiServer& operator=(const HttpApiServer&) = delete;

    /// @brief 绑定端口并启动线程；失败返回 false 并写 error。
    bool Start(std::string& error);

    /// @brief 请求停止（线程安全，可从信号处理外的任意线程调用）。
    void Stop();

    /// @brief 等待线程退出；Stop 后调用。
    void Join();

    /// @brief 实际监听端口。
    std::uint16_t port() const noexcept { return config_.port; }

    /// @brief 是否正在运行。
    bool running() const noexcept { return running_.load(std::memory_order_relaxed); }

private:
    /// accept 循环：200ms 超时轮询，保证 Stop 能及时退出。
    void AcceptLoop();

    /// worker 循环：从队列取连接并 serve。
    void WorkerLoop();

    /// 注册全部路由。
    void RegisterRoutes();

    // ---- handlers ----
    go2cpp::http::Response HandleIndex(const go2cpp::http::Request& request);
    go2cpp::http::Response HandleHealthz(const go2cpp::http::Request& request);
    go2cpp::http::Response HandleStatus(const go2cpp::http::Request& request);
    go2cpp::http::Response HandleConnect(const go2cpp::http::Request& request);
    go2cpp::http::Response HandleTools(const go2cpp::http::Request& request);
    go2cpp::http::Response HandleCall(const go2cpp::http::Request& request);
    go2cpp::http::Response HandleHistory(const go2cpp::http::Request& request);
    go2cpp::http::Response HandleGmp(const go2cpp::http::Request& request);
    go2cpp::http::Response HandleErrorDemo(const go2cpp::http::Request& request);
    go2cpp::http::Response HandleLogs(const go2cpp::http::Request& request);
    go2cpp::http::Response HandleReset(const go2cpp::http::Request& request);
    go2cpp::http::Response HandleNotFound(const go2cpp::http::Request& request);

    /// 统一 JSON 响应（含安全头）。
    static go2cpp::http::Response JsonResponse(json body,
                                               go2cpp::http::Status status =
                                                   go2cpp::http::Status::OK);
    /// 统一 HTML 响应。
    static go2cpp::http::Response HtmlResponse(std::string body);
    /// 统一错误响应：`{ok:false, error:{code,message}}`。
    static go2cpp::http::Response ErrorResponse(go2cpp::http::Status status, int code,
                                                const std::string& message);
    /// 从请求中提取 key：X-MCP-Key 头 > query key > JSON body apiKey。
    static std::string PresentedKey(const go2cpp::http::Request& request);
    /// 解析 query 参数（URL 解码）。
    static std::string QueryParam(const go2cpp::http::Request& request,
                                  std::string_view name);
    /// 读取 JSON body；失败返回 false。
    static bool ParseBody(const go2cpp::http::Request& request, json& out);

    McpSession& session_;
    HttpServerConfig config_;
    go2cpp::net::Socket::Ptr listener_;
    std::unique_ptr<go2cpp::http::Server> server_;

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_{false};
    std::thread accept_thread_;
    std::vector<std::thread> workers_;
    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::deque<go2cpp::net::Socket::Ptr> queue_;
};

}  // namespace demo02
