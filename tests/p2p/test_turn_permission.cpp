/**
 * @file test_turn_permission.cpp
 * @brief 标准 TURN（RFC 5766 / RFC 8656）权限、ChannelBind 与 nonce 协商测试。
 * @details 覆盖 G11 第二轮的五条必需用例：
 *          1. 权限过滤：未授权 peer 上行/下行都被静默丢弃；CreatePermission
 *             后转发成功；permission 按 **IP 粒度**生效；1 s 过期后重新丢弃；
 *          2. ChannelBind + ChannelData：绑定后数据面走 4 B 头的裸帧（无 STUN
 *             头），未绑定 peer 仍走 Send indication；channel 冲突回 400；
 *             0x3FFF/0x8000 被客户端拒绝；
 *          3. nonce 过期：服务端回 438 + 新 NONCE，客户端学习后重试成功；
 *          4. 未知 username → 401（多用户凭据表；不泄露用户是否存在）；
 *          5. 两个用户（alice/bob）各自 allocation/permission 互不干扰。
 *
 *          运行：`.build-bento-wsl/p2p_test_turn_permission`
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "go2cpp/p2p/random.hpp"
#include "go2cpp/p2p/stun_message.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "go2cpp/p2p/turn_rfc.hpp"
#include "test_support.hpp"

namespace {

using namespace std::chrono_literals;

using go2cpp::p2p::Endpoint;
using go2cpp::p2p::StunClass;
using go2cpp::p2p::StunMessage;
using go2cpp::p2p::TurnClient;
using go2cpp::p2p::TurnClientConfig;
using go2cpp::p2p::TurnServer;
using go2cpp::p2p::TurnServerConfig;
using go2cpp::p2p::TurnServerStats;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;
using Clock = std::chrono::steady_clock;

constexpr const char* kRealm = "go2cpp.test";
constexpr const char* kAlice = "alice";
constexpr const char* kAlicePass = "alice-pass";
constexpr const char* kBob = "bob";
constexpr const char* kBobPass = "bob-pass";

std::string KeyText(std::string_view user, std::string_view password) {
    const auto key = go2cpp::p2p::ComputeTurnLongTermKey(user, kRealm, password);
    return std::string(reinterpret_cast<const char*>(key.data()), key.size());
}

UdpTransportConfig LocalTransportConfig() {
    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    return config;
}

/// 测试服务端：两个用户；permission/nonce 默认用标准 300 s，需要短生命周期的
/// 用例在各自函数里单独调小（避免所有用例都被拖慢）。
TurnServerConfig MakeServerConfig() {
    TurnServerConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    config.realm = kRealm;
    config.credentials = {{kAlice, kAlicePass}, {kBob, kBobPass}};
    config.software = "go2cpp-turn-permission-test";
    config.default_lifetime_seconds = 600;
    config.max_lifetime_seconds = 3600;
    return config;
}

TurnClientConfig MakeClientConfig(const Endpoint& server, std::string_view user,
                                  std::string_view password) {
    TurnClientConfig config;
    config.server = server;
    config.username = std::string(user);
    config.password = std::string(password);
    config.realm = kRealm;
    config.requested_lifetime_seconds = 600;
    config.request_timeout = 1s;
    config.allocate_attempts = 4;
    return config;
}

struct Reply {
    StunMessage message;
    std::vector<std::uint8_t> wire;
};

std::optional<Reply> Exchange(UdpTransport& transport, const Endpoint& server,
                              const std::vector<std::uint8_t>& wire,
                              std::chrono::milliseconds timeout = 2s) {
    if (!transport.SendTo(server, wire.data(), wire.size())) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> buffer(65536);
    const Clock::time_point deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now());
        if (remaining.count() <= 0) {
            break;
        }
        Endpoint source;
        const int received = transport.RecvFrom(&source, buffer.data(), buffer.size(), remaining);
        if (received <= 0) {
            continue;
        }
        if (source != server) {
            continue;
        }
        auto parsed =
            go2cpp::p2p::ParseStunMessage(buffer.data(), static_cast<std::size_t>(received));
        if (!parsed.has_value()) {
            continue;
        }
        Reply reply;
        reply.message = std::move(*parsed);
        reply.wire.assign(buffer.begin(), buffer.begin() + received);
        return reply;
    }
    return std::nullopt;
}

std::string AttributeTextOf(const StunMessage& message, std::uint16_t type) {
    const auto* attribute = message.Find(type);
    if (attribute == nullptr) {
        return {};
    }
    return std::string(reinterpret_cast<const char*>(attribute->value.data()),
                       attribute->value.size());
}

std::uint16_t ErrorCodeOf(const StunMessage& message) {
    std::uint16_t code = 0;
    std::string reason;
    (void)message.GetErrorCode(&code, &reason);
    return code;
}

/// 轮询等待；固定 sleep 会引入偶发失败（服务端每轮 poll 100 ms）。
bool WaitFor(const std::function<bool()>& predicate, std::chrono::milliseconds timeout = 2s) {
    const Clock::time_point deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(5ms);
    }
    return predicate();
}

/// 回声 peer：收到什么就从来源地址发回什么，并记录最后一次收到的长度。
class EchoPeer {
public:
    explicit EchoPeer(const char* name) : m_name(name), m_transport(LocalTransportConfig()) {}

    ~EchoPeer() { Stop(); }

    bool Start(std::string* error) {
        if (!m_transport.Start(error)) {
            return false;
        }
        m_thread = std::thread([this]() {
            std::vector<std::uint8_t> buffer(65536);
            while (!m_stop.load()) {
                Endpoint source;
                const int received =
                    m_transport.RecvFrom(&source, buffer.data(), buffer.size(), 50ms);
                if (received <= 0) {
                    continue;
                }
                m_last_length.store(received);
                m_packets.fetch_add(1);
                (void)m_transport.SendTo(source, buffer.data(),
                                          static_cast<std::size_t>(received));
            }
        });
        return true;
    }

    void Stop() {
        m_stop.store(true);
        if (m_thread.joinable()) {
            m_thread.join();
        }
        m_transport.Stop();
    }

    Endpoint endpoint() const { return m_transport.LocalEndpoint(); }
    int last_length() const { return m_last_length.load(); }
    int packets() const { return m_packets.load(); }
    const char* name() const { return m_name; }

private:
    const char* m_name;
    UdpTransport m_transport;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    std::atomic<int> m_last_length{0};
    std::atomic<int> m_packets{0};
};

/// 让服务端处理已排队的 UDP 包（poll 超时 100 ms，留两轮余量）。
void SettleServer() { std::this_thread::sleep_for(250ms); }

/**
 * @brief 用例 1：permission 过滤 + 300 s 默认值 + 1 s 过期 + IP 粒度。
 *
 * ## 步骤
 * step1. 未 CreatePermission：上行 Send 与下行 peer 主动发包都被丢弃；
 * step2. CreatePermission(echo) 后上行/下行都成功；
 * step3. 下行用**同 IP 不同端口**的 raw peer，证明权限是 IP 粒度；
 * step4. permission_lifetime=1 s，等待过期后再次发送被丢弃，重新授权后恢复。
 */
