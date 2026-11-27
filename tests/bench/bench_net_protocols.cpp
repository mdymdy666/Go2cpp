/**
 * @file bench_net_protocols.cpp
 * @brief B1：ws / sse / http2 本地最小基准（socketpair/内存，无 TLS、无外部服务）。
 * @details ws-send 1 KiB 二进制×N；sse-parse 1 KiB event×N；h2-headers HPACK+HEADERS 帧；
 *          h2-data 1 KiB DATA 帧。每场景 N=200000、3 轮，输出 median/min/CV。
 * @note ./go2cpp_bench_net_protocols [N] [ROUNDS]；POSIX-only，不注册 ctest。
 */
#include "go2cpp/network/http.hpp"
#include "go2cpp/network/http2/frame.hpp"
#include "go2cpp/network/http2/hpack.hpp"
#include "go2cpp/network/socket.hpp"
#include "go2cpp/network/sse.hpp"
#include "go2cpp/network/websocket.hpp"
#include <sys/socket.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
namespace {
using Clock = std::chrono::steady_clock;
using go2cpp::net::Socket;
using go2cpp::net::WebSocket;
using go2cpp::net::WebSocketConfig;
using go2cpp::net::WebSocketMessage;

long long NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

std::string ReadLoadAvg() {
    std::FILE* file = std::fopen("/proc/loadavg", "r");
    char buffer[128]{};
    const char* text = file ? std::fgets(buffer, sizeof(buffer), file) : nullptr;
    if (file) std::fclose(file);
    if (!text) return "n/a";
    std::string value(text);
    while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) value.pop_back();
    return value;
}
struct Stat { double median{0.0}; double min{0.0}; double cv{0.0}; };
Stat Compute(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    double mean = 0.0;
    for (double value : values) mean += value;
    mean /= static_cast<double>(values.size());
    double variance = 0.0;
    for (double value : values) variance += (value - mean) * (value - mean);
    const double median = values.size() % 2 == 0
                              ? (values[values.size() / 2 - 1] + values[values.size() / 2]) / 2.0
                              : values[values.size() / 2];
    return {median, values.front(),
            mean > 0.0 ? std::sqrt(variance / static_cast<double>(values.size())) / mean * 100.0 : 0.0};
}
Stat Report(const char* name, const char* unit, const std::vector<double>& values, const char* note) {
    const Stat stat = Compute(values);
    std::printf("%-11s median=%10.2f %-5s  min=%10.2f %-5s  CV=%5.2f%%  (# samples=%zu)  %s\n",
                name, stat.median, unit, stat.min, unit, stat.cv, values.size(), note);
    return stat;
}

constexpr std::size_t kWsWarmup = 1000;
constexpr std::size_t kWsPayload = 1024;

