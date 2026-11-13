#pragma once

/**
 * @file link.hpp
 * @brief Bento 的 UDP 链路层：socket、HELLO 握手、心跳、超时与事件循环。
 * @details Link 是单线程接收 + 多线程发送的混合模型：
 *
 *          - **接收**：RunOnce/RunFor 由使用方在单一接收线程驱动，采用
 *            「poll + 每次 tick 检查定时器」的阻塞模型，不额外起线程。
 *            **poll 期间不持状态锁**：`m_mutex` 只覆盖单帧处理/Tick 的短临界区，
 *            接收空闲时发送线程完全不受影响。
 *          - **发送**：SendStream/SendDatagram/SendVideoFrame/SendBarrier/
 *            ConcurrentSend 可以在任意线程并发调用。发送路径先把帧投递到
 *            `m_tx_queue`（`m_tx_mutex` + `m_tx_cv`），再由任一线程（通常是
 *            调用者本身，接收线程负责兜底）`DrainTx()` 批量出队；seal/sendto
 *            只在 `m_mutex` 内占据「一帧」的临界区，不再跨 poll/整批接收。
 *            多线程同时发送时只有一个线程成为 drainer，避免 N 个线程各自
 *            抢锁做 seal+sendto。
 *          - **回调**：on_connected/on_disconnected/on_stream/on_datagram/
 *            on_video/on_bandwidth 都在 RunOnce 的接收线程内派发，但**已移出
 *            锁外**：锁内只入队事件，派发在 `DispatchEvents()` 中执行。因此
 *            回调里可以安全地再次调用 Send 系列 / Close（不再依赖递归锁），
 *            也不会把用户回调的耗时算进临界区拖慢发送线程。
 *
 *          设备地址支持 IPv4、IPv6 与主机名（getaddrinfo AF_UNSPEC）。
 *
 *          状态机：
 *          Idle --Connect()--> Connecting --HELLO_ACK--> Connected
 *          Idle --收到 HELLO（监听方）--> Connected
 *          Connecting --超过 handshake_timeout_ms / 重试上限--> TimedOut
 *          Connected --超过 peer_timeout_ms 无任何有效帧--> TimedOut
 *          任意状态 --Close()--> Closed
 *
 *          HELLO 重传使用 200ms 起步、×2 退避、2s 上限（与可靠层 PTO 同构）。
 *          心跳是纯 ACK 帧：每 heartbeat_interval_ms 至少发一帧，既刷新
 *          对端活跃时间，也顺带补发尚未送达的 ACK。
 *
 * @author go2cpp contributors
 * @date 2026-10-26
 * @copyright MIT License
 */

#include "go2cpp/platform/net_types.hpp"
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

#include "go2cpp/bento/net/channel.hpp"
#include "go2cpp/bento/net/crypto.hpp"
#include "go2cpp/bento/net/protocol.hpp"
#include "go2cpp/bento/net/relation.hpp"
#include "go2cpp/bento/net/x25519.hpp"

namespace go2cpp::bento {

/// @brief Link 配置。remote 为空表示监听方（被动等 HELLO）。
struct LinkConfig {
    /// 绑定地址：IPv4/IPv6 字面量或主机名；"0.0.0.0"/"::" 表示通配。
    std::string bind_address = "127.0.0.1";
    std::uint16_t bind_port = 0;  ///< 0 = 由内核分配。
    /// 接收队列数（1..16）。>1 时在同一个端口上再开 N-1 个 SO_REUSEPORT
    /// socket，由内核按四元组哈希分发。**单 peer 链路的四元组固定，只会
    /// 命中一个队列**（多队列对单 peer 不损也不增）；收益在多 peer/多客户端：
    /// 不同来源端口的流量落到不同队列，配合 `rx_threads` 并行收包。
    /// 内核不支持 SO_REUSEPORT 时自动回退为 1 个队列（不报错）。
    std::uint32_t rx_queues = 1;
    /// 内部收包线程数（0 = 由 RunOnce 调用线程轮询所有队列）。
    /// >0 时收包线程只做 poll+recvmmsg 并把数据报放进每队列的无锁环，
    /// 协议处理与回调仍在 RunOnce 调用线程 —— 回调线程语义不变，但收包
    /// 系统调用被摊到多核。`rx_queues` 个队列按 round-robin 分给线程。
    std::uint32_t rx_threads = 0;
    /// 对端地址（IPv4/IPv6/主机名）。为空 = 监听方。
    /// 保留旧字段名以兼容既有代码；新代码建议用 remote。
    std::string peer_address;
    /// 对端地址（P1）：非空时优先于 peer_address，支持 IPv6/域名。
    std::string remote;
    std::uint16_t peer_port = 0;
    std::uint32_t handshake_timeout_ms = 5000;
    std::uint32_t peer_timeout_ms = 3000;  ///< 连接后多久收不到有效帧判定断链。
    std::uint32_t heartbeat_interval_ms = 500;
    std::uint32_t ack_interval_ms = 20;  ///< 独立 ACK 的最小发送间隔。
    std::uint32_t hello_initial_pto_ms = 200;
    std::uint32_t hello_max_pto_ms = 2000;
    /// 重试上限。10 轮在 40% 丢包下不够稳（3 轮对照实测出现 1 次 15s 超时）；
    /// 配合 handshake_copies 的冗余后 16 轮把失败概率压到可忽略。
    std::uint32_t hello_max_attempts = 16;
    /// 每轮 HELLO / HELLO_ACK 的冗余份数（1 = 关闭冗余）。
    /// 40% 丢包下单包到达率 60%，2 份把单轮成功率从 0.6 提到 0.84，
    /// 代价只是一条 28B 的控制帧；不影响已完成会话的数据面。
    std::uint32_t handshake_copies = 2;
    std::uint32_t random_seed = 0;  ///< 0 = 时钟+pid；测试可固定。
    /// SACK 多块扩展（纯 ACK 帧可选尾部）。默认开启：HELLO/HELLO_ACK 尾部
    /// 携带 caps 位，双方都置位才使用扩展；对端是旧端（12B 载荷、无 caps）
    /// 时自动降级为 32 位位图。加密握手（PSK）的 HELLO body 长度固定，
    /// 不携带该 caps，因此在加密会话里保持降级——这是已知限制，见
    /// docs/audit/audit-sack.md。
    bool enable_sack_ext = true;
    /// ABR 回调最小间隔（毫秒）。带宽变化超过 10% 时才回调。
    std::uint32_t abr_interval_ms = 200;
    /// ---- 默认安全策略（准 P0） ----
    /// 是否强制加密（**默认 true**）。true 时：
    ///  - `Open`/`Connect` 在没有 32B PSK 时失败，返回
    ///    `SecurityError::kEncryptionRequired`；
    ///  - 监听方丢弃明文 HELLO 且不回 ACK（拒绝降级尝试）；
    ///  - 对端没有 X25519 公钥时拒绝握手，除非 `allow_legacy_peer=true`。
    /// false = 显式允许明文：保留旧行为（帧头无 MAC、载荷明文），
    /// **不安全**，仅限本机调试/迁移期使用；生产环境不要关闭。
    bool require_encryption = true;
    /// 显式降级开关（**默认 false**）。require_encryption=true 时，允许
    /// 没有 X25519 公钥的旧对端回退纯 PSK：链路仍是加密的（机密性/完整性
    /// 保留），但失去前向保密。纯 PSK 自配置（`enable_x25519=false`）也
    /// 必须同时置 true，否则 `Open` 会以 kLegacyPeerRejected 拒绝这对
    /// 自相矛盾的配置（本端不提供公钥、却要求对端必须提供）。
    bool allow_legacy_peer = false;
    /// PSK 认证加密：非空时启用（长度必须 32B）。
    /// require_encryption=true（默认）时该字段必填；false 时可为空（明文）。
    /// 双方必须配置相同 PSK；监听方未配置 PSK 时无法解密加密 HELLO。
    std::vector<std::uint8_t> pre_shared_key;
    /// 是否在加密握手中附加临时 X25519 公钥（前向保密，默认开启）。
    /// false = 纯 PSK 模式：HELLO/ACK 退回旧线格式。0-RTT 会话票据按
    /// 静态 PSK 重派生密钥，因此只有纯 PSK 会话允许导出/缓存票据；
    /// X25519 会话（或对端无公钥而回退的会话）不提供 0-RTT 恢复。
    bool enable_x25519 = true;
    /// 握手时间戳容忍窗口（毫秒）；0 = 不校验。依赖双方时钟大致同步。
    std::uint32_t handshake_replay_window_ms = 30000;
    /// STREAM 通道默认配置：动态 PTO（RFC 9002）、快速重传、分片重组、
    /// 拥塞控制、pacing、流控（MAX_DATA）与带宽估算。
    ReliableChannel::Config reliable;

