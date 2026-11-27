#pragma once

/**
 * @file websocket_transport.hpp
 * @brief 把项目已有的 `net::WebSocket` 接入 RPC：每条 WebSocket 二进制消息承载一段字节流。
 *
 * @details
 * RPC 的 `Transport` 接口是**字节流**（`WriteAll` / `Read`），而 WebSocket 是
 * **消息流**。适配规则很直接：
 *
 * - `WriteAll(data, size)`：把这段字节作为**一条**二进制消息发出去。上层
 *   （`Client` / `ServerConnection`）每次总是写一整帧，因此一条消息 = 一帧；
 * - `Read(buf, size)`：优先从当前消息的剩余字节拷贝；当前消息读空后再
 *   `read_message()` 取下一整条消息并缓存。这样帧层看到的仍然是连续字节流，
 *   `FrameCodec` 的半包/粘包逻辑不需要改动；
 * - `Close()`：发 Close 帧并标记关闭，唤醒阻塞中的读。
 *
 * ## 用法
 *
 * 服务端（已完成 HTTP 升级后）：
 * @code
 *   auto ws = net::WebSocket::Accept(socket, upgrade_request);
 *   server.AddConnection(std::make_unique<rpc::WebSocketTransport>(ws));
 * @endcode
 *
 * 客户端：
 * @code
 *   auto ws = net::WebSocket::Connect(socket, host, "/rpc");
 *   rpc::Client client(std::make_unique<rpc::WebSocketTransport>(ws));
 * @endcode
 *
 * ## 边界
 *
 * - 本适配器不负责 HTTP 握手、路由、鉴权；这些仍由 `net::WebSocket` 与上层完成；
 * - 文本消息会被当作字节流接受（服务端/客户端都应发二进制，见 `WriteAll`）；
 * - 单条消息上限由 `WebSocketConfig::max_message_payload` 决定，默认 64 MiB，
 *   大于 RPC 默认帧上限（4 MiB），因此不会成为瓶颈；
 * - `Read` 只允许一个线程调用（RPC 每条连接只有一个读线程），`WriteAll` 可多线程
 *   （WebSocket 内部写锁串行化）。
 *
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "go2cpp/network/http2/tls_transport.hpp"
#include "go2cpp/network/socket.hpp"
#include "go2cpp/network/websocket.hpp"
#include "go2cpp/rpc/status.hpp"
#include "go2cpp/rpc/transport.hpp"

#if !defined(_WIN32)
#include <cerrno>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace go2cpp::rpc {

namespace detail {

/**
 * @brief wss 的 TLS ↔ 本地 socketpair 桥接状态。
 *
 * @details `net::WebSocket` 只能跑在 `net::Socket` 上，而 `Socket` 是 final
 *          的具体类、无法注入 TLS 字节流。wss 因此采用「TLS 终止到本地
 *          socketpair」的桥接：后台线程把 `net::http2::TlsTransport` 解密出的
 *          字节写进 socketpair 一端，WebSocket 使用另一端。
 *
 *          仅 POSIX 会实例化（`socketpair`）；Windows 分支保留结构以便头文件
 *          跨平台编译，`Connect()` 在 Windows 上返回 kUnimplemented。
 */
struct WssState {
    std::shared_ptr<net::http2::TlsTransport> tls;  ///< 已握手的 TLS 客户端。
    int bridge_fd{-1};                              ///< socketpair 的桥接端。
    int tls_poll_fd{-1};  ///< TLS 底层 fd 的 dup，仅供 poll 可读通知。
    std::thread bridge;   ///< 唯一驱动 TLS 的桥接线程（读写串行）。
    std::atomic<bool> stop{false};                  ///< 停止标志。
};

#if !defined(_WIN32)
/**
 * @brief 停掉桥接线程并关闭桥接 fd（幂等；仅供 Close 路径调用）。
 * @param state 桥接状态；空则直接返回。
 * @note 先 `shutdown` 唤醒阻塞的 poll/send/recv，再 `Cancel()` TLS 读，最后
 *       join 唯一的桥接线程；`TlsTransport` 自始至终只被这一个线程驱动。
 */
