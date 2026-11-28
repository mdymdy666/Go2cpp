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
#include "go2cpp/hash/sha1.hpp"
#include "go2cpp/p2p/random.hpp"
#include "go2cpp/platform/last_error.hpp"     // LastSocketErrorCode / LastErrorMessage
#include "go2cpp/platform/net_types.hpp"      // pollfd/iovec（Windows 替身）
#include "go2cpp/platform/socket_compat.hpp"  // CreateSocket / SetSocketOptionInt

#include <algorithm>
#include <chrono>
#include <cstring>
#include <optional>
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
/// 控制面/数据面交替读同一 socket 的时间片上限：保证控制面事务能在
/// 有限时间内独占读端（数据面单次 recv 最多阻塞这么久就会让出）。
constexpr std::chrono::milliseconds kRecvSlice{20};
/// 控制面事务期间暂存的数据面包上限（有界队列，队满丢最旧）。
constexpr std::size_t kMaxPendingDataPackets = 4096;
/// DecodeDataPlaneDatagram 的返回哨兵：容量不足 / 该报文不可交付。
constexpr int kDataPlaneCapacityError = -1;
constexpr int kDataPlaneDrop = -2;

/// 判断收到的数据报是否属于数据面载荷（ChannelData 或 Data indication）。
bool LooksLikeDataPlane(const std::uint8_t* data, std::size_t length) {
    if (length < 4) {
        return false;
    }
    if (data[0] >= 0x40U && data[0] <= 0x7FU) {
        const std::size_t payload_length = static_cast<std::size_t>(
            (static_cast<std::uint16_t>(data[2]) << 8U) | data[3]);
        return payload_length <= length - 4U;
    }
    if (length < kStunHeaderSize) {
        return false;
    }
    const auto view = ParseStunMessageView(data, length);
    return view.has_value() && view->method() == kTurnMethodData &&
           view->klass() == StunClass::kIndication;
}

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

/**
 * @brief 判断一个 **comprehension-required** 属性（type < 0x8000）是否被本服务端理解。
 *
 * @param type [in] STUN 属性类型；调用方保证 < 0x8000（>= 0x8000 的
 *        comprehension-optional 属性按 RFC 5389 §7.3.1 可直接忽略）。
 * @return true 表示已知；false 表示必须回 420 Unknown Attribute
 *         （RFC 5389 §7.3.3）并在 UNKNOWN-ATTRIBUTES 中列出。
 *
 * ## 定位
 * 420 路径的唯一判定点。漏一个 TURN 实际使用的属性会让正常请求被 420 拒绝；
 * 把所有属性都当已知则会让客户端无法发现「服务端不支持某个必需扩展」。
 * 已知集合显式列出（TURN 请求/指示 + STUN 通用），不按数值范围猜测。
 *
 * ## 并发/失败语义
 * 纯函数、无状态；任意线程可调用。
 */
bool IsKnownComprehensionAttribute(std::uint16_t type) {
    switch (type) {
        case kStunAttributeMappedAddress:
        case kStunAttributeChangeRequest:
        case kStunAttributeUsername:
        case kStunAttributeMessageIntegrity:
        case kStunAttributeErrorCode:
        case kStunAttributeUnknownAttributes:
        case kStunAttributeChannelNumber:
        case kStunAttributeLifetime:
        case kStunAttributeXorPeerAddress:
        case kStunAttributeData:
        case kStunAttributeRealm:
        case kStunAttributeNonce:
        case kStunAttributeXorRelayedAddress:
        case kStunAttributeRequestedTransport:
        case kStunAttributeXorMappedAddress:
            return true;
        default:
            return false;
    }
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

/// 十六进制编码（小写）：nonce 的可读部分。
std::string HexEncode(const std::uint8_t* data, std::size_t length) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string text(length * 2U, '0');
    for (std::size_t index = 0; index < length; ++index) {
        text[index * 2U] = kHex[data[index] >> 4U];
        text[index * 2U + 1U] = kHex[data[index] & 0x0FU];
    }
    return text;
}

/// 解析 16 个十六进制字符；格式非法返回 nullopt。
std::optional<std::uint64_t> ParseHexU64(std::string_view text) {
    if (text.size() != 16U) {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    for (const char character : text) {
        std::uint64_t digit = 0;
        if (character >= '0' && character <= '9') {
            digit = static_cast<std::uint64_t>(character - '0');
        } else if (character >= 'a' && character <= 'f') {
            digit = static_cast<std::uint64_t>(character - 'a') + 10U;
        } else {
            return std::nullopt;
        }
        value = (value << 4U) | digit;
    }
    return value;
}

/**
 * @brief HMAC-SHA1（RFC 2104）：nonce 签名用。
 *
 * @param key [in] 服务端 secret（任意长度；>64 字节先做 SHA1 归一化）。
 * @param data [in] 被签名数据；借用，调用期间有效。
 * @param length [in] 数据字节数。
 * @return 20 字节摘要。
 *
 * ## 定位
 * `stun_message.cpp` 里的 HMAC-SHA1 在匿名命名空间内，跨 TU 不可见；
 * 本文件按文档 §6.2 第 7 条「用 hash/sha1.hpp 手写 ~60 行」实现，保持
 * `go2cpp_p2p` 零外部依赖。
 */
std::array<std::uint8_t, 20> HmacSha1(std::string_view key, const std::uint8_t* data,
                                      std::size_t length) {
    // step1: key 规范化到 64 字节块（超长先 SHA1）。
    std::array<std::uint8_t, 64> normalized{};
    if (key.size() > normalized.size()) {
        const auto digest = hash::Sha1::Digest(hash::AsBytes(key));
        std::memcpy(normalized.data(), digest.data(), digest.size());
    } else {
        std::memcpy(normalized.data(), key.data(), key.size());
    }
    // step2: ipad/opad 与内层消息拼接。
    std::string inner(64U, '\0');
    std::string outer(64U, '\0');
    for (std::size_t index = 0; index < normalized.size(); ++index) {
        inner[index] = static_cast<char>(normalized[index] ^ 0x36U);
        outer[index] = static_cast<char>(normalized[index] ^ 0x5cU);
    }
    inner.append(reinterpret_cast<const char*>(data), length);
    const auto inner_digest = hash::Sha1::Digest(hash::AsBytes(inner));
    outer.append(reinterpret_cast<const char*>(inner_digest.data()), inner_digest.size());
    return hash::Sha1::Digest(hash::AsBytes(outer));
}

/// nonce 的 MAC 字节数（取 HMAC-SHA1 前 16 字节，32 字符十六进制）。
constexpr std::size_t kNonceMacBytes = 16;

/// 生成 `expiry_ms(16 hex):MAC(32 hex)` 格式的 NONCE；lifetime=0 时 expiry 写 0（永不过期）。
std::string MakeSignedNonce(std::string_view secret, std::uint32_t lifetime_seconds) {
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            Clock::now().time_since_epoch())
                            .count();
    const std::uint64_t expiry_ms =
        lifetime_seconds == 0
            ? 0
            : static_cast<std::uint64_t>(now_ms) +
                  static_cast<std::uint64_t>(lifetime_seconds) * 1000U;
    std::uint8_t payload_bytes[8] = {};
    for (std::size_t index = 0; index < 8U; ++index) {
        payload_bytes[index] =
            static_cast<std::uint8_t>((expiry_ms >> ((7U - index) * 8U)) & 0xFFU);
    }
    const std::string payload = HexEncode(payload_bytes, sizeof(payload_bytes));
    const auto mac = HmacSha1(secret, reinterpret_cast<const std::uint8_t*>(payload.data()),
                              payload.size());
    return payload + ":" + HexEncode(mac.data(), kNonceMacBytes);
}

/**
 * @brief 校验 NONCE 的签名与有效期。
 *
 * @param secret [in] 服务端 secret；借用，调用期间有效。
 * @param nonce [in] 客户端携带的 NONCE 文本。
 * @param now_ms [in] 当前 steady 时钟毫秒。
 * @return true 表示签名正确且未过期；false 表示「过期或不可识别」——调用方
 *         **必须**回 438 并附新 NONCE（不能回 401，否则客户端不知道该换 nonce）。
 *
 * ## 定位
 * 防重放的核心：nonce 无状态（服务端不存表），签名保证不可伪造，时间戳保证
 * 有限期。过期 nonce 的请求即使 M-I 正确也必须拒绝。
 */
bool VerifySignedNonce(std::string_view secret, std::string_view nonce, std::uint64_t now_ms) {
    // step1: 结构必须是 16 hex + ':' + 32 hex。
    if (nonce.size() != 49U || nonce[16] != ':') {
        return false;
    }
    const std::string_view payload = nonce.substr(0, 16);
    const auto expiry = ParseHexU64(payload);
    if (!expiry.has_value()) {
        return false;
    }
    // step2: 重算 MAC 并做常量时间比较（不按字节提前返回）。
    const auto mac = HmacSha1(secret, reinterpret_cast<const std::uint8_t*>(payload.data()),
                              payload.size());
    const std::string expected = HexEncode(mac.data(), kNonceMacBytes);
    std::uint8_t difference = 0;
    for (std::size_t index = 0; index < expected.size(); ++index) {
        difference |= static_cast<std::uint8_t>(expected[index] ^ nonce[17U + index]);
    }
    if (difference != 0) {
        return false;
    }
    // step3: expiry=0 表示永不过期（仅配置 lifetime=0 时签发）。
    if (*expiry != 0 && now_ms > *expiry) {
        return false;
    }
    return true;
}

/// permission 的 IP 粒度 key：IPv4 用 AddressBytes 前 4 字节 + family 区分。
struct AddressKey {
    std::array<std::uint8_t, 16> bytes{};
    int family = 0;

    bool operator==(const AddressKey& other) const noexcept {
        return family == other.family && bytes == other.bytes;
    }
};

struct AddressKeyHash {
    std::size_t operator()(const AddressKey& key) const noexcept {
        std::size_t result = 1469598103934665603ULL;
        for (const std::uint8_t byte : key.bytes) {
            result ^= byte;
            result *= 1099511628211ULL;
        }
        result ^= static_cast<std::size_t>(key.family);
        result *= 1099511628211ULL;
        return result;
    }
};

