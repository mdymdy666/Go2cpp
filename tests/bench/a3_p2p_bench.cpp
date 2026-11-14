/**
 * @file a3_p2p_bench.cpp
 * @brief p2p 模块 A3 基准：STUN Binding 往返、TURN Allocate/中继数据面、
 *        ICE 候选对收敛、打洞建链（直连 vs 中继两条路径）。
 *
 * @details A3 六项里「同窗口 A/B」对 p2p 的落法：
 *          - **STUN 场景**：go2cpp `StunClient::Exchange`（构造请求 + 解析响应 +
 *            服务端构造 XOR-MAPPED-ADDRESS）对比**裸 UDP echo 往返**（同 size、
 *            同回环、同窗口交替）→ 隔离协议处理开销；
 *          - **TURN 场景**：**中继路径**（client→server→peer→server→client，
 *            含自定义中继头编解码）对比**直连路径**（两个客户端 socket 直接
 *            往返）→ 「不同路径 A/B」；
 *          - **ICE 场景**：纯决策逻辑（8 对候选 checklist 收敛 + 提名 + 选中），
 *            无第二实现，不做 A/B（报告里如实标注）；
 *          - **punch 场景**：`P2PChannel` 双端真实 socket 建链，直连 vs 中继
 *            两条路径的成功率与建立耗时。
 *
 *   ./a3_p2p_bench --bench stun  --rounds 5 --iters 4000 --size 128
 *   ./a3_p2p_bench --bench turn  --rounds 5 --iters 2000 --size 512
 *   ./a3_p2p_bench --bench ice   --rounds 5 --iters 100000
 *   ./a3_p2p_bench --bench punch --rounds 5 --attempts 5
 *   ./a3_p2p_bench --ref-echo    --rounds 5 --iters 4000 --size 128
 *
 * 输出为逐行可解析文本（ROUND / SUMMARY / RSS / DATA 前缀），中位与 CV 由本
 * 程序在各子命令末尾汇总（与 `a3_network_bench` 一致）。
 *
 * @note 只读使用生产库，不改任何实现；bench 自身不注册 ctest（真实 socket
 *       计时受机器负载影响，不适合当回归）。
 * @author go2cpp A3 bench
 * @date 2026-11-14
 * @copyright MIT License
 */

#include "go2cpp/p2p/ice_pair.hpp"
#include "go2cpp/p2p/p2p_channel.hpp"
#include "go2cpp/p2p/signaling.hpp"
#include "go2cpp/p2p/stun_client.hpp"
#include "go2cpp/p2p/stun_message.hpp"
#include "go2cpp/p2p/stun_server.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "go2cpp/p2p/turn.hpp"

#include <algorithm>
#include <array>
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

namespace {

using go2cpp::p2p::Endpoint;
using go2cpp::p2p::IceChecklistConfig;
using go2cpp::p2p::IceNominationDecision;
using go2cpp::p2p::IcePairController;
using go2cpp::p2p::IceRole;
using go2cpp::p2p::IceSwitchoverConfig;
using go2cpp::p2p::LoopbackSignaling;
using go2cpp::p2p::P2PChannel;
using go2cpp::p2p::P2PConfig;
using go2cpp::p2p::RelayClient;
using go2cpp::p2p::RelayClientConfig;
using go2cpp::p2p::RelayServer;
using go2cpp::p2p::RelayServerConfig;
using go2cpp::p2p::StunClient;
using go2cpp::p2p::StunMessage;
using go2cpp::p2p::StunServer;
using go2cpp::p2p::StunServerConfig;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;

using Clock = std::chrono::steady_clock;

/// 单调时钟纳秒（与 IcePairController 的 `now_ns` 口径一致）。
std::int64_t NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               Clock::now().time_since_epoch())
        .count();
}

struct Summary {
    double median = 0.0;
    double mean = 0.0;
    double cv = 0.0;
    double min = 0.0;
    double max = 0.0;
    std::size_t count = 0;
};

/// 中位 / 均值 / CV（%）：与 a3_network_bench 完全同一口径。
Summary Summarize(std::vector<double> values) {
    Summary out;
    if (values.empty()) {
        return out;
    }
    std::sort(values.begin(), values.end());
    const std::size_t n = values.size();
    out.count = n;
    out.median = (n % 2 == 1) ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
    out.min = values.front();
    out.max = values.back();
    double sum = 0.0;
    for (double value : values) {
        sum += value;
    }
    out.mean = sum / static_cast<double>(n);
    double variance = 0.0;
    for (double value : values) {
        const double diff = value - out.mean;
        variance += diff * diff;
    }
    variance /= static_cast<double>(n);
    out.cv = (out.mean == 0.0) ? 0.0 : std::sqrt(variance) / out.mean * 100.0;
    return out;
}

/// 读 `/proc/self/smaps_rollup` 的 Rss（A3 要求的 RSS 口径）。
unsigned long long SmapsRssKb() {
    FILE* file = std::fopen("/proc/self/smaps_rollup", "r");
    if (file == nullptr) {
        return 0;
    }
    char line[256];
    unsigned long long kb = 0;
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        if (std::strncmp(line, "Rss:", 4) == 0) {
            (void)std::sscanf(line + 4, "%llu", &kb);
            break;
        }
    }
    std::fclose(file);
    return kb;
}

