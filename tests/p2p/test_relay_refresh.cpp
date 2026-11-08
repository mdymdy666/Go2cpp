/**
 * @file test_relay_refresh.cpp
 * @brief 中继 allocation 续租测试：跨过 2 个 lifetime 后数据面仍然可用。
 * @details 背景（真 bug）：`RelayServer::ExpireAllocations()` 在 allocation
 *          到期（本测试压到 1s）后直接关闭 relay socket。`P2PChannel` 若不调用
 *          `RelayClient::Refresh()`，中继态会在一个 lifetime 后**静默**断流：
 *          `Send()` 仍然返回 true（服务器回 kNoAllocation 但不告诉发送方），
 *          `Recv()` 永远等不到数据，上层收不到任何错误。
 *
 *          判别方式：把服务端 lifetime 压到 1s，跑 2.5 个 lifetime，要求
 *          （1）整个窗口持续双向可收发；（2）服务端 allocations_expired == 0；
 *          （3）续租次数按 lifetime/3 的节奏增长（>=2 且不失控）。
 *          把 `p2p_channel.cpp` 里的续租调用注释掉后，本用例必须在
 *          「超过 2 个 lifetime 后仍能收发」上失败——否则用例没有判别力。
 *
 *          场景覆盖：
 *          1. 默认配置（keepalive + 候选对探测开启，Recv 循环本来就取时钟）；
 *          2. 关闭 keepalive / peer_timeout / 候选对探测（Recv 循环不取时钟）：
 *             续租必须靠 `MaybeRefreshRelay` 内部惰性取时钟，覆盖该分支。
 *
 *          运行：`.build-relay-refresh/p2p_test_relay_refresh`
 *
 * @author go2cpp contributors
 * @date 2026-11-08
 * @copyright MIT License
 */

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/p2p_channel.hpp"
#include "go2cpp/p2p/signaling.hpp"
#include "go2cpp/p2p/turn.hpp"
#include "test_support.hpp"

namespace {

using namespace std::chrono_literals;

using go2cpp::p2p::Endpoint;
using go2cpp::p2p::LoopbackSignaling;
using go2cpp::p2p::P2PChannel;
using go2cpp::p2p::P2PConfig;
using go2cpp::p2p::P2PStats;
using go2cpp::p2p::RelayServer;
using go2cpp::p2p::RelayServerConfig;
using go2cpp::p2p::RelayServerStats;
using Clock = std::chrono::steady_clock;

/// 服务端 allocation 生命周期：1s 让「本该过期」在测试时长内确实发生。
constexpr std::chrono::milliseconds kLifetime{1000};
/// 观察时长：2.5 个 lifetime，跨过至少两次到期时刻。
constexpr std::chrono::milliseconds kObservation{2500};
/// 每轮双向 ping 的节拍。
constexpr std::chrono::milliseconds kTickInterval{100};

/// 一对纯中继通道 + 它们依赖的信令。
/// @details `P2PConfig::signaling` 是非拥有指针，信令必须比通道活得久；
///          成员析构顺序与声明相反，所以 channel 先析构、signaling 后析构。
struct RelayPair {
    std::unique_ptr<LoopbackSignaling> sig_a;
    std::unique_ptr<LoopbackSignaling> sig_b;
    std::unique_ptr<P2PChannel> a;
    std::unique_ptr<P2PChannel> b;
};

/// 纯中继配置：不采集 host 候选，只留 relay 候选，强制走 TURN。
/// @param no_clock true 时关闭 keepalive / peer_timeout / 候选对探测，
///        让 `P2PChannel::Recv()` 循环里的 m_need_clock 为 false。
P2PConfig MakeRelayConfig(LoopbackSignaling* signaling, const Endpoint& turn, bool no_clock) {
    P2PConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    config.signaling = signaling;
    config.gather_host_candidates = false;
    config.gather_loopback_candidates = false;
    config.enable_relay = true;
    config.turn_server = turn;
    config.auto_exchange_candidates = true;
    config.connect_timeout = std::chrono::milliseconds(3000);
    config.gather_timeout = std::chrono::milliseconds(500);
    config.check_interval = std::chrono::milliseconds(50);
    if (no_clock) {
        config.keepalive_interval = std::chrono::milliseconds(0);
        config.peer_timeout = std::chrono::milliseconds(0);
        config.ice_switchover.enabled = false;
    } else {
        config.keepalive_interval = std::chrono::milliseconds(5000);
        config.peer_timeout = std::chrono::milliseconds(30000);
    }
    return config;
}

/// 建一对纯中继通道；失败写 error 供调用方 Skip（环境问题不等于功能回归）。
bool BuildRelayPair(RelayPair* pair, const Endpoint& turn, bool no_clock, std::string* error) {
    auto signaling = LoopbackSignaling::CreatePair();
    pair->sig_a = std::move(signaling.first);
    pair->sig_b = std::move(signaling.second);
    pair->a = std::make_unique<P2PChannel>(MakeRelayConfig(pair->sig_a.get(), turn, no_clock));
    pair->b = std::make_unique<P2PChannel>(MakeRelayConfig(pair->sig_b.get(), turn, no_clock));
    pair->a->GatherCandidates();
    pair->b->GatherCandidates();
    std::atomic<bool> ok_a{false};
    std::atomic<bool> ok_b{false};
    std::thread thread_a([&]() { ok_a.store(pair->a->Connect(std::chrono::milliseconds(3000))); });
    std::thread thread_b([&]() { ok_b.store(pair->b->Connect(std::chrono::milliseconds(3000))); });
    thread_a.join();
    thread_b.join();
    if (!ok_a.load() || !ok_b.load()) {
        *error = "A=" + pair->a->LastError() + " B=" + pair->b->LastError();
        return false;
    }
    return true;
}

/// 发一条消息并轮询等到对端收到；容忍续租窗口内的单包丢失（重试是真实用法）。
bool SendAndReceive(P2PChannel* from, P2PChannel* to, const std::string& message, int attempts) {
    char buffer[512] = {};
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (!from->Send(message.data(), message.size())) {
            continue;
        }
        for (int round = 0; round < 12; ++round) {
            const std::size_t received =
                to->Recv(buffer, sizeof(buffer), std::chrono::milliseconds(10));
            if (received == message.size() &&
                std::memcmp(buffer, message.data(), message.size()) == 0) {
                return true;
            }
        }
    }
    return false;
}