    // ---- P2 ----
    /// VIDEO XOR FEC 分组大小：0=关闭（默认，保持既有线格式/测试），
    /// 2..8 启用（推荐 4 或 8）。仅影响 kChannelVideo 的发送端。
    std::uint16_t video_fec_group_size = 0;
    /// 是否启用路径 MTU 探测（DF + 1200→1500 递增探针）。
    /// 默认关闭以保持既有测试的时序/帧计数；生产建议开启。
    bool enable_pmtud = false;
    /// 探测上限（UDP 载荷字节，含加密封装开销）。
    std::uint32_t pmtud_max_mtu = 1500;
    /// 相邻两档探针的最小间隔（毫秒）。
    std::uint32_t pmtud_probe_interval_ms = 30;
    /// 单档探针等待 ACK 的超时（毫秒）。
    std::uint32_t pmtud_probe_timeout_ms = 300;
    /// 单档探针重试次数；全部失败视为黑洞，保持当前 MTU。
    std::uint32_t pmtud_probe_attempts = 3;
    /// 0-RTT 会话票据有效期（毫秒）；0 = 禁用票据导出。
    std::uint32_t session_ticket_lifetime_ms = 60000;
    /// 对端迁移地址后的旧地址静默期（毫秒）：期内旧地址的包直接丢弃。
    std::uint32_t migration_grace_ms = 3000;
};

/// @brief 链路状态。
enum class LinkState : std::uint8_t {
    kIdle = 0,        ///< 已 bind，尚未开始握手。
    kConnecting = 1,  ///< 客户端已发出 HELLO，等待 HELLO_ACK。
    kConnected = 2,   ///< 握手完成，可收发数据帧。
    kClosed = 3,      ///< 主动关闭。
    kTimedOut = 4,    ///< 握手或心跳超时。
};

/// @brief 状态名（日志/测试用）。
const char* LinkStateName(LinkState state) noexcept;

/// @brief 通用（IPv4/IPv6）UDP socket 的 RAII 封装。非阻塞。
/// @note Linux 与 Windows（Winsock）都可构造/收/发；差异：Windows 没有
///       `SO_REUSEPORT`、`recvmmsg`、`eventfd` 与 PMTUD（见各方法注释）。
class UdpSocket final {
   public:
    UdpSocket() = default;
    ~UdpSocket();

    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;
    UdpSocket(UdpSocket&& other) noexcept;
    /// @brief 赋值运算符：复制/移动内部状态。
    UdpSocket& operator=(UdpSocket&& other) noexcept;

    /// @brief 创建、绑定并设置为非阻塞。地址由 getaddrinfo(AF_UNSPEC) 解析。
    /// @param error 失败原因（可为 nullptr）。
    /// @param reuse_port 是否设置 SO_REUSEPORT（多队列绑定同一端口时必需）。
    ///        setsockopt 失败只记录在 error 里并返回 false（由调用方回退单队列）。
    bool Open(const std::string& bind_address, std::uint16_t port, std::string* error,
              bool reuse_port = false);

