/**
 * @file bench_bento_link.cpp
 * @brief Bento 端到端 UDP 回环吞吐 bench：LinkServer 服务端 + PeerHub 客户端。
 * @details 单进程双端，客户端单向发 N 条 256B 可靠 STREAM 消息，全部收到才
 *          停表；输出 msg/s 与 MiB/s。不注册 ctest（吞吐依赖机器负载）。
 *          用法：taskset -c 2 ./go2cpp_bento_link_bench 200000 5
 * @copyright MIT License
 */
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "go2cpp/bento/net/link_server.hpp"
#include "go2cpp/bento/net/peer_hub.hpp"
namespace {
using go2cpp::bento::LinkServer;
using go2cpp::bento::LinkServerConfig;
using go2cpp::bento::PeerHub;
using go2cpp::bento::PeerHubConfig;
using go2cpp::bento::SendStatus;
using Clock = std::chrono::steady_clock;
constexpr std::size_t kPayloadBytes = 256;
constexpr std::uint8_t kChannel = 1;
constexpr std::uint32_t kPeerId = 1;
constexpr std::uint8_t kTag = 0x42;
constexpr std::uint8_t kMagic = 0x5A;
constexpr std::uint32_t kInvalidSeq = 0xFFFFFFFFU;
constexpr std::uint64_t kMaxMessages = 10000000;
constexpr double kConnectTimeoutSeconds = 5.0;
constexpr double kSendTimeoutSeconds = 120.0;
constexpr double kTotalTimeoutSeconds = 120.0;
void PutSeq(std::uint8_t* data, std::uint32_t seq) {
    std::memcpy(data, &seq, sizeof(seq));
}
std::uint32_t GetSeq(const std::uint8_t* data) {
    std::uint32_t seq = 0;
    std::memcpy(&seq, data, sizeof(seq));
    return seq;
}
/// @brief 填充 256B 固定载荷：8B 头（seq/tag/长度/魔数）+ 可校验填充。
void FillPayload(std::uint8_t* data, std::uint32_t seq) {
    PutSeq(data, seq);
    data[4] = kTag;
    data[5] = static_cast<std::uint8_t>(kPayloadBytes & 0xFFU);
    data[6] = static_cast<std::uint8_t>((kPayloadBytes >> 8) & 0xFFU);
    data[7] = kMagic;
    for (std::size_t i = 8; i < kPayloadBytes; ++i) {
        data[i] = static_cast<std::uint8_t>((seq * 31U + i * 7U + kTag) & 0xFFU);
    }
}
/// @brief 校验并返回 seq；非法返回 kInvalidSeq。
std::uint32_t VerifyPayload(const std::uint8_t* data, std::size_t bytes) {
    if (bytes != kPayloadBytes || data[4] != kTag || data[7] != kMagic) return kInvalidSeq;
    const std::size_t declared =
        static_cast<std::size_t>(data[5]) | (static_cast<std::size_t>(data[6]) << 8);
    if (declared != bytes) return kInvalidSeq;
    const std::uint32_t seq = GetSeq(data);
    for (std::size_t i = 8; i < bytes; ++i) {
        if (data[i] != static_cast<std::uint8_t>((seq * 31U + i * 7U + kTag) & 0xFFU)) {
            return kInvalidSeq;
        }
    }
    return seq;
}
PeerHubConfig MakeClientConfig() {
    PeerHubConfig c;
    c.bind_address = "127.0.0.1";
    c.require_encryption = false;  // 与 test_link_server 一致：测明文传输栈。
    c.heartbeat_interval_ms = 1000;
    c.peer_timeout_ms = 30000;
    c.ack_interval_ms = 1;  // 降低 ACK 延迟，避免发送窗口空等 20ms。
    c.hello_initial_pto_ms = 10;
    c.hello_max_pto_ms = 100;
    c.hello_max_attempts = 20;
    return c;
}
LinkServerConfig MakeServerConfig() {
    LinkServerConfig c;
    c.hub.bind_address = "127.0.0.1";
    c.hub.require_encryption = false;
    c.hub.heartbeat_interval_ms = 1000;
    c.hub.peer_timeout_ms = 30000;
    c.hub.ack_interval_ms = 1;
    c.hub.hello_initial_pto_ms = 10;
    c.hub.hello_max_pto_ms = 100;
    c.hub.hello_max_attempts = 20;
    c.hub.max_peers = 2;
    c.poll_timeout_ms = 1;
    return c;
}
struct RunResult {
    bool ok = false;
    std::uint64_t sent = 0;
    std::uint64_t received = 0;
    std::uint64_t bad = 0;
    double seconds = 0.0;
    const char* error = "";
};
double ElapsedSeconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}
/// @brief 跑一轮：新建 server/client（端口 0），发 N 条并等到全部收到。
RunResult RunSample(std::uint64_t messages) {
    RunResult r;
    LinkServer server;
    PeerHub client(MakeClientConfig());
    std::atomic<std::uint64_t> received{0};
    std::atomic<std::uint64_t> bad{0};
    std::atomic<bool> connected{false};
    std::vector<std::uint8_t> seen(static_cast<std::size_t>(messages), 0);
    server.OnStream([&](LinkServer::PeerId, std::uint8_t channel, const std::uint8_t* data,
                        std::size_t bytes) {
        const std::uint32_t seq = VerifyPayload(data, bytes);
        if (channel != kChannel || seq == kInvalidSeq || seq >= messages || seen[seq] != 0) {
            bad.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        seen[seq] = 1;
        received.fetch_add(1, std::memory_order_release);
    });
    client.on_peer_connected = [&](std::uint32_t) {
        connected.store(true, std::memory_order_release);
    };
    const auto fail = [&](const char* what) {
        client.Close();
        server.Stop();
        r.error = what;
        return r;
    };
    std::string error;
    if (!server.Listen("127.0.0.1", 0, MakeServerConfig(), &error) || !server.Start())
        return fail("server start");
    if (!client.Open(&error) ||
        !client.AddPeer(kPeerId, "127.0.0.1", server.local_port(), &error))
        return fail("client start");
    const auto connect_start = Clock::now();
    while (!connected.load(std::memory_order_acquire)) {
        client.RunOnce(1);
        if (ElapsedSeconds(connect_start) > kConnectTimeoutSeconds)
            return fail("connect timeout");
    }
    std::vector<std::uint8_t> payload(kPayloadBytes, 0);
    const auto start = Clock::now();
    while (r.sent < messages) {
        FillPayload(payload.data(), static_cast<std::uint32_t>(r.sent));
        const SendStatus status =
            client.TrySendStream(kPeerId, kChannel, payload.data(), payload.size());
        if (status == SendStatus::kOk) {
            ++r.sent;
            continue;
        }
        if (status == SendStatus::kError) return fail("send error");
        client.RunOnce(1);  // kWouldBlock：泵 ACK，让发送窗口前移。
        if (ElapsedSeconds(start) > kSendTimeoutSeconds) return fail("send timeout");
    }
    while (received.load(std::memory_order_acquire) < messages) {
        client.RunOnce(1);
        if (ElapsedSeconds(start) > kTotalTimeoutSeconds) return fail("receive timeout");
    }
    r.seconds = ElapsedSeconds(start);
    r.received = received.load(std::memory_order_acquire);
    r.bad = bad.load(std::memory_order_acquire);
    r.ok = r.sent == messages && r.received == messages;
    client.Close();
    server.Stop();
    return r;
}
double Median(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const std::size_t mid = values.size() / 2;
    return values.size() % 2 == 1 ? values[mid] : (values[mid - 1] + values[mid]) / 2.0;
}
/// @brief 样本标准差 / 均值（百分比）；单样本返回 0。
double CoefficientOfVariation(const std::vector<double>& values) {
    if (values.size() < 2) return 0.0;
    double sum = 0.0;
    for (double value : values) sum += value;
    const double mean = sum / static_cast<double>(values.size());
    double squares = 0.0;
    for (double value : values) squares += (value - mean) * (value - mean);
    const double stddev = std::sqrt(squares / static_cast<double>(values.size() - 1));
    return mean > 0.0 ? stddev / mean * 100.0 : 0.0;
}
int Usage(const char* argv0) {
    std::fprintf(stderr, "usage: %s [messages] [samples]\n", argv0);
    return 2;
}
}  // namespace
int main(int argc, char** argv) {
    std::uint64_t messages = 200000;
    int samples = 5;
    if (argc > 3) return Usage(argv[0]);
    if (argc > 1) {
        char* end = nullptr;
        const unsigned long long parsed = std::strtoull(argv[1], &end, 10);
        if (*end != '\0' || parsed == 0 || parsed > kMaxMessages) return Usage(argv[0]);
        messages = parsed;
    }
    if (argc > 2) {
        char* end = nullptr;
        const long parsed = std::strtol(argv[2], &end, 10);
        if (*end != '\0' || parsed < 1 || parsed > 100) return Usage(argv[0]);
        samples = static_cast<int>(parsed);
    }
    std::vector<double> rates;
    std::uint64_t total_bad = 0;
    int exit_code = 0;
    for (int sample = 1; sample <= samples; ++sample) {
        const RunResult result = RunSample(messages);
        total_bad += result.bad;
        if (!result.ok) {
            std::fprintf(stderr, "[sample %d/%d] FAILED: %s (sent=%llu received=%llu bad=%llu)\n",
                         sample, samples, result.error,
                         static_cast<unsigned long long>(result.sent),
                         static_cast<unsigned long long>(result.received),
                         static_cast<unsigned long long>(result.bad));
            return 2;
        }
        const double rate = static_cast<double>(messages) / result.seconds;
        rates.push_back(rate);
        std::printf("[sample %d/%d] %llu msgs in %.3f s  %.0f msg/s  %.2f MiB/s  bad=%llu\n",
                    sample, samples, static_cast<unsigned long long>(messages), result.seconds,
                    rate, rate * static_cast<double>(kPayloadBytes) / (1024.0 * 1024.0),
                    static_cast<unsigned long long>(result.bad));
        std::fflush(stdout);
    }
    if (!rates.empty()) {
        const double median_rate = Median(rates);
        const auto bounds = std::minmax_element(rates.begin(), rates.end());
        std::printf("bento-link-256B  median %.0f msg/s  %.2f MiB/s  bad=%llu\n", median_rate,
                    median_rate * static_cast<double>(kPayloadBytes) / (1024.0 * 1024.0),
                    static_cast<unsigned long long>(total_bad));
        std::printf("# samples n=%zu min=%.0f max=%.0f CV=%.2f%% payload=256B "
                    "transport=LinkServer+PeerHub loopback=127.0.0.1\n",
                    rates.size(), *bounds.first, *bounds.second,
                    CoefficientOfVariation(rates));
        if (total_bad != 0) exit_code = 1;
    }
    return exit_code;
}
