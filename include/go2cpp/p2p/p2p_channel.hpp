#pragma once

/**
 * @file p2p_channel.hpp
 * @brief P2P 通信层：ICE 候选收集 + UDP 打洞 + 中继降级 + 数据面。
 * @details 这是本模块对外的唯一入口。典型用法：
 *
 *          ```cpp
 *          P2PConfig config;
 *          config.stun_servers = {*Endpoint::Parse("stun.example.com:3478")};
 *          config.turn_server = *Endpoint::Parse("turn.example.com:3478");
 *          config.signaling = my_im_signaling;   // 与对端交换候选的实现
 *          P2PChannel channel(config);
 *
 *          const auto local = channel.GatherCandidates();
 *          // （signaling 已配置时，Connect 会自动交换候选；否则手动 AddRemoteCandidate）
 *          if (channel.Connect(std::chrono::seconds(5))) {
 *              channel.Send("hello", 5);
 *              char buffer[1200];
 *              const std::size_t n = channel.Recv(buffer, sizeof(buffer), 1s);
 *          }
 *          ```
 *
 *          **连接流程**（`Connect`）：
 *          1. 若配置了 `signaling` 且没有手动添加远端候选，双方发送/接收候选串；
 *          2. 候选按优先级排序（host > srflx > relay），对所有 host/srflx 候选对
 *             并行发送 STUN Binding 检查（每 `check_interval` 一轮）；
 *          3. 收到对端的 Binding Request 或匹配事务 ID 的 Success Response
 *             即判定该候选对连通，锁定 peer 地址；
 *          4. 直连阶段耗尽时间后，若配置了 TURN 且双方都有 relay 候选，
 *             通过中继重新做一次 Binding 检查；成功则 `IsRelayed() == true`；
 *          5. 全部失败返回 false，`LastError()` 给出原因。
 *
 *          **数据面**：每个数据报带 12 字节帧头（magic/version/type/length/seq）。
 *          接收时识别并回应 keepalive，跳过控制帧；STUN 检查包也会被就地处理。
 *          单包上限 `kP2PMaxPayload`（1200 字节，避免 IP 分片）；更大的消息
 *          需要上层自行分片（例如复用 Bento 的可靠层）。
 *
 *          **连接迁移（热切换）**：连接建立后所有「本地候选 × 远端候选」被注册成
 *          候选对（`IcePairController`）；`Recv()` 会周期性向它们发 STUN
 *          检查刷新 `writable`/`receiving`，当当前选定对超过
 *          `ice_switchover.no_receive_timeout` 没有收到任何包时，切到优先级
 *          最高的可写对——**只换 `peer` 地址，不改状态、不重建传输、
 *          `SessionId()` 不变**。默认不回切（避免抖动），可通过
 *          `ice_switchover.allow_switch_back` 打开。完整契约见
 *          `docs/modules/ice-switchover.md`。
 *
 *          **ICE 角色与提名（RFC 8445）**：连通性检查请求携带 PRIORITY 与
 *          ICE-CONTROLLING/ICE-CONTROLLED（8 字节 tie-breaker）。收到同角色
 *          的检查请求时按 §7.3.1.1 裁决：tie-breaker 小者切换角色，冲突方向
 *          对端回 487 (Role Conflict)，不回 Success；受控方收到 USE-CANDIDATE
 *          后把该候选对标为 nominated。角色与 tie-breaker 见
 *          `P2PConfig::ice_role` / `P2PConfig::tie_breaker`，实际生效值可从
 *          `ice_role()` / `tie_breaker()` 读取。
 *
 *          **中继续租**：处于 `kRelayed` 时，`Recv()` 所在线程按服务端返回的
 *          allocation lifetime 的 1/3 周期性调用 `RelayClient::Refresh()`
 *          （lifetime 未知时用 20s 保守值）。不续租的话，服务端
 *          `ExpireAllocations()` 到期后会直接关掉 allocation：`Send()` 仍然
 *          「成功」返回、`Recv()` 永远等不到数据——上层看到的是一次没有任何
 *          错误码的静默断流。续租发起/失败次数见
 *          `P2PStats::relay_refresh_sent` / `relay_refresh_failed`；失败同时
 *          写入 `LastError()`。
 *
 *          **弱网**：没有重传/拥塞控制/FEC，只提供 keepalive（保活 NAT 映射 +
 *          RTT 测量）、序列号缺口统计与对端静默超时。可靠传输应由上层负责。
 *
 * @author go2cpp contributors
 * @date 2026-10-31
 * @copyright MIT License
 */

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "go2cpp/p2p/candidate.hpp"
#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/ice_pair.hpp"
#include "go2cpp/p2p/signaling.hpp"
#include "go2cpp/p2p/transport.hpp"