/// 一轮观察的统计：窗口内每个节拍的成败 + 窗口结束后的最终双向可达性。
struct Observation {
    int ticks = 0;
    int successful_ticks = 0;
    int failed_ticks = 0;
    bool final_a2b = false;
    bool final_b2a = false;
};

/// 按节拍持续双向 ping，最后再做一次严格的双向收发（核心断言来源）。
Observation ObserveDataPlane(P2PChannel* a, P2PChannel* b, std::chrono::milliseconds duration) {
    Observation result;
    const Clock::time_point deadline = Clock::now() + duration;
    for (std::uint32_t index = 0;; ++index) {
        if (Clock::now() >= deadline) {
            break;
        }
        const Clock::time_point tick_start = Clock::now();
        const std::string a_message = "a-" + std::to_string(index);
        const std::string b_message = "b-" + std::to_string(index);
        const bool a2b = SendAndReceive(a, b, a_message, 3);
        const bool b2a = SendAndReceive(b, a, b_message, 3);
        ++result.ticks;
        if (a2b && b2a) {
            ++result.successful_ticks;
        } else {
            ++result.failed_ticks;
        }
        const auto elapsed = Clock::now() - tick_start;
        if (elapsed < kTickInterval) {
            std::this_thread::sleep_for(kTickInterval - elapsed);
        }
    }
    // 窗口结束后（> 2 个 lifetime）的最终验收：给足重试，排除单包抖动。
    result.final_a2b = SendAndReceive(a, b, "final-a2b", 20);
    result.final_b2a = SendAndReceive(b, a, "final-b2a", 20);
    return result;
}

/// 只在中继态才会增长的续租计数快照（便于在失败信息里带上双方数据）。
struct RefreshSnapshot {
    std::uint64_t sent_a = 0;
    std::uint64_t sent_b = 0;
    std::uint64_t failed_a = 0;
    std::uint64_t failed_b = 0;
};

RefreshSnapshot SnapshotRefresh(const P2PChannel& a, const P2PChannel& b) {
    const P2PStats stats_a = a.Stats();
    const P2PStats stats_b = b.Stats();
    RefreshSnapshot snapshot;
    snapshot.sent_a = stats_a.relay_refresh_sent;
    snapshot.sent_b = stats_b.relay_refresh_sent;
    snapshot.failed_a = stats_a.relay_refresh_failed;
    snapshot.failed_b = stats_b.relay_refresh_failed;
    return snapshot;
}

/**
 * @brief 主用例：中继 allocation lifetime=1s，观察 2.5s 后数据面必须仍通。
 *
 * @param no_clock [in] true 时关闭所有让 Recv 循环取时钟的配置，专门验证
 *        「惰性取时钟」的续租路径；false 时用默认 keepalive/探测配置。
 *
 * ## 断言链
 * 1. 建链成功且两端都是 kRelayed、服务端恰好 2 个 allocation；
 * 2. 观察窗口内 ≥75% 的节拍双向成功（容忍续租窗口丢单包，不允许长期断流）；
 * 3. 窗口结束后（> 2 个 lifetime）最终双向收发必须成功——**核心断言**；
 * 4. 服务端 allocations_expired == 0、allocation_count == 2；
 * 5. 双方 relay_refresh_sent >= 2（按 lifetime/3 调度）且 <= 20（未退化成每包）；
 * 6. relay_refresh_failed == 0、LastError 为空、状态仍是 kRelayed。
 */
