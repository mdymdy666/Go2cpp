/**
 * @file test_ice_punch_four_class.cpp
 * @brief T3 B 阶段四类补测：ICE 候选配对 / 随机状态机 / 三种 NAT 打洞场景 / 混合+断连。
 * @details 目标（大任务 1 极高标准）：
 *          ① 1e6：`ComputePairPriority` + `IcePairController::AddPair` 共 1,000,000 次
 *            （每 1024 次抽样校验 RFC 8445 §6.1.2.3 公式与 G/D 交换关系），
 *            再由 checklist 状态机推进 1,000,000 次事务（发送/成功/失败混合）；
 *          ② 随机：100,000 次随机 ICE 操作（注册/发送/成功/失败/选定/提名/角色冲突/
 *            checklist 推进），每 1000 步校验 5 条状态机不变量；另加 8 组随机 NAT
 *            行为序列（全锥/受限/端口受限）真实打洞；
 *          ③ ≥3 场景：全锥 NAT、端口受限 NAT、对称 NAT（降级 relay）三场景，
 *            每个场景都验证双向数据面；
 *          ④ 混合：两对并发打洞 + 一对中途关闭 + 另一对 200 包数据面不受影响，
 *            再加「对称 NAT 失败 + 正常对成功」的部分失败并发场景。
 *
 *          变异靶：`src/p2p/ice_pair.cpp` 的 `ComputePairPriority` tie 位
 *          （`g > d` 改 `g < d`）→ 本测试公式抽样红；还原后绿。
 *
 *          运行：`.build-p2p-hi/p2p_test_ice_punch_four_class`
 *
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/ice_pair.hpp"
#include "go2cpp/p2p/p2p_channel.hpp"
#include "go2cpp/p2p/signaling.hpp"
#include "go2cpp/p2p/stun_server.hpp"
#include "go2cpp/p2p/turn.hpp"
#include "mock_nat.hpp"
#include "test_support.hpp"

namespace {

using namespace std::chrono_literals;

using go2cpp::p2p::ComputePairPriority;
using go2cpp::p2p::Endpoint;
using go2cpp::p2p::IceChecklistConfig;
using go2cpp::p2p::IcePairController;
using go2cpp::p2p::IcePairSnapshot;
using go2cpp::p2p::IcePairState;
using go2cpp::p2p::IceRole;
using go2cpp::p2p::IceSwitchoverConfig;
using go2cpp::p2p::LoopbackSignaling;
using go2cpp::p2p::P2PChannel;
using go2cpp::p2p::P2PConfig;
using go2cpp::p2p::RelayServer;
using go2cpp::p2p::RelayServerConfig;
using go2cpp::p2p::StunServer;
using go2cpp::p2p::StunServerConfig;
using go2cpp::p2p::test::MockNat;
using go2cpp::p2p::test::NatBehavior;
using Clock = std::chrono::steady_clock;

constexpr int kMillion = 1000000;
constexpr int kRandomOps = 100000;

struct SignalingPair {
    std::unique_ptr<LoopbackSignaling> a;
    std::unique_ptr<LoopbackSignaling> b;

    static SignalingPair Create() {
        auto pair = LoopbackSignaling::CreatePair();
        SignalingPair result;
        result.a = std::move(pair.first);
        result.b = std::move(pair.second);
        return result;
    }
};

struct ChannelPair {
    SignalingPair signaling;
    std::unique_ptr<P2PChannel> a;
    std::unique_ptr<P2PChannel> b;

    void Close() {
        a.reset();
        b.reset();
    }
};

struct PairOptions {
    std::shared_ptr<go2cpp::p2p::DatagramTransport> transport_a;
    std::shared_ptr<go2cpp::p2p::DatagramTransport> transport_b;
    bool gather_host = false;
    Endpoint stun;
    Endpoint turn;
    std::chrono::milliseconds timeout{3000};
};

P2PConfig MakeConfig(SignalingPair* signaling, bool side_a,
                     const std::shared_ptr<go2cpp::p2p::DatagramTransport>& transport,
                     const PairOptions& options) {
    P2PConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    config.signaling = side_a ? signaling->a.get() : signaling->b.get();
    config.transport = transport;
    config.gather_host_candidates = options.gather_host;
    config.gather_loopback_candidates = true;
    config.enable_relay = options.turn.valid();
    config.turn_server = options.turn;
    if (options.stun.valid()) {
        config.stun_servers.push_back(options.stun);
    }
    config.connect_timeout = options.timeout;
    config.gather_timeout = 500ms;
    config.check_interval = 30ms;
    config.keepalive_interval = 15000ms;
    config.peer_timeout = 30000ms;
    config.ice_role = side_a ? IceRole::kControlling : IceRole::kControlled;
    config.tie_breaker = side_a ? 0x1111111111111111ULL : 0x2222222222222222ULL;
    config.auto_exchange_candidates = true;
    return config;
}

bool ConnectPair(ChannelPair* pair, const PairOptions& options, std::chrono::milliseconds timeout) {
    pair->signaling = SignalingPair::Create();
    pair->a = std::make_unique<P2PChannel>(
        MakeConfig(&pair->signaling, true, options.transport_a, options));
    pair->b = std::make_unique<P2PChannel>(
        MakeConfig(&pair->signaling, false, options.transport_b, options));
    pair->a->GatherCandidates();
    pair->b->GatherCandidates();

    std::atomic<bool> ok_a{false};
    std::atomic<bool> ok_b{false};
    std::thread thread_a([&]() { ok_a.store(pair->a->Connect(timeout)); });
    std::thread thread_b([&]() { ok_b.store(pair->b->Connect(timeout)); });
    thread_a.join();
    thread_b.join();
    return ok_a.load() && ok_b.load();
}

bool SendRecv(P2PChannel* from, P2PChannel* to, const std::string& message,
              std::chrono::milliseconds timeout) {
    if (!from->Send(message.data(), message.size())) {
        return false;
    }
    std::string buffer(message.size() + 1, '\0');
    const std::size_t received = to->Recv(buffer.data(), buffer.size(), timeout);
    return received == message.size() &&
           std::memcmp(buffer.data(), message.data(), message.size()) == 0;
}

/// 一次真实打洞（本机回环 + 用户态 NAT）；返回是否连通。不在此断言「必须成功」。
bool PunchOnce(NatBehavior behavior_a, NatBehavior behavior_b,
               std::chrono::milliseconds timeout, bool* relayed) {
    MockNat nat_a(behavior_a);
    MockNat nat_b(behavior_b);
    std::string error;
    if (!nat_a.Start(&error) || !nat_b.Start(&error)) {
        std::fprintf(stderr, "[FAIL] MockNat.Start: %s\n", error.c_str());
        return false;
    }
    auto transport_a = nat_a.CreateClientTransport(&error);
    auto transport_b = nat_b.CreateClientTransport(&error);
    if (!transport_a || !transport_b) {
        std::fprintf(stderr, "[FAIL] CreateClientTransport: %s\n", error.c_str());
        return false;
    }
    StunServerConfig server_config;
    server_config.primary = Endpoint::Loopback(0);
    StunServer stun(server_config);
    if (!stun.Start(&error)) {
        std::fprintf(stderr, "[FAIL] StunServer.Start: %s\n", error.c_str());
        return false;
    }

    ChannelPair pair;
    PairOptions options;
    options.transport_a = transport_a;
    options.transport_b = transport_b;
    options.gather_host = false;
    options.stun = stun.primary_endpoint();
    options.timeout = timeout;
    const bool connected = ConnectPair(&pair, options, timeout);
    if (connected) {
        if (relayed != nullptr) {
            *relayed = pair.a->IsRelayed() || pair.b->IsRelayed();
        }
        P2P_CHECK_MSG(SendRecv(pair.a.get(), pair.b.get(), "punch-a2b", 1000ms),
                      ("打洞后 A->B 数据面失败: " + pair.a->LastError()).c_str());
        P2P_CHECK_MSG(SendRecv(pair.b.get(), pair.a.get(), "punch-b2a", 1000ms),
                      ("打洞后 B->A 数据面失败: " + pair.b->LastError()).c_str());
    }
    pair.Close();
    stun.Stop();
    nat_a.Stop();
    nat_b.Stop();
    return connected;
}

/// 对称 NAT + relay 降级场景。
bool PunchWithRelay(NatBehavior behavior_a, NatBehavior behavior_b,
                    std::chrono::milliseconds timeout) {
    MockNat nat_a(behavior_a);
    MockNat nat_b(behavior_b);
    std::string error;
    if (!nat_a.Start(&error) || !nat_b.Start(&error)) {
        return false;
    }
    auto transport_a = nat_a.CreateClientTransport(&error);
    auto transport_b = nat_b.CreateClientTransport(&error);
    if (!transport_a || !transport_b) {
        return false;
    }
    StunServerConfig stun_config;
    stun_config.primary = Endpoint::Loopback(0);
    StunServer stun(stun_config);
    if (!stun.Start(&error)) {
        return false;
    }
    RelayServerConfig relay_config;
    relay_config.bind_endpoint = Endpoint::Loopback(0);
    RelayServer relay(relay_config);
    if (!relay.Start(&error)) {
        return false;
    }

    ChannelPair pair;
    PairOptions options;
    options.transport_a = transport_a;
    options.transport_b = transport_b;
    options.gather_host = false;
    options.stun = stun.primary_endpoint();
    options.turn = relay.listen_endpoint();
    options.timeout = timeout;
    const bool connected = ConnectPair(&pair, options, timeout);
    if (connected) {
        P2P_CHECK(pair.a->IsRelayed());
        P2P_CHECK(pair.b->IsRelayed());
        P2P_CHECK_MSG(SendRecv(pair.a.get(), pair.b.get(), "relay-a2b", 1500ms),
                      "对称 NAT 降级后 A->B 失败");
        P2P_CHECK_MSG(SendRecv(pair.b.get(), pair.a.get(), "relay-b2a", 1500ms),
                      "对称 NAT 降级后 B->A 失败");
    }
    pair.Close();
    relay.Stop();
    stun.Stop();
    nat_a.Stop();
    nat_b.Stop();
    return connected;
}

/// ① 1e6：候选配对 + checklist 事务。
void TestMillionCandidatePairing() {
    std::printf("[INFO] === 1. 1e6 候选配对 / checklist 事务 ===\n");
    std::mt19937_64 rng(0x1CE20261128ULL);
    IceSwitchoverConfig config;
    IcePairController ice(config);
    const Clock::time_point begin = Clock::now();
    std::uint64_t formula_checks = 0;
    for (int index = 0; index < kMillion; ++index) {
        const std::uint32_t g = static_cast<std::uint32_t>(rng());
        const std::uint32_t d = static_cast<std::uint32_t>(rng());
        const std::uint64_t priority = ComputePairPriority(g, d);
        if ((index % 1024) == 0) {
            const std::uint64_t min_priority = std::min<std::uint64_t>(g, d);
            const std::uint64_t max_priority = std::max<std::uint64_t>(g, d);
            const std::uint64_t expected = (min_priority << 32U) + 2ULL * max_priority +
                                           (g > d ? 1ULL : 0ULL);
            P2P_CHECK(priority == expected);
            // G/D 交换只差 tie 位，且严格大于时为 1。
            const std::uint64_t swapped = ComputePairPriority(d, g);
            const std::uint64_t swapped_expected = (min_priority << 32U) +
                                                   2ULL * max_priority +
                                                   (d > g ? 1ULL : 0ULL);
            P2P_CHECK(swapped == swapped_expected);
            P2P_CHECK((priority ^ swapped) == (g == d ? 0ULL : 1ULL));
            ++formula_checks;
        }
        if (ice.size() >= ice.config().max_pairs) {
            ice.Clear();
        }
        const std::uint16_t local_port = static_cast<std::uint16_t>(20000 + (index % 1000));
        const std::uint16_t remote_port = static_cast<std::uint16_t>(30000 + (index % 1000));
        (void)ice.AddPair(Endpoint::Loopback(local_port), Endpoint::Loopback(remote_port),
                          g, d);
    }
    const double add_ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    P2P_CHECK(formula_checks == 977);

    IceSwitchoverConfig checklist_config;
    checklist_config.max_pairs = 8;
    checklist_config.checklist.enabled = true;
    checklist_config.checklist.max_in_progress = 8;
    checklist_config.checklist.max_transactions = 1000000;
    checklist_config.checklist.pacing_interval = std::chrono::milliseconds(0);
    checklist_config.checklist.prune_lower_priority = false;
    IcePairController checklist(checklist_config);
    auto refill = [&checklist]() {
        checklist.Clear();
        for (int pair_index = 0; pair_index < 8; ++pair_index) {
            (void)checklist.AddPair(
                Endpoint::Loopback(static_cast<std::uint16_t>(21000 + pair_index)),
                Endpoint::Loopback(static_cast<std::uint16_t>(31000 + pair_index)),
                static_cast<std::uint32_t>(1200 + pair_index),
                static_cast<std::uint32_t>(900 + pair_index));
        }
        checklist.ActivateChecklist();
    };
    refill();
    std::int64_t now_ns = 1;
    std::uint64_t transactions = 0;
    std::uint64_t successes = 0;
    const Clock::time_point checklist_begin = Clock::now();
    for (int index = 0; index < kMillion; ++index) {
        std::optional<Endpoint> next = checklist.NextChecklistCheck(now_ns);
        if (!next.has_value()) {
            refill();
            next = checklist.NextChecklistCheck(now_ns);
        }
        if (!next.has_value()) {
            continue;
        }
        checklist.OnCheckSent(*next, now_ns);
        if ((index % 3) != 0) {
            checklist.OnCheckSucceeded(*next, now_ns, 0.5);
            ++successes;
        } else {
            checklist.OnCheckFailed(*next, now_ns);
        }
        ++transactions;
        now_ns += 1;
    }
    const double checklist_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - checklist_begin).count();
    P2P_CHECK_MSG(transactions == kMillion,
                  ("checklist 事务数=" + std::to_string(transactions)).c_str());
    P2P_CHECK(successes > 600000);
    P2P_CHECK_MSG(checklist.size() == 8, "checklist 收尾 pair 数不为 8");
    std::printf("[INFO] 1e6 AddPair=%.1fms checklist=%.1fms 事务=%llu 成功=%llu\n", add_ms,
                checklist_ms, static_cast<unsigned long long>(transactions),
                static_cast<unsigned long long>(successes));
}

/// ② 随机：1e5 次随机操作 + 不变量。
void TestRandomIceStateMachine() {
    std::printf("[INFO] === 2. 1e5 随机 ICE 操作 ===\n");
    std::mt19937_64 rng(0x5EED20261128ULL);
    IceSwitchoverConfig config;
    config.checklist.enabled = true;
    config.checklist.max_in_progress = 4;
    config.checklist.max_transactions = 8;
    config.checklist.pacing_interval = std::chrono::milliseconds(0);
    config.max_pairs = 32;
    IcePairController ice(config);
    std::vector<Endpoint> pool;
    for (int index = 0; index < 12; ++index) {
        pool.push_back(Endpoint::Loopback(static_cast<std::uint16_t>(22000 + index)));
    }
    std::int64_t now_ns = 1;
    std::uint64_t ops = 0;
    std::uint64_t invariants = 0;
    for (int index = 0; index < kRandomOps; ++index) {
        const Endpoint& target = pool[static_cast<std::size_t>(rng() % pool.size())];
        switch (static_cast<int>(rng() % 10U)) {
            case 0:
                (void)ice.AddPair(Endpoint::Loopback(0), target, rng() % 2000U,
                                  rng() % 2000U);
                break;
            case 1:
                ice.OnCheckSent(target, now_ns);
                break;
            case 2:
                ice.OnCheckSucceeded(target, now_ns, 0.1 + (rng() % 100) / 100.0);
                break;
            case 3:
                ice.OnCheckFailed(target, now_ns);
                break;
            case 4:
                (void)ice.Select(target, now_ns);
                break;
            case 5: {
                const auto event = ice.Evaluate(now_ns);
                P2P_CHECK(event.decision <= go2cpp::p2p::IceSwitchDecision::kNoCandidate);
                break;
            }
            case 6: {
                const auto event = ice.EvaluateNomination(now_ns);
                P2P_CHECK(event.decision <= go2cpp::p2p::IceNominationDecision::kNotControlling);
                break;
            }
            case 7:
                (void)ice.OnUseCandidate(target, now_ns);
                break;
            case 8:
                (void)ice.NextChecklistCheck(now_ns);
                break;
            default:
                ice.ActivateChecklist();
                break;
        }
        ++ops;
        now_ns += 1;
        if ((index % 1000) == 0) {
            const std::vector<IcePairSnapshot> snapshot = ice.Snapshot(now_ns);
            int selected = 0;
            for (const IcePairSnapshot& pair : snapshot) {
                if (pair.selected) {
                    ++selected;
                }
                if (pair.writable) {
                    P2P_CHECK(pair.state == IcePairState::kSucceeded ||
                              pair.state == IcePairState::kNominated ||
                              pair.state == IcePairState::kSelected);
                }
                if (pair.nominated) {
                    P2P_CHECK(pair.writable);
                }
                if (pair.selected) {
                    P2P_CHECK(pair.selected_since_ns != 0);
                }
            }
            P2P_CHECK(selected <= 1);
            ++invariants;
        }
    }
    P2P_CHECK(ops == kRandomOps);
    P2P_CHECK(invariants == 100);

    // 随机 NAT 行为序列（全锥/受限/端口受限）真实打洞：8 组必须全部成功。
    const NatBehavior behaviors[3] = {NatBehavior::kFullCone, NatBehavior::kRestricted,
                                      NatBehavior::kPortRestricted};
    int punched = 0;
    for (int trial = 0; trial < 8; ++trial) {
        const NatBehavior a = behaviors[rng() % 3U];
        const NatBehavior b = behaviors[rng() % 3U];
        bool relayed = true;
        const bool connected = PunchOnce(a, b, 3000ms, &relayed);
        P2P_CHECK_MSG(connected, (std::string("随机 NAT 打洞失败: ") +
                                  go2cpp::p2p::test::NatBehaviorName(a) + " x " +
                                  go2cpp::p2p::test::NatBehaviorName(b))
                                     .c_str());
        if (connected) {
            P2P_CHECK(!relayed);
            ++punched;
        }
    }
    P2P_CHECK(punched == 8);
}

/// ③ 三场景：全锥 / 端口受限 / 对称（relay 回退）。
void TestScenarios() {
    std::printf("[INFO] === 3. 场景：全锥 / 端口受限 / 对称 ===\n");
    bool relayed = true;
    P2P_CHECK_MSG(PunchOnce(NatBehavior::kFullCone, NatBehavior::kFullCone, 3000ms, &relayed),
                  "全锥 NAT 打洞失败");
    P2P_CHECK(!relayed);
    relayed = true;
    P2P_CHECK_MSG(
        PunchOnce(NatBehavior::kPortRestricted, NatBehavior::kPortRestricted, 3000ms, &relayed),
        "端口受限 NAT 打洞失败");
    P2P_CHECK(!relayed);
    P2P_CHECK_MSG(PunchWithRelay(NatBehavior::kSymmetric, NatBehavior::kSymmetric, 3000ms),
                  "对称 NAT 降级 relay 失败");
    std::printf("[INFO] 三场景通过（全锥/端口受限直连，对称走 relay）\n");
}

/// ④ 混合：两对并发 + 中途关闭 + 部分失败（对称无 relay）。
void TestMixedConcurrentPunch() {
    std::printf("[INFO] === 4. 混合并发打洞 + 断连 ===\n");
    struct Side {
        MockNat nat_a;
        MockNat nat_b;
        std::unique_ptr<StunServer> stun;
        std::shared_ptr<go2cpp::p2p::DatagramTransport> ta;
        std::shared_ptr<go2cpp::p2p::DatagramTransport> tb;
        ChannelPair pair;
        bool connected = false;
        Side(NatBehavior a, NatBehavior b) : nat_a(a), nat_b(b) {}
    };

    auto setup = [](Side* side) {
        std::string error;
        P2P_CHECK_MSG(side->nat_a.Start(&error), error.c_str());
        P2P_CHECK_MSG(side->nat_b.Start(&error), error.c_str());
        side->ta = side->nat_a.CreateClientTransport(&error);
        side->tb = side->nat_b.CreateClientTransport(&error);
        P2P_CHECK(side->ta != nullptr && side->tb != nullptr);
        StunServerConfig config;
        config.primary = Endpoint::Loopback(0);
        side->stun = std::make_unique<StunServer>(config);
        P2P_CHECK_MSG(side->stun->Start(&error), error.c_str());
    };

    Side full(NatBehavior::kFullCone, NatBehavior::kFullCone);
    Side restricted(NatBehavior::kPortRestricted, NatBehavior::kPortRestricted);
    setup(&full);
    setup(&restricted);
    PairOptions options_a;
    options_a.transport_a = full.ta;
    options_a.transport_b = full.tb;
    options_a.stun = full.stun->primary_endpoint();
    options_a.timeout = 3000ms;
    PairOptions options_b;
    options_b.transport_a = restricted.ta;
    options_b.transport_b = restricted.tb;
    options_b.stun = restricted.stun->primary_endpoint();
    options_b.timeout = 3000ms;

    std::thread thread_a([&] { full.connected = ConnectPair(&full.pair, options_a, 3000ms); });
    std::thread thread_b(
        [&] { restricted.connected = ConnectPair(&restricted.pair, options_b, 3000ms); });
    thread_a.join();
    thread_b.join();
    P2P_CHECK_MSG(full.connected, "并发第一对打洞失败");
    P2P_CHECK_MSG(restricted.connected, "并发第二对打洞失败");

    // 第二对在 50 包后关闭；第一对继续 200 包双向数据面。
    std::atomic<int> closed_sent{0};
    std::thread closer([&] {
        std::vector<std::uint8_t> payload(64, 0x33);
        for (int index = 0; index < 50 && restricted.connected; ++index) {
            if (restricted.pair.a->Send(payload.data(), payload.size())) {
                ++closed_sent;
            }
        }
        restricted.pair.Close();
    });
    int ok = 0;
    for (int index = 0; index < 200; ++index) {
        if (SendRecv(full.pair.a.get(), full.pair.b.get(), "mixed-a2b", 1000ms) &&
            SendRecv(full.pair.b.get(), full.pair.a.get(), "mixed-b2a", 1000ms)) {
            ++ok;
        }
    }
    closer.join();
    P2P_CHECK_MSG(ok == 200, ("并发关闭期间第一对往返=" + std::to_string(ok)).c_str());
    P2P_CHECK(closed_sent.load() > 0);

    // 部分失败：对称 NAT 无 relay 必须连接失败，同时正常对仍可收发。
    Side symmetric(NatBehavior::kSymmetric, NatBehavior::kSymmetric);
    setup(&symmetric);
    PairOptions options_c;
    options_c.transport_a = symmetric.ta;
    options_c.transport_b = symmetric.tb;
    options_c.stun = symmetric.stun->primary_endpoint();
    options_c.timeout = 1200ms;
    std::atomic<bool> symmetric_ok{true};
    std::thread failing([&] {
        symmetric_ok.store(ConnectPair(&symmetric.pair, options_c, 1200ms));
    });
    const bool still_ok =
        SendRecv(full.pair.a.get(), full.pair.b.get(), "mixed-still-alive", 1500ms);
    failing.join();
    P2P_CHECK_MSG(!symmetric_ok.load(), "对称 NAT 无 relay 却打洞成功（预期失败）");
    P2P_CHECK_MSG(still_ok, "部分失败期间正常对数据面中断");
    symmetric.pair.Close();

    full.pair.Close();
    restricted.pair.Close();
    full.stun->Stop();
    restricted.stun->Stop();
    symmetric.stun->Stop();
    full.nat_a.Stop();
    full.nat_b.Stop();
    restricted.nat_a.Stop();
    restricted.nat_b.Stop();
    symmetric.nat_a.Stop();
    symmetric.nat_b.Stop();
}

}  // namespace

int main() {
    TestMillionCandidatePairing();
    TestRandomIceStateMachine();
    TestScenarios();
    TestMixedConcurrentPunch();
    return p2p_test::Summary("ice_punch_four_class");
}
