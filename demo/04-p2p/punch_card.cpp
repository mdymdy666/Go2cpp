/**
 * @file punch_card.cpp
 * @brief 卡片 3：两个 Peer 通过信令交换候选、互发 ICE Binding，验证 UDP 打洞。
 *
 * @details 实验拓扑（同进程、两个真实 UDP socket）：
 *
 *          ```text
 *          Peer A (127.0.0.1:pa)                 Peer B (127.0.0.1:pb)
 *              │  ① LoopbackSignaling 交换候选文本      │
 *              │ ───────── g2p2-candidates/1 ─────────► │
 *              │ ◄──────── g2p2-candidates/1 ────────── │
 *              │  ② 互发 ICE Binding Request             │
 *              │ ──────── STUN Binding (USE-CANDIDATE) ► │
 *              │ ◄─────── Binding Success Response ───── │
 *              │  ③ 对端观察到的源地址 = prflx 候选       │
 *          ```
 *
 *          两个场景：
 *          - **直连**：真实 loopback UDP，零损伤；
 *          - **弱网**：在 UDP 外套 `go2cpp::net::SimulatedNetwork`（2% 丢包、
 *            20ms 单向延迟、5ms 抖动），验证打洞在弱网下仍能完成。
 *
 *          连通性检查使用基座 `BuildIceBindingRequestWire()` 与
 *          `BuildBindingSuccessWire()`，解析用零拷贝 `ParseStunMessageView()`；
 *          pair 状态/提名交给 `IcePairController`。本卡不自己实现 STUN。
 *
 * @copyright MIT License
 */

#include "cards.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "go2cpp/net/simulated_network.hpp"
#include "go2cpp/p2p/candidate.hpp"
#include "go2cpp/p2p/ice_pair.hpp"
#include "go2cpp/p2p/signaling.hpp"
#include "go2cpp/p2p/stun_message.hpp"
#include "go2cpp/p2p/transport.hpp"

namespace demo04 {
namespace {

using go2cpp::p2p::BuildBindingSuccessWire;
using go2cpp::p2p::BuildIceBindingRequestWire;
using go2cpp::p2p::Candidate;
using go2cpp::p2p::CandidateType;
using go2cpp::p2p::ComputeCandidatePriority;
using go2cpp::p2p::Endpoint;
using go2cpp::p2p::FinalizeCandidate;
using go2cpp::p2p::IcePairController;
using go2cpp::p2p::IcePairSnapshot;
using go2cpp::p2p::IcePairStateName;
using go2cpp::p2p::IceRole;
using go2cpp::p2p::IceSwitchoverConfig;
using go2cpp::p2p::LoopbackSignaling;
using go2cpp::p2p::ParseCandidates;
using go2cpp::p2p::ParseStunMessageView;
using go2cpp::p2p::SerializeCandidates;
using go2cpp::p2p::StunClass;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;
using go2cpp::net::SimulatedNetwork;
using go2cpp::net::SimulatedNetworkConfig;
using namespace std::chrono_literals;

using TransactionId = std::array<std::uint8_t, go2cpp::p2p::kStunTransactionIdSize>;

struct PendingCheck {
    TransactionId transaction{};
    Clock::time_point sent_at;
};

struct PeerState {
    std::string name;
    std::shared_ptr<go2cpp::p2p::DatagramTransport> transport;
    Candidate local_candidate;
    Candidate remote_candidate;
    std::unique_ptr<IcePairController> controller;
    std::vector<PendingCheck> pending;
    int checks_sent = 0;
    int checks_succeeded = 0;
    int checks_failed = 0;
    int requests_received = 0;
    int responses_sent = 0;
    double rtt_ms = 0.0;
    Endpoint observed_by_peer;
    Endpoint peer_looking_endpoint;
    bool nominated = false;
    bool success = false;
    bool use_candidate = false;
    std::uint64_t tie_breaker = 0;
};

struct PunchOutcome {
    bool punched = false;
    bool direct = true;
    int checks_sent = 0;
    int checks_succeeded = 0;
    int requests_received = 0;
    double rtt_ms = 0.0;
    std::uint64_t forwarded_packets = 0;
    std::uint64_t dropped_packets = 0;
    std::string detail;
};

std::int64_t NowNanos() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               Clock::now().time_since_epoch())
        .count();
}

