#pragma once
/**
 * @file turn_rfc.hpp
 * @brief 标准 TURN（RFC 5766 / RFC 8656）的 Allocate/Refresh 路径与最小数据面。
 * @details 与 `turn.hpp` 里的 G2TR 简化中继**双栈并存**：线格式不兼容
 *          （G2TR 是 16 字节自研头，TURN 是 20 字节 STUN 头 + TLV），
 *          同一条 allocation 上只能跑一种，按配置二选一。
 *
 *          ## 本轮（G11 第二轮）实现范围
 *          - **Allocate / Refresh**（第一轮）：400/401/437/442/508、LIFETIME、
 *            XOR-RELAYED-ADDRESS、XOR-MAPPED-ADDRESS、SOFTWARE、REALM、NONCE；
 *          - **long-term credential 的 key 派生**：
 *            MD5(username ":" realm ":" password)（RFC 5389 §15.4）；
 *            MESSAGE-INTEGRITY 的编解码直接复用 `stun_message.hpp`（G3）的
 *            `EncodeStunMessage()` / `VerifyMessageIntegrity()`，**不改其语义**；
 *          - **CreatePermission**（RFC 5766 §9）：REQUESTED-ADDRESS 列表写入
 *            `permissions`（**IP 粒度**，默认 300 s 过期）；`Send`/`Data`
 *            与 relay 收发都按 permission 表过滤，未授权 peer 的包静默丢弃；
 *          - **ChannelBind + ChannelData**（RFC 5766 §11）：CHANNEL-NUMBER
 *            `0x4000–0x7FFF` ↔ XOR-PEER-ADDRESS 映射（默认 600 s），
 *            ChannelData 帧 = 2 B channel + 2 B length + payload（**不再包
 *            STUN 头**）；未绑定 peer 继续走 Send/Data indication 降级路径；
 *          - **完整 nonce 协商**：NONCE = `expiry_ms:HMAC-SHA1(secret, expiry)`
 *            （16 字节 MAC），服务端校验时间戳与签名；过期/不可识别回
 *            **438 Stale Nonce** + 新 NONCE，客户端学习后自动重试；
 *          - **多用户凭据表**（username → password），401 不区分「用户不存在」
 *            与「密码错误」；Allocate 之后的操作校验 username 一致（441）；
 *          - **5 元组 allocation key**：client 端点 + 服务端控制面端点 + 协议号
 *            （UDP=17），为多监听/多协议扩展留出结构，不再只用 client 端点；
 *          - **数据面主路径**：客户端绑定 channel 后 `SendTo` 自动走
 *            ChannelData，服务端按 peer→channel 反查直接回帧；未绑定则走
 *            indication。
 *
 *          ## 仍未做（分轮实现，勿误认为完整 TURN）
 *          | 未做项 | 现状 / 影响 |
 *          |---|---|
 *          | TCP/TLS 传输（RFC 6062）、IPv6 双栈 | 仅 UDP + 单地址族 |
 *          | EVEN-PORT / RESERVATION-TOKEN / DONT-FRAGMENT | 属性未实现 |
 *          | FINGERPRINT | 依赖 `stun_message.hpp` 的既有能力，本轮不追加 |
 *          | 端口段共享 socket | 每 allocation 一个 relay fd（受 `max_allocations` 保护） |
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
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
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
/// CreatePermission 方法号（RFC 5766 §9）：追加 XOR-PEER-ADDRESS 权限。
inline constexpr std::uint16_t kTurnMethodCreatePermission = 0x0008U;
/// ChannelBind 方法号（RFC 5766 §11）：绑定 CHANNEL-NUMBER ↔ peer。
inline constexpr std::uint16_t kTurnMethodChannelBind = 0x0009U;

/// REQUESTED-TRANSPORT 的 UDP 协议号（IANA protocol number）。
inline constexpr std::uint8_t kTurnTransportUdp = 17U;
/// REQUESTED-TRANSPORT 的 TCP 协议号：标准 TURN 的 UDP allocation 必须回 442。
inline constexpr std::uint8_t kTurnTransportTcp = 6U;

/**
 * @brief 一条 TURN allocation 的 5 元组 key（RFC 5766 §5）。
 *
 * @details 键由五维组成：
 *          - `client`：客户端地址 + 端口（控制面数据报的源端点）；
 *          - `server`：服务端控制面地址 + 端口（本实例的监听端点）；
 *          - `protocol`：传输层协议号（IANA；UDP=17）。
 *          两个端点各含「地址 + 端口」，合计五维。服务端当前只监听一个 UDP
 *          地址，但两个 `TurnServer` 实例监听**不同端口**时，同一客户端在
 *          各自实例上的 key 不同，因此可以得到两条互不干扰的 allocation。
 *
 * ## 定位
 * allocation 哈希表的唯一键类型。任何一维不同都必须是不同的 allocation：
 * 少算 server 维会让「同一客户端连第二个服务器」拿到 437；少算 protocol
 * 维会让未来接入 TCP relay（RFC 6062）时与 UDP allocation 串用同一个 relay。
 * 该类型在头文件公开是**测试需要**：单元用例直接构造五维变体验证相等/
 * 哈希；服务端实现复用同一类型，不存在「测试模型与实现模型」两套逻辑。
 *
 * ## 并发/失败语义
 * - 纯值类型、只读；可任意线程按值拷贝；
 * - `protocol` 接受任意 8 位值（合法性由 REQUESTED-TRANSPORT 解析处校验，
 *   本类型不做拒绝，保证测试可以构造 0x00/0xFF 边界）。
 */
