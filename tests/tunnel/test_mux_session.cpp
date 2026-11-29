/**
 * @file test_mux_session.cpp
 * @brief End-to-end tests for tunnel::MuxSession: handshake, streams, GOAWAY, shutdown.
 *
 * @details Covers (P2-16, previously zero tests referenced MuxSession):
 *          1. HELLO / HELLO_ACK handshake + bidirectional 64 KiB on one stream;
 *          2. three concurrent streams (interleaved writes, per-stream checksum);
 *          3. GOAWAY: peer enters draining, local OpenStream returns null;
 *          4. Shutdown wakes a blocked reader with EOF and clears alive();
 *          5. lifecycle: DetachConn before Start, stats counters, idempotent Stop.
 *
 *          Run: ./go2cpp_mux_session_test
 *
 * @author go2cpp contributors
 * @date 2026-11-15
 * @copyright MIT License
 */

#include "go2cpp/error/error.hpp"
#include "go2cpp/frame/frame_codec.hpp"
#include "go2cpp/tunnel/mux.hpp"
#include "go2cpp/tunnel/net.hpp"
#include "go2cpp/tunnel/protocol.hpp"

// 模块内部头：用于 §8.3 #10 的白盒队列测试（生产代码只在 src/tunnel
// 内引用；测试直连带相对路径，避免为测试扩公共 include 目录）。
#include "../../src/tunnel/mux_aux.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using go2cpp::tunnel::FrameReader;
using go2cpp::tunnel::FrameType;
using go2cpp::tunnel::Hello;
using go2cpp::tunnel::HelloAck;
using go2cpp::tunnel::MuxConfig;
using go2cpp::tunnel::MuxSession;
using go2cpp::tunnel::MuxStream;
using go2cpp::tunnel::Status;
using go2cpp::tunnel::TcpConn;
using go2cpp::tunnel::TcpListener;
using go2cpp::tunnel::WriteFrame;

int g_checks = 0;
int g_failures = 0;