Candidate MakeHostCandidate(const Endpoint& endpoint, std::uint32_t local_pref) {
    Candidate candidate;
    candidate.type = CandidateType::kHost;
    candidate.endpoint = endpoint;
    candidate.base = endpoint;
    candidate.priority = ComputeCandidatePriority(CandidateType::kHost, local_pref);
    FinalizeCandidate(&candidate, local_pref);
    return candidate;
}

bool ExchangeCandidates(CardSink& sink, PeerState& a, PeerState& b, bool verbose) {
    auto signaling = LoopbackSignaling::CreatePair();
    if (!signaling.first || !signaling.second) {
        sink.Log("LoopbackSignaling 创建失败");
        return false;
    }
    const std::string offer_a = SerializeCandidates({a.local_candidate});
    const std::string offer_b = SerializeCandidates({b.local_candidate});
    if (!signaling.first->Send(offer_a) || !signaling.second->Send(offer_b)) {
        sink.Log("候选信令发送失败");
        return false;
    }
    std::string payload_b;
    std::string payload_a;
    if (signaling.second->Recv(&payload_b, 500ms) <= 0 ||
        signaling.first->Recv(&payload_a, 500ms) <= 0) {
        sink.Log("候选信令接收超时");
        return false;
    }
    std::string parse_error;
    const std::vector<Candidate> parsed_b = ParseCandidates(payload_b, &parse_error);
    const std::vector<Candidate> parsed_a = ParseCandidates(payload_a, &parse_error);
    if (parsed_b.empty() || parsed_a.empty()) {
        sink.Log("候选解析失败: " + parse_error);
        return false;
    }
    // payload_b 是 second 收到的内容，来自 first->Send(offer_a)，即 A 的候选；
    // payload_a 是 first 收到的内容，来自 second->Send(offer_b)，即 B 的候选。
    // 早期版本把两者赋反，导致 A/B 都把自己的候选当成对端，检查包实际发回
    // 自己的 socket（自环），打洞「成功」但并没有跨 peer 通信。此处按
    // 「B 的对端是 A、A 的对端是 B」赋值，并由 verify 检查两侧端口不同。
    b.remote_candidate = parsed_b.front();
    a.remote_candidate = parsed_a.front();
    if (verbose) {
        sink.Log("A 收到对端候选: " + a.remote_candidate.ToLine());
        sink.Log("B 收到对端候选: " + b.remote_candidate.ToLine());
    }
    return true;
}

void SendCheck(PeerState& peer, CardSink& sink, bool verbose) {
    std::array<std::uint8_t, 96> wire{};
    TransactionId transaction{};
    const std::size_t size = BuildIceBindingRequestWire(
        wire.data(), wire.size(), &transaction, peer.controller->role() == IceRole::kControlling,
        peer.tie_breaker, peer.local_candidate.priority, peer.use_candidate);
    if (size == 0) {
        return;
    }
    if (peer.transport->SendTo(peer.remote_candidate.endpoint, wire.data(), size)) {
        ++peer.checks_sent;
        peer.pending.push_back(PendingCheck{transaction, Clock::now()});
        peer.controller->OnCheckSent(peer.remote_candidate.endpoint, NowNanos());
        if (verbose) {
            sink.Log(peer.name + " → " + peer.remote_candidate.endpoint.ToString() +
                     " Binding Request tx=" + TransactionShort(transaction.data()) +
                     " priority=" + std::to_string(peer.local_candidate.priority) +
                     (peer.use_candidate ? " USE-CANDIDATE" : ""));
        }
    }
}

