/**
 * @file test_api_coverage_t3.cpp
 * @brief T3 network public API 补测（独立 main，不并入 go2cpp_tests 聚合）。
 *
 * 覆盖此前 tests/network 未直接调用的 API：
 * - Address: IPv4Address::set_port / broadcast_address / network_address / subnet_mask
 * - ByteArray: 定长/变长/长度前缀字符串/字节序/iovec
 * - http::Request::path_view / query / add_cookie；Response::set_cookie / redirect
 * - http2::DynamicTable::SetMaxSize / Get / FindRelative
 * - http2::Encoder::SetTableSize / FindDynamicIndex / Table
 * - http2::Decoder::SetMaxTableSize / DecodeBlock
 */
#include "go2cpp/network/address.hpp"
#include "go2cpp/network/byte_array.hpp"
#include "go2cpp/network/http.hpp"
#include "go2cpp/network/http2/hpack.hpp"
#include "go2cpp/network/sse.hpp"

#include "go2cpp/context.hpp"

#include "go2cpp/logging/log.hpp"
#include "go2cpp/network/socket.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <sys/uio.h>
#include <sys/socket.h>
#endif

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "[api-t3] FAILED: %s\n", what);
        ++g_failures;
    }
}

void TestAddress() {
    auto ip = go2cpp::net::IPv4Address::Create("192.168.1.10", 8080);
    Check(ip != nullptr, "IPv4Address::Create");
    if (!ip) return;
    Check(ip->port() == 8080, "IPv4Address::port");
    ip->set_port(9090);
    Check(ip->port() == 9090, "IPv4Address::set_port");

    const auto broadcast = ip->broadcast_address(24);
    Check(broadcast != nullptr, "IPv4Address::broadcast_address");
    if (broadcast) {
        Check(broadcast->to_string().find("192.168.1.255") != std::string::npos,
              "broadcast_address value");
    }
    const auto network = ip->network_address(24);
    Check(network != nullptr, "IPv4Address::network_address");
    if (network) {
        Check(network->to_string().find("192.168.1.0") != std::string::npos,
              "network_address value");
    }
    const auto mask = ip->subnet_mask(24);
    Check(mask != nullptr, "IPv4Address::subnet_mask");
    if (mask) {
        Check(mask->to_string().find("255.255.255.0") != std::string::npos,
              "subnet_mask value");
    }
    Check(ip->broadcast_address(33) == nullptr, "prefix_len > 32 returns null");
}

void TestByteArray() {
    go2cpp::net::ByteArray buffer;
    Check(buffer.size() == 0, "ByteArray initial size");
    buffer.write_fuint8(0xAB);
    buffer.write_fint8(-7);
    buffer.write_fuint16(0x1234);
    buffer.write_fint16(-1234);
    buffer.write_fuint32(0xDEADBEEF);
    buffer.write_fint32(-123456);
    buffer.write_fuint64(0x0102030405060708ULL);
    buffer.write_fint64(-987654321LL);
    buffer.write_float(1.5F);
    buffer.write_double(-2.25);
    buffer.write_string_f16("f16");
    buffer.write_string_f32("f32");
    buffer.write_string_vint("vint");
    buffer.write_string_without_length("raw");
    buffer.write_varuint32(300U);
    buffer.write_varuint64(70000ULL);
    buffer.write_varint32(-5);
    buffer.write_varint64(-9000000000LL);

    buffer.set_position(0);
    Check(buffer.read_fuint8() == 0xAB, "read_fuint8");
    Check(buffer.read_fint8() == -7, "read_fint8");
    Check(buffer.read_fuint16() == 0x1234, "read_fuint16");
    Check(buffer.read_fint16() == -1234, "read_fint16");
    Check(buffer.read_fuint32() == 0xDEADBEEFU, "read_fuint32");
    Check(buffer.read_fint32() == -123456, "read_fint32");
    Check(buffer.read_fuint64() == 0x0102030405060708ULL, "read_fuint64");
    Check(buffer.read_fint64() == -987654321LL, "read_fint64");
    Check(buffer.read_float() == 1.5F, "read_float");
    Check(buffer.read_double() == -2.25, "read_double");
    Check(buffer.read_string_f16() == "f16", "read_string_f16");
    Check(buffer.read_string_f32() == "f32", "read_string_f32");
    Check(buffer.read_string_vint() == "vint", "read_string_vint");
    Check(buffer.read_string_without_length(3) == "raw", "read_string_without_length");
    Check(buffer.read_varuint32() == 300U, "read_varuint32");
    Check(buffer.read_varuint64() == 70000ULL, "read_varuint64");
    Check(buffer.read_varint32() == -5, "read_varint32");
    Check(buffer.read_varint64() == -9000000000LL, "read_varint64");
    Check(buffer.readable_size() == 0, "readable_size after full read");
    Check(buffer.order() == go2cpp::net::ByteOrder::Little, "default byte order");

    buffer.clear();
    buffer.set_little_endian(false);
    Check(!buffer.little_endian(), "set_little_endian(false)");
    buffer.write_fuint16(0x0102);
    buffer.set_position(0);
    Check(buffer.read_fuint16() == 0x0102, "big endian round trip");

    buffer.clear();
    buffer.write_string_f16("hex");
    Check(!buffer.to_hex_string().empty(), "to_hex_string");

#if defined(__linux__)
    buffer.clear();
    buffer.write("abcd", 4);
    buffer.set_position(0);
    std::vector<iovec> read_buffers(4);
    Check(buffer.get_read_buffers(read_buffers, 4) >= 1, "get_read_buffers");
    std::vector<iovec> write_buffers(4);
    Check(buffer.get_write_buffers(write_buffers, 16, 4) >= 1, "get_write_buffers");
#endif
}

