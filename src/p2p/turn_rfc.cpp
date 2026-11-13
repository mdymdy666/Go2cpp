/**
 * @file turn_rfc.cpp
 * @brief 标准 TURN（RFC 5766 / RFC 8656）Allocate/Refresh 路径与最小数据面实现。
 * @details 复用面：
 *          - STUN 编解码/地址属性/ERROR-CODE：`stun_message.cpp`（G3）；
 *          - MESSAGE-INTEGRITY（HMAC-SHA1）与 FINGERPRINT：同文件，本实现只调用
 *            既有 `EncodeStunMessage()` / `VerifyMessageIntegrity()`，不改其语义；
 *          - MD5（long-term key）：`hash` 模块的 `Md5::Digest`（零外部依赖）；
 *          - 单线程 poll 服务端骨架：与 `turn_server.cpp` 同形态（独立 TU，
 *            不共享 Impl，避免两条线格式互相污染）。
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include "go2cpp/p2p/turn_rfc.hpp"

#include "go2cpp/hash/hash.hpp"
#include "go2cpp/hash/md5.hpp"
#include "go2cpp/p2p/random.hpp"
#include "go2cpp/platform/last_error.hpp"     // LastSocketErrorCode / LastErrorMessage
#include "go2cpp/platform/net_types.hpp"      // pollfd/iovec（Windows 替身）
#include "go2cpp/platform/socket_compat.hpp"  // CreateSocket / SetSocketOptionInt

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

namespace go2cpp::p2p {
namespace {

using Clock = std::chrono::steady_clock;

/// 控制面 poll 超时：决定 allocation 过期检查的粒度（100 ms）。
constexpr int kPollTimeoutMs = 100;
/// 单个 UDP 数据报上限（含 STUN 头）。
constexpr std::size_t kMaxDatagramBytes = 65536;

std::string SocketErrorText(const std::string& what, int error_number) {
    return what + " 失败: " + platform::LastErrorMessage(error_number);
}

/**
 * @brief 创建一个绑定到 `endpoint` 的 UDP socket 并回读实际端点。
 * @param endpoint [in] 绑定地址；不可为无效端点（调用方保证）。
 * @param receive_buffer_bytes [in] 收发缓冲区请求值；0 表示保持内核默认。
 * @param fd [out] 成功时写入 socket 句柄；失败时保持 -1。
 * @param actual [out] 成功时写入 `getsockname` 的端点；失败时保持不变。
 * @param error [out] 失败原因；可为 nullptr。
 * @return true 表示 fd/actual 均可使用；false 时 fd 已关闭。
 *
 * ## 并发/失败语义
 * - 只在服务端线程或 Start() 调用；不共享状态；
 * - 失败时不会泄漏 fd（内部已 CloseSocket）。
 */
bool BindUdpSocket(const Endpoint& endpoint, std::size_t receive_buffer_bytes, int* fd,
                   Endpoint* actual, std::string* error) {
    if (!endpoint.valid()) {
        if (error != nullptr) {
            *error = "TURN 服务器绑定端点为无效地址";
        }
        return false;
    }
    const int socket_fd = static_cast<int>(
        platform::CreateSocket(endpoint.family(), SOCK_DGRAM, 0));
    if (socket_fd < 0) {
        if (error != nullptr) {
            *error = SocketErrorText("socket", platform::LastSocketErrorCode());
        }
        return false;
    }
    if (receive_buffer_bytes > 0) {
        const int bytes = static_cast<int>(std::min<std::size_t>(
            receive_buffer_bytes, static_cast<std::size_t>(1U << 30U)));
        (void)platform::SetSocketOptionInt(static_cast<SocketHandle>(socket_fd), SOL_SOCKET,
                                           SO_RCVBUF, bytes);
        (void)platform::SetSocketOptionInt(static_cast<SocketHandle>(socket_fd), SOL_SOCKET,
                                           SO_SNDBUF, bytes);
    }
    if (::bind(socket_fd, endpoint.sockaddr_ptr(), endpoint.sockaddr_length()) != 0) {
        const int saved = platform::LastSocketErrorCode();
        platform::CloseSocket(static_cast<SocketHandle>(socket_fd));
        if (error != nullptr) {
            *error = SocketErrorText("bind " + endpoint.ToString(), saved);
        }
        return false;
    }
    sockaddr_storage local{};
    socklen_t local_length = sizeof(local);
    if (::getsockname(socket_fd, reinterpret_cast<sockaddr*>(&local), &local_length) != 0) {
        const int saved = platform::LastSocketErrorCode();
        platform::CloseSocket(static_cast<SocketHandle>(socket_fd));
        if (error != nullptr) {
            *error = SocketErrorText("getsockname", saved);
        }
        return false;
    }
    *fd = socket_fd;
    *actual = Endpoint::FromSockaddr(reinterpret_cast<const sockaddr*>(&local), local_length);
    return true;
}

/// 追加 ERROR-CODE 属性（RFC 5389 §15.6：2 字节保留 + class + number + 原因短语）。
void AddErrorCode(StunMessage* message, std::uint16_t code, std::string_view reason) {
    std::vector<std::uint8_t> value = {
        0, 0, static_cast<std::uint8_t>((code / 100U) & 0x07U),
        static_cast<std::uint8_t>(code % 100U)};
    value.insert(value.end(), reason.begin(), reason.end());
    (void)message->AddAttribute(kStunAttributeErrorCode, value.data(), value.size());
}

/// 读视图里的字符串属性；不存在时返回空视图（调用方用 empty() 区分）。
std::string_view AttributeText(const StunMessageView& view, std::uint16_t type) {
    StunAttributeView attribute;
    if (!view.find(type, &attribute) || attribute.value == nullptr) {
        return {};
    }
    return std::string_view(reinterpret_cast<const char*>(attribute.value), attribute.length);
}

/// 把视图里的事务 ID 拷贝成构造响应需要的 12 字节数组。
std::array<std::uint8_t, kStunTransactionIdSize> CopyTransactionId(const StunMessageView& view) {
    std::array<std::uint8_t, kStunTransactionIdSize> transaction_id{};
    const std::uint8_t* source = view.transaction_id();
    if (source != nullptr) {
        std::memcpy(transaction_id.data(), source, transaction_id.size());
    }
    return transaction_id;
}

/// 生成一个 32 字符十六进制 NONCE（16 字节随机熵）。
std::string MakeNonceText() {
    std::array<std::uint8_t, 16> bytes{};
    SecureRandomBytes(bytes.data(), bytes.size());
    static constexpr char kHex[] = "0123456789abcdef";
    std::string text(bytes.size() * 2U, '0');
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        text[index * 2U] = kHex[bytes[index] >> 4U];
        text[index * 2U + 1U] = kHex[bytes[index] & 0x0FU];
    }
    return text;
}

/// 16 字节二进制 key → 可传给 string_view 接口的字符串（保留 NUL 字节）。
std::string KeyToText(const TurnLongTermKey& key) {
    return std::string(reinterpret_cast<const char*>(key.data()), key.size());
}

}  // namespace

std::array<std::uint8_t, kStunTransactionIdSize> MakeTurnTransactionId() {
    std::array<std::uint8_t, kStunTransactionIdSize> transaction_id{};
    SecureRandomBytes(transaction_id.data(), transaction_id.size());
    return transaction_id;
}

