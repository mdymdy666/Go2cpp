/**
 * @file test_ice_switchover.cpp
 * @brief 候选对热切换（连接迁移）测试：切换、回切、冷却期与在线验证。
 * @details 场景覆盖（纯逻辑层用注入时钟驱动，纳秒精度、无 flake）：
 *          1. 当前选定对停止收包 → 切到最优可写对（断言选定对变了、代数 +1）；
 *          2. 原对恢复 → 默认**不回切**（避免抖动）；
 *          3. 显式打开 `allow_switch_back` → 回切到优先级更高的旧对；
 *          4. 切换冷却期 → 冷期内只报告 `kCooldownBlocked`，不反复切；
 *          5. 没有可写备用对 → `kNoCandidate`，保持当前对不断链；
 *          6. 探测调度：间隔与失败对降频；
 *          7. 快照/查询 API（writable、receiving、排序、RTT）；
 *          8. 真实双通道在线验证：切断当前路径的入向收包 → 触发热切换，
 *             断言 `SessionId()` 不变、`state()` 仍是 kConnected、出向仍可达；
 *          9. 本地地址变化（换网卡/IP）→ 重建 socket：会话不变、候选对换本地
 *             端点、端口沿用、1.5s 内双向恢复；
 *          10. 新地址绑不上 → 回滚：SessionId/状态/端口不变且旧路径仍可用。
 *
 *          运行：`.build-p2p-ice/p2p_test_ice_switchover`
 * @author go2cpp contributors
 * @date 2026-11-08
 * @copyright MIT License
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/ice_pair.hpp"
#include "go2cpp/p2p/p2p_channel.hpp"
#include "go2cpp/p2p/signaling.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "test_ice_g10.hpp"
#include "test_support.hpp"

namespace {

using namespace std::chrono_literals;

using go2cpp::p2p::Candidate;
using go2cpp::p2p::CandidateType;
using go2cpp::p2p::DatagramTransport;
using go2cpp::p2p::Endpoint;
using go2cpp::p2p::IcePairController;
using go2cpp::p2p::IcePairSnapshot;
using go2cpp::p2p::IcePairState;
using go2cpp::p2p::IceSwitchDecision;
using go2cpp::p2p::IceSwitchDecisionName;
using go2cpp::p2p::IceSwitchEvent;
using go2cpp::p2p::IceSwitchoverConfig;
using go2cpp::p2p::LoopbackSignaling;
using go2cpp::p2p::P2PChannel;
using go2cpp::p2p::P2PConfig;
using go2cpp::p2p::P2PState;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;
using Clock = std::chrono::steady_clock;

/// 1 毫秒对应的纳秒数（测试里的时间轴单位）。
constexpr std::int64_t kMs = 1000 * 1000;
/// 时间轴起点：0 在控制器里是「从未」哨兵，测试必须避开。
constexpr std::int64_t kT0 = 1 * kMs;

Endpoint MakeEndpoint(std::uint16_t port) {
    const auto parsed = Endpoint::Parse("127.0.0.1:" + std::to_string(port));
    return parsed.has_value() ? *parsed : Endpoint();
}

/// 选定对远端；未选定时返回无效端点（让断言自然失败而不是解空 optional）。
Endpoint SelectedRemote(const IcePairController& ice, std::int64_t now_ns) {
    const auto selected = ice.Selected(now_ns);
    return selected.has_value() ? selected->remote : Endpoint();
}

/// 某条对的快照；不存在时返回默认快照（writable/receiving 均为 false）。
IcePairSnapshot SnapshotOf(const IcePairController& ice, const Endpoint& remote,
                           std::int64_t now_ns) {
    const auto pair = ice.Pair(remote, now_ns);
    return pair.has_value() ? *pair : IcePairSnapshot();
}

/// 填充「三对都可写、high 被选定」的控制器状态（控制器不可拷贝，故用输出参数）。
void FillThreePairController(IcePairController* ice, Endpoint* high, Endpoint* middle,
                             Endpoint* low) {
    *high = MakeEndpoint(10001);
    *middle = MakeEndpoint(10002);
    *low = MakeEndpoint(10003);
    const Endpoint local = MakeEndpoint(9000);
    (void)ice->AddPair(local, *high, 900);
    (void)ice->AddPair(local, *middle, 800);
    (void)ice->AddPair(local, *low, 700);
    ice->OnCheckSucceeded(*high, kT0);
    ice->OnCheckSucceeded(*middle, kT0);
    ice->OnCheckSucceeded(*low, kT0);
    (void)ice->Select(*high, kT0);
}

std::string DecisionText(const IceSwitchEvent& event) {
    return std::string(IceSwitchDecisionName(event.decision)) + "（" + event.reason + "）";
}

/// 场景 1：当前对停止收包超过阈值 → 切到最优可写对。
void TestSwitchOnReceiveTimeout() {
    IceSwitchoverConfig config;  // no_receive_timeout=1s，默认不回切
    Endpoint high;
    Endpoint middle;
    Endpoint low;
    IcePairController ice(config);
    FillThreePairController(&ice, &high, &middle, &low);

    P2P_CHECK(ice.size() == 3);
    P2P_CHECK(ice.generation() == 0);

    // 重复注册同一 (local, remote) 必须是幂等失败。
    P2P_CHECK(!ice.AddPair(MakeEndpoint(9000), high, 900));
    P2P_CHECK(ice.size() == 3);

    const IcePairSnapshot selected = SnapshotOf(ice, high, kT0);
    P2P_CHECK(selected.remote == high);
    P2P_CHECK(selected.writable);
    P2P_CHECK(selected.receiving);
    P2P_CHECK(selected.selected);
    P2P_CHECK(SelectedRemote(ice, kT0) == high);

    // 阈值内：判定仍在收，不切换。
    IceSwitchEvent event = ice.Evaluate(kT0 + 500 * kMs);
    P2P_CHECK(event.decision == IceSwitchDecision::kNone);
    P2P_CHECK(ice.generation() == 0);
    P2P_CHECK(SnapshotOf(ice, high, kT0 + 500 * kMs).receiving);

    // 超过 1s 没有任何包 → 切到优先级最高的可写对（middle）。
    P2P_CHECK(!SnapshotOf(ice, high, kT0 + 1500 * kMs).receiving);
    event = ice.Evaluate(kT0 + 1500 * kMs);
    P2P_CHECK_MSG(event.decision == IceSwitchDecision::kSwitch,
                  ("期望 switch，实际 " + DecisionText(event)).c_str());
    P2P_CHECK(event.from == high);
    P2P_CHECK(event.to == middle);
    P2P_CHECK(event.generation == 1);
    P2P_CHECK(ice.generation() == 1);
    P2P_CHECK(SelectedRemote(ice, kT0 + 1500 * kMs) == middle);
    P2P_CHECK(SnapshotOf(ice, middle, kT0 + 1500 * kMs).selected);
    P2P_CHECK(!SnapshotOf(ice, high, kT0 + 1500 * kMs).selected);

    // 新对有宽限期：紧接着再评估不能立刻又切走。
    const IceSwitchEvent again = ice.Evaluate(kT0 + 1600 * kMs);
    P2P_CHECK(again.decision == IceSwitchDecision::kNone);
    P2P_CHECK(ice.generation() == 1);
}

/// 场景 2：原对恢复后，默认不回切。
void TestNoSwitchBackByDefault() {
    IceSwitchoverConfig config;
    P2P_CHECK_MSG(!config.allow_switch_back, "默认必须是「不回切」");
    Endpoint high;
    Endpoint middle;
    Endpoint low;
    IcePairController ice(config);
    FillThreePairController(&ice, &high, &middle, &low);

    const std::int64_t switch_at = kT0 + 1500 * kMs;
    const IceSwitchEvent switched = ice.Evaluate(switch_at);
    P2P_CHECK(switched.decision == IceSwitchDecision::kSwitch);
    P2P_CHECK(switched.to == middle);

    // 原对（high，优先级更高）恢复：既 writable 又 receiving。
    const std::int64_t recovered_at = switch_at + 4100 * kMs;
    ice.OnCheckSucceeded(high, recovered_at);
    ice.OnPacketReceived(middle, recovered_at);  // 当前对仍然健康
    P2P_CHECK(SnapshotOf(ice, high, recovered_at + 100 * kMs).writable);
    P2P_CHECK(SnapshotOf(ice, high, recovered_at + 100 * kMs).receiving);

    // 冷却期早已过去（4.1s > 2s），但默认不允许回切 → 必须保持 middle。
    const IceSwitchEvent event = ice.Evaluate(recovered_at + 100 * kMs);
    P2P_CHECK_MSG(event.decision == IceSwitchDecision::kNone,
                  ("默认不回切，实际 " + DecisionText(event)).c_str());
    P2P_CHECK(ice.generation() == 1);
    P2P_CHECK(SelectedRemote(ice, recovered_at + 100 * kMs) == middle);
}

/// 场景 3：显式允许回切 → 原对恢复且更优时切回去。
void TestSwitchBackWhenEnabled() {
    IceSwitchoverConfig config;
    config.allow_switch_back = true;
    Endpoint high;
    Endpoint middle;
    Endpoint low;
    IcePairController ice(config);
    FillThreePairController(&ice, &high, &middle, &low);

    const std::int64_t switch_at = kT0 + 1500 * kMs;
    P2P_CHECK(ice.Evaluate(switch_at).decision == IceSwitchDecision::kSwitch);
    P2P_CHECK(ice.generation() == 1);

    const std::int64_t recovered_at = switch_at + 4100 * kMs;
    ice.OnCheckSucceeded(high, recovered_at);
    ice.OnPacketReceived(middle, recovered_at);
    const IceSwitchEvent event = ice.Evaluate(recovered_at + 100 * kMs);
    P2P_CHECK_MSG(event.decision == IceSwitchDecision::kSwitchBack,
                  ("期望 switch-back，实际 " + DecisionText(event)).c_str());
    P2P_CHECK(event.to == high);
    P2P_CHECK(event.generation == 2);
    P2P_CHECK(SelectedRemote(ice, recovered_at + 100 * kMs) == high);
    P2P_CHECK(ice.generation() == 2);
}

/// 场景 4：冷却期内不反复切换。
void TestSwitchCooldown() {
    IceSwitchoverConfig config;
    config.no_receive_timeout = 100ms;
    config.switch_cooldown = 5000ms;
    Endpoint high;
    Endpoint middle;
    Endpoint low;
    IcePairController ice(config);
    FillThreePairController(&ice, &high, &middle, &low);

    // 第一次切换：high 超过 100ms 没收到包。
    const std::int64_t switch_at = kT0 + 200 * kMs;
    const IceSwitchEvent first = ice.Evaluate(switch_at);
    P2P_CHECK(first.decision == IceSwitchDecision::kSwitch);
    P2P_CHECK(first.to == middle);
    P2P_CHECK(ice.generation() == 1);

    // 切换瞬间新对还没收过包，但宽限期保证不会立刻再切。
    P2P_CHECK(ice.Evaluate(switch_at + 50 * kMs).decision == IceSwitchDecision::kNone);
    P2P_CHECK(ice.generation() == 1);

    // 冷期内且当前对也失效 → 只能报告冷却期阻塞，选定对不许变。
    const IceSwitchEvent blocked = ice.Evaluate(switch_at + 200 * kMs);
    P2P_CHECK_MSG(blocked.decision == IceSwitchDecision::kCooldownBlocked,
                  ("期望 cooldown-blocked，实际 " + DecisionText(blocked)).c_str());
    P2P_CHECK(SelectedRemote(ice, switch_at + 200 * kMs) == middle);
    P2P_CHECK(ice.generation() == 1);

    // 同一冷期内反复评估：仍然不切（防抖动）。
    for (int round = 1; round <= 5; ++round) {
        const IceSwitchEvent repeated = ice.Evaluate(switch_at + 200 * kMs * round);
        P2P_CHECK(repeated.decision == IceSwitchDecision::kCooldownBlocked);
        P2P_CHECK(ice.generation() == 1);
    }

    // 冷期（5s）过后才允许切回 high。
    const IceSwitchEvent after_cooldown = ice.Evaluate(switch_at + 5100 * kMs);
    P2P_CHECK(after_cooldown.decision == IceSwitchDecision::kSwitch);
    P2P_CHECK(after_cooldown.to == high);
    P2P_CHECK(ice.generation() == 2);
}

/// 场景 5：当前对已死但没有可写备用对 → 保持不动（不断链）。
void TestNoCandidateKeepsCurrent() {
    IceSwitchoverConfig config;
    config.no_receive_timeout = 100ms;
    IcePairController ice(config);
    const Endpoint local = MakeEndpoint(9000);
    const Endpoint only = MakeEndpoint(10001);
    (void)ice.AddPair(local, only, 900);
    ice.OnCheckSucceeded(only, kT0);
    (void)ice.Select(only, kT0);

    const IceSwitchEvent event = ice.Evaluate(kT0 + 500 * kMs);
    P2P_CHECK(event.decision == IceSwitchDecision::kNoCandidate);
    P2P_CHECK(SelectedRemote(ice, kT0 + 500 * kMs) == only);
    P2P_CHECK(ice.generation() == 0);

    // 关闭功能时任何评估都不产生动作。
    IceSwitchoverConfig disabled;
    disabled.enabled = false;
    IcePairController off(disabled);
    (void)off.AddPair(local, only, 900);
    off.OnCheckSucceeded(only, kT0);
    (void)off.Select(only, kT0);
    const IceSwitchEvent none = off.Evaluate(kT0 + 100 * kMs);
    P2P_CHECK(none.decision == IceSwitchDecision::kNone);
    P2P_CHECK(off.generation() == 0);
}

/// 场景 6：探测调度（间隔 + 失败对降频）。
void TestProbeScheduling() {
    IceSwitchoverConfig config;
    config.probe_interval = 500ms;
    config.max_check_failures = 3;
    config.failed_probe_backoff = 2;
    IcePairController ice(config);
    const Endpoint local = MakeEndpoint(9000);
    const Endpoint high = MakeEndpoint(10001);
    const Endpoint middle = MakeEndpoint(10002);
    const Endpoint low = MakeEndpoint(10003);
    (void)ice.AddPair(local, high, 900);
    (void)ice.AddPair(local, middle, 800);
    (void)ice.AddPair(local, low, 700);
    // 只有 high/middle 成功过；low 从未成功，用来验证「连续失败 → 降频」。
    // 成功过的对不会因为单次失败降级（见 OnCheckFailed 的注释），所以这里
    // 不能复用「三对都成功」的脚手架。
    ice.OnCheckSucceeded(high, kT0);
    ice.OnCheckSucceeded(middle, kT0);
    (void)ice.Select(high, kT0);

    // 从未探测过 → 立刻全部放行（连接后第一轮就刷新所有对）。
    std::vector<Endpoint> due = ice.DueProbeTargets(kT0);
    P2P_CHECK(due.size() == 3);
    P2P_CHECK(due.front() == high);  // 按优先级降序
    for (const Endpoint& target : due) {
        ice.OnCheckSent(target, kT0);
    }
    P2P_CHECK(ice.DueProbeTargets(kT0 + 400 * kMs).empty());
    P2P_CHECK(ice.DueProbeTargets(kT0 + 500 * kMs).size() == 3);

    // low 连续失败 3 次 → failed → 探测间隔翻倍。
    for (int round = 0; round < 3; ++round) {
        ice.OnCheckFailed(low, kT0 + 500 * kMs);
    }
    P2P_CHECK(SnapshotOf(ice, low, kT0 + 500 * kMs).state == IcePairState::kFailed);
    P2P_CHECK(SnapshotOf(ice, low, kT0 + 500 * kMs).checks_failed == 3);
    P2P_CHECK(!SnapshotOf(ice, low, kT0 + 500 * kMs).writable);
    // 500ms 时 high/middle 到期（500ms 间隔），failed 的 low 未到期（1000ms），
    // 这就是「失败对降频」的直接证据。
    const std::vector<Endpoint> at_500 = ice.DueProbeTargets(kT0 + 500 * kMs);
    P2P_CHECK(at_500.size() == 2);
    P2P_CHECK(std::find(at_500.begin(), at_500.end(), low) == at_500.end());
    for (const Endpoint& target : at_500) {
        ice.OnCheckSent(target, kT0 + 500 * kMs);
    }
    // 1000ms 时 low 的降频窗口也到了，重新进入探测集合。
    const std::vector<Endpoint> at_1000 = ice.DueProbeTargets(kT0 + 1000 * kMs);
    P2P_CHECK(at_1000.size() == 3);
    P2P_CHECK(std::find(at_1000.begin(), at_1000.end(), low) != at_1000.end());
}

/// 场景 7：快照与查询 API。
void TestSnapshotAndQueries() {
    IceSwitchoverConfig config;
    Endpoint high;
    Endpoint middle;
    Endpoint low;
    IcePairController ice(config);
    FillThreePairController(&ice, &high, &middle, &low);

    const std::vector<IcePairSnapshot> snapshot = ice.Snapshot(kT0);
    P2P_CHECK(snapshot.size() == 3);
    P2P_CHECK(snapshot[0].remote == high);
    P2P_CHECK(snapshot[1].remote == middle);
    P2P_CHECK(snapshot[2].remote == low);
    P2P_CHECK(snapshot[0].priority > snapshot[1].priority);
    P2P_CHECK(ice.IsWritable(high));
    P2P_CHECK(!ice.IsWritable(MakeEndpoint(12345)));
    P2P_CHECK(ice.IsKnownPair(high));
    P2P_CHECK(!ice.IsKnownPair(MakeEndpoint(12345)));
    P2P_CHECK(ice.HasPair(low));
    P2P_CHECK(!ice.HasPair(MakeEndpoint(12345)));
    P2P_CHECK(SnapshotOf(ice, high, kT0).checks_succeeded == 1);
    P2P_CHECK(ice.Pair(MakeEndpoint(12345), kT0) == std::nullopt);
    P2P_CHECK(ice.config().switch_cooldown == config.switch_cooldown);
    P2P_CHECK(ice.config().no_receive_timeout == config.no_receive_timeout);

    // 收包会刷新 receiving；带 RTT 的成功检查走 EWMA。
    P2P_CHECK(SnapshotOf(ice, low, kT0 + 900 * kMs).receiving);
    ice.OnCheckSucceeded(middle, kT0 + 100 * kMs, 20.0);
    P2P_CHECK(SnapshotOf(ice, middle, kT0 + 100 * kMs).rtt_ms == 20.0);
    ice.OnCheckSucceeded(middle, kT0 + 200 * kMs, 30.0);
    const double expected = 20.0 * 0.8 + 30.0 * 0.2;
    const double actual = SnapshotOf(ice, middle, kT0 + 200 * kMs).rtt_ms;
    P2P_CHECK(actual > expected - 0.001 && actual < expected + 0.001);

    // Clear 后不再有选定对，评估恒为 none。
    ice.Clear();
    P2P_CHECK(ice.size() == 0);
    P2P_CHECK(ice.Pair(high, kT0) == std::nullopt);
    P2P_CHECK(ice.DueProbeTargets(kT0).empty());
    P2P_CHECK(ice.Evaluate(kT0).decision == IceSwitchDecision::kNone);
    // generation 不因 Clear 归零（它是本连接内的单调计数）。
    P2P_CHECK(ice.generation() == 0);
}

/**
 * @brief 可按源地址丢弃入站包的传输包装（模拟「当前路径停止收包」）。
 * @details 只影响 `RecvFrom`：`SendTo` 原样转发。丢弃后用 0 超时立刻读下一个，
 *          避免「一次超时被吞掉一批包再返回」把调用方的超时预算翻倍。
 */
