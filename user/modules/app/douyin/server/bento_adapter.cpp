// Go2Cpp 抖音 —— bento::HttpServer 适配实现。
//
// 设计要点：
//   - API 路由只有一份真源：server/handlers.cpp 注册到 douyin::Router，
//     这里用 OnRequest 兜底把**所有**请求先交给 Router::Dispatch，
//     未命中再尝试静态文件。这样新增 API 不需要改适配层。
//   - 静态资源用 go2cpp::http::StaticFiles（sendfile + Range + ETag），
//     比把 HTML 读进内存更适合视频（`/media/**` 支持 Range 拖动）。
//   - 优雅退出：Start 前屏蔽 SIGINT/SIGTERM，主线程 sigwait；收到后 Stop()。
#include "server/bento_adapter.h"

#include <cctype>
#include <chrono>
#include <csignal>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#if !defined(_WIN32)
#include <pthread.h>
#endif

#include "go2cpp/bento/net/http_server.hpp"
#include "go2cpp/network/http.hpp"
#include "go2cpp/sync.hpp"
#include "model/models.h"
#include "server/http_types.h"
#include "store/database.h"
#include "store/database_pool.h"
#include "server/router.h"

namespace douyin {
namespace {

namespace ghttp = go2cpp::http;

/// @brief 把 bento 请求的方法枚举映射到路由层枚举（两侧顺序一致，仍显式 switch）。
http::Method ToDtoMethod(ghttp::Method method) {
    switch (method) {
        case ghttp::Method::Delete: return http::Method::Delete;
        case ghttp::Method::Get: return http::Method::Get;
        case ghttp::Method::Head: return http::Method::Head;
        case ghttp::Method::Post: return http::Method::Post;
        case ghttp::Method::Put: return http::Method::Put;
        case ghttp::Method::Connect: return http::Method::Connect;
        case ghttp::Method::Options: return http::Method::Options;
        case ghttp::Method::Trace: return http::Method::Trace;
        case ghttp::Method::Patch: return http::Method::Patch;
        default: return http::Method::Unknown;
    }
}

std::string LowerCase(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        out.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

/// @brief bento Request → 路由层 DTO（字段一一对应，见 http_types.h 顶部注释）。
http::Request ToDtoRequest(const ghttp::Request& source) {
    http::Request target;
    target.method = ToDtoMethod(source.method);
    target.target = source.target.empty() ? std::string("/") : source.target;
    target.body = source.body;
    for (const auto& entry : source.header.entries()) {
        // 重复头保留首值（路由层只关心 Content-Type 之类单值头）。
        target.headers.emplace(LowerCase(entry.first), entry.second);
    }
    return target;
}

/// @brief 路由层 DTO → bento Response。
ghttp::Response ToBentoResponse(http::Response source) {
    ghttp::Response target;
    target.status = static_cast<ghttp::Status>(static_cast<int>(source.status));
    if (!source.content_type.empty()) {
        target.header.set("Content-Type", source.content_type);
    }
    for (const auto& entry : source.headers) {
        target.header.set(entry.first, entry.second);
    }
    target.body = std::move(source.body);
    return target;
}

/// @brief 静态站点：`/` 与 `/index.html` 走 static/，`/static/**` 与 `/media/**` 分目录挂载。
class StaticSite final {
public:
    StaticSite(std::string static_dir, std::string media_dir)
        : m_root(MakeOptions(std::move(static_dir), "")),
          m_static(MakeOptions(m_root.options().root, "/static")),
          m_media(MakeOptions(std::move(media_dir), "/media")) {}

    /// @return true 表示已生成响应（含 404/403 等由 StaticFiles 判定的状态）。
    bool Serve(const ghttp::Request& request, ghttp::Response* response) const {
        const std::string path = request.path();
        if (path == "/" || path == "/index.html") {
            if (m_root.serve(request, response)) {
                return true;
            }
        }
        if (m_static.serve(request, response)) {
            return true;
        }
        if (m_media.serve(request, response)) {
            return true;
        }
        if (path == "/favicon.ico") {
            response->status = ghttp::Status::NoContent;
            return true;
        }
        return false;
    }

private:
    static ghttp::StaticFiles MakeOptions(std::string root, std::string prefix) {
        ghttp::StaticFilesOptions options;
        options.root = std::move(root);
        options.prefix = std::move(prefix);
        options.index = "index.html";
        options.max_bytes = 64ull * 1024 * 1024;  // 单个封面/头像远小于此，留足余量
        options.enable_range = true;
        options.enable_etag = true;
        options.enable_last_modified = true;
        return ghttp::StaticFiles(std::move(options));
    }

    ghttp::StaticFiles m_root;
    ghttp::StaticFiles m_static;
    ghttp::StaticFiles m_media;
};

/// @brief 统一请求入口：API 优先，未命中回落静态文件，最后 404 JSON。
///
/// 写请求在适配层串行化：SQLite WAL 只有一个写者，64 个 worker 并发写会在
/// DEFERRED 事务升级写锁时拿到 SQLITE_BUSY（压测实测评论 400 / 上传 500）。
/// 读请求不加锁，保持并发；写请求单条事务通常 <1 ms，串行化代价远小于
/// 让业务层处理 BUSY 重试。
///
/// 锁改用 `go2cpp::sync::Mutex`：bento worker 是普通线程，等待走原生阻塞，
/// 与 std::mutex 语义一致；与 GMP 连接层共用同一实现约定，且等待者可 park。
ghttp::Response HandleRequest(const ghttp::Request& request, Router& router,
                              const StaticSite& site, DatabasePool* pool,
                              go2cpp::sync::Mutex& write_mutex) {
    http::Request dto_request = ToDtoRequest(request);
    http::Response dto_response;
    bool handled = false;
    {
        // 读请求（GET/HEAD）从连接池借一条独立 sqlite3 连接：WAL 多读并发；
        // 写请求串行化主连接。锁只包 handler，静态文件/404 在锁外。
        const bool read_only = request.method == ghttp::Method::Get ||
                               request.method == ghttp::Method::Head;
        DatabasePool::Lease lease;
        std::unique_ptr<DatabasePool::Scope> scope;
        std::unique_lock<go2cpp::sync::Mutex> write_lock(write_mutex,
                                                        std::defer_lock);
        if (read_only && pool != nullptr) {
            lease = pool->Acquire();
            scope = std::make_unique<DatabasePool::Scope>(lease);
        } else {
            write_lock.lock();
        }
        handled = router.Dispatch(dto_request, &dto_response);
    }
    if (handled) {
        return ToBentoResponse(std::move(dto_response));
    }
    ghttp::Response response;
    if (site.Serve(request, &response)) {
        return response;
    }
    response.status = ghttp::Status::NotFound;
    response.header.set("Content-Type", "application/json; charset=utf-8");
    response.body = "{\"error\":\"not_found\",\"path\":\"" +
                    JsonEscape(request.path()) + "\"}";
    return response;
}

#if !defined(_WIN32)
void BlockStopSignals(sigset_t* signals) {
    sigemptyset(signals);
    sigaddset(signals, SIGINT);
    sigaddset(signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, signals, nullptr);
}
#else
volatile std::sig_atomic_t g_stop_signal = 0;
void OnStopSignal(int number) { g_stop_signal = number; }
#endif

}  // namespace

int Serve(const ServerConfig& config, Router& router, std::string* error) {
    StaticSite site(config.static_dir, config.media_dir);

    go2cpp::bento::HttpServerConfig server_config;
    server_config.worker_threads = config.worker_threads == 0 ? 4 : config.worker_threads;
    // 当前 API 的 body 很小；预留给下一轮上传（16 MiB），避免默认 8 MiB 卡住演示。
    server_config.max_body_bytes = 32ull * 1024 * 1024;

    go2cpp::bento::HttpServer server;
    const auto listen_result = server.Listen(config.host, config.port, server_config);
    if (!listen_result.ok()) {
        if (error != nullptr) {
            *error = "监听 " + config.host + ":" + std::to_string(config.port) +
                     " 失败: " + listen_result.message +
                     "（system_error=" + std::to_string(listen_result.system_error) + "）";
        }
        return 1;
    }

    DatabasePool* pool = config.pool;
    // 写请求串行化用基座 sync::Mutex（等待可 park）；生命周期覆盖 Stop 前全部请求。
    go2cpp::sync::Mutex write_mutex;
    server.OnRequest([&router, &site, pool, &write_mutex](
                         const ghttp::Request& request) {
        return HandleRequest(request, router, site, pool, write_mutex);
    });

#if !defined(_WIN32)
    // 先屏蔽再 Start：worker 线程继承屏蔽字，只有主线程的 sigwait 能取到信号。
    sigset_t signals;
    BlockStopSignals(&signals);
#endif

    const auto start_result = server.Start();
    if (!start_result.ok()) {
        if (error != nullptr) {
            *error = "启动 HTTP 服务失败: " + start_result.message;
        }
        return 1;
    }

    std::cout << "HTTP 服务已启动: http://" << config.host << ':' << server.Port()
              << "（API " << router.size() << " 条，静态目录 " << config.static_dir
              << "，媒体目录 " << config.media_dir << "）\n"
              << std::flush;

    int signal_number = 0;
#if defined(_WIN32)
    std::signal(SIGINT, OnStopSignal);
    std::signal(SIGTERM, OnStopSignal);
    while (server.IsRunning() && g_stop_signal == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    signal_number = static_cast<int>(g_stop_signal);
    std::cout << "收到信号 " << signal_number << "，正在停止 HTTP 服务...\n" << std::flush;
    server.Stop();
#else
    while (sigwait(&signals, &signal_number) != 0) {
        // EINTR 等可恢复错误：继续等。
    }
    std::cout << "收到信号 " << signal_number << "，正在停止 HTTP 服务...\n" << std::flush;
    server.Stop();
#endif
    return 0;
}

}  // namespace douyin
