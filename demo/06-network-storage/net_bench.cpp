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

/// @brief 多路复用子实验的请求头（与前面的回环对比共用同一组头）。
std::vector<h2::HeaderField> MuxRequestHeaders() {
    return {
        {":method", "GET"},
        {":scheme", "http"},
        {":path", "/api/mux"},
        {":authority", "demo06.local"},
        {"user-agent", "go2cpp-demo06"},
        {"accept", "*/*"},
    };
}

/// @brief 把 `from` 写出的字节搬给 `to` 的 inbound，返回搬移字节数。
std::size_t PumpTransport(h2::MemoryTransport* from, h2::MemoryTransport* to) {
    std::vector<std::uint8_t> bytes = from->TakeOutbound();
    const std::size_t count = bytes.size();
    if (count > 0) {
        to->PushInbound(bytes);
    }
    return count;
}

/**
 * @brief 构造一个最小 TLS 1.2 ClientHello（带 SNI、固定 random，便于复算）。
 * @param host 目标主机名（SNI）。
 * @return 完整的 TLS 记录字节（record header + handshake）。
 * @details 这里手写握手字节，是为了在不引入 TLS 库的前提下验证「对端是否
 *          真的在讲 TLS」。只读记录头，不完成握手，也不伪造 https 结果。
 */
std::vector<std::uint8_t> BuildTlsClientHello(const std::string& host) {
    std::vector<std::uint8_t> body;
    auto put16 = [](std::vector<std::uint8_t>& out, std::uint16_t value) {
        out.push_back(static_cast<std::uint8_t>(value >> 8));
        out.push_back(static_cast<std::uint8_t>(value & 0xff));
    };
    auto put24 = [](std::vector<std::uint8_t>& out, std::size_t value) {
        out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xff));
        out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xff));
        out.push_back(static_cast<std::uint8_t>(value & 0xff));
    };

    put16(body, 0x0303);  // client_version = TLS 1.2
    for (int i = 0; i < 32; ++i) {
        body.push_back(static_cast<std::uint8_t>(i));  // 固定 random
    }
    body.push_back(0x00);  // session_id 长度为 0
    put16(body, 14);       // cipher_suites 长度
    for (const std::uint16_t suite : {0x1301, 0x1302, 0xc02f, 0xc030, 0x009c,
                                      0x002f, 0x000a}) {
        put16(body, suite);
    }
    body.push_back(0x01);  // compression_methods 长度
    body.push_back(0x00);  // null compression

    // 扩展集合：SNI + supported_groups + ec_point_formats +
    // signature_algorithms + extended_master_secret。
    // 只声明 TLS 1.2（不声明 supported_versions），避免服务端选到需要
    // key_share 的 TLS 1.3 路径。
    std::vector<std::uint8_t> extensions;

    std::vector<std::uint8_t> sni;
    put16(sni, static_cast<std::uint16_t>(host.size() + 3));
    sni.push_back(0x00);  // host_name
    put16(sni, static_cast<std::uint16_t>(host.size()));
    sni.insert(sni.end(), host.begin(), host.end());
    put16(extensions, 0x0000);  // extension: server_name
    put16(extensions, static_cast<std::uint16_t>(sni.size()));
    extensions.insert(extensions.end(), sni.begin(), sni.end());

    std::vector<std::uint8_t> groups;
    put16(groups, 4);       // 组列表长度
    put16(groups, 0x001d);  // x25519
    put16(groups, 0x0017);  // secp256r1
    put16(extensions, 0x000a);
    put16(extensions, static_cast<std::uint16_t>(groups.size()));
    extensions.insert(extensions.end(), groups.begin(), groups.end());

    std::vector<std::uint8_t> point_formats;
    point_formats.push_back(0x01);
    point_formats.push_back(0x00);  // uncompressed
    put16(extensions, 0x000b);
    put16(extensions, static_cast<std::uint16_t>(point_formats.size()));
    extensions.insert(extensions.end(), point_formats.begin(),
                      point_formats.end());

    std::vector<std::uint8_t> sigalgs;
    put16(sigalgs, 8);  // 4 个算法
    for (const std::uint16_t algorithm :
         {0x0403, 0x0401, 0x0804, 0x0201}) {
        put16(sigalgs, algorithm);
    }
    put16(extensions, 0x000d);
    put16(extensions, static_cast<std::uint16_t>(sigalgs.size()));
    extensions.insert(extensions.end(), sigalgs.begin(), sigalgs.end());

    put16(extensions, 0x0017);  // extended_master_secret
    put16(extensions, 0);

    put16(body, static_cast<std::uint16_t>(extensions.size()));
    body.insert(body.end(), extensions.begin(), extensions.end());

    std::vector<std::uint8_t> out;
    out.push_back(0x16);  // content_type = handshake
    put16(out, 0x0301);   // legacy_record_version
    put16(out, static_cast<std::uint16_t>(body.size() + 4));
    out.push_back(0x01);  // HandshakeType.client_hello
    put24(out, body.size());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