class DropSourceTransport final : public DatagramTransport {
public:
    explicit DropSourceTransport(std::shared_ptr<DatagramTransport> inner)
        : m_inner(std::move(inner)) {}

    bool SendTo(const Endpoint& destination, const void* data, std::size_t length) override {
        return m_inner->SendTo(destination, data, length);
    }

    int RecvFrom(Endpoint* source, void* buffer, std::size_t capacity,
                 std::chrono::milliseconds timeout) override {
        bool first = true;
        for (int attempt = 0; attempt < 256; ++attempt) {
            const std::chrono::milliseconds wait =
                first ? timeout : std::chrono::milliseconds(0);
            first = false;
            const int received = m_inner->RecvFrom(source, buffer, capacity, wait);
            if (received <= 0) {
                return received;
            }
            if (source == nullptr || !IsBlocked(*source)) {
                return received;
            }
        }
        return 0;
    }

    Endpoint LocalEndpoint() const override { return m_inner->LocalEndpoint(); }

    bool SetReceiveBufferSize(std::size_t bytes) override {
        return m_inner->SetReceiveBufferSize(bytes);
    }

    void Block(const Endpoint& source) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blocked.push_back(source);
    }

private:
    bool IsBlocked(const Endpoint& source) {
        std::lock_guard<std::mutex> lock(m_mutex);
        return std::find(m_blocked.begin(), m_blocked.end(), source) != m_blocked.end();
    }

    std::shared_ptr<DatagramTransport> m_inner;
    std::mutex m_mutex;
    std::vector<Endpoint> m_blocked;
};

