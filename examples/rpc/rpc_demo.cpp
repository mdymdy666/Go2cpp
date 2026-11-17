// RPC 示例：一次 unary 调用 + 错误路径 + 异步取消 + 服务端流。
//
// 要点：
//  - 消息类型是普通 struct，用 go2cpp::reflect::FieldList 特化注册字段；
//  - GO2CPP_RPC_SERVICE 必须放在**服务类型所在的命名空间**（ADL 查找方法表）；
//  - 只用 127.0.0.1:0（内核分配端口），不依赖外部网络，可进 CI。
#include "go2cpp/rpc/client.hpp"
#include "go2cpp/rpc/server.hpp"
#include "go2cpp/reflect/field.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>

namespace rpcexample {

struct EchoRequest {
    std::string message;
};

struct EchoReply {
    std::string message;
};

struct SubscribeRequest {
    std::int32_t count = 0;
};

struct Chunk {
    std::int32_t seq = 0;
    std::string text;
};

class EchoService {
public:
    // unary：out 参数 + 状态。
    go2cpp::rpc::Status Echo(const EchoRequest& request, EchoReply* reply) {
        if (reply == nullptr) {
            return go2cpp::rpc::Status(go2cpp::rpc::StatusCode::kInvalidArgument,
                                       "null reply");
        }
        reply->message = "echo: " + request.message;
        return go2cpp::rpc::Status::Ok();
    }

    // 慢方法：给客户端足够窗口演示 AsyncCall::Cancel（真实业务里是长查询）。
    go2cpp::rpc::Status Slow(const EchoRequest& request, EchoReply* reply) {
        if (reply == nullptr) {
            return go2cpp::rpc::Status(go2cpp::rpc::StatusCode::kInvalidArgument,
                                       "null reply");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        reply->message = "slow: " + request.message;
        return go2cpp::rpc::Status::Ok();
    }

    // 服务端流：逐条推送，客户端逐条 Next；Send 失败说明对端已断开。
    go2cpp::rpc::Status Watch(const SubscribeRequest& request,
                              go2cpp::rpc::ServerStream* stream) {
        if (stream == nullptr) {
            return go2cpp::rpc::Status(go2cpp::rpc::StatusCode::kInternal,
                                       "null stream");
        }
        for (std::int32_t index = 0; index < request.count; ++index) {
            Chunk chunk;
            chunk.seq = index;
            chunk.text = "chunk-" + std::to_string(index);
            if (!stream->Send(chunk)) {
                return go2cpp::rpc::Status(go2cpp::rpc::StatusCode::kUnavailable,
                                           "stream send failed");
            }
        }
        return go2cpp::rpc::Status::Ok();
    }
};

// 方法表：注册 EchoService 的三个方法（必须在 rpcexample 命名空间内）。
GO2CPP_RPC_SERVICE(EchoService, Echo, Slow, Watch)

}  // namespace rpcexample

// 反射字段注册：RPC 框架用它序列化参数/返回值。
namespace go2cpp::reflect {

template <>
struct FieldList<rpcexample::EchoRequest> {
    static constexpr TypeId kId = 9001;
    static constexpr const char* kName = "rpc.example.EchoRequest";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(rpcexample::EchoRequest, message),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<rpcexample::EchoReply> {
    static constexpr TypeId kId = 9002;
    static constexpr const char* kName = "rpc.example.EchoReply";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(rpcexample::EchoReply, message),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<rpcexample::SubscribeRequest> {
    static constexpr TypeId kId = 9003;
    static constexpr const char* kName = "rpc.example.SubscribeRequest";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(rpcexample::SubscribeRequest, count),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

template <>
struct FieldList<rpcexample::Chunk> {
    static constexpr TypeId kId = 9004;
    static constexpr const char* kName = "rpc.example.Chunk";
    static const FieldDescriptor* Fields(std::size_t& count) {
        static const FieldDescriptor fields[] = {
            GO2CPP_REFLECT_FIELD(rpcexample::Chunk, seq),
            GO2CPP_REFLECT_FIELD(rpcexample::Chunk, text),
        };
        count = sizeof(fields) / sizeof(fields[0]);
        return fields;
    }
};

}  // namespace go2cpp::reflect

int main() {
    rpcexample::EchoService service;
    go2cpp::rpc::Server server;
    if (!server.Register("Echo", &service)) {
        std::fprintf(stderr, "Register failed\n");
        return 1;
    }
    if (!server.Listen("127.0.0.1:0")) {
        std::fprintf(stderr, "Listen failed\n");
        return 1;
    }
    std::printf("server listening on 127.0.0.1:%u\n",
                static_cast<unsigned>(server.port()));

    go2cpp::rpc::Client client("127.0.0.1:" + std::to_string(server.port()));
    if (!client.connected()) {
        std::fprintf(stderr, "client connect failed\n");
        server.Stop();
        return 1;
    }

    // 1) unary：失败抛 RpcError 的便捷版。
    const rpcexample::EchoReply reply =
        client.Call<rpcexample::EchoReply>("Echo.Echo", rpcexample::EchoRequest{"hello"});
    std::printf("call: reply = %s\n", reply.message.c_str());

    // 2) 错误路径：调用不存在的方法，TryCall 返回 kNotFound（不抛异常）。
    rpcexample::EchoReply unused;
    const go2cpp::rpc::Status missing =
        client.TryCall("Echo.Missing", &unused, rpcexample::EchoRequest{"x"});
    std::printf("error: code = %s\n", go2cpp::rpc::StatusCodeName(missing.code));

    // 3) 异步取消：发起后立即 Cancel，Wait 返回 kCancelled（服务端收到 Cancel 帧）。
    auto pending = client.AsyncCall<rpcexample::EchoReply>(
        "Echo.Slow", rpcexample::EchoRequest{"cancel-me"});
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    pending.Cancel();
    rpcexample::EchoReply unused_slow;
    const go2cpp::rpc::Status cancelled = pending.Wait(&unused_slow);
    std::printf("cancel: code = %s\n", go2cpp::rpc::StatusCodeName(cancelled.code));

    // 4) 服务端流：OpenStream + Next 逐条取，结束后 status.ok()。
    auto stream = client.OpenStream("Echo.Watch", rpcexample::SubscribeRequest{3});
    if (!stream.valid()) {
        std::fprintf(stderr, "OpenStream failed\n");
        server.Stop();
        return 1;
    }
    rpcexample::Chunk chunk;
    go2cpp::rpc::Status stream_status;
    while (stream.Next(&chunk, &stream_status)) {
        std::printf("stream: seq = %d, text = %s\n", chunk.seq, chunk.text.c_str());
    }
    std::printf("stream: end code = %s\n",
                go2cpp::rpc::StatusCodeName(stream_status.code));

    server.Stop();
    return 0;
}