void TestPermissionFilter() {
    std::printf("[INFO] === 1. permission 过滤（未授权丢弃 / 授权转发 / 过期） ===\n");
    // 默认值必须是 RFC 5766 的 300 / 600 / 300。
    P2P_CHECK(TurnServerConfig{}.permission_lifetime_seconds == 300);
    P2P_CHECK(TurnServerConfig{}.channel_lifetime_seconds == 600);
    P2P_CHECK(TurnServerConfig{}.nonce_lifetime_seconds == 300);

    TurnServerConfig server_config = MakeServerConfig();
    server_config.permission_lifetime_seconds = 1;  // 加速过期验证
    TurnServer server(server_config);
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport transport(LocalTransportConfig());
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    TurnClient client(&transport, MakeClientConfig(server.listen_endpoint(), kAlice, kAlicePass));
    P2P_CHECK_MSG(client.Allocate(&error), error.c_str());
    P2P_CHECK(client.allocated());
    const Endpoint relayed = client.relayed_endpoint();

    EchoPeer echo("echo");
    P2P_CHECK_MSG(echo.Start(&error), error.c_str());
    UdpTransport raw_peer(LocalTransportConfig());
    P2P_CHECK_MSG(raw_peer.Start(&error), error.c_str());

    // step1a: 上行未授权：客户端发得出去，服务端丢弃。
    const std::uint8_t unauth_payload[7] = {1, 2, 3, 4, 5, 6, 7};
    P2P_CHECK(client.SendTo(echo.endpoint(), unauth_payload, sizeof(unauth_payload)));
    SettleServer();
    TurnServerStats stats = server.stats();
    P2P_CHECK_MSG(stats.packets_client_to_peer == 0,
                  "未授权上行包被转发了（permission 过滤失效）");
    P2P_CHECK_MSG(stats.permission_denied_packets >= 1,
                  "未授权上行没有计入 permission_denied_packets");
    P2P_CHECK_MSG(echo.packets() == 0, "未授权 peer 收到了上行包");

    // step1b: 下行未授权：peer 主动打 relay 地址，同样被丢弃。
    const std::uint8_t probe[4] = {0xDE, 0xAD, 0xBE, 0xEF};
    P2P_CHECK(raw_peer.SendTo(relayed, probe, sizeof(probe)));
    SettleServer();
    std::uint8_t buffer[256] = {};
    P2P_CHECK_MSG(client.RecvFrom(nullptr, buffer, sizeof(buffer), 150ms) == 0,
                  "未授权 peer 的下行包被转发了");
    stats = server.stats();
    P2P_CHECK_MSG(stats.packets_peer_to_client == 0, "未授权下行包被统计为已转发");
    P2P_CHECK_MSG(stats.permission_denied_packets >= 2,
                  "未授权下行没有计入 permission_denied_packets");

    // step2: 授权 echo 后，上行/下行都成功。
    P2P_CHECK_MSG(client.CreatePermission(echo.endpoint(), &error), error.c_str());
    stats = server.stats();
    P2P_CHECK(stats.permission_requests == 1);
    P2P_CHECK(stats.permissions_created == 1);
    std::vector<std::uint8_t> payload(64);
    for (std::size_t index = 0; index < payload.size(); ++index) {
        payload[index] = static_cast<std::uint8_t>((index * 17U + 3U) & 0xFFU);
    }
    P2P_CHECK(client.SendTo(echo.endpoint(), payload.data(), payload.size()));
    Endpoint source;
    const int echoed = client.RecvFrom(&source, buffer, sizeof(buffer), 2s);
    P2P_CHECK_MSG(echoed == static_cast<int>(payload.size()),
                  ("授权后 echo 回包长度不符: " + std::to_string(echoed)).c_str());
    if (echoed == static_cast<int>(payload.size())) {
        P2P_CHECK(std::memcmp(buffer, payload.data(), payload.size()) == 0);
        P2P_CHECK(source == echo.endpoint());
    }
    P2P_CHECK(server.stats().packets_client_to_peer == 1);

    // step3: 同 IP 不同端口（raw_peer）自动在权限内（IP 粒度）。
    P2P_CHECK(raw_peer.SendTo(relayed, probe, sizeof(probe)));
    const int peered = client.RecvFrom(&source, buffer, sizeof(buffer), 2s);
    P2P_CHECK_MSG(peered == 4, "IP 粒度 permission 没有覆盖同 IP 的其它端口");
    if (peered == 4) {
        P2P_CHECK(source == raw_peer.LocalEndpoint());
        P2P_CHECK(std::memcmp(buffer, probe, sizeof(probe)) == 0);
    }

    // step4: permission 过期后必须重新授权（300 s 默认，这里 1 s）。
    std::this_thread::sleep_for(1200ms);
    const std::uint64_t before = server.stats().packets_client_to_peer;
    P2P_CHECK(client.SendTo(echo.endpoint(), unauth_payload, sizeof(unauth_payload)));
    SettleServer();
    P2P_CHECK_MSG(server.stats().packets_client_to_peer == before,
                  "permission 过期后包仍被转发（静默黑洞风险）");
    P2P_CHECK_MSG(server.stats().permission_denied_packets >= 3,
                  "过期 permission 丢弃没有计数");
    P2P_CHECK_MSG(client.CreatePermission(echo.endpoint(), &error), error.c_str());
    P2P_CHECK(server.stats().permissions_created == 2);
    P2P_CHECK(client.SendTo(echo.endpoint(), payload.data(), payload.size()));
    P2P_CHECK(client.RecvFrom(&source, buffer, sizeof(buffer), 2s) ==
              static_cast<int>(payload.size()));

    echo.Stop();
    raw_peer.Stop();
    client.Release();
    P2P_CHECK(WaitFor([&server]() { return server.allocation_count() == 0; }));
    server.Stop();
}