bool RunWsOnce(std::size_t n, double* msg_per_sec, std::string* error) {
    int fds[2]{};
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) { *error = "socketpair 失败"; return false; }
    auto server_socket = Socket::FromFd(fds[0], AF_UNIX, SOCK_STREAM);
    auto client_socket = Socket::FromFd(fds[1], AF_UNIX, SOCK_STREAM);
    if (!server_socket || !client_socket) { *error = "Socket::FromFd 失败"; return false; }
    (void)server_socket->set_recv_timeout(std::chrono::seconds(5));
    (void)client_socket->set_recv_timeout(std::chrono::seconds(5));
    (void)client_socket->set_send_timeout(std::chrono::seconds(5));
    WebSocketConfig config;
    config.io_timeout = std::chrono::seconds(5);
    const std::string payload(kWsPayload, 'x');
    std::atomic<bool> warmup_done{false}, finished{false}, failed{false};
    std::atomic<long long> start_ns{0}, end_ns{0};
    std::thread server([&] {
        auto fail_now = [&] { failed = true; warmup_done = true; finished = true; };
        go2cpp::http::Parser parser;
        go2cpp::http::Request request;
        bool complete = false;
        std::array<char, 512> buffer{};
        for (int i = 0; i < 1000 && !complete; ++i) {
            const auto got = server_socket->recv(buffer.data(), buffer.size(), 0, std::chrono::seconds(5));
            if (!got.ok() || got.transferred == 0) break;
            const auto parsed = parser.feed(
                std::string_view(buffer.data(), static_cast<std::size_t>(got.transferred)), request);
            if (parsed.state == go2cpp::http::ParseState::Error) break;
            complete = parsed.state == go2cpp::http::ParseState::Complete;
        }
        if (!complete) { fail_now(); return; }
        auto ws = WebSocket::Accept(server_socket, request, config);
        if (!ws) { fail_now(); return; }
        WebSocketMessage message;
        for (std::size_t i = 0; i < kWsWarmup; ++i) {
            if (!ws->read_message(message).ok()) { fail_now(); return; }
        }
        warmup_done = true;
        for (std::size_t i = 0; i < n; ++i) if (!ws->read_message(message).ok()) { failed = true; break; }
        end_ns = NowNs();
        finished = true;
    });
    auto ws = WebSocket::Connect(client_socket, "localhost", "/bench", config);
    bool ok = static_cast<bool>(ws);
    if (!ok) *error = "WebSocket::Connect 失败";
    for (std::size_t i = 0; ok && i < kWsWarmup; ++i) {
        if (!ws->send_binary(payload).ok()) { *error = "预热 send_binary 失败"; ok = false; }
    }
    while (!warmup_done) std::this_thread::yield();
    if (failed) ok = false;
    if (ok) {
        start_ns = NowNs();
        for (std::size_t i = 0; i < n; ++i) {
            if (!ws->send_binary(payload).ok()) { *error = "send_binary 失败"; ok = false; break; }
        }
    }
    (void)client_socket->close();  // 正常路径服务端已读完；失败路径唤醒阻塞读。
    while (!finished) std::this_thread::yield();
    server.join();
    if (!ok || failed) return false;
    *msg_per_sec = static_cast<double>(n) / (static_cast<double>(end_ns - start_ns) / 1e9);
    return true;
}

bool RunSseOnce(std::size_t n, double* mb_per_sec, std::string* error) {
    go2cpp::sse::Event event;
    event.id = "42";
    event.event = "message";
    event.data.assign(1024, 'a');
    std::string encoded;
    const auto built = event.encode(encoded);
    if (!built.ok()) { *error = "Event::encode 失败: " + built.message; return false; }
    go2cpp::sse::Parser parser;
    std::vector<go2cpp::sse::Event> events;
    events.reserve(4);
    const auto start = Clock::now();
    for (std::size_t i = 0; i < n; ++i) {
        events.clear();
        const auto result = parser.feed(encoded, events);
        if (!result.ok() || events.size() != 1) { *error = "Parser::feed 失败: " + result.message; return false; }
    }
    *mb_per_sec = static_cast<double>(n * encoded.size()) / (1024.0 * 1024.0) /
                  std::chrono::duration<double>(Clock::now() - start).count();
    return true;
}

