/**
 * @file test_rpc_cross.cpp
 * @brief RPC 跨平台一致性测试：字节级编码 / 错误码映射 / 半包重组。
 *
 * @details
 * 本文件是 rpc 模块**唯一**在 Linux 与 Windows 上都必须通过的一致性测试。
 * 它不复述 `test_rpc_protocol.cpp` 的协议语义覆盖，而是钉死三件「跨平台会
 * 悄悄漂移」的事实：
 *
 * 1. **字节级编码**：固定输入 → 固定十六进制。varint/小端/长度前缀任何一处
 *    在两个平台上算出不同字节，这里立刻红。golden 常量写在源码里，因此
 *    「Linux 与 Windows 产出的字节完全相同」是可断言的，而不是靠人看。
 * 2. **错误码映射**：连接被拒 / 连接超时 / 对端关闭，三种失败必须给出
 *    **errno 语义**的状态文本。Windows 的 socket 失败只写 `WSAGetLastError()`
 *    不写 `errno`，所以「读 errno 生成文本」的实现会在这里打印
 *    `"connect: No error"` —— 这条断言就是抓它的。
 * 3. **半包重组**：同一段线上字节按 1 字节 / 跨帧边界切分喂入，解出的帧
 *    集合必须与整块喂入完全相同；帧头声明超限时必须在帧头阶段就失败。
 *
 * 另外两条「防回归」的编译期/常量断言：
 * - `Transport::fd()` 的类型必须是 `SocketHandle`（Windows 的 `SOCKET` 是 64 位，
 *   用 `int` 承载会截断——本项目踩过的 P0）；
 * - `sizeof(SocketHandle) >= sizeof(std::uintptr_t)`。
 *
 * ## 运行方式
 * ```text
 * ctest --test-dir <build> -R go2cpp_rpc_cross_test --output-on-failure
 * ```
 * 通过输出 `[rpc] cross: N checks, 0 failures`；失败时逐条打印 `FAIL 文件:行`。
 *
 * @author go2cpp contributors
 * @date 2026-11-11
 * @copyright MIT License
 */

#include "rpc_test_support.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

#include "go2cpp/frame/frame_codec.hpp"
#include "go2cpp/platform/net_types.hpp"
#include "go2cpp/rpc/protocol.hpp"
#include "go2cpp/rpc/transport.hpp"
#include "rpc_a2_stress.hpp"