/**
 * @brief 用例 2：ChannelBind ↔ ChannelData 主路径（无 STUN 头）。
 *
 * ## 步骤
 * step1. BindChannel(0x4000, echo) 成功，服务端同时安装 permission；
 * step2. SendTo(echo) 走 ChannelData：echo 收到的长度 == 原始 payload（无 STUN 头），
 *        下行也走 ChannelData；
 * step3. 同一 channel 绑定另一个 peer → 400，原映射保留；
 * step4. 未绑定 peer 仍走 indication 降级路径；
 * step5. channel 边界 0x3FFF/0x8000 在客户端与编码层都被拒绝。
 */
void TestChannelBindAndChannelData() {
    std::printf("[INFO] === 2. ChannelBind + ChannelData（4 B 头直转） ===\n");
    TurnServer server(MakeServerConfig());
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport transport(LocalTransportConfig());
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    TurnClient client(&transport, MakeClientConfig(server.listen_endpoint(), kAlice, kAlicePass));
    P2P_CHECK_MSG(client.Allocate(&error), error.c_str());
    EchoPeer echo("echo");
    P2P_CHECK_MSG(echo.Start(&error), error.c_str());

    // step1: 绑定；服务端应同时安装 permission（客户端不必再 CreatePermission）。
    P2P_CHECK_MSG(client.BindChannel(0x4000, echo.endpoint(), &error), error.c_str());
    P2P_CHECK(client.ChannelForPeer(echo.endpoint()).has_value());
    P2P_CHECK(client.ChannelForPeer(echo.endpoint()).value_or(0) == 0x4000);
    TurnServerStats stats = server.stats();
    P2P_CHECK(stats.channel_bind_requests == 1);
    P2P_CHECK(stats.channels_bound == 1);
    P2P_CHECK_MSG(stats.permissions_created >= 1, "ChannelBind 没有同时安装 permission");

    // step2: ChannelData 上行 + 下行；echo 收到原始长度证明没有 STUN 头。
    std::vector<std::uint8_t> payload(100);
    for (std::size_t index = 0; index < payload.size(); ++index) {
        payload[index] = static_cast<std::uint8_t>((index * 29U + 11U) & 0xFFU);
    }
    P2P_CHECK(client.SendTo(echo.endpoint(), payload.data(), payload.size()));
    std::uint8_t buffer[2048] = {};
    Endpoint source;
    const int received = client.RecvFrom(&source, buffer, sizeof(buffer), 2s);
    P2P_CHECK_MSG(received == static_cast<int>(payload.size()),
                  ("ChannelData 回包长度不符: " + std::to_string(received)).c_str());
    if (received == static_cast<int>(payload.size())) {
        P2P_CHECK(std::memcmp(buffer, payload.data(), payload.size()) == 0);
        P2P_CHECK(source == echo.endpoint());
    }
    P2P_CHECK_MSG(echo.last_length() == static_cast<int>(payload.size()),
                  "echo 收到的字节数不等于 payload（上行被包了 STUN 头）");
    stats = server.stats();
    P2P_CHECK_MSG(stats.channel_data_packets_client_to_peer == 1,
                  "上行没有走 ChannelData 路径");
    P2P_CHECK_MSG(stats.channel_data_packets_peer_to_client == 1,
                  "下行没有走 ChannelData 路径");
    P2P_CHECK(stats.packets_client_to_peer == 1);
    P2P_CHECK(stats.packets_peer_to_client == 1);

    // step3: channel 冲突（同 channel 绑不同 peer）→ 400，原映射不变。
    UdpTransport raw_peer(LocalTransportConfig());
    P2P_CHECK_MSG(raw_peer.Start(&error), error.c_str());
    P2P_CHECK_MSG(!client.BindChannel(0x4000, raw_peer.LocalEndpoint(), &error),
                  "同一 channel 绑定不同 peer 竟然成功（RFC 5766 §11.1 冲突）");
    P2P_CHECK(client.ChannelForPeer(echo.endpoint()).value_or(0) == 0x4000);
    P2P_CHECK(!client.ChannelForPeer(raw_peer.LocalEndpoint()).has_value());
    P2P_CHECK(server.stats().channels_bound == 1);

    // step4: 未绑定 peer 走 Send indication 降级路径（permission 已在同一 IP 上）。
    const std::uint8_t indication_payload[3] = {0xAA, 0xBB, 0xCC};
    P2P_CHECK(client.SendTo(raw_peer.LocalEndpoint(), indication_payload,
                            sizeof(indication_payload)));
    std::uint8_t raw_buffer[64] = {};
    const int raw_received = raw_peer.RecvFrom(&source, raw_buffer, sizeof(raw_buffer), 2s);
    P2P_CHECK_MSG(raw_received == 3, "未绑定 peer 没有收到 Send indication 降级包");
    if (raw_received == 3) {
        P2P_CHECK(std::memcmp(raw_buffer, indication_payload, sizeof(indication_payload)) == 0);
    }
    P2P_CHECK_MSG(server.stats().channel_data_packets_client_to_peer == 1,
                  "未绑定 peer 误走了 ChannelData 路径");
    P2P_CHECK(server.stats().packets_client_to_peer == 2);

    // step5: 边界与编码。
    P2P_CHECK(!client.BindChannel(0x3FFF, echo.endpoint(), &error));
    P2P_CHECK(!client.BindChannel(0x8000, echo.endpoint(), &error));
    P2P_CHECK(go2cpp::p2p::EncodeTurnChannelData(0x3FFF, payload.data(), 1).empty());
    P2P_CHECK(go2cpp::p2p::EncodeTurnChannelData(0x8000, payload.data(), 1).empty());
    P2P_CHECK(go2cpp::p2p::EncodeTurnChannelData(0x4000, nullptr, 1).empty());
    const auto empty_frame = go2cpp::p2p::EncodeTurnChannelData(0x4000, nullptr, 0);
    P2P_CHECK(empty_frame.size() == 4);
    const auto max_frame = go2cpp::p2p::EncodeTurnChannelData(
        0x7FFF, payload.data(), go2cpp::p2p::kStunMaxAttributeValue);
    P2P_CHECK(max_frame.size() == 4 + go2cpp::p2p::kStunMaxAttributeValue);

    // step6: 同一 peer 迁移到新 channel（0x7FFF），旧 0x4000 映射被删除。
    P2P_CHECK_MSG(client.BindChannel(0x7FFF, echo.endpoint(), &error), error.c_str());
    P2P_CHECK(client.ChannelForPeer(echo.endpoint()).value_or(0) == 0x7FFF);
    P2P_CHECK(!client.ChannelForPeer(raw_peer.LocalEndpoint()).has_value());
    P2P_CHECK(server.stats().channels_bound == 2);

    echo.Stop();
    raw_peer.Stop();
    client.Release();
    P2P_CHECK(WaitFor([&server]() { return server.allocation_count() == 0; }));
    server.Stop();
}

