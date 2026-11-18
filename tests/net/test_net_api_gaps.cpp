/**
 * @file tests/net/test_net_api_gaps.cpp
 * @brief Public-API gap tests for the net module (module acceptance task 3).
 *
 * Purpose: make the public surface of include/go2cpp/net 100% directly
 * exercised. The existing per-module suites already cover the hot paths; this
 * file adds direct calls for APIs that had no direct call site:
 *   - SimulatedNetwork::SetReceiveBufferSize (loopback + decorated passthrough)
 *   - SimulatedNetwork::LatencyPercentile
 *   - SimulatedNetwork::ClearTrace
 *   - SimulatedNetwork::ResetStats
 *   - ReorderHistogram::max_seq_seen_time_ms
 * plus the constructor overloads / Reset() of FecController and
 * ReorderHistogram that the scanner reports as distinct declarations.
 *
 * Build (single file, no full CMake):
 *   g++ -std=c++17 -O2 -Wall -Wextra -I include \
 *       tests/net/test_net_api_gaps.cpp src/net/fec_controller.cpp \
 *       src/net/reorder_histogram.cpp -L.build-p204 -lgo2cpp_p2p \
 *       -Wl,-rpath,$PWD/.build-p204 -pthread -o /tmp/net_api_gaps_test
 */
#include "go2cpp/net/fec_controller.hpp"
#include "go2cpp/net/reorder_histogram.hpp"
#include "go2cpp/net/simulated_network.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

namespace {

using go2cpp::net::FecController;
using go2cpp::net::FecControllerConfig;
using go2cpp::net::PacketResult;
using go2cpp::net::ReorderHistogram;
using go2cpp::net::SimulatedNetwork;
using go2cpp::net::SimulatedNetworkConfig;

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* what, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("[FAIL] line %d: %s\n", line, what);
    }
}

#define CHECK(cond) Check((cond), #cond, __LINE__)

/// Minimal inner transport: records calls, configurable return values.
class MockTransport final : public go2cpp::p2p::DatagramTransport {
public:
    bool SendTo(const go2cpp::p2p::Endpoint&, const void*, std::size_t length) override {
        ++sent;
        last_length = length;
        return send_ok;
    }
    int RecvFrom(go2cpp::p2p::Endpoint*, void*, std::size_t,
                 std::chrono::milliseconds) override {
        return 0;
    }
    go2cpp::p2p::Endpoint LocalEndpoint() const override {
        return go2cpp::p2p::Endpoint::Loopback(7777);
    }
    bool SetReceiveBufferSize(std::size_t bytes) override {
        last_buffer = bytes;
        return buffer_ok;
    }

    int sent = 0;
    std::size_t last_length = 0;
    std::size_t last_buffer = 0;
    bool send_ok = true;
    bool buffer_ok = true;
};

/// FecController: both constructor forms, config() read-back, Reset().
void TestFecConstructorsAndReset() {
    FecController by_default;
    CHECK(by_default.config().min_redundancy == 0.02);
    CHECK(by_default.config().max_redundancy == 0.50);
    CHECK(by_default.RecommendedRedundancy() == by_default.config().min_redundancy);
    CHECK(by_default.samples() == 0);

    FecControllerConfig cfg;
    cfg.min_redundancy = 0.10;
    cfg.max_redundancy = 0.20;
    cfg.loss_low = 0.0;
    cfg.loss_high = 0.20;
    FecController explicit_ctl(cfg);
    CHECK(explicit_ctl.config().min_redundancy == 0.10);
    CHECK(explicit_ctl.config().max_redundancy == 0.20);
    CHECK(explicit_ctl.RecommendedRedundancy() == 0.10);

    explicit_ctl.OnLossSample(1.0);  // saturated -> max_redundancy
    CHECK(explicit_ctl.RecommendedRedundancy() == 0.20);
    CHECK(explicit_ctl.changes() == 1);
    CHECK(explicit_ctl.samples() == 1);

    explicit_ctl.Reset();
    CHECK(explicit_ctl.samples() == 0);
    CHECK(explicit_ctl.changes() == 0);
    CHECK(explicit_ctl.FilteredLossRate() == 0.0);
    CHECK(explicit_ctl.RecommendedRedundancy() == 0.10);
}