struct TurnAllocationKey {
    Endpoint client;                            ///< 客户端端点（地址 + 端口）。
    Endpoint server;                            ///< 服务端控制面端点（地址 + 端口）。
    std::uint8_t protocol = kTurnTransportUdp;  ///< IANA 协议号；UDP=17。

    bool operator==(const TurnAllocationKey& other) const noexcept {
        return client == other.client && server == other.server && protocol == other.protocol;
    }
    bool operator!=(const TurnAllocationKey& other) const noexcept { return !(*this == other); }
};

/// `TurnAllocationKey` 的 FNV-1a 组合哈希（与 `Endpoint::Hash()` 同族）。
struct TurnAllocationKeyHash {
    std::size_t operator()(const TurnAllocationKey& key) const noexcept;
};

/// 400 Bad Request：缺 REQUESTED-TRANSPORT / 语法非法。
inline constexpr std::uint16_t kTurnErrorBadRequest = 400U;
/// 401 Unauthorized：未带 MESSAGE-INTEGRITY 或凭据不匹配。
inline constexpr std::uint16_t kTurnErrorUnauthorized = 401U;
/// 437 Allocation Mismatch：同一 client 已有 allocation 又来 Allocate。
inline constexpr std::uint16_t kTurnErrorAllocationMismatch = 437U;
/// 438 Stale Nonce：NONCE 过期或不可识别，响应携带新 NONCE 供客户端重试。
inline constexpr std::uint16_t kTurnErrorStaleNonce = 438U;
/// 441 Wrong Credentials：allocation 属于另一个 username，拒绝越权操作。
inline constexpr std::uint16_t kTurnErrorWrongCredentials = 441U;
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
/// permission 的固定生命周期（RFC 5766 §8：默认 300 秒，不可协商）。
inline constexpr std::uint32_t kTurnPermissionLifetimeSeconds = 300U;
/// channel binding 的固定生命周期（RFC 5766 §11：默认 600 秒）。
inline constexpr std::uint32_t kTurnChannelLifetimeSeconds = 600U;
/// NONCE 的默认有效期（秒）；过期后服务端回 438 并签发新 nonce。
inline constexpr std::uint32_t kTurnNonceLifetimeSeconds = 300U;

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

