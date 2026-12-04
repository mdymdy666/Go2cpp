/**
 * @file turn_card.cpp
 * @brief 卡片 4：TURN 中继兜底（Allocate → Send → Data）。
 *
 * @details 当双方处于 Symmetric NAT 或严格防火墙下，UDP 打洞拿到的
 *          「对端映射」只对 STUN 服务器有效，直连必然失败（见 NAT 卡）。
 *          此时双方各自向同一个中继服务器申请 relay 端点，数据经服务器
 *          转发的三段式路径通信：
 *
 *          ```text
 *          A 控制面 ──Allocate──► RelayServer ◄──Allocate── B 控制面
 *          A ──Send(dst=B.relay)──► RelayServer ──Data(src=A.relay)──► B
 *          A ◄──Data(src=B.relay)── RelayServer ◄──Send(dst=A.relay)── B
 *          ```
 *
 *          本卡用真实 `RelayServer` + 两个 `RelayClient` 跑完整链路，并
 *          校验载荷内容与 RTT；不自己实现中继线格式。
 *
 * @copyright MIT License
 */

#include "cards.hpp"

#include <chrono>
#include <cstring>
#include <string>

#include "go2cpp/p2p/turn.hpp"
#include "go2cpp/p2p/transport.hpp"

namespace demo04 {
namespace {

using go2cpp::p2p::Endpoint;
using go2cpp::p2p::RelayClient;
using go2cpp::p2p::RelayClientConfig;
using go2cpp::p2p::RelayServer;
using go2cpp::p2p::RelayServerConfig;
using go2cpp::p2p::RelayServerStats;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;
using namespace std::chrono_literals;

UdpTransportConfig LoopbackUdp() {
    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    return config;
}

}  // namespace

void RunTurnCard(CardSink& sink) {
    sink.Metric("协议", "简化 TURN（Allocate/Send/Data）");
    sink.SetColumns({"阶段", "端点 / 值", "结果", "说明"});

    RelayServerConfig server_config;
    server_config.bind_endpoint = Endpoint::Loopback(0);
    server_config.advertised_address = Endpoint::Loopback(0);
    server_config.allocation_lifetime = 60000ms;
    server_config.max_allocations = 16;
    RelayServer server(server_config);
    std::string error;
    if (!server.Start(&error)) {
        sink.Fail("RelayServer 启动失败: " + error);
        return;
    }
    const Endpoint relay_server = server.listen_endpoint();
    sink.Log("TURN 中继服务器已启动: " + relay_server.ToString());
    sink.AddRow({"RelayServer", relay_server.ToString(), "成功", "控制面监听地址"});

    UdpTransport transport_a(LoopbackUdp());
    UdpTransport transport_b(LoopbackUdp());
    if (!transport_a.Start(&error) || !transport_b.Start(&error)) {
        sink.Fail("中继客户端 transport 启动失败: " + error);
        server.Stop();
        return;
    }
    sink.Log("客户端 UDP：A=" + transport_a.LocalEndpoint().ToString() + " B=" +
             transport_b.LocalEndpoint().ToString());

    RelayClientConfig client_config;
    client_config.server = relay_server;
    client_config.request_timeout = 1000ms;
    client_config.allocate_attempts = 3;
    client_config.requested_lifetime_ms = 60000;
    RelayClient client_a(&transport_a, client_config);
    RelayClient client_b(&transport_b, client_config);

    error.clear();
    const bool allocated_a = client_a.Allocate(&error);
    const std::string allocate_error_a = error;
    error.clear();
    const bool allocated_b = client_b.Allocate(&error);
    const std::string allocate_error_b = error;
    if (!allocated_a || !allocated_b) {
        sink.AddRow({"Allocate A", allocated_a ? "成功" : "失败", allocate_error_a,
                     "RelayClient::Allocate"});
        sink.AddRow({"Allocate B", allocated_b ? "成功" : "失败", allocate_error_b,
                     "RelayClient::Allocate"});
        sink.Fail("中继分配失败 A=" + std::string(allocated_a ? "ok" : allocate_error_a) +
                  " B=" + std::string(allocated_b ? "ok" : allocate_error_b));
        server.Stop();
        return;
    }
    const Endpoint relay_a = client_a.relayed_endpoint();
    const Endpoint relay_b = client_b.relayed_endpoint();
    sink.Log("Allocation 完成：A.relay=" + relay_a.ToString() + " B.relay=" +
             relay_b.ToString());
    sink.AddRow({"A allocation", relay_a.ToString(), "成功",
                 "租约 " + std::to_string(client_a.lifetime_ms()) + " ms"});
    sink.AddRow({"B allocation", relay_b.ToString(), "成功",
                 "租约 " + std::to_string(client_b.lifetime_ms()) + " ms"});
    sink.Metric("A 中继端点", relay_a.ToString());
    sink.Metric("B 中继端点", relay_b.ToString());

    // ---- A → B：Send 到 B 的 relay，B 从 Data 收到 ------------------------
    const std::string ping = "demo04-turn-ping-" + std::to_string(UnixMillis());
    const auto ping_started = Clock::now();
    const bool ping_sent = client_a.SendTo(relay_b, ping.data(), ping.size());
    char buffer[512];
    Endpoint peer;
    const int ping_received =
        client_b.RecvFrom(&peer, buffer, sizeof(buffer), 1500ms);
    const double ping_rtt = MillisSince(ping_started);
    const bool ping_ok = ping_sent && ping_received == static_cast<int>(ping.size()) &&
                         std::memcmp(buffer, ping.data(), ping.size()) == 0;
    sink.Log("A → B 经中继：sent=" + std::string(ping_sent ? "true" : "false") +
             " recv=" + std::to_string(ping_received) + " 来源=" + peer.ToString() +
             " rtt=" + Fmt(ping_rtt, 2) + " ms");
    sink.AddRow({"A → B（Send/Data）",
                 relay_a.ToString() + " → " + relay_b.ToString(),
                 ping_ok ? "成功" : "失败",
                 "收到 " + std::to_string(ping_received) + " B，RTT " + Fmt(ping_rtt, 2) +
                     " ms"});

    // ---- B → A：反向确认中继双向可用 --------------------------------------
    const std::string pong = "demo04-turn-pong-" + std::to_string(UnixMillis());
    const auto pong_started = Clock::now();
    const bool pong_sent = client_b.SendTo(relay_a, pong.data(), pong.size());
    const int pong_received =
        client_a.RecvFrom(&peer, buffer, sizeof(buffer), 1500ms);
    const double pong_rtt = MillisSince(pong_started);
    const bool pong_ok = pong_sent && pong_received == static_cast<int>(pong.size()) &&
                         std::memcmp(buffer, pong.data(), pong.size()) == 0;
    sink.Log("B → A 经中继：sent=" + std::string(pong_sent ? "true" : "false") +
             " recv=" + std::to_string(pong_received) + " 来源=" + peer.ToString() +
             " rtt=" + Fmt(pong_rtt, 2) + " ms");
    sink.AddRow({"B → A（Send/Data）",
                 relay_b.ToString() + " → " + relay_a.ToString(),
                 pong_ok ? "成功" : "失败",
                 "收到 " + std::to_string(pong_received) + " B，RTT " + Fmt(pong_rtt, 2) +
                     " ms"});

    const RelayServerStats stats = server.stats();
    sink.AddRow({"服务器统计",
                 "alloc=" + std::to_string(stats.allocations_created) + " c2p=" +
                     std::to_string(stats.packets_client_to_peer) + " p2c=" +
                     std::to_string(stats.packets_peer_to_client),
                 "采集成功", "RelayServer::stats()"});
    sink.Log("RelayServer stats：alloc=" + std::to_string(stats.allocations_created) +
             " c2p=" + std::to_string(stats.packets_client_to_peer) + " p2c=" +
             std::to_string(stats.packets_peer_to_client) + " dropped=" +
             std::to_string(stats.dropped_packets));

    sink.Metric("A→B RTT", Fmt(ping_rtt) + " ms");
    sink.Metric("B→A RTT", Fmt(pong_rtt) + " ms");
    sink.Metric("中继转发", std::to_string(stats.packets_client_to_peer + stats.packets_peer_to_client) +
                             " 包");
    sink.Metric("当前 allocation", std::to_string(server.allocation_count()));

    client_a.Release();
    client_b.Release();
    server.Stop();

    if (!ping_ok || !pong_ok) {
        sink.Fail("中继数据面校验失败 (A→B=" + std::string(ping_ok ? "ok" : "bad") +
                  ", B→A=" + std::string(pong_ok ? "ok" : "bad") + ")");
        return;
    }
    sink.Done("TURN 兜底链路成功：A/B 各获 relay 端点，双向收发 " +
              std::to_string(ping.size() + pong.size()) + " 字节，A→B RTT " +
              Fmt(ping_rtt, 2) + " ms");
}

}  // namespace demo04