#define MUX_CHECK(cond)                                                       \
    do {                                                                      \
        ++g_checks;                                                           \
        if (!(cond)) {                                                        \
            std::fprintf(stderr, "[mux-test] FAIL %s:%d: %s\n", __FILE__,     \
                         __LINE__, #cond);                                    \
            ++g_failures;                                                     \
        }                                                                     \
    } while (false)

#define MUX_CHECK_EQ(actual, expected)                                        \
    do {                                                                      \
        ++g_checks;                                                           \
        const auto mux_actual = (actual);                                     \
        const auto mux_expected = (expected);                                 \
        if (!(mux_actual == mux_expected)) {                                  \
            std::fprintf(stderr, "[mux-test] FAIL %s:%d: %s != %s\n",         \
                         __FILE__, __LINE__, #actual, #expected);             \
            ++g_failures;                                                     \
        }                                                                     \
    } while (false)

/// A connected loopback TCP pair (listener + accept thread + dial).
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

/// Server-side handshake: read HELLO and reply HELLO_ACK (before Start).
bool ServerHandshake(const TcpConn::Ptr& conn, std::string* error) {
    FrameReader reader(conn, false);
    go2cpp::frame::Frame frame;
    if (!reader.NextExact(3000, &frame, error)) {
        return false;
    }
    if (static_cast<FrameType>(frame.type) != FrameType::kHello) {
        *error = "expected HELLO frame";
        return false;
    }
    Hello hello;
    if (!go2cpp::tunnel::DecodeHello(frame.payload.data(), frame.payload.size(),
                                     &hello, nullptr)) {
        *error = "malformed HELLO payload";
        return false;
    }
    HelloAck ack;
    ack.status = Status::kOk;
    ack.subdomain = hello.subdomain.empty() ? std::string("unit") : hello.subdomain;
    ack.public_url = "http://127.0.0.1/" + ack.subdomain + "/";
    std::vector<std::uint8_t> payload;
    if (!go2cpp::tunnel::EncodeHelloAck(ack, &payload, nullptr)) {
        *error = "encode HELLO_ACK failed";
        return false;
    }
    if (!WriteFrame(conn, false, FrameType::kHelloAck, payload)) {
        *error = "write HELLO_ACK failed";
        return false;
    }
    return true;
}

MuxConfig MakeConfig() {
    MuxConfig config;
    config.ping_interval_ms = 2000;
    config.idle_timeout_ms = 15000;
    config.read_slice_ms = 50;
    config.recv_queue_cap = 4U * 1024U * 1024U;
    return config;
}

/// A client session paired with a server session whose HELLO was answered.
struct SessionPair {
    MuxSession::Ptr server;
    MuxSession::Ptr client;
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<MuxStream::Ptr> opened;

    bool Connect(std::string* error) {
        return Connect(MakeConfig(), MakeConfig(), error);
    }

    /// 指定两端配置连接（§8.3 #8 会话级排队上限用例需要不同的接收预算）。
    bool Connect(const MuxConfig& server_config, const MuxConfig& client_config,
                 std::string* error) {
        TcpPair tcp;
        if (!tcp.Open(error)) {
            return false;
        }
        client = MuxSession::Create(tcp.client, client_config);
        server = MuxSession::Create(tcp.server, server_config);
        if (!server || !client) {
            *error = "MuxSession::Create returned null";
            return false;
        }
        // Single-threaded harness: put HELLO on the wire before the server
        // handshake reads it, otherwise NextExact waits for 3 s and times out.
        Hello hello;
        hello.subdomain = "unit";
        std::vector<std::uint8_t> payload;
        if (!go2cpp::tunnel::EncodeHello(hello, &payload, nullptr)) {
            *error = "encode HELLO failed";
            return false;
        }
        if (!client->SendPayload(FrameType::kHello, payload)) {
            *error = "send HELLO failed";
            return false;
        }
        if (!ServerHandshake(tcp.server, error)) {
            return false;
        }
        go2cpp::ErrorPtr start_error;
        if (!server->Start([this](MuxStream::Ptr stream) {
                std::lock_guard<std::mutex> lock(mutex);
                opened.push_back(std::move(stream));
                cv.notify_all();
            }, &start_error)) {
            *error = "server Start failed";
            return false;
        }
        go2cpp::ErrorPtr client_start_error;
        // The peer that receives OpenStream's OPEN must register OnOpen;
        // the client is the receiver in this harness.
        if (!client->Start([this](MuxStream::Ptr stream) {
                std::lock_guard<std::mutex> lock(mutex);
                opened.push_back(std::move(stream));
                cv.notify_all();
            }, &client_start_error)) {
            *error = "client Start failed";
            return false;
        }
        HelloAck ack;
        if (!client->WaitHelloAck(3000, &ack)) {
            *error = "WaitHelloAck timed out";
            return false;
        }
        if (ack.status != Status::kOk) {
            *error = "HELLO_ACK rejected";
            return false;
        }
        return true;
    }

    MuxStream::Ptr WaitOpened(std::size_t count, int timeout_ms) {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                    [this, count] { return opened.size() >= count; });
        if (opened.size() < count) {
            return nullptr;
        }
        return opened.back();
    }

    void Stop() {
        if (client) {
            client->Stop();
        }
        if (server) {
            server->Stop();
        }
    }
};

std::string Pattern(std::size_t size, unsigned seed) {
    std::string data(size, '\0');
    unsigned state = seed;
    for (std::size_t index = 0; index < size; ++index) {
        state = state * 1664525U + 1013904223U;
        data[index] = static_cast<char>((state >> 16U) & 0xFFU);
    }
    return data;
}

bool ReadExact(MuxStream::Ptr stream, std::string* out, std::size_t size) {
    out->assign(size, '\0');
    std::size_t total = 0;
    while (total < size) {
        const auto result = stream->Read(&(*out)[total], size - total);
        if (result.count == 0) {
            return false;
        }
        total += result.count;
    }
    return true;
}

void TestHandshakeAndBidirectional() {
    std::string error;
    SessionPair pair;
    {
        const bool connected = pair.Connect(&error);
        MUX_CHECK(connected);
        if (!connected) {
            std::fprintf(stderr, "[mux-test] connect failed: %s\n", error.c_str());
        }
    }
    if (!pair.server || !pair.client) {
        return;
    }
    MUX_CHECK_EQ(pair.client->hello_ack().status, Status::kOk);

    MuxStream::Ptr client_stream = pair.server->OpenStream("127.0.0.1", 1234);
    MUX_CHECK(client_stream != nullptr);
    if (!client_stream) {
        pair.Stop();
        return;
    }
    MuxStream::Ptr server_stream = pair.WaitOpened(1, 3000);
    MUX_CHECK(server_stream != nullptr);
    if (!server_stream) {
        pair.Stop();
        return;
    }
    MUX_CHECK_EQ(static_cast<int>(client_stream->id()),
                 static_cast<int>(server_stream->id()));
    MUX_CHECK_EQ(pair.server->streams_total(), static_cast<std::uint64_t>(1));

    const std::string payload = Pattern(64 * 1024, 7);
    const auto write_result = client_stream->Write(payload.data(), payload.size());
    MUX_CHECK_EQ(write_result.count, payload.size());
    std::string received;
    MUX_CHECK(ReadExact(server_stream, &received, payload.size()));
    MUX_CHECK(received == payload);

    const std::string reply = Pattern(4096, 11);
    const auto reply_result = server_stream->Write(reply.data(), reply.size());
    MUX_CHECK_EQ(reply_result.count, reply.size());
    std::string received_reply;
    MUX_CHECK(ReadExact(client_stream, &received_reply, reply.size()));
    MUX_CHECK(received_reply == reply);

    // The server side wrote into its OpenStream stream; the client side is
    // the reader here, so the session counters are server.bytes_out and
    // client.bytes_in (each includes frame headers).
    MUX_CHECK(pair.server->bytes_out() >= payload.size());
    MUX_CHECK(pair.client->bytes_in() >= payload.size());
    pair.Stop();
    MUX_CHECK(!pair.server->alive());
    MUX_CHECK(!pair.client->alive());
}

void TestConcurrentStreams() {
    std::string error;
    SessionPair pair;
    {
        const bool connected = pair.Connect(&error);
        MUX_CHECK(connected);
        if (!connected) {
            std::fprintf(stderr, "[mux-test] connect failed: %s\n", error.c_str());
        }
    }
    if (!pair.server || !pair.client) {
        return;
    }
    constexpr int kStreams = 3;
    constexpr std::size_t kPayload = 32 * 1024;
    std::vector<MuxStream::Ptr> remote;
    for (int index = 0; index < kStreams; ++index) {
        MuxStream::Ptr stream = pair.server->OpenStream("127.0.0.1",
                                                       static_cast<std::uint16_t>(2000 + index));
        MUX_CHECK(stream != nullptr);
        if (stream) {
            remote.push_back(stream);
        }
    }
    for (int index = 0; index < kStreams; ++index) {
        MUX_CHECK(pair.WaitOpened(static_cast<std::size_t>(index + 1), 3000) != nullptr);
    }
    std::vector<MuxStream::Ptr> local;
    {
        std::lock_guard<std::mutex> lock(pair.mutex);
        local = pair.opened;
    }
    MUX_CHECK_EQ(local.size(), static_cast<std::size_t>(kStreams));
    if (local.size() != static_cast<std::size_t>(kStreams) ||
        remote.size() != static_cast<std::size_t>(kStreams)) {
        pair.Stop();
        return;
    }

    std::vector<std::string> payloads;
    for (int index = 0; index < kStreams; ++index) {
        payloads.push_back(Pattern(kPayload, static_cast<unsigned>(100 + index)));
    }
    std::atomic<int> write_failures{0};
    std::vector<std::thread> writers;
    for (int index = 0; index < kStreams; ++index) {
        writers.emplace_back([&, index] {
            const auto result = local[static_cast<std::size_t>(index)]->Write(
                payloads[static_cast<std::size_t>(index)].data(), kPayload);
            if (result.count != kPayload) {
                ++write_failures;
            }
        });
    }
    for (std::thread& writer : writers) {
        writer.join();
    }
    MUX_CHECK_EQ(write_failures.load(), 0);
    for (int index = 0; index < kStreams; ++index) {
        std::string received;
        MUX_CHECK(ReadExact(remote[static_cast<std::size_t>(index)], &received, kPayload));
        MUX_CHECK(received == payloads[static_cast<std::size_t>(index)]);
    }
    MUX_CHECK_EQ(pair.server->streams_total(), static_cast<std::uint64_t>(kStreams));
    pair.Stop();
}

void TestGoAway() {
    std::string error;
    SessionPair pair;
    {
        const bool connected = pair.Connect(&error);
        MUX_CHECK(connected);
        if (!connected) {
            std::fprintf(stderr, "[mux-test] connect failed: %s\n", error.c_str());
        }
    }
    if (!pair.server || !pair.client) {
        return;
    }
    MUX_CHECK(!pair.server->draining());
    MUX_CHECK(pair.server->SendGoAway(0, 0));
    MUX_CHECK(pair.server->draining());
    MUX_CHECK(pair.server->OpenStream() == nullptr);

    bool peer_draining = false;
    for (int attempt = 0; attempt < 100 && !peer_draining; ++attempt) {
        peer_draining = pair.client->draining();
        if (!peer_draining) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    MUX_CHECK(peer_draining);
    pair.Stop();
}

void TestShutdownWakesReader() {
    std::string error;
    SessionPair pair;
    {
        const bool connected = pair.Connect(&error);
        MUX_CHECK(connected);
        if (!connected) {
            std::fprintf(stderr, "[mux-test] connect failed: %s\n", error.c_str());
        }
    }
    if (!pair.server || !pair.client) {
        return;
    }
    MuxStream::Ptr remote = pair.server->OpenStream("127.0.0.1", 4000);
    MUX_CHECK(remote != nullptr);
    MuxStream::Ptr local = pair.WaitOpened(1, 3000);
    MUX_CHECK(local != nullptr);
    if (!remote || !local) {
        pair.Stop();
        return;
    }

    std::atomic<int> read_result{2};
    std::thread reader([&] {
        char byte = 0;
        const auto result = local->Read(&byte, 1);
        read_result.store(result.count == 0 ? 0 : 1);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    pair.server->Shutdown("test shutdown");
    reader.join();
    MUX_CHECK_EQ(read_result.load(), 0);
    MUX_CHECK(local->peer_closed());
    MUX_CHECK(!pair.server->alive());
    pair.Stop();
}

void TestLifecycleAndStats() {
    std::string error;
    TcpPair tcp;
    MUX_CHECK(tcp.Open(&error));
    if (!tcp.server || !tcp.client) {
        return;
    }
    MuxSession::Ptr session = MuxSession::Create(tcp.server, MakeConfig());
    MUX_CHECK(session != nullptr);
    if (!session) {
        return;
    }
    MUX_CHECK(session->alive());
    MUX_CHECK(session->streams_active() == 0);
    MUX_CHECK_EQ(session->streams_total(), static_cast<std::uint64_t>(0));
    MUX_CHECK_EQ(session->bytes_in(), static_cast<std::uint64_t>(0));
    MUX_CHECK_EQ(session->bytes_out(), static_cast<std::uint64_t>(0));
    MUX_CHECK(session->conn() != nullptr);
    TcpConn::Ptr detached = session->DetachConn();
    MUX_CHECK(detached != nullptr);
    MUX_CHECK(session->conn() == nullptr);
    session->Stop();
    session->Stop();
    MUX_CHECK(!session->alive());

    // Negative paths: null connection, double Start, send after stop.
    MuxSession::Ptr null_session = MuxSession::Create(nullptr, MakeConfig());
    MUX_CHECK(null_session == nullptr);
    MuxSession::Ptr extra = MuxSession::Create(detached, MakeConfig());
    MUX_CHECK(extra != nullptr);
    if (extra) {
        go2cpp::ErrorPtr start_error;
        MUX_CHECK(extra->Start(MuxSession::OnOpen(), &start_error));
        go2cpp::ErrorPtr second_error;
        MUX_CHECK(!extra->Start(MuxSession::OnOpen(), &second_error));
        MUX_CHECK(second_error != nullptr);
        const std::vector<std::uint8_t> payload(4, 0x5A);
        MUX_CHECK(extra->alive());
        extra->Stop();
        MUX_CHECK(!extra->SendPayload(FrameType::kData, payload));
    }
}


/// §8.3 #10 白盒：控制帧队列满时 CLOSE 必须走独立队列、不得被丢弃。
/// 不启动会话线程，队列状态完全由测试控制，避免与发送线程竞态。
void TestCloseSurvivesControlQueueOverflow() {
    std::string error;
    TcpPair tcp;
    MUX_CHECK(tcp.Open(&error));
    if (!tcp.server || !tcp.client) {
        return;
    }
    MuxSession::Ptr session = MuxSession::Create(tcp.client, MakeConfig());
    MUX_CHECK(session != nullptr);
    if (!session) {
        return;
    }
    go2cpp::tunnel::MuxSessionAux* aux =
        go2cpp::tunnel::FindMuxSessionAux(session.get());
    MUX_CHECK(aux != nullptr);
    if (aux == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(aux->mutex);
        for (std::size_t index = 0;
             index < go2cpp::tunnel::kMaxControlFrames; ++index) {
            go2cpp::tunnel::MuxControlFrame frame;
            frame.type = static_cast<int>(FrameType::kPong);
            frame.payload = {0x01, 0x02};
            aux->control.push_back(std::move(frame));
        }
    }
    const std::vector<std::uint8_t> payload = {0x2A, 0x00, 0x00, 0x00, 0x00};
    // 普通队列已满：PONG 丢弃（可接受）。
    MUX_CHECK(!go2cpp::tunnel::QueueControlFrame(
        session.get(), static_cast<int>(FrameType::kPong), payload));
    // CLOSE 必须仍然入队（修复前与 PONG 共用队列 → 返回 false → 关闭丢失）。
    MUX_CHECK(go2cpp::tunnel::QueueControlFrame(
        session.get(), static_cast<int>(FrameType::kClose), payload));
    {
        std::lock_guard<std::mutex> lock(aux->mutex);
        MUX_CHECK_EQ(aux->critical.size(), static_cast<std::size_t>(1));
        MUX_CHECK_EQ(aux->control.size(), go2cpp::tunnel::kMaxControlFrames);
    }
    session->Stop();
}

/// §8.3 #9：会话内流数上限，超限的 OPEN 回 CLOSE(code=1)，不建流。
void TestStreamLimitRejectsOpen() {
    std::string error;
    TcpPair tcp;
    MUX_CHECK(tcp.Open(&error));
    if (!tcp.server || !tcp.client) {
        return;
    }
    MuxConfig server_config = MakeConfig();
    MuxConfig client_config = MakeConfig();
    client_config.max_streams = 2;
    MuxSession::Ptr server = MuxSession::Create(tcp.server, server_config);
    MuxSession::Ptr client = MuxSession::Create(tcp.client, client_config);
    MUX_CHECK(server != nullptr);
    MUX_CHECK(client != nullptr);
    if (!server || !client) {
        return;
    }
    Hello hello;
    hello.subdomain = "unit";
    std::vector<std::uint8_t> hello_payload;
    MUX_CHECK(go2cpp::tunnel::EncodeHello(hello, &hello_payload, nullptr));
    MUX_CHECK(client->SendPayload(FrameType::kHello, hello_payload));
    MUX_CHECK(ServerHandshake(tcp.server, &error));
    MUX_CHECK(server->Start(MuxSession::OnOpen(), nullptr));
    std::mutex opened_mutex;
    std::vector<MuxStream::Ptr> opened;
    MUX_CHECK(client->Start(
        [&](MuxStream::Ptr stream) {
            std::lock_guard<std::mutex> lock(opened_mutex);
            opened.push_back(std::move(stream));
        },
        nullptr));
    HelloAck ack;
    MUX_CHECK(client->WaitHelloAck(3000, &ack));
    MUX_CHECK(ack.status == Status::kOk);

    MuxStream::Ptr first = server->OpenStream("127.0.0.1", 1);
    MuxStream::Ptr second = server->OpenStream("127.0.0.1", 2);
    MuxStream::Ptr third = server->OpenStream("127.0.0.1", 3);
    MUX_CHECK(first != nullptr);
    MUX_CHECK(second != nullptr);
    MUX_CHECK(third != nullptr);
    // 等前两条到达对端回调；第三条只会收到 CLOSE(code=1)。
    for (int waited = 0; waited < 2000; waited += 20) {
        {
            std::lock_guard<std::mutex> lock(opened_mutex);
            if (opened.size() >= 2) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::size_t opened_count = 0;
    {
        std::lock_guard<std::mutex> lock(opened_mutex);
        opened_count = opened.size();
    }
    MUX_CHECK_EQ(opened_count, static_cast<std::size_t>(2));
    // 第三条流应被对端 CLOSE(code=1) 关闭（本端 MarkPeerClosed）。
    bool third_closed = false;
    for (int waited = 0; waited < 2000; waited += 20) {
        if (third->peer_closed()) {
            third_closed = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    MUX_CHECK(third_closed);
    // P1-b：资源限额关闭的 code 也要能读到（此前只有布尔状态）。
    MUX_CHECK_EQ(static_cast<int>(third->close_code()),
                 static_cast<int>(go2cpp::tunnel::CloseCode::kResourceLimit));
    client->Stop();
    server->Stop();
}

/// §8.2 #3：本地 Close() 后，队列里已接收的数据仍应先被读出，而不是直接 EOF。
void TestCloseDrainsReceivedQueue() {
    std::string error;
    SessionPair pair;
    MUX_CHECK(pair.Connect(&error));
    if (!pair.server || !pair.client) {
        return;
    }
    MuxStream::Ptr remote = pair.server->OpenStream("127.0.0.1", 1);
    MuxStream::Ptr local = pair.WaitOpened(1, 3000);
    MUX_CHECK(remote != nullptr);
    MUX_CHECK(local != nullptr);
    if (!remote || !local) {
        pair.Stop();
        return;
    }
    const std::string payload = "hello";
    MUX_CHECK_EQ(remote->Write(payload.data(), payload.size()).count,
                 payload.size());
    bool arrived = false;
    for (int waited = 0; waited < 2000; waited += 10) {
        if (local->bytes_in() >= payload.size()) {
            arrived = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    MUX_CHECK(arrived);
    // 本地关闭：此后不再接收新数据，但已入队的 5 字节不能丢。
    local->Close();
    char buffer[8] = {};
    const auto drained = local->Read(buffer, payload.size());
    MUX_CHECK_EQ(drained.count, payload.size());
    MUX_CHECK(std::memcmp(buffer, payload.data(), payload.size()) == 0);
    const auto eof = local->Read(buffer, 1);
    MUX_CHECK_EQ(eof.count, static_cast<std::size_t>(0));
    pair.Stop();
}

/// §8.2 #5：流已从会话流表移除后，SendData 必须失败，不能谎报成功。
void TestSendDataRejectsClosedStream() {
    std::string error;
    SessionPair pair;
    MUX_CHECK(pair.Connect(&error));
    if (!pair.server || !pair.client) {
        return;
    }
    MuxStream::Ptr remote = pair.server->OpenStream("127.0.0.1", 1);
    MuxStream::Ptr local = pair.WaitOpened(1, 3000);
    MUX_CHECK(remote != nullptr);
    MUX_CHECK(local != nullptr);
    if (!remote || !local) {
        pair.Stop();
        return;
    }
    const std::uint32_t id = remote->id();
    remote->Close();
    MUX_CHECK_EQ(pair.server->streams_active(), static_cast<std::size_t>(0));
    // 修复前该调用静默返回 true，DATA 发到对端后被当作未知 stream_id 丢弃。
    MUX_CHECK(!pair.server->SendData(id, "x", 1));
    pair.Stop();
}


/// P1-b：对端 `CloseWithCode` 的 code 必须透传；此前 `DecodeClose` 只取
/// stream_id，`MuxStream` 也没有任何可读的关闭原因。
void TestCloseCodePropagates() {
    std::string error;
    SessionPair pair;
    MUX_CHECK(pair.Connect(&error));
    if (!pair.server || !pair.client) {
        return;
    }
    MuxStream::Ptr remote = pair.server->OpenStream("127.0.0.1", 1);
    MuxStream::Ptr local = pair.WaitOpened(1, 3000);
    MUX_CHECK(remote != nullptr);
    MUX_CHECK(local != nullptr);
    if (!remote || !local) {
        pair.Stop();
        return;
    }
    MUX_CHECK_EQ(static_cast<int>(local->close_code()),
                 static_cast<int>(go2cpp::tunnel::kNoCloseCode));
    MUX_CHECK(std::strcmp(local->close_reason(), "none") == 0);
    MUX_CHECK(remote->CloseWithCode(static_cast<std::uint8_t>(
                  go2cpp::tunnel::CloseCode::kProtocolError)) == nullptr);
    bool closed = false;
    for (int waited = 0; waited < 3000; waited += 10) {
        if (local->peer_closed()) {
            closed = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    MUX_CHECK(closed);
    MUX_CHECK_EQ(static_cast<int>(local->close_code()),
                 static_cast<int>(go2cpp::tunnel::CloseCode::kProtocolError));
    MUX_CHECK(std::strcmp(local->close_reason(), "protocol-error") == 0);
    pair.Stop();
}

/// P1-a：wire 级写半关闭。客户端 `ShutdownWrite()` 后不能写、仍能读；
/// 服务端读到 EOF（写方向关）但写侧仍可用，回数据后客户端能收到。
void TestWriteHalfCloseStillReads() {
    std::string error;
    SessionPair pair;
    MUX_CHECK(pair.Connect(&error));
    if (!pair.server || !pair.client) {
        return;
    }
    MuxStream::Ptr remote = pair.server->OpenStream("127.0.0.1", 1);
    MuxStream::Ptr local = pair.WaitOpened(1, 3000);
    MUX_CHECK(remote != nullptr);
    MUX_CHECK(local != nullptr);
    if (!remote || !local) {
        pair.Stop();
        return;
    }
    // 客户端（local）半关闭写方向：发 CLOSE(code=3)，流不释放。
    MUX_CHECK(local->ShutdownWrite());
    MUX_CHECK(local->write_closed());
    MUX_CHECK(!local->peer_closed());
    MUX_CHECK_EQ(pair.client->streams_active(), static_cast<std::size_t>(1));
    const auto rejected = local->Write("x", 1);
    MUX_CHECK_EQ(rejected.count, static_cast<std::size_t>(0));
    MUX_CHECK(rejected.error != nullptr);
    MUX_CHECK(local->ShutdownWrite());  // 幂等

    // 服务端：读到 EOF（写方向已关），但流仍存活、仍可回写。
    bool half = false;
    for (int waited = 0; waited < 3000; waited += 10) {
        if (remote->peer_write_closed()) {
            half = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    MUX_CHECK(half);
    if (!half) {
        // 回归时不要继续阻塞在 Read 上：让用例快速失败而不是挂死 ctest。
        pair.Stop();
        return;
    }
    MUX_CHECK(!remote->peer_closed());
    MUX_CHECK_EQ(pair.server->streams_active(), static_cast<std::size_t>(1));
    char probe = 0;
    const auto eof = remote->Read(&probe, 1);
    MUX_CHECK_EQ(eof.count, static_cast<std::size_t>(0));
    const std::string reply = "response-after-half-close";
    const auto reply_result = remote->Write(reply.data(), reply.size());
    MUX_CHECK_EQ(reply_result.count, reply.size());
    MUX_CHECK(reply_result.error == nullptr);

    // 客户端仍能读回数据。
    std::string received;
    MUX_CHECK(ReadExact(local, &received, reply.size()));
    MUX_CHECK(received == reply);

    // 完整关闭后两侧收尾：服务端 Close() -> 客户端 peer_closed + code=0。
    remote->Close();
    bool fully_closed = false;
    for (int waited = 0; waited < 3000; waited += 10) {
        if (local->peer_closed()) {
            fully_closed = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    MUX_CHECK(fully_closed);
    MUX_CHECK_EQ(static_cast<int>(local->close_code()),
                 static_cast<int>(go2cpp::tunnel::CloseCode::kNormal));
    pair.Stop();
}


/// 会话级排队上限：慢消费者只让队列涨到上限，不无限增长（§8.3 #8）。
///
/// 接收端配置 4 帧的会话预算（单流队列放宽到 8 MiB，确保先触发会话闸门
/// 而不是单流溢出）。发送端灌 8 MiB 且接收端**从不 Read**：
/// - 前 4 帧把水位正好推到上限；
/// - 第 5 帧让「已排队 + 本帧」越界 → 接收端回 CLOSE(code=1) 关闭该流，
///   丢弃本帧，水位不再上涨；
/// - 断言全过程中 `queued_bytes_total()` 从未超过上限。
void TestSessionQueueCapStopsSlowStream() {
    std::string error;
    MuxConfig server_config = MakeConfig();
    MuxConfig client_config = MakeConfig();
    const std::size_t cap = 4U * go2cpp::tunnel::kMaxDataChunk;
    client_config.session_queue_cap = cap;
    client_config.recv_queue_cap = 8U * 1024U * 1024U;
    SessionPair pair;
    MUX_CHECK(pair.Connect(server_config, client_config, &error));
    if (!pair.server || !pair.client) {
        return;
    }
    MuxStream::Ptr sender = pair.server->OpenStream("127.0.0.1", 1);
    MUX_CHECK(sender != nullptr);
    if (!sender) {
        pair.Stop();
        return;
    }
    const std::string payload = Pattern(8U * 1024U * 1024U, 7);
    std::thread writer([&] {
        std::size_t written = 0;
        while (written < payload.size()) {
            const auto result =
                sender->Write(payload.data() + written, payload.size() - written);
            if (result.count == 0) {
                break;
            }
            written += result.count;
        }
    });
    bool overflowed = false;
    bool rejected = false;
    for (int waited = 0; waited < 5000; waited += 10) {
        if (pair.client->queued_bytes_total() > cap) {
            overflowed = true;
        }
        if (sender->peer_closed()) {
            rejected = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    writer.join();
    MUX_CHECK(!overflowed);
    MUX_CHECK(rejected);
    MUX_CHECK_EQ(static_cast<int>(sender->close_code()),
                 static_cast<int>(go2cpp::tunnel::CloseCode::kResourceLimit));
    // 被杀的流在接收端仍持有已排队数据（读线程未读），水位不会瞬间归零，
    // 但绝不能超过上限。
    MUX_CHECK(pair.client->queued_bytes_total() <= cap);
    pair.Stop();
}

/// ②超限拒绝新 OPEN ③读空后恢复：两条流各占一半预算，第三条被拒；
/// 消费完再开第四条必须成功（§8.3 #8）。
void TestSessionQueueCapRejectsOpenThenRecovers() {
    std::string error;
    MuxConfig server_config = MakeConfig();
    MuxConfig client_config = MakeConfig();
    const std::size_t frame = go2cpp::tunnel::kMaxDataChunk;
    const std::size_t cap = 4U * frame;
    client_config.session_queue_cap = cap;
    client_config.recv_queue_cap = 8U * 1024U * 1024U;
    SessionPair pair;
    MUX_CHECK(pair.Connect(server_config, client_config, &error));
    if (!pair.server || !pair.client) {
        return;
    }
    const std::string first_payload = Pattern(cap / 2U, 11);
    const std::string second_payload = Pattern(cap / 2U, 13);
    MuxStream::Ptr first = pair.server->OpenStream("127.0.0.1", 1);
    MUX_CHECK(first != nullptr);
    if (!first) {
        pair.Stop();
        return;
    }
    MUX_CHECK(first->Write(first_payload.data(), first_payload.size()).count ==
              first_payload.size());
    bool first_queued = false;
    for (int waited = 0; waited < 3000; waited += 10) {
        if (pair.client->queued_bytes_total() == cap / 2U) {
            first_queued = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    MUX_CHECK(first_queued);

    MuxStream::Ptr second = pair.server->OpenStream("127.0.0.1", 2);
    MUX_CHECK(second != nullptr);
    if (!second) {
        pair.Stop();
        return;
    }
    MUX_CHECK(second->Write(second_payload.data(), second_payload.size()).count ==
              second_payload.size());
    bool full = false;
    for (int waited = 0; waited < 3000; waited += 10) {
        if (pair.client->queued_bytes_total() == cap) {
            full = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    MUX_CHECK(full);
    MUX_CHECK_EQ(pair.client->queued_bytes_total(), cap);

    // ③ 水位到顶：第三条 OPEN 必须被对端以 CLOSE(code=1) 拒绝。
    MuxStream::Ptr rejected = pair.server->OpenStream("127.0.0.1", 3);
    MUX_CHECK(rejected != nullptr);
    bool refused = false;
    for (int waited = 0; waited < 3000; waited += 10) {
        if (rejected->peer_closed()) {
            refused = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    MUX_CHECK(refused);
    MUX_CHECK_EQ(static_cast<int>(rejected->close_code()),
                 static_cast<int>(go2cpp::tunnel::CloseCode::kResourceLimit));
    MUX_CHECK(pair.client->opens_rejected_by_credit() >= 1);
    // 被拒的流不能进入接收端的 opened 列表。
    {
        std::lock_guard<std::mutex> lock(pair.mutex);
        MUX_CHECK_EQ(pair.opened.size(), static_cast<std::size_t>(2));
    }

    // ④ 读空两条流 → 水位归零 → 新 OPEN 恢复。
    MuxStream::Ptr first_recv;
    MuxStream::Ptr second_recv;
    {
        std::lock_guard<std::mutex> lock(pair.mutex);
        if (pair.opened.size() == 2) {
            first_recv = pair.opened[0];
            second_recv = pair.opened[1];
        }
    }
    MUX_CHECK(first_recv != nullptr);
    MUX_CHECK(second_recv != nullptr);
    if (!first_recv || !second_recv) {
        pair.Stop();
        return;
    }
    std::string drained;
    MUX_CHECK(ReadExact(first_recv, &drained, first_payload.size()));
    MUX_CHECK(drained == first_payload);
    MUX_CHECK(ReadExact(second_recv, &drained, second_payload.size()));
    MUX_CHECK(drained == second_payload);
    bool drained_zero = false;
    for (int waited = 0; waited < 3000; waited += 10) {
        if (pair.client->queued_bytes_total() == 0) {
            drained_zero = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    MUX_CHECK(drained_zero);

    MuxStream::Ptr recovered = pair.server->OpenStream("127.0.0.1", 4);
    MUX_CHECK(recovered != nullptr);
    MuxStream::Ptr recovered_recv = pair.WaitOpened(3, 3000);
    MUX_CHECK(recovered_recv != nullptr);
    if (!recovered || !recovered_recv) {
        pair.Stop();
        return;
    }
    const std::string tail = Pattern(frame, 17);
    MUX_CHECK(recovered->Write(tail.data(), tail.size()).count == tail.size());
    std::string echoed;
    MUX_CHECK(ReadExact(recovered_recv, &echoed, tail.size()));
    MUX_CHECK(echoed == tail);
    MUX_CHECK(!recovered->peer_closed());
    pair.Stop();
}
}  // namespace

int main() {
    std::printf("=== go2cpp tunnel mux session test ===\n");
    TestHandshakeAndBidirectional();
    TestConcurrentStreams();
    TestGoAway();
    TestShutdownWakesReader();
    TestLifecycleAndStats();
    TestCloseSurvivesControlQueueOverflow();
    TestStreamLimitRejectsOpen();
    TestCloseDrainsReceivedQueue();
    TestSendDataRejectsClosedStream();
    TestCloseCodePropagates();
    TestWriteHalfCloseStillReads();
    TestSessionQueueCapStopsSlowStream();
    TestSessionQueueCapRejectsOpenThenRecovers();
    std::printf("\n[mux-session] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