/**
 * @brief 构造 CreatePermission 请求（RFC 5766 §9.1）。
 *
 * @param transaction_id [in] 12 字节事务 ID。
 * @param username [in] USERNAME；**必须**与 Allocate 时一致（服务端校验 441）。
 * @param realm [in] REALM。
 * @param nonce [in] 服务端最近一次签发的 NONCE；过期时服务端会回 438。
 * @param peers [in] 要授权的 peer 端点列表；**按 IP 粒度**入表，端口不参与
 *        匹配。空列表返回空 vector（服务端会回 400）。
 * @param integrity_key [in] 16 字节二进制 key；空串表示不签名（仅负向测试）。
 * @param error [out] 失败原因；可为 nullptr。
 *
 * @return 线格式字节；失败返回空 vector，调用方**不要**发送。
 *
 * ## 定位
 * 客户端 permission 的唯一构造点。属性顺序 USERNAME → REALM → NONCE →
 * 每个 XOR-PEER-ADDRESS → MESSAGE-INTEGRITY；服务端按此顺序解析，但
 * 顺序变化不影响正确性。
 *
 * ## 并发/失败语义
 * 纯函数；失败时不返回半成品。
 */
std::vector<std::uint8_t> EncodeTurnCreatePermissionRequest(
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
    std::string_view username, std::string_view realm, std::string_view nonce,
    const std::vector<Endpoint>& peers, std::string_view integrity_key, std::string* error = nullptr);

/**
 * @brief 构造 ChannelBind 请求（RFC 5766 §11.1）。
 *
 * @param transaction_id [in] 12 字节事务 ID。
 * @param username [in] USERNAME；必须与 Allocate 一致。
 * @param realm [in] REALM。
 * @param nonce [in] 服务端最近一次签发的 NONCE。
 * @param channel [in] CHANNEL-NUMBER；合法范围 `0x4000–0x7FFF`，越界返回空。
 * @param peer [in] 绑定的 peer 端点；必须有效。
 * @param integrity_key [in] 16 字节二进制 key。
 * @param error [out] 失败原因；可为 nullptr。
 *
 * @return 线格式字节；失败为空 vector。
 *
 * ## 定位
 * ChannelData 数据面的唯一绑定入口。服务端成功后会**同时**安装该 peer IP
 * 的 permission（RFC 5766 §11.2），客户端不必再单独 CreatePermission。
 *
 * ## 并发/失败语义
 * 纯函数；channel/peer 非法时返回空 vector 并写 `error`。
 */
std::vector<std::uint8_t> EncodeTurnChannelBindRequest(
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
    std::string_view username, std::string_view realm, std::string_view nonce,
    std::uint16_t channel, const Endpoint& peer, std::string_view integrity_key,
    std::string* error = nullptr);

/**
 * @brief 构造一个 ChannelData 帧（RFC 5766 §11.4）。
 *
 * @param channel [in] CHANNEL-NUMBER；合法范围 `0x4000–0x7FFF`。
 * @param payload [in] 载荷；`length > 0` 时不可为 nullptr（借用，调用期间有效）。
 * @param length [in] 载荷字节数；上限 65535。
 * @param error [out] 失败原因；可为 nullptr。
 *
 * @return 4 + length 字节：2 B channel（大端）、2 B length（大端）、payload。
 *         失败返回空 vector。
 *
 * ## 定位
 * 高频数据面唯一构造点：**没有 STUN 头、没有 M-I、没有 4 字节对齐填充**
 * （RFC 5766 §11.4 对 UDP 的规定）。ChannelData 只用于已成功 ChannelBind
 * 的 peer，未绑定时必须继续用 Send indication。
 *
 * ## 并发/失败语义
 * 纯函数；channel 越界或长度超限时不返回半成品。
 */
std::vector<std::uint8_t> EncodeTurnChannelData(std::uint16_t channel, const void* payload,
                                                std::size_t length, std::string* error = nullptr);