    /// @brief 配置 PMTUD 相关 socket 选项：DF 位（IP_MTU_DISCOVER）与
    ///        ICMP 错误队列（IP_RECVERR）。幂等。
    /// @param enable [in] 是否启用路径 MTU 发现；false 时不产生任何系统调用。
    /// @param error [out] 失败原因；可为 nullptr。Windows 且 `enable=true` 时写
    ///        `ENOTSUP: platform ability 'path_mtu_discovery' unsupported: ...`
    ///        （对应 `PlatformAbilityError` / `kPlatformUnsupported`）。
    /// @return true=已配置（或未请求 PMTUD）；false=平台没有 PMTUD 机制。
    ///         调用方**必须**在 false 时放弃该链路或显式降级到固定保守 MTU，
    ///         不要继续按「PMTUD 已启用」记账。
    /// @note Windows 没有 `IP_MTU_DISCOVER`/`IP_RECVERR`/`MSG_ERRQUEUE`：
    ///       可行替代只有 `WSAIoctl(SIO_TCP_INFO)`（仅 TCP）或固定 1200B MTU。
    /// @note 不是 noexcept：失败路径要构造错误文本（涉及分配）。
    bool ConfigurePathMtu(bool enable, std::string* error = nullptr);

    /// @brief 非阻塞读取 ICMP 错误队列中的 MTU 事件（仅 Linux）。
    /// @param reported_mtu [out] 内核报告的路径 MTU（UDP 载荷字节）；失败时不写。
    /// @return 1 读到事件、0 无事件、-1 致命错误（应停止轮询）、
    ///         -2 平台不支持（Windows；调用方应停止轮询并记录一次原因）。
    int ReceiveMtuError(std::uint32_t* reported_mtu) noexcept;

    /// @brief 关闭 fd；幂等。
    void Close() noexcept;

    /// @brief 是否已绑定（无锁读原子快照，可在发送/接收线程任意调用）。
    bool IsOpen() const noexcept {
        return IsValidSocket(m_fd_cache.load(std::memory_order_acquire));
    }
    /// @brief 当前 fd 的无锁快照（可能已是过期值，仅供诊断/系统调用快速路径）。
    SocketHandle fd() const noexcept {
        return m_fd_cache.load(std::memory_order_acquire);
    }
    /// @brief 本地端口。
    std::uint16_t local_port() const noexcept {
        return m_local_port;
    }
    /// @brief 绑定的地址族：AF_INET 或 AF_INET6。
    int family() const noexcept {
        return m_family;
    }

    /// @brief 发送一个数据报到通用地址。返回 false 表示 sendto 失败。
    /// @note 内部持 `m_lifecycle` 共享锁：与 wait/poll 并发不互斥，只与
    ///       Open/Close（独占）互斥，因此发送不会被接收线程的 poll 阻塞。
    bool SendTo(const sockaddr_storage& peer, socklen_t peer_len, const std::uint8_t* data,
                std::size_t bytes) noexcept;

    /// @brief IPv4 兼容重载。
    bool SendTo(const sockaddr_in& peer, const std::uint8_t* data, std::size_t bytes) noexcept;

    /// @brief poll 等待可读。返回 1 可读、0 超时、-1 错误。
    int WaitReadable(int timeout_ms) noexcept;

    /// @brief 非阻塞接收通用地址。返回 >0 字节数、0 表示当前无数据、-1 表示错误。
    int RecvFrom(std::uint8_t* buffer, std::size_t capacity, sockaddr_storage* from,
                 socklen_t* from_len) noexcept;

    /// @brief IPv4 兼容重载；收到非 IPv4 包返回 -1。
    int RecvFrom(std::uint8_t* buffer, std::size_t capacity, sockaddr_in* from) noexcept;

    struct Datagram {
        std::size_t bytes = 0;
        sockaddr_storage from{};
        socklen_t from_len = 0;
    };
    static constexpr int kMaxRecvBatch = 16;
    /// @brief 一次 recvmmsg 读取多个数据报（非阻塞）。
    /// @details 每包一次 recvfrom 在 1e6 pps 下 syscall 就是瓶颈；批量把
    ///          N 次系统调用压成 1 次。调用方提供连续槽位存储。
    /// @param storage 槽位区，第 i 个包放在 storage + i*slot_bytes。
    /// @param max 本次最多读取的包数（<= 16）。
    /// @return 实际读到的包数；0 = 当前无数据；-1 = 错误。
    int RecvBatch(std::uint8_t* storage, std::size_t slot_bytes, Datagram* out,
                  int max) noexcept;

    /// @brief 解析主机名/IPv4/IPv6 字面量（AF_UNSPEC，SOCK_DGRAM）。
    /// @param out_len 输出 sockaddr 实际长度。
    static bool Resolve(const std::string& address, std::uint16_t port, sockaddr_storage* out,
                        socklen_t* out_len, std::string* error);

    /// @brief 解析 IPv4 点分十进制（兼容旧接口）。
    static bool ResolveIPv4(const std::string& address, std::uint16_t port, sockaddr_in* out,
                            std::string* error);

    /// @brief 比较通用地址（family、端口、地址字节、IPv6 scope id）。
    static bool SamePeer(const sockaddr_storage& a, const sockaddr_storage& b) noexcept;

    /// @brief 比较 IPv4 地址（兼容旧接口）。
    static bool SamePeer(const sockaddr_in& a, const sockaddr_in& b) noexcept;

   private:
    SocketHandle m_fd = kInvalidSocket;
    std::uint16_t m_local_port = 0;
    int m_family = AF_UNSPEC;
    /// fd 的无锁只读快照：IsOpen()/fd() 在发送与接收线程每帧调用，不能取锁；
    /// 所有改 m_fd 的路径（Open/Close/移动赋值）都在独占锁内同步它。
    std::atomic<SocketHandle> m_fd_cache{kInvalidSocket};
    /// fd 生命周期读写锁：poll/recv/send 取共享锁，Open/Close/Migrate 取独占锁。
    /// 发送持共享锁与 poll 共存（不互斥），因此「接收线程阻塞在 poll」不再
    /// 阻塞任何发送；Close 需要等 poll 返回（与原实现等锁的语义一致）。
    mutable std::shared_mutex m_lifecycle;
};

/// @brief 链路层计数器 + 可靠通道聚合统计（P1 扩展）。
struct LinkStats {
    // ---- 链路层（原有） ----
    std::uint64_t frames_sent = 0;
    std::uint64_t frames_received = 0;
    std::uint64_t bytes_sent = 0;
    std::uint64_t bytes_received = 0;
    std::uint64_t invalid_frames = 0;       ///< 帧格式/长度非法。
    std::uint64_t unknown_peer_frames = 0;  ///< 来源不是已握手 peer，或状态不允许。
    std::uint64_t send_errors = 0;
    std::uint64_t recv_errors = 0;
    std::uint64_t poll_errors = 0;
    std::uint64_t handshakes = 0;
    std::uint64_t hello_retransmits = 0;
    std::uint64_t heartbeats_sent = 0;
    std::uint64_t acks_sent = 0;
    std::uint64_t sack_acks_sent = 0;   ///< 带 SACK 扩展尾部的纯 ACK 帧数。
    std::uint64_t sack_blocks_sent = 0; ///< 发出的 SACK 扩展块总数。
    std::uint64_t barriers_received = 0;
    std::uint64_t timeouts = 0;

