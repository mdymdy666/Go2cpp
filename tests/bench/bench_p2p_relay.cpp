/**
 * @file bench_p2p_relay.cpp
 * @brief B4 中继 5000 包吞吐/RTT 基准（Loopback，独立 main；256B/1KB 两档，n=3）。
 * 运行：taskset -c 2 ./.build-p2pbench/go2cpp_bench_p2p_relay 5000 3
 */
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "go2cpp/p2p/turn.hpp"
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using namespace go2cpp::p2p;
constexpr std::size_t kHeaderBytes = 16;  // seq(u64) + send_us(u64)
constexpr std::uint64_t kPatternSeed = 1315423911ULL;
std::uint64_t NowMicros() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        Clock::now().time_since_epoch()).count());
}
void FillPayload(std::vector<std::uint8_t>* payload, std::uint64_t seq, std::uint64_t send_us) {
    std::memcpy(payload->data(), &seq, sizeof(seq));
    std::memcpy(payload->data() + sizeof(seq), &send_us, sizeof(send_us));
    for (std::size_t i = kHeaderBytes; i < payload->size(); ++i) {
        (*payload)[i] = static_cast<std::uint8_t>((seq * kPatternSeed + i * 7ULL) & 0xFFU);
    }
}
/// 校验序号与内容；合法时返回发送时刻（微秒），否则 0。
std::uint64_t ReadValidPayload(const std::uint8_t* data, std::size_t size,
                               std::uint64_t expected_seq) {
    if (size < kHeaderBytes) return 0;
    std::uint64_t seq = 0, send_us = 0;
    std::memcpy(&seq, data, sizeof(seq));
    std::memcpy(&send_us, data + sizeof(seq), sizeof(send_us));
    if (seq != expected_seq) return 0;
    for (std::size_t i = kHeaderBytes; i < size; ++i) {
        if (data[i] != static_cast<std::uint8_t>((seq * kPatternSeed + i * 7ULL) & 0xFFU)) {
            return 0;
        }
    }
    return send_us;
}
double Percentile(std::vector<double> values, double p) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const std::size_t rank = static_cast<std::size_t>(
        std::ceil(p * static_cast<double>(values.size())));
    return values[rank < 1 ? 0 : rank - 1];
}
/// 样本 CV（n-1 标准差 / 均值 * 100）。
double CvPercent(const std::vector<double>& values) {
    if (values.size() < 2) return 0.0;
    double mean = 0.0;
    for (double v : values) mean += v;
    mean /= static_cast<double>(values.size());
    if (mean == 0.0) return 0.0;
    double variance = 0.0;
    for (double v : values) variance += (v - mean) * (v - mean);
    variance /= static_cast<double>(values.size() - 1);
    return std::sqrt(variance) / mean * 100.0;
}
struct Sample {
    int packets = 0;
    std::uint64_t received = 0, bad = 0;
    double seconds = 0.0, msg_per_s = 0.0, mib_per_s = 0.0, p50_us = 0.0, p99_us = 0.0;
};
/// 跑一轮；启动/分配失败或丢包/坏包时 *ok=false，已得数字照常返回。
Sample RunRound(std::size_t size, int packets, std::chrono::microseconds pace, bool* ok) {
    Sample s;
    s.packets = packets;
    *ok = false;
    RelayServerConfig sc;
    sc.bind_endpoint = Endpoint::Loopback(0);
    sc.max_allocations = 8;
    RelayServer server(sc);
    UdpTransportConfig tc;
    tc.bind_endpoint = Endpoint::Loopback(0);
    UdpTransport st(tc), rt(tc);
    std::string error;
    if (!server.Start(&error) || !st.Start(&error) || !rt.Start(&error)) {
        std::fprintf(stderr, "[relay-bench] start failed: %s\n", error.c_str());
        return s;
    }
    RelayClientConfig cc;
    cc.server = server.listen_endpoint();
    cc.request_timeout = 1000ms;
    cc.allocate_attempts = 5;
    RelayClient sender(&st, cc), receiver(&rt, cc);
    if (!sender.Allocate(&error) || !receiver.Allocate(&error)) {
        std::fprintf(stderr, "[relay-bench] allocate failed: %s\n", error.c_str());
        return s;
    }
    const Endpoint peer = receiver.relayed_endpoint();
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> rx{0}, acks{0}, bad{0}, last_ack_us{0};
    std::vector<double> rtt_us;
    rtt_us.reserve(packets);
    std::vector<std::uint8_t> send_buffer(size, 0);
    std::thread receiver_thread([&]() {
        std::vector<std::uint8_t> buffer(size + 64);
        while (!stop.load(std::memory_order_relaxed) &&
               rx.load(std::memory_order_relaxed) < static_cast<std::uint64_t>(packets)) {
            Endpoint from;
            const int n = receiver.RecvFrom(&from, buffer.data(), buffer.size(), 100ms);
            if (n <= 0) continue;
            if (ReadValidPayload(buffer.data(), static_cast<std::size_t>(n),
                                 rx.load(std::memory_order_relaxed)) == 0) {
                bad.fetch_add(1, std::memory_order_relaxed);
            }
            rx.fetch_add(1, std::memory_order_relaxed);
            if (!receiver.SendTo(from, buffer.data(), static_cast<std::size_t>(n))) {
                bad.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });
    std::thread reply_thread([&]() {
        std::vector<std::uint8_t> buffer(size + 64);
        while (!stop.load(std::memory_order_relaxed) &&
               acks.load(std::memory_order_relaxed) < static_cast<std::uint64_t>(packets)) {
            Endpoint from;
            const int n = sender.RecvFrom(&from, buffer.data(), buffer.size(), 100ms);
            if (n <= 0) continue;
            const std::uint64_t sent_us = ReadValidPayload(
                buffer.data(), static_cast<std::size_t>(n),
                acks.load(std::memory_order_relaxed));
            if (sent_us == 0) {
                bad.fetch_add(1, std::memory_order_relaxed);
            } else {
                const std::uint64_t now_us = NowMicros();
                rtt_us.push_back(static_cast<double>(now_us - sent_us));
                last_ack_us.store(now_us, std::memory_order_relaxed);
            }
            acks.fetch_add(1, std::memory_order_relaxed);
        }
    });
    const Clock::time_point send_start = Clock::now();
    const std::uint64_t start_us = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            send_start.time_since_epoch()).count());
    for (int i = 0; i < packets; ++i) {
        FillPayload(&send_buffer, static_cast<std::uint64_t>(i), NowMicros());
        if (!sender.SendTo(peer, send_buffer.data(), send_buffer.size())) {
            bad.fetch_add(1, std::memory_order_relaxed);
        }
        std::this_thread::sleep_until(send_start + pace * (i + 1));
    }
    const Clock::time_point drain_deadline = Clock::now() + 5s;
    while (acks.load(std::memory_order_relaxed) < static_cast<std::uint64_t>(packets) &&
           Clock::now() < drain_deadline) {
        std::this_thread::sleep_for(200us);
    }
    stop.store(true, std::memory_order_relaxed);
    receiver_thread.join();
    reply_thread.join();
    s.received = acks.load(std::memory_order_relaxed);
    s.bad = bad.load(std::memory_order_relaxed);
    const std::uint64_t last_ack = last_ack_us.load(std::memory_order_relaxed);
    if (last_ack > start_us) s.seconds = static_cast<double>(last_ack - start_us) / 1e6;
    if (s.seconds > 0.0) {
        s.msg_per_s = static_cast<double>(s.received) / s.seconds;
        s.mib_per_s = s.msg_per_s * static_cast<double>(size) / (1024.0 * 1024.0);
    }
    s.p50_us = Percentile(rtt_us, 0.50);
    s.p99_us = Percentile(rtt_us, 0.99);
    *ok = s.received == static_cast<std::uint64_t>(packets) && s.bad == 0;
    if (!*ok) {
        std::fprintf(stderr, "[relay-bench] size=%zuB received=%llu/%d bad=%llu lost=%llu\n",
                     size, static_cast<unsigned long long>(s.received), packets,
                     static_cast<unsigned long long>(s.bad),
                     static_cast<unsigned long long>(
                         static_cast<std::uint64_t>(packets) - s.received));
    }
    // 先停服务端再析构客户端：客户端析构会发 Release（best effort）。
    server.Stop();
    return s;
}
std::string ReadLoadavg() {
    std::ifstream input("/proc/loadavg");
    std::string line;
    std::getline(input, line);
    return line;
}
}  // namespace
int main(int argc, char** argv) {
    const int packets = argc > 1 ? std::atoi(argv[1]) : 5000;
    const int rounds = argc > 2 ? std::atoi(argv[2]) : 3;
    if (packets <= 0 || rounds <= 0) {
        std::fprintf(stderr, "usage: %s [packets=5000] [rounds=3]\n", argv[0]);
        return 2;
    }
    std::printf("[relay-bench] packet=%d rounds=%d pace=100us/200us (10k/5k pps) sizes=256B,1KB "
                "loadavg=%s\n", packets, rounds, ReadLoadavg().c_str());
    bool all_ok = true;
    for (const std::size_t size : {std::size_t{256}, std::size_t{1024}}) {
        std::vector<Sample> samples;
        std::vector<double> msg, mib, p50, p99;
        std::uint64_t bad = 0;
        for (int round = 0; round < rounds; ++round) {
            bool ok = false;
            // 1KB 往返占 2 倍带宽：降到 5k pps，避免受限 rmem 下瞬时丢包。
            const auto pace = size == 256 ? 100us : 200us;
            samples.push_back(RunRound(size, packets, pace, &ok));
            all_ok = all_ok && ok;
            const Sample& s = samples.back();
            msg.push_back(s.msg_per_s);
            mib.push_back(s.mib_per_s);
            p50.push_back(s.p50_us);
            p99.push_back(s.p99_us);
            bad += s.bad;
            std::printf("[relay-bench] %zuB round=%d: recv=%llu/%d bad=%llu %.3fs "
                        "%.1f msg/s %.2f MiB/s p50=%.1fus p99=%.1fus\n",
                        size, round + 1, static_cast<unsigned long long>(s.received),
                        s.packets, static_cast<unsigned long long>(s.bad), s.seconds,
                        s.msg_per_s, s.mib_per_s, s.p50_us, s.p99_us);
            if (!ok) {
                std::fprintf(stderr, "[relay-bench] %zuB round=%d 未通过完整到达校验\n",
                             size, round + 1);
            }
        }
        auto median = [](std::vector<double> v) {
            std::sort(v.begin(), v.end());
            return v[v.size() / 2];
        };
        auto minimum = [](const std::vector<double>& v) {
            return *std::min_element(v.begin(), v.end());
        };
        std::printf("[relay-bench] %zuB median: %.1f msg/s %.2f MiB/s p50=%.1fus "
                    "p99=%.1fus bad=%llu\n", size, median(msg), median(mib),
                    median(p50), median(p99), static_cast<unsigned long long>(bad));
        std::printf("[relay-bench] %zuB min: %.1f msg/s %.2f MiB/s p50=%.1fus "
                    "p99=%.1fus\n", size, minimum(msg), minimum(mib), minimum(p50),
                    minimum(p99));
        std::printf("[relay-bench] %zuB # samples CV: msg/s=%.2f%% MiB/s=%.2f%% "
                    "p50=%.2f%% p99=%.2f%% (n=%d)\n", size, CvPercent(msg),
                    CvPercent(mib), CvPercent(p50), CvPercent(p99), rounds);
    }
    std::printf("[relay-bench] loadavg=%s result=%s\n", ReadLoadavg().c_str(),
                all_ok ? "PASS" : "FAIL");
    return all_ok ? 0 : 1;
}
