/**
 * @file stun_card.cpp
 * @brief 卡片 1：STUN Binding / XOR-MAPPED-ADDRESS / 模拟 NAT 公网映射。
 *
 * @details 本卡做三件事：
 *
 *          1. 在本机起一个真实 `StunServer`（primary=127.0.0.1，alternate=
 *             127.0.0.2），用真实 `StunClient` 发 Binding Request，展示
 *             「服务器看到的源地址」；
 *          2. 走一遍带属性的通用 `Exchange()`，打印事务 ID 与响应属性数量，
 *             证明 XOR-MAPPED-ADDRESS 是从线格式里解析出来的，而不是照抄
 *             本地 socket；
 *          3. 在客户端与服务器之间插入 `NatSimulator(FullCone)`，让映射地址
 *             与本地 socket 不同——这是「公网映射」在单机上最接近真实的
 *             可复现实验。
 *
 * @copyright MIT License
 */

#include "cards.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>

#include "go2cpp/p2p/stun_client.hpp"
#include "go2cpp/p2p/stun_message.hpp"
#include "go2cpp/p2p/stun_server.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "nat_sim.hpp"

namespace demo04 {
namespace {

using go2cpp::p2p::Endpoint;
using go2cpp::p2p::StunClient;
using go2cpp::p2p::StunMessage;
using go2cpp::p2p::StunServer;
using go2cpp::p2p::StunServerConfig;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;
using namespace std::chrono_literals;

/// 启动 STUN 服务器；alternate 不可绑定时自动降级为单地址并写日志。
std::unique_ptr<StunServer> StartStunServer(CardSink& sink, bool* has_alternate) {
    StunServerConfig config;
    config.primary = Endpoint::Loopback(0);
    config.alternate = Endpoint::Parse("127.0.0.2:0").value_or(Endpoint());
    config.software = "go2cpp-demo04-stun/1.0";
    config.support_change_request = true;
    std::string error;
    auto server = std::make_unique<StunServer>(config);
    if (server->Start(&error)) {
        *has_alternate = server->alternate_endpoint().valid();
        return server;
    }
    sink.Log("带 alternate 的 STUN 服务器启动失败（" + error + "），降级为单地址");
    config.alternate = Endpoint();
    error.clear();
    server = std::make_unique<StunServer>(config);
    if (!server->Start(&error)) {
        sink.Log("STUN 服务器最终启动失败: " + error);
        return nullptr;
    }
    *has_alternate = false;
    return server;
}

}  // namespace

void RunStunCard(CardSink& sink) {
    sink.Metric("协议", "RFC 5389 Binding");
    sink.SetColumns({"项目", "端点 / 值", "说明"});

    bool has_alternate = false;
    std::unique_ptr<StunServer> server = StartStunServer(sink, &has_alternate);
    if (!server) {
        sink.Fail("本机 STUN 服务器启动失败");
        return;
    }
    sink.Log("STUN 服务器已启动：primary=" + server->primary_endpoint().ToString() +
             (has_alternate ? " alternate=" + server->alternate_endpoint().ToString()
                            : "（无 alternate）"));
    sink.Metric("STUN 服务器", server->primary_endpoint().ToString());

    // ---- 1. 本机直连：本地 socket 与映射地址应当一致 ---------------------
    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    config.receive_buffer_bytes = 0;
    config.send_buffer_bytes = 0;
    UdpTransport local(config);
    std::string error;
    if (!local.Start(&error)) {
        sink.Fail("本地 UDP transport 启动失败: " + error);
        server->Stop();
        return;
    }
    const Endpoint local_endpoint = local.LocalEndpoint();
    sink.Log("本地 UDP socket = " + local_endpoint.ToString());
    sink.AddRow({"本地 UDP socket", local_endpoint.ToString(), "bind 127.0.0.1:0 后由内核分配"});

    StunClient client(&local, server->primary_endpoint());
    const auto started = Clock::now();
    const auto mapped = client.Binding(1000ms, &error);
    const double rtt_ms = MillisSince(started);
    if (!mapped.has_value()) {
        sink.Log("Binding 失败: " + error);
        sink.AddRow({"Binding 结果", "失败", error});
    } else {
        sink.Log("Binding 成功：mapped=" + mapped->ToString() + "，RTT=" + Fmt(rtt_ms) + " ms");
        sink.AddRow({"XOR-MAPPED-ADDRESS", mapped->ToString(),
                     "STUN 服务器观察到的源地址（本机无 NAT）"});
        sink.AddRow({"映射 == 本地？", *mapped == local_endpoint ? "是" : "否",
                     "无 NAT 时二者应完全相同"});
        sink.Metric("本地映射 RTT", Fmt(rtt_ms) + " ms");
    }
    sink.Metric("本机映射", mapped.has_value() ? mapped->ToString() : "失败");

    // ---- 2. 通用 Exchange：展示事务 ID 与属性解析 -------------------------
    StunMessage request = StunMessage::MakeBindingRequest();
    const std::array<std::uint8_t, go2cpp::p2p::kStunTransactionIdSize> transaction =
        request.transaction_id;
    error.clear();
    const auto exchange = client.Exchange(request, 1000ms, &error);
    if (!exchange.has_value()) {
        sink.Log("Exchange 失败: " + error);
        sink.AddRow({"Exchange", "失败", error});
    } else {
        const auto parsed = exchange->message.GetMappedAddress();
        sink.Log("Exchange 收到响应：事务 ID=" + TransactionShort(transaction.data()) +
                 "，属性数=" + std::to_string(exchange->message.attributes.size()) +
                 "，来源=" + exchange->source.ToString() +
                 "，RTT=" + std::to_string(exchange->rtt.count()) + " ms");
        sink.AddRow({"Binding 事务 ID", TransactionShort(transaction.data()) + "…",
                     "12 字节事务 ID 的前 4 字节"});
        sink.AddRow({"响应属性数量",
                     std::to_string(exchange->message.attributes.size()),
                     "含 XOR-MAPPED / MAPPED / SOFTWARE 等"});
        sink.AddRow({"XOR 解码结果", parsed.has_value() ? parsed->ToString() : "解析失败",
                     "从线格式按 RFC 5389 §15.2 异或还原"});
    }

    // ---- 3. 模拟 NAT：让「公网映射」与内网 socket 不同 --------------------
    NatSimulator nat(NatBehavior::kFullCone);
    error.clear();
    if (!nat.Start(&error)) {
        sink.Log("NAT 模拟器启动失败: " + error);
        sink.AddRow({"模拟 NAT", "启动失败", error});
    } else {
        auto natted = nat.CreateClientTransport(&error);
        if (!natted) {
            sink.Log("NAT 客户端启动失败: " + error);
        } else {
            StunClient nat_client(natted.get(), server->primary_endpoint());
            error.clear();
            const auto nat_mapped = nat_client.Binding(1200ms, &error);
            if (!nat_mapped.has_value()) {
                sink.Log("NAT 后 Binding 失败: " + error);
                sink.AddRow({"NAT 后 Binding", "失败", error});
            } else {
                sink.Log("NAT 后映射：内网=" + natted->LocalEndpoint().ToString() +
                         " → 公网=" + nat_mapped->ToString());
                sink.AddRow({"NAT 内网 socket", natted->LocalEndpoint().ToString(),
                             "位于模拟 NAT 后面的客户端"});
                sink.AddRow({"NAT 公网映射", nat_mapped->ToString(),
                             "FullCone：外部端口由 NAT 分配，与内网端口不同"});
                sink.AddRow({"映射是否改写",
                             natted->LocalEndpoint().port() == nat_mapped->port() ? "否" : "是",
                             "端口被 NAT 重写即说明映射真实生效"});
                sink.Metric("模拟公网映射", nat_mapped->ToString());
            }
            sink.Metric("NAT 转发包", std::to_string(nat.forwarded_packets()));
        }
        nat.Stop();
    }

    // ---- 4. alternate 地址：为 NAT 分类能力做自检 -------------------------
    if (has_alternate) {
        StunClient alternate(&local, server->alternate_endpoint());
        error.clear();
        const auto alternate_mapped = alternate.Binding(800ms, &error);
        sink.AddRow({"alternate 映射",
                     alternate_mapped.has_value() ? alternate_mapped->ToString() : "失败",
                     has_alternate ? "同一客户端经另一个 IP 观察到的映射（用于 NAT 分类）"
                                   : "未配置 alternate"});
        if (alternate_mapped.has_value()) {
            sink.Log("alternate 服务器看到的映射 = " + alternate_mapped->ToString());
        }
    }

    sink.Metric("STUN 请求数", std::to_string(server->requests_served()));
    sink.Metric("STUN 响应数", std::to_string(server->responses_sent()));
    sink.AddRow({"服务器累计请求", std::to_string(server->requests_served()),
                 "StunServer::requests_served()"});
    sink.AddRow({"服务器累计响应", std::to_string(server->responses_sent()),
                 "StunServer::responses_sent()"});

    std::string summary = "STUN Binding 成功";
    if (mapped.has_value()) {
        summary += "：本地映射 " + mapped->ToString();
    }
    summary += "；服务器处理 " + std::to_string(server->requests_served()) + " 请求";
    sink.Done(summary);
    server->Stop();
}

}  // namespace demo04