/// 读 `/proc/self/status` 的 VmHWM（峰值 RSS）。
unsigned long long PeakRssKb() {
    FILE* file = std::fopen("/proc/self/status", "r");
    if (file == nullptr) {
        return 0;
    }
    char line[256];
    unsigned long long kb = 0;
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        if (std::strncmp(line, "VmHWM:", 6) == 0) {
            (void)std::sscanf(line + 6, "%llu", &kb);
            break;
        }
    }
    std::fclose(file);
    return kb;
}

/// 一轮测量结果的一行输出。
void PrintRound(const char* bench, int round, const char* impl, double ns_per_op,
                std::uint64_t ops, std::uint64_t ok) {
    std::printf("ROUND bench=%s round=%d impl=%s ops=%llu ns_per_op=%.3f ok=%llu\n", bench,
                round, impl, static_cast<unsigned long long>(ops), ns_per_op,
                static_cast<unsigned long long>(ok));
    std::fflush(stdout);
}

/// 一个实现 5 轮的汇总（中位 / CV / min / max）。
void PrintSummary(const char* bench, const char* impl, const std::vector<double>& per_round,
                  std::uint64_t ops_per_round, std::uint64_t ok_total,
                  std::uint64_t ops_total) {
    const Summary summary = Summarize(per_round);
    std::printf(
        "SUMMARY bench=%s impl=%s rounds=%zu median_ns=%.3f mean_ns=%.3f cv_pct=%.3f "
        "min_ns=%.3f max_ns=%.3f ops_per_round=%llu ok_total=%llu ops_total=%llu\n",
        bench, impl, summary.count, summary.median, summary.mean, summary.cv, summary.min,
        summary.max, static_cast<unsigned long long>(ops_per_round),
        static_cast<unsigned long long>(ok_total), static_cast<unsigned long long>(ops_total));
    std::fflush(stdout);
}

/// 打印 RSS（smaps_rollup），供报告取「RSS 比」。
void PrintRss(const char* bench) {
    const unsigned long long rss = SmapsRssKb();
    const unsigned long long hwm = PeakRssKb();
    std::printf("RSS bench=%s smaps_rss_kb=%llu vmhwm_kb=%llu\n", bench,
                static_cast<unsigned long long>(rss), static_cast<unsigned long long>(hwm));
    std::fflush(stdout);
}

/// 原始线上字节等「数据量」证据（比值在报告里按同一口径计算）。
void PrintData(const char* bench, const char* impl, unsigned long long wire_bytes,
               unsigned long long payload_bytes, unsigned long long packets) {
    std::printf("DATA bench=%s impl=%s wire_bytes=%llu payload_bytes=%llu packets=%llu\n", bench,
                impl, static_cast<unsigned long long>(wire_bytes),
                static_cast<unsigned long long>(payload_bytes),
                static_cast<unsigned long long>(packets));
    std::fflush(stdout);
}

/// 裸 UDP echo 线程（STUN 场景的参照物、ref-echo 子命令的服务端）。
class EchoEndpoint {
public:
    bool Start() {
        UdpTransportConfig config;
        config.bind_endpoint = Endpoint::Loopback(0);
        m_transport = std::make_unique<UdpTransport>(config);
        std::string error;
        if (!m_transport->Start(&error)) {
            std::fprintf(stderr, "echo: UdpTransport.Start 失败: %s\n", error.c_str());
            return false;
        }
        m_endpoint = m_transport->LocalEndpoint();
        m_thread = std::thread([this]() { Loop(); });
        return true;
    }

    void Stop() {
        m_stop.store(true);
        if (m_thread.joinable()) {
            m_thread.join();
        }
        m_transport.reset();
    }

    Endpoint endpoint() const { return m_endpoint; }

private:
    void Loop() {
        std::vector<std::uint8_t> buffer(2048);
        while (!m_stop.load(std::memory_order_relaxed)) {
            Endpoint source;
            const int received = m_transport->RecvFrom(&source, buffer.data(), buffer.size(),
                                                       std::chrono::milliseconds(10));
            if (received > 0) {
                (void)m_transport->SendTo(source, buffer.data(),
                                          static_cast<std::size_t>(received));
            }
        }
    }

    std::unique_ptr<UdpTransport> m_transport;
    Endpoint m_endpoint;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
};

/// 一次 STUN Binding 往返（构造请求 → 发送 → 收响应 → 解析映射地址）。
std::uint64_t MeasureStunRoundTrips(StunClient* client, int iterations) {
    std::uint64_t ok = 0;
    for (int index = 0; index < iterations; ++index) {
        const auto result = client->Exchange(StunMessage::MakeBindingRequest(),
                                             std::chrono::milliseconds(500));
        if (result && result->message.GetMappedAddress().has_value()) {
            ++ok;
        }
    }
    return ok;
}

/// 一次裸 UDP echo 往返（与 STUN 同 size、同回环、同窗口）。
std::uint64_t MeasureEchoRoundTrips(UdpTransport* transport, const Endpoint& echo, int iterations,
                                    int payload_size) {
    std::vector<std::uint8_t> payload(static_cast<std::size_t>(payload_size), 0x5A);
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(payload_size) + 64);
    std::uint64_t ok = 0;
    for (int index = 0; index < iterations; ++index) {
        if (!transport->SendTo(echo, payload.data(), payload.size())) {
            continue;
        }
        Endpoint source;
        const int received = transport->RecvFrom(&source, buffer.data(), buffer.size(),
                                                 std::chrono::milliseconds(500));
        if (received == payload_size) {
            ++ok;
        }
    }
    return ok;
}

