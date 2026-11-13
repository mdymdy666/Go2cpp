#pragma once
/**
 * @file turn_rfc.hpp
 * @brief 标准 TURN（RFC 5766 / RFC 8656）的 Allocate/Refresh 路径与最小数据面。
 * @details 与 `turn.hpp` 里的 G2TR 简化中继**双栈并存**：线格式不兼容
 *          （G2TR 是 16 字节自研头，TURN 是 20 字节 STUN 头 + TLV），
 *          同一条 allocation 上只能跑一种，按配置二选一。
 *
 *          ## 本轮（G11 第一轮）实现范围
 *          - **Allocate** 请求/成功响应/错误响应（400/401/437/442/508）；
 *          - 属性：REQUESTED-TRANSPORT(0x0019)、LIFETIME(0x000D)、
 *            XOR-RELAYED-ADDRESS(0x0016)、XOR-MAPPED-ADDRESS(0x0020)、
 *            SOFTWARE(0x8022)、REALM(0x0014)、NONCE(0x0015)、USERNAME(0x0006)；
 *          - **long-term credential 的 key 派生**：
 *            MD5(username ":" realm ":" password)（RFC 5389 §15.4）；
 *            MESSAGE-INTEGRITY 的编解码直接复用 `stun_message.hpp`（G3）的
 *            `EncodeStunMessage()` / `VerifyMessageIntegrity()`，**不改其语义**；
 *          - **服务端**：每个 allocation 绑定一个 UDP relay socket（绑定服务器
 *            地址、端口由内核分配），记录
 *            `{client_addr -> allocation{relay_fd, lifetime, permissions}}`；
 *            响应带 XOR-RELAYED-ADDRESS；LIFETIME 默认 600 s；
 *          - **Refresh**（RFC 5766 §7）：LIFETIME 续期；LIFETIME=0 立即释放；
 *          - **最小数据面**：Send indication（客户端发）/ Data indication
 *            （服务端回），用于证明 relay socket 真的能收发（无 ChannelBind）。
 *
 *          ## 本轮刻意不做（分轮实现，勿误认为完整 TURN）
 *          | 未做项 | 现状 / 影响 |
 *          |---|---|
 *          | CreatePermission / 权限表 | `permissions` 字段已预留但恒为空；服务端**不做过来源过滤**，不能直接暴露在公网 |
 *          | ChannelBind / ChannelData | 数据面只有 indication 降级路径，每包多 ~19 B；ChannelData 首字节在 `0x40–0x7F` 的包被丢弃 |
 *          | 完整凭据协商 | 服务端每个 401 签发新 NONCE 但**不校验**；无 438 Stale Nonce、无多用户凭据库、无 nonce 过期表 |
 *          | 5 元组 allocation key | 只用 client 端点做 key（服务端单监听地址、仅 UDP） |
 *
 *          ## 线程模型
 *          服务端是单线程 `poll` 循环（与 `turn.hpp` 的 RelayServer 一致）：
 *          控制面与全部 relay socket 都在 `m_thread` 上处理，构造后必须先
 *          `Start()` 才能收包。客户端复用调用方传入的 `DatagramTransport`：
 *          控制面（`Allocate`/`Refresh`/`Release`）**必须串行**，由内部互斥量
 *          保证；数据面 `SendTo` 与 `RecvFrom` 可分属两个线程并发
 *          （`DatagramTransport` 的契约允许），但 `SendTo` 之间仍需调用方串行。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/stun_message.hpp"
#include "go2cpp/p2p/transport.hpp"

namespace go2cpp::p2p {

/// Allocate 方法号（RFC 5766 §3）。
inline constexpr std::uint16_t kTurnMethodAllocate = 0x0003U;
/// Refresh 方法号。
inline constexpr std::uint16_t kTurnMethodRefresh = 0x0004U;
/// Send indication 方法号（数据面降级路径）。
inline constexpr std::uint16_t kTurnMethodSend = 0x0006U;
/// Data indication 方法号（数据面降级路径）。
inline constexpr std::uint16_t kTurnMethodData = 0x0007U;
/// CreatePermission 方法号（**本轮未实现**，仅用于拒绝时给出可读诊断）。
inline constexpr std::uint16_t kTurnMethodCreatePermission = 0x0008U;
/// ChannelBind 方法号（**本轮未实现**）。
inline constexpr std::uint16_t kTurnMethodChannelBind = 0x0009U;

/// REQUESTED-TRANSPORT 的 UDP 协议号（IANA protocol number）。
inline constexpr std::uint8_t kTurnTransportUdp = 17U;
/// REQUESTED-TRANSPORT 的 TCP 协议号：标准 TURN 的 UDP allocation 必须回 442。
inline constexpr std::uint8_t kTurnTransportTcp = 6U;

/// 400 Bad Request：缺 REQUESTED-TRANSPORT / 语法非法。
inline constexpr std::uint16_t kTurnErrorBadRequest = 400U;
/// 401 Unauthorized：未带 MESSAGE-INTEGRITY 或凭据不匹配。
inline constexpr std::uint16_t kTurnErrorUnauthorized = 401U;
/// 437 Allocation Mismatch：同一 client 已有 allocation 又来 Allocate。
inline constexpr std::uint16_t kTurnErrorAllocationMismatch = 437U;
/// 442 Unsupported Transport Protocol：REQUESTED-TRANSPORT 不是 UDP(17)。
inline constexpr std::uint16_t kTurnErrorUnsupportedTransport = 442U;
/// 486 Allocation Quota Reached：未使用（配额满当前回 508）。
inline constexpr std::uint16_t kTurnErrorAllocationQuotaReached = 486U;
/// 508 Insufficient Capacity：allocation 配额满或 relay socket 绑定失败。
inline constexpr std::uint16_t kTurnErrorInsufficientCapacity = 508U;

/// allocation 默认生命周期（RFC 5766 §6.2：默认 600 秒）。
inline constexpr std::uint32_t kTurnDefaultLifetimeSeconds = 600U;
/// 服务端允许的最大生命周期（防止客户端请求超长租约）。
inline constexpr std::uint32_t kTurnMaxLifetimeSeconds = 3600U;

/// long-term credential 的 16 字节 HMAC 密钥。
using TurnLongTermKey = std::array<std::uint8_t, 16>;

/**
 * @brief 生成一个随机的 12 字节 STUN 事务 ID（TURN 请求/响应配对用）。
 * @return 12 字节随机值；同一进程内碰撞概率可忽略。
 * @note 熵源是 `SecureRandomBytes()`（getrandom 优先），可在任意线程调用。
 */