    // ---- P2：连接迁移 / PMTUD ----
    std::uint64_t conn_id_mismatch_frames = 0;  ///< conn_id 不匹配而丢弃的帧。
    std::uint64_t stale_peer_frames = 0;        ///< 迁移静默期内旧地址来的帧。
    std::uint64_t peer_migrations = 0;          ///< 通过 conn_id 识别出的对端换址次数。
    std::uint64_t pmtud_probes_sent = 0;
    std::uint64_t pmtud_probes_received = 0;
    std::uint64_t pmtud_acks_received = 0;
    std::uint64_t pmtud_icmp_errors = 0;  ///< ICMP/EMSGSIZE 触发的降 MTU 次数。
    std::uint64_t pmtud_blackholes = 0;   ///< 探针超时且无 ICMP 的次数（保持保守值）。

    // ---- 可靠通道聚合（P1，Stats() 刷新） ----
    std::uint32_t rtt_ms = 0;           ///< 最近一次未重传消息的 RTT 样本。
    std::uint32_t srtt_ms = 0;          ///< 平滑 RTT。
    std::uint32_t rttvar_ms = 0;        ///< RTT 方差。
    std::uint32_t pto_ms = 0;           ///< 当前基础 PTO。
    std::uint32_t cwnd_packets = 0;     ///< 拥塞窗口（多通道求和）。
    std::uint32_t ssthresh_packets = 0; ///< 慢启动阈值（多通道求和）。
    std::uint64_t inflight = 0;         ///< 未确认消息数（多通道求和）。
    std::uint64_t loss_events = 0;      ///< 丢包降窗事件数。
    std::uint64_t retransmits = 0;      ///< 重传次数。
    std::uint64_t bandwidth_bps = 0;    ///< 交付速率估计（bit/s）。
    double loss_rate = 0.0;             ///< 丢包率（0.0..1.0）。
    std::uint64_t flow_control_blocked = 0;  ///< 流控 WouldBlock 次数。
    std::uint64_t max_data_sent = 0;         ///< 发出的 MAX_DATA 帧数。
    std::uint64_t max_data_received = 0;     ///< 收到的 MAX_DATA 帧数。
};

/// @brief PSK 认证加密的可观测计数器。
struct SecureStats {
    std::uint64_t packets_sealed = 0;      ///< 发出的加密帧数。
    std::uint64_t packets_opened = 0;      ///< 成功解密的加密帧数。
    std::uint64_t auth_failures = 0;       ///< AEAD 校验失败（篡改/错误密钥）。
    std::uint64_t replay_drops = 0;        ///< 重放窗口拒绝的包数。
    std::uint64_t malformed_frames = 0;    ///< 结构/长度非法的加密包。
    std::uint64_t plaintext_rejected = 0;  ///< 加密模式收到的明文数据帧。
    std::uint64_t handshakes = 0;          ///< 完成的加密握手数。
    std::uint64_t handshake_retries = 0;   ///< 幂等重发的握手包数。
    std::uint64_t x25519_handshakes = 0;   ///< 用 X25519 前向保密完成的握手数。
    std::uint64_t psk_fallbacks = 0;       ///< 对端无公钥、回退纯 PSK 的握手数。
    std::uint64_t encrypted_bytes_sent = 0;
    std::uint64_t encrypted_bytes_received = 0;
    /// 因 require_encryption=true 且本端无 PSK 而拒绝的明文握手数。
    std::uint64_t encryption_required_rejections = 0;
    /// 因对端缺少 X25519 公钥且 allow_legacy_peer=false 而拒绝的握手数。
    std::uint64_t legacy_peer_rejections = 0;
    std::uint64_t resumptions = 0;       ///< 成功进入 0-RTT 恢复的会话数。
    std::uint64_t zero_rtt_frames = 0;   ///< 0-RTT 恢复后首个飞行内接受的帧数。
    std::uint64_t tickets_exported = 0;  ///< 成功导出的会话票据数。
    std::uint64_t tickets_rejected = 0;  ///< Resume 拒绝的票据数（过期/篡改/PSK 不符）。
};

/// @brief 把 LinkStats 导出为单行 JSON 对象（字段名见实现）。
std::string LinkStatsToJson(const LinkStats& stats);

/// @brief 单条 UDP 链路上的 Bento 端点（客户端或监听方）。
class Link final {
   public:
    explicit Link(LinkConfig config);
    ~Link();

    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    /// @brief 创建并绑定 socket。监听方 remote/peer_address 为空。
    bool Open(std::string* error = nullptr);

    /// @brief 设置 32B PSK，启用认证加密。必须在 Open/Connect 之前调用。
    /// @return 长度不是 32B 或 key 为空返回 false（保持原模式）。
    bool SetPreSharedKey(const std::uint8_t* key, std::size_t bytes);

    /// @brief 是否配置了 PSK（加密模式）。
    bool secure() const noexcept {
        return m_secure_enabled;
    }
    /// @brief 会话密钥是否已就绪（加密握手完成）。
    bool session_established() const noexcept {
        return m_session_keys_ready;
    }
    /// @brief 返回安全统计。
    const SecureStats& secure_stats() const noexcept {
        return m_secure_stats;
    }
    /// @brief 最近一次安全策略拒绝的原因；`SecurityError::kOk` 表示没有。
    /// @details 由 Open/Connect/握手路径写入；下次 Open/Connect 开始时清零。
    SecurityError security_error() const noexcept {
        return m_security_error;
    }
    /// @brief 是否处于显式明文模式（require_encryption=false 且无 PSK）。
    /// @warning 明文模式无机密性、无完整性、无身份认证，仅用于调试/迁移。
    bool insecure_plaintext() const noexcept;