void TestHttpConvenience() {
    go2cpp::http::Request request;
    request.target = "/a/b?x=1";
    Check(request.path_view() == "/a/b", "Request::path_view");
    Check(request.query() == "x=1", "Request::query");
    request.add_cookie("a", "1");
    request.add_cookie("b", "2");
    Check(request.header.get("Cookie") == "a=1; b=2", "Request::add_cookie");

    go2cpp::http::Response response;
    response.set_cookie("sid", "abc", "Path=/");
    Check(response.header.get("Set-Cookie") == "sid=abc; Path=/", "Response::set_cookie");
    response.redirect("/next");
    Check(response.status == go2cpp::http::Status::Found, "Response::redirect status");
    Check(response.header.get("Location") == "/next", "Response::redirect location");
    Check(response.to_string().find("Location: /next") != std::string::npos,
          "Response::to_string carries Location");
}

void TestHpack() {
    using namespace go2cpp::net::http2;
    DynamicTable table(128);
    Check(table.Add("x-a", "1"), "DynamicTable::Add");
    Check(table.Add("x-b", "2"), "DynamicTable::Add second");
    Check(table.FindRelative("x-b", "2") == 1, "DynamicTable::FindRelative newest");
    Check(table.FindRelative("x-miss", "0") == 0, "DynamicTable::FindRelative miss");
    Check(table.Get(1) != nullptr && table.Get(1)->name == "x-b", "DynamicTable::Get");
    Check(table.Get(0) == nullptr, "DynamicTable::Get(0) null");
    table.SetMaxSize(0);
    Check(table.Count() == 0 && table.Size() == 0, "DynamicTable::SetMaxSize evicts");

    Encoder encoder(4096);
    std::vector<HeaderField> fields{{":method", "GET"}, {":path", "/"}};
    std::vector<std::uint8_t> encoded;
    Check(encoder.EncodeBlock(fields, &encoded) == HpackStatus::kOk, "Encoder::EncodeBlock");
    Check(!encoded.empty(), "Encoder output non-empty");
    encoder.SetTableSize(1024);
    Check(encoder.Table().MaxSize() <= 1024, "Encoder::SetTableSize shrinks");
    (void)encoder.FindDynamicIndex(":method", "GET");

    Decoder decoder;
    decoder.SetMaxTableSize(2048);
    Check(decoder.Table().MaxSize() == 2048, "Decoder::SetMaxTableSize");
    const std::vector<std::uint8_t> block{0x82};
    std::vector<HeaderField> decoded;
    Check(decoder.DecodeBlock(block.data(), block.size(), &decoded) == HpackStatus::kOk,
          "Decoder::DecodeBlock static index");
    Check(decoded.size() == 1 && decoded[0].name == ":method" && decoded[0].value == "GET",
          "DecodeBlock value");
}

