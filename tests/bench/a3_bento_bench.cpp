/**
 * @file a3_bento_bench.cpp
 * @brief bento 模块 A3 基准：HTTP 小包吞吐（对 nginx）、WS echo（对 HTTP 路径）、
 *        通用帧编解码（对 protobuf）。
 *
 * @details A3 要求六项可复现证据：5 轮中位 + CV、绑核、同窗口 A/B、工业对照、
 *          RSS/数据量比、指令数。本基准只读使用生产库，不改任何实现；子命令：
 *
 *   ./a3_bento_bench --serve <port> [--bufio]        # bento HttpServer 1 KB 响应
 *   ./a3_bento_bench --serve-ws <port>               # bento WsServer 1 KB echo
 *   ./a3_bento_bench --client <portA> <portB> [--rounds N] [--reqs N] [--path P]
 *                                                    # 同窗口 A/B（默认 bento vs nginx）
 *   ./a3_bento_bench --client-ab <httpPort> <wsPort> [--rounds N] [--ops N]
 *                                                    # 不同路径 A/B（HTTP vs WS，1 KB 往返）
 *   ./a3_bento_bench --frame [--rounds N] [--iters N]
 *                                                    # 帧编解码（bento Frame vs protobuf）
 *
 * 输出为逐行可解析文本（HTTP / HTTP_SUMMARY / PATH_AB / FRAME 前缀），中位与 CV
 * 由本程序在末尾打印。时间口径为 steady_clock；服务端只测吞吐，客户端同进程内
 * 按轮交替两个实现（A/B、B/A…），消除机器漂移。
 *
 * @note protobuf 对照只在配置阶段找到 libprotobuf 时编译（GO2CPP_A3_BENTO_WITH_PROTOBUF）；
 *       未找到时 --frame 只测 bento，并在输出中标注 no_protobuf。
 * @note 不注册 ctest：计时基准受机器负载影响，由报告给出完整运行命令。
 * @author go2cpp A3 bench
 * @date 2026-11-14
 * @copyright MIT License
 */

// include 顺序有语义：http_server.hpp / ws_server.hpp 内部写的是 `net::Socket`，
// 在 namespace go2cpp::bento 里做非限定查找。只要 `go2cpp::bento::net` 尚未
// 声明，它就解析到 `go2cpp::net`；先 include frame.hpp 会先把 bento::net 引入，
// 于是这两个头文件里的 net:: 全部变成 bento::net 而编译失败。因此 frame.hpp
// 必须放在最后。
#include "go2cpp/bento/net/http_server.hpp"
#include "go2cpp/bento/net/ws_server.hpp"
#include "go2cpp/bento/net/frame.hpp"
#include "go2cpp/network/socket.hpp"
#include "go2cpp/network/websocket.hpp"

#ifdef GO2CPP_A3_BENTO_WITH_PROTOBUF
#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/io/zero_copy_stream_impl_lite.h>
#endif

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(__GNUC__) || defined(__clang__)
// 仅用于 callgrind 取独立符号（否则内联进 FrameMain，无法分离 Ir）；
// 对计时口径无影响：函数体不变，只是不内联。
#define A3_BENCH_NOINLINE __attribute__((noinline))
#else
#define A3_BENCH_NOINLINE
#endif

