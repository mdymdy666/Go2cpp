/**
 * @file test_api_coverage.cpp
 * @brief Direct-call coverage for the public tunnel API surface.
 *
 * @details Every public method / free function of include/go2cpp/tunnel that
 *          had no direct call site in tests/tunnel gets one here. The test is
 *          deliberately lightweight: no HTTP stack, no server Start(), only
 *          local TCP pairs and pure codec calls. Independent main() so it can
 *          run as a separate ctest target (tunnel_api).
 *
 *          Run: ./go2cpp_tunnel_api_test
 *
 * @author go2cpp contributors
 * @date 2026-11-18
 * @copyright MIT License
 */

#include "go2cpp/tunnel/client.hpp"
#include "go2cpp/tunnel/mux.hpp"
#include "go2cpp/tunnel/net.hpp"
#include "go2cpp/tunnel/protocol.hpp"
#include "go2cpp/tunnel/server.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <poll.h>
#include <unistd.h>
#endif

namespace {

using go2cpp::tunnel::FrameType;
using go2cpp::tunnel::GoAway;
using go2cpp::tunnel::MuxConfig;
using go2cpp::tunnel::MuxSession;
using go2cpp::tunnel::MuxStream;
using go2cpp::tunnel::Psk;
using go2cpp::tunnel::TcpConn;
using go2cpp::tunnel::TcpListener;
using go2cpp::tunnel::TunnelClient;
using go2cpp::tunnel::TunnelClientConfig;
using go2cpp::tunnel::TunnelServer;
using go2cpp::tunnel::TunnelServerConfig;

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                           \
    do {                                                                      \
        ++g_checks;                                                           \
        if (!(cond)) {                                                        \
            std::fprintf(stderr, "[api-test] FAIL %s:%d: %s\n", __FILE__,     \
                         __LINE__, #cond);                                    \
            ++g_failures;                                                     \
        }                                                                     \
    } while (false)

#define CHECK_EQ(actual, expected)                                            \
    do {                                                                      \
        ++g_checks;                                                           \
        const auto api_actual = (actual);                                     \
        const auto api_expected = (expected);                                 \
        if (!(api_actual == api_expected)) {                                  \
            std::fprintf(stderr, "[api-test] FAIL %s:%d: %s != %s\n",         \
                         __FILE__, __LINE__, #actual, #expected);             \
            ++g_failures;                                                     \
        }                                                                     \
    } while (false)

void SleepMs(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

/// Connected loopback pair built from the public TcpListener / TcpConn API.
struct TcpPair {
    TcpListener::Ptr listener;
    TcpConn::Ptr server;
    TcpConn::Ptr client;
    std::thread acceptor;

    bool Open(std::string* error) {
        listener = TcpListener::Listen("127.0.0.1", 0, error);
        if (!listener) {
            return false;
        }
        acceptor = std::thread([this] { server = listener->Accept(3000); });
        client = TcpConn::Dial("127.0.0.1", listener->BoundPort(), 3000, error);
        if (acceptor.joinable()) {
            acceptor.join();
        }
        return server != nullptr && client != nullptr;
    }

    ~TcpPair() {
        if (acceptor.joinable()) {
            acceptor.join();
        }
    }
};

void TestConnAndListener() {
    std::string err;
    TcpListener::Ptr listener = TcpListener::Listen("127.0.0.1", 0, &err);
    CHECK(listener != nullptr);
    if (!listener) {
        return;
    }
    CHECK(listener->valid());
    CHECK(listener->BoundPort() != 0);

    TcpConn::Ptr server;
    std::thread acceptor([&] { server = listener->Accept(3000); });
    TcpConn::Ptr client =
        TcpConn::Dial("127.0.0.1", listener->BoundPort(), 3000, &err);
    if (acceptor.joinable()) {
        acceptor.join();
    }
    CHECK(client != nullptr);
    CHECK(server != nullptr);
    if (!client || !server) {
        return;
    }

    CHECK(client->fd() >= 0);
    CHECK(!client->PeerText().empty());
    CHECK(!client->LocalText().empty());
    CHECK(!client->write_closed());
    CHECK(!client->closed());

    CHECK(client->WriteAll("ping", 4, 1000, &err));
#ifndef _WIN32
    CHECK_EQ(TcpConn::PollFd(server->handle(), POLLIN, 1000), 0);
#endif
    char buf[8] = {0};
    const auto read_result = server->Read(buf, sizeof(buf), 2000);
    CHECK_EQ(read_result.count, 4U);
#ifndef _WIN32
    CHECK_EQ(TcpConn::PollFd(server->handle(), POLLIN, 10), ETIMEDOUT);

    const int dup_fd = ::dup(client->fd());
    CHECK(dup_fd >= 0);
    if (dup_fd >= 0) {
        TcpConn::Ptr clone = TcpConn::FromFd(dup_fd);
        CHECK(clone != nullptr);
        if (clone) {
            CHECK(!clone->write_closed());
            clone->Shutdown();
        } else {
            ::close(dup_fd);
        }
    }
#endif

    server->ShutdownWrite();
    CHECK(server->write_closed());
    CHECK(!server->closed());
    client->Shutdown();
    CHECK(client->closed());
}

void TestServerSurface() {
    TunnelServerConfig cfg;
    cfg.control_port = 0;
    cfg.public_port = 0;
    cfg.display_host = "unit.example";
    cfg.drain_timeout_ms = 0;
    // P0：token 必填；空 token 的 Start 必须失败（见下方断言）。
    cfg.token = "unit-token";
    TunnelServer server(cfg);

    CHECK(server.tunnels().empty());
    CHECK(server.PublicUrlFor("missing").empty());
    CHECK(server.auth_required());
    CHECK_EQ(server.connections_total(), 0U);
    CHECK(!server.draining());
    go2cpp::ErrorPtr start_err;
    CHECK(server.Start(&start_err));
    CHECK_EQ(server.display_host(), std::string("unit.example"));
    CHECK(server.control_port() != 0);
    CHECK(server.public_port() != 0);
    server.BeginDrain();
    CHECK(server.draining());
    server.BeginDrain();  // idempotent
    CHECK(server.draining());
    server.Stop();

    // 空 token：Start() 必须失败（P0 修复前是「无鉴权模式」）。
    {
        TunnelServerConfig empty_cfg = cfg;
        empty_cfg.token.clear();
        TunnelServer no_token(empty_cfg);
        CHECK(!no_token.auth_required());
        go2cpp::ErrorPtr empty_err;
        CHECK(!no_token.Start(&empty_err));
        CHECK(empty_err != nullptr);
    }

    TunnelServerConfig auth_cfg = cfg;
    auth_cfg.token = "secret";
    TunnelServer auth_server(auth_cfg);
    CHECK(auth_server.auth_required());

    CHECK(!TunnelServer::DetectLocalAddress().empty());
}

void TestClientSurface() {
    TunnelClientConfig cfg;
    cfg.data_conns = 3;
    TunnelClient client(cfg);

    CHECK_EQ(client.data_connections(), 3);
    CHECK(client.subdomain().empty());
    CHECK(!client.server_draining());
    CHECK(!client.online());
    CHECK(!client.fatal());
    CHECK(client.public_url().empty());
}

void TestMuxSurface() {
    TcpPair pair;
    std::string err;
    CHECK(pair.Open(&err));
    if (!pair.client || !pair.server) {
        return;
    }

    MuxSession::Ptr a = MuxSession::Create(pair.client, MuxConfig{});
    MuxSession::Ptr b = MuxSession::Create(pair.server, MuxConfig{});
    CHECK(a != nullptr);
    CHECK(b != nullptr);
    if (!a || !b) {
        return;
    }

    std::atomic<int> raw_opens{0};
    b->set_on_raw_open(
        [&raw_opens](std::uint32_t, const std::string&) { ++raw_opens; });

    std::mutex accepted_mutex;
    MuxStream::Ptr accepted;
    go2cpp::ErrorPtr mux_err;
    CHECK(b->Start(
        [&accepted_mutex, &accepted](MuxStream::Ptr stream) {
            std::lock_guard<std::mutex> lock(accepted_mutex);
            accepted = std::move(stream);
        },
        &mux_err));
    CHECK(a->Start(nullptr, &mux_err));

    MuxStream::Ptr stream = a->OpenStream("127.0.0.1", 1234);
    CHECK(stream != nullptr);
    if (!stream) {
        a->Stop();
        b->Stop();
        return;
    }
    for (int i = 0; i < 100; ++i) {
        {
            std::lock_guard<std::mutex> lock(accepted_mutex);
            if (accepted) {
                break;
            }
        }
        SleepMs(10);
    }
    {
        std::lock_guard<std::mutex> lock(accepted_mutex);
        CHECK(accepted != nullptr);
        if (accepted) {
            CHECK_EQ(accepted->id(), stream->id());
        }
    }

    const char payload[] = "abcd";
    CHECK(stream->PushData(reinterpret_cast<const std::uint8_t*>(payload), 4,
                           true));
    CHECK_EQ(stream->bytes_in(), 4U);
    char out[8] = {0};
    CHECK_EQ(stream->Read(out, sizeof(out)).count, 4U);
    stream->MarkPeerClosed("test");
    CHECK(stream->peer_closed());
    CHECK_EQ(stream->Read(out, sizeof(out)).count, 0U);

    CHECK(a->SendData(stream->id(), "hello", 5));
    CHECK(a->SendPayload(FrameType::kPing, std::vector<std::uint8_t>{}));
    for (int i = 0; i < 100 && a->last_rx_ms() <= 0; ++i) {
        SleepMs(10);
    }
    CHECK(a->last_rx_ms() > 0);

    const std::uint32_t raw_id = a->AllocateStreamId();
    CHECK(raw_id != 0);
    CHECK(a->SendOpenRaw(raw_id, "127.0.0.1", 0));
    for (int i = 0; i < 100 && raw_opens.load() == 0; ++i) {
        SleepMs(10);
    }
    CHECK_EQ(raw_opens.load(), 1);

    a->Stop();
    b->Stop();
    CHECK(!a->alive());
    CHECK(!b->alive());
}

void TestStreamAdapters() {
    TcpPair pair;
    std::string err;
    CHECK(pair.Open(&err));
    if (!pair.client) {
        return;
    }
    go2cpp::tunnel::SocketStream socket_stream(pair.client);
    CHECK_EQ(socket_stream.NativeFd(), pair.client->fd());

    go2cpp::tunnel::PrefixedStream prefixed(&socket_stream, "abc");
    char buf[8] = {0};
    CHECK_EQ(prefixed.Read(buf, sizeof(buf)).count, 3U);
    CHECK_EQ(prefixed.Write("x", 1).count, 1U);
    prefixed.Close();

    go2cpp::tunnel::SocketStream peer_socket(pair.server);
    go2cpp::tunnel::EofClosingStream peer_closer(&peer_socket, &peer_socket);
    CHECK_EQ(peer_closer.Write("z", 1).count, 1U);
    peer_closer.Close();
}

void TestProtocolSurface() {
    std::vector<std::uint8_t> challenge = go2cpp::tunnel::MakeChallenge();
    CHECK_EQ(challenge.size(), 16U);
    if (challenge.size() != 16) {
        return;
    }

    const Psk psk = go2cpp::tunnel::DerivePsk("secret");
    std::uint8_t tag[16] = {0};
    CHECK(go2cpp::tunnel::ComputeAuthTag(psk, challenge.data(), tag));
    CHECK(go2cpp::tunnel::VerifyAuthTag(psk, challenge.data(), tag));
    tag[0] ^= 0xFF;
    CHECK(!go2cpp::tunnel::VerifyAuthTag(psk, challenge.data(), tag));

    const std::vector<std::uint8_t> encoded_challenge =
        go2cpp::tunnel::EncodeChallenge(challenge.data());
    CHECK_EQ(encoded_challenge.size(), 16U);
    std::uint8_t decoded_challenge[16] = {0};
    CHECK(go2cpp::tunnel::DecodeChallenge(encoded_challenge.data(),
                                          encoded_challenge.size(),
                                          decoded_challenge));
    CHECK_EQ(std::memcmp(decoded_challenge, challenge.data(), 16), 0);
    CHECK(!go2cpp::tunnel::DecodeChallenge(encoded_challenge.data(), 15,
                                           decoded_challenge));

    const std::vector<std::uint8_t> encoded_tag =
        go2cpp::tunnel::EncodeAuth(tag);
    CHECK_EQ(encoded_tag.size(), 16U);
    std::uint8_t decoded_tag[16] = {0};
    CHECK(go2cpp::tunnel::DecodeAuth(encoded_tag.data(), encoded_tag.size(),
                                     decoded_tag));
    CHECK(!go2cpp::tunnel::DecodeAuth(encoded_tag.data(), 15, decoded_tag));

    GoAway goaway;
    goaway.reason = 1;
    goaway.retry_after_ms = 500;
    std::vector<std::uint8_t> goaway_bytes;
    CHECK(go2cpp::tunnel::EncodeGoAway(goaway, &goaway_bytes, nullptr));
    GoAway decoded_goaway;
    CHECK(go2cpp::tunnel::DecodeGoAway(goaway_bytes.data(), goaway_bytes.size(),
                                       &decoded_goaway, nullptr));
    CHECK_EQ(decoded_goaway.reason, 1);
    CHECK_EQ(decoded_goaway.retry_after_ms, 500U);
    CHECK(!go2cpp::tunnel::DecodeGoAway(nullptr, 0, &decoded_goaway, nullptr));

    CHECK(go2cpp::tunnel::ShouldUseRawStream(2 * 1024 * 1024));
    CHECK(!go2cpp::tunnel::ShouldUseRawStream(1024));

#ifndef _WIN32
    ::setenv("GO2CPP_TUNNEL_RAW_STREAM", "0", 1);
    CHECK(!go2cpp::tunnel::RawStreamEnabledFromEnv());
    ::unsetenv("GO2CPP_TUNNEL_RAW_STREAM");
    CHECK(go2cpp::tunnel::RawStreamEnabledFromEnv());

    ::setenv("GO2CPP_TUNNEL_RAW_THRESHOLD", "0", 1);
    CHECK_EQ(go2cpp::tunnel::RawStreamThresholdBytesFromEnv(), 0);
    CHECK(go2cpp::tunnel::ShouldUseRawStream(-1));
    ::setenv("GO2CPP_TUNNEL_RAW_THRESHOLD", "-1", 1);
    CHECK_EQ(go2cpp::tunnel::RawStreamThresholdBytesFromEnv(), -1);
    CHECK(!go2cpp::tunnel::ShouldUseRawStream(2 * 1024 * 1024));
    ::unsetenv("GO2CPP_TUNNEL_RAW_THRESHOLD");
#else
    CHECK(go2cpp::tunnel::RawStreamEnabledFromEnv());
#endif
}

}  // namespace

int main() {
    TestConnAndListener();
    TestServerSurface();
    TestClientSurface();
    TestMuxSurface();
    TestStreamAdapters();
    TestProtocolSurface();
    std::printf("[api-test] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