TurnLongTermKey ComputeTurnLongTermKey(std::string_view username, std::string_view realm,
                                       std::string_view password) {
    // step1: 拼 MD5 输入 "username:realm:password"（RFC 5389 §15.4），
    //        不做转义：三者都按原始字节拼接（与 coturn 的 -a 行为一致）。
    std::string material;
    material.reserve(username.size() + realm.size() + password.size() + 2U);
    material.append(username);
    material.push_back(':');
    material.append(realm);
    material.push_back(':');
    material.append(password);
    // step2: 直接复用 hash 模块的 MD5（零外部依赖，已在 hash 测试中与 Python
    //        hashlib 对拍），不在这里自建摘要。
    return hash::Md5::Digest(hash::AsBytes(std::string_view(material)));
}

std::vector<std::uint8_t> EncodeTurnAllocateRequest(
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
    std::string_view username, std::string_view realm, std::string_view nonce,
    std::uint8_t transport, std::uint32_t lifetime_seconds, std::string_view integrity_key,
    std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    StunMessage message;
    message.method = kTurnMethodAllocate;
    message.klass = StunClass::kRequest;
    message.transaction_id = transaction_id;
    if (!username.empty() && !message.AddString(kStunAttributeUsername, username)) {
        if (error != nullptr) {
            *error = "写入 USERNAME 失败";
        }
        return {};
    }
    if (!realm.empty() && !message.AddString(kStunAttributeRealm, realm)) {
        if (error != nullptr) {
            *error = "写入 REALM 失败";
        }
        return {};
    }
    if (!nonce.empty() && !message.AddString(kStunAttributeNonce, nonce)) {
        if (error != nullptr) {
            *error = "写入 NONCE 失败";
        }
        return {};
    }
    const std::uint8_t transport_value[4] = {transport, 0, 0, 0};
    if (!message.AddAttribute(kStunAttributeRequestedTransport, transport_value, sizeof(transport_value))) {
        if (error != nullptr) {
            *error = "写入 REQUESTED-TRANSPORT 失败";
        }
        return {};
    }
    if (!message.AddU32(kStunAttributeLifetime, lifetime_seconds)) {
        if (error != nullptr) {
            *error = "写入 LIFETIME 失败";
        }
        return {};
    }
    if (integrity_key.empty()) {
        return SerializeStunMessage(message, error);
    }
    return EncodeStunMessage(message, integrity_key, false, error);
}

std::vector<std::uint8_t> EncodeTurnRefreshRequest(
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
    std::string_view username, std::string_view realm, std::string_view nonce,
    std::uint32_t lifetime_seconds, std::string_view integrity_key, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    StunMessage message;
    message.method = kTurnMethodRefresh;
    message.klass = StunClass::kRequest;
    message.transaction_id = transaction_id;
    if (!username.empty() && !message.AddString(kStunAttributeUsername, username)) {
        if (error != nullptr) {
            *error = "写入 USERNAME 失败";
        }
        return {};
    }
    if (!realm.empty() && !message.AddString(kStunAttributeRealm, realm)) {
        if (error != nullptr) {
            *error = "写入 REALM 失败";
        }
        return {};
    }
    if (!nonce.empty() && !message.AddString(kStunAttributeNonce, nonce)) {
        if (error != nullptr) {
            *error = "写入 NONCE 失败";
        }
        return {};
    }
    if (!message.AddU32(kStunAttributeLifetime, lifetime_seconds)) {
        if (error != nullptr) {
            *error = "写入 LIFETIME 失败";
        }
        return {};
    }
    if (integrity_key.empty()) {
        return SerializeStunMessage(message, error);
    }
    return EncodeStunMessage(message, integrity_key, false, error);
}

std::vector<std::uint8_t> EncodeTurnSendIndication(
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id, const Endpoint& peer,
    const void* payload, std::size_t length, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (!peer.valid()) {
        if (error != nullptr) {
            *error = "Send indication 的 peer 端点无效";
        }
        return {};
    }
    if (length > 0 && payload == nullptr) {
        if (error != nullptr) {
            *error = "Send indication 的载荷非空但指针为空";
        }
        return {};
    }
    StunMessage message;
    message.method = kTurnMethodSend;
    message.klass = StunClass::kIndication;
    message.transaction_id = transaction_id;
    if (!message.AddAddress(kStunAttributeXorPeerAddress, peer, true)) {
        if (error != nullptr) {
            *error = "写入 XOR-PEER-ADDRESS 失败";
        }
        return {};
    }
    if (!message.AddAttribute(kStunAttributeData, payload, length)) {
        if (error != nullptr) {
            *error = "写入 DATA 失败（载荷超过 65535 字节）";
        }
        return {};
    }
    // indication 没有响应，RFC 5766 §11 不要求 MESSAGE-INTEGRITY；
    // 这里保持无签名，避免数据面每包多做一次 HMAC。
    return SerializeStunMessage(message, error);
}

// ---------------------------------------------------------------------------
// TurnServer
// ---------------------------------------------------------------------------

class TurnServer::Impl {
public:
    explicit Impl(TurnServerConfig config) : m_config(std::move(config)) {}

    ~Impl() { Stop(); }

    bool Start(std::string* error) {
        if (m_started) {
            return true;
        }
        // step1: 配置自检——lifetime 关系与 advertised 地址是运行期最贵的错误，
        //        必须在起线程前拒绝（否则表现为「分配成功但客户端不可达」）。
        if (!m_config.bind_endpoint.valid()) {
            if (error != nullptr) {
                *error = "TURN 服务器 bind_endpoint 无效";
            }
            return false;
        }
        if (m_config.default_lifetime_seconds == 0 ||
            m_config.default_lifetime_seconds > m_config.max_lifetime_seconds) {
            if (error != nullptr) {
                *error = "default_lifetime_seconds 必须在 [1, max_lifetime_seconds] 内";
            }
            return false;
        }
        if (m_config.max_lifetime_seconds > 86400U) {
            if (error != nullptr) {
                *error = "max_lifetime_seconds 不能超过 86400（1 天）";
            }
            return false;
        }
        // step2: 绑定控制面 socket；relay socket 在 Allocate 时按同一地址族绑定。
        if (!BindUdpSocket(m_config.bind_endpoint, m_config.receive_buffer_bytes, &m_listen_fd,
                           &m_listen_endpoint, error)) {
            return false;
        }
        // step3: 决定通告 IP（relay 端口由内核分配，这里只固定 IP）。
        if (m_config.advertised_address.valid()) {
            m_advertised_ip = m_config.advertised_address;
        } else if (!m_listen_endpoint.IsUnspecified()) {
            m_advertised_ip = m_listen_endpoint;
        } else {
            if (error != nullptr) {
                *error = "监听 0.0.0.0/:: 时必须配置 TurnServerConfig::advertised_address";
            }
            platform::CloseSocket(static_cast<SocketHandle>(m_listen_fd));
            m_listen_fd = -1;
            return false;
        }
        if (m_advertised_ip.family() != m_listen_endpoint.family()) {
            if (error != nullptr) {
                *error = "advertised_address 与监听地址的地址族不一致";
            }
            platform::CloseSocket(static_cast<SocketHandle>(m_listen_fd));
            m_listen_fd = -1;
            return false;
        }
        // step4: 起 poll 线程；之后所有 socket 都由它独占。
        m_stop.store(false);
        m_started = true;
        m_thread = std::thread([this]() { Run(); });
        return true;
    }