namespace go2cpp::p2p {

/// 单个 P2P 数据报的最大业务载荷（避免 1500 MTU 下的 IP 分片）。
inline constexpr std::size_t kP2PMaxPayload = 1200;

/// 连接状态。
enum class P2PState : std::uint8_t {
    kIdle = 0,       ///< 尚未收集候选。
    kGathering = 1,  ///< 正在收集候选（同步调用期间）。
    kConnecting = 2, ///< 正在打洞/检查连通性。
    kConnected = 3,  ///< 直连成功。
    kRelayed = 4,    ///< 通过中继连接。
    kFailed = 5,     ///< 连接失败。
    kClosed = 6,     ///< 已关闭。
};

/// 状态名（日志/测试用）。
const char* P2PStateName(P2PState state) noexcept;

/// 累计统计（线程安全快照）。
struct P2PStats {
    std::uint64_t packets_sent = 0;
    std::uint64_t packets_received = 0;
    std::uint64_t bytes_sent = 0;
    std::uint64_t bytes_received = 0;
    std::uint64_t keepalives_sent = 0;
    std::uint64_t keepalives_received = 0;
    std::uint64_t connectivity_checks_sent = 0;
    std::uint64_t connectivity_checks_received = 0;
    std::uint64_t dropped_packets = 0;
    std::uint64_t relayed_packets_sent = 0;
    std::uint64_t relayed_packets_received = 0;
    /// 中继续租（Refresh）请求发起次数；只在 `kRelayed` 期间周期性增长。
    std::uint64_t relay_refresh_sent = 0;
    /// 中继续租失败次数（超时/被拒/分配已失效）；失败同时写入 `LastError()`。
    std::uint64_t relay_refresh_failed = 0;
    std::uint32_t sequence_gaps = 0;  ///< 数据序列号缺口累计（近似丢包）。
    double rtt_ms = 0.0;              ///< 最近一次 keepalive 往返。
    double rtt_avg_ms = 0.0;          ///< keepalive RTT 滑动平均。
    /// 候选对主动探测（STUN 检查）发送数；单对连接恒为 0。
    std::uint64_t ice_probes_sent = 0;
    /// 候选对热切换次数（含回切）；每次真正更换选定对 +1。
    std::uint64_t ice_pair_switches = 0;
    /// 角色冲突次数（收到同角色检查请求并回 487，RFC 8445 §7.3.1.1）。
    std::uint64_t role_conflicts = 0;
    /// 候选对注册被拒次数（重复/超过 `max_pairs` 上限）：这些路径不参与选路。
    std::uint64_t pairs_dropped = 0;
    /// 当前保留的已退役传输数（热切换代数回收）；上界固定为 2，不随切换次数增长。
    std::uint64_t retired_transports = 0;
};

struct P2PConfig {
    /// 本地绑定端点；端口 0 由内核分配。绑定具体 IP 时只收集该地址的 host 候选。
    Endpoint bind_endpoint = Endpoint::Wildcard(0);
    /// STUN 服务器列表；为空时只收集 host 候选（局域网直连场景）。
    std::vector<Endpoint> stun_servers;
    /// 简化 TURN 服务器；无效表示不启用中继降级。
    Endpoint turn_server;
    /// 信令通道（非拥有）；为空时必须在调用 `Connect()` 前手动 `AddRemoteCandidate()`。
    Signaling* signaling = nullptr;
    /**
     * @brief 外部注入的数据报传输（测试/模拟 NAT 用）。
     * @details 为空时内部创建 `UdpTransport` 并绑定 `bind_endpoint`。
     *          注入时 `bind_endpoint` 被忽略，本地端点是 `transport->LocalEndpoint()`。
     */
    std::shared_ptr<DatagramTransport> transport;
    /// 单个 STUN 请求的超时（收集候选阶段）。
    std::chrono::milliseconds gather_timeout{800};
    /// Connect 的默认总超时（`Connect(0ms)` 时使用）。
    std::chrono::milliseconds connect_timeout{5000};
    /// 连通性检查的重发间隔。
    std::chrono::milliseconds check_interval{100};
    /// keepalive 间隔；0 表示关闭。
    std::chrono::milliseconds keepalive_interval{15000};
    /// 连接后多久收不到任何有效帧判定对端失联。
    std::chrono::milliseconds peer_timeout{30000};
    /// 是否收集 host 候选。
    bool gather_host_candidates = true;
    /// 是否把回环地址也算作 host 候选（本机测试/同机多进程需要）。
    bool gather_loopback_candidates = true;
    /// 是否启用 TURN 中继降级。
    bool enable_relay = true;
    /// 是否在 `Connect()` 里自动通过 signaling 交换候选。
    bool auto_exchange_candidates = true;
    /// 收发缓冲区大小（内部 UdpTransport 使用）。
    std::size_t receive_buffer_bytes = 4U << 20U;
    /// 最多保留的本地候选数。
    std::size_t max_local_candidates = 16;
    /// 本端 ICE 角色（RFC 8445 §6.1.1）。默认 controlling 与旧行为一致；
    /// 构造 `P2PChannel` 时以本字段为准（会覆盖 `ice_switchover.role`）。
    /// 同一次连接的两端应配置互补角色，否则由首轮检查里的 tie-breaker 裁决。
    IceRole ice_role = IceRole::kControlling;
    /**
     * @brief 角色冲突用的 64 位 tie-breaker（RFC 8445 §7.3.1.1）。
     * @details 0 表示「构造 `P2PChannel` 时用安全随机数生成」；非 0 时原样使用。
     *          随机值在通道生命周期内保持稳定（冲突裁决要求稳定），实际生效值
     *          可用 `tie_breaker()` 读取。
     */
    std::uint64_t tie_breaker = 0;
    /**
     * @brief 候选对热切换（连接迁移）配置。
     * @details 关闭时不会发周期探测包，`Recv()` 里也不走「备用对是否可写」
     *          的判定，行为与未引入该功能的版本一致；但角色冲突与
     *          USE-CANDIDATE 处理仍按 RFC 8445 在检查请求上执行。
     */
    IceSwitchoverConfig ice_switchover;
};

/**
 * @brief P2P 通信通道。
 *
 * @details 线程模型：
 *          - `GatherCandidates()`、`Connect()`、`Send()`、`Recv()` 不应在
 *            多个线程同时调用（内部共享同一个 socket/候选状态）；
 *          - `Send()` 与 `Recv()` 可以在不同线程并发（一个发、一个收），
 *            统计与状态由互斥量保护；
 *          - `Stats()`、`IsRelayed()`、`LastError()` 可从任意线程调用。
 */
class P2PChannel {
public:
    explicit P2PChannel(P2PConfig config);
    ~P2PChannel();