void HandlePacket(PeerState& peer, const Endpoint& source, const std::uint8_t* data,
                  std::size_t length, CardSink& sink, bool verbose) {
    const auto view = ParseStunMessageView(data, length);
    if (!view.has_value() || view->method() != go2cpp::p2p::kStunMethodBinding) {
        return;
    }
    if (view->klass() == StunClass::kRequest) {
        ++peer.requests_received;
        peer.peer_looking_endpoint = source;
        TransactionId transaction{};
        std::memcpy(transaction.data(), view->transaction_id(), transaction.size());
        const Endpoint local = peer.transport->LocalEndpoint();
        std::array<std::uint8_t, 128> response{};
        const std::size_t size = BuildBindingSuccessWire(
            response.data(), response.size(), transaction, source, &local, nullptr,
            "go2cpp-demo04-punch");
        if (size > 0 && peer.transport->SendTo(source, response.data(), size)) {
            ++peer.responses_sent;
            if (verbose) {
                sink.Log(peer.name + " ← " + source.ToString() + " Binding Request tx=" +
                         TransactionShort(view->transaction_id()) +
                         (view->has(go2cpp::p2p::kStunAttributeUseCandidate)
                              ? " USE-CANDIDATE" : "") +
                         "，已回 Binding Success Response");
            }
        }
        if (view->has(go2cpp::p2p::kStunAttributeUseCandidate)) {
            peer.controller->OnUseCandidate(source, NowNanos());
            peer.nominated = true;
            if (verbose) {
                sink.Log(peer.name + " 收到 USE-CANDIDATE（来自 " + source.ToString() + "）");
            }
        }
        // 对端的检查请求能到达本端，说明「对端 → 本端」方向已通。
        peer.controller->OnPacketReceived(source, NowNanos());
        return;
    }
    if (view->klass() != StunClass::kSuccessResponse) {
        if (view->klass() == StunClass::kErrorResponse) {
            ++peer.checks_failed;
        }
        return;
    }
    TransactionId transaction{};
    std::memcpy(transaction.data(), view->transaction_id(), transaction.size());
    for (auto it = peer.pending.begin(); it != peer.pending.end(); ++it) {
        if (it->transaction == transaction) {
            const double rtt = std::chrono::duration<double, std::milli>(
                                   Clock::now() - it->sent_at)
                                   .count();
            peer.pending.erase(it);
            ++peer.checks_succeeded;
            peer.success = true;
            peer.rtt_ms = rtt;
            peer.observed_by_peer = source;
            peer.controller->OnCheckSucceeded(source, NowNanos(), rtt);
            if (verbose) {
                sink.Log(peer.name + " ← " + source.ToString() + " Binding Response tx=" +
                         TransactionShort(view->transaction_id()) + "，RTT " +
                         Fmt(rtt, 2) + " ms，检查成功");
            }
            return;
        }
    }
}

int DrainPeer(PeerState& peer, std::chrono::milliseconds timeout, CardSink& sink, bool verbose) {
    int handled = 0;
    for (int i = 0; i < 16; ++i) {
        std::array<std::uint8_t, 1500> buffer{};
        Endpoint source;
        const int received =
            peer.transport->RecvFrom(&source, buffer.data(), buffer.size(),
                                     i == 0 ? timeout : std::chrono::milliseconds(0));
        if (received <= 0) {
            break;
        }
        HandlePacket(peer, source, buffer.data(), static_cast<std::size_t>(received), sink,
                     verbose);
        ++handled;
    }
    return handled;
}