std::array<std::uint8_t, kStunTransactionIdSize> MakeTurnTransactionId();

/**
 * @brief 派生 long-term credential 的 HMAC 密钥。
 *
 * @param username [in] 用户名（UTF-8）；借用，调用期间有效；可为空（空串按空串参与）。
 * @param realm [in] 服务端 REALM 文本；借用，调用期间有效。
 * @param password [in] 明文密码；借用，调用期间有效。
 *
 * @return 16 字节 MD5 摘要 = MD5(username ":" realm ":" password)
 *         （RFC 5389 §15.4）。调用方**必须**把它当作二进制密钥交给
 *         `EncodeStunMessage()` / `VerifyMessageIntegrity()`，不要当文本。
 *
 * ## 定位
 * long-term credential 的唯一 key 派生点：客户端与「已知 user/password」的
 * 服务端必须用同一函数，否则 HMAC 必然不匹配（表现为 401，而不是可读错误）。
 *
 * ## 并发/失败语义
 * - 纯函数：不读写全局状态，可任意线程并发调用；
 * - 不抛异常（MD5 实现是 noexcept 路径）；空参数得到确定的 16 字节摘要。
 */
TurnLongTermKey ComputeTurnLongTermKey(std::string_view username, std::string_view realm,
                                        std::string_view password);