/// 向服务端要一个合法 NONCE（发无 M-I 的 Allocate，从 401 响应里读）。
std::string ObtainNonce(UdpTransport& transport, const Endpoint& server,
                        std::string_view user) {
    const auto transaction_id = go2cpp::p2p::MakeTurnTransactionId();
    const auto wire = go2cpp::p2p::EncodeTurnAllocateRequest(
        transaction_id, user, kRealm, {}, 17, 600, {});
    const auto reply = Exchange(transport, server, wire);
    if (!reply.has_value()) {
        return {};
    }
    P2P_CHECK(reply->message.klass == StunClass::kErrorResponse);
    P2P_CHECK(ErrorCodeOf(reply->message) == 401);
    return AttributeTextOf(reply->message, go2cpp::p2p::kStunAttributeNonce);
}

/**
 * @brief 用例 3：nonce 过期 → 438 + 新 NONCE → 重试成功。
 *
 * ## 步骤
 * step1. 原始客户端走 401 挑战拿 N1，带 N1 的 Allocate 成功；
 * step2. 等 nonce 生命周期（1 s）过后，用 N1 发 Refresh → 438 + N2；
 * step3. 带 N2 的 Refresh → Success；
 * step4. `TurnClient` 自动重试：Allocate 后等过期，`Refresh()` 内部遇 438
 *        学习新 nonce 并重发成功。
 */