/// ReorderHistogram: default/explicit constructor, max_seq_seen_time_ms, Reset.
void TestReorderMaxSeqTime() {
    ReorderHistogram def;
    CHECK(def.Config().num_buckets == 10);
    CHECK(def.max_seq_seen_time_ms() == 0);

    CHECK(def.OnPacket(10, 1000) == PacketResult::kInOrder);
    CHECK(def.max_seq_seen_time_ms() == 1000);
    CHECK(def.OnPacket(11, 1100) == PacketResult::kInOrder);
    CHECK(def.max_seq_seen_time_ms() == 1100);

    // A late packet must not move the max-sequence timestamp.
    CHECK(def.OnPacket(9, 1200) == PacketResult::kOutOfOrder);
    CHECK(def.max_seq_seen_time_ms() == 1100);

    def.Reset();
    CHECK(def.max_seq_seen_time_ms() == 0);
    CHECK(!def.has_packets());

    go2cpp::net::ReorderHistogramConfig cfg;
    cfg.stale_timeout_ms = 50;
    ReorderHistogram explicit_hist(cfg);
    CHECK(explicit_hist.Config().stale_timeout_ms == 50);
    explicit_hist.OnPacket(5, 2000);
    CHECK(explicit_hist.max_seq_seen_time_ms() == 2000);
    CHECK(explicit_hist.IsLikelyLost(4, 2100));  // stale PTO fires after 100ms
}

/// SimulatedNetwork: SetReceiveBufferSize (loopback false, decorated passthrough).
void TestSetReceiveBufferSize() {
    SimulatedNetworkConfig cfg;
    cfg.trace_enabled = false;
    SimulatedNetwork loopback(cfg);
    CHECK(!loopback.decorated());
    CHECK(!loopback.SetReceiveBufferSize(1U << 20U));

    auto mock = std::make_shared<MockTransport>();
    SimulatedNetwork decorated(mock, cfg);
    CHECK(decorated.decorated());
    CHECK(decorated.SetReceiveBufferSize(8192));
    CHECK(mock->last_buffer == 8192);
    CHECK(decorated.LocalEndpoint().port() == 7777);
    mock->buffer_ok = false;
    CHECK(!decorated.SetReceiveBufferSize(16384));
    CHECK(mock->last_buffer == 16384);
}

/// SimulatedNetwork: LatencyPercentile on empty / populated / clamped input.
void TestLatencyPercentile() {
    SimulatedNetworkConfig cfg;
    cfg.one_way_delay_ms = 0.0;
    cfg.trace_enabled = false;
    SimulatedNetwork sim(cfg);
    CHECK(sim.LatencyPercentile(0.5) == 0);  // no samples yet

    const go2cpp::p2p::Endpoint peer = go2cpp::p2p::Endpoint::Loopback(9000);
    std::uint8_t payload[8] = {};
    std::uint8_t buffer[16] = {};
    constexpr int kPackets = 40;
    for (int i = 0; i < kPackets; ++i) {
        CHECK(sim.SendTo(peer, payload, sizeof(payload)));
    }
    int received = 0;
    while (received < kPackets) {
        const int n = sim.RecvFrom(nullptr, buffer, sizeof(buffer), std::chrono::milliseconds(50));
        if (n <= 0) {
            break;
        }
        ++received;
    }
    CHECK(received == kPackets);
    CHECK(sim.Stats().latency_samples == static_cast<std::uint64_t>(kPackets));
    CHECK(sim.LatencyPercentile(0.5) >= 0);
    CHECK(sim.LatencyPercentile(0.5) == sim.Stats().latency_p50_ns);
    // Out-of-range quantiles are clamped, never crash or wrap.
    CHECK(sim.LatencyPercentile(-1.0) >= 0);
    CHECK(sim.LatencyPercentile(2.0) >= sim.LatencyPercentile(0.5));
}

