#pragma once

/**
 * @file udp_proxy.hpp
 * @brief 用户态弱网代理：为无 CAP_NET_ADMIN 的环境模拟丢包 + 单向延迟 + 乱序。
 * @details 代理监听 127.0.0.1 的临时端口，客户端连代理，代理把包转发给
 *          服务端。每个方向独立丢弃 loss% 的包，其余包延迟 delay_ms 后
 *          转发。用于在 WSL 无法执行 tc netem 时仍能验证可靠层的重传与
 *          不可靠层的 DropStale。
 *
 *          **乱序注入**（G2 验收前提）：`reorder_rate` 非 0 时，每个方向
 *          维护一个「扣住槽」——以该概率把当前包扣住，等下一个包到达后
 *          先发后到的包、再发被扣住的包，即交换一对相邻包的顺序。被扣住
 *          的包最多滞留 `kHoldFlushMs` 毫秒（防止流尾的最后一个包永远不
 *          发）。乱序判定用**独立的 mt19937**（种子由 `seed` 派生），因此
 *          开关乱序不会改变 loss 的随机序列——A/B 对照时丢包行为完全一致。
 *
 *          线程模型：代理独占一个后台线程与一个 UDP socket；主线程只读取
 *          Start() 之后的端口和原子统计。不要在同一 UdpProxy 上调用两次
 *          Start()。
 *
 * @author go2cpp contributors
 * @date 2026-10-26
 * @copyright MIT License
 */

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "go2cpp/bento/net/link.hpp"

namespace bento_test {

/// @brief 单进程 UDP 弱网代理。
class UdpProxy final {
   public:
    /// 延迟队列上限：超过后按丢包处理，避免弱网下内存无限增长。
    static constexpr std::size_t kMaxDelayedPackets = 4096;

    /// 被扣住的乱序包最长滞留时间（毫秒）：流尾没有后续包时靠它兜底发送。
    static constexpr std::uint64_t kHoldFlushMs = 5;

    /// @param server 服务端地址（127.0.0.1:port）。
    /// @param loss_percent 每个方向的丢包百分比（0..100）。
    /// @param delay_ms 每个方向的固定延迟（0 表示立即转发）。
    /// @param seed 丢包/乱序随机种子，测试可复现。
    /// @param reorder_rate 乱序率（0..1，0 表示关闭）。>0 时按概率交换
    ///        相邻两个包的转发顺序；也接受 `BENTO_PROXY_REORDER` 环境变量
    ///        （百分比或 0..1），环境变量只在参数为 0 时生效。
    UdpProxy(const sockaddr_in& server, int loss_percent, int delay_ms, std::uint32_t seed,
             double reorder_rate = 0.0)
        : m_server(server),
          m_loss_percent(loss_percent),
          m_delay_ms(delay_ms),
          m_random(seed == 0 ? 0x9E3779B9U : seed),
          m_reorder_per_million(ReorderScaleFromRate(reorder_rate > 0.0
                                                         ? reorder_rate
                                                         : ReadReorderRateEnv())),
          m_reorder_random(MixReorderSeed(seed)),
          m_buffer(65536) {}

    ~UdpProxy() {
        Stop();
    }

    UdpProxy(const UdpProxy&) = delete;
    UdpProxy& operator=(const UdpProxy&) = delete;

    /// @brief 绑定临时端口并启动转发线程。
    bool Start(std::string* error) {
        if (!m_socket.Open("127.0.0.1", 0, error)) {
            return false;
        }
        m_thread = std::thread([this]() { Run(); });
        return true;
    }

    /// @brief 停止并 join 转发线程；幂等。
    void Stop() {
        if (!m_thread.joinable()) {
            return;
        }
        m_stop.store(true, std::memory_order_relaxed);
        m_thread.join();
        // 线程已停：把还扣在乱序槽里的包补发出去，避免尾部静默丢包。
        for (int direction = 0; direction < 2; ++direction) {
            if (!m_hold_valid[direction]) {
                continue;
            }
            const DelayedPacket& held = m_hold[direction];
            ForwardTo(held.destination, held.data.data(), held.data.size());
            m_hold_valid[direction] = false;
        }
    }

    std::uint16_t port() const noexcept {
        return m_socket.local_port();
    }
    std::uint64_t forwarded() const noexcept {
        return m_forwarded.load(std::memory_order_relaxed);
    }
    std::uint64_t dropped() const noexcept {
        return m_dropped.load(std::memory_order_relaxed);
    }
    /// @brief 实际发生的相邻包顺序交换次数（乱序注入的判别量）。
    std::uint64_t reorder_swaps() const noexcept {
        return m_reorder_swaps.load(std::memory_order_relaxed);
    }
    /// @brief 生效的乱序率（百万分比整数，便于测试断言）。
    std::uint32_t reorder_per_million() const noexcept {
        return m_reorder_per_million;
    }

   private:
    struct DelayedPacket {
        sockaddr_in destination{};
        std::vector<std::uint8_t> data;
    };

    /// 把 0..1 的乱序率换算成百万分比整数；NaN/负数按 0 处理。
    static std::uint32_t ReorderScaleFromRate(double rate) noexcept {
        if (!(rate > 0.0)) {
            return 0;
        }
        if (rate > 1.0) {
            rate = 1.0;
        }
        return static_cast<std::uint32_t>(rate * 1000000.0 + 0.5);
    }

    /// 解析 `BENTO_PROXY_REORDER`：接受 0..1 或 0..100（>1 视为百分比）。
    static double ReadReorderRateEnv() noexcept {
        const char* text = std::getenv("BENTO_PROXY_REORDER");
        if (text == nullptr || *text == '\0') {
            return 0.0;
        }
        char* end = nullptr;
        const double value = std::strtod(text, &end);
        if (end == text || !(value > 0.0)) {
            return 0.0;
        }
        return value > 1.0 ? value / 100.0 : value;
    }

