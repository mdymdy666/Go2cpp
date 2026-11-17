// RPC 示例：本地 server + client 一次 unary 调用（Echo 服务）。
//
// 要点：
//  - 消息类型是普通 struct，用 go2cpp::reflect::FieldList 特化注册字段；
//  - GO2CPP_RPC_SERVICE 必须放在**服务类型所在的命名空间**（ADL 查找方法表）。
#include "go2cpp/rpc/client.hpp"
#include "go2cpp/rpc/server.hpp"
#include "go2cpp/reflect/field.hpp"

#include <cstdio>
#include <string>

namespace rpcexample {

struct EchoRequest {
    std::string message;
};

struct EchoReply {
    std::string message;
};

class EchoService {
public:
    go2cpp::rpc::Status Echo(const EchoRequest& request, EchoReply* reply) {
        if (reply == nullptr) {
            return go2cpp::rpc::Status(go2cpp::rpc::StatusCode::kInvalidArgument,
                                       "null reply");
        }
        reply->message = "echo: " + request.message;
        return go2cpp::rpc::Status::Ok();
    }
};

// 方法表：注册 EchoService::Echo（必须在 rpcexample 命名空间内）。
GO2CPP_RPC_SERVICE(EchoService, Echo)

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
    const rpcexample::EchoReply reply =
        client.Call<rpcexample::EchoReply>("Echo.Echo", rpcexample::EchoRequest{"hello"});
    std::printf("reply = %s\n", reply.message.c_str());

    server.Stop();
    return 0;
}
