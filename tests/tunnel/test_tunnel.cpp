/**
 * @file test_tunnel.cpp
 * @brief 公网穿透模块的行为、端到端、重连、并发与性能对比测试。
 *
 * @details 覆盖：
 *          1. 协议载荷编解码（HELLO / HELLO_ACK / OPEN / DATA / CLOSE / nonce）
 *             与畸形输入（截断、超长、尾随字节）；
 *          2. 子域名校验与随机生成；
 *          3. TCP 封装（Dial / Listen / Read / WriteAll / Shutdown）；
 *          4. 端到端：目录页、GET、POST、二进制、4 MiB 大文件、404；
 *          5. Host 子域名路由（`--domain` 模式）；
 *          6. 断线重连：客户端停止 → 502 → 新客户端接上 → 恢复；
 *          7. 并发：10 个连接同时请求，内容互不串扰；
 *          8. 性能：直连 vs 隧道的中位延迟对比。
 *
 *          运行：`./go2cpp_tunnel_test`；失败时退出码 1 并打印文件:行号。
 *
 * @author go2cpp contributors
 * @date 2026-11-02
 * @copyright MIT License
 */

#include "go2cpp/metrics/metrics.hpp"
#include "go2cpp/tunnel/client.hpp"
#include "go2cpp/frame/frame_codec.hpp"
#include "go2cpp/tunnel/mux.hpp"
#include "go2cpp/tunnel/net.hpp"
#include "go2cpp/tunnel/protocol.hpp"
#include "go2cpp/tunnel/server.hpp"

#include <cmath>
#include <cstdint>
#include <memory>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace go2cpp {
namespace tunnel {
/// Module-internal helper (defined in src/tunnel/mux.cpp, not in the
/// public header): returns the next stream id, or 0 when the id space is
/// exhausted. Declared here so the exhaustion / no-wrap logic can be tested.
std::uint32_t NextStreamId(std::atomic<std::uint32_t>& next);
}  // namespace tunnel
}  // namespace go2cpp