/**
 * @brief 构造 TURN Allocate 请求（RFC 5766 §6.1）。
 *
 * @param transaction_id [in] 12 字节事务 ID（由 `MakeTurnTransactionId()` 生成）。
 * @param username [in] USERNAME 属性值；空串表示不写该属性（首包无凭据）。
 * @param realm [in] REALM 属性值；空串表示不写。
 * @param nonce [in] NONCE 属性值；空串表示不写。
 * @param transport [in] REQUESTED-TRANSPORT 的协议号；UDP=17。**总是写入**。
 * @param lifetime_seconds [in] LIFETIME 请求值（秒）；0 表示写 0（服务端会按
 *        default 处理，仅用于测试）。
 * @param integrity_key [in] 非空时追加 MESSAGE-INTEGRITY（16 字节二进制密钥）；
 *        空串表示不签名（用于验证服务端的 401 路径）。
 * @param error [out] 失败时写入 UTF-8 原因；可为 nullptr。
 *
 * @return 可直接 `DatagramTransport::SendTo()` 的线格式；失败返回空 vector
 *         （调用方**不要**发送）。
 *
 * ## 定位
 * Allocate 请求的唯一线格式构造点（客户端与测试共用）。属性顺序固定为
 * USERNAME → REALM → NONCE → REQUESTED-TRANSPORT → LIFETIME → [M-I]；
 * 顺序变了服务端仍可解析，但测试与抓包脚本按此断言。
 *
 * ## 步骤
 * step1. 建 `StunMessage`（method=Allocate、class=Request）并写入事务 ID；
 * step2. 按非空参数依次追加 USERNAME/REALM/NONCE；
 * step3. 写 4 字节 REQUESTED-TRANSPORT（协议号 + 3 字节保留 0）；
 * step4. 写 4 字节 LIFETIME；
 * step5. 空 key 走无签名序列化，非空 key 走 `EncodeStunMessage()` 追加 M-I。
 *
 * ## 并发/失败语义
 * - 纯函数、无全局状态，可并发调用；
 * - 失败原子性：返回空 vector 时不发送，`error` 给出原因。
 */
std::vector<std::uint8_t> EncodeTurnAllocateRequest(
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
    std::string_view username, std::string_view realm, std::string_view nonce,
    std::uint8_t transport, std::uint32_t lifetime_seconds, std::string_view integrity_key,
    std::string* error = nullptr);

/**
 * @brief 构造 TURN Refresh 请求（RFC 5766 §7.1）。
 *
 * @param transaction_id [in] 12 字节事务 ID。
 * @param username [in] USERNAME；空串不写（仅测试用）。
 * @param realm [in] REALM；空串不写。
 * @param nonce [in] NONCE；空串不写。
 * @param lifetime_seconds [in] 请求的新生命周期（秒）；
 *        **0 表示立即释放 allocation**，服务端必须回 LIFETIME=0 的成功响应。
 * @param integrity_key [in] 非空时追加 MESSAGE-INTEGRITY。
 * @param error [out] 失败原因；可为 nullptr。
 *
 * @return 线格式字节；失败为空 vector。
 *
 * ## 定位
 * Refresh 请求的唯一构造点。属性顺序 USERNAME → REALM → NONCE → LIFETIME → [M-I]。
 *
 * ## 并发/失败语义
 * 纯函数；失败时不返回半成品。
 */
std::vector<std::uint8_t> EncodeTurnRefreshRequest(
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
    std::string_view username, std::string_view realm, std::string_view nonce,
    std::uint32_t lifetime_seconds, std::string_view integrity_key, std::string* error = nullptr);

/**
 * @brief 构造 Send indication（RFC 5766 §11，无 ChannelBind 时的数据面路径）。
 *
 * @param transaction_id [in] 12 字节事务 ID（indication 不需要响应，但仍要唯一）。
 * @param peer [in] 目标 peer 端点；写 XOR-PEER-ADDRESS；**必须有效**。
 * @param payload [in] 载荷；`length > 0` 时不可为 nullptr（借用，调用期间有效）。
 * @param length [in] 载荷字节数；0 表示写一个空 DATA 属性。
 * @param error [out] 失败原因；可为 nullptr。
 *
 * @return 线格式字节（无 M-I：indication 没有响应，RFC 5766 §11 不要求签名）。
 *
 * ## 定位
 * 客户端数据面的唯一构造点。服务端收到后只做「查 allocation → 从 relay
 * socket 发给 peer」，不产生任何响应。
 *
 * ## 并发/失败语义
 * 纯函数；peer 无效或载荷超长时返回空 vector，调用方不得发送。
 */
std::vector<std::uint8_t> EncodeTurnSendIndication(
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id, const Endpoint& peer,
    const void* payload, std::size_t length, std::string* error = nullptr);

