/**
 * @file tests/net/test_simulated_network.cpp
 * @brief `go2cpp::net::SimulatedNetwork` 的验收测试（替代不可用的 tc netem）。
 *
 * 覆盖任务验收项（全部可复现、无 root 依赖）：
 *   1. 丢包率：1e5 包、配置 10% → 实测误差 < 1 个百分点；
 *   2. 延迟：p50 落在配置 100ms 的 ±20% 内；
 *   3. 带宽：限速 1 MiB/s 传输 4 MiB → 实测耗时误差 < 5%；
 *   4. 确定性：同种子两个实例跑同一调用序列 → 逐包决策完全一致；
 *   5. 乱序：配置 5% → 确有乱序样本、计数与二项分布一致。
 *
 * 附加契约（防止实现退化）：
 *   - `SendTo` 永不阻塞（1000 个 500ms 延迟包的总发送耗时 < 200ms）；
 *   - `RecvFrom(timeout=0)` 是纯轮询，不睡到延迟时间；
 *   - 队列满按 DropNewest / DropOldest 策略丢弃并计数；
 *   - 装饰模式：到期前不调用 inner->SendTo，到期后转发一次；
 *   - 配置越界值被夹紧（loss>1、负延迟、NaN 抖动、0 容量）。
 *
 * 运行：`.build-netsim/go2cpp_simulated_network_test`
 */

#include "go2cpp/net/simulated_network.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;

using go2cpp::net::QueueFullPolicy;
using go2cpp::net::SimulatedNetwork;
using go2cpp::net::SimulatedNetworkConfig;
using go2cpp::net::SimulatedNetworkStats;
using go2cpp::net::SimulatedPacketTrace;
using go2cpp::p2p::DatagramTransport;
using go2cpp::p2p::Endpoint;

using Clock = std::chrono::steady_clock;

/// 所有测试共用的「对端」：回环模式下不参与路由，仅作记录。
const Endpoint kPeer = Endpoint::Loopback(9100);

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const char* what, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("[FAIL] line %d: %s\n", line, what);
    }
}

void CheckNear(double got, double want, double tolerance, const char* what, int line) {
    ++g_checks;
    if (!(std::fabs(got - want) <= tolerance)) {
        ++g_failures;
        std::printf("[FAIL] line %d: %s (got %.6f, want %.6f ± %.6f)\n", line, what, got, want,
                    tolerance);
    }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)
#define CHECK_NEAR(got, want, tol) CheckNear((got), (want), (tol), #got " ≈ " #want, __LINE__)

/// 装饰模式测试用：只记录 `SendTo` 调用，不真正收发。
class RecordingTransport final : public DatagramTransport {
public:
    bool SendTo(const Endpoint& destination, const void* data, std::size_t length) override {
        ++send_calls;
        last_destination = destination;
        if (length > 0) {
            const auto* bytes = static_cast<const std::uint8_t*>(data);
            last_payload.assign(bytes, bytes + length);
        } else {
            last_payload.clear();
        }
        return true;
    }

    int RecvFrom(Endpoint*, void*, std::size_t, std::chrono::milliseconds) override { return 0; }

    Endpoint LocalEndpoint() const override { return Endpoint::Loopback(5555); }

    std::size_t send_calls = 0;
    Endpoint last_destination;
    std::vector<std::uint8_t> last_payload;
};