std::shared_ptr<UdpTransport> MakeSocket(std::string* error) {
    UdpTransportConfig udp;
    // 绑定通配地址才能枚举出多个本地 host 候选（多路径的前提）。
    udp.bind_endpoint = Endpoint::Wildcard(0);
    auto socket = std::make_shared<UdpTransport>(udp);
    if (!socket->Start(error)) {
        return nullptr;
    }
    return socket;
}

P2PConfig MakeLiveConfig(LoopbackSignaling* signaling,
                         const std::shared_ptr<DatagramTransport>& transport,
                         bool controlling = true, std::uint64_t tie_breaker = 0) {
    P2PConfig config;
    config.ice_role = controlling ? go2cpp::p2p::IceRole::kControlling
                                  : go2cpp::p2p::IceRole::kControlled;
    config.tie_breaker = tie_breaker;
    config.signaling = signaling;
    config.transport = transport;
    config.gather_host_candidates = true;
    config.gather_loopback_candidates = true;
    config.enable_relay = false;
    config.auto_exchange_candidates = true;
    config.connect_timeout = 5000ms;
    config.gather_timeout = 500ms;
    config.check_interval = 50ms;
    config.keepalive_interval = 100ms;
    config.peer_timeout = 30000ms;
    config.ice_switchover.no_receive_timeout = 500ms;
    config.ice_switchover.switch_cooldown = 1000ms;
    config.ice_switchover.probe_interval = 100ms;
    return config;
}