inline void ShutdownWss(const std::shared_ptr<WssState>& state) noexcept {
    if (state == nullptr) {
        return;
    }
    state->stop.store(true, std::memory_order_release);
    if (state->bridge_fd >= 0) {
        (void)::shutdown(state->bridge_fd, SHUT_RDWR);
    }
    if (state->tls != nullptr) {
        state->tls->Cancel();
    }
    if (state->bridge.joinable()) {
        state->bridge.join();
    }
    if (state->bridge_fd >= 0) {
        (void)::close(state->bridge_fd);
        state->bridge_fd = -1;
    }
    if (state->tls_poll_fd >= 0) {
        (void)::close(state->tls_poll_fd);
        state->tls_poll_fd = -1;
    }
    if (state->tls != nullptr) {
        state->tls->Close();
    }
}
#else
inline void ShutdownWss(const std::shared_ptr<WssState>&) noexcept {}
#endif

}  // namespace detail

/**
 * @brief 基于 `net::WebSocket` 的 RPC 传输。
 */
class WebSocketTransport final : public Transport {
   public:
    /**
     * @brief 接管一条已完成握手的 WebSocket。
     * @param socket WebSocket 对象（所有权共享）。
     */
    explicit WebSocketTransport(net::WebSocket::Ptr socket) : m_socket(std::move(socket)) {}

    /**
     * @brief wss 的 TLS 参数与 WebSocket 帧参数（`Connect(url)` 使用）。
     *
     * @details 默认值即安全默认：校验证书链 + 主机名。自签名证书仅测试时
     *          显式 `verify_peer = false`。`ws://` 路径忽略这些 TLS 字段。
     */
    struct WssOptions {
        bool verify_peer{true};                         ///< 校验证书链与主机名。
        std::string ca_file;                            ///< 显式 CA（PEM）；空则系统信任库。
        std::string ca_path;                            ///< CA 目录。
        std::string server_name;                        ///< SNI/校验名；空则用 URL host。
        std::chrono::milliseconds tls_timeout{10000};   ///< TLS 握手/单次 IO 超时。
        net::WebSocketConfig websocket{};               ///< WebSocket 帧参数。
    };

    /// @brief 解析后的 WebSocket URL（`ParseUrl` 输出）。
    struct WebSocketUrl {
        std::string scheme;       ///< `"ws"` 或 `"wss"`。
        std::string host;         ///< 主机（IPv6 不含方括号）。
        std::uint16_t port{0};    ///< 端口（缺省 80/443）。
        std::string target{"/"};  ///< 请求路径（含 query）。
        std::string host_header;  ///< Host 头值（非默认端口带端口）。
        /// @brief 是否 wss。
        bool secure() const noexcept { return scheme == "wss"; }
    };

    /**
     * @brief 解析 `ws://` / `wss://` URL。
     * @param url 完整 URL，如 `wss://example.com:8443/rpc?x=1`。
     * @param out 解析结果（非空）。
     * @param status 失败时写入 kInvalidArgument；可为 nullptr。
     * @return 成功 true。
     */
    static bool ParseUrl(std::string_view url, WebSocketUrl* out, Status* status);

    /**
     * @brief 在已连接的 TCP socket 上建立 RPC WebSocket 传输（ws 或 wss）。
     *
     * @details
     * - `ws://`：直接做 WebSocket 握手（与旧路径完全一致，默认行为不变）；
     * - `wss://`：先用 `net::http2::TlsTransport` 做 TLS 握手（证书/主机名
     *   校验默认开启），再用本地 socketpair 把 TLS 字节流桥接给
     *   `net::WebSocket`（见 `detail::WssState`）。
     *
     * @param connected_socket 已完成 TCP 连接、且尚未发送任何字节的 socket。
     * @param url `ws://` 或 `wss://` URL；host 用于 Host 头，wss 时也用于 SNI。
     * @param options TLS 与 WebSocket 参数。
     * @param status 失败状态。
     * @return 成功返回传输；失败返回 nullptr。
     * @note wss 桥接仅 POSIX（依赖 socketpair）；Windows 返回 kUnimplemented。
     */
    static std::unique_ptr<WebSocketTransport> Connect(
        net::Socket::Ptr connected_socket, std::string_view url,
        const WssOptions& options, Status* status = nullptr);