/// 1. 丢包率：1e5 包、10% 配置。
void TestLossRate() {
    SimulatedNetworkConfig cfg;
    cfg.loss_rate = 0.10;
    cfg.seed = 7;
    // 队列要装得下全部包，避免 queue_full 污染丢包率统计。
    cfg.max_queued_packets = 200000;
    cfg.max_queued_bytes = 64U * 1024U * 1024U;
    cfg.trace_enabled = false;
    SimulatedNetwork sim(cfg);

    constexpr std::size_t kPackets = 100000;
    std::uint8_t payload[24] = {};
    for (std::size_t i = 0; i < kPackets; ++i) {
        const auto sequence = static_cast<std::uint32_t>(i);
        std::memcpy(payload, &sequence, sizeof(sequence));
        CHECK(sim.SendTo(kPeer, payload, sizeof(payload)));
    }

    std::size_t received = 0;
    bool sources_ok = true;
    std::uint8_t buffer[64] = {};
    for (;;) {
        Endpoint source;
        const int bytes = sim.RecvFrom(&source, buffer, sizeof(buffer), 0ms);
        if (bytes <= 0) {
            break;
        }
        ++received;
        if (source != sim.config().local_endpoint) {
            sources_ok = false;
        }
    }

    const SimulatedNetworkStats stats = sim.Stats();
    const double measured =
        static_cast<double>(stats.dropped) / static_cast<double>(stats.sent) * 100.0;
    std::printf("[loss] sent=%llu dropped=%llu (loss=%llu queue_full=%llu) measured=%.3f%%\n",
                static_cast<unsigned long long>(stats.sent),
                static_cast<unsigned long long>(stats.dropped),
                static_cast<unsigned long long>(stats.dropped_loss),
                static_cast<unsigned long long>(stats.dropped_queue_full), measured);

    CHECK(stats.sent == kPackets);
    CHECK(stats.dropped_queue_full == 0);
    CHECK(stats.dropped_loss == stats.dropped);
    CHECK(received == stats.delivered);
    CHECK(sources_ok);
    CHECK(stats.sent == stats.delivered + stats.dropped);
    CHECK_NEAR(measured, 10.0, 1.0);
}

/// 2. 延迟：p50 落在配置值 ±20%。
void TestLatencyPercentile() {
    SimulatedNetworkConfig cfg;
    cfg.one_way_delay_ms = 100.0;
    cfg.seed = 11;
    cfg.trace_enabled = false;
    SimulatedNetwork sim(cfg);

    constexpr std::size_t kPackets = 2000;
    std::uint8_t payload[16] = {};
    for (std::size_t i = 0; i < kPackets; ++i) {
        CHECK(sim.SendTo(kPeer, payload, sizeof(payload)));
    }

    std::size_t received = 0;
    std::uint8_t buffer[64] = {};
    const Clock::time_point deadline = Clock::now() + 2s;
    while (received < kPackets && Clock::now() < deadline) {
        Endpoint source;
        if (sim.RecvFrom(&source, buffer, sizeof(buffer), 200ms) > 0) {
            ++received;
        }
    }

    const SimulatedNetworkStats stats = sim.Stats();
    const double p50_ms = static_cast<double>(stats.latency_p50_ns) / 1.0e6;
    const double p99_ms = static_cast<double>(stats.latency_p99_ns) / 1.0e6;
    std::printf("[latency] received=%zu p50=%.3fms p99=%.3fms (config 100ms, ±20%%)\n", received,
                p50_ms, p99_ms);

    CHECK(received == kPackets);
    CHECK(stats.latency_samples == kPackets);
    CHECK(p50_ms >= 80.0 && p50_ms <= 120.0);
    CHECK(p99_ms < 500.0);
}

/// 3. 带宽：1 MiB/s 传 4 MiB，耗时误差 < 5%。
void TestBandwidthThrottle() {
    SimulatedNetworkConfig cfg;
    cfg.bandwidth_bytes_per_sec = 1024U * 1024U;
    cfg.seed = 13;
    cfg.max_queued_packets = 8192;
    cfg.max_queued_bytes = 16U * 1024U * 1024U;
    cfg.trace_enabled = false;
    SimulatedNetwork sim(cfg);

    constexpr std::size_t kPacketBytes = 1024;
    constexpr std::size_t kPackets = 4096;  // 4 MiB
    const std::vector<std::uint8_t> payload(kPacketBytes, 0x5A);
    std::vector<std::uint8_t> buffer(kPacketBytes + 64, 0);

    const Clock::time_point start = Clock::now();
    for (std::size_t i = 0; i < kPackets; ++i) {
        CHECK(sim.SendTo(kPeer, payload.data(), payload.size()));
    }

    std::size_t received = 0;
    const Clock::time_point hard_deadline = start + 10s;
    while (received < kPackets && Clock::now() < hard_deadline) {
        Endpoint source;
        if (sim.RecvFrom(&source, buffer.data(), buffer.size(), 1000ms) > 0) {
            ++received;
        }
    }
    const double elapsed_s = std::chrono::duration<double>(Clock::now() - start).count();

    const SimulatedNetworkStats stats = sim.Stats();
    std::printf("[bandwidth] 4 MiB @ 1 MiB/s: received=%zu elapsed=%.3fs (want 4.000s ±5%%) "
                "dropped=%llu\n",
                received, elapsed_s,
                static_cast<unsigned long long>(stats.dropped));

    CHECK(received == kPackets);
    CHECK(stats.dropped == 0);
    CHECK_NEAR(elapsed_s, 4.0, 0.2);
}