    P2PChannel(const P2PChannel&) = delete;
    P2PChannel& operator=(const P2PChannel&) = delete;

    /**
     * @brief 收集本地候选（host + srflx + relay）。
     * @details 会阻塞在 STUN 请求与 TURN Allocate 上，最坏约
     *          `stun_servers.size() × gather_timeout + 中继超时`。
     *          重复调用会重新收集并清空已有候选。
     */
    std::vector<Candidate> GatherCandidates();

    /// 添加一个远端候选；重复添加同一地址会被忽略。
    void AddRemoteCandidate(const Candidate& candidate);

    /**
     * @brief 建立 P2P 连接。
     * @param timeout 总超时；0 表示使用 `P2PConfig::connect_timeout`。
     * @return 是否连接成功（直连或中继）。
     */
    bool Connect(std::chrono::milliseconds timeout);

    /**
     * @brief 本地网络变化后重建本地 socket（WiFi→4G / 换网卡 / NAT 映射过期），会话保持。
     *
     * @param bind_endpoint [in] 新的本地绑定地址。`port() == 0` 时**自动沿用旧端口**：
     *        换 IP 必须带旧端口——UDP 没有「换端口」的信令，对端的候选对里只会有旧端口，
     *        换端口等于对端的包全部打到黑洞，双向可达性直接丢失。
     *
     * @return
     * - true：新 socket 已接管、本地候选已重采集、候选对已按新本地地址重注册；
     *   `SessionId()` / 发送序列号 / `state()` 全部不变——调用方**不要**重建上层流
     *   （mux / WebSocket / RPC 会话），只需继续 Send/Recv；
     * - false：**没有发生切换**（旧 socket 保持原状，或绑定失败后已回滚），
     *   调用方**必须**读 `LastError()` 判断是「参数不对」还是「新地址不可用」，
     *   **不要**据此断定连接已断。
     *
     * ## 定位
     * 「WiFi→4G 不断线」的另一半：`EvaluateIceSwitchover()` 换「发给对端的哪个地址」，
     * 本函数换「本端从哪个地址发」。缺了它，本地地址一变化就只能重建整个
     * `P2PChannel`——上层 mux 重连、WS 重握手、RPC 流全断，用户看到的是掉线。
     *
     * ## 与热切换的分工
     * | 变化 | 谁处理 |
     * |---|---|
     * | 对端地址变（NAT 重绑定 / 多宿主） | 候选对热切换（自动） |
     * | **本端地址变（换网卡 / 换 IP）** | **本函数**（需上层检测网络变化后显式调用） |
     * | 两端都变 | 先本函数，再等对端的候选对收敛（1–2 个探测周期） |
     *
     * ## 并发/失败语义
     * - 调用约束：**不得与其他线程的 `Send`/`Recv` 并发**（内部会释放并替换 socket）。
     * - 原子性：新 socket 绑定成功后才替换指针；失败路径回滚到旧端点。
     * - 失败语义：不抛异常；失败写 `LastError()`，状态/候选/会话全部保持原样。
     * - 不变量：返回 true 后 `LocalEndpoint()` 是新地址、`SessionId()` 与
     *   `SwitchGeneration()` 不变、`state()` 仍是 `kConnected`。
     */
    bool RebindLocalSocket(const Endpoint& bind_endpoint);