PunchOutcome RunPunchScenario(CardSink& sink, const std::string& label, bool lossy) {
    PunchOutcome outcome;
    outcome.direct = !lossy;

    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    std::string error;
    auto socket_a = std::make_shared<UdpTransport>(config);
    auto socket_b = std::make_shared<UdpTransport>(config);
    if (!socket_a->Start(&error) || !socket_b->Start(&error)) {
        sink.Log(label + " socket 启动失败: " + error);
        outcome.detail = "socket 启动失败";
        return outcome;
    }

    std::shared_ptr<go2cpp::p2p::DatagramTransport> transport_a = socket_a;
    std::shared_ptr<go2cpp::p2p::DatagramTransport> transport_b = socket_b;
    std::unique_ptr<SimulatedNetwork> network_a;
    std::unique_ptr<SimulatedNetwork> network_b;
    if (lossy) {
        SimulatedNetworkConfig simulated;
        simulated.loss_rate = 0.02;
        simulated.one_way_delay_ms = 20.0;
        simulated.jitter_ms = 5.0;
        simulated.reorder_rate = 0.0;
        simulated.seed = 20261204;
        network_a = std::make_unique<SimulatedNetwork>(socket_a, simulated);
        network_b = std::make_unique<SimulatedNetwork>(socket_b, simulated);
        transport_a = std::shared_ptr<go2cpp::p2p::DatagramTransport>(network_a.get(),
                                                                      [](auto*) {});
        transport_b = std::shared_ptr<go2cpp::p2p::DatagramTransport>(network_b.get(),
                                                                      [](auto*) {});
    }

    PeerState peer_a;
    peer_a.name = "A";
    peer_a.transport = transport_a;
    peer_a.tie_breaker = 0x1111222233334444ULL;
    peer_a.use_candidate = true;
    peer_a.local_candidate = MakeHostCandidate(transport_a->LocalEndpoint(), 65535);
    PeerState peer_b;
    peer_b.name = "B";
    peer_b.transport = transport_b;
    peer_b.tie_breaker = 0x5555666677778888ULL;
    peer_b.use_candidate = false;
    peer_b.local_candidate = MakeHostCandidate(transport_b->LocalEndpoint(), 65534);

    if (!ExchangeCandidates(sink, peer_a, peer_b, !lossy)) {
        outcome.detail = "候选交换失败";
        return outcome;
    }

    IceSwitchoverConfig switch_a;
    switch_a.role = IceRole::kControlling;
    switch_a.tie_breaker = peer_a.tie_breaker;
    switch_a.enabled = true;
    peer_a.controller = std::make_unique<IcePairController>(switch_a);
    IceSwitchoverConfig switch_b;
    switch_b.role = IceRole::kControlled;
    switch_b.tie_breaker = peer_b.tie_breaker;
    switch_b.enabled = true;
    peer_b.controller = std::make_unique<IcePairController>(switch_b);

    peer_a.controller->AddPair(peer_a.local_candidate.endpoint,
                               peer_a.remote_candidate.endpoint,
                               peer_a.local_candidate.priority,
                               peer_a.remote_candidate.priority);
    peer_b.controller->AddPair(peer_b.local_candidate.endpoint,
                               peer_b.remote_candidate.endpoint,
                               peer_b.local_candidate.priority,
                               peer_b.remote_candidate.priority);

    sink.Log(label + "：A " + peer_a.local_candidate.endpoint.ToString() + " ↔ B " +
             peer_b.local_candidate.endpoint.ToString() +
             (lossy ? "（2% 丢包 / 20ms 延迟）" : "（直连 loopback）"));

    const auto started = Clock::now();
    const auto deadline = started + (lossy ? 3500ms : 2500ms);
    auto next_send = started;
    int rounds = 0;
    while (Clock::now() < deadline) {
        if (Clock::now() >= next_send && peer_a.checks_sent < 8) {
            SendCheck(peer_a, sink, !lossy);
            SendCheck(peer_b, sink, !lossy);
            next_send = Clock::now() + (lossy ? 180ms : 120ms);
        }
        DrainPeer(peer_a, 8ms, sink, !lossy);
        DrainPeer(peer_b, 8ms, sink, !lossy);
        ++rounds;
        if (peer_a.success && peer_b.success && peer_a.requests_received > 0 &&
            peer_b.requests_received > 0) {
            break;
        }
    }

    // 提名：controlling 侧成功检查后确认；controlled 侧已处理 USE-CANDIDATE。
    const std::int64_t now = NowNanos();
    const auto nomination = peer_a.controller->EvaluateNomination(now);
    if (nomination.decision == go2cpp::p2p::IceNominationDecision::kNominate) {
        if (peer_a.controller->ConfirmNomination(nomination.pair, now)) {
            sink.Log(label + "：A 提名并确认 pair " + nomination.pair.ToString());
        }
    }
    // 把「双方都成功的 pair」显式标记为 selected，UI 才能看到最终选定路径；
    // Select() 只改决策状态，不会再发包。
    if (peer_a.success) {
        (void)peer_a.controller->Select(peer_a.remote_candidate.endpoint, NowNanos());
    }
    if (peer_b.success) {
        (void)peer_b.controller->Select(peer_b.remote_candidate.endpoint, NowNanos());
    }

    outcome.punched = peer_a.success && peer_b.success;
    outcome.checks_sent = peer_a.checks_sent + peer_b.checks_sent;
    outcome.checks_succeeded = peer_a.checks_succeeded + peer_b.checks_succeeded;
    outcome.requests_received = peer_a.requests_received + peer_b.requests_received;
    outcome.rtt_ms = std::max(peer_a.rtt_ms, peer_b.rtt_ms);
    if (lossy && network_a && network_b) {
        const auto stats_a = network_a->Stats();
        const auto stats_b = network_b->Stats();
        outcome.forwarded_packets = stats_a.sent + stats_b.sent;
        outcome.dropped_packets = stats_a.dropped + stats_b.dropped;
    }

    auto pair_row = [&](PeerState& peer) {
        std::string state = "无";
        bool writable = false;
        bool selected = false;
        bool nominated = false;
        for (const IcePairSnapshot& snapshot : peer.controller->Snapshot(NowNanos())) {
            if (snapshot.remote == peer.remote_candidate.endpoint) {
                state = IcePairStateName(snapshot.state);
                writable = snapshot.writable;
                selected = snapshot.selected;
                nominated = snapshot.nominated;
                break;
            }
        }
        if (state == "selected" || state == "nominated") {
            return state;
        }
        std::ostringstream info;
        info << state;
        if (writable) { info << " / writable"; }
        if (nominated) { info << " / nominated"; }
        if (selected) { info << " / selected"; }
        return info.str();
    };

    sink.AddRow({label, "A", peer_a.local_candidate.endpoint.ToString(),
                 peer_a.remote_candidate.endpoint.ToString(),
                 std::to_string(peer_a.checks_sent) + " / " +
                     std::to_string(peer_a.requests_received) + " / " +
                     std::to_string(peer_a.checks_succeeded),
                 Fmt(peer_a.rtt_ms, 2) + " ms",
                 peer_a.peer_looking_endpoint.valid() ? peer_a.peer_looking_endpoint.ToString()
                                                      : "未观察到",
                 pair_row(peer_a)});
    sink.AddRow({label, "B", peer_b.local_candidate.endpoint.ToString(),
                 peer_b.remote_candidate.endpoint.ToString(),
                 std::to_string(peer_b.checks_sent) + " / " +
                     std::to_string(peer_b.requests_received) + " / " +
                     std::to_string(peer_b.checks_succeeded),
                 Fmt(peer_b.rtt_ms, 2) + " ms",
                 peer_b.peer_looking_endpoint.valid() ? peer_b.peer_looking_endpoint.ToString()
                                                      : "未观察到",
                 pair_row(peer_b)});

    sink.Log(label + "：检查发/收/成功 = " + std::to_string(outcome.checks_sent) + " / " +
             std::to_string(outcome.requests_received) + " / " +
             std::to_string(outcome.checks_succeeded) + "，最大 RTT " +
             Fmt(outcome.rtt_ms, 2) + " ms");
    if (lossy) {
        sink.Log("弱网统计：转发 " + std::to_string(outcome.forwarded_packets) + " 包，丢弃 " +
                 std::to_string(outcome.dropped_packets) + " 包");
    }

    // 让 SimulatedNetwork 先于 socket 析构：显式清空包装层。
    network_a.reset();
    network_b.reset();
    socket_a->Stop();
    socket_b->Stop();

    if (outcome.punched) {
        outcome.detail = "双向检查成功，打洞完成";
    } else {
        outcome.detail = "打洞失败：未同时收到双向检查响应";
    }
    return outcome;
}

}  // namespace

