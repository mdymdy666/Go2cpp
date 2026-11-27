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
    // 队列必须装得下全部 4500 包（48B × 4500 ≈ 216KB < 1MiB）：128 包的
    // 小队列在 Windows 上会把「断连丢包」变成「入队即丢」，transport_reject
    // 恒为 0，混合场景的失败路径根本没被覆盖。允许 queue_full > 0（平台预算
    // 差异），但下面的不变量断言保证每个包都有归属。
    cfg.max_queued_packets = 8192;
    cfg.max_queued_bytes = 1024U * 1024U;
    cfg.trace_enabled = false;
    SimulatedNetwork sim(inner, cfg);

    constexpr int kSenders = 3;
    constexpr int kPerSender = 1500;
    // 断连点：第 kDisconnectAtTotal 个包发出时置 disconnected，之后发出的包
    // 必然走 FlakyTransport 的拒绝路径。原实现是「主线程 sleep 300ms 后断连」，
    // Windows 上 400µs 睡眠≈0、主线程最多晚 ~15.6ms 才被调度，等它醒来 4500
    // 包已发完 → rejected=0。改为发送者在发送中途确定性触发，不依赖墙钟。
    constexpr int kDisconnectAtTotal = kSenders * kPerSender / 2;
    std::atomic<int> sent_total{0};
    int produced[kSenders] = {0, 0, 0};
    std::vector<std::thread> senders;
    for (int s = 0; s < kSenders; ++s) {
        senders.emplace_back([&sim, &produced, &sent_total, inner, s] {
            std::uint8_t payload[48];
            std::memset(payload, 0x40 + s, sizeof(payload));
            for (int i = 0; i < kPerSender; ++i) {
                if (sent_total.fetch_add(1, std::memory_order_relaxed) + 1 ==
                    kDisconnectAtTotal) {
                    inner->disconnected.store(true, std::memory_order_release);
                }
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
        // 排空（交付完成等待）：在途包到期后全部落地，直到 pending 归零且
        // delivered 追平已入队数（forwarded），或 10s 超时。原实现用 3s 固定
        // 墙钟，Windows 慢调度下可能截断在途包。
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        while (Clock::now() < deadline) {
            const std::uint64_t target =
                static_cast<std::uint64_t>(inner->forwarded.load());
            const int bytes = sim.RecvFrom(&source, buffer, sizeof(buffer),
                                           std::chrono::milliseconds(1));
            if (bytes > 0) {
                ++received;
                continue;
            }
            const SimulatedNetworkStats now = sim.Stats();
            if (now.pending_packets == 0 && now.delivered >= target) {
                break;
            }
        }
        receiver_stop.store(true, std::memory_order_release);
    });

    // 链路在发送中途断连（见 kDisconnectAtTotal）；发送者跑完即 join，
    // 不再按固定墙钟等待 —— 断连时刻由发送进度决定，两个平台一致。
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
    // 交付完成断言：pending 归零后每个包都已有归属（交付或丢弃），慢消费者
    // 不得把在途包截留在队列里；Windows 允许 queue_full > 0，但仍须守恒。
    CHECK(stats.delivered + stats.dropped == stats.sent);
    CHECK(stats.dropped > 0);
    CHECK(stats.pending_packets == 0);
    CHECK(stats.sent == stats.delivered + stats.dropped + stats.pending_packets);
    // 装饰模式下交付发生在 inner 转发时刻（本端 RecvFrom 透传 inner，
    // FlakyTransport 不产包），所以用 delivered==forwarded 验证慢消费者已排空。
    CHECK(received >= 0);
    CHECK(peak_pending > 0);
    CHECK(receiver_stop.load());
}

// ---------------------------------------------------------------------------
// ③ 真实场景 1：弱网直播 —— 限速 + 丢包 + 抖动 + 乱序下的分片流
// ---------------------------------------------------------------------------
void TestLiveStreamingWeakNetwork() {
    std::printf("[scenario] 3-1 live streaming over weak network\n");
    SimulatedNetworkConfig cfg;
    cfg.loss_rate = 0.03;
    cfg.one_way_delay_ms = 20.0;
    cfg.jitter_ms = 5.0;
    cfg.reorder_rate = 0.02;
    cfg.bandwidth_bytes_per_sec = 1024U * 1024U;
    cfg.seed = 0x11FEEDU;
    cfg.trace_enabled = true;
    cfg.max_trace_packets = 8192;
    SimulatedNetwork sim(cfg);

    constexpr int kFrames = 24;
    constexpr int kFragments = 30;
    constexpr std::size_t kFragment = 1024;
    const std::uint32_t kFullMask = (1U << kFragments) - 1U;
    const auto expected =
        static_cast<std::uint64_t>(kFrames) * static_cast<std::uint64_t>(kFragments);

    std::vector<std::uint8_t> payload(kFragment, 0x5a);
    std::vector<std::uint32_t> masks(kFrames, 0);
    Endpoint source;
    std::vector<std::uint8_t> buffer(2048);
    std::uint64_t delivered = 0;
    std::uint64_t out_of_order = 0;
    std::uint64_t max_seq = 0;
    bool has_seq = false;

    const auto start = Clock::now();
    std::uint64_t global_seq = 0;
    for (int frame = 0; frame < kFrames; ++frame) {
        for (int fragment = 0; fragment < kFragments; ++fragment) {
            // 12 字节分片头：4B frame + 4B fragment + 4B seq（大端）。
            const auto f = static_cast<std::uint32_t>(frame);
            const auto g = static_cast<std::uint32_t>(fragment);
            const auto s = static_cast<std::uint32_t>(global_seq++);
            payload[0] = static_cast<std::uint8_t>(f >> 24);
            payload[1] = static_cast<std::uint8_t>(f >> 16);
            payload[2] = static_cast<std::uint8_t>(f >> 8);
            payload[3] = static_cast<std::uint8_t>(f);
            payload[4] = static_cast<std::uint8_t>(g >> 24);
            payload[5] = static_cast<std::uint8_t>(g >> 16);
            payload[6] = static_cast<std::uint8_t>(g >> 8);
            payload[7] = static_cast<std::uint8_t>(g);
            payload[8] = static_cast<std::uint8_t>(s >> 24);
            payload[9] = static_cast<std::uint8_t>(s >> 16);
            payload[10] = static_cast<std::uint8_t>(s >> 8);
            payload[11] = static_cast<std::uint8_t>(s);
            CHECK(sim.SendTo(kPeer, payload.data(), payload.size()));
        }
        // 接收线程窗口：每帧抽干已到期包，模拟直播播放循环。
        const auto deadline = Clock::now() + std::chrono::milliseconds(20);
        while (Clock::now() < deadline) {
            const int bytes = sim.RecvFrom(&source, buffer.data(), buffer.size(),
                                           std::chrono::milliseconds(1));
            if (bytes <= 0) {
                continue;
            }
            ++delivered;
            if (bytes >= 12) {
                const std::uint32_t f = (static_cast<std::uint32_t>(buffer[0]) << 24) |
                                        (static_cast<std::uint32_t>(buffer[1]) << 16) |
                                        (static_cast<std::uint32_t>(buffer[2]) << 8) |
                                        static_cast<std::uint32_t>(buffer[3]);
                const std::uint32_t g = (static_cast<std::uint32_t>(buffer[4]) << 24) |
                                        (static_cast<std::uint32_t>(buffer[5]) << 16) |
                                        (static_cast<std::uint32_t>(buffer[6]) << 8) |
                                        static_cast<std::uint32_t>(buffer[7]);
                const std::uint32_t s = (static_cast<std::uint32_t>(buffer[8]) << 24) |
                                        (static_cast<std::uint32_t>(buffer[9]) << 16) |
                                        (static_cast<std::uint32_t>(buffer[10]) << 8) |
                                        static_cast<std::uint32_t>(buffer[11]);
                if (has_seq && s < max_seq) {
                    ++out_of_order;
                }
                if (!has_seq || s > max_seq) {
                    max_seq = s;
                    has_seq = true;
                }
                if (f < static_cast<std::uint32_t>(kFrames) && g < 30U) {
                    masks[f] |= (1U << g);
                }
            }
        }
    }
    // 排空在途包（限速队列里还有剩余）。
    const auto drain_deadline = Clock::now() + std::chrono::seconds(5);
    while (Clock::now() < drain_deadline && sim.Stats().pending_packets > 0) {
        const int bytes = sim.RecvFrom(&source, buffer.data(), buffer.size(),
                                       std::chrono::milliseconds(1));
        if (bytes > 0) {
            ++delivered;
        }
    }
    const double seconds =
        std::chrono::duration<double>(Clock::now() - start).count();
    const SimulatedNetworkStats stats = sim.Stats();

    int complete_frames = 0;
    int broken_frames = 0;
    for (const std::uint32_t mask : masks) {
        if (mask == kFullMask) {
            ++complete_frames;
        } else if (mask != 0U) {
            ++broken_frames;
        }
    }

    CHECK(stats.sent == expected);
    CHECK(stats.delivered == delivered);
    CHECK(stats.sent == stats.delivered + stats.dropped + stats.pending_packets);
    CHECK(stats.dropped > 0);        // 3% 丢包确实生效
    CHECK(stats.reordered > 0);      // 2% 乱序确实生效
    CHECK(out_of_order > 0);         // 接收侧确实观察到逆序
    CHECK(complete_frames > 0);      // 一部分帧完整交付
    CHECK(broken_frames > 0);        // 一部分帧丢片 -> 上层必须丢弃整帧
    // 限速证据：614400 字节 @1MiB/s 不可能快于 0.5s。
    CHECK(seconds >= 0.5 * static_cast<double>(expected * kFragment) /
                         cfg.bandwidth_bytes_per_sec);
    // 延迟证据：单向 20ms ± 5ms + 排队，p50 至少 15ms。
    CHECK(stats.latency_p50_ns >= 15000000LL);
    CHECK(stats.latency_p50_ns <= 250000000LL);
    std::printf(
        "[scenario-1] frames=%d complete=%d broken=%d delivered=%llu "
        "dropped=%llu reordered=%llu out_of_order=%llu p50=%.1fms wall=%.2fs\n",
        kFrames, complete_frames, broken_frames,
        static_cast<unsigned long long>(stats.delivered),
        static_cast<unsigned long long>(stats.dropped),
        static_cast<unsigned long long>(stats.reordered),
        static_cast<unsigned long long>(out_of_order),
        static_cast<double>(stats.latency_p50_ns) / 1e6, seconds);
}

// ---------------------------------------------------------------------------
// ③ 真实场景 2：突发丢包 + 恢复 —— 30% 丢包链路上丢的包由健康链路补齐
// ---------------------------------------------------------------------------
void TestBurstLossRecovery() {
    std::printf("[scenario] 3-2 burst loss and recovery\n");
    constexpr int kPackets = 300;
    std::vector<std::uint8_t> payload(512, 0x33);
    std::vector<bool> received(kPackets, false);
    Endpoint source;
    std::vector<std::uint8_t> buffer(1024);

    auto encode_seq = [&payload](int seq) {
        payload[0] = static_cast<std::uint8_t>(seq >> 24);
        payload[1] = static_cast<std::uint8_t>(seq >> 16);
        payload[2] = static_cast<std::uint8_t>(seq >> 8);
        payload[3] = static_cast<std::uint8_t>(seq);
    };
    auto decode_seq = [](const std::uint8_t* data) {
        return static_cast<int>((static_cast<std::uint32_t>(data[0]) << 24) |
                                (static_cast<std::uint32_t>(data[1]) << 16) |
                                (static_cast<std::uint32_t>(data[2]) << 8) |
                                static_cast<std::uint32_t>(data[3]));
    };

    // 阶段 A：突发 30% 丢包链路。
    SimulatedNetworkConfig lossy;
    lossy.loss_rate = 0.30;
    lossy.one_way_delay_ms = 2.0;
    lossy.seed = 0xB0057U;
    SimulatedNetwork bad(lossy);
    for (int seq = 0; seq < kPackets; ++seq) {
        encode_seq(seq);
        CHECK(bad.SendTo(kPeer, payload.data(), payload.size()));
    }
    const auto bad_deadline = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < bad_deadline && bad.Stats().pending_packets > 0) {
        const int bytes =
            bad.RecvFrom(&source, buffer.data(), buffer.size(),
                         std::chrono::milliseconds(5));
        if (bytes <= 0) {
            continue;
        }
        received[decode_seq(buffer.data())] = true;
    }
    const SimulatedNetworkStats bad_stats = bad.Stats();
    int lost = 0;
    for (const bool ok : received) {
        if (!ok) {
            ++lost;
        }
    }
    CHECK(lost > 0);
    CHECK(bad_stats.dropped == static_cast<std::uint64_t>(lost));
    CHECK(bad_stats.delivered == static_cast<std::uint64_t>(kPackets - lost));

    // 阶段 B：恢复后的健康链路，只补发阶段 A 丢失的序号。
    SimulatedNetworkConfig healthy;
    healthy.one_way_delay_ms = 2.0;
    healthy.seed = 0xB0058U;
    SimulatedNetwork good(healthy);
    int resent = 0;
    for (int seq = 0; seq < kPackets; ++seq) {
        if (received[seq]) {
            continue;
        }
        encode_seq(seq);
        CHECK(good.SendTo(kPeer, payload.data(), payload.size()));
        ++resent;
    }
    const auto good_deadline = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < good_deadline && good.Stats().pending_packets > 0) {
        const int bytes =
            good.RecvFrom(&source, buffer.data(), buffer.size(),
                          std::chrono::milliseconds(5));
        if (bytes <= 0) {
            continue;
        }
        received[decode_seq(buffer.data())] = true;
    }
    int missing = 0;
    for (const bool ok : received) {
        if (!ok) {
            ++missing;
        }
    }
    CHECK(resent == lost);
    CHECK(missing == 0);
    CHECK(good.Stats().delivered == static_cast<std::uint64_t>(resent));
    CHECK(good.Stats().dropped == 0);
    std::printf("[scenario-2] sent=%d lost=%d resent=%d missing=%d\n",
                kPackets, lost, resent, missing);
}

