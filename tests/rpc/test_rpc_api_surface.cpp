// RPC public API surface tests (standalone main, ASCII only).
//
// Purpose: give direct evidence for public APIs that the behavioural suites
// (test_rpc*, test_rpc_protocol) only reach indirectly: invalid/empty handles,
// default hook implementations, registry freeze/duplicate rules, protocol
// boundary rejection, endpoint parsing and socket error mapping.
//
// This file is registered by cmake/Go2CppTests.cmake as an independent target
// (go2cpp_rpc_api_test) and is intentionally quiet and fast.

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#else
#include <netinet/in.h>
#include <netinet/tcp.h>
#endif

#include "go2cpp/platform/socket_compat.hpp"
#include "go2cpp/rpc/rpc.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what);
    }
}

#define CHECK_TRUE(expr) Check((expr), #expr)
#define CHECK_FALSE(expr) Check(!(expr), "!" #expr)

using namespace go2cpp::rpc;  // NOLINT
using go2cpp::frame::Frame;
using go2cpp::reflect::Buffer;

/// Minimal transport that keeps every optional hook at its default.
class StubTransport final : public Transport {
   public:
    bool WriteAll(const void*, std::size_t, Status*) override { return true; }
    std::ptrdiff_t Read(void*, std::size_t, Status*) override { return 0; }
    void Close() noexcept override {}
};

/// @brief 活跃读线程数（D1 用：跨界观察读线程是否真的退出）。
std::atomic<int> g_active_readers{0};

/// @brief 模拟「Close 不能立刻唤醒阻塞读」的传输：Close 后读线程仍活 150 ms。
///
/// 修复前 `~Client` 只 `Close` 不等读线程，析构返回时 `g_active_readers` 仍为 1。
class SlowWakeTransport final : public Transport {
   public:
    bool WriteAll(const void*, std::size_t, Status*) override { return true; }

    std::ptrdiff_t Read(void*, std::size_t, Status*) override {
        g_active_readers.fetch_add(1);
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this] { return m_closed; });
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        g_active_readers.fetch_sub(1);
        return 0;
    }

    void Close() noexcept override {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_closed = true;
        m_cv.notify_all();
    }

    bool pollable() const noexcept override { return false; }  // 强制独立读线程

   private:
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_closed = false;
};

struct SurfaceService {
    int Echo(int value) { return value; }
};

void TestStatus() {
    CHECK_TRUE(Status::Ok().ok());
    CHECK_TRUE(Status::Ok().ToString() == "OK");
    CHECK_TRUE(Status(StatusCode::kCancelled, "stop").ToString() == "CANCELLED: stop");
    CHECK_TRUE(Status(StatusCode::kInternal).ToString() == "INTERNAL");

    Status status(StatusCode::kUnavailable, "down");
    CHECK_FALSE(status.ok());
    CHECK_FALSE(static_cast<bool>(status));
    status.Clear();
    CHECK_TRUE(status.ok());
    CHECK_TRUE(status.message.empty());

    const Status error = Status::Error(StatusCode::kNotFound, "missing");
    CHECK_TRUE(error.code == StatusCode::kNotFound);
    CHECK_TRUE(error.message == "missing");

    RpcError rpc_error(Status(StatusCode::kAborted, "conflict"));
    CHECK_TRUE(rpc_error.status().code == StatusCode::kAborted);
    CHECK_TRUE(std::strcmp(rpc_error.what(), "ABORTED: conflict") == 0);

    bool names_ok = true;
    for (int code = 0; code <= 15; ++code) {
        if (StatusCodeName(static_cast<StatusCode>(code)) == nullptr) {
            names_ok = false;
        }
    }
    CHECK_TRUE(names_ok);
}