    /// @brief 便捷重载：使用默认 `WssOptions`（安全默认）。
    /// @note 不写成 `const WssOptions& = WssOptions()`：`WssOptions` 是嵌套类，
    ///       C++ 不允许在封装类完成前使用其默认成员初始化器（编译错误）。
    static std::unique_ptr<WebSocketTransport> Connect(
        net::Socket::Ptr connected_socket, std::string_view url,
        Status* status = nullptr);

    ~WebSocketTransport() override { Close(); }

    WebSocketTransport(const WebSocketTransport&) = delete;
    WebSocketTransport& operator=(const WebSocketTransport&) = delete;

    /**
     * @brief 把一段字节作为一条二进制消息发送。
     * @param data 数据（`size == 0` 时发空消息）。
     * @param size 字节数。
     * @param status 失败状态。
     * @return 成功 true。
     */
    bool WriteAll(const void* data, std::size_t size, Status* status) override {
        if (m_closed.load(std::memory_order_acquire)) {
            if (status != nullptr) {
                *status = Status(StatusCode::kUnavailable, "websocket transport closed");
            }
            return false;
        }
        if (m_socket == nullptr) {
            if (status != nullptr) {
                *status = Status(StatusCode::kFailedPrecondition, "null websocket");
            }
            return false;
        }
        const char* bytes = size == 0 ? "" : static_cast<const char*>(data);
        const net::WebSocketResult result =
            m_socket->send_binary(std::string_view(bytes, size));
        if (!result.ok()) {
            if (status != nullptr) {
                *status = Status(StatusCode::kUnavailable,
                                 "websocket send: " + result.message);
            }
            return false;
        }
        if (status != nullptr) {
            *status = Status::Ok();
        }
        return true;
    }

    /**
     * @brief 从当前消息剩余字节读取；不足时取下一条 WebSocket 消息。
     * @param data 目标缓冲。
     * @param size 容量。
     * @param status 失败状态。
     * @return 实际字节数；0 表示对端关闭；-1 表示错误。
     */
    std::ptrdiff_t Read(void* data, std::size_t size, Status* status) override {
        if (size == 0) {
            if (status != nullptr) {
                *status = Status::Ok();
            }
            return 0;
        }
        while (m_offset >= m_pending.size()) {
            if (m_closed.load(std::memory_order_acquire) || m_socket == nullptr) {
                if (status != nullptr) {
                    *status = Status(StatusCode::kUnavailable, "websocket transport closed");
                }
                return 0;
            }
            net::WebSocketMessage message;
            const net::WebSocketResult result = m_socket->read_message(message);
            if (!result.ok()) {
                // 对端正常关闭：read_message 可能返回 Closed。
                if (status != nullptr) {
                    *status = (result.error == net::WebSocketError::Closed)
                                  ? Status::Ok()
                                  : Status(StatusCode::kUnavailable,
                                           "websocket read: " + result.message);
                }
                return result.error == net::WebSocketError::Closed ? 0 : -1;
            }
            m_pending = std::move(message.payload);
            m_offset = 0;
            if (m_pending.empty()) {
                continue;  // 空消息：跳过，继续等下一条。
            }
        }
        const std::size_t available = m_pending.size() - m_offset;
        const std::size_t copied = available < size ? available : size;
        std::memcpy(data, m_pending.data() + m_offset, copied);
        m_offset += copied;
        if (m_offset >= m_pending.size()) {
            m_pending.clear();
            m_offset = 0;
        }
        if (status != nullptr) {
            *status = Status::Ok();
        }
        return static_cast<std::ptrdiff_t>(copied);
    }

