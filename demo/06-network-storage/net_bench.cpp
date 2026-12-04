/**
 * @file net_bench.cpp
 * @brief 网络侧基准实现（HTTP/1.1、HTTP/2、epoll、公网探针）。
 *
 * ## 为什么这些基准是「真」的
 * - HTTP/1.1：每个请求都经 `go2cpp::http::Client` 走真实 TCP：connect、
 *   send、recv、Parser 解析，没有 mock；
 * - HTTP/2：真实的 `net::http2::Connection` 客户端与服务端，经基座
 *   `MemoryTransport` 互喂字节，HPACK/帧编解码/流状态机全部参与；
 * - epoll：真实 `io::IOBackend::add_or_modify/wait`，等的是真实 socket fd；
 * - 公网：真实 `net::DialTCP` 到 8.148.80.173:30001（只做 connect）。
 *
 * ## 线程约束
 * 本文件的 `Run*` 都由 handlers.cpp 的后台线程调用；HTTP/1.1 内部再起
 * `conc` 个 worker，每个 worker 独占一个 `http::Client`。所有共享状态更新
 * 都在 `State().mu` 内完成。
 */

#include "net_bench.hpp"

#include "go2cpp/network/address.hpp"
#include "go2cpp/network/http.hpp"
#include "go2cpp/network/http2/connection.hpp"
#include "go2cpp/network/http2/transport.hpp"
#include "go2cpp/network/io_backend.hpp"
#include "go2cpp/network/socket.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace demo06 {
namespace {

namespace http = go2cpp::http;
namespace net = go2cpp::net;
namespace io = go2cpp::io;
namespace h2 = go2cpp::net::http2;

using std::chrono::milliseconds;

// ---------------------------------------------------------------------------
// HTTP/1.1 并发矩阵
// ---------------------------------------------------------------------------

/// @brief 把一个 worker 的结果写回共享状态（调用方持锁）。
void CommitSample(std::size_t index, double ms, bool ok, int status,
                  int attempts, const std::string& error,
                  Clock::time_point phase_start) {
    AppState& state = State();
    NetCell& cell = state.net_cells[index];
    cell.stats.done += 1;
    cell.stats.sum_ms += ms;
    if (cell.stats.samples.size() < kMaxSamples) {
        cell.stats.samples.push_back(ms);
    }
    if (ok) {
        cell.stats.ok += 1;
    } else {
        cell.stats.fail += 1;
        if (!error.empty()) {
            cell.stats.last_error = error;
        }
    }
    cell.stats.elapsed_ms = MsSince(phase_start);

    RequestLog log;
    log.at = NowStamp();
    log.phase = cell.mode + "@" + std::to_string(cell.conc);
    log.status = status;
    log.ms = ms;
    log.attempts = attempts;
    log.ok = ok;
    log.error = error;
    PushLogLocked(state.logs, std::move(log));
}

/**
 * @brief 跑一个并发档：conc 个 worker 各持一个 Client，抢 idx 直到 count。
 * @param index `State().net_cells` 中的下标（调用方已填好 conc/mode）。
 */
void RunOneCell(const NetConfig& cfg, std::size_t index) {
    int conc = 1;
    std::string mode;
    {
        std::lock_guard<std::mutex> lock(State().mu);
        NetCell& cell = State().net_cells[index];
        cell.stats.Reset(cfg.count);
        cell.stats.active = true;
        State().net_active_index = static_cast<int>(index);
        conc = cell.conc;
        mode = cell.mode;
    }

    const auto phase_start = Clock::now();
    std::atomic<std::size_t> next{0};
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(conc));

