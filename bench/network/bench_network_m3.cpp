/**
 * @file bench_network_m3.cpp
 * @brief T3 M3 · network「2 库 × 5 维」libuv 运行时对照基准。
 *
 * @details 5 维（go2cpp vs libuv 运行时，同进程同窗口交替 5 轮）：
 *   1. request_parse     ：go2cpp `http::Parser` vs libuv 侧最小请求扫描器（手写，见 §口径）
 *   2. response_serialize：go2cpp `Response::to_string` vs libuv 侧 `snprintf` 响应
 *   3. connect_establish  ：`net::Socket::connect` vs `uv_tcp_connect`（loopback TCP，2000 次/轮）
 *   4. throughput         ：keep-alive 流水线 2000 请求 / 秒（服务端：go2cpp Parser vs libuv read 回调）
 *   5. latency            ：逐请求 RTT p50/p99（300 样本）
 *
 * 口径说明（必须如实写进报告）：libuv 1.48 **不提供 HTTP 解析/序列化 API**，
 * 因此第 1/2 维的 libuv 侧是「libuv 运行时上的等价最小实现」：解析器只找
 * `\r\n\r\n` 并校验首行以方法 token 开头，序列化用 `std::snprintf` 写固定响应；
 * 这是可比下限而非 libuv 官方能力。第 3/4/5 维是真正的 libuv 运行时对照。
 *
 * 运行（真树根目录，绑核 c2）：
 *   taskset -c 2 ./.build-net-m3/bench_network_m3
 *
 * 输出逐行可解析：DIM / ROUND / SUMMARY；比值 = go2cpp / libuv（<1 表示 go2cpp 更快）。
 * @note 只读使用生产库；不改 src 逻辑。
 * @author go2cpp T3 M3
 * @date 2026-11-30
 * @copyright MIT License
 */

#include "go2cpp/network/address.hpp"
#include "go2cpp/network/http.hpp"
#include "go2cpp/network/socket.hpp"

#include <uv.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using go2cpp::http::Parser;
using go2cpp::http::Request;
using go2cpp::http::Response;
using go2cpp::http::Status;
using go2cpp::net::IPv4Address;
using go2cpp::net::Socket;

constexpr int kReqs = 2000;      // 每轮流水线请求数
constexpr int kRounds = 5;       // 同窗口交替轮数
constexpr int kConnectIters = 200;  // 高负载窗口下 connect 排队明显，取 200 保证可控
constexpr int kLatSamples = 300;

const std::string kRequestWire =
    "GET /bench HTTP/1.1\r\nHost: bench\r\nUser-Agent: m3\r\nAccept: */*\r\n\r\n";

/// 统一的响应字节：两边发送完全相同的字节，吞吐/延迟差异只来自 IO/解析路径。
std::string MakeResponseWire() {
    Response response;
    response.status = Status::OK;
    response.header.set("Content-Type", "text/plain");
    response.body = "hello m3";
    return response.to_string(false);
}

// ---------------------------------------------------------------- 1/2 维

/// libuv 侧最小请求扫描器：返回完整请求的字节数，0 表示不完整。
std::size_t ScanRequest(std::string_view data) {
    const auto end = data.find("\r\n\r\n");
    if (end == std::string_view::npos) return 0;
    const auto line_end = data.find("\r\n");
    if (line_end == std::string_view::npos || line_end > end) return 0;
    const std::string_view start = data.substr(0, line_end);
    const auto space = start.find(' ');
    if (space == std::string_view::npos || space == 0) return 0;
    return end + 4;
}

/// libuv 侧等价序列化：snprintf 写固定 200 响应。
std::size_t BuildResponseSnprintf(char* out, std::size_t cap) {
    const char* body = "hello m3";
    const int n = std::snprintf(out, cap,
                                "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
                                "Content-Length: 8\r\n\r\n%s",
                                body);
    return n > 0 ? static_cast<std::size_t>(n) : 0;
}