    /// @brief 客户端：发送 HELLO 进入 Connecting。监听方调用无效。
    /// @return 已进入 kConnecting 返回 true；配置/安全策略拒绝返回 false。
    /// @details require_encryption=true（默认）且没有 PSK 时返回 false，并把
    ///          `security_error()` 置为 `SecurityError::kEncryptionRequired`。
    ///          监听方、未 Open、状态非 kIdle 时同样返回 false（安全错误保持
    ///          kOk，表示不是策略问题）。旧代码忽略返回值仍然兼容。
    bool Connect();

    /// @brief 主动关闭（不触发 on_disconnected）。
    void Close();

    /// @brief 处理一轮收发与定时器。返回本轮收到的帧数。
    /// @note 只在接收线程调用。**poll 不持状态锁**：`m_mutex` 只覆盖单帧
    ///       处理与 Tick 的短临界区，因此并发 Send* 不会被接收超时阻塞。
    int RunOnce(int timeout_ms);

    /// @brief 循环运行指定时长。
    int RunFor(int duration_ms);

    /// @brief 发送可靠消息（线程安全）。未连接、窗口满或载荷超长返回 false。
    bool SendStream(std::uint8_t channel, const void* data, std::size_t bytes,
                    std::uint32_t dep_seq = 0);

    /// @brief 非阻塞可靠发送（线程安全），区分 WouldBlock 与永久错误。
    SendStatus TrySendStream(std::uint8_t channel, const void* data, std::size_t bytes,
                             std::uint32_t dep_seq = 0);

    /// @brief 多线程友好的显式发送入口；与 SendStream 等价（内部有锁）。
    /// @details 线程模型：接收由单个线程跑 RunOnce；任意线程可调用本方法
    ///          并发发送。消息的可靠有序性由通道 seq 保证，调用线程之间
    ///          的先后顺序不保证。
    bool ConcurrentSend(std::uint8_t channel, const void* data, std::size_t bytes,
                        std::uint32_t dep_seq = 0);

    /// @brief 发送不可靠消息（线程安全）。返回 true 仅表示已交给 UDP。
    bool SendDatagram(std::uint8_t channel, const void* data, std::size_t bytes,
                      std::uint32_t dep_seq = 0);

    /// @brief 发送视频帧（自动分片，固定 channel=kChannelVideo，线程安全）。
    bool SendVideoFrame(std::uint32_t frame_id, bool key, const void* data, std::size_t bytes);

    /// @brief 发送因果屏障（线程安全）。
    bool SendBarrier(std::uint32_t barrier_seq);

    /// @brief 返回当前状态。
    LinkState state() const noexcept {
        return m_state;
    }
    /// @brief 返回是否已连接。
    bool connected() const noexcept {
        return m_state == LinkState::kConnected;
    }
    /// @brief 本地端口。
    std::uint16_t local_port() const noexcept {
        return m_socket.local_port();
    }
    /// @brief 返回会话标识。
    std::uint32_t session_id() const noexcept {
        return m_session_id;
    }
    /// @brief 当前连接 id（HELLO 协商；0 表示尚未协商）。
    std::uint32_t conn_id() const;
    /// @brief 本会话是否已协商启用 SACK 多块扩展（双方 caps 均置位）。
    /// @note 握手完成前恒为 false；对端为旧端或加密握手时保持 false，
    ///       此时纯 ACK 帧只发 32 位位图（旧行为）。加锁读取，供其他线程
    ///       观测；热路径（SendAckFrame）直接读成员，避免每帧加锁。
    bool sack_ext_enabled() const;
    /// @brief 当前路径 MTU 估计（UDP 载荷字节）。无探测/无 ICMP 时保守 1200。
    std::uint32_t PathMtu() const;
    /// @brief 注入一条 ICMP“包太大/不可达”结果（平台无 IP_RECVERR 时由上层调用）。
    /// @details 只降不升；值被夹在 [576, pmtud_max_mtu]。测试也用它验证降档。
    void NotifyPathMtuError(std::uint32_t reported_mtu);
    /// @brief 本地地址迁移（NAT rebinding / 换网卡）：保留 conn_id 与会话状态，
    ///        关闭旧 socket 并在 new_address:new_port 上重建，下一包即从新地址发出。
    /// @param new_port 0 = 内核分配。
    /// @note 对端按 conn_id 识别后自动迁移；旧地址的包在 migration_grace_ms
    ///       内被丢弃。新地址族必须与对端一致（IPv4/IPv6 不混用）。
    bool Migrate(const std::string& new_address, std::uint16_t new_port = 0,
                 std::string* error = nullptr);
    /// @brief 导出 0-RTT 会话票据（仅纯 PSK 会话且密钥就绪时非空）。
    /// @details 票据由 PSK 派生 MAC，含 conn_id、双方 nonce 与两个方向的
    ///          下一个 wire seq；不包含密钥本身。使用 X25519 的会话
    ///          （公钥非零）返回空，避免把前向保密会话静默降级成 PSK。
    std::vector<std::uint8_t> ExportSessionTicket();
    /// @brief 用票据恢复会话并直接进入 Connected（0-RTT），不发送 HELLO。
    /// @details 成功后首个 Send* 即用恢复出的会话密钥加密；接收端通过
    ///          conn_id + 会话缓存接受。票据过期/篡改/PSK 不符返回 false。
    bool Resume(const std::vector<std::uint8_t>& ticket);
    /// @brief 是否通过 Resume 进入当前会话。
    bool resumed() const noexcept {
        return m_resumed;
    }
    /// @brief 清空进程内 0-RTT 会话缓存（测试隔离用；生产无需调用）。
    static void ClearSessionCache();
    /// @brief 原始链路层计数器（不加锁；并发场景请用 Stats()）。
    const LinkStats& stats() const noexcept {
        return m_stats;
    }

    /// @brief 聚合快照：链路层计数 + 可靠通道 RTT/拥塞/流控/带宽。
    LinkStats Stats() const;

    /// @brief Stats() 的 JSON 字符串导出（线程安全）。
    std::string StatsJson() const;

    /// @brief 链路交付速率估计（bit/s），所有可靠通道求和。
    std::uint64_t BandwidthEstimate() const;