bool RunH2Once(bool headers, std::size_t n, double* ns_per_op, std::string* error) {
    namespace h2 = go2cpp::net::http2;
    std::vector<std::uint8_t> wire;
    h2::Frame received;
    std::size_t absorbed = 0;
    const auto start = Clock::now();
    const auto send_frame = [&](const h2::Frame& frame) {
        wire.resize(h2::kFrameHeaderSize + frame.payload.size());
        h2::EncodeFrameHeader(frame.header, wire.data());
        std::memcpy(wire.data() + h2::kFrameHeaderSize, frame.payload.data(), frame.payload.size());
    };
    if (headers) {
        const std::vector<h2::HeaderField> fields{
            {":method", "GET"}, {":scheme", "http"}, {":path", "/bench/items?page=2&size=50"},
            {":authority", "bench.local"}, {"user-agent", "go2cpp-bench/1.0"},
            {"accept", "application/json"}, {"accept-encoding", "gzip, deflate"},
            {"x-request-id", "0123456789abcdef0123456789abcdef"},
        };
        h2::Encoder encoder;
        h2::Decoder decoder;
        std::vector<std::uint8_t> block;
        std::vector<h2::HeaderField> decoded;
        h2::HeadersFrame parsed;
        for (std::size_t i = 0; i < n; ++i) {
            block.clear();
            if (encoder.EncodeBlock(fields, &block) != h2::HpackStatus::kOk) { *error = "EncodeBlock 失败"; return false; }
            send_frame(h2::MakeHeaders(1, true, true, block));
            if (h2::DecodeFrame(wire.data(), wire.size(), &received, &absorbed) != h2::FrameStatus::kOk) {
                *error = "HEADERS 解帧失败";
                return false;
            }
            if (h2::ParseHeaders(received, &parsed, nullptr) != h2::FrameStatus::kOk) { *error = "ParseHeaders 失败"; return false; }
            decoded.clear();
            if (decoder.DecodeBlock(parsed.header_block.data(), parsed.header_block.size(), &decoded) !=
                    h2::HpackStatus::kOk || decoded.size() != fields.size()) {
                *error = "DecodeBlock 失败";
                return false;
            }
        }
    } else {
        const std::vector<std::uint8_t> payload(1024, 0x5a);
        h2::DataFrame parsed;
        for (std::size_t i = 0; i < n; ++i) {
            send_frame(h2::MakeData(1, false, payload));
            if (h2::DecodeFrame(wire.data(), wire.size(), &received, &absorbed) != h2::FrameStatus::kOk) {
                *error = "DATA 解帧失败";
                return false;
            }
            if (h2::ParseData(received, &parsed, nullptr) != h2::FrameStatus::kOk ||
                parsed.data.size() != payload.size()) { *error = "ParseData 失败"; return false; }
        }
    }
    *ns_per_op = std::chrono::duration<double>(Clock::now() - start).count() * 1e9 / static_cast<double>(n);
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    std::size_t n = 200000;
    int rounds = 3;
    if (argc > 1) n = static_cast<std::size_t>(std::strtoull(argv[1], nullptr, 10));
    if (argc > 2) rounds = std::atoi(argv[2]);
    if (n == 0 || rounds <= 0) {
        std::fprintf(stderr, "用法: %s [N] [ROUNDS]（默认 200000 3）\n", argv[0]);
        return 2;
    }
    std::printf("== B1 network ws/sse/http2 本地基准：N=%zu rounds=%d loadavg=%s\n", n, rounds, ReadLoadAvg().c_str());
    std::vector<double> ws_samples, sse_samples, h2h_samples, h2d_samples;
    std::string error;
    for (int round = 1; round <= rounds; ++round) {
        double ws = 0.0, sse = 0.0, h2h = 0.0, h2d = 0.0;
        if (!RunWsOnce(n, &ws, &error) || !RunSseOnce(n, &sse, &error) ||
            !RunH2Once(true, n, &h2h, &error) || !RunH2Once(false, n, &h2d, &error)) {
            std::fprintf(stderr, "基准失败: %s\n", error.c_str());
            return 1;
        }
        ws_samples.push_back(ws);
        sse_samples.push_back(sse);
        h2h_samples.push_back(h2h);
        h2d_samples.push_back(h2d);
        std::printf("  round %d/%d: ws=%.2f msg/s  sse=%.2f MB/s  h2-headers=%.2f ns/op  "
                    "h2-data=%.2f ns/op  loadavg=%s\n",
                    round, rounds, ws, sse, h2h, h2d, ReadLoadAvg().c_str());
    }
    const Stat ws = Report("ws-send", "msg/s", ws_samples, "1 KiB 二进制，socketpair 全链路");
    const Stat sse = Report("sse-parse", "MB/s", sse_samples, "1 KiB event，纯 Parser 编解码");
    const Stat h2h = Report("h2-headers", "ns/op", h2h_samples, "8 字段 HPACK 编+解码");
    const Stat h2d = Report("h2-data", "ns/op", h2d_samples, "1 KiB DATA 帧编+解码");
    std::printf("\n换算：ws %.1f ns/msg；sse %.1f ns/event；h2-data %.1f MB/s；h2-headers 单块 %.2f us\n",
                1e9 / ws.median, 1e9 / (sse.median * 1024.0), 1024.0 * 1e9 / h2d.median / (1024.0 * 1024.0),
                h2h.median / 1000.0);
    return 0;
}
