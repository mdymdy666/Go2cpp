/**
 * @file test_bento_hardening.cpp
 * @brief Bento hardening tests: HTTP lifecycle, WS frame budget, seams, error bridge.
 *
 * @details Supplements the existing bento tests with checks that target the
 *          industrial-audit findings:
 *          1. HttpServer can be re-used (Listen/Start/Stop/Listen again) and
 *             really releases the port after Stop();
 *          2. keep-alive connections are closed once max_requests_per_connection
 *             is reached (lifecycle bound, no silent hang);
 *          3. WsServer forwards a tightened WebSocketConfig.max_frame_payload to
 *             the base frame parser (oversized frame => connection closed);
 *          4. WsServer's default WS budgets are the tightened 1 MiB frame /
 *             8 MiB message (configurable upward per server);
 *          5. PeerHub and Relay are final, non-polymorphic classes (no virtual
 *             seam for tests or alternative transports);
 *          6. bento::error bridge flattens wrapped chains to a leaf (code from
 *             the innermost node, message text concatenated) and preserves
 *             JoinError structure.
 *
 *          Pure ASCII. Runs against real loopback sockets; no external network.
 *
 * @author go2cpp contributors
 * @date 2026-11-18
 * @copyright MIT License
 */

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <type_traits>

#include "go2cpp/bento/error/bridge.hpp"
#include "go2cpp/bento/net/http_server.hpp"
#include "go2cpp/bento/net/peer_hub.hpp"
// B-01 回归：relay.hpp 必须先于 ws_server.hpp，确保 `bento::net` 已被
// 声明时 ws_server.hpp 仍能自包含（未限定的 net:: 会解析到 bento::net）。
#include "go2cpp/bento/net/relay.hpp"
#include "go2cpp/bento/net/ws_server.hpp"
#include "test_util.hpp"

namespace {

using go2cpp::bento::HttpServer;
using go2cpp::bento::HttpServerConfig;
using go2cpp::bento::WsServer;
using go2cpp::bento::WsServerConfig;
using go2cpp::net::DialTCP;
using go2cpp::net::Socket;
using go2cpp::net::SocketStream;

using std::chrono::milliseconds;
using std::chrono::steady_clock;

class RawClient {
public:
    bool Connect(std::uint16_t port) {
        m_socket = DialTCP("127.0.0.1", port, milliseconds(2000));
        return static_cast<bool>(m_socket);
    }

    bool Send(std::string_view raw) {
        if (!m_socket) {
            return false;
        }
        SocketStream stream(m_socket, false);
        return stream.write_all(raw.data(), raw.size());
    }

    bool ReadUntil(std::string_view needle, std::string& collected, int timeout_ms) {
        if (!m_socket) {
            return false;
        }
        m_socket->set_recv_timeout(milliseconds(100));
        const auto deadline = steady_clock::now() + milliseconds(timeout_ms);
        while (steady_clock::now() < deadline) {
            if (collected.find(needle) != std::string::npos) {
                return true;
            }
            char buffer[4096];
            const auto count = m_socket->recv(buffer, sizeof(buffer));
            if (count.transferred > 0) {
                collected.append(buffer, static_cast<std::size_t>(count.transferred));
            }
        }
        return collected.find(needle) != std::string::npos;
    }

    bool WaitForEof(int timeout_ms) {
        if (!m_socket) {
            return false;
        }
        m_socket->set_recv_timeout(milliseconds(100));
        const auto deadline = steady_clock::now() + milliseconds(timeout_ms);
        while (steady_clock::now() < deadline) {
            char buffer[256];
            const auto count = m_socket->recv(buffer, sizeof(buffer));
            if (count.transferred == 0) {
                return true;
            }
            if (count.transferred < 0 && count.error != ETIMEDOUT && count.error != EAGAIN &&
                count.error != EWOULDBLOCK) {
                return true;
            }
        }
        return false;
    }