namespace {

using Clock = std::chrono::steady_clock;
using go2cpp::bento::HttpServer;
using go2cpp::bento::HttpServerConfig;
using go2cpp::bento::WsConnection;
using go2cpp::bento::WsServer;
using go2cpp::bento::WsServerConfig;
using go2cpp::http::Response;
using go2cpp::http::Status;
using go2cpp::net::DialTCP;
using go2cpp::net::IPv4Address;
using go2cpp::net::Socket;
using go2cpp::net::WebSocket;
using go2cpp::net::WebSocketConfig;
using go2cpp::net::WebSocketMessage;
using go2cpp::net::WebSocketOpcode;

constexpr long kDefaultReqs = 8000;
constexpr long kDefaultOps = 8000;
constexpr long kDefaultIters = 200000;
constexpr std::size_t kPayloadBytes = 1024;

/// 停止标记：SIGINT/SIGTERM 置位，服务端主循环据此退出（只写 sig_atomic_t）。
volatile std::sig_atomic_t g_stop = 0;

void HandleStopSignal(int) { g_stop = 1; }

// ---------------------------------------------------------------- 统计

struct Summary {
    double median = 0.0;
    double mean = 0.0;
    double cv = 0.0;
    double min = 0.0;
    double max = 0.0;
};

Summary Summarize(std::vector<double> values) {
    Summary out;
    if (values.empty()) {
        return out;
    }
    std::sort(values.begin(), values.end());
    const std::size_t n = values.size();
    out.median = (n % 2 == 1) ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
    out.min = values.front();
    out.max = values.back();
    double sum = 0.0;
    for (double v : values) {
        sum += v;
    }
    out.mean = sum / static_cast<double>(n);
    double var = 0.0;
    for (double v : values) {
        const double d = v - out.mean;
        var += d * d;
    }
    var /= static_cast<double>(n);
    out.cv = (out.mean == 0.0) ? 0.0 : std::sqrt(var) / out.mean * 100.0;
    return out;
}

unsigned long long PeakRssKb() {
    FILE* f = std::fopen("/proc/self/status", "r");
    if (f == nullptr) {
        return 0;
    }
    char line[256];
    unsigned long long kb = 0;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::strncmp(line, "VmHWM:", 6) == 0) {
            (void)std::sscanf(line + 6, "%llu", &kb);
            break;
        }
    }
    std::fclose(f);
    return kb;
}

/// 读 `/proc/self/smaps_rollup` 的 Rss（A3 要求的 RSS 口径）。
unsigned long long SmapsRssKb() {
    FILE* f = std::fopen("/proc/self/smaps_rollup", "r");
    if (f == nullptr) {
        return 0;
    }
    char line[256];
    unsigned long long kb = 0;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::strncmp(line, "Rss:", 4) == 0) {
            (void)std::sscanf(line + 4, "%llu", &kb);
            break;
        }
    }
    std::fclose(f);
    return kb;
}

// ---------------------------------------------------------------- HTTP 客户端

int ConnectTo(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    int one = 1;
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    (void)::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

/// 解除服务端 accept socket 的 Nagle 抑制（Linux 默认延迟 ACK 40 ms）。
void SetQuickAck(int fd) {
    int one = 1;
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_QUICKACK, &one, sizeof(one));
}

std::size_t FindHeader(const std::string& text, const char* name) {
    const std::size_t name_len = std::strlen(name);
    if (text.size() < name_len) {
        return std::string::npos;
    }
    for (std::size_t i = 0; i + name_len <= text.size(); ++i) {
        std::size_t k = 0;
        for (; k < name_len; ++k) {
            char a = text[i + k];
            char b = name[k];
            if (a >= 'A' && a <= 'Z') {
                a = static_cast<char>(a - 'A' + 'a');
            }
            if (b >= 'A' && b <= 'Z') {
                b = static_cast<char>(b - 'A' + 'a');
            }
            if (a != b) {
                break;
            }
        }
        if (k == name_len) {
            return i;
        }
    }
    return std::string::npos;
}

/// 读完整的一条 HTTP 响应（按 Content-Length 定界）；返回 false 表示连接断了。
bool ReadResponse(int fd, std::string* carry, unsigned long long* bytes) {
    char buf[65536];
    std::size_t head = carry->find("\r\n\r\n");
    while (head == std::string::npos) {
        SetQuickAck(fd);
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            return false;
        }
        carry->append(buf, static_cast<std::size_t>(n));
        *bytes += static_cast<unsigned long long>(n);
        head = carry->find("\r\n\r\n");
    }
    std::size_t body = 0;
    const std::size_t cl = FindHeader(*carry, "content-length:");
    if (cl != std::string::npos) {
        body = std::strtoul(carry->c_str() + cl + 15, nullptr, 10);
    }
    const std::size_t total = head + 4 + body;
    while (carry->size() < total) {
        SetQuickAck(fd);
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            return false;
        }
        carry->append(buf, static_cast<std::size_t>(n));
        *bytes += static_cast<unsigned long long>(n);
    }
    carry->erase(0, total);
    return true;
}

