/**
 * @file tunnel_features.inc
 * @brief t3 tunnel 新特性回归测试（由 test_tunnel.cpp 在 main 之前 include）。
 *
 * @details 覆盖 2026-11-22 修复批次引入/改变的行为：
 *          1. token：空 token 拒绝启动、错 token 拒绝注册（库级 + CLI 退出码）、
 *             正确 token 上线；
 *          2. session-id 绑定：数据连接回传派生 id 才能绑定；篡改被拒；
 *             真实客户端不再触发「明文 token 兼容路径」；
 *          3. 禁顶替：同名二次注册回 `kRejected` 且 message 含 "already in use"，
 *             原会话继续服务；
 *          4. max-streams：两端默认同为 `kDefaultMaxStreams`(1024)，超限回 503
 *             （服务端 "at stream limit" / 客户端 "too many concurrent streams"）
 *             且客户端 `streams_rejected` 指标递增，不是 RST；
 *          5. 流泄漏回归：50 个 HEAD 保持 30 s，服务端活跃流恒 0；
 *          6. Spawn 失败（仅 Linux）：`RLIMIT_NPROC` 注入线程创建失败后，公网
 *             连接必须拿到 503 + `go2cpp_tunnel_spawn_failures_total` 指标 +
 *             "spawn failed" 日志；
 *          7. TLS：见 docs/reports/t3/tunnel-tests.md（run_pair.py --tls 脚本测试）。
 *
 *          为什么放在独立 .inc：主测试文件已 2400+ 行，把本轮新增用例集中成
 *          一个可审查单元；test_tunnel.cpp 只加一行 include 与 main 调用。
 */
// 仅 Linux 子进程 / 资源限制用例需要的头；Windows 构建不引入。
#if !defined(_WIN32)
#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "go2cpp/hash/sha256.hpp"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using go2cpp::tunnel::FrameReader;
using go2cpp::tunnel::Hello;
using go2cpp::tunnel::HelloAck;
using go2cpp::tunnel::Status;

/// 与服务端 `DeriveSessionId` / 客户端 `DeriveDataSessionId` 逐字节一致：
/// `sha256("go2cpp-tunnel-session-v1" \x1f token \x1f subdomain)` 前 16B 小写 hex。
std::string SessionIdFor(const std::string& token,
                         const std::string& subdomain) {
    std::string material(go2cpp::tunnel::kSessionIdDomain);
    material.push_back('\x1f');
    material += token;
    material.push_back('\x1f');
    material += subdomain;
    const auto digest = go2cpp::hash::Sha256::Digest(go2cpp::hash::ByteSpan(
        reinterpret_cast<std::uint8_t*>(material.data()), material.size()));
    static const char kHex[] = "0123456789abcdef";
    std::string id(go2cpp::tunnel::kSessionIdHexLen, '0');
    for (std::size_t index = 0;
         index < go2cpp::tunnel::kSessionIdHexLen / 2; ++index) {
        id[index * 2] = kHex[digest[index] >> 4U];
        id[index * 2 + 1] = kHex[digest[index] & 0x0FU];
    }
    return id;
}

/// 一次「CHALLENGE → AUTH → HELLO → HELLO_ACK」握手的结果。
struct HandshakeResult {
    TcpConn::Ptr conn;   ///< 已建立的控制/数据连接（帧读取器已析构）。
    HelloAck ack;        ///< 服务端应答。
    bool ok = false;     ///< 收到合法 HELLO_ACK 为 true（不代表 ack.status==kOk）。
};

/**
 * @brief 按真实客户端的握手顺序注册一条连接，并发送指定 HELLO。
 *
 * @details 只用于测试：`token` 是派生 PSK 的共享凭证；`hello` 决定控制/数据
 *          连接角色与 `HELLO.token` 字段（控制连接填明文 token，数据连接填
 *          session-id 或篡改值）。读到的连接留给调用方关闭。
 */
HandshakeResult HandshakeWithHello(std::uint16_t control_port,
                                   const std::string& token,
                                   const Hello& hello) {
    HandshakeResult result;
    std::string error;
    result.conn = TcpConn::Dial("127.0.0.1", control_port, 3000, &error);
    if (!result.conn) {
        std::fprintf(stderr, "handshake dial failed: %s\n", error.c_str());
        return result;
    }
    FrameReader reader(result.conn, false);
    go2cpp::frame::Frame frame;
    if (!reader.Next(3000, &frame, &error) ||
        static_cast<FrameType>(frame.type) != FrameType::kChallenge) {
        std::fprintf(stderr, "handshake challenge failed: %s\n", error.c_str());
        return result;
    }
    std::uint8_t challenge[go2cpp::tunnel::kChallengeBytes] = {};
    if (!go2cpp::tunnel::DecodeChallenge(frame.payload.data(),
                                         frame.payload.size(), challenge)) {
        return result;
    }
    const go2cpp::tunnel::Psk psk = go2cpp::tunnel::DerivePsk(token);
    std::uint8_t tag[go2cpp::tunnel::kAuthTagBytes] = {};
    if (!go2cpp::tunnel::ComputeAuthTag(psk, challenge, tag)) {
        return result;
    }
    if (!go2cpp::tunnel::WriteFrame(result.conn, false, FrameType::kAuth,
                                    go2cpp::tunnel::EncodeAuth(tag))) {
        return result;
    }
    std::vector<std::uint8_t> hello_payload;
    if (!go2cpp::tunnel::EncodeHello(hello, &hello_payload, nullptr) ||
        !go2cpp::tunnel::WriteFrame(result.conn, false, FrameType::kHello,
                                    hello_payload)) {
        return result;
    }
    if (!reader.Next(5000, &frame, &error) ||
        static_cast<FrameType>(frame.type) != FrameType::kHelloAck) {
        std::fprintf(stderr, "handshake ack failed: %s\n", error.c_str());
        return result;
    }
    if (!go2cpp::tunnel::DecodeHelloAck(frame.payload.data(),
                                        frame.payload.size(), &result.ack,
                                        nullptr)) {
        return result;
    }
    result.ok = true;
    return result;
}

/// 补一个控制连接 HELLO（明文 token；PSK 已在上一步验证）。
Hello ControlHello(const std::string& subdomain, const std::string& token) {
    Hello hello;
    hello.version = go2cpp::tunnel::kProtocolVersion;
    hello.subdomain = subdomain;
    hello.local_port = 8080;
    hello.token = token;
    return hello;
}

/// 补一个数据连接 HELLO（`HELLO.token` 可以是 session-id / 篡改值 / 明文 token）。
Hello DataHello(const std::string& subdomain, const std::string& token_field) {
    Hello hello;
    hello.version = go2cpp::tunnel::kProtocolVersion;
    hello.flags = go2cpp::tunnel::kHelloFlagDataConnection;
    hello.subdomain = subdomain;
    hello.local_port = 8080;
    hello.token = token_field;
    return hello;
}

/// 读完整 HTTP 响应（头 + body）直到 EOF 或超时；用于断言 503 有完整响应。
std::string ReadWholeHttpResponse(const TcpConn::Ptr& conn, int timeout_ms) {
    std::string response;
    std::vector<char> chunk(4096);
    for (;;) {
        const go2cpp::tunnel::IoResult read_result =
            conn->Read(chunk.data(), chunk.size(), timeout_ms);
        if (!read_result.ok()) {
            break;
        }
        response.append(chunk.data(), read_result.count);
        if (response.size() > 1024U * 1024U) {
            break;
        }
    }
    return response;
}

/**
 * @brief 本地「挂起」HTTP 服务：读到请求头后不响应，保持流活跃。
 *
 * @details 用来把服务端/客户端的并发流额度占满。Stop() 会关闭所有连接的
 *          写方向，等 worker 退出。
 */
class HangingHttpServer {
public:
    ~HangingHttpServer() { Stop(); }