void TestStaleNonce() {
    std::printf("[INFO] === 3. nonce 过期 -> 438 -> 重试成功 ===\n");
    TurnServerConfig server_config = MakeServerConfig();
    server_config.nonce_lifetime_seconds = 1;
    TurnServer server(server_config);
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport transport(LocalTransportConfig());
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    const std::string key = KeyText(kAlice, kAlicePass);

    // step1: 401 挑战 → 带 N1 成功。
    const std::string nonce1 = ObtainNonce(transport, server.listen_endpoint(), kAlice);
    P2P_CHECK_MSG(!nonce1.empty(), "401 挑战响应缺少 NONCE");
    const auto allocate_wire = go2cpp::p2p::EncodeTurnAllocateRequest(
        go2cpp::p2p::MakeTurnTransactionId(), kAlice, kRealm, nonce1, 17, 600, key);
    const auto allocated = Exchange(transport, server.listen_endpoint(), allocate_wire);
    P2P_CHECK_MSG(allocated.has_value(), "带合法 nonce 的 Allocate 没有响应");
    if (allocated.has_value()) {
        P2P_CHECK(allocated->message.klass == StunClass::kSuccessResponse);
    }

    // step2: 等 nonce 过期，用旧 N1 发 Refresh → 438。
    std::this_thread::sleep_for(1200ms);
    const auto stale_wire = go2cpp::p2p::EncodeTurnRefreshRequest(
        go2cpp::p2p::MakeTurnTransactionId(), kAlice, kRealm, nonce1, 600, key);
    const auto stale = Exchange(transport, server.listen_endpoint(), stale_wire);
    P2P_CHECK_MSG(stale.has_value(), "过期 nonce 的 Refresh 没有响应");
    if (!stale.has_value()) {
        server.Stop();
        return;
    }
    P2P_CHECK_MSG(stale->message.klass == StunClass::kErrorResponse,
                  "过期 nonce 没有被拒绝");
    P2P_CHECK_MSG(ErrorCodeOf(stale->message) == 438,
                  ("过期 nonce 的错误码不是 438: " +
                   std::to_string(ErrorCodeOf(stale->message))).c_str());
    P2P_CHECK_MSG(stale->message.Find(go2cpp::p2p::kStunAttributeXorRelayedAddress) == nullptr,
                  "438 响应不应带 XOR-RELAYED-ADDRESS");
    const std::string nonce2 =
        AttributeTextOf(stale->message, go2cpp::p2p::kStunAttributeNonce);
    P2P_CHECK_MSG(!nonce2.empty() && nonce2 != nonce1, "438 没有签发新 NONCE");
    P2P_CHECK(AttributeTextOf(stale->message, go2cpp::p2p::kStunAttributeRealm) == kRealm);
    P2P_CHECK_MSG(go2cpp::p2p::VerifyMessageIntegrity(stale->wire.data(), stale->wire.size(),
                                                      key),
                  "438 响应缺少可校验的 MESSAGE-INTEGRITY");
    P2P_CHECK(server.stats().stale_nonce_requests == 1);

    // step3: 新 nonce 重试成功。
    const auto retry_wire = go2cpp::p2p::EncodeTurnRefreshRequest(
        go2cpp::p2p::MakeTurnTransactionId(), kAlice, kRealm, nonce2, 600, key);
    const auto retried = Exchange(transport, server.listen_endpoint(), retry_wire);
    P2P_CHECK_MSG(retried.has_value(), "带新 nonce 的 Refresh 没有响应");
    if (retried.has_value()) {
        P2P_CHECK(retried->message.klass == StunClass::kSuccessResponse);
        P2P_CHECK(retried->message.GetU32(go2cpp::p2p::kStunAttributeLifetime).value_or(0) ==
                  600);
    }

    // step4: 客户端自动重试（不能要求调用方感知 438）。
    UdpTransport client_transport(LocalTransportConfig());
    P2P_CHECK_MSG(client_transport.Start(&error), error.c_str());
    TurnClient client(&client_transport,
                      MakeClientConfig(server.listen_endpoint(), kAlice, kAlicePass));
    P2P_CHECK_MSG(client.Allocate(&error), error.c_str());
    P2P_CHECK(client.allocated());
    std::this_thread::sleep_for(1200ms);
    P2P_CHECK_MSG(client.Refresh(600, &error), error.c_str());
    P2P_CHECK(client.lifetime_seconds() == 600);
    P2P_CHECK_MSG(server.stats().stale_nonce_requests >= 2,
                  "客户端没有触发 438 重试（可能直接用了过期 nonce 且未被拒绝）");
    client.Release();

    server.Stop();
}