/**
 * @brief 发送 ClientHello 并读取 ServerHello 的 TLS 记录头。
 * @param socket 已建立的 TCP 连接。
 * @param host   SNI 主机名。
 * @param elapsed_ms [out] 从发送到读到记录头的耗时。
 * @param version    [out] 记录层版本描述（如 "TLS record 0x0303"）。
 * @param error      [out] 失败原因。
 * @return true 表示对端返回了 TLS handshake 记录（0x16）。
 * @note 只读 5 字节记录头，**不完成** TLS 握手、不发送 HTTP 请求；
 *       失败时如实写 error，不把 TCP 连通当成 https 成功。
 */
bool ProbeTlsHandshake(net::Socket* socket, const std::string& host,
                       double* elapsed_ms, std::string* version,
                       std::string* error) {
    const auto t0 = Clock::now();
    const std::vector<std::uint8_t> hello = BuildTlsClientHello(host);
    const auto sent = socket->send(hello.data(), hello.size());
    if (!sent.ok() || sent.transferred < 0 ||
        static_cast<std::size_t>(sent.transferred) != hello.size()) {
        *error = "ClientHello 发送失败";
        return false;
    }
    std::uint8_t header[7] = {0, 0, 0, 0, 0, 0, 0};
    std::size_t got = 0;
    while (got < sizeof(header)) {
        const auto received = socket->recv(header + got, sizeof(header) - got, 0,
                                           std::chrono::milliseconds(3000));
        if (!received.ok() || received.transferred == 0) {
            *error = "未收到 TLS 记录头（对端可能不是 TLS 或超时）";
            return false;
        }
        got += received.transferred;
    }
    *elapsed_ms = MsSince(t0);
    if (header[0] == 0x15) {
        // Alert 记录：level(1) + description(1)，description 在 header[6]。
        char buf[96];
        std::snprintf(buf, sizeof(buf),
                      "对端返回 TLS alert（description=%u，可能是协议版本/"
                      "密码套件不匹配）",
                      static_cast<unsigned>(header[6]));
        *error = buf;
        return false;
    }
    if (header[0] != 0x16) {
        char buf[96];
        std::snprintf(buf, sizeof(buf),
                      "对端首个记录不是 TLS handshake（type=0x%02x）", header[0]);
        *error = buf;
        return false;
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "TLS record 0x%02x%02x", header[1], header[2]);
    *version = buf;
    return true;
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

/**
 * @brief 多路复用 / 队头阻塞子实验（内存回环，可复算）。
 *
 * ## 场景
 * 一个慢流（`slow_kb`）排在最前，后面 `streams-1` 个快流（`body_kb`）。
 * - HTTP/1.1：一条连接串行，慢请求不传完，后面的快请求只能排队，
 *   所以「快请求完成时刻」天然被慢请求拖后 —— 这就是队头阻塞（HOL）。
 * - HTTP/2：同一个连接上所有流同时打开，服务端先回快流、最后回慢流；
 *   快请求的完成时刻不受慢流影响。
 *
 * ## 指标
 * `mux_h1_fast_avg_ms`（HTTP/1.1 快请求平均完成时刻）对
 * `mux_h2_fast_avg_ms`（HTTP/2 快流平均完成时刻），以及两者总耗时。
 * 两侧跑同样的 body 字节数与真实的 Parser/帧编解码，结果可复算。
 *
 * @note 这是**内存回环**，不含 TCP RTT；只演示「单连接上的排队语义」。
 *       基座 http2 只有 `MemoryTransport`，没有 TCP Transport，因此不做
 *       真实 TCP 上的 HTTP/2 对比（README「未做项」如实写明）。
 */
void RunH2MuxExperiment(std::size_t streams, std::size_t body_kb,
                        std::size_t slow_kb) {
    streams = std::clamp<std::size_t>(streams, 2, 16);
    body_kb = std::clamp<std::size_t>(body_kb, 1, 16);
    slow_kb = std::clamp<std::size_t>(slow_kb, 1, 256);
    const std::size_t body_bytes = body_kb * 1024;
    const std::size_t slow_bytes = slow_kb * 1024;

    // ---- 1) HTTP/1.1：单连接串行，慢请求排最前 ----
    std::vector<double> h1_fast;
    double h1_slow = 0.0;
    std::string h1_error;
    const auto h1_start = Clock::now();
    for (std::size_t i = 0; i < streams; ++i) {
        const bool is_slow = (i == 0);
        const std::size_t body_size = is_slow ? slow_bytes : body_bytes;
        http::Request request;
        request.method = http::Method::Get;
        request.target = is_slow ? "/api/mux/slow" : "/api/mux/fast";
        request.version = "HTTP/1.1";
        request.header.set("Host", "demo06.local");
        request.header.set("User-Agent", "go2cpp-demo06");
        request.header.set("Accept", "*/*");
        const std::string request_wire = request.to_string();

        http::Parser request_parser;
        http::Request parsed_request;
        if (request_parser.feed(request_wire, parsed_request).state !=
            http::ParseState::Complete) {
            h1_error = "HTTP/1.1 请求解析失败";
            break;
        }
        http::Response response;
        response.status = http::Status::OK;
        response.header.set("Content-Type", "application/octet-stream");
        response.header.set("Content-Length", std::to_string(body_size));
        response.body.assign(body_size, 'x');
        const std::string response_wire = response.to_string();

        http::Parser response_parser;
        http::Response parsed_response;
        if (response_parser.feed(response_wire, parsed_response).state !=
            http::ParseState::Complete) {
            h1_error = "HTTP/1.1 响应解析失败";
            break;
        }
        const double at = MsSince(h1_start);
        if (is_slow) {
            h1_slow = at;
        } else {
            h1_fast.push_back(at);
        }
    }
    const double h1_total = MsSince(h1_start);

    // ---- 2) HTTP/2：同一连接上的多流 ----
    h2::MemoryTransport client_transport;
    h2::MemoryTransport server_transport;
    h2::Connection* client = nullptr;
    h2::Connection* server = nullptr;
    std::string error;
    bool ok = h1_error.empty();
    std::vector<double> h2_fast;
    double h2_slow = 0.0;
    std::uint64_t h2_bytes = 0;
    const auto h2_start = Clock::now();

    if (ok && !SetupH2Pair(&client_transport, &server_transport, &client,
                           &server, &error)) {
        ok = false;
        error = "HTTP/2 握手失败: " + error;
    }

    std::vector<std::uint32_t> stream_ids(streams, 0);
    if (ok) {
        for (std::size_t i = 0; i < streams; ++i) {
            error.clear();
            if (client->StartRequest(MuxRequestHeaders(), true, &stream_ids[i],
                                     &error) != h2::ConnStatus::kOk) {
                ok = false;
                error = "StartRequest 失败: " + error;
                break;
            }
        }
    }
    if (ok) {
        h2_bytes += PumpTransport(&client_transport, &server_transport);
    }

    // 服务端读完全部请求 HEADERS（可能夹带 SETTINGS/ACK）。
    std::size_t seen_headers = 0;
    while (ok && seen_headers < streams) {
        h2::IncomingEvent event;
        error.clear();
        if (server->ReadEvent(&event, &error) != h2::ConnStatus::kOk) {
            ok = false;
            error = "服务端读请求失败: " + error;
            break;
        }
        if (event.kind == h2::IncomingEvent::Kind::kHeaders) {
            ++seen_headers;
        }
    }

    // 读客户端事件直到指定流结束；成功时写完成时刻。
    auto read_until_end = [&](std::uint32_t stream_id, double* at) -> bool {
        for (int guard = 0; guard < 64; ++guard) {
            h2::IncomingEvent event;
            error.clear();
            if (client->ReadEvent(&event, &error) != h2::ConnStatus::kOk) {
                error = "客户端读响应失败: " + error;
                return false;
            }
            if (event.kind == h2::IncomingEvent::Kind::kData &&
                event.stream_id == stream_id && event.end_stream) {
                *at = MsSince(h2_start);
                return true;
            }
        }
        error = "客户端在 64 个事件内没有读到 END_STREAM";
        return false;
    };

    // 让服务端读掉客户端回的 WINDOW_UPDATE：只把字节 Push 进 inbound 不会
    // 更新发送窗口，必须走 ReadEvent 消费控制帧才会刷新 m_remote_window。
    auto drain_window_updates = [&]() {
        if (server == nullptr) {
            return;
        }
        for (int guard = 0; guard < 512; ++guard) {
            h2::IncomingEvent event;
            std::string drain_error;
            if (server->ReadEvent(&event, &drain_error) != h2::ConnStatus::kOk) {
                break;
            }
        }
    };

    // 读客户端一个 DATA 事件（跳过 HEADERS 等），返回是否 END_STREAM。
    auto read_one_data = [&](std::uint32_t stream_id, bool* end_stream) -> bool {
        for (int guard = 0; guard < 16; ++guard) {
            h2::IncomingEvent event;
            error.clear();
            if (client->ReadEvent(&event, &error) != h2::ConnStatus::kOk) {
                error = "客户端读响应失败: " + error;
                return false;
            }
            if (event.kind == h2::IncomingEvent::Kind::kData &&
                event.stream_id == stream_id) {
                *end_stream = event.end_stream;
                return true;
            }
        }
        error = "客户端 16 个事件内没有读到 DATA";
        return false;
    };

    // 服务端先回快流（逐流 HEADERS + 8KiB 分块 DATA），最后回慢流。
    auto respond = [&](std::uint32_t stream_id, std::size_t body_size) -> bool {
        const std::vector<h2::HeaderField> headers = {
            {":status", "200"},
            {"content-type", "application/octet-stream"},
            {"content-length", std::to_string(body_size)},
        };
        error.clear();
        if (server->SendResponseHeaders(stream_id, headers, false, &error) !=
            h2::ConnStatus::kOk) {
            error = "SendResponseHeaders 失败: " + error;
            return false;
        }
        std::size_t remaining = body_size;
        while (remaining > 0) {
            const std::size_t chunk = std::min<std::size_t>(8192, remaining);
            std::vector<std::uint8_t> data(chunk, 'x');
            const bool last = (chunk == remaining);
            error.clear();
            if (server->WriteData(stream_id, data, last, &error) !=
                h2::ConnStatus::kOk) {
                error = "WriteData 失败: " + error;
                return false;
            }
            remaining -= chunk;
        }
        return true;
    };

    if (ok) {
        for (std::size_t i = 1; i < streams; ++i) {
            const std::uint32_t stream_id = stream_ids[i];
            if (!respond(stream_id, body_bytes)) {
                ok = false;
                break;
            }
            h2_bytes += PumpTransport(&server_transport, &client_transport);
            double at = 0.0;
            if (!read_until_end(stream_id, &at)) {
                ok = false;
                break;
            }
            h2_fast.push_back(at);
            // 客户端消费 DATA 后会回 WINDOW_UPDATE：交给服务端并消费掉，
            // 否则发送窗口会一路扣减到 0（大 body 时表现为 kFlowControl）。
            h2_bytes += PumpTransport(&client_transport, &server_transport);
            drain_window_updates();
        }
    }
    if (ok) {
        // 慢流开始前再清一次窗口更新，确保有足够的发送窗口起步。
        drain_window_updates();
        const std::uint32_t slow_id = stream_ids[0];
        const std::vector<h2::HeaderField> slow_headers = {
            {":status", "200"},
            {"content-type", "application/octet-stream"},
            {"content-length", std::to_string(slow_bytes)},
        };
        error.clear();
        if (server->SendResponseHeaders(slow_id, slow_headers, false, &error) !=
            h2::ConnStatus::kOk) {
            ok = false;
            error = "SendResponseHeaders(慢流) 失败: " + error;
        }
        std::size_t remaining = slow_bytes;
        while (ok && remaining > 0) {
            // 4KiB 一帧：即使连接窗口只剩几 KiB 也能推进；每帧后客户端
            // 消费并回 WINDOW_UPDATE，服务端再读掉，慢流不会一次性撞窗口。
            const std::size_t chunk = std::min<std::size_t>(4096, remaining);
            std::vector<std::uint8_t> data(chunk, 'x');
            const bool last = (chunk == remaining);
            error.clear();
            if (server->WriteData(slow_id, data, last, &error) !=
                h2::ConnStatus::kOk) {
                ok = false;
                error = "WriteData(慢流) 失败: " + error;
                break;
            }
            remaining -= chunk;
            h2_bytes += PumpTransport(&server_transport, &client_transport);
            bool end_stream = false;
            if (!read_one_data(slow_id, &end_stream)) {
                ok = false;
                break;
            }
            if (end_stream) {
                h2_slow = MsSince(h2_start);
            }
            h2_bytes += PumpTransport(&client_transport, &server_transport);
            drain_window_updates();
        }
    }
    const double h2_total = MsSince(h2_start);

    delete client;
    delete server;

    auto average = [](const std::vector<double>& values) {
        if (values.empty()) {
            return 0.0;
        }
        double sum = 0.0;
        for (const double value : values) {
            sum += value;
        }
        return sum / static_cast<double>(values.size());
    };
    const double h1_fast_avg = average(h1_fast);
    const double h2_fast_avg = average(h2_fast);
    const double speedup =
        (h1_fast_avg > 0.0 && h2_fast_avg > 0.0) ? h1_fast_avg / h2_fast_avg : 0.0;

    std::lock_guard<std::mutex> lock(State().mu);
    H2Result& result = State().h2;
    result.mux_ok = ok;
    result.mux_streams = streams;
    result.mux_body_kb = body_kb;
    result.mux_slow_kb = slow_kb;
    result.mux_h2_bytes = h2_bytes;
    result.mux_h1_total_ms = h1_total;
    result.mux_h2_total_ms = h2_total;
    result.mux_h1_fast_avg_ms = h1_fast_avg;
    result.mux_h2_fast_avg_ms = h2_fast_avg;
    result.mux_h1_slow_ms = h1_slow;
    result.mux_h2_slow_ms = h2_slow;
    result.mux_speedup = speedup;
    result.mux_rows.clear();
    result.mux_rows.push_back({"http/1.1", "slow", std::to_string(slow_kb),
                               std::to_string(h1_slow)});
    for (std::size_t i = 1; i < streams && i - 1 < h1_fast.size(); ++i) {
        result.mux_rows.push_back({"http/1.1", std::to_string(i),
                                   std::to_string(body_kb),
                                   std::to_string(h1_fast[i - 1])});
    }
    result.mux_rows.push_back({"http/2", "slow", std::to_string(slow_kb),
                               std::to_string(h2_slow)});
    for (std::size_t i = 0; i < h2_fast.size(); ++i) {
        result.mux_rows.push_back({"http/2", std::to_string(i + 1),
                                   std::to_string(body_kb),
                                   std::to_string(h2_fast[i])});
    }
    if (ok) {
        result.mux_note =
            std::to_string(streams) + " 条流（1 慢 " +
            std::to_string(slow_kb) + "KiB + " +
            std::to_string(streams - 1) + " 快 " +
            std::to_string(body_kb) + "KiB）：HTTP/1.1 快请求平均 " +
            Fixed(h1_fast_avg, 3) + " ms，HTTP/2 快流平均 " +
            Fixed(h2_fast_avg, 3) + " ms（快流完成时刻提速 " +
            Fixed(speedup, 2) + "x）；两侧总耗时 " + Fixed(h1_total, 3) +
            " / " + Fixed(h2_total, 3) +
            " ms。慢流在前时 HTTP/1.1 后续请求必须排队，HTTP/2 可先完成快流。";
    } else {
        result.mux_note = "多路复用实验失败：" + error;
    }
}

void RunH2Comparison(std::size_t requests, std::size_t streams,
                     std::size_t body_kb, std::size_t slow_kb) {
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
        State().h2.note =
            "同一请求各 " + std::to_string(State().h2.h2.done) +
            " 次：HTTP/1.1 平均 " + Fixed(State().h2.h1.Avg(), 3) +
            " ms，HTTP/2 平均 " + Fixed(State().h2.h2.Avg(), 3) +
            " ms；HTTP/2 线上 " + std::to_string(h2_bytes) +
            " B，头压缩收益 " + Fixed(State().h2.hpack_ratio, 2) + "x。";
    }

    // 多路复用 / 队头阻塞子实验（与固定请求数的协议栈对比相互独立）。
    RunH2MuxExperiment(streams, body_kb, slow_kb);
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
    const double connect_ms = MsSince(t0);

    if (!socket) {
        std::lock_guard<std::mutex> lock(State().mu);
        State().pub.ok = false;
        State().pub.connect_ms = connect_ms;
        State().pub.error = "DialTCP 失败（3s 超时/网络不可达）";
        State().pub.tls_error = "TCP 未连通，未发送 TLS ClientHello";
        State().pub.note = "公网探针失败；不伪造成功数据。";
        return;
    }

    // TCP 已连通：再发一个真实 TLS ClientHello，读 ServerHello 记录头。
    // 只证明「该端口在讲 TLS」，不做 https GET（基座 Client 无 TLS 入口）。
    double tls_ms = 0.0;
    std::string tls_version;
    std::string tls_error;
    const bool tls_ok = ProbeTlsHandshake(socket.get(), kPublicHost, &tls_ms,
                                          &tls_version, &tls_error);
    socket.reset();  // 探测完立即关闭，不发送任何 HTTP 请求

    std::string note;
    if (tls_ok) {
        note = "TCP 连接成功（" + Fixed(connect_ms, 2) +
               " ms）；已发送真实 TLS ClientHello 并读到 ServerHello 记录头（" +
               tls_version + "，" + Fixed(tls_ms, 2) +
               " ms）。该端口是 TLS，基座 http::Client 只有明文入口，因此不做 "
               "https GET。";
    } else {
        note = "TCP 连接成功（" + Fixed(connect_ms, 2) +
               " ms）；TLS 探测未通过：" + tls_error +
               "。基座 http::Client 只有明文入口，因此不做 https GET。";
    }

    std::lock_guard<std::mutex> lock(State().mu);
    State().pub.ok = true;
    State().pub.connect_ms = connect_ms;
    State().pub.tls_ok = tls_ok;
    State().pub.tls_ms = tls_ms;
    State().pub.tls_version = tls_version;
    State().pub.tls_error = tls_error;
    State().pub.note = note;
}

}  // namespace demo06