double BenchParseGo() {
    const auto start = Clock::now();
    std::size_t bad = 0;
    for (int i = 0; i < 1000000; ++i) {
        Parser parser;
        Request request;
        const auto r = parser.feed(kRequestWire, request);
        if (r.state != go2cpp::http::ParseState::Complete) ++bad;
    }
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    if (bad != 0) std::printf("PARSE_BAD go=%zu\n", bad);
    return static_cast<double>(ns) / 1e6;
}

double BenchParseUv() {
    const auto start = Clock::now();
    std::size_t bad = 0;
    for (int i = 0; i < 1000000; ++i) {
        if (ScanRequest(kRequestWire) != kRequestWire.size()) ++bad;
    }
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    if (bad != 0) std::printf("PARSE_BAD uv=%zu\n", bad);
    return static_cast<double>(ns) / 1e6;
}

double BenchSerializeGo() {
    Response response;
    response.status = Status::OK;
    response.header.set("Content-Type", "text/plain");
    response.body = "hello m3";
    const auto start = Clock::now();
    std::size_t total = 0;
    for (int i = 0; i < 1000000; ++i) {
        const auto wire = response.to_string(false);
        total += wire.size();
    }
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    std::printf("SERIALIZE_LEN go=%zu\n", total);
    return static_cast<double>(ns) / 1e6;
}

double BenchSerializeUv() {
    std::array<char, 256> buffer{};
    const auto start = Clock::now();
    std::size_t total = 0;
    for (int i = 0; i < 1000000; ++i) {
        total += BuildResponseSnprintf(buffer.data(), buffer.size());
    }
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    std::printf("SERIALIZE_LEN uv=%zu\n", total);
    return static_cast<double>(ns) / 1e6;
}

// ---------------------------------------------------------------- 3 维

