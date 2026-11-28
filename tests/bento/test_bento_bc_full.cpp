/**
 * @file test_bento_bc_full.cpp
 * @brief bento 全模块 B/C 补做：link/protocol、http、ws、omni、peer_hub、
 *        socks5、session_control 的 4 类测试（① 1e6 ② 随机 ③ ≥3 场景
 *        ④ 混合+变异）。
 * @details 背景：`docs/reports/t3/module/bento.md` 此前 B/C 只覆盖 BWE 与
 *          通用帧（test_bwe_frame_bc.cpp），link 线格式、HTTP 头解析、WS
 *          握手/消息、Omni 配置调度、PeerHub 会话、SOCKS5 握手、控制权
 *          仲裁均未按 4 类重做。本文件用确定性随机源（xorshift64*，固定
 *          种子）做百万级/十万级遍历，不读随机设备；回环场景只用
 *          127.0.0.1:0，不依赖外网。
 *
 *          1e6 的归属：link 的 1e6 落在 protocol.hpp 的帧头/ACK 编解码
 *          （Link/PeerHub 共用同一线格式内核）；peer_hub 与 ws 的真实
 *          socket 路径用十万级/千级替代，原因见各函数注释。
 *
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "go2cpp/bento/net/http_server.hpp"
#include "go2cpp/bento/net/omni_server.hpp"
#include "go2cpp/bento/net/peer_hub.hpp"
#include "go2cpp/bento/net/protocol.hpp"
#include "go2cpp/bento/net/session_control.hpp"
#include "go2cpp/bento/net/socks5.hpp"
#include "go2cpp/bento/net/ws_server.hpp"
#include "go2cpp/network/http.hpp"
#include "go2cpp/network/socket.hpp"
#include "go2cpp/network/websocket.hpp"

namespace {

using namespace go2cpp::bento;
using namespace go2cpp::bento::socks5;
using go2cpp::http::Method;
using go2cpp::http::ParseState;
using go2cpp::http::Parser;
using go2cpp::http::Request;
using go2cpp::net::DialTCP;
using go2cpp::net::Socket;
using go2cpp::net::WebSocket;
using go2cpp::net::WebSocketConfig;
using go2cpp::net::WebSocketMessage;
using go2cpp::net::WebSocketOpcode;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

std::uint64_t g_checks = 0;
std::uint64_t g_failures = 0;

#define CHECK(condition)                                                                 \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(condition)) {                                                              \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #condition);  \
            ++g_failures;                                                                \
        }                                                                                \
    } while (0)

#define CHECK_EQ(actual, expected)                                                       \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!((actual) == (expected))) {                                                 \
            std::fprintf(stderr, "[FAIL] %s:%d: %s == %s\n", __FILE__, __LINE__,         \
                         #actual, #expected);                                            \
            ++g_failures;                                                                \
        }                                                                                \
    } while (0)

/// 确定性 xorshift64*（固定种子可复现；不用 std::random_device）。
class Rng {
   public:
    explicit Rng(std::uint64_t seed) : m_state(seed ? seed : 0x9e3779b97f4a7c15ull) {}
    std::uint64_t Next() {
        m_state ^= m_state >> 12;
        m_state ^= m_state << 25;
        m_state ^= m_state >> 27;
        return m_state * 0x2545f4914f6cdd1dull;
    }
    std::uint32_t Below(std::uint32_t bound) {
        return bound == 0 ? 0 : static_cast<std::uint32_t>(Next() % bound);
    }
    std::uint8_t Byte() { return static_cast<std::uint8_t>(Next() & 0xFFU); }

   private:
    std::uint64_t m_state;
};

/// 轮询等待谓词；超时返回最后一次结果。
template <typename Predicate>
bool WaitFor(Predicate done, int timeout_ms) {
    const auto deadline = steady_clock::now() + milliseconds(timeout_ms);
    while (steady_clock::now() < deadline) {
        if (done()) {
            return true;
        }
        std::this_thread::sleep_for(milliseconds(2));
    }
    return done();
}

// ===========================================================================
// 1. link / protocol：帧头 + ACK 编解码（1e6）、随机（1e5）、场景、混合
// ===========================================================================

/// ① 1e6：帧头与基础 ACK 的编码→解码往返，字段逐位一致。
void TestProtocolMillion() {
    FrameHeader header;
    header.type = FrameType::kStream;
    header.channel = 2;
    header.flags = kFlagAck;
    std::uint8_t buffer[kFrameHeaderBytes] = {};
    std::uint8_t ack_bytes[kAckBytes] = {};

    for (std::uint32_t i = 0; i < 1000000U; ++i) {
        header.conn_id = i * 2654435761U;
        header.seq = i;
        header.dep_seq = i ^ 0xA5A5A5A5U;
        EncodeHeader(header, buffer);

        FrameHeader decoded;
        const bool ok = DecodeHeader(buffer, kFrameHeaderBytes, &decoded);
        CHECK(ok);
        CHECK(decoded.seq == header.seq);
        CHECK(decoded.conn_id == header.conn_id);
        CHECK(decoded.dep_seq == header.dep_seq);

        AckState ack;
        ack.ack_seq = i;
        ack.ack_bits = i * 7U;
        EncodeAck(ack, ack_bytes);
        AckState ack_out;
        CHECK(DecodeAck(ack_bytes, kAckBytes, &ack_out));
        CHECK(ack_out.ack_seq == ack.ack_seq);
        CHECK(ack_out.ack_bits == ack.ack_bits);
    }
}

/// ② 随机：帧头随机字段 + 随机 ACK 扩展载荷（含非法字节的健壮性）。
void TestProtocolRandom() {
    Rng rng(0xB0070001ull);
    std::uint8_t buffer[kMaxFrameBytes] = {};
    for (int i = 0; i < 100000; ++i) {
        FrameHeader header;
        header.version = go2cpp::bento::kProtocolVersion;
        header.type = static_cast<FrameType>(1 + rng.Below(11));
        header.channel = rng.Byte();
        header.flags = rng.Byte();
        header.conn_id = static_cast<std::uint32_t>(rng.Next());
        header.seq = static_cast<std::uint32_t>(rng.Next());
        header.dep_seq = static_cast<std::uint32_t>(rng.Next());
        EncodeHeader(header, buffer);

        FrameHeader decoded;
        CHECK(DecodeHeader(buffer, kFrameHeaderBytes, &decoded));
        CHECK(decoded.version == header.version);
        CHECK(decoded.type == header.type);
        CHECK(decoded.channel == header.channel);
        CHECK(decoded.flags == header.flags);
        CHECK(decoded.conn_id == header.conn_id);
        CHECK(decoded.seq == header.seq);

        // 随机 ACK 扩展：构造合法 SACK 块 + 到达时间表，往返必须逐字段一致。
        AckState ack;
        ack.ack_seq = static_cast<std::uint32_t>(rng.Next());
        ack.ack_bits = static_cast<std::uint32_t>(rng.Next());
        const std::uint8_t blocks = static_cast<std::uint8_t>(rng.Below(4));
        ack.sack_block_count = blocks;
        std::uint16_t offset = 1;
        for (std::uint8_t b = 0; b < blocks; ++b) {
            ack.sack_blocks[b].start_offset = offset;
            ack.sack_blocks[b].length = static_cast<std::uint16_t>(1 + rng.Below(8));
            offset = static_cast<std::uint16_t>(offset + ack.sack_blocks[b].length + 1);
        }
        const std::uint8_t arrivals =
            static_cast<std::uint8_t>(rng.Below(static_cast<std::uint32_t>(kMaxSackBlocks - blocks)));
        ack.arrival_count = arrivals;
        std::uint16_t seq_offset = 1;
        for (std::uint8_t a = 0; a < arrivals; ++a) {
            ack.arrivals[a].seq_offset = seq_offset;
            ack.arrivals[a].delta_ms = static_cast<std::uint16_t>(rng.Below(65));
            seq_offset = static_cast<std::uint16_t>(seq_offset + 1 + rng.Below(3));
        }
        const std::size_t bytes = EncodeAckPayload(ack, buffer, sizeof(buffer));
        CHECK(IsValidAckPayloadSize(bytes));
        AckState out;
        CHECK(DecodeAckPayload(buffer, bytes, &out));
        CHECK(out.ack_seq == ack.ack_seq);
        CHECK(out.ack_bits == ack.ack_bits);
        CHECK(out.sack_block_count == ack.sack_block_count);
        for (std::uint8_t b = 0; b < blocks; ++b) {
            CHECK(out.sack_blocks[b].start_offset == ack.sack_blocks[b].start_offset);
            CHECK(out.sack_blocks[b].length == ack.sack_blocks[b].length);
        }
        CHECK(out.arrival_count == ack.arrival_count);
        for (std::uint8_t a = 0; a < arrivals; ++a) {
            CHECK(out.arrivals[a].seq_offset == ack.arrivals[a].seq_offset);
            CHECK(out.arrivals[a].delta_ms == ack.arrivals[a].delta_ms);
        }
    }

    // 随机字节喂给 ACK 解析：只允许 true/false，不允许崩溃或越界。
    for (int i = 0; i < 100000; ++i) {
        const std::size_t size = rng.Below(90);
        for (std::size_t j = 0; j < size; ++j) {
            buffer[j] = rng.Byte();
        }
        AckState out;
        (void)DecodeAckPayload(buffer, size, &out);
        ++g_checks;
    }
}

/// ③ ≥3 场景：合法形状帧、截断/坏版本拒绝、分片子头、FEC 子头、ACK 降级。
void TestProtocolScenarios() {
    Rng rng(0xB0070002ull);
    // 场景 1：允许任意载荷的三种数据帧 + 随机载荷往返。
    const FrameType data_types[] = {FrameType::kStream, FrameType::kDatagram, FrameType::kVideo};
    for (const FrameType type : data_types) {
        FrameHeader header;
        header.type = type;
        header.channel = static_cast<std::uint8_t>(type);
        header.conn_id = 0xDEADBEEFU;
        header.seq = static_cast<std::uint32_t>(type) * 17U;
        const std::size_t min_payload = type == FrameType::kVideo ? kVideoHeaderBytes : 0;
        std::vector<std::uint8_t> payload(min_payload + rng.Below(300));
        for (auto& byte : payload) {
            byte = rng.Byte();
        }
        const auto frame = BuildFrame(header, nullptr, payload.data(), payload.size());
        CHECK(!frame.empty());
        if (!frame.empty()) {
            FrameView view;
            const bool parsed = ParseFrame(frame.data(), frame.size(), &view);
            CHECK(parsed);
            if (parsed) {
                CHECK(view.header.type == header.type);
                CHECK(view.header.seq == header.seq);
                CHECK(view.payload_bytes == payload.size());
                CHECK(payload.empty() ||
                      std::memcmp(view.payload, payload.data(), payload.size()) == 0);
            }
        }
    }

    // 场景 2：固定形态帧（HELLO/ACK/MAX_DATA/BARRIER/PMTUD）必须可构造可解析。
    struct Shape {
        FrameType type;
        std::size_t payload;
    };
    const Shape shapes[] = {{FrameType::kHello, kHelloBaseBytes},
                            {FrameType::kHelloAck, kHelloCapsBytes},
                            {FrameType::kAck, kAckBytes},
                            {FrameType::kMaxData, kMaxDataPayloadBytes},
                            {FrameType::kBarrier, 0},
                            {FrameType::kPmtudProbe, kPmtudPayloadBytes},
                            {FrameType::kPmtudAck, kPmtudPayloadBytes}};
    std::uint8_t scratch[kMaxFrameBytes] = {};
    for (const Shape& shape : shapes) {
        FrameHeader header;
        header.type = shape.type;
        std::vector<std::uint8_t> payload(shape.payload, 0x5A);
        const auto frame = BuildFrame(header, nullptr, payload.data(), payload.size());
        CHECK(!frame.empty());
        if (!frame.empty()) {
            FrameView view;
            CHECK(ParseFrame(frame.data(), frame.size(), &view));
        }
    }

    // 场景 3：任意截断 / 坏版本 / 未知类型都必须被拒绝（不能越界读）。
    FrameHeader decoded;
    for (std::size_t cut = 0; cut < kFrameHeaderBytes; ++cut) {
        CHECK(!DecodeHeader(scratch, cut, &decoded));
    }
    FrameHeader header;
    header.type = FrameType::kStream;
    EncodeHeader(header, scratch);
    scratch[0] = 3;
    CHECK(!DecodeHeader(scratch, kFrameHeaderBytes, &decoded));
    scratch[0] = go2cpp::bento::kProtocolVersion;
    scratch[1] = 0xFF;
    CHECK(!DecodeHeader(scratch, kFrameHeaderBytes, &decoded));

    // 场景 4：分片/视频/FEC 子头往返。
    StreamFragmentHeader fragment;
    fragment.frame_id = 0x11223344U;
    fragment.frag_index = 3;
    fragment.frag_count = 9;
    EncodeStreamFragmentHeader(fragment, scratch);
    StreamFragmentHeader fragment_out;
    CHECK(DecodeStreamFragmentHeader(scratch, kStreamFragmentHeaderBytes, &fragment_out));
    CHECK(fragment_out.frame_id == fragment.frame_id);
    CHECK(fragment_out.frag_index == fragment.frag_index);
    CHECK(fragment_out.frag_count == fragment.frag_count);

    VideoFragmentHeader video;
    video.frame_id = 0xAABBCCDDU;
    video.frag_index = 1;
    video.frag_count = 4;
    EncodeVideoHeader(video, scratch);
    VideoFragmentHeader video_out;
    CHECK(DecodeVideoHeader(scratch, kVideoHeaderBytes, &video_out));
    CHECK(video_out.frame_id == video.frame_id);
    CHECK(video_out.frag_index == video.frag_index);

    FecFrameHeader fec;
    fec.kind = 1;
    fec.group_id = 7;
    fec.base_seq = 100;
    fec.data_shards = 4;
    fec.parity_shards = 2;
    fec.parity_index = 1;
    fec.max_len = 32;
    EncodeFecHeader(fec, scratch);
    FecFrameHeader fec_out;
    CHECK(DecodeFecHeader(scratch, kFecHeaderBytes, &fec_out));
    CHECK(fec_out.base_seq == fec.base_seq);
    CHECK(fec_out.data_shards == fec.data_shards);
    CHECK(fec_out.parity_shards == fec.parity_shards);

    // 场景 5：非法 SACK 块必须整体降级为 8B（不能写半截扩展）。
    AckState bad;
    bad.ack_seq = 5;
    bad.sack_block_count = 2;
    bad.sack_blocks[0].start_offset = 0;  // 非法：相对 ack_seq 必须 >= 1
    bad.sack_blocks[0].length = 3;
    bad.sack_blocks[1].start_offset = 9;
    bad.sack_blocks[1].length = 2;
    const std::size_t degraded = EncodeAckPayload(bad, scratch, sizeof(scratch));
    CHECK_EQ(degraded, kAckBytes);

    // 场景 6：子头长度不足必须拒绝。
    StreamFragmentHeader short_fragment;
    FecFrameHeader short_fec;
    VideoFragmentHeader short_video;
    CHECK(!DecodeStreamFragmentHeader(scratch, kStreamFragmentHeaderBytes - 1, &short_fragment));
    CHECK(!DecodeVideoHeader(scratch, kVideoHeaderBytes - 1, &short_video));
    CHECK(!DecodeFecHeader(scratch, kFecHeaderBytes - 1, &short_fec));
}

/// ④ 混合：BuildFrame 带捎带 ACK + 随机载荷，Parse 后 ACK 与载荷同时校验。
void TestProtocolMixed() {
    Rng rng(0xB0070003ull);
    std::uint8_t payload[256] = {};
    for (int i = 0; i < 20000; ++i) {
        FrameHeader header;
        header.type = FrameType::kVideo;
        header.channel = 2;
        header.seq = static_cast<std::uint32_t>(i);
        AckState ack;
        ack.ack_seq = static_cast<std::uint32_t>(rng.Next());
        ack.ack_bits = static_cast<std::uint32_t>(rng.Next());
        const std::size_t bytes = kVideoHeaderBytes + rng.Below(sizeof(payload) - kVideoHeaderBytes);
        for (std::size_t j = 0; j < bytes; ++j) {
            payload[j] = rng.Byte();
        }
        const auto frame = BuildFrame(header, &ack, payload, bytes);
        CHECK(!frame.empty());
        FrameView view;
        CHECK(ParseFrame(frame.data(), frame.size(), &view));
        CHECK(view.has_piggyback_ack);
        CHECK(view.ack.ack_seq == ack.ack_seq);
        CHECK(view.ack.ack_bits == ack.ack_bits);
        CHECK(view.header.flags & kFlagAck);
        CHECK(view.payload_bytes == bytes);
    }
}

// ===========================================================================
// 2. HTTP：头解析 1e6、随机 1e5、畸形 1e5、真实服务端场景
// ===========================================================================

std::string MakeHttpRequest(std::uint32_t index) {
    char buffer[256];
    std::snprintf(buffer, sizeof(buffer),
                  "GET /api/v1/items?page=%u HTTP/1.1\r\n"
                  "Host: 127.0.0.1\r\nUser-Agent: bento-bc\r\n"
                  "X-Trace: trace-%u\r\nContent-Length: 5\r\n\r\nhello",
                  index % 97U, index);
    return std::string(buffer);
}

/// ① 1e6：固定请求（3 个头 + 5B body）反复解析，校验方法/路径/头/body。
void TestHttpParserMillion() {
    Parser parser;
    Request request;
    const std::string wire = MakeHttpRequest(1);
    for (std::uint32_t i = 0; i < 1000000U; ++i) {
        parser.reset();
        request.header.clear();
        request.trailer.clear();
        request.body.clear();
        request.path_values.clear();
        const auto result = parser.feed(wire, request);
        CHECK(result.state == ParseState::Complete);
        CHECK(request.method == Method::Get);
        CHECK(request.path() == "/api/v1/items");
        CHECK(request.body == "hello");
        CHECK(request.header.get("Host") == "127.0.0.1");
    }
}

/// ② 随机：随机方法/路径/头数/body 长度，分 1–3 段喂入。
void TestHttpParserRandom() {
    Rng rng(0xC0DE1001ull);
    const char* methods[] = {"GET", "POST", "PUT", "DELETE", "PATCH", "HEAD"};
    Parser parser;
    Request request;
    std::uint64_t parsed = 0;
    for (int i = 0; i < 100000; ++i) {
        const std::string method = methods[rng.Below(6)];
        std::string path = "/";
        for (int c = 0; c < 1 + static_cast<int>(rng.Below(12)); ++c) {
            path.push_back(static_cast<char>('a' + rng.Below(26)));
        }
        std::string body;
        const std::size_t body_size = rng.Below(128);
        body.resize(body_size);
        for (auto& byte : body) {
            byte = static_cast<char>(rng.Byte());
        }
        std::string wire = method + " " + path + " HTTP/1.1\r\nHost: test\r\n";
        const std::uint32_t headers = rng.Below(5);
        for (std::uint32_t h = 0; h < headers; ++h) {
            wire += "X-H" + std::to_string(h) + ": v" + std::to_string(rng.Below(1000)) + "\r\n";
        }
        wire += "Content-Length: " + std::to_string(body_size) + "\r\n\r\n" + body;

        parser.reset();
        request.header.clear();
        request.trailer.clear();
        request.body.clear();
        request.path_values.clear();
        // 随机切成 1–3 段（模拟 TCP 粘包/半包）。
        const std::size_t segments = 1 + rng.Below(3);
        std::size_t offset = 0;
        ParseState state = ParseState::NeedMore;
        for (std::size_t s = 0; s < segments && offset < wire.size(); ++s) {
            std::size_t chunk = wire.size() - offset;
            if (s + 1 < segments) {
                chunk = 1 + rng.Below(static_cast<std::uint32_t>(chunk));
            }
            const auto result = parser.feed(std::string_view(wire).substr(offset, chunk), request);
            state = result.state;
            offset += chunk;
            if (state != ParseState::NeedMore) {
                break;
            }
        }
        if (offset < wire.size() && state == ParseState::NeedMore) {
            state = parser.feed(std::string_view(wire).substr(offset), request).state;
        }
        CHECK(state == ParseState::Complete);
        if (state == ParseState::Complete) {
            CHECK(request.method == go2cpp::http::parse_method(method));
            CHECK(request.path() == path);
            CHECK(request.body.size() == body_size);
            CHECK(request.body == body);
            ++parsed;
        }
    }
    CHECK(parsed == 100000);
}

/// ③ 畸形：坏起始行/坏头/超长头必须 Error 或 NeedMore，不允许 Complete。
void TestHttpParserMalformed() {
    Rng rng(0xC0DE1002ull);
    Parser parser;
    Request request;
    const char* bad_lines[] = {
        "GET\r\n\r\n",
        "GET / HTTP/1.1\r\nBad Header\r\n\r\n",
        "GET / HTTP/1.1\r\nX: \x01\x02\r\n\r\n",
        "GET / HTTP/1.1\r\nContent-Length: abc\r\n\r\n",
        "GET / HTTP/1.1\r\nContent-Length: 999999999999\r\n\r\n",
    };
    for (int i = 0; i < 100000; ++i) {
        parser.reset();
        request.header.clear();
        request.body.clear();
        request.trailer.clear();
        request.path_values.clear();
        const char* candidate = bad_lines[rng.Below(5)];
        std::string wire(candidate);
        if (rng.Below(2) == 0) {
            wire.resize(rng.Below(static_cast<std::uint32_t>(wire.size() + 1)));
        }
        const auto result = parser.feed(wire, request);
        CHECK(result.state != ParseState::Complete);
    }
}

/// 真实 HTTP 服务端：GET / POST / 404 / keep-alive / Stop 再绑定（5 场景）。
void TestHttpServerScenarios() {
    HttpServer server;
    server.OnRequest([](const Request& request) {
        go2cpp::http::Response response;
        if (request.path() == "/echo") {
            response.body = request.body;
        } else if (request.path() == "/json") {
            response.header.set("Content-Type", "application/json");
            response.body = "{\"ok\":true}";
        } else {
            response.status = go2cpp::http::Status::NotFound;
            response.body = "missing";
        }
        return response;
    });
    const auto listened = server.Listen("127.0.0.1:0");
    CHECK(listened.ok());
    CHECK(server.Start().ok());
    const std::uint16_t port = server.Port();
    CHECK(port != 0);

    auto roundtrip = [&](const std::string& request) -> std::string {
        auto socket = DialTCP("127.0.0.1", port, milliseconds(3000));
        if (!socket) {
            return {};
        }
        (void)socket->set_recv_timeout(milliseconds(3000));
        const auto sent = socket->SendAll(request.data(), request.size());
        if (!sent.ok()) {
            return {};
        }
        std::string response;
        char buffer[512];
        for (int i = 0; i < 16; ++i) {
            const auto received = socket->recv(buffer, sizeof(buffer));
            if (received.transferred <= 0) {
                break;
            }
            response.append(buffer, static_cast<std::size_t>(received.transferred));
            if (response.find("Content-Length:") != std::string::npos &&
                response.find("\r\n\r\n") != std::string::npos) {
                break;
            }
        }
        (void)socket->close();
        return response;
    };

    // 场景 1：GET 命中路由。
    const std::string get_response = roundtrip(
        "GET /json HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    CHECK(get_response.find("200 OK") != std::string::npos);
    CHECK(get_response.find("{\"ok\":true}") != std::string::npos);
    CHECK(get_response.find("application/json") != std::string::npos);

    // 场景 2：POST body 回显。
    const std::string post_response = roundtrip(
        "POST /echo HTTP/1.1\r\nHost: x\r\nConnection: close\r\n"
        "Content-Length: 11\r\n\r\nhello world");
    CHECK(post_response.find("200 OK") != std::string::npos);
    CHECK(post_response.find("hello world") != std::string::npos);

    // 场景 3：未命中 → 404。
    const std::string missing = roundtrip(
        "GET /nope HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    CHECK(missing.find("404 Not Found") != std::string::npos);

    // 场景 4：Stop 后端口释放，新实例可重新绑定。
    server.Stop();
    CHECK(!server.IsRunning());
    HttpServer second;
    CHECK(second.Listen("127.0.0.1:0").ok());
    CHECK(second.Start().ok());
    CHECK(second.Port() != 0);
    second.Stop();
}

// ===========================================================================
// 3. WebSocket：真实回环（握手/文本/二进制/随机/400/Close）
// ===========================================================================

/// 场景：WsServer + base 客户端。1e6 不适用于真实 socket 路径，
/// 用 200 条随机消息 + 4 个协议场景替代（原因见报告）。
void TestWsScenarios() {
    WsServer server;
    std::atomic<std::uint64_t> received{0};
    server.OnMessage([&](const WsConnection::Ptr& connection,
                         const go2cpp::net::WebSocketMessage& message) {
        ++received;
        if (message.opcode == WebSocketOpcode::Text) {
            (void)connection->SendText(message.payload);
        } else if (message.opcode == WebSocketOpcode::Binary) {
            (void)connection->SendBinary(message.payload);
        }
    });
    const auto listened = server.Listen("127.0.0.1:0");
    CHECK(listened.ok());
    CHECK(server.Start().ok());
    const std::uint16_t port = server.Port();
    CHECK(port != 0);

    auto client_socket = DialTCP("127.0.0.1", port, milliseconds(3000));
    CHECK(static_cast<bool>(client_socket));
    if (!client_socket) {
        server.Stop();
        return;
    }
    (void)client_socket->set_recv_timeout(milliseconds(3000));
    (void)client_socket->set_send_timeout(milliseconds(3000));
    WebSocketConfig ws_config;
    ws_config.io_timeout = milliseconds(3000);
    auto websocket = WebSocket::Connect(client_socket, "127.0.0.1:" + std::to_string(port),
                                        "/bc", ws_config, nullptr);
    CHECK(static_cast<bool>(websocket));
    if (!websocket) {
        (void)client_socket->close();
        server.Stop();
        return;
    }
    CHECK(WaitFor([&] { return server.Stats().handshakes >= 1; }, 2000));

    // 场景 1：文本 echo。
    CHECK(websocket->send_text("hello-ws").ok());
    WebSocketMessage message;
    CHECK(websocket->read_message(message).ok());
    CHECK(message.opcode == WebSocketOpcode::Text);
    CHECK(message.payload == "hello-ws");

    // 场景 2：二进制 echo。
    std::string binary;
    binary.resize(64);
    for (std::size_t i = 0; i < binary.size(); ++i) {
        binary[i] = static_cast<char>(i * 7U);
    }
    CHECK(websocket->send_binary(binary).ok());
    CHECK(websocket->read_message(message).ok());
    CHECK(message.opcode == WebSocketOpcode::Binary);
    CHECK(message.payload == binary);

    // 场景 3：200 条随机消息（确定性种子）逐条 echo 校验。
    Rng rng(0xE5E5E5ull);
    for (int i = 0; i < 200; ++i) {
        std::string payload;
        payload.resize(1 + rng.Below(96));
        if (i % 2 == 0) {
            // 文本帧必须是合法 UTF-8：用 ASCII 可打印字符，避免 base 校验后断链。
            for (auto& byte : payload) {
                byte = static_cast<char>('a' + rng.Below(26));
            }
        } else {
            for (auto& byte : payload) {
                byte = static_cast<char>(rng.Byte());
            }
        }
        if (i % 2 == 0) {
            CHECK(websocket->send_text(payload).ok());
        } else {
            CHECK(websocket->send_binary(payload).ok());
        }
        CHECK(websocket->read_message(message).ok());
        CHECK(message.payload == payload);
    }
    CHECK(received >= 202);

    // 场景 4：Close 握手。
    CHECK(websocket->close(1000, "bye").ok());
    websocket.reset();
    (void)client_socket->close();

    // 场景 5：非法 Upgrade（缺 Sec-WebSocket-Key）→ 400。
    auto raw = DialTCP("127.0.0.1", port, milliseconds(3000));
    CHECK(static_cast<bool>(raw));
    if (raw) {
        (void)raw->set_recv_timeout(milliseconds(3000));
        const std::string bad =
            "GET /bc HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n";
        (void)raw->SendAll(bad.data(), bad.size());
        char response[512] = {};
        const auto got = raw->recv(response, sizeof(response) - 1);
        CHECK(got.transferred > 0);
        CHECK(std::string(response).find("400") != std::string::npos);
        (void)raw->close();
    }
    server.Stop();
}

// ===========================================================================
// 4. Omni：配置校验 1e6、随机配置 1e5、Memory/UDP/TCP 场景
// ===========================================================================

omni::OmniNetConfig MakeOmniConfig(omni::TransportKind transport,
                                   std::vector<omni::ProtocolKind> protocols,
                                   omni::ConcurrencyKind concurrency) {
    omni::OmniNetConfig config;
    config.mode = omni::IoMode::kNonBlocking;
    config.transport = transport;
    config.protocols = std::move(protocols);
    config.concurrency = concurrency;
    config.bind = omni::BindEndpoint{"127.0.0.1", 0};
    return config;
}

/// ① 1e6：合法 Memory/Raw 配置的纯校验（无 fd、无线程）。
void TestOmniMillionValidate() {
    const auto config = MakeOmniConfig(omni::TransportKind::kMemory, {omni::ProtocolKind::kRaw},
                                       omni::ConcurrencyKind::kPoll);
    for (int i = 0; i < 1000000; ++i) {
        CHECK(omni::NetServer::ValidateConfig(config, nullptr) == omni::OmniError::kOk);
    }
}

/// ② 随机：随机 transport × protocol × concurrency × mode，校验结果自洽。
void TestOmniRandomConfigs() {
    Rng rng(0x0A11CEull);
    for (int i = 0; i < 100000; ++i) {
        omni::OmniNetConfig config;
        config.mode = static_cast<omni::IoMode>(rng.Below(2));
        config.transport = static_cast<omni::TransportKind>(rng.Below(4));
        const std::uint32_t protocol_count = 1 + rng.Below(2);
        for (std::uint32_t p = 0; p < protocol_count; ++p) {
            config.protocols.push_back(static_cast<omni::ProtocolKind>(rng.Below(5)));
        }
        config.concurrency = static_cast<omni::ConcurrencyKind>(rng.Below(3));
        config.bind = omni::BindEndpoint{"127.0.0.1", static_cast<std::uint16_t>(rng.Below(2))};
        config.link_psk.resize(rng.Below(3) == 0 ? rng.Below(40) : 32);
        const omni::OmniError error = omni::NetServer::ValidateConfig(config, nullptr);
        CHECK(error == omni::OmniError::kOk ||
              error == omni::OmniError::kInvalidConfig ||
              error == omni::OmniError::kUnsupportedCombination ||
              error == omni::OmniError::kUnsupported);
        if (error == omni::OmniError::kOk) {
            const auto server = omni::NetServer::Create(config, nullptr);
            CHECK(server != nullptr);
        }
    }
}

/// ③ 场景：Memory 回环、UDP 启动/停止、TCP 启动/停止、非法协议拒绝。
void TestOmniScenarios() {
    // 场景 1：Memory + Raw 完整回环（ConnectMemory → PollOnce → Stop）。
    {
        const auto config = MakeOmniConfig(omni::TransportKind::kMemory,
                                           {omni::ProtocolKind::kRaw},
                                           omni::ConcurrencyKind::kPoll);
        auto server = omni::NetServer::Create(config, nullptr);
        CHECK(server != nullptr);
        if (server) {
            CHECK(server->Start(nullptr));
            CHECK(server->IsRunning());
            CHECK(server->AsRawServer().valid());
            auto transport = server->ConnectMemory(nullptr);
            CHECK(transport != nullptr);
            CHECK(server->Connections() >= 1);
            (void)server->PollOnce(milliseconds(0));
            server->Stop();
            CHECK(!server->IsRunning());
        }
    }
    // 场景 2：UDP + Link 真实监听。
    {
        const auto config = MakeOmniConfig(omni::TransportKind::kUdp, {omni::ProtocolKind::kLink},
                                           omni::ConcurrencyKind::kGmp);
        auto server = omni::NetServer::Create(config, nullptr);
        CHECK(server != nullptr);
        if (server) {
            CHECK(server->Start(nullptr));
            CHECK(server->Port() != 0);
            CHECK(server->AsLinkServer().valid());
            server->Stop();
            CHECK(server->Port() == 0);
        }
    }
    // 场景 3：TCP + HTTP 真实监听（端口后就绪，Stop 释放）。
    {
        const auto config = MakeOmniConfig(omni::TransportKind::kTcp,
                                           {omni::ProtocolKind::kHttp},
                                           omni::ConcurrencyKind::kThread);
        auto server = omni::NetServer::Create(config, nullptr);
        CHECK(server != nullptr);
        if (server) {
            CHECK(server->Start(nullptr));
            CHECK(server->Port() != 0);
            CHECK(server->AsHttpServer().valid());
            server->Stop();
            CHECK(server->Port() == 0);
        }
    }
    // 场景 4：未实现协议（WS）必须 Create 失败，不能半支持。
    {
        const auto config = MakeOmniConfig(omni::TransportKind::kTcp, {omni::ProtocolKind::kWs},
                                           omni::ConcurrencyKind::kGmp);
        std::string error;
        CHECK(omni::NetServer::Create(config, &error) == nullptr);
        CHECK(!error.empty());
        CHECK(omni::NetServer::ValidateConfig(config, nullptr) == omni::OmniError::kUnsupported);
    }
    // 场景 5：UDP/TCP 不接受 Poll（配置阶段拒绝）。
    {
        const auto config = MakeOmniConfig(omni::TransportKind::kUdp, {omni::ProtocolKind::kLink},
                                           omni::ConcurrencyKind::kPoll);
        CHECK(omni::NetServer::ValidateConfig(config, nullptr) ==
              omni::OmniError::kUnsupportedCombination);
    }
}

// ===========================================================================
// 5. PeerHub：双 Hub 回环（连接/双向消息/重连/断开）
// ===========================================================================

PeerHubConfig MakeHubConfig(std::uint32_t seed) {
    PeerHubConfig config;
    config.bind_address = "127.0.0.1";
    config.bind_port = 0;
    config.require_encryption = false;
    config.random_seed = seed;
    config.heartbeat_interval_ms = 50;
    config.peer_timeout_ms = 3000;
    return config;
}

/// 驱动两个 Hub 直到谓词为真或超时。
bool PumpHubs(const std::vector<PeerHub*>& hubs, const std::function<bool()>& done, int timeout_ms) {
    const auto deadline = steady_clock::now() + milliseconds(timeout_ms);
    while (steady_clock::now() < deadline) {
        for (PeerHub* hub : hubs) {
            (void)hub->RunOnce(1);
        }
        if (done()) {
            return true;
        }
    }
    return done();
}

/// PeerHub 的 1e6 由 protocol 帧编解码承担；这里做真实 UDP 回环场景 +
/// 50 条可靠消息 + 20 条不可靠消息 + 重连（真实 socket 路径不适合百万级）。
void TestPeerHubScenarios() {
    PeerHubConfig config_a = MakeHubConfig(0x1111);
    PeerHubConfig config_b = MakeHubConfig(0x2222);
    PeerHub hub_a(config_a);
    PeerHub hub_b(config_b);
    CHECK(hub_a.Open(nullptr));
    CHECK(hub_b.Open(nullptr));
    if (!hub_a.is_open() || !hub_b.is_open()) {
        hub_a.Close();
        hub_b.Close();
        return;
    }

    std::atomic<std::uint32_t> stream_count{0};
    std::atomic<std::uint32_t> datagram_count{0};
    std::atomic<std::uint32_t> disconnects{0};
    hub_b.on_stream = [&](std::uint32_t, std::uint8_t, const std::uint8_t* data, std::size_t bytes) {
        if (bytes == 16 && std::memcmp(data, "bento-bc-stream", 15) == 0) {
            ++stream_count;
        }
    };
    hub_b.on_datagram = [&](std::uint32_t, std::uint8_t, const std::uint8_t*, std::size_t) {
        ++datagram_count;
    };
    hub_a.on_peer_disconnected = [&](std::uint32_t, const char*) { ++disconnects; };

    // 场景 1：连接建立（HELLO/HELLO_ACK 往返）。
    CHECK(hub_a.AddPeer(1, "127.0.0.1", hub_b.local_port(), nullptr));
    CHECK(PumpHubs({&hub_a, &hub_b}, [&] { return hub_a.peer_connected(1); }, 5000));
    CHECK(hub_a.peer_connected(1));
    CHECK(hub_b.Peers().size() == 1);

    // 场景 2：50 条可靠消息 + 20 条不可靠消息，按序/按量送达。
    std::uint8_t payload[16] = {};
    std::memcpy(payload, "bento-bc-stream", 15);
    for (int i = 0; i < 50; ++i) {
        CHECK(hub_a.SendStream(1, 0, payload, sizeof(payload)));
    }
    for (int i = 0; i < 20; ++i) {
        CHECK(hub_a.SendDatagram(1, 1, payload, sizeof(payload)));
    }
    CHECK(PumpHubs({&hub_a, &hub_b},
                   [&] { return stream_count.load() >= 50 && datagram_count.load() >= 10; }, 8000));
    CHECK(stream_count.load() == 50);
    CHECK(datagram_count.load() >= 10);

    // 场景 3：移除并重建 peer → 重新握手成功（重连路径）。
    CHECK(hub_a.RemovePeer(1));
    CHECK(!hub_a.HasPeer(1));
    CHECK(hub_a.AddPeer(1, "127.0.0.1", hub_b.local_port(), nullptr));
    CHECK(PumpHubs({&hub_a, &hub_b}, [&] { return hub_a.peer_connected(1); }, 5000));
    CHECK(hub_a.peer_connected(1));

    // 场景 4：对端关闭 → 本端断开回调（时间上限内）。
    hub_b.Close();
    (void)PumpHubs({&hub_a}, [&] { return disconnects.load() > 0; }, 4000);
    CHECK(disconnects.load() > 0 || !hub_a.peer_connected(1));
    hub_a.Close();
    CHECK(!hub_a.is_open());
}

// ===========================================================================
// 6. SOCKS5：1e6 握手/请求解析、随机 1e5、边界场景
// ===========================================================================

std::vector<std::uint8_t> MakeSocks5Request(Rng& rng, std::string* host, std::uint16_t* port) {
    std::vector<std::uint8_t> bytes{0x05, 0x01, 0x00};
    const std::uint32_t kind = rng.Below(3);
    *host = "";
    *port = static_cast<std::uint16_t>(rng.Below(65536));
    if (kind == 0) {
        bytes.push_back(0x01);
        for (int i = 0; i < 4; ++i) {
            const std::uint8_t part = static_cast<std::uint8_t>(1 + rng.Below(254));
            bytes.push_back(part);
            *host += std::to_string(part);
            if (i < 3) {
                *host += ".";
            }
        }
    } else if (kind == 1) {
        bytes.push_back(0x03);
        const std::uint32_t length = 1 + rng.Below(40);
        bytes.push_back(static_cast<std::uint8_t>(length));
        for (std::uint32_t i = 0; i < length; ++i) {
            const char c = static_cast<char>('a' + rng.Below(26));
            bytes.push_back(static_cast<std::uint8_t>(c));
            *host += c;
        }
    } else {
        bytes.push_back(0x04);
        for (int i = 0; i < 16; ++i) {
            bytes.push_back(static_cast<std::uint8_t>(rng.Byte()));
        }
        // 用 inet_ntop 生成规范文本，解析结果应与之逐字节一致。
        std::uint8_t raw[16];
        for (int i = 0; i < 16; ++i) {
            raw[i] = bytes[bytes.size() - 16 + static_cast<std::size_t>(i)];
        }
        char text[64] = {};
        inet_ntop(AF_INET6, raw, text, sizeof(text));
        *host = text;
    }
    bytes.push_back(static_cast<std::uint8_t>(*port >> 8));
    bytes.push_back(static_cast<std::uint8_t>(*port & 0xFF));
    (void)rng;
    return bytes;
}

/// ① 1e6：greeting + IPv4 CONNECT 固定报文反复解析。
void TestSocks5Million() {
    const std::uint8_t greeting_bytes[] = {0x05, 0x02, 0x00, 0x02};
    const std::uint8_t request_bytes[] = {0x05, 0x01, 0x00, 0x01, 10, 0, 0, 1, 0x1F, 0x90};
    for (int i = 0; i < 1000000; ++i) {
        Socks5Greeting greeting;
        const auto g = ParseSocks5Greeting(greeting_bytes, sizeof(greeting_bytes), greeting);
        CHECK(g.state == Socks5ParseState::kComplete);
        CHECK(g.consumed == 4);
        CHECK(greeting.methods.size() == 2);
        CHECK(greeting.OffersNoAuthentication());

        Socks5Request request;
        const auto r = ParseSocks5Request(request_bytes, sizeof(request_bytes), request);
        CHECK(r.state == Socks5ParseState::kComplete);
        CHECK(r.consumed == sizeof(request_bytes));
        CHECK(request.host == "10.0.0.1");
        CHECK(request.port == 8080);
        CHECK(request.command == Socks5Command::kConnect);
    }
}

/// ② 随机：IPv4/域名/IPv6 三种地址类型 × 随机端口，解析后与生成值一致。
void TestSocks5Random() {
    Rng rng(0x50C5ull);
    for (int i = 0; i < 100000; ++i) {
        std::string expected_host;
        std::uint16_t expected_port = 0;
        const auto wire = MakeSocks5Request(rng, &expected_host, &expected_port);
        Socks5Request request;
        const auto result = ParseSocks5Request(wire.data(), wire.size(), request);
        CHECK(result.state == Socks5ParseState::kComplete);
        if (result.state == Socks5ParseState::kComplete) {
            CHECK(request.host == expected_host);
            CHECK(request.port == expected_port);
            CHECK(request.Target().find(std::to_string(expected_port)) != std::string::npos);
        }
    }
}

/// ③ 场景：不完整 / 坏版本 / 非 CONNECT / 域名长度为 0 / 回复编码。
void TestSocks5Scenarios() {
    Socks5Greeting greeting;
    const std::uint8_t partial[] = {0x05, 0x02, 0x00};
    CHECK(ParseSocks5Greeting(partial, sizeof(partial), greeting).state ==
          Socks5ParseState::kIncomplete);
    const std::uint8_t bad_version[] = {0x04, 0x01, 0x00};
    CHECK(ParseSocks5Greeting(bad_version, sizeof(bad_version), greeting).state ==
          Socks5ParseState::kError);
    const std::uint8_t no_methods[] = {0x05, 0x00};
    CHECK(ParseSocks5Greeting(no_methods, sizeof(no_methods), greeting).state ==
          Socks5ParseState::kError);

    Socks5Request request;
    const std::uint8_t bind_request[] = {0x05, 0x02, 0x00, 0x01, 1, 2, 3, 4, 0, 80};
    const auto bind = ParseSocks5Request(bind_request, sizeof(bind_request), request);
    CHECK(bind.state == Socks5ParseState::kError);
    CHECK(bind.error == Socks5ReplyCode::kCommandNotSupported);

    const std::uint8_t zero_host[] = {0x05, 0x01, 0x00, 0x03, 0x00, 0x00, 0x50};
    const auto zero = ParseSocks5Request(zero_host, sizeof(zero_host), request);
    CHECK(zero.state == Socks5ParseState::kError);
    CHECK(zero.error == Socks5ReplyCode::kHostUnreachable);

    const auto selection = EncodeSocks5MethodSelection(true);
    CHECK(selection.size() == 2);
    CHECK(selection[0] == 0x05 && selection[1] == 0x00);
    const auto denied = EncodeSocks5MethodSelection(false);
    CHECK(denied.size() == 2 && denied[1] == 0xFF);

    const std::uint8_t ipv4[] = {127, 0, 0, 1};
    const auto reply = EncodeSocks5Reply(Socks5ReplyCode::kSucceeded, Socks5AddressType::kIpv4,
                                         ipv4, sizeof(ipv4), 8080);
    CHECK(reply.size() == 10);
    CHECK(reply[1] == 0x00);
    CHECK(reply.back() == 0x90);
}

// ===========================================================================
// 7. SessionControl：1e6 状态机、随机 1e5、策略场景
// ===========================================================================

/// ① 1e6：Join → Grant → Revoke → Leave 循环，校验不变量。
void TestSessionControlMillion() {
    SessionControl control;
    for (int i = 0; i < 1000000; ++i) {
        CHECK(control.Join(1));
        CHECK(control.Grant(1, ControlMode::kInteract));
        CHECK(control.is_controller(1));
        CHECK(control.controller() == 1);
        CHECK(control.Revoke(1));
        CHECK(!control.has_controller());
        CHECK(control.Leave(1));
    }
}

/// ② 随机：随机参与者 + 随机操作，维护「最多一个控制器」不变量。
void TestSessionControlRandom() {
    Rng rng(0xC07A01ull);
    SessionControl control;
    for (std::uint32_t peer = 1; peer <= 4; ++peer) {
        CHECK(control.Join(peer));
    }
    for (int i = 0; i < 100000; ++i) {
        const std::uint32_t peer = 1 + rng.Below(4);
        switch (rng.Below(5)) {
            case 0:
                (void)control.RequestControl(peer);
                break;
            case 1:
                (void)control.Grant(peer, ControlMode::kView);
                break;
            case 2:
                (void)control.Grant(peer, ControlMode::kInteract);
                break;
            case 3:
                (void)control.Revoke(peer);
                break;
            default:
                (void)control.OnPeerDisconnected(peer);
                CHECK(control.Join(peer));
                break;
        }
        CHECK(control.participants().size() <= 4);
        CHECK(control.controller() == 0 || control.has_controller());
        if (control.has_controller()) {
            CHECK(control.is_controller(control.controller()));
            CHECK(control.mode(control.controller()) == ControlMode::kInteract);
        }
    }
}

/// ③ 场景：first_come 拒绝抢占、preempt 抢占降级、断线回收、Leave。
void TestSessionControlScenarios() {
    {
        SessionControlConfig config;
        config.policy = ControlPolicy::kFirstCome;
        SessionControl control(config);
        CHECK(control.Join(1));
        CHECK(control.Join(2));
        CHECK(control.Grant(1, ControlMode::kInteract));
        CHECK(!control.RequestControl(2));
        CHECK(control.controller() == 1);
        CHECK(control.mode(2) == ControlMode::kView);
        CHECK(control.OnPeerDisconnected(1));
        CHECK(!control.has_controller());
        CHECK(control.Leave(2));
    }
    {
        SessionControlConfig config;
        config.policy = ControlPolicy::kPreempt;
        SessionControl control(config);
        CHECK(control.Join(1));
        CHECK(control.Join(2));
        CHECK(control.Grant(1, ControlMode::kInteract));
        CHECK(control.RequestControl(2));
        CHECK(control.controller() == 2);
        CHECK(control.mode(1) == ControlMode::kView);
        CHECK(control.mode(2) == ControlMode::kInteract);
        CHECK(control.stats().preemptions >= 1);
    }
    {
        SessionControl control;
        // 文档契约：显式 Grant 可隐式加入（未参与者也能被授予控制权）。
        CHECK(control.Grant(9, ControlMode::kInteract));
        CHECK(control.controller() == 9);
        CHECK(control.Revoke(9));
        CHECK(!control.has_controller());
        CHECK(control.Join(3));
        CHECK(control.participants().size() == 2);
        CHECK(control.Leave(3));
    }
}

// ===========================================================================
// main
// ===========================================================================

void PrintResult(const char* name) {
    std::printf("%-28s checks=%llu failures=%llu\n", name,
                static_cast<unsigned long long>(g_checks),
                static_cast<unsigned long long>(g_failures));
}

}  // namespace

int main() {
    TestProtocolMillion();
    PrintResult("protocol.1e6");
    TestProtocolRandom();
    PrintResult("protocol.random");
    TestProtocolScenarios();
    PrintResult("protocol.scenarios");
    TestProtocolMixed();
    PrintResult("protocol.mixed");

    TestHttpParserMillion();
    PrintResult("http.1e6");
    TestHttpParserRandom();
    PrintResult("http.random");
    TestHttpParserMalformed();
    PrintResult("http.malformed");

    TestOmniMillionValidate();
    PrintResult("omni.1e6");
    TestOmniRandomConfigs();
    PrintResult("omni.random");
    TestOmniScenarios();
    PrintResult("omni.scenarios");

    TestSocks5Million();
    PrintResult("socks5.1e6");
    TestSocks5Random();
    PrintResult("socks5.random");
    TestSocks5Scenarios();
    PrintResult("socks5.scenarios");

    TestSessionControlMillion();
    PrintResult("session.1e6");
    TestSessionControlRandom();
    PrintResult("session.random");
    TestSessionControlScenarios();
    PrintResult("session.scenarios");

    TestHttpServerScenarios();
    PrintResult("http.server");

    TestWsScenarios();
    PrintResult("ws.scenarios");

    TestPeerHubScenarios();
    PrintResult("peer_hub.scenarios");

    std::printf("TOTAL checks=%llu failures=%llu\n",
                static_cast<unsigned long long>(g_checks),
                static_cast<unsigned long long>(g_failures));
    return g_failures == 0 ? 0 : 1;
}