void TestEndpointAndErrors() {
    Endpoint endpoint;
    CHECK_TRUE(Endpoint::Parse("127.0.0.1:8080", &endpoint));
    CHECK_TRUE(endpoint.host == "127.0.0.1");
    CHECK_TRUE(endpoint.port == 8080);
    CHECK_TRUE(Endpoint::Parse(":9000", &endpoint));
    CHECK_TRUE(endpoint.host.empty());
    CHECK_TRUE(endpoint.port == 9000);
    CHECK_FALSE(Endpoint::Parse("nocolon", &endpoint));
    CHECK_FALSE(Endpoint::Parse("[::1]:80", &endpoint));
    CHECK_TRUE((Endpoint{"", 8080}).ToString() == ":8080");
    CHECK_TRUE((Endpoint{"127.0.0.1", 1}).ToString() == "127.0.0.1:1");

    const Status socket_error = SocketErrorStatus("connect", ECONNREFUSED);
    CHECK_TRUE(socket_error.code == StatusCode::kUnavailable);
    CHECK_TRUE(socket_error.message.find("connect") != std::string::npos);
}

void TestDefaultHooks() {
    StubTransport stub;
    CHECK_FALSE(stub.pollable());
    CHECK_TRUE(stub.fd() == kInvalidSocket);
    CHECK_TRUE(stub.WaitReadable(1) == -1);
    Transport* base = &stub;
    base->Close();  // virtual call through the interface
    CHECK_TRUE(base->Read(nullptr, 0, nullptr) == 0);
}

void TestClientHandles() {
    ClientStream stream;
    CHECK_FALSE(stream.valid());
    CHECK_TRUE(stream.id() == 0);
    CHECK_TRUE(stream.done());
    CHECK_TRUE(stream.Finish().code == StatusCode::kFailedPrecondition);
    CHECK_FALSE(stream.Cancel());

    int value = 0;
    Status status;
    CHECK_FALSE(stream.Next<int>(nullptr, &status));
    CHECK_TRUE(status.code == StatusCode::kInvalidArgument);
    CHECK_FALSE(stream.Next<int>(&value, &status));
    CHECK_TRUE(status.code == StatusCode::kFailedPrecondition);

    PendingCall<int> pending;
    CHECK_FALSE(pending.valid());
    CHECK_TRUE(pending.id() == 0);
    CHECK_TRUE(pending.done());
    CHECK_FALSE(pending.Cancel());
    CHECK_TRUE(pending.Wait(nullptr).code == StatusCode::kInvalidArgument);
    CHECK_TRUE(pending.Wait(&value).code == StatusCode::kInternal);
    bool pending_threw = false;
    try {
        (void)pending.Wait();
    } catch (const RpcError&) {
        pending_threw = true;
    }
    CHECK_TRUE(pending_threw);

    ServerStream server_stream;
    CHECK_FALSE(server_stream.valid());
    CHECK_TRUE(server_stream.id() == 0);
    CHECK_FALSE(server_stream.cancelled());
    CHECK_FALSE(server_stream.Send<int>(7));
    CHECK_FALSE(server_stream.SendSerialized(nullptr, 0));
    CHECK_TRUE(server_stream.Finish().code == StatusCode::kFailedPrecondition);

    Client disconnected("bad-address");
    CHECK_FALSE(disconnected.connected());
    CHECK_TRUE(disconnected.last_error().code == StatusCode::kInvalidArgument);
    CHECK_TRUE(disconnected.timeout() == std::chrono::milliseconds(5000));
    disconnected.set_timeout(std::chrono::milliseconds(123));
    CHECK_TRUE(disconnected.timeout() == std::chrono::milliseconds(123));
    disconnected.Close();
    disconnected.Close();

    int out = 0;
    CHECK_TRUE(disconnected.TryCall<int>("S.Echo", &out).code ==
               StatusCode::kInvalidArgument);
    CHECK_TRUE(disconnected.TryCall<int>("S.Echo", nullptr).code ==
               StatusCode::kInvalidArgument);
    CHECK_TRUE(disconnected.CallStatus("S.Echo").code == StatusCode::kInvalidArgument);
    CHECK_FALSE(disconnected.AsyncCall<int>("S.Echo").valid());
    auto pending_start_failed = disconnected.AsyncCall<int>("S.Echo");
    CHECK_TRUE(pending_start_failed.Wait(&out).code == StatusCode::kInvalidArgument);
    bool threw = false;
    try {
        (void)disconnected.Call<int>("S.Echo");
    } catch (const RpcError& error) {
        threw = error.status().code != StatusCode::kOk;
    }
    CHECK_TRUE(threw);
    bool void_call_threw = false;
    try {
        disconnected.Call<void>("S.Echo");
    } catch (const RpcError&) {
        void_call_threw = true;
    }
    CHECK_TRUE(void_call_threw);

    Client null_transport(std::unique_ptr<Transport>{}, ClientOptions{});
    CHECK_TRUE(null_transport.last_error().code == StatusCode::kInvalidArgument);
}