int MakeListener(int port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(fd, 64) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

/// go2cpp 连接建立：CreateTCP + connect + close，重复 iters 次。
double BenchConnectGo(int port, int iters) {
    const auto start = Clock::now();
    auto address = IPv4Address::Create("127.0.0.1", static_cast<uint16_t>(port));
    std::size_t bad = 0;
    for (int i = 0; i < iters; ++i) {
        auto socket = Socket::CreateTCP();
        if (!socket->connect(*address, std::chrono::seconds(2))) ++bad;
    }
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    if (bad != 0) std::printf("CONNECT_BAD go=%zu\n", bad);
    return static_cast<double>(ns) / iters;
}

struct UvConnectState {
    uv_loop_t loop{};
    uv_tcp_t handle{};
    int status{0};
    bool done{false};
};

void OnUvConnected(uv_connect_t* req, int status) {
    auto* state = static_cast<UvConnectState*>(req->data);
    state->status = status;
    state->done = true;
    uv_close(reinterpret_cast<uv_handle_t*>(&state->handle), nullptr);
}

/// libuv 连接建立：每次 init/connect/run/close，等同「一次完整连接」。
double BenchConnectUv(int port, int iters) {
    const auto start = Clock::now();
    sockaddr_in addr{};
    uv_ip4_addr("127.0.0.1", port, &addr);
    std::size_t bad = 0;
    for (int i = 0; i < iters; ++i) {
        UvConnectState state;
        uv_loop_init(&state.loop);
        uv_tcp_init(&state.loop, &state.handle);
        uv_connect_t req{};
        req.data = &state;
        if (uv_tcp_connect(&req, &state.handle, reinterpret_cast<const sockaddr*>(&addr),
                           OnUvConnected) != 0) {
            ++bad;
        }
        uv_run(&state.loop, UV_RUN_DEFAULT);
        if (state.status != 0) ++bad;
        uv_loop_close(&state.loop);
    }
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    if (bad != 0) std::printf("CONNECT_BAD uv=%zu\n", bad);
    return static_cast<double>(ns) / iters;
}

// ---------------------------------------------------------------- 4/5 维

bool SendAll(int fd, const char* data, std::size_t len) {
    std::size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

/// go2cpp 服务端：accept 一个连接，用生产 Parser 解析 max_reqs 条，一次性回响应。
void ServeGo2cpp(int listen_fd, int max_reqs, const std::string& response,
                 std::atomic<bool>* ready, bool streaming = false) {
    ready->store(true, std::memory_order_release);
    const int client = ::accept(listen_fd, nullptr, nullptr);
    if (client < 0) return;
    Parser parser;
    Request request;
    std::array<char, 8192> buffer{};
    int got = 0;
    std::string pending;
    while (got < max_reqs) {
        if (!pending.empty()) {
            std::string data = pending;
            pending.clear();
            for (;;) {
                const auto r = parser.feed(data, request);
                if (r.state == go2cpp::http::ParseState::Error) {
                    ::close(client);
                    return;
                }
                if (r.state == go2cpp::http::ParseState::NeedMore) break;
                ++got;
                if (streaming) {
                    // 延迟场景：每个请求立即回一份，RTT 才反映单请求处理成本。
                    (void)SendAll(client, response.data(), response.size());
                }
                data = parser.take_remaining();
                if (data.empty()) break;
            }
            continue;
        }
        const ssize_t n = ::recv(client, buffer.data(), buffer.size(), 0);
        if (n <= 0) break;
        pending.assign(buffer.data(), static_cast<std::size_t>(n));
    }
    if (!streaming) {
        std::string payload;
        payload.reserve(response.size() * static_cast<std::size_t>(got));
        for (int i = 0; i < got; ++i) payload += response;
        (void)SendAll(client, payload.data(), payload.size());
    }
    ::close(client);
}

struct UvServer {
    uv_loop_t loop{};
    uv_tcp_t server{};
    std::string inbuf;
    std::string response;
    int max_reqs{0};
    int got{0};
    bool closing{false};
};

void OnUvClientClosed(uv_handle_t* /*handle*/) {}

struct UvWriteCtx {
    std::string payload;
    uv_stream_t* client{nullptr};
    UvServer* server{nullptr};
};

void OnUvWriteDone(uv_write_t* req, int /*status*/) {
    auto* ctx = static_cast<UvWriteCtx*>(req->data);
    if (ctx->server->got >= ctx->server->max_reqs && !ctx->server->closing) {
        ctx->server->closing = true;
        uv_close(reinterpret_cast<uv_handle_t*>(ctx->client), OnUvClientClosed);
        uv_stop(&ctx->server->loop);
    }
    delete ctx;
    delete req;
}

void OnUvRead(uv_stream_t* client, ssize_t nread, const uv_buf_t* buf) {
    auto* state = static_cast<UvServer*>(client->data);
    if (nread <= 0) {
        if (buf->base != nullptr) ::free(buf->base);
        if (!state->closing) {
            state->closing = true;
            uv_close(reinterpret_cast<uv_handle_t*>(client), OnUvClientClosed);
        }
        return;
    }
    state->inbuf.append(buf->base, static_cast<std::size_t>(nread));
    ::free(buf->base);
    std::size_t produced = 0;
    for (;;) {
        const std::size_t used = ScanRequest(state->inbuf);
        if (used == 0) break;
        state->inbuf.erase(0, used);
        ++state->got;
        ++produced;
        if (state->got >= state->max_reqs) break;
    }
    if (produced > 0) {
        auto* ctx = new UvWriteCtx();
        ctx->server = state;
        ctx->client = client;
        ctx->payload.reserve(state->response.size() * produced);
        for (std::size_t i = 0; i < produced; ++i) ctx->payload += state->response;
        auto* req = new uv_write_t();
        req->data = ctx;
        uv_buf_t out = uv_buf_init(ctx->payload.data(), static_cast<unsigned int>(ctx->payload.size()));
        (void)uv_write(req, client, &out, 1, OnUvWriteDone);
    }
}

void AllocUvBuffer(uv_handle_t* /*handle*/, std::size_t suggested, uv_buf_t* buf) {
    const std::size_t size = std::min<std::size_t>(suggested, 4096);
    char* base = static_cast<char*>(::malloc(size));
    *buf = uv_buf_init(base, static_cast<unsigned int>(base != nullptr ? size : 0));
}

void OnUvNewConnection(uv_stream_t* server, int status) {
    if (status < 0) return;
    auto* state = static_cast<UvServer*>(server->data);
    auto* client = new uv_tcp_t();
    uv_tcp_init(&state->loop, client);
    client->data = state;
    if (uv_accept(server, reinterpret_cast<uv_stream_t*>(client)) != 0) {
        uv_close(reinterpret_cast<uv_handle_t*>(client), nullptr);
        return;
    }
    (void)uv_read_start(reinterpret_cast<uv_stream_t*>(client), AllocUvBuffer, OnUvRead);
}

/// libuv 服务端：bind + listen 在主线程完成，loop 跑在独立线程。
bool StartUvServer(UvServer* state, int port, int max_reqs, const std::string& response,
                   std::thread* loop_thread) {
    state->max_reqs = max_reqs;
    state->response = response;
    if (uv_loop_init(&state->loop) != 0) return false;
    if (uv_tcp_init(&state->loop, &state->server) != 0) return false;
    sockaddr_in addr{};
    uv_ip4_addr("127.0.0.1", port, &addr);
    if (uv_tcp_bind(&state->server, reinterpret_cast<const sockaddr*>(&addr), 0) != 0) return false;
    state->server.data = state;
    if (uv_listen(reinterpret_cast<uv_stream_t*>(&state->server), 64, OnUvNewConnection) != 0)
        return false;
    *loop_thread = std::thread([state]() { uv_run(&state->loop, UV_RUN_DEFAULT); });
    return true;
}

/// 客户端：连上后流水线发 reqs 条，读到 resp_bytes 字节为止。返回总耗时 us。
double RunClient(int port, int reqs, std::size_t resp_bytes, int* ok_out) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1.0;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1.0;
    }
    std::string payload;
    payload.reserve(kRequestWire.size() * static_cast<std::size_t>(reqs));
    for (int i = 0; i < reqs; ++i) payload += kRequestWire;
    const auto start = Clock::now();
    if (!SendAll(fd, payload.data(), payload.size())) {
        ::close(fd);
        return -1.0;
    }
    std::size_t received = 0;
    const std::size_t expected = resp_bytes * static_cast<std::size_t>(reqs);
    std::array<char, 65536> buffer{};
    struct pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLIN;
    while (received < expected) {
        const int pr = ::poll(&pfd, 1, 5000);
        if (pr <= 0) break;
        const ssize_t n = ::recv(fd, buffer.data(), buffer.size(), 0);
        if (n <= 0) break;
        received += static_cast<std::size_t>(n);
    }
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
    ::close(fd);
    *ok_out = (received == expected) ? 1 : 0;
    return static_cast<double>(us);
}

