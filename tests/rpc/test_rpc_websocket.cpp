/**
 * @file test_rpc_websocket.cpp
 * @brief WebSocket 传输适配器端到端测试（socketpair + 真实 TLS wss）。
 *
 * @details 两部分：
 *          1. `ws://`：用一条 AF_UNIX socketpair 完成真实 WebSocket 握手，
 *             把 `net::WebSocket` 包成 `rpc::WebSocketTransport` 交给 RPC
 *             客户端/服务端；验证普通调用、流式、心跳、关闭唤醒。
 *          2. `wss://`：运行时生成自签 EC P-256 证书，起一个本机 TLS
 *             WebSocket 服务端（OpenSSL `SSL_accept` + socketpair 桥接），
 *             客户端走 `WebSocketTransport::Connect(tcp_socket, "wss://...")`
 *             的真实 TLS 握手路径，并完成一次 RPC 调用。
 *
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include "rpc_test_support.hpp"

#include <sys/socket.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "go2cpp/network/http.hpp"
#include "go2cpp/network/socket.hpp"
#include "go2cpp/network/websocket.hpp"
#include "go2cpp/rpc/transport.hpp"
#include "go2cpp/rpc/websocket_transport.hpp"

#if defined(GO2CPP_WITH_TLS) && GO2CPP_WITH_TLS
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <poll.h>
#include <sys/time.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#endif

namespace {

using namespace go2cpp;
using namespace rpctest;

#if defined(GO2CPP_WITH_TLS) && GO2CPP_WITH_TLS

using SslCtxPtr = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;

/// @brief 取一条 OpenSSL 错误文本（无错误时只返回 what）。
std::string OpensslError(const char* what) {
    char buffer[256] = {};
    const unsigned long code = ERR_get_error();
    if (code == 0) {
        return std::string(what);
    }
    ERR_error_string_n(code, buffer, sizeof(buffer));
    return std::string(what) + ": " + buffer;
}

/// @brief 运行时生成自签 EC P-256 证书（CN=localhost，SAN 含 127.0.0.1）。
/// @note 证书与私钥都只放在内存 PEM 字符串里，不落盘（与 examples/rpc_tls_transport.cpp 一致）。
bool MakeSelfSignedPem(std::string* cert_pem, std::string* key_pem, std::string* error) {
    EVP_PKEY* pkey = EVP_EC_gen("P-256");
    if (pkey == nullptr) {
        *error = OpensslError("EVP_EC_gen");
        return false;
    }
    X509* cert = X509_new();
    if (cert == nullptr) {
        EVP_PKEY_free(pkey);
        *error = OpensslError("X509_new");
        return false;
    }
    bool ok = X509_set_version(cert, 2) == 1;
    ok = ok && ASN1_INTEGER_set(X509_get_serialNumber(cert), 1) == 1;
    ok = ok && X509_gmtime_adj(X509_getm_notBefore(cert), 0) != nullptr;
    ok = ok && X509_gmtime_adj(X509_getm_notAfter(cert), 24 * 3600) != nullptr;
    ok = ok && X509_set_pubkey(cert, pkey) == 1;
    X509_NAME* name = X509_get_subject_name(cert);
    ok = ok && name != nullptr;
    if (ok) {
        ok = X509_NAME_add_entry_by_txt(
                 name, "CN", MBSTRING_ASC,
                 reinterpret_cast<const unsigned char*>("localhost"), -1, -1, 0) == 1;
    }
    ok = ok && X509_set_issuer_name(cert, name) == 1;
    if (ok) {
        X509V3_CTX v3;
        X509V3_set_ctx_nodb(&v3);
        X509V3_set_ctx(&v3, cert, cert, nullptr, nullptr, 0);
        X509_EXTENSION* san = X509V3_EXT_conf_nid(
            nullptr, &v3, NID_subject_alt_name, "DNS:localhost,IP:127.0.0.1");
        if (san != nullptr) {
            ok = X509_add_ext(cert, san, -1) == 1;
            X509_EXTENSION_free(san);
        } else {
            ok = false;
        }
    }
    ok = ok && X509_sign(cert, pkey, EVP_sha256()) > 0;
    if (!ok) {
        *error = OpensslError("build self-signed certificate");
    } else {
        BIO* bio = BIO_new(BIO_s_mem());
        if (bio == nullptr) {
            ok = false;
            *error = OpensslError("BIO_new");
        } else {
            if (PEM_write_bio_X509(bio, cert) == 1) {
                char* data = nullptr;
                const long length = BIO_get_mem_data(bio, &data);
                if (length > 0 && data != nullptr) {
                    cert_pem->assign(data, static_cast<std::size_t>(length));
                } else {
                    ok = false;
                    *error = "empty certificate PEM";
                }
            } else {
                ok = false;
                *error = OpensslError("PEM_write_bio_X509");
            }
            BIO_free(bio);
        }
        if (ok) {
            BIO* bio = BIO_new(BIO_s_mem());
            if (bio == nullptr) {
                ok = false;
                *error = OpensslError("BIO_new");
            } else {
                if (PEM_write_bio_PrivateKey(bio, pkey, nullptr, nullptr, 0, nullptr,
                                             nullptr) == 1) {
                    char* data = nullptr;
                    const long length = BIO_get_mem_data(bio, &data);
                    if (length > 0 && data != nullptr) {
                        key_pem->assign(data, static_cast<std::size_t>(length));
                    } else {
                        ok = false;
                        *error = "empty private key PEM";
                    }
                } else {
                    ok = false;
                    *error = OpensslError("PEM_write_bio_PrivateKey");
                }
                BIO_free(bio);
            }
        }
    }
    X509_free(cert);
    EVP_PKEY_free(pkey);
    return ok;
}

/// @brief 把证书 + 私钥装进 SSL_CTX（都从内存 PEM 读，私钥不落盘）。
bool InstallCertificate(SSL_CTX* ctx, const std::string& cert_pem,
                        const std::string& key_pem, std::string* error) {
    BIO* cert_bio = BIO_new_mem_buf(cert_pem.data(), static_cast<int>(cert_pem.size()));
    if (cert_bio == nullptr) {
        *error = OpensslError("BIO_new_mem_buf(cert)");
        return false;
    }
    X509* cert = PEM_read_bio_X509(cert_bio, nullptr, nullptr, nullptr);
    BIO_free(cert_bio);
    if (cert == nullptr) {
        *error = OpensslError("PEM_read_bio_X509");
        return false;
    }
    BIO* key_bio = BIO_new_mem_buf(key_pem.data(), static_cast<int>(key_pem.size()));
    if (key_bio == nullptr) {
        X509_free(cert);
        *error = OpensslError("BIO_new_mem_buf(key)");
        return false;
    }
    EVP_PKEY* key = PEM_read_bio_PrivateKey(key_bio, nullptr, nullptr, nullptr);
    BIO_free(key_bio);
    if (key == nullptr) {
        X509_free(cert);
        *error = OpensslError("PEM_read_bio_PrivateKey");
        return false;
    }
    bool ok = SSL_CTX_use_certificate(ctx, cert) == 1;
    ok = ok && SSL_CTX_use_PrivateKey(ctx, key) == 1;
    ok = ok && SSL_CTX_check_private_key(ctx) == 1;
    if (!ok) {
        *error = OpensslError("SSL_CTX_use_certificate/use_PrivateKey");
    }
    X509_free(cert);
    EVP_PKEY_free(key);
    return ok;
}

/// @brief 给阻塞 fd 加收发超时，避免握手/桥接线程无限挂住。
void SetSocketTimeout(SocketHandle fd, int seconds) {
    timeval tv{};
    tv.tv_sec = seconds;
    const int native_fd = ToNative(fd);
    (void)::setsockopt(native_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)::setsockopt(native_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

/// @brief 客户端侧：建阻塞 TCP 连接并交给 net::Socket 管理。
net::Socket::Ptr ConnectTcp(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return nullptr;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        (void)::close(fd);
        return nullptr;
    }
    net::Socket::Ptr socket = net::Socket::FromFd(fd, AF_INET, SOCK_STREAM);
    if (socket == nullptr) {
        (void)::close(fd);
        return nullptr;
    }
    return socket;
}

/// @brief 服务端 TLS ↔ socketpair 桥接状态（与客户端 WssState 对称）。
struct ServerBridge {
    std::unique_ptr<rpc::TcpTransport> raw;  ///< TLS 底下的 TCP（必须活到桥接结束）。
    SSL* ssl{nullptr};             ///< 已 SSL_accept 的服务端会话。
    int bridge_fd{-1};             ///< socketpair 桥接端（WebSocket 用另一端）。
    std::thread bridge;           ///< 单线程桥接：SSL_read/SSL_write 串行（同 C38 缺陷模式）。
};

/// @brief 在阻塞 fd 上完成 TLS 服务端握手（超时兜底）。
bool TlsServerAccept(SSL* ssl, std::string* error) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        const int rc = SSL_accept(ssl);
        if (rc == 1) {
            return true;
        }
        const int ssl_error = SSL_get_error(ssl, rc);
        if ((ssl_error == SSL_ERROR_WANT_READ || ssl_error == SSL_ERROR_WANT_WRITE) &&
            std::chrono::steady_clock::now() < deadline) {
            continue;
        }
        *error = OpensslError("SSL_accept");
        return false;
    }
}

/// @brief wss 真实 TLS 握手 + 一次 RPC 调用 E2E。
void RunWssTlsE2e() {
    Announce("websocket wss: TLS handshake + rpc call");

    // 边界：wss 在 connected_socket 为空时必须是 kInvalidArgument（不进入 TLS）。
    {
        rpc::Status status;
        auto transport = rpc::WebSocketTransport::Connect(
            net::Socket::Ptr{}, "wss://127.0.0.1:1/rpc",
            rpc::WebSocketTransport::WssOptions{}, &status);
        RPC_CHECK(transport == nullptr);
        RPC_CHECK(status.code == rpc::StatusCode::kInvalidArgument);
    }

    std::string cert_pem;
    std::string key_pem;
    std::string error;
    if (!MakeSelfSignedPem(&cert_pem, &key_pem, &error)) {
        std::printf("[rpc-wss] 证书生成失败: %s\n", error.c_str());
        RPC_CHECK(false);
        return;
    }
    SslCtxPtr server_ctx(SSL_CTX_new(TLS_server_method()), &SSL_CTX_free);
    RPC_CHECK(server_ctx != nullptr);
    if (!server_ctx) {
        return;
    }
    SSL_CTX_set_min_proto_version(server_ctx.get(), TLS1_2_VERSION);
    if (!InstallCertificate(server_ctx.get(), cert_pem, key_pem, &error)) {
        std::printf("[rpc-wss] 证书装载失败: %s\n", error.c_str());
        RPC_CHECK(false);
        return;
    }

    rpc::Server server;
    UserService service;
    RPC_CHECK(server.Register("User", &service));
    RPC_CHECK(server.Listen("127.0.0.1:0"));
    rpc::Status listen_status;
    auto listener = rpc::TcpListener::Bind(rpc::Endpoint{"127.0.0.1", 0}, 8, &listen_status);
    RPC_CHECK(listener != nullptr);
    if (!listener) {
        std::printf("[rpc-wss] TLS listener 失败: %s\n", listen_status.message.c_str());
        server.Stop();
        return;
    }
    const std::uint16_t port = listener->port();

    auto bridge = std::make_shared<ServerBridge>();
    std::string server_error;
    std::thread server_thread([&]() {
        rpc::Status status;
        auto raw = listener->Accept(10000, &status);
        if (!raw) {
            server_error = "tls accept: " + status.message;
            return;
        }
        // TCP fd 必须由 bridge 持有：server_thread 返回后 raw 析构会 close
        // TLS BIO 底下的 fd，导致后续 SSL_read/SSL_write 全部失败。
        bridge->raw = std::move(raw);
        SSL* ssl = SSL_new(server_ctx.get());
        if (ssl == nullptr) {
            server_error = OpensslError("SSL_new");
            return;
        }
        SetSocketTimeout(bridge->raw->fd(), 3);
        if (SSL_set_fd(ssl, ToNative(bridge->raw->fd())) != 1) {
            server_error = OpensslError("SSL_set_fd");
            SSL_free(ssl);
            return;
        }
        if (!TlsServerAccept(ssl, &error)) {
            server_error = error;
            SSL_free(ssl);
            return;
        }
        int pair[2] = {-1, -1};
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) {
            server_error = "socketpair failed";
            SSL_free(ssl);
            return;
        }
        bridge->ssl = ssl;
        bridge->bridge_fd = pair[0];
        const int bridge_fd = pair[0];
        bridge->bridge = std::thread([bridge, ssl, bridge_fd]() {
            // 服务端与客户端 WssState 同型：SSL_read/SSL_write 必须由同一个
            // 线程串行驱动（OpenSSL 会话非线程安全），用 poll 双端复用单线程。
            const int tls_fd = bridge->raw->fd();
            std::array<char, 16384> buffer{};
            for (;;) {
                ::pollfd fds[2] = {};
                fds[0].fd = tls_fd;
                fds[0].events = POLLIN;
                fds[1].fd = bridge_fd;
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
                if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                    const int size =
                        SSL_read(ssl, buffer.data(), static_cast<int>(buffer.size()));
                    if (size <= 0) {
                        break;
                    }
                    std::size_t offset = 0;
                    while (offset < static_cast<std::size_t>(size)) {
                        // 对端已关闭时避免 SIGPIPE 终止测试进程。
                        const ssize_t written =
                            ::send(bridge_fd, buffer.data() + offset,
                                   static_cast<std::size_t>(size) - offset, MSG_NOSIGNAL);
                        if (written <= 0) {
                            offset = static_cast<std::size_t>(size);
                            break;
                        }
                        offset += static_cast<std::size_t>(written);
                    }
                    if (offset < static_cast<std::size_t>(size)) {
                        break;
                    }
                }
                if ((fds[1].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                    const ssize_t size = ::recv(bridge_fd, buffer.data(), buffer.size(), 0);
                    if (size <= 0) {
                        break;
                    }
                    std::size_t offset = 0;
                    while (offset < static_cast<std::size_t>(size)) {
                        const int written =
                            SSL_write(ssl, buffer.data() + offset,
                                      static_cast<int>(static_cast<std::size_t>(size) - offset));
                        if (written <= 0) {
                            offset = static_cast<std::size_t>(size);
                            break;
                        }
                        offset += static_cast<std::size_t>(written);
                    }
                    if (offset < static_cast<std::size_t>(size)) {
                        break;
                    }
                }
            }
            (void)::shutdown(bridge_fd, SHUT_RDWR);
        });
        net::Socket::Ptr server_socket =
            net::Socket::FromFd(pair[1], AF_UNIX, SOCK_STREAM);
        if (server_socket == nullptr) {
            server_error = "wrap socketpair failed";
            return;
        }
        http::Parser parser;
        http::Request request;
        std::array<char, 2048> buffer{};
        bool complete = false;
        while (!complete) {
            const net::SocketResult received = server_socket->recv(
                buffer.data(), buffer.size(), 0, std::chrono::seconds(5));
            if (!received.ok() || received.transferred == 0) {
                server_error = "ws handshake recv failed";
                return;
            }
            const auto parsed =
                parser.feed(std::string_view(buffer.data(),
                                             static_cast<std::size_t>(received.transferred)),
                            request);
            if (parsed.state == http::ParseState::Error) {
                server_error = "http parse error";
                return;
            }
            complete = parsed.state == http::ParseState::Complete;
        }
        net::WebSocketResult handshake;
        auto websocket = net::WebSocket::Accept(server_socket, request, {}, &handshake);
        if (!websocket || !handshake.ok()) {
            server_error = "websocket accept failed: " + handshake.message;
            return;
        }
        if (!server.AddConnection(
                std::make_unique<rpc::WebSocketTransport>(std::move(websocket)))) {
            server_error = "server.AddConnection failed";
        }
    });

    // 客户端：真实 TCP 连接 -> wss Connect（TLS 握手 + WS 握手）。
    net::Socket::Ptr tcp = ConnectTcp(port);
    RPC_CHECK(tcp != nullptr);
    std::unique_ptr<rpc::Client> client;
    if (tcp) {
        rpc::WebSocketTransport::WssOptions options;
        options.verify_peer = false;  // 自签证书：只在测试里显式关闭校验。
        options.tls_timeout = std::chrono::milliseconds(5000);
        options.websocket.io_timeout = std::chrono::seconds(5);
        rpc::Status status;
        const std::string url = "wss://127.0.0.1:" + std::to_string(port) + "/rpc";
        auto transport = rpc::WebSocketTransport::Connect(std::move(tcp), url, options,
                                                          &status);
        RPC_CHECK(transport != nullptr);
        if (!transport) {
            std::printf("[rpc-wss] Connect 失败: %s (%s)\n",
                        rpc::StatusCodeName(status.code), status.message.c_str());
        } else {
            client = std::make_unique<rpc::Client>(std::move(transport));
            RPC_CHECK(client->connected());
            const User user = client->Call<User>("User.Get", UserId{9});
            RPC_CHECK_EQ(user.id, static_cast<std::int64_t>(9));
            RPC_CHECK_EQ(user.name, std::string("user-9"));
        }
    }

    if (client) {
        client->Close();
    }
    server.Stop();
    listener->Close();
    if (server_thread.joinable()) {
        server_thread.join();
    }
    RPC_CHECK(server_error.empty());
    if (!server_error.empty()) {
        std::printf("[rpc-wss] server error: %s\n", server_error.c_str());
    }
    if (bridge->bridge.joinable()) {
        bridge->bridge.join();
    }
    if (bridge->ssl != nullptr) {
        (void)SSL_shutdown(bridge->ssl);
        SSL_free(bridge->ssl);
        bridge->ssl = nullptr;
    }
    if (bridge->bridge_fd >= 0) {
        (void)::close(bridge->bridge_fd);
        bridge->bridge_fd = -1;
    }
    bridge->raw.reset();  // 最后关 TCP fd（TLS BIO 已释放）。
}

#else

/// @brief TLS 关闭时编译的占位：wss E2E 不运行，只保留说明。
void RunWssTlsE2e() {
    std::printf("[rpc-wss] GO2CPP_WITH_TLS=OFF，跳过真实 TLS 握手 E2E\n");
}

#endif

}  // namespace

int main(int argc, char** argv) {
    // 压力回归：`--repeat-wss=N` 连续做 N 次 wss 连接 + RPC 调用（默认 1，
    // 不改变原有 checks 数）。C38 的并发缺陷只有多轮才偶发，见台账。
    int wss_repeats = 1;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        constexpr std::string_view kPrefix = "--repeat-wss=";
        if (arg.substr(0, kPrefix.size()) == kPrefix) {
            wss_repeats = std::atoi(std::string(arg.substr(kPrefix.size())).c_str());
            if (wss_repeats < 1) {
                wss_repeats = 1;
            }
        }
    }

    // wss：URL 解析最小单测。
    {
        go2cpp::rpc::WebSocketTransport::WebSocketUrl url;
        go2cpp::rpc::Status st;
        RPC_CHECK(go2cpp::rpc::WebSocketTransport::ParseUrl(
            "ws://example.com/rpc", &url, &st));
        RPC_CHECK_EQ(url.scheme, std::string("ws"));
        RPC_CHECK_EQ(url.host, std::string("example.com"));
        RPC_CHECK_EQ(url.port, static_cast<std::uint16_t>(80));
        RPC_CHECK_EQ(url.target, std::string("/rpc"));
        RPC_CHECK_EQ(url.host_header, std::string("example.com"));
        RPC_CHECK(!url.secure());

        RPC_CHECK(go2cpp::rpc::WebSocketTransport::ParseUrl(
            "WSS://example.com:8443/rpc?x=1", &url, &st));
        RPC_CHECK_EQ(url.scheme, std::string("wss"));
        RPC_CHECK_EQ(url.port, static_cast<std::uint16_t>(8443));
        RPC_CHECK_EQ(url.target, std::string("/rpc?x=1"));
        RPC_CHECK_EQ(url.host_header, std::string("example.com:8443"));
        RPC_CHECK(url.secure());

        RPC_CHECK(go2cpp::rpc::WebSocketTransport::ParseUrl(
            "wss://[::1]:443/x", &url, &st));
        RPC_CHECK_EQ(url.host, std::string("::1"));
        RPC_CHECK_EQ(url.host_header, std::string("[::1]"));

        RPC_CHECK(!go2cpp::rpc::WebSocketTransport::ParseUrl(
            "http://example.com/", &url, &st));
        RPC_CHECK(st.code == go2cpp::rpc::StatusCode::kInvalidArgument);
        RPC_CHECK(!go2cpp::rpc::WebSocketTransport::ParseUrl(
            "ws:///path", &url, &st));
    }

    for (int repeat = 0; repeat < wss_repeats; ++repeat) {
        RunWssTlsE2e();
    }

    Announce("websocket: handshake + rpc call + stream");
    rpc::Server server;
    UserService service;
    if (!server.Register("User", &service) || !server.Listen("127.0.0.1:0")) {
        std::printf("[rpc-ws] 服务端启动失败\n");
        return 1;
    }

    int pair[2]{};
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) {
        std::printf("[rpc-ws] socketpair 失败\n");
        return 1;
    }
    auto server_socket = net::Socket::FromFd(pair[0], AF_UNIX, SOCK_STREAM);
    auto client_socket = net::Socket::FromFd(pair[1], AF_UNIX, SOCK_STREAM);

    std::string server_error;
    std::thread ws_server([&server, server_socket, &server_error]() {
        http::Parser parser;
        http::Request request;
        std::array<char, 2048> buffer{};
        bool complete = false;
        while (!complete) {
            const net::SocketResult received =
                server_socket->recv(buffer.data(), buffer.size(), 0, std::chrono::seconds(5));
            if (!received.ok() || received.transferred == 0) {
                server_error = "handshake recv failed";
                return;
            }
            const auto parsed =
                parser.feed(std::string_view(buffer.data(),
                                             static_cast<std::size_t>(received.transferred)),
                            request);
            if (parsed.state == http::ParseState::Error) {
                server_error = "http parse error";
                return;
            }
            complete = parsed.state == http::ParseState::Complete;
        }
        net::WebSocketResult handshake;
        auto websocket = net::WebSocket::Accept(server_socket, request, {}, &handshake);
        if (!websocket || !handshake.ok()) {
            server_error = "websocket accept failed: " + handshake.message;
            return;
        }
        if (!server.AddConnection(
                std::make_unique<rpc::WebSocketTransport>(std::move(websocket)))) {
            server_error = "server.AddConnection failed";
        }
    });

    net::WebSocketResult client_handshake;
    auto websocket_client =
        net::WebSocket::Connect(client_socket, "localhost", "/rpc", {}, &client_handshake);
    if (!websocket_client || !client_handshake.ok()) {
        std::printf("[rpc-ws] 客户端握手失败: %s\n", client_handshake.message.c_str());
        server.Stop();
        ws_server.join();
        return 1;
    }

    rpc::Client client(std::make_unique<rpc::WebSocketTransport>(websocket_client));
    RPC_CHECK(client.connected());

    const User user = client.Call<User>("User.Get", UserId{9});
    RPC_CHECK_EQ(user.id, static_cast<std::int64_t>(9));
    RPC_CHECK_EQ(user.name, std::string("user-9"));

    std::int64_t sum = 0;
    RPC_CHECK(client.TryCall("User.Add", &sum, static_cast<std::int64_t>(40),
                             static_cast<std::int64_t>(2))
                  .ok());
    RPC_CHECK_EQ(sum, static_cast<std::int64_t>(42));
    RPC_CHECK(client.Ping().ok());

    auto stream = client.OpenStream("User.Watch", WatchRequest{64, 0});
    RPC_CHECK(stream.valid());
    ChatMessage message;
    rpc::Status status;
    std::int32_t expected = 0;
    while (stream.Next(&message, &status, std::chrono::milliseconds(3000))) {
        RPC_CHECK_EQ(message.seq, expected);
        ++expected;
    }
    RPC_CHECK(status.ok());
    RPC_CHECK_EQ(expected, static_cast<std::int32_t>(64));

    client.Close();
    server.Stop();
    ws_server.join();
    RPC_CHECK(server_error.empty());
    if (!server_error.empty()) {
        std::printf("[rpc-ws] server error: %s\n", server_error.c_str());
    }
    return Summary("websocket");
}