struct TurnServerConfig {
    /// 控制面监听地址；relay socket 绑定同一 IP、端口由内核分配。
    Endpoint bind_endpoint = Endpoint::Loopback(0);
    /**
     * @brief 对外通告的地址（只取 IP；端口用 relay socket 的实际端口）。
     * @details `bind_endpoint` 是 `0.0.0.0`/`::` 时必须设置，否则客户端
     *          拿到的 relay 地址不可达、Start() 会失败。
     */
    Endpoint advertised_address;
    /// long-term credential 的 realm（写进 401 响应与 key 派生）。
    std::string realm = "go2cpp";
    /// SOFTWARE 属性值（成功响应/错误响应都会带）。
    std::string software = "go2cpp-turn";
    /// 已知唯一用户名；为空时所有请求都 401（安全默认，不允许匿名中继）。
    std::string username;
    /// 已知密码；与 `username` 配套。
    std::string password;
    /// 未请求 LIFETIME 时的默认值（秒），默认 600。
    std::uint32_t default_lifetime_seconds = kTurnDefaultLifetimeSeconds;
    /// 允许授予的最大生命周期（秒）；请求超过时回落到该值。
    std::uint32_t max_lifetime_seconds = kTurnMaxLifetimeSeconds;
    /// 最大并发 allocation 数；超过后回 508。
    std::size_t max_allocations = 256;
    /// relay/控制面 socket 的收发缓冲区（字节）。
    std::size_t receive_buffer_bytes = 2U << 20U;
};

struct TurnServerStats {
    std::uint64_t requests_received = 0;              ///< 成功解析的 TURN 请求数（含 indication）。
    std::uint64_t responses_sent = 0;                 ///< 成功发出的 STUN 响应数。
    std::uint64_t allocations_created = 0;            ///< 成功创建的 allocation 数。
    std::uint64_t allocations_expired = 0;            ///< 因 lifetime 到期被回收的 allocation 数。
    std::uint64_t allocations_released = 0;           ///< 因 Refresh(LIFETIME=0) 主动释放的 allocation 数。
    std::uint64_t unauthorized_requests = 0;          ///< 回 401 的次数。
    std::uint64_t allocation_mismatches = 0;          ///< 回 437 的次数。
    std::uint64_t unsupported_transport_requests = 0; ///< 回 442 的次数。
    std::uint64_t bad_requests = 0;                   ///< 回 400 的次数（含未实现方法）。
    std::uint64_t packets_client_to_peer = 0;         ///< Send indication 成功转发的包数。
    std::uint64_t packets_peer_to_client = 0;         ///< relay 收到并包成 Data indication 的包数。
    std::uint64_t bytes_client_to_peer = 0;
    std::uint64_t bytes_peer_to_client = 0;
    std::uint64_t dropped_packets = 0;                ///< 解析失败/无 allocation/发送失败。
};

/**
 * @brief 标准 TURN 服务端（Allocate/Refresh + 最小 Send/Data 数据面）。
 *
 * @details 当前子集：**不做权限过滤、不做 ChannelBind**。任何知道 relay 地址
 *          的人都能向它发包，且客户端发出的 Send indication 不做 peer 白名单
 *          检查。仅可用于本地测试/可信内网，公网部署前必须补 CreatePermission。
 *
 *          relay socket 每 allocation 一个（fd 开销 = allocation 数），
 *          与 `turn.hpp` 的 RelayServer 相同的简化；`max_allocations` 是
 *          fd 耗尽的唯一防线。
 */
class TurnServer {
public:
    explicit TurnServer(TurnServerConfig config = {});
    ~TurnServer();

    TurnServer(const TurnServer&) = delete;
    TurnServer& operator=(const TurnServer&) = delete;

    /// 绑定监听 socket、校验配置并启动 poll 线程；失败写 `error`。
    bool Start(std::string* error = nullptr);

    /// 停止线程、关闭全部 allocation 与监听 socket；可重复调用。
    void Stop();

    bool started() const noexcept;

    /// 控制面监听端点（实际端口）。
    Endpoint listen_endpoint() const;

    /// 当前 allocation 数量。
    std::size_t allocation_count() const;

