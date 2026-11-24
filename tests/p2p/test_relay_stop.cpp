/**
 * @file test_relay_stop.cpp
 * @brief RelayServer::Stop 的停止响应回归（MinGW 下曾偶发 join 卡死）。
 *
 * ## 背景（真实缺陷）
 *
 * MinGW 的 `platform::poll` 是 select 回退：`FD_SET` 在 `fd_count` 达到
 * `FD_SETSIZE`(64) 时会静默丢弃后续 fd；`Run()` 的 poll 集合是「监听 fd +
 * 每个 allocation 一个 relay fd」，allocation 超过 63 个后第 64 个之后的
 * relay fd 完全不被监听。旧实现还没有唤醒机制，`Stop()` 只能靠 100ms
 * poll 超时退出，join 偶发卡死（90 次 2 次，gdb 栈 `Run -> poll -> select`）。
 *
 * 修复包含两点：
 * 1. Windows 上改用 `WSAPoll`（无 fd 数量上限）；
 * 2. Stop 通过 loopback 唤醒 socket 显式打断 poll，不再依赖 100ms 超时。
 *
 * ## 断言
 * - 空闲 Start/Stop 30 轮：单次 Stop <= 2s，且中位延迟 <= 50ms
 *   （无唤醒时 Stop 必须等满 poll 超时 ~100ms，中位断言会稳定变红）；
 * - 1 个 allocation、101 个 allocation（越过 FD_SETSIZE 分界）时
 *   Stop 都 <= 2s，且不崩溃。
 */

#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "go2cpp/p2p/turn.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

using go2cpp::p2p::Endpoint;
using go2cpp::p2p::RelayClient;
using go2cpp::p2p::RelayClientConfig;
using go2cpp::p2p::RelayServer;
using go2cpp::p2p::RelayServerConfig;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;

std::atomic<int> g_failures{0};

void check(bool condition, const char* expression, const char* file, int line) {
    if (condition) {
        return;
    }
    g_failures.fetch_add(1, std::memory_order_relaxed);
    std::fprintf(stderr, "%s:%d: check failed: %s\n", file, line, expression);
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)

long long ElapsedMs(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start)
        .count();
}

/**
 * @brief 空闲 Start/Stop 30 轮：Stop 必须由唤醒立即返回，而不是等 poll 超时。
 */
void TestIdleStopLatency() {
    constexpr int kRounds = 30;
    constexpr long long kStopLimitMs = 2000;
    constexpr long long kMedianLimitMs = 50;
    std::vector<long long> latencies;
    latencies.reserve(kRounds);
    for (int round = 0; round < kRounds; ++round) {
        RelayServerConfig config;
        config.bind_endpoint = Endpoint::Loopback(0);
        RelayServer server(config);
        std::string error;
        CHECK(server.Start(&error));
        if (!server.started()) {
            std::fprintf(stderr, "[relay-stop] Start 失败: %s\n", error.c_str());
            return;
        }
        // 等 Run 线程真正进入 poll：否则 Stop 可能在线程首次检查 m_stop
        // 之前就把它置位，测不到「poll 是否被唤醒」这条路径（变异会漏检）。
        std::this_thread::sleep_for(20ms);
        const auto begin = Clock::now();
        server.Stop();
        const long long elapsed = ElapsedMs(begin);
        latencies.push_back(elapsed);
        CHECK(elapsed <= kStopLimitMs);
        CHECK(!server.started());
    }
    std::sort(latencies.begin(), latencies.end());
    const long long median = latencies[latencies.size() / 2];
    const long long worst = latencies.back();
    std::printf("[relay-stop] 空闲 Stop: rounds=%d median=%lldms max=%lldms\n",
                kRounds, median, worst);
    // 没有唤醒时 Stop 至少等满 kPollTimeoutMs(100ms)，中位断言会稳定变红。
    CHECK(median <= kMedianLimitMs);
}

/**
 * @brief 建指定数量的 allocation 后 Stop：先 Release 再停，避免客户端析构等待。
 */
void TestStopWithAllocations(std::size_t client_count) {
    RelayServerConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    config.max_allocations = 256;
    RelayServer server(config);
    std::string error;
    CHECK(server.Start(&error));
    if (!server.started()) {
        std::fprintf(stderr, "[relay-stop] Start 失败: %s\n", error.c_str());
        return;
    }

    std::vector<std::unique_ptr<UdpTransport>> transports;
    std::vector<std::unique_ptr<RelayClient>> clients;
    transports.reserve(client_count);
    clients.reserve(client_count);
    std::size_t allocated = 0;
    for (std::size_t i = 0; i < client_count; ++i) {
        UdpTransportConfig transport_config;
        transport_config.bind_endpoint = Endpoint::Loopback(0);
        auto transport = std::make_unique<UdpTransport>(transport_config);
        if (!transport->Start(&error)) {
            std::fprintf(stderr, "[relay-stop] transport %zu Start 失败: %s\n", i,
                         error.c_str());
            break;
        }
        RelayClientConfig client_config;
        client_config.server = server.listen_endpoint();
        client_config.request_timeout = 500ms;
        client_config.allocate_attempts = 3;
        client_config.requested_lifetime_ms = 60000;  // 10s 太短：101 个 client 串行建立若超 10s，最早的
                                                 // allocation 会被过期回收，count 少 1（2026-11-25 定位）
        auto client = std::make_unique<RelayClient>(transport.get(), client_config);
        if (!client->Allocate(&error)) {
            std::fprintf(stderr, "[relay-stop] client %zu Allocate 失败: %s\n", i,
                         error.c_str());
            transports.push_back(std::move(transport));
            clients.push_back(std::move(client));
            break;
        }
        ++allocated;
        transports.push_back(std::move(transport));
        clients.push_back(std::move(client));
    }
    CHECK(allocated == client_count);
    // 分配计数在 server 端异步更新：全量 ctest 并发（`ctest -j`）时，Allocate 返回后
    // 计数可能还没记全（实测 Stop 耗时从 11ms 涨到 213ms、偶发差 1）。这里做**有界等待**
    // （最长 2s），避免把「计数延迟」误判为产品缺陷；单独跑（无并发）时通常立即相等。
    for (int i = 0; i < 200 && server.allocation_count() != allocated; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    // 诊断打印已移除（2026-11-25，定位阶段完成）；保留 CHECK。
    CHECK(server.allocation_count() == allocated);

    const auto begin = Clock::now();
    for (auto& client : clients) {
        client->Release();
    }
    server.Stop();
    const long long elapsed = ElapsedMs(begin);
    std::printf("[relay-stop] allocation=%zu Stop: elapsed=%lldms\n", allocated, elapsed);
    CHECK(elapsed <= 2000);
    CHECK(!server.started());
}

}  // namespace

int main() {
    std::printf("=== RelayServer::Stop 响应回归 ===\n");
    TestIdleStopLatency();
    TestStopWithAllocations(1);
    // 64 是 FD_SETSIZE；101 个 allocation 让 poll 集合达到 102 个 fd，
    // 覆盖旧 select 回退「第 64 个之后静默丢弃」的分界点。
    TestStopWithAllocations(101);
    if (g_failures.load() != 0) {
        std::fprintf(stderr, "[relay-stop] failures=%d\n", g_failures.load());
        return 1;
    }
    std::printf("[relay-stop] all checks passed\n");
    return 0;
}