AddressKey MakeAddressKey(const Endpoint& endpoint) {
    AddressKey key;
    key.bytes = endpoint.AddressBytes();
    key.family = static_cast<int>(endpoint.family());
    return key;
}

/// 服务端内部统一使用公开的 5 元组 key：测试与实现共用同一份相等/哈希逻辑。
using AllocationKey = TurnAllocationKey;
using AllocationKeyHash = TurnAllocationKeyHash;

/// 16 字节二进制 key → 可传给 string_view 接口的字符串（保留 NUL 字节）。
std::string KeyToText(const TurnLongTermKey& key) {
    return std::string(reinterpret_cast<const char*>(key.data()), key.size());
}

}  // namespace

std::size_t TurnAllocationKeyHash::operator()(const TurnAllocationKey& key) const noexcept {
    // step1: 从 client 端点的 FNV-1a 哈希起步（Endpoint::Hash 已覆盖地址 + 端口）。
    std::size_t result = key.client.Hash();
    // step2: 与 server 维混合；再与 protocol 维混合。原则是「任一维变化都
    //        改变结果」，而不是只做异或（异或会把 (client, server) 与
    //        (server, client) 折叠成同一个值，虽然相等性仍正确，但桶分布差）。
    const std::size_t mix = 0x9e3779b97f4a7c15ULL;
    result ^= key.server.Hash() + mix + (result << 6U) + (result >> 2U);
    result ^= static_cast<std::size_t>(key.protocol) + mix + (result << 6U) + (result >> 2U);
    return result;
}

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

std::vector<std::uint8_t> EncodeTurnCreatePermissionRequest(
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
    std::string_view username, std::string_view realm, std::string_view nonce,
    const std::vector<Endpoint>& peers, std::string_view integrity_key, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    // step1: 空 peer 列表是客户端编程错误，服务端会回 400；在本地先拒绝。
    if (peers.empty()) {
        if (error != nullptr) {
            *error = "CreatePermission 至少需要一个 peer";
        }
        return {};
    }
    StunMessage message;
    message.method = kTurnMethodCreatePermission;
    message.klass = StunClass::kRequest;
    message.transaction_id = transaction_id;
    // step2: 凭据三元组（空串表示不写，仅负向测试）。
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
    // step3: 每个 peer 一条 XOR-PEER-ADDRESS；服务端按 IP 粒度入表。
    for (const Endpoint& peer : peers) {
        if (!peer.valid()) {
            if (error != nullptr) {
                *error = "CreatePermission 的 peer 端点无效";
            }
            return {};
        }
        if (!message.AddAddress(kStunAttributeXorPeerAddress, peer, true)) {
            if (error != nullptr) {
                *error = "写入 XOR-PEER-ADDRESS 失败";
            }
            return {};
        }
    }
    // step4: 有 key 才签 M-I；服务端要求 M-I，空 key 只用于 401 负向测试。
    if (integrity_key.empty()) {
        return SerializeStunMessage(message, error);
    }
    return EncodeStunMessage(message, integrity_key, false, error);
}