// ------------------------------------------------------------------ 场景 1：STUN

void BenchStun(int rounds, int iterations, int payload_size) {
    StunServerConfig server_config;
    server_config.primary = Endpoint::Loopback(0);
    server_config.support_change_request = false;
    StunServer server(server_config);
    std::string error;
    if (!server.Start(&error)) {
        std::fprintf(stderr, "stun: StunServer.Start 失败: %s\n", error.c_str());
        return;
    }
    const Endpoint server_endpoint = server.primary_endpoint();

    UdpTransportConfig client_config;
    client_config.bind_endpoint = Endpoint::Loopback(0);
    UdpTransport client_transport(client_config);
    if (!client_transport.Start(&error)) {
        std::fprintf(stderr, "stun: 客户端 UdpTransport.Start 失败: %s\n", error.c_str());
        server.Stop();
        return;
    }
    StunClient client(&client_transport, server_endpoint);

    EchoEndpoint echo;
    if (!echo.Start()) {
        server.Stop();
        return;
    }
    UdpTransportConfig echo_client_config;
    echo_client_config.bind_endpoint = Endpoint::Loopback(0);
    UdpTransport echo_client(echo_client_config);
    if (!echo_client.Start(&error)) {
        std::fprintf(stderr, "stun: echo 客户端 UdpTransport.Start 失败: %s\n", error.c_str());
        echo.Stop();
        server.Stop();
        return;
    }

    std::vector<double> go2cpp_rounds;
    std::vector<double> echo_rounds;
    go2cpp_rounds.reserve(static_cast<std::size_t>(rounds));
    echo_rounds.reserve(static_cast<std::size_t>(rounds));
    std::uint64_t go2cpp_ok_total = 0;
    std::uint64_t echo_ok_total = 0;

    for (int round = 1; round <= rounds; ++round) {
        // 同窗口 A/B：奇偶轮交换先后顺序，机器漂移对两者同向。
        const bool stun_first = (round % 2 == 1);
        double stun_ns = 0.0;
        double echo_ns = 0.0;
        std::uint64_t stun_ok = 0;
        std::uint64_t echo_ok = 0;
        if (stun_first) {
            const std::int64_t begin = NowNs();
            stun_ok = MeasureStunRoundTrips(&client, iterations);
            stun_ns = static_cast<double>(NowNs() - begin) / static_cast<double>(iterations);
            const std::int64_t echo_begin = NowNs();
            echo_ok = MeasureEchoRoundTrips(&echo_client, echo.endpoint(), iterations, payload_size);
            echo_ns = static_cast<double>(NowNs() - echo_begin) / static_cast<double>(iterations);
        } else {
            const std::int64_t echo_begin = NowNs();
            echo_ok = MeasureEchoRoundTrips(&echo_client, echo.endpoint(), iterations, payload_size);
            echo_ns = static_cast<double>(NowNs() - echo_begin) / static_cast<double>(iterations);
            const std::int64_t begin = NowNs();
            stun_ok = MeasureStunRoundTrips(&client, iterations);
            stun_ns = static_cast<double>(NowNs() - begin) / static_cast<double>(iterations);
        }
        go2cpp_rounds.push_back(stun_ns);
        echo_rounds.push_back(echo_ns);
        go2cpp_ok_total += stun_ok;
        echo_ok_total += echo_ok;
        PrintRound("stun", round, "go2cpp", stun_ns, static_cast<std::uint64_t>(iterations), stun_ok);
        PrintRound("stun", round, "ref-udp", echo_ns, static_cast<std::uint64_t>(iterations), echo_ok);
    }

    PrintSummary("stun", "go2cpp", go2cpp_rounds, static_cast<std::uint64_t>(iterations),
                 go2cpp_ok_total, static_cast<std::uint64_t>(rounds * iterations));
    PrintSummary("stun", "ref-udp", echo_rounds, static_cast<std::uint64_t>(iterations),
                 echo_ok_total, static_cast<std::uint64_t>(rounds * iterations));

    // 线上字节：请求 / 响应各序列化一次（不含 UDP/IP 头，A3 的数据量口径）。
    const StunMessage request = StunMessage::MakeBindingRequest();
    const auto request_wire = go2cpp::p2p::SerializeStunMessage(request);
    const auto response_wire = go2cpp::p2p::SerializeStunMessage(
        StunMessage::MakeBindingSuccess(request.transaction_id, server_endpoint));
    std::printf("INFO bench=stun request_wire_bytes=%zu response_wire_bytes=%zu "
                "stun_header_bytes=20\n",
                request_wire.size(), response_wire.size());
    std::printf("INFO bench=stun server_requests=%llu server_responses=%llu\n",
                static_cast<unsigned long long>(server.requests_served()),
                static_cast<unsigned long long>(server.responses_sent()));
    std::fflush(stdout);

    PrintRss("stun");
    echo.Stop();
    server.Stop();
}

// ------------------------------------------------- 场景 1b：STUN 编解码（工业对照）