    void Close() {
        if (m_socket) {
            (void)m_socket->close();
            m_socket.reset();
        }
    }

private:
    Socket::Ptr m_socket;
};

const char kGetRoot[] =
    "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";

/// Send one GET on a fresh connection and require a 200 response.
bool FetchStatus(HttpServer& server, const char* path, int* status_out) {
    RawClient client;
    if (!client.Connect(server.Port())) {
        return false;
    }
    const std::string request = std::string("GET ") + path +
                                " HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                "Connection: close\r\n\r\n";
    if (!client.Send(request)) {
        return false;
    }
    std::string wire;
    if (!client.ReadUntil("\r\n\r\n", wire, 2000)) {
        return false;
    }
    if (wire.find("HTTP/1.1 200") == std::string::npos) {
        return false;
    }
    if (status_out != nullptr) {
        *status_out = 200;
    }
    client.Close();
    return true;
}

void TestHttpRestartLifecycle() {
    HttpServer server;
    server.OnRequest([](const go2cpp::http::Request&) {
        go2cpp::http::Response response;
        response.status = go2cpp::http::Status::OK;
        response.body = "ok";
        return response;
    });

    BENTO_CHECK(server.Listen("127.0.0.1", 0).ok());
    const std::uint16_t first_port = server.Port();
    BENTO_CHECK(first_port != 0);
    server.Route(go2cpp::http::Method::Get, "/routed",
                 [](const go2cpp::http::Request&) {
                     go2cpp::http::Response response;
                     response.status = go2cpp::http::Status::OK;
                     response.body = "routed";
                     return response;
                 });
    BENTO_CHECK(server.Start().ok());
    BENTO_CHECK(server.IsRunning());
    BENTO_CHECK(server.LocalAddress().find("127.0.0.1") != std::string::npos);
    int status = 0;
    BENTO_CHECK(FetchStatus(server, "/", &status));
    BENTO_CHECK_EQ(status, 200);
    {
        RawClient routed;
        BENTO_CHECK(routed.Connect(server.Port()));
        BENTO_CHECK(routed.Send(
            "GET /routed HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n"));
        std::string wire;
        BENTO_CHECK(routed.ReadUntil("routed", wire, 2000));
        routed.Close();
    }

    server.Stop();
    BENTO_CHECK(!server.IsRunning());
    BENTO_CHECK_EQ(server.Port(), std::uint16_t{0});
    BENTO_CHECK(server.LocalAddress().empty());

    // Re-listen on the same instance: Stop() must have released the listener.
    BENTO_CHECK(server.Listen("127.0.0.1", 0).ok());
    BENTO_CHECK(server.Port() != 0);
    BENTO_CHECK(server.Start().ok());
    BENTO_CHECK(server.IsRunning());
    BENTO_CHECK(FetchStatus(server, "/", &status));
    BENTO_CHECK_EQ(status, 200);
    server.Stop();
    BENTO_CHECK(!server.IsRunning());
    BENTO_CHECK_EQ(server.Port(), std::uint16_t{0});
}

void TestHttpKeepAliveLimitClosesConnection() {
    HttpServerConfig config;
    config.max_requests_per_connection = 1;
    HttpServer server;
    server.OnRequest([](const go2cpp::http::Request&) {
        go2cpp::http::Response response;
        response.status = go2cpp::http::Status::OK;
        response.body = "one";
        return response;
    });
    BENTO_CHECK(server.Listen("127.0.0.1", 0, config).ok());
    BENTO_CHECK_EQ(server.config().max_requests_per_connection, std::size_t{1});
    BENTO_CHECK(server.Start().ok());

    RawClient client;
    BENTO_CHECK(client.Connect(server.Port()));
    const std::string request =
        "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    BENTO_CHECK(client.Send(request));
    std::string wire;
    BENTO_CHECK(client.ReadUntil("one", wire, 2000));
    // B-02 回归：配额用尽的最后一条响应必须在序列化时就带
    // "Connection: close"，否则客户端按 RFC 7230 继续复用已关闭的连接。
    BENTO_CHECK(wire.find("Connection: close") != std::string::npos);
    BENTO_CHECK(client.WaitForEof(2000));
    client.Close();
    server.Stop();
}

std::string BuildHandshakeRequest() {
    return std::string("GET /ws HTTP/1.1\r\n")
           + "Host: 127.0.0.1\r\n"
           + "Upgrade: websocket\r\n"
           + "Connection: Upgrade\r\n"
           + "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
           + "Sec-WebSocket-Version: 13\r\n\r\n";
}

std::string BuildMaskedFrame(std::size_t payload_size, unsigned char opcode) {
    std::string frame;
    frame.push_back(static_cast<char>(0x80U | opcode));
    if (payload_size < 126) {
        frame.push_back(static_cast<char>(0x80U | payload_size));
    } else {
        frame.push_back(static_cast<char>(0x80U | 126U));
        frame.push_back(static_cast<char>((payload_size >> 8) & 0xFFU));
        frame.push_back(static_cast<char>(payload_size & 0xFFU));
    }
    const unsigned char mask[4] = {0x11, 0x22, 0x33, 0x44};
    frame.append(reinterpret_cast<const char*>(mask), 4);
    for (std::size_t i = 0; i < payload_size; ++i) {
        frame.push_back(static_cast<char>(static_cast<unsigned char>('a') ^ mask[i % 4]));
    }
    return frame;
}

void TestWsFrameBudgetForwarded() {
    WsServerConfig config;
    config.websocket.max_frame_payload = 64;
    config.websocket.max_message_payload = 128;
    WsServer server;
    BENTO_CHECK(server.Listen("127.0.0.1", 0, config).ok());
    BENTO_CHECK(server.Start().ok());

    RawClient client;
    BENTO_CHECK(client.Connect(server.Port()));
    BENTO_CHECK(client.Send(BuildHandshakeRequest()));
    std::string wire;
    BENTO_CHECK(client.ReadUntil("\r\n\r\n", wire, 2000));
    BENTO_CHECK(wire.find("101") != std::string::npos);
    BENTO_CHECK(server.ActiveConnections() >= 1);

    // 65-byte frame exceeds max_frame_payload=64: the server must drop the
    // connection instead of accepting the oversized frame.
    BENTO_CHECK(client.Send(BuildMaskedFrame(65, 0x2U)));
    BENTO_CHECK(client.WaitForEof(3000));
    // Counter is published after the 101 response, so read it after the close.
    BENTO_CHECK(server.Stats().handshakes >= 1);
    client.Close();
    server.Stop();
}

void TestWsDefaultBudgetsRecorded() {
    const WsServerConfig defaults;
    // B-04 回归：bento 服务端默认收紧到 1 MiB 帧 / 8 MiB 消息，
    // 不再继承 base 的 16 MiB / 64 MiB 连接级内存放大面。
    BENTO_CHECK_EQ(defaults.websocket.max_frame_payload,
                   std::size_t{1} * 1024 * 1024);
    BENTO_CHECK_EQ(defaults.websocket.max_message_payload,
                   std::size_t{8} * 1024 * 1024);
    BENTO_CHECK_EQ(defaults.websocket_prefetch_bytes, std::size_t{1024});
    BENTO_CHECK(defaults.websocket.auto_pong);
    BENTO_CHECK(defaults.websocket.validate_utf8);
}

void TestPeerHubRelaySeams() {
    // Contract audit: both classes are closed (final, no virtual functions).
    static_assert(std::is_final<go2cpp::bento::PeerHub>::value,
                  "PeerHub must stay final (recorded architecture debt)");
    static_assert(std::is_final<go2cpp::bento::net::Relay>::value,
                  "Relay must stay final (recorded architecture debt)");
    static_assert(!std::is_polymorphic<go2cpp::bento::PeerHub>::value,
                  "PeerHub has no virtual seam");
    static_assert(!std::is_polymorphic<go2cpp::bento::net::Relay>::value,
                  "Relay has no virtual seam");
    BENTO_CHECK(std::is_final<go2cpp::bento::PeerHub>::value);
    BENTO_CHECK(std::is_final<go2cpp::bento::net::Relay>::value);
    BENTO_CHECK(!std::has_virtual_destructor<go2cpp::bento::PeerHub>::value);
    BENTO_CHECK(!std::has_virtual_destructor<go2cpp::bento::net::Relay>::value);
}

void TestErrorBridgeLeafFlattening() {
    using go2cpp::bento::error::ErrorCode;
    using go2cpp::bento::error::ErrorPtr;
    using go2cpp::bento::error::FromGo2Cpp;
    using go2cpp::bento::error::Join;
    using go2cpp::bento::error::NewError;
    using go2cpp::bento::error::ToGo2Cpp;
    using go2cpp::bento::error::Wrap;

    const ErrorPtr leaf = NewError("leaf", ErrorCode::kDataLoss);
    const ErrorPtr db = Wrap(leaf, "db");
    const ErrorPtr root = Wrap(db, "api");

    const ::go2cpp::error::ErrorPtr bridged = ToGo2Cpp(root);
    BENTO_CHECK(static_cast<bool>(bridged));
    if (bridged) {
        // Innermost code wins; wrapper chain is flattened to one text node.
        BENTO_CHECK(bridged->Code() == ::go2cpp::error::ErrorCode::kCorruption);
        BENTO_CHECK(bridged->UnwrapAll().empty());
        BENTO_CHECK(bridged->Message().find("leaf") != std::string::npos);
        BENTO_CHECK(bridged->Message().find("api") != std::string::npos);
    }

    // Round trip through the adapter keeps the flattened message and code.
    const ErrorPtr back = FromGo2Cpp(bridged);
    BENTO_CHECK(static_cast<bool>(back));
    if (back) {
        // The adapter mirrors the (already leaf-ified) inner error: a leaf
        // stays a leaf, and its code maps back to the legacy vocabulary.
        BENTO_CHECK(!back->IsWrapping());
        BENTO_CHECK(back->Code() == ErrorCode::kDataLoss);
        const ::go2cpp::error::ErrorPtr twice = ToGo2Cpp(back);
        BENTO_CHECK(static_cast<bool>(twice));
        if (twice && bridged) {
            BENTO_CHECK_EQ(twice->Message(), bridged->Message());
            BENTO_CHECK(twice->Code() == bridged->Code());
        }
    }

    // JoinError keeps its aggregate structure across the bridge.
    const ErrorPtr joined =
        Join({NewError("a", ErrorCode::kNotFound), NewError("b", ErrorCode::kDataLoss)});
    const ::go2cpp::error::ErrorPtr joined_bridged = ToGo2Cpp(joined);
    BENTO_CHECK(static_cast<bool>(joined_bridged));
    if (joined_bridged) {
        const auto* as_join =
            dynamic_cast<const ::go2cpp::error::JoinError*>(joined_bridged.get());
        BENTO_CHECK(as_join != nullptr);
        BENTO_CHECK_EQ(joined_bridged->UnwrapAll().size(), std::size_t{2});
    }

    // Depth guard: a 200-deep wrapper chain must not recurse without bound.
    ErrorPtr deep = NewError("d0");
    for (int i = 0; i < 200; ++i) {
        deep = Wrap(deep, "w" + std::to_string(i));
    }
    const ::go2cpp::error::ErrorPtr deep_bridged = ToGo2Cpp(deep);
    BENTO_CHECK(static_cast<bool>(deep_bridged));
    BENTO_CHECK(deep_bridged && !deep_bridged->Message().empty());

    BENTO_CHECK(!ToGo2Cpp(ErrorPtr{}));
    BENTO_CHECK(!FromGo2Cpp(::go2cpp::error::ErrorPtr{}));
}

void TestErrorBridgePreservingChain() {
    using go2cpp::bento::error::ErrorCode;
    using go2cpp::bento::error::ErrorPtr;
    using go2cpp::bento::error::Join;
    using go2cpp::bento::error::NewError;
    using go2cpp::bento::error::ToGo2CppPreservingChain;
    using go2cpp::bento::error::Wrap;

    const ErrorPtr leaf = NewError("leaf", ErrorCode::kDataLoss);
    const ErrorPtr db = Wrap(leaf, "db");
    const ErrorPtr root = Wrap(db, "api");

    const ::go2cpp::error::ErrorPtr bridged = ToGo2CppPreservingChain(root);
    BENTO_CHECK(static_cast<bool>(bridged));
    if (bridged) {
        // B-06 回归：逐层 Wrap 后文本与来源逐字节一致，结构不再坍缩成叶子。
        BENTO_CHECK_EQ(bridged->Message(), root->Message());
        BENTO_CHECK(bridged->IsWrapping());
        BENTO_CHECK(bridged->TypeName() == "go2cpp.WrappedError");
        const std::vector<::go2cpp::error::ErrorPtr> direct = bridged->UnwrapAll();
        BENTO_CHECK_EQ(direct.size(), std::size_t{1});
        if (direct.size() == 1 && direct.front()) {
            BENTO_CHECK(direct.front()->IsWrapping());
            const std::vector<::go2cpp::error::ErrorPtr> deeper =
                direct.front()->UnwrapAll();
            BENTO_CHECK_EQ(deeper.size(), std::size_t{1});
            if (deeper.size() == 1 && deeper.front()) {
                BENTO_CHECK(!deeper.front()->IsWrapping());
                BENTO_CHECK(deeper.front()->Code() ==
                            ::go2cpp::error::ErrorCode::kCorruption);
                BENTO_CHECK_EQ(deeper.front()->Message(), std::string("leaf"));
            }
        }
    }

    // 多 cause：Join 的每个原因都保留（叶子化会丢掉第二个原因的错误码）。
    const ErrorPtr joined = Join({NewError("a", ErrorCode::kNotFound),
                                  NewError("b", ErrorCode::kDataLoss)});
    const ::go2cpp::error::ErrorPtr joined_bridged = ToGo2CppPreservingChain(joined);
    BENTO_CHECK(static_cast<bool>(joined_bridged));
    if (joined_bridged) {
        BENTO_CHECK(dynamic_cast<const ::go2cpp::error::JoinError*>(
                        joined_bridged.get()) != nullptr);
        const std::vector<::go2cpp::error::ErrorPtr> causes =
            joined_bridged->UnwrapAll();
        BENTO_CHECK_EQ(causes.size(), std::size_t{2});
        if (causes.size() == 2) {
            BENTO_CHECK(causes[0]->Code() == ::go2cpp::error::ErrorCode::kNotFound);
            BENTO_CHECK(causes[1]->Code() == ::go2cpp::error::ErrorCode::kCorruption);
        }
    }

    // 包装 + Join 混合：外层 Wrap 保留，内层 Join 的两个 cause 也保留。
    const ErrorPtr nested_src = Wrap(joined, "batch");
    const ::go2cpp::error::ErrorPtr nested = ToGo2CppPreservingChain(nested_src);
    BENTO_CHECK(static_cast<bool>(nested));
    if (nested) {
        BENTO_CHECK_EQ(nested->Message(), nested_src->Message());
        const ::go2cpp::error::ErrorPtr inner = nested->Unwrap();
        BENTO_CHECK(static_cast<bool>(inner));
        BENTO_CHECK(inner != nullptr &&
                    dynamic_cast<const ::go2cpp::error::JoinError*>(inner.get()) != nullptr);
        BENTO_CHECK_EQ(inner ? inner->UnwrapAll().size() : std::size_t{0},
                       std::size_t{2});
    }

    // 深度护栏：200 层链不爆栈、文本不空（新体系 Message 展平上限 32 层，
    // 不断言与来源全等，只要求不丢根文本）。
    ErrorPtr deep = NewError("d0");
    for (int i = 0; i < 200; ++i) {
        deep = Wrap(deep, "w" + std::to_string(i));
    }
    const ::go2cpp::error::ErrorPtr deep_bridged = ToGo2CppPreservingChain(deep);
    BENTO_CHECK(static_cast<bool>(deep_bridged));
    BENTO_CHECK(deep_bridged && !deep_bridged->Message().empty());

    BENTO_CHECK(!ToGo2CppPreservingChain(ErrorPtr{}));
}

}  // namespace

int main() {
    TestHttpRestartLifecycle();
    TestHttpKeepAliveLimitClosesConnection();
    TestWsFrameBudgetForwarded();
    TestWsDefaultBudgetsRecorded();
    TestPeerHubRelaySeams();
    TestErrorBridgeLeafFlattening();
    TestErrorBridgePreservingChain();
    return bento_test::Finish("test_bento_hardening");
}