void RunPunchCard(CardSink& sink) {
    sink.Metric("RFC", "8445 §7 连通性检查");
    sink.Metric("信令", "LoopbackSignaling");
    sink.SetColumns(
        {"场景", "Peer", "本地候选", "远端候选", "检查 发/收/成功", "RTT", "对端观察地址", "pair 状态"});

    const PunchOutcome direct = RunPunchScenario(sink, "直连", false);
    const PunchOutcome lossy = RunPunchScenario(sink, "弱网", true);

    sink.Metric("直连打洞", direct.punched ? "成功" : "失败");
    sink.Metric("弱网打洞", lossy.punched ? "成功" : "失败");
    sink.Metric("检查总数", std::to_string(direct.checks_sent + lossy.checks_sent));
    sink.Metric("成功检查", std::to_string(direct.checks_succeeded + lossy.checks_succeeded));
    if (lossy.dropped_packets > 0 || lossy.forwarded_packets > 0) {
        sink.Metric("弱网转发/丢弃", std::to_string(lossy.forwarded_packets) + " / " +
                                         std::to_string(lossy.dropped_packets));
    }

    if (!direct.punched) {
        sink.Fail("直连场景打洞失败：" + direct.detail);
        return;
    }
    std::string summary = "直连打洞成功（" + std::to_string(direct.checks_succeeded) +
                          " 次成功检查，RTT " + Fmt(direct.rtt_ms, 2) + " ms）";
    if (lossy.punched) {
        summary += "；弱网下同样成功（" + std::to_string(lossy.checks_succeeded) +
                   " 次成功检查）";
    } else {
        summary += "；弱网场景未成功（" + lossy.detail + "）";
    }
    sink.Done(summary);
}

}  // namespace demo04