/// @brief D1：`~Client` 必须等读线程真正退出后才返回。
void TestClientDestructorJoinsReader() {
    g_active_readers.store(0);
    {
        ClientOptions options;
        Client client(std::unique_ptr<Transport>(new SlowWakeTransport()), options);
        CHECK_TRUE(client.connected());
        for (int waited = 0; waited < 200 && g_active_readers.load() == 0; ++waited) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK_TRUE(g_active_readers.load() == 1);
    }  // ~Client：修复前立即返回，读线程仍在 150 ms 的 sleep 中
    CHECK_TRUE(g_active_readers.load() == 0);
}

void TestRegistry() {
    ServiceRegistry registry;
    CHECK_TRUE(registry.size() == 0);
    CHECK_FALSE(registry.frozen());
    CHECK_TRUE(registry.Find("S.Echo") == nullptr);

    SurfaceService service;
    const MethodBinding binding = Method<&SurfaceService::Echo>("Echo");
    CHECK_TRUE(binding.name != nullptr);
    CHECK_TRUE(binding.argc == 1);
    CHECK_FALSE(binding.streaming);
    CHECK_TRUE(binding.invoke != nullptr);

    CHECK_TRUE(registry.AddBindings("S", &service, &binding, 1));
    CHECK_TRUE(registry.size() == 1);
    CHECK_TRUE(registry.Find("S.Echo") != nullptr);
    CHECK_TRUE(registry.Find("S.Missing") == nullptr);
    const std::vector<std::string> names = registry.MethodNames();
    CHECK_TRUE(names.size() == 1);
    CHECK_TRUE(names[0] == "S.Echo");

    // Duplicate, invalid name, null array and empty array all fail atomically.
    CHECK_FALSE(registry.AddBindings("S", &service, &binding, 1));
    CHECK_FALSE(registry.AddBindings("bad name", &service, &binding, 1));
    CHECK_FALSE(registry.AddBindings("S", &service, nullptr, 1));
    CHECK_FALSE(registry.AddBindings("S", &service, &binding, 0));
    CHECK_TRUE(registry.size() == 1);

    registry.Freeze();
    CHECK_TRUE(registry.frozen());
    CHECK_FALSE(registry.AddBindings("Other", &service, &binding, 1));

    // Explicit bindings overload of Server::Register (not the templated ADL one).
    Server server;
    SurfaceService server_service;
    const MethodBinding server_binding = Method<&SurfaceService::Echo>("Echo");
    CHECK_TRUE(server.Register("S", static_cast<void*>(&server_service), &server_binding, 1));
    CHECK_TRUE(server.registry().Find("S.Echo") != nullptr);
    CHECK_TRUE(server.address().empty());
}

