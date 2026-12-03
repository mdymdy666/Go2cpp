// Go2Cpp 抖音 —— GMP 版 HTTP 连接层实现（Stage 1 PoC）。
//
// 连接模型（与 bento 的 1 accept + N std::thread 完全不同）：
//   1. IOManager 内部持有一个 Scheduler（P = min(4, hardware_concurrency)，可用
//      DOUYIN_GMP_P 覆盖），同时把自身注册到 Scheduler::set_io_manager()，
//      于是 hook 能通过 Scheduler::current_scheduler()->io_manager() 找到 epoll；
//   2. 1 个 accept G 循环 `listener->accept(200ms)`，超时只用于检查 stopping；
//   3. 每条连接 spawn 一个 G；G 内同步 `recv/SendAll/send_file`，遇到 EAGAIN
//      时 hook 注册 epoll 并 park G，IOManager 就绪后唤醒，M 继续跑别的 G；
//   4. Stop 时先停 accept、关闭监听与在途连接（唤醒所有 park 的 G），再等 G
//      退出，最后 shutdown IOManager/Scheduler。
//
// 该文件只在 `-DGO2CPP_WITH_BENTO=ON` 且 go2cpp_network 可用时编译；
// 未启用 GMP 的构建由 main.cpp 的 `#if !defined(DOUYIN_HAVE_GMP_HTTP)` 兜底。
#include "server/gmp_http_server.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <pthread.h>
#endif

#include "go2cpp/debug/debug_server.hpp"
#include "go2cpp/network/address.hpp"
#include "go2cpp/network/http.hpp"
#include "go2cpp/network/io.hpp"
#include "go2cpp/network/socket.hpp"
#include "go2cpp/scheduler.hpp"
#include "go2cpp/sync.hpp"
#include "model/models.h"
#include "server/http_types.h"
#include "server/router.h"
#include "store/database.h"
#include "store/database_pool.h"

namespace douyin {
namespace {

namespace ghttp = go2cpp::http;
namespace gnet = go2cpp::net;
using Socket = go2cpp::net::Socket;
using SocketPtr = std::shared_ptr<Socket>;
using Scheduler = go2cpp::scheduler::Scheduler;

constexpr auto kAcceptTimeout = std::chrono::milliseconds(200);
constexpr auto kReadTimeout = std::chrono::milliseconds(10000);
constexpr auto kWriteTimeout = std::chrono::milliseconds(10000);

/// @brief 剩余预算（毫秒）；过期返回 0（Socket 语义：不再等待）。
Socket::Duration BudgetLeft(std::chrono::steady_clock::time_point deadline) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
        return Socket::Duration(0);
    }
    const auto left =
        std::chrono::duration_cast<Socket::Duration>(deadline - now);
    return left.count() > 0 ? left : Socket::Duration(0);
}

/// @brief go2cpp::http::Method → douyin::http::Method（字段一一对应）。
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

/// @brief base Request → 路由层 DTO（与 bento_adapter.cpp 的转换保持一致）。
http::Request ToDtoRequest(const ghttp::Request& source) {
    http::Request target;
    target.method = ToDtoMethod(source.method);
    target.target = source.target.empty() ? std::string("/") : source.target;
    target.body = source.body;
    for (const auto& entry : source.header.entries()) {
        target.headers.emplace(LowerCase(entry.first), entry.second);
    }
    return target;
}

/// @brief 路由层 DTO → base Response。
ghttp::Response ToGmpResponse(http::Response source) {
    ghttp::Response target;
    target.status =
        static_cast<ghttp::Status>(static_cast<int>(source.status));
    if (!source.content_type.empty()) {
        target.header.set("Content-Type", source.content_type);
    }
    for (const auto& entry : source.headers) {
        target.header.set(entry.first, entry.second);
    }
    target.body = std::move(source.body);
    return target;
}

/// @brief 静态站点：`/` → static/，`/static/**` 与 `/media/**` 分目录挂载。
class StaticSite final {
public:
    StaticSite(std::string static_dir, std::string media_dir)
        : m_root(MakeOptions(std::move(static_dir), "")),
          m_static(MakeOptions(m_root.options().root, "/static")),
          m_media(MakeOptions(std::move(media_dir), "/media")) {}