    /// @brief 关闭（发 Close 帧、停 TLS 桥接并唤醒读）。
    void Close() noexcept override {
        if (m_closed.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        detail::ShutdownWss(m_wss);
        m_wss.reset();
        if (m_socket != nullptr) {
            (void)m_socket->close(1000, "rpc shutdown");
        }
    }

    /// @brief 底层 socket 句柄（诊断用）。
    /// @note 返回 `SocketHandle` 而非 `int`：Windows 的 `SOCKET` 是 64 位，`int`
    ///       会截断高 32 位（本项目踩过的 P0）；POSIX 上二者同宽，源码兼容。
    SocketHandle fd() const noexcept override {
        if (m_socket == nullptr) {
            return kInvalidSocket;
        }
        const net::Socket::Ptr socket = m_socket->socket();
        return socket != nullptr ? socket->fd() : kInvalidSocket;
    }

    /// @brief 是否已关闭。
    bool closed() const noexcept { return m_closed.load(std::memory_order_acquire); }

   private:
    net::WebSocket::Ptr m_socket;             ///< WebSocket 对象。
    std::shared_ptr<detail::WssState> m_wss;  ///< wss 桥接状态（ws 时为空）。
    std::string m_pending;             ///< 当前消息未消费的字节。
    std::size_t m_offset = 0;          ///< `m_pending` 的读游标。
    std::atomic<bool> m_closed{false}; ///< 关闭标志。
};

// ---------------------------------------------------------------------------
// wss 支持：URL 解析 + TLS 桥接客户端
// ---------------------------------------------------------------------------

inline bool WebSocketTransport::ParseUrl(std::string_view url, WebSocketUrl* out,
                                         Status* status) {
    const auto fail = [status](const char* message) {
        if (status != nullptr) {
            *status = Status(StatusCode::kInvalidArgument,
                             std::string("websocket url: ") + message);
        }
        return false;
    };
    if (out == nullptr) {
        return fail("null output");
    }
    const std::size_t scheme_end = url.find("://");
    if (scheme_end == std::string_view::npos || scheme_end == 0) {
        return fail("missing scheme");
    }
    std::string scheme(url.substr(0, scheme_end));
    for (char& c : scheme) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    if (scheme != "ws" && scheme != "wss") {
        return fail("scheme must be ws or wss");
    }
    const std::string_view rest = url.substr(scheme_end + 3);
    const std::size_t authority_end = rest.find_first_of("/?");
    const std::string_view authority = rest.substr(0, authority_end);
    const std::string_view tail = authority_end == std::string_view::npos
                                      ? std::string_view{}
                                      : rest.substr(authority_end);
    if (authority.empty()) {
        return fail("empty host");
    }
    std::string host;
    std::string_view port_text;
    if (authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string_view::npos) {
            return fail("unterminated ipv6 host");
        }
        host.assign(authority.substr(1, close - 1));
        const std::string_view after = authority.substr(close + 1);
        if (!after.empty()) {
            if (after.front() != ':') {
                return fail("bad port");
            }
            port_text = after.substr(1);
        }
    } else {
        const std::size_t colon = authority.rfind(':');
        if (colon != std::string_view::npos) {
            if (authority.find(':') != colon) {
                return fail("ipv6 host must use brackets");
            }
            host.assign(authority.substr(0, colon));
            port_text = authority.substr(colon + 1);
        } else {
            host.assign(authority);
        }
    }
    if (host.empty()) {
        return fail("empty host");
    }
    const std::uint16_t default_port = scheme == "wss" ? 443 : 80;
    std::uint16_t port = default_port;
    if (!port_text.empty()) {
        if (port_text.size() > 5) {
            return fail("bad port");
        }
        unsigned value = 0;
        for (const char c : port_text) {
            if (c < '0' || c > '9') {
                return fail("bad port");
            }
            value = value * 10U + static_cast<unsigned>(c - '0');
        }
        if (value == 0 || value > 65535U) {
            return fail("bad port");
        }
        port = static_cast<std::uint16_t>(value);
    }
    std::string target;
    if (tail.empty()) {
        target = "/";
    } else if (tail.front() == '/') {
        target.assign(tail);
    } else {
        target = "/" + std::string(tail);
    }
    std::string host_header = host.find(':') != std::string::npos ? "[" + host + "]" : host;
    if (port != default_port) {
        host_header += ":" + std::to_string(port);
    }
    out->scheme = std::move(scheme);
    out->host = std::move(host);
    out->port = port;
    out->target = std::move(target);
    out->host_header = std::move(host_header);
    if (status != nullptr) {
        *status = Status::Ok();
    }
    return true;
}