    void Stop() {
        if (!m_started) {
            return;
        }
        m_stop.store(true);
        if (m_thread.joinable()) {
            m_thread.join();
        }
        for (auto& entry : m_allocations) {
            if (entry.second.fd >= 0) {
                platform::CloseSocket(static_cast<SocketHandle>(entry.second.fd));
            }
        }
        m_allocations.clear();
        m_fd_to_client.clear();
        if (m_listen_fd >= 0) {
            platform::CloseSocket(static_cast<SocketHandle>(m_listen_fd));
            m_listen_fd = -1;
        }
        m_allocation_count.store(0);
        m_started = false;
    }

    bool started() const noexcept { return m_started; }

    Endpoint listen_endpoint() const { return m_listen_endpoint; }

    std::size_t allocation_count() const { return m_allocation_count.load(); }

    TurnServerStats stats() const {
        TurnServerStats result;
        result.requests_received = m_requests_received.load();
        result.responses_sent = m_responses_sent.load();
        result.allocations_created = m_allocations_created.load();
        result.allocations_expired = m_allocations_expired.load();
        result.allocations_released = m_allocations_released.load();
        result.unauthorized_requests = m_unauthorized_requests.load();
        result.allocation_mismatches = m_allocation_mismatches.load();
        result.unsupported_transport_requests = m_unsupported_transport_requests.load();
        result.bad_requests = m_bad_requests.load();
        result.packets_client_to_peer = m_packets_client_to_peer.load();
        result.packets_peer_to_client = m_packets_peer_to_client.load();
        result.bytes_client_to_peer = m_bytes_client_to_peer.load();
        result.bytes_peer_to_client = m_bytes_peer_to_client.load();
        result.dropped_packets = m_dropped_packets.load();
        return result;
    }

private:
    /// 权限表条目（RFC 5766 §9 的 IP 粒度）；本轮**只预留字段，不填充**。
    struct Permission {
        std::array<std::uint8_t, 16> peer_ip{};
        Clock::time_point expires{};
    };

    struct Allocation {
        Endpoint client;
        Endpoint relay;
        int fd = -1;
        Clock::time_point expires{};
        std::uint32_t lifetime_seconds = 0;
        std::string username;
        /// 本轮恒空：CreatePermission/权限过滤在下一轮实现。
        std::vector<Permission> permissions;
    };

    enum class AuthStatus {
        kOk,
        kMissingIntegrity,
        kUnknownCredential,
        kBadIntegrity,
    };

    struct AuthContext {
        std::string username;
        std::string key;  ///< 16 字节 MD5 密钥（二进制，保留 NUL）。
    };

    /// poll 主循环：控制面 + 全部 relay socket 多路复用，100 ms 一次过期检查。
    void Run() {
        while (!m_stop.load()) {
            std::vector<pollfd> descriptors;
            std::vector<int> owners;
            descriptors.push_back(pollfd{static_cast<SocketHandle>(m_listen_fd), POLLIN, 0});
            owners.push_back(-1);
            for (const auto& entry : m_allocations) {
                descriptors.push_back(pollfd{static_cast<SocketHandle>(entry.second.fd), POLLIN, 0});
                owners.push_back(entry.second.fd);
            }
            const int ready = ::poll(descriptors.data(),
                                     static_cast<nfds_t>(descriptors.size()), kPollTimeoutMs);
            if (ready > 0) {
                for (std::size_t index = 0; index < descriptors.size(); ++index) {
                    if ((descriptors[index].revents & POLLIN) == 0) {
                        continue;
                    }
                    if (owners[index] < 0) {
                        HandleControl();
                    } else {
                        HandleRelay(descriptors[index].fd);
                    }
                }
            }
            ExpireAllocations();
        }
    }

    /**
     * @brief 处理一个控制面数据报：解析 STUN → 按 method/class 分派。
     *
     * ## 定位
     * 服务端唯一收包入口。解析失败只计 dropped（绝不回包，避免把畸形流量
     * 反射成放大器）；未知方法只在 CreatePermission/ChannelBind 上回 400，
     * 其余静默丢弃。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用，独占 m_allocations/m_fd_to_client；
     * - 所有分支都不得抛出（socket 错误只计统计）。
     */
    void HandleControl() {
        std::uint8_t buffer[kMaxDatagramBytes];
        sockaddr_storage address{};
        socklen_t address_length = sizeof(address);
        const ssize_t received = platform::RecvFrom(
            static_cast<SocketHandle>(m_listen_fd), buffer, sizeof(buffer), 0,
            reinterpret_cast<sockaddr*>(&address), &address_length);
        if (received <= 0) {
            return;
        }
        const Endpoint client =
            Endpoint::FromSockaddr(reinterpret_cast<const sockaddr*>(&address), address_length);
        if (!client.valid()) {
            ++m_dropped_packets;
            return;
        }
        // step1: 零拷贝视图解析；非 STUN / 截断包直接丢弃。
        const auto view = ParseStunMessageView(buffer, static_cast<std::size_t>(received));
        if (!view) {
            ++m_dropped_packets;
            return;
        }
        ++m_requests_received;
        const std::uint16_t method = view->method();
        // step2: 按方法分派。请求类必须是 Request，数据面必须是 Indication。
        if (method == kTurnMethodAllocate && view->klass() == StunClass::kRequest) {
            HandleAllocate(client, *view, buffer, static_cast<std::size_t>(received));
            return;
        }
        if (method == kTurnMethodRefresh && view->klass() == StunClass::kRequest) {
            HandleRefresh(client, *view, buffer, static_cast<std::size_t>(received));
            return;
        }
        if (method == kTurnMethodSend && view->klass() == StunClass::kIndication) {
            HandleSend(client, *view);
            return;
        }
        // step3: 明确「本轮未实现」的方法回 400，让客户端能区分「服务器不支持」
        //        与「网络丢包」；其余未知流量静默丢弃。
        if (method == kTurnMethodCreatePermission || method == kTurnMethodChannelBind) {
            ++m_bad_requests;
            SendError(client, method, CopyTransactionId(*view), kTurnErrorBadRequest,
                      "Bad Request");
            return;
        }
        ++m_dropped_packets;
    }