    /// @return true 表示已生成响应（含 StaticFiles 判定的 403/404/416）。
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
        options.max_bytes = 64ull * 1024 * 1024;
        options.enable_range = true;
        options.enable_etag = true;
        options.enable_last_modified = true;
        return ghttp::StaticFiles(std::move(options));
    }

    ghttp::StaticFiles m_root;
    ghttp::StaticFiles m_static;
    ghttp::StaticFiles m_media;
};

/// @brief 文件体发送：sendfile 循环，共用一份绝对 deadline。
bool SendFileBody(const SocketPtr& socket, const ghttp::FileBody& file,
                  Socket::Duration timeout) {
    if (file.length == 0) {
        return true;
    }
    const bool owned = file.descriptor < 0;
    const int fd = owned
                       ? ::open(file.path.c_str(), O_RDONLY | O_CLOEXEC)
                       : file.descriptor;
    if (fd < 0) {
        return false;
    }
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    off_t offset = static_cast<off_t>(file.offset);
    std::uint64_t remaining = file.length;
    bool ok = true;
    while (remaining > 0) {
        const auto left = BudgetLeft(deadline);
        if (left.count() <= 0) {
            ok = false;
            break;
        }
        const auto written =
            socket->send_file(fd, &offset, static_cast<std::size_t>(remaining),
                              left);
        if (written.transferred <= 0) {
            ok = false;
            break;
        }
        remaining -= static_cast<std::uint64_t>(written.transferred);
    }
    if (owned) {
        ::close(fd);
    }
    return ok;
}

/// @brief SSE 路径判定：`/api/live/<id>/events`。Stage 1 返回 501 而非挂起 G。
bool IsSsePath(std::string_view path) {
    constexpr std::string_view kPrefix = "/api/live/";
    constexpr std::string_view kSuffix = "/events";
    if (path.size() <= kPrefix.size() + kSuffix.size()) {
        return false;
    }
    return path.compare(0, kPrefix.size(), kPrefix) == 0 &&
           path.compare(path.size() - kSuffix.size(), kSuffix.size(),
                        kSuffix) == 0;
}

/// @brief 解析 `DOUYIN_GMP_P`；未设置时用 min(4, hardware_concurrency)。
std::size_t ProcessorCount() {
    std::size_t result = 0;
    if (const char* env = std::getenv("DOUYIN_GMP_P")) {
        try {
            const long parsed = std::stol(env);
            if (parsed > 0 && parsed <= 64) {
                result = static_cast<std::size_t>(parsed);
            }
        } catch (...) {
            result = 0;
        }
    }
    if (result == 0) {
        const unsigned hardware = std::thread::hardware_concurrency();
        result = std::min<std::size_t>(4, hardware == 0 ? 4 : hardware);
    }
    return result;
}

}  // namespace

struct GmpHttpServer::Impl {
    Impl(const ServerConfig& server_config, Router& server_router)
        : config(server_config), router(server_router) {}

    /// @brief 统一请求入口：API 优先 → 静态文件 → 404（与 bento 适配层一致）。
    ///
    /// 写请求串行化改用 `go2cpp::sync::Mutex`：GMP 下 handler 在受管 G 内跑，
    /// 持 `std::mutex` 等锁会把等待者钉在 OS 线程上（该 M 无法切去跑别的 G）；
    /// 一旦持锁 G 因 hook park，就是「持锁 park + 等待者占满 M」的死锁。
    /// sync::Mutex 的等待者 park，解锁时由锁直接唤醒 G，不再占用 M。
    ///
    /// 与转码队列的互斥：转码 completion 用独立 sqlite3 连接（main.cpp 的
    /// queue_dao），跨连接写由 SQLite 自身（WAL + busy_timeout=5000）串行，
    /// 不再依赖 GlobalDbMutex；主连接只被本处 handler 使用，由 write_mutex 串行。
    ghttp::Response HandleRequest(const ghttp::Request& request) {
        if (IsSsePath(request.path_view())) {
            ghttp::Response response;
            response.status = ghttp::Status::NotImplemented;
            response.header.set("Content-Type", "application/json; charset=utf-8");
            response.body =
                "{\"error\":\"not_implemented\",\"reason\":\"SSE not supported "
                "by GMP connection layer (Stage 1)\"}";
            return response;
        }
        http::Request dto_request = ToDtoRequest(request);
        http::Response dto_response;
        bool handled = false;
        {
            const bool read_only = request.method == ghttp::Method::Get ||
                                   request.method == ghttp::Method::Head;
            DatabasePool::Lease lease;
            std::unique_ptr<DatabasePool::Scope> scope;
            std::unique_lock<go2cpp::sync::Mutex> write_lock(write_mutex,
                                                            std::defer_lock);
            if (read_only && config.pool != nullptr) {
                lease = config.pool->Acquire();
                scope = std::make_unique<DatabasePool::Scope>(lease);
            } else {
                // 写请求（或读连接池不可用）串行化主连接；等待者 park，不占 M。
                write_lock.lock();
            }
            handled = router.Dispatch(dto_request, &dto_response);
        }  // 锁只包 handler；静态文件/404 在锁外，不再跨 park 持有
        if (handled) {
            return ToGmpResponse(std::move(dto_response));
        }
        ghttp::Response response;
        if (static_site != nullptr && static_site->Serve(request, &response)) {
            return response;
        }
        response.status = ghttp::Status::NotFound;
        response.header.set("Content-Type", "application/json; charset=utf-8");
        response.body = "{\"error\":\"not_found\",\"path\":\"" +
                        JsonEscape(request.path()) + "\"}";
        return response;
    }

