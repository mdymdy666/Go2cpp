/**
 * @file ws_server.cpp
 * @brief `bento::WsServer` 的实现：accept/worker 线程、Upgrade 握手、帧读循环与优雅停止。
 * @author go2cpp contributors
 * @date 2026-10-30
 * @copyright MIT License
 */

#include "go2cpp/bento/net/ws_server.hpp"

#include "go2cpp/platform/socket_option.hpp"

#include "go2cpp/bento/net/platform_compat.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <exception>
#include <thread>
#include <utility>

namespace go2cpp::bento {

namespace {

using std::chrono::milliseconds;

/// 握手阶段单次 recv 的缓冲区；HTTP 请求头通常远小于 1KiB。
constexpr std::size_t kHandshakeReadChunk = 4096;

/// 把配置里的 0 / 负值归一成可工作的最小值，避免 "配置成 0 就静默不干活"。
WsServerConfig NormalizeConfig(WsServerConfig config) {
    config.worker_threads = std::max<std::size_t>(1, config.worker_threads);
    config.max_queued_connections = std::max<std::size_t>(1, config.max_queued_connections);
    if (config.backlog <= 0) {
        config.backlog = 64;
    }
    if (config.accept_timeout.count() <= 0) {
        config.accept_timeout = milliseconds(100);
    }
    // 上限保证 Stop() 最多等一个轮询周期就能收掉 accept 线程。
    config.accept_timeout = std::max(milliseconds(10),
                                     std::min(config.accept_timeout, milliseconds(1000)));
    if (config.handshake_timeout.count() <= 0) {
        config.handshake_timeout = milliseconds(10000);
    }
    // 下限防止对端连上不发言就把 worker 永久占住；上限防止 Stop() 被恶意连接拖住。
    config.handshake_timeout = std::max(milliseconds(100),
                                        std::min(config.handshake_timeout, milliseconds(120000)));
    if (config.max_header_bytes == 0) {
        config.max_header_bytes = 16 * 1024;
    }
    // 预取缓冲整条连接常驻：这里是长连接服务端，默认按 idle 心跳取 4 KiB；
    // 显式配置 0 表示交给 base 用 16 KiB 默认值。下限 512 字节避免碎 syscall。
    if (config.websocket_prefetch_bytes != 0) {
        config.websocket.prefetch_bytes =
            std::max<std::size_t>(512, config.websocket_prefetch_bytes);
    }
    return config;
}

/// 把 errno 值格式化成可读文本；0 时返回空串。
std::string SystemErrorText(int error) {
    if (error == 0) {
        return {};
    }
    return std::strerror(error);
}

/// 连接已经不可发送时的统一错误。
net::WebSocketResult ClosedResult() {
    return {net::WebSocketError::Closed, 0, "ws connection is closed"};
}

/// 从 Close 帧 payload 中取出 16 位关闭码；payload 不足 2 字节时返回 0。
std::uint16_t CloseCodeFromPayload(const std::string& payload) noexcept {
    if (payload.size() < 2) {
        return 0;
    }
    const auto high = static_cast<unsigned>(static_cast<unsigned char>(payload[0]));
    const auto low = static_cast<unsigned>(static_cast<unsigned char>(payload[1]));
    return static_cast<std::uint16_t>((high << 8U) | low);
}

}  // namespace

const char* WsServerErrorName(WsServerError error) noexcept {
    switch (error) {
        case WsServerError::None: return "None";
        case WsServerError::InvalidAddress: return "InvalidAddress";
        case WsServerError::BindFailed: return "BindFailed";
        case WsServerError::ListenFailed: return "ListenFailed";
        case WsServerError::NotListening: return "NotListening";
        case WsServerError::AlreadyListening: return "AlreadyListening";
        case WsServerError::AlreadyRunning: return "AlreadyRunning";
        case WsServerError::ThreadFailure: return "ThreadFailure";
    }
    return "Unknown";
}

WsServerResult WsServerResult::Failure(WsServerError error, std::string message,
                                       int system_error) {
    WsServerResult result;
    result.error = error;
    result.system_error = system_error;
    result.message = std::move(message);
    return result;
}

// ---------------------------------------------------------------------------
// WsConnection
// ---------------------------------------------------------------------------

WsConnection::WsConnection(std::uint64_t id, net::WebSocket::Ptr websocket,
                           http::Request request, std::string peer)
    : m_id(id),
      m_websocket(std::move(websocket)),
      m_request(std::move(request)),
      m_peer(std::move(peer)),
      m_path(m_request.path()) {}

net::WebSocketResult WsConnection::SendText(std::string_view payload) {
    return SendData(net::WebSocketOpcode::Text, payload);
}

net::WebSocketResult WsConnection::SendBinary(std::string_view payload) {
    return SendData(net::WebSocketOpcode::Binary, payload);
}

net::WebSocketResult WsConnection::Ping(std::string_view payload) {
    return SendControl(net::WebSocketOpcode::Ping, payload);
}

net::WebSocketResult WsConnection::Pong(std::string_view payload) {
    return SendControl(net::WebSocketOpcode::Pong, payload);
}

net::WebSocketResult WsConnection::Close(std::uint16_t code, std::string_view reason) {
    // base 的 close() 幂等：重复调用不会重复写 Close 帧。
    const auto result = m_websocket->close(code, reason);
    if (result.ok()) {
        MarkClosed(code);
    }
    return result;
}

net::WebSocketResult WsConnection::SendData(net::WebSocketOpcode opcode,
                                            std::string_view payload) {
    if (!IsOpen()) {
        return ClosedResult();
    }
    const auto result = opcode == net::WebSocketOpcode::Text
                            ? m_websocket->send_text(payload)
                            : m_websocket->send_binary(payload);
    MarkClosedOnTransportError(result);
    return result;
}

net::WebSocketResult WsConnection::SendControl(net::WebSocketOpcode opcode,
                                               std::string_view payload) {
    if (!IsOpen()) {
        return ClosedResult();
    }
    const auto result = opcode == net::WebSocketOpcode::Ping ? m_websocket->ping(payload)
                                                             : m_websocket->pong(payload);
    MarkClosedOnTransportError(result);
    return result;
}

void WsConnection::MarkClosedOnTransportError(const net::WebSocketResult& result) noexcept {
    if (result.ok()) {
        return;
    }
    // Protocol/MessageTooLarge 只说明这条消息非法，连接仍可继续用；
    // Io/Timeout/Closed 表示字节流已经不可靠（可能半帧写出），必须标记关闭。
    if (result.error == net::WebSocketError::Io || result.error == net::WebSocketError::Timeout ||
        result.error == net::WebSocketError::Closed) {
        MarkClosed(0);
    }
}

void WsConnection::MarkClosed(std::uint16_t code) noexcept {
    m_open.store(false, std::memory_order_release);
    if (code != 0) {
        // 保留第一个有效关闭码：对端 Close 与本地 Close 竞争时以先到者为准。
        std::uint16_t expected = 0;
        (void)m_close_code.compare_exchange_strong(expected, code,
                                                   std::memory_order_acq_rel,
                                                   std::memory_order_acquire);
    }
}

void WsConnection::ShutdownTransport() noexcept {
    if (const auto socket = m_websocket->socket()) {
        (void)socket->shutdown(SHUT_RDWR);
    }
}

// ---------------------------------------------------------------------------
// WsServer
// ---------------------------------------------------------------------------

WsServer::WsServer() = default;

WsServer::~WsServer() { Stop(); }

WsServerResult WsServer::Listen(std::string address, WsServerConfig config) {
    if (m_running.load(std::memory_order_acquire)) {
        return WsServerResult::Failure(WsServerError::AlreadyRunning, "服务已经启动");
    }
    if (m_listener) {
        return WsServerResult::Failure(WsServerError::AlreadyListening,
                                       "监听 socket 已经建立");
    }
    if (address.empty()) {
        return WsServerResult::Failure(WsServerError::InvalidAddress, "监听地址为空");
    }
    // AI_ADDRCONFIG 会按本机网卡过滤地址族：127.0.0.1 一定可用，IPv6 需本机启用。
    const auto resolved =
        net::Address::LookupAny(address, AF_UNSPEC, SOCK_STREAM, IPPROTO_TCP);
    if (!resolved) {
        return WsServerResult::Failure(WsServerError::InvalidAddress,
                                       "无法解析监听地址: " + address);
    }
    config = NormalizeConfig(std::move(config));
    auto listener = net::Socket::CreateTCP(resolved->family());
    if (!listener) {
        return WsServerResult::Failure(WsServerError::BindFailed,
                                       "创建监听 socket 失败", errno);
    }
    // Windows 的 SO_REUSEADDR 允许端口劫持：platform 封装在 Windows 上改用
    // SO_EXCLUSIVEADDRUSE + SO_LINGER{1,0}。原实现忽略失败，保持同样语义。
    (void)platform::SetReuseAddr(listener->fd());
    if (!listener->bind(*resolved)) {
        const int error = listener->last_error();
        return WsServerResult::Failure(WsServerError::BindFailed,
                                       "bind(" + address + ") 失败: " + SystemErrorText(error),
                                       error);
    }
    if (!listener->listen(config.backlog)) {
        const int error = listener->last_error();
        return WsServerResult::Failure(WsServerError::ListenFailed,
                                       "listen() 失败: " + SystemErrorText(error), error);
    }

    m_config = std::move(config);
    m_local_address = address;
    m_port = 0;
    const auto local = listener->local_address();
    if (local) {
        m_local_address = local->to_string();
        if (const auto ip = std::dynamic_pointer_cast<net::IPAddress>(local)) {
            m_port = ip->port();
        }
    }
    m_listener = std::move(listener);
    m_stopping.store(false, std::memory_order_release);
    return WsServerResult::Success();
}

WsServerResult WsServer::Listen(const std::string& host, std::uint16_t port,
                                WsServerConfig config) {
    std::string address = host;
    // IPv6 字面量必须加方括号，否则 "::1:8080" 会被拆成 host="::1:8080"。
    if (address.find(':') != std::string::npos &&
        (address.empty() || address.front() != '[')) {
        address = "[" + address + "]";
    }
    address += ":" + std::to_string(port);
    return Listen(std::move(address), std::move(config));
}

void WsServer::OnConnection(ConnectionHandler handler) {
    std::lock_guard<std::mutex> lock(m_handler_mutex);
    m_connection_handler = std::move(handler);
}

void WsServer::OnMessage(MessageHandler handler) {
    std::lock_guard<std::mutex> lock(m_handler_mutex);
    m_message_handler = std::move(handler);
}

WsServerResult WsServer::Start() {
    if (!m_listener) {
        return WsServerResult::Failure(WsServerError::NotListening, "尚未调用 Listen()");
    }
    if (m_running.load(std::memory_order_acquire)) {
        return WsServerResult::Failure(WsServerError::AlreadyRunning, "服务已经启动");
    }
    m_stopping.store(false, std::memory_order_release);
    m_handshakes.store(0, std::memory_order_release);
    m_rejected.store(0, std::memory_order_release);
    m_messages.store(0, std::memory_order_release);
    m_next_connection_id.store(1, std::memory_order_release);
    m_running.store(true, std::memory_order_release);

#if defined(_WIN32)
    // Windows：go2cpp 的 hook 层是空实现（src/network/hook_win32_stub.cpp），
    // 阻塞 socket 调用不会让渡 Fiber。实测（8 客户端 × 20 条消息）：
    //   worker_threads=1  -> 160/160 交付
    //   worker_threads=2  -> 160/160 交付（2 线程 + 8 连接）
    //   worker_threads=4  -> 8 客户端全失败
    //   worker_threads=8/9-> 仅 6/160 交付
    // 即多个 Fiber 在不同 processor 上 park 后，跨线程唤醒会丢事件；线程数
    // 越接近连接数越容易命中。因此 Windows 退回「accept 一条专用线程 + 每
    // 连接一个 OS 线程」：正确性优先，且与 Windows 没有 hook 的事实一致。
    // Linux 仍然走 Fiber（下面的路径逐字不变）。
    try {
        if (m_acceptor.joinable()) {
            m_acceptor.join();
        }
        m_acceptor = std::thread(&WsServer::AcceptLoop, this);
    } catch (...) {
        // 线程创建失败（资源耗尽）：把 running 复位，保持与下面 Fiber 路径
        // 相同的失败语义，调用方可以重试 Start()。
        m_running.store(false, std::memory_order_release);
        return WsServerResult::Failure(WsServerError::ThreadFailure,
                                       "创建 accept 线程失败");
    }
    return WsServerResult::Success();
#else
    // 每连接一个 Fiber（与 Go net/http + gorilla/websocket 的模型一致）：
    // worker_threads 只决定 OS 线程数量，连接数不再受线程池大小限制。
    SchedulerConfig config;
    config.processor_count = m_config.worker_threads;
    config.max_workers = m_config.worker_threads;
    config.min_workers = m_config.worker_threads;
    config.collect_metrics = false;
    auto manager = std::make_shared<io::IOManager>(config);
    if (!manager->start()) {
        m_running.store(false, std::memory_order_release);
        return WsServerResult::Failure(WsServerError::ThreadFailure,
                                       "创建 Fiber 调度器失败");
    }
    m_manager = std::move(manager);
    m_manager->go([this]() { AcceptLoop(); });
    return WsServerResult::Success();
#endif
}

void WsServer::Stop() noexcept {
    const bool had_listener = static_cast<bool>(m_listener);
    const bool was_running = m_running.exchange(false, std::memory_order_acq_rel);
    if (!was_running && !had_listener) {
        return;
    }
    m_stopping.store(true, std::memory_order_release);

    // step1: shutdown 所有活动连接，唤醒阻塞在握手 recv / 帧 recv 上的 Fiber。
    CloseAllConnections();
    // step2: shutdown 监听 socket，让 accept 的等待尽快返回。
    if (m_listener) {
        (void)m_listener->shutdown(SHUT_RDWR);
    }
#if defined(_WIN32)
    // step3: Windows 没有 Fiber 调度器；accept 线程靠 listener shutdown 退出。
    if (m_acceptor.joinable()) {
        m_acceptor.join();
    }
    // 连接线程是 detached：必须等它们真正退出，否则 WsServer 析构时仍有线程
    // 访问 this。先给 shutdown 一点时间让阻塞在 recv/poll 的线程自然返回。
    const auto wait_until = [this](std::chrono::milliseconds budget) {
        const auto deadline = std::chrono::steady_clock::now() + budget;
        while (m_active_count.load(std::memory_order_acquire) != 0 &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    wait_until(std::chrono::milliseconds(200));
    // 兜底：Windows 的 WSAPoll 不保证对「已 shutdown」的 socket 报事件，实测
    // 连接线程会一直在 100ms 分片的 poll 里空转。直接 close 句柄让它以
    // EBADF/ECANCELED 退出（Socket::close 幂等，连接线程自己的 close 无害）。
    if (m_active_count.load(std::memory_order_acquire) != 0) {
        std::lock_guard<std::mutex> lock(m_active_mutex);
        for (const auto& entry : m_active) {
            if (entry.second) {
                (void)entry.second->close();
            }
        }
    }
    wait_until(std::chrono::milliseconds(2000));
    // join 所有连接线程：detach 的旧实现超时后直接返回，WsServer 析构时仍有
    // 线程访问 this（A4 P1-1）。handler 慢时这里会等，正确性优先于 Stop 时延。
    std::vector<std::thread> workers;
    {
        std::lock_guard<std::mutex> lock(m_workers_mutex);
        workers.swap(m_workers);
    }
    for (std::thread& worker : workers) {
        // 必须排除当前线程：Stop() 是 noexcept，若在 handler 内部调用（同一
        // worker 线程），join 自身会抛 resource_deadlock_would_occur → terminate
        // （A4 第 3 轮新问题2）。这类调用方按「只停其余线程」处理。
        if (worker.joinable() && worker.get_id() != std::this_thread::get_id()) {
            worker.join();
        }
    }
#else
    // step3: 停止 Fiber 调度器；AcceptLoop 最多一个 accept 超时周期内退出。
    auto manager = m_manager;
    m_manager.reset();
    if (manager) {
        manager->shutdown();
    }
#endif
    // step4: 兜底再唤醒一次，并释放监听 socket。
    CloseAllConnections();
    CloseListener();
}

std::string WsServer::LocalAddress() const {
    return m_local_address;
}

WsServerStats WsServer::Stats() const noexcept {
    WsServerStats stats;
    stats.active_connections = m_active_count.load(std::memory_order_acquire);
    stats.handshakes = m_handshakes.load(std::memory_order_acquire);
    stats.rejected_handshakes = m_rejected.load(std::memory_order_acquire);
    stats.received_messages = m_messages.load(std::memory_order_acquire);
    return stats;
}

void WsServer::AcceptLoop() {
    while (!m_stopping.load(std::memory_order_acquire)) {
        auto connection = m_listener->accept(m_config.accept_timeout);
        if (!connection) {
            if (m_stopping.load(std::memory_order_acquire)) {
                return;
            }
            continue;
        }
        if (m_stopping.load(std::memory_order_acquire)) {
            (void)connection->close();
            return;
        }
        // 先登记再起 Fiber：Stop() 扫描活动表时不会漏掉正在启动的连接。
        {
            std::lock_guard<std::mutex> lock(m_active_mutex);
            m_active.emplace(connection.get(), connection);
        }
        m_active_count.fetch_add(1, std::memory_order_acq_rel);
#if !defined(_WIN32)
        if (!m_manager) {
            (void)connection->close();
            m_active_count.fetch_sub(1, std::memory_order_acq_rel);
            std::lock_guard<std::mutex> lock(m_active_mutex);
            m_active.erase(connection.get());
            return;
        }
#endif
        auto serve = [this, connection]() {
            if (!m_stopping.load(std::memory_order_acquire)) {
                ServeConnection(connection);
            }
            (void)connection->close();
            {
                std::lock_guard<std::mutex> lock(m_active_mutex);
                m_active.erase(connection.get());
            }
            m_active_count.fetch_sub(1, std::memory_order_acq_rel);
        };
#if defined(_WIN32)
        // Windows：一连接一线程，必须可 join。旧的 detach 让 Stop() 只能靠
        // m_active_count 轮询「猜」线程已退出，超时后 WsServer 析构、detached
        // 线程继续访问 this（A4 P1-1，ASan heap-use-after-free）。
        std::lock_guard<std::mutex> lock(m_workers_mutex);
        m_workers.emplace_back(std::move(serve));
#else
        m_manager->go(serve);
#endif
    }
}

void WsServer::WorkerLoop() {
    for (;;) {
        net::Socket::Ptr connection;
        {
            std::unique_lock<std::mutex> lock(m_queue_mutex);
            m_queue_cv.wait(lock, [this]() { return m_queue_closed || !m_queue.empty(); });
            if (m_queue.empty()) {
                return;
            }
            connection = std::move(m_queue.front());
            m_queue.pop_front();
        }
        if (!connection) {
            continue;
        }
        // 先登记再检查停止标记：Stop() 扫描活动表之后才登记的连接会在下面
        // 立即放弃，不会进入阻塞 recv，从而不会让 Stop() join 卡住。
        {
            std::lock_guard<std::mutex> lock(m_active_mutex);
            m_active.emplace(connection.get(), connection);
        }
        m_active_count.fetch_add(1, std::memory_order_acq_rel);
        if (!m_stopping.load(std::memory_order_acquire)) {
            ServeConnection(connection);
        }
        {
            std::lock_guard<std::mutex> lock(m_active_mutex);
            m_active.erase(connection.get());
        }
        m_active_count.fetch_sub(1, std::memory_order_acq_rel);
        (void)connection->close();
    }
}

bool WsServer::ReadHandshake(const net::Socket::Ptr& connection, http::Request& request,
                             std::string& pending) {
    // 握手请求没有 body：max_body_bytes=0 让任何声明的 body 都直接被 Parser 拒绝。
    http::ParserLimits limits;
    limits.max_header_bytes = m_config.max_header_bytes;
    limits.max_body_bytes = 0;
    http::Parser parser(limits);
    // 常见 Upgrade 请求头 <512 字节；缓冲只在本调用内存在，握手返回即释放。
    // 用堆缓冲而不是栈数组：Fiber 初始栈只有 1 页（4 KiB），在栈上再压
    // 1 KiB 会把栈顶推到第二页，使每条连接多驻留 1 页（实测 20k 时 80 MB）。
    std::vector<char> buffer(1024);
    for (;;) {
        if (m_stopping.load(std::memory_order_acquire)) {
            return false;
        }
        const auto count = connection->recv(buffer.data(), buffer.size());
        if (count.transferred <= 0) {
            return false;
        }
        const auto parsed = parser.feed(
            std::string_view(buffer.data(), static_cast<std::size_t>(count.transferred)),
            request);
        if (parsed.state == http::ParseState::Error) {
            return false;
        }
        if (parsed.state == http::ParseState::Complete) {
            // Parser 可能把紧随 Upgrade 请求之后的首个 WebSocket 帧一起读进
            // 缓冲区，必须交给调用方注入 base WebSocket，否则首帧会被丢弃。
            pending = parser.take_remaining();
            return true;
        }
    }
}

void WsServer::ServeConnection(const net::Socket::Ptr& connection) {
    (void)connection->set_recv_timeout(m_config.handshake_timeout);
    (void)connection->set_send_timeout(m_config.handshake_timeout);

    http::Request request;
    // Parser 可能把紧随 Upgrade 请求之后的首个 WebSocket 帧一起读进缓冲区，
    // 必须通过 pending 注入 base WebSocket，否则首帧会被静默丢弃。
    std::string pending;
    if (!ReadHandshake(connection, request, pending)) {
        return;
    }

    std::string key;
    std::string reason;
    if (!net::WebSocket::ValidateUpgradeRequest(request, key, &reason)) {
        m_rejected.fetch_add(1, std::memory_order_acq_rel);
        RejectHandshake(connection);
        return;
    }

    auto websocket = net::WebSocket::AcceptWithPending(connection, request, std::move(pending),
                                                       m_config.websocket, nullptr);
    if (!websocket) {
        m_rejected.fetch_add(1, std::memory_order_acq_rel);
        return;
    }
    // 握手完成后帧层超时由 base 的 io_timeout 逐次传入，socket 默认值恢复为不限时。
    (void)connection->set_recv_timeout(net::Socket::Duration::max());
    (void)connection->set_send_timeout(net::Socket::Duration::max());

    std::string peer;
    if (const auto remote = connection->remote_address()) {
        peer = remote->to_string();
    }
    const auto id = m_next_connection_id.fetch_add(1, std::memory_order_acq_rel);
    auto ws_connection = WsConnection::Ptr(
        new WsConnection(id, websocket, std::move(request), std::move(peer)));
    m_handshakes.fetch_add(1, std::memory_order_acq_rel);

    // OnConnection 可以保存 Ptr 做主动推送，也可以直接 Close 拒绝服务。
    if (const auto connection_handler = FindConnectionHandler()) {
        try {
            connection_handler(ws_connection);
        } catch (...) {
            // 回调异常不能穿透线程边界：关闭当前连接，server 继续服务其他连接。
            ws_connection->MarkClosed(0);
        }
    }

    while (!m_stopping.load(std::memory_order_acquire) && ws_connection->IsOpen()) {
        net::WebSocketMessage message;
        const auto result = websocket->read_message(message);
        if (!result.ok()) {
            break;
        }
        if (message.opcode == net::WebSocketOpcode::Close) {
            // base 已完成回 Close 帧；这里只记录对端关闭码并结束读循环。
            ws_connection->MarkClosed(CloseCodeFromPayload(message.payload));
            break;
        }
        if (message.opcode != net::WebSocketOpcode::Text &&
            message.opcode != net::WebSocketOpcode::Binary) {
            continue;
        }
        m_messages.fetch_add(1, std::memory_order_acq_rel);
        const auto message_handler = FindMessageHandler();
        if (!message_handler) {
            continue;
        }
        try {
            message_handler(ws_connection, message);
        } catch (...) {
            break;
        }
    }
    ws_connection->MarkClosed(0);
}

void WsServer::RejectHandshake(const net::Socket::Ptr& connection) noexcept {
    try {
        http::Response response;
        response.status = http::Status::BadRequest;
        response.header.set("Content-Type", "text/plain; charset=utf-8");
        response.body = "websocket upgrade required";
        response.close = true;
        const std::string wire = response.to_string();
        net::SocketStream stream(connection, false);
        (void)stream.write_all(wire.data(), wire.size());
    } catch (...) {
        // noexcept 路径：写 400 失败不影响调用方，连接随后由 worker 关闭。
    }
}

WsServer::ConnectionHandler WsServer::FindConnectionHandler() const {
    std::lock_guard<std::mutex> lock(m_handler_mutex);
    return m_connection_handler;
}

WsServer::MessageHandler WsServer::FindMessageHandler() const {
    std::lock_guard<std::mutex> lock(m_handler_mutex);
    return m_message_handler;
}

void WsServer::CloseAllConnections() noexcept {
    // shutdown(2) 是立即返回的系统调用，持锁遍历不会阻塞在慢连接上；
    // 不复制 shared_ptr 是为了让本函数在 Stop() 的 noexcept 路径里零分配。
    std::lock_guard<std::mutex> lock(m_active_mutex);
    for (const auto& entry : m_active) {
        if (entry.second) {
            (void)entry.second->shutdown(SHUT_RDWR);
        }
    }
}

void WsServer::JoinWorkers() noexcept {
    const auto self = std::this_thread::get_id();
    for (auto& worker : m_workers) {
        if (!worker.joinable()) {
            continue;
        }
        // handler 内调用 Stop() 时当前线程就是 worker：join 自己会抛
        // resource_deadlock_would_occur，而让 joinable thread 析构会 terminate，
        // 因此只能 detach（文档同时要求不要在 handler 内 Stop）。
        if (worker.get_id() == self) {
            worker.detach();
            continue;
        }
        try {
            worker.join();
        } catch (...) {
            // 同上：join 失败不阻止其余线程收尾。
        }
    }
    m_workers.clear();
}

void WsServer::CloseListener() noexcept {
    if (m_listener) {
        (void)m_listener->close();
        m_listener.reset();
    }
    m_local_address.clear();
    m_port = 0;
}

}  // namespace go2cpp::bento
