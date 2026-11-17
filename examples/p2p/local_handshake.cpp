/**
 * @file local_handshake.cpp
 * @brief P2P 模块最小本地示例：同进程双端、回环直连、无公网依赖。
 * @details 演示 `tests/p2p` 里被重复使用的最小闭环：
 *
 *          1. `LoopbackSignaling::CreatePair()` 造一对进程内信令端点（真实部署
 *             换成 IM/RPC 即可，接口只有 Send/Recv 两个方法）；
 *          2. 两端各自 `P2PChannel`，`bind_endpoint = 127.0.0.1:0`，不配 STUN /
 *             TURN——只收集 host 候选（含回环），适用于同机双端或局域网；
 *          3. 两个线程同时 `Connect()`（打洞必须双方同时发包，串行会死等）；
 *          4. `Send()` / `Recv()` 一次业务数据，再读 `SessionId()` / `PeerEndpoint()` /
 *             `Stats()` 这些上层集成要用的可观测点。
 *
 *          构建与运行（约 1 秒，不需要 root、不需要网络）见同目录 README.md。
 *
 * @author go2cpp contributors
 * @date 2026-11-17
 * @copyright MIT License
 */

#include <chrono>
#include <cstdio>
#include <thread>

#include "go2cpp/p2p/p2p_channel.hpp"
#include "go2cpp/p2p/signaling.hpp"

namespace {

using namespace go2cpp::p2p;
using namespace std::chrono_literals;

}  // namespace

int main() {
    auto signaling = LoopbackSignaling::CreatePair();

    P2PConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);  // 端口 0：内核分配
    config.connect_timeout = 3000ms;
    config.enable_relay = false;  // 本示例不部署 TURN
    // stun_servers 留空：只收集 host 候选（127.0.0.1），不需要公网 STUN。

    P2PConfig config_a = config;
    P2PConfig config_b = config;
    config_a.signaling = signaling.first.get();
    config_b.signaling = signaling.second.get();

    P2PChannel a(config_a);
    P2PChannel b(config_b);

    bool ok_a = false;
    bool ok_b = false;
    // 双方必须并发 Connect：候选交换走信令邮箱，单边阻塞会让另一边拿不到候选。
    std::thread thread_a([&] { ok_a = a.Connect(3000ms); });
    std::thread thread_b([&] { ok_b = b.Connect(3000ms); });
    thread_a.join();
    thread_b.join();

    if (!ok_a || !ok_b) {
        std::printf("[FAIL] 连接失败：a=%s (%s) b=%s (%s)\n", ok_a ? "true" : "false",
                    a.LastError().c_str(), ok_b ? "true" : "false", b.LastError().c_str());
        return 1;
    }

    const char kText[] = "hello p2p";
    if (!a.Send(kText, sizeof(kText) - 1)) {
        std::printf("[FAIL] A.Send 失败: %s\n", a.LastError().c_str());
        return 1;
    }
    char buffer[64] = {};
    const std::size_t received = b.Recv(buffer, sizeof(buffer), 1000ms);
    if (received != sizeof(kText) - 1) {
        std::printf("[FAIL] B.Recv 收到 %zu 字节: %s\n", received, b.LastError().c_str());
        return 1;
    }

    const P2PStats stats = a.Stats();
    std::printf("[OK] A connect: state=%s peer=%s session=%llu\n", P2PStateName(a.state()),
                a.PeerEndpoint().ToString().c_str(),
                static_cast<unsigned long long>(a.SessionId()));
    std::printf("[OK] B recv %zu 字节: %.*s (session=%llu, relayed=%s)\n", received,
                static_cast<int>(received), buffer,
                static_cast<unsigned long long>(b.SessionId()),
                b.IsRelayed() ? "true" : "false");
    std::printf("[OK] stats: sent=%llu bytes=%llu recv=%llu rtt=%.3fms\n",
                static_cast<unsigned long long>(stats.packets_sent),
                static_cast<unsigned long long>(stats.bytes_sent),
                static_cast<unsigned long long>(stats.packets_received), stats.rtt_ms);
    a.Close();
    b.Close();
    return 0;
}