    /// @brief accept G：只负责 accept + 为每条连接 spawn 一个 G。
    void AcceptLoop() {
        while (!stopping.load(std::memory_order_acquire)) {
            SocketPtr connection = listener->accept(kAcceptTimeout);
            if (!connection) {
                if (stopping.load(std::memory_order_acquire)) {
                    break;
                }
                continue;
            }
            connection->set_recv_timeout(kReadTimeout);
            connection->set_send_timeout(kWriteTimeout);
            std::uint64_t id = 0;
            {
                std::lock_guard<go2cpp::sync::Mutex> lock(connections_mutex);
                id = ++next_connection_id;
                connections.emplace(id, connection);
                ++active_connections;
            }
            try {
                // 关键：每连接一个受管 G，而不是 std::thread。
                io->scheduler().spawn([this, id, connection] {
                    RunConnection(id, connection);
                });
            } catch (...) {
                {
                    std::lock_guard<go2cpp::sync::Mutex> lock(connections_mutex);
                    connections.erase(id);
                    if (active_connections > 0) {
                        --active_connections;
                    }
                }
                connections_cv.notify_all();
            }
        }
    }

    /// @brief 连接 G 的收尾（连接表摘除 + active 计数）；mutation 时由
    /// std::thread 直接调用，仍保持同一份清理逻辑。
    void RunConnection(std::uint64_t id, const SocketPtr& connection) {
        ServeConnection(connection);
        {
            std::lock_guard<go2cpp::sync::Mutex> lock(connections_mutex);
            connections.erase(id);
            if (active_connections > 0) {
                --active_connections;
            }
        }
        connections_cv.notify_all();
    }