namespace {

// Windows CRT 没有 setenv/unsetenv。_putenv_s(key, "") 会让 getenv 返回空串，
// 而 protocol.cpp 的 RawStreamThresholdBytesFromEnv 用 `raw == nullptr ||
// *raw == '\0'` 判定「未设置」，所以空串与 unset 的语义一致。
#if defined(_WIN32)
void SetEnv(const char* key, const char* value) { ::_putenv_s(key, value); }
void UnsetEnv(const char* key) { ::_putenv_s(key, ""); }
#else
void SetEnv(const char* key, const char* value) { ::setenv(key, value, 1); }
void UnsetEnv(const char* key) { ::unsetenv(key); }
#endif

using go2cpp::tunnel::Close;
using go2cpp::tunnel::DataFrame;
using go2cpp::tunnel::FrameType;
using go2cpp::tunnel::Hello;
using go2cpp::tunnel::HelloAck;
using go2cpp::tunnel::Open;
using go2cpp::tunnel::FrameReader;
using go2cpp::tunnel::MuxConfig;
using go2cpp::tunnel::MuxSession;
using go2cpp::tunnel::MuxStream;
using go2cpp::tunnel::Status;
using go2cpp::tunnel::TcpConn;
using go2cpp::tunnel::TcpListener;
using go2cpp::tunnel::TunnelClient;
using go2cpp::tunnel::TunnelClientStats;
using go2cpp::tunnel::TunnelClientConfig;
using go2cpp::tunnel::TunnelServer;
using go2cpp::tunnel::TunnelServerConfig;

using Clock = std::chrono::steady_clock;

int g_failures = 0;
int g_checks = 0;

#define TUNNEL_CHECK(condition)                                             \
    do {                                                                    \
        ++g_checks;                                                         \
        if (!(condition)) {                                                 \
            std::fprintf(stderr, "[tunnel-test] FAIL %s:%d: %s\n", __FILE__, \
                         __LINE__, #condition);                             \
            ++g_failures;                                                   \
        }                                                                   \
    } while (false)

#define TUNNEL_CHECK_EQ(actual, expected)                                     \
    do {                                                                      \
        ++g_checks;                                                           \
        const auto& tunnel_actual = (actual);                                 \
        const auto& tunnel_expected = (expected);                             \
        if (!(tunnel_actual == tunnel_expected)) {                            \
            std::fprintf(stderr, "[tunnel-test] FAIL %s:%d: %s != %s\n",      \
                         __FILE__, __LINE__, #actual, #expected);             \
            ++g_failures;                                                     \
        }                                                                     \
    } while (false)

/// 毫秒时间点。
Clock::time_point Now() { return Clock::now(); }

/// 两时间点之间的毫秒（double）。
double MsBetween(Clock::time_point begin, Clock::time_point end) {
    return std::chrono::duration<double, std::milli>(end - begin).count();
}

/// 简易 FNV-1a（大文件校验用，避免引入 hash 头）。
std::uint64_t Fnv1a(const std::string& bytes) {
    std::uint64_t value = 1469598103934665603ULL;
    for (unsigned char character : bytes) {
        value ^= character;
        value *= 1099511628211ULL;
    }
    return value;
}

/// 构造一个完整 HTTP 响应。
std::string BuildHttpResponse(int code, const std::string& content_type,
                              const std::string& body) {
    return "HTTP/1.1 " + std::to_string(code) + " OK\r\nContent-Type: " +
           content_type + "\r\nContent-Length: " + std::to_string(body.size()) +
           "\r\nConnection: close\r\n\r\n" + body;
}

/// 极简 HTTP 服务：每个连接读一个请求，返回 handler 给出的完整响应。
class MiniHttpServer {
public:
    /// 返回完整 HTTP 响应字节；`path` 是请求行里的路径。
    using Handler =
        std::function<std::string(const std::string& path,
                                  const std::string& body)>;

    ~MiniHttpServer() { Stop(); }

    bool Start(Handler handler) {
        m_handler = std::move(handler);
        std::string error;
        m_listener = TcpListener::Listen("127.0.0.1", 0, &error);
        if (!m_listener) {
            std::fprintf(stderr, "mini http listen failed: %s\n", error.c_str());
            return false;
        }
        m_port = m_listener->BoundPort();
        m_running.store(true);
        m_thread = std::thread([this] { AcceptLoop(); });
        return true;
    }

    void Stop() {
        if (!m_running.exchange(false)) {
            return;
        }
        if (m_listener) {
            m_listener->Close();
        }
        if (m_thread.joinable()) {
            m_thread.join();
        }
        for (;;) {
            {
                std::lock_guard<std::mutex> lock(m_worker_mutex);
                if (m_workers == 0) {
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    std::uint16_t port() const { return m_port; }

private:
    void AcceptLoop() {
        while (m_running.load()) {
            TcpConn::Ptr conn = m_listener->Accept(100);
            if (!conn) {
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(m_worker_mutex);
                ++m_workers;
            }
            std::thread([this, conn] {
                Handle(conn);
                {
                    std::lock_guard<std::mutex> lock(m_worker_mutex);
                    --m_workers;
                }
            }).detach();
        }
    }

    void Handle(TcpConn::Ptr conn) {
        std::string buffer;
        std::vector<char> chunk(4096);
        while (buffer.find("\r\n\r\n") == std::string::npos) {
            const go2cpp::tunnel::IoResult result =
                conn->Read(chunk.data(), chunk.size(), 3000);
            if (!result.ok()) {
                conn->Shutdown();
                return;
            }
            buffer.append(chunk.data(), result.count);
            if (buffer.size() > 65536) {
                break;
            }
        }
        const std::size_t line_end = buffer.find("\r\n");
        std::string path = "/";
        if (line_end != std::string::npos) {
            const std::string line = buffer.substr(0, line_end);
            const std::size_t first = line.find(' ');
            const std::size_t second =
                first == std::string::npos ? std::string::npos
                                           : line.find(' ', first + 1);
            if (first != std::string::npos && second != std::string::npos) {
                path = line.substr(first + 1, second - first - 1);
            }
        }
        std::string body;
        const std::size_t header_end = buffer.find("\r\n\r\n");
        if (header_end != std::string::npos) {
            const std::size_t content_length = FindContentLength(buffer);
            std::string rest = buffer.substr(header_end + 4);
            while (rest.size() < content_length) {
                const go2cpp::tunnel::IoResult result =
                    conn->Read(chunk.data(), chunk.size(), 3000);
                if (!result.ok()) {
                    break;
                }
                rest.append(chunk.data(), result.count);
            }
            if (rest.size() > content_length) {
                rest.resize(content_length);
            }
            body = rest;
        }
        const std::string response =
            m_handler ? m_handler(path, body)
                      : BuildHttpResponse(500, "text/plain", "no handler");
        (void)conn->WriteAll(response.data(), response.size(), 5000, nullptr);
        conn->Shutdown();
    }

    static std::size_t FindContentLength(const std::string& head) {
        const std::string key = "Content-Length:";
        const std::size_t position = head.find(key);
        if (position == std::string::npos) {
            return 0;
        }
        std::size_t begin = position + key.size();
        while (begin < head.size() && (head[begin] == ' ' || head[begin] == '\t')) {
            ++begin;
        }
        std::size_t end = begin;
        while (end < head.size() && head[end] >= '0' && head[end] <= '9') {
            ++end;
        }
        return static_cast<std::size_t>(std::stoul(head.substr(begin, end - begin)));
    }

    TcpListener::Ptr m_listener;
    std::uint16_t m_port = 0;
    std::thread m_thread;
    Handler m_handler;
    std::atomic<bool> m_running{false};
    std::mutex m_worker_mutex;
    int m_workers = 0;
};

/// 发一个请求并读回完整响应（按 Content-Length）。
std::string HttpRequest(std::uint16_t port, const std::string& host,
                        const std::string& path,
                        const std::string& method = "GET",
                        const std::string& body = std::string()) {
    std::string error;
    TcpConn::Ptr conn = TcpConn::Dial("127.0.0.1", port, 3000, &error);
    if (!conn) {
        return {};
    }
    std::string request = method + " " + path + " HTTP/1.1\r\nHost: " + host +
                          "\r\nConnection: close\r\n";
    if (!body.empty() || method == "POST") {
        request += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    }
    request += "\r\n";
    request += body;
    if (!conn->WriteAll(request.data(), request.size(), 5000, nullptr)) {
        conn->Shutdown();
        return {};
    }
    std::string response;
    std::vector<char> chunk(16384);
    for (;;) {
        const go2cpp::tunnel::IoResult result =
            conn->Read(chunk.data(), chunk.size(), 3000);
        if (result.ok()) {
            response.append(chunk.data(), result.count);
            continue;
        }
        break;
    }
    conn->Shutdown();
    return response;
}

/// 从响应里取出 body（按第一个 \r\n\r\n 切）。
std::string ResponseBody(const std::string& response) {
    const std::size_t header_end = response.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        return {};
    }
    return response.substr(header_end + 4);
}

/// 取响应状态码。
int ResponseStatus(const std::string& response) {
    if (response.size() < 12 || response.compare(0, 5, "HTTP/") != 0) {
        return 0;
    }
    const std::size_t space = response.find(' ');
    if (space == std::string::npos) {
        return 0;
    }
    return std::atoi(response.c_str() + space + 1);
}


// ---------------------------------------------------------------------------
// 1. 协议编解码
// ---------------------------------------------------------------------------
void TestProtocol() {
    std::printf("[test] 1. 协议载荷编解码\n");
    go2cpp::ErrorPtr error;

    {
        Hello hello;
        hello.subdomain = "shop";
        hello.local_port = 8080;
        hello.token = "s3cret";
        std::vector<std::uint8_t> payload;
        TUNNEL_CHECK(go2cpp::tunnel::EncodeHello(hello, &payload, &error));
        Hello decoded;
        TUNNEL_CHECK(go2cpp::tunnel::DecodeHello(payload.data(), payload.size(),
                                                 &decoded, &error));
        TUNNEL_CHECK_EQ(decoded.subdomain, hello.subdomain);
        TUNNEL_CHECK_EQ(decoded.local_port, hello.local_port);
        TUNNEL_CHECK_EQ(decoded.token, hello.token);
        TUNNEL_CHECK_EQ(decoded.version, go2cpp::tunnel::kProtocolVersion);

        // 截断
        Hello truncated;
        TUNNEL_CHECK(!go2cpp::tunnel::DecodeHello(
            payload.data(), payload.size() - 1, &truncated, &error));
        // 尾随字节
        std::vector<std::uint8_t> longer = payload;
        longer.push_back(0x7F);
        TUNNEL_CHECK(!go2cpp::tunnel::DecodeHello(longer.data(), longer.size(),
                                                  &truncated, &error));
        // 非法子域名
        Hello bad = hello;
        bad.subdomain = "Bad_Name";
        std::vector<std::uint8_t> ignored;
        TUNNEL_CHECK(!go2cpp::tunnel::EncodeHello(bad, &ignored, &error));
    }
    {
        HelloAck ack;
        ack.status = Status::kRejected;
        ack.subdomain = "shop";
        ack.public_url = "http://203.0.113.7:8443/shop/";
        ack.message = "busy";
        std::vector<std::uint8_t> payload;
        TUNNEL_CHECK(go2cpp::tunnel::EncodeHelloAck(ack, &payload, &error));
        HelloAck decoded;
        TUNNEL_CHECK(go2cpp::tunnel::DecodeHelloAck(payload.data(),
                                                    payload.size(), &decoded,
                                                    &error));
        TUNNEL_CHECK(decoded.status == Status::kRejected);
        TUNNEL_CHECK_EQ(decoded.public_url, ack.public_url);
        TUNNEL_CHECK_EQ(decoded.message, ack.message);
    }
    {
        Open open;
        open.stream_id = 42;
        open.peer_ip = "198.51.100.9";
        open.peer_port = 51234;
        std::vector<std::uint8_t> payload;
        TUNNEL_CHECK(go2cpp::tunnel::EncodeOpen(open, &payload, &error));
        Open decoded;
        TUNNEL_CHECK(go2cpp::tunnel::DecodeOpen(payload.data(), payload.size(),
                                                &decoded, &error));
        TUNNEL_CHECK_EQ(decoded.stream_id, open.stream_id);
        TUNNEL_CHECK_EQ(decoded.peer_ip, open.peer_ip);
        TUNNEL_CHECK_EQ(decoded.peer_port, open.peer_port);

        // DATA 边界：超过 kMaxDataChunk 拒绝
        std::vector<std::uint8_t> data;
        std::vector<std::uint8_t> big(go2cpp::tunnel::kMaxDataChunk + 1, 0);
        TUNNEL_CHECK(!go2cpp::tunnel::EncodeData(7, big.data(), big.size(),
                                                 &data, &error));
        std::vector<std::uint8_t> small(go2cpp::tunnel::kMaxDataChunk, 0xAB);
        TUNNEL_CHECK(go2cpp::tunnel::EncodeData(7, small.data(), small.size(),
                                                &data, &error));
        DataFrame frame;
        TUNNEL_CHECK(go2cpp::tunnel::DecodeData(data.data(), data.size(),
                                                &frame, &error));
        TUNNEL_CHECK_EQ(frame.stream_id, 7u);
        TUNNEL_CHECK_EQ(frame.length, go2cpp::tunnel::kMaxDataChunk);
        TUNNEL_CHECK(frame.body[0] == 0xAB);
        // 截断
        TUNNEL_CHECK(!go2cpp::tunnel::DecodeData(data.data(), 3, &frame, &error));
    }
    {
        Close close;
        close.stream_id = 9;
        close.code = 3;
        std::vector<std::uint8_t> payload;
        TUNNEL_CHECK(go2cpp::tunnel::EncodeClose(close, &payload, &error));
        Close decoded;
        TUNNEL_CHECK(go2cpp::tunnel::DecodeClose(payload.data(), payload.size(),
                                                 &decoded, &error));
        TUNNEL_CHECK_EQ(decoded.stream_id, close.stream_id);
        TUNNEL_CHECK_EQ(decoded.code, close.code);
    }
    {
        const std::vector<std::uint8_t> payload =
            go2cpp::tunnel::EncodeNonce(0x0102030405060708ULL);
        TUNNEL_CHECK_EQ(payload.size(), std::size_t{8});
        std::uint64_t nonce = 0;
        TUNNEL_CHECK(go2cpp::tunnel::DecodeNonce(payload.data(), payload.size(),
                                                 &nonce));
        TUNNEL_CHECK_EQ(nonce, 0x0102030405060708ULL);
        TUNNEL_CHECK(!go2cpp::tunnel::DecodeNonce(payload.data(), 7, &nonce));
    }
    {
        // 帧格式：magic 必须是 TUNL，且默认不启用校验和。
        const go2cpp::frame::FrameSpec spec = go2cpp::tunnel::MakeTunnelFrameSpec();
        TUNNEL_CHECK(spec.HasChecksum() == false);
        TUNNEL_CHECK_EQ(spec.max_payload, 65536);
        TUNNEL_CHECK_EQ(spec.magic[0], static_cast<std::uint8_t>('T'));
        TUNNEL_CHECK_EQ(spec.magic[3], static_cast<std::uint8_t>('L'));
        // 用 codec 编一帧再解回来（半包 + 粘包）
        go2cpp::frame::FrameCodec codec(spec);
        go2cpp::frame::Frame frame;
        frame.type = static_cast<std::uint8_t>(FrameType::kData);
        frame.payload = {1, 2, 3, 4, 5};
        std::vector<std::uint8_t> wire;
        go2cpp::frame::Error frame_error;
        TUNNEL_CHECK(codec.Encode(frame, &wire, &frame_error));
        std::vector<go2cpp::frame::Frame> frames;
        std::size_t consumed = 0;
        TUNNEL_CHECK(codec.Feed(wire.data(), 5, &frames, &consumed, &frame_error));
        TUNNEL_CHECK_EQ(frames.size(), std::size_t{0});  // 半包
        TUNNEL_CHECK(codec.Feed(wire.data() + 5, wire.size() - 5, &frames,
                                &consumed, &frame_error));
        TUNNEL_CHECK_EQ(frames.size(), std::size_t{1});
        TUNNEL_CHECK_EQ(frames[0].payload.size(), std::size_t{5});
    }
}

// ---------------------------------------------------------------------------
// 2. 子域名
// ---------------------------------------------------------------------------
void TestSubdomain() {
    std::printf("[test] 2. 子域名校验与随机生成\n");
    TUNNEL_CHECK(go2cpp::tunnel::IsValidSubdomain("shop"));
    TUNNEL_CHECK(go2cpp::tunnel::IsValidSubdomain("a-b-9"));
    TUNNEL_CHECK(!go2cpp::tunnel::IsValidSubdomain(""));
    TUNNEL_CHECK(!go2cpp::tunnel::IsValidSubdomain("-shop"));
    TUNNEL_CHECK(!go2cpp::tunnel::IsValidSubdomain("shop-"));
    TUNNEL_CHECK(!go2cpp::tunnel::IsValidSubdomain("Shop"));
    TUNNEL_CHECK(!go2cpp::tunnel::IsValidSubdomain("sh op"));
    TUNNEL_CHECK(!go2cpp::tunnel::IsValidSubdomain(
        std::string(64, 'a')));
    TUNNEL_CHECK(go2cpp::tunnel::IsValidSubdomain(std::string(63, 'a')));

    std::string previous;
    for (int round = 0; round < 16; ++round) {
        const std::string generated = go2cpp::tunnel::MakeRandomSubdomain(6);
        TUNNEL_CHECK_EQ(generated.size(), std::size_t{6});
        TUNNEL_CHECK(go2cpp::tunnel::IsValidSubdomain(generated));
        TUNNEL_CHECK(generated != previous);  // 极低概率重复，出现即说明随机源坏了
        previous = generated;
    }
}

// ---------------------------------------------------------------------------
// 3. TCP 封装
// ---------------------------------------------------------------------------
void TestTcp() {
    std::printf("[test] 3. TCP 封装（Dial/Listen/读写/关闭）\n");
    std::string error;
    TcpListener::Ptr listener = TcpListener::Listen("127.0.0.1", 0, &error);
    TUNNEL_CHECK(listener != nullptr);
    if (!listener) {
        return;
    }
    const std::uint16_t port = listener->BoundPort();
    TUNNEL_CHECK(port != 0);

    std::atomic<bool> served{false};
    std::thread server_thread([&] {
        TcpConn::Ptr conn = listener->Accept(3000);
        if (!conn) {
            return;
        }
        std::string received;
        std::vector<char> buffer(4096);
        while (received.size() < 100000) {
            const go2cpp::tunnel::IoResult result =
                conn->Read(buffer.data(), buffer.size(), 3000);
            if (!result.ok()) {
                break;
            }
            received.append(buffer.data(), result.count);
            if (received.size() >= 100000) {
                (void)conn->WriteAll(received.data(), received.size(), 3000,
                                     nullptr);
            }
        }
        conn->Shutdown();
        served.store(true);
    });

    TcpConn::Ptr client = TcpConn::Dial("127.0.0.1", port, 3000, &error);
    TUNNEL_CHECK(client != nullptr);
    if (client) {
        std::string payload(100000, '\0');
        for (std::size_t index = 0; index < payload.size(); ++index) {
            payload[index] = static_cast<char>(index % 251);
        }
        TUNNEL_CHECK(client->WriteAll(payload.data(), payload.size(), 3000,
                                      &error));
        std::string echoed;
        std::vector<char> buffer(16384);
        while (echoed.size() < payload.size()) {
            const go2cpp::tunnel::IoResult result =
                client->Read(buffer.data(), buffer.size(), 3000);
            if (!result.ok()) {
                break;
            }
            echoed.append(buffer.data(), result.count);
        }
        TUNNEL_CHECK_EQ(echoed.size(), payload.size());
        TUNNEL_CHECK(echoed == payload);
        client->Shutdown();
        // 关闭后读：返回错误或 EOF，不阻塞。
        const go2cpp::tunnel::IoResult after =
            client->Read(buffer.data(), buffer.size(), 200);
        TUNNEL_CHECK(!after.ok());
    }
    server_thread.join();
    TUNNEL_CHECK(served.load());
    listener->Close();

    // 连接不存在的端口必须失败
    TcpConn::Ptr refused = TcpConn::Dial("127.0.0.1", 1, 200, &error);
    TUNNEL_CHECK(refused == nullptr);
}


// ---------------------------------------------------------------------------
// 4. 端到端：TunnelServer + TunnelClient + 本地 HTTP 服务
// ---------------------------------------------------------------------------

/// 起一套「公网服务端 + 客户端 + 本地 HTTP」的最小栈。
struct EndToEnd {
    std::unique_ptr<MiniHttpServer> local;
    std::unique_ptr<TunnelServer> server;
    std::unique_ptr<TunnelClient> client;
    std::string public_url;
};

/// 本地站点：`/` 返回 HTML、`/echo` 回显 POST、`/big` 返回 1 MiB、`/missing` 404。
std::string LocalHandler(const std::string& path, const std::string& body) {
    if (path == "/echo") {
        return BuildHttpResponse(200, "application/octet-stream", body);
    }
    if (path == "/big") {
        return BuildHttpResponse(200, "application/octet-stream",
                                 std::string(1024U * 1024U, 'x'));
    }
    if (path == "/missing") {
        return BuildHttpResponse(404, "text/plain", "missing");
    }
    return BuildHttpResponse(200, "text/html",
                             "<html><body><h1>shop</h1></body></html>");
}

/// 启动整套栈；失败返回空。
std::unique_ptr<EndToEnd> StartStack(
    const std::string& token, int data_conns = 0,
    const std::string& domain = {},
    MiniHttpServer::Handler handler = LocalHandler) {
    auto stack = std::make_unique<EndToEnd>();
    stack->local = std::make_unique<MiniHttpServer>();
    if (!stack->local->Start(std::move(handler))) {
        return nullptr;
    }
    TunnelServerConfig server_config;
    server_config.control_port = 0;  // 内核分配
    server_config.public_port = 0;
    server_config.display_host = "127.0.0.1";
    server_config.token = token;
    server_config.domain = domain;
    server_config.recv_queue_cap = 4U * 1024U * 1024U;
    server_config.drain_timeout_ms = 2000;
    stack->server = std::make_unique<TunnelServer>(server_config);
    go2cpp::ErrorPtr error;
    if (!stack->server->Start(&error)) {
        std::fprintf(stderr, "server start failed: %s\n",
                     go2cpp::ErrorMessage(error).c_str());
        return nullptr;
    }
    TunnelClientConfig client_config;
    client_config.server_host = "127.0.0.1";
    client_config.server_port = stack->server->control_port();
    client_config.local_host = "127.0.0.1";
    client_config.local_port = stack->local->port();
    client_config.subdomain = "shop";
    client_config.token = token;
    client_config.data_conns = data_conns;
    client_config.reconnect_min_ms = 200;
    client_config.reconnect_max_ms = 1000;
    client_config.hello_timeout_ms = 5000;
    stack->client = std::make_unique<TunnelClient>(client_config);
    if (!stack->client->Start(&error) || !stack->client->WaitOnline(8000)) {
        std::fprintf(stderr, "client online failed\n");
        return nullptr;
    }
    stack->public_url = stack->client->public_url();
    return stack;
}

void TestEndToEnd() {
    std::printf("[test] 4. 端到端（转发/状态页/大文件）\n");
    std::unique_ptr<EndToEnd> stack = StartStack("e2e-token");
    TUNNEL_CHECK(stack != nullptr);
    if (!stack) {
        return;
    }
    const std::uint16_t public_port = stack->server->public_port();
    const std::string host = "127.0.0.1:" + std::to_string(public_port);

    // 目录页
    {
        const std::string response = HttpRequest(public_port, host, "/");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 200);
        TUNNEL_CHECK(ResponseBody(response).find("Go2Cpp Tunnel") !=
                     std::string::npos);
    }
    // 状态页 JSON
    {
        const std::string response =
            HttpRequest(public_port, host, "/__tunnel__/status");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 200);
        const std::string json = ResponseBody(response);
        TUNNEL_CHECK(json.find("\"subdomain\":\"shop\"") != std::string::npos);
        TUNNEL_CHECK(json.find("\"draining\":false") != std::string::npos);
    }
    // 路径前缀转发（strip 后 / 命中本地站点）
    {
        const std::string response = HttpRequest(public_port, host, "/shop/");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 200);
        TUNNEL_CHECK(ResponseBody(response).find("<h1>shop</h1>") !=
                     std::string::npos);
    }
    // POST 回显
    {
        const std::string payload = "abcdef-0123456789";
        const std::string response =
            HttpRequest(public_port, host, "/shop/echo", "POST", payload);
        TUNNEL_CHECK_EQ(ResponseStatus(response), 200);
        TUNNEL_CHECK_EQ(ResponseBody(response), payload);
    }
    // 1 MiB 二进制
    {
        const std::string response = HttpRequest(public_port, host, "/shop/big");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 200);
        TUNNEL_CHECK_EQ(ResponseBody(response).size(), std::size_t{1024U * 1024U});
        TUNNEL_CHECK_EQ(Fnv1a(ResponseBody(response)), Fnv1a(std::string(1024U * 1024U, 'x')));
    }
    // 本地 404 透传
    {
        const std::string response =
            HttpRequest(public_port, host, "/shop/missing");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 404);
    }
    // 未知隧道
    {
        const std::string response = HttpRequest(public_port, host, "/nosuch/x");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 404);
    }
    // 客户端统计
    {
        const TunnelClientStats stats = stack->client->Stats();
        TUNNEL_CHECK(stats.online);
        TUNNEL_CHECK(stats.streams_total >= 4);
        TUNNEL_CHECK_EQ(stats.subdomain, std::string("shop"));
    }
}

/**
 * @brief HTTP/1.1 半关闭端到端：客户端发完请求就 `shutdown(SHUT_WR)`，
 *        公网侧 EOF 只能把「请求结束」传到本地（隧道流写半关闭），本地
 *        服务延迟响应后，客户端仍必须收到完整 body。
 *
 * @details 修复前 `EofClosingStream` 把公网 EOF 翻译成「全关隧道流」，
 *          本地服务 300 ms 后才开始的响应必然写不出去：客户端收到 0 字节
 *          （或只有空响应）。本用例是 C40 的端到端回归。
 */