// ---------------------------------------------------------------------------
// 真实 TCP 上的 HTTP keep-alive / max_requests 行为测试（P2 D5/D8）。
// ---------------------------------------------------------------------------

/// 单连接串行处理请求的测试服务端：accept 循环 + `serve_connection()`。
class TestHttpServer {
public:
    explicit TestHttpServer(std::size_t max_requests) : m_max_requests(max_requests) {
        m_listener = go2cpp::net::Socket::CreateTCP(AF_INET);
        if (!m_listener) return;
        const auto address = go2cpp::net::IPv4Address::Create("127.0.0.1", 0);
        if (!address || !m_listener->bind(*address) || !m_listener->listen(16)) return;
        const auto local = std::dynamic_pointer_cast<go2cpp::net::IPv4Address>(
            m_listener->local_address());
        m_port = local ? local->port() : 0;
        if (m_port == 0) return;
        m_server = std::make_shared<go2cpp::http::Server>(m_listener);
        m_server->route(go2cpp::http::Method::Get, "/ping",
                        [](const go2cpp::http::Request&) {
                            go2cpp::http::Response response;
                            response.body = "pong";
                            return response;
                        });
        m_server->set_fallback([](const go2cpp::http::Request&) {
            go2cpp::http::Response response;
            response.status = go2cpp::http::Status::NotFound;
            return response;
        });
        m_thread = std::thread([this] { AcceptLoop(); });
    }

    ~TestHttpServer() {
        m_stop.store(true, std::memory_order_release);
        if (m_listener) (void)m_listener->close();
        if (m_thread.joinable()) m_thread.join();
    }

    TestHttpServer(const TestHttpServer&) = delete;
    TestHttpServer& operator=(const TestHttpServer&) = delete;

    bool ok() const noexcept { return m_port != 0; }
    std::uint16_t port() const noexcept { return m_port; }
    int accepted() const noexcept { return m_accepted.load(std::memory_order_acquire); }

private:
    void AcceptLoop() {
        while (!m_stop.load(std::memory_order_acquire)) {
            auto connection = m_listener->accept(std::chrono::milliseconds(50));
            if (!connection) continue;
            m_accepted.fetch_add(1, std::memory_order_acq_rel);
            m_server->serve_connection(connection, m_max_requests);
            (void)connection->close();
        }
    }

    go2cpp::net::Socket::Ptr m_listener;
    std::shared_ptr<go2cpp::http::Server> m_server;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    std::atomic<int> m_accepted{0};
    std::size_t m_max_requests{100};
    std::uint16_t m_port{0};
};

/// 读取一条按 Content-Length 定界的完整 HTTP 响应（测试用最小读取器）。
std::string ReadHttpResponse(const go2cpp::net::Socket::Ptr& socket) {
    std::string data;
    std::array<char, 4096> buffer{};
    for (;;) {
        const auto got = socket->recv(buffer.data(), buffer.size(), 0,
                                      std::chrono::milliseconds(2000));
        if (got.transferred <= 0) return data;
        data.append(buffer.data(), static_cast<std::size_t>(got.transferred));
        const auto header_end = data.find("\r\n\r\n");
        if (header_end == std::string::npos) continue;
        std::size_t content_length = 0;
        const auto position = data.find("Content-Length: ");
        if (position != std::string::npos && position < header_end)
            content_length = static_cast<std::size_t>(std::stoul(data.substr(position + 16)));
        if (data.size() >= header_end + 4 + content_length) return data;
    }
}

