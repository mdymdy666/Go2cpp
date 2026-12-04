#pragma once

/**
 * @file nat_sim.hpp
 * @brief 用户态 NAT 模拟器：四类映射/过滤行为 + 真实 UDP 转发。
 *
 * @details 为什么需要「真 socket」的 NAT 模拟，而不是只算概率：
 *
 *          - NAT 穿透的成败由**映射行为**（同一目标是否复用外部端口）与
 *            **过滤行为**（允许哪些来源回包）共同决定；
 *          - 只写一个公式表，无法证明 `NatTypeDetector` 与打洞代码在真实
 *            socket 时序下也成立；
 *          - 本模拟器把「客户端 → NAT 内部入口（封装目标）→ NAT 外部 socket
 *            → 目标」和反向路径都跑在真实 loopback UDP 上，因此
 *            `StunClient` / `StunServer` / `NatTypeDetector` 完全不知道
 *            NAT 的存在，却会看到与真实 NAT 后一致的外部地址。
 *
 *          行为矩阵（与 RFC 4787 的经典四类一致）：
 *
 *          | 行为 | 映射 | 过滤 |
 *          |------|------|------|
 *          | FullCone | 所有目标共用一个外部端口 | 不限制来源 |
 *          | Restricted | 所有目标共用一个外部端口 | 只允许曾发过包的 IP |
 *          | PortRestricted | 所有目标共用一个外部端口 | 只允许曾发过包的 IP:port |
 *          | Symmetric | 每个目标一个外部端口 | 只允许曾发过包的 IP:port |
 *
 *          实现约束：
 *          - 只模拟 IPv4/IPv6 单播，不做端口预测、不做 ICMP、不做过期回收；
 *          - 每个 NAT 一个后台线程，客户端 transport 与 NAT 之间用封装报文
 *            （family + port + address + payload）传递目标地址；
 *          - 外部 socket 绑定 `127.0.0.1:0`，因此映射地址是 loopback 上的
 *            真实端口；这正是「单机可复现」的关键。
 *
 * @author go2cpp demo suite
 * @date 2026-12-04
 * @copyright MIT License
 */

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/stun_client.hpp"
#include "go2cpp/p2p/stun_server.hpp"
#include "go2cpp/p2p/transport.hpp"

namespace demo04 {

using go2cpp::p2p::Endpoint;
using go2cpp::p2p::StunServer;
using go2cpp::p2p::DatagramTransport;

/// 四种经典 NAT 行为。
enum class NatBehavior : std::uint8_t {
    kFullCone = 0,
    kRestricted = 1,
    kPortRestricted = 2,
    kSymmetric = 3,
};

/// ASCII 名称（API / 表格列）。
const char* NatBehaviorName(NatBehavior behavior) noexcept;
/// 中文名称（UI 展示）。
const char* NatBehaviorLabel(NatBehavior behavior) noexcept;
/// 过滤行为的一句话说明。
const char* NatBehaviorFilter(NatBehavior behavior) noexcept;
/// 该行为经 NatTypeDetector 应得到的类型（用于自检）。
go2cpp::p2p::NatType ExpectedNatType(NatBehavior behavior) noexcept;

/**
 * @brief NAT 后面的客户端 transport。
 *
 * @details `SendTo(dst, payload)` 实际发给 NAT 内部入口，报文格式为
 *          `family(1) + port(2, BE) + address(4/16) + payload`；NAT 模拟器
 *          改写源地址后转发。`RecvFrom` 反向拆包，把「外部观察到的源地址」
 *          交给上层——与真实 NAT 后的视角完全一致。
 */
class NattedTransport final : public DatagramTransport {
public:
    explicit NattedTransport(Endpoint nat_internal_endpoint);
    ~NattedTransport() override;

    NattedTransport(const NattedTransport&) = delete;
    NattedTransport& operator=(const NattedTransport&) = delete;

    /// 绑定一个 loopback UDP socket 并连接到 NAT 内部入口。
    bool Start(std::string* error = nullptr);

    bool SendTo(const Endpoint& destination, const void* data, std::size_t length) override;
    int RecvFrom(Endpoint* source, void* buffer, std::size_t capacity,
                 std::chrono::milliseconds timeout) override;
    Endpoint LocalEndpoint() const override;
    bool SetReceiveBufferSize(std::size_t bytes) override;

private:
    friend class NatSimulator;

    static void AppendEndpoint(std::vector<std::uint8_t>* out, const Endpoint& endpoint);
    static bool ReadEndpoint(const std::uint8_t* data, std::size_t length, std::size_t* offset,
                             Endpoint* endpoint);