    /// @brief 单连接 keep-alive 循环；每次 recv/send 都可能 park 当前 G。
    void ServeConnection(const SocketPtr& connection) {
        ghttp::Parser parser;
        std::string pending;
        std::array<char, 8192> buffer{};
        std::string wire;
        while (!stopping.load(std::memory_order_acquire)) {
            ghttp::Request request;
            ghttp::ParseResult parsed;
            const auto request_deadline =
                std::chrono::steady_clock::now() + kReadTimeout;
            do {
                if (!pending.empty()) {
                    parsed = parser.feed(pending, request);
                    pending.clear();
                } else {
                    const auto left = BudgetLeft(request_deadline);
                    if (left.count() <= 0) {
                        return;
                    }
                    const auto count =
                        connection->recv(buffer.data(), buffer.size(), 0, left);
                    if (count.transferred <= 0) {
                        return;
                    }
                    parsed = parser.feed(
                        std::string_view(
                            buffer.data(),
                            static_cast<std::size_t>(count.transferred)),
                        request);
                }
                if (parsed.state == ghttp::ParseState::Error) {
                    ghttp::Response bad;
                    bad.status = ghttp::Status::BadRequest;
                    bad.header.set("Content-Type",
                                   "text/plain; charset=utf-8");
                    bad.body = "bad request\n";
                    bad.close = true;
                    bad.to_string_into(wire, false);
                    (void)connection->SendAll(
                        wire.data(), wire.size(), 0, kWriteTimeout);
                    return;
                }
            } while (parsed.state == ghttp::ParseState::NeedMore);
            // 同一次 recv 里可能还有下一条请求（粘包/流水线），留给下一轮。
            pending = parser.take_remaining();

            ghttp::Response response;
            try {
                response = HandleRequest(request);
            } catch (...) {
                response = ghttp::Response{};
                response.status = ghttp::Status::InternalError;
                response.header.set("Content-Type",
                                    "application/json; charset=utf-8");
                response.body = "{\"error\":\"internal_error\"}";
                response.close = true;
            }
            if (request.close) {
                response.close = true;
            }
            response.to_string_into(wire, request.method == ghttp::Method::Head);
            int header_flags = 0;
#if defined(MSG_MORE)
            if (request.method != ghttp::Method::Head &&
                response.has_file() && response.file->length > 0) {
                header_flags = MSG_MORE;
            }
#endif
            const auto write_deadline =
                std::chrono::steady_clock::now() + kWriteTimeout;
            const auto sent = connection->SendAll(
                wire.data(), wire.size(), header_flags,
                BudgetLeft(write_deadline));
            if (!sent.ok() ||
                static_cast<std::size_t>(sent.transferred) != wire.size()) {
                return;
            }
            if (request.method != ghttp::Method::Head &&
                response.has_file()) {
                if (!SendFileBody(connection, *response.file,
                                  BudgetLeft(write_deadline))) {
                    return;
                }
            }
            if (request.close || response.close) {
                return;
            }
        }
    }

    ServerConfig config;
    Router& router;
    std::unique_ptr<go2cpp::io::IOManager> io;
    SocketPtr listener;
    std::unique_ptr<StaticSite> static_site;
    std::atomic<bool> running{false};
    std::atomic<bool> stopping{false};
    std::shared_ptr<go2cpp::scheduler::Task> accept_task;
    std::uint16_t port{0};
    std::size_t processor_count{0};
    bool debug_registered{false};

    // 连接表锁 + CV 也用基座原语：G 内等待时 park，不阻塞 M。
    go2cpp::sync::Mutex connections_mutex;
    go2cpp::sync::ConditionVariable connections_cv;
    // 写请求串行化（替代原 GlobalDbMutex 的 std::mutex）。
    go2cpp::sync::Mutex write_mutex;
    std::unordered_map<std::uint64_t, SocketPtr> connections;
    std::uint64_t next_connection_id{0};
    std::size_t active_connections{0};
};

GmpHttpServer::GmpHttpServer(const ServerConfig& config, Router& router)
    : m_impl(std::make_unique<Impl>(config, router)) {}

GmpHttpServer::~GmpHttpServer() { Stop(); }