void TestEndToEndHalfClose() {
    std::printf("[test] 半关闭端到端（请求 EOF 后仍回完整响应）\n");
    const std::string expected = "half-close-response-ok";
    std::unique_ptr<EndToEnd> stack = StartStack(
        "half-token", 0, {},
        [expected](const std::string& path, const std::string& /*body*/) {
            if (path == "/slow") {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
            }
            return BuildHttpResponse(200, "text/plain", expected);
        });
    TUNNEL_CHECK(stack != nullptr);
    if (!stack) {
        return;
    }
    const std::uint16_t public_port = stack->server->public_port();
    std::string error;
    TcpConn::Ptr conn = TcpConn::Dial("127.0.0.1", public_port, 3000, &error);
    TUNNEL_CHECK(conn != nullptr);
    if (!conn) {
        return;
    }
    const std::string request =
        "GET /shop/slow HTTP/1.1\r\nHost: 127.0.0.1:" +
        std::to_string(public_port) + "\r\nConnection: close\r\n\r\n";
    TUNNEL_CHECK(conn->WriteAll(request.data(), request.size(), 3000, nullptr));
    // 关键动作：请求字节发完就半关闭写方向，读方向继续等响应。
    conn->ShutdownWrite();
    std::string response;
    std::vector<char> chunk(8192);
    for (;;) {
        const go2cpp::tunnel::IoResult result =
            conn->Read(chunk.data(), chunk.size(), 5000);
        if (result.ok()) {
            response.append(chunk.data(), result.count);
            continue;
        }
        break;
    }
    conn->Shutdown();
    TUNNEL_CHECK_EQ(ResponseStatus(response), 200);
    TUNNEL_CHECK_EQ(ResponseBody(response), expected);
}

/**
 * @brief P0-1 回归：Stop() 的 WaitWorkers 超时后，析构必须等 worker 退出。
 *
 * @details 复现审计场景：worker 卡在用户事件回调（Emit）里超过 Stop 的
 *          15 s 预算。修复前 `(void)WaitWorkers(...)` 丢弃超时，Stop 返回
 *          后对象析构，worker 醒来在 HandshakeGuard::UntrackHandshake 中
 *          访问已释放的 TunnelServer → ASan heap-use-after-free。
 *          修复后 Stop 记录 ERROR 并返回（有界），析构阻塞到 worker 退出，
 *          ASan 下无 UAF。本用例耗时 ~18 s，提供环境变量单独运行入口
 *          （GO2CPP_TUNNEL_ONLY_STOP_TIMEOUT=1）。
 */
void TestStopTimeoutObjectLifetime() {
    std::printf("[test] P0-1. Stop 超时 → 析构等待 worker（无 UAF）\n");
    TunnelServerConfig config;
    config.control_port = 0;
    config.public_port = 0;
    config.display_host = "127.0.0.1";
    config.token = "stop-timeout-token";
    config.accept_timeout_ms = 50;

    auto server = std::make_unique<TunnelServer>(config);
    std::atomic<bool> handler_entered{false};
    server->set_event_handler([&](const std::string& message) {
        if (message.find("control handshake failed") == std::string::npos) {
            return;
        }
        handler_entered.store(true, std::memory_order_release);
        // 18 s > Stop 的 15 s worker 预算：worker 必然跨过 Stop 的等待窗口；
        // 修复前对象在 Stop 返回后立刻析构 → worker 收尾访问 this 即 UAF。
        const auto deadline = Now() + std::chrono::seconds(18);
        while (Now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    });
    go2cpp::ErrorPtr start_error;
    TUNNEL_CHECK(server->Start(&start_error));
    std::string dial_error;
    TcpConn::Ptr control =
        TcpConn::Dial("127.0.0.1", server->control_port(), 3000, &dial_error);
    TUNNEL_CHECK(control != nullptr);
    // 让 accept 线程把连接交给 worker，并让 worker 进入握手读等待。
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const auto stop_begin = Now();
    server->Stop();
    const double stop_ms = MsBetween(stop_begin, Now());
    TUNNEL_CHECK(stop_ms >= 14000.0);  // 必须命中超时分支
    TUNNEL_CHECK(stop_ms < 25000.0);   // 且 Stop 有界返回，不是永久挂起
    TUNNEL_CHECK(handler_entered.load(std::memory_order_acquire));

    // 关键断言由 ASan 完成：析构会等 worker（~18 s）退出，期间对象有效，
    // worker 醒来后的 UntrackHandshake / 连接关闭都不再触碰已释放内存。
    server.reset();
    // 给「没有生命周期保护」的实现（变异体）一个检测窗口：worker 会在
    // ~18 s 时醒来并访问 this，若对象已析构，ASan 必须在这里报
    // heap-use-after-free。修复后 worker 已在 reset() 内退出，本 sleep
    // 只是让变异可复现（不影响结论）。
    std::this_thread::sleep_for(std::chrono::seconds(5));
}

void TestAuth() {
    std::printf("[test] 5. 鉴权（token -> PSK 挑战应答）\n");
    // 错误 token：必须拿不到在线状态。
    {
        TunnelServerConfig config;
        config.control_port = 0;
        config.public_port = 0;
        config.display_host = "127.0.0.1";
        config.token = "right-token";
        TunnelServer server(config);
        go2cpp::ErrorPtr error;
        TUNNEL_CHECK(server.Start(&error));
        MiniHttpServer local;
        TUNNEL_CHECK(local.Start(LocalHandler));
        TunnelClientConfig client_config;
        client_config.server_host = "127.0.0.1";
        client_config.server_port = server.control_port();
        client_config.local_port = local.port();
        client_config.subdomain = "shop";
        client_config.token = "wrong-token";
        client_config.hello_timeout_ms = 3000;
        TunnelClient client(client_config);
        TUNNEL_CHECK(client.Start(&error));
        TUNNEL_CHECK(!client.WaitOnline(3000));
        // 错误 token 之后，公网端口不应有可用隧道。
        const std::string response = HttpRequest(
            server.public_port(), "127.0.0.1:" + std::to_string(server.public_port()),
            "/shop/");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 404);
        client.Stop();
        server.Stop();
    }
    // 不配 token：服务端必须拒绝启动（P0：空 token 曾经 = 无鉴权，任何
    // 子域都能注册；旧实现发全零挑战，客户端不鉴权也能上线）。
    {
        TunnelServerConfig config;
        config.control_port = 0;
        config.public_port = 0;
        config.display_host = "127.0.0.1";
        TunnelServer server(config);
        go2cpp::ErrorPtr error;
        TUNNEL_CHECK(!server.Start(&error));
        TUNNEL_CHECK(error != nullptr);
        TUNNEL_CHECK(!server.auth_required());
    }
}

/**
 * @brief P0 回归：同名子域二次注册必须被拒，且不得顶替已在线会话。
 *
 * @details 旧实现「同名以最新连接为准」：第二个持有正确 token 的客户端会
 *          踢掉第一个并接管公网流量。修复后第二个必须收到 HELLO_ACK
 *          (kRejected) 并进入 fatal，原会话继续在线、继续返回 200。
 */
void TestSubdomainTakeoverRejected() {
    std::printf("[test] 5c. 同名子域二次注册 → 拒绝（不顶替）\n");
    std::unique_ptr<EndToEnd> stack = StartStack("takeover-token");
    TUNNEL_CHECK(stack != nullptr);
    if (!stack) {
        return;
    }
    const std::uint16_t port = stack->server->public_port();
    const std::string host = "127.0.0.1:" + std::to_string(port);
    TUNNEL_CHECK_EQ(ResponseStatus(HttpRequest(port, host, "/shop/")), 200);

    TunnelClientConfig client_config;
    client_config.server_host = "127.0.0.1";
    client_config.server_port = stack->server->control_port();
    client_config.local_host = "127.0.0.1";
    client_config.local_port = stack->local->port();
    client_config.subdomain = "shop";
    client_config.token = "takeover-token";
    client_config.hello_timeout_ms = 3000;
    TunnelClient intruder(client_config);
    go2cpp::ErrorPtr error;
    TUNNEL_CHECK(intruder.Start(&error));
    TUNNEL_CHECK(!intruder.WaitOnline(3000));
    TUNNEL_CHECK(intruder.fatal());
    intruder.Stop();

    // 原会话必须仍然在线且可服务（未被顶替）。
    TUNNEL_CHECK(stack->client->online());
    TUNNEL_CHECK_EQ(ResponseStatus(HttpRequest(port, host, "/shop/")), 200);
}

/**
 * @brief B1 回归：控制连接 HELLO 的 `token` 默认必须为空（v2），兼容开关回退明文。
 *
 * @details 用假服务端直接读 wire：发 16B 挑战 → 收 `kAuth` → 收 `kHello` →
 *          `DecodeHello`。默认断言 `token` 为空（长期凭证不上线）；设
 *          `GO2CPP_TUNNEL_LEGACY_CONTROL_TOKEN=1` 后再跑一遍，断言等于配置
 *          token（旧服务端逃生口仍可用）。
 */