    /// 发送一个数据报；未连接、长度为 0、超过 `kP2PMaxPayload`、或本次发送
    /// 时检测到对端已静默超过 `peer_timeout` 时返回 false。
    /// @note 启用 keepalive/peer_timeout 时，`Send()` 也会驱动 keepalive 发送与
    ///       对端活性检查——纯发送型应用（推流/上报）即使从不调用 `Recv()`
    ///       也能保持对端存活并发现对端静默。
    bool Send(const void* data, std::size_t length);

    /**
     * @brief 接收一个数据报。
     * @return 实际拷贝字节数；0 表示超时/未连接；大于容量时截断并返回容量。
     * @note 控制帧（keepalive/STUN）在内部处理，不会返回给调用方。
     */
    std::size_t Recv(void* buffer, std::size_t capacity, std::chrono::milliseconds timeout);

    /// 当前连接是否走中继。
    bool IsRelayed() const;

    /// 是否处于已连接/已中继状态。
    bool IsConnected() const;

    /// 当前状态。
    P2PState state() const;

    /// 本地传输端点。
    Endpoint LocalEndpoint() const;

    /// 对端地址（直连为对端候选，中继为对端 relay 地址）。
    Endpoint PeerEndpoint() const;

    /// 本地候选快照。
    std::vector<Candidate> LocalCandidates() const;

    /// 远端候选快照。
    std::vector<Candidate> RemoteCandidates() const;

    /// 统计快照。
    P2PStats Stats() const;

    /// 最近一次失败原因。
    std::string LastError() const;

    /**
     * @brief 连接会话 ID。
     * @details **热切换不改变它**，只有重建 `P2PChannel` 才会变。上层（mux/
     *          WebSocket/RPC 流）用它确认「还是同一条连接」：候选对切换只换
     *          底层传输，会话 ID 必须保持。未连接时返回 0。
     */
    std::uint64_t SessionId() const;

    /// 当前选定候选对的远端端点；未连接或走中继时返回无效端点。
    Endpoint SelectedPairRemote() const;

    /// 候选对快照（含 `writable`/`receiving` 的当前判定），按优先级降序。
    std::vector<IcePairSnapshot> CandidatePairs() const;

    /**
     * @brief 手动驱动一次热切换评估。
     * @return 本次是否真的换了选定对（切换或回切）。
     * @note 正常情况下由 `Recv()` 内部驱动；导出它是给「长时间无收发但仍需
     *       及时迁移」的事件循环，以及单元测试使用。
     */
    bool EvaluateIceSwitchover();

    /// 热切换代数（每次真正切换 +1；未启用或未连接恒为 0）。
    std::uint64_t SwitchGeneration() const;

    /**
     * @brief 当前 ICE 角色。
     * @return `kControlling` / `kControlled`；角色冲突修复后可能与本端配置不同，
     *         调用方**必须**以返回值为准，不要缓存构造配置。
     */
    IceRole ice_role() const;

    /// 当前生效的 64 位 tie-breaker（配置为 0 时是构造期随机值）。
    std::uint64_t tie_breaker() const;

    /**
     * @brief 关闭通道：释放中继 allocation，并关闭底层 UDP socket（归还 fd
     *        与本地端口）。
     * @details 可重复调用。关闭后 `LocalEndpoint()` 返回无效端点、`Send()`
     *          一律失败。为防并发 UAF，transport 对象保留在内部退役容器
     *          （最多 2 代），但 fd 在 `Close()` 返回前已关闭。
     */
    void Close();

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace go2cpp::p2p