struct ClientResult {
    bool ok = false;
    double seconds = 0.0;
    long completed = 0;
    unsigned long long bytes = 0;
};

ClientResult RunHttpClient(std::uint16_t port, long reqs, const std::string& path) {
    ClientResult result;
    const std::string request =
        "GET " + path + " HTTP/1.1\r\nHost: a3bench\r\nConnection: keep-alive\r\n\r\n";
    std::string carry;
    carry.reserve(64 * 1024);
    int fd = ConnectTo(port);
    if (fd < 0) {
        return result;
    }
    const auto t0 = Clock::now();
    for (long i = 0; i < reqs; ++i) {
        bool ok = false;
        for (int attempt = 0; attempt < 2 && !ok; ++attempt) {
            const ssize_t sent = ::send(fd, request.data(), request.size(), MSG_NOSIGNAL);
            if (sent != static_cast<ssize_t>(request.size())) {
                ::close(fd);
                fd = ConnectTo(port);
                if (fd < 0) {
                    result.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
                    return result;
                }
                continue;
            }
            ok = ReadResponse(fd, &carry, &result.bytes);
            if (!ok) {
                ::close(fd);
                fd = ConnectTo(port);
                if (fd < 0) {
                    result.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
                    return result;
                }
            }
        }
        if (!ok) {
            break;
        }
        ++result.completed;
    }
    result.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
    ::close(fd);
    result.ok = result.completed > 0;
    return result;
}

// ---------------------------------------------------------------- WS 客户端