bool SendReceive(P2PChannel* from, P2PChannel* to, const char* text, int attempts,
                 std::chrono::milliseconds poll) {
    const std::size_t length = std::strlen(text);
    char buffer[256] = {};
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (!from->Send(text, length)) {
            continue;
        }
        for (int round = 0; round < 10; ++round) {
            const std::size_t got = to->Recv(buffer, sizeof(buffer), poll);
            if (got == length && std::memcmp(buffer, text, length) == 0) {
                return true;
            }
        }
    }
    return false;
}

/// 场景 8：真实双通道验证「切断当前路径 → 热切换 → 会话/流不变」。
void TestLiveSwitchoverKeepsStream() {
    std::string error;
    auto socket_a = MakeSocket(&error);
    auto socket_b = MakeSocket(&error);
    if (socket_a == nullptr || socket_b == nullptr) {
        p2p_test::Skip("UDP socket 创建失败: " + error);
        return;
    }
    auto filter_a = std::make_shared<DropSourceTransport>(socket_a);

    auto signaling = LoopbackSignaling::CreatePair();
    P2PConfig config_a = MakeLiveConfig(signaling.first.get(), filter_a);
    P2PConfig config_b = MakeLiveConfig(signaling.second.get(), socket_b, false);
    P2PChannel a(std::move(config_a));
    P2PChannel b(std::move(config_b));

    const std::vector<Candidate> local_a = a.GatherCandidates();
    const std::vector<Candidate> local_b = b.GatherCandidates();
    if (local_a.size() < 2 || local_b.size() < 2) {
        p2p_test::Skip("本机可用单播地址不足 2 个，无法构造多路径");
        return;
    }

    std::atomic<bool> ok_a{false};
    std::atomic<bool> ok_b{false};
    std::thread connect_a([&]() { ok_a.store(a.Connect(5000ms)); });
    std::thread connect_b([&]() { ok_b.store(b.Connect(5000ms)); });
    connect_a.join();
    connect_b.join();
    P2P_CHECK_MSG(ok_a.load() && ok_b.load(),
                  ("双端连接失败: A=" + a.LastError() + " B=" + b.LastError()).c_str());
    if (!ok_a.load() || !ok_b.load()) {
        return;
    }

    const std::uint64_t session_before = a.SessionId();
    const Endpoint selected_before = a.SelectedPairRemote();
    const std::vector<IcePairSnapshot> pairs_before = a.CandidatePairs();
    std::printf("[INFO] 在线前：session=%llu selected=%s 候选对=%zu 本地候选 A=%zu B=%zu\n",
                static_cast<unsigned long long>(session_before),
                selected_before.ToString().c_str(), pairs_before.size(), local_a.size(),
                local_b.size());
    P2P_CHECK(session_before != 0);
    P2P_CHECK(selected_before.valid());
    P2P_CHECK(a.state() == P2PState::kConnected);
    P2P_CHECK(a.SwitchGeneration() == 0);
    if (pairs_before.size() < 2) {
        p2p_test::Skip("只有 1 条候选对（单路径），无法验证切换");
        return;
    }

    // 切换前先确认数据面通畅（同一会话内的基线）。
    const bool before_ok = SendReceive(&a, &b, "before-switch", 20, 20ms);
    P2P_CHECK_MSG(before_ok, "切换前数据面就不通畅，测试前提不成立");
    if (!before_ok) {
        return;
    }

    // 切断 A 的当前路径：来自选定对端的包全部丢弃（模拟 WiFi→4G 旧路径失效）。
    filter_a->Block(selected_before);
    char buffer[256] = {};
    const auto deadline = Clock::now() + 8000ms;
    while (Clock::now() < deadline && a.SwitchGeneration() == 0) {
        a.Recv(buffer, sizeof(buffer), 20ms);
        b.Recv(buffer, sizeof(buffer), 20ms);
    }

    P2P_CHECK_MSG(a.SwitchGeneration() >= 1, "当前路径停止收包后没有触发热切换");
    P2P_CHECK_MSG(a.SessionId() == session_before, "热切换不应改变会话 ID（上层流被重建）");
    P2P_CHECK_MSG(a.state() == P2PState::kConnected, "热切换后状态应保持 kConnected");
    const Endpoint selected_after = a.SelectedPairRemote();
    std::printf("[INFO] 在线后：session=%llu selected=%s 代数=%llu 切换次数=%llu 探测=%llu\n",
                static_cast<unsigned long long>(a.SessionId()),
                selected_after.ToString().c_str(),
                static_cast<unsigned long long>(a.SwitchGeneration()),
                static_cast<unsigned long long>(a.Stats().ice_pair_switches),
                static_cast<unsigned long long>(a.Stats().ice_probes_sent));
    P2P_CHECK_MSG(selected_after != selected_before, "切换后选定对没有变化");
    P2P_CHECK(selected_after.valid());
    P2P_CHECK(a.PeerEndpoint() == selected_after);
    P2P_CHECK(a.Stats().ice_probes_sent > 0);

    // 切换后出向仍可达（A 的入向被测试人为切断，这里只验证出向与同一通道）。
    P2P_CHECK_MSG(SendReceive(&a, &b, "after-switch", 40, 20ms),
                  "热切换后数据面不通（出向不可达）");

    a.Close();
    b.Close();
}


