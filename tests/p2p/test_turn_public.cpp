/**
 * @file test_turn_public.cpp
 * @brief 公网 coturn 互操作用例（默认 SKIP，需显式设置环境变量才跑）。
 * @details 覆盖 RFC 5766 控制面 + 数据面端到端：
 *          1. 两个独立客户端各自 Allocate（401 long-term credential 学习）；
 *          2. 双向 CreatePermission（permission 按 IP 粒度）；
 *          3. Send indication 往返（A→B relay，B→A relay），校验载荷；
 *          4. ChannelBind + ChannelData 往返（4 B 头数据面）；
 *          5. Refresh 续租与 Release 回收。
 *
 *          环境变量（全部可选，前两个必须同时设置才会执行）：
 *          - `GO2CPP_TURN_HOST`：coturn 地址（默认无，未设置则 SKIP）；
 *          - `GO2CPP_TURN_PORT`：coturn UDP 端口；
 *          - `GO2CPP_TURN_USER` / `GO2CPP_TURN_PASS`：用户名/密码；
 *          - `GO2CPP_TURN_REALM`：realm（coturn 的 realm 必须匹配）。
 *
 *          默认跳过返回 77（CMake 注册了 `SKIP_RETURN_CODE 77`），不访问网络。
 *          服务器仅做只读验证，不在测试内修改任何服务器配置。
 *
 *          运行示例：
 *          `GO2CPP_TURN_HOST=8.148.80.173 GO2CPP_TURN_PORT=30000 \
 *           GO2CPP_TURN_USER=go2cpp GO2CPP_TURN_PASS=testpass2026 \
 *           GO2CPP_TURN_REALM=go2cpp.test .build-p2p4/p2p_test_turn_public`
 *
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/stun_message.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "go2cpp/p2p/turn_rfc.hpp"
#include "test_support.hpp"

namespace {

using namespace std::chrono_literals;

using go2cpp::p2p::Endpoint;
using go2cpp::p2p::TurnClient;
using go2cpp::p2p::TurnClientConfig;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;
using Clock = std::chrono::steady_clock;

constexpr std::uint16_t kDefaultPort = 30000;
constexpr std::uint16_t kChannel = 0x4000;

std::string EnvOr(const char* name, const char* fallback) {
    const char* value = std::getenv(name);
    return (value != nullptr && *value != '\0') ? std::string(value) : std::string(fallback);
}

bool EnvPresent(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && *value != '\0';
}

Endpoint ResolveEndpoint(const std::string& host, std::uint16_t port) {
    if (host.find(':') != std::string::npos) {
        return Endpoint::FromIPv6(host, port);
    }
    Endpoint ipv4 = Endpoint::FromIPv4(host, port);
    if (ipv4.valid()) {
        return ipv4;
    }
    // 域名回退：Endpoint::Parse 只接受字面量，这里保留给 IPv4 文本。
    const auto parsed = Endpoint::Parse(host + ":" + std::to_string(port));
    return parsed.value_or(Endpoint());
}

TurnClientConfig MakeClientConfig(const Endpoint& server, const std::string& user,
                                  const std::string& password, const std::string& realm) {
    TurnClientConfig config;
    config.server = server;
    config.username = user;
    config.password = password;
    config.realm = realm;
    config.requested_lifetime_seconds = 300;
    config.request_timeout = 3s;
    config.allocate_attempts = 5;
    return config;
}

std::unique_ptr<UdpTransport> StartTransport(std::string* error) {
    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Wildcard(0);
    auto transport = std::make_unique<UdpTransport>(config);
    if (!transport->Start(error)) {
        return nullptr;
    }
    return transport;
}

/// 单向发送一次并等待对端回包；返回是否收到同长度同内容载荷。
bool RoundTrip(TurnClient* from, const Endpoint& to, TurnClient* back,
               const std::vector<std::uint8_t>& payload, std::vector<std::uint8_t>* buffer,
               double* rtt_ms) {
    const Clock::time_point begin = Clock::now();
    if (!from->SendTo(to, payload.data(), payload.size())) {
        return false;
    }
    Endpoint source;
    const int received = back->RecvFrom(&source, buffer->data(), buffer->size(), 3s);
    if (rtt_ms != nullptr) {
        *rtt_ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    }
    return received == static_cast<int>(payload.size()) &&
           std::memcmp(buffer->data(), payload.data(), payload.size()) == 0;
}

}  // namespace

int main() {
    if (!EnvPresent("GO2CPP_TURN_HOST") || !EnvPresent("GO2CPP_TURN_PORT")) {
        p2p_test::Skip(
            "GO2CPP_TURN_HOST/GO2CPP_TURN_PORT 未设置：跳过公网 coturn 用例（默认不访问网络）");
        return 77;
    }
    const std::string host = EnvOr("GO2CPP_TURN_HOST", "");
    const int port_number = std::atoi(EnvOr("GO2CPP_TURN_PORT", "30000").c_str());
    if (port_number <= 0 || port_number > 65535) {
        std::fprintf(stderr, "[FAIL] GO2CPP_TURN_PORT 非法: %d\n", port_number);
        return 1;
    }
    const Endpoint server = ResolveEndpoint(host, static_cast<std::uint16_t>(port_number));
    P2P_CHECK_MSG(server.valid(), ("无法解析 TURN 服务器地址: " + host).c_str());
    if (!server.valid()) {
        return p2p_test::Summary("turn_public");
    }
    const std::string user = EnvOr("GO2CPP_TURN_USER", "go2cpp");
    const std::string password = EnvOr("GO2CPP_TURN_PASS", "testpass2026");
    const std::string realm = EnvOr("GO2CPP_TURN_REALM", "go2cpp.test");
    std::printf("[INFO] coturn=%s user=%s realm=%s\n", server.ToString().c_str(), user.c_str(),
                realm.c_str());

    std::string error;
    auto transport_a = StartTransport(&error);
    P2P_CHECK_MSG(transport_a != nullptr, error.c_str());
    auto transport_b = StartTransport(&error);
    P2P_CHECK_MSG(transport_b != nullptr, error.c_str());
    if (transport_a == nullptr || transport_b == nullptr) {
        return p2p_test::Summary("turn_public");
    }
    TurnClient client_a(transport_a.get(), MakeClientConfig(server, user, password, realm));
    TurnClient client_b(transport_b.get(), MakeClientConfig(server, user, password, realm));

    // 1. 两个 allocation 都要成功；relay 端点必须是可用的公网地址。
    P2P_CHECK_MSG(client_a.Allocate(&error), ("A Allocate 失败: " + error).c_str());
    P2P_CHECK_MSG(client_b.Allocate(&error), ("B Allocate 失败: " + error).c_str());
    const Endpoint relay_a = client_a.relayed_endpoint();
    const Endpoint relay_b = client_b.relayed_endpoint();
    P2P_CHECK(relay_a.valid() && relay_a.port() != 0);
    P2P_CHECK(relay_b.valid() && relay_b.port() != 0);
    P2P_CHECK(relay_a != relay_b);
    P2P_CHECK(client_a.lifetime_seconds() > 0);
    std::printf("[INFO] relay_a=%s relay_b=%s lifetime=%us\n", relay_a.ToString().c_str(),
                relay_b.ToString().c_str(), client_a.lifetime_seconds());

    // 2. 双向 permission（IP 粒度，允许同 IP 不同端口）。
    P2P_CHECK_MSG(client_a.CreatePermission(relay_b, &error),
                  ("A CreatePermission(B) 失败: " + error).c_str());
    P2P_CHECK_MSG(client_b.CreatePermission(relay_a, &error),
                  ("B CreatePermission(A) 失败: " + error).c_str());

    // 3. Send indication 往返 20 次，记录 RTT 中位数。
    std::vector<std::uint8_t> payload(256);
    for (std::size_t index = 0; index < payload.size(); ++index) {
        payload[index] = static_cast<std::uint8_t>((index * 37U + 11U) & 0xFFU);
    }
    std::vector<std::uint8_t> buffer(2048);
    std::vector<double> rtts;
    int ok = 0;
    for (int index = 0; index < 20; ++index) {
        payload[0] = static_cast<std::uint8_t>(index);
        double rtt = 0.0;
        if (RoundTrip(&client_a, relay_b, &client_b, payload, &buffer, &rtt) &&
            RoundTrip(&client_b, relay_a, &client_a, payload, &buffer, &rtt)) {
            ++ok;
            rtts.push_back(rtt);
        }
    }
    P2P_CHECK_MSG(ok == 20, ("公网 Send indication 往返=" + std::to_string(ok)).c_str());
    if (!rtts.empty()) {
        std::printf("[INFO] send-indication RTT 中位=%.2fms 最小=%.2fms 最大=%.2fms\n",
                    p2p_test::Percentile(rtts, 0.5), p2p_test::Percentile(rtts, 0.0),
                    p2p_test::Percentile(rtts, 1.0));
    }

    // 4. ChannelBind + ChannelData 往返（coturn 必须回 ChannelBind 成功）。
    P2P_CHECK_MSG(client_a.BindChannel(kChannel, relay_b, &error),
                  ("A ChannelBind 失败: " + error).c_str());
    P2P_CHECK(client_a.ChannelForPeer(relay_b).has_value());
    int channel_ok = 0;
    for (int index = 0; index < 20; ++index) {
        payload[0] = static_cast<std::uint8_t>(0x80 + index);
        if (RoundTrip(&client_a, relay_b, &client_b, payload, &buffer, nullptr)) {
            ++channel_ok;
        }
    }
    P2P_CHECK_MSG(channel_ok == 20,
                  ("公网 ChannelData 往返=" + std::to_string(channel_ok)).c_str());

    // 5. Refresh 续租，然后双方释放（析构也会尽力 Refresh(0)）。
    P2P_CHECK_MSG(client_a.Refresh(300, &error), ("Refresh 失败: " + error).c_str());
    client_a.Release();
    client_b.Release();
    P2P_CHECK(!client_a.allocated());
    P2P_CHECK(!client_b.allocated());
    std::printf("[INFO] packets a_sent=%llu a_recv=%llu b_sent=%llu b_recv=%llu\n",
                static_cast<unsigned long long>(client_a.packets_sent()),
                static_cast<unsigned long long>(client_a.packets_received()),
                static_cast<unsigned long long>(client_b.packets_sent()),
                static_cast<unsigned long long>(client_b.packets_received()));
    return p2p_test::Summary("turn_public");
}