/// 一条 long-term credential（多用户表的一项）。
struct TurnCredential {
    /// 用户名（UTF-8），不能为空。
    std::string username;
    /// 明文密码（UTF-8），不能为空；用于派生 MD5 key。
    std::string password;
};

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
    /**
     * @brief 多用户凭据表（username → password）。
     * @details 为空且 `username`/`password` 也为空时所有请求都 401
     *          （安全默认，不允许匿名中继）。`username`/`password` 是单用户
     *          兼容入口，Start() 时合并进本表（同名时本表优先）。
     */
    std::vector<TurnCredential> credentials;
    /// 单用户兼容入口：已知唯一用户名；为空表示不追加。
    std::string username;
    /// 单用户兼容入口：与 `username` 配套的密码。
    std::string password;
    /// 未请求 LIFETIME 时的默认值（秒），默认 600。
    std::uint32_t default_lifetime_seconds = kTurnDefaultLifetimeSeconds;
    /// 允许授予的最大生命周期（秒）；请求超过时回落到该值。
    std::uint32_t max_lifetime_seconds = kTurnMaxLifetimeSeconds;
    /// 最大并发 allocation 数；超过后回 508。
    std::size_t max_allocations = 256;
    /// relay/控制面 socket 的收发缓冲区（字节）。
    std::size_t receive_buffer_bytes = 2U << 20U;
    /**
     * @brief permission 生命周期（秒），默认 300（RFC 5766 §8）。
     * @note 仅用于测试/部署调优；标准 TURN 中该值由服务器固定，不参与协商。
     */
    std::uint32_t permission_lifetime_seconds = kTurnPermissionLifetimeSeconds;
    /**
     * @brief channel binding 生命周期（秒），默认 600（RFC 5766 §11）。
     * @note channel 过期后客户端应回落到 Send indication（需 permission 仍在）。
     */
    std::uint32_t channel_lifetime_seconds = kTurnChannelLifetimeSeconds;
    /// NONCE 有效期（秒），默认 300；0 表示永不过期（不推荐，仅测试用）。
    std::uint32_t nonce_lifetime_seconds = kTurnNonceLifetimeSeconds;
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
    std::uint64_t permission_requests = 0;            ///< 收到的 CreatePermission 请求数。
    std::uint64_t permissions_created = 0;            ///< 成功写入/刷新的 permission 条目数。
    std::uint64_t permission_denied_packets = 0;      ///< 因未授权被丢弃的 peer 包数（双向）。
    std::uint64_t channel_bind_requests = 0;          ///< 收到的 ChannelBind 请求数。
    std::uint64_t channels_bound = 0;                 ///< 成功建立的 channel 绑定数。
    std::uint64_t channel_data_packets_client_to_peer = 0;  ///< 以 ChannelData 转发的 C→P 包数。
    std::uint64_t channel_data_packets_peer_to_client = 0;  ///< 以 ChannelData 回送的 P→C 包数。
    std::uint64_t stale_nonce_requests = 0;           ///< 回 438 的次数。
    std::uint64_t wrong_credentials_requests = 0;     ///< 回 441 的次数。
    std::uint64_t unknown_attribute_requests = 0;     ///< 回 420 的次数（未知 comprehension-required 属性）。
};