    /// 乱序专用种子：与 loss 的 m_random 区分，保证开关乱序不影响丢包序列。
    static std::uint32_t MixReorderSeed(std::uint32_t seed) noexcept {
        const std::uint32_t base = seed == 0 ? 0x9E3779B9U : seed;
        return base ^ 0xA511E9B3U;
    }

    void Run() {
        while (!m_stop.load(std::memory_order_relaxed)) {
            const std::uint64_t now = go2cpp::bento::NowMs();
            FlushExpiredHolds(now);
            while (!m_delayed.empty() && m_delayed.begin()->first <= now) {
                auto node = m_delayed.extract(m_delayed.begin());
                DelayedPacket& packet = node.mapped();
                if (m_socket.SendTo(packet.destination, packet.data.data(), packet.data.size())) {
                    m_forwarded.fetch_add(1, std::memory_order_relaxed);
                }
            }
            const int ready = m_socket.WaitReadable(1);
            if (ready <= 0) {
                continue;
            }
            for (;;) {
                sockaddr_in from{};
                const int bytes = m_socket.RecvFrom(m_buffer.data(), m_buffer.size(), &from);
                if (bytes <= 0) {
                    break;
                }
                HandlePacket(from, m_buffer.data(), static_cast<std::size_t>(bytes));
            }
        }
    }

    void HandlePacket(const sockaddr_in& from, const std::uint8_t* data, std::size_t bytes) {
        sockaddr_in target{};
        int direction = 0;
        if (go2cpp::bento::UdpSocket::SamePeer(from, m_server)) {
            if (!m_have_client) {
                return;
            }
            target = m_client;
            direction = 1;  // 服务端 -> 客户端
        } else {
            if (!m_have_client) {
                m_client = from;
                m_have_client = true;
            } else if (!go2cpp::bento::UdpSocket::SamePeer(from, m_client)) {
                return;  // 只服务一个客户端，避免被第三方注入
            }
            target = m_server;
            direction = 0;  // 客户端 -> 服务端
        }

        if (m_loss_percent > 0 && static_cast<int>(m_random() % 100U) < m_loss_percent) {
            m_dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (m_reorder_per_million == 0) {
            ForwardTo(target, data, bytes);
            return;
        }
        // 乱序注入：同一个方向只保留一个「扣住槽」。
        // - 槽空：按概率扣住当前包，等下一个包来交换顺序；
        // - 槽非空：先发当前包、再发被扣住的包，完成一次相邻交换。
        if (m_hold_valid[direction]) {
            ForwardTo(target, data, bytes);
            const DelayedPacket& held = m_hold[direction];
            ForwardTo(held.destination, held.data.data(), held.data.size());
            m_hold_valid[direction] = false;
            m_reorder_swaps.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const bool hold = (m_reorder_random() % 1000000U) < m_reorder_per_million;
        if (!hold) {
            ForwardTo(target, data, bytes);
            return;
        }
        m_hold[direction].destination = target;
        m_hold[direction].data.assign(data, data + bytes);
        m_hold_since_ms[direction] = go2cpp::bento::NowMs();
        m_hold_valid[direction] = true;
    }

    /// 被扣住的包不能无限等待：超时后直接补发（流尾的最后一个包）。
    void FlushExpiredHolds(std::uint64_t now) {
        for (int direction = 0; direction < 2; ++direction) {
            if (!m_hold_valid[direction]) {
                continue;
            }
            if (now < m_hold_since_ms[direction] ||
                now - m_hold_since_ms[direction] < kHoldFlushMs) {
                continue;
            }
            const DelayedPacket& held = m_hold[direction];
            ForwardTo(held.destination, held.data.data(), held.data.size());
            m_hold_valid[direction] = false;
        }
    }

    /// 立即转发或按 delay_ms 入延迟队列；发送失败计入 dropped。
    void ForwardTo(const sockaddr_in& target, const std::uint8_t* data, std::size_t bytes) {
        if (m_delay_ms <= 0) {
            if (m_socket.SendTo(target, data, bytes)) {
                m_forwarded.fetch_add(1, std::memory_order_relaxed);
            } else {
                m_dropped.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }
        if (m_delayed.size() >= kMaxDelayedPackets) {
            m_dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        DelayedPacket packet;
        packet.destination = target;
        packet.data.assign(data, data + bytes);
        m_delayed.emplace(go2cpp::bento::NowMs() + static_cast<std::uint64_t>(m_delay_ms),
                          std::move(packet));
    }

    go2cpp::bento::UdpSocket m_socket;
    sockaddr_in m_server{};
    sockaddr_in m_client{};
    bool m_have_client = false;
    int m_loss_percent = 0;
    int m_delay_ms = 0;
    std::mt19937 m_random;
    std::uint32_t m_reorder_per_million = 0;
    std::mt19937 m_reorder_random;
    DelayedPacket m_hold[2];
    bool m_hold_valid[2] = {false, false};
    std::uint64_t m_hold_since_ms[2] = {0, 0};
    std::vector<std::uint8_t> m_buffer;
    std::multimap<std::uint64_t, DelayedPacket> m_delayed;
    std::atomic<bool> m_stop{false};
    std::atomic<std::uint64_t> m_forwarded{0};
    std::atomic<std::uint64_t> m_dropped{0};
    std::atomic<std::uint64_t> m_reorder_swaps{0};
    std::thread m_thread;
};

}  // namespace bento_test