/// 一对已连接的通道 + 它们依赖的信令。
/// @details `P2PConfig::signaling` 是非拥有指针，信令必须比通道活得久——
///          所以这里把两个 `LoopbackSignaling` 和两个 channel 放在同一个结构体里，
///          构造顺序保证析构时 channel 先走。
struct LivePair {
    std::unique_ptr<LoopbackSignaling> sig_a;
    std::unique_ptr<LoopbackSignaling> sig_b;
    std::unique_ptr<P2PChannel> a;
    std::unique_ptr<P2PChannel> b;
    std::size_t local_a = 0;
    std::size_t local_b = 0;
};

/**
 * @brief 建一对互相连通的通道（wildcard 绑定 → 每端都收集到多个本地地址）。
 *
 * @param pair  [out] 成功时写入已连接的通道；失败时保持默认值。
 * @param error [out] 失败原因（socket/连接错误），供 Skip 输出。
 *
 * @return true 两端都进入直连态；false 建链失败（调用方应 Skip，不是断言失败）。
 *
 * ## 定位
 * 场景 9/10 的前置：本地 socket 重建必须有「真实双端 + 多本地地址」才有判别力，
 * 单端模拟测不到对端的候选对收敛。建链失败在本机（无多网卡/端口被占）是环境
 * 问题，用 Skip 区分于功能回归。
 */
bool BuildLivePair(LivePair* pair, std::string* error) {
    auto socket_a = MakeSocket(error);
    auto socket_b = MakeSocket(error);
    if (socket_a == nullptr || socket_b == nullptr) {
        return false;
    }
    auto signaling = LoopbackSignaling::CreatePair();
    pair->sig_a = std::move(signaling.first);
    pair->sig_b = std::move(signaling.second);
    pair->a = std::make_unique<P2PChannel>(MakeLiveConfig(pair->sig_a.get(), socket_a));
    pair->b = std::make_unique<P2PChannel>(
        MakeLiveConfig(pair->sig_b.get(), socket_b, false));
    pair->local_a = pair->a->GatherCandidates().size();
    pair->local_b = pair->b->GatherCandidates().size();
    if (pair->local_a < 2 || pair->local_b < 2) {
        *error = "本机可用单播地址不足 2 个";
        return false;
    }
    // 让 B 在 Connect 前就知道 A 的 loopback 别名候选 127.0.0.2:port_a。
    // 场景 9 要模拟「本端换网卡」，而 Windows 是**强主机模型**（本机实测）：
    //   - 非 loopback 源 -> 127.0.0.1     -> WSAEADDRNOTAVAIL(10049)；
    //   - 一个网卡地址 -> 另一个网卡地址   -> WSAENETUNREACH(10051)。
    // 也就是说 Windows 上「换到另一块网卡后仍能到旧 loopback 对端」不成立，
    // 唯一可靠的可达组合是同一 loopback 接口内的两个地址（127.0.0.1 <-> 127.0.0.2）。
    // 真实环境靠信令把新候选传播给对端；同机模拟只能在 Connect 前预置，
    // 否则 B 的候选对里没有新地址，A 换地址后 B 收不到包（表现为 B->A 不可达）。
    const std::uint16_t port_a = pair->a->LocalEndpoint().port();
    if (port_a != 0) {
        const auto alias = Endpoint::Parse("127.0.0.2:" + std::to_string(port_a));
        if (alias.has_value()) {
            Candidate alias_candidate;
            alias_candidate.type = CandidateType::kHost;
            alias_candidate.endpoint = *alias;
            alias_candidate.base = *alias;
            pair->b->AddRemoteCandidate(alias_candidate);
        }
    }
    std::atomic<bool> ok_a{false};
    std::atomic<bool> ok_b{false};
    std::thread connect_a([&]() { ok_a.store(pair->a->Connect(5000ms)); });
    std::thread connect_b([&]() { ok_b.store(pair->b->Connect(5000ms)); });
    connect_a.join();
    connect_b.join();
    if (!ok_a.load() || !ok_b.load()) {
        *error = "A=" + pair->a->LastError() + " B=" + pair->b->LastError();
        return false;
    }
    return true;
}

/**
 * @brief 场景 9：本地地址变化 → 重建 socket → 会话不变、候选对换本地地址、双向恢复。
 *
 * ## 模拟的真实用法
 * WiFi 断开切 4G：本端网卡/IP 变了，但业务会话（mux / WS / RPC）必须继续。
 * 这里用同一台机器的两个真实单播地址模拟「两块网卡」，端口保持不变。
 *
 * ## 断言链
 * 1. 重建返回 true，且**不需要**重新 Connect；
 * 2. `SessionId()` 不变（上层流不重建）、`state()` 仍是 kConnected；
 * 3. `LocalEndpoint()` 换到新地址、端口沿用旧端口；
 * 4. `PeerEndpoint()` 不变（换的是本端出口，不是对端）；
 * 5. 候选对全部按新本地地址重注册；
 * 6. 1.5s 内双向可达（对端靠候选对探测/超时收敛到新地址）。
 */