/**
 * @brief 标准 TURN 服务端（Allocate/Refresh + 最小 Send/Data 数据面）。
 *
 * @details 已实现 CreatePermission 权限过滤与 ChannelBind/ChannelData 主路径：
 *          - 上行（client → peer）：Send indication 或 ChannelData，peer IP 必须
 *            在 allocation 的 permission 表中，否则静默丢弃并计
 *            `permission_denied_packets`；
 *          - 下行（peer → client）：relay socket 收到的包同样按 permission 表
 *            过滤；已绑定 channel 的 peer 用 ChannelData 帧回送，否则回 Data
 *            indication。
 *
 *          NONCE 是服务端 secret 签名的 `expiry:MAC` 文本：无状态校验，不需要
 *          nonce 表（避免「每 client 一个 nonce」的无界内存增长）。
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

    /// @brief 返回是否已启动。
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
     * @details 无论是否配置，客户端首包都不带凭据：先发无 M-I 的 Allocate，
     *          从 401 响应学习 REALM/NONCE 后才用同一 user/password 重发
     *          （最多 `allocate_attempts` 轮）。不能提前签名——coturn 4.6.1
     *          对「带 M-I 但缺 NONCE」的 Allocate 回 **400 Bad Request**
     *          （不是 438），提前签名会导致标准服务器互操作失败。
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
 * @brief 标准 TURN 客户端（Allocate/Refresh/CreatePermission/ChannelBind + 双数据面）。
 *
 * @details 控制面方法（`Allocate`/`Refresh`/`Release`/`CreatePermission`/
 *          `BindChannel`）内部用互斥量串行；数据面 `SendTo`/`RecvFrom` 与旧
 *          `RelayClient` 的约定一致：一个发送线程 + 一个接收线程可以并发，
 *          `SendTo` 之间必须串行。
 *
 *          数据面路径由本地 channel 映射决定：`BindChannel` 成功后 `SendTo`
 *          自动走 ChannelData，`RecvFrom` 自动解 4 B 头；未绑定时回落到
 *          Send/Data indication。permission 过期后服务端静默丢弃，客户端
 *          必须周期性重发 `CreatePermission`（服务端不通知）。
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
     * @return true：服务端成功响应；false：超时/401/438/437/441 等，按 `error` 处理。
     * @note 收到 437 时客户端会清空本地 allocated 状态（服务端 allocation
     *       已不存在，允许调用方重新 `Allocate()`）。
     */
    bool Refresh(std::uint32_t lifetime_seconds, std::string* error = nullptr);

    /// 尽力释放（等价于 `Refresh(0)`，失败忽略）；可重复调用。
    void Release();

    /// @brief 返回是否已分配中继地址。
    bool allocated() const noexcept;
    /// @brief 返回中继端点。
    Endpoint relayed_endpoint() const;
    /// @brief 返回映射端点。
    Endpoint mapped_endpoint() const;
    /// @brief 返回租约（秒）。
    std::uint32_t lifetime_seconds() const noexcept;

    /**
     * @brief 为 peer 安装 permission（CreatePermission，RFC 5766 §9）。
     * @param peer [in] 目标 peer；**授权粒度是 IP**，同 IP 其它端口一并允许。
     * @param error [out] 失败原因；可为 nullptr。
     * @return true：服务端返回 Success（M-I 校验通过）；
     *         false：401/438/400/437/441 或超时，按 `error` 处理。
     * @note 服务端 permission 默认 300 s 过期；客户端不做本地缓存，
     *       调用方应在周期性维护逻辑里重新调用（过期后会静默丢包）。
     */
    bool CreatePermission(const Endpoint& peer, std::string* error = nullptr);

    /**
     * @brief 为多个 peer 一次性安装 permission（同一请求携带多条属性）。
     * @param peers [in] 非空列表；空列表在客户端直接返回 false（不发请求）。
     * @param error [out] 失败原因；可为 nullptr。
     * @return 同单 peer 版本。
     */
    bool CreatePermission(const std::vector<Endpoint>& peers, std::string* error = nullptr);

    /**
     * @brief 绑定 CHANNEL-NUMBER ↔ peer（ChannelBind，RFC 5766 §11）。
     * @param channel [in] `0x4000–0x7FFF`；越界直接返回 false（不发请求）。
     * @param peer [in] 目标 peer；服务端会同时安装该 peer IP 的 permission。
     * @param error [out] 失败原因；可为 nullptr。
     * @return true：绑定成功，此后 `SendTo(peer, ...)` 自动走 ChannelData；
     *         false：400（channel 已绑其它 peer）/401/438/437/441/超时。
     * @note 一个 peer 只能绑定一个 channel；重复绑不同 channel 会覆盖旧映射。
     */
    bool BindChannel(std::uint16_t channel, const Endpoint& peer, std::string* error = nullptr);

    /// 查询 peer 当前绑定的 channel；未绑定时返回 nullopt。
    std::optional<std::uint16_t> ChannelForPeer(const Endpoint& peer) const;

    /**
     * @brief 通过 relay 向 peer 发送一个数据报。
     * @details peer 已 ChannelBind 时发 **ChannelData 帧**（4 B 头）；
     *          未绑定时发 Send indication（STUN 头 + XOR-PEER-ADDRESS + DATA）。
     * @return 是否交给传输层（不代表对端收到：服务端可能因 permission 丢弃）。
     */
    bool SendTo(const Endpoint& peer, const void* data, std::size_t length);

    /**
     * @brief 接收一个经中继转发的数据报（ChannelData 或 Data indication）。
     * @param peer [out] 非空时写入真实发送方端点：ChannelData 用本地映射还原，
     *        Data indication 用 XOR-PEER-ADDRESS；未知 channel 的帧被丢弃。
     * @param buffer [out] 载荷目标缓冲；`capacity == 0` 时只探测不拷贝。
     * @param capacity [in] 缓冲容量（字节）；载荷超过时返回 -1。
     * @param timeout [in] 最长等待；0 非阻塞，负值一直等。
     * @return `> 0` 字节数、`0` 超时、`< 0` 错误。
     */
    int RecvFrom(Endpoint* peer, void* buffer, std::size_t capacity,
                 std::chrono::milliseconds timeout);

    /// @brief 返回已发送报文数。
    std::uint64_t packets_sent() const noexcept;
    /// @brief 返回已接收报文数。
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
    /// 控制面事务期间读到的数据面包（数据面 RecvFrom 优先消费，保持到达顺序）。
    struct PendingDatagram {
        std::vector<std::uint8_t> bytes;
        Endpoint source;
    };
    /// 解码一个数据面报文：>0 载荷长度；-1 容量不足；-2 非数据面/应丢弃。
    int DecodeDataPlaneDatagram(const std::uint8_t* data, std::size_t length, Endpoint* peer,
                                void* buffer, std::size_t capacity);
    /// 消费控制面暂存的数据面包：0 队列空，>0 交付长度，<0 见 Decode 语义。
    int DeliverPendingData(Endpoint* peer, void* buffer, std::size_t capacity);
    /// 把控制面事务读到的数据面包入队（有界，队满丢最旧）。
    void QueuePendingData(const Endpoint& source, const std::uint8_t* data,
                          std::size_t length);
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
    /// 控制面事务专用接收缓冲：与 `m_recv_buffer` 隔离（P1-2）。
    std::vector<std::uint8_t> m_control_buffer;
    /// 读端互斥：同一时刻只允许一个线程调用 transport->RecvFrom。
    std::mutex m_read_mutex;
    /// true 表示控制面正在独占读端；数据面在此期间暂停读 socket。
    std::atomic<bool> m_control_reading{false};
    /// 写端互斥：SendTo 与 Transact 的请求发送串行。
    std::mutex m_send_mutex;
    /// 控制面事务期间读到的数据面包（保持到达顺序，有界）。
    std::mutex m_pending_mutex;
    std::deque<PendingDatagram> m_pending_data;
    /// channel 映射（ChannelBind 成功后写入；数据面 SendTo/RecvFrom 只读）。
    mutable std::mutex m_channels_mutex;
    std::unordered_map<std::uint16_t, Endpoint> m_channels;
    std::unordered_map<Endpoint, std::uint16_t, EndpointHash> m_peer_channels;
    std::atomic<std::uint64_t> m_packets_sent{0};
    std::atomic<std::uint64_t> m_packets_received{0};
};

}  // namespace go2cpp::p2p
