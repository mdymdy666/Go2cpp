// Go2Cpp 抖音 —— GMP 版 HTTP 连接层（Stage 1 PoC）。
//
// 与 bento::HttpServer 的 Blocking 模型（1 accept + N std::thread worker）不同，
// 本类把「accept」与「每条连接」都做成受管 G：
//   * 1 个 accept G 循环 `listen_socket.accept()`；
//   * 每条连接 spawn 一个 G，G 里同步调用 `Socket::recv/SendAll/send_file`；
//   * hook（src/network/hook.cpp）遇到 EAGAIN 时注册 epoll 并 park 当前 G，
//     由 IOManager 的调度器唤醒——线程数只与 P/M 有关，不随连接数增长。
//
// 路由/handler/静态文件完全复用 douyin 现有实现：
//   Router::Dispatch → http::Response；未命中回落 StaticFiles（sendfile + Range）。
// SSE 在 Stage 1 不实现（现有路由表没有 `/api/live/:id/events`；若未来出现，
// 按 501 + 说明返回，见 gmp_http_server.cpp 的 IsSsePath）。
//
// 该头不包含任何 go2cpp 头：未启用 GMP 的构建仍可编译 main.cpp；真正实现由
// DOUYIN_HAVE_GMP_HTTP 宏保护。
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "server/bento_adapter.h"  // ServerConfig（host/port/static_dir/media_dir/pool）

namespace douyin {

class Router;

/// @brief 用 GMP 调度器承载连接层的 HTTP 服务（默认仍由 bento 提供服务）。
///
/// 用法：
///   GmpHttpServer server(config, router);
///   std::string error;
///   const int code = server.Serve(&error);  // 阻塞到 SIGINT/SIGTERM
///
/// 需要更细粒度控制时可 Start() / Stop()：
///   * Start() 创建监听 socket、启动 IOManager（内部 Scheduler）与 accept G；
///   * Stop() 停止 accept、关闭监听与在途连接、等待连接 G 退出并 shutdown 调度器。
class GmpHttpServer final {
public:
    GmpHttpServer(const ServerConfig& config, Router& router);
    ~GmpHttpServer();

    GmpHttpServer(const GmpHttpServer&) = delete;
    GmpHttpServer& operator=(const GmpHttpServer&) = delete;

    /// @brief 启动监听与调度器；失败返回 false 并写 error。
    bool Start(std::string* error);

    /// @brief 优雅停止（幂等）。停 accept → 关闭监听/连接 → 等 G 退出 → 停调度器。
    void Stop();

    /// @brief 阻塞运行直到 SIGINT/SIGTERM，返回进程退出码（0 表示正常）。
    int Serve(std::string* error);

    /// @brief 是否正在运行。
    bool running() const;

    /// @brief 实际监听端口（未启动时为 0）。
    std::uint16_t port() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace douyin