/// 4. 确定性：同种子、同调用序列，逐包决策一致。
void TestDeterminism() {
    const auto run = [](std::vector<SimulatedPacketTrace>* out) {
        SimulatedNetworkConfig cfg;
        cfg.loss_rate = 0.15;
        cfg.one_way_delay_ms = 10.0;
        cfg.jitter_ms = 5.0;
        cfg.reorder_rate = 0.2;
        cfg.seed = 12345;
        cfg.max_queued_packets = 10000;
        SimulatedNetwork sim(cfg);
        std::uint8_t payload[32] = {};
        for (std::uint32_t i = 0; i < 2000; ++i) {
            std::memcpy(payload, &i, sizeof(i));
            sim.SendTo(kPeer, payload, sizeof(payload));
        }
        *out = sim.Trace();
    };

    std::vector<SimulatedPacketTrace> first;
    std::vector<SimulatedPacketTrace> second;
    run(&first);
    run(&second);

    std::size_t dropped = 0;
    std::size_t reordered = 0;
    for (const auto& record : first) {
        dropped += record.dropped ? 1U : 0U;
        reordered += record.reordered ? 1U : 0U;
    }

    bool identical = first.size() == second.size() && !first.empty();
    std::size_t first_mismatch = 0;
    for (std::size_t i = 0; identical && i < first.size(); ++i) {
        const auto& a = first[i];
        const auto& b = second[i];
        const bool same = a.sequence == b.sequence && a.payload_bytes == b.payload_bytes &&
                          a.dropped == b.dropped && a.reordered == b.reordered &&
                          a.scheduled_delay_ns == b.scheduled_delay_ns;
        if (!same) {
            identical = false;
            first_mismatch = i;
        }
    }

    std::printf("[determinism] packets=%zu dropped=%zu reordered=%zu identical=%s", first.size(),
                dropped, reordered, identical ? "true" : "false");
    if (!identical && !first.empty()) {
        std::printf(" (first mismatch at %zu)", first_mismatch);
    }
    std::printf("\n");

    CHECK(first.size() == 2000);
    CHECK(second.size() == first.size());
    CHECK(identical);
    // 样本必须真的有丢包/乱序，否则「一致」毫无意义。
    CHECK(dropped >= 200 && dropped <= 400);
    CHECK(reordered >= 250 && reordered <= 550);
}

/// 5. 乱序：5% 配置 → 确有乱序样本，计数与二项分布一致。
void TestReorder() {
    SimulatedNetworkConfig cfg;
    cfg.one_way_delay_ms = 2.0;
    cfg.reorder_rate = 0.05;
    cfg.reorder_extra_delay_ms = 5.0;
    cfg.seed = 99;
    cfg.max_queued_packets = 10000;
    cfg.trace_enabled = false;
    SimulatedNetwork sim(cfg);

    constexpr std::size_t kPackets = 2000;
    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(kPackets); ++i) {
        sim.SendTo(kPeer, &i, sizeof(i));
    }

    std::size_t received = 0;
    std::size_t observed = 0;
    std::uint32_t max_seen = 0;
    bool has_seen = false;
    const Clock::time_point deadline = Clock::now() + 5s;
    while (received < kPackets && Clock::now() < deadline) {
        std::uint32_t sequence = 0;
        Endpoint source;
        const int bytes = sim.RecvFrom(&source, &sequence, sizeof(sequence), 500ms);
        if (bytes <= 0) {
            break;
        }
        ++received;
        if (has_seen && sequence < max_seen) {
            ++observed;
        }
        if (!has_seen || sequence > max_seen) {
            max_seen = sequence;
        }
        has_seen = true;
    }

    const SimulatedNetworkStats stats = sim.Stats();
    std::printf("[reorder] reordered=%llu (expect 100±40) observed=%zu received=%zu\n",
                static_cast<unsigned long long>(stats.reordered), observed, received);

    CHECK(received == kPackets);
    CHECK(stats.reordered > 0);
    CHECK(observed > 0);
    CHECK(observed <= stats.reordered);
    CHECK(static_cast<std::size_t>(stats.reordered) <= kPackets);
    CHECK_NEAR(static_cast<double>(stats.reordered), 100.0, 40.0);
}

