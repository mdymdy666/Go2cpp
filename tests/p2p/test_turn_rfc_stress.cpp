/**
 * @file test_turn_rfc_stress.cpp
 * @brief T3 B 阶段四类测试：1e6 编解码、1e5 随机畸形报文、3 场景、混合+断连。
 * @details 仅用本机回环，不依赖任何外部 TURN 服务器：
 *          ① 1e6：STUN 消息解析 1,000,000 次 + 序列化 1,000,000 次，每 1000 次
 *            抽样校验方法/类别/字节长度（校验点密度与迭代数解耦，避免压测本身
 *            被断言拖慢）；
 *          ② 随机：100,000 个随机长度/随机内容的畸形数据报，先过
 *            `ParseStunMessage`，再把其中 10,000 个灌给本地 `TurnServer`；断言
 *            解析不崩溃、服务端在洪泛后仍能完成正常 Allocate 与数据面往返；
 *          ③ 场景：全流程（Allocate→Permission→双向→Refresh→Release）、
 *            4 客户端并发、畸形洪泛后恢复（与②衔接但独立起服务端）；
 *          ④ 混合：慢客户端 + 快客户端并发、客户端断连后服务端丢弃、快客户端
 *            不受影响；变异点见 docs/reports/t3/p2p-turn-compliance-review.md
 *            （改坏 `HmacSha1` 后本测试的 Allocate 立即红）。
 *
 *          运行：`.build-p2p4/p2p_test_turn_rfc_stress`
 *
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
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
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;
using Clock = std::chrono::steady_clock;

constexpr const char* kRealm = "go2cpp.test";
constexpr const char* kUser = "go2cpp";
constexpr const char* kPass = "testpass2026";
constexpr int kMillion = 1000000;
constexpr int kRandomPackets = 100000;
constexpr int kFloodPackets = 10000;

UdpTransportConfig LocalTransportConfig() {
    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    return config;
}

TurnServerConfig MakeServerConfig() {
    TurnServerConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    config.realm = kRealm;
    config.credentials = {{kUser, kPass}};
    config.software = "go2cpp-turn-stress";
    config.default_lifetime_seconds = 600;
    return config;
}

TurnClientConfig MakeClientConfig(const Endpoint& server) {
    TurnClientConfig config;
    config.server = server;
    config.username = kUser;
    config.password = kPass;
    config.realm = kRealm;
    config.requested_lifetime_seconds = 600;
    config.request_timeout = 2s;
    config.allocate_attempts = 5;
    return config;
}

double MsSince(Clock::time_point begin) {
    return std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
}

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

/// 回环 echo peer：收到什么原样回给源地址（TURN 的 peer 侧）。
class EchoPeer {
public:
    explicit EchoPeer(const char* name) : m_name(name), m_transport(LocalTransportConfig()) {}
    ~EchoPeer() { Stop(); }

    bool Start(std::string* error) {
        if (!m_transport.Start(error)) {
            return false;
        }
        m_running = true;
        m_thread = std::thread([this] { Loop(); });
        return true;
    }

    void Stop() {
        m_running = false;
        if (m_thread.joinable()) {
            m_thread.join();
        }
        m_transport.Stop();
    }

    Endpoint endpoint() const { return m_transport.LocalEndpoint(); }
    std::uint64_t packets() const { return m_packets.load(); }

private:
    void Loop() {
        std::vector<std::uint8_t> buffer(65536);
        while (m_running) {
            Endpoint source;
            const int received =
                m_transport.RecvFrom(&source, buffer.data(), buffer.size(), 50ms);
            if (received <= 0) {
                continue;
            }
            ++m_packets;
            (void)m_transport.SendTo(source, buffer.data(), static_cast<std::size_t>(received));
        }
    }

    const char* m_name;
    UdpTransport m_transport;
    std::atomic<bool> m_running{false};
    std::atomic<std::uint64_t> m_packets{0};
    std::thread m_thread;
};

/// ① 1e6 次解析 + 1e6 次序列化，抽样校验字段。
void TestMillionStunCodec() {
    std::printf("[INFO] === 1. 1e6 STUN 编解码 ===\n");
    StunMessage message;
    message.method = go2cpp::p2p::kTurnMethodAllocate;
    message.klass = StunClass::kRequest;
    message.transaction_id = go2cpp::p2p::MakeTurnTransactionId();
    P2P_CHECK(message.AddString(go2cpp::p2p::kStunAttributeUsername, kUser));
    P2P_CHECK(message.AddString(go2cpp::p2p::kStunAttributeRealm, kRealm));
    const std::uint8_t udp_transport[4] = {17, 0, 0, 0};
    P2P_CHECK(message.AddAttribute(go2cpp::p2p::kStunAttributeRequestedTransport,
                                   udp_transport, sizeof(udp_transport)));
    P2P_CHECK(message.AddU32(go2cpp::p2p::kStunAttributeLifetime, 600));
    std::string error;
    const auto wire = go2cpp::p2p::SerializeStunMessage(message, &error);
    P2P_CHECK_MSG(!wire.empty(), error.c_str());
    P2P_CHECK(wire.size() % 4 == 0);

    const Clock::time_point begin = Clock::now();
    std::uint64_t parse_ok = 0;
    std::uint64_t parse_sampled = 0;
    for (int index = 0; index < kMillion; ++index) {
        const auto parsed = go2cpp::p2p::ParseStunMessage(wire.data(), wire.size());
        if (parsed.has_value()) {
            ++parse_ok;
            if ((index % 1000) == 0) {
                ++parse_sampled;
                if (parsed->method != go2cpp::p2p::kTurnMethodAllocate ||
                    parsed->klass != StunClass::kRequest ||
                    parsed->transaction_id != message.transaction_id ||
                    parsed->Find(go2cpp::p2p::kStunAttributeLifetime) == nullptr) {
                    std::fprintf(stderr, "[FAIL] 第 %d 次解析字段不符\n", index);
                    ++p2p_test::g_failures;
                }
            }
        } else {
            break;
        }
    }
    P2P_CHECK_MSG(parse_ok == kMillion,
                  ("1e6 解析成功数=" + std::to_string(parse_ok)).c_str());
    P2P_CHECK(parse_sampled == 1000);
    const double parse_ms = MsSince(begin);

    const Clock::time_point serialize_begin = Clock::now();
    std::uint64_t serialize_ok = 0;
    for (int index = 0; index < kMillion; ++index) {
        const auto encoded = go2cpp::p2p::SerializeStunMessage(message);
        if (encoded.size() == wire.size() &&
            std::memcmp(encoded.data(), wire.data(), wire.size()) == 0) {
            ++serialize_ok;
        } else {
            break;
        }
    }
    P2P_CHECK_MSG(serialize_ok == kMillion,
                  ("1e6 序列化成功数=" + std::to_string(serialize_ok)).c_str());
    const double serialize_ms = MsSince(serialize_begin);
    std::printf("[INFO] 1e6 parse=%.1fms (%.1fns/次) 1e6 serialize=%.1fms (%.1fns/次)\n",
                parse_ms, parse_ms * 1e6 / kMillion, serialize_ms,
                serialize_ms * 1e6 / kMillion);

    // 带 M-I 的请求编码也压 1e5 次：覆盖 MD5 key 派生 + HMAC-SHA1 路径。
    const auto key = go2cpp::p2p::ComputeTurnLongTermKey(kUser, kRealm, kPass);
    const std::string key_text(reinterpret_cast<const char*>(key.data()), key.size());
    const std::uint32_t packets = 100000;
    std::uint64_t encoded_ok = 0;
    const Clock::time_point mi_begin = Clock::now();
    for (std::uint32_t index = 0; index < packets; ++index) {
        const auto request = go2cpp::p2p::EncodeTurnAllocateRequest(
            go2cpp::p2p::MakeTurnTransactionId(), kUser, kRealm, "nonce", 17, 600, key_text);
        if (!request.empty()) {
            ++encoded_ok;
        }
    }
    P2P_CHECK_MSG(encoded_ok == packets, "带 M-I 的 Allocate 编码失败");
    std::printf("[INFO] 1e5 M-I Allocate 编码=%.1fms\n", MsSince(mi_begin));
}

/// ② 1e5 随机畸形报文：解析器 + 本地服务端都要存活。
void TestRandomMalformedDatagrams() {
    std::printf("[INFO] === 2. 1e5 随机畸形报文 ===\n");
    std::mt19937_64 rng(0x5DEECE66DULL);
    std::vector<std::uint8_t> buffer(4096);
    std::uint64_t parsed = 0;
    std::uint64_t rejected = 0;
    for (int index = 0; index < kRandomPackets; ++index) {
        const std::size_t length = static_cast<std::size_t>(rng() % buffer.size());
        for (std::size_t offset = 0; offset < length; ++offset) {
            buffer[offset] = static_cast<std::uint8_t>(rng() & 0xFFU);
        }
        // 一半样本伪造 STUN 魔数/合法头，专门打属性长度/截断路径。
        if ((index % 2) == 0 && length >= 20) {
            buffer[0] = 0x00;
            buffer[1] = 0x03;
            buffer[2] = static_cast<std::uint8_t>((length - 20) >> 8);
            buffer[3] = static_cast<std::uint8_t>((length - 20) & 0xFFU);
            buffer[4] = 0x21;
            buffer[5] = 0x12;
            buffer[6] = 0xA4;
            buffer[7] = 0x42;
        }
        const auto view = go2cpp::p2p::ParseStunMessage(buffer.data(), length);
        if (view.has_value()) {
            ++parsed;
        } else {
            ++rejected;
        }
    }
    P2P_CHECK(parsed + rejected == kRandomPackets);
    P2P_CHECK_MSG(rejected > 0, "1e5 随机报文全部被接受，畸形样本构造失效");
    std::printf("[INFO] 随机解析: accepted=%llu rejected=%llu\n",
                static_cast<unsigned long long>(parsed),
                static_cast<unsigned long long>(rejected));

    // 把 1e4 个畸形包灌给真实服务端，再验证它仍能正常服务。
    TurnServer server(MakeServerConfig());
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport flood(LocalTransportConfig());
    P2P_CHECK_MSG(flood.Start(&error), error.c_str());
    std::mt19937_64 flood_rng(0xC0FFEEULL);
    for (int index = 0; index < kFloodPackets; ++index) {
        const std::size_t length = static_cast<std::size_t>(flood_rng() % 512);
        std::vector<std::uint8_t> packet(length);
        for (std::size_t offset = 0; offset < length; ++offset) {
            packet[offset] = static_cast<std::uint8_t>(flood_rng() & 0xFFU);
        }
        (void)flood.SendTo(server.listen_endpoint(), packet.data(), packet.size());
        if ((index % 64) == 0) {
            std::this_thread::sleep_for(500us);
        }
    }
    P2P_CHECK_MSG(WaitFor([&server] { return server.stats().dropped_packets > 0; }),
                  "畸形洪泛后服务端 dropped_packets 仍为 0（可能整批被内核丢弃）");
    // 洪泛后正常客户端必须完整跑通。
    UdpTransport transport(LocalTransportConfig());
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    TurnClient client(&transport, MakeClientConfig(server.listen_endpoint()));
    P2P_CHECK_MSG(client.Allocate(&error), ("洪泛后 Allocate 失败: " + error).c_str());
    EchoPeer echo("echo-after-flood");
    P2P_CHECK_MSG(echo.Start(&error), error.c_str());
    P2P_CHECK_MSG(client.CreatePermission(echo.endpoint(), &error), error.c_str());
    const std::uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    P2P_CHECK(client.SendTo(echo.endpoint(), payload, sizeof(payload)));
    std::uint8_t reply[64] = {};
    Endpoint source;
    const int received = client.RecvFrom(&source, reply, sizeof(reply), 2s);
    P2P_CHECK_MSG(received == static_cast<int>(sizeof(payload)),
                  "洪泛后数据面往返失败");
    if (received == static_cast<int>(sizeof(payload))) {
        P2P_CHECK(std::memcmp(reply, payload, sizeof(payload)) == 0);
    }
    client.Release();
    echo.Stop();
    server.Stop();
}

/// ③-a 全流程场景：Allocate→Permission→双向 200 包→Refresh→Release。
void TestScenarioFullRelayFlow() {
    std::printf("[INFO] === 3a. 全流程场景（200 包双向 + Refresh + Release） ===\n");
    TurnServer server(MakeServerConfig());
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransport transport(LocalTransportConfig());
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    TurnClient client(&transport, MakeClientConfig(server.listen_endpoint()));
    P2P_CHECK_MSG(client.Allocate(&error), error.c_str());
    P2P_CHECK(client.allocated());
    P2P_CHECK_MSG(client.relayed_endpoint().port() != 0, "relay 端口为 0");
    EchoPeer echo("full-flow");
    P2P_CHECK_MSG(echo.Start(&error), error.c_str());
    P2P_CHECK_MSG(client.CreatePermission(echo.endpoint(), &error), error.c_str());

    constexpr int kPackets = 200;
    std::vector<std::uint8_t> payload(512);
    int round_trips = 0;
    for (int index = 0; index < kPackets; ++index) {
        payload[0] = static_cast<std::uint8_t>(index & 0xFF);
        payload[1] = static_cast<std::uint8_t>((index >> 8) & 0xFF);
        payload[2] = static_cast<std::uint8_t>(index * 31 & 0xFF);
        if (!client.SendTo(echo.endpoint(), payload.data(), payload.size())) {
            break;
        }
        std::uint8_t reply[1024] = {};
        Endpoint source;
        const int received = client.RecvFrom(&source, reply, sizeof(reply), 2s);
        if (received != static_cast<int>(payload.size()) ||
            std::memcmp(reply, payload.data(), payload.size()) != 0) {
            break;
        }
        ++round_trips;
    }
    P2P_CHECK_MSG(round_trips == kPackets,
                  ("全流程往返=" + std::to_string(round_trips)).c_str());
    P2P_CHECK_MSG(client.Refresh(600, &error), error.c_str());
    P2P_CHECK(client.lifetime_seconds() > 0);
    client.Release();
    P2P_CHECK_MSG(WaitFor([&server] { return server.allocation_count() == 0; }),
                  "Release 后 allocation 未回收");
    const auto stats = server.stats();
    P2P_CHECK(stats.allocations_created == 1);
    P2P_CHECK(stats.permission_denied_packets == 0);
    P2P_CHECK_MSG(stats.packets_client_to_peer >= static_cast<std::uint64_t>(kPackets),
                  "服务端上行转发计数不足");
    echo.Stop();
    server.Stop();
}

/// ③-b 4 客户端并发场景（各自 allocation + permission）。
void TestScenarioConcurrentClients() {
    std::printf("[INFO] === 3b. 4 客户端并发 ===\n");
    TurnServer server(MakeServerConfig());
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    EchoPeer echo("concurrent");
    P2P_CHECK_MSG(echo.Start(&error), error.c_str());
    constexpr int kClients = 4;
    constexpr int kPackets = 100;
    std::vector<std::unique_ptr<UdpTransport>> transports;
    std::vector<std::unique_ptr<TurnClient>> clients;
    for (int index = 0; index < kClients; ++index) {
        transports.emplace_back(std::make_unique<UdpTransport>(LocalTransportConfig()));
        P2P_CHECK_MSG(transports.back()->Start(&error), error.c_str());
        clients.emplace_back(
            std::make_unique<TurnClient>(transports.back().get(),
                                         MakeClientConfig(server.listen_endpoint())));
        P2P_CHECK_MSG(clients.back()->Allocate(&error),
                      ("并发客户端 " + std::to_string(index) + " Allocate 失败: " + error).c_str());
        P2P_CHECK_MSG(clients.back()->CreatePermission(echo.endpoint(), &error), error.c_str());
    }
    std::atomic<int> ok{0};
    std::vector<std::thread> threads;
    for (int index = 0; index < kClients; ++index) {
        threads.emplace_back([&, index] {
            std::vector<std::uint8_t> payload(256);
            payload[0] = static_cast<std::uint8_t>(index);
            int received_count = 0;
            for (int packet = 0; packet < kPackets; ++packet) {
                payload[1] = static_cast<std::uint8_t>(packet & 0xFF);
                if (!clients[index]->SendTo(echo.endpoint(), payload.data(), payload.size())) {
                    break;
                }
                std::uint8_t reply[512] = {};
                Endpoint source;
                const int received =
                    clients[index]->RecvFrom(&source, reply, sizeof(reply), 2s);
                if (received != static_cast<int>(payload.size())) {
                    break;
                }
                ++received_count;
            }
            if (received_count == kPackets) {
                ++ok;
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    P2P_CHECK_MSG(ok.load() == kClients,
                  ("并发客户端完成数=" + std::to_string(ok.load())).c_str());
    P2P_CHECK(server.stats().allocations_created == kClients);
    for (auto& client : clients) {
        client->Release();
    }
    for (auto& transport : transports) {
        transport->Stop();
    }
    echo.Stop();
    server.Stop();
}

/// ④ 混合场景：慢客户端 + 快客户端并发，第 3 个客户端断连后服务端丢弃。
void TestMixedSlowAndDisconnect() {
    std::printf("[INFO] === 4. 混合：慢客户端 + 快客户端 + 断连 ===\n");
    TurnServer server(MakeServerConfig());
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    EchoPeer echo("mixed");
    P2P_CHECK_MSG(echo.Start(&error), error.c_str());

    auto make_client = [&](std::unique_ptr<UdpTransport>* transport) {
        transport->reset(new UdpTransport(LocalTransportConfig()));
        P2P_CHECK_MSG((*transport)->Start(&error), error.c_str());
        auto client = std::make_unique<TurnClient>(
            transport->get(), MakeClientConfig(server.listen_endpoint()));
        P2P_CHECK_MSG(client->Allocate(&error), error.c_str());
        P2P_CHECK_MSG(client->CreatePermission(echo.endpoint(), &error), error.c_str());
        return client;
    };

    std::unique_ptr<UdpTransport> fast_transport;
    std::unique_ptr<UdpTransport> slow_transport;
    std::unique_ptr<UdpTransport> gone_transport;
    auto fast = make_client(&fast_transport);
    auto slow = make_client(&slow_transport);
    auto gone = make_client(&gone_transport);

    std::atomic<int> slow_sent{0};
    std::thread slow_thread([&] {
        std::vector<std::uint8_t> payload(128, 0x5A);
        for (int index = 0; index < 30; ++index) {
            if (slow->SendTo(echo.endpoint(), payload.data(), payload.size())) {
                ++slow_sent;
            }
            std::this_thread::sleep_for(15ms);
        }
    });

    // 快客户端在慢客户端仍在发包期间完成 300 次往返。
    const Clock::time_point fast_begin = Clock::now();
    int fast_ok = 0;
    std::vector<std::uint8_t> payload(128, 0xA5);
    for (int index = 0; index < 300; ++index) {
        if (!fast->SendTo(echo.endpoint(), payload.data(), payload.size())) {
            break;
        }
        std::uint8_t reply[256] = {};
        Endpoint source;
        if (fast->RecvFrom(&source, reply, sizeof(reply), 2s) !=
            static_cast<int>(payload.size())) {
            break;
        }
        ++fast_ok;
    }
    const double fast_ms = MsSince(fast_begin);
    P2P_CHECK_MSG(fast_ok == 300,
                  ("快客户端往返=" + std::to_string(fast_ok)).c_str());
    slow_thread.join();
    P2P_CHECK_MSG(slow_sent.load() == 30,
                  ("慢客户端发送=" + std::to_string(slow_sent.load())).c_str());
    // 慢客户端 30 包 × 15ms ≈ 450ms；快客户端 300 包应在 1.5s 内完成，
    // 不能用时序断言做硬门禁（CI 慢机器会 flaky），只打印。
    std::printf("[INFO] 快客户端 300 包耗时 %.1fms（慢客户端并行 450ms+）\n", fast_ms);

    // 断连：gone 释放后继续发送，服务端应丢弃而不是串到别的 allocation。
    gone->Release();
    P2P_CHECK_MSG(WaitFor([&server] { return server.allocation_count() == 2; }),
                  "断连客户端 allocation 未回收");
    // 断连后客户端已无 allocation：本地拒绝或服务端静默丢弃都正确，关键是不能
    // 被转发给 peer、也不能影响其它 allocation（RFC 5766 §5 允许静默丢弃）。
    const std::uint64_t echo_before = echo.packets();
    const std::uint64_t forwarded_before = server.stats().packets_client_to_peer;
    const std::uint64_t dropped_before = server.stats().dropped_packets;
    int local_rejects = 0;
    for (int index = 0; index < 5; ++index) {
        if (!gone->SendTo(echo.endpoint(), payload.data(), payload.size())) {
            ++local_rejects;
        }
    }
    std::this_thread::sleep_for(100ms);
    P2P_CHECK_MSG(server.stats().packets_client_to_peer == forwarded_before,
                  "断连客户端的数据被服务端转发了");
    P2P_CHECK_MSG(echo.packets() == echo_before, "断连客户端影响到了 echo peer");
    P2P_CHECK_MSG(local_rejects > 0 || server.stats().dropped_packets > dropped_before,
                  "断连后既没有本地拒绝也没有服务端丢弃计数");
    // 快客户端仍正常。
    P2P_CHECK(fast->SendTo(echo.endpoint(), payload.data(), payload.size()));
    std::uint8_t reply[256] = {};
    Endpoint source;
    P2P_CHECK_MSG(fast->RecvFrom(&source, reply, sizeof(reply), 2s) ==
                      static_cast<int>(payload.size()),
                  "断连客户端影响了其它 allocation 的数据面");
    fast->Release();
    slow->Release();
    P2P_CHECK_MSG(WaitFor([&server] { return server.allocation_count() == 0; }), "收尾失败");
    echo.Stop();
    server.Stop();
}

}  // namespace

int main() {
    TestMillionStunCodec();
    TestRandomMalformedDatagrams();
    TestScenarioFullRelayFlow();
    TestScenarioConcurrentClients();
    TestMixedSlowAndDisconnect();
    return p2p_test::Summary("turn_rfc_stress");
}