/// 纯 CPU：零拷贝解析 44 B 响应 + 零分配构造 40 B 请求。
/// 与 `tests/bench/a3_p2p_bench` 的 Pion 对照程序和 `a3-p2p-bench.md` §5 同口径。
void BenchStunCodec(int rounds, int iterations) {
    std::array<std::uint8_t, go2cpp::p2p::kStunTransactionIdSize> transaction_id{};
    for (std::size_t index = 0; index < transaction_id.size(); ++index) {
        transaction_id[index] = static_cast<std::uint8_t>(index + 1);
    }
    std::uint8_t response[128] = {};
    const std::size_t response_bytes = go2cpp::p2p::BuildBindingSuccessWire(
        response, sizeof(response), transaction_id, Endpoint::FromIPv4("127.0.0.1", 5000), nullptr,
        nullptr, std::string_view());
    if (response_bytes == 0) {
        std::fprintf(stderr, "stun-codec: BuildBindingSuccessWire 失败\n");
        return;
    }
    std::printf("INFO bench=stun-codec response_bytes=%zu request_bytes=40\n", response_bytes);
    std::printf("HEX bench=stun-codec response=");
    for (std::size_t index = 0; index < response_bytes; ++index) {
        std::printf("%02x", response[index]);
    }
    std::printf("\n");
    std::fflush(stdout);

    std::vector<double> parse_rounds;
    std::vector<double> build_rounds;
    parse_rounds.reserve(static_cast<std::size_t>(rounds));
    build_rounds.reserve(static_cast<std::size_t>(rounds));
    std::uint64_t parse_ok_total = 0;
    std::uint64_t build_ok_total = 0;

    for (int round = 1; round <= rounds; ++round) {
        std::uint64_t parse_ok = 0;
        std::uint64_t build_ok = 0;
        double parse_ns = 0.0;
        double build_ns = 0.0;
        if (round % 2 == 1) {
            const std::int64_t begin = NowNs();
            for (int index = 0; index < iterations; ++index) {
                const auto view = go2cpp::p2p::ParseStunMessageView(response, response_bytes);
                if (view.has_value() && view->GetMappedAddress().has_value()) {
                    ++parse_ok;
                }
            }
            parse_ns = static_cast<double>(NowNs() - begin) / static_cast<double>(iterations);
            const std::int64_t build_begin = NowNs();
            std::array<std::uint8_t, 64> request_buffer{};
            for (int index = 0; index < iterations; ++index) {
                if (go2cpp::p2p::BuildBindingRequestWire(request_buffer.data(),
                                                         request_buffer.size(),
                                                         nullptr) == 40) {
                    ++build_ok;
                }
            }
            build_ns = static_cast<double>(NowNs() - build_begin) / static_cast<double>(iterations);
        } else {
            const std::int64_t build_begin = NowNs();
            std::array<std::uint8_t, 64> request_buffer{};
            for (int index = 0; index < iterations; ++index) {
                if (go2cpp::p2p::BuildBindingRequestWire(request_buffer.data(),
                                                         request_buffer.size(),
                                                         nullptr) == 40) {
                    ++build_ok;
                }
            }
            build_ns = static_cast<double>(NowNs() - build_begin) / static_cast<double>(iterations);
            const std::int64_t begin = NowNs();
            for (int index = 0; index < iterations; ++index) {
                const auto view = go2cpp::p2p::ParseStunMessageView(response, response_bytes);
                if (view.has_value() && view->GetMappedAddress().has_value()) {
                    ++parse_ok;
                }
            }
            parse_ns = static_cast<double>(NowNs() - begin) / static_cast<double>(iterations);
        }
        parse_rounds.push_back(parse_ns);
        build_rounds.push_back(build_ns);
        parse_ok_total += parse_ok;
        build_ok_total += build_ok;
        PrintRound("stun-codec", round, "go2cpp-parse", parse_ns,
                   static_cast<std::uint64_t>(iterations), parse_ok);
        PrintRound("stun-codec", round, "go2cpp-build", build_ns,
                   static_cast<std::uint64_t>(iterations), build_ok);
    }
    PrintSummary("stun-codec", "go2cpp-parse", parse_rounds,
                 static_cast<std::uint64_t>(iterations), parse_ok_total,
                 static_cast<std::uint64_t>(rounds * iterations));
    PrintSummary("stun-codec", "go2cpp-build", build_rounds,
                 static_cast<std::uint64_t>(iterations), build_ok_total,
                 static_cast<std::uint64_t>(rounds * iterations));
    PrintRss("stun-codec");
}

// ------------------------------------------------------------------ 场景 2：TURN

/// 中继数据面往返：A 发 B，B 原样回 A（都经 RelayServer 转发）。
std::uint64_t MeasureRelayRoundTrips(RelayClient* a, RelayClient* b,
                                     const Endpoint& a_relayed, const Endpoint& b_relayed,
                                     int iterations, int payload_size) {
    std::vector<std::uint8_t> payload(static_cast<std::size_t>(payload_size), 0x33);
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(payload_size) + 64);
    std::uint64_t ok = 0;
    for (int index = 0; index < iterations; ++index) {
        if (!a->SendTo(b_relayed, payload.data(), payload.size())) {
            continue;
        }
        Endpoint from;
        const int received =
            b->RecvFrom(&from, buffer.data(), buffer.size(), std::chrono::milliseconds(500));
        if (received != payload_size) {
            continue;
        }
        if (!b->SendTo(a_relayed, buffer.data(), static_cast<std::size_t>(received))) {
            continue;
        }
        Endpoint back;
        const int reply =
            a->RecvFrom(&back, buffer.data(), buffer.size(), std::chrono::milliseconds(500));
        if (reply == payload_size) {
            ++ok;
        }
    }
    return ok;
}