inline std::unique_ptr<WebSocketTransport> WebSocketTransport::Connect(
    net::Socket::Ptr connected_socket, std::string_view url, Status* status) {
    return Connect(std::move(connected_socket), url, WssOptions{}, status);
}

inline std::unique_ptr<WebSocketTransport> WebSocketTransport::Connect(
    net::Socket::Ptr connected_socket, std::string_view url,
    const WssOptions& options, Status* status) {
    WebSocketUrl parsed;
    if (!ParseUrl(url, &parsed, status)) {
        return nullptr;
    }
    if (connected_socket == nullptr) {
        if (status != nullptr) {
            *status = Status(StatusCode::kInvalidArgument,
                             "websocket connect: null socket");
        }
        return nullptr;
    }
    if (!parsed.secure()) {
        net::WebSocketResult result;
        net::WebSocket::Ptr ws = net::WebSocket::Connect(
            std::move(connected_socket), parsed.host_header, parsed.target,
            options.websocket, &result);
        if (ws == nullptr) {
            if (status != nullptr) {
                *status = Status(StatusCode::kUnavailable,
                                 "websocket handshake: " + result.message);
            }
            return nullptr;
        }
        if (status != nullptr) {
            *status = Status::Ok();
        }
        return std::unique_ptr<WebSocketTransport>(new WebSocketTransport(std::move(ws)));
    }
#if defined(_WIN32)
    (void)options;
    if (status != nullptr) {
        *status = Status(StatusCode::kUnimplemented,
                         "wss: TLS bridge requires POSIX socketpair");
    }
    return nullptr;
#else
    const std::string server_name =
        options.server_name.empty() ? parsed.host : options.server_name;
    // TlsTransport 拥有原 socket；dup 一个 fd 只用于 poll「TLS 有新字节」，
    // 不参与 SSL 读写，因此不破坏 TlsTransport 的单驱动约定。
    const int tls_poll_fd = ::dup(connected_socket->fd());
    if (tls_poll_fd < 0) {
        if (status != nullptr) {
            *status = Status(StatusCode::kInternal, "wss: dup tls fd failed");
        }
        return nullptr;
    }
    std::unique_ptr<net::http2::TlsTransport> tls = net::http2::TlsTransport::CreateClient(
        std::move(connected_socket), server_name, options.verify_peer,
        options.tls_timeout, options.ca_file, options.ca_path);
    if (tls == nullptr) {
        (void)::close(tls_poll_fd);
        if (status != nullptr) {
            *status = Status(StatusCode::kFailedPrecondition,
                             "wss: TLS client create failed (OpenSSL/CA config?)");
        }
        return nullptr;
    }
    std::string tls_error;
    if (!tls->Handshake(&tls_error)) {
        (void)::close(tls_poll_fd);
        if (status != nullptr) {
            *status = Status(StatusCode::kUnavailable,
                             "wss tls handshake: " + tls_error);
        }
        return nullptr;
    }
    int pair[2] = {-1, -1};
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) {
        (void)::close(tls_poll_fd);
        if (status != nullptr) {
            *status = Status(StatusCode::kInternal, "wss: socketpair failed");
        }
        return nullptr;
    }
    net::Socket::Ptr ws_socket = net::Socket::FromFd(pair[1], AF_UNIX, SOCK_STREAM);
    if (ws_socket == nullptr) {
        (void)::close(pair[0]);
        (void)::close(pair[1]);
        (void)::close(tls_poll_fd);
        if (status != nullptr) {
            *status = Status(StatusCode::kInternal, "wss: wrap socketpair failed");
        }
        return nullptr;
    }
    auto state = std::make_shared<detail::WssState>();
    state->tls = std::shared_ptr<net::http2::TlsTransport>(std::move(tls));
    state->bridge_fd = pair[0];
    state->tls_poll_fd = tls_poll_fd;
    std::unique_ptr<WebSocketTransport> transport(new WebSocketTransport(nullptr));
    transport->m_wss = state;
    // 单线程桥接：TlsTransport 明示「非线程安全，只由一个 Fiber 驱动」。
    // 旧实现用两个线程并发 Read/Write，会偶发握手中断/数据不达（台账 C38）；
    // 这里用 poll 同时等 TLS fd 与 socketpair，读到哪边就串行处理哪边。
    state->bridge = std::thread([state]() {
        std::uint8_t buffer[16384];
        while (!state->stop.load(std::memory_order_acquire)) {
            ::pollfd fds[2] = {};
            fds[0].fd = state->tls_poll_fd;
            fds[0].events = POLLIN;
            fds[1].fd = state->bridge_fd;
            fds[1].events = POLLIN;
            const int ready = ::poll(fds, 2, 100);
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (ready == 0) {
                continue;
            }
            // 下行：TLS -> socketpair。
            if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                const std::size_t size = state->tls->Read(buffer, sizeof(buffer));
                if (size > 0) {
                    std::size_t offset = 0;
                    while (offset < size) {
                        // 对端已关闭时不能写：MSG_NOSIGNAL 避免进程 SIGPIPE。
                        const ssize_t written = ::send(
                            state->bridge_fd,
                            reinterpret_cast<const char*>(buffer) + offset,
                            size - offset, MSG_NOSIGNAL);
                        if (written <= 0) {
                            if (written < 0 && errno == EINTR) {
                                continue;
                            }
                            state->stop.store(true, std::memory_order_release);
                            break;
                        }
                        offset += static_cast<std::size_t>(written);
                    }
                    if (state->stop.load(std::memory_order_acquire)) {
                        break;
                    }
                } else if (state->tls->Closed()) {
                    break;
                }
            }
            // 上行：socketpair -> TLS。
            if ((fds[1].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                const ssize_t size = ::recv(state->bridge_fd, buffer, sizeof(buffer), 0);
                if (size <= 0) {
                    if (size < 0 && errno == EINTR) {
                        continue;
                    }
                    break;
                }
                const std::size_t written = state->tls->Write(
                    buffer, static_cast<std::size_t>(size));
                if (written != static_cast<std::size_t>(size)) {
                    break;
                }
            }
        }
        state->stop.store(true, std::memory_order_release);
        (void)::shutdown(state->bridge_fd, SHUT_RDWR);
    });
    net::WebSocketResult result;
    net::WebSocket::Ptr ws = net::WebSocket::Connect(
        std::move(ws_socket), parsed.host_header, parsed.target,
        options.websocket, &result);
    if (ws == nullptr) {
        transport->Close();
        if (status != nullptr) {
            *status = Status(StatusCode::kUnavailable,
                             "websocket handshake over tls: " + result.message);
        }
        return nullptr;
    }
    transport->m_socket = std::move(ws);
    if (status != nullptr) {
        *status = Status::Ok();
    }
    return transport;
#endif
}

}  // namespace go2cpp::rpc