/// D5：同一 Client 开启 keep-alive 后，连续两次请求只建一条 TCP 连接；
/// 默认（关闭）仍保持「每请求一条连接 + Connection: close」的旧语义。
void TestHttpKeepAliveReuse() {
    TestHttpServer server(1000);
    Check(server.ok(), "keep-alive: test server started");
    if (!server.ok()) return;
    const std::string url =
        "http://127.0.0.1:" + std::to_string(server.port()) + "/ping";

    // keep-alive 客户端放在独立作用域：析构会关闭空闲连接，让单线程 accept
    // 循环从 serve_connection 返回，后续「默认客户端」才能被 accept。
    {
        go2cpp::http::Client client(std::chrono::seconds(3));
        Check(!client.keep_alive(), "keep-alive: default disabled");
        client.set_keep_alive(true);
        Check(client.keep_alive(), "keep-alive: enabled by setter");
        const auto first = client.get(url);
        Check(first.ok() && first.response, "keep-alive: first request ok");
        Check(first.response && first.response->body == "pong",
              "keep-alive: first body");
        Check(first.response && !first.response->close,
              "keep-alive: first response not close");
        const auto second = client.get(url);
        Check(second.ok() && second.response && second.response->body == "pong",
              "keep-alive: second request reuses connection");
        Check(server.accepted() == 1,
              "keep-alive: two requests use one TCP connection");
    }

    go2cpp::http::Client plain(std::chrono::seconds(3));
    Check(plain.get(url).ok(), "default: third request ok");
    Check(plain.get(url).ok(), "default: fourth request ok");
    Check(server.accepted() == 3,
          "default: each request opens its own TCP connection");
}

/// D8：`max_requests` 到达上限时，末轮响应必须显式 `Connection: close`、
/// 记录关闭原因，并在响应后真正关闭连接（不是静默 FIN）。
void TestMaxRequestsClose() {
    auto sink = std::make_shared<go2cpp::log::MemorySink>();
    auto worker = std::make_shared<go2cpp::log::LogItemWorker>(
        std::make_shared<go2cpp::log::MinimumLevelFilter>(
            go2cpp::log::Level::Trace),
        std::make_shared<go2cpp::log::PatternFormatter>(), sink);
    go2cpp::log::LoggerManager::Instance().Get("net.http")
        ->AddWorker(worker);

    TestHttpServer server(1);
    Check(server.ok(), "max_requests: test server started");
    if (!server.ok()) return;
    auto socket = go2cpp::net::DialTCP("127.0.0.1", server.port(),
                                       std::chrono::seconds(2));
    Check(static_cast<bool>(socket), "max_requests: dial");
    if (!socket) return;
    const std::string wire = "GET /ping HTTP/1.1\r\nHost: test\r\n\r\n";
    const auto sent = socket->SendAll(wire.data(), wire.size(), 0,
                                      std::chrono::seconds(2));
    Check(sent.ok(), "max_requests: request sent");
    const std::string raw = ReadHttpResponse(socket);
    Check(raw.find("HTTP/1.1 200") != std::string::npos,
          "max_requests: status line");
    Check(raw.find("Connection: close") != std::string::npos,
          "max_requests: explicit Connection: close header");
    Check(raw.find("pong") != std::string::npos, "max_requests: body");

    bool saw_reason = false;
    for (const auto& line : sink->Snapshot()) {
        if (line.find("max_requests reached") != std::string::npos) saw_reason = true;
    }
    Check(saw_reason, "max_requests: close reason logged");

    std::array<char, 8> extra{};
    const auto after = socket->recv(extra.data(), extra.size(), 0,
                                    std::chrono::milliseconds(2000));
    Check(after.transferred == 0,
          "max_requests: server closes the connection after the last response");
}

// ---------------------------------------------------------------------------
// 大任务 4 收尾：§8 残留缺陷的回归测试（D3 / D8 / D10）。
// ---------------------------------------------------------------------------