    for (int i = 0; i < conc; ++i) {
        workers.emplace_back([&] {
            // Client 不可跨线程共享：每个 worker 独占一个实例。
            http::Client client(milliseconds(cfg.timeout_ms));
            client.set_keep_alive(mode == "keepalive");
            for (;;) {
                if (g_stop.load(std::memory_order_relaxed)) {
                    break;
                }
                const std::size_t idx =
                    next.fetch_add(1, std::memory_order_relaxed);
                if (idx >= cfg.count) {
                    break;
                }
                const auto t0 = Clock::now();
                int attempts = 0;
                int status = 0;
                bool ok = false;
                std::string error;
                // 真实重试：最多 1 + retry 次，每次都重新走请求。
                do {
                    ++attempts;
                    const http::Result result = client.get(cfg.url);
                    if (result.ok() && result.response) {
                        status = static_cast<int>(result.response->status);
                        ok = status >= 200 && status < 400;
                        if (!ok) {
                            error = "http " + std::to_string(status);
                        }
                        break;
                    }
                    error = result.message.empty()
                                ? ("transport error " +
                                   std::to_string(static_cast<int>(result.error)))
                                : result.message;
                } while (attempts <= cfg.retry &&
                         !g_stop.load(std::memory_order_relaxed));
                const double ms = MsSince(t0);

                std::lock_guard<std::mutex> lock(State().mu);
                CommitSample(index, ms, ok, status, attempts, error, phase_start);
            }
        });
    }
    for (auto& worker : workers) {
        if (worker.joinable()) {
            worker.join();
        }
    }

    std::lock_guard<std::mutex> lock(State().mu);
    NetCell& cell = State().net_cells[index];
    cell.stats.finished = true;
    cell.stats.active = false;
    cell.stats.elapsed_ms = MsSince(phase_start);
    State().net_cells_done = index + 1;
}

// ---------------------------------------------------------------------------
// HTTP/2 内存回环
// ---------------------------------------------------------------------------