    /// 累计统计（线程安全）。
    TurnServerStats stats() const;

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

struct TurnClientConfig {
    /// TURN 服务器控制面地址（必须有效）。
    Endpoint server;
    /// long-term credential 用户名（标准 TURN 必需）。
    std::string username;
    /// long-term credential 密码（标准 TURN 必需）。
    std::string password;
    /**
     * @brief 已知 REALM；**可为空**。
     * @details 为空时客户端先发不带 M-I 的 Allocate，从 401 响应里学习
     *          REALM/NONCE 后用同一 user/password 重发（最多 `allocate_attempts`
     *          轮）。非空时首包直接带凭据，省一次往返。
     */
    std::string realm;
    /// 请求的 allocation 生命周期（秒）；服务端可回落到更短的值。
    std::uint32_t requested_lifetime_seconds = kTurnDefaultLifetimeSeconds;
    /// 单次请求等待响应的超时。
    std::chrono::milliseconds request_timeout{500};
    /// Allocate 最大尝试次数（401 学习与超时重试都计入）。
    int allocate_attempts = 5;
};

/**
 * @brief 标准 TURN 客户端（Allocate/Refresh + Send/Data indication 数据面）。
 *
 * @details 控制面方法（`Allocate`/`Refresh`/`Release`）内部用互斥量串行；
 *          数据面 `SendTo`/`RecvFrom` 与旧 `RelayClient` 的约定一致：
 *          一个发送线程 + 一个接收线程可以并发，`SendTo` 之间必须串行。
 *
 *          析构时尽力发送 `Refresh(LIFETIME=0)`（失败忽略），避免服务端
 *          留下孤儿 allocation。
 */
class TurnClient {
public:
    TurnClient(DatagramTransport* transport, TurnClientConfig config);
    ~TurnClient();

    TurnClient(const TurnClient&) = delete;
    TurnClient& operator=(const TurnClient&) = delete;

    /**
     * @brief 申请 relay 端点。
     * @param error [out] 失败原因；可为 nullptr。
     * @return true：`relayed_endpoint()` 有效且 `lifetime_seconds() > 0`；
     *         false：**不要**发送数据，按 `error` 处理。
     * @note 已分配时直接返回 true（幂等）；服务端对同一 client 重复 Allocate
     *       回 437，因此本方法不会重复申请。
     */
    bool Allocate(std::string* error = nullptr);

    /**
     * @brief 续租或释放 allocation。
     * @param lifetime_seconds [in] 新生命周期（秒）；0 表示立即释放。
     * @param error [out] 失败原因；可为 nullptr。
     * @return true：服务端成功响应；false：超时/401/437 等，按 `error` 处理。
     * @note 收到 437 时客户端会清空本地 allocated 状态（服务端 allocation
     *       已不存在，允许调用方重新 `Allocate()`）。
     */
    bool Refresh(std::uint32_t lifetime_seconds, std::string* error = nullptr);

    /// 尽力释放（等价于 `Refresh(0)`，失败忽略）；可重复调用。
    void Release();

    bool allocated() const noexcept;
    Endpoint relayed_endpoint() const;
    Endpoint mapped_endpoint() const;
    std::uint32_t lifetime_seconds() const noexcept;

    /**
     * @brief 通过 relay 向 peer 发送一个数据报（Send indication）。
     * @return 是否交给传输层（不代表对端收到）。
     */
    bool SendTo(const Endpoint& peer, const void* data, std::size_t length);

    /**
     * @brief 接收一个经中继转发的数据报（Data indication）。
     * @param peer [out] 非空时写入真实发送方端点。
     * @return `> 0` 字节数、`0` 超时、`< 0` 错误。
     */
    int RecvFrom(Endpoint* peer, void* buffer, std::size_t capacity,
                 std::chrono::milliseconds timeout);

    std::uint64_t packets_sent() const noexcept;
    std::uint64_t packets_received() const noexcept;

private:
    struct Response {
        StunMessage message;
        std::vector<std::uint8_t> wire;
    };

    /// 发送一条请求并等待匹配事务 ID 的成功/错误响应。
    bool Transact(const std::vector<std::uint8_t>& wire,
                  const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
                  Response* response, std::string* error);
    /// 从 401 响应里学习 REALM/NONCE。
    void LearnChallenge(const StunMessage& response);
    /// 用当前 realm 派生 key；realm 为空时返回空串（表示不能签名）。
    std::string DeriveKey(std::string_view realm) const;
    /// 清空本地 allocation 状态（服务端已回收时调用）。
    void ForgetAllocation();

    DatagramTransport* m_transport = nullptr;
    TurnClientConfig m_config;
    Endpoint m_relayed;
    Endpoint m_mapped;
    std::string m_realm;
    std::string m_nonce;
    std::atomic<bool> m_allocated{false};
    std::atomic<std::uint32_t> m_lifetime_seconds{0};
    mutable std::mutex m_mutex;
    std::vector<std::uint8_t> m_recv_buffer;
    std::atomic<std::uint64_t> m_packets_sent{0};
    std::atomic<std::uint64_t> m_packets_received{0};
};

}  // namespace go2cpp::p2p