void TestRebindLocalSocketKeepsSession() {
    LivePair pair;
    std::string error;
    if (!BuildLivePair(&pair, &error)) {
        p2p_test::Skip("建链失败: " + error);
        return;
    }
    P2PChannel& a = *pair.a;
    P2PChannel& b = *pair.b;

    const std::uint64_t session_before = a.SessionId();
    const Endpoint peer_before = a.PeerEndpoint();
    const Endpoint local_before = a.LocalEndpoint();
    const std::uint16_t port = local_before.port();
    P2P_CHECK(session_before != 0);
    P2P_CHECK(port != 0);
    P2P_CHECK(a.state() == P2PState::kConnected);
    P2P_CHECK_MSG(SendReceive(&a, &b, "rebind-baseline", 20, 20ms),
                  "重建前数据面就不通，测试前提不成立");
    std::printf("[INFO] 重建前 local=%s peer=%s session=%llu 候选对=%zu\n",
                local_before.ToString().c_str(), peer_before.ToString().c_str(),
                static_cast<unsigned long long>(session_before), a.CandidatePairs().size());

    // 选一个「与对端当前选定地址不同」的本机 host 地址：
    // 这样对端的当前路径一定失效，必须真的靠候选对探测收敛，而不是恰好还通着。
    const Endpoint peer_on_b = b.PeerEndpoint();
    Endpoint new_bind;
    // 与 BuildLivePair 的预置配套：Windows 上只有同 loopback 接口内的地址之间
    // 可达（跨网卡、非 loopback->loopback 都被内核拒绝，见 BuildLivePair 注释）。
    // 对端是 IPv4 loopback 时换到 127.0.0.2（Windows 无需额外配置，Linux 整段
    // 127/8 都可用）：IP 变了（对端旧路径失效），新出口仍可达。
    {
        const auto alias = Endpoint::Parse("127.0.0.2:" + std::to_string(port));
        if (alias.has_value() && peer_before.IsLoopback() &&
            alias->family() == peer_before.family()) {
            new_bind = *alias;
        }
    }
    if (!new_bind.valid() && !peer_before.IsLoopback()) {
        // Windows 强主机模型下没有「与对端同接口」的第二个本机地址可用：
        // 换到任何其他网卡地址后 sendto 都会被内核拒绝（实测 10049/10051）。
        // 这是同机模拟换网卡的环境限制，不是数据面回归——跳过而不是制造假失败。
        p2p_test::Skip("对端不是 loopback，强主机模型下没有同接口的可达地址");
        a.Close();
        b.Close();
        return;
    }
    for (const Candidate& candidate : a.LocalCandidates()) {
        if (new_bind.valid()) {
            break;
        }
        if (candidate.type != CandidateType::kHost || candidate.endpoint.IsUnspecified()) {
            continue;
        }
        // 必须与**对端地址**同族：Send 的目标是 a 看到的 b 的地址
        // （snapshot.peer），不是 b 看到的 a 的地址。两者在混合族环境下可能不同。
        if (candidate.endpoint.family() != a.PeerEndpoint().family()) {
            continue;
        }
        if (candidate.endpoint == peer_on_b) {
            continue;
        }
        new_bind = candidate.endpoint;
        break;
    }
    if (!new_bind.valid()) {
        p2p_test::Skip("找不到第二个同族本地地址");
        return;
    }
    // 只换 IP：端口传 0，由实现沿用旧端口（端口是路径标识，换了对端找不到）。
    const bool rebound = a.RebindLocalSocket(new_bind.WithPort(0));
    P2P_CHECK_MSG(rebound, ("重建失败: " + a.LastError()).c_str());
    if (!rebound) {
        a.Close();
        b.Close();
        return;
    }

    P2P_CHECK_MSG(a.SessionId() == session_before, "重建不应改变会话 ID");
    P2P_CHECK(a.state() == P2PState::kConnected);
    const Endpoint local_after = a.LocalEndpoint();
    P2P_CHECK_MSG(local_after.port() == port, "重建必须沿用旧端口");
    P2P_CHECK_MSG(local_after == new_bind, "本地端点没有换到新地址");
    P2P_CHECK_MSG(a.PeerEndpoint() == peer_before, "本端换出口不应改变对端地址");
    const std::vector<IcePairSnapshot> pairs_after = a.CandidatePairs();
    P2P_CHECK(!pairs_after.empty());
    for (const IcePairSnapshot& snapshot : pairs_after) {
        P2P_CHECK_MSG(snapshot.local == new_bind, "候选对的本地端点没有跟着重建");
    }
    // 重建后无需 Connect 就能发（同一会话、同一 peer）。
    P2P_CHECK_MSG(a.Send("rebind-direct", 13), "重建后 Send 立刻不可用");

    // 1s 验收线：换网卡后双向恢复必须在一秒内完成（契约写的是「<1s 恢复」）。
    // 预算 1.5s 只给测量留余量；真正的断言是 elapsed_ms <= 1000。
    const auto rebind_at = Clock::now();
    char buffer[256] = {};
    const auto deadline = rebind_at + 1500ms;
    bool a_to_b = false;
    bool b_to_a = false;
    while (Clock::now() < deadline && !(a_to_b && b_to_a)) {
        if (!a_to_b) {
            a_to_b = SendReceive(&a, &b, "rebind-a2b", 1, 10ms);
        }
        if (!b_to_a) {
            b_to_a = SendReceive(&b, &a, "rebind-b2a", 1, 10ms);
        }
        a.Recv(buffer, sizeof(buffer), 5ms);
        b.Recv(buffer, sizeof(buffer), 5ms);
    }
    const auto recovered_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - rebind_at).count();
    std::printf(
        "[INFO] 重建后 local=%s 候选对=%zu A→B=%d B→A=%d 恢复=%lldms 代数 A=%llu B=%llu\n",
        a.LocalEndpoint().ToString().c_str(), pairs_after.size(), a_to_b ? 1 : 0, b_to_a ? 1 : 0,
        static_cast<long long>(recovered_ms),
        static_cast<unsigned long long>(a.SwitchGeneration()),
        static_cast<unsigned long long>(b.SwitchGeneration()));
    P2P_CHECK_MSG(a_to_b, "重建后 A→B 不可达");
    P2P_CHECK_MSG(b_to_a, "重建后 B→A 不可达（对端没有收敛到新地址）");
    P2P_CHECK_MSG(recovered_ms <= 1000, "双向恢复超过 1s 验收线");
    P2P_CHECK_MSG(b.SwitchGeneration() >= 1,
                  "对端没有切换：说明选的新地址与对端当前路径重合，用例没有判别力");
    P2P_CHECK(a.SessionId() == session_before);

    a.Close();
    b.Close();
}

/**
 * @brief 场景 10：新地址绑不上时回滚，旧路径与会话都不能丢。
 *
 * @details `192.0.2.1` 是 RFC 5737 的 TEST-NET-1，本机永远不拥有它，
 *          `bind` 必然失败——用它可以确定性地触发「重建失败」分支，
 *          而不依赖端口占用之类会随环境变化的条件。
 *
 * ## 断言链
 * 1. 返回 false 且 `LastError()` 非空（失败必须可诊断）；
 * 2. SessionId / 状态 / 端口全部保持原样；
 * 3. 回滚后旧路径仍然可用（不能把「换地址失败」变成「连接断」）。
 */
