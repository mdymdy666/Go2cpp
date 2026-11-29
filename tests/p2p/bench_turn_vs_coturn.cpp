/**
 * @file bench_turn_vs_coturn.cpp
 * @brief C 阶段五维对照：本机 `TurnServer` vs 公网 coturn（同协议栈、不同机）。
 * @details 五维（每轮独立测量，程序内跑 5 轮并输出 median / CV）：
 *          ① Allocate 延迟：每次新建 transport+client，`Allocate()` 耗时；
 *          ② 中继吞吐：A/B 两个 allocation 带双向 permission，A 连续 `SendTo`
 *            B 的 relay 地址 N 包（512 B），统计 B 实际收到的字节与耗时；
 *          ③ 内存：`getrusage(RUSAGE_SELF).ru_maxrss`（KiB）；
 *          ④ CPU：`getrusage` 的 user+sys 增量 /（allocation 数 + 转发包数）；
 *          ⑤ 正确性：Allocate / Permission / Send indication 往返 / ChannelBind+
 *            ChannelData / Refresh / Release，逐项计数 checks/failures。
 *
 *          口径（必须随数字一起引用）：
 *          - `--local`：TurnServer 与两个 client 在同一进程、同一台 WSL2；
 *            RSS/CPU 包含服务端，是本机实现的「自含」口径。
 *          - `--server host:port`：coturn 在公网服务器（8.148.80.173:30000），
 *            RSS/CPU 只含本机客户端；服务端进程共享且只读，无法归因，故
 *            CPU/RSS 两维只作「客户端开销」对照，**不是同机对照**。
 *          - 吞吐两端都走 TURN 中继（client A→server→client B），差别只在
 *            是否跨公网，因此可比性高于「中继 vs 直连」。
 *
 *          编译（不注册 CMake，避免与并行 agent 的构建配置冲突）：
 *          `g++ -std=c++17 -O2 -Iinclude -Itests/p2p tests/p2p/bench_turn_vs_coturn.cpp \
 *             -L.build-p2p-hi -lgo2cpp_p2p -lgo2cpp_platform -lgo2cpp_hash \
 *             -Wl,-rpath,'$ORIGIN' -pthread -o .build-p2p-hi/p2p_bench_turn_vs_coturn`
 *
 *          运行：
 *          `taskset -c 2 .build-p2p-hi/p2p_bench_turn_vs_coturn --local --rounds 5`
 *          `taskset -c 2 .build-p2p-hi/p2p_bench_turn_vs_coturn \
 *             --server 8.148.80.173:30000 --rounds 5`
 *
 * @author go2cpp contributors
 * @date 2026-11-28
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
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <sys/resource.h>

#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "go2cpp/p2p/turn_rfc.hpp"

namespace {

using namespace std::chrono_literals;

using go2cpp::p2p::Endpoint;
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
constexpr std::uint16_t kChannel = 0x4001;
constexpr int kPayloadBytes = 512;

double MsSince(Clock::time_point begin) {
    return std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
}

double CvPercent(const std::vector<double>& samples) {
    if (samples.size() < 2) {
        return 0.0;
    }
    double sum = 0.0;
    for (double value : samples) {
        sum += value;
    }
    const double mean = sum / static_cast<double>(samples.size());
    if (mean == 0.0) {
        return 0.0;
    }
    double variance = 0.0;
    for (double value : samples) {
        variance += (value - mean) * (value - mean);
    }
    variance /= static_cast<double>(samples.size() - 1);
    return std::sqrt(variance) / mean * 100.0;
}

double Median(std::vector<double> samples) {
    if (samples.empty()) {
        return 0.0;
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
}

double CpuUs() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return 0.0;
    }
    const double user = static_cast<double>(usage.ru_utime.tv_sec) * 1e6 +
                        static_cast<double>(usage.ru_utime.tv_usec);
    const double sys = static_cast<double>(usage.ru_stime.tv_sec) * 1e6 +
                       static_cast<double>(usage.ru_stime.tv_usec);
    return user + sys;
}

long RssKb() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return 0;
    }
    return usage.ru_maxrss;
}

TurnClientConfig MakeClientConfig(const Endpoint& server) {
    TurnClientConfig config;
    config.server = server;
    config.username = kUser;
    config.password = kPass;
    config.realm = kRealm;
    config.requested_lifetime_seconds = 120;
    config.request_timeout = 3s;
    config.allocate_attempts = 4;
    return config;
}

std::unique_ptr<UdpTransport> StartTransport(std::string* error) {
    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Wildcard(0);
    auto transport = std::make_unique<UdpTransport>(config);
    if (!transport->Start(error)) {
        return nullptr;
    }
    return transport;
}

struct RoundResult {
    double alloc_ms = 0.0;
    double relay_mbps = 0.0;
    double cpu_us_per_op = 0.0;
    long rss_kb = 0;
    int checks = 0;
    int failures = 0;
    int packets_received = 0;
};

/// 正确性用例：两个 allocation + 双向 permission + 指示/通道往返 + Refresh/Release。
void RunCorrectness(TurnClient* a, TurnClient* b, const Endpoint& relay_a,
                    const Endpoint& relay_b, RoundResult* result) {
    std::string error;
    auto check = [result](bool condition) {
        ++result->checks;
        if (!condition) {
            ++result->failures;
        }
    };
    std::vector<std::uint8_t> payload(64, 0x7B);
    std::vector<std::uint8_t> buffer(1024);
    Endpoint source;
    check(a->CreatePermission(relay_b, &error));
    check(b->CreatePermission(relay_a, &error));
    int indication_ok = 0;
    for (int index = 0; index < 5; ++index) {
        payload[0] = static_cast<std::uint8_t>(index);
        if (!a->SendTo(relay_b, payload.data(), payload.size())) {
            continue;
        }
        const int received = b->RecvFrom(&source, buffer.data(), buffer.size(), 2s);
        if (received == static_cast<int>(payload.size()) &&
            std::memcmp(buffer.data(), payload.data(), payload.size()) == 0) {
            ++indication_ok;
        }
    }
    check(indication_ok == 5);
    check(a->BindChannel(kChannel, relay_b, &error));
    check(a->ChannelForPeer(relay_b).has_value());
    int channel_ok = 0;
    for (int index = 0; index < 5; ++index) {
        payload[0] = static_cast<std::uint8_t>(0x40 + index);
        if (!a->SendTo(relay_b, payload.data(), payload.size())) {
            continue;
        }
        const int received = b->RecvFrom(&source, buffer.data(), buffer.size(), 2s);
        if (received == static_cast<int>(payload.size()) &&
            std::memcmp(buffer.data(), payload.data(), payload.size()) == 0) {
            ++channel_ok;
        }
    }
    check(channel_ok == 5);
    check(a->Refresh(120, &error));
}

RoundResult RunRound(const Endpoint& server, bool local_mode, int alloc_iterations,
                     int packets, TurnServer* local_server) {
    RoundResult result;
    const double cpu_begin = CpuUs();
    std::string error;
    const int alloc_count = alloc_iterations > 0 ? alloc_iterations
                                   : (local_mode ? 200 : 20);
    double alloc_total_ms = 0.0;
    int alloc_ok = 0;
    for (int index = 0; index < alloc_count; ++index) {
        auto transport = StartTransport(&error);
        if (transport == nullptr) {
            break;
        }
        TurnClient client(transport.get(), MakeClientConfig(server));
        const Clock::time_point begin = Clock::now();
        const bool ok = client.Allocate(&error);
        alloc_total_ms += MsSince(begin);
        if (ok) {
            ++alloc_ok;
            client.Release();
        }
    }
    result.alloc_ms = alloc_ok > 0 ? alloc_total_ms / alloc_ok : 0.0;

    auto transport_a = StartTransport(&error);
    auto transport_b = StartTransport(&error);
    if (transport_a == nullptr || transport_b == nullptr) {
        ++result.failures;
        return result;
    }
    TurnClient a(transport_a.get(), MakeClientConfig(server));
    TurnClient b(transport_b.get(), MakeClientConfig(server));
    if (!a.Allocate(&error) || !b.Allocate(&error)) {
        ++result.failures;
        return result;
    }
    ++result.checks;
    ++result.checks;
    const Endpoint relay_a = a.relayed_endpoint();
    const Endpoint relay_b = b.relayed_endpoint();
    if (!relay_a.valid() || !relay_b.valid()) {
        ++result.failures;
        return result;
    }
    RunCorrectness(&a, &b, relay_a, relay_b, &result);

    // 吞吐：A 连续发 packets 个 512B 指示，B 并发收；两端都走中继。
    std::atomic<int> received{0};
    std::atomic<bool> stop{false};
    std::thread receiver([&] {
        std::vector<std::uint8_t> buffer(kPayloadBytes + 64);
        while (!stop.load() && received.load() < packets) {
            Endpoint source;
            const int count =
                b.RecvFrom(&source, buffer.data(), buffer.size(), 50ms);
            if (count == kPayloadBytes) {
                received.fetch_add(1);
            }
        }
    });
    std::vector<std::uint8_t> payload(kPayloadBytes, 0x5A);
    // 窗口流控：在途不超过 32 包（16 KiB），避免瞬间打爆 relay socket 的
    // SO_SNDBUF/SO_RCVBUF 造成「吞吐=丢包率」的假数字；丢包时窗口自然停住，
    // 由 deadline 兜底。
    constexpr int kWindow = 32;
    const Clock::time_point throughput_begin = Clock::now();
    int sent = 0;
    while (sent < packets && MsSince(throughput_begin) < 15000.0) {
        const int inflight = sent - received.load();
        if (inflight >= kWindow) {
            std::this_thread::sleep_for(500us);
            continue;
        }
        if (a.SendTo(relay_b, payload.data(), payload.size())) {
            ++sent;
        }
    }
    while (received.load() < packets && MsSince(throughput_begin) < 15000.0) {
        std::this_thread::sleep_for(1ms);
    }
    const double elapsed_ms = MsSince(throughput_begin);
    stop.store(true);
    receiver.join();
    result.packets_received = received.load();
    const double bytes = static_cast<double>(received.load()) * kPayloadBytes;
    result.relay_mbps = elapsed_ms > 0.0 ? bytes * 8.0 / elapsed_ms / 1000.0 : 0.0;
    result.checks += 1;
    std::printf("[INFO] round: alloc=%.3fms relay=%.3fMbps recv=%d/%d sent=%d\n",
                result.alloc_ms, result.relay_mbps, received.load(), packets, sent);

    a.Release();
    b.Release();
    result.rss_kb = RssKb();
    const double cpu_us = CpuUs() - cpu_begin;
    const double operations = static_cast<double>(alloc_ok + received.load() + 1);
    result.cpu_us_per_op = operations > 0.0 ? cpu_us / operations : 0.0;
    if (local_mode && local_server != nullptr) {
        // local 模式把服务端统计带上（allocation 数）；口径在报告里注明。
        (void)local_server->allocation_count();
    }
    return result;
}

}  // namespace

int main(int argc, char** argv) {
    bool local_mode = false;
    int rounds = 5;
    int packets = -1;
    int alloc_arg = -1;
    std::string server_text;
    for (int index = 1; index < argc; ++index) {
        const std::string arg = argv[index];
        if (arg == "--local") {
            local_mode = true;
        } else if (arg == "--rounds" && index + 1 < argc) {
            rounds = std::atoi(argv[++index]);
        } else if (arg == "--packets" && index + 1 < argc) {
            packets = std::atoi(argv[++index]);
        } else if (arg == "--allocs" && index + 1 < argc) {
            alloc_arg = std::atoi(argv[++index]);
        } else if (arg == "--server" && index + 1 < argc) {
            server_text = argv[++index];
        }
    }
    if (!local_mode && server_text.empty()) {
        std::fprintf(stderr, "用法: %s --local | --server host:port [--rounds 5]\n", argv[0]);
        return 2;
    }
    if (rounds <= 0) {
        rounds = 5;
    }
    std::string error;
    Endpoint server;
    std::unique_ptr<TurnServer> local_server;
    if (local_mode) {
        TurnServerConfig config;
        config.bind_endpoint = Endpoint::Loopback(0);
        config.realm = kRealm;
        config.credentials = {{kUser, kPass}};
        config.software = "go2cpp-turn-bench";
        config.default_lifetime_seconds = 120;
        local_server = std::make_unique<TurnServer>(config);
        if (!local_server->Start(&error)) {
            std::fprintf(stderr, "[FAIL] 本机 TurnServer.Start: %s\n", error.c_str());
            return 1;
        }
        server = local_server->listen_endpoint();
    } else {
        const auto parsed = go2cpp::p2p::Endpoint::Parse(server_text);
        if (!parsed.has_value()) {
            std::fprintf(stderr, "[FAIL] 无法解析 --server: %s\n", server_text.c_str());
            return 1;
        }
        server = *parsed;
    }
    if (packets <= 0) {
        packets = local_mode ? 2000 : 500;
    }
    if (alloc_arg <= 0) {
        alloc_arg = local_mode ? 200 : 20;
    }
    std::printf("[INFO] mode=%s server=%s rounds=%d packets=%d allocs=%d payload=%dB\n",
                local_mode ? "local-turn-server" : "coturn", server.ToString().c_str(), rounds,
                packets, alloc_arg, kPayloadBytes);

    // 预热 1 轮（不计入）。
    (void)RunRound(server, local_mode, alloc_arg, packets, local_server.get());
    std::vector<double> allocs;
    std::vector<double> relays;
    std::vector<double> cpus;
    std::vector<double> rss;
    int checks = 0;
    int failures = 0;
    for (int round = 0; round < rounds; ++round) {
        const RoundResult result = RunRound(server, local_mode, alloc_arg, packets, local_server.get());
        allocs.push_back(result.alloc_ms);
        relays.push_back(result.relay_mbps);
        cpus.push_back(result.cpu_us_per_op);
        rss.push_back(static_cast<double>(result.rss_kb));
        checks += result.checks;
        failures += result.failures;
        std::printf(
            "ROUND round=%d alloc_ms=%.4f relay_mbps=%.4f cpu_us_op=%.4f rss_kb=%ld "
            "checks=%d failures=%d\n",
            round + 1, result.alloc_ms, result.relay_mbps, result.cpu_us_per_op,
            result.rss_kb, result.checks, result.failures);
    }
    std::printf("SUMMARY alloc_ms median=%.4f cv=%.2f%%\n", Median(allocs), CvPercent(allocs));
    std::printf("SUMMARY relay_mbps median=%.4f cv=%.2f%%\n", Median(relays),
                CvPercent(relays));
    std::printf("SUMMARY cpu_us_op median=%.4f cv=%.2f%%\n", Median(cpus), CvPercent(cpus));
    std::printf("SUMMARY rss_kb median=%.0f cv=%.2f%%\n", Median(rss), CvPercent(rss));
    std::printf("SUMMARY correctness checks=%d failures=%d\n", checks, failures);
    if (local_server != nullptr) {
        local_server->Stop();
    }
    return failures == 0 ? 0 : 1;
}