/// 直连路径往返（同一进程、两个裸 UDP socket；TURN 场景的 A/B 参照）。
std::uint64_t MeasureDirectRoundTrips(UdpTransport* a, UdpTransport* b, int iterations,
                                      int payload_size) {
    std::vector<std::uint8_t> payload(static_cast<std::size_t>(payload_size), 0x44);
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(payload_size) + 64);
    const Endpoint b_endpoint = b->LocalEndpoint();
    std::uint64_t ok = 0;
    for (int index = 0; index < iterations; ++index) {
        if (!a->SendTo(b_endpoint, payload.data(), payload.size())) {
            continue;
        }
        Endpoint from;
        const int received =
            b->RecvFrom(&from, buffer.data(), buffer.size(), std::chrono::milliseconds(500));
        if (received != payload_size) {
            continue;
        }
        if (!b->SendTo(from, buffer.data(), static_cast<std::size_t>(received))) {
            continue;
        }
        Endpoint back;
        const int reply =
            a->RecvFrom(&back, buffer.data(), buffer.size(), std::chrono::milliseconds(500));
        if (reply == payload_size) {
            ++ok;
        }
    }
    return ok;
}

void BenchTurn(int rounds, int iterations, int size, int alloc_iterations) {
    RelayServerConfig relay_config;
    relay_config.bind_endpoint = Endpoint::Loopback(0);
    RelayServer relay(relay_config);
    std::string error;
    if (!relay.Start(&error)) {
        std::fprintf(stderr, "turn: RelayServer.Start 失败: %s\n", error.c_str());
        return;
    }

    UdpTransportConfig transport_config;
    transport_config.bind_endpoint = Endpoint::Loopback(0);
    UdpTransport relay_transport_a(transport_config);
    UdpTransport relay_transport_b(transport_config);
    UdpTransport direct_transport_a(transport_config);
    UdpTransport direct_transport_b(transport_config);
    UdpTransport alloc_transport(transport_config);
    if (!relay_transport_a.Start(&error) || !relay_transport_b.Start(&error) ||
        !direct_transport_a.Start(&error) || !direct_transport_b.Start(&error) ||
        !alloc_transport.Start(&error)) {
        std::fprintf(stderr, "turn: UdpTransport.Start 失败: %s\n", error.c_str());
        relay.Stop();
        return;
    }

    RelayClientConfig client_config;
    client_config.server = relay.listen_endpoint();
    RelayClient client_a(&relay_transport_a, client_config);
    RelayClient client_b(&relay_transport_b, client_config);
    if (!client_a.Allocate(&error) || !client_b.Allocate(&error)) {
        std::fprintf(stderr, "turn: Allocate 失败: %s\n", error.c_str());
        relay.Stop();
        return;
    }
    const Endpoint relayed_a = client_a.relayed_endpoint();
    const Endpoint relayed_b = client_b.relayed_endpoint();
    std::printf("INFO bench=turn relayed_a=%s relayed_b=%s server=%s\n",
                relayed_a.ToString().c_str(), relayed_b.ToString().c_str(),
                relay.listen_endpoint().ToString().c_str());

    // --- 中继数据面 vs 直连数据面（同窗口交替） ---
    std::vector<double> relay_rounds;
    std::vector<double> direct_rounds;
    relay_rounds.reserve(static_cast<std::size_t>(rounds));
    direct_rounds.reserve(static_cast<std::size_t>(rounds));
    std::uint64_t relay_ok_total = 0;
    std::uint64_t direct_ok_total = 0;
    for (int round = 1; round <= rounds; ++round) {
        const bool relay_first = (round % 2 == 1);
        double relay_ns = 0.0;
        double direct_ns = 0.0;
        std::uint64_t relay_ok = 0;
        std::uint64_t direct_ok = 0;
        if (relay_first) {
            std::int64_t begin = NowNs();
            relay_ok = MeasureRelayRoundTrips(&client_a, &client_b, relayed_a, relayed_b,
                                              iterations, size);
            relay_ns = static_cast<double>(NowNs() - begin) / static_cast<double>(iterations);
            begin = NowNs();
            direct_ok = MeasureDirectRoundTrips(&direct_transport_a, &direct_transport_b,
                                                iterations, size);
            direct_ns = static_cast<double>(NowNs() - begin) / static_cast<double>(iterations);
        } else {
            std::int64_t begin = NowNs();
            direct_ok = MeasureDirectRoundTrips(&direct_transport_a, &direct_transport_b,
                                                iterations, size);
            direct_ns = static_cast<double>(NowNs() - begin) / static_cast<double>(iterations);
            begin = NowNs();
            relay_ok = MeasureRelayRoundTrips(&client_a, &client_b, relayed_a, relayed_b,
                                              iterations, size);
            relay_ns = static_cast<double>(NowNs() - begin) / static_cast<double>(iterations);
        }
        relay_rounds.push_back(relay_ns);
        direct_rounds.push_back(direct_ns);
        relay_ok_total += relay_ok;
        direct_ok_total += direct_ok;
        PrintRound("turn-data", round, "relay", relay_ns, static_cast<std::uint64_t>(iterations),
                   relay_ok);
        PrintRound("turn-data", round, "direct", direct_ns, static_cast<std::uint64_t>(iterations),
                   direct_ok);
    }
    PrintSummary("turn-data", "relay", relay_rounds, static_cast<std::uint64_t>(iterations),
                 relay_ok_total, static_cast<std::uint64_t>(rounds * iterations));
    PrintSummary("turn-data", "direct", direct_rounds, static_cast<std::uint64_t>(iterations),
                 direct_ok_total, static_cast<std::uint64_t>(rounds * iterations));

    // 中继线上字节：16 B 中继头 + 3 B 族/长度 + 4 B IPv4 端点 + 载荷（IPv4 路径）。
    PrintData("turn-data", "relay",
              static_cast<unsigned long long>(
                  (16 + 3 + 4 + static_cast<std::size_t>(size)) * 2 *
                  static_cast<std::size_t>(iterations) * static_cast<std::size_t>(rounds)),
              static_cast<unsigned long long>(
                  static_cast<std::size_t>(size) * 2 * static_cast<std::size_t>(iterations) *
                  static_cast<std::size_t>(rounds)),
              static_cast<unsigned long long>(2 * iterations * rounds));

    // --- TURN Allocate 往返（每轮 alloc_iterations 次 Allocate+Release） ---
    RelayClient alloc_client(&alloc_transport, client_config);
    std::vector<double> alloc_rounds;
    alloc_rounds.reserve(static_cast<std::size_t>(rounds));
    std::uint64_t alloc_ok_total = 0;
    for (int round = 1; round <= rounds; ++round) {
        std::uint64_t ok = 0;
        const std::int64_t begin = NowNs();
        for (int index = 0; index < alloc_iterations; ++index) {
            alloc_client.Release();
            if (alloc_client.Allocate(nullptr)) {
                ++ok;
            }
        }
        const double ns = static_cast<double>(NowNs() - begin) /
                          static_cast<double>(alloc_iterations);
        alloc_rounds.push_back(ns);
        alloc_ok_total += ok;
        PrintRound("turn-alloc", round, "go2cpp", ns,
                   static_cast<std::uint64_t>(alloc_iterations), ok);
    }
    PrintSummary("turn-alloc", "go2cpp", alloc_rounds,
                 static_cast<std::uint64_t>(alloc_iterations), alloc_ok_total,
                 static_cast<std::uint64_t>(rounds * alloc_iterations));
    alloc_client.Release();

    client_a.Release();
    client_b.Release();
    PrintRss("turn");
    relay.Stop();
}