    /**
     * @brief 鉴权一个请求：定位 M-I、比对 user/realm、校验 HMAC-SHA1。
     * @param view [in] 请求的零拷贝视图。
     * @param raw [in] 原始线格式（`VerifyMessageIntegrity` 需要头部与长度字段）。
     * @param length [in] 原始字节数。
     * @param context [out] 成功时写入 username 与 16 字节 key；失败时未定义。
     * @return `kOk` 表示通过；其余值都映射到 401（不区分具体失败原因，避免
     *         向攻击者泄露「用户名存在/不存在」）。
     *
     * ## 定位
     * 鉴权唯一判定点。**顺序很重要**：必须在读 REQUESTED-TRANSPORT /
     * 查 allocation 之前完成，否则未鉴权请求能得到 437/442 等信息。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用；只读配置与视图；
     * - 失败时 `context` 不写，调用方必须回 401 并计数。
     */
    AuthStatus Authenticate(const StunMessageView& view, const std::uint8_t* raw,
                            std::size_t length, AuthContext* context) {
        // step1: 没有 M-I 的请求一律 401（本轮不做匿名中继）。
        StunAttributeView integrity;
        if (!view.find(kStunAttributeMessageIntegrity, &integrity) ||
            integrity.length != kStunMessageIntegritySize) {
            return AuthStatus::kMissingIntegrity;
        }
        // step2: USERNAME/REALM 必须存在；缺任何一个都按「未鉴权」处理。
        const std::string_view username = AttributeText(view, kStunAttributeUsername);
        const std::string_view realm = AttributeText(view, kStunAttributeRealm);
        if (username.empty() || realm.empty()) {
            return AuthStatus::kMissingIntegrity;
        }
        // step3: 本轮只支持单用户；未配置凭据时任何请求都 401。
        if (m_config.username.empty() || m_config.password.empty()) {
            return AuthStatus::kUnknownCredential;
        }
        if (username != m_config.username || realm != m_config.realm) {
            return AuthStatus::kUnknownCredential;
        }
        // step4: 用已知 password 派生 key 并校验 HMAC（常量时间比较在 stun 层）。
        const TurnLongTermKey key = ComputeTurnLongTermKey(username, realm, m_config.password);
        std::string key_text = KeyToText(key);
        if (!VerifyMessageIntegrity(raw, length, key_text)) {
            return AuthStatus::kBadIntegrity;
        }
        context->username.assign(username);
        context->key = std::move(key_text);
        return AuthStatus::kOk;
    }

    /// 把请求的 lifetime 请求值收敛到 [1, max_lifetime]；0 表示「用默认值」。
    std::uint32_t GrantedLifetime(std::uint32_t requested) const {
        std::uint32_t value =
            requested == 0 ? m_config.default_lifetime_seconds : requested;
        value = std::max<std::uint32_t>(value, 1);
        value = std::min(value, m_config.max_lifetime_seconds);
        return value;
    }

    /**
     * @brief 处理 Allocate 请求（RFC 5766 §6.1/§6.2）。
     *
     * ## 定位
     * 唯一创建 allocation 的路径。错误优先级：401（无鉴权）→ 400（缺
     * REQUESTED-TRANSPORT）→ 442（非 UDP）→ 437（已有 allocation）→
     * 508（配额/绑定失败）。
     *
     * ## 步骤
     * step1. 鉴权；失败回 401 + REALM/NONCE，绝不创建 allocation；
     * step2. 校验 REQUESTED-TRANSPORT 存在且长度 4；缺失回 400；
     * step3. 只接受 UDP(17)；其它协议回 442（TCP 走 RFC 6062，不在本轮）；
     * step4. 同一 client 已有 allocation → 437（标准 TURN 语义，不能幂等返回）；
     * step5. 配额检查后绑定 relay socket；绑定失败回 508；
     * step6. 记录 allocation 并回 Success（XOR-RELAYED-ADDRESS /
     *        XOR-MAPPED-ADDRESS / LIFETIME / SOFTWARE + M-I）。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用；失败路径不会留下半创建的 allocation 或 fd；
     * - 响应必须带与请求一致的 12 字节事务 ID（客户端按它配对，否则超时）。
     */
    void HandleAllocate(const Endpoint& client, const StunMessageView& view,
                        const std::uint8_t* raw, std::size_t length) {
        const auto transaction_id = CopyTransactionId(view);
        // step1: 鉴权优先；无 M-I / 凭据不符都回 401。
        AuthContext auth;
        if (Authenticate(view, raw, length, &auth) != AuthStatus::kOk) {
            SendUnauthorized(client, kTurnMethodAllocate, transaction_id);
            return;
        }
        // step2: REQUESTED-TRANSPORT 必须存在且恰好 4 字节。
        StunAttributeView transport;
        if (!view.find(kStunAttributeRequestedTransport, &transport) || transport.length != 4) {
            ++m_bad_requests;
            SendError(client, kTurnMethodAllocate, transaction_id, kTurnErrorBadRequest,
                      "Bad Request", auth.key);
            return;
        }
        // step3: 只支持 UDP；TCP(6) 必须回 442，而不是静默分配 UDP relay。
        if (transport.value[0] != kTurnTransportUdp) {
            ++m_unsupported_transport_requests;
            SendError(client, kTurnMethodAllocate, transaction_id,
                      kTurnErrorUnsupportedTransport, "Unsupported Transport Protocol",
                      auth.key);
            return;
        }
        // step4: 已有 allocation → 437（客户端据此判断「同一 5 元组重复申请」）。
        if (m_allocations.find(client) != m_allocations.end()) {
            ++m_allocation_mismatches;
            SendError(client, kTurnMethodAllocate, transaction_id,
                      kTurnErrorAllocationMismatch, "Allocation Mismatch", auth.key);
            return;
        }
        // step5: 配额与 relay socket。
        if (m_allocations.size() >= m_config.max_allocations) {
            SendError(client, kTurnMethodAllocate, transaction_id,
                      kTurnErrorInsufficientCapacity, "Insufficient Capacity", auth.key);
            return;
        }
        int relay_fd = -1;
        Endpoint relay_local;
        std::string bind_error;
        if (!BindUdpSocket(m_listen_endpoint.WithPort(0), m_config.receive_buffer_bytes, &relay_fd,
                           &relay_local, &bind_error)) {
            SendError(client, kTurnMethodAllocate, transaction_id,
                      kTurnErrorInsufficientCapacity, "Insufficient Capacity", auth.key);
            return;
        }
        const Endpoint relayed = m_advertised_ip.WithPort(relay_local.port());
        const std::uint32_t requested =
            view.GetU32(kStunAttributeLifetime).value_or(m_config.default_lifetime_seconds);
        const std::uint32_t granted = GrantedLifetime(requested);
        // step6: 落状态。permissions 本轮留空（权限过滤下一轮）。
        Allocation allocation;
        allocation.client = client;
        allocation.relay = relayed;
        allocation.fd = relay_fd;
        allocation.expires = Clock::now() + std::chrono::seconds(granted);
        allocation.lifetime_seconds = granted;
        allocation.username = auth.username;
        auto inserted = m_allocations.emplace(client, std::move(allocation));
        (void)inserted;
        m_fd_to_client[relay_fd] = client;
        m_allocation_count.store(m_allocations.size());
        ++m_allocations_created;
        StunMessage response;
        response.method = kTurnMethodAllocate;
        response.klass = StunClass::kSuccessResponse;
        response.transaction_id = transaction_id;
        (void)response.AddAddress(kStunAttributeXorRelayedAddress, relayed, true);
        (void)response.AddAddress(kStunAttributeXorMappedAddress, client, true);
        (void)response.AddU32(kStunAttributeLifetime, granted);
        (void)response.AddString(kStunAttributeSoftware, m_config.software);
        SendMessage(client, response, auth.key);
    }