/// HTTP/2 连接前言（RFC 9113 §3.4）。
constexpr char kH2Preface[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
constexpr std::size_t kH2PrefaceLen = sizeof(kH2Preface) - 1;

/// @brief 构造一个空 SETTINGS 帧（9 字节帧头，length=0，type=4）。
std::vector<std::uint8_t> EmptySettingsFrame() {
    std::vector<std::uint8_t> out(9, 0);
    out[3] = 0x04;  // FrameType::kSettings
    return out;
}

/// @brief 请求头的未压缩字节数（HPACK 压缩比的分母）。
std::size_t UncompressedHeaderBytes(const std::vector<h2::HeaderField>& headers) {
    std::size_t total = 0;
    for (const auto& field : headers) {
        // 每项近似：name + value + 两个长度前缀（HPACK 6.2 字符串表示）。
        total += field.name.size() + field.value.size() + 2;
    }
    return total;
}

/**
 * @brief HTTP/2 回环：建 client/server 两个 Connection，按真实时序握手。
 * @return 成功返回 true；失败时 error 带原因。
 */
bool SetupH2Pair(h2::MemoryTransport* client_transport,
                 h2::MemoryTransport* server_transport,
                 h2::Connection** client_out, h2::Connection** server_out,
                 std::string* error) {
    // 1) 服务端先「收到」客户端前言 + 客户端 SETTINGS（空表）。
    std::vector<std::uint8_t> server_inbound(kH2Preface,
                                             kH2Preface + kH2PrefaceLen);
    const auto settings = EmptySettingsFrame();
    server_inbound.insert(server_inbound.end(), settings.begin(), settings.end());
    server_transport->PushInbound(server_inbound);

    auto* server = new h2::Connection(server_transport, h2::Role::kServer);
    if (server->Handshake(error) != h2::ConnStatus::kOk) {
        delete server;
        return false;
    }
    // 2) 服务端写出的 SETTINGS + ACK 喂给客户端，再让客户端握手。
    client_transport->PushInbound(server_transport->TakeOutbound());
    auto* client = new h2::Connection(client_transport, h2::Role::kClient);
    if (client->Handshake(error) != h2::ConnStatus::kOk) {
        delete client;
        delete server;
        return false;
    }
    // 3) 客户端写出 preface + SETTINGS + ACK：跳过前言（服务端已消费）。
    auto client_wire = client_transport->TakeOutbound();
    if (client_wire.size() < kH2PrefaceLen) {
        *error = "client handshake output shorter than preface";
        delete client;
        delete server;
        return false;
    }
    server_transport->PushInbound(client_wire.data() + kH2PrefaceLen,
                                  client_wire.size() - kH2PrefaceLen);
    *client_out = client;
    *server_out = server;
    return true;
}

/// @brief 跑一次完整的 HTTP/2 请求-响应轮次；返回耗时（毫秒），失败返回 -1。
double H2RoundTrip(h2::Connection* client, h2::Connection* server,
                   h2::MemoryTransport* client_transport,
                   h2::MemoryTransport* server_transport,
                   std::uint64_t* wire_bytes, std::size_t* header_bytes,
                   std::string* error) {
    const std::vector<h2::HeaderField> request = {
        {":method", "GET"},
        {":scheme", "http"},
        {":path", "/api/ping"},
        {":authority", "demo06.local"},
        {"user-agent", "go2cpp-demo06"},
        {"accept", "*/*"},
    };
    const std::size_t uncompressed = UncompressedHeaderBytes(request);

    const auto t0 = Clock::now();
    std::uint32_t stream_id = 0;
    if (client->StartRequest(request, true, &stream_id, error) !=
        h2::ConnStatus::kOk) {
        return -1.0;
    }
    // HEADERS 帧（请求 end_stream=true，无 DATA）。
    auto client_out = client_transport->TakeOutbound();
    *wire_bytes += client_out.size();
    server_transport->PushInbound(client_out);

    // 服务端读到请求 HEADERS；期间可能夹带 SETTINGS/ACK，忽略。
    bool got_headers = false;
    for (int guard = 0; guard < 8 && !got_headers; ++guard) {
        h2::IncomingEvent event;
        if (server->ReadEvent(&event, error) != h2::ConnStatus::kOk) {
            return -1.0;
        }
        if (event.kind == h2::IncomingEvent::Kind::kHeaders &&
            event.stream_id == stream_id) {
            got_headers = true;
        }
    }
    if (!got_headers) {
        *error = "server never received request HEADERS";
        return -1.0;
    }

    const std::vector<h2::HeaderField> response_headers = {
        {":status", "200"},
        {"content-type", "text/plain"},
        {"content-length", "2"},
    };
    if (server->SendResponseHeaders(stream_id, response_headers, false, error) !=
        h2::ConnStatus::kOk) {
        return -1.0;
    }
    const std::vector<std::uint8_t> body = {'o', 'k'};
    if (server->WriteData(stream_id, body, true, error) != h2::ConnStatus::kOk) {
        return -1.0;
    }
    auto server_out = server_transport->TakeOutbound();
    *wire_bytes += server_out.size();
    client_transport->PushInbound(server_out);

    // 客户端读到 DATA + END_STREAM。
    bool got_end = false;
    for (int guard = 0; guard < 8 && !got_end; ++guard) {
        h2::IncomingEvent event;
        if (client->ReadEvent(&event, error) != h2::ConnStatus::kOk) {
            return -1.0;
        }
        if (event.kind == h2::IncomingEvent::Kind::kData &&
            event.stream_id == stream_id && event.end_stream) {
            got_end = true;
        }
    }
    if (!got_end) {
        *error = "client never received response END_STREAM";
        return -1.0;
    }
    const double ms = MsSince(t0);
    *header_bytes += uncompressed;
    return ms;
}

// ---------------------------------------------------------------------------
// epoll 探针
// ---------------------------------------------------------------------------

/// @brief 关掉并释放一个后端（统一异常路径）。
void ShutdownBackend(const io::IOBackendPtr& backend) {
    if (backend) {
        backend->shutdown();
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// 对外入口
// ---------------------------------------------------------------------------

void RunHttp1Matrix(NetConfig cfg) {
    {
        std::lock_guard<std::mutex> lock(State().mu);
        State().stage = "net";
        State().net_config = cfg;
        State().net_cells.clear();
        State().net_cells_total = 0;
        State().net_cells_done = 0;
        State().net_ran = true;
        State().net_running = true;
        State().net_active_index = -1;
        // 先按 (并发档 × 模式) 铺好结果格；之后只改内容不改大小。
        for (const int conc : cfg.concs) {
            for (const char* mode : {"keepalive", "close"}) {
                NetCell cell;
                cell.conc = conc;
                cell.mode = mode;
                cell.stats.Reset(cfg.count);
                State().net_cells.push_back(std::move(cell));
                State().net_cells_total += 1;
            }
        }
    }

    for (std::size_t i = 0; i < State().net_cells.size(); ++i) {
        if (g_stop.load(std::memory_order_relaxed)) {
            break;
        }
        RunOneCell(cfg, i);
    }

    {
        std::lock_guard<std::mutex> lock(State().mu);
        State().net_running = false;
        State().net_active_index = -1;
    }
}

void RunH2Comparison(std::size_t requests) {
    requests = std::clamp<std::size_t>(requests, 1, 20000);
    {
        std::lock_guard<std::mutex> lock(State().mu);
        State().stage = "h2";
        State().h2 = H2Result{};
        State().h2.requests = requests;
        State().h2.h1.Reset(requests);
        State().h2.h2.Reset(requests);
        State().h2.note =
            "HTTP/2 为基座 Connection 经 MemoryTransport 的真实回环（含 HPACK/帧/"
            "流状态机，不含 TCP）；HTTP/1.1 为基座 Parser 的内存序列化/解析对照。";
    }

    // ---- HTTP/1.1 内存回环 ----
    const auto h1_start = Clock::now();
    std::uint64_t h1_bytes = 0;
    std::string h1_error;
    for (std::size_t i = 0; i < requests; ++i) {
        if (g_stop.load(std::memory_order_relaxed)) {
            break;
        }
        const auto t0 = Clock::now();
        http::Request request;
        request.method = http::Method::Get;
        request.target = "/api/ping";
        request.version = "HTTP/1.1";
        request.header.set("Host", "demo06.local");
        request.header.set("User-Agent", "go2cpp-demo06");
        request.header.set("Accept", "*/*");
        const std::string wire = request.to_string();

        http::Parser request_parser;
        http::Request parsed_request;
        const http::ParseResult request_result = request_parser.feed(wire, parsed_request);
        if (request_result.state != http::ParseState::Complete) {
            h1_error = "HTTP/1.1 request parse failed: " + request_result.error;
            break;
        }

        http::Response response;
        response.status = http::Status::OK;
        response.header.set("Content-Type", "text/plain");
        response.header.set("Content-Length", "2");
        response.body = "ok";
        const std::string response_wire = response.to_string();

        http::Parser response_parser;
        http::Response parsed_response;
        const http::ParseResult response_result =
            response_parser.feed(response_wire, parsed_response);
        if (response_result.state != http::ParseState::Complete) {
            h1_error = "HTTP/1.1 response parse failed: " + response_result.error;
            break;
        }
        h1_bytes += wire.size() + response_wire.size();
        const double ms = MsSince(t0);
        std::lock_guard<std::mutex> lock(State().mu);
        State().h2.h1.Add(ms, true);
        State().h2.h1.elapsed_ms = MsSince(h1_start);
        State().h2.h1.bytes = h1_bytes;
    }
    {
        std::lock_guard<std::mutex> lock(State().mu);
        State().h2.h1.bytes = h1_bytes;
        State().h2.h1.elapsed_ms = MsSince(h1_start);
        State().h2.h1.finished = true;
        State().h2.h1.fail = State().h2.h1.done - State().h2.h1.ok;
        if (!h1_error.empty()) {
            State().h2.h1.last_error = h1_error;
        }
        State().h2.h1_bytes = h1_bytes;
    }
    if (!h1_error.empty()) {
        std::lock_guard<std::mutex> lock(State().mu);
        State().h2.error = h1_error;
        State().h2.note = "HTTP/1.1 内存回环失败：" + h1_error;
        return;
    }

    // ---- HTTP/2 回环 ----
    h2::MemoryTransport client_transport;
    h2::MemoryTransport server_transport;
    h2::Connection* client = nullptr;
    h2::Connection* server = nullptr;
    std::string h2_error;
    const auto h2_start = Clock::now();
    std::uint64_t h2_bytes = 0;
    std::size_t header_bytes = 0;

    if (!SetupH2Pair(&client_transport, &server_transport, &client, &server,
                     &h2_error)) {
        std::lock_guard<std::mutex> lock(State().mu);
        State().h2.ok = false;
        State().h2.skipped = true;
        State().h2.error = "HTTP/2 握手失败: " + h2_error;
        State().h2.note = "HTTP/2 不可用（握手失败），已跳过对比：" + h2_error;
        return;
    }

    for (std::size_t i = 0; i < requests; ++i) {
        if (g_stop.load(std::memory_order_relaxed)) {
            break;
        }
        const double ms = H2RoundTrip(client, server, &client_transport,
                                      &server_transport, &h2_bytes,
                                      &header_bytes, &h2_error);
        if (ms < 0.0) {
            break;
        }
        std::lock_guard<std::mutex> lock(State().mu);
        State().h2.h2.Add(ms, true);
        State().h2.h2.elapsed_ms = MsSince(h2_start);
        State().h2.h2.bytes = h2_bytes;
    }

    delete client;
    delete server;

    {
        std::lock_guard<std::mutex> lock(State().mu);
        State().h2.h2.bytes = h2_bytes;
        State().h2.h2.elapsed_ms = MsSince(h2_start);
        State().h2.h2.finished = true;
        State().h2.h2.fail = State().h2.h2.done - State().h2.h2.ok;
        if (!h2_error.empty()) {
            State().h2.h2.last_error = h2_error;
        }
        State().h2.h2_bytes = h2_bytes;
        State().h2.ok = State().h2.h2.done > 0 && h2_error.empty();
        State().h2.error = h2_error;
        if (header_bytes > 0 && h2_bytes > 0) {
            State().h2.hpack_ratio =
                static_cast<double>(header_bytes) / static_cast<double>(h2_bytes);
        }
        // 两侧都完成时保留一句可读结论（UI 直接显示）。
        char note[256];
        std::snprintf(note, sizeof(note),
                      "同一请求各 %zu 次：HTTP/1.1 平均 %.3f ms，HTTP/2 平均 %.3f ms；"
                      "HTTP/2 线上 %llu B，头压缩收益 %.2fx。",
                      State().h2.h2.done, State().h2.h1.Avg(),
                      State().h2.h2.Avg(),
                      static_cast<unsigned long long>(h2_bytes),
                      State().h2.hpack_ratio);
        State().h2.note = note;
    }
}

void RunIoProbe(std::size_t rounds) {
    rounds = std::clamp<std::size_t>(rounds, 1, 5000);
    {
        std::lock_guard<std::mutex> lock(State().mu);
        State().stage = "io";
        State().io = IoProbeResult{};
        State().io.rounds = rounds;
        State().io.backend = io::DefaultBackendName();
        State().io.wake.Reset(rounds);
    }

    // 显式要 epoll：非 Linux 平台会拿不到实例，此时回落到默认后端。
    io::IOBackendPtr backend = io::CreateBackend("epoll");
    std::string backend_note;
    if (!backend) {
        backend = io::CreateBackend();
        if (!backend) {
            std::lock_guard<std::mutex> lock(State().mu);
            State().io.skipped = true;
            State().io.note = "当前平台没有可用的 IO 后端：" +
                              io::LastBackendCreateError();
            return;
        }
        backend_note = "epoll 不可用，已回落到默认后端 " + io::DefaultBackendName();
    }

    int init_error = 0;
    if (!backend->initialize(&init_error)) {
        std::lock_guard<std::mutex> lock(State().mu);
        State().io.skipped = true;
        State().io.error = "backend->initialize 失败，errno=" +
                           std::to_string(init_error);
        State().io.note = "IO 后端初始化失败，未执行探针。";
        return;
    }

    // 一对真实本地 TCP socket：listener 只用来拿一个临时端口。
    auto listener = net::ListenTCP("127.0.0.1", 0);
    if (!listener) {
        ShutdownBackend(backend);
        std::lock_guard<std::mutex> lock(State().mu);
        State().io.error = "ListenTCP(127.0.0.1:0) 失败";
        return;
    }
    const auto local = listener->local_address();
    const auto* local_ip = dynamic_cast<const net::IPAddress*>(local.get());
    if (local_ip == nullptr || local_ip->port() == 0) {
        ShutdownBackend(backend);
        std::lock_guard<std::mutex> lock(State().mu);
        State().io.error = "listener 没有拿到本地端口";
        return;
    }
    const std::uint16_t port = local_ip->port();
    auto connection = net::DialTCP("127.0.0.1", port, milliseconds(1000));
    auto accepted = listener->accept(milliseconds(1000));
    if (!connection || !accepted) {
        ShutdownBackend(backend);
        std::lock_guard<std::mutex> lock(State().mu);
        State().io.error = "本地 socket 对建立失败（DialTCP/accept）";
        return;
    }

    const std::uint64_t token = 1;
    const auto interest = static_cast<std::uint32_t>(io::BackendEventFlag::kReadable);
    // 注册**接收端**（accepted）：从 connection 写、在 accepted 上等可读。
    // 注册发送端会永远等不到 EPOLLIN（本端发出的数据不会让自己可读）。
    const int add_rc =
        backend->add_or_modify(accepted->fd(), interest, token, false);
    if (add_rc != 0) {
        ShutdownBackend(backend);
        std::lock_guard<std::mutex> lock(State().mu);
        State().io.error = "add_or_modify 失败，errno=" + std::to_string(add_rc);
        return;
    }

    std::uint64_t waits = 0;
    std::uint64_t ready = 0;
    std::uint64_t timeouts = 0;
    std::size_t registered_peak = 1;
    std::string error;
    const auto probe_start = Clock::now();
    char recv_buffer[8];

    for (std::size_t i = 0; i < rounds; ++i) {
        if (g_stop.load(std::memory_order_relaxed)) {
            break;
        }
        const char byte = 'x';
        const auto sent = connection->send(&byte, 1);
        if (!sent.ok() || sent.transferred != 1) {
            error = "send 失败";
            break;
        }
        const auto t0 = Clock::now();
        io::BackendEvent events[4];
        const int count = backend->wait(events, 4, 1000);
        const double ms = MsSince(t0);
        waits += 1;
        if (count > 0) {
            ready += static_cast<std::uint64_t>(count);
            {
                std::lock_guard<std::mutex> lock(State().mu);
                State().io.wake.Add(ms, true);
                State().io.wake.elapsed_ms = MsSince(probe_start);
            }
        } else if (count == 0) {
            timeouts += 1;
        } else {
            error = "backend->wait 返回负值 " + std::to_string(count);
            break;
        }
        // 必须把可读数据读掉：epoll 边缘触发下不读不会再通知。
        const auto drained = accepted->recv(recv_buffer, sizeof(recv_buffer), 0,
                                            milliseconds(200));
        if (!drained.ok()) {
            error = "accepted->recv 失败";
            break;
        }
    }

    backend->remove(accepted->fd());
    ShutdownBackend(backend);

    std::lock_guard<std::mutex> lock(State().mu);
    State().io.ok = State().io.wake.done > 0;
    State().io.registered_peak = registered_peak;
    State().io.waits = waits;
    State().io.ready_events = ready;
    State().io.timeouts = timeouts;
    State().io.wake.finished = true;
    State().io.wake.fail = State().io.wake.done - State().io.wake.ok;
    State().io.error = error;
    if (State().io.note.empty()) {
        State().io.note = backend_note.empty()
                              ? "真实 epoll 后端：注册一对本地 socket，每轮写 1 字节后"
                                "等就绪。"
                              : backend_note;
    }
    if (!error.empty()) {
        State().io.note += "（提前结束：" + error + "）";
    }
}

void RunPublicProbe() {
    {
        std::lock_guard<std::mutex> lock(State().mu);
        State().stage = "pub";
        State().pub = PublicProbe{};
        State().pub.host = kPublicHost;
        State().pub.port = kPublicPort;
        State().pub.at = NowDateTime();
    }

    const auto t0 = Clock::now();
    auto socket = net::DialTCP(kPublicHost, kPublicPort, milliseconds(3000));
    const double ms = MsSince(t0);

    std::lock_guard<std::mutex> lock(State().mu);
    if (socket) {
        State().pub.ok = true;
        State().pub.connect_ms = ms;
        State().pub.note =
            "TCP 连接成功（只读探针，未发送任何应用层字节）；该端口是 TLS，"
            "基座 http::Client 只有明文入口，因此不做 https GET。";
    } else {
        State().pub.ok = false;
        State().pub.connect_ms = ms;
        State().pub.error = "DialTCP 失败（3s 超时/网络不可达）";
        State().pub.note = "公网探针失败；不伪造成功数据。";
    }
}

}  // namespace demo06