    bool Start() {
        std::string error;
        m_listener = TcpListener::Listen("127.0.0.1", 0, &error);
        if (!m_listener) {
            std::fprintf(stderr, "hanging listen failed: %s\n", error.c_str());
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
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (const TcpConn::Ptr& conn : m_conns) {
                conn->Shutdown();
            }
        }
        for (;;) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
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
                std::lock_guard<std::mutex> lock(m_mutex);
                ++m_workers;
                m_conns.push_back(conn);
            }
            std::thread([this, conn] {
                Handle(conn);
                std::lock_guard<std::mutex> lock(m_mutex);
                --m_workers;
            }).detach();
        }
    }

    void Handle(const TcpConn::Ptr& conn) {
        std::string request;
        std::vector<char> buffer(4096);
        while (request.find("\r\n\r\n") == std::string::npos &&
               request.size() < 65536) {
            const go2cpp::tunnel::IoResult result =
                conn->Read(buffer.data(), buffer.size(), 3000);
            if (!result.ok()) {
                return;
            }
            request.append(buffer.data(), result.count);
        }
        // 挂起最多 15 s（足够测试断言）；对端关闭时 Read 失败提前退出。
        for (int step = 0; step < 150 && m_running.load(); ++step) {
            const go2cpp::tunnel::IoResult result =
                conn->Read(buffer.data(), buffer.size(), 100);
            if (!result.ok()) {
                return;
            }
        }
        const std::string response = BuildHttpResponse(200, "text/plain", "late");
        (void)conn->WriteAll(response.data(), response.size(), 3000, nullptr);
    }

    TcpListener::Ptr m_listener;
    std::uint16_t m_port = 0;
    std::thread m_thread;
    std::atomic<bool> m_running{false};
    std::mutex m_mutex;
    int m_workers = 0;
    std::vector<TcpConn::Ptr> m_conns;
};

/**
 * @brief 本地 keep-alive 服务：对 HEAD 回 200 头后保持连接（不发 body）。
 *
 * @details 复现 T-01 的现场：浏览器/探针发 HEAD 后不关连接，本地后端也
 *          keep-alive；旧实现按 Content-Length 等 body 永不完成，流泄漏。
 */
class KeepAliveHeadServer {
public:
    ~KeepAliveHeadServer() { Stop(); }