/**
 * @brief 用例 4：多用户凭据表——未知 username / 错误密码 / 无 M-I 全部 401。
 *
 * ## 步骤
 * step1. mallory（不在表里）带合法格式 M-I + 合法 nonce → 401；
 * step2. alice + 错误密码 → 401（HMAC 失败，不泄露用户名存在）；
 * step3. 无 M-I → 401；
 * step4. alice/bob 正确凭据各自 Allocate 成功，relay 端口不同。
 */
void TestUnknownUsername() {
    std::printf("[INFO] === 4. 未知 username -> 401（多用户凭据表） ===\n");
    TurnServer server(MakeServerConfig());
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    // step1: mallory 连 nonce 都能拿到（401 挑战本身不校验用户），
    //        但带 M-I 的 Allocate 仍 401，且不创建 allocation。
    UdpTransport mallory(LocalTransportConfig());
    P2P_CHECK_MSG(mallory.Start(&error), error.c_str());
    const std::string mallory_nonce =
        ObtainNonce(mallory, server.listen_endpoint(), "mallory");
    P2P_CHECK_MSG(!mallory_nonce.empty(), "未知用户拿不到 401 挑战 nonce");
    const auto mallory_wire = go2cpp::p2p::EncodeTurnAllocateRequest(
        go2cpp::p2p::MakeTurnTransactionId(), "mallory", kRealm, mallory_nonce, 17, 600,
        KeyText("mallory", "whatever"));
    const auto mallory_reply = Exchange(mallory, server.listen_endpoint(), mallory_wire);
    P2P_CHECK_MSG(mallory_reply.has_value(), "未知用户 Allocate 没有响应");
    if (mallory_reply.has_value()) {
        P2P_CHECK(mallory_reply->message.klass == StunClass::kErrorResponse);
        P2P_CHECK_MSG(ErrorCodeOf(mallory_reply->message) == 401,
                      "未知 username 没有回 401");
        P2P_CHECK(mallory_reply->message.Find(go2cpp::p2p::kStunAttributeXorRelayedAddress) ==
                  nullptr);
    }
    P2P_CHECK(server.allocation_count() == 0);

    // step2: alice + 错误密码 → 401。
    UdpTransport wrong_password(LocalTransportConfig());
    P2P_CHECK_MSG(wrong_password.Start(&error), error.c_str());
    const std::string wrong_nonce =
        ObtainNonce(wrong_password, server.listen_endpoint(), kAlice);
    const auto wrong_wire = go2cpp::p2p::EncodeTurnAllocateRequest(
        go2cpp::p2p::MakeTurnTransactionId(), kAlice, kRealm, wrong_nonce, 17, 600,
        KeyText(kAlice, "wrong-password"));
    const auto wrong_reply = Exchange(wrong_password, server.listen_endpoint(), wrong_wire);
    P2P_CHECK_MSG(wrong_reply.has_value(), "错误密码 Allocate 没有响应");
    if (wrong_reply.has_value()) {
        P2P_CHECK(ErrorCodeOf(wrong_reply->message) == 401);
    }

    // step3: 无 M-I → 401。
    UdpTransport anonymous(LocalTransportConfig());
    P2P_CHECK_MSG(anonymous.Start(&error), error.c_str());
    const auto no_integrity = Exchange(
        anonymous, server.listen_endpoint(),
        go2cpp::p2p::EncodeTurnAllocateRequest(go2cpp::p2p::MakeTurnTransactionId(), kAlice,
                                               kRealm, {}, 17, 600, {}));
    P2P_CHECK_MSG(no_integrity.has_value(), "无 M-I 的 Allocate 没有响应");
    if (no_integrity.has_value()) {
        P2P_CHECK(ErrorCodeOf(no_integrity->message) == 401);
    }
    P2P_CHECK(server.allocation_count() == 0);
    // 5 次 401：mallory 挑战 + mallory 带 M-I + 错误密码挑战 + 错误密码请求
    // + 无 M-I 请求；alice/bob 的正确凭据走 438（首包 nonce 为空），不计 401。
    P2P_CHECK(server.stats().unauthorized_requests == 5);

    // step4: alice / bob 正确凭据各自成功。
    UdpTransport alice_transport(LocalTransportConfig());
    P2P_CHECK_MSG(alice_transport.Start(&error), error.c_str());
    TurnClient alice(&alice_transport,
                     MakeClientConfig(server.listen_endpoint(), kAlice, kAlicePass));
    P2P_CHECK_MSG(alice.Allocate(&error), error.c_str());
    P2P_CHECK(alice.allocated());
    UdpTransport bob_transport(LocalTransportConfig());
    P2P_CHECK_MSG(bob_transport.Start(&error), error.c_str());
    TurnClient bob(&bob_transport, MakeClientConfig(server.listen_endpoint(), kBob, kBobPass));
    P2P_CHECK_MSG(bob.Allocate(&error), error.c_str());
    P2P_CHECK(bob.allocated());
    P2P_CHECK(server.allocation_count() == 2);
    P2P_CHECK(alice.relayed_endpoint() != bob.relayed_endpoint());

    alice.Release();
    bob.Release();
    P2P_CHECK(WaitFor([&server]() { return server.allocation_count() == 0; }));
    server.Stop();
}