// ------------------------------------------------------------------ 场景 3：ICE

/// 一次「候选对收敛」：8 对注册 → 激活 → 顺序检查全部成功 → 提名 → 选中。
bool OneIceEstablishment(IcePairController* controller, const Endpoint* locals,
                         const Endpoint* remotes, std::int64_t base_ns) {
    controller->Clear();
    for (int index = 0; index < 8; ++index) {
        if (!controller->AddPair(locals[index % 4], remotes[index],
                                 static_cast<std::uint32_t>(1000 + index),
                                 static_cast<std::uint32_t>(900 + index))) {
            return false;
        }
    }
    controller->ActivateChecklist();
    std::int64_t now = base_ns;
    int steps = 0;
    while (true) {
        const auto next = controller->NextChecklistCheck(now);
        if (!next.has_value()) {
            break;
        }
        controller->OnCheckSent(*next, now);
        controller->OnCheckSucceeded(*next, now, 0.5);
        now += 1000000;  // 每次检查推进 1 ms
        if (++steps > 32) {
            return false;  // 状态机没有收敛（异常）
        }
    }
    const auto event = controller->EvaluateNomination(now);
    if (event.decision != IceNominationDecision::kNominate) {
        return false;
    }
    return controller->Select(event.pair, now);
}

void BenchIce(int rounds, int iterations) {
    IceSwitchoverConfig config;
    config.checklist.enabled = true;
    config.checklist.max_in_progress = 1;
    config.checklist.pacing_interval = std::chrono::milliseconds(0);
    config.checklist.max_transactions = 3;
    config.checklist.prune_lower_priority = true;
    config.nomination_mode = go2cpp::p2p::IceNominationMode::kAggressive;
    config.role = IceRole::kControlling;
    IcePairController controller(config);

    Endpoint locals[4];
    Endpoint remotes[8];
    for (int index = 0; index < 4; ++index) {
        locals[index] = Endpoint::FromIPv4("10.0.0.1", static_cast<std::uint16_t>(30000 + index));
    }
    // 每个远端候选唯一：IcePairController 的 OnCheckSent/OnCheckSucceeded/Select
    // 按 remote 定位 pair，同一 remote 的多条 local 对无法被逐一驱动。
    for (int index = 0; index < 8; ++index) {
        remotes[index] = Endpoint::FromIPv4("10.0.0.2", static_cast<std::uint16_t>(40000 + index));
    }

    std::vector<double> per_round;
    per_round.reserve(static_cast<std::size_t>(rounds));
    std::uint64_t ok_total = 0;
    for (int round = 1; round <= rounds; ++round) {
        std::uint64_t ok = 0;
        const std::int64_t begin = NowNs();
        for (int index = 0; index < iterations; ++index) {
            if (OneIceEstablishment(&controller, locals, remotes,
                                    1000000000LL + static_cast<std::int64_t>(index) * 1000000LL)) {
                ++ok;
            }
        }
        const double ns =
            static_cast<double>(NowNs() - begin) / static_cast<double>(iterations);
        per_round.push_back(ns);
        ok_total += ok;
        PrintRound("ice", round, "go2cpp", ns, static_cast<std::uint64_t>(iterations), ok);
    }
    PrintSummary("ice", "go2cpp", per_round, static_cast<std::uint64_t>(iterations), ok_total,
                 static_cast<std::uint64_t>(rounds * iterations));
    PrintRss("ice");
}