/// 延迟：逐请求 RTT（us），p50/p99。
std::vector<double> RunLatencyClient(int port, int samples, int* ok_out) {
    std::vector<double> rtts;
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return rtts;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return rtts;
    }
    const std::string response = MakeResponseWire();
    std::array<char, 4096> buffer{};
    for (int i = 0; i < samples; ++i) {
        const auto start = Clock::now();
        if (!SendAll(fd, kRequestWire.data(), kRequestWire.size())) break;
        std::size_t received = 0;
        while (received < response.size()) {
            struct pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLIN;
            if (::poll(&pfd, 1, 2000) <= 0) break;
            const ssize_t n = ::recv(fd, buffer.data(), buffer.size(), 0);
            if (n <= 0) break;
            received += static_cast<std::size_t>(n);
        }
        const auto us = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
        if (received == response.size()) rtts.push_back(static_cast<double>(us) / 1000.0);
    }
    ::close(fd);
    *ok_out = static_cast<int>(rtts.size());
    return rtts;
}

double Percentile(std::vector<double> values, double p) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const std::size_t idx = static_cast<std::size_t>(p * static_cast<double>(values.size() - 1));
    return values[idx];
}

}  // namespace

int main() {
    std::printf("M3_CONFIG round=%d reqs=%d connect_iters=%d lat_samples=%d libuv=%s\n",
                kRounds, kReqs, kConnectIters, kLatSamples, uv_version_string());

    const double parse_go = BenchParseGo();
    const double parse_uv = BenchParseUv();
    std::printf("DIM parse_go=%.2f parse_uv=%.2f ratio=%.3f\n", parse_go, parse_uv, parse_go / parse_uv);

    const double ser_go = BenchSerializeGo();
    const double ser_uv = BenchSerializeUv();
    std::printf("DIM serialize_go=%.2f serialize_uv=%.2f ratio=%.3f\n", ser_go, ser_uv,
                ser_go / ser_uv);

    // 连接建立：同一个 listener，5 轮交替
    const int port_connect = 28861;
    const int listen_fd = MakeListener(port_connect);
    double connect_go = 0.0;
    double connect_uv = 0.0;
    if (listen_fd >= 0) {
        // 阻塞 accept：比 poll 轮询快，避免 backlog 满后客户端 connect 排队。
        std::thread acceptor([listen_fd]() {
            for (;;) {
                const int client = ::accept(listen_fd, nullptr, nullptr);
                if (client < 0) break;
                ::close(client);
            }
        });
        for (int r = 0; r < kRounds; ++r) {
            const bool go_first = (r % 2) == 0;
            double go_ns = 0.0;
            double uv_ns = 0.0;
            if (go_first) {
                go_ns = BenchConnectGo(port_connect, kConnectIters);
                uv_ns = BenchConnectUv(port_connect, kConnectIters);
            } else {
                uv_ns = BenchConnectUv(port_connect, kConnectIters);
                go_ns = BenchConnectGo(port_connect, kConnectIters);
            }
            connect_go += go_ns;
            connect_uv += uv_ns;
            std::printf("CONNECT_ROUND round=%d order=%s go_ns=%.1f uv_ns=%.1f\n", r + 1,
                        go_first ? "go_first" : "uv_first", go_ns, uv_ns);
        }
        connect_go /= kRounds;
        connect_uv /= kRounds;
        ::shutdown(listen_fd, SHUT_RDWR);  // 唤醒阻塞 accept
        acceptor.join();
        ::close(listen_fd);
        std::printf("DIM connect_go=%.1f connect_uv=%.1f ratio=%.3f\n", connect_go, connect_uv,
                    connect_go / connect_uv);
    } else {
        std::printf("DIM connect_go=-1 connect_uv=-1 ratio=-1 listen_failed=1\n");
    }

    // 吞吐：5 轮交替，go2cpp / libuv 各用独立端口
    double thr_go = 0.0;
    double thr_uv = 0.0;
    int thr_bad = 0;
    for (int r = 0; r < kRounds; ++r) {
        const int port_go = 28871 + r * 4;
        const int port_uv = 28872 + r * 4;
        const std::string response = MakeResponseWire();
        // go2cpp
        const int go_listen = MakeListener(port_go);
        double go_us = -1.0;
        if (go_listen >= 0) {
            std::atomic<bool> ready{false};
            std::thread server(ServeGo2cpp, go_listen, kReqs, std::cref(response), &ready, false);
            while (!ready.load(std::memory_order_acquire)) std::this_thread::yield();
            int ok = 0;
            go_us = RunClient(port_go, kReqs, response.size(), &ok);
            server.join();
            ::close(go_listen);
            if (!ok) ++thr_bad;
        }
        // libuv
        UvServer uv_state;
        std::thread uv_loop_thread;
        double uv_us = -1.0;
        if (StartUvServer(&uv_state, port_uv, kReqs, response, &uv_loop_thread)) {
            int ok = 0;
            uv_us = RunClient(port_uv, kReqs, response.size(), &ok);
            uv_loop_thread.join();
            uv_close(reinterpret_cast<uv_handle_t*>(&uv_state.server), nullptr);
            uv_run(&uv_state.loop, UV_RUN_DEFAULT);
            uv_loop_close(&uv_state.loop);
            if (!ok) ++thr_bad;
        }
        if (go_us > 0) thr_go += static_cast<double>(kReqs) / (go_us / 1e6);
        if (uv_us > 0) thr_uv += static_cast<double>(kReqs) / (uv_us / 1e6);
        std::printf("THROUGHPUT_ROUND round=%d go_us=%.1f uv_us=%.1f\n", r + 1, go_us, uv_us);
    }
    thr_go /= kRounds;
    thr_uv /= kRounds;
    std::printf("DIM throughput_go_rps=%.0f throughput_uv_rps=%.0f ratio=%.3f bad=%d\n", thr_go,
                thr_uv, thr_go / thr_uv, thr_bad);

    // 延迟：go2cpp 服务端（新起一个），libuv 服务端
    const int port_lat_go = 28891;
    const int port_lat_uv = 28892;
    const std::string response = MakeResponseWire();
    std::vector<double> lat_go;
    std::vector<double> lat_uv;
    const int lat_listen = MakeListener(port_lat_go);
    if (lat_listen >= 0) {
        std::atomic<bool> ready{false};
        std::thread server(ServeGo2cpp, lat_listen, kLatSamples, std::cref(response), &ready,
                           true);
        while (!ready.load(std::memory_order_acquire)) std::this_thread::yield();
        int ok = 0;
        lat_go = RunLatencyClient(port_lat_go, kLatSamples, &ok);
        server.join();
        ::close(lat_listen);
    }
    UvServer uv_lat;
    std::thread uv_lat_thread;
    if (StartUvServer(&uv_lat, port_lat_uv, kLatSamples, response, &uv_lat_thread)) {
        int ok = 0;
        lat_uv = RunLatencyClient(port_lat_uv, kLatSamples, &ok);
        uv_lat_thread.join();
        uv_close(reinterpret_cast<uv_handle_t*>(&uv_lat.server), nullptr);
        uv_run(&uv_lat.loop, UV_RUN_DEFAULT);
        uv_loop_close(&uv_lat.loop);
    }
    const double go_p50 = Percentile(lat_go, 0.50);
    const double go_p99 = Percentile(lat_go, 0.99);
    const double uv_p50 = Percentile(lat_uv, 0.50);
    const double uv_p99 = Percentile(lat_uv, 0.99);
    std::printf("DIM latency_go_p50_us=%.2f latency_go_p99_us=%.2f latency_uv_p50_us=%.2f latency_uv_p99_us=%.2f ratio_p50=%.3f ratio_p99=%.3f samples=%zu/%zu\n",
                go_p50, go_p99, uv_p50, uv_p99, uv_p50 == 0 ? -1 : go_p50 / uv_p50,
                uv_p99 == 0 ? -1 : go_p99 / uv_p99, lat_go.size(), lat_uv.size());

    std::printf("SUMMARY parse_ratio=%.3f serialize_ratio=%.3f connect_ratio=%.3f "
                "throughput_ratio=%.3f latency_p50_ratio=%.3f latency_p99_ratio=%.3f\n",
                parse_go / parse_uv, ser_go / ser_uv,
                connect_uv > 0 ? connect_go / connect_uv : -1.0,
                thr_uv > 0 ? thr_go / thr_uv : -1.0,
                uv_p50 > 0 ? go_p50 / uv_p50 : -1.0,
                uv_p99 > 0 ? go_p99 / uv_p99 : -1.0);
    return 0;
}