    /// @brief 链路丢包率估计（0.0..1.0），所有可靠通道聚合。
    double LossRate() const;

    /// @brief 返回可靠统计。
    ReliableChannel::Stats reliable_stats(std::uint8_t channel) const;
    /// @brief 返回不可靠统计。
    UnreliableChannel::Stats unreliable_stats(std::uint8_t channel) const;
    /// @brief 返回视频统计。
    VideoChannel::Stats video_stats() const;
    /// @brief 拥塞控制统计（cwnd/ssthresh/pacing/丢包/超时）。
    CongestionStats congestion_stats(std::uint8_t channel) const;

    /// 以下回调均在 RunOnce 内触发，但**已移出状态锁**：锁内只入队事件，
    /// RunOnce 在锁外 `DispatchEvents()` 派发。回调里可以安全地继续调用
    /// Send*/Close（不再依赖 recursive_mutex），回调耗时不进入临界区。
    std::function<void()> on_connected;
    std::function<void(const char* reason)> on_disconnected;
    std::function<void(std::uint8_t channel, const std::uint8_t* data, std::size_t bytes)>
        on_stream;
    std::function<void(std::uint8_t channel, const std::uint8_t* data, std::size_t bytes)>
        on_datagram;
    std::function<void(std::uint8_t channel, std::uint32_t frame_id, bool key,
                       const std::uint8_t* data, std::size_t bytes)>
        on_video;
    /// ABR 回调：估算带宽（bit/s）变化超过 10% 时触发；应用据此调整视频码率。
    std::function<void(std::uint64_t bitrate_bps)> on_bandwidth;

   private:
    /// 同时存在的可靠 + 不可靠通道上限，防止对端用随机 chan 撑爆内存。
    static constexpr std::size_t kMaxChannels = 8;
    /// 单个 RunOnce 最多处理的帧数，避免持续流量饿死定时器。
    static constexpr int kMaxFramesPerRun = 256;
    /// 发送队列上限：超过后 `SendBuiltFrame` 直接丢弃（UDP 语义允许丢包），
    /// 避免接收线程长期不跑 RunOnce 时队列无界膨胀。
    static constexpr std::size_t kMaxTxQueue = 4096;

    ReliableChannel* GetOrCreateReliable(std::uint8_t channel);
    UnreliableChannel* GetOrCreateUnreliable(std::uint8_t channel);
    bool SendBuiltFrame(const std::uint8_t* data, std::size_t bytes);
    bool SendControl(const FrameHeader& header, const AckState* ack, const std::uint8_t* payload,
                     std::size_t bytes);
    bool SendRawPacket(const std::uint8_t* data, std::size_t bytes);
    bool SendMaxDataFrame(std::uint8_t channel, std::uint64_t limit);
    bool SealAndSend(const std::uint8_t* frame, std::size_t bytes);
    void HandleFrame(const std::uint8_t* data, std::size_t bytes, const sockaddr_storage& from,
                     socklen_t from_len);
    void DispatchFrame(const FrameView& view);
    void HandleHelloPacket(const std::uint8_t* data, std::size_t bytes, const FrameHeader& outer,
                           const sockaddr_storage& from, socklen_t from_len);
    void HandleHelloAckPacket(const std::uint8_t* data, std::size_t bytes,
                              const FrameHeader& outer, const sockaddr_storage& from);
    void HandleHello(const FrameView& view, const sockaddr_storage& from, socklen_t from_len);
    void HandleHelloAck(const FrameView& view, const sockaddr_storage& from);
    bool HandleSecureHello(const std::uint8_t* data, std::size_t bytes, const FrameHeader& outer,
                           const sockaddr_storage& from, socklen_t from_len);
    bool HandleSecureHelloAck(const std::uint8_t* data, std::size_t bytes,
                              const FrameHeader& outer, const sockaddr_storage& from);
    bool SendSecureHello();
    bool SendSecureHelloAck();
    /// @brief 客户端：生成本次握手的临时 X25519 密钥对（覆盖旧值）。
    bool GenerateX25519KeyPair();
    /// @brief 清零临时私钥；幂等，握手完成或失败后都必须调用。
    void ClearX25519Ephemeral();
    /// @brief 客户端：用临时私钥和对端公钥派生本会话的 tx/rx 密钥。
    /// @return 对端公钥是低阶点（共享密钥全零）时返回 false。
    bool DeriveX25519SessionKeys(const std::uint8_t peer_public[kX25519KeyBytes]);
    bool IsKnownClientNonce(const std::uint8_t* nonce) const noexcept;
    void RememberClientNonce(const std::uint8_t* nonce);
    bool TimestampAcceptable(std::uint64_t timestamp_ms) const noexcept;
    void ResetSecureSession();
    void HandleAckFrame(const FrameView& view);
    void HandleBarrier(const FrameView& view);
    void HandlePmtudProbe(const FrameView& view);
    void HandlePmtudAck(const FrameView& view);
    bool SendPmtudProbe();
    void PollPathMtuErrors();
    void ResetPmtud(std::uint64_t now_ms);
    void MaybeProbePmtud(std::uint64_t now_ms);
    void ResetApplicationChannels();
    void NoteResumeEpoch(std::uint8_t flags);
    bool ConnIdMatches(const FrameHeader& header) const noexcept;
    bool IsRetiredPeer(const sockaddr_storage& from, std::uint64_t now_ms) const noexcept;
    void UpdatePeerAddress(const sockaddr_storage& from, socklen_t from_len);
    bool TryAdoptCachedSession(const std::uint8_t* packet, std::size_t bytes,
                               const FrameHeader& outer, const sockaddr_storage& from,
                               socklen_t from_len, std::vector<std::uint8_t>* inner);
    void CacheServerSession();
    void SendHello();
    bool SendAckFrame(std::uint8_t channel, bool heartbeat);
    void Tick(std::uint64_t now_ms);
    /// @brief 下一个需要 RunOnce 处理的定时器的绝对毫秒；0 = 没有。
    /// @details 覆盖 hello 重传、ACK tick、心跳、各通道 PTO/TLP、重组超时。
    std::uint64_t NextTimerDeadlineMs(std::uint64_t now_ms) const;
    /// @brief 把 poll 超时钳制到最近定时器：应用传大 timeout 也不会让
    ///        ACK/PTO/心跳整体晚到。定时器已过期时返回 0（先干活再睡）。
    int ClampPollTimeout(int timeout_ms, std::uint64_t now_ms) const;
    /// @brief 收到数据后立即补发独立 ACK（quickack），不等 ack_interval。
    /// @param rx_drained 本次 RunOnce 是否已把接收队列抽干（即将空闲）。
    void FlushImmediateAcks(std::uint64_t now_ms, bool rx_drained);
    void MaybeReportBandwidth(std::uint64_t now_ms);
    std::uint64_t BandwidthEstimateUnlocked() const;
    double LossRateUnlocked() const;
    LinkStats StatsUnlocked() const;
    void Fail(const char* reason);
    bool PeerMatches(const sockaddr_storage& from) const noexcept;