bool GmpHttpServer::Start(std::string* error) {
    if (m_impl->running.load(std::memory_order_acquire)) {
        return true;
    }
    if (m_impl->listener) {
        if (error != nullptr) {
            *error = "GMP HTTP 服务不能重复 Start（Stop 后也不支持重启）";
        }
        return false;
    }
    // ListenTCP 内部会设 SO_REUSEADDR（Socket::CreateTCP+bind 不会）：
    // 没有它，实例重启会在 TIME_WAIT 上 bind 失败。
    m_impl->listener =
        gnet::ListenTCP(m_impl->config.host, m_impl->config.port, 1024);
    if (!m_impl->listener) {
        if (error != nullptr) {
            *error = "监听 " + m_impl->config.host + ":" +
                     std::to_string(m_impl->config.port) +
                     " 失败（bind/listen；详见进程日志）";
        }
        return false;
    }
    if (const auto local = std::dynamic_pointer_cast<gnet::IPv4Address>(
            m_impl->listener->local_address())) {
        m_impl->port = local->port();
    } else {
        m_impl->port = m_impl->config.port;
    }

    m_impl->static_site = std::make_unique<StaticSite>(
        m_impl->config.static_dir, m_impl->config.media_dir);

    go2cpp::scheduler::SchedulerConfig scheduler_config;
    m_impl->processor_count = ProcessorCount();
    scheduler_config.processor_count = m_impl->processor_count;
    scheduler_config.min_workers = m_impl->processor_count;
    // /debug/scheduler 的 task_runs/fiber_resume_ns 是「hook 真的 park 过」的
    // 辅助证据；PoC 阶段打开累计统计（生产可关）。
    scheduler_config.collect_metrics = true;
    m_impl->io =
        std::make_unique<go2cpp::io::IOManager>(std::move(scheduler_config));
    if (!m_impl->io->start()) {
        if (error != nullptr) {
            *error = "IOManager/Scheduler 启动失败";
        }
        m_impl->io.reset();
        return false;
    }
    // 把 scheduler 挂到 DebugServer：/debug/scheduler 的 available 才会是 true。
    m_impl->debug_registered = go2cpp::debug::RegisterScheduler(
        "scheduler", m_impl->io->scheduler());

    m_impl->stopping.store(false, std::memory_order_release);
    m_impl->running.store(true, std::memory_order_release);
    m_impl->accept_task = m_impl->io->scheduler().spawn(
        [impl = m_impl.get()] { impl->AcceptLoop(); });

    std::cout << "GMP HTTP 服务已启动: http://" << m_impl->config.host << ':'
              << m_impl->port << "（API " << m_impl->router.size()
              << " 条，P=" << m_impl->processor_count
              << "，静态目录 " << m_impl->config.static_dir << "）\n"
              << "  /debug/scheduler 注册: "
              << (m_impl->debug_registered ? "ok" : "failed") << '\n'
              << std::flush;
    return true;
}

void GmpHttpServer::Stop() {
    if (!m_impl || !m_impl->io) {
        return;
    }
    m_impl->stopping.store(true, std::memory_order_release);
    if (m_impl->listener) {
        m_impl->listener->close();
    }
    // 关闭在途连接：唤醒所有 park 在 recv/send 的 G。
    for (int round = 0; round < 100; ++round) {
        std::vector<SocketPtr> snapshot;
        {
            std::lock_guard<go2cpp::sync::Mutex> lock(m_impl->connections_mutex);
            snapshot.reserve(m_impl->connections.size());
            for (const auto& entry : m_impl->connections) {
                snapshot.push_back(entry.second);
            }
        }
        if (snapshot.empty()) {
            break;
        }
        for (const auto& connection : snapshot) {
            connection->close();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (m_impl->accept_task) {
        (void)m_impl->accept_task->wait_for(std::chrono::seconds(5));
    }
    {
        // 主线程（非 G）等待在途连接退出：这里用「短轮询读计数」而不是
        // ConditionVariable::WaitFor —— 关闭阶段 Scheduler 可能已停，CV 的
        // 重锁失败会抛异常；轮询只读受同一把 sync::Mutex 保护的计数，5s 封顶。
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (;;) {
            std::size_t active = 0;
            {
                std::lock_guard<go2cpp::sync::Mutex> lock(
                    m_impl->connections_mutex);
                active = m_impl->active_connections;
            }
            if (active == 0 || std::chrono::steady_clock::now() >= deadline) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    m_impl->io->shutdown();
    m_impl->io.reset();
    m_impl->listener.reset();
    m_impl->running.store(false, std::memory_order_release);
    std::cout << "GMP HTTP 服务已停止\n" << std::flush;
}

int GmpHttpServer::Serve(std::string* error) {
#if !defined(_WIN32)
    // 先屏蔽再 Start：worker 线程继承屏蔽字，只有主线程的 sigwait 能取到信号。
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);
#endif
    std::string start_error;
    if (!Start(&start_error)) {
        if (error != nullptr) {
            *error = start_error;
        }
        return 1;
    }
    int signal_number = 0;
#if defined(_WIN32)
    std::this_thread::sleep_for(std::chrono::seconds(1));
#else
    while (sigwait(&signals, &signal_number) != 0) {
        // EINTR 等可恢复错误：继续等。
    }
#endif
    std::cout << "收到信号 " << signal_number << "，正在停止 GMP HTTP 服务...\n"
              << std::flush;
    Stop();
    return 0;
}

bool GmpHttpServer::running() const {
    return m_impl != nullptr && m_impl->running.load(std::memory_order_acquire);
}

std::uint16_t GmpHttpServer::port() const {
    return m_impl == nullptr ? 0 : m_impl->port;
}

}  // namespace douyin