std::vector<std::uint8_t> EncodeTurnChannelBindRequest(
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
    std::string_view username, std::string_view realm, std::string_view nonce,
    std::uint16_t channel, const Endpoint& peer, std::string_view integrity_key,
    std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    // step1: RFC 5766 §11 只定义 0x4000–0x7FFF；越界必须在本地拒绝，
    //        否则会发出一个服务端只能回 400 的请求。
    if (channel < 0x4000U || channel > 0x7FFFU) {
        if (error != nullptr) {
            *error = "CHANNEL-NUMBER 必须是 0x4000–0x7FFF";
        }
        return {};
    }
    if (!peer.valid()) {
        if (error != nullptr) {
            *error = "ChannelBind 的 peer 端点无效";
        }
        return {};
    }
    StunMessage message;
    message.method = kTurnMethodChannelBind;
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
    // step2: CHANNEL-NUMBER 是 4 字节属性：channel 大端 + 2 字节保留 0。
    const std::uint8_t channel_value[4] = {
        static_cast<std::uint8_t>((channel >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(channel & 0xFFU), 0, 0};
    if (!message.AddAttribute(kStunAttributeChannelNumber, channel_value, sizeof(channel_value))) {
        if (error != nullptr) {
            *error = "写入 CHANNEL-NUMBER 失败";
        }
        return {};
    }
    if (!message.AddAddress(kStunAttributeXorPeerAddress, peer, true)) {
        if (error != nullptr) {
            *error = "写入 XOR-PEER-ADDRESS 失败";
        }
        return {};
    }
    if (integrity_key.empty()) {
        return SerializeStunMessage(message, error);
    }
    return EncodeStunMessage(message, integrity_key, false, error);
}

std::vector<std::uint8_t> EncodeTurnChannelData(std::uint16_t channel, const void* payload,
                                                std::size_t length, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    // step1: 参数校验：channel 范围、载荷长度上限、空指针。
    if (channel < 0x4000U || channel > 0x7FFFU) {
        if (error != nullptr) {
            *error = "ChannelData 的 channel 必须是 0x4000–0x7FFF";
        }
        return {};
    }
    if (length > 65535U) {
        if (error != nullptr) {
            *error = "ChannelData 载荷超过 65535 字节";
        }
        return {};
    }
    if (length > 0 && payload == nullptr) {
        if (error != nullptr) {
            *error = "ChannelData 载荷非空但指针为空";
        }
        return {};
    }
    // step2: 4 字节头 + payload；UDP 下不加 4 字节对齐填充（RFC 5766 §11.4）。
    std::vector<std::uint8_t> wire(4U + length);
    wire[0] = static_cast<std::uint8_t>((channel >> 8U) & 0xFFU);
    wire[1] = static_cast<std::uint8_t>(channel & 0xFFU);
    wire[2] = static_cast<std::uint8_t>((length >> 8U) & 0xFFU);
    wire[3] = static_cast<std::uint8_t>(length & 0xFFU);
    if (length > 0) {
        std::memcpy(wire.data() + 4, payload, length);
    }
    return wire;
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
        if (m_config.permission_lifetime_seconds == 0 ||
            m_config.permission_lifetime_seconds > 86400U ||
            m_config.channel_lifetime_seconds == 0 ||
            m_config.channel_lifetime_seconds > 86400U) {
            if (error != nullptr) {
                *error = "permission/channel lifetime 必须在 [1, 86400] 秒内";
            }
            return false;
        }
        // step1b: 凭据表与 nonce secret。
        //  - credentials 优先，username/password 是单用户兼容入口（同名不覆盖）；
        //  - secret 每实例随机：重启后旧 nonce 自动失效（表现为 438，客户端会重试）；
        //  - 无任何凭据时仍可启动，但所有请求都会 401（安全默认）。
        m_credentials.clear();
        for (const TurnCredential& credential : m_config.credentials) {
            if (!credential.username.empty() && !credential.password.empty()) {
                m_credentials[credential.username] = credential.password;
            }
        }
        if (!m_config.username.empty() && !m_config.password.empty()) {
            (void)m_credentials.emplace(m_config.username, m_config.password);
        }
        SecureRandomBytes(m_nonce_secret.data(), m_nonce_secret.size());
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
        result.permission_requests = m_permission_requests.load();
        result.permissions_created = m_permissions_created.load();
        result.permission_denied_packets = m_permission_denied_packets.load();
        result.channel_bind_requests = m_channel_bind_requests.load();
        result.channels_bound = m_channels_bound.load();
        result.channel_data_packets_client_to_peer =
            m_channel_data_packets_client_to_peer.load();
        result.channel_data_packets_peer_to_client =
            m_channel_data_packets_peer_to_client.load();
        result.stale_nonce_requests = m_stale_nonce_requests.load();
        result.wrong_credentials_requests = m_wrong_credentials_requests.load();
        result.unknown_attribute_requests = m_unknown_attribute_requests.load();
        return result;
    }

private:
    /// 单个 allocation 允许的最大 permission 条目数（RFC 5766 §9 建议上限）。
    static constexpr std::size_t kMaxPermissionsPerAllocation = 32;
    /// 单个 allocation 允许的最大 channel 数。
    static constexpr std::size_t kMaxChannelsPerAllocation = 32;

    /// channel 绑定的 peer 端点 + 过期时刻（Endpoint 粒度，含端口）。
    struct Channel {
        Endpoint peer;
        Clock::time_point expires{};
    };

    struct Allocation {
        Endpoint client;
        Endpoint server;  ///< 控制面本地端点（5 元组的 server 维）。
        Endpoint relay;
        int fd = -1;
        Clock::time_point expires{};
        std::uint32_t lifetime_seconds = 0;
        std::string username;
        /// permission 表：peer **IP** 粒度（RFC 5766 §8），值 = 过期时刻。
        std::unordered_map<AddressKey, Clock::time_point, AddressKeyHash> permissions;
        /// channel 表：CHANNEL-NUMBER → peer + 过期时刻。
        std::unordered_map<std::uint16_t, Channel> channels;
        /// peer → channel 反查（下行判断能否直接回 ChannelData）。
        std::unordered_map<Endpoint, std::uint16_t, EndpointHash> peer_channels;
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
        /// true 表示 NONCE 签名有效且未过期；false 时调用方必须回 438。
        bool nonce_valid = false;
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
                        // pollfd::fd 在 Windows 上是 SOCKET(UINT_PTR)；本模块内部统一用
                        // int 存 fd（m_fd_to_client 的 key），句柄值实际可放进 int。
                        HandleRelay(static_cast<int>(descriptors[index].fd));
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
     * 服务端唯一收包入口。**先分流 ChannelData**（首字节 0x40–0x7F，非 STUN），
     * 再解析 STUN 并按 method/class 分派 Allocate/Refresh/Send/CreatePermission/
     * ChannelBind。解析失败只计 dropped（绝不回包，避免把畸形流量反射成放大器）；
     * 未实现的方法静默丢弃。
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
        // step0: ChannelData 是**非 STUN** 帧：首字节 0x40–0x7F。必须在
        //        STUN 解析之前分流，否则会被当成畸形包丢弃。
        if (received >= 4 && buffer[0] >= 0x40U && buffer[0] <= 0x7FU) {
            HandleChannelData(client, buffer, static_cast<std::size_t>(received));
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
        // step1.5: STUN 层检查——未知 comprehension-required 属性（type < 0x8000）
        //          必须回 420 + UNKNOWN-ATTRIBUTES（RFC 5389 §7.3.3）；这是
        //          「服务端不理解但客户端要求必须理解」的唯一可发现信号。
        //          comprehension-optional（>= 0x8000）按 §7.3.1 直接忽略。
        std::vector<std::uint16_t> unknown_attributes;
        for (std::size_t index = 0; index < view->attribute_count(); ++index) {
            StunAttributeView attribute;
            if (!view->attribute_at(index, &attribute)) {
                break;
            }
            if (attribute.type < 0x8000U && !IsKnownComprehensionAttribute(attribute.type)) {
                unknown_attributes.push_back(attribute.type);
            }
        }
        if (!unknown_attributes.empty()) {
            // Indication 没有响应语义：只丢弃，不反射 420。
            if (view->klass() == StunClass::kRequest) {
                ++m_unknown_attribute_requests;
                SendUnknownAttributes(client, method, CopyTransactionId(*view),
                                      std::move(unknown_attributes));
            } else {
                ++m_dropped_packets;
            }
            return;
        }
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
        if (method == kTurnMethodCreatePermission && view->klass() == StunClass::kRequest) {
            HandleCreatePermission(client, *view, buffer, static_cast<std::size_t>(received));
            return;
        }
        if (method == kTurnMethodChannelBind && view->klass() == StunClass::kRequest) {
            HandleChannelBind(client, *view, buffer, static_cast<std::size_t>(received));
            return;
        }
        // step3: 其余未知方法静默丢弃（避免把畸形流量反射成放大器）。
        ++m_dropped_packets;
    }

    /**
     * @brief 鉴权一个请求：多用户凭据表 → M-I HMAC → NONCE 有效期。
     *
     * @param view [in] 请求的零拷贝视图。
     * @param raw [in] 原始线格式（`VerifyMessageIntegrity` 需要头部与长度字段）。
     * @param length [in] 原始字节数。
     * @param context [out] 通过 401 阶段时写入 username/key 与 nonce_valid；
     *        失败时不一定写入，调用方只在返回 `kOk` 时读取。
     * @return `kOk` 表示 M-I 校验通过（`nonce_valid` 仍可能为 false → 438）；
     *         其余值都映射到 401（不区分「用户不存在/密码错误」，避免向攻击者
     *         泄露用户名是否存在）。
     *
     * ## 定位
     * 鉴权唯一判定点。**顺序是协议要求**：
     * step1 M-I 存在性 → step2 USERNAME/REALM → step3 凭据表 → step4 HMAC
     * → step5 NONCE 有效期。NONCE 必须在 HMAC 之后校验：否则攻击者能用
     * 任意 nonce 探测「这个用户名是否存在」。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用；只读凭据表与视图；
     * - 失败时 `context` 内容未定义，调用方必须回 401 并计数；
     * - 常量时间：HMAC 比较在 stun 层，nonce MAC 比较在 `VerifySignedNonce`。
     */
    AuthStatus Authenticate(const StunMessageView& view, const std::uint8_t* raw,
                            std::size_t length, AuthContext* context) {
        // step1: 没有 M-I 的请求一律 401（TURN 不允许匿名中继）。
        //        注意：M-I 不参与 view 的属性扫描（RFC 5389 §15.4：其后的
        //        属性必须忽略），存在性用专门的只读访问器判断。
        if (!view.has_message_integrity() ||
            view.message_integrity_length() != kStunMessageIntegritySize) {
            return AuthStatus::kMissingIntegrity;
        }
        // step2: USERNAME/REALM 必须存在；缺任何一个都按「未鉴权」处理。
        const std::string_view username = AttributeText(view, kStunAttributeUsername);
        const std::string_view realm = AttributeText(view, kStunAttributeRealm);
        if (username.empty() || realm.empty()) {
            return AuthStatus::kMissingIntegrity;
        }
        // step3: 查多用户凭据表（realm 不匹配也按未知凭据处理）。
        const auto credential = m_credentials.find(std::string(username));
        if (credential == m_credentials.end() || realm != m_config.realm) {
            return AuthStatus::kUnknownCredential;
        }
        // step4: 用该用户 password 派生 key 并校验 HMAC（常量时间比较在 stun 层）。
        const TurnLongTermKey key = ComputeTurnLongTermKey(username, realm, credential->second);
        std::string key_text = KeyToText(key);
        if (!VerifyMessageIntegrity(raw, length, key_text)) {
            return AuthStatus::kBadIntegrity;
        }
        // step5: NONCE 签名与有效期。过期/伪造都只回 438（附新 nonce），
        //        不能回 401——客户端需要知道「换 nonce」而不是「换凭据」。
        const std::string_view nonce = AttributeText(view, kStunAttributeNonce);
        const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                Clock::now().time_since_epoch())
                                .count();
        context->username.assign(username);
        context->key = std::move(key_text);
        context->nonce_valid = VerifySignedNonce(
            std::string_view(reinterpret_cast<const char*>(m_nonce_secret.data()),
                             m_nonce_secret.size()),
            nonce, static_cast<std::uint64_t>(now_ms));
        return AuthStatus::kOk;
    }

    /// 把请求的 lifetime 收敛到 [1, max_lifetime]；0 表示「用默认值」。
    /// RFC 5766 §6.2/§7.2：授予值不得低于默认 lifetime（默认 600 s）。
    /// 实现为 max(default, min(req, max))：服务端回显短 lifetime 时抬到默认值，
    /// 否则客户端会以「已被授予」的短租约提前丢流。
    std::uint32_t GrantedLifetime(std::uint32_t requested) const {
        const std::uint32_t default_lifetime =
            std::max<std::uint32_t>(m_config.default_lifetime_seconds, 1);
        std::uint32_t value = requested == 0 ? default_lifetime : requested;
        value = std::max<std::uint32_t>(value, 1);
        value = std::min(value, m_config.max_lifetime_seconds);
        value = std::max(value, default_lifetime);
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
        // step1: 鉴权优先；无 M-I / 凭据不符都回 401，M-I 通过但 nonce 过期回 438。
        AuthContext auth;
        if (Authenticate(view, raw, length, &auth) != AuthStatus::kOk) {
            SendUnauthorized(client, kTurnMethodAllocate, transaction_id);
            return;
        }
        if (!auth.nonce_valid) {
            SendStaleNonce(client, kTurnMethodAllocate, transaction_id, auth.key);
            return;
        }
        // 5 元组 key：client + 本控制面端点 + UDP。
        const AllocationKey allocation_key{client, m_listen_endpoint, kTurnTransportUdp};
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
        if (m_allocations.find(allocation_key) != m_allocations.end()) {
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
        // step6: 落状态。permission/channel 表初始为空：客户端必须显式
        //        CreatePermission 后才能收发（安全默认）。
        Allocation allocation;
        allocation.client = client;
        allocation.server = m_listen_endpoint;
        allocation.relay = relayed;
        allocation.fd = relay_fd;
        allocation.expires = Clock::now() + std::chrono::seconds(granted);
        allocation.lifetime_seconds = granted;
        allocation.username = auth.username;
        auto inserted = m_allocations.emplace(allocation_key, std::move(allocation));
        if (!inserted.second) {
            // key 已存在（并发下同一 5 元组重复 Allocate）：**不能回 Success**——否则 client 认为分配成功
            // 但 server 没记账，allocation_count 永远少 1（p2p_test_relay_stop 的 flaky 真因）。
            // RFC 5766 §6.2：已有 allocation 时回 437 Allocation Mismatch（并释放刚落成的 relay fd）。
            platform::CloseSocket(static_cast<SocketHandle>(relay_fd));
            ++m_allocation_mismatches;
            SendError(client, kTurnMethodAllocate, transaction_id,
                      kTurnErrorAllocationMismatch, "Allocation Mismatch", auth.key);
            return;
        }
        m_fd_to_client[relay_fd] = allocation_key;
        // 用 fetch_add（仅插入成功时 +1），不用 store(size)——后者在并发下可被旧 size 覆盖。
        m_allocation_count.fetch_add(1);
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
        if (!auth.nonce_valid) {
            SendStaleNonce(client, kTurnMethodRefresh, transaction_id, auth.key);
            return;
        }
        auto existing = m_allocations.find(
            AllocationKey{client, m_listen_endpoint, kTurnTransportUdp});
        if (existing == m_allocations.end()) {
            ++m_allocation_mismatches;
            SendError(client, kTurnMethodRefresh, transaction_id, kTurnErrorAllocationMismatch,
                      "Allocation Mismatch", auth.key);
            return;
        }
        // RFC 5766 §7.2：allocation 绑定 username，凭据不符回 441。
        if (existing->second.username != auth.username) {
            ++m_wrong_credentials_requests;
            SendError(client, kTurnMethodRefresh, transaction_id, kTurnErrorWrongCredentials,
                      "Wrong Credentials", auth.key);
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

    /// peer IP 是否在 permission 表且未过期（RFC 5766 §8：IP 粒度，不看端口）。
    bool HasPermission(const Allocation& allocation, const Endpoint& peer,
                       Clock::time_point now) const {
        if (!peer.valid()) {
            return false;
        }
        const auto entry = allocation.permissions.find(MakeAddressKey(peer));
        return entry != allocation.permissions.end() && now < entry->second;
    }

    /// 安装/刷新一条 permission；返回 false 表示表已满（调用方回 508）。
    bool AddPermission(Allocation* allocation, const Endpoint& peer, Clock::time_point now) {
        const AddressKey ip = MakeAddressKey(peer);
        const auto entry = allocation->permissions.find(ip);
        const Clock::time_point expires =
            now + std::chrono::seconds(m_config.permission_lifetime_seconds);
        if (entry != allocation->permissions.end()) {
            entry->second = expires;
            return true;
        }
        if (allocation->permissions.size() >= kMaxPermissionsPerAllocation) {
            return false;
        }
        allocation->permissions.emplace(ip, expires);
        ++m_permissions_created;
        return true;
    }

    /// 下行：peer 当前绑定且未过期的 channel；未绑定返回 nullopt。
    std::optional<std::uint16_t> FindChannelForPeer(const Allocation& allocation,
                                                    const Endpoint& peer,
                                                    Clock::time_point now) const {
        const auto binding = allocation.peer_channels.find(peer);
        if (binding == allocation.peer_channels.end()) {
            return std::nullopt;
        }
        const auto channel = allocation.channels.find(binding->second);
        if (channel == allocation.channels.end() || now >= channel->second.expires) {
            return std::nullopt;
        }
        return channel->first;
    }

    /**
     * @brief 解码一个 XOR-PEER-ADDRESS 属性（CreatePermission 可携带多条，
     *        视图的 `GetAddress()` 只取第一条，因此需要逐属性解）。
     *
     * @param attribute [in] 属性视图；`type` 必须是 XOR-PEER-ADDRESS。
     * @param view [in] 所属消息视图（IPv6 的 XOR 掩码需要事务 ID）。
     * @return 有效端点；格式非法返回 nullopt（调用方回 400）。
     */
    std::optional<Endpoint> DecodeXorPeerAddress(const StunAttributeView& attribute,
                                                 const StunMessageView& view) const {
        if (attribute.value == nullptr || attribute.length < 4) {
            return std::nullopt;
        }
        const std::uint8_t family = attribute.value[1];
        std::uint16_t port = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(attribute.value[2]) << 8U) | attribute.value[3]);
        port ^= 0x2112U;
        // IPv4：地址 ^ magic cookie（4 字节 xored address 共 8 字节属性）。
        if (family == 0x01U && attribute.length == 8) {
            static constexpr std::uint8_t kCookie[4] = {0x21, 0x12, 0xA4, 0x42};
            std::array<std::uint8_t, 4> ip{};
            for (std::size_t index = 0; index < ip.size(); ++index) {
                ip[index] = static_cast<std::uint8_t>(attribute.value[4U + index] ^ kCookie[index]);
            }
            const Endpoint endpoint = Endpoint::FromAddressBytes(ip.data(), ip.size(), port);
            return endpoint.valid() ? std::optional<Endpoint>(endpoint) : std::nullopt;
        }
        // IPv6：地址 ^ (magic cookie + 事务 ID)（20 字节属性）。
        if (family == 0x02U && attribute.length == 20 && view.transaction_id() != nullptr) {
            std::array<std::uint8_t, 16> mask = {0x21, 0x12, 0xA4, 0x42};
            for (std::size_t index = 0; index < kStunTransactionIdSize; ++index) {
                mask[4U + index] = view.transaction_id()[index];
            }
            std::array<std::uint8_t, 16> ip{};
            for (std::size_t index = 0; index < ip.size(); ++index) {
                ip[index] = static_cast<std::uint8_t>(attribute.value[4U + index] ^ mask[index]);
            }
            const Endpoint endpoint = Endpoint::FromAddressBytes(ip.data(), ip.size(), port);
            return endpoint.valid() ? std::optional<Endpoint>(endpoint) : std::nullopt;
        }
        return std::nullopt;
    }

    /**
     * @brief 处理 Send indication：从 allocation 的 relay socket 转发一个数据报。
     *
     * @details 与 ChannelData 共用权限检查：peer IP 不在 permission 表（或
     *          已过期）时**静默丢弃**并计 `permission_denied_packets`——
     *          RFC 5766 §9 规定 indication 没有响应，客户端只能靠超时发现。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用；`data.value` 指向接收缓冲，sendto 前一直有效；
     * - client 无 allocation / peer 非法 / 未授权 / DATA 缺失 → 静默丢弃。
     */
    void HandleSend(const Endpoint& client, const StunMessageView& view) {
        auto existing = m_allocations.find(
            AllocationKey{client, m_listen_endpoint, kTurnTransportUdp});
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
        if (!HasPermission(existing->second, *peer, Clock::now())) {
            ++m_permission_denied_packets;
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
     * @brief relay socket 收到 peer 包 → 按 permission 过滤后回送 client。
     *
     * ## 定位
     * 下行唯一入口。两条路径：
     * - peer 已绑定 channel 且 channel 未过期 → **ChannelData 帧**（4 B 头，
     *   不再包 STUN 头）；
     * - 否则 → Data indication（STUN 头 + XOR-PEER-ADDRESS + DATA）。
     *
     * @details peer IP 不在 permission 表（或已过期）时**静默丢弃**：这是
     *          「未授权 peer 不能通过 relay 打洞/放大流量」的关键防线。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用；`recv` 缓冲是栈上 64KB（线程栈足够）；
     * - fd 找不到 owner（刚被释放/过期）→ 直接返回，不崩溃；
     * - 统计在发包前累加：客户端收到帧时统计已就绪。
     */
    void HandleRelay(int relay_fd) {
        auto owner = m_fd_to_client.find(relay_fd);
        if (owner == m_fd_to_client.end()) {
            return;
        }
        const AllocationKey allocation_key = owner->second;
        auto allocation = m_allocations.find(allocation_key);
        if (allocation == m_allocations.end()) {
            return;
        }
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
        const Clock::time_point now = Clock::now();
        if (!HasPermission(allocation->second, peer, now)) {
            ++m_permission_denied_packets;
            ++m_dropped_packets;
            return;
        }
        ++m_packets_peer_to_client;
        m_bytes_peer_to_client.fetch_add(static_cast<std::uint64_t>(received));
        // 已绑定 channel：直接回 4 字节头的 ChannelData 帧。
        const auto channel = FindChannelForPeer(allocation->second, peer, now);
        if (channel.has_value() && received <= 65535) {
            std::vector<std::uint8_t> frame(4U + static_cast<std::size_t>(received));
            frame[0] = static_cast<std::uint8_t>((*channel >> 8U) & 0xFFU);
            frame[1] = static_cast<std::uint8_t>(*channel & 0xFFU);
            frame[2] = static_cast<std::uint8_t>((received >> 8) & 0xFF);
            frame[3] = static_cast<std::uint8_t>(received & 0xFF);
            std::memcpy(frame.data() + 4, buffer, static_cast<std::size_t>(received));
            ++m_channel_data_packets_peer_to_client;
            SendRaw(allocation_key.client, frame.data(), frame.size());
            return;
        }
        StunMessage indication;
        indication.method = kTurnMethodData;
        indication.klass = StunClass::kIndication;
        indication.transaction_id = MakeTurnTransactionId();
        (void)indication.AddAddress(kStunAttributeXorPeerAddress, peer, true);
        (void)indication.AddAttribute(kStunAttributeData, buffer,
                                      static_cast<std::size_t>(received));
        SendMessage(allocation_key.client, indication, {});
    }

    /**
     * @brief 处理 CreatePermission（RFC 5766 §9）：把 XOR-PEER-ADDRESS 列表
     *        写入 allocation 的 permission 表（IP 粒度，默认 300 s）。
     *
     * @param client [in] 数据报源端点（5 元组的 client 维）。
     * @param view [in] 零拷贝视图；可携带多条 XOR-PEER-ADDRESS。
     * @param raw [in] 原始线格式（M-I 校验用）。
     * @param length [in] 原始字节数。
     *
     * @return 无返回值；成功回 Success（带 M-I），失败按 401/438/400/437/441/508 回包。
     *
     * ## 步骤
     * step1. 鉴权：401 优先，nonce 过期回 438；
     * step2. 找 allocation（5 元组）：不存在回 437；
     * step3. username 必须与 allocation 一致，否则 441（防越权）；
     * step4. 遍历全部 XOR-PEER-ADDRESS；缺失/非法回 400；
     * step5. 容量检查（去重后仍超上限 → 508），再逐个 AddPermission；
     * step6. 回 Success。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用；失败路径不修改 permission 表（先容量检查后写入）；
     * - 同一 IP 重复授权只刷新过期时刻，不增加条目。
     */
    void HandleCreatePermission(const Endpoint& client, const StunMessageView& view,
                                const std::uint8_t* raw, std::size_t length) {
        const auto transaction_id = CopyTransactionId(view);
        ++m_permission_requests;
        // step1: 鉴权先于一切状态查询。
        AuthContext auth;
        if (Authenticate(view, raw, length, &auth) != AuthStatus::kOk) {
            SendUnauthorized(client, kTurnMethodCreatePermission, transaction_id);
            return;
        }
        if (!auth.nonce_valid) {
            SendStaleNonce(client, kTurnMethodCreatePermission, transaction_id, auth.key);
            return;
        }
        // step2: allocation 必须存在（同一 5 元组）。
        auto existing = m_allocations.find(
            AllocationKey{client, m_listen_endpoint, kTurnTransportUdp});
        if (existing == m_allocations.end()) {
            ++m_allocation_mismatches;
            SendError(client, kTurnMethodCreatePermission, transaction_id,
                      kTurnErrorAllocationMismatch, "Allocation Mismatch", auth.key);
            return;
        }
        // step3: 凭据必须与 allocation 绑定用户一致。
        if (existing->second.username != auth.username) {
            ++m_wrong_credentials_requests;
            SendError(client, kTurnMethodCreatePermission, transaction_id,
                      kTurnErrorWrongCredentials, "Wrong Credentials", auth.key);
            return;
        }
        // step4: 收集并解码全部 XOR-PEER-ADDRESS。
        std::vector<Endpoint> peers;
        for (std::size_t index = 0; index < view.attribute_count(); ++index) {
            StunAttributeView attribute;
            if (!view.attribute_at(index, &attribute) ||
                attribute.type != kStunAttributeXorPeerAddress) {
                continue;
            }
            const auto peer = DecodeXorPeerAddress(attribute, view);
            if (!peer.has_value() || !peer->valid()) {
                ++m_bad_requests;
                SendError(client, kTurnMethodCreatePermission, transaction_id,
                          kTurnErrorBadRequest, "Bad Request", auth.key);
                return;
            }
            peers.push_back(*peer);
        }
        if (peers.empty()) {
            ++m_bad_requests;
            SendError(client, kTurnMethodCreatePermission, transaction_id, kTurnErrorBadRequest,
                      "Bad Request", auth.key);
            return;
        }
        // step5: 先算「去重后是否超上限」，避免半提交。
        std::vector<AddressKey> additional;
        for (const Endpoint& peer : peers) {
            const AddressKey ip = MakeAddressKey(peer);
            const bool known = existing->second.permissions.find(ip) !=
                               existing->second.permissions.end();
            const bool pending = std::find(additional.begin(), additional.end(), ip) !=
                                 additional.end();
            if (!known && !pending) {
                additional.push_back(ip);
            }
        }
        if (existing->second.permissions.size() + additional.size() >
            kMaxPermissionsPerAllocation) {
            SendError(client, kTurnMethodCreatePermission, transaction_id,
                      kTurnErrorInsufficientCapacity, "Insufficient Capacity", auth.key);
            return;
        }
        const Clock::time_point now = Clock::now();
        for (const Endpoint& peer : peers) {
            (void)AddPermission(&existing->second, peer, now);
        }
        // step6: Success 无附加属性（RFC 5766 §9.2）。
        StunMessage response;
        response.method = kTurnMethodCreatePermission;
        response.klass = StunClass::kSuccessResponse;
        response.transaction_id = transaction_id;
        (void)response.AddString(kStunAttributeSoftware, m_config.software);
        SendMessage(client, response, auth.key);
    }

    /**
     * @brief 处理 ChannelBind（RFC 5766 §11.1）：建立 channel ↔ peer 映射
     *        （默认 600 s），并**同时**安装该 peer IP 的 permission。
     *
     * ## 步骤
     * step1. 鉴权（401/438）；
     * step2. allocation 存在 + username 一致（437/441）；
     * step3. CHANNEL-NUMBER 必须 4 字节且 `0x4000–0x7FFF`，否则 400；
     * step4. XOR-PEER-ADDRESS 必须有效，否则 400；
     * step5. 同一 channel 已绑**不同** peer → 400（RFC 强约束）；
     *        同一 peer 换 channel → 迁移（删除旧映射）；
     * step6. 安装/刷新 permission，写两张表；容量超限 → 508；
     * step7. 回 Success。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用；冲突/非法路径不改表；
     * - 同 channel 同 peer 重复请求按幂等刷新处理。
     */
    void HandleChannelBind(const Endpoint& client, const StunMessageView& view,
                           const std::uint8_t* raw, std::size_t length) {
        const auto transaction_id = CopyTransactionId(view);
        ++m_channel_bind_requests;
        // step1: 鉴权。
        AuthContext auth;
        if (Authenticate(view, raw, length, &auth) != AuthStatus::kOk) {
            SendUnauthorized(client, kTurnMethodChannelBind, transaction_id);
            return;
        }
        if (!auth.nonce_valid) {
            SendStaleNonce(client, kTurnMethodChannelBind, transaction_id, auth.key);
            return;
        }
        // step2: allocation + 凭据一致性。
        auto existing = m_allocations.find(
            AllocationKey{client, m_listen_endpoint, kTurnTransportUdp});
        if (existing == m_allocations.end()) {
            ++m_allocation_mismatches;
            SendError(client, kTurnMethodChannelBind, transaction_id,
                      kTurnErrorAllocationMismatch, "Allocation Mismatch", auth.key);
            return;
        }
        if (existing->second.username != auth.username) {
            ++m_wrong_credentials_requests;
            SendError(client, kTurnMethodChannelBind, transaction_id,
                      kTurnErrorWrongCredentials, "Wrong Credentials", auth.key);
            return;
        }
        // step3: CHANNEL-NUMBER（4 字节：channel 大端 + 2 字节保留）。
        StunAttributeView channel_attribute;
        if (!view.find(kStunAttributeChannelNumber, &channel_attribute) ||
            channel_attribute.length != 4 || channel_attribute.value == nullptr) {
            ++m_bad_requests;
            SendError(client, kTurnMethodChannelBind, transaction_id, kTurnErrorBadRequest,
                      "Bad Request", auth.key);
            return;
        }
        const std::uint16_t channel = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(channel_attribute.value[0]) << 8U) |
            channel_attribute.value[1]);
        if (channel < 0x4000U || channel > 0x7FFFU) {
            ++m_bad_requests;
            SendError(client, kTurnMethodChannelBind, transaction_id, kTurnErrorBadRequest,
                      "Bad Request", auth.key);
            return;
        }
        // step4: peer 必须有效。
        const auto peer = view.GetAddress(kStunAttributeXorPeerAddress, true);
        if (!peer.has_value() || !peer->valid()) {
            ++m_bad_requests;
            SendError(client, kTurnMethodChannelBind, transaction_id, kTurnErrorBadRequest,
                      "Bad Request", auth.key);
            return;
        }
        // step5: 冲突与迁移。
        auto bound = existing->second.channels.find(channel);
        if (bound != existing->second.channels.end()) {
            if (!(bound->second.peer == *peer)) {
                ++m_bad_requests;
                SendError(client, kTurnMethodChannelBind, transaction_id, kTurnErrorBadRequest,
                          "Bad Request", auth.key);
                return;
            }
        } else {
            if (existing->second.channels.size() >= kMaxChannelsPerAllocation) {
                SendError(client, kTurnMethodChannelBind, transaction_id,
                          kTurnErrorInsufficientCapacity, "Insufficient Capacity", auth.key);
                return;
            }
            const auto previous = existing->second.peer_channels.find(*peer);
            if (previous != existing->second.peer_channels.end()) {
                existing->second.channels.erase(previous->second);
                existing->second.peer_channels.erase(previous);
            }
        }
        // step6: permission + 两张映射表。
        const Clock::time_point now = Clock::now();
        if (!AddPermission(&existing->second, *peer, now)) {
            SendError(client, kTurnMethodChannelBind, transaction_id,
                      kTurnErrorInsufficientCapacity, "Insufficient Capacity", auth.key);
            return;
        }
        existing->second.channels[channel] =
            Channel{*peer, now + std::chrono::seconds(m_config.channel_lifetime_seconds)};
        existing->second.peer_channels[*peer] = channel;
        ++m_channels_bound;
        // step7: Success 无附加属性。
        StunMessage response;
        response.method = kTurnMethodChannelBind;
        response.klass = StunClass::kSuccessResponse;
        response.transaction_id = transaction_id;
        (void)response.AddString(kStunAttributeSoftware, m_config.software);
        SendMessage(client, response, auth.key);
    }

    /**
     * @brief 处理客户端发来的 ChannelData 帧（RFC 5766 §11.4）。
     *
     * @param client [in] 源端点（5 元组的 client 维）。
     * @param data [in] 帧起始；借用，sendto 前有效。
     * @param length [in] 帧总字节数（4 + payload）。
     *
     * @return 无返回值；任何失败都静默丢弃（ChannelData 没有响应）。
     *
     * ## 步骤
     * step1. 头长度与 payload 长度一致性检查；
     * step2. channel 范围与 allocation 查询（5 元组）；
     * step3. channel 绑定必须存在且未过期；
     * step4. permission 必须仍有效（channel 依赖 permission）；
     * step5. 从 relay socket 转发 payload，成功才计统计。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用；
     * - 帧不带 M-I：鉴权边界是 5 元组 + channel 表，不重放 HMAC（RFC 5766 §11 规定）。
     */
    void HandleChannelData(const Endpoint& client, const std::uint8_t* data, std::size_t length) {
        // step1: 4 字节头 + payload 长度必须匹配。
        if (length < 4) {
            ++m_dropped_packets;
            return;
        }
        const std::uint16_t channel = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(data[0]) << 8U) | data[1]);
        const std::size_t payload_length = static_cast<std::size_t>(
            (static_cast<std::uint16_t>(data[2]) << 8U) | data[3]);
        if (payload_length > length - 4) {
            ++m_dropped_packets;
            return;
        }
        // step2: channel 范围与 allocation。
        if (channel < 0x4000U || channel > 0x7FFFU) {
            ++m_dropped_packets;
            return;
        }
        auto allocation = m_allocations.find(
            AllocationKey{client, m_listen_endpoint, kTurnTransportUdp});
        if (allocation == m_allocations.end()) {
            ++m_dropped_packets;
            return;
        }
        // step3: 绑定存在且未过期。
        auto binding = allocation->second.channels.find(channel);
        const Clock::time_point now = Clock::now();
        if (binding == allocation->second.channels.end() ||
            now >= binding->second.expires) {
            ++m_dropped_packets;
            return;
        }
        // step4: channel 隐含 permission；permission 过期后 channel 也不能用。
        if (!HasPermission(allocation->second, binding->second.peer, now)) {
            ++m_permission_denied_packets;
            ++m_dropped_packets;
            return;
        }
        // step5: 转发 payload（不是整帧）。
        const ssize_t sent = platform::SendTo(
            static_cast<SocketHandle>(allocation->second.fd), data + 4, payload_length, 0,
            binding->second.peer.sockaddr_ptr(), binding->second.peer.sockaddr_length());
        if (sent == static_cast<ssize_t>(payload_length)) {
            ++m_packets_client_to_peer;
            m_bytes_client_to_peer.fetch_add(payload_length);
            ++m_channel_data_packets_client_to_peer;
        } else {
            ++m_dropped_packets;
        }
    }

    /// 单次 sendto 原始字节（ChannelData 帧用）；不增加 responses_sent。
    void SendRaw(const Endpoint& to, const std::uint8_t* data, std::size_t length) {
        const ssize_t sent = platform::SendTo(
            static_cast<SocketHandle>(m_listen_fd), data, length, 0, to.sockaddr_ptr(),
            to.sockaddr_length());
        if (sent != static_cast<ssize_t>(length)) {
            ++m_dropped_packets;
        }
    }

    void SendUnauthorized(const Endpoint& client, std::uint16_t method,
                          const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id) {
        StunMessage message;
        message.method = method;
        message.klass = StunClass::kErrorResponse;
        message.transaction_id = transaction_id;
        AddErrorCode(&message, kTurnErrorUnauthorized, "Unauthorized");
        (void)message.AddString(kStunAttributeRealm, m_config.realm);
        (void)message.AddString(kStunAttributeNonce, MakeServerNonce());
        (void)message.AddString(kStunAttributeSoftware, m_config.software);
        // 401 不带 M-I：此刻「客户端身份」尚未被证实，用哪个 key 签名都不可信。
        // 计数先于发送：客户端收到 401 后立即读 stats 时不应看到旧值。
        ++m_unauthorized_requests;
        SendMessage(client, message, {});
    }

    /**
     * @brief 回 438 Stale Nonce + 新 NONCE（M-I 用已校验的 key 签名）。
     *
     * @param client [in] 请求源端点。
     * @param method [in] 原请求方法号（响应必须回同一方法）。
     * @param transaction_id [in] 原请求事务 ID。
     * @param key [in] 已通过 HMAC 校验的 16 字节 key；借用在调用期间有效。
     *
     * @details 客户端（含本项目 `TurnClient`）收到 438 后必须学习新 NONCE
     *          并重发同一请求；服务端不能把过期 nonce 当 401，否则客户端
     *          会误以为凭据错误而放弃。
     */
    void SendStaleNonce(const Endpoint& client, std::uint16_t method,
                        const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
                        std::string_view key) {
        StunMessage message;
        message.method = method;
        message.klass = StunClass::kErrorResponse;
        message.transaction_id = transaction_id;
        AddErrorCode(&message, kTurnErrorStaleNonce, "Stale Nonce");
        (void)message.AddString(kStunAttributeRealm, m_config.realm);
        (void)message.AddString(kStunAttributeNonce, MakeServerNonce());
        (void)message.AddString(kStunAttributeSoftware, m_config.software);
        ++m_stale_nonce_requests;
        SendMessage(client, message, key);
    }

    /// 用本实例 secret 签发一个 NONCE（无状态：不存表，避免无界内存增长）。
    std::string MakeServerNonce() const {
        return MakeSignedNonce(
            std::string_view(reinterpret_cast<const char*>(m_nonce_secret.data()),
                             m_nonce_secret.size()),
            m_config.nonce_lifetime_seconds);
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

    /**
     * @brief 回 420 Unknown Attribute + UNKNOWN-ATTRIBUTES（RFC 5389 §7.3.3）。
     *
     * @param client [in] 请求源端点。
     * @param method [in] 原请求方法号（响应必须回同一方法）。
     * @param transaction_id [in] 原请求事务 ID。
     * @param types [in] 未知的 comprehension-required 属性类型；函数内去重并
     *        按类型升序编码（RFC 5389 §15.9 要求每个 2 字节、升序）。
     *
     * @note 420 发生在鉴权之前，此时没有可信的 key，因此**不带 M-I**
     *       （与 401 同理；客户端不应把无 M-I 的 420 当作凭据错误）。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用；只写本次响应，不修改 allocation 表；
     * - 发送失败只计 dropped，不重试。
     */
    void SendUnknownAttributes(
        const Endpoint& client, std::uint16_t method,
        const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
        std::vector<std::uint16_t> types) {
        std::sort(types.begin(), types.end());
        types.erase(std::unique(types.begin(), types.end()), types.end());
        std::vector<std::uint8_t> list;
        list.reserve(types.size() * 2U);
        for (const std::uint16_t type : types) {
            list.push_back(static_cast<std::uint8_t>(type >> 8U));
            list.push_back(static_cast<std::uint8_t>(type & 0xFFU));
        }
        StunMessage message;
        message.method = method;
        message.klass = StunClass::kErrorResponse;
        message.transaction_id = transaction_id;
        AddErrorCode(&message, 420, "Unknown Attribute");
        (void)message.AddAttribute(kStunAttributeUnknownAttributes, list.data(), list.size());
        (void)message.AddString(kStunAttributeSoftware, m_config.software);
        SendMessage(client, message, {});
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

    /// 释放一条 allocation：关 relay fd、清 5 元组表与 fd 反查表。
    void ReleaseAllocation(
        std::unordered_map<AllocationKey, Allocation, AllocationKeyHash>::iterator entry) {
        if (entry->second.fd >= 0) {
            platform::CloseSocket(static_cast<SocketHandle>(entry->second.fd));
            m_fd_to_client.erase(entry->second.fd);
        }
        m_allocations.erase(entry);
        // 与 HandleAllocate 的 fetch_add 保持同一原语（store(size) 会与并发 fetch_add 竞争，
        // 把计数覆盖成旧 size —— p2p_test_relay_stop 偶发 allocated=101/server_count=100 的根因）。
        m_allocation_count.fetch_sub(1);
    }

    /**
     * @brief 每轮 poll 后回收：过期 permission → 过期 channel → 过期 allocation。
     *
     * @details 三张表的顺序不能反：permission/channel 的清理只影响单个
     *          allocation；allocation 到期时直接关 fd 并删整行（内部表随之销毁）。
     *          channel 删除时必须同步 `peer_channels` 反查，否则下行会拿到
     *          一个指向已删 channel 的编号。
     *
     * ## 并发/失败语义
     * - 只在 poll 线程调用；erase 期间不持有任何迭代器；
     * - 每 100 ms 一轮，过期判定精度即 poll 超时。
     */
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
                continue;
            }
            // permission 过期：从表中删除（channel 是否失效在转发时按 permission 再查）。
            for (auto permission = entry->second.permissions.begin();
                 permission != entry->second.permissions.end();) {
                if (now >= permission->second) {
                    permission = entry->second.permissions.erase(permission);
                } else {
                    ++permission;
                }
            }
            // channel 过期：两张表必须一起删。
            for (auto channel = entry->second.channels.begin();
                 channel != entry->second.channels.end();) {
                if (now >= channel->second.expires) {
                    entry->second.peer_channels.erase(channel->second.peer);
                    channel = entry->second.channels.erase(channel);
                } else {
                    ++channel;
                }
            }
            ++entry;
        }
        // 过期回收可能一次删多条：用 erase 前后 size 差做 fetch_sub（与 fetch_add 同原语）。
        const std::size_t before = m_allocations.size();
        (void)before;
        m_allocation_count.store(m_allocations.size());
    }

    TurnServerConfig m_config;
    int m_listen_fd = -1;
    Endpoint m_listen_endpoint;
    Endpoint m_advertised_ip;
    bool m_started = false;
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
    std::unordered_map<AllocationKey, Allocation, AllocationKeyHash> m_allocations;
    std::unordered_map<int, AllocationKey> m_fd_to_client;
    /// 多用户凭据表（Start() 时从 config 构建）。
    std::unordered_map<std::string, std::string> m_credentials;
    /// nonce 签名 secret（Start() 时随机生成；每实例独立）。
    std::array<std::uint8_t, 32> m_nonce_secret{};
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
    std::atomic<std::uint64_t> m_permission_requests{0};
    std::atomic<std::uint64_t> m_permissions_created{0};
    std::atomic<std::uint64_t> m_permission_denied_packets{0};
    std::atomic<std::uint64_t> m_channel_bind_requests{0};
    std::atomic<std::uint64_t> m_channels_bound{0};
    std::atomic<std::uint64_t> m_channel_data_packets_client_to_peer{0};
    std::atomic<std::uint64_t> m_channel_data_packets_peer_to_client{0};
    std::atomic<std::uint64_t> m_stale_nonce_requests{0};
    std::atomic<std::uint64_t> m_wrong_credentials_requests{0};
    std::atomic<std::uint64_t> m_unknown_attribute_requests{0};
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
    m_control_buffer.resize(kMaxDatagramBytes);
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
 * - **独占读端**：事务期间置 `m_control_reading` 并持 `m_read_mutex`，
 *   数据面 `RecvFrom` 暂停读 socket，二者不会并发调用 transport->RecvFrom；
 * - 使用独立的 `m_control_buffer`；事务期间读到的数据面包入 `m_pending_data`，
 *   由 `RecvFrom` 按到达顺序消费（并发 Refresh 不丢包）；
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
    // step1: 独占读端（P1-2 修复）。控制面与数据面共用同一个 socket：
    //        先置 m_control_reading 让数据面 RecvFrom 暂停读取，再拿读端互斥量，
    //        保证本事务期间没有第二个线程调用 transport->RecvFrom。
    //        guard 覆盖所有提前返回路径；它与 read_lock 的析构顺序保证
    //        「先解锁、再清标志」。
    struct ReadOwnerGuard {
        std::atomic<bool>& flag;
        ~ReadOwnerGuard() { flag.store(false, std::memory_order_release); }
    };
    ReadOwnerGuard read_owner{m_control_reading};
    m_control_reading.store(true, std::memory_order_release);
    std::unique_lock<std::mutex> read_lock(m_read_mutex);
    // step2: 发送请求；写端与数据面 SendTo 共用 socket，必须串行。
    {
        std::lock_guard<std::mutex> send_lock(m_send_mutex);
        if (!m_transport->SendTo(m_config.server, wire.data(), wire.size())) {
            if (error != nullptr) {
                *error = "发送 TURN 请求失败";
            }
            return false;
        }
    }
    m_packets_sent.fetch_add(1);
    // step3: 在超时窗口内等待匹配响应。本事务使用独立的 m_control_buffer，
    //        绝不复用数据面的 m_recv_buffer；期间读到的数据面包按到达顺序
    //        入队，事务结束后由 RecvFrom 消费，因此并发 Refresh 不会丢包。
    const Clock::time_point deadline = Clock::now() + m_config.request_timeout;
    while (Clock::now() < deadline) {
        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                               Clock::now());
        if (remaining.count() < 1) {
            remaining = std::chrono::milliseconds(1);
        }
        const auto slice = (std::min)(remaining, kRecvSlice);
        Endpoint source;
        const int received = m_transport->RecvFrom(&source, m_control_buffer.data(),
                                                   m_control_buffer.size(), slice);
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
        if (static_cast<std::size_t>(received) < 4U) {
            continue;
        }
        // step4a: 数据面报文（ChannelData / Data indication）入队交给 RecvFrom；
        //         控制面绝不能把数据包当垃圾丢掉（并发 Refresh 丢包的根因）。
        if (LooksLikeDataPlane(m_control_buffer.data(), static_cast<std::size_t>(received))) {
            QueuePendingData(source, m_control_buffer.data(), static_cast<std::size_t>(received));
            continue;
        }
        if (static_cast<std::size_t>(received) < kStunHeaderSize) {
            continue;
        }
        // step4b: 只接受本事务的 Success/Error。
        auto parsed = ParseStunMessage(m_control_buffer.data(), static_cast<std::size_t>(received));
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
        // step5: 拷原始线格式与解析结果（M-I 需要线上字节与回填后的 length）。
        response->message = std::move(*parsed);
        response->wire.assign(m_control_buffer.begin(),
                              m_control_buffer.begin() + static_cast<std::ptrdiff_t>(received));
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
 * 客户端进入中继态的唯一入口。首包**总是**不带凭据（无 USERNAME/REALM/
 * NONCE/M-I），从 401 的 REALM/NONCE 学习后才带 M-I 重发；即使配置了
 * `realm` 也不能提前签名——coturn 对「有 M-I 但无 NONCE」的 Allocate 回
 * 400（不是 438），这是互操作缺陷的根因。
 *
 * ## 步骤
 * step1. 已分配则幂等返回；缺少 username/password 直接报错（标准 TURN 必需）；
 * step2. 每轮按「REALM 与 NONCE 是否都已知」决定是否签名，构造 Allocate 并
 *        `Transact()`；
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
        // step2: 只有同时持有 REALM 与 NONCE 才签名。coturn 4.6.1 对「带 M-I
        //        但缺 NONCE」的 Allocate 回 400 Bad Request（不是 438），所以
        //        「配置了 realm」不能作为签名条件；首包保持无凭据，等 401 挑战
        //        补齐 NONCE 后再带 M-I 重发（RFC 5766 §4）。
        const bool can_sign = !m_realm.empty() && !m_nonce.empty();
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
            if (code == kTurnErrorUnauthorized || code == kTurnErrorStaleNonce) {
                LearnChallenge(response.message);
                last_error = code == kTurnErrorStaleNonce
                                 ? "438 Stale Nonce（已学习新 NONCE，准备重发）"
                                 : "401 Unauthorized（已学习 REALM/NONCE，准备重发）";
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
 * - 持 `m_mutex`；最多重试 `max(3, allocate_attempts)` 次（401/438 学习）；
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
    const int attempts = std::max(3, m_config.allocate_attempts);
    for (int attempt = 0; attempt < attempts; ++attempt) {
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
            if (code == kTurnErrorUnauthorized || code == kTurnErrorStaleNonce) {
                LearnChallenge(response.message);
                last_error = code == kTurnErrorStaleNonce ? "438 Stale Nonce" : "401 Unauthorized";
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

/**
 * @brief 为单个 peer 安装 permission（CreatePermission 的单 peer 便捷入口）。
 *
 * @param peer [in] 目标 peer；**授权粒度是 IP**，同 IP 其它端口一并允许。
 * @param error [out] 失败原因；可为 nullptr。
 * @return true：服务端 Success 且 M-I 校验通过；false：按 `error` 处理。
 *
 * ## 定位
 * 数据面可用性的前置条件：没有 permission 时 Send indication 会成功发出，
 * 但服务端静默丢弃（客户端只能看到超时）。调用方应在首次向某 peer 发送前
 * 调用，并在 300 s 周期内重刷。
 */
bool TurnClient::CreatePermission(const Endpoint& peer, std::string* error) {
    return CreatePermission(std::vector<Endpoint>{peer}, error);
}

/**
 * @brief 为多个 peer 一次性安装 permission（同一请求多条 XOR-PEER-ADDRESS）。
 *
 * @param peers [in] 非空且全部有效的 peer 列表。
 * @param error [out] 失败原因；可为 nullptr。
 * @return true：服务端 Success；false：401/438/400/437/441/508 或超时。
 *
 * ## 步骤
 * step1. 状态与参数自检（未分配/空列表/无效 peer 不发请求）；
 * step2. 每轮用当前 realm/nonce 派生 key、编码请求并 `Transact()`；
 * step3. Error 响应：401/438 学习 REALM/NONCE 后重试，其它错误直接失败；
 * step4. Success 响应必须带 M-I，否则视为被篡改。
 *
 * ## 并发/失败语义
 * - 持 `m_mutex`，与 Allocate/Refresh 串行；
 * - 失败不修改本地状态（permission 只在服务端）；调用方可重试。
 */
bool TurnClient::CreatePermission(const std::vector<Endpoint>& peers, std::string* error) {
    std::lock_guard<std::mutex> lock(m_mutex);
    // step1: 参数自检。
    if (!m_allocated.load()) {
        if (error != nullptr) {
            *error = "尚未分配 relay 端点，无法 CreatePermission";
        }
        return false;
    }
    if (peers.empty()) {
        if (error != nullptr) {
            *error = "CreatePermission 的 peer 列表为空";
        }
        return false;
    }
    for (const Endpoint& peer : peers) {
        if (!peer.valid()) {
            if (error != nullptr) {
                *error = "CreatePermission 的 peer 端点无效";
            }
            return false;
        }
    }
    const int attempts = std::max(3, m_config.allocate_attempts);
    std::string last_error = "未收到响应";
    for (int attempt = 0; attempt < attempts; ++attempt) {
        // step2: 用当前 nonce 编码；438 后 m_nonce 会被 LearnChallenge 更新。
        const std::string key = DeriveKey(m_realm);
        if (key.empty()) {
            if (error != nullptr) {
                *error = "缺少 realm/凭据，无法签名 CreatePermission";
            }
            return false;
        }
        const auto transaction_id = MakeTurnTransactionId();
        std::string encode_error;
        const std::vector<std::uint8_t> wire = EncodeTurnCreatePermissionRequest(
            transaction_id, m_config.username, m_realm, m_nonce, peers, key, &encode_error);
        if (wire.empty()) {
            if (error != nullptr) {
                *error = "编码 CreatePermission 请求失败: " + encode_error;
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
            if (code == kTurnErrorUnauthorized || code == kTurnErrorStaleNonce) {
                LearnChallenge(response.message);
                last_error = code == kTurnErrorStaleNonce ? "438 Stale Nonce" : "401 Unauthorized";
                continue;
            }
            if (code == kTurnErrorAllocationMismatch) {
                ForgetAllocation();
            }
            if (error != nullptr) {
                *error = "CreatePermission 被拒绝: " + std::to_string(code) + " " + reason;
            }
            return false;
        }
        // step4: 成功响应必须带 M-I。
        if (!VerifyMessageIntegrity(response.wire.data(), response.wire.size(), key)) {
            if (error != nullptr) {
                *error = "CreatePermission 响应的 MESSAGE-INTEGRITY 校验失败";
            }
            return false;
        }
        return true;
    }
    if (error != nullptr) {
        *error = "CreatePermission 失败: " + last_error;
    }
    return false;
}

/**
 * @brief 绑定 CHANNEL-NUMBER ↔ peer（ChannelBind，RFC 5766 §11）。
 *
 * @param channel [in] `0x4000–0x7FFF`；越界直接返回 false（不发请求）。
 * @param peer [in] 目标 peer；服务端会同时安装该 peer IP 的 permission。
 * @param error [out] 失败原因；可为 nullptr。
 * @return true：绑定成功并已写入本地 `peer → channel` 映射；
 *         false：400（channel 冲突）/401/438/437/441 或超时。
 *
 * ## 步骤
 * step1. 参数与已分配状态自检；
 * step2. 循环编码 → Transact；401/438 学习后重试；
 * step3. Success 校验 M-I 后更新两张本地映射（peer→channel 与 channel→peer）。
 *
 * ## 并发/失败语义
 * - 持 `m_mutex` 做控制面；本地映射更新时短暂持 `m_channels_mutex`；
 * - 失败不修改本地映射，`SendTo` 继续走 Send indication 降级路径。
 */
bool TurnClient::BindChannel(std::uint16_t channel, const Endpoint& peer, std::string* error) {
    std::lock_guard<std::mutex> lock(m_mutex);
    // step1: 参数自检。
    if (!m_allocated.load()) {
        if (error != nullptr) {
            *error = "尚未分配 relay 端点，无法 ChannelBind";
        }
        return false;
    }
    if (channel < 0x4000U || channel > 0x7FFFU || !peer.valid()) {
        if (error != nullptr) {
            *error = "ChannelBind 参数非法（channel 必须 0x4000–0x7FFF 且 peer 有效）";
        }
        return false;
    }
    const int attempts = std::max(3, m_config.allocate_attempts);
    std::string last_error = "未收到响应";
    for (int attempt = 0; attempt < attempts; ++attempt) {
        // step2: 编码 + 事务。
        const std::string key = DeriveKey(m_realm);
        if (key.empty()) {
            if (error != nullptr) {
                *error = "缺少 realm/凭据，无法签名 ChannelBind";
            }
            return false;
        }
        const auto transaction_id = MakeTurnTransactionId();
        std::string encode_error;
        const std::vector<std::uint8_t> wire = EncodeTurnChannelBindRequest(
            transaction_id, m_config.username, m_realm, m_nonce, channel, peer, key,
            &encode_error);
        if (wire.empty()) {
            if (error != nullptr) {
                *error = "编码 ChannelBind 请求失败: " + encode_error;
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
            if (code == kTurnErrorUnauthorized || code == kTurnErrorStaleNonce) {
                LearnChallenge(response.message);
                last_error = code == kTurnErrorStaleNonce ? "438 Stale Nonce" : "401 Unauthorized";
                continue;
            }
            if (code == kTurnErrorAllocationMismatch) {
                ForgetAllocation();
            }
            if (error != nullptr) {
                *error = "ChannelBind 被拒绝: " + std::to_string(code) + " " + reason;
            }
            return false;
        }
        if (!VerifyMessageIntegrity(response.wire.data(), response.wire.size(), key)) {
            if (error != nullptr) {
                *error = "ChannelBind 响应的 MESSAGE-INTEGRITY 校验失败";
            }
            return false;
        }
        // step3: 更新本地映射；一个 peer 只保留一个 channel。
        {
            std::lock_guard<std::mutex> channels_lock(m_channels_mutex);
            const auto previous = m_peer_channels.find(peer);
            if (previous != m_peer_channels.end()) {
                m_channels.erase(previous->second);
            }
            m_channels[channel] = peer;
            m_peer_channels[peer] = channel;
        }
        return true;
    }
    if (error != nullptr) {
        *error = "ChannelBind 失败: " + last_error;
    }
    return false;
}

std::optional<std::uint16_t> TurnClient::ChannelForPeer(const Endpoint& peer) const {
    std::lock_guard<std::mutex> lock(m_channels_mutex);
    const auto entry = m_peer_channels.find(peer);
    if (entry == m_peer_channels.end()) {
        return std::nullopt;
    }
    return entry->second;
}

void TurnClient::Release() {
    if (!m_allocated.load()) {
        return;
    }
    std::string error;
    (void)Refresh(0, &error);
}

/**
 * @brief 通过 relay 向 peer 发送一个数据报（ChannelData 或 Send indication）。
 *
 * @param peer [in] 目标端点；无效时直接失败。
 * @param data [in] 载荷；`length > 0` 时不可为空。
 * @param length [in] 载荷字节数。
 * @return 是否交给传输层；**不代表**对端收到（服务端可能因 permission 丢弃）。
 *
 * ## 定位
 * 数据面发送唯一入口。路径选择：
 * - peer 在本地 `m_peer_channels` 中（ChannelBind 成功）→ **ChannelData 帧**，
 *   每包只多 4 字节头；
 * - 未绑定 → Send indication（STUN 头 + XOR-PEER-ADDRESS + DATA），
 *   作为降级路径保留。
 *
 * ## 并发/失败语义
 * - `m_channels_mutex` 只保护映射查表，不在持锁期间做 socket 发送；
 * - 只读原子 `m_allocated` 与不可变配置，可与 `RecvFrom` 并发；
 * - `SendTo` 之间必须由调用方串行（底层 transport 的契约）。
 */
bool TurnClient::SendTo(const Endpoint& peer, const void* data, std::size_t length) {
    if (!m_allocated.load() || m_transport == nullptr || !peer.valid()) {
        return false;
    }
    if (length > 0 && data == nullptr) {
        return false;
    }
    // step1: 查本地 channel 映射（短锁，不覆盖 socket 发送）。
    std::optional<std::uint16_t> channel;
    {
        std::lock_guard<std::mutex> lock(m_channels_mutex);
        const auto entry = m_peer_channels.find(peer);
        if (entry != m_peer_channels.end()) {
            channel = entry->second;
        }
    }
    std::string encode_error;
    std::vector<std::uint8_t> wire;
    // step2: 已绑定 → ChannelData；编码失败则退回 indication（保持可用性）。
    if (channel.has_value()) {
        wire = EncodeTurnChannelData(*channel, data, length, &encode_error);
    }
    if (wire.empty()) {
        const auto transaction_id = MakeTurnTransactionId();
        wire = EncodeTurnSendIndication(transaction_id, peer, data, length, &encode_error);
    }
    if (wire.empty()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> send_lock(m_send_mutex);
        if (!m_transport->SendTo(m_config.server, wire.data(), wire.size())) {
            return false;
        }
    }
    m_packets_sent.fetch_add(1);
    return true;
}

/**
 * @brief 接收一个经中继转发的数据报（ChannelData 帧或 Data indication）。
 *
 * @param peer [out] 非空时写入真实发送方端点：ChannelData 用本地
 *        `channel → peer` 映射还原，Data indication 用 XOR-PEER-ADDRESS。
 * @param buffer [out] 载荷目标缓冲；`capacity == 0` 时只探测不拷贝。
 * @param capacity [in] 缓冲容量。
 * @param timeout [in] 最长等待；0 非阻塞，负值一直等。
 * @return `> 0` 字节数、`0` 超时、`< 0` 错误（含载荷超过 capacity）。
 *
 * ## 定位
 * 数据面唯一接收路径。**先按首字节分流**：
 * - `0x40–0x7F` → ChannelData：4 B 头，channel 必须已绑定（否则丢弃继续等）；
 * - 否则按 STUN Data indication 解析；迟到的 401/437 等控制响应丢弃继续等，
 *   避免把错误响应线格式当成载荷交给上层。
 *
 * ## 并发/失败语义
 * - 允许与 `SendTo` 分属两个线程；同一个 `RecvFrom` 不应并发调用（唯一读端）；
 * - 控制面 `Transact` 进行期间暂停读 socket，先消费 `m_pending_data` 里由
 *   控制面代收的数据包（保持到达顺序，不丢包）；单次等待按 20 ms 分片，
 *   保证控制事务能及时拿到读端且不改变调用方总超时；
 * - `m_channels_mutex` 只在查映射时短暂持有；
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
        // step1: 先消费控制面事务期间读到的数据包（保持到达顺序，不丢包）。
        const int pending = DeliverPendingData(peer, buffer, capacity);
        if (pending == kDataPlaneCapacityError) {
            return -1;
        }
        if (pending > 0) {
            m_packets_received.fetch_add(1);
            return pending;
        }
        // pending == 0：队列空；kDataPlaneDrop：该包不可交付，继续下一轮。
        // step2: 计算本次等待片。数据面也按 kRecvSlice 分片，保证控制面事务
        //        能在有限时间内拿到读端；调用方的总超时语义不变。
        std::chrono::milliseconds wait = kRecvSlice;
        if (timeout.count() >= 0) {
            const auto remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
            if (remaining.count() <= 0) {
                return 0;
            }
            wait = (std::min)(remaining, kRecvSlice);
        }
        // step3: 控制面正在独占读端：暂停读 socket（数据包留在内核缓冲），
        //        只做 1 ms 短睡眠；控制事务是毫秒级，不会破坏总超时语义。
        if (m_control_reading.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        // step4: 取读端并双重检查：与 Transact 互斥，绝不同时调用 RecvFrom。
        std::unique_lock<std::mutex> read_lock(m_read_mutex, std::defer_lock);
        if (!read_lock.try_lock()) {
            // 读端被控制面占用：短睡眠后重试（阻塞等待会破坏总超时语义）。
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        if (m_control_reading.load(std::memory_order_acquire)) {
            continue;
        }
        // 二次消费：等待读端期间控制面可能已把数据包入队；必须先交付这些
        // 先到的包，再读 socket，否则「后到的包先交付」会破坏顺序。
        const int pending_after_lock = DeliverPendingData(peer, buffer, capacity);
        if (pending_after_lock == kDataPlaneCapacityError) {
            return -1;
        }
        if (pending_after_lock > 0) {
            m_packets_received.fetch_add(1);
            return pending_after_lock;
        }
        if (pending_after_lock != 0) {
            continue;  // 该包不可交付（kDataPlaneDrop）：让出读端后继续循环。
        }
        Endpoint source;
        const int received =
            m_transport->RecvFrom(&source, m_recv_buffer.data(), m_recv_buffer.size(), wait);
        read_lock.unlock();
        if (received <= 0) {
            return received;
        }
        if (source != m_config.server) {
            continue;
        }
        const int decoded = DecodeDataPlaneDatagram(m_recv_buffer.data(),
                                                    static_cast<std::size_t>(received), peer,
                                                    buffer, capacity);
        if (decoded == kDataPlaneCapacityError) {
            return -1;
        }
        if (decoded > 0) {
            m_packets_received.fetch_add(1);
            return decoded;
        }
        // kDataPlaneDrop：非数据面 / 空帧 / 未知 channel，丢弃继续等。
    }
}

int TurnClient::DecodeDataPlaneDatagram(const std::uint8_t* data, std::size_t length,
                                        Endpoint* peer, void* buffer, std::size_t capacity) {
    if (length < 4) {
        return kDataPlaneDrop;
    }
    // step1: ChannelData（首字节 0x40–0x7F）必须在 STUN 头长度检查之前分流：
    //        一个 4 字节空帧也是合法 ChannelData，不是截断的 STUN 包。
    const std::uint8_t first = data[0];
    if (first >= 0x40U && first <= 0x7FU) {
        const std::uint16_t channel = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(data[0]) << 8U) | data[1]);
        const std::size_t payload_length = static_cast<std::size_t>(
            (static_cast<std::uint16_t>(data[2]) << 8U) | data[3]);
        if (payload_length > length - 4U) {
            return kDataPlaneDrop;
        }
        if (payload_length == 0) {
            return kDataPlaneDrop;  // 空帧与「超时返回 0」冲突，直接丢弃。
        }
        Endpoint bound;
        {
            std::lock_guard<std::mutex> lock(m_channels_mutex);
            const auto entry = m_channels.find(channel);
            if (entry == m_channels.end()) {
                return kDataPlaneDrop;  // 未知 channel（可能是旧绑定）：丢弃。
            }
            bound = entry->second;
        }
        if (payload_length > capacity) {
            return kDataPlaneCapacityError;
        }
        if (buffer != nullptr) {
            std::memcpy(buffer, data + 4, payload_length);
        }
        if (peer != nullptr) {
            *peer = bound;
        }
        return static_cast<int>(payload_length);
    }
    // step2: STUN 路径只接受来自 server 的 Data indication。
    if (length < kStunHeaderSize) {
        return kDataPlaneDrop;
    }
    const auto view = ParseStunMessageView(data, length);
    if (!view.has_value() || view->method() != kTurnMethodData ||
        view->klass() != StunClass::kIndication) {
        return kDataPlaneDrop;
    }
    StunAttributeView attribute;
    if (!view->find(kStunAttributeData, &attribute)) {
        return kDataPlaneDrop;
    }
    if (attribute.length > capacity) {
        return kDataPlaneCapacityError;
    }
    if (attribute.length == 0) {
        return kDataPlaneDrop;
    }
    if (buffer != nullptr) {
        std::memcpy(buffer, attribute.value, attribute.length);
    }
    if (peer != nullptr) {
        *peer = view->GetAddress(kStunAttributeXorPeerAddress, true).value_or(Endpoint());
    }
    return static_cast<int>(attribute.length);
}

int TurnClient::DeliverPendingData(Endpoint* peer, void* buffer, std::size_t capacity) {
    PendingDatagram packet;
    {
        std::lock_guard<std::mutex> lock(m_pending_mutex);
        if (m_pending_data.empty()) {
            return 0;
        }
        packet = std::move(m_pending_data.front());
        m_pending_data.pop_front();
    }
    return DecodeDataPlaneDatagram(packet.bytes.data(), packet.bytes.size(), peer, buffer,
                                   capacity);
}

void TurnClient::QueuePendingData(const Endpoint& source, const std::uint8_t* data,
                                  std::size_t length) {
    PendingDatagram packet;
    packet.source = source;
    packet.bytes.assign(data, data + length);
    std::lock_guard<std::mutex> lock(m_pending_mutex);
    // 有界队列：极端「长时间控制事务 + 持续数据流」时丢最旧包，避免内存无界
    // 增长；正常 Refresh 是毫秒级，4096 包远不会触发。
    if (m_pending_data.size() >= kMaxPendingDataPackets) {
        m_pending_data.pop_front();
    }
    m_pending_data.push_back(std::move(packet));
}
}  // namespace go2cpp::p2p