/// D8：SSE `Stream` 析构必须 best-effort 发送 chunked 终止块；未显式
/// close() 时客户端不能把「正常结束」误判为断流。
void TestSseDestructorCloses() {
#if defined(_WIN32)
    // Windows 无 socketpair/AF_UNIX；该用例在 Linux 覆盖（大任务 4 阶段 2 修复）。
    return;
#else

    int pair[2]{};
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) {
        Check(false, "sse-dtor: socketpair");
        return;
    }
    auto server = go2cpp::net::Socket::FromFd(pair[0], AF_UNIX, SOCK_STREAM);
    auto peer = go2cpp::net::Socket::FromFd(pair[1], AF_UNIX, SOCK_STREAM);
    {
        go2cpp::sse::StreamOptions options;
        options.write_timeout = std::chrono::seconds(2);
        go2cpp::sse::Stream stream(server, go2cpp::Context::Background(), options);
        Check(stream.start().ok(), "sse-dtor: start");
        std::string headers;
        std::array<char, 512> buffer{};
        while (headers.find("\r\n\r\n") == std::string::npos) {
            const auto got = peer->recv(buffer.data(), buffer.size(), 0,
                                        std::chrono::milliseconds(500));
            if (got.transferred <= 0) break;
            headers.append(buffer.data(), static_cast<std::size_t>(got.transferred));
        }
        go2cpp::sse::Event event;
        event.data = "bye";
        Check(stream.send(event).ok(), "sse-dtor: send");
        // 故意不调用 close()：由析构兜底发终止块。
    }
    std::string tail;
    std::array<char, 512> buffer{};
    for (int i = 0; i < 4 && tail.find("0\r\n\r\n") == std::string::npos; ++i) {
        const auto got = peer->recv(buffer.data(), buffer.size(), 0,
                                    std::chrono::milliseconds(300));
        if (got.transferred <= 0) break;
        tail.append(buffer.data(), static_cast<std::size_t>(got.transferred));
    }
    Check(tail.find("data: bye") != std::string::npos, "sse-dtor: event body");
    Check(tail.find("0\r\n\r\n") != std::string::npos,
          "sse-dtor: chunked terminator written by destructor");
    if (server) server->close();
    if (peer) peer->close();
#endif
}

/// D10：RFC 7541 §4.2 动态表大小更新必须先最小值、后最终值；先大后小必须
/// 被拒绝，否则本端已按中间值逐出、两端索引错位。
void TestHpackTableSizeUpdateOrder() {
    using namespace go2cpp::net::http2;
    {
        Decoder decoder(4096);
        // 0 -> 4096（先小后大）合法；31/97 是 HPACK 5 位前缀整数编码。
        const std::vector<std::uint8_t> ok_block{0x20, 0x3F, 0xE1, 0x1F};
        std::vector<HeaderField> fields;
        std::string error;
        Check(decoder.DecodeBlock(ok_block.data(), ok_block.size(), &fields, &error) ==
                  HpackStatus::kOk,
              "hpack-order: min then final accepted");
        Check(decoder.Table().MaxSize() == 4096,
              "hpack-order: final table size applied");
    }
    {
        Decoder decoder(4096);
        // 4096 -> 0（先大后小）必须拒绝。
        const std::vector<std::uint8_t> bad_block{0x3F, 0xE1, 0x1F, 0x20};
        std::vector<HeaderField> fields;
        std::string error;
        Check(decoder.DecodeBlock(bad_block.data(), bad_block.size(), &fields, &error) ==
                  HpackStatus::kInvalidTableSize,
              "hpack-order: descending update rejected");
        Check(!error.empty(), "hpack-order: rejection carries reason");
    }
}

/// D3：解析错误必须回 400 + Connection: close，而不是静默 EOF；否则客户端
/// 与扫描器都无法区分「请求非法」与「服务端异常」。
void TestMalformedRequestGets400() {
    TestHttpServer server(100);
    Check(server.ok(), "bad-request: test server started");
    if (!server.ok()) return;
    auto socket = go2cpp::net::DialTCP("127.0.0.1", server.port(),
                                       std::chrono::seconds(2));
    Check(static_cast<bool>(socket), "bad-request: dial");
    if (!socket) return;
    const std::string wire =
        "GET /ping HTTP/1.1\r\nHost: test\r\nBad Header Without Colon\r\n\r\n";
    const auto sent = socket->SendAll(wire.data(), wire.size(), 0,
                                      std::chrono::seconds(2));
    Check(sent.ok(), "bad-request: sent");
    const std::string raw = ReadHttpResponse(socket);
    Check(raw.find("HTTP/1.1 400") != std::string::npos,
          "bad-request: 400 status line");
    Check(raw.find("Connection: close") != std::string::npos,
          "bad-request: explicit Connection: close header");
}

}  // namespace

int main() {
    TestAddress();
    TestByteArray();
    TestHttpConvenience();
    TestHpack();
    TestHttpKeepAliveReuse();
    TestMaxRequestsClose();
    TestSseDestructorCloses();
    TestHpackTableSizeUpdateOrder();
    TestMalformedRequestGets400();
    if (g_failures != 0) {
        std::fprintf(stderr, "[api-t3] %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("[api-t3] all checks passed\n");
    return 0;
}
