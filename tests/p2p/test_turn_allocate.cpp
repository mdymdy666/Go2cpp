/**
 * @file test_turn_allocate.cpp
 * @brief 标准 TURN（RFC 5766 / RFC 8656）Allocate/Refresh 路径测试。
 * @details 覆盖 6 条必需用例 + 2 条补充用例：
 *          1. Allocate 成功：XOR-RELAYED-ADDRESS / XOR-MAPPED-ADDRESS / LIFETIME /
 *             SOFTWARE / MESSAGE-INTEGRITY；请求超过 max_lifetime 时回落到上限；
 *          2. 同一 client 重复 Allocate → 437 Allocation Mismatch（不能幂等返回）；
 *          3. Refresh 续期（过期时刻真的被推后）+ Refresh(LIFETIME=0) 立即释放；
 *          4. REQUESTED-TRANSPORT=TCP(6) → 442，且不创建 allocation；
 *          5. 无 MESSAGE-INTEGRITY → 401 + REALM/NONCE，且不创建 allocation；
 *             错误密码同样 401；
 *          6. relay socket 真实收发：Send/Data indication 与 echo peer 往返 5 种
 *             长度、peer 主动向 relay 地址发包也能回到客户端；
 *          7. 客户端 realm 未知时走「401 挑战 → 学习 REALM/NONCE → 带 M-I 重发」；
 *          8. 200 个随机/畸形数据报不崩溃，之后服务端仍能正常分配。
 *
 *          判别性：把服务端的 437/442/401 分支任一改成「成功分配」，对应用例
 *          必须失败；把 RelaySocket 改成只记录 fd 不收发，用例 6 必须失败。
 *
 *          运行：`.build-bento-wsl/p2p_test_turn_allocate`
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
using Clock = std::chrono::steady_clock;

constexpr const char* kUser = "alice";
constexpr const char* kRealm = "go2cpp.test";
constexpr const char* kPassword = "s3cret";

/// 16 字节 long-term key（二进制，保留 NUL），用于测试侧独立签名/校验。
std::string KeyText() {
    const auto key = go2cpp::p2p::ComputeTurnLongTermKey(kUser, kRealm, kPassword);
    return std::string(reinterpret_cast<const char*>(key.data()), key.size());
}

TurnServerConfig MakeServerConfig() {
    TurnServerConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    config.realm = kRealm;
    config.username = kUser;
    config.password = kPassword;
    config.software = "go2cpp-turn-test";
    config.default_lifetime_seconds = 2;
    config.max_lifetime_seconds = 4;
    return config;
}

/// 测试内所有 UdpTransport 都显式绑定回环：默认 Wildcard(0) 的 LocalEndpoint()
/// 是 0.0.0.0:port，而服务端看到的源地址是 127.0.0.1:port，直接比较会不等。
go2cpp::p2p::UdpTransportConfig LocalTransportConfig() {
    go2cpp::p2p::UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    return config;
}

TurnClientConfig MakeClientConfig(const Endpoint& server, std::uint32_t lifetime = 2) {
    TurnClientConfig config;
    config.server = server;
    config.username = kUser;
    config.password = kPassword;
    config.realm = kRealm;
    config.requested_lifetime_seconds = lifetime;
    config.request_timeout = 1s;
    config.allocate_attempts = 3;
    return config;
}

/// 一次原始请求-响应交换（发送已编码线格式，返回解析结果 + 原始字节）。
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

/// 构造 Allocate 线格式；`with_integrity=false` 用于验证 401 路径。
/// @note nonce 必须是服务端签发值：第二轮起服务端校验 `expiry:MAC`，
///       伪造的 "test-nonce" 会收到 438（不是 Success）。成功路径先用
///       `ObtainNonce()` 走一次 401 挑战。
std::vector<std::uint8_t> AllocateWire(bool with_integrity, std::uint8_t transport = 17,
                                       std::uint32_t lifetime = 2,
                                       const std::string& nonce = std::string()) {
    const auto transaction_id = go2cpp::p2p::MakeTurnTransactionId();
    return go2cpp::p2p::EncodeTurnAllocateRequest(
        transaction_id, kUser, kRealm, nonce, transport, lifetime,
        with_integrity ? KeyText() : std::string());
}


uint16_t ErrorCodeOf(const StunMessage& message) {
    std::uint16_t code = 0;
    std::string reason;
    (void)message.GetErrorCode(&code, &reason);
    return code;
}

std::string AttributeTextOf(const StunMessage& message, std::uint16_t type) {
    const auto* attribute = message.Find(type);
    if (attribute == nullptr) {
        return {};
    }
    return std::string(reinterpret_cast<const char*>(attribute->value.data()),
                       attribute->value.size());
}

/// 向服务端要一个合法 NONCE（发无 M-I 的 Allocate，从 401 响应里读）。
std::string ObtainNonce(UdpTransport& transport, const Endpoint& server) {
    const auto reply = Exchange(transport, server, AllocateWire(false));
    if (!reply.has_value()) {
        return {};
    }
    return AttributeTextOf(reply->message, go2cpp::p2p::kStunAttributeNonce);
}

constexpr std::uint16_t XorRelayed() { return go2cpp::p2p::kStunAttributeXorRelayedAddress; }
constexpr std::uint16_t XorMapped() { return go2cpp::p2p::kStunAttributeXorMappedAddress; }

/// 轮询等待服务端 allocation 数达到期望值。
/// @details 服务端在 poll 线程里处理请求，客户端读到 Success 与计数更新之间
///          最多差一轮 poll；固定 sleep 会引入偶发失败，轮询才是正确同步方式。
bool WaitForAllocationCount(TurnServer& server, std::size_t expected,
                            std::chrono::milliseconds timeout = 1s) {
    const Clock::time_point deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        if (server.allocation_count() == expected) {
            return true;
        }
        std::this_thread::sleep_for(5ms);
    }
    return server.allocation_count() == expected;
}

/// 用例 1：Allocate 成功响应的全部关键属性 + 服务端状态。
void TestAllocateSuccess() {
    std::printf("[INFO] === 1. Allocate 成功（XOR-RELAYED-ADDRESS 等） ===\n");
    // RFC 5766 §6.2：未配置时服务端授予 600s；客户端默认请求值同样是 600s。
    P2P_CHECK(TurnServerConfig{}.default_lifetime_seconds == 600);
    P2P_CHECK(TurnClientConfig{}.requested_lifetime_seconds == 600);
    TurnServer server(MakeServerConfig());
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport transport(LocalTransportConfig());
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    const std::string nonce = ObtainNonce(transport, server.listen_endpoint());
    P2P_CHECK_MSG(!nonce.empty(), "401 挑战响应缺少 NONCE");
    const auto reply = Exchange(transport, server.listen_endpoint(),
                                AllocateWire(true, 17, 2, nonce));
    P2P_CHECK_MSG(reply.has_value(), "Allocate 没有收到任何响应");
    if (reply.has_value()) {
        P2P_CHECK(reply->message.klass == StunClass::kSuccessResponse);
        // XOR-RELAYED-ADDRESS 必须存在、是回环地址且端口非 0。
        const auto relayed = reply->message.GetAddress(XorRelayed(), true);
        P2P_CHECK_MSG(relayed.has_value(), "成功响应缺少 XOR-RELAYED-ADDRESS");
        if (relayed.has_value()) {
            P2P_CHECK(relayed->valid());
            P2P_CHECK(relayed->port() != 0);
            P2P_CHECK(relayed->IsLoopback());
            std::printf("[INFO] relay 地址 = %s\n", relayed->ToString().c_str());
        }
        // XOR-MAPPED-ADDRESS 必须等于客户端实际源地址。
        const auto mapped = reply->message.GetAddress(XorMapped(), true);
        P2P_CHECK_MSG(mapped.has_value(), "成功响应缺少 XOR-MAPPED-ADDRESS");
        if (mapped.has_value()) {
            P2P_CHECK(*mapped == transport.LocalEndpoint());
        }
        P2P_CHECK(reply->message.GetU32(go2cpp::p2p::kStunAttributeLifetime).value_or(0) == 2);
        P2P_CHECK(reply->message.Find(go2cpp::p2p::kStunAttributeSoftware) != nullptr);
        // 服务端响应必须带 M-I，且用 same key 校验通过。
        P2P_CHECK(go2cpp::p2p::VerifyMessageIntegrity(reply->wire.data(), reply->wire.size(),
                                                      KeyText()));
        P2P_CHECK(server.allocation_count() == 1);
        const TurnServerStats stats = server.stats();
        P2P_CHECK(stats.allocations_created == 1);
        // 成功前有一次 401 挑战（ObtainNonce），所以 unauthorized/requests 各 +1。
        P2P_CHECK(stats.unauthorized_requests == 1);
        P2P_CHECK(stats.requests_received == 2);
    }
    // 请求 lifetime=600 超过 max_lifetime=4：必须回落到 4，而不是照抄 600。
    UdpTransport second(LocalTransportConfig());
    P2P_CHECK_MSG(second.Start(&error), error.c_str());
    const std::string second_nonce = ObtainNonce(second, server.listen_endpoint());
    P2P_CHECK_MSG(!second_nonce.empty(), "第二个 401 挑战响应缺少 NONCE");
    const auto capped = Exchange(second, server.listen_endpoint(),
                                 AllocateWire(true, 17, 600, second_nonce));
    P2P_CHECK(capped.has_value());
    if (capped.has_value()) {
        P2P_CHECK(capped->message.GetU32(go2cpp::p2p::kStunAttributeLifetime).value_or(0) == 4);
    }
    server.Stop();
}

/// 用例 2：同一 client 重复 Allocate → 437，且不泄漏第二个 relay socket。
void TestDuplicateAllocateReturns437() {
    std::printf("[INFO] === 2. 重复 Allocate -> 437 ===\n");
    TurnServer server(MakeServerConfig());
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport transport(LocalTransportConfig());
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    const std::string nonce = ObtainNonce(transport, server.listen_endpoint());
    P2P_CHECK_MSG(!nonce.empty(), "401 挑战响应缺少 NONCE");
    const auto first = Exchange(transport, server.listen_endpoint(),
                                AllocateWire(true, 17, 2, nonce));
    P2P_CHECK(first.has_value());
    if (first.has_value()) {
        P2P_CHECK(first->message.klass == StunClass::kSuccessResponse);
    }
    const auto second = Exchange(transport, server.listen_endpoint(),
                                 AllocateWire(true, 17, 2, nonce));
    P2P_CHECK_MSG(second.has_value(), "重复 Allocate 没有收到响应");
    if (second.has_value()) {
        P2P_CHECK(second->message.klass == StunClass::kErrorResponse);
        P2P_CHECK(ErrorCodeOf(second->message) == 437);
        // 437 响应不能带 XOR-RELAYED-ADDRESS（防止客户端误用一个不存在的 relay）。
        P2P_CHECK(second->message.Find(XorRelayed()) == nullptr);
    }
    P2P_CHECK(server.allocation_count() == 1);
    const TurnServerStats stats = server.stats();
    P2P_CHECK(stats.allocation_mismatches == 1);
    P2P_CHECK(stats.allocations_created == 1);
    P2P_CHECK(stats.unauthorized_requests == 1);
    server.Stop();
}

/// 用例 3：Refresh 续期真的推后过期时刻；Refresh(0) 立即释放。
void TestRefreshRenewsAndReleases() {
    std::printf("[INFO] === 3. Refresh 续期 + Refresh=0 释放 ===\n");
    TurnServerConfig server_config = MakeServerConfig();
    server_config.default_lifetime_seconds = 1;
    server_config.max_lifetime_seconds = 2;
    TurnServer server(server_config);
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport transport(LocalTransportConfig());
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    TurnClient client(&transport, MakeClientConfig(server.listen_endpoint(), 1));
    P2P_CHECK_MSG(client.Allocate(&error), error.c_str());
    P2P_CHECK(client.allocated());
    P2P_CHECK(client.lifetime_seconds() == 1);
    P2P_CHECK(client.relayed_endpoint().valid());
    P2P_CHECK(server.allocation_count() == 1);

    // 半个 lifetime 时续一次；0.7s 后（距刷新 < 1s、距创建 > 1s）分配必须还在。
    std::this_thread::sleep_for(600ms);
    P2P_CHECK_MSG(client.Refresh(1, &error), error.c_str());
    P2P_CHECK(client.lifetime_seconds() == 1);
    std::this_thread::sleep_for(700ms);
    P2P_CHECK_MSG(server.allocation_count() == 1,
                  "Refresh 没有推后过期时刻（距刷新 0.7s 就丢了 allocation）");
    // 再等 0.6s（距刷新 1.3s > 1s + 100ms 检查粒度）：必须过期。
    std::this_thread::sleep_for(600ms);
    P2P_CHECK_MSG(WaitForAllocationCount(server, 0),
                  "lifetime 到期后 allocation 没有被回收");
    // 过期后 Refresh 收到 437，客户端必须复位本地状态。
    P2P_CHECK(!client.Refresh(1, &error));
    P2P_CHECK(!client.allocated());
    // 重新分配，然后用 Refresh(0) 立即释放。
    P2P_CHECK_MSG(client.Allocate(&error), error.c_str());
    P2P_CHECK(client.allocated());
    P2P_CHECK(server.allocation_count() == 1);
    const TurnServerStats before_release = server.stats();
    P2P_CHECK_MSG(client.Refresh(0, &error), error.c_str());
    P2P_CHECK(!client.allocated());
    P2P_CHECK(client.lifetime_seconds() == 0);
    P2P_CHECK_MSG(WaitForAllocationCount(server, 0), "Refresh(0) 后 allocation 仍存在");
    P2P_CHECK(server.stats().allocations_released == before_release.allocations_released + 1);
    // 已释放后再 Refresh(0)：服务端必须回 437（不能「成功但什么也没做」）。
    P2P_CHECK(!client.Refresh(0, &error));
    server.Stop();
}

/// 用例 4：REQUESTED-TRANSPORT=TCP(6) → 442，且不创建 allocation。
void TestTcpTransportReturns442() {
    std::printf("[INFO] === 4. REQUESTED-TRANSPORT=TCP(6) -> 442 ===\n");
    TurnServer server(MakeServerConfig());
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport transport(LocalTransportConfig());
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    const std::string nonce = ObtainNonce(transport, server.listen_endpoint());
    P2P_CHECK_MSG(!nonce.empty(), "401 挑战响应缺少 NONCE");
    const auto reply = Exchange(transport, server.listen_endpoint(),
                                AllocateWire(true, go2cpp::p2p::kTurnTransportTcp, 2, nonce));
    P2P_CHECK(reply.has_value());
    if (reply.has_value()) {
        P2P_CHECK(reply->message.klass == StunClass::kErrorResponse);
        P2P_CHECK(ErrorCodeOf(reply->message) == 442);
        P2P_CHECK(reply->message.Find(XorRelayed()) == nullptr);
    }
    P2P_CHECK(server.allocation_count() == 0);
    const TurnServerStats stats = server.stats();
    P2P_CHECK(stats.unsupported_transport_requests == 1);
    P2P_CHECK(stats.allocations_created == 0);
    server.Stop();
}

/// 用例 5：无 M-I → 401 + REALM/NONCE；错误密码同样 401，绝不分配。
void TestMissingIntegrityReturns401() {
    std::printf("[INFO] === 5. 无 M-I -> 401（附 REALM/NONCE） ===\n");
    TurnServer server(MakeServerConfig());
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport transport(LocalTransportConfig());
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    const auto reply = Exchange(transport, server.listen_endpoint(), AllocateWire(false));
    P2P_CHECK_MSG(reply.has_value(), "无 M-I 的 Allocate 没有收到警告响应");
    if (reply.has_value()) {
        P2P_CHECK(reply->message.klass == StunClass::kErrorResponse);
        P2P_CHECK(ErrorCodeOf(reply->message) == 401);
        P2P_CHECK(AttributeTextOf(reply->message, go2cpp::p2p::kStunAttributeRealm) == kRealm);
        P2P_CHECK(!AttributeTextOf(reply->message, go2cpp::p2p::kStunAttributeNonce).empty());
        P2P_CHECK(reply->message.Find(XorRelayed()) == nullptr);
    }
    P2P_CHECK_MSG(server.allocation_count() == 0, "鉴权失败仍然创建了 allocation");
    P2P_CHECK(server.stats().unauthorized_requests == 1);

    // 错误密码：M-I 存在但 HMAC 不匹配 → 仍然 401（不能泄露「用户名存在」）。
    UdpTransport wrong(LocalTransportConfig());
    P2P_CHECK_MSG(wrong.Start(&error), error.c_str());
    const auto wrong_key = go2cpp::p2p::ComputeTurnLongTermKey(kUser, kRealm, "wrong-password");
    const std::string wrong_text(reinterpret_cast<const char*>(wrong_key.data()), wrong_key.size());
    const auto transaction_id = go2cpp::p2p::MakeTurnTransactionId();
    const auto wire = go2cpp::p2p::EncodeTurnAllocateRequest(transaction_id, kUser, kRealm,
                                                             "test-nonce", 17, 2, wrong_text);
    const auto rejected = Exchange(wrong, server.listen_endpoint(), wire);
    P2P_CHECK(rejected.has_value());
    if (rejected.has_value()) {
        P2P_CHECK(ErrorCodeOf(rejected->message) == 401);
    }
    P2P_CHECK(server.allocation_count() == 0);
    P2P_CHECK(server.stats().unauthorized_requests == 2);
    server.Stop();
}

/// 用例 6：relay socket 真实收发（echo 往返 + peer 主动发包）。
void TestRelaySocketEcho() {
    std::printf("[INFO] === 6. relay socket 真实收发（echo） ===\n");
    TurnServerConfig server_config = MakeServerConfig();
    server_config.default_lifetime_seconds = 600;
    server_config.max_lifetime_seconds = 3600;
    TurnServer server(server_config);
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport transport(LocalTransportConfig());
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    TurnClient client(&transport, MakeClientConfig(server.listen_endpoint(), 600));
    P2P_CHECK_MSG(client.Allocate(&error), error.c_str());
    P2P_CHECK(client.allocated());
    const Endpoint relayed = client.relayed_endpoint();
    P2P_CHECK(relayed.valid());

    // 一个回声 peer：收到什么就从来源地址发回什么。
    UdpTransport echo(LocalTransportConfig());
    P2P_CHECK_MSG(echo.Start(&error), error.c_str());
    std::atomic<bool> stop{false};
    std::thread echo_thread([&]() {
        std::vector<std::uint8_t> buffer(65536);
        while (!stop.load()) {
            Endpoint source;
            const int received = echo.RecvFrom(&source, buffer.data(), buffer.size(), 50ms);
            if (received <= 0) {
                continue;
            }
            (void)echo.SendTo(source, buffer.data(), static_cast<std::size_t>(received));
        }
    });
    const Endpoint echo_endpoint = echo.LocalEndpoint();
    // 标准 TURN：未 CreatePermission 的 peer 会被服务端静默丢弃。
    P2P_CHECK_MSG(client.CreatePermission(echo_endpoint, &error), error.c_str());
    const std::array<std::size_t, 5> sizes = {1, 17, 64, 512, 1200};
    for (const std::size_t size : sizes) {
        std::vector<std::uint8_t> payload(size);
        for (std::size_t index = 0; index < size; ++index) {
            payload[index] = static_cast<std::uint8_t>((index * 31U + size) & 0xFFU);
        }
        P2P_CHECK_MSG(client.SendTo(echo_endpoint, payload.data(), payload.size()),
                      "Send indication 发送失败");
        Endpoint peer;
        std::vector<std::uint8_t> received(2048);
        const int count = client.RecvFrom(&peer, received.data(), received.size(), 2s);
        P2P_CHECK_MSG(count == static_cast<int>(size),
                      ("echo 回包长度不符: " + std::to_string(count) + " != " +
                       std::to_string(size))
                          .c_str());
        if (count == static_cast<int>(size)) {
            P2P_CHECK(std::memcmp(received.data(), payload.data(), size) == 0);
            P2P_CHECK(peer == echo_endpoint);
        }
    }
    // peer 主动向 relay 地址发包（不经过客户端 SendTo）也必须回到客户端。
    UdpTransport raw_peer(LocalTransportConfig());
    P2P_CHECK_MSG(raw_peer.Start(&error), error.c_str());
    // 同一 IP 的 permission 已由 echo 授权（IP 粒度）；显式再刷一次以覆盖
    // raw_peer 的端口，避免读者误以为端口参与匹配。
    P2P_CHECK_MSG(client.CreatePermission(raw_peer.LocalEndpoint(), &error), error.c_str());
    const std::uint8_t probe[4] = {0xDE, 0xAD, 0xBE, 0xEF};
    P2P_CHECK(raw_peer.SendTo(relayed, probe, sizeof(probe)));
    Endpoint source;
    std::uint8_t buffer[64] = {};
    const int probe_count = client.RecvFrom(&source, buffer, sizeof(buffer), 2s);
    P2P_CHECK(probe_count == 4);
    if (probe_count == 4) {
        P2P_CHECK(std::memcmp(buffer, probe, sizeof(probe)) == 0);
        P2P_CHECK(source == raw_peer.LocalEndpoint());
    }
    const TurnServerStats stats = server.stats();
    P2P_CHECK_MSG(stats.packets_client_to_peer == sizes.size(),
                  ("服务端转发的包数不符: " + std::to_string(stats.packets_client_to_peer))
                      .c_str());
    P2P_CHECK_MSG(stats.packets_peer_to_client == sizes.size() + 1,
                  ("服务端回包的包数不符: " + std::to_string(stats.packets_peer_to_client))
                      .c_str());

    stop.store(true);
    if (echo_thread.joinable()) {
        echo_thread.join();
    }
    echo.Stop();
    raw_peer.Stop();
    client.Release();
    P2P_CHECK_MSG(WaitForAllocationCount(server, 0), "Release 后服务端 allocation 仍存在");
    server.Stop();
}

/// 用例 7：realm 未知 → 先 401、学习 REALM/NONCE 后带 M-I 重发成功。
void TestClientLearnsRealmFrom401() {
    std::printf("[INFO] === 7. 客户端 401 挑战学习 REALM/NONCE ===\n");
    TurnServer server(MakeServerConfig());
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport transport(LocalTransportConfig());
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    TurnClientConfig client_config = MakeClientConfig(server.listen_endpoint(), 2);
    client_config.realm.clear();  // 故意不配置 realm：必须先走 401
    TurnClient client(&transport, client_config);
    P2P_CHECK_MSG(client.Allocate(&error), error.c_str());
    P2P_CHECK(client.allocated());
    P2P_CHECK(client.relayed_endpoint().valid());
    P2P_CHECK_MSG(server.stats().unauthorized_requests == 1,
                  "客户端没有先发无 M-I 请求（401 挑战没有发生）");
    P2P_CHECK(server.allocation_count() == 1);
    client.Release();
    P2P_CHECK_MSG(WaitForAllocationCount(server, 0), "Release 后服务端 allocation 仍存在");
    server.Stop();
}

/// 用例 8：随机/畸形数据报不得让服务端崩溃，之后仍能正常分配。
void TestMalformedDatagramsDoNotBreakServer() {
    std::printf("[INFO] === 8. 随机/畸形数据报 fuzz（200 包） ===\n");
    TurnServer server(MakeServerConfig());
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport attacker(LocalTransportConfig());
    P2P_CHECK_MSG(attacker.Start(&error), error.c_str());
    std::vector<std::uint8_t> buffer(300);
    for (int index = 0; index < 200; ++index) {
        const std::size_t length = 20U + static_cast<std::size_t>(index % 200);
        go2cpp::p2p::SecureRandomBytes(buffer.data(), length);
        if (index % 2 == 0) {
            // 一半的包带合法 STUN 头（cookie + 长度字段）：把解析器压到 TLV 检查路径。
            buffer[0] = 0;
            buffer[1] = 3;
            buffer[2] = 0;
            buffer[3] = static_cast<std::uint8_t>(length - 20U);
            buffer[4] = 0x21;
            buffer[5] = 0x12;
            buffer[6] = 0xA4;
            buffer[7] = 0x42;
        }
        (void)attacker.SendTo(server.listen_endpoint(), buffer.data(), length);
    }
    std::this_thread::sleep_for(100ms);
    UdpTransport transport(LocalTransportConfig());
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    const std::string nonce = ObtainNonce(transport, server.listen_endpoint());
    P2P_CHECK_MSG(!nonce.empty(), "fuzz 之后 401 挑战响应缺少 NONCE");
    const auto reply = Exchange(transport, server.listen_endpoint(),
                                AllocateWire(true, 17, 2, nonce));
    P2P_CHECK_MSG(reply.has_value(), "fuzz 之后服务端不再响应 Allocate");
    if (reply.has_value()) {
        P2P_CHECK(reply->message.klass == StunClass::kSuccessResponse);
    }
    P2P_CHECK(server.allocation_count() == 1);
    server.Stop();
}

}  // namespace

int main() {
    TestAllocateSuccess();
    TestDuplicateAllocateReturns437();
    TestRefreshRenewsAndReleases();
    TestTcpTransportReturns442();
    TestMissingIntegrityReturns401();
    TestRelaySocketEcho();
    TestClientLearnsRealmFrom401();
    TestMalformedDatagramsDoNotBreakServer();
    return p2p_test::Summary("turn_allocate");
}