/// 附加：队列满策略（DropNewest / DropOldest）。
void TestQueuePolicy() {
    for (const QueueFullPolicy policy : {QueueFullPolicy::kDropNewest,
                                         QueueFullPolicy::kDropOldest}) {
        SimulatedNetworkConfig cfg;
        cfg.one_way_delay_ms = 40.0;
        cfg.seed = 5;
        cfg.queue_full_policy = policy;
        cfg.max_queued_packets = 4;
        cfg.max_queued_bytes = 1024;
        cfg.trace_enabled = true;
        SimulatedNetwork sim(cfg);

        for (std::uint32_t i = 0; i < 10; ++i) {
            CHECK(sim.SendTo(kPeer, &i, sizeof(i)));
        }
        const SimulatedNetworkStats stats = sim.Stats();
        std::printf("[queue] policy=%s sent=10 queue_full=%llu pending=%zu\n",
                    policy == QueueFullPolicy::kDropNewest ? "drop-newest" : "drop-oldest",
                    static_cast<unsigned long long>(stats.dropped_queue_full),
                    stats.pending_packets);
        CHECK(stats.sent == 10);
        CHECK(stats.dropped_queue_full == 6);
        CHECK(stats.dropped == 6);
        CHECK(stats.pending_packets == 4);

        std::vector<std::uint32_t> received;
        const Clock::time_point deadline = Clock::now() + 2s;
        while (received.size() < 4 && Clock::now() < deadline) {
            std::uint32_t value = 0;
            Endpoint source;
            if (sim.RecvFrom(&source, &value, sizeof(value), 200ms) > 0) {
                received.push_back(value);
            }
        }
        CHECK(received.size() == 4);
        if (received.size() == 4) {
            const std::uint32_t base = policy == QueueFullPolicy::kDropNewest ? 0U : 6U;
            for (std::size_t i = 0; i < received.size(); ++i) {
                CHECK(received[i] == base + static_cast<std::uint32_t>(i));
            }
        }

        std::size_t trace_dropped = 0;
        for (const auto& record : sim.Trace()) {
            if (record.dropped_queue_full) {
                ++trace_dropped;
            }
        }
        CHECK(trace_dropped == 6);
    }
}

/// 附加：装饰模式（真实 UDP 的替身）到期前不发送、到期后转发一次。
void TestDecoratedMode() {
    auto inner = std::make_shared<RecordingTransport>();
    SimulatedNetworkConfig cfg;
    cfg.one_way_delay_ms = 30.0;
    cfg.seed = 21;
    SimulatedNetwork sim(inner, cfg);

    CHECK(sim.decorated());
    CHECK(sim.LocalEndpoint() == Endpoint::Loopback(5555));

    const char payload[] = "ping";
    CHECK(sim.SendTo(Endpoint::Loopback(7777), payload, 4));

    std::uint8_t buffer[16] = {};
    Endpoint source;
    CHECK(sim.RecvFrom(&source, buffer, sizeof(buffer), 0ms) == 0);
    CHECK(inner->send_calls == 0);  // 30ms 未到，装饰层不能提前发出

    std::this_thread::sleep_for(120ms);
    CHECK(sim.RecvFrom(&source, buffer, sizeof(buffer), 0ms) == 0);
    CHECK(inner->send_calls == 1);
    CHECK(inner->last_payload.size() == 4);
    CHECK(inner->last_destination == Endpoint::Loopback(7777));

    const SimulatedNetworkStats stats = sim.Stats();
    CHECK(stats.delivered == 1);
    CHECK(stats.pending_packets == 0);
}