void TestRebindFailureKeepsOldPath() {
    // 前置校验：未连接时重建没有意义（没有 peer 可收敛），必须直接拒绝而不是
    // 悄悄换掉 socket——否则调用方会以为「重建成功」，实际连接状态是 idle。
    {
        std::string idle_error;
        auto idle_socket = MakeSocket(&idle_error);
        if (idle_socket != nullptr) {
            P2PChannel idle(MakeLiveConfig(nullptr, idle_socket));
            P2P_CHECK(!idle.RebindLocalSocket(Endpoint::Wildcard(0)));
            P2P_CHECK(!idle.LastError().empty());
        }
    }

    LivePair pair;
    std::string error;
    if (!BuildLivePair(&pair, &error)) {
        p2p_test::Skip("建链失败: " + error);
        return;
    }
    P2PChannel& a = *pair.a;
    P2PChannel& b = *pair.b;

    const std::uint64_t session_before = a.SessionId();
    const std::uint16_t port_before = a.LocalEndpoint().port();
    const Endpoint peer_before = a.PeerEndpoint();
    P2P_CHECK_MSG(SendReceive(&a, &b, "rebind-fail-baseline", 20, 20ms),
                  "重建前数据面就不通，测试前提不成立");

    const auto bad_bind = Endpoint::Parse("192.0.2.1:0");
    P2P_CHECK(bad_bind.has_value());
    if (!bad_bind.has_value()) {
        a.Close();
        b.Close();
        return;
    }
    P2P_CHECK_MSG(!a.RebindLocalSocket(*bad_bind), "绑定本机不拥有的地址必须失败");
    P2P_CHECK_MSG(!a.LastError().empty(), "失败必须留下可诊断的 LastError");
    P2P_CHECK(a.SessionId() == session_before);
    P2P_CHECK(a.state() == P2PState::kConnected);
    P2P_CHECK(a.LocalEndpoint().port() == port_before);
    P2P_CHECK(a.PeerEndpoint() == peer_before);
    P2P_CHECK_MSG(SendReceive(&a, &b, "rebind-fail-after", 20, 20ms),
                  "重建失败回滚后旧路径不可用");

    a.Close();
    b.Close();
}

/**
 * @brief 场景 11：双方都 controlling + 不同 tie-breaker → tie 小者转 controlled。
 *
 * ## 断言链
 * 1. 两端初始都是 controlling，tie-breaker 原样生效；
 * 2. 连接后角色互补：tie 小者 controlled、大者 controlling（RFC 8445 §7.3.1.1）；
 * 3. 线上真的出现过 487（`role_conflicts > 0`），不是「各连各的」蒙对；
 * 4. 角色修复后数据面仍然可用。
 */
void TestLiveRoleConflict() {
    std::string error;
    auto socket_a = MakeSocket(&error);
    auto socket_b = MakeSocket(&error);
    if (socket_a == nullptr || socket_b == nullptr) {
        p2p_test::Skip("UDP socket 创建失败: " + error);
        return;
    }
    auto signaling = LoopbackSignaling::CreatePair();
    constexpr std::uint64_t kTieA = 0x1111111111111111ULL;
    constexpr std::uint64_t kTieB = 0x2222222222222222ULL;
    P2PChannel a(MakeLiveConfig(signaling.first.get(), socket_a, true, kTieA));
    P2PChannel b(MakeLiveConfig(signaling.second.get(), socket_b, true, kTieB));
    P2P_CHECK(a.ice_role() == go2cpp::p2p::IceRole::kControlling);
    P2P_CHECK(b.ice_role() == go2cpp::p2p::IceRole::kControlling);
    P2P_CHECK(a.tie_breaker() == kTieA);
    P2P_CHECK(b.tie_breaker() == kTieB);
    if (a.GatherCandidates().empty() || b.GatherCandidates().empty()) {
        p2p_test::Skip("本机没有可用 host 候选");
        return;
    }

    std::atomic<bool> ok_a{false};
    std::atomic<bool> ok_b{false};
    std::thread connect_a([&]() { ok_a.store(a.Connect(5000ms)); });
    std::thread connect_b([&]() { ok_b.store(b.Connect(5000ms)); });
    connect_a.join();
    connect_b.join();
    P2P_CHECK_MSG(ok_a.load() && ok_b.load(),
                  ("角色冲突场景建链失败: A=" + a.LastError() + " B=" + b.LastError()).c_str());
    if (!ok_a.load() || !ok_b.load()) {
        a.Close();
        b.Close();
        return;
    }

    // 冲突裁决可能发生在 Connect 返回前后（取决于哪一端的检查先到）：
    // 再驱动一段收发，让迟到的检查请求完成角色修复。
    char buffer[256] = {};
    const Clock::time_point deadline = Clock::now() + 3000ms;
    while (Clock::now() < deadline &&
           (a.ice_role() == go2cpp::p2p::IceRole::kControlling) ==
               (b.ice_role() == go2cpp::p2p::IceRole::kControlling)) {
        a.Recv(buffer, sizeof(buffer), 20ms);
        b.Recv(buffer, sizeof(buffer), 20ms);
    }
    P2P_CHECK_MSG(a.ice_role() == go2cpp::p2p::IceRole::kControlled,
                  ("tie-breaker 小者没有切换为 controlled，实际 " +
                   std::string(go2cpp::p2p::IceRoleName(a.ice_role()))).c_str());
    P2P_CHECK_MSG(b.ice_role() == go2cpp::p2p::IceRole::kControlling,
                  ("tie-breaker 大者不应让步，实际 " +
                   std::string(go2cpp::p2p::IceRoleName(b.ice_role()))).c_str());
    P2P_CHECK_MSG(a.Stats().role_conflicts + b.Stats().role_conflicts >= 1,
                  "双方都 controlling 却没有出现任何 487 角色冲突");
    P2P_CHECK_MSG(SendReceive(&a, &b, "after-role-conflict", 20, 20ms),
                  "角色冲突修复后数据面不可用");

    std::printf("[INFO] 角色冲突：A=%s B=%s，487=%llu/%llu\n",
                go2cpp::p2p::IceRoleName(a.ice_role()),
                go2cpp::p2p::IceRoleName(b.ice_role()),
                static_cast<unsigned long long>(a.Stats().role_conflicts),
                static_cast<unsigned long long>(b.Stats().role_conflicts));
    a.Close();
    b.Close();
}

/**
 * @brief 场景 12：controlling 端的检查带 USE-CANDIDATE → 受控方 nominated。
 *
 * ## 断言链
 * 1. A=controlling、B=controlled（互补角色，不触发冲突）；
 * 2. A 的候选对出现 `nominated`（aggressive 提名已提交，USE-CANDIDATE 已发出）；
 * 3. B 的候选对出现 `nominated`（USE-CANDIDATE 确实落到线上并被解析）；
 * 4. 提名后数据面仍然可用，角色没有被意外改写。
 */