    // ---- 非递归锁下的「锁内版本」入口 ----
    // 调用方必须已经持有 m_mutex；公开方法负责加锁后转调。
    /// @brief SetPreSharedKey 的锁内版本（Open() 已持 m_mutex 时使用）。
    bool SetPreSharedKeyLocked(const std::uint8_t* key, std::size_t bytes);
    /// @brief NotifyPathMtuError 的锁内版本（sendto/ICMP 轮询路径使用）。
    void NotifyPathMtuErrorLocked(std::uint32_t reported_mtu);

    // ---- 发送队列（收发分离的核心） ----
    /// @brief 锁内调用：给帧打上 conn_id/kFlagResume 后投递到发送队列。
    /// @return 入队成功；队列满/未连接返回 false（不触碰 socket）。
    bool EnqueueTxFrame(const std::uint8_t* data, std::size_t bytes);
    /// @brief 锁外调用：把队列里的帧交给 socket。并发调用时只有一个 drainer，
    ///        其余调用者等待自己入队的帧被处理完（条件变量）。
    bool DrainTx();
    /// @brief 锁内调用：真正的 seal（如需）+ sendto。临界区只有一帧。
    bool SendPacketLocked(const std::uint8_t* data, std::size_t bytes);

    // ---- 回调事件（锁内入队、锁外派发） ----
    void PushConnectedEvent();
    void PushDisconnectedEvent(const char* reason);
    void PushStreamEvent(std::uint8_t channel, const std::uint8_t* data, std::size_t bytes);
    void PushDatagramEvent(std::uint8_t channel, const std::uint8_t* data, std::size_t bytes);
    void PushVideoEvent(std::uint32_t frame_id, bool key, const std::uint8_t* data,
                        std::size_t bytes);
    void PushBandwidthEvent(std::uint64_t bitrate_bps);
    /// @brief 锁外派发 `m_events`；回调里再 Send*/Close 都是安全的。
    void DispatchEvents();

    /// @brief 锁内入队的回调事件；RunOnce 在锁外派发。
    struct LinkEvent {
        enum class Kind : std::uint8_t {
            kConnected,
            kDisconnected,
            kStream,
            kDatagram,
            kVideo,
            kBandwidth,
        };
        Kind kind = Kind::kConnected;
        std::uint8_t channel = 0;
        std::uint32_t frame_id = 0;
        bool key = false;
        std::uint64_t bandwidth = 0;
        const char* reason = nullptr;
        std::vector<std::uint8_t> data;
    };
    /// @brief 待发送帧（已打 conn_id/resume 标记，尚未 seal/sendto）。
    struct TxPacket {
        std::vector<std::uint8_t> frame;
    };

    LinkConfig m_config;
    UdpSocket m_socket;
    // ---- 接收多队列（SO_REUSEPORT）----
    /// 每个接收槽的字节数（覆盖 1500B MTU + 余量）。
    static constexpr std::size_t kRxSlotBytes = 2048;
    /// 线程模式每队列的环容量：满则丢包（UDP 语义允许，可靠性由通道兜底）。
    static constexpr std::uint32_t kRxRingSlots = 1024;

    /// @brief 一个接收队列：socket + （线程模式）SPSC 环。
    /// @details 环是「收包线程写、RunOnce 线程读」的单生产/单消费结构：
    ///          head/tail 各一个原子，槽位拷贝数据报字节与来源地址。
    struct RxQueue {
        UdpSocket socket;  ///< 队 0 不使用（复用 m_socket），其余队列独立绑定。
        std::vector<std::uint8_t> ring_slots;
        std::vector<std::uint16_t> ring_len;
        std::vector<sockaddr_storage> ring_peer;
        std::vector<socklen_t> ring_peer_len;
        std::uint32_t ring_capacity = 0;
        std::atomic<std::uint32_t> ring_head{0};
        std::atomic<std::uint32_t> ring_tail{0};
        std::thread thread;
        bool thread_started = false;
    };

    UdpSocket& RxSocket(std::size_t index) noexcept;
    bool OpenRxQueues(std::string* error);
    void StartRxThreads();
    void StopRxThreads() noexcept;
    void RxLoop(std::size_t thread_index);
    bool RxRingPush(RxQueue& queue, const std::uint8_t* data, std::size_t bytes,
                    const sockaddr_storage& from, socklen_t from_len) noexcept;
    /// @brief 把环里的数据报逐包交给 HandleFrame（每包一次短锁）。
    /// @return 处理的帧数；drained 输出「环已空」。
    int DrainRxRings(int budget, bool* drained);
    /// @brief poll 所有接收队列，记录就绪队列；返回 poll 的结果。
    int PollRxQueues(int timeout_ms);
    /// @brief 接收一批并逐帧处理（两种模式统一入口）。
    int ReceiveOnce(int wait_ms, bool* rx_drained);

    std::vector<std::unique_ptr<RxQueue>> m_rx_queues;
    std::size_t m_rx_queue_count = 1;
    std::uint32_t m_rx_threads = 0;
    int m_rx_event_fd = -1;
    std::atomic<bool> m_rx_stop{false};
    /// PollRxQueues 的就绪队列下标（仅 RunOnce 线程读写）。
    std::size_t m_rx_ready[16] = {};
    std::size_t m_rx_ready_count = 0;
    /// 无线程模式的批量接收缓冲（每队列一组槽位）。
    std::vector<std::uint8_t> m_rx_batch_storage;
    std::vector<UdpSocket::Datagram> m_rx_batch;