/**
 * @brief 用例 5：两个用户的 allocation/permission 互不干扰。
 *
 * ## 步骤
 * step1. alice/bob 各自 Allocate，relay 地址不同；
 * step2. bob 在 alice 已授权 echoA 的情况下，未授权 echoB 仍被丢弃；
 * step3. 双方各自授权后互发成功；
 * step4. alice Release 后 bob 的数据面不受影响。
 */
void TestTwoUsersIsolated() {
    std::printf("[INFO] === 5. 两个用户互不干扰 ===\n");
    TurnServer server(MakeServerConfig());
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport alice_transport(LocalTransportConfig());
    P2P_CHECK_MSG(alice_transport.Start(&error), error.c_str());
    TurnClient alice(&alice_transport,
                     MakeClientConfig(server.listen_endpoint(), kAlice, kAlicePass));
    P2P_CHECK_MSG(alice.Allocate(&error), error.c_str());
    UdpTransport bob_transport(LocalTransportConfig());
    P2P_CHECK_MSG(bob_transport.Start(&error), error.c_str());
    TurnClient bob(&bob_transport, MakeClientConfig(server.listen_endpoint(), kBob, kBobPass));
    P2P_CHECK_MSG(bob.Allocate(&error), error.c_str());
    P2P_CHECK(alice.relayed_endpoint() != bob.relayed_endpoint());

    EchoPeer echo_a("echo-a");
    EchoPeer echo_b("echo-b");
    P2P_CHECK_MSG(echo_a.Start(&error), error.c_str());
    P2P_CHECK_MSG(echo_b.Start(&error), error.c_str());

    // step2: alice 先授权 echo-a；bob 未授权 echo-b 的包必须仍被丢弃。
    P2P_CHECK_MSG(alice.CreatePermission(echo_a.endpoint(), &error), error.c_str());
    const std::uint8_t bob_payload[16] = {1, 2, 3, 4, 5, 6, 7, 8,
                                          9, 10, 11, 12, 13, 14, 15, 16};
    P2P_CHECK(bob.SendTo(echo_b.endpoint(), bob_payload, sizeof(bob_payload)));
    SettleServer();
    P2P_CHECK_MSG(server.stats().packets_client_to_peer == 0,
                  "bob 的未授权包被转发（permission 不是 per-allocation）");
    P2P_CHECK(echo_b.packets() == 0);

    // step3: 双方各自授权后互发成功。
    P2P_CHECK_MSG(bob.CreatePermission(echo_b.endpoint(), &error), error.c_str());
    std::vector<std::uint8_t> alice_payload(32, 0x41);
    P2P_CHECK(alice.SendTo(echo_a.endpoint(), alice_payload.data(), alice_payload.size()));
    std::uint8_t buffer[512] = {};
    Endpoint source;
    P2P_CHECK(alice.RecvFrom(&source, buffer, sizeof(buffer), 2s) ==
              static_cast<int>(alice_payload.size()));
    P2P_CHECK(source == echo_a.endpoint());
    P2P_CHECK(bob.SendTo(echo_b.endpoint(), bob_payload, sizeof(bob_payload)));
    P2P_CHECK(bob.RecvFrom(&source, buffer, sizeof(buffer), 2s) ==
              static_cast<int>(sizeof(bob_payload)));
    P2P_CHECK(source == echo_b.endpoint());
    P2P_CHECK(server.stats().packets_client_to_peer == 2);
    P2P_CHECK(server.stats().packets_peer_to_client == 2);

    // step4: alice 释放后 bob 仍然可用。
    alice.Release();
    P2P_CHECK(WaitFor([&server]() { return server.allocation_count() == 1; }));
    P2P_CHECK(bob.SendTo(echo_b.endpoint(), bob_payload, sizeof(bob_payload)));
    P2P_CHECK(bob.RecvFrom(&source, buffer, sizeof(buffer), 2s) ==
              static_cast<int>(sizeof(bob_payload)));
    P2P_CHECK(server.stats().packets_client_to_peer == 3);

    echo_a.Stop();
    echo_b.Stop();
    bob.Release();
    P2P_CHECK(WaitFor([&server]() { return server.allocation_count() == 0; }));
    server.Stop();
}

}  // namespace

int main() {
    TestPermissionFilter();
    TestChannelBindAndChannelData();
    TestStaleNonce();
    TestUnknownUsername();
    TestTwoUsersIsolated();
    return p2p_test::Summary("turn_permission");
}