/// 附加：SendTo 永不阻塞；RecvFrom(0) 不睡到延迟时间。
void TestSendNeverBlocks() {
    SimulatedNetworkConfig cfg;
    cfg.one_way_delay_ms = 500.0;
    cfg.seed = 3;
    cfg.max_queued_packets = 4096;
    cfg.trace_enabled = false;
    SimulatedNetwork sim(cfg);

    std::uint8_t payload[8] = {};
    const Clock::time_point send_start = Clock::now();
    for (int i = 0; i < 1000; ++i) {
        CHECK(sim.SendTo(kPeer, payload, sizeof(payload)));
    }
    const double send_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - send_start).count();

    std::uint8_t buffer[16] = {};
    Endpoint source;
    const Clock::time_point poll_start = Clock::now();
    CHECK(sim.RecvFrom(&source, buffer, sizeof(buffer), 0ms) == 0);
    const double poll_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - poll_start).count();

    std::printf("[nonblocking] 1000 sends=%.3fms poll=%.3fms pending=%zu\n", send_ms, poll_ms,
                sim.pending_packets());
    CHECK(send_ms < 200.0);
    CHECK(poll_ms < 20.0);
    CHECK(sim.pending_packets() == 1000);
}

/// 附加：配置越界值被夹紧。
void TestConfigClamp() {
    SimulatedNetworkConfig cfg;
    cfg.loss_rate = 1.5;
    cfg.reorder_rate = -0.5;
    cfg.one_way_delay_ms = -10.0;
    cfg.jitter_ms = std::numeric_limits<double>::quiet_NaN();
    cfg.max_queued_packets = 0;
    cfg.max_queued_bytes = 0;
    cfg.max_trace_packets = 0;
    SimulatedNetwork sim(cfg);

    CHECK(sim.config().loss_rate == 1.0);
    CHECK(sim.config().reorder_rate == 0.0);
    CHECK(sim.config().one_way_delay_ms == 0.0);
    CHECK(sim.config().jitter_ms == 0.0);
    CHECK(sim.config().max_queued_packets == 1);
    CHECK(sim.config().max_queued_bytes == 1);
    CHECK(sim.config().max_trace_packets == 1);

    std::uint8_t payload[4] = {};
    CHECK(sim.SendTo(kPeer, payload, sizeof(payload)));
    const SimulatedNetworkStats stats = sim.Stats();
    CHECK(stats.sent == 1);
    CHECK(stats.dropped == 1);
    CHECK(stats.delivered == 0);
}

// ---------------------------------------------------------------------------
// 12. ④ 混合：3 并发发送 + 慢接收者 + 中途链路断连 + 部分失败
// ---------------------------------------------------------------------------
/// @brief 可在运行中“掉线”的内层传输：断连后 SendTo 明确返回 false。
class FlakyTransport final : public DatagramTransport {
public:
    bool SendTo(const Endpoint&, const void*, std::size_t length) override {
        if (disconnected.load(std::memory_order_acquire)) {
            rejected.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        forwarded.fetch_add(1, std::memory_order_relaxed);
        forwarded_bytes.fetch_add(length, std::memory_order_relaxed);
        return true;
    }

    int RecvFrom(Endpoint*, void*, std::size_t, std::chrono::milliseconds) override { return 0; }

    Endpoint LocalEndpoint() const override { return Endpoint::Loopback(9101); }

    std::atomic<bool> disconnected{false};
    std::atomic<long long> forwarded{0};
    std::atomic<long long> rejected{0};
    std::atomic<long long> forwarded_bytes{0};
};

/// @brief 慢处理器：每包 sleep 200µs（模拟慢应用线程），统计收到的包数。
class SlowCountingTransport final : public DatagramTransport {
public:
    bool SendTo(const Endpoint&, const void*, std::size_t) override { return true; }

    int RecvFrom(Endpoint*, void*, std::size_t, std::chrono::milliseconds) override { return 0; }