    LinkState m_state = LinkState::kIdle;
    bool m_is_listener = false;
    bool m_peer_configured = false;
    bool m_have_peer = false;
    sockaddr_storage m_peer{};
    socklen_t m_peer_len = 0;
    std::uint32_t m_session_id = 0;
    std::uint32_t m_conn_id = 0;  ///< P2：HELLO 协商的连接 id。
    /// 本会话是否启用 SACK 多块扩展（双方 caps 交集非空）。
    bool m_sack_ext = false;
    bool m_resumed = false;       ///< 当前会话是否来自 Resume。
    /// 0-RTT 后到对端首个有效帧之前，所有发出帧都带 kFlagResume。
    bool m_resume_epoch = false;
    /// 接收方：是否已处理过对端的恢复首帧（只重置一次通道状态）。
    bool m_peer_resume_epoch_seen = false;
    /// 监听方：在回复帧上置 kFlagResumeAck，直到会话结束。
    bool m_send_resume_ack = false;

    // ---- 连接迁移（P2） ----
    sockaddr_storage m_retired_peer{};
    socklen_t m_retired_peer_len = 0;
    bool m_have_retired_peer = false;
    std::uint64_t m_retired_until_ms = 0;

    // ---- PMTUD（P2） ----
    std::uint32_t m_path_mtu = 1200;
    bool m_pmtud_done = false;
    bool m_pmtud_awaiting_ack = false;
    std::uint32_t m_pmtud_target = 1200;
    std::uint32_t m_pmtud_token = 0;
    std::uint32_t m_pmtud_attempts = 0;
    std::uint64_t m_pmtud_next_ms = 0;
    std::uint64_t m_pmtud_deadline_ms = 0;

    std::uint64_t m_handshake_start_ms = 0;
    std::uint64_t m_last_rx_ms = 0;
    std::uint64_t m_last_tx_ms = 0;
    std::uint64_t m_next_hello_ms = 0;
    std::uint64_t m_next_ack_tick_ms = 0;
    std::uint64_t m_next_heartbeat_ms = 0;
    std::uint32_t m_hello_attempts = 0;
    std::uint32_t m_hello_pto_ms = 0;

    std::map<std::uint8_t, std::unique_ptr<ReliableChannel>> m_reliable;
    std::map<std::uint8_t, std::unique_ptr<UnreliableChannel>> m_unreliable;
    std::unique_ptr<VideoChannel> m_video;
    Relation m_relation;

    LinkStats m_stats;
    std::vector<std::uint8_t> m_rx_buffer;

    // ---- ABR ----
    std::uint64_t m_last_abr_ms = 0;
    std::uint64_t m_last_reported_bps = 0;

    // ---- PSK 认证加密状态（仅 m_secure_enabled 时使用） ----
    static constexpr std::size_t kMaxRememberedClientNonces = 8;

    bool m_secure_enabled = false;
    bool m_session_keys_ready = false;
    /// 最近一次安全策略拒绝原因（kOk = 没有）。
    SecurityError m_security_error = SecurityError::kOk;
    std::uint8_t m_psk[kPskBytes] = {};
    std::uint8_t m_client_nonce[kHandshakeNonceBytes] = {};
    std::uint8_t m_server_nonce[kHandshakeNonceBytes] = {};
    std::uint8_t m_tx_key[kChaCha20KeyBytes] = {};
    std::uint8_t m_rx_key[kChaCha20KeyBytes] = {};
    // ---- X25519 前向保密：临时私钥只在握手窗口内存在 ----
    bool m_x25519_private_valid = false;  ///< m_x25519_private 是否仍有效。
    /// 客户端临时私钥；收到 HELLO_ACK 后立即 SecureZero。
    std::uint8_t m_x25519_private[kX25519KeyBytes] = {};
    /// 客户端 HELLO 中发出的 / 监听方 HELLO_ACK 中回发的临时公钥。
    /// 公钥不是秘密；监听方回退纯 PSK 时置零。
    std::uint8_t m_x25519_public[kX25519KeyBytes] = {};
    SecureDirection m_tx_direction = SecureDirection::kClientToServer;
    SecureDirection m_rx_direction = SecureDirection::kServerToClient;
    std::uint32_t m_tx_wire_seq = 0;
    /// 握手帧的 wire seq：每次连接随机，保证握手 AEAD nonce 不复用。
    std::uint32_t m_handshake_tx_seq = 1;
    ReplayWindow m_data_rx_window;
    ReplayWindow m_handshake_rx_window;
    std::vector<std::uint8_t> m_cached_hello;
    std::vector<std::uint8_t> m_cached_hello_ack;
    std::vector<std::array<std::uint8_t, kHandshakeNonceBytes>> m_seen_client_nonces;
    SecureStats m_secure_stats;

    // ---- 发送队列（链路的「收发分离」层） ----
    // m_tx_mutex 只保护队列本身，不保护链路状态；seal/sendto 仍在 m_mutex 内，
    // 但临界区只有「一帧」，不再覆盖 poll 或整批接收。
    std::mutex m_tx_mutex;
    std::condition_variable m_tx_cv;
    std::deque<TxPacket> m_tx_queue;
    std::uint64_t m_tx_enqueued = 0;  ///< 累计入队序号（用于等待自己已被 drain）
    std::uint64_t m_tx_drained = 0;   ///< drainer 已处理到的序号
    bool m_tx_draining = false;       ///< 已有一个线程在取批发帧
    bool m_tx_last_ok = true;         ///< 最近一批的实际发送结果
    std::atomic<bool> m_tx_pending{false};  ///< 队列非空的快速判断（免锁空转）

    // ---- 回调事件（锁内入队、锁外派发；避免 recursive_mutex） ----
    std::vector<LinkEvent> m_events;
    std::atomic<bool> m_events_pending{false};

    /// @brief 发送侧复用 scratch：打 conn_id/kFlagResume 时不再每帧一次堆分配。
    std::vector<std::uint8_t> m_tx_stamp_scratch;

    /// 保护通道表、socket 发送、统计与流控状态。
    /// 非递归：所有用户回调都在锁外派发，因此回调里 Send*/Close 不会重入本锁。
    mutable std::mutex m_mutex;
};

}  // namespace go2cpp::bento