void TestLiveUseCandidateNomination() {
    std::string error;
    auto socket_a = MakeSocket(&error);
    auto socket_b = MakeSocket(&error);
    if (socket_a == nullptr || socket_b == nullptr) {
        p2p_test::Skip("UDP socket 创建失败: " + error);
        return;
    }
    auto signaling = LoopbackSignaling::CreatePair();
    P2PChannel a(MakeLiveConfig(signaling.first.get(), socket_a, true,
                                0x5555555555555555ULL));
    P2PChannel b(MakeLiveConfig(signaling.second.get(), socket_b, false,
                                0x6666666666666666ULL));
    if (a.GatherCandidates().empty() || b.GatherCandidates().empty()) {
        p2p_test::Skip("本机没有可用 host 候选");
        return;
    }
    std::atomic<bool> ok_a{false};
    std::atomic<bool> ok_b{false};
    std::thread connect_a([&]() { ok_a.store(a.Connect(5000ms)); });
    std::thread connect_b([&]() { ok_b.store(b.Connect(5000ms)); });
    connect_a.join();
    connect_b.join();
    P2P_CHECK_MSG(ok_a.load() && ok_b.load(),
                  ("提名场景建链失败: A=" + a.LastError() + " B=" + b.LastError()).c_str());
    if (!ok_a.load() || !ok_b.load()) {
        a.Close();
        b.Close();
        return;
    }

    // A 在 Establish 时已发过一次 U-C；多对场景还会周期重发。这里驱动双方
    // 收发直到受控方把该对转成 nominated（最长 3s，避免定时器抖动导致 flake）。
    bool a_nominated = false;
    bool b_nominated = false;
    char buffer[256] = {};
    const Clock::time_point deadline = Clock::now() + 3000ms;
    while (Clock::now() < deadline) {
        a.Recv(buffer, sizeof(buffer), 20ms);
        b.Recv(buffer, sizeof(buffer), 20ms);
        for (const IcePairSnapshot& pair : a.CandidatePairs()) {
            if (pair.nominated) {
                a_nominated = true;
            }
        }
        for (const IcePairSnapshot& pair : b.CandidatePairs()) {
            if (pair.nominated) {
                b_nominated = true;
            }
        }
        if (a_nominated && b_nominated) {
            break;
        }
    }
    P2P_CHECK_MSG(a_nominated, "controlling 端没有提交任何提名");
    P2P_CHECK_MSG(b_nominated, "受控方没有收到 USE-CANDIDATE（线上提名失败）");
    P2P_CHECK_MSG(SendReceive(&a, &b, "after-nomination", 20, 20ms),
                  "提名后数据面不可用");
    P2P_CHECK(a.ice_role() == go2cpp::p2p::IceRole::kControlling);
    P2P_CHECK(b.ice_role() == go2cpp::p2p::IceRole::kControlled);
    std::printf("[INFO] 提名：A nominated=%d B nominated=%d 候选对 A=%zu B=%zu\n",
                a_nominated ? 1 : 0, b_nominated ? 1 : 0, a.CandidatePairs().size(),
                b.CandidatePairs().size());
    a.Close();
    b.Close();
}

}  // namespace


/**
 * @brief 场景 11：`Close()` 必须关闭底层 UDP socket（归还 fd 与本地端口）。
 *
 * ## 断言链
 * 1. `Close()` 后状态是 kClosed；
 * 2. `LocalEndpoint()` 立即失效（不再返回「还占着却不可用」的地址）；
 * 3. 用一个**不允许地址复用**的新 socket 能绑上原端点——这是 fd 已归还的
 *    直接内核证据（旧 socket 若仍开着，即使带 SO_REUSEADDR 也会 EADDRINUSE）。
 */
void TestCloseReleasesSocket() {
    LivePair pair;
    std::string error;
    if (!BuildLivePair(&pair, &error)) {
        p2p_test::Skip("建链失败: " + error);
        return;
    }
    P2PChannel& a = *pair.a;
    P2PChannel& b = *pair.b;
    const Endpoint local_before = a.LocalEndpoint();
    P2P_CHECK_MSG(local_before.valid(), "建链后本地端点应有效");
    P2P_CHECK(local_before.port() != 0);

    a.Close();
    P2P_CHECK(a.state() == P2PState::kClosed);
    P2P_CHECK_MSG(!a.LocalEndpoint().valid(),
                  "Close 后本地端点应失效（底层 socket 已关闭）");

    UdpTransportConfig probe_config;
    probe_config.bind_endpoint = local_before;
    probe_config.reuse_address = false;
    UdpTransport probe(probe_config);
    std::string probe_error;
    const bool rebound = probe.Start(&probe_error);
    P2P_CHECK_MSG(rebound, ("Close 后端口未归还，重新绑定失败: " + probe_error).c_str());
    probe.Stop();
    std::printf("[INFO] Close 后原端点 %s 可被独占重绑（fd 已归还）\n",
                local_before.ToString().c_str());
    b.Close();
}

/**
 * @brief 场景 12：退役传输容器有代数上限，反复换绑不会线性泄漏 fd。
 *
 * ## 断言链
 * 1. 连续 4 次 `RebindLocalSocket` 都成功、状态保持 kConnected；
 * 2. 每次重建后 `Stats().retired_transports <= 2`（只保留最近两代）；
 * 3. 本地端点始终有效（最近一代仍存活）。
 */
void TestRetiredTransportsBounded() {
    LivePair pair;
    std::string error;
    if (!BuildLivePair(&pair, &error)) {
        p2p_test::Skip("建链失败: " + error);
        return;
    }
    P2PChannel& a = *pair.a;
    P2PChannel& b = *pair.b;
    const std::uint16_t port = a.LocalEndpoint().port();
    const auto target = Endpoint::Parse("127.0.0.2:" + std::to_string(port));
    if (!target.has_value()) {
        p2p_test::Skip("无法构造 127.0.0.2 绑定端点");
        a.Close();
        b.Close();
        return;
    }
    for (int round = 0; round < 4; ++round) {
        if (!a.RebindLocalSocket(*target)) {
            P2P_CHECK_MSG(false, ("第 " + std::to_string(round + 1) +
                                  " 次重建失败: " + a.LastError())
                                     .c_str());
            a.Close();
            b.Close();
            return;
        }
        const std::uint64_t retired = a.Stats().retired_transports;
        P2P_CHECK_MSG(retired <= 2U,
                      ("退役传输超过上限: " + std::to_string(retired)).c_str());
        P2P_CHECK_MSG(a.LocalEndpoint().valid(), "重建后本地端点不应失效");
        P2P_CHECK(a.state() == P2PState::kConnected);
    }
    std::printf("[INFO] 4 次重建后 retired_transports=%llu（上限 2）\n",
                static_cast<unsigned long long>(a.Stats().retired_transports));
    a.Close();
    b.Close();
}

int main() {
    TestSwitchOnReceiveTimeout();
    TestNoSwitchBackByDefault();
    TestSwitchBackWhenEnabled();
    TestSwitchCooldown();
    TestNoCandidateKeepsCurrent();
    TestProbeScheduling();
    TestSnapshotAndQueries();
    TestLiveSwitchoverKeepsStream();
    TestRebindLocalSocketKeepsSession();
    TestRebindFailureKeepsOldPath();
    TestLiveRoleConflict();
    TestLiveUseCandidateNomination();
    TestCloseReleasesSocket();
    TestRetiredTransportsBounded();
    p2p_g10::Run();
    return p2p_test::Summary("ice_switchover");
}