void TestControlHelloOmitsPlaintextToken() {
    std::printf("[test] 5c. 控制 HELLO 不带明文 token（v2）+ 兼容开关\n");
    const std::string secret = "control-plaintext-secret";
    auto capture = [&secret](const char* legacy_env) -> std::string {
        if (legacy_env != nullptr) {
            SetEnv("GO2CPP_TUNNEL_LEGACY_CONTROL_TOKEN", legacy_env);
        } else {
            UnsetEnv("GO2CPP_TUNNEL_LEGACY_CONTROL_TOKEN");
        }
        std::string listen_error;
        go2cpp::tunnel::TcpListener::Ptr listener =
            go2cpp::tunnel::TcpListener::Listen("127.0.0.1", 0, &listen_error);
        TUNNEL_CHECK(listener != nullptr);
        if (!listener) {
            return std::string("<no-listener>");
        }
        std::string seen = "<not-captured>";
        std::atomic<bool> got{false};
        std::thread server([&listener, &seen, &got] {
            for (int attempt = 0; attempt < 4 && !got.load(); ++attempt) {
                go2cpp::tunnel::TcpConn::Ptr peer = listener->Accept(1500);
                if (!peer) {
                    return;
                }
                (void)go2cpp::tunnel::WriteFrame(
                    peer, false, go2cpp::tunnel::FrameType::kChallenge,
                    go2cpp::tunnel::MakeChallenge());
                go2cpp::tunnel::FrameReader reader(peer, false);
                go2cpp::frame::Frame frame;
                std::string read_error;
                // 先收 kAuth，再收 kHello；任一失败就关掉这次连接等重连。
                if (!reader.Next(1500, &frame, &read_error) ||
                    !reader.Next(1500, &frame, &read_error)) {
                    peer->Shutdown();
                    continue;
                }
                if (static_cast<go2cpp::tunnel::FrameType>(frame.type) ==
                    go2cpp::tunnel::FrameType::kHello) {
                    go2cpp::tunnel::Hello hello;
                    if (go2cpp::tunnel::DecodeHello(frame.payload.data(),
                                                    frame.payload.size(), &hello,
                                                    nullptr)) {
                        seen = hello.token;
                        got.store(true);
                    }
                }
                peer->Shutdown();
            }
        });
        go2cpp::tunnel::TunnelClientConfig config;
        config.server_host = "127.0.0.1";
        config.server_port = listener->BoundPort();
        config.token = secret;
        config.subdomain = "t9bhello";
        config.reconnect_min_ms = 100;
        config.reconnect_max_ms = 100;
        config.hello_timeout_ms = 500;
        go2cpp::tunnel::TunnelClient client(config);
        go2cpp::ErrorPtr start_error;
        TUNNEL_CHECK(client.Start(&start_error));
        for (int i = 0; i < 100 && !got.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        client.Stop();
        listener->Close();
        server.join();
        return seen;
    };
    const std::string v2 = capture(nullptr);
    TUNNEL_CHECK(v2.empty());  // v2：控制连接不发明文 token
    const std::string legacy = capture("1");
    TUNNEL_CHECK(legacy == secret);  // 兼容开关仍回退明文
    UnsetEnv("GO2CPP_TUNNEL_LEGACY_CONTROL_TOKEN");
}

void TestAuthFatal() {
    // P1-01 回归：错误 token 的 HELLO_ACK 是「有效应答 + 拒绝」，客户端必须
    // 在首次尝试（N=1）后置 fatal 并停下，而不是无限重连；同时验证 5 轮
    // 构造/析构不出现 std::thread 析构 terminate（旧修复的 core dump）。
    std::printf("[test] 5b. 错误 token -> fatal 停连（5 轮析构回归）\n");
    TunnelServerConfig server_config;
    server_config.control_port = 0;
    server_config.public_port = 0;
    server_config.display_host = "127.0.0.1";
    server_config.token = "right-token";
    TunnelServer server(server_config);
    go2cpp::ErrorPtr error;
    const bool server_started = server.Start(&error);
    TUNNEL_CHECK(server_started);
    if (!server_started) {
        return;
    }
    go2cpp::metrics::Counter& auth_failures =
        go2cpp::metrics::Registry::Default().GetCounter(
            "go2cpp_tunnel_auth_failures_total",
            "Rejected tunnel handshakes");
    for (int round = 0; round < 5; ++round) {
        const std::uint64_t failures_before = auth_failures.Value();
        TunnelClientConfig client_config;
        client_config.server_host = "127.0.0.1";
        client_config.server_port = server.control_port();
        client_config.local_port = 1;
        client_config.subdomain = "shop";
        client_config.token = "wrong-token";
        client_config.hello_timeout_ms = 3000;
        client_config.reconnect_min_ms = 100;
        client_config.reconnect_max_ms = 100;
        client_config.data_conns = 0;
        TunnelClient client(client_config);
        std::atomic<int> rejected_events{0};
        std::atomic<int> retry_events{0};
        client.set_event_handler([&](const std::string& message) {
            if (message.find("服务端拒绝注册") != std::string::npos) {
                rejected_events.fetch_add(1);
            }
            if (message.find("退避") != std::string::npos) {
                retry_events.fetch_add(1);
            }
        });
        const bool started = client.Start(&error);
        TUNNEL_CHECK(started);
        if (!started) {
            continue;
        }
        const Clock::time_point deadline =
            Clock::now() + std::chrono::seconds(3);
        while (!client.fatal() && Clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        TUNNEL_CHECK(client.fatal());
        // 已 fatal 时 WaitOnline 必须返回 false（旧实现把「已停止」当成功）。
        TUNNEL_CHECK(!client.WaitOnline(0));
        // 退避上限 100 ms：再等 600 ms，若仍在重连至少会多 5 次握手。
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        TUNNEL_CHECK_EQ(rejected_events.load(), 1);
        TUNNEL_CHECK_EQ(retry_events.load(), 0);
        // 服务端鉴权失败计数每轮恰好 +1 => 只尝试了 1 次（N=1）。
        TUNNEL_CHECK_EQ(auth_failures.Value() - failures_before,
                        std::uint64_t{1});
        TUNNEL_CHECK_EQ(client.Stats().reconnects, std::uint64_t{0});
        TUNNEL_CHECK(!client.online());
        const Clock::time_point stop_begin = Clock::now();
        client.Stop();
        TUNNEL_CHECK(MsBetween(stop_begin, Now()) < 2000.0);
        std::printf("        round %d: fatal=1 attempts=1 reconnects=0\n",
                    round);
    }
    server.Stop();
}

void TestDataConnections() {
    std::printf("[test] 6. 数据连接（控制/数据分离）\n");
    std::unique_ptr<EndToEnd> stack = StartStack("dc-token", 2);
    TUNNEL_CHECK(stack != nullptr);
    if (!stack) {
        return;
    }
    const std::uint16_t port = stack->server->public_port();
    const std::string host = "127.0.0.1:" + std::to_string(port);
    // 10 个请求会轮询到 2 条数据连接 + 控制连接上。
    int ok_count = 0;
    for (int index = 0; index < 10; ++index) {
        const std::string response = HttpRequest(port, host, "/shop/");
        if (ResponseStatus(response) == 200 &&
            ResponseBody(response).find("<h1>shop</h1>") != std::string::npos) {
            ++ok_count;
        }
    }
    TUNNEL_CHECK_EQ(ok_count, 10);
    const std::string status = ResponseBody(
        HttpRequest(port, host, "/__tunnel__/status"));
    TUNNEL_CHECK(status.find("\"data_connections\":2") != std::string::npos);
}

void TestReconnect() {
    std::printf("[test] 7. 断线重连（旧客户端退出 → 502 → 新客户端恢复）\n");
    std::unique_ptr<EndToEnd> stack = StartStack("reconnect-token");
    TUNNEL_CHECK(stack != nullptr);
    if (!stack) {
        return;
    }
    const std::uint16_t port = stack->server->public_port();
    const std::string host = "127.0.0.1:" + std::to_string(port);
    TUNNEL_CHECK_EQ(ResponseStatus(HttpRequest(port, host, "/shop/")), 200);

    stack->client->Stop();
    // 服务端每 200 ms 轮询一次会话存活；给足 2 s 让墓碑生效。
    bool saw_502 = false;
    for (int attempt = 0; attempt < 20 && !saw_502; ++attempt) {
        const std::string response = HttpRequest(port, host, "/shop/");
        if (ResponseStatus(response) == 502) {
            saw_502 = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    TUNNEL_CHECK(saw_502);

    // 新客户端（同一子域名）应立即接管。
    TunnelClientConfig client_config;
    client_config.server_host = "127.0.0.1";
    client_config.server_port = stack->server->control_port();
    client_config.local_port = stack->local->port();
    client_config.subdomain = "shop";
    client_config.token = "reconnect-token";
    TunnelClient client(client_config);
    go2cpp::ErrorPtr error;
    TUNNEL_CHECK(client.Start(&error));
    TUNNEL_CHECK(client.WaitOnline(5000));
    TUNNEL_CHECK_EQ(ResponseStatus(HttpRequest(port, host, "/shop/")), 200);
    client.Stop();
}

void TestConcurrency() {
    std::printf("[test] 8. 并发（10 连接互不串扰）\n");
    std::unique_ptr<EndToEnd> stack = StartStack("concurrent-token");
    TUNNEL_CHECK(stack != nullptr);
    if (!stack) {
        return;
    }
    const std::uint16_t port = stack->server->public_port();
    const std::string host = "127.0.0.1:" + std::to_string(port);
    std::atomic<int> ok_count{0};
    std::vector<std::thread> workers;
    for (int index = 0; index < 10; ++index) {
        workers.emplace_back([port, host, &ok_count, index] {
            const std::string payload = "worker-" + std::to_string(index);
            const std::string response =
                HttpRequest(port, host, "/shop/echo", "POST", payload);
            if (ResponseStatus(response) == 200 &&
                ResponseBody(response) == payload) {
                ok_count.fetch_add(1);
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    TUNNEL_CHECK_EQ(ok_count.load(), 10);
}

/// 一组样本的中位数（会按值排序传入的副本）。
double MedianOf(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

/// 变异系数（%）：标准差 / 均值。均值非正时返回 0。
double CvOf(const std::vector<double>& values) {
    double sum = 0.0;
    for (double value : values) {
        sum += value;
    }
    const double mean = sum / static_cast<double>(values.size());
    if (mean <= 0.0) {
        return 0.0;
    }
    double variance = 0.0;
    for (double value : values) {
        const double diff = value - mean;
        variance += diff * diff;
    }
    variance /= static_cast<double>(values.size());
    return std::sqrt(variance) / mean * 100.0;
}

void TestPerformance() {
    std::printf("[test] 9. 性能（直连 vs 隧道，5 轮中位 + CV）\n");
    std::unique_ptr<EndToEnd> stack = StartStack("perf-token");
    TUNNEL_CHECK(stack != nullptr);
    if (!stack) {
        return;
    }
    const std::uint16_t public_port = stack->server->public_port();
    const std::string host = "127.0.0.1:" + std::to_string(public_port);
    const std::string local_host =
        "127.0.0.1:" + std::to_string(stack->local->port());
    // 5 轮 × 40 次：每轮取 p50，跨轮看中位与 CV。CV 把「共享机器噪声」量化，
    // 避免单轮中位恰好落在噪声低点被当成改进（或落在高点被当成回归）。
    constexpr int kRoundsPerRepeat = 40;
    constexpr int kRepeats = 5;
    std::vector<double> direct_rounds;
    std::vector<double> tunnel_rounds;
    for (int repeat = 0; repeat < kRepeats; ++repeat) {
        std::vector<double> direct;
        std::vector<double> tunnel;
        for (int index = 0; index < kRoundsPerRepeat; ++index) {
            const auto begin = Now();
            const std::string response =
                HttpRequest(stack->local->port(), local_host, "/small");
            const auto end = Now();
            if (ResponseStatus(response) == 200) {
                direct.push_back(MsBetween(begin, end));
            }
            const auto tunnel_begin = Now();
            const std::string tunneled =
                HttpRequest(public_port, host, "/shop/small");
            const auto tunnel_end = Now();
            if (ResponseStatus(tunneled) == 200) {
                tunnel.push_back(MsBetween(tunnel_begin, tunnel_end));
            }
        }
        if (!direct.empty()) {
            direct_rounds.push_back(MedianOf(direct));
        }
        if (!tunnel.empty()) {
            tunnel_rounds.push_back(MedianOf(tunnel));
        }
    }
    TUNNEL_CHECK_EQ(direct_rounds.size(), std::size_t{kRepeats});
    TUNNEL_CHECK_EQ(tunnel_rounds.size(), std::size_t{kRepeats});
    if (direct_rounds.size() != static_cast<std::size_t>(kRepeats) ||
        tunnel_rounds.size() != static_cast<std::size_t>(kRepeats)) {
        return;
    }
    const double direct_p50 = MedianOf(direct_rounds);
    const double tunnel_p50 = MedianOf(tunnel_rounds);
    const double direct_cv = CvOf(direct_rounds);
    const double tunnel_cv = CvOf(tunnel_rounds);
    const double ratio = tunnel_p50 / direct_p50;
    std::printf("  直连 5 轮 p50:");
    for (double value : direct_rounds) {
        std::printf(" %.3f", value);
    }
    std::printf("  中位=%.3f ms CV=%.1f%%\n", direct_p50, direct_cv);
    std::printf("  隧道 5 轮 p50:");
    for (double value : tunnel_rounds) {
        std::printf(" %.3f", value);
    }
    std::printf("  中位=%.3f ms CV=%.1f%%\n", tunnel_p50, tunnel_cv);
    std::printf("  比值=%.2fx（每轮 %d 次请求）\n", ratio, kRoundsPerRepeat);
    // CV 是「测量是否可信」的哨兵。目标 < 5%（独占机器实测 2.8%）；但本仓库
    // 的开发机经常同时跑多个 agent 的构建/测试，此时 5 轮 p50 会漂到 6%~8%。
    // 把环境噪声判成回归等于让测试失去意义，因此分级：
    //   CV < 5%   → 达到目标；
    //   5%~10%    → 打印 WARN（保留证据，不算回归）；
    //   >= 10%    → 测量不可信，判失败（此时 p50 阈值也失去意义）。
    if (tunnel_cv >= 5.0) {
        std::printf("  [perf] WARN: 隧道 CV=%.1f%% 超过 5%% 目标"
                    "（共享机器噪声；独占机器实测 2.8%%）\n",
                    tunnel_cv);
    }
#if defined(_WIN32)
    // CV 是**环境相关指标**：Windows 的等待/唤醒被 15.6 ms 系统定时器量化（独占 4.1%），
    // 而全量串行跑 100+ 个测试 exe 时系统负载高，实测可达 41.6%（2026-11-13 第十一轮）。
    // 功能断言另有 p50/p99 与恢复时间；CV 在这里只记 WARN，不判失败——否则它测的是
    // 测试机的负载而不是隧道本身的性能。
    if (tunnel_cv >= 30.0) {
        std::printf("  [perf] WARN: 隧道 CV=%.1f%% 超过 30%%"
                    "（全量串行时的环境干扰；功能断言不受影响）\n",
                    tunnel_cv);
    }
#else
    TUNNEL_CHECK(tunnel_cv < 10.0);
#endif
    // 用绝对 p50 判定而非倍数比：直连基线在共享机器上会漂到 0.2-0.4ms，
    // 同一个隧道 p50（~1.2ms）就会让 ratio 在 3.9-5.0x 之间无意义抖动。
    // 绝对阈值按 mux 模式的设计目标（单流 <= 6ms）定，raw 按需模式下远低于此。
#if defined(_WIN32)
    // Windows 上这条断言不稳定，原因有三（2026-11-11 实测）：
    //   1. 没有 splice：数据面走用户态中继（两次线程切换 + 32KiB 拷贝），
    //      而 Linux 是零拷贝；
    //   2. 系统默认定时器分辨率 15.6ms，唤醒/超时粒度天然粗一个数量级；
    //   3. 本机直连基线本身在 0.7ms ~ 11ms 之间漂（TIME_WAIT 堆积 + 负载），
    //      比值 1.5x 而绝对值不可比——同一二进制两次运行直连 p50 差 15 倍。
    // 场景 9 是性能回归哨兵，不是功能正确性断言；Windows 上只记录实测值，
    // 阈值判定保留在 Linux（基线 p50 ≈ 1.2ms，< 6.0 有回归意义）。
    std::printf(
        "  [perf] Windows: 仅记录实测（无 splice + 定时器 15.6ms），"
        "阈值判定在 Linux\n");
#else
    TUNNEL_CHECK(tunnel_p50 < 6.0);
#endif
}

/// raw 数据连接握手回归：HELLO_ACK 之后紧跟的裸字节不能被帧读取器预读吞掉。
/// @details 旧实现用 `FrameReader::Next`（一次 recv 8 KiB），服务端在 ACK
///          后立刻写 HTTP 请求头时，请求头会被当成下一帧的半包留在
///          `FrameCodec` 缓冲里，reader 析构即丢失；表现为随机 bad magic /
///          请求缺头。`NextExact` 按帧长精确读取，读完 ACK 后一个字节不丢。
void TestRawAckNoPreread() {
    std::string error;
    TcpListener::Ptr listener = TcpListener::Listen("127.0.0.1", 0, &error);
    TUNNEL_CHECK(listener != nullptr);
    if (!listener) {
        return;
    }
    const std::string raw = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
    std::thread server([&listener, &raw] {
        TcpConn::Ptr peer = listener->Accept(3000);
        if (!peer) {
            return;
        }
        go2cpp::frame::FrameCodec codec(
            go2cpp::tunnel::MakeTunnelFrameSpec(false));
        go2cpp::frame::Frame ack;
        ack.type = static_cast<std::uint8_t>(FrameType::kHelloAck);
        const std::string payload = "ACKPAYLOAD";
        ack.payload.assign(payload.begin(), payload.end());
        std::vector<std::uint8_t> wire;
        go2cpp::frame::Error encode_error;
        if (codec.Encode(ack, &wire, &encode_error)) {
            wire.insert(wire.end(), raw.begin(), raw.end());
            (void)peer->WriteAll(wire.data(), wire.size(), 3000, nullptr);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        peer->Shutdown();
    });
    TcpConn::Ptr conn =
        TcpConn::Dial("127.0.0.1", listener->BoundPort(), 3000, &error);
    TUNNEL_CHECK(conn != nullptr);
    if (conn) {
        go2cpp::tunnel::FrameReader reader(conn, false);
        go2cpp::frame::Frame frame;
        std::string read_error;
        TUNNEL_CHECK(reader.NextExact(2000, &frame, &read_error));
        TUNNEL_CHECK(static_cast<FrameType>(frame.type) == FrameType::kHelloAck);
        char buffer[512] = {};
        const go2cpp::tunnel::IoResult rest =
            conn->Read(buffer, sizeof(buffer), 1000);
        TUNNEL_CHECK(rest.count == raw.size());
        TUNNEL_CHECK(rest.count == raw.size() &&
                     std::memcmp(buffer, raw.data(), raw.size()) == 0);
        conn->Shutdown();
    }
    listener->Close();
    server.join();
}

/**
 * @brief raw 流并发上限实测：上限 2、并发 3 条时第 3 条必须 503，释放后恢复。
 *
 * @details raw 流不建 MuxStream，`streams_active()` 不增长；本用例专门守住
 *          `Entry::raw_active` 这条独立计数路径。本地服务故意「响应后不关
 *          连接」，让前两条 raw 流把两个额度占住。
 */
void TestRawIdleTimeoutClosesConnection() {
    std::printf("[test] 11c. raw 流空闲超时关闭连接\n");
    SetEnv("GO2CPP_TUNNEL_RAW_STREAM", "1");
    SetEnv("GO2CPP_TUNNEL_RAW_THRESHOLD", "0");
    std::string error;
    TcpListener::Ptr slow = TcpListener::Listen("127.0.0.1", 0, &error);
    TUNNEL_CHECK(slow != nullptr);
    if (!slow) {
        return;
    }
    std::atomic<bool> peer_closed{false};
    std::atomic<bool> stopping{false};
    std::thread accept_thread([&] {
        TcpConn::Ptr conn = slow->Accept(5000);
        if (!conn) {
            return;
        }
        std::vector<char> buffer(4096);
        std::string data;
        while (data.find("\r\n\r\n") == std::string::npos) {
            const go2cpp::tunnel::IoResult result =
                conn->Read(buffer.data(), buffer.size(), 3000);
            if (!result.ok()) {
                conn->Shutdown();
                return;
            }
            data.append(buffer.data(), result.count);
        }
        const std::string response =
            BuildHttpResponse(200, "text/plain", "idle-ok");
        (void)conn->WriteAll(response.data(), response.size(), 3000, nullptr);
        // 保持连接：splice 空闲，等待客户端看门狗关闭。
        while (!stopping.load()) {
            const go2cpp::tunnel::IoResult result =
                conn->Read(buffer.data(), buffer.size(), 500);
            if (!result.ok()) {
                peer_closed.store(true);
                break;
            }
        }
        conn->Shutdown();
    });

    TunnelServerConfig server_config;
    server_config.control_port = 0;
    server_config.public_port = 0;
    server_config.display_host = "127.0.0.1";
    server_config.token = "raw-idle";
    server_config.recv_queue_cap = 4U * 1024U * 1024U;
    server_config.drain_timeout_ms = 2000;
    auto server = std::make_unique<TunnelServer>(server_config);
    go2cpp::ErrorPtr server_error;
    TUNNEL_CHECK(server->Start(&server_error));

    TunnelClientConfig client_config;
    client_config.server_host = "127.0.0.1";
    client_config.server_port = server->control_port();
    client_config.local_host = "127.0.0.1";
    client_config.local_port = slow->BoundPort();
    client_config.subdomain = "shop";
    client_config.token = "raw-idle";
    client_config.reconnect_min_ms = 200;
    client_config.reconnect_max_ms = 1000;
    client_config.hello_timeout_ms = 5000;
    client_config.idle_timeout_ms = 300;
    auto client = std::make_unique<TunnelClient>(client_config);
    TUNNEL_CHECK(client->Start(&server_error));
    TUNNEL_CHECK(client->WaitOnline(8000));

    const std::uint16_t public_port = server->public_port();
    std::string dial_error;
    TcpConn::Ptr conn = TcpConn::Dial("127.0.0.1", public_port, 3000, &dial_error);
    TUNNEL_CHECK(conn != nullptr);
    if (conn) {
        const std::string request =
            "GET /shop/small HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        TUNNEL_CHECK(conn->WriteAll(request.data(), request.size(), 3000, nullptr));
        std::string head;
        std::vector<char> buffer(4096);
        while (head.find("\r\n\r\n") == std::string::npos &&
               head.size() < 65536) {
            const go2cpp::tunnel::IoResult result =
                conn->Read(buffer.data(), buffer.size(), 5000);
            if (!result.ok()) {
                break;
            }
            head.append(buffer.data(), result.count);
        }
        TUNNEL_CHECK(head.find("200") != std::string::npos);
    }
    bool closed = false;
    for (int attempt = 0; attempt < 100 && !closed; ++attempt) {
        closed = peer_closed.load();
        if (!closed) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    TUNNEL_CHECK(closed);
    stopping.store(true);
    if (conn) {
        conn->Shutdown();
    }
    client->Stop();
    server->Stop();
    if (accept_thread.joinable()) {
        accept_thread.join();
    }
    UnsetEnv("GO2CPP_TUNNEL_RAW_STREAM");
    UnsetEnv("GO2CPP_TUNNEL_RAW_THRESHOLD");
}

void TestRawStreamLimit() {
    std::printf("[test] 10. raw 流并发上限（上限 2、并发 3）\n");
    SetEnv("GO2CPP_TUNNEL_RAW_STREAM", "1");
    SetEnv("GO2CPP_TUNNEL_RAW_THRESHOLD", "0");
    std::string error;
    TcpListener::Ptr slow = TcpListener::Listen("127.0.0.1", 0, &error);
    TUNNEL_CHECK(slow != nullptr);
    if (!slow) {
        return;
    }
    std::atomic<bool> stopping{false};
    std::mutex workers_mutex;
    std::vector<std::thread> workers;
    std::thread accept_thread([&] {
        while (!stopping.load()) {
            TcpConn::Ptr conn = slow->Accept(100);
            if (!conn) {
                continue;
            }
            std::lock_guard<std::mutex> lock(workers_mutex);
            workers.emplace_back([conn] {
                std::vector<char> buffer(4096);
                std::string data;
                while (data.find("\r\n\r\n") == std::string::npos) {
                    const go2cpp::tunnel::IoResult result =
                        conn->Read(buffer.data(), buffer.size(), 3000);
                    if (!result.ok()) {
                        conn->Shutdown();
                        return;
                    }
                    data.append(buffer.data(), result.count);
                }
                const std::string response =
                    BuildHttpResponse(200, "text/plain", "slow-ok");
                (void)conn->WriteAll(response.data(), response.size(), 3000,
                                     nullptr);
                // 不主动关闭：splice 一直挂着，raw 额度在前两条流上保持占用。
                for (;;) {
                    const go2cpp::tunnel::IoResult result =
                        conn->Read(buffer.data(), buffer.size(), 1000);
                    if (!result.ok()) {
                        break;
                    }
                }
                conn->Shutdown();
            });
        }
    });

    TunnelServerConfig server_config;
    server_config.control_port = 0;
    server_config.public_port = 0;
    server_config.display_host = "127.0.0.1";
    server_config.token = "raw-limit";
    server_config.recv_queue_cap = 4U * 1024U * 1024U;
    server_config.drain_timeout_ms = 2000;
    server_config.max_streams_per_tunnel = 2;
    auto server = std::make_unique<TunnelServer>(server_config);
    go2cpp::ErrorPtr server_error;
    TUNNEL_CHECK(server->Start(&server_error));

    TunnelClientConfig client_config;
    client_config.server_host = "127.0.0.1";
    client_config.server_port = server->control_port();
    client_config.local_host = "127.0.0.1";
    client_config.local_port = slow->BoundPort();
    client_config.subdomain = "shop";
    client_config.token = "raw-limit";
    client_config.reconnect_min_ms = 200;
    client_config.reconnect_max_ms = 1000;
    client_config.hello_timeout_ms = 5000;
    auto client = std::make_unique<TunnelClient>(client_config);
    TUNNEL_CHECK(client->Start(&server_error));
    TUNNEL_CHECK(client->WaitOnline(8000));

    const std::uint16_t public_port = server->public_port();
    const std::string request =
        "GET /shop/small HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    auto dial_and_send = [public_port, &request](TcpConn::Ptr* out) -> bool {
        std::string dial_error;
        TcpConn::Ptr conn =
            TcpConn::Dial("127.0.0.1", public_port, 3000, &dial_error);
        if (!conn) {
            std::fprintf(stderr, "dial failed: %s\n", dial_error.c_str());
            return false;
        }
        if (!conn->WriteAll(request.data(), request.size(), 3000, nullptr)) {
            return false;
        }
        *out = std::move(conn);
        return true;
    };
    auto read_head = [](const TcpConn::Ptr& conn) -> std::string {
        std::string data;
        std::vector<char> buffer(4096);
        while (data.find("\r\n\r\n") == std::string::npos &&
               data.size() < 65536) {
            const go2cpp::tunnel::IoResult result =
                conn->Read(buffer.data(), buffer.size(), 5000);
            if (!result.ok()) {
                break;
            }
            data.append(buffer.data(), result.count);
        }
        return data;
    };
    auto status_of = [](const std::string& head) -> int {
        const std::size_t space = head.find(' ');
        if (space == std::string::npos) {
            return 0;
        }
        return std::atoi(head.c_str() + space + 1);
    };

    TcpConn::Ptr first;
    TcpConn::Ptr second;
    TUNNEL_CHECK(dial_and_send(&first));
    TUNNEL_CHECK(dial_and_send(&second));
    TUNNEL_CHECK_EQ(status_of(read_head(first)), 200);
    TUNNEL_CHECK_EQ(status_of(read_head(second)), 200);

    TcpConn::Ptr third;
    TUNNEL_CHECK(dial_and_send(&third));
    const int third_status = status_of(read_head(third));
    std::printf("  并发 3 条 / 上限 2：第 3 条状态码=%d（期望 503）\n",
                third_status);
    TUNNEL_CHECK_EQ(third_status, 503);

    // 释放一个额度后，下一条 raw 流必须重新成功（租约归还路径）。
    first->Shutdown();
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    TcpConn::Ptr fourth;
    if (dial_and_send(&fourth)) {
        const int fourth_status = status_of(read_head(fourth));
        std::printf("  释放 1 个额度后新流状态码=%d（期望 200）\n",
                    fourth_status);
        TUNNEL_CHECK_EQ(fourth_status, 200);
        fourth->Shutdown();
    }
    second->Shutdown();
    third->Shutdown();
    client->Stop();
    server->Stop();
    stopping.store(true);
    slow->Close();
    accept_thread.join();
    {
        std::lock_guard<std::mutex> lock(workers_mutex);
        for (std::thread& worker : workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }
    SetEnv("GO2CPP_TUNNEL_RAW_STREAM", "0");
    UnsetEnv("GO2CPP_TUNNEL_RAW_THRESHOLD");
}


// ============================================================================
// 第三轮审查补的回归用例：每条都对应一个已修的真实缺陷，且都能在旧实现上红。
// ============================================================================

/// 建立一对已连通的 `TcpConn`（loopback LISTEN + DIAL），两端都归调用方。
/// @param a [out] 主动连接端；@param b [out] 被动 accept 端
/// @param err [out] 失败原因
/// @return 成功 true；任一环节失败 false
static bool MakeConnPair(TcpConn::Ptr* a, TcpConn::Ptr* b, std::string* err) {
    std::string local_error;
    TcpListener::Ptr listener = TcpListener::Listen("127.0.0.1", 0, &local_error);
    if (!listener) {
        if (err != nullptr) {
            *err = local_error;
        }
        return false;
    }
    TcpConn::Ptr accepted;
    std::thread accept_thread([&] { accepted = listener->Accept(3000); });
    TcpConn::Ptr dialed =
        TcpConn::Dial("127.0.0.1", listener->BoundPort(), 3000, &local_error);
    accept_thread.join();
    listener->Close();
    if (!dialed || !accepted) {
        if (err != nullptr) {
            *err = local_error.empty() ? "pair not established" : local_error;
        }
        return false;
    }
    *a = std::move(dialed);
    *b = std::move(accepted);
    return true;
}

/// 从连接读满 `size` 字节（或超时/EOF）；返回实际读到的内容。
static std::string ReadUpTo(const TcpConn::Ptr& conn, std::size_t size,
                            int timeout_ms) {
    std::string data;
    std::vector<char> buffer(8192);
    while (data.size() < size) {
        const go2cpp::tunnel::IoResult result =
            conn->Read(buffer.data(), buffer.size(), timeout_ms);
        if (!result.ok()) {
            break;
        }
        data.append(buffer.data(), result.count);
    }
    return data;
}

/**
 * @brief `RelayBytes` 必须做 TCP 半关闭，不能「一个方向 EOF 就全关」。
 *
 * @details 构造（正是 HTTP 客户端 `shutdown(SHUT_WR)` 后等响应的形状）：
 *          peer_a --a==RelayBytes==b-- peer_b
 *          1. peer_a 发 "REQUEST" 后**半关闭写方向**；
 *          2. peer_b 必须收到 "REQUEST" 且随后读到 EOF（EOF 被正确传播）；
 *          3. peer_b 仍能把 "RESPONSE" 写回 peer_a —— 旧实现此时已
 *             `Shutdown()` 两端，这一步必然失败/丢字节。
 */
void TestRelayBytesHalfClose() {
    std::printf("[test] 11. RelayBytes 半关闭（一方向 EOF 不砍断反方向）\n");
    std::string error;
    TcpConn::Ptr a;
    TcpConn::Ptr peer_a;
    TcpConn::Ptr b;
    TcpConn::Ptr peer_b;
    if (!MakeConnPair(&a, &peer_a, &error) ||
        !MakeConnPair(&b, &peer_b, &error)) {
        TUNNEL_CHECK(false);
        return;
    }
    std::atomic<bool> relay_done{false};
    std::atomic<bool> relay_ok{false};
    std::thread relay([&] {
        relay_ok.store(go2cpp::tunnel::RelayBytes(*a, *b));
        relay_done.store(true);
    });

    const std::string request = "REQUEST";
    TUNNEL_CHECK(peer_a->WriteAll(request.data(), request.size(), 3000, nullptr));
    peer_a->ShutdownWrite();  // 半关闭：请求发完，等响应

    TUNNEL_CHECK_EQ(ReadUpTo(peer_b, request.size(), 3000), request);
    std::vector<char> buffer(64);
    const go2cpp::tunnel::IoResult eof =
        peer_b->Read(buffer.data(), buffer.size(), 3000);
    TUNNEL_CHECK(eof.eof);

    // 关键断言：反方向仍可写（旧实现两端已被 Shutdown，必然失败）。
    const std::string response = "RESPONSE";
    TUNNEL_CHECK(
        peer_b->WriteAll(response.data(), response.size(), 3000, nullptr));
    TUNNEL_CHECK_EQ(ReadUpTo(peer_a, response.size(), 3000), response);

    // 收尾：peer_b 半关闭 → 两个方向都 EOF → RelayBytes 干净返回。
    peer_b->ShutdownWrite();
    for (int index = 0; index < 300 && !relay_done.load(); ++index) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    TUNNEL_CHECK(relay_done.load());
    TUNNEL_CHECK(relay_ok.load());
    if (relay.joinable()) {
        relay.join();
    }
    peer_a->Shutdown();
    peer_b->Shutdown();
}

/**
 * @brief `RelayBytes` 在长时间无数据后仍必须可用（空闲不是故障）。
 *
 * @details 旧实现用单次 30 s 读超时：`PumpOne` 把 `ETIMEDOUT` 当失败，直接
 *          `Shutdown` 两端。真实后果是 Windows（唯一走本函数的平台）上
 *          「请求已发完、本地服务 30 s 后才开始响应」的请求被静默断开。
 *          这里空闲 31 s 后传一个字节，必须仍然传通。
 *
 * @note 故意等满 31 s（超过旧的 30 s 阈值），否则测不出该缺陷。
 */
void TestRelayBytesIdle() {
    std::printf("[test] 12. RelayBytes 空闲 31s 后仍可传（旧实现 30s 断开）\n");
    std::string error;
    TcpConn::Ptr a;
    TcpConn::Ptr peer_a;
    TcpConn::Ptr b;
    TcpConn::Ptr peer_b;
    if (!MakeConnPair(&a, &peer_a, &error) ||
        !MakeConnPair(&b, &peer_b, &error)) {
        TUNNEL_CHECK(false);
        return;
    }
    std::atomic<bool> relay_done{false};
    std::thread relay([&] {
        (void)go2cpp::tunnel::RelayBytes(*a, *b);
        relay_done.store(true);
    });
    const std::string first = "before-idle";
    TUNNEL_CHECK(peer_a->WriteAll(first.data(), first.size(), 3000, nullptr));
    TUNNEL_CHECK_EQ(ReadUpTo(peer_b, first.size(), 3000), first);

    std::this_thread::sleep_for(std::chrono::milliseconds(31000));

    // 旧实现在这里已经 Shutdown 两端；修后必须仍能双向传。
    const std::string second = "after-idle";
    TUNNEL_CHECK(peer_a->WriteAll(second.data(), second.size(), 3000, nullptr));
    TUNNEL_CHECK_EQ(ReadUpTo(peer_b, second.size(), 3000), second);
    TUNNEL_CHECK(!relay_done.load());  // 空闲期不许提前返回

    peer_a->Shutdown();
    peer_b->Shutdown();
    for (int index = 0; index < 300 && !relay_done.load(); ++index) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    TUNNEL_CHECK(relay_done.load());
    if (relay.joinable()) {
        relay.join();
    }
}

/**
 * @brief `TcpConn::Read(0)` 必须立即成功返回，不能报 EOF。
 *
 * @details 旧实现直接走 `recv(fd, p, 0)`，返回 0 被当成对端 FIN（`eof=true`）。
 *          调用方（任何「按剩余长度循环读」的代码）会在长度为 0 时误判收尾。
 */
void TestReadZeroBytes() {
    std::printf("[test] 13. TcpConn::Read(0) 返回成功而非 EOF\n");
    std::string error;
    TcpConn::Ptr a;
    TcpConn::Ptr b;
    if (!MakeConnPair(&a, &b, &error)) {
        TUNNEL_CHECK(false);
        return;
    }
    char dummy = 0;
    const go2cpp::tunnel::IoResult result = a->Read(&dummy, 0, 500);
    TUNNEL_CHECK(result.ok());
    TUNNEL_CHECK(!result.eof);
    TUNNEL_CHECK_EQ(result.count, std::size_t{0});
    // 对端仍可传数据，证明这次 Read 没有消费/破坏连接。
    TUNNEL_CHECK(b->WriteAll("x", 1, 3000, nullptr));
    TUNNEL_CHECK_EQ(ReadUpTo(a, 1, 3000), std::string("x"));
    a->Shutdown();
    b->Shutdown();
}

/**
 * @brief `WriteV` 的边界：零长段、全零长、0 段、超段数、nullptr。
 *
 * @details 旧实现在零长段上死等：`send(...,0,...)` 返回 0 → 不满足 `sent>0`
 *          → 落到 EAGAIN 分支轮询 POLLOUT（socket 一直可写）→ 空转到整体
 *          超时后返回 false。POSIX `writev` 遇到全零段同样返回 0，行为一致。
 */
void TestWriteVEdgeCases() {
    std::printf("[test] 14. WriteV 零长段/0 段/超段数/部分写推进\n");
    std::string error;
    TcpConn::Ptr a;
    TcpConn::Ptr b;
    if (!MakeConnPair(&a, &b, &error)) {
        TUNNEL_CHECK(false);
        return;
    }
    // 1) 前后零长段 + 中间一段真实数据：必须只写出 "abc" 且不超时。
    struct iovec mixed[3];
    mixed[0].iov_base = nullptr;
    mixed[0].iov_len = 0;
    mixed[1].iov_base = const_cast<char*>("abc");
    mixed[1].iov_len = 3;
    mixed[2].iov_base = nullptr;
    mixed[2].iov_len = 0;
    const auto begin = Now();
    TUNNEL_CHECK(a->WriteV(mixed, 3, 2000, &error));
    TUNNEL_CHECK(MsBetween(begin, Now()) < 1000.0);  // 不许空转到超时
    TUNNEL_CHECK_EQ(ReadUpTo(b, 3, 3000), std::string("abc"));

    // 2) 全部零长段：直接成功，不产生字节。
    struct iovec empty_two[2];
    empty_two[0].iov_base = nullptr;
    empty_two[0].iov_len = 0;
    empty_two[1].iov_base = nullptr;
    empty_two[1].iov_len = 0;
    TUNNEL_CHECK(a->WriteV(empty_two, 2, 1000, &error));

    // 3) 0 段：成功。
    TUNNEL_CHECK(a->WriteV(nullptr, 0, 1000, &error));

    // 4) 超过 64 段：明确失败，不静默截断。
    std::vector<struct iovec> too_many(65);
    char byte = 'z';
    for (struct iovec& entry : too_many) {
        entry.iov_base = &byte;
        entry.iov_len = 1;
    }
    TUNNEL_CHECK(!a->WriteV(too_many.data(), 65, 1000, &error));

    // 5) 非法参数：nullptr + count>0。
    TUNNEL_CHECK(!a->WriteV(nullptr, 1, 1000, &error));

    // 6) 部分写推进：1 MiB 分 8 段，对端边读边校验，内容必须严格保序。
    {
        std::vector<std::string> segments;
        std::vector<struct iovec> vectors;
        std::string expected;
        for (int index = 0; index < 8; ++index) {
            std::string segment(128U * 1024U,
                                static_cast<char>('A' + index));
            expected += segment;
            segments.push_back(std::move(segment));
        }
        for (std::string& segment : segments) {
            struct iovec entry;
            entry.iov_base = &segment[0];
            entry.iov_len = segment.size();
            vectors.push_back(entry);
        }
        std::atomic<bool> written{false};
        std::atomic<bool> write_ok{false};
        std::thread writer([&] {
            std::string write_error;
            write_ok.store(a->WriteV(vectors.data(),
                                     static_cast<int>(vectors.size()), 30000,
                                     &write_error));
            written.store(true);
        });
        const std::string received = ReadUpTo(b, expected.size(), 5000);
        writer.join();
        TUNNEL_CHECK(written.load());
        TUNNEL_CHECK(write_ok.load());
        TUNNEL_CHECK_EQ(received.size(), expected.size());
        TUNNEL_CHECK(received == expected);
        TUNNEL_CHECK_EQ(a->closed(), false);
    }
    a->Shutdown();
    b->Shutdown();
}


/// 读 HTTP 响应头（读到 `\r\n\r\n` 或超时）。
static std::string ReadHttpHead(const TcpConn::Ptr& conn, int timeout_ms) {
    std::string data;
    std::vector<char> buffer(4096);
    while (data.find("\r\n\r\n") == std::string::npos && data.size() < 65536) {
        const go2cpp::tunnel::IoResult result =
            conn->Read(buffer.data(), buffer.size(), timeout_ms);
        if (!result.ok()) {
            break;
        }
        data.append(buffer.data(), result.count);
    }
    return data;
}

/// 从 HTTP 响应头里取状态码；解析失败返回 0。
static int StatusOfHead(const std::string& head) {
    const std::size_t space = head.find(' ');
    if (space == std::string::npos) {
        return 0;
    }
    return std::atoi(head.c_str() + space + 1);
}

/**
 * @brief raw 数据通道绑定超时必须返回 504，不能挂起或回空响应。
 *
 * @details 构造：假客户端只做控制面握手（CHALLENGE → AUTH → HELLO），
 *          收到 `OPEN_RAW` 后**不**去建数据连接。服务端
 *          `raw_bind_timeout_ms=300` 到期必须给浏览器 504。
 *          这是 `ServeRawStream` 唯一的超时分支，此前没有任何用例覆盖。
 */
void TestRawBindTimeout504() {
    std::printf("[test] 15. raw 数据通道绑定超时 → 504\n");
    SetEnv("GO2CPP_TUNNEL_RAW_STREAM", "1");
    SetEnv("GO2CPP_TUNNEL_RAW_THRESHOLD", "0");

    TunnelServerConfig server_config;
    server_config.control_port = 0;
    server_config.public_port = 0;
    server_config.display_host = "127.0.0.1";
    server_config.raw_bind_timeout_ms = 300;
        server_config.token = "raw504-token";
    auto server = std::make_unique<TunnelServer>(server_config);
    go2cpp::ErrorPtr server_error;
    TUNNEL_CHECK(server->Start(&server_error));
    if (!server->control_port()) {
        return;
    }

    // ---- 假客户端：握手成功，但永不应答 OPEN_RAW ----
    std::string error;
    TcpConn::Ptr control = TcpConn::Dial("127.0.0.1", server->control_port(),
                                         3000, &error);
    TUNNEL_CHECK(control != nullptr);
    if (!control) {
        server->Stop();
        return;
    }
    go2cpp::tunnel::FrameReader reader(control, false);
    go2cpp::frame::Frame frame;
    std::string read_error;
    TUNNEL_CHECK(reader.Next(3000, &frame, &read_error));
    TUNNEL_CHECK(static_cast<FrameType>(frame.type) == FrameType::kChallenge);
    // token 必填（P0）：按真实客户端算法回 ChaCha20-Poly1305 tag。
    std::uint8_t challenge[go2cpp::tunnel::kChallengeBytes] = {};
    TUNNEL_CHECK(go2cpp::tunnel::DecodeChallenge(
        frame.payload.data(), frame.payload.size(), challenge));
    const go2cpp::tunnel::Psk raw504_psk =
        go2cpp::tunnel::DerivePsk("raw504-token");
    std::uint8_t raw504_tag[go2cpp::tunnel::kAuthTagBytes] = {};
    TUNNEL_CHECK(go2cpp::tunnel::ComputeAuthTag(raw504_psk, challenge,
                                                 raw504_tag));
    TUNNEL_CHECK(go2cpp::tunnel::WriteFrame(
        control, false, FrameType::kAuth,
        go2cpp::tunnel::EncodeAuth(raw504_tag)));
    go2cpp::tunnel::Hello hello;
    hello.version = go2cpp::tunnel::kProtocolVersion;
    hello.subdomain = "raw504";
    hello.local_port = 8080;
    std::vector<std::uint8_t> hello_payload;
    TUNNEL_CHECK(go2cpp::tunnel::EncodeHello(hello, &hello_payload, nullptr));
    TUNNEL_CHECK(go2cpp::tunnel::WriteFrame(control, false, FrameType::kHello,
                                            hello_payload));
    TUNNEL_CHECK(reader.Next(5000, &frame, &read_error));
    TUNNEL_CHECK(static_cast<FrameType>(frame.type) == FrameType::kHelloAck);
    go2cpp::tunnel::HelloAck ack;
    TUNNEL_CHECK(go2cpp::tunnel::DecodeHelloAck(frame.payload.data(),
                                                frame.payload.size(), &ack,
                                                nullptr));
    TUNNEL_CHECK(ack.status == go2cpp::tunnel::Status::kOk);

    // ---- 浏览器侧：声明 2 MiB body（>1 MiB → raw 路径），只发头 ----
    TcpConn::Ptr pub = TcpConn::Dial("127.0.0.1", server->public_port(), 3000,
                                     &error);
    TUNNEL_CHECK(pub != nullptr);
    if (pub) {
        const std::string head =
            "POST /raw504/upload HTTP/1.1\r\nHost: 127.0.0.1\r\n"
            "Content-Length: 2097152\r\n\r\n";
        TUNNEL_CHECK(pub->WriteAll(head.data(), head.size(), 3000, nullptr));
        const auto begin = Now();
        const std::string response = ReadHttpHead(pub, 5000);
        const double elapsed = MsBetween(begin, Now());
        std::printf("  raw bind 超时响应: status=%d 用时 %.0f ms\n",
                    StatusOfHead(response), elapsed);
        TUNNEL_CHECK_EQ(StatusOfHead(response), 504);
        TUNNEL_CHECK(elapsed < 3000.0);  // 不得挂到客户端默认 10 s
        pub->Shutdown();
    }
    control->Shutdown();
    server->Stop();
    SetEnv("GO2CPP_TUNNEL_RAW_STREAM", "0");
    UnsetEnv("GO2CPP_TUNNEL_RAW_THRESHOLD");
}

}  // namespace

void TestA2BulkCodec() {
    // A2-1 大数据量压测：DATA 帧编解码 100 万次（>=1e6 次迭代），内容逐字节校验。
    std::printf("[test] A2-1. DATA 帧编解码 100 万次\n");
    go2cpp::ErrorPtr error;
    constexpr std::uint32_t kIterations = 1000000;
    std::vector<std::uint8_t> body(64);
    for (std::size_t i = 0; i < body.size(); ++i) {
        body[i] = static_cast<std::uint8_t>(i * 37U + 11U);
    }
    std::vector<std::uint8_t> wire;
    const auto started = Clock::now();
    for (std::uint32_t i = 0; i < kIterations; ++i) {
        const std::uint32_t stream_id = (i % 4096U) + 1U;
        wire.clear();
        TUNNEL_CHECK(go2cpp::tunnel::EncodeData(stream_id, body.data(), body.size(),
                                                &wire, &error));
        DataFrame decoded;
        TUNNEL_CHECK(go2cpp::tunnel::DecodeData(wire.data(), wire.size(), &decoded,
                                                &error));
        TUNNEL_CHECK_EQ(decoded.stream_id, stream_id);
        TUNNEL_CHECK_EQ(decoded.length, body.size());
        TUNNEL_CHECK(std::memcmp(decoded.body, body.data(), body.size()) == 0);
    }
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                Clock::now() - started)
                                .count();
    std::printf("       100 万次编解码：%lld ms（%.1f 万次/秒）\n",
                static_cast<long long>(elapsed_ms),
                elapsed_ms > 0 ? 1000.0 * kIterations / elapsed_ms / 10000.0
                               : 0.0);
    TUNNEL_CHECK(elapsed_ms < 60000);  // 上限 60s：超时视为回归
}

void TestA2RandomCodec() {
    // A2-2 随机数据压力：随机长度/内容 10 万次，固定种子可复现。
    std::printf("[test] A2-2. 随机长度/内容编解码 10 万次\n");
    go2cpp::ErrorPtr error;
    constexpr std::uint32_t kIterations = 100000;
    std::mt19937_64 rng(0x5EED5EEDULL);  // 固定种子
    std::uniform_int_distribution<std::size_t> length_dist(
        1, go2cpp::tunnel::kMaxDataChunk);
    std::uniform_int_distribution<int> byte_dist(0, 255);
    std::vector<std::uint8_t> body;
    std::vector<std::uint8_t> wire;
    for (std::uint32_t i = 0; i < kIterations; ++i) {
        body.resize(length_dist(rng));
        for (auto& byte : body) {
            byte = static_cast<std::uint8_t>(byte_dist(rng));
        }
        const std::uint32_t stream_id = static_cast<std::uint32_t>(rng() % 65535U) + 1U;
        wire.clear();
        TUNNEL_CHECK(go2cpp::tunnel::EncodeData(stream_id, body.data(), body.size(),
                                                &wire, &error));
        DataFrame decoded;
        TUNNEL_CHECK(go2cpp::tunnel::DecodeData(wire.data(), wire.size(), &decoded,
                                                &error));
        TUNNEL_CHECK_EQ(decoded.stream_id, stream_id);
        TUNNEL_CHECK_EQ(decoded.length, body.size());
        TUNNEL_CHECK(std::memcmp(decoded.body, body.data(), body.size()) == 0);
        // 截断 1 字节：DATA 帧没有独立长度字段，body = length-4，所以截断是
        // 「更短的合法 body」，必须解码成功且 length 同步减 1（不是错误）。
        if (i % 1024U == 0 && wire.size() > 5) {
            DataFrame truncated;
            TUNNEL_CHECK(go2cpp::tunnel::DecodeData(wire.data(), wire.size() - 1,
                                                     &truncated, &error));
            TUNNEL_CHECK_EQ(truncated.length, body.size() - 1);
        }
    }
    std::printf("       10 万次随机编解码完成（种子 0x5EED5EED）\n");
}

void TestA2Mixed() {
    // A2-4 混合真实模拟：并发（含慢客户端）+ 超大 body 部分失败 + 断连恢复。
    std::printf("[test] A2-4. 混合：并发+慢客户端+部分失败+断连\n");
    std::unique_ptr<EndToEnd> stack = StartStack("mixed-token");
    TUNNEL_CHECK(stack != nullptr);
    if (!stack) {
        return;
    }
    const std::uint16_t port = stack->server->public_port();
    const std::string host = "127.0.0.1:" + std::to_string(port);
    constexpr int kWorkers = 6;

    // B1 补要素：中途断连。声明 64 KiB body 但只发 12 字节就 Shutdown，
    // 服务端不得崩溃；随后的 5 个健康请求仍须 200（断连不得污染公共路径）。
    {
        std::string dial_error;
        TcpConn::Ptr half =
            TcpConn::Dial("127.0.0.1", port, 3000, &dial_error);
        TUNNEL_CHECK(half != nullptr);
        if (half) {
            const std::string head =
                "POST /shop/echo HTTP/1.1\r\nHost: " + host +
                "\r\nContent-Length: 65536\r\n\r\npartial-body";
            TUNNEL_CHECK(
                half->WriteAll(head.data(), head.size(), 3000, nullptr));
            half->Shutdown();  // 中途断连：body 远未发完
        }
    }
    std::atomic<int> ok_count{0};
    std::atomic<int> rejected_count{0};
    std::vector<std::thread> workers;
    for (int index = 0; index < kWorkers; ++index) {
        workers.emplace_back([&, index] {
            // 慢客户端：先睡 50-150ms 再发，制造乱序到达。
            if (index % 2 == 1) {
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(50 + index * 20));
            }
            if (index == kWorkers - 1) {
                // 部分失败：请求不存在的路径（本地站点返回 404），必须非 200。
                const std::string response =
                    HttpRequest(port, host, "/shop/missing", "GET", std::string());
                if (ResponseStatus(response) != 200) {
                    rejected_count.fetch_add(1);
                }
                return;
            }
            const std::string payload = "mixed-" + std::to_string(index);
            const std::string response =
                HttpRequest(port, host, "/shop/echo", "POST", payload);
            if (ResponseStatus(response) == 200 && ResponseBody(response) == payload) {
                ok_count.fetch_add(1);
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    TUNNEL_CHECK_EQ(ok_count.load(), kWorkers - 1);
    TUNNEL_CHECK_EQ(rejected_count.load(), 1);
    // 断连恢复由用例 7（TestReconnect：停 client → 502 → 新 client 接上 → 恢复）覆盖，
    // 这里不重复造装配，避免与 StartStack 的生命周期耦合。
}


/// A connected loopback TCP pair (listener + accept thread + dial).
struct MuxTcpPair {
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
        client = TcpConn::Dial("127.0.0.1", listener->BoundPort(), 3000,
                               error);
        if (acceptor.joinable()) {
            acceptor.join();
        }
        return server != nullptr && client != nullptr;
    }

    ~MuxTcpPair() {
        if (acceptor.joinable()) {
            acceptor.join();
        }
    }
};

/// Task 1 regression: the receive thread must not stall when a send blocks.
///
/// Setup: a real TCP pair whose peer never reads; a test thread occupies
/// the server-side write direction with a 16 MiB WriteAll (write lock +
/// full socket send buffer). Then the client sends one PING (the receive
/// thread would answer PONG), waits 300 ms, and sends 500 more PINGs:
/// - before the fix the receive thread answered PONG inline and blocked on
///   the write lock / 30 s write timeout, so later bytes were never read
///   and bytes_in stayed at the first PING;
/// - after the fix PONG is only queued, the receive thread keeps reading
///   and bytes_in reaches the full count within 2 s.
void TestMuxReceiveNotBlockedBySend() {
    std::printf("[test] 16. mux receive thread survives blocked sends\n");
    std::string error;
    MuxTcpPair pair;
    TUNNEL_CHECK(pair.Open(&error));
    if (!pair.server || !pair.client) {
        return;
    }
    MuxConfig config;
    config.ping_interval_ms = 60000;  // keep the heartbeat out of this test
    config.idle_timeout_ms = 60000;
    config.read_slice_ms = 20;
    config.recv_queue_cap = 1U * 1024U * 1024U;
    MuxSession::Ptr session = MuxSession::Create(pair.server, config);
    TUNNEL_CHECK(session != nullptr);
    if (!session) {
        return;
    }
    go2cpp::ErrorPtr start_error;
    TUNNEL_CHECK(session->Start(MuxSession::OnOpen(), &start_error));

    // Occupy the write direction: 16 MiB far exceeds loopback buffers.
    std::atomic<bool> write_done{false};
    std::string blocker_bytes(16U * 1024U * 1024U, 'x');
    std::thread blocker([&pair, &blocker_bytes, &write_done] {
        std::string write_error;
        (void)pair.server->WriteAll(blocker_bytes.data(),
                                    blocker_bytes.size(), 30000,
                                    &write_error);
        write_done.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    if (write_done.load()) {
        // Precondition failed (huge kernel buffer): skip, do not fail.
        std::printf("  skip: 16 MiB fits in the socket buffer, cannot block\n");
        session->Stop();
        blocker.join();
        pair.client->Shutdown();
        return;
    }

    TUNNEL_CHECK(WriteFrame(pair.client, false, FrameType::kPing,
                            go2cpp::tunnel::EncodeNonce(1)));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const std::uint64_t first = session->bytes_in();

    constexpr int kExtraPings = 500;
    bool written = true;
    for (int index = 0; index < kExtraPings; ++index) {
        written = written &&
                  WriteFrame(pair.client, false, FrameType::kPing,
                             go2cpp::tunnel::EncodeNonce(
                                 static_cast<std::uint64_t>(index + 2)));
    }
    TUNNEL_CHECK(written);
    // Each frame = 12 B header + 8 B nonce; only a new recv can count them.
    const std::uint64_t expected =
        first + static_cast<std::uint64_t>(kExtraPings) * 20U;
    bool drained = false;
    for (int attempt = 0; attempt < 100 && !drained; ++attempt) {
        drained = session->bytes_in() >= expected;
        if (!drained) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    TUNNEL_CHECK(drained);
    session->Stop();
    blocker.join();
    pair.client->Shutdown();
}

/// Task 2 regression: stream ids are unique within one session and never
///
/// wrap around after the id space is exhausted. Three parts:
/// a. NextStreamId starting at 0xFFFFFFFE yields 0xFFFFFFFE, 0xFFFFFFFF
///    and then 0 (failure); it never wraps back to 1;
/// b. 8 threads call OpenStream concurrently (256 mux streams) and 8 more
///    call AllocateStreamId (128 RAW ids, mux/raw mixed): every id is
///    non-zero and pairwise distinct, and the peer's mux-id set matches;
/// c. two OPENs with the same stream_id create only one stream.
void TestMuxStreamIdUniqueness() {
    std::printf("[test] 17. mux stream id uniqueness (concurrent/raw/exhausted)\n");
    std::atomic<std::uint32_t> exhausted{0xFFFFFFFEU};
    TUNNEL_CHECK_EQ(go2cpp::tunnel::NextStreamId(exhausted), 0xFFFFFFFEU);
    TUNNEL_CHECK_EQ(go2cpp::tunnel::NextStreamId(exhausted), 0xFFFFFFFFU);
    TUNNEL_CHECK_EQ(go2cpp::tunnel::NextStreamId(exhausted), 0U);
    TUNNEL_CHECK_EQ(go2cpp::tunnel::NextStreamId(exhausted), 0U);
    std::atomic<std::uint32_t> fresh{1U};
    TUNNEL_CHECK_EQ(go2cpp::tunnel::NextStreamId(fresh), 1U);
    TUNNEL_CHECK_EQ(go2cpp::tunnel::NextStreamId(fresh), 2U);

    std::string error;
    MuxTcpPair pair;
    TUNNEL_CHECK(pair.Open(&error));
    if (!pair.server || !pair.client) {
        return;
    }
    MuxConfig config;
    config.ping_interval_ms = 60000;
    config.idle_timeout_ms = 60000;
    config.read_slice_ms = 20;
    config.recv_queue_cap = 1U * 1024U * 1024U;
    MuxSession::Ptr server = MuxSession::Create(pair.server, config);
    MuxSession::Ptr client = MuxSession::Create(pair.client, config);
    TUNNEL_CHECK(server != nullptr);
    TUNNEL_CHECK(client != nullptr);
    if (!server || !client) {
        return;
    }

    Hello hello;
    hello.subdomain = "unit";
    std::vector<std::uint8_t> hello_payload;
    TUNNEL_CHECK(go2cpp::tunnel::EncodeHello(hello, &hello_payload, nullptr));
    TUNNEL_CHECK(client->SendPayload(FrameType::kHello, hello_payload));
    FrameReader reader(pair.server, false);
    go2cpp::frame::Frame frame;
    TUNNEL_CHECK(reader.NextExact(3000, &frame, &error));
    TUNNEL_CHECK_EQ(static_cast<int>(frame.type),
                    static_cast<int>(FrameType::kHello));
    HelloAck ack;
    ack.status = Status::kOk;
    ack.subdomain = "unit";
    std::vector<std::uint8_t> ack_payload;
    TUNNEL_CHECK(go2cpp::tunnel::EncodeHelloAck(ack, &ack_payload, nullptr));
    TUNNEL_CHECK(
        WriteFrame(pair.server, false, FrameType::kHelloAck, ack_payload));

    std::mutex opened_mutex;
    std::vector<std::uint32_t> opened_ids;
    go2cpp::ErrorPtr server_error;
    TUNNEL_CHECK(server->Start(MuxSession::OnOpen(), &server_error));
    go2cpp::ErrorPtr client_error;
    TUNNEL_CHECK(client->Start(
        [&opened_mutex, &opened_ids](MuxStream::Ptr stream) {
            std::lock_guard<std::mutex> lock(opened_mutex);
            opened_ids.push_back(stream->id());
        },
        &client_error));
    HelloAck received_ack;
    TUNNEL_CHECK(client->WaitHelloAck(3000, &received_ack));

    constexpr int kThreads = 8;
    constexpr int kMuxPerThread = 32;
    constexpr int kRawPerThread = 16;
    constexpr std::size_t kMuxTotal =
        static_cast<std::size_t>(kThreads * kMuxPerThread);
    std::vector<std::vector<std::uint32_t>> produced(kThreads);
    std::vector<std::uint32_t> raw_ids(
        static_cast<std::size_t>(kThreads * kRawPerThread), 0U);
    std::vector<std::thread> workers;
    for (int thread = 0; thread < kThreads; ++thread) {
        workers.emplace_back([&, thread] {
            produced[thread].reserve(kMuxPerThread);
            for (int index = 0; index < kMuxPerThread; ++index) {
                MuxStream::Ptr stream =
                    server->OpenStream("127.0.0.1", 1000);
                produced[thread].push_back(stream != nullptr ? stream->id()
                                                             : 0U);
            }
        });
        workers.emplace_back([&, thread] {
            for (int index = 0; index < kRawPerThread; ++index) {
                raw_ids[static_cast<std::size_t>(thread * kRawPerThread +
                                                 index)] =
                    server->AllocateStreamId();
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }

    std::set<std::uint32_t> mux_ids;
    std::set<std::uint32_t> all_ids;
    for (const std::vector<std::uint32_t>& ids : produced) {
        for (std::uint32_t id : ids) {
            TUNNEL_CHECK(id != 0U);
            mux_ids.insert(id);
            all_ids.insert(id);
        }
    }
    for (std::uint32_t id : raw_ids) {
        TUNNEL_CHECK(id != 0U);
        all_ids.insert(id);
    }
    TUNNEL_CHECK_EQ(mux_ids.size(), kMuxTotal);
    TUNNEL_CHECK_EQ(all_ids.size(),
                    kMuxTotal + static_cast<std::size_t>(kThreads *
                                                         kRawPerThread));

    std::set<std::uint32_t> received;
    for (int attempt = 0; attempt < 300; ++attempt) {
        {
            std::lock_guard<std::mutex> lock(opened_mutex);
            received = std::set<std::uint32_t>(opened_ids.begin(),
                                               opened_ids.end());
        }
        if (received.size() >= kMuxTotal) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    TUNNEL_CHECK(received == mux_ids);

    // Duplicate OPEN: the second OPEN with the same id must be ignored.
    Open duplicate;
    duplicate.stream_id = 0x000F0000U;  // far above the ids used above
    duplicate.peer_ip = "127.0.0.1";
    duplicate.peer_port = 1;
    std::vector<std::uint8_t> duplicate_payload;
    TUNNEL_CHECK(
        go2cpp::tunnel::EncodeOpen(duplicate, &duplicate_payload, nullptr));
    // Write on the server-side socket so it reaches the client's reader.
    TUNNEL_CHECK(
        WriteFrame(pair.server, false, FrameType::kOpen, duplicate_payload));
    TUNNEL_CHECK(
        WriteFrame(pair.server, false, FrameType::kOpen, duplicate_payload));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    std::size_t duplicate_count = 0;
    {
        std::lock_guard<std::mutex> lock(opened_mutex);
        for (std::uint32_t id : opened_ids) {
            if (id == duplicate.stream_id) {
                ++duplicate_count;
            }
        }
    }
    TUNNEL_CHECK_EQ(duplicate_count, static_cast<std::size_t>(1));

    server->Stop();
    client->Stop();
}

/// Task 3: Host routing semantics in --domain mode.
///
/// - in-domain subdomain without a tunnel -> 502 (existing P2-06 rule);
/// - foreign Host (IP:port, external domain, domain apex, nested host)
///   -> 404 instead of the 200 index page;
/// - the ops endpoint follows the same Host ownership rule: a foreign Host is
///   403 even from loopback (reverse proxy), while display_host / domain /
///   in-domain subdomain still return 200;
/// - a registered subdomain and the path-prefix route (explicit URL) still work.
void TestHostModeRouting() {
    std::printf(
        "[test] 18. host routing (in-domain 502 / foreign host 404 / ops 403)\n");
    std::unique_ptr<EndToEnd> stack =
        StartStack("host-token", 0, "example.com");
    TUNNEL_CHECK(stack != nullptr);
    if (!stack) {
        return;
    }
    const std::uint16_t public_port = stack->server->public_port();

    // 1) In-domain subdomain without a tunnel -> 502 (not the index page).
    {
        const std::string response =
            HttpRequest(public_port, "missing.example.com", "/");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 502);
        TUNNEL_CHECK(ResponseBody(response).find("not registered") !=
                     std::string::npos);
    }
    // 2) Foreign Host -> 404 (this task's fix, four forms).
    {
        const std::string direct =
            "127.0.0.1:" + std::to_string(public_port);
        const std::string response =
            HttpRequest(public_port, direct, "/");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 404);
        TUNNEL_CHECK(ResponseBody(response).find("unknown host") !=
                     std::string::npos);
    }
    {
        const std::string response =
            HttpRequest(public_port, "other.example.org", "/");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 404);
        TUNNEL_CHECK(ResponseBody(response).find("unknown host") !=
                     std::string::npos);
    }
    {
        // Domain apex: example.com itself is not a published subdomain.
        const std::string response =
            HttpRequest(public_port, "example.com", "/");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 404);
    }
    {
        // Nested host: not the <sub>.<domain> form this server publishes.
        const std::string response =
            HttpRequest(public_port, "a.b.example.com", "/");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 404);
        TUNNEL_CHECK(ResponseBody(response).find("no tunnel for host") !=
                     std::string::npos);
    }
    // 3) A registered subdomain still routes normally.
    {
        const std::string response =
            HttpRequest(public_port, "shop.example.com", "/");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 200);
        TUNNEL_CHECK(ResponseBody(response).find("<h1>shop</h1>") !=
                     std::string::npos);
    }
    // 4) Ops endpoints are Host-constrained in --domain mode: the TCP source
    //    is loopback in every case (exactly like an nginx/caddy reverse proxy),
    //    so the Host header is what separates local ops from a foreign probe.
    {
        const std::string status = HttpRequest(
            public_port, "other.example.org", "/__tunnel__/status");
        TUNNEL_CHECK_EQ(ResponseStatus(status), 403);
        TUNNEL_CHECK(ResponseBody(status).find("restricted to domain") !=
                     std::string::npos);
    }
    {
        // Reverse-proxy simulation: loopback peer + wrong Host -> 403. Before
        // the fix this returned 200 and leaked the online tunnel list.
        TUNNEL_CHECK_EQ(ResponseStatus(HttpRequest(
                            public_port, "evil.example.net",
                            "/__tunnel__/metrics")),
                        403);
        TUNNEL_CHECK_EQ(ResponseStatus(HttpRequest(
                            public_port, "127.0.0.2:" +
                                             std::to_string(public_port),
                            "/__tunnel__/status")),
                        403);
    }
    {
        // Matching hosts stay 200: display_host (port tolerated), the domain
        // apex, and an in-domain subdomain.
        const std::string display_host =
            "127.0.0.1:" + std::to_string(public_port);
        const std::string by_display =
            HttpRequest(public_port, display_host, "/__tunnel__/status");
        TUNNEL_CHECK_EQ(ResponseStatus(by_display), 200);
        TUNNEL_CHECK(ResponseBody(by_display).find("\"subdomain\":\"shop\"") !=
                     std::string::npos);
        TUNNEL_CHECK_EQ(ResponseStatus(HttpRequest(
                            public_port, "example.com", "/__tunnel__/metrics")),
                        200);
        TUNNEL_CHECK_EQ(ResponseStatus(HttpRequest(
                            public_port, "shop.example.com",
                            "/__tunnel__/status")),
                        200);
    }
    {
        // Path-prefix route (explicit URL) still ignores the Host header.
        const std::string response =
            HttpRequest(public_port, "other.example.org", "/shop/");
        TUNNEL_CHECK_EQ(ResponseStatus(response), 200);
    }
}

/**
 * @brief §8.4 #11：raw 数据通道绑定等待必须被 Stop() 打断。
 *
 * @details 修复前 `ServeRawStream` 只等 `raw_bind_timeout_ms`（默认 10 s），
 *          `Stop()` 要逐流叠加这个等待；本用例把超时设成 10 s 后调用
 *          `Stop()`，断言 2 s 内返回（取消上下文必须立刻唤醒等待者）。
 */
void TestRawBindInterruptedByStop() {
    std::printf("[test] 16. raw bind 等待受 Stop 打断\n");
    SetEnv("GO2CPP_TUNNEL_RAW_STREAM", "1");
    SetEnv("GO2CPP_TUNNEL_RAW_THRESHOLD", "0");

    TunnelServerConfig server_config;
    server_config.control_port = 0;
    server_config.public_port = 0;
    server_config.display_host = "127.0.0.1";
    server_config.raw_bind_timeout_ms = 10000;
    server_config.token = "rawstop-token";
    auto server = std::make_unique<TunnelServer>(server_config);
    go2cpp::ErrorPtr server_error;
    TUNNEL_CHECK(server->Start(&server_error));
    if (!server->control_port()) {
        return;
    }

    // 假客户端：握手成功但永不应答 OPEN_RAW（让 ServeRawStream 卡在等待）。
    std::string error;
    TcpConn::Ptr control = TcpConn::Dial("127.0.0.1", server->control_port(),
                                         3000, &error);
    TUNNEL_CHECK(control != nullptr);
    if (!control) {
        server->Stop();
        return;
    }
    go2cpp::tunnel::FrameReader reader(control, false);
    go2cpp::frame::Frame frame;
    std::string read_error;
    TUNNEL_CHECK(reader.Next(3000, &frame, &read_error));
    TUNNEL_CHECK(static_cast<FrameType>(frame.type) == FrameType::kChallenge);
    // token 必填（P0）：按真实客户端算法回 ChaCha20-Poly1305 tag。
    std::uint8_t challenge[go2cpp::tunnel::kChallengeBytes] = {};
    TUNNEL_CHECK(go2cpp::tunnel::DecodeChallenge(
        frame.payload.data(), frame.payload.size(), challenge));
    const go2cpp::tunnel::Psk rawstop_psk =
        go2cpp::tunnel::DerivePsk("rawstop-token");
    std::uint8_t rawstop_tag[go2cpp::tunnel::kAuthTagBytes] = {};
    TUNNEL_CHECK(go2cpp::tunnel::ComputeAuthTag(rawstop_psk, challenge,
                                                 rawstop_tag));
    TUNNEL_CHECK(go2cpp::tunnel::WriteFrame(
        control, false, FrameType::kAuth,
        go2cpp::tunnel::EncodeAuth(rawstop_tag)));
    go2cpp::tunnel::Hello hello;
    hello.version = go2cpp::tunnel::kProtocolVersion;
    hello.subdomain = "rawstop";
    hello.local_port = 8080;
    std::vector<std::uint8_t> hello_payload;
    TUNNEL_CHECK(go2cpp::tunnel::EncodeHello(hello, &hello_payload, nullptr));
    TUNNEL_CHECK(go2cpp::tunnel::WriteFrame(control, false, FrameType::kHello,
                                            hello_payload));
    TUNNEL_CHECK(reader.Next(5000, &frame, &read_error));
    TUNNEL_CHECK(static_cast<FrameType>(frame.type) == FrameType::kHelloAck);

    TcpConn::Ptr pub = TcpConn::Dial("127.0.0.1", server->public_port(), 3000,
                                     &error);
    TUNNEL_CHECK(pub != nullptr);
    if (!pub) {
        control->Shutdown();
        server->Stop();
        return;
    }
    const std::string head =
        "POST /rawstop/upload HTTP/1.1\r\nHost: 127.0.0.1\r\n"
        "Content-Length: 2097152\r\n\r\n";
    TUNNEL_CHECK(pub->WriteAll(head.data(), head.size(), 3000, nullptr));
    // 等 ServeRawStream 真正进入 wait_for；200 ms 远大于线程调度延迟。
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const auto begin = Now();
    server->Stop();
    const double elapsed = MsBetween(begin, Now());
    std::printf("  Stop() 用时 %.0f ms（修复前约 10000 ms）\n", elapsed);
    TUNNEL_CHECK(elapsed < 2000.0);
    pub->Shutdown();
    control->Shutdown();
    SetEnv("GO2CPP_TUNNEL_RAW_STREAM", "0");
    UnsetEnv("GO2CPP_TUNNEL_RAW_THRESHOLD");
}

#include "tunnel_features.inc"

int main() {
    std::printf("=== go2cpp tunnel test ===\n");
    if (std::getenv("TUNNEL_TEST_ONLY_HALF") != nullptr) {
        TestEndToEndHalfClose();
        std::printf("\n[summary] checks=%d failures=%d\n", g_checks,
                    g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    if (std::getenv("TUNNEL_TEST_ONLY_FEATURES") != nullptr) {
        RunTunnelFeatureTests();
        std::printf("\n[summary] checks=%d failures=%d\n", g_checks,
                    g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    if (std::getenv("GO2CPP_TUNNEL_ONLY_STOP_TIMEOUT") != nullptr) {
        TestStopTimeoutObjectLifetime();
        std::printf("\n[summary] checks=%d failures=%d\n", g_checks,
                    g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    if (std::getenv("TUNNEL_TEST_ONLY_A2_MIXED") != nullptr) {
        TestA2Mixed();
        std::printf("\n[summary] checks=%d failures=%d\n", g_checks,
                    g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    TestProtocol();
    TestSubdomain();
    TestTcp();
    TestEndToEnd();
    TestEndToEndHalfClose();
    TestHostModeRouting();
    TestAuth();
    TestAuthFatal();
    TestControlHelloOmitsPlaintextToken();
    TestSubdomainTakeoverRejected();
    TestDataConnections();
    TestReconnect();
    TestConcurrency();
    TestPerformance();
    TestRawAckNoPreread();
    TestRawStreamLimit();
    TestRawIdleTimeoutClosesConnection();
    TestRelayBytesHalfClose();
    TestRelayBytesIdle();
    TestReadZeroBytes();
    TestWriteVEdgeCases();
    TestRawBindTimeout504();
    TestRawBindInterruptedByStop();
    TestA2BulkCodec();
    TestA2RandomCodec();
    TestA2Mixed();
    TestMuxReceiveNotBlockedBySend();
    TestMuxStreamIdUniqueness();
    RunTunnelFeatureTests();
    // P0-1：Stop 超时后延长对象生命周期（耗时 ~18 s，放最后）。
    TestStopTimeoutObjectLifetime();

    std::printf("\n[summary] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