/// SimulatedNetwork: ClearTrace resets the window and restarts recording.
void TestClearTrace() {
    SimulatedNetworkConfig cfg;
    cfg.trace_enabled = true;
    cfg.max_trace_packets = 10;
    cfg.one_way_delay_ms = 1000.0;  // keep packets pending; no delivery needed
    SimulatedNetwork sim(cfg);
    const go2cpp::p2p::Endpoint peer = go2cpp::p2p::Endpoint::Loopback(9001);
    std::uint8_t payload[4] = {};

    for (int i = 0; i < 3; ++i) {
        CHECK(sim.SendTo(peer, payload, sizeof(payload)));
    }
    CHECK(sim.Trace().size() == 3);

    sim.ClearTrace();
    CHECK(sim.Trace().empty());

    CHECK(sim.SendTo(peer, payload, sizeof(payload)));
    const std::vector<go2cpp::net::SimulatedPacketTrace> trace = sim.Trace();
    CHECK(trace.size() == 1);
    CHECK(trace[0].sequence == 3);  // recording restarts at the next sequence
}

/// SimulatedNetwork: ResetStats clears counters but keeps in-flight packets.
void TestResetStats() {
    SimulatedNetworkConfig cfg;
    cfg.trace_enabled = false;
    cfg.one_way_delay_ms = 5000.0;
    SimulatedNetwork sim(cfg);
    const go2cpp::p2p::Endpoint peer = go2cpp::p2p::Endpoint::Loopback(9002);
    std::uint8_t payload[16] = {};
    for (int i = 0; i < 5; ++i) {
        CHECK(sim.SendTo(peer, payload, sizeof(payload)));
    }
    CHECK(sim.Stats().sent == 5);
    CHECK(sim.Stats().bytes_sent == 5 * sizeof(payload));
    CHECK(sim.pending_packets() == 5);

    sim.ResetStats();
    const go2cpp::net::SimulatedNetworkStats stats = sim.Stats();
    CHECK(stats.sent == 0);
    CHECK(stats.bytes_sent == 0);
    CHECK(stats.dropped == 0);
    CHECK(stats.latency_samples == 0);
    CHECK(stats.latency_p50_ns == 0);
    CHECK(stats.latency_p99_ns == 0);
    CHECK(sim.pending_packets() == 5);  // queue is not part of stats
}

/// Decorated transport: due packets are flushed to inner before RecvFrom returns.
void TestDecoratedFlush() {
    SimulatedNetworkConfig cfg;
    cfg.one_way_delay_ms = 0.0;
    cfg.trace_enabled = false;
    auto mock = std::make_shared<MockTransport>();
    SimulatedNetwork sim(mock, cfg);
    const go2cpp::p2p::Endpoint peer = go2cpp::p2p::Endpoint::Loopback(9003);
    std::uint8_t payload[32] = {};
    CHECK(sim.SendTo(peer, payload, sizeof(payload)));
    CHECK(mock->sent == 0);  // not flushed at SendTo time

    std::uint8_t buffer[64] = {};
    sim.RecvFrom(nullptr, buffer, sizeof(buffer), std::chrono::milliseconds(0));
    CHECK(mock->sent == 1);
    CHECK(mock->last_length == sizeof(payload));
    CHECK(sim.Stats().delivered == 1);
}

}  // namespace

int main() {
    std::printf("[net_api_gaps] === public API gap tests ===\n");
    TestFecConstructorsAndReset();
    TestReorderMaxSeqTime();
    TestSetReceiveBufferSize();
    TestLatencyPercentile();
    TestClearTrace();
    TestResetStats();
    TestDecoratedFlush();
    std::printf("\n[net_api_gaps] checks=%d failures=%d\n", g_checks, g_failures);
    if (g_failures != 0) {
        return 1;
    }
    std::printf("[net_api_gaps] all checks passed\n");
    return 0;
}