    /**
     * @brief 处理 Refresh 请求（RFC 5766 §7.1/§7.2）：续期或立即释放。
     *
     * ## 定位
     * allocation 生命周期的唯一延长/提前结束点。LIFETIME=0 是标准 TURN 的
     * 「释放」语义（旧 G2TR 的 Release 私有方法在标准协议里不存在）。
     *
     * ## 步骤
     * step1. 鉴权失败 → 401；
     * step2. allocation 不存在 → 437（客户端据此复位本地状态）；
     * step3. LIFETIME 缺省用默认值；=0 关闭 relay socket、删表、回 LIFETIME=0；
     * step4. 否则收敛到 [1, max]、更新 expires，回授予值。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用；删除 allocation 时同步清 m_fd_to_client；
     * - 授予值可能小于请求值（被 max_lifetime 截断），响应里必须是实际值。
     */
    void HandleRefresh(const Endpoint& client, const StunMessageView& view,
                       const std::uint8_t* raw, std::size_t length) {
        const auto transaction_id = CopyTransactionId(view);
        AuthContext auth;
        if (Authenticate(view, raw, length, &auth) != AuthStatus::kOk) {
            SendUnauthorized(client, kTurnMethodRefresh, transaction_id);
            return;
        }
        auto existing = m_allocations.find(client);
        if (existing == m_allocations.end()) {
            ++m_allocation_mismatches;
            SendError(client, kTurnMethodRefresh, transaction_id, kTurnErrorAllocationMismatch,
                      "Allocation Mismatch", auth.key);
            return;
        }
        const std::uint32_t requested =
            view.GetU32(kStunAttributeLifetime).value_or(m_config.default_lifetime_seconds);
        StunMessage response;
        response.method = kTurnMethodRefresh;
        response.klass = StunClass::kSuccessResponse;
        response.transaction_id = transaction_id;
        if (requested == 0) {
            // 先释放再回包：客户端收到 Success 时服务端状态已经一致
            // （否则调用方紧接着读 allocation_count 会看到 1，属于误报）。
            ReleaseAllocation(existing);
            ++m_allocations_released;
            (void)response.AddU32(kStunAttributeLifetime, 0);
            (void)response.AddString(kStunAttributeSoftware, m_config.software);
            SendMessage(client, response, auth.key);
            return;
        }
        const std::uint32_t granted = GrantedLifetime(requested);
        existing->second.lifetime_seconds = granted;
        existing->second.expires = Clock::now() + std::chrono::seconds(granted);
        (void)response.AddU32(kStunAttributeLifetime, granted);
        (void)response.AddString(kStunAttributeSoftware, m_config.software);
        SendMessage(client, response, auth.key);
    }

    /**
     * @brief 处理 Send indication：从 allocation 的 relay socket 转发一个数据报。
     *
     * @details **本轮不做权限检查**（permissions 恒空）：只要 client 有
     *          allocation 就转发。indication 没有响应，失败只计 dropped。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用；`data.value` 指向接收缓冲，sendto 前一直有效；
     * - client 无 allocation / peer 非法 / DATA 缺失 → 静默丢弃（不回错误）。
     */
    void HandleSend(const Endpoint& client, const StunMessageView& view) {
        auto existing = m_allocations.find(client);
        if (existing == m_allocations.end()) {
            ++m_dropped_packets;
            return;
        }
        StunAttributeView data;
        if (!view.find(kStunAttributeData, &data)) {
            ++m_dropped_packets;
            return;
        }
        const auto peer = view.GetAddress(kStunAttributeXorPeerAddress, true);
        if (!peer.has_value() || !peer->valid()) {
            ++m_dropped_packets;
            return;
        }
        const std::size_t payload_length = data.length;
        const ssize_t sent = platform::SendTo(
            static_cast<SocketHandle>(existing->second.fd), data.value, payload_length, 0,
            peer->sockaddr_ptr(), peer->sockaddr_length());
        if (sent == static_cast<ssize_t>(payload_length)) {
            ++m_packets_client_to_peer;
            m_bytes_client_to_peer.fetch_add(payload_length);
        } else {
            ++m_dropped_packets;
        }
    }

    /**
     * @brief relay socket 收到 peer 包 → 包成 Data indication 发回 client。
     *
     * ## 定位
     * 数据面唯一上行路径（无 ChannelBind 时的降级路径）。每包多一个 STUN
     * 头 + XOR-PEER-ADDRESS + DATA 属性（约 36 字节），ChannelData 落地后
     * 主路径改走 4 字节头。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用；`recv` 缓冲是栈上 64KB（线程栈足够）；
     * - fd 找不到 owner（刚被释放/过期）→ 直接返回，不崩溃。
     */
    void HandleRelay(int relay_fd) {
        auto owner = m_fd_to_client.find(relay_fd);
        if (owner == m_fd_to_client.end()) {
            return;
        }
        const Endpoint client = owner->second;
        std::uint8_t buffer[kMaxDatagramBytes];
        sockaddr_storage address{};
        socklen_t address_length = sizeof(address);
        const ssize_t received = platform::RecvFrom(
            static_cast<SocketHandle>(relay_fd), buffer, sizeof(buffer), 0,
            reinterpret_cast<sockaddr*>(&address), &address_length);
        if (received <= 0) {
            return;
        }
        const Endpoint peer =
            Endpoint::FromSockaddr(reinterpret_cast<const sockaddr*>(&address), address_length);
        if (!peer.valid()) {
            return;
        }
        StunMessage indication;
        indication.method = kTurnMethodData;
        indication.klass = StunClass::kIndication;
        indication.transaction_id = MakeTurnTransactionId();
        (void)indication.AddAddress(kStunAttributeXorPeerAddress, peer, true);
        (void)indication.AddAttribute(kStunAttributeData, buffer,
                                      static_cast<std::size_t>(received));
        // 同样是「先记账、后发包」：客户端收到 Data indication 时统计已就绪。
        ++m_packets_peer_to_client;
        m_bytes_peer_to_client.fetch_add(static_cast<std::uint64_t>(received));
        SendMessage(client, indication, {});
    }

    void SendUnauthorized(const Endpoint& client, std::uint16_t method,
                          const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id) {
        StunMessage message;
        message.method = method;
        message.klass = StunClass::kErrorResponse;
        message.transaction_id = transaction_id;
        AddErrorCode(&message, kTurnErrorUnauthorized, "Unauthorized");
        (void)message.AddString(kStunAttributeRealm, m_config.realm);
        (void)message.AddString(kStunAttributeNonce, MakeNonceText());
        (void)message.AddString(kStunAttributeSoftware, m_config.software);
        // 401 不带 M-I：此刻「客户端身份」尚未被证实，用哪个 key 签名都不可信。
        // 计数先于发送：客户端收到 401 后立即读 stats 时不应看到旧值。
        ++m_unauthorized_requests;
        SendMessage(client, message, {});
    }

    void SendError(const Endpoint& client, std::uint16_t method,
                   const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
                   std::uint16_t code, std::string_view reason, std::string_view key = {}) {
        StunMessage message;
        message.method = method;
        message.klass = StunClass::kErrorResponse;
        message.transaction_id = transaction_id;
        AddErrorCode(&message, code, reason);
        (void)message.AddString(kStunAttributeSoftware, m_config.software);
        SendMessage(client, message, key);
    }