// ------------------------------------------------------------------ 场景 4：打洞建链

struct PunchConfig {
    bool relayed = false;
    Endpoint turn_server;
};

/// 一次建链：GatherCandidates + 双线程 Connect + 收尾。返回耗时（ms）与是否成功。
bool OnePunchAttempt(const PunchConfig& punch, double* elapsed_ms) {
    auto signals = LoopbackSignaling::CreatePair();
    P2PConfig config_a;
    config_a.bind_endpoint = Endpoint::Loopback(0);
    config_a.signaling = signals.first.get();
    config_a.gather_host_candidates = !punch.relayed;
    config_a.enable_relay = punch.relayed;
    config_a.turn_server = punch.turn_server;
    config_a.connect_timeout = std::chrono::milliseconds(5000);
    config_a.check_interval = std::chrono::milliseconds(50);
    config_a.keepalive_interval = std::chrono::milliseconds(0);
    config_a.peer_timeout = std::chrono::milliseconds(0);
    P2PConfig config_b = config_a;
    config_b.signaling = signals.second.get();

    const std::int64_t begin = NowNs();
    P2PChannel channel_a(config_a);
    P2PChannel channel_b(config_b);
    channel_a.GatherCandidates();
    channel_b.GatherCandidates();
    std::atomic<bool> ok_a{false};
    std::atomic<bool> ok_b{false};
    std::thread thread_a([&]() {
        ok_a.store(channel_a.Connect(std::chrono::milliseconds(5000)));
    });
    std::thread thread_b([&]() {
        ok_b.store(channel_b.Connect(std::chrono::milliseconds(5000)));
    });
    thread_a.join();
    thread_b.join();
    const bool connected = ok_a.load() && ok_b.load();
    *elapsed_ms = static_cast<double>(NowNs() - begin) / 1e6;
    channel_a.Close();
    channel_b.Close();
    return connected;
}

void BenchPunch(int rounds, int attempts) {
    RelayServerConfig relay_config;
    relay_config.bind_endpoint = Endpoint::Loopback(0);
    relay_config.max_allocations = 512;
    RelayServer relay(relay_config);
    std::string error;
    if (!relay.Start(&error)) {
        std::fprintf(stderr, "punch: RelayServer.Start 失败: %s\n", error.c_str());
        return;
    }

    PunchConfig direct;
    PunchConfig relayed;
    relayed.relayed = true;
    relayed.turn_server = relay.listen_endpoint();

    std::vector<double> direct_ms;
    std::vector<double> relayed_ms;
    direct_ms.reserve(static_cast<std::size_t>(rounds));
    relayed_ms.reserve(static_cast<std::size_t>(rounds));
    std::uint64_t direct_ok_total = 0;
    std::uint64_t relayed_ok_total = 0;

    for (int round = 1; round <= rounds; ++round) {
        // 直连路径
        std::uint64_t direct_ok = 0;
        std::vector<double> direct_attempts;
        direct_attempts.reserve(static_cast<std::size_t>(attempts));
        for (int attempt = 0; attempt < attempts; ++attempt) {
            double elapsed = 0.0;
            if (OnePunchAttempt(direct, &elapsed)) {
                ++direct_ok;
                direct_attempts.push_back(elapsed);
            }
        }
        const Summary direct_summary = Summarize(direct_attempts);
        direct_ms.push_back(direct_summary.median);
        direct_ok_total += direct_ok;
        std::printf("ROUND bench=punch round=%d impl=direct attempts=%d ok=%llu median_ms=%.3f\n",
                    round, attempts, static_cast<unsigned long long>(direct_ok),
                    direct_summary.median);
        std::fflush(stdout);

        // 中继路径
        std::uint64_t relayed_ok = 0;
        std::vector<double> relayed_attempts;
        relayed_attempts.reserve(static_cast<std::size_t>(attempts));
        for (int attempt = 0; attempt < attempts; ++attempt) {
            double elapsed = 0.0;
            if (OnePunchAttempt(relayed, &elapsed)) {
                ++relayed_ok;
                relayed_attempts.push_back(elapsed);
            }
        }
        const Summary relayed_summary = Summarize(relayed_attempts);
        relayed_ms.push_back(relayed_summary.median);
        relayed_ok_total += relayed_ok;
        std::printf("ROUND bench=punch round=%d impl=relayed attempts=%d ok=%llu median_ms=%.3f\n",
                    round, attempts, static_cast<unsigned long long>(relayed_ok),
                    relayed_summary.median);
        std::fflush(stdout);
    }

    const Summary direct_stat = Summarize(direct_ms);
    const Summary relayed_stat = Summarize(relayed_ms);
    std::printf("SUMMARY bench=punch impl=direct rounds=%zu median_ms=%.3f cv_pct=%.3f\n",
                direct_stat.count, direct_stat.median, direct_stat.cv);
    std::printf("SUMMARY bench=punch impl=relayed rounds=%zu median_ms=%.3f cv_pct=%.3f\n",
                relayed_stat.count, relayed_stat.median, relayed_stat.cv);
    std::printf("PUNCH impl=direct attempts=%d ok=%llu rate_pct=%.1f\n", rounds * attempts,
                static_cast<unsigned long long>(direct_ok_total),
                100.0 * static_cast<double>(direct_ok_total) /
                    static_cast<double>(rounds * attempts));
    std::printf("PUNCH impl=relayed attempts=%d ok=%llu rate_pct=%.1f\n", rounds * attempts,
                static_cast<unsigned long long>(relayed_ok_total),
                100.0 * static_cast<double>(relayed_ok_total) /
                    static_cast<double>(rounds * attempts));
    std::fflush(stdout);
    PrintRss("punch");
    relay.Stop();
}