void TestCallContext() {
    CallContext empty;
    CHECK_TRUE(empty.id() == 0);
    CHECK_TRUE(empty.method().empty());
    CHECK_FALSE(empty.cancelled());
    CHECK_FALSE(empty.done());

    const std::string method = "S.Slow";
    std::atomic<bool> cancelled{false};
    CallContext context(42, &method, &cancelled);
    CHECK_TRUE(context.id() == 42);
    CHECK_TRUE(context.method() == "S.Slow");
    CHECK_FALSE(context.cancelled());
    cancelled.store(true, std::memory_order_relaxed);
    CHECK_TRUE(context.cancelled());
    CHECK_TRUE(context.done());
}

void TestServerSurface() {
    Server server;
    CHECK_FALSE(server.running());
    CHECK_TRUE(server.port() == 0);
    CHECK_TRUE(server.registry().size() == 0);
    CHECK_FALSE(server.AddConnection(std::unique_ptr<Transport>{}));
    server.Stop();
    server.Stop();
    CHECK_FALSE(server.Listen("bad-address"));
    CHECK_FALSE(server.running());
}

void TestProtocolBoundaries() {
    std::vector<std::uint8_t> out;
    Buffer args;
    std::string error;
    Frame frame;

    CHECK_FALSE(EncodeRequest(out, 1, "", args));
    CHECK_TRUE(out.empty());
    CHECK_FALSE(EncodeRequest(out, 1, std::string(129, 'M'), args));
    CHECK_TRUE(EncodeRequest(out, 1, "S.Echo", args));

    RequestMessage request;
    frame.type = static_cast<std::uint8_t>(FrameType::kRequest);
    frame.flags = 0;
    frame.payload = out;
    CHECK_TRUE(DecodeRequest(frame, &request, &error));
    CHECK_TRUE(request.call_id == 1);
    CHECK_TRUE(request.method == "S.Echo");
    CHECK_FALSE(request.streaming);
    CHECK_FALSE(request.sync_only);
    CHECK_FALSE(request.has_trace);

    frame.payload = out;
    frame.payload.push_back(0);
    CHECK_FALSE(DecodeRequest(frame, &request, &error));
    frame.payload.clear();
    CHECK_FALSE(DecodeRequest(frame, &request, &error));

    // call_id=7, method "M", declared args length 5 but no bytes follow.
    frame.payload = {0x07, 0x01, 'M', 0x05};
    CHECK_FALSE(DecodeRequest(frame, &request, &error));

    // Trace flag without the 32-byte tail.
    frame.payload = {0x07, 0x01, 'M', 0x00};
    frame.flags = kFlagTrace;
    CHECK_FALSE(DecodeRequest(frame, &request, &error));

    // Trace flag with a zeroed tail decodes, but has_trace stays false.
    frame.payload = {0x07, 0x01, 'M', 0x00};
    frame.payload.insert(frame.payload.end(), 32, 0);
    CHECK_TRUE(DecodeRequest(frame, &request, &error));
    CHECK_FALSE(request.has_trace);

    // Flag bits surface as fields.
    frame.payload = {0x07, 0x01, 'M', 0x00};
    frame.flags = kFlagStreaming | kFlagSyncOnly;
    CHECK_TRUE(DecodeRequest(frame, &request, &error));
    CHECK_TRUE(request.streaming);
    CHECK_TRUE(request.sync_only);

    CHECK_FALSE(EncodeResponse(out, 1, Status(static_cast<StatusCode>(16)), args));
    CHECK_FALSE(EncodeResponse(out, 1, Status(StatusCode::kInternal, std::string(4097, 'x')),
                               args));
    CHECK_TRUE(EncodeResponse(out, 1, Status::Ok(), args));
    ResponseMessage response;
    frame.type = static_cast<std::uint8_t>(FrameType::kResponse);
    frame.flags = 0;
    frame.payload = out;
    CHECK_TRUE(DecodeResponse(frame, &response, &error));
    CHECK_TRUE(response.call_id == 1);
    CHECK_TRUE(response.status.ok());
    frame.payload = {0x01, 0x10};  // status code 16 is out of range
    CHECK_FALSE(DecodeResponse(frame, &response, &error));
    frame.payload = out;
    frame.payload.push_back(0);
    CHECK_FALSE(DecodeResponse(frame, &response, &error));

    CHECK_TRUE(EncodeStreamData(out, 3, 9, nullptr, 0));
    frame.type = static_cast<std::uint8_t>(FrameType::kStreamData);
    frame.payload = out;
    StreamDataMessage stream_data;
    CHECK_TRUE(DecodeStreamData(frame, &stream_data, &error));
    CHECK_TRUE(stream_data.call_id == 3);
    CHECK_TRUE(stream_data.sequence == 9);
    CHECK_TRUE(stream_data.payload.empty());
    frame.payload = {0x03, 0x09, 0x04};
    CHECK_FALSE(DecodeStreamData(frame, &stream_data, &error));

    CHECK_FALSE(EncodeStreamEnd(out, 1, Status(static_cast<StatusCode>(16))));
    CHECK_TRUE(EncodeStreamEnd(out, 1, Status(StatusCode::kNotFound, "gone")));
    frame.type = static_cast<std::uint8_t>(FrameType::kStreamEnd);
    frame.payload = out;
    StreamEndMessage stream_end;
    CHECK_TRUE(DecodeStreamEnd(frame, &stream_end, &error));
    CHECK_TRUE(stream_end.status.code == StatusCode::kNotFound);
    CHECK_TRUE(stream_end.status.message == "gone");

    std::uint64_t call_id = 0;
    CHECK_TRUE(EncodeCancel(out, 11));
    frame.type = static_cast<std::uint8_t>(FrameType::kCancel);
    frame.payload = out;
    CHECK_TRUE(DecodeCallId(frame, &call_id, &error));
    CHECK_TRUE(call_id == 11);
    CHECK_TRUE(EncodePing(out, 12, false));
    frame.payload = out;
    CHECK_TRUE(DecodeCallId(frame, &call_id, &error));
    CHECK_TRUE(call_id == 12);
    frame.payload.push_back(0);
    CHECK_FALSE(DecodeCallId(frame, &call_id, &error));
    frame.payload.clear();
    CHECK_FALSE(DecodeCallId(frame, &call_id, &error));

    CHECK_TRUE(FrameTypeName(FrameType::kRequest) != nullptr);
    CHECK_TRUE(FrameTypeName(FrameType::kResponse) != nullptr);
    CHECK_TRUE(FrameTypeName(FrameType::kStreamData) != nullptr);
    CHECK_TRUE(FrameTypeName(FrameType::kStreamEnd) != nullptr);
    CHECK_TRUE(FrameTypeName(FrameType::kCancel) != nullptr);
    CHECK_TRUE(FrameTypeName(FrameType::kPing) != nullptr);
    CHECK_TRUE(FrameTypeName(FrameType::kPong) != nullptr);
}