    /// 序列化并单次 sendto；`key` 非空时追加 M-I（请求已被鉴权）。
    void SendMessage(const Endpoint& to, const StunMessage& message, std::string_view key) {
        std::string encode_error;
        std::vector<std::uint8_t> wire;
        if (key.empty()) {
            wire = SerializeStunMessage(message, &encode_error);
        } else {
            wire = EncodeStunMessage(message, key, false, &encode_error);
        }
        if (wire.empty()) {
            ++m_dropped_packets;
            return;
        }
        const ssize_t sent = platform::SendTo(
            static_cast<SocketHandle>(m_listen_fd), wire.data(), wire.size(), 0,
            to.sockaddr_ptr(), to.sockaddr_length());
        if (sent == static_cast<ssize_t>(wire.size())) {
            ++m_responses_sent;
        } else {
            ++m_dropped_packets;
        }
    }

    void ReleaseAllocation(std::unordered_map<Endpoint, Allocation, EndpointHash>::iterator entry) {
        if (entry->second.fd >= 0) {
            platform::CloseSocket(static_cast<SocketHandle>(entry->second.fd));
            m_fd_to_client.erase(entry->second.fd);
        }
        m_allocations.erase(entry);
        m_allocation_count.store(m_allocations.size());
    }

    /// 每轮 poll 后回收到期 allocation（关 fd + 清表 + 计数）。
    void ExpireAllocations() {
        const Clock::time_point now = Clock::now();
        for (auto entry = m_allocations.begin(); entry != m_allocations.end();) {
            if (now >= entry->second.expires) {
                if (entry->second.fd >= 0) {
                    platform::CloseSocket(static_cast<SocketHandle>(entry->second.fd));
                    m_fd_to_client.erase(entry->second.fd);
                }
                entry = m_allocations.erase(entry);
                ++m_allocations_expired;
            } else {
                ++entry;
            }
        }
        m_allocation_count.store(m_allocations.size());
    }

    TurnServerConfig m_config;
    int m_listen_fd = -1;
    Endpoint m_listen_endpoint;
    Endpoint m_advertised_ip;
    bool m_started = false;
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
    std::unordered_map<Endpoint, Allocation, EndpointHash> m_allocations;
    std::unordered_map<int, Endpoint> m_fd_to_client;
    std::atomic<std::size_t> m_allocation_count{0};
    std::atomic<std::uint64_t> m_requests_received{0};
    std::atomic<std::uint64_t> m_responses_sent{0};
    std::atomic<std::uint64_t> m_allocations_created{0};
    std::atomic<std::uint64_t> m_allocations_expired{0};
    std::atomic<std::uint64_t> m_allocations_released{0};
    std::atomic<std::uint64_t> m_unauthorized_requests{0};
    std::atomic<std::uint64_t> m_allocation_mismatches{0};
    std::atomic<std::uint64_t> m_unsupported_transport_requests{0};
    std::atomic<std::uint64_t> m_bad_requests{0};
    std::atomic<std::uint64_t> m_packets_client_to_peer{0};
    std::atomic<std::uint64_t> m_packets_peer_to_client{0};
    std::atomic<std::uint64_t> m_bytes_client_to_peer{0};
    std::atomic<std::uint64_t> m_bytes_peer_to_client{0};
    std::atomic<std::uint64_t> m_dropped_packets{0};
};

TurnServer::TurnServer(TurnServerConfig config)
    : m_impl(std::make_unique<Impl>(std::move(config))) {}

TurnServer::~TurnServer() = default;

bool TurnServer::Start(std::string* error) { return m_impl->Start(error); }

void TurnServer::Stop() { m_impl->Stop(); }

bool TurnServer::started() const noexcept { return m_impl->started(); }

Endpoint TurnServer::listen_endpoint() const { return m_impl->listen_endpoint(); }

std::size_t TurnServer::allocation_count() const { return m_impl->allocation_count(); }

TurnServerStats TurnServer::stats() const { return m_impl->stats(); }

// ---------------------------------------------------------------------------
// TurnClient
// ---------------------------------------------------------------------------

TurnClient::TurnClient(DatagramTransport* transport, TurnClientConfig config)
    : m_transport(transport), m_config(std::move(config)) {
    m_recv_buffer.resize(kMaxDatagramBytes);
    m_realm = m_config.realm;
}

TurnClient::~TurnClient() { Release(); }

bool TurnClient::allocated() const noexcept { return m_allocated.load(); }

Endpoint TurnClient::relayed_endpoint() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_relayed;
}

Endpoint TurnClient::mapped_endpoint() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_mapped;
}

std::uint32_t TurnClient::lifetime_seconds() const noexcept { return m_lifetime_seconds.load(); }

std::uint64_t TurnClient::packets_sent() const noexcept { return m_packets_sent.load(); }

std::uint64_t TurnClient::packets_received() const noexcept { return m_packets_received.load(); }

std::string TurnClient::DeriveKey(std::string_view realm) const {
    if (realm.empty() || m_config.username.empty() || m_config.password.empty()) {
        return {};
    }
    return KeyToText(ComputeTurnLongTermKey(m_config.username, realm, m_config.password));
}

void TurnClient::LearnChallenge(const StunMessage& response) {
    const StunAttribute* realm = response.Find(kStunAttributeRealm);
    const StunAttribute* nonce = response.Find(kStunAttributeNonce);
    if (realm != nullptr && !realm->value.empty()) {
        m_realm.assign(realm->value.begin(), realm->value.end());
    }
    if (nonce != nullptr && !nonce->value.empty()) {
        m_nonce.assign(nonce->value.begin(), nonce->value.end());
    }
    if (m_realm.empty()) {
        m_realm = m_config.realm;
    }
}

void TurnClient::ForgetAllocation() {
    m_allocated.store(false);
    m_lifetime_seconds.store(0);
    m_relayed = Endpoint();
    m_mapped = Endpoint();
}

/**
 * @brief 发送一条 TURN 请求并等待事务 ID 匹配的响应。
 *
 * @param wire [in] 已序列化的请求；借用，返回前有效。
 * @param transaction_id [in] 12 字节事务 ID；不匹配的响应一律丢弃。
 * @param response [out] 成功时写入解析后的响应与原始线格式（供 M-I 校验）。
 * @param error [out] 失败原因（发送失败/超时）；可为 nullptr。
 *
 * @return true：收到 Success 或 Error 响应；false：发送失败或超时。
 *
 * ## 定位
 * 客户端控制面唯一的「请求-响应」原语（Allocate/Refresh 共用）。同一个
 * socket 上可能混有迟到的其它事务响应或 Data indication，必须按事务 ID
 * 过滤，否则会把别人的响应当成自己的。
 *
 * ## 步骤
 * step1. 单次 sendto；失败立即返回 false；
 * step2. 在 `request_timeout` 内循环 recv；来源必须是配置的 server；
 * step3. 解析 STUN；事务 ID 不匹配 / 不是 Success/Error 的包丢弃继续等；
 * step4. 命中后拷贝原始线格式（M-I 校验需要完整头与长度字段）。
 *
 * ## 并发/失败语义
 * - 调用方必须持有 `m_mutex`（控制面串行）；
 * - 超时返回 false 且 `response` 不变；
 * - 零长度/畸形包被丢弃，不会导致死循环（受 deadline 约束）。
 */