// ------------------------------------------------------------------ 参照进程

/// 独立进程的裸 UDP echo 客户端（RSS 对照用；不加载任何 p2p 协议逻辑）。
void BenchRefEcho(int rounds, int iterations, int payload_size) {
    EchoEndpoint echo;
    if (!echo.Start()) {
        return;
    }
    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    UdpTransport client(config);
    std::string error;
    if (!client.Start(&error)) {
        std::fprintf(stderr, "ref-echo: UdpTransport.Start 失败: %s\n", error.c_str());
        echo.Stop();
        return;
    }
    std::vector<double> per_round;
    per_round.reserve(static_cast<std::size_t>(rounds));
    std::uint64_t ok_total = 0;
    for (int round = 1; round <= rounds; ++round) {
        const std::int64_t begin = NowNs();
        const std::uint64_t ok =
            MeasureEchoRoundTrips(&client, echo.endpoint(), iterations, payload_size);
        const double ns = static_cast<double>(NowNs() - begin) / static_cast<double>(iterations);
        per_round.push_back(ns);
        ok_total += ok;
        PrintRound("ref-echo", round, "ref-udp", ns, static_cast<std::uint64_t>(iterations), ok);
    }
    PrintSummary("ref-echo", "ref-udp", per_round, static_cast<std::uint64_t>(iterations),
                 ok_total, static_cast<std::uint64_t>(rounds * iterations));
    PrintRss("ref-echo");
    echo.Stop();
}

void PrintUsage(const char* program) {
    std::fprintf(stderr,
                 "用法: %s --bench stun|turn|ice|punch [--rounds N] [--iters N] [--size N]\n"
                 "         [--attempts N] [--alloc-iters N]\n"
                 "      %s --ref-echo [--rounds N] [--iters N] [--size N]\n",
                 program, program);
}

}  // namespace

int main(int argc, char** argv) {
    std::string bench = "stun";
    int rounds = 5;
    int iterations = 0;  // 0 = 按场景取默认值
    int size = 128;
    int attempts = 5;
    int alloc_iterations = 0;  // 0 = 按场景取默认值
    bool ref_echo = false;

    for (int index = 1; index < argc; ++index) {
        const char* arg = argv[index];
        auto next_value = [&]() -> const char* {
            if (index + 1 >= argc) {
                return nullptr;
            }
            return argv[++index];
        };
        if (std::strcmp(arg, "--bench") == 0) {
            const char* value = next_value();
            if (value == nullptr) {
                PrintUsage(argv[0]);
                return 2;
            }
            bench = value;
        } else if (std::strcmp(arg, "--rounds") == 0) {
            const char* value = next_value();
            rounds = (value == nullptr) ? 0 : std::atoi(value);
        } else if (std::strcmp(arg, "--iters") == 0) {
            const char* value = next_value();
            iterations = (value == nullptr) ? 0 : std::atoi(value);
        } else if (std::strcmp(arg, "--size") == 0) {
            const char* value = next_value();
            size = (value == nullptr) ? 0 : std::atoi(value);
        } else if (std::strcmp(arg, "--attempts") == 0) {
            const char* value = next_value();
            attempts = (value == nullptr) ? 0 : std::atoi(value);
        } else if (std::strcmp(arg, "--alloc-iters") == 0) {
            const char* value = next_value();
            alloc_iterations = (value == nullptr) ? 0 : std::atoi(value);
        } else if (std::strcmp(arg, "--ref-echo") == 0) {
            ref_echo = true;
        } else if (std::strcmp(arg, "--help") == 0 || std::strcmp(arg, "-h") == 0) {
            PrintUsage(argv[0]);
            return 0;
        } else {
            std::fprintf(stderr, "未知参数: %s\n", arg);
            PrintUsage(argv[0]);
            return 2;
        }
    }
    if (rounds <= 0 || size <= 0) {
        std::fprintf(stderr, "参数非法: rounds=%d size=%d\n", rounds, size);
        return 2;
    }
    if (ref_echo) {
        BenchRefEcho(rounds, (iterations > 0) ? iterations : 4000, size);
        return 0;
    }
    if (bench == "stun") {
        BenchStun(rounds, (iterations > 0) ? iterations : 4000, size);
    } else if (bench == "stun-codec") {
        BenchStunCodec(rounds, (iterations > 0) ? iterations : 200000);
    } else if (bench == "turn") {
        BenchTurn(rounds, (iterations > 0) ? iterations : 2000, size,
                  (alloc_iterations > 0) ? alloc_iterations : 1500);
    } else if (bench == "ice") {
        BenchIce(rounds, (iterations > 0) ? iterations : 100000);
    } else if (bench == "punch") {
        BenchPunch(rounds, (attempts > 0) ? attempts : 5);
    } else {
        std::fprintf(stderr, "未知场景: %s\n", bench.c_str());
        PrintUsage(argv[0]);
        return 2;
    }
    return 0;
}
