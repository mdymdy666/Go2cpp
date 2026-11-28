/**
 * @file bench_turn_rfc.cpp
 * @brief T3 C 阶段：RFC 5766 TurnServer/TurnClient 中继数据面吞吐 vs 直连 UDP。
 * @details 同进程、同窗口交替测量两个场景：
 *          - `direct`：UdpTransport 直接发往回环 echo peer；
 *          - `turn`：TurnClient 经 TurnServer 中继（ChannelBind 后走 ChannelData），
 *            对端仍是同一个 echo peer。
 *          每轮测「发第 1 包 → 收齐最后一包」的墙钟时间，输出 µs/包、MiB/s、
 *          收发计数；最后给 5 轮中位数、样本 CV（n−1 标准差/均值）与
 *          中继/直连比值，并打印 /proc/loadavg。
 *
 *          构建（只构建，不注册 ctest）：
 *          `cmake --build .build-p2p4 --target go2cpp_bench_turn_rfc`
 *          运行（绑核 + 5 轮）：
 *          `taskset -c 2 .build-p2p4/go2cpp_bench_turn_rfc 5000 5 512`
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
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "go2cpp/p2p/turn_rfc.hpp"

namespace {

using namespace std::chrono_literals;
using namespace go2cpp::p2p;
using Clock = std::chrono::steady_clock;

constexpr std::uint16_t kChannel = 0x4000;
constexpr std::uint64_t kPatternSeed = 1315423911ULL;
/// 在途窗口（包）：发送数 − 已收数达到该值就等待，既避免缓冲溢出，
/// 又让完成时间由处理路径决定（固定 sleep 节流会让两头都被 sleep 粒度支配）。
constexpr std::uint64_t kWindow = 200;

struct Result {
    double ms = 0.0;
    std::uint64_t received = 0;
};

std::string ReadLoadavg() {
    std::ifstream input("/proc/loadavg");
    std::string text;
    std::getline(input, text);
    return text.empty() ? "?" : text;
}

UdpTransportConfig LoopbackConfig() {
    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    return config;
}

void FillPayload(std::vector<std::uint8_t>* payload, std::uint64_t seq) {
    std::memcpy(payload->data(), &seq, sizeof(seq));
    for (std::size_t offset = sizeof(seq); offset < payload->size(); ++offset) {
        (*payload)[offset] = static_cast<std::uint8_t>((seq * kPatternSeed + offset * 7ULL) & 0xFFU);
    }
}

double CvPercent(const std::vector<double>& values) {
    if (values.size() < 2) {
        return 0.0;
    }
    double mean = 0.0;
    for (double value : values) {
        mean += value;
    }
    mean /= static_cast<double>(values.size());
    if (mean == 0.0) {
        return 0.0;
    }
    double variance = 0.0;
    for (double value : values) {
        variance += (value - mean) * (value - mean);
    }
    variance /= static_cast<double>(values.size() - 1);
    return std::sqrt(variance) / mean * 100.0;
}

double Median(std::vector<double> values) {
    if (values.empty()) {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    const std::size_t middle = values.size() / 2;
    if ((values.size() % 2) == 1) {
        return values[middle];
    }
    return (values[middle - 1] + values[middle]) / 2.0;
}

/// 回环 echo：收到什么原样回给源地址，统计回显数。
class EchoPeer {
public:
    EchoPeer() : m_transport(LoopbackConfig()) {}
    ~EchoPeer() { Stop(); }

    bool Start(std::string* error) {
        if (!m_transport.Start(error)) {
            return false;
        }
        m_running = true;
        m_thread = std::thread([this] {
            std::vector<std::uint8_t> buffer(65536);
            while (m_running) {
                Endpoint source;
                const int received =
                    m_transport.RecvFrom(&source, buffer.data(), buffer.size(), 50ms);
                if (received > 0) {
                    (void)m_transport.SendTo(source, buffer.data(),
                                              static_cast<std::size_t>(received));
                }
            }
        });
        return true;
    }

    void Stop() {
        m_running = false;
        if (m_thread.joinable()) {
            m_thread.join();
        }
        m_transport.Stop();
    }

    Endpoint endpoint() const { return m_transport.LocalEndpoint(); }

private:
    UdpTransport m_transport;
    std::atomic<bool> m_running{false};
    std::thread m_thread;
};

/// 直连 UDP：sender → echo → sender，与 TURN 场景共用同一 echo 实现。
Result RunDirect(int packets, std::size_t payload_size) {
    std::string error;
    EchoPeer echo;
    if (!echo.Start(&error)) {
        std::fprintf(stderr, "[bench] echo start 失败: %s\n", error.c_str());
        return {};
    }
    UdpTransport sender(LoopbackConfig());
    if (!sender.Start(&error)) {
        std::fprintf(stderr, "[bench] sender start 失败: %s\n", error.c_str());
        return {};
    }
    std::vector<std::uint8_t> payload(payload_size);
    // 接收必须与发送并行：先发完再收会让 sender 的 SO_RCVBUF（约 416×512B）
    // 溢出被内核丢包，直连样本不可信（实测只收到 333/5000）。
    std::atomic<std::uint64_t> received{0};
    std::atomic<bool> stop{false};
    std::thread receiver([&] {
        std::vector<std::uint8_t> buffer(65536);
        while (!stop) {
            const int length = sender.RecvFrom(nullptr, buffer.data(), buffer.size(), 50ms);
            if (length == static_cast<int>(payload_size)) {
                ++received;
            }
        }
    });
    const Clock::time_point begin = Clock::now();
    std::uint64_t sent = 0;
    for (int index = 0; index < packets; ++index) {
        while (sent - received.load() >= kWindow) {
            if (Clock::now() > begin + 20s) {
                break;
            }
            std::this_thread::sleep_for(50us);
        }
        FillPayload(&payload, static_cast<std::uint64_t>(index));
        if (!sender.SendTo(echo.endpoint(), payload.data(), payload.size())) {
            break;
        }
        ++sent;
    }
    const Clock::time_point deadline = Clock::now() + 10s;
    while (received.load() < static_cast<std::uint64_t>(packets) && Clock::now() < deadline) {
        std::this_thread::sleep_for(5ms);
    }
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    stop = true;
    receiver.join();
    echo.Stop();
    sender.Stop();
    return {ms, received.load()};
}

/// 中继：client → TurnServer → echo → TurnServer → client（ChannelData 数据面）。
Result RunTurn(int packets, std::size_t payload_size) {
    std::string error;
    TurnServerConfig server_config;
    server_config.bind_endpoint = Endpoint::Loopback(0);
    server_config.realm = "go2cpp.test";
    server_config.credentials = {{"go2cpp", "testpass2026"}};
    server_config.software = "go2cpp-turn-bench";
    TurnServer server(server_config);
    if (!server.Start(&error)) {
        std::fprintf(stderr, "[bench] turn server start 失败: %s\n", error.c_str());
        return {};
    }
    EchoPeer echo;
    if (!echo.Start(&error)) {
        std::fprintf(stderr, "[bench] echo start 失败: %s\n", error.c_str());
        return {};
    }
    UdpTransport transport(LoopbackConfig());
    if (!transport.Start(&error)) {
        std::fprintf(stderr, "[bench] transport start 失败: %s\n", error.c_str());
        return {};
    }
    TurnClientConfig client_config;
    client_config.server = server.listen_endpoint();
    client_config.username = "go2cpp";
    client_config.password = "testpass2026";
    client_config.realm = "go2cpp.test";
    client_config.requested_lifetime_seconds = 600;
    client_config.request_timeout = 2s;
    client_config.allocate_attempts = 5;
    TurnClient client(&transport, client_config);
    if (!client.Allocate(&error) || !client.BindChannel(kChannel, echo.endpoint(), &error)) {
        std::fprintf(stderr, "[bench] turn 准备失败: %s\n", error.c_str());
        server.Stop();
        echo.Stop();
        return {};
    }
    std::vector<std::uint8_t> payload(payload_size);
    std::atomic<std::uint64_t> received{0};
    std::atomic<bool> stop{false};
    std::thread receiver([&] {
        std::vector<std::uint8_t> buffer(65536);
        while (!stop) {
            Endpoint source;
            const int length = client.RecvFrom(&source, buffer.data(), buffer.size(), 50ms);
            if (length == static_cast<int>(payload_size)) {
                ++received;
            }
        }
    });
    const Clock::time_point begin = Clock::now();
    std::uint64_t sent = 0;
    for (int index = 0; index < packets; ++index) {
        while (sent - received.load() >= kWindow) {
            if (Clock::now() > begin + 20s) {
                break;
            }
            std::this_thread::sleep_for(50us);
        }
        FillPayload(&payload, static_cast<std::uint64_t>(index));
        if (!client.SendTo(echo.endpoint(), payload.data(), payload.size())) {
            break;
        }
        ++sent;
    }
    const Clock::time_point deadline = Clock::now() + 10s;
    while (received.load() < static_cast<std::uint64_t>(packets) && Clock::now() < deadline) {
        std::this_thread::sleep_for(5ms);
    }
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    stop = true;
    receiver.join();
    client.Release();
    transport.Stop();
    echo.Stop();
    server.Stop();
    return {ms, received.load()};
}

}  // namespace

int main(int argc, char** argv) {
    const int packets = argc > 1 ? std::atoi(argv[1]) : 20000;
    const int rounds = argc > 2 ? std::atoi(argv[2]) : 5;
    const int payload_arg = argc > 3 ? std::atoi(argv[3]) : 512;
    if (packets <= 0 || rounds <= 0 || payload_arg < 16) {
        std::fprintf(stderr, "usage: %s [packets=20000] [rounds=5] [payload=512]\n", argv[0]);
        return 2;
    }
    const std::size_t payload_size = static_cast<std::size_t>(payload_arg);
    std::printf("[turn-bench] packets=%d rounds=%d payload=%zuB loadavg=%s\n", packets, rounds,
                payload_size, ReadLoadavg().c_str());

    // 预热一轮（小规模）：首轮含服务端/客户端初始化与首次页错误，实测会让
    // 5 轮样本的 CV 升到 34%（warm-up 后 <5%）。
    (void)RunDirect(200, payload_size);
    (void)RunTurn(200, payload_size);

    std::vector<double> direct_us;
    std::vector<double> turn_us;
    bool valid = true;
    for (int round = 0; round < rounds; ++round) {
        const Result direct = RunDirect(packets, payload_size);
        const Result turn = RunTurn(packets, payload_size);
        if (direct.received != static_cast<std::uint64_t>(packets) ||
            turn.received != static_cast<std::uint64_t>(packets)) {
            valid = false;
            std::fprintf(stderr, "[turn-bench] round=%d 丢包: direct=%llu turn=%llu\n",
                         round + 1, static_cast<unsigned long long>(direct.received),
                         static_cast<unsigned long long>(turn.received));
        }
        const double direct_per_packet = direct.ms * 1000.0 / packets;
        const double turn_per_packet = turn.ms * 1000.0 / packets;
        direct_us.push_back(direct_per_packet);
        turn_us.push_back(turn_per_packet);
        std::printf(
            "[turn-bench] round=%d direct: %.2fms %.3fus/pkt %.1fMiB/s | turn: %.2fms "
            "%.3fus/pkt %.1fMiB/s | turn/direct=%.3fx\n",
            round + 1, direct.ms, direct_per_packet,
            (packets * payload_size) / (direct.ms / 1000.0) / (1024.0 * 1024.0), turn.ms,
            turn_per_packet,
            (packets * payload_size) / (turn.ms / 1000.0) / (1024.0 * 1024.0),
            turn_per_packet / direct_per_packet);
    }
    const double direct_median = Median(direct_us);
    const double turn_median = Median(turn_us);
    std::printf(
        "[turn-bench] median direct=%.3fus/pkt (CV %.3f%%) turn=%.3fus/pkt (CV %.3f%%) "
        "ratio=%.3fx loadavg=%s valid=%s\n",
        direct_median, CvPercent(direct_us), turn_median, CvPercent(turn_us),
        turn_median / direct_median, ReadLoadavg().c_str(), valid ? "true" : "false");
    return valid ? 0 : 1;
}