void TestTcpTransportSurface() {
    Status status;
    auto listener = TcpListener::Bind(Endpoint{"127.0.0.1", 0}, 8, &status);
    CHECK_TRUE(listener != nullptr);
    CHECK_TRUE(status.ok());
    if (listener == nullptr) {
        return;
    }
    CHECK_TRUE(listener->port() != 0);
    CHECK_TRUE(listener->valid());
    CHECK_TRUE(IsValidSocket(listener->fd()));

    auto no_connection = listener->Accept(5, &status);
    CHECK_TRUE(no_connection == nullptr);
    CHECK_TRUE(status.ok());  // timeout is not an error for Accept

    auto client = TcpTransport::Connect(Endpoint{"127.0.0.1", listener->port()},
                                        std::chrono::milliseconds(1000), &status);
    CHECK_TRUE(client != nullptr);
    CHECK_TRUE(status.ok());
    if (client != nullptr) {
        CHECK_TRUE(client->pollable());
        CHECK_TRUE(IsValidSocket(client->fd()));
        CHECK_FALSE(client->closed());
    }
    auto server_side = listener->Accept(1000, &status);
    CHECK_TRUE(server_side != nullptr);
    // 服务端 accept 路径必须恒开 NODELAY（transport.hpp 契约）。
    if (server_side != nullptr) {
        // **初值必须是 0 而不是 -1**：Windows 的 winsock 对 TCP_NODELAY 的
        // getsockopt 只回写 1 字节（BOOLEAN，实测 Python/原生/封装一致），
        // 用 -1（0xFFFFFFFF）接收时低字节变成 1 → 读到 0xFFFFFF01 = -255。
        // 该行为与 MinGW/MSVC 无关，是平台选项长度语义（阶段 3 归因 #14 复核）。
        int server_flag = 0;
        CHECK_TRUE(go2cpp::platform::GetSocketOptionInt(
            server_side->fd(), IPPROTO_TCP, TCP_NODELAY, &server_flag));
        std::fprintf(stderr, "[rpc] accepted TCP_NODELAY=%d errno=%d\n",
                     server_flag, errno);
        CHECK_TRUE(server_flag == 1);
    }

    // D17：`tcp_no_delay` 必须真正落到 socket 选项（修复前是死字段，恒开）。
    if (client != nullptr) {
        int no_delay_flag = 0;  // 同 :459 注释：Windows 只回写 1 字节。
        CHECK_TRUE(go2cpp::platform::GetSocketOptionInt(client->fd(), IPPROTO_TCP,
                                                       TCP_NODELAY, &no_delay_flag));
        // 失败时打印实际值 + errno：Windows 侧诊断（阶段 3 归因 #14）。
        std::fprintf(stderr, "[rpc] client TCP_NODELAY=%d errno=%d\n",
                     no_delay_flag, errno);
        CHECK_TRUE(no_delay_flag == 1);  // 默认开启
    }
    auto plain = TcpTransport::Connect(Endpoint{"127.0.0.1", listener->port()},
                                       std::chrono::milliseconds(1000), &status, false);
    CHECK_TRUE(plain != nullptr);
    if (plain != nullptr) {
        int no_delay_flag = 0;  // 同 :459 注释：Windows 只回写 1 字节。
        CHECK_TRUE(go2cpp::platform::GetSocketOptionInt(plain->fd(), IPPROTO_TCP,
                                                       TCP_NODELAY, &no_delay_flag));
        std::fprintf(stderr, "[rpc] explicit-false TCP_NODELAY=%d errno=%d\n",
                     no_delay_flag, errno);
        CHECK_TRUE(no_delay_flag == 0);  // 显式 false 必须关闭 NODELAY
        plain->Close();
    }

    if (client != nullptr && server_side != nullptr) {
        const char message[] = "a";
        CHECK_TRUE(client->WriteAll(message, 1, &status));
        char buffer[4] = {0, 0, 0, 0};
        CHECK_TRUE(server_side->Read(buffer, 1, &status) == 1);
        CHECK_TRUE(buffer[0] == 'a');
        CHECK_TRUE(client->WaitReadable(20) == 0);  // no server -> client bytes yet
        client->Close();
        CHECK_TRUE(client->closed());
        CHECK_FALSE(client->WriteAll(message, 1, &status));
        client->Close();  // idempotent
    }
    if (server_side != nullptr) {
        server_side->Close();
        server_side->Close();
    }
    listener->Close();
    listener->Close();

    Status refused;
    auto dead = TcpTransport::Connect(Endpoint{"127.0.0.1", 1},
                                      std::chrono::milliseconds(100), &refused);
    if (dead == nullptr) {
        CHECK_FALSE(refused.ok());
    }
}

}  // namespace

int main() {
    TestStatus();
    TestEndpointAndErrors();
    TestDefaultHooks();
    TestClientHandles();
    TestClientDestructorJoinsReader();
    TestRegistry();
    TestCallContext();
    TestServerSurface();
    TestProtocolBoundaries();
    TestTcpTransportSurface();
    std::printf("rpc api surface: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