bool TurnClient::Transact(const std::vector<std::uint8_t>& wire,
                          const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
                          Response* response, std::string* error) {
    if (m_transport == nullptr) {
        if (error != nullptr) {
            *error = "TurnClient 的 transport 为空";
        }
        return false;
    }
    // step1: 发送请求。
    if (!m_transport->SendTo(m_config.server, wire.data(), wire.size())) {
        if (error != nullptr) {
            *error = "发送 TURN 请求失败";
        }
        return false;
    }
    m_packets_sent.fetch_add(1);
    // step2: 在超时窗口内等待匹配响应。
    const Clock::time_point deadline = Clock::now() + m_config.request_timeout;
    while (Clock::now() < deadline) {
        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                               Clock::now());
        if (remaining.count() < 1) {
            remaining = std::chrono::milliseconds(1);
        }
        Endpoint source;
        const int received =
            m_transport->RecvFrom(&source, m_recv_buffer.data(), m_recv_buffer.size(), remaining);
        if (received <= 0) {
            // 0 = 本轮超时（回到 while 条件）；<0 = 传输层不可用，直接失败。
            if (received < 0) {
                break;
            }
            continue;
        }
        if (source != m_config.server) {
            continue;
        }
        if (static_cast<std::size_t>(received) < kStunHeaderSize) {
            continue;
        }
        // step3: 只接受本事务的 Success/Error。
        auto parsed = ParseStunMessage(m_recv_buffer.data(), static_cast<std::size_t>(received));
        if (!parsed.has_value()) {
            continue;
        }
        if (parsed->transaction_id != transaction_id) {
            continue;
        }
        if (parsed->klass != StunClass::kSuccessResponse &&
            parsed->klass != StunClass::kErrorResponse) {
            continue;
        }
        // step4: 拷原始线格式与解析结果（M-I 需要线上字节与回填后的 length）。
        response->message = std::move(*parsed);
        response->wire.assign(m_recv_buffer.begin(),
                              m_recv_buffer.begin() + static_cast<std::ptrdiff_t>(received));
        m_packets_received.fetch_add(1);
        return true;
    }
    if (error != nullptr) {
        *error = "等待 TURN 响应超时";
    }
    return false;
}

/**
 * @brief 申请 relay 端点：可能先走一次 401 挑战，再带 M-I 重发。
 *
 * @param error [out] 失败原因；可为 nullptr。
 * @return true：`relayed_endpoint()` 有效且 `lifetime_seconds()` 是服务端授予值；
 *         false：**不要**发送数据。
 *
 * ## 定位
 * 客户端进入中继态的唯一入口。`realm` 为空时首包不带凭据（无 M-I），
 * 从 401 的 REALM/NONCE 学习后用同一 user/password 重发；这是最小可用的
 * 401 处理，不是完整的 nonce 生命周期协商（无 438/轮换）。
 *
 * ## 步骤
 * step1. 已分配则幂等返回；缺少 username/password 直接报错（标准 TURN 必需）；
 * step2. 每轮按当前 realm 决定是否签名，构造 Allocate 并 `Transact()`；
 * step3. Error 响应：401 学习 REALM/NONCE 后重试，其它错误直接失败；
 * step4. Success 响应：校验 M-I、解析 XOR-RELAYED-ADDRESS/XOR-MAPPED-ADDRESS/
 *        LIFETIME，写入成员并置 allocated。
 *
 * ## 并发/失败语义
 * - 持 `m_mutex`，控制面串行；数据面只读原子 `m_allocated`；
 * - 失败时不置 allocated，不留下半分配状态；
 * - 401 最多学习 `allocate_attempts` 轮，错误密码最终以超时/401 失败结束。
 */
bool TurnClient::Allocate(std::string* error) {
    std::lock_guard<std::mutex> lock(m_mutex);
    // step1: 幂等与参数自检。
    if (m_allocated.load()) {
        return true;
    }
    if (!m_config.server.valid()) {
        if (error != nullptr) {
            *error = "TURN 服务器地址无效";
        }
        return false;
    }
    if (m_config.username.empty() || m_config.password.empty()) {
        if (error != nullptr) {
            *error = "标准 TURN 需要 username/password（long-term credential）";
        }
        return false;
    }
    const int attempts = std::max(1, m_config.allocate_attempts);
    std::string last_error = "未收到响应";
    for (int attempt = 0; attempt < attempts; ++attempt) {
        // step2: 没有 realm 时发无 M-I 请求，服务端会用 401 挑战。
        const bool can_sign = !m_realm.empty();
        const std::string key = can_sign ? DeriveKey(m_realm) : std::string();
        const auto transaction_id = MakeTurnTransactionId();
        std::string encode_error;
        const std::vector<std::uint8_t> wire = EncodeTurnAllocateRequest(
            transaction_id, can_sign ? m_config.username : "", can_sign ? m_realm : "", m_nonce,
            kTurnTransportUdp, m_config.requested_lifetime_seconds, key, &encode_error);
        if (wire.empty()) {
            if (error != nullptr) {
                *error = "编码 Allocate 请求失败: " + encode_error;
            }
            return false;
        }
        Response response;
        if (!Transact(wire, transaction_id, &response, &last_error)) {
            continue;
        }
        // step3: 错误响应。
        if (response.message.klass == StunClass::kErrorResponse) {
            std::uint16_t code = 0;
            std::string reason;
            (void)response.message.GetErrorCode(&code, &reason);
            if (code == kTurnErrorUnauthorized) {
                LearnChallenge(response.message);
                last_error = "401 Unauthorized（已学习 REALM/NONCE，准备重发）";
                continue;
            }
            if (code == kTurnErrorAllocationMismatch) {
                ForgetAllocation();
            }
            if (error != nullptr) {
                *error = "Allocate 被拒绝: " + std::to_string(code) + " " + reason;
            }
            return false;
        }
        // step4: 成功响应必须带 M-I（无凭据的请求不该被服务端接受）。
        if (!can_sign) {
            last_error = "服务端未挑战但客户端尚未持有凭据";
            continue;
        }
        if (!VerifyMessageIntegrity(response.wire.data(), response.wire.size(), key)) {
            if (error != nullptr) {
                *error = "Allocate 响应的 MESSAGE-INTEGRITY 校验失败";
            }
            return false;
        }
        const auto relayed =
            response.message.GetAddress(kStunAttributeXorRelayedAddress, true);
        if (!relayed.has_value() || !relayed->valid()) {
            if (error != nullptr) {
                *error = "Allocate 成功响应缺少 XOR-RELAYED-ADDRESS";
            }
            return false;
        }
        m_relayed = *relayed;
        m_mapped = response.message.GetAddress(kStunAttributeXorMappedAddress, true)
                       .value_or(Endpoint());
        m_lifetime_seconds.store(response.message.GetU32(kStunAttributeLifetime).value_or(0));
        m_allocated.store(true);
        return true;
    }
    if (error != nullptr) {
        *error = "Allocate 失败: " + last_error;
    }
    return false;
}