void TestRelayRefreshKeepsDataPlane(bool no_clock) {
    std::printf("[INFO] === 场景 %s ===\n", no_clock ? "2（关闭 keepalive/探测，Recv 不取时钟）"
                                                      : "1（默认配置）");
    std::string error;
    RelayServerConfig relay_config;
    relay_config.bind_endpoint = Endpoint::Loopback(0);
    relay_config.allocation_lifetime = kLifetime;
    RelayServer relay(relay_config);
    P2P_CHECK_MSG(relay.Start(&error), error.c_str());
    if (!relay.started()) {
        return;
    }

    RelayPair pair;
    if (!BuildRelayPair(&pair, relay.listen_endpoint(), no_clock, &error)) {
        p2p_test::Skip("纯中继建链失败: " + error);
        relay.Stop();
        return;
    }
    P2P_CHECK_MSG(pair.a->IsRelayed(), "A 没有进入 kRelayed");
    P2P_CHECK_MSG(pair.b->IsRelayed(), "B 没有进入 kRelayed");
    P2P_CHECK_MSG(relay.allocation_count() == 2, "建链后服务端 allocation 数不是 2");

    const bool baseline = SendAndReceive(pair.a.get(), pair.b.get(), "relay-lifetime-baseline", 20);
    P2P_CHECK_MSG(baseline, "续租前中继数据面就不通，测试前提不成立");
    if (!baseline) {
        pair.a.reset();
        pair.b.reset();
        relay.Stop();
        return;
    }

    const Clock::time_point started = Clock::now();
    const Observation observed = ObserveDataPlane(pair.a.get(), pair.b.get(), kObservation);
    const long long elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     Clock::now() - started)
                                     .count();
    const RefreshSnapshot refresh = SnapshotRefresh(*pair.a, *pair.b);
    const RelayServerStats relay_stats = relay.stats();
    std::printf(
        "[INFO] 观察 %lldms：ticks=%d 成功=%d 失败=%d | refresh A=%llu B=%llu 失败=%llu "
        "| 服务端 allocations=%zu expired=%llu\n",
        elapsed_ms, observed.ticks, observed.successful_ticks, observed.failed_ticks,
        static_cast<unsigned long long>(refresh.sent_a),
        static_cast<unsigned long long>(refresh.sent_b),
        static_cast<unsigned long long>(refresh.failed_a + refresh.failed_b),
        relay.allocation_count(),
        static_cast<unsigned long long>(relay_stats.allocations_expired));

    // 窗口内允许少量节拍失败（续租会短暂占用接收线程），但必须绝大多数成功。
    P2P_CHECK_MSG(observed.ticks > 0, "观察窗口内没有产生任何节拍");
    P2P_CHECK_MSG(observed.successful_ticks * 4 >= observed.ticks * 3,
                  ("窗口内成功率过低：" + std::to_string(observed.successful_ticks) + "/" +
                   std::to_string(observed.ticks))
                      .c_str());
    // 核心断言：超过 2 个 lifetime 后仍能双向收发。
    P2P_CHECK_MSG(observed.final_a2b, "超过 2 个 lifetime 后 A→B 中继数据面断流（续租没生效）");
    P2P_CHECK_MSG(observed.final_b2a, "超过 2 个 lifetime 后 B→A 中继数据面断流（续租没生效）");
    // 服务端 allocation 一个都不能过期——过期就是静默断流的根因。
    P2P_CHECK_MSG(relay_stats.allocations_expired == 0,
                  ("服务端出现 allocation 过期: " +
                   std::to_string(relay_stats.allocations_expired))
                      .c_str());
    P2P_CHECK_MSG(relay.allocation_count() == 2, "服务端 allocation 数掉了（中继已被回收）");
    // 续租确实按 lifetime/3 的节奏发生：2.5 个 lifetime 至少 2 次。
    P2P_CHECK_MSG(refresh.sent_a >= 2, "A 的续租次数不足（没有按 lifetime/3 调度）");
    P2P_CHECK_MSG(refresh.sent_b >= 2, "B 的续租次数不足（没有按 lifetime/3 调度）");
    // 也不能退化成「每轮都刷新」。
    P2P_CHECK_MSG(refresh.sent_a <= 20, "A 的续租次数过多（调度间隔失效）");
    P2P_CHECK_MSG(refresh.sent_b <= 20, "B 的续租次数过多（调度间隔失效）");
    P2P_CHECK_MSG(refresh.failed_a == 0,
                  ("A 有续租失败: " + pair.a->LastError()).c_str());
    P2P_CHECK_MSG(refresh.failed_b == 0,
                  ("B 有续租失败: " + pair.b->LastError()).c_str());
    P2P_CHECK_MSG(pair.a->LastError().empty(), ("A 有错误: " + pair.a->LastError()).c_str());
    P2P_CHECK_MSG(pair.b->LastError().empty(), ("B 有错误: " + pair.b->LastError()).c_str());
    P2P_CHECK_MSG(pair.a->state() == go2cpp::p2p::P2PState::kRelayed,
                  "续租不应改变连接状态");
    P2P_CHECK(pair.b->state() == go2cpp::p2p::P2PState::kRelayed);
    P2P_CHECK(pair.a->SessionId() != 0);
    P2P_CHECK(pair.b->SessionId() != 0);

    pair.a->Close();
    pair.b->Close();
    relay.Stop();
}

}  // namespace

int main() {
    TestRelayRefreshKeepsDataPlane(false);
    TestRelayRefreshKeepsDataPlane(true);
    return p2p_test::Summary("relay_refresh");
}