namespace {

using namespace go2cpp;
using namespace rpctest;

using Clock = std::chrono::steady_clock;

/// @brief 字节序列 → 小写十六进制（golden 比对用）。
std::string ToHex(const void* data, std::size_t size) {
    static const char kDigits[] = "0123456789abcdef";
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::string text;
    text.reserve(size * 2);
    for (std::size_t index = 0; index < size; ++index) {
        text.push_back(kDigits[bytes[index] >> 4]);
        text.push_back(kDigits[bytes[index] & 0x0F]);
    }
    return text;
}

std::string ToHex(const std::vector<std::uint8_t>& bytes) {
    return ToHex(bytes.data(), bytes.size());
}

/// @brief RPC 线上帧格式（与 `src/rpc/client.cpp` 的生产 spec 同源）。
frame::FrameSpec CrossSpec() {
    return frame::MakeFrameSpec(frame::MakeMagic("G2RP"), rpc::kProtocolVersion);
}

/// @brief 造一条帧（type/flags/payload）。
frame::Frame MakeFrame(rpc::FrameType type, std::vector<std::uint8_t> payload,
                       std::uint16_t flags = 0) {
    frame::Frame result;
    result.type = static_cast<std::uint8_t>(type);
    result.flags = flags;
    result.payload = std::move(payload);
    return result;
}

// ---------------------------------------------------------------------------
// 1. 载荷字节级一致（golden 十六进制）
// ---------------------------------------------------------------------------

void TestPayloadGoldenBytes() {
    Announce("cross: payload golden bytes (platform-independent)");

    // 1) 请求：call_id=1、method="User.Get"、无参数。
    //    varint(1)=01 | varint(8)=08 "User.Get" | varint(0)=00
    std::vector<std::uint8_t> wire;
    RPC_CHECK(rpc::EncodeRequest(wire, 1, "User.Get", reflect::Buffer()));
    RPC_CHECK_EQ(ToHex(wire), std::string("0108557365722e47657400"));

    // 2) 请求：call_id=300（跨 1→2 字节 varint 边界）、args=2 字节 "AB"。
    //    varint(300)=ac02 | varint(1)=01 "M"(4d) | varint(2)=02 "AB"(4142)
    reflect::Buffer args;
    RPC_CHECK(args.PutBytes("AB", 2));
    RPC_CHECK(rpc::EncodeRequest(wire, 300, "M", args));
    RPC_CHECK_EQ(ToHex(wire), std::string("ac02014d024142"));

    // 2b) varint 单/双字节边界：0x7F 仍是 1 字节、0x80 变 2 字节。
    //     这两条专门锁 LEB128 的阈值——把 0x80 写成 0x40 或 > 0x80，
    //     编码宽度就会错，这里立刻红（其它 golden 用例覆盖不到这个区间）。
    RPC_CHECK(rpc::EncodeRequest(wire, 0x7F, "M", reflect::Buffer()));
    const std::string boundary_0x7f = ToHex(wire);
    RPC_CHECK_EQ(boundary_0x7f, std::string("7f014d00"));
    RPC_CHECK(rpc::EncodeRequest(wire, 0x80, "M", reflect::Buffer()));
    const std::string boundary_0x80 = ToHex(wire);
    RPC_CHECK_EQ(boundary_0x80, std::string("8001014d00"));
    if (boundary_0x7f != std::string("7f014d00") ||
        boundary_0x80 != std::string("8001014d00")) {
        std::printf("[rpc-cross] varint boundary: 0x7f=%s 0x80=%s\n",
                    boundary_0x7f.c_str(), boundary_0x80.c_str());
    }

    // 3) 成功响应：call_id=1、kOk(0)、空 message、空 payload。
    RPC_CHECK(rpc::EncodeResponse(wire, 1, rpc::Status::Ok(), reflect::Buffer()));
    RPC_CHECK_EQ(ToHex(wire), std::string("01000000"));

    // 4) 失败响应：call_id=0x1234、kUnavailable(14)、"dead"、payload "AB"。
    RPC_CHECK(rpc::EncodeResponse(
        wire, 0x1234, rpc::Status(rpc::StatusCode::kUnavailable, "dead"), args));
    RPC_CHECK_EQ(ToHex(wire), std::string("b4240e0464656164024142"));

    // 5) 流数据：call_id=7、seq=3、payload "xy"。
    RPC_CHECK(rpc::EncodeStreamData(wire, 7, 3, "xy", 2));
    RPC_CHECK_EQ(ToHex(wire), std::string("0703027879"));

    // 6) 往返：golden 字节解回同一字段（防止「编码对、解码错」）。
    rpc::RequestMessage request;
    std::string reason;
    RPC_CHECK(rpc::DecodeRequest(
        MakeFrame(rpc::FrameType::kRequest,
                  std::vector<std::uint8_t>{0xac, 0x02, 0x01, 0x4d, 0x02, 0x41, 0x42}),
        &request, &reason));
    RPC_CHECK_EQ(request.call_id, static_cast<std::uint64_t>(300));
    RPC_CHECK_EQ(request.method, std::string("M"));
    RPC_CHECK_EQ(request.args.size(), static_cast<std::size_t>(2));
}

// ---------------------------------------------------------------------------
// 2. 帧头布局 + 整块往返
// ---------------------------------------------------------------------------

void TestFrameHeaderLayout() {
    Announce("cross: frame header layout + whole-buffer round trip");
    frame::FrameCodec codec(CrossSpec());
    frame::Error error;
    std::vector<std::uint8_t> wire;

    frame::Frame frame = MakeFrame(rpc::FrameType::kRequest, {}, rpc::kFlagStreaming);
    RPC_CHECK(rpc::EncodeRequest(frame.payload, 42, "User.Watch", reflect::Buffer()));
    RPC_CHECK(codec.Encode(frame, &wire, &error));
    if (!error.Ok()) {
        std::printf("[rpc-cross] encode error: %s\n", error.message.c_str());
    }

    // 帧头 12 字节 + 载荷 + CRC32 4 字节。
    RPC_CHECK_EQ(wire.size(), frame.payload.size() + static_cast<std::size_t>(16));
    RPC_CHECK(wire.size() >= 16);
    if (wire.size() >= 16) {
        RPC_CHECK(std::memcmp(wire.data(), "G2RP", 4) == 0);
        RPC_CHECK_EQ(static_cast<unsigned>(wire[4]), static_cast<unsigned>(rpc::kProtocolVersion));
        RPC_CHECK_EQ(static_cast<unsigned>(wire[5]),
                     static_cast<unsigned>(static_cast<std::uint8_t>(rpc::FrameType::kRequest)));
        // flags 小端：kFlagStreaming == 0x0001 → 06=0x01、07=0x00。
        RPC_CHECK_EQ(static_cast<unsigned>(wire[6]), 0x01u);
        RPC_CHECK_EQ(static_cast<unsigned>(wire[7]), 0x00u);
        const std::uint32_t declared = static_cast<std::uint32_t>(wire[8]) |
                                       (static_cast<std::uint32_t>(wire[9]) << 8) |
                                       (static_cast<std::uint32_t>(wire[10]) << 16) |
                                       (static_cast<std::uint32_t>(wire[11]) << 24);
        RPC_CHECK_EQ(declared, static_cast<std::uint32_t>(frame.payload.size()));
        // 载荷逐字节相等：这是「字节级一致」最直接的断言。
        RPC_CHECK(std::memcmp(wire.data() + 12, frame.payload.data(), frame.payload.size()) == 0);
    }

    std::vector<frame::Frame> frames;
    std::size_t consumed = 0;
    RPC_CHECK(codec.Feed(wire.data(), wire.size(), &frames, &consumed, &error));
    RPC_CHECK_EQ(frames.size(), static_cast<std::size_t>(1));
    RPC_CHECK_EQ(consumed, wire.size());
    if (frames.size() == 1) {
        RPC_CHECK_EQ(static_cast<unsigned>(frames[0].type), static_cast<unsigned>(frame.type));
        RPC_CHECK_EQ(static_cast<unsigned>(frames[0].flags), static_cast<unsigned>(frame.flags));
        RPC_CHECK(frames[0].payload == frame.payload);
        rpc::RequestMessage message;
        std::string reason;
        RPC_CHECK(rpc::DecodeRequest(frames[0], &message, &reason));
        RPC_CHECK_EQ(message.call_id, static_cast<std::uint64_t>(42));
        RPC_CHECK_EQ(message.method, std::string("User.Watch"));
        RPC_CHECK(message.streaming);
    }
}

// ---------------------------------------------------------------------------
// 3. 半包重组（1 字节 / 跨帧边界切分 / 超限帧头）
// ---------------------------------------------------------------------------

void TestHalfPacketReassembly() {
    Announce("cross: half-packet reassembly");
    frame::FrameCodec codec(CrossSpec());
    frame::Error error;

    // 三帧拼成一条字节流：请求 + 流数据 + 流结束。
    std::vector<frame::Frame> source;
    {
        frame::Frame request = MakeFrame(rpc::FrameType::kRequest, {});
        RPC_CHECK(rpc::EncodeRequest(request.payload, 7, "User.Get", reflect::Buffer()));
        source.push_back(std::move(request));
    }
    {
        frame::Frame data = MakeFrame(rpc::FrameType::kStreamData, {});
        RPC_CHECK(rpc::EncodeStreamData(data.payload, 7, 1, "hello", 5));
        source.push_back(std::move(data));
    }
    {
        frame::Frame end = MakeFrame(rpc::FrameType::kStreamEnd, {});
        RPC_CHECK(rpc::EncodeStreamEnd(end.payload, 7, rpc::Status::Ok()));
        source.push_back(std::move(end));
    }

    std::vector<std::uint8_t> wire;
    for (const frame::Frame& frame : source) {
        std::vector<std::uint8_t> encoded;
        RPC_CHECK(codec.Encode(frame, &encoded, &error));
        wire.insert(wire.end(), encoded.begin(), encoded.end());
    }
    RPC_CHECK(!wire.empty());
    if (wire.empty()) {
        return;
    }

    // 3a) 每次只喂 1 字节：任何一次 Feed 都必须「消耗掉这 1 字节」，
    //     帧只能在最后一个字节到达后出现。
    std::vector<frame::Frame> received;
    bool consumed_ok = true;
    for (std::size_t offset = 0; offset < wire.size(); ++offset) {
        std::vector<frame::Frame> step;
        std::size_t consumed = 0;
        if (!codec.Feed(wire.data() + offset, 1, &step, &consumed, &error) ||
            consumed != 1) {
            consumed_ok = false;
            std::printf("[rpc-cross] 1-byte feed failed at offset %zu: %s\n", offset,
                        error.message.c_str());
            break;
        }
        for (frame::Frame& frame : step) {
            received.push_back(std::move(frame));
        }
        // 半包不变量：还没走到末尾时，累积帧数不可能超过总帧数。
        if (offset + 1 < wire.size() && received.size() >= source.size() + 1) {
            consumed_ok = false;
            break;
        }
    }
    RPC_CHECK(consumed_ok);
    RPC_CHECK_EQ(received.size(), source.size());
    for (std::size_t index = 0; index < received.size() && index < source.size(); ++index) {
        RPC_CHECK_EQ(static_cast<unsigned>(received[index].type),
                     static_cast<unsigned>(source[index].type));
        RPC_CHECK(received[index].payload == source[index].payload);
    }

    // 3b) 用 7 字节（与帧头 12 字节不对齐、且跨帧边界）重新喂一遍。
    codec.Reset();
    std::vector<frame::Frame> chunked;
    for (std::size_t offset = 0; offset < wire.size();) {
        const std::size_t take = (wire.size() - offset) < 7 ? (wire.size() - offset) : 7;
        std::vector<frame::Frame> step;
        std::size_t consumed = 0;
        if (!codec.Feed(wire.data() + offset, take, &step, &consumed, &error)) {
            std::printf("[rpc-cross] 7-byte feed failed at offset %zu: %s\n", offset,
                        error.message.c_str());
            break;
        }
        for (frame::Frame& frame : step) {
            chunked.push_back(std::move(frame));
        }
        offset += take;
    }
    RPC_CHECK_EQ(chunked.size(), source.size());
    for (std::size_t index = 0; index < chunked.size() && index < source.size(); ++index) {
        RPC_CHECK(chunked[index].payload == source[index].payload);
    }

    // 3c) 帧头声明超过 max_payload：必须在帧头阶段就失败，不能攒内存。
    codec.Reset();
    std::uint8_t bad_header[12];
    std::memcpy(bad_header, "G2RP", 4);
    bad_header[4] = rpc::kProtocolVersion;
    bad_header[5] = static_cast<std::uint8_t>(rpc::FrameType::kRequest);
    bad_header[6] = 0;
    bad_header[7] = 0;
    // length = 0x7FFFFF00（远超默认 max_payload）。
    bad_header[8] = 0x00;
    bad_header[9] = 0xFF;
    bad_header[10] = 0xFF;
    bad_header[11] = 0x7F;
    std::vector<frame::Frame> none;
    std::size_t consumed = 0;
    error.Clear();
    const bool accepted = codec.Feed(bad_header, sizeof(bad_header), &none, &consumed, &error);
    RPC_CHECK(!accepted);
    RPC_CHECK(error.code == frame::ErrorCode::kLengthExceeded);
    RPC_CHECK(none.empty());
}

// ---------------------------------------------------------------------------
// 4. 错误码映射：连接被拒
// ---------------------------------------------------------------------------

void TestConnectRefused() {
    Announce("cross: connect to a closed port (environment-adaptive)");
    rpc::Status status;

    std::uint16_t port = 0;
    {
        auto listener = rpc::TcpListener::Bind(rpc::Endpoint{"127.0.0.1", 0}, 8, &status);
        RPC_CHECK(listener != nullptr);
        if (listener == nullptr) {
            return;
        }
        port = listener->port();
        RPC_CHECK(port != 0);
        RPC_CHECK(IsValidSocket(listener->fd()));
    }  // 析构：关闭监听，端口回到「无人监听」

    // 3 s 超时是刻意的：本机 Windows 的 loopback 上 RST 延迟约 2 s（实测阻塞
    // connect 也 2038 ms 才拿到 WSAECONNREFUSED），1 s 以内会误判成超时。
    const auto start = Clock::now();
    auto transport = rpc::TcpTransport::Connect(rpc::Endpoint{"127.0.0.1", port},
                                                std::chrono::milliseconds(3000), &status);
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
    RPC_CHECK(transport == nullptr);
    RPC_CHECK(!status.ok());
    // 两平台、任何环境都必须满足：错误只能是「errno 语义」，不能是成功文本。
    // Windows 上若实现只读 errno（socket 失败不写 errno），这里会看到
    // "connect: No error" —— 正是本测试要抓的跨平台缺陷。
    RPC_CHECK(status.message.find("No error") == std::string::npos);
    RPC_CHECK(status.message.find("Unknown error") == std::string::npos);

    if (status.code == rpc::StatusCode::kUnavailable) {
        // 内核回了 RST：必须是「动作 + errno 文本」。
        RPC_CHECK(status.message.compare(0, 9, "connect: ") == 0);
        RPC_CHECK(status.message.size() > 9);
    } else {
        // 环境把 SYN 拖到 3 s 之后（中间设备丢 RST / 过滤 loopback）：
        // 这不是实现缺陷，但状态必须是「超时」而不是别的错误域。
        RPC_CHECK(status.code == rpc::StatusCode::kDeadlineExceeded);
        RPC_CHECK(status.message.compare(0, 9, "connect: ") == 0);
    }
    std::printf("[rpc-cross] refused: code=%u %lldms text=%s\n",
                static_cast<unsigned>(status.code), static_cast<long long>(elapsed.count()),
                status.message.c_str());
}

// ---------------------------------------------------------------------------
// 4b. 错误域归一的纯函数验证（不依赖网络环境）
// ---------------------------------------------------------------------------

/// @brief 转小写（跨 CRT 的错误文本大小写不一致，比较前统一）。
std::string ToLower(std::string text) {
    for (char& character : text) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    return text;
}

void TestErrorDomainMapping() {
    Announce("cross: socket error -> errno text mapping (pure)");
    // 两个平台的错误码是不同数值域（Linux errno / Windows WSA 100xx），
    // 实现必须把它们归一到同一套 errno 语义文本。这里直接喂平台码，
    // 不经过任何网络调用，因此结论与环境无关。
#if defined(_WIN32)
    constexpr int kRefused = WSAECONNREFUSED;  // 10061
    constexpr int kReset = WSAECONNRESET;      // 10054
    constexpr int kTimedOut = WSAETIMEDOUT;    // 10060
    constexpr int kAborted = WSAECONNABORTED;  // 10053
#else
    constexpr int kRefused = ECONNREFUSED;
    constexpr int kReset = ECONNRESET;
    constexpr int kTimedOut = ETIMEDOUT;
    constexpr int kAborted = ECONNABORTED;
#endif
    // 期望子串取两平台 strerror/FormatMessage 文本的公共词根：
    // glibc 的 ECONNABORTED 是 "Software caused connection abort"（无 d），
    // Windows 是 "connection aborted"，因此用 "abort"。
    struct Expect {
        int code;
        const char* text;
    };
    const Expect cases[] = {
        {kRefused, "refus"},
        {kReset, "reset"},
        {kTimedOut, "timed out"},
        {kAborted, "abort"},
    };
    for (const Expect& item : cases) {
        const rpc::Status status = rpc::SocketErrorStatus("connect", item.code);
        RPC_CHECK(status.code == rpc::StatusCode::kUnavailable);
        RPC_CHECK(status.message.compare(0, 9, "connect: ") == 0);
        RPC_CHECK(status.message.size() > 9);
        RPC_CHECK(status.message.find("No error") == std::string::npos);
        RPC_CHECK(status.message.find("Unknown error") == std::string::npos);
        RPC_CHECK(ToLower(status.message).find(item.text) != std::string::npos);
        std::printf("[rpc-cross] err %d -> %s\n", item.code, status.message.c_str());
    }
}

// ---------------------------------------------------------------------------
// 5. 传输语义：写出 + 读回 + 对端关闭 EOF
// ---------------------------------------------------------------------------

void TestPeerCloseEof() {
    Announce("cross: transport write/read + peer close EOF");
    rpc::Status status;
    auto listener = rpc::TcpListener::Bind(rpc::Endpoint{"127.0.0.1", 0}, 8, &status);
    RPC_CHECK(listener != nullptr);
    if (listener == nullptr) {
        return;
    }
    RPC_CHECK(listener->valid());
    RPC_CHECK(listener->port() != 0);

    auto client = rpc::TcpTransport::Connect(rpc::Endpoint{"127.0.0.1", listener->port()},
                                             std::chrono::milliseconds(1000), &status);
    RPC_CHECK(client != nullptr);
    if (client == nullptr) {
        std::printf("[rpc-cross] connect failed: %s\n", status.message.c_str());
        return;
    }
    RPC_CHECK(status.ok());
    RPC_CHECK(IsValidSocket(client->fd()));
    RPC_CHECK(!client->closed());

    auto server_side = listener->Accept(2000, &status);
    RPC_CHECK(server_side != nullptr);
    if (server_side == nullptr) {
        std::printf("[rpc-cross] accept failed: %s\n", status.message.c_str());
        return;
    }
    // 字节级别：写 8 字节，读回 8 字节，内容完全一致（TCP 是字节流，不丢不重）。
    const char kPayload[] = {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h'};
    RPC_CHECK(server_side->WriteAll(kPayload, sizeof(kPayload), &status));
    std::uint8_t buffer[16] = {0};
    const std::ptrdiff_t got = client->Read(buffer, sizeof(kPayload), &status);
    RPC_CHECK_EQ(got, static_cast<std::ptrdiff_t>(sizeof(kPayload)));
    RPC_CHECK(status.ok());
    RPC_CHECK(std::memcmp(buffer, kPayload, sizeof(kPayload)) == 0);

    // 对端关闭：Read 必须返回 0（EOF）而不是 -1；status 为 Ok。
    server_side.reset();
    const std::ptrdiff_t eof = client->Read(buffer, sizeof(buffer), &status);
    RPC_CHECK_EQ(eof, static_cast<std::ptrdiff_t>(0));
    RPC_CHECK(status.ok());

    // 关闭幂等，且关闭后写路径快速失败（不阻塞）。
    client->Close();
    client->Close();
    RPC_CHECK(client->closed());
    rpc::Status write_status;
    RPC_CHECK(!client->WriteAll(kPayload, sizeof(kPayload), &write_status));
    RPC_CHECK(write_status.code == rpc::StatusCode::kUnavailable);
}

// ---------------------------------------------------------------------------
// 6. 错误码映射：写已关闭连接（Windows 上是 WSAECONNRESET/ABORTED）
// ---------------------------------------------------------------------------

void TestWriteAfterPeerClose() {
    Announce("cross: write after peer close -> kUnavailable + errno text");
    rpc::Status status;
    auto listener = rpc::TcpListener::Bind(rpc::Endpoint{"127.0.0.1", 0}, 8, &status);
    RPC_CHECK(listener != nullptr);
    if (listener == nullptr) {
        return;
    }
    auto client = rpc::TcpTransport::Connect(rpc::Endpoint{"127.0.0.1", listener->port()},
                                             std::chrono::milliseconds(1000), &status);
    RPC_CHECK(client != nullptr);
    if (client == nullptr) {
        return;
    }
    auto server_side = listener->Accept(2000, &status);
    RPC_CHECK(server_side != nullptr);
    if (server_side == nullptr) {
        return;
    }
    server_side.reset();
    // 先读到 EOF，确保 FIN 已被本端处理（两个平台的时序差异在这里被抹平）。
    std::uint8_t probe[1] = {0};
    RPC_CHECK_EQ(client->Read(probe, sizeof(probe), &status), static_cast<std::ptrdiff_t>(0));

    // 反复写到缓冲打满：第一次 send 可能仍成功（对端 FIN 后本端还能写），
    // 之后必然失败。512 KiB 足够覆盖两个平台的默认发送缓冲。
    std::vector<std::uint8_t> chunk(64 * 1024, 0x5A);
    bool failed = false;
    rpc::Status write_status;
    for (int attempt = 0; attempt < 8 && !failed; ++attempt) {
        if (!client->WriteAll(chunk.data(), chunk.size(), &write_status)) {
            failed = true;
        }
    }
    RPC_CHECK(failed);
    RPC_CHECK(write_status.code == rpc::StatusCode::kUnavailable);
    RPC_CHECK(write_status.message.find("No error") == std::string::npos);
    RPC_CHECK(write_status.message.find("Unknown error") == std::string::npos);
    if (failed) {
        std::printf("[rpc-cross] write-after-close text: %s\n", write_status.message.c_str());
    }
}

// ---------------------------------------------------------------------------
// 7. 连接超时 / 不可达（环境相关，但必须给出正确的错误域）
// ---------------------------------------------------------------------------

void TestConnectTimeoutOrUnreachable() {
    Announce("cross: connect timeout/unreachable -> correct error domain");
    rpc::Status status;
    // TEST-NET-1（RFC 5737，保证不可路由）。两种可接受结果：
    // - 走满超时 → kDeadlineExceeded + "timed out"；
    // - 立刻收到 ENETUNREACH/EHOSTUNREACH → kUnavailable + errno 文本。
    // 无论哪种，都必须是 errno 语义（不能是 "No error"），且总耗时被 timeout 拦住。
    const auto start = Clock::now();
    auto transport = rpc::TcpTransport::Connect(rpc::Endpoint{"192.0.2.1", 81},
                                                std::chrono::milliseconds(200), &status);
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
    RPC_CHECK(transport == nullptr);
    RPC_CHECK(!status.ok());
    RPC_CHECK(status.message.find("No error") == std::string::npos);
    RPC_CHECK(status.message.find("Unknown error") == std::string::npos);
    if (status.code == rpc::StatusCode::kDeadlineExceeded) {
        RPC_CHECK(status.message.find("timed out") != std::string::npos);
        RPC_CHECK(elapsed.count() >= 150);
    } else {
        RPC_CHECK(status.code == rpc::StatusCode::kUnavailable);
        RPC_CHECK(!status.message.empty());
    }
    RPC_CHECK(elapsed.count() < 3000);
    std::printf("[rpc-cross] timeout case: code=%u elapsed=%lldms text=%s\n",
                static_cast<unsigned>(status.code), static_cast<long long>(elapsed.count()),
                status.message.c_str());
}

// ---------------------------------------------------------------------------
// 8. 句柄宽度（编译期 + 运行期防截断回归）
// ---------------------------------------------------------------------------

void TestSocketHandleWidth() {
    Announce("cross: SocketHandle width (no int truncation)");
    // 编译期：SocketHandle 必须与**原生句柄**同宽。
    // Windows 的 SOCKET 是 UINT_PTR（64 位）；任何人把它改回 int，这里立刻
    // 编译失败（4 != 8）。POSIX 的 fd 本来就是 int，断言恒真但把契约写死。
#if defined(_WIN32)
    static_assert(sizeof(SocketHandle) == sizeof(SOCKET),
                  "SocketHandle 必须与 SOCKET 同宽（64 位）；改回 int 会截断句柄");
    const std::size_t native_handle_bytes = sizeof(SOCKET);
#else
    static_assert(sizeof(SocketHandle) == sizeof(int),
                  "POSIX 的 SocketHandle 就是 int fd");
    const std::size_t native_handle_bytes = sizeof(int);
#endif
    // 用 volatile 局部变量而不是裸 sizeof：MSVC 会把「两个常量比较」判成
    // C4127（条件表达式是常量），而本项目在 Windows 上按零警告维护。
    volatile std::size_t socket_handle_bytes = sizeof(SocketHandle);
    RPC_CHECK(socket_handle_bytes == native_handle_bytes);

    rpc::Status status;
    auto listener = rpc::TcpListener::Bind(rpc::Endpoint{"127.0.0.1", 0}, 8, &status);
    RPC_CHECK(listener != nullptr);
    if (listener == nullptr) {
        return;
    }
    // 运行期：句柄有效（Windows 上若被截断成 int，IsValidSocket 会失败或得
    // 到不可用的句柄）。
    const SocketHandle handle = listener->fd();
    RPC_CHECK(IsValidSocket(handle));
    RPC_CHECK(handle == ToNative(handle));  // 位模式往返不丢

    auto client = rpc::TcpTransport::Connect(rpc::Endpoint{"127.0.0.1", listener->port()},
                                             std::chrono::milliseconds(1000), &status);
    RPC_CHECK(client != nullptr);
    if (client != nullptr) {
        RPC_CHECK(IsValidSocket(client->fd()));
        // Transport 接口的静态类型：必须是 SocketHandle 而非 int。
        static_assert(std::is_same<decltype(client->fd()), SocketHandle>::value,
                      "Transport::fd() 必须返回 SocketHandle");
        auto server_side = listener->Accept(2000, &status);
        RPC_CHECK(server_side != nullptr);
    }
}

}  // namespace

int main() {
    TestPayloadGoldenBytes();
    TestFrameHeaderLayout();
    TestHalfPacketReassembly();
    TestErrorDomainMapping();
    TestConnectRefused();
    TestPeerCloseEof();
    TestWriteAfterPeerClose();
    TestConnectTimeoutOrUnreachable();
    TestSocketHandleWidth();
    // A2 测试增强：大数据量/随机压力/多场景/混合模拟（tests/rpc/rpc_a2_stress.hpp）。
    // 通过 GO2CPP_TEST_SCALE 可缩放规模（默认满额）。
    rpc_a2::RunAll();
    return Summary("cross");
}