/**
 * @brief 续租或释放 allocation（Refresh）。
 *
 * @param lifetime_seconds [in] 新生命周期（秒）；0 表示立即释放。
 * @param error [out] 失败原因；可为 nullptr。
 * @return true 表示服务端成功响应；`lifetime_seconds()==0` 时本地也会清空
 *         allocated 状态。收到 437 时立即清空本地状态（服务端 allocation
 *         已不存在），允许调用方重新 Allocate。
 *
 * ## 并发/失败语义
 * - 持 `m_mutex`；最多重试一次（401 学习）；
 * - 失败不改变本地 lifetime（除 437 的复位外），避免「以为续上了」。
 */
bool TurnClient::Refresh(std::uint32_t lifetime_seconds, std::string* error) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_allocated.load()) {
        if (error != nullptr) {
            *error = "尚未分配 relay 端点，无法 Refresh";
        }
        return false;
    }
    std::string last_error = "未收到响应";
    for (int attempt = 0; attempt < 2; ++attempt) {
        const std::string key = DeriveKey(m_realm);
        if (key.empty()) {
            if (error != nullptr) {
                *error = "缺少 realm/凭据，无法签名 Refresh";
            }
            return false;
        }
        const auto transaction_id = MakeTurnTransactionId();
        std::string encode_error;
        const std::vector<std::uint8_t> wire = EncodeTurnRefreshRequest(
            transaction_id, m_config.username, m_realm, m_nonce, lifetime_seconds, key,
            &encode_error);
        if (wire.empty()) {
            if (error != nullptr) {
                *error = "编码 Refresh 请求失败: " + encode_error;
            }
            return false;
        }
        Response response;
        if (!Transact(wire, transaction_id, &response, &last_error)) {
            continue;
        }
        if (response.message.klass == StunClass::kErrorResponse) {
            std::uint16_t code = 0;
            std::string reason;
            (void)response.message.GetErrorCode(&code, &reason);
            if (code == kTurnErrorUnauthorized) {
                LearnChallenge(response.message);
                last_error = "401 Unauthorized";
                continue;
            }
            if (code == kTurnErrorAllocationMismatch) {
                ForgetAllocation();
            }
            if (error != nullptr) {
                *error = "Refresh 被拒绝: " + std::to_string(code) + " " + reason;
            }
            return false;
        }
        if (!VerifyMessageIntegrity(response.wire.data(), response.wire.size(), key)) {
            if (error != nullptr) {
                *error = "Refresh 响应的 MESSAGE-INTEGRITY 校验失败";
            }
            return false;
        }
        const std::uint32_t granted =
            response.message.GetU32(kStunAttributeLifetime).value_or(0);
        m_lifetime_seconds.store(granted);
        if (granted == 0) {
            ForgetAllocation();
        }
        return true;
    }
    if (error != nullptr) {
        *error = "Refresh 失败: " + last_error;
    }
    return false;
}

void TurnClient::Release() {
    if (!m_allocated.load()) {
        return;
    }
    std::string error;
    (void)Refresh(0, &error);
}

/**
 * @brief 通过 relay 向 peer 发送一个数据报（Send indication）。
 *
 * @param peer [in] 目标端点；无效时直接失败。
 * @param data [in] 载荷；`length > 0` 时不可为空。
 * @param length [in] 载荷字节数。
 * @return 是否交给传输层；**不代表**对端收到（无权限检查时服务端可能静默丢弃）。
 *
 * ## 并发/失败语义
 * - 无锁：只读原子 `m_allocated` 与不可变配置，可与 `RecvFrom` 并发；
 * - `SendTo` 之间必须由调用方串行（底层 transport 的契约）。
 */
bool TurnClient::SendTo(const Endpoint& peer, const void* data, std::size_t length) {
    if (!m_allocated.load() || m_transport == nullptr || !peer.valid()) {
        return false;
    }
    if (length > 0 && data == nullptr) {
        return false;
    }
    const auto transaction_id = MakeTurnTransactionId();
    std::string encode_error;
    const std::vector<std::uint8_t> wire =
        EncodeTurnSendIndication(transaction_id, peer, data, length, &encode_error);
    if (wire.empty()) {
        return false;
    }
    if (!m_transport->SendTo(m_config.server, wire.data(), wire.size())) {
        return false;
    }
    m_packets_sent.fetch_add(1);
    return true;
}

/**
 * @brief 接收一个经中继转发的数据报（Data indication）。
 *
 * @param peer [out] 非空时写入真实发送方端点（XOR-PEER-ADDRESS）。
 * @param buffer [out] 载荷目标缓冲；`capacity == 0` 时只探测不拷贝。
 * @param capacity [in] 缓冲容量。
 * @param timeout [in] 最长等待；0 非阻塞，负值一直等。
 * @return `> 0` 字节数、`0` 超时、`< 0` 错误（含载荷超过 capacity）。
 *
 * ## 定位
 * 数据面唯一接收路径。只接受来自配置 server 的 Data indication：
 * ChannelData（首字节 0x40–0x7F，本轮未实现）与迟到的控制响应都丢弃继续等，
 * 避免把 401/437 的线格式当成载荷交给上层。
 *
 * ## 并发/失败语义
 * - 允许与 `SendTo` 分属两个线程；同一个 `RecvFrom` 不应并发调用（唯一读端）；
 * - 使用成员接收缓冲（非栈上 64KB），超时/错误时不修改调用方缓冲。
 */
int TurnClient::RecvFrom(Endpoint* peer, void* buffer, std::size_t capacity,
                         std::chrono::milliseconds timeout) {
    if (m_transport == nullptr) {
        return -1;
    }
    if (capacity > 0 && buffer == nullptr) {
        return -1;
    }
    const Clock::time_point deadline = Clock::now() + timeout;
    while (true) {
        std::chrono::milliseconds wait = timeout;
        if (timeout.count() >= 0) {
            const auto remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
            if (remaining.count() <= 0) {
                return 0;
            }
            wait = remaining;
        }
        Endpoint source;
        const int received =
            m_transport->RecvFrom(&source, m_recv_buffer.data(), m_recv_buffer.size(), wait);
        if (received <= 0) {
            return received;
        }
        if (source != m_config.server) {
            continue;
        }
        if (static_cast<std::size_t>(received) < kStunHeaderSize) {
            continue;
        }
        // ChannelData：首字节 0x40–0x7F；本轮未实现 ChannelBind，直接丢弃。
        const std::uint8_t first = m_recv_buffer[0];
        if (first >= 0x40U && first <= 0x7FU) {
            continue;
        }
        const auto view =
            ParseStunMessageView(m_recv_buffer.data(), static_cast<std::size_t>(received));
        if (!view.has_value()) {
            continue;
        }
        if (view->method() != kTurnMethodData ||
            view->klass() != StunClass::kIndication) {
            continue;
        }
        StunAttributeView data;
        if (!view->find(kStunAttributeData, &data)) {
            continue;
        }
        if (data.length > capacity) {
            return -1;
        }
        if (data.length > 0 && buffer != nullptr) {
            std::memcpy(buffer, data.value, data.length);
        }
        if (peer != nullptr) {
            *peer = view->GetAddress(kStunAttributeXorPeerAddress, true).value_or(Endpoint());
        }
        m_packets_received.fetch_add(1);
        return static_cast<int>(data.length);
    }
}

}  // namespace go2cpp::p2p