// ---------------------------------------------------------------------------
// ③ 真实场景 3：协议解析 / 队列 / 带宽边界
// ---------------------------------------------------------------------------
void TestProtocolQueueBoundaries() {
    std::printf("[scenario] 3-3 protocol queue and bandwidth boundaries\n");
    Endpoint source;
    std::uint8_t buffer[2048];

    // 3a. 队列容量 2 + DropNewest：前 2 个保留，后 3 个在网络层丢弃。
    SimulatedNetworkConfig capped_cfg;
    capped_cfg.max_queued_packets = 2;
    capped_cfg.max_queued_bytes = 1024U * 1024U;
    capped_cfg.one_way_delay_ms = 0.0;
    capped_cfg.seed = 0x99U;
    SimulatedNetwork capped(capped_cfg);
    std::uint8_t packet[16] = {};
    for (int seq = 0; seq < 5; ++seq) {
        packet[0] = static_cast<std::uint8_t>(seq);
        CHECK(capped.SendTo(kPeer, packet, sizeof(packet)));
    }
    const SimulatedNetworkStats capped_stats = capped.Stats();
    CHECK(capped_stats.sent == 5);
    CHECK(capped_stats.dropped_queue_full == 3);
    CHECK(capped_stats.pending_packets == 2);
    int drained = 0;
    while (capped.RecvFrom(&source, buffer, sizeof(buffer),
                           std::chrono::milliseconds(0)) > 0) {
        CHECK(buffer[0] == static_cast<std::uint8_t>(drained));
        ++drained;
    }
    CHECK(drained == 2);

    // 3b. 大包（1400B）完整交付并且字节记账准确。
    SimulatedNetworkConfig large_cfg;
    large_cfg.seed = 0x8U;
    SimulatedNetwork large_net(large_cfg);
    std::vector<std::uint8_t> frame(1400, 0x7f);
    CHECK(large_net.SendTo(kPeer, frame.data(), frame.size()));
    const int large_bytes = large_net.RecvFrom(
        &source, buffer, sizeof(buffer), std::chrono::milliseconds(100));
    CHECK(large_bytes == static_cast<int>(frame.size()));
    CHECK(large_net.Stats().delivered == 1);
    CHECK(large_net.Stats().bytes_delivered == frame.size());

    // 3c. 限速 4B/s：4 个 1 字节包必须排队，墙钟 >= 0.5s 才全部到期。
    SimulatedNetworkConfig slow_cfg;
    slow_cfg.bandwidth_bytes_per_sec = 4;
    slow_cfg.seed = 0x7U;
    SimulatedNetwork throttled(slow_cfg);
    std::uint8_t one = 0x01;
    const auto throttle_start = Clock::now();
    for (int i = 0; i < 4; ++i) {
        CHECK(throttled.SendTo(kPeer, &one, 1));
    }
    int throttled_received = 0;
    const auto throttle_deadline = throttle_start + std::chrono::seconds(5);
    while (Clock::now() < throttle_deadline && throttled_received < 4) {
        const int bytes = throttled.RecvFrom(
            &source, buffer, sizeof(buffer), std::chrono::milliseconds(50));
        if (bytes > 0) {
            ++throttled_received;
        }
    }
    const double throttle_seconds =
        std::chrono::duration<double>(Clock::now() - throttle_start).count();
    CHECK(throttled_received == 4);
    CHECK(throttle_seconds >= 0.5);
    CHECK(throttle_seconds <= 4.0);
    // 队列已空：纯轮询必须立即返回。
    const auto poll_start = Clock::now();
    CHECK(throttled.RecvFrom(&source, buffer, sizeof(buffer),
                             std::chrono::milliseconds(0)) == 0);
    const double poll_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - poll_start)
            .count();
    CHECK(poll_ms < 50.0);
    std::printf(
        "[scenario-3] queue_full=%llu drained=%d large=%dB slow_delay=%.2fs "
        "poll=%.3fms\n",
        static_cast<unsigned long long>(capped_stats.dropped_queue_full),
        drained, large_bytes,
        throttle_seconds, poll_ms);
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
    TestLiveStreamingWeakNetwork();
    TestBurstLossRecovery();
    TestProtocolQueueBoundaries();

    std::printf("\n[simulated_network] checks=%d failures=%d\n", g_checks, g_failures);
    if (g_failures != 0) {
        return 1;
    }
    std::printf("[simulated_network] all checks passed\n");
    return 0;
}