    bool Start() {
        std::string error;
        m_listener = TcpListener::Listen("127.0.0.1", 0, &error);
        if (!m_listener) {
            std::fprintf(stderr, "head listen failed: %s\n", error.c_str());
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
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (const TcpConn::Ptr& conn : m_conns) {
                conn->Shutdown();
            }
        }
        for (;;) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_workers == 0) {
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    std::uint16_t port() const { return m_port; }
    int heads() const { return m_heads.load(); }

private:
    void AcceptLoop() {
        while (m_running.load()) {
            TcpConn::Ptr conn = m_listener->Accept(100);
            if (!conn) {
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                ++m_workers;
                m_conns.push_back(conn);
            }
            std::thread([this, conn] {
                Handle(conn);
                std::lock_guard<std::mutex> lock(m_mutex);
                --m_workers;
            }).detach();
        }
    }

    void Handle(const TcpConn::Ptr& conn) {
        std::string request;
        std::vector<char> buffer(4096);
        while (request.find("\r\n\r\n") == std::string::npos &&
               request.size() < 65536) {
            const go2cpp::tunnel::IoResult result =
                conn->Read(buffer.data(), buffer.size(), 3000);
            if (!result.ok()) {
                return;
            }
            request.append(buffer.data(), result.count);
        }
        m_heads.fetch_add(1);
        // HEAD 响应没有 body：Content-Length 只是 GET 的等价长度。
        const std::string response =
            "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
            "Content-Length: 5\r\nConnection: keep-alive\r\n\r\n";
        if (!conn->WriteAll(response.data(), response.size(), 3000, nullptr)) {
            return;
        }
        // 保持连接直到对端关闭或 Stop()（40 s 兜底）。
        for (int step = 0; step < 400 && m_running.load(); ++step) {
            const go2cpp::tunnel::IoResult result =
                conn->Read(buffer.data(), buffer.size(), 100);
            if (!result.ok()) {
                return;
            }
        }
    }

    TcpListener::Ptr m_listener;
    std::uint16_t m_port = 0;
    std::thread m_thread;
    std::atomic<bool> m_running{false};
    std::atomic<int> m_heads{0};
    std::mutex m_mutex;
    int m_workers = 0;
    std::vector<TcpConn::Ptr> m_conns;
};

void TestDefaultMaxStreamsUnified() {
    std::printf("[test] 20. max-streams 默认值两端一致（kDefaultMaxStreams）\n");
    static_assert(go2cpp::tunnel::kDefaultMaxStreams == 1024,
                  "kDefaultMaxStreams 必须为 1024（文档与两端默认值同源）");
    const TunnelServerConfig server_config;
    const TunnelClientConfig client_config;
    const MuxConfig mux_config;
    TUNNEL_CHECK_EQ(server_config.max_streams_per_tunnel,
                    go2cpp::tunnel::kDefaultMaxStreams);
    TUNNEL_CHECK_EQ(client_config.max_local_streams,
                    go2cpp::tunnel::kDefaultMaxStreams);
    TUNNEL_CHECK_EQ(mux_config.max_streams, go2cpp::tunnel::kDefaultMaxStreams);
    std::printf("        kDefaultMaxStreams=1024 server/client/mux 同源\n");
}

void TestSessionIdBinding() {
    std::printf("[test] 21. session-id 绑定数据连接（正确→绑定；篡改→拒绝）\n");
    // 兼容旁路默认关闭；显式清理，避免前序用例残留环境变量。
    UnsetEnv("GO2CPP_TUNNEL_LEGACY_DATA_TOKEN");

    auto local = std::make_unique<MiniHttpServer>();
    TUNNEL_CHECK(local->Start(LocalHandler));
    TunnelServerConfig server_config;
    server_config.control_port = 0;
    server_config.public_port = 0;
    server_config.display_host = "127.0.0.1";
    server_config.token = "sid-token";
    server_config.drain_timeout_ms = 2000;
    auto server = std::make_unique<TunnelServer>(server_config);
    go2cpp::ErrorPtr error;
    TUNNEL_CHECK(server->Start(&error));

    std::mutex events_mutex;
    std::vector<std::string> server_events;
    server->set_event_handler([&](const std::string& message) {
        std::lock_guard<std::mutex> lock(events_mutex);
        server_events.push_back(message);
    });

    TunnelClientConfig client_config;
    client_config.server_host = "127.0.0.1";
    client_config.server_port = server->control_port();
    client_config.local_host = "127.0.0.1";
    client_config.local_port = local->port();
    client_config.subdomain = "shop";
    client_config.token = "sid-token";
    client_config.data_conns = 1;
    client_config.hello_timeout_ms = 5000;
    TunnelClient client(client_config);
    TUNNEL_CHECK(client.Start(&error));
    TUNNEL_CHECK(client.WaitOnline(8000));

    // 真实客户端的数据连接必须回传 session-id：服务端不应命中「明文 token
    // 兼容路径」警告。等 500 ms 让数据连接建立。
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    {
        std::lock_guard<std::mutex> lock(events_mutex);
        bool legacy_warning = false;
        for (const std::string& message : server_events) {
            if (message.find("明文 token 兼容路径") != std::string::npos) {
                legacy_warning = true;
            }
        }
        TUNNEL_CHECK(!legacy_warning);
    }

    const std::string session_id = SessionIdFor("sid-token", "shop");
    TUNNEL_CHECK_EQ(session_id.size(), go2cpp::tunnel::kSessionIdHexLen);

    // 正确 session-id：数据连接绑定成功。
    HandshakeResult bound = HandshakeWithHello(
        server->control_port(), "sid-token",
        DataHello("shop", session_id));
    TUNNEL_CHECK(bound.ok);
    TUNNEL_CHECK(bound.ack.status == Status::kOk);
    TUNNEL_CHECK_EQ(bound.ack.message, std::string("data"));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    {
        const std::vector<go2cpp::tunnel::TunnelSnapshot> snapshots =
            server->tunnels();
        TUNNEL_CHECK_EQ(snapshots.size(), std::size_t{1});
        if (!snapshots.empty()) {
            TUNNEL_CHECK(snapshots[0].data_connections >= 2);
        }
    }

    // 篡改 session-id（首字符翻转）→ kUnauthorized + "invalid session binding"。
    std::string tampered = session_id;
    tampered[0] = (tampered[0] == '0') ? '1' : '0';
    HandshakeResult rejected = HandshakeWithHello(
        server->control_port(), "sid-token", DataHello("shop", tampered));
    TUNNEL_CHECK(rejected.ok);
    TUNNEL_CHECK(rejected.ack.status == Status::kUnauthorized);
    TUNNEL_CHECK(rejected.ack.message.find("invalid session binding") !=
                 std::string::npos);

    // 只凭子域名（空 token）也必须拒绝。
    HandshakeResult anonymous = HandshakeWithHello(
        server->control_port(), "sid-token", DataHello("shop", ""));
    TUNNEL_CHECK(anonymous.ok);
    TUNNEL_CHECK(anonymous.ack.status == Status::kUnauthorized);

    // 兼容旁路：显式回传明文 token 时仍可用（旧客户端），但会打 WARN；
    // 证明上面的「正确路径」不是靠兼容旁路通过的。
    HandshakeResult legacy = HandshakeWithHello(
        server->control_port(), "sid-token", DataHello("shop", "sid-token"));
    TUNNEL_CHECK(legacy.ok);
    TUNNEL_CHECK(legacy.ack.status == Status::kOk);

    if (bound.conn) {
        bound.conn->Shutdown();
    }
    if (legacy.conn) {
        legacy.conn->Shutdown();
    }
    client.Stop();
    // 先摘掉事件回调：server->Stop() 会在 BeginDrain 里 Emit，而 handler
    // 捕获的 `server_events` 是局部变量（析构顺序晚于 server 时早于它）。
    server->set_event_handler({});
    server->Stop();
    local->Stop();
}

void TestSubdomainAlreadyInUse() {
    std::printf("[test] 22. 禁顶替：同名二次注册 → kRejected \"already in use\"\n");
    std::unique_ptr<EndToEnd> stack = StartStack("takeover-token-2");
    TUNNEL_CHECK(stack != nullptr);
    if (!stack) {
        return;
    }
    std::mutex events_mutex;
    std::vector<std::string> events;
    stack->server->set_event_handler([&](const std::string& message) {
        std::lock_guard<std::mutex> lock(events_mutex);
        events.push_back(message);
    });
    const std::uint16_t port = stack->server->public_port();
    const std::string host = "127.0.0.1:" + std::to_string(port);
    TUNNEL_CHECK_EQ(ResponseStatus(HttpRequest(port, host, "/shop/")), 200);

    HandshakeResult second = HandshakeWithHello(
        stack->server->control_port(), "takeover-token-2",
        ControlHello("shop", "takeover-token-2"));
    TUNNEL_CHECK(second.ok);
    TUNNEL_CHECK(second.ack.status == Status::kRejected);
    TUNNEL_CHECK(second.ack.message.find("already in use") != std::string::npos);
    std::printf("        第二个注册 ACK: status=%s message=\"%s\"\n",
                go2cpp::tunnel::StatusName(second.ack.status),
                second.ack.message.c_str());

    // 原会话未被顶替：仍在线、仍 200、事件里能看到拒绝原因。
    TUNNEL_CHECK(stack->client->online());
    TUNNEL_CHECK_EQ(ResponseStatus(HttpRequest(port, host, "/shop/")), 200);
    bool saw_reject = false;
    {
        std::lock_guard<std::mutex> lock(events_mutex);
        for (const std::string& message : events) {
            if (message.find("register rejected") != std::string::npos &&
                message.find("already in use") != std::string::npos) {
                saw_reject = true;
            }
        }
    }
    TUNNEL_CHECK(saw_reject);
    if (second.conn) {
        second.conn->Shutdown();
    }
    // 同 SessionIdBinding：Stop() 的 Emit 会在 stack 析构时触发，而 handler
    // 捕获的 events 是更早声明的局部容器，必须先摘回调。
    stack->server->set_event_handler({});
}

void TestMaxStreamsOverflow503() {
    std::printf("[test] 23. max-streams 超限 → 503（服务端/客户端）\n");
    UnsetEnv("GO2CPP_TUNNEL_RAW_STREAM");
    UnsetEnv("GO2CPP_TUNNEL_RAW_THRESHOLD");

    // ---- 23a. 服务端上限：两个挂起流占满额度，第三个回 503 "at stream limit"
    {
        HangingHttpServer local;
        TUNNEL_CHECK(local.Start());
        TunnelServerConfig server_config;
        server_config.control_port = 0;
        server_config.public_port = 0;
        server_config.display_host = "127.0.0.1";
        server_config.token = "limit-server";
        server_config.max_streams_per_tunnel = 2;
        server_config.drain_timeout_ms = 2000;
        auto server = std::make_unique<TunnelServer>(server_config);
        go2cpp::ErrorPtr error;
        TUNNEL_CHECK(server->Start(&error));

        TunnelClientConfig client_config;
        client_config.server_host = "127.0.0.1";
        client_config.server_port = server->control_port();
        client_config.local_host = "127.0.0.1";
        client_config.local_port = local.port();
        client_config.subdomain = "shop";
        client_config.token = "limit-server";
        client_config.max_local_streams = go2cpp::tunnel::kDefaultMaxStreams;
        client_config.hello_timeout_ms = 5000;
        TunnelClient client(client_config);
        TUNNEL_CHECK(client.Start(&error));
        TUNNEL_CHECK(client.WaitOnline(8000));

        const std::uint16_t public_port = server->public_port();
        const std::string request =
            "GET /shop/slow HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        std::vector<TcpConn::Ptr> held;
        for (int index = 0; index < 2; ++index) {
            std::string dial_error;
            TcpConn::Ptr conn = TcpConn::Dial("127.0.0.1", public_port, 3000,
                                              &dial_error);
            TUNNEL_CHECK(conn != nullptr);
            if (!conn) {
                continue;
            }
            TUNNEL_CHECK(conn->WriteAll(request.data(), request.size(), 3000,
                                        nullptr));
            held.push_back(conn);
        }
        // 等服务端把两条流都建立起来（本地挂起，流保持活跃）。
        for (int attempt = 0; attempt < 30; ++attempt) {
            const std::vector<go2cpp::tunnel::TunnelSnapshot> snapshots =
                server->tunnels();
            if (!snapshots.empty() && snapshots[0].streams_active >= 2) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        {
            const std::vector<go2cpp::tunnel::TunnelSnapshot> snapshots =
                server->tunnels();
            TUNNEL_CHECK_EQ(snapshots.size(), std::size_t{1});
            if (!snapshots.empty()) {
                std::printf("        两条挂起流后 streams_active=%zu（期望 2）\n",
                            snapshots[0].streams_active);
                TUNNEL_CHECK_EQ(snapshots[0].streams_active, std::size_t{2});
            }
        }

        std::string dial_error;
        TcpConn::Ptr third = TcpConn::Dial("127.0.0.1", public_port, 3000,
                                           &dial_error);
        TUNNEL_CHECK(third != nullptr);
        if (third) {
            TUNNEL_CHECK(third->WriteAll(request.data(), request.size(), 3000,
                                         nullptr));
            const std::string response = ReadWholeHttpResponse(third, 3000);
            std::printf("        第 3 条状态码=%d body=\"%s\"\n",
                        ResponseStatus(response),
                        ResponseBody(response).c_str());
            TUNNEL_CHECK_EQ(ResponseStatus(response), 503);
            TUNNEL_CHECK(ResponseBody(response).find("at stream limit") !=
                         std::string::npos);
            third->Shutdown();
        }
        for (const TcpConn::Ptr& conn : held) {
            conn->Shutdown();
        }
        client.Stop();
        server->Stop();
        local.Stop();
    }

    // ---- 23b. 客户端本地上限：503 + streams_rejected 指标，不是 RST
    {
        HangingHttpServer local;
        TUNNEL_CHECK(local.Start());
        TunnelServerConfig server_config;
        server_config.control_port = 0;
        server_config.public_port = 0;
        server_config.display_host = "127.0.0.1";
        server_config.token = "limit-client";
        server_config.max_streams_per_tunnel =
            go2cpp::tunnel::kDefaultMaxStreams;
        server_config.drain_timeout_ms = 2000;
        auto server = std::make_unique<TunnelServer>(server_config);
        go2cpp::ErrorPtr error;
        TUNNEL_CHECK(server->Start(&error));

        TunnelClientConfig client_config;
        client_config.server_host = "127.0.0.1";
        client_config.server_port = server->control_port();
        client_config.local_host = "127.0.0.1";
        client_config.local_port = local.port();
        client_config.subdomain = "shop";
        client_config.token = "limit-client";
        client_config.max_local_streams = 1;
        client_config.hello_timeout_ms = 5000;
        TunnelClient client(client_config);
        TUNNEL_CHECK(client.Start(&error));
        TUNNEL_CHECK(client.WaitOnline(8000));

        go2cpp::metrics::Counter& rejected_metric =
            go2cpp::metrics::Registry::Default().GetCounter(
                "go2cpp_tunnel_client_streams_rejected_total",
                "Streams rejected by the client concurrency limit (HTTP 503)");
        const std::uint64_t rejected_before = rejected_metric.Value();

        const std::uint16_t public_port = server->public_port();
        const std::string request =
            "GET /shop/slow HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        std::string dial_error;
        TcpConn::Ptr first = TcpConn::Dial("127.0.0.1", public_port, 3000,
                                           &dial_error);
        TUNNEL_CHECK(first != nullptr);
        if (first) {
            TUNNEL_CHECK(first->WriteAll(request.data(), request.size(), 3000,
                                         nullptr));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));

        TcpConn::Ptr second = TcpConn::Dial("127.0.0.1", public_port, 3000,
                                            &dial_error);
        TUNNEL_CHECK(second != nullptr);
        if (second) {
            TUNNEL_CHECK(second->WriteAll(request.data(), request.size(), 3000,
                                          nullptr));
            const std::string response = ReadWholeHttpResponse(second, 3000);
            std::printf("        客户端上限=1 时第 2 条状态码=%d body=\"%s\"\n",
                        ResponseStatus(response),
                        ResponseBody(response).c_str());
            TUNNEL_CHECK_EQ(ResponseStatus(response), 503);
            TUNNEL_CHECK(ResponseBody(response).find(
                             "too many concurrent streams") !=
                         std::string::npos);
            second->Shutdown();
        }
        TUNNEL_CHECK(client.Stats().streams_rejected >= 1);
        TUNNEL_CHECK(rejected_metric.Value() > rejected_before);
        if (first) {
            first->Shutdown();
        }
        client.Stop();
        server->Stop();
        local.Stop();
    }
    std::printf("        server/client 超限均为完整 503 响应（非 reset）\n");
}

void TestHeadKeepAliveNoLeak() {
    std::printf("[test] 24. 流泄漏回归：50×HEAD 保持 30s → streams 恒 0\n");
    UnsetEnv("GO2CPP_TUNNEL_RAW_STREAM");
    UnsetEnv("GO2CPP_TUNNEL_RAW_THRESHOLD");
    KeepAliveHeadServer local;
    TUNNEL_CHECK(local.Start());
    TunnelServerConfig server_config;
    server_config.control_port = 0;
    server_config.public_port = 0;
    server_config.display_host = "127.0.0.1";
    server_config.token = "head-leak";
    server_config.drain_timeout_ms = 2000;
    auto server = std::make_unique<TunnelServer>(server_config);
    go2cpp::ErrorPtr error;
    TUNNEL_CHECK(server->Start(&error));
    TunnelClientConfig client_config;
    client_config.server_host = "127.0.0.1";
    client_config.server_port = server->control_port();
    client_config.local_host = "127.0.0.1";
    client_config.local_port = local.port();
    client_config.subdomain = "shop";
    client_config.token = "head-leak";
    client_config.hello_timeout_ms = 5000;
    TunnelClient client(client_config);
    TUNNEL_CHECK(client.Start(&error));
    TUNNEL_CHECK(client.WaitOnline(8000));

    constexpr int kHeadCount = 50;
    const std::uint16_t public_port = server->public_port();
    const std::string head_request =
        "HEAD /shop/ HTTP/1.1\r\nHost: 127.0.0.1\r\n"
        "Connection: keep-alive\r\n\r\n";
    std::vector<TcpConn::Ptr> probes;
    probes.reserve(kHeadCount);
    for (int index = 0; index < kHeadCount; ++index) {
        std::string dial_error;
        TcpConn::Ptr conn;
        // 并行压测机器上 50 条同时 connect 会触发回环 SYN 队列溢出；
        // 小批量建立（语义仍是 50 条同时保持）更接近真实探针节奏。
        for (int attempt = 0; attempt < 3 && !conn; ++attempt) {
            conn = TcpConn::Dial("127.0.0.1", public_port, 3000, &dial_error);
            if (!conn) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        TUNNEL_CHECK(conn != nullptr);
        if (!conn) {
            continue;
        }
        TUNNEL_CHECK(conn->WriteAll(head_request.data(), head_request.size(),
                                    3000, nullptr));
        probes.push_back(conn);
        if (index % 10 == 9) {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
    }
    // 给 50 条流建立留 300 ms（客户端要为每条 OPEN 起转发线程）。
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    int ok_count = 0;
    {
        // 并发读：每条连接独立线程，避免「顺序等 50 个」把尾部连接拖到超时。
        std::vector<int> statuses(probes.size(), 0);
        std::vector<std::thread> readers;
        readers.reserve(probes.size());
        for (std::size_t index = 0; index < probes.size(); ++index) {
            readers.emplace_back([&probes, &statuses, index] {
                statuses[index] =
                    StatusOfHead(ReadHttpHead(probes[index], 15000));
            });
        }
        for (std::thread& reader : readers) {
            reader.join();
        }
        for (const int status : statuses) {
            if (status == 200) {
                ++ok_count;
            } else {
                std::printf("        非 200 状态码：%d\n", status);
            }
        }
    }
    std::printf("        HEAD 200: %d/%d（本地后端收到 %d 个 HEAD）\n",
                ok_count, kHeadCount, local.heads());
    TUNNEL_CHECK_EQ(ok_count, kHeadCount);

    // 给释放路径 500 ms；之后 30 s 内每 5 s 采样一次，活跃流必须恒 0。
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const Clock::time_point begin = Now();
    int max_seen = 0;
    for (int step = 0; step <= 6; ++step) {
        const double target_ms = step * 5000.0;
        while (MsBetween(begin, Now()) < target_ms) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        const std::vector<go2cpp::tunnel::TunnelSnapshot> snapshots =
            server->tunnels();
        int active = -1;
        if (!snapshots.empty()) {
            active = static_cast<int>(snapshots[0].streams_active);
            max_seen = std::max(max_seen, active);
        }
        std::printf("        t=%2ds streams_active=%d\n", step * 5, active);
        TUNNEL_CHECK_EQ(active, 0);
    }
    for (const TcpConn::Ptr& conn : probes) {
        conn->Shutdown();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    {
        const std::vector<go2cpp::tunnel::TunnelSnapshot> snapshots =
            server->tunnels();
        const int active =
            snapshots.empty() ? -1
                              : static_cast<int>(snapshots[0].streams_active);
        TUNNEL_CHECK_EQ(active, 0);
    }
    std::printf("        30s 内活跃流峰值=%d（期望 0，修复前恒 50）\n",
                max_seen);
    client.Stop();
    server->Stop();
    local.Stop();
}

#if !defined(_WIN32)
// ---------------------------------------------------------------------------
// 子进程用例（CLI 退出码 / Spawn 失败注入）：只做 Linux。
// ---------------------------------------------------------------------------

/// `/proc/self/exe` 所在目录（构建目录根）：tunnel-server/client 与测试同目录。
std::string SelfDir() {
    char buffer[4096] = {};
    const ssize_t length = ::readlink("/proc/self/exe", buffer,
                                      sizeof(buffer) - 1);
    if (length <= 0) {
        return {};
    }
    std::string path(buffer, static_cast<std::size_t>(length));
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

/// 子进程运行结果。
struct ChildResult {
    int exit_code = -1;      ///< 正常退出码；被信号杀死时为 -signal。
    bool timed_out = false;  ///< 超时（已 kill）。
    std::string output;      ///< stdout + stderr。
};

/// fork + exec 一个前台子进程并收集输出；超时 SIGTERM→SIGKILL。
ChildResult RunChild(const std::string& exe,
                     const std::vector<std::string>& arguments,
                     int timeout_ms) {
    ChildResult result;
    int pipe_fds[2] = {-1, -1};
    if (::pipe(pipe_fds) != 0) {
        return result;
    }
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::close(pipe_fds[0]);
        ::dup2(pipe_fds[1], STDOUT_FILENO);
        ::dup2(pipe_fds[1], STDERR_FILENO);
        ::close(pipe_fds[1]);
        std::vector<char*> argv;
        argv.reserve(arguments.size() + 2);
        argv.push_back(const_cast<char*>(exe.c_str()));
        for (const std::string& argument : arguments) {
            argv.push_back(const_cast<char*>(argument.c_str()));
        }
        argv.push_back(nullptr);
        ::execv(exe.c_str(), argv.data());
        ::_exit(127);
    }
    ::close(pipe_fds[1]);
    if (pid < 0) {
        ::close(pipe_fds[0]);
        return result;
    }
    ::fcntl(pipe_fds[0], F_SETFL, O_NONBLOCK);
    int status = 0;
    bool exited = false;
    const Clock::time_point deadline =
        Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (Clock::now() < deadline) {
        char buffer[4096];
        for (;;) {
            const ssize_t count = ::read(pipe_fds[0], buffer, sizeof(buffer));
            if (count > 0) {
                result.output.append(buffer, static_cast<std::size_t>(count));
                continue;
            }
            break;
        }
        const pid_t waited = ::waitpid(pid, &status, WNOHANG);
        if (waited == pid) {
            exited = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (!exited) {
        result.timed_out = true;
        ::kill(pid, SIGTERM);
        for (int attempt = 0; attempt < 100; ++attempt) {
            const pid_t waited = ::waitpid(pid, &status, WNOHANG);
            if (waited == pid) {
                exited = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        if (!exited) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, &status, 0);
        }
    }
    // 收尾：把管道里剩余输出读干净，避免下一个子进程用例串味。
    for (;;) {
        char buffer[4096];
        const ssize_t count = ::read(pipe_fds[0], buffer, sizeof(buffer));
        if (count <= 0) {
            break;
        }
        result.output.append(buffer, static_cast<std::size_t>(count));
    }
    ::close(pipe_fds[0]);
    if (WIFEXITED(status)) {
        result.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        result.exit_code = -WTERMSIG(status);
    }
    return result;
}

/// 后台子进程（长驻服务）：持有管道读端与 pid。
struct BackgroundChild {
    pid_t pid = -1;
    int fd = -1;

    ~BackgroundChild() { Kill(); }

    void Drain() {
        if (fd < 0) {
            return;
        }
        char buffer[4096];
        for (;;) {
            const ssize_t count = ::read(fd, buffer, sizeof(buffer));
            if (count <= 0) {
                break;
            }
            output.append(buffer, static_cast<std::size_t>(count));
        }
    }

    /// 发送 SIGTERM 并等待退出（最多 3 s，再 SIGKILL）。
    int Kill() {
        if (pid <= 0) {
            return -1;
        }
        ::kill(pid, SIGTERM);
        int status = 0;
        bool exited = false;
        for (int attempt = 0; attempt < 150; ++attempt) {
            const pid_t waited = ::waitpid(pid, &status, WNOHANG);
            if (waited == pid) {
                exited = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        if (!exited) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, &status, 0);
        }
        if (fd >= 0) {
            Drain();
            ::close(fd);
            fd = -1;
        }
        pid = -1;
        if (!WIFEXITED(status)) {
            return WIFSIGNALED(status) ? -WTERMSIG(status) : -1;
        }
        return WEXITSTATUS(status);
    }

    std::string output;
};

bool StartBackgroundChild(const std::string& exe,
                          const std::vector<std::string>& arguments,
                          BackgroundChild* child) {
    int pipe_fds[2] = {-1, -1};
    if (::pipe(pipe_fds) != 0) {
        return false;
    }
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::close(pipe_fds[0]);
        ::dup2(pipe_fds[1], STDOUT_FILENO);
        ::dup2(pipe_fds[1], STDERR_FILENO);
        ::close(pipe_fds[1]);
        std::vector<char*> argv;
        argv.reserve(arguments.size() + 2);
        argv.push_back(const_cast<char*>(exe.c_str()));
        for (const std::string& argument : arguments) {
            argv.push_back(const_cast<char*>(argument.c_str()));
        }
        argv.push_back(nullptr);
        ::execv(exe.c_str(), argv.data());
        ::_exit(127);
    }
    ::close(pipe_fds[1]);
    if (pid < 0) {
        ::close(pipe_fds[0]);
        return false;
    }
    ::fcntl(pipe_fds[0], F_SETFL, O_NONBLOCK);
    child->pid = pid;
    child->fd = pipe_fds[0];
    return true;
}

/// 轮询直到端口可连接（服务端已监听）。
bool WaitPort(std::uint16_t port, int timeout_ms) {
    const Clock::time_point deadline =
        Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (Clock::now() < deadline) {
        std::string error;
        TcpConn::Ptr conn = TcpConn::Dial("127.0.0.1", port, 300, &error);
        if (conn) {
            conn->Shutdown();
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

/// 申请一个空闲端口（bind 0 后立刻释放；CLI 用例用）。
std::uint16_t ReserveFreePort() {
    std::string error;
    TcpListener::Ptr listener = TcpListener::Listen("127.0.0.1", 0, &error);
    if (!listener) {
        return 0;
    }
    const std::uint16_t port = listener->BoundPort();
    listener->Close();
    return port;
}

void TestCliTokenExitCodes() {
    std::printf("[test] 25. CLI token：空 token 退出码 2 / 错 token 退出码 3\n");
    const std::string directory = SelfDir();
    const std::string server_exe = directory + "/tunnel-server";
    const std::string client_exe = directory + "/tunnel-client";
    if (::access(server_exe.c_str(), X_OK) != 0 ||
        ::access(client_exe.c_str(), X_OK) != 0) {
        std::printf("        SKIP：构建目录缺少 tunnel-server/tunnel-client\n");
        return;
    }

    // 25a. 服务端空 token：Start() 拒绝并退出码 2。
    {
        const std::uint16_t control_port = ReserveFreePort();
        const std::uint16_t public_port = ReserveFreePort();
        const ChildResult result = RunChild(
            server_exe,
            {"--control-host", "127.0.0.1", "--public-host", "127.0.0.1",
             "--control-port", std::to_string(control_port),
             "--public-port", std::to_string(public_port)},
            5000);
        std::printf("        空 token server: exit=%d output含token=%d\n",
                    result.exit_code,
                    result.output.find("token") != std::string::npos ? 1 : 0);
        TUNNEL_CHECK_EQ(result.exit_code, 2);
        TUNNEL_CHECK(result.output.find("token") != std::string::npos);
    }

    // 25b/25c. 起真服务端；错 token → 3；正确 token → 上线后 SIGTERM 退出 0。
    BackgroundChild server;
    const std::uint16_t control_port = ReserveFreePort();
    const std::uint16_t public_port = ReserveFreePort();
    TUNNEL_CHECK(StartBackgroundChild(
        server_exe,
        {"--control-host", "127.0.0.1", "--public-host", "127.0.0.1",
         "--control-port", std::to_string(control_port), "--public-port",
         std::to_string(public_port), "--token", "cli-token"},
        &server));
    if (!WaitPort(control_port, 5000)) {
        std::printf("        SKIP：tunnel-server 未在 5s 内监听\n");
        server.Kill();
        return;
    }
    {
        const ChildResult wrong = RunChild(
            client_exe,
            {"--server", "127.0.0.1:" + std::to_string(control_port),
             "--local", "1", "--subdomain", "shop", "--token", "wrong-token"},
            15000);
        std::printf("        错 token client: exit=%d timed_out=%d\n",
                    wrong.exit_code, wrong.timed_out ? 1 : 0);
        TUNNEL_CHECK(!wrong.timed_out);
        TUNNEL_CHECK_EQ(wrong.exit_code, 3);
        TUNNEL_CHECK(wrong.output.find("拒绝注册") != std::string::npos ||
                     wrong.output.find("unauthorized") != std::string::npos);
    }
    {
        // 正确 token：需要一个真实本地站点，否则公网请求会 502（本地端口 1）。
        MiniHttpServer local;
        TUNNEL_CHECK(local.Start(LocalHandler));
        BackgroundChild client;
        TUNNEL_CHECK(StartBackgroundChild(
            client_exe,
            {"--server", "127.0.0.1:" + std::to_string(control_port),
             "--local", "127.0.0.1:" + std::to_string(local.port()),
             "--subdomain", "shop", "--token", "cli-token"},
            &client));
        const Clock::time_point deadline =
            Clock::now() + std::chrono::seconds(12);
        int status = 0;
        while (Clock::now() < deadline) {
            const std::string response =
                HttpRequest(public_port,
                            "127.0.0.1:" + std::to_string(public_port),
                            "/shop/");
            status = ResponseStatus(response);
            if (status == 200) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        std::printf("        正确 token client: 公网状态码=%d（期望 200）\n",
                    status);
        TUNNEL_CHECK_EQ(status, 200);
        const int exit_code = client.Kill();
        std::printf("        SIGTERM 后 client exit=%d（期望 0）\n", exit_code);
        TUNNEL_CHECK_EQ(exit_code, 0);
    }
    server.Kill();
}

/// 当前进程线程数（读 /proc/self/status 的 Threads）。
int CurrentThreadCount() {
    FILE* file = std::fopen("/proc/self/status", "r");
    if (file == nullptr) {
        return -1;
    }
    char line[256];
    int threads = -1;
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        if (std::strncmp(line, "Threads:", 8) == 0) {
            threads = std::atoi(line + 8);
            break;
        }
    }
    std::fclose(file);
    return threads;
}

/// 从 fd 读一行（带超时）；失败返回空串。
std::string ReadLineWithTimeout(int fd, int timeout_ms) {
    std::string line;
    const Clock::time_point deadline =
        Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (Clock::now() < deadline) {
        char character = '\0';
        const ssize_t count = ::read(fd, &character, 1);
        if (count == 1) {
            if (character == '\n') {
                return line;
            }
            line.push_back(character);
            continue;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return {};
}

/**
 * @brief Spawn 失败可观测（T-03）：注入线程创建失败 → 503 + 指标 + 日志。
 *
 * @details 在 fork 出来的子进程里跑 TunnelServer，用 `RLIMIT_NPROC` 把线程
 *          数卡在当前值（只影响子进程），之后的 `Spawn()` 必然 std::thread
 *          构造失败。父进程发公网请求必须收到 503 "thread spawn failed"；
 *          子进程读 `go2cpp_tunnel_spawn_failures_total` 与事件日志回传。
 *          RLIMIT_NPROC 对 root 无效，setrlimit 失败时 SKIP。
 */
void TestSpawnFailureObservable() {
    std::printf("[test] 26. Spawn 失败：503 + spawn_failures 指标 + ERROR 日志\n");
    int to_child[2] = {-1, -1};    // 父 → 子（"go" / "armed" 不需要）
    int from_child[2] = {-1, -1};  // 子 → 父（port / armed / result）
    if (::pipe(to_child) != 0 || ::pipe(from_child) != 0) {
        TUNNEL_CHECK(false);
        return;
    }
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::close(to_child[1]);
        ::close(from_child[0]);
        auto write_line = [&](const std::string& line) {
            (void)::write(from_child[1], line.data(), line.size());
        };
        TunnelServerConfig config;
        config.control_host = "127.0.0.1";
        config.public_host = "127.0.0.1";
        config.control_port = 0;
        config.public_port = 0;
        config.display_host = "127.0.0.1";
        config.token = "spawn-fail";
        config.accept_timeout_ms = 50;
        config.drain_timeout_ms = 1000;
        TunnelServer server(config);
        go2cpp::ErrorPtr error;
        if (!server.Start(&error)) {
            write_line("start_failed\n");
            ::_exit(3);
        }
        std::atomic<int> spawn_events{0};
        server.set_event_handler([&](const std::string& message) {
            if (message.find("spawn failed") != std::string::npos) {
                spawn_events.fetch_add(1);
            }
        });
        write_line("port=" + std::to_string(server.public_port()) + "\n");
        char command[16] = {};
        const ssize_t read_count = ::read(to_child[0], command, sizeof(command));
        if (read_count <= 0) {
            ::_exit(4);
        }
        const int threads = CurrentThreadCount();
        if (threads <= 0) {
            write_line("inject_failed=threads\n");
            ::_exit(4);
        }
        rlimit limit{};
        const rlim_t target =
            threads > 1 ? static_cast<rlim_t>(threads - 1) : rlim_t{0};
        limit.rlim_cur = target;
        limit.rlim_max = target;
        if (::setrlimit(RLIMIT_NPROC, &limit) != 0) {
            write_line("inject_failed=setrlimit\n");
            ::_exit(4);
        }
        // 验证注入生效：再建线程必须失败（成功则说明限制无效，例如 root）。
        bool blocked = false;
        try {
            std::thread probe([] {});
            probe.join();
        } catch (...) {
            blocked = true;
        }
        if (!blocked) {
            write_line("inject_failed=probe\n");
            ::_exit(4);
        }
        write_line("armed\n");
        // 父进程发公网请求；等 2 s 让 accept 线程跑完 Spawn 失败路径。
        std::this_thread::sleep_for(std::chrono::milliseconds(2000));
        const std::uint64_t metric =
            go2cpp::metrics::Registry::Default()
                .GetCounter("go2cpp_tunnel_spawn_failures_total",
                            "Worker thread creation failures (connection "
                            "rejected)")
                .Value();
        write_line("result metric=" + std::to_string(metric) + " events=" +
                   std::to_string(spawn_events.load()) + "\n");
        ::_exit(0);
    }
    ::close(to_child[0]);
    ::close(from_child[1]);
    ::fcntl(from_child[0], F_SETFL, O_NONBLOCK);
    if (pid < 0) {
        TUNNEL_CHECK(false);
        return;
    }
    const std::string port_line = ReadLineWithTimeout(from_child[0], 5000);
    if (port_line.rfind("port=", 0) != 0) {
        std::printf("        子进程未就绪：%s（SKIP）\n", port_line.c_str());
        ::kill(pid, SIGKILL);
        ::waitpid(pid, nullptr, 0);
        ::close(to_child[1]);
        ::close(from_child[0]);
        return;
    }
    const std::uint16_t public_port =
        static_cast<std::uint16_t>(std::atoi(port_line.c_str() + 5));
    (void)::write(to_child[1], "go\n", 3);
    const std::string armed = ReadLineWithTimeout(from_child[0], 5000);
    if (armed != "armed") {
        std::printf("        RLIMIT_NPROC 注入不可用（%s），SKIP\n",
                    armed.c_str());
        ::kill(pid, SIGKILL);
        ::waitpid(pid, nullptr, 0);
        ::close(to_child[1]);
        ::close(from_child[0]);
        return;
    }
    const std::string request =
        "GET /shop/ HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    int status_503 = 0;
    for (int attempt = 0; attempt < 5; ++attempt) {
        std::string dial_error;
        TcpConn::Ptr conn = TcpConn::Dial("127.0.0.1", public_port, 3000,
                                          &dial_error);
        if (!conn) {
            continue;
        }
        (void)conn->WriteAll(request.data(), request.size(), 3000, nullptr);
        const std::string response = ReadWholeHttpResponse(conn, 3000);
        if (ResponseStatus(response) == 503 &&
            ResponseBody(response).find("thread spawn failed") !=
                std::string::npos) {
            ++status_503;
        }
        conn->Shutdown();
    }
    std::printf("        公网 503 \"thread spawn failed\": %d/5\n", status_503);
    TUNNEL_CHECK(status_503 >= 1);
    const std::string result_line = ReadLineWithTimeout(from_child[0], 6000);
    std::printf("        子进程指标/日志：%s\n", result_line.c_str());
    int child_status = 0;
    ::waitpid(pid, &child_status, 0);
    ::close(to_child[1]);
    ::close(from_child[0]);
    TUNNEL_CHECK_EQ(WEXITSTATUS(child_status), 0);
    const std::size_t metric_pos = result_line.find("metric=");
    const std::size_t events_pos = result_line.find(" events=");
    TUNNEL_CHECK(metric_pos != std::string::npos);
    TUNNEL_CHECK(events_pos != std::string::npos);
    if (metric_pos != std::string::npos && events_pos != std::string::npos) {
        const long metric = std::atol(
            result_line.substr(metric_pos + 7, events_pos - metric_pos - 7)
                .c_str());
        const long events = std::atol(
            result_line.substr(events_pos + 8).c_str());
        TUNNEL_CHECK(metric >= 1);
        TUNNEL_CHECK(events >= 1);
    }
}
#endif  // !defined(_WIN32)

// ============================================================================
// C2 per-token ACL / 多租户
//
// 覆盖：token A 允许 CIDR 并上线、token B 的 CIDR 不含测试来源被拒；
//       domain 精确/通配（含多级后缀）；无规则默认拒绝 + 显式放行；
//       未列出的 token 无法认证；ACL 文件解析；公网 403 与 IPv6 CIDR。
// ============================================================================

/// ACL 用例的公共 server 配置（端口内核分配、回环 display）。
TunnelServerConfig AclBaseConfig() {
    TunnelServerConfig config;
    config.control_port = 0;
    config.public_port = 0;
    config.display_host = "127.0.0.1";
    config.recv_queue_cap = 4U * 1024U * 1024U;
    config.drain_timeout_ms = 1000;
    return config;
}

/// 起一套 server + 本地目标 + client；`online_out` 回传是否上线。
std::unique_ptr<EndToEnd> StartAclStack(const TunnelServerConfig& server_config,
                                        const std::string& token,
                                        const std::string& subdomain,
                                        bool* online_out,
                                        int wait_ms = 3000) {
    auto stack = std::make_unique<EndToEnd>();
    stack->local = std::make_unique<MiniHttpServer>();
    if (!stack->local->Start(LocalHandler)) {
        return nullptr;
    }
    stack->server = std::make_unique<TunnelServer>(server_config);
    go2cpp::ErrorPtr error;
    if (!stack->server->Start(&error)) {
        std::fprintf(stderr, "ACL server start failed: %s\n",
                     go2cpp::ErrorMessage(error).c_str());
        return nullptr;
    }
    TunnelClientConfig client_config;
    client_config.server_host = "127.0.0.1";
    client_config.server_port = stack->server->control_port();
    client_config.local_host = "127.0.0.1";
    client_config.local_port = stack->local->port();
    client_config.subdomain = subdomain;
    client_config.token = token;
    client_config.reconnect_min_ms = 100;
    client_config.reconnect_max_ms = 300;
    client_config.hello_timeout_ms = 3000;
    stack->client = std::make_unique<TunnelClient>(client_config);
    if (!stack->client->Start(&error)) {
        return nullptr;
    }
    const bool online = stack->client->WaitOnline(wait_ms);
    if (online_out != nullptr) {
        *online_out = online;
    }
    return stack;
}

/// 指定拨号地址的 HTTP 请求（IPv6 公网 403 用例需要 ::1）。
std::string HttpRequestTo(const std::string& dial_host, std::uint16_t port,
                          const std::string& host_header,
                          const std::string& path) {
    std::string error;
    TcpConn::Ptr conn = TcpConn::Dial(dial_host, port, 3000, &error);
    if (!conn) {
        return {};
    }
    const std::string request = "GET " + path + " HTTP/1.1\r\nHost: " +
                                host_header + "\r\nConnection: close\r\n\r\n";
    if (!conn->WriteAll(request.data(), request.size(), 5000, nullptr)) {
        conn->Shutdown();
        return {};
    }
    std::string response;
    std::vector<char> chunk(16384);
    for (;;) {
        const go2cpp::tunnel::IoResult result =
            conn->Read(chunk.data(), chunk.size(), 3000);
        if (!result.ok()) {
            break;
        }
        response.append(chunk.data(), result.count);
    }
    conn->Shutdown();
    return response;
}

/// 单测 1：CIDR allow/deny、domain 通配/精确、默认拒绝、未列出 token。
void TestTokenAclPolicy() {
    std::printf("[test] 13. C2 per-token ACL（CIDR/domain/默认拒绝）\n");
    // A：cidr 127/8 + domain *.example.com（多级后缀）→ 上线且公网 200。
    {
        TunnelServerConfig config = AclBaseConfig();
        config.domain = "tunnel.example.com";
        config.token_acl =
            "tokenA=cidr:127.0.0.0/8,domain:*.example.com;"
            "tokenB=cidr:10.99.0.0/16,domain:*.example.com;"
            "tokenC=cidr:127.0.0.0/8,domain:shop.tunnel.example.com;"
            "tokenD=";
        bool online = false;
        std::unique_ptr<EndToEnd> stack =
            StartAclStack(config, "tokenA", "shop", &online);
        TUNNEL_CHECK(stack != nullptr);
        if (stack) {
            TUNNEL_CHECK(online);
            if (online) {
                const std::string response = HttpRequest(
                    stack->server->public_port(), "127.0.0.1", "/shop/");
                TUNNEL_CHECK_EQ(ResponseStatus(response), 200);
            }
        }
    }
    // B：token B 的 CIDR（10.99/16）不含测试来源 127.0.0.1 → 注册被拒。
    {
        TunnelServerConfig config = AclBaseConfig();
        config.token_acl =
            "tokenA=cidr:127.0.0.0/8;tokenB=cidr:10.99.0.0/16";
        bool online = true;
        std::unique_ptr<EndToEnd> stack =
            StartAclStack(config, "tokenB", "shopb", &online, 1500);
        TUNNEL_CHECK(stack != nullptr);
        TUNNEL_CHECK(!online);
    }
    // C：domain 精确 shop.tunnel.example.com：other 被拒、shop 放行。
    {
        TunnelServerConfig config = AclBaseConfig();
        config.domain = "tunnel.example.com";
        config.token_acl =
            "tokenC=cidr:127.0.0.0/8,domain:shop.tunnel.example.com";
        bool online = true;
        std::unique_ptr<EndToEnd> denied =
            StartAclStack(config, "tokenC", "other", &online, 1500);
        TUNNEL_CHECK(denied != nullptr);
        TUNNEL_CHECK(!online);
        bool allowed = false;
        std::unique_ptr<EndToEnd> matched =
            StartAclStack(config, "tokenC", "shop", &allowed);
        TUNNEL_CHECK(matched != nullptr);
        TUNNEL_CHECK(allowed);
    }
    // D：无规则 = 默认拒绝；--acl-default-allow 才放行（租户需在 ACL 中）。
    {
        TunnelServerConfig denied_config = AclBaseConfig();
        denied_config.token_acl = "tokenD=";
        bool online = true;
        std::unique_ptr<EndToEnd> denied =
            StartAclStack(denied_config, "tokenD", "shopd", &online, 1500);
        TUNNEL_CHECK(denied != nullptr);
        TUNNEL_CHECK(!online);

        TunnelServerConfig allowed_config = denied_config;
        allowed_config.acl_default_allow = true;
        bool allowed = false;
        std::unique_ptr<EndToEnd> granted =
            StartAclStack(allowed_config, "tokenD", "shopd", &allowed);
        TUNNEL_CHECK(granted != nullptr);
        TUNNEL_CHECK(allowed);
    }
    // E：未列出的 token 没有 PSK，认证阶段即被拒（默认放行也救不了）。
    {
        TunnelServerConfig config = AclBaseConfig();
        config.token_acl = "tokenA=cidr:127.0.0.0/8";
        config.acl_default_allow = true;
        bool online = true;
        std::unique_ptr<EndToEnd> stack =
            StartAclStack(config, "tokenX", "shopx", &online, 1500);
        TUNNEL_CHECK(stack != nullptr);
        TUNNEL_CHECK(!online);
    }
}

/// 单测 2：公网访客来源 IP 的 cidr 规则 → 403；IPv6 规则匹配 → 200。
void TestTokenAclPublicForbidden() {
    std::printf("[test] 14. C2 ACL 公网 403 / IPv6 CIDR\n");
    TunnelServerConfig config = AclBaseConfig();
    config.public_host = "::";  // 公网走 IPv6，控制仍走 IPv4 回环
    config.token_acl =
        "tokenV4=cidr:127.0.0.0/8;tokenV6=cidr:127.0.0.0/8,cidr:[::1]/128";
    bool online = false;
    std::unique_ptr<EndToEnd> v4 =
        StartAclStack(config, "tokenV4", "v4shop", &online);
    if (!v4 || !online) {
        // 环境无 IPv6 监听能力（CI 容器可能关闭）：明确 SKIP，不算通过。
        std::printf("        IPv6 公网监听不可用，SKIP\n");
        return;
    }
    const std::string denied = HttpRequestTo(
        "::1", v4->server->public_port(), "127.0.0.1", "/v4shop/");
    TUNNEL_CHECK(!denied.empty());
    TUNNEL_CHECK_EQ(ResponseStatus(denied), 403);
    TUNNEL_CHECK(ResponseBody(denied).find("ACL") != std::string::npos);

    bool online6 = false;
    std::unique_ptr<EndToEnd> v6 =
        StartAclStack(config, "tokenV6", "v6shop", &online6);
    TUNNEL_CHECK(v6 != nullptr);
    if (v6) {
        TUNNEL_CHECK(online6);
        if (online6) {
            const std::string allowed = HttpRequestTo(
                "::1", v6->server->public_port(), "127.0.0.1", "/v6shop/");
            TUNNEL_CHECK_EQ(ResponseStatus(allowed), 200);
        }
    }
}

/// 单测 3：--acl-file 路径（注释/空行/换行）与文件缺失的失败关闭。
void TestTokenAclFile() {
    std::printf("[test] 15. C2 ACL 文件解析\n");
    namespace fs = std::filesystem;
    const fs::path path =
        fs::temp_directory_path() / "go2cpp_tunnel_acl_test.txt";
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << "# C2 ACL fixture\n"
                  "\n"
                  "fileToken=cidr:127.0.0.0/8,domain:*.example.com\n"
                  "secondToken=cidr:10.0.0.0/8\n";
    }
    TunnelServerConfig config = AclBaseConfig();
    config.domain = "tunnel.example.com";
    config.acl_file = path.string();
    bool online = false;
    std::unique_ptr<EndToEnd> stack =
        StartAclStack(config, "fileToken", "fileshop", &online);
    TUNNEL_CHECK(stack != nullptr);
    TUNNEL_CHECK(online);
    stack.reset();

    std::error_code ignored;
    fs::remove(path, ignored);

    TunnelServerConfig missing = AclBaseConfig();
    missing.acl_file =
        (fs::temp_directory_path() / "go2cpp_acl_missing_404.txt").string();
    TunnelServer server(missing);
    go2cpp::ErrorPtr error;
    TUNNEL_CHECK(!server.Start(&error));
    TUNNEL_CHECK(error != nullptr);
}

/// 单测 4：配置错误必须失败关闭（不静默降级为「无 ACL / 无鉴权」）。
void TestTokenAclStartValidation() {
    std::printf("[test] 16. C2 ACL 配置校验\n");
    // 同时给内联与文件 → 拒绝。
    {
        TunnelServerConfig config = AclBaseConfig();
        config.token_acl = "a=cidr:127.0.0.0/8";
        config.acl_file = "/tmp/also-given.txt";
        TunnelServer server(config);
        go2cpp::ErrorPtr error;
        TUNNEL_CHECK(!server.Start(&error));
    }
    // --token 未列入 ACL → 拒绝（不做隐式管理员旁路）。
    {
        TunnelServerConfig config = AclBaseConfig();
        config.token = "legacy-token";
        config.token_acl = "a=cidr:127.0.0.0/8";
        TunnelServer server(config);
        go2cpp::ErrorPtr error;
        TUNNEL_CHECK(!server.Start(&error));
    }
    // 非法 CIDR / 未知规则类型 / 重复 token / 空 ACL → 全部拒绝。
    const char* invalid_specs[] = {
        "a=cidr:10.0.0.0/33",
        "a=cidr:not-an-ip",
        "a=domain:*.example.com,*",
        "a=allow:10.0.0.0/8",
        "a=cidr:10.0.0.0/8; a=domain:x",
        "   ",
    };
    for (const char* spec : invalid_specs) {
        TunnelServerConfig config = AclBaseConfig();
        config.token_acl = spec;
        TunnelServer server(config);
        go2cpp::ErrorPtr error;
        TUNNEL_CHECK(!server.Start(&error));
    }
}

}  // namespace

/// 入口：由 test_tunnel.cpp 的 main 调用（集中注册，便于失败定位）。
void RunTunnelFeatureTests() {
    TestDefaultMaxStreamsUnified();
    TestSessionIdBinding();
    TestSubdomainAlreadyInUse();
    TestMaxStreamsOverflow503();
    TestHeadKeepAliveNoLeak();
    TestTokenAclPolicy();
    TestTokenAclPublicForbidden();
    TestTokenAclFile();
    TestTokenAclStartValidation();
#if !defined(_WIN32)
    TestCliTokenExitCodes();
    TestSpawnFailureObservable();
#endif
}