void SetNoDelay(const Socket::Ptr& socket) {
    if (!socket) {
        return;
    }
    int one = 1;
    (void)socket->set_option(IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}

/// 一条已完成握手的 WS 客户端连接；读前设 TCP_QUICKACK 解除服务端 Nagle 抑制。
class WsEchoClient {
public:
    bool Connect(std::uint16_t port, int timeout_ms = 5000) {
        m_socket = DialTCP("127.0.0.1", port, std::chrono::milliseconds(timeout_ms));
        if (!m_socket) {
            return false;
        }
        SetNoDelay(m_socket);
        (void)m_socket->set_recv_timeout(std::chrono::milliseconds(timeout_ms));
        (void)m_socket->set_send_timeout(std::chrono::milliseconds(timeout_ms));
        WebSocketConfig config;
        config.io_timeout = std::chrono::milliseconds(timeout_ms);
        m_ws = WebSocket::Connect(m_socket, "127.0.0.1:" + std::to_string(port), "/echo", config,
                                  nullptr);
        return static_cast<bool>(m_ws);
    }

    bool Echo(std::string_view payload, std::string* echoed) {
        if (!m_ws || !m_ws->send_binary(payload).ok()) {
            return false;
        }
        int one = 1;
        (void)m_socket->set_option(IPPROTO_TCP, TCP_QUICKACK, &one, sizeof(one));
        WebSocketMessage message;
        if (!m_ws->read_message(message).ok()) {
            return false;
        }
        *echoed = std::move(message.payload);
        return true;
    }

    void Close() {
        if (m_ws) {
            (void)m_ws->close(1000);
            m_ws.reset();
        }
        if (m_socket) {
            (void)m_socket->close();
            m_socket.reset();
        }
    }

    ~WsEchoClient() { Close(); }

private:
    Socket::Ptr m_socket;
    WebSocket::Ptr m_ws;
};

struct WsResult {
    bool ok = false;
    double seconds = 0.0;
    long completed = 0;
    unsigned long long bytes = 0;
};

WsResult RunWsClient(std::uint16_t port, long msgs, const std::string& payload) {
    WsResult result;
    WsEchoClient client;
    if (!client.Connect(port)) {
        return result;
    }
    std::string echoed;
    const auto t0 = Clock::now();
    for (long i = 0; i < msgs; ++i) {
        if (!client.Echo(payload, &echoed)) {
            break;
        }
        result.bytes += echoed.size();
        ++result.completed;
    }
    result.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
    client.Close();
    result.ok = result.completed > 0;
    return result;
}

// ---------------------------------------------------------------- 服务端

int ServeHttpMain(std::uint16_t port, bool use_bufio) {
    static const std::string kBody(kPayloadBytes, 'x');
    HttpServer server;
    HttpServerConfig config;
    config.worker_threads = 1;
    config.max_requests_per_connection = 1000000;
    config.use_bufio = use_bufio;
    server.OnRequest([](const go2cpp::http::Request&) {
        Response response;
        response.status = Status::OK;
        response.header.set("Content-Type", "application/octet-stream");
        response.body = kBody;
        return response;
    });
    const auto listened = server.Listen(std::string("127.0.0.1"), port, config);
    if (!listened.ok()) {
        std::fprintf(stderr, "serve: Listen failed: %s\n", listened.message.c_str());
        return 2;
    }
    const auto started = server.Start();
    if (!started.ok()) {
        std::fprintf(stderr, "serve: Start failed: %s\n", started.message.c_str());
        return 2;
    }
    std::printf("HTTP_READY pid=%d port=%u mode=%s body_bytes=%zu worker_threads=%zu\n",
                static_cast<int>(getpid()), static_cast<unsigned>(server.Port()),
                use_bufio ? "bufio" : "direct", kPayloadBytes, config.worker_threads);
    std::fflush(stdout);
    while (g_stop == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    server.Stop();
    std::printf("HTTP_STOPPED rss_kb=%llu\n", SmapsRssKb());
    return 0;
}

int ServeWsMain(std::uint16_t port) {
    WsServer server;
    WsServerConfig config;
    config.worker_threads = 1;
    server.OnMessage([](const WsConnection::Ptr& connection,
                        const WebSocketMessage& message) {
        if (message.opcode == WebSocketOpcode::Binary) {
            (void)connection->SendBinary(message.payload);
        } else {
            (void)connection->SendText(message.payload);
        }
    });
    const auto listened = server.Listen(std::string("127.0.0.1"), port, config);
    if (!listened.ok()) {
        std::fprintf(stderr, "serve-ws: Listen failed: %s\n", listened.message.c_str());
        return 2;
    }
    const auto started = server.Start();
    if (!started.ok()) {
        std::fprintf(stderr, "serve-ws: Start failed: %s\n", started.message.c_str());
        return 2;
    }
    std::printf("WS_READY pid=%d port=%u worker_threads=%zu\n", static_cast<int>(getpid()),
                static_cast<unsigned>(server.Port()), config.worker_threads);
    std::fflush(stdout);
    while (g_stop == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    server.Stop();
    std::printf("WS_STOPPED rss_kb=%llu\n", SmapsRssKb());
    return 0;
}

// ---------------------------------------------------------------- HTTP 同窗口 A/B

int HttpClientMain(std::uint16_t port_a, std::uint16_t port_b, long reqs, int rounds,
                   const std::string& path, const char* label_a, const char* label_b) {
    const std::uint16_t ports[2] = {port_a, port_b};
    const char* names[2] = {label_a, label_b};
    for (int k = 0; k < 2; ++k) {
        (void)RunHttpClient(ports[k], 2000, path);  // 预热，不进统计
    }
    std::vector<double> rps[2];
    std::vector<unsigned long long> bytes[2];
    for (int r = 0; r < rounds; ++r) {
        const int order[2] = {(r % 2 == 0) ? 0 : 1, (r % 2 == 0) ? 1 : 0};
        for (int k = 0; k < 2; ++k) {
            const int impl = order[k];
            const ClientResult res = RunHttpClient(ports[impl], reqs, path);
            if (!res.ok || res.seconds <= 0.0) {
                std::printf("HTTP round=%d impl=%s ERROR\n", r + 1, names[impl]);
                continue;
            }
            const double rate = static_cast<double>(res.completed) / res.seconds;
            rps[impl].push_back(rate);
            bytes[impl].push_back(res.bytes / static_cast<unsigned long long>(res.completed));
            std::printf("HTTP round=%d impl=%s reqs=%ld ms=%.3f rps=%.2f bytes_per_req=%llu\n",
                        r + 1, names[impl], res.completed, res.seconds * 1e3, rate,
                        bytes[impl].back());
            std::fflush(stdout);
        }
    }
    for (int k = 0; k < 2; ++k) {
        const Summary s = Summarize(rps[k]);
        const double bpr = bytes[k].empty() ? 0.0 : static_cast<double>(bytes[k].front());
        std::printf("HTTP_SUMMARY impl=%s rounds=%zu median_rps=%.2f cv_pct=%.3f min=%.2f "
                    "max=%.2f bytes_per_req=%.0f median_us_per_req=%.3f\n",
                    names[k], rps[k].size(), s.median, s.cv, s.min, s.max, bpr,
                    s.median > 0.0 ? 1e6 / s.median : 0.0);
    }
    if (rps[0].size() == rps[1].size() && !rps[0].empty()) {
        const Summary a = Summarize(rps[0]);
        const Summary b = Summarize(rps[1]);
        std::printf("HTTP_RATIO %s_over_%s=%.4f (中位 rps 比) us_ratio=%.4f\n", label_a, label_b,
                    a.median / b.median, b.median / a.median);
    }
    std::printf("CLIENT_META vmhwm_kb=%llu smaps_rss_kb=%llu\n", PeakRssKb(), SmapsRssKb());
    return 0;
}

// ---------------------------------------------------------------- 不同路径 A/B（HTTP vs WS）

int PathAbMain(std::uint16_t http_port, std::uint16_t ws_port, long ops, int rounds) {
    const std::string payload(kPayloadBytes, 'a');
    const std::string path = "/hello";
    std::vector<double> http_ns;
    std::vector<double> ws_ns;
    for (int r = 0; r < rounds; ++r) {
        const bool http_first = (r % 2 == 0);
        for (int k = 0; k < 2; ++k) {
            const bool do_http = (k == 0) ? http_first : !http_first;
            if (do_http) {
                const ClientResult res = RunHttpClient(http_port, ops, path);
                if (!res.ok || res.seconds <= 0.0) {
                    std::printf("PATH_AB round=%d impl=http ERROR\n", r + 1);
                    continue;
                }
                const double ns =
                    res.seconds * 1e9 / static_cast<double>(res.completed);
                http_ns.push_back(ns);
                std::printf("PATH_AB round=%d impl=http ops=%ld ms=%.3f ns_per_op=%.2f "
                            "bytes_per_req=%llu\n",
                            r + 1, res.completed, res.seconds * 1e3, ns,
                            res.bytes / static_cast<unsigned long long>(res.completed));
            } else {
                const WsResult res = RunWsClient(ws_port, ops, payload);
                if (!res.ok || res.seconds <= 0.0) {
                    std::printf("PATH_AB round=%d impl=ws ERROR\n", r + 1);
                    continue;
                }
                const double ns = res.seconds * 1e9 / static_cast<double>(res.completed);
                ws_ns.push_back(ns);
                std::printf("PATH_AB round=%d impl=ws ops=%ld ms=%.3f ns_per_op=%.2f "
                            "bytes_per_msg=%llu\n",
                            r + 1, res.completed, res.seconds * 1e3, ns,
                            res.bytes / static_cast<unsigned long long>(res.completed));
            }
            std::fflush(stdout);
        }
    }
    const Summary http = Summarize(http_ns);
    const Summary ws = Summarize(ws_ns);
    std::printf("PATH_AB_SUMMARY impl=http rounds=%zu median_ns=%.2f cv_pct=%.3f min=%.2f "
                "max=%.2f\n",
                http_ns.size(), http.median, http.cv, http.min, http.max);
    std::printf("PATH_AB_SUMMARY impl=ws rounds=%zu median_ns=%.2f cv_pct=%.3f min=%.2f "
                "max=%.2f\n",
                ws_ns.size(), ws.median, ws.cv, ws.min, ws.max);
    if (http.median > 0.0 && ws.median > 0.0) {
        std::printf("PATH_AB_RATIO ws_over_http=%.4f\n", ws.median / http.median);
    }
    std::printf("CLIENT_META vmhwm_kb=%llu smaps_rss_kb=%llu\n", PeakRssKb(), SmapsRssKb());
    return 0;
}

// ---------------------------------------------------------------- 帧编解码

#ifdef GO2CPP_A3_BENTO_WITH_PROTOBUF
namespace pbio = google::protobuf::io;

/// 用 protobuf 官方 CodedStream 编码一条 `bytes` 字段（field 1, wire type 2）。
A3_BENCH_NOINLINE std::size_t ProtobufEncode(const std::string& payload, std::string* out) {
    pbio::ArrayOutputStream stream(out->data(), static_cast<int>(out->size()));
    pbio::CodedOutputStream coded(&stream);
    coded.WriteVarint32((1u << 3) | 2u);
    coded.WriteVarint32(static_cast<std::uint32_t>(payload.size()));
    coded.WriteRaw(payload.data(), static_cast<int>(payload.size()));
    coded.Trim();
    return static_cast<std::size_t>(coded.ByteCount());
}

A3_BENCH_NOINLINE bool ProtobufDecode(const char* data, std::size_t size, std::string* payload) {
    pbio::ArrayInputStream stream(data, static_cast<int>(size));
    pbio::CodedInputStream coded(&stream);
    std::uint32_t tag = 0;
    std::uint32_t length = 0;
    if (!coded.ReadVarint32(&tag) || !coded.ReadVarint32(&length)) {
        return false;
    }
    if (length > payload->size()) {
        payload->resize(length);
    }
    return coded.ReadRaw(length == 0 ? nullptr : &(*payload)[0], static_cast<int>(length));
}
#endif

int FrameMain(long iters, int rounds) {
    go2cpp::bento::net::Frame frame;
    frame.type = 7;
    frame.flags = 0;
    frame.payload.assign(kPayloadBytes, 'a');
    std::vector<std::uint8_t> wire(go2cpp::bento::net::kMaxEncodedFrameBytes);
    std::string proto_payload(kPayloadBytes, 'a');
#ifdef GO2CPP_A3_BENTO_WITH_PROTOBUF
    std::string proto_wire;
    proto_wire.resize(kPayloadBytes + 32);
    std::size_t proto_wire_bytes = 0;
#endif
    (void)proto_payload;

    std::vector<double> bento_enc;
    std::vector<double> bento_dec;
    std::vector<double> proto_enc;
    std::vector<double> proto_dec;
    unsigned long long sink = 0;

    for (int r = 0; r < rounds; ++r) {
        const bool bento_first = (r % 2 == 0);
        for (int k = 0; k < 2; ++k) {
            const bool do_bento = (k == 0) ? bento_first : !bento_first;
            if (do_bento) {
                {
                    const auto t0 = Clock::now();
                    for (long i = 0; i < iters; ++i) {
                        std::size_t written = 0;
                        if (!go2cpp::bento::net::EncodeInto(frame, wire.data(), wire.size(),
                                                            &written)) {
                            sink += 1;
                        }
                    }
                    const double ns =
                        std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                        static_cast<double>(iters);
                    bento_enc.push_back(ns);
                    std::printf("FRAME round=%d impl=bento op=encode iters=%ld ns_per_op=%.2f "
                                "wire_bytes=%zu\n",
                                r + 1, iters, ns, frame.payload.size() + 20);
                }
                {
                    std::size_t written = 0;
                    (void)go2cpp::bento::net::EncodeInto(frame, wire.data(), wire.size(), &written);
                    const auto t0 = Clock::now();
                    for (long i = 0; i < iters; ++i) {
                        go2cpp::bento::net::FrameView view;
                        const auto status = go2cpp::bento::net::DecodeView(wire.data(), written,
                                                                           &view, nullptr);
                        if (status == go2cpp::bento::net::FrameStatus::kOk) {
                            sink += view.size();
                        }
                    }
                    const double ns =
                        std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                        static_cast<double>(iters);
                    bento_dec.push_back(ns);
                    std::printf("FRAME round=%d impl=bento op=decode iters=%ld ns_per_op=%.2f\n",
                                r + 1, iters, ns);
                }
            } else {
#ifdef GO2CPP_A3_BENTO_WITH_PROTOBUF
                {
                    const auto t0 = Clock::now();
                    for (long i = 0; i < iters; ++i) {
                        sink += ProtobufEncode(proto_payload, &proto_wire);
                    }
                    const double ns =
                        std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                        static_cast<double>(iters);
                    proto_enc.push_back(ns);
                    proto_wire_bytes = ProtobufEncode(proto_payload, &proto_wire);
                    std::printf("FRAME round=%d impl=protobuf op=encode iters=%ld ns_per_op=%.2f "
                                "wire_bytes=%zu\n",
                                r + 1, iters, ns, proto_wire_bytes);
                }
                {
                    const std::size_t wire_bytes = ProtobufEncode(proto_payload, &proto_wire);
                    std::string decoded;
                    decoded.resize(kPayloadBytes);
                    const auto t0 = Clock::now();
                    for (long i = 0; i < iters; ++i) {
                        if (ProtobufDecode(proto_wire.data(), wire_bytes, &decoded)) {
                            sink += decoded.size();
                        }
                    }
                    const double ns =
                        std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                        static_cast<double>(iters);
                    proto_dec.push_back(ns);
                    std::printf("FRAME round=%d impl=protobuf op=decode iters=%ld ns_per_op=%.2f\n",
                                r + 1, iters, ns);
                }
#else
                std::printf("FRAME round=%d impl=protobuf op=skipped reason=no_libprotobuf\n", r + 1);
#endif
            }
            std::fflush(stdout);
        }
    }

    const Summary be = Summarize(bento_enc);
    const Summary bd = Summarize(bento_dec);
    std::printf("FRAME_SUMMARY impl=bento op=encode median_ns=%.2f cv_pct=%.3f\n", be.median,
                be.cv);
    std::printf("FRAME_SUMMARY impl=bento op=decode median_ns=%.2f cv_pct=%.3f\n", bd.median,
                bd.cv);
#ifdef GO2CPP_A3_BENTO_WITH_PROTOBUF
    const Summary pe = Summarize(proto_enc);
    const Summary pd = Summarize(proto_dec);
    std::printf("FRAME_SUMMARY impl=protobuf op=encode median_ns=%.2f cv_pct=%.3f\n", pe.median,
                pe.cv);
    std::printf("FRAME_SUMMARY impl=protobuf op=decode median_ns=%.2f cv_pct=%.3f\n", pd.median,
                pd.cv);
    if (pe.median > 0.0 && pd.median > 0.0) {
        std::printf("FRAME_RATIO bento_over_protobuf encode=%.4f decode=%.4f\n",
                    be.median / pe.median, bd.median / pd.median);
    }
    std::printf("FRAME_WIRE bento_bytes=%zu protobuf_bytes=%zu\n",
                frame.payload.size() + go2cpp::bento::net::kGenericFrameHeaderBytes,
                proto_wire_bytes);
#else
    std::printf("FRAME_WIRE bento_bytes=%zu protobuf_bytes=0 note=no_libprotobuf\n",
                frame.payload.size() + 20);
#endif
    std::printf("FRAME_META sink=%llu rss_kb=%llu\n", sink, SmapsRssKb());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::signal(SIGINT, HandleStopSignal);
    std::signal(SIGTERM, HandleStopSignal);
    if (argc < 2) {
        std::fprintf(stderr,
                     "usage: %s --serve <port> [--bufio] | --serve-ws <port> | "
                     "--client <portA> <portB> [--rounds N] [--reqs N] [--path P] "
                     "[--label-a X] [--label-b Y] | --client-ab <httpPort> <wsPort> "
                     "[--rounds N] [--ops N] | --frame [--rounds N] [--iters N]\n",
                     argv[0]);
        return 2;
    }
    const char* mode = argv[1];
    if (std::strcmp(mode, "--serve") == 0 && argc >= 3) {
        bool bufio = false;
        for (int i = 3; i < argc; ++i) {
            if (std::strcmp(argv[i], "--bufio") == 0) {
                bufio = true;
            }
        }
        return ServeHttpMain(static_cast<std::uint16_t>(std::strtoul(argv[2], nullptr, 10)),
                             bufio);
    }
    if (std::strcmp(mode, "--serve-ws") == 0 && argc >= 3) {
        return ServeWsMain(static_cast<std::uint16_t>(std::strtoul(argv[2], nullptr, 10)));
    }
    if (std::strcmp(mode, "--client") == 0 && argc >= 4) {
        long reqs = kDefaultReqs;
        int rounds = 5;
        std::string path = "/hello";
        const char* label_a = "bento";
        const char* label_b = "nginx";
        for (int i = 4; i < argc; ++i) {
            if (std::strcmp(argv[i], "--reqs") == 0 && i + 1 < argc) {
                reqs = std::strtol(argv[++i], nullptr, 10);
            } else if (std::strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) {
                rounds = static_cast<int>(std::strtol(argv[++i], nullptr, 10));
            } else if (std::strcmp(argv[i], "--path") == 0 && i + 1 < argc) {
                path = argv[++i];
            } else if (std::strcmp(argv[i], "--label-a") == 0 && i + 1 < argc) {
                label_a = argv[++i];
            } else if (std::strcmp(argv[i], "--label-b") == 0 && i + 1 < argc) {
                label_b = argv[++i];
            }
        }
        return HttpClientMain(static_cast<std::uint16_t>(std::strtoul(argv[2], nullptr, 10)),
                              static_cast<std::uint16_t>(std::strtoul(argv[3], nullptr, 10)), reqs,
                              rounds, path, label_a, label_b);
    }
    if (std::strcmp(mode, "--client-ab") == 0 && argc >= 4) {
        long ops = kDefaultOps;
        int rounds = 5;
        for (int i = 4; i < argc; ++i) {
            if (std::strcmp(argv[i], "--ops") == 0 && i + 1 < argc) {
                ops = std::strtol(argv[++i], nullptr, 10);
            } else if (std::strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) {
                rounds = static_cast<int>(std::strtol(argv[++i], nullptr, 10));
            }
        }
        return PathAbMain(static_cast<std::uint16_t>(std::strtoul(argv[2], nullptr, 10)),
                          static_cast<std::uint16_t>(std::strtoul(argv[3], nullptr, 10)), ops,
                          rounds);
    }
    if (std::strcmp(mode, "--frame") == 0) {
        long iters = kDefaultIters;
        int rounds = 5;
        for (int i = 2; i < argc; ++i) {
            if (std::strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
                iters = std::strtol(argv[++i], nullptr, 10);
            } else if (std::strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) {
                rounds = static_cast<int>(std::strtol(argv[++i], nullptr, 10));
            }
        }
        return FrameMain(iters, rounds);
    }
    std::fprintf(stderr, "unknown mode: %s\n", mode);
    return 2;
}