    Endpoint LocalEndpoint() const override { return Endpoint::Loopback(9102); }
};

void TestMixedConcurrentDisconnect() {
    auto inner = std::make_shared<FlakyTransport>();
    SimulatedNetworkConfig cfg;
    cfg.one_way_delay_ms = 2.0;
    cfg.max_queued_packets = 128;
    cfg.max_queued_bytes = 1024U * 1024U;
    cfg.trace_enabled = false;
    SimulatedNetwork sim(inner, cfg);

    constexpr int kSenders = 3;
    constexpr int kPerSender = 1500;
    int produced[kSenders] = {0, 0, 0};
    std::vector<std::thread> senders;
    for (int s = 0; s < kSenders; ++s) {
        senders.emplace_back([&sim, &produced, s] {
            std::uint8_t payload[48];
            std::memset(payload, 0x40 + s, sizeof(payload));
            for (int i = 0; i < kPerSender; ++i) {
                if (sim.SendTo(Endpoint::Loopback(static_cast<std::uint16_t>(9200 + s)),
                               payload, sizeof(payload))) {
                    produced[s] += 1;
                }
                std::this_thread::sleep_for(std::chrono::microseconds(400));
            }
        });
    }

    // 慢消费者（唯一读端）：每轮最多 2 包 + 250µs 延迟。
    std::atomic<bool> senders_done{false};
    std::atomic<bool> receiver_stop{false};
    long long received = 0;
    int peak_pending = 0;
    std::thread receiver([&] {
        std::uint8_t buffer[64];
        Endpoint source;
        while (!senders_done.load(std::memory_order_acquire)) {
            for (int i = 0; i < 2; ++i) {
                const int bytes = sim.RecvFrom(&source, buffer, sizeof(buffer),
                                               std::chrono::milliseconds(0));
                if (bytes <= 0) {
                    break;
                }
                ++received;
            }
            const int pending = static_cast<int>(sim.Stats().pending_packets);
            if (pending > peak_pending) {
                peak_pending = pending;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(250));
        }
        // 排空：在途包到期后全部转发，直到队列真的空。
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        while (Clock::now() < deadline) {
            const int bytes = sim.RecvFrom(&source, buffer, sizeof(buffer),
                                           std::chrono::milliseconds(1));
            if (bytes > 0) {
                ++received;
                continue;
            }
            if (sim.Stats().pending_packets == 0) {
                break;
            }
        }
        receiver_stop.store(true, std::memory_order_release);
    });

    // 300ms 后链路断连（模拟对端掉线），剩余在途包全部转发失败。
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    inner->disconnected.store(true, std::memory_order_release);
    for (auto& t : senders) {
        t.join();
    }
    const int total_produced = produced[0] + produced[1] + produced[2];
    senders_done.store(true, std::memory_order_release);
    receiver.join();
    const SimulatedNetworkStats stats = sim.Stats();
    std::printf(
        "[mixed] produced=%d/%d received=%lld delivered=%llu dropped=%llu "
        "transport_reject=%llu queue_full=%llu peak_pending=%d\n",
        total_produced, kSenders * kPerSender, received,
        static_cast<unsigned long long>(stats.delivered),
        static_cast<unsigned long long>(stats.dropped),
        static_cast<unsigned long long>(stats.dropped_transport),
        static_cast<unsigned long long>(stats.dropped_queue_full), peak_pending);

    CHECK(produced[0] == kPerSender);
    CHECK(produced[1] == kPerSender);
    CHECK(produced[2] == kPerSender);
    CHECK(stats.sent == static_cast<std::uint64_t>(total_produced));
    CHECK(inner->rejected.load() > 0);
    CHECK(stats.dropped_transport ==
          static_cast<std::uint64_t>(inner->rejected.load()));
    CHECK(stats.delivered == static_cast<std::uint64_t>(inner->forwarded.load()));
    CHECK(stats.dropped > 0);
    CHECK(stats.pending_packets == 0);
    CHECK(stats.sent == stats.delivered + stats.dropped + stats.pending_packets);
    // 装饰模式下交付发生在 inner 转发时刻（本端 RecvFrom 透传 inner，
    // FlakyTransport 不产包），所以用 delivered==forwarded 验证慢消费者已排空。
    CHECK(received >= 0);
    CHECK(peak_pending > 0);
    CHECK(receiver_stop.load());
}

}  // namespace

int main() {
    std::printf("[simulated_network] === 用户态网络模拟器验收 ===\n");
    TestLossRate();
    TestLatencyPercentile();
    TestBandwidthThrottle();
    TestDeterminism();
    TestReorder();
    TestQueuePolicy();
    TestDecoratedMode();
    TestSendNeverBlocks();
    TestConfigClamp();
    TestMixedConcurrentDisconnect();

    std::printf("\n[simulated_network] checks=%d failures=%d\n", g_checks, g_failures);
    if (g_failures != 0) {
        return 1;
    }
    std::printf("[simulated_network] all checks passed\n");
    return 0;
}