    Endpoint m_nat_endpoint;
    std::unique_ptr<go2cpp::p2p::UdpTransport> m_socket;
    std::vector<std::uint8_t> m_receive_buffer;
};

/**
 * @brief 单实例 NAT 模拟器（含后台转发线程）。
 *
 * @details 生命周期：`Start()` 后调用 `CreateClientTransport()`；`Stop()`
 *          join 线程并关闭所有映射 socket。析构会自动 Stop。
 */
class NatSimulator final {
public:
    explicit NatSimulator(NatBehavior behavior);
    ~NatSimulator();

    NatSimulator(const NatSimulator&) = delete;
    NatSimulator& operator=(const NatSimulator&) = delete;

    bool Start(std::string* error = nullptr);
    void Stop();

    /// 创建一个位于 NAT 后面的客户端 transport。
    std::shared_ptr<NattedTransport> CreateClientTransport(std::string* error = nullptr);

    NatBehavior behavior() const noexcept { return m_behavior; }
    Endpoint internal_endpoint() const { return m_internal_endpoint; }
    std::uint64_t forwarded_packets() const noexcept { return m_forwarded.load(); }
    std::uint64_t dropped_packets() const noexcept { return m_dropped.load(); }

private:
    struct Mapping {
        Endpoint client;
        std::unique_ptr<go2cpp::p2p::UdpTransport> default_external;
        std::map<std::string, std::unique_ptr<go2cpp::p2p::UdpTransport>> per_target;
        std::set<std::string> allowed_ips;
        std::set<Endpoint> allowed_peers;
    };

    void Run();
    void HandleFromClient();
    void HandleFromPeer(go2cpp::p2p::UdpTransport* external);
    Mapping* GetOrCreateMapping(const Endpoint& client, std::string* error);
    go2cpp::p2p::UdpTransport* ExternalFor(Mapping* mapping, const Endpoint& target);
    bool SourceAllowed(const Mapping& mapping, const Endpoint& source) const;
    std::unique_ptr<go2cpp::p2p::UdpTransport> CreateExternal(std::string* error);
    static void AppendEndpoint(std::vector<std::uint8_t>* out, const Endpoint& endpoint);
    static bool ReadEndpoint(const std::uint8_t* data, std::size_t length, std::size_t* offset,
                             Endpoint* endpoint);

    NatBehavior m_behavior;
    std::unique_ptr<go2cpp::p2p::UdpTransport> m_internal;
    Endpoint m_internal_endpoint;
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
    std::unordered_map<Endpoint, std::unique_ptr<Mapping>, go2cpp::p2p::EndpointHash> m_mappings;
    std::unordered_map<int, Endpoint> m_fd_client;
    std::atomic<std::uint64_t> m_forwarded{0};
    std::atomic<std::uint64_t> m_dropped{0};
};

/// 一次 NAT 分类的结果。
struct NatProbeOutcome {
    NatBehavior behavior = NatBehavior::kFullCone;
    go2cpp::p2p::NatType detected = go2cpp::p2p::NatType::kUnknown;
    go2cpp::p2p::NatType expected = go2cpp::p2p::NatType::kUnknown;
    Endpoint mapped;
    Endpoint alternate_mapped;
    bool change_ip_ok = false;
    bool change_port_ok = false;
    bool mapping_changed = false;
    bool matches = false;
    bool ok = false;
    std::string detail;
    std::string error;
    std::int64_t elapsed_ms = 0;
};

/// 用真实 StunServer + NatSimulator 跑一次 NAT 分类。
NatProbeOutcome ProbeNatBehavior(NatBehavior behavior, const StunServer& server,
                                 std::chrono::milliseconds timeout);

/// 一组打洞尝试的统计。
struct NatPunchOutcome {
    NatBehavior behavior = NatBehavior::kFullCone;
    int attempts = 0;
    int succeeded = 0;
    double success_rate = 0.0;
    std::vector<std::string> per_attempt;
    std::string detail;
};

/**
 * @brief 在指定 NAT 行为下真实尝试 UDP 打洞。
 *
 * @details 每次尝试新建一对 NAT 与客户端；双方先向同一个 STUN 服务器做
 *          Binding 学到自己的映射地址，再同时向对方映射地址发 UDP 探测。
 *          双方都至少收到一个探测包才算成功。Symmetric 因为「每个目标
 *          不同映射」，拿到的对端地址是 STUN 方向的旧映射，必然打不通——
 *          这就是需要 TURN 兜底的直接证据。
 */
NatPunchOutcome MeasureNatPunch(NatBehavior behavior, const Endpoint& stun_server, int attempts,
                                int rounds, std::chrono::milliseconds per_round);

}  // namespace demo04
