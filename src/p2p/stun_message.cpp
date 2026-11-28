/**
 * @file stun_message.cpp
 * @brief RFC 5389 STUN 消息编解码实现。
 * @author go2cpp contributors
 * @date 2026-10-31
 * @copyright MIT License
 */

#include "go2cpp/p2p/stun_message.hpp"

#include <algorithm>
#include <cstring>

#include "go2cpp/p2p/random.hpp"

namespace go2cpp::p2p {
namespace {

std::uint16_t ReadU16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8U) |
                                      static_cast<std::uint16_t>(data[1]));
}

std::uint32_t ReadU32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) | static_cast<std::uint32_t>(data[3]);
}

std::uint64_t ReadU64(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint64_t>(ReadU32(data)) << 32U) | ReadU32(data + 4);
}

/// XOR-MAPPED-ADDRESS 的掩码：IPv4 = cookie；IPv6 = cookie + transaction id。
std::array<std::uint8_t, 16> XorMask(
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id) noexcept {
    std::array<std::uint8_t, 16> mask{};
    mask[0] = static_cast<std::uint8_t>((kStunMagicCookie >> 24U) & 0xFFU);
    mask[1] = static_cast<std::uint8_t>((kStunMagicCookie >> 16U) & 0xFFU);
    mask[2] = static_cast<std::uint8_t>((kStunMagicCookie >> 8U) & 0xFFU);
    mask[3] = static_cast<std::uint8_t>(kStunMagicCookie & 0xFFU);
    std::copy(transaction_id.begin(), transaction_id.end(), mask.begin() + 4);
    return mask;
}

constexpr char kSoftwareName[] = "go2cpp-p2p/1.0";
constexpr std::size_t kSoftwareSize = sizeof(kSoftwareName) - 1;
constexpr std::size_t kSoftwarePadded = (kSoftwareSize + 3U) & ~std::size_t{3};

/// XOR-MAPPED-ADDRESS 的掩码（指针版，避免每属性构造 array）。
std::array<std::uint8_t, 16> XorMaskFrom(const std::uint8_t* transaction_id) noexcept {
    std::array<std::uint8_t, 16> mask{};
    mask[0] = static_cast<std::uint8_t>((kStunMagicCookie >> 24U) & 0xFFU);
    mask[1] = static_cast<std::uint8_t>((kStunMagicCookie >> 16U) & 0xFFU);
    mask[2] = static_cast<std::uint8_t>((kStunMagicCookie >> 8U) & 0xFFU);
    mask[3] = static_cast<std::uint8_t>(kStunMagicCookie & 0xFFU);
    std::memcpy(mask.data() + 4, transaction_id, kStunTransactionIdSize);
    return mask;
}

void StoreStunHeader(std::uint8_t* out, std::uint16_t type, std::uint16_t body_length,
                     const std::uint8_t* transaction_id) noexcept {
    out[0] = static_cast<std::uint8_t>(type >> 8U);
    out[1] = static_cast<std::uint8_t>(type & 0xFFU);
    out[2] = static_cast<std::uint8_t>(body_length >> 8U);
    out[3] = static_cast<std::uint8_t>(body_length & 0xFFU);
    out[4] = static_cast<std::uint8_t>((kStunMagicCookie >> 24U) & 0xFFU);
    out[5] = static_cast<std::uint8_t>((kStunMagicCookie >> 16U) & 0xFFU);
    out[6] = static_cast<std::uint8_t>((kStunMagicCookie >> 8U) & 0xFFU);
    out[7] = static_cast<std::uint8_t>(kStunMagicCookie & 0xFFU);
    std::memcpy(out + 8, transaction_id, kStunTransactionIdSize);
}

std::size_t WriteAttribute(std::uint8_t* out, std::size_t capacity, std::size_t offset,
                           std::uint16_t type, const std::uint8_t* value,
                           std::size_t length) noexcept {
    if (value == nullptr && length > 0) {
        return 0;
    }
    if (length > kStunMaxAttributeValue) {
        return 0;
    }
    const std::size_t padded = (length + 3U) & ~std::size_t{3};
    if (offset > capacity || capacity - offset < 4 + padded) {
        return 0;
    }
    out[offset] = static_cast<std::uint8_t>(type >> 8U);
    out[offset + 1] = static_cast<std::uint8_t>(type & 0xFFU);
    out[offset + 2] = static_cast<std::uint8_t>(length >> 8U);
    out[offset + 3] = static_cast<std::uint8_t>(length & 0xFFU);
    if (length > 0) {
        std::memcpy(out + offset + 4, value, length);
    }
    if (padded > length) {
        std::memset(out + offset + 4 + length, 0, padded - length);
    }
    return offset + 4 + padded;
}

std::size_t WriteAddressAttribute(std::uint8_t* out, std::size_t capacity, std::size_t offset,
                                  std::uint16_t type, const Endpoint& endpoint, bool xored,
                                  const std::uint8_t* transaction_id) noexcept {
    if (out == nullptr || !endpoint.valid()) {
        return 0;
    }
    const bool ipv4 = endpoint.IsIPv4();
    if (!ipv4 && !endpoint.IsIPv6()) {
        return 0;
    }
    const std::size_t address_length = ipv4 ? 4 : 16;
    std::uint8_t value[20] = {};
    value[1] = ipv4 ? 0x01 : 0x02;
    const std::uint16_t port =
        static_cast<std::uint16_t>(endpoint.port() ^ (xored ? kStunXorPortMask : 0U));
    value[2] = static_cast<std::uint8_t>(port >> 8U);
    value[3] = static_cast<std::uint8_t>(port & 0xFFU);
    const auto address = endpoint.AddressBytes();
    const auto mask = XorMaskFrom(transaction_id);
    for (std::size_t index = 0; index < address_length; ++index) {
        value[4 + index] =
            static_cast<std::uint8_t>(address[index] ^ (xored ? mask[index] : 0U));
    }
    return WriteAttribute(out, capacity, offset, type, value, 4 + address_length);
}

// ---------------------------------------------------------------------------
// MESSAGE-INTEGRITY / FINGERPRINT 的密码学原语
//
// P2P 模块承诺零外部依赖（不链接 go2cpp_runtime / go2cpp_hash，见
// cmake/Go2CppP2P.cmake），因此 HMAC-SHA1 与 CRC-32 必须在本翻译单元内实现。
// 输入最多 64 KiB，全部是纯函数、无全局可变状态；不要在其它模块复用。
// ---------------------------------------------------------------------------

/// 32 位循环左移；`bits` 必须是 1..31。
std::uint32_t RotateLeft(std::uint32_t value, unsigned bits) noexcept {
    return (value << bits) | (value >> (32U - bits));
}

/// SHA-1 压缩函数：一次处理 64 字节块，更新 5 个链接变量（FIPS 180-4 §6.1.2）。
void Sha1Transform(std::uint32_t state[5], const std::uint8_t block[64]) noexcept {
    std::uint32_t words[80] = {};
    for (std::size_t index = 0; index < 16; ++index) {
        words[index] = (static_cast<std::uint32_t>(block[4 * index]) << 24U) |
                       (static_cast<std::uint32_t>(block[4 * index + 1]) << 16U) |
                       (static_cast<std::uint32_t>(block[4 * index + 2]) << 8U) |
                       static_cast<std::uint32_t>(block[4 * index + 3]);
    }
    for (std::size_t index = 16; index < 80; ++index) {
        words[index] = RotateLeft(words[index - 3] ^ words[index - 8] ^
                                      words[index - 14] ^ words[index - 16],
                                  1);
    }
    std::uint32_t a = state[0];
    std::uint32_t b = state[1];
    std::uint32_t c = state[2];
    std::uint32_t d = state[3];
    std::uint32_t e = state[4];
    for (std::size_t index = 0; index < 80; ++index) {
        std::uint32_t f = 0;
        std::uint32_t k = 0;
        if (index < 20) {
            f = (b & c) | (~b & d);
            k = 0x5A827999U;
        } else if (index < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1U;
        } else if (index < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCU;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6U;
        }
        const std::uint32_t temp = RotateLeft(a, 5) + f + e + k + words[index];
        e = d;
        d = c;
        c = RotateLeft(b, 30);
        b = a;
        a = temp;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

/// 单次使用的 SHA-1 上下文（Reset → Update* → Final）。
class Sha1Context final {
public:
    Sha1Context() noexcept { Reset(); }

    void Reset() noexcept {
        m_state[0] = 0x67452301U;
        m_state[1] = 0xEFCDAB89U;
        m_state[2] = 0x98BADCFEU;
        m_state[3] = 0x10325476U;
        m_state[4] = 0xC3D2E1F0U;
        m_total = 0;
        m_block_size = 0;
    }

    void Update(const std::uint8_t* data, std::size_t length) noexcept {
        if (data == nullptr || length == 0) {
            return;
        }
        std::size_t offset = 0;
        while (offset < length) {
            const std::size_t take = std::min(length - offset, 64U - m_block_size);
            std::memcpy(m_block + m_block_size, data + offset, take);
            m_block_size += take;
            offset += take;
            m_total += take;
            if (m_block_size == 64) {
                Sha1Transform(m_state, m_block);
                m_block_size = 0;
            }
        }
    }

    /// 填充（0x80 + 0 + 64 位大端比特长度），处理后对象不可再 Update。
    void Final(std::uint8_t digest[20]) noexcept {
        const std::uint64_t bit_length = m_total * 8U;
        m_block[m_block_size++] = 0x80U;
        // 剩余空间不足 8 字节长度字段时，先补满当前块再开新块。
        if (m_block_size > 56) {
            while (m_block_size < 64) {
                m_block[m_block_size++] = 0;
            }
            Sha1Transform(m_state, m_block);
            m_block_size = 0;
        }
        while (m_block_size < 56) {
            m_block[m_block_size++] = 0;
        }
        for (std::size_t index = 0; index < 8; ++index) {
            m_block[56 + index] =
                static_cast<std::uint8_t>((bit_length >> (56U - 8U * index)) & 0xFFU);
        }
        Sha1Transform(m_state, m_block);
        for (std::size_t index = 0; index < 5; ++index) {
            digest[4 * index] = static_cast<std::uint8_t>((m_state[index] >> 24U) & 0xFFU);
            digest[4 * index + 1] = static_cast<std::uint8_t>((m_state[index] >> 16U) & 0xFFU);
            digest[4 * index + 2] = static_cast<std::uint8_t>((m_state[index] >> 8U) & 0xFFU);
            digest[4 * index + 3] = static_cast<std::uint8_t>(m_state[index] & 0xFFU);
        }
    }

private:
    std::uint32_t m_state[5]{};   ///< A/B/C/D/E 链接变量。
    std::uint64_t m_total{0};     ///< 已吸收字节数（Final 换算成比特数）。
    std::uint8_t m_block[64]{};   ///< 未满 64 字节的尾部输入。
    std::size_t m_block_size{0};  ///< `m_block` 中有效字节数，恒 < 64。
};

/// HMAC-SHA1（RFC 2104）：key 任意长，内部按 64 字节块规范化。
std::array<std::uint8_t, kStunMessageIntegritySize> HmacSha1(std::string_view key,
                                                             const std::uint8_t* data,
                                                             std::size_t length) noexcept {
    std::array<std::uint8_t, 64> key_block{};
    if (key.size() > key_block.size()) {
        Sha1Context context;
        context.Update(reinterpret_cast<const std::uint8_t*>(key.data()), key.size());
        context.Final(key_block.data());  // 只写前 20 字节，其余保持 0。
    } else if (!key.empty()) {
        std::memcpy(key_block.data(), key.data(), key.size());
    }
    std::array<std::uint8_t, 64> inner_pad{};
    std::array<std::uint8_t, 64> outer_pad{};
    for (std::size_t index = 0; index < key_block.size(); ++index) {
        inner_pad[index] = static_cast<std::uint8_t>(key_block[index] ^ 0x36U);
        outer_pad[index] = static_cast<std::uint8_t>(key_block[index] ^ 0x5CU);
    }
    std::array<std::uint8_t, kStunMessageIntegritySize> inner_digest{};
    Sha1Context inner;
    inner.Update(inner_pad.data(), inner_pad.size());
    inner.Update(data, length);
    inner.Final(inner_digest.data());
    std::array<std::uint8_t, kStunMessageIntegritySize> digest{};
    Sha1Context outer;
    outer.Update(outer_pad.data(), outer_pad.size());
    outer.Update(inner_digest.data(), inner_digest.size());
    outer.Final(digest.data());
    return digest;
}

/// IEEE CRC-32 查表（多项式 0xEDB88320，与 zlib/PNG/STUN FINGERPRINT 一致）。
constexpr std::array<std::uint32_t, 256> MakeCrc32Table() noexcept {
    std::array<std::uint32_t, 256> table{};
    for (std::size_t index = 0; index < table.size(); ++index) {
        std::uint32_t value = static_cast<std::uint32_t>(index);
        for (unsigned bit = 0; bit < 8; ++bit) {
            value = ((value & 1U) != 0U) ? ((value >> 1U) ^ 0xEDB88320U) : (value >> 1U);
        }
        table[index] = value;
    }
    return table;
}

constexpr std::array<std::uint32_t, 256> kCrc32Table = MakeCrc32Table();

std::uint32_t Crc32Ieee(const std::uint8_t* data, std::size_t length) noexcept {
    std::uint32_t crc = 0xFFFFFFFFU;
    for (std::size_t index = 0; index < length; ++index) {
        crc = kCrc32Table[(crc ^ data[index]) & 0xFFU] ^ (crc >> 8U);
    }
    return crc ^ 0xFFFFFFFFU;
}

/// 常量时间比较：不按字节提前返回，避免泄露 HMAC 匹配前缀长度。
bool ConstantTimeEqual(const std::uint8_t* left, const std::uint8_t* right,
                       std::size_t length) noexcept {
    std::uint8_t diff = 0;
    for (std::size_t index = 0; index < length; ++index) {
        diff = static_cast<std::uint8_t>(diff | (left[index] ^ right[index]));
    }
    return diff == 0;
}

/// 校验 STUN 头部 + 长度字段 + magic cookie；失败写入 error 并返回 false。
bool ValidateStunWireHeader(const std::uint8_t* bytes, std::size_t length,
                            std::string* error) {
    if (bytes == nullptr || length < kStunHeaderSize) {
        if (error != nullptr) {
            *error = "STUN 消息短于 20 字节头部";
        }
        return false;
    }
    if (length > kStunMaxMessageSize) {
        if (error != nullptr) {
            *error = "STUN 消息超过 65535 字节";
        }
        return false;
    }
    if (ReadU16(bytes + 2) != length - kStunHeaderSize) {
        if (error != nullptr) {
            *error = "STUN 长度字段与实际不一致";
        }
        return false;
    }
    if (ReadU32(bytes + 4) != kStunMagicCookie) {
        if (error != nullptr) {
            *error = "STUN magic cookie 不匹配";
        }
        return false;
    }
    return true;
}

/// 扫描 TLV 定位第一个 `wanted` 属性；未找到返回 false 且不写 error。
bool LocateStunAttribute(const std::uint8_t* bytes, std::size_t length,
                         std::uint16_t wanted, std::size_t* offset,
                         std::uint16_t* value_length, std::string* error) {
    std::size_t cursor = kStunHeaderSize;
    while (cursor < length) {
        if (length - cursor < 4) {
            if (error != nullptr) {
                *error = "STUN 属性头截断";
            }
            return false;
        }
        const std::uint16_t type = ReadU16(bytes + cursor);
        const std::uint16_t attribute_length = ReadU16(bytes + cursor + 2);
        const std::size_t padded =
            (static_cast<std::size_t>(attribute_length) + 3U) & ~std::size_t{3};
        if (padded > length - cursor - 4) {
            if (error != nullptr) {
                *error = "STUN 属性值或填充截断";
            }
            return false;
        }
        if (type == wanted) {
            *offset = cursor;
            *value_length = attribute_length;
            return true;
        }
        cursor += 4 + padded;
    }
    return false;
}

}  // namespace

std::uint16_t EncodeStunType(std::uint16_t method, StunClass klass) noexcept {
    const std::uint16_t value = method & 0x0FFFU;
    const std::uint16_t class_bits = static_cast<std::uint16_t>(klass) & 0x03U;
    return static_cast<std::uint16_t>((value & 0x000FU) | ((value & 0x0070U) << 1U) |
                                      ((value & 0x0F80U) << 2U) | ((class_bits & 0x02U) << 7U) |
                                      ((class_bits & 0x01U) << 4U));
}

std::uint16_t DecodeStunMethod(std::uint16_t type) noexcept {
    return static_cast<std::uint16_t>((type & 0x000FU) | ((type & 0x00E0U) >> 1U) |
                                      ((type & 0x3E00U) >> 2U));
}

StunClass DecodeStunClass(std::uint16_t type) noexcept {
    return static_cast<StunClass>(((type >> 7U) & 0x02U) | ((type >> 4U) & 0x01U));
}

StunMessage StunMessage::MakeBindingRequest() {
    StunMessage message;
    message.method = kStunMethodBinding;
    message.klass = StunClass::kRequest;
    SecureRandomBytes(message.transaction_id.data(), message.transaction_id.size());
    message.AddString(kStunAttributeSoftware, "go2cpp-p2p/1.0");
    return message;
}

StunMessage StunMessage::MakeBindingSuccess(
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id, const Endpoint& mapped) {
    StunMessage message;
    message.method = kStunMethodBinding;
    message.klass = StunClass::kSuccessResponse;
    message.transaction_id = transaction_id;
    message.AddAddress(kStunAttributeXorMappedAddress, mapped, true);
    message.AddAddress(kStunAttributeMappedAddress, mapped, false);
    return message;
}

StunMessage StunMessage::MakeBindingError(
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id, std::uint16_t code,
    std::string_view reason) {
    StunMessage message;
    message.method = kStunMethodBinding;
    message.klass = StunClass::kErrorResponse;
    message.transaction_id = transaction_id;
    // ERROR-CODE 的 value 布局：2 字节保留 + 1 字节 class（3 位）+ 1 字节 number + 原因短语。
    const std::uint8_t error_class = static_cast<std::uint8_t>((code / 100U) & 0x07U);
    const std::uint8_t error_number = static_cast<std::uint8_t>(code % 100U);
    std::vector<std::uint8_t> value = {0, 0, error_class, error_number};
    value.insert(value.end(), reason.begin(), reason.end());
    message.AddAttribute(kStunAttributeErrorCode, value.data(), value.size());
    return message;
}

const StunAttribute* StunMessage::Find(std::uint16_t type) const noexcept {
    for (const StunAttribute& attribute : attributes) {
        if (attribute.type == type) {
            return &attribute;
        }
    }
    return nullptr;
}

bool StunMessage::AddAttribute(std::uint16_t type, const void* data, std::size_t length) {
    if (length > kStunMaxAttributeValue) {
        return false;
    }
    if (length > 0 && data == nullptr) {
        return false;
    }
    StunAttribute attribute;
    attribute.type = type;
    if (length > 0) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        attribute.value.assign(bytes, bytes + length);
    }
    attributes.push_back(std::move(attribute));
    return true;
}

bool StunMessage::AddU32(std::uint16_t type, std::uint32_t value) {
    std::uint8_t bytes[4] = {static_cast<std::uint8_t>((value >> 24U) & 0xFFU),
                             static_cast<std::uint8_t>((value >> 16U) & 0xFFU),
                             static_cast<std::uint8_t>((value >> 8U) & 0xFFU),
                             static_cast<std::uint8_t>(value & 0xFFU)};
    return AddAttribute(type, bytes, sizeof(bytes));
}

bool StunMessage::AddU64(std::uint16_t type, std::uint64_t value) {
    std::uint8_t bytes[8] = {};
    for (std::size_t index = 0; index < sizeof(bytes); ++index) {
        bytes[index] = static_cast<std::uint8_t>((value >> (56U - 8U * index)) & 0xFFU);
    }
    return AddAttribute(type, bytes, sizeof(bytes));
}

bool StunMessage::AddString(std::uint16_t type, std::string_view text) {
    return AddAttribute(type, text.data(), text.size());
}

bool StunMessage::AddAddress(std::uint16_t type, const Endpoint& endpoint, bool xored) {
    if (!endpoint.valid()) {
        return false;
    }
    const bool ipv4 = endpoint.IsIPv4();
    if (!ipv4 && !endpoint.IsIPv6()) {
        return false;
    }
    const std::size_t address_length = ipv4 ? 4 : 16;
    std::uint8_t value[20] = {};
    value[1] = ipv4 ? 0x01 : 0x02;
    const std::uint16_t port =
        static_cast<std::uint16_t>(endpoint.port() ^ (xored ? kStunXorPortMask : 0U));
    value[2] = static_cast<std::uint8_t>(port >> 8U);
    value[3] = static_cast<std::uint8_t>(port & 0xFFU);
    const auto address = endpoint.AddressBytes();
    const auto mask = XorMask(transaction_id);
    for (std::size_t index = 0; index < address_length; ++index) {
        value[4 + index] =
            static_cast<std::uint8_t>(address[index] ^ (xored ? mask[index] : 0U));
    }
    return AddAttribute(type, value, 4 + address_length);
}

std::optional<std::uint32_t> StunMessage::GetU32(std::uint16_t type) const {
    const StunAttribute* attribute = Find(type);
    if (attribute == nullptr || attribute->value.size() != 4) {
        return std::nullopt;
    }
    return ReadU32(attribute->value.data());
}

std::optional<std::uint64_t> StunMessage::GetU64(std::uint16_t type) const {
    const StunAttribute* attribute = Find(type);
    if (attribute == nullptr || attribute->value.size() != 8) {
        return std::nullopt;
    }
    return ReadU64(attribute->value.data());
}

std::optional<Endpoint> StunMessage::GetAddress(std::uint16_t type, bool xored) const {
    const StunAttribute* attribute = Find(type);
    if (attribute == nullptr || attribute->value.size() < 4) {
        return std::nullopt;
    }
    const auto& value = attribute->value;
    const std::uint8_t family = value[1];
    std::uint16_t port = ReadU16(&value[2]);
    if (xored) {
        port = static_cast<std::uint16_t>(port ^ kStunXorPortMask);
    }
    const auto mask = XorMask(transaction_id);
    if (family == 0x01) {
        if (value.size() != 8) {
            return std::nullopt;
        }
        std::uint8_t address[4] = {};
        for (std::size_t index = 0; index < 4; ++index) {
            address[index] =
                static_cast<std::uint8_t>(value[4 + index] ^ (xored ? mask[index] : 0U));
        }
        return Endpoint::FromAddressBytes(address, sizeof(address), port);
    }
    if (family == 0x02) {
        if (value.size() != 20) {
            return std::nullopt;
        }
        std::uint8_t address[16] = {};
        for (std::size_t index = 0; index < 16; ++index) {
            address[index] =
                static_cast<std::uint8_t>(value[4 + index] ^ (xored ? mask[index] : 0U));
        }
        return Endpoint::FromAddressBytes(address, sizeof(address), port);
    }
    return std::nullopt;
}

std::optional<Endpoint> StunMessage::GetMappedAddress() const {
    const auto xored = GetAddress(kStunAttributeXorMappedAddress, true);
    if (xored.has_value()) {
        return xored;
    }
    return GetAddress(kStunAttributeMappedAddress, false);
}

bool StunMessage::GetErrorCode(std::uint16_t* code, std::string* reason) const {
    const StunAttribute* attribute = Find(kStunAttributeErrorCode);
    if (attribute == nullptr || attribute->value.size() < 4) {
        return false;
    }
    const std::uint8_t error_class =
        static_cast<std::uint8_t>(attribute->value[2] & 0x07U);
    const std::uint8_t error_number = attribute->value[3];
    if (code != nullptr) {
        *code = static_cast<std::uint16_t>(error_class * 100U + error_number);
    }
    if (reason != nullptr) {
        reason->assign(attribute->value.begin() + 4, attribute->value.end());
    }
    return true;
}

std::vector<std::uint8_t> SerializeStunMessage(const StunMessage& message, std::string* error) {
    // 先算总长再一次性分配：旧实现先 push_back 拼 body（多次扩容 + 搬运），
    // 再 reserve + 拷贝到 output，最坏 3 次分配、3 次拷贝；现在恒为 1 + 1。
    std::size_t body_size = 0;
    for (const StunAttribute& attribute : message.attributes) {
        if (attribute.value.size() > kStunMaxAttributeValue) {
            if (error != nullptr) {
                *error = "STUN 属性值超过 65535 字节";
            }
            return {};
        }
        body_size += 4 + ((attribute.value.size() + 3U) & ~std::size_t{3});
    }
    if (body_size > kStunMaxMessageSize - kStunHeaderSize) {
        if (error != nullptr) {
            *error = "STUN 消息体超过 65515 字节";
        }
        return {};
    }
    std::vector<std::uint8_t> output(kStunHeaderSize + body_size);
    std::uint8_t* out = output.data();
    StoreStunHeader(out, EncodeStunType(message.method, message.klass),
                    static_cast<std::uint16_t>(body_size), message.transaction_id.data());
    std::size_t offset = kStunHeaderSize;
    for (const StunAttribute& attribute : message.attributes) {
        const std::size_t length = attribute.value.size();
        out[offset] = static_cast<std::uint8_t>(attribute.type >> 8U);
        out[offset + 1] = static_cast<std::uint8_t>(attribute.type & 0xFFU);
        out[offset + 2] = static_cast<std::uint8_t>(length >> 8U);
        out[offset + 3] = static_cast<std::uint8_t>(length & 0xFFU);
        offset += 4;
        if (length > 0) {
            std::memcpy(out + offset, attribute.value.data(), length);
        }
        const std::size_t padded = (length + 3U) & ~std::size_t{3};
        if (padded > length) {
            std::memset(out + offset + length, 0, padded - length);
        }
        offset += padded;
    }
    return output;
}

// 说明：三个校验/签名函数在头文件里已有完整 Doxygen（参数、步骤、失败语义），
// 这里只保留实现步骤注释，避免两处文档漂移。

std::vector<std::uint8_t> EncodeStunMessage(const StunMessage& message,
                                            std::string_view integrity_key,
                                            bool add_fingerprint, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    // step1: 空 key 走旧路径，保证「无 key 时与旧版逐字节一致」。
    if (integrity_key.empty()) {
        return SerializeStunMessage(message, error);
    }
    if (message.Find(kStunAttributeMessageIntegrity) != nullptr ||
        message.Find(kStunAttributeFingerprint) != nullptr) {
        if (error != nullptr) {
            *error = "消息已包含 MESSAGE-INTEGRITY/FINGERPRINT，拒绝重复签名";
        }
        return {};
    }
    // step2: 先按旧格式生成基础消息（属性顺序与 padding 全部沿用旧行为）。
    std::vector<std::uint8_t> base = SerializeStunMessage(message, error);
    if (base.empty()) {
        return {};
    }
    const std::size_t mi_offset = base.size();
    const std::size_t mi_size = 4U + kStunMessageIntegritySize;
    const std::size_t total = mi_offset + mi_size + (add_fingerprint ? 8U : 0U);
    if (total > kStunMaxMessageSize) {
        if (error != nullptr) {
            *error = "带 MESSAGE-INTEGRITY 的 STUN 消息超过 65535 字节";
        }
        return {};
    }
    // step3: 追加 MI 属性头 + 20 字节零占位值。
    std::vector<std::uint8_t> output(total, 0);
    // 防御：base 可能比 total 大（mi_offset 落在 base 之外时），clamp 避免越界写；
    // MinGW 的 _FORTIFY_SOURCE 会直接编译报错（大任务 4 阶段 2 修复）。
    const std::size_t copy_size = (std::min)(base.size(), output.size());
    std::memcpy(output.data(), base.data(), copy_size);
    static const std::uint8_t kEmptyIntegrity[kStunMessageIntegritySize] = {};
    if (WriteAttribute(output.data(), output.size(), mi_offset,
                       kStunAttributeMessageIntegrity, kEmptyIntegrity,
                       kStunMessageIntegritySize) == 0) {
        if (error != nullptr) {
            *error = "写入 MESSAGE-INTEGRITY 属性失败";
        }
        return {};
    }
    // step4: length 回填为「MI 末尾 - 20」（不含后面的 FINGERPRINT），再算 HMAC。
    const std::size_t mi_body_length = mi_offset + 4U;
    output[2] = static_cast<std::uint8_t>(mi_body_length >> 8U);
    output[3] = static_cast<std::uint8_t>(mi_body_length & 0xFFU);
    const auto digest = HmacSha1(integrity_key, output.data(), mi_offset);
    std::memcpy(output.data() + mi_offset + 4U, digest.data(), digest.size());
    // step5: FINGERPRINT 必须是最后一个属性，其 length 覆盖完整消息。
    if (add_fingerprint) {
        const std::size_t fp_offset = mi_offset + mi_size;
        static const std::uint8_t kEmptyFingerprint[4] = {};
        if (WriteAttribute(output.data(), output.size(), fp_offset,
                           kStunAttributeFingerprint, kEmptyFingerprint,
                           sizeof(kEmptyFingerprint)) == 0) {
            if (error != nullptr) {
                *error = "写入 FINGERPRINT 属性失败";
            }
            return {};
        }
        const std::size_t body_length = total - kStunHeaderSize;
        output[2] = static_cast<std::uint8_t>(body_length >> 8U);
        output[3] = static_cast<std::uint8_t>(body_length & 0xFFU);
        const std::uint32_t fingerprint =
            Crc32Ieee(output.data(), fp_offset) ^ kStunFingerprintXor;
        output[fp_offset + 4U] = static_cast<std::uint8_t>(fingerprint >> 24U);
        output[fp_offset + 5U] = static_cast<std::uint8_t>((fingerprint >> 16U) & 0xFFU);
        output[fp_offset + 6U] = static_cast<std::uint8_t>((fingerprint >> 8U) & 0xFFU);
        output[fp_offset + 7U] = static_cast<std::uint8_t>(fingerprint & 0xFFU);
    }
    return output;
}

bool VerifyMessageIntegrity(const void* data, std::size_t length,
                            std::string_view integrity_key, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    // step1: 头部与长度语义校验（严格拒绝尾部垃圾与截断）。
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    if (!ValidateStunWireHeader(bytes, length, error)) {
        return false;
    }
    if (integrity_key.empty()) {
        if (error != nullptr) {
            *error = "MESSAGE-INTEGRITY 校验需要非空密钥";
        }
        return false;
    }
    // step2: 定位 MI 属性，长度必须恰好 20 字节。
    std::size_t mi_offset = 0;
    std::uint16_t mi_length = 0;
    if (!LocateStunAttribute(bytes, length, kStunAttributeMessageIntegrity, &mi_offset,
                             &mi_length, error)) {
        if (error != nullptr && error->empty()) {
            *error = "缺少 MESSAGE-INTEGRITY 属性";
        }
        return false;
    }
    if (mi_length != kStunMessageIntegritySize) {
        if (error != nullptr) {
            *error = "MESSAGE-INTEGRITY 长度不是 20";
        }
        return false;
    }
    // step3: 若线上 length 含 FINGERPRINT，复制前缀并回填为「MI 末尾」。
    const std::size_t mi_end = mi_offset + 4U + kStunMessageIntegritySize;
    const std::size_t mi_body_length = mi_end - kStunHeaderSize;
    std::vector<std::uint8_t> patched;
    const std::uint8_t* input = bytes;
    if (ReadU16(bytes + 2) != mi_body_length) {
        patched.assign(bytes, bytes + mi_offset);
        patched[2] = static_cast<std::uint8_t>(mi_body_length >> 8U);
        patched[3] = static_cast<std::uint8_t>(mi_body_length & 0xFFU);
        input = patched.data();
    }
    // step4: HMAC-SHA1 与线上 MI 值做常量时间比较。
    const auto digest = HmacSha1(integrity_key, input, mi_offset);
    if (!ConstantTimeEqual(digest.data(), bytes + mi_offset + 4U, digest.size())) {
        if (error != nullptr) {
            *error = "MESSAGE-INTEGRITY 校验失败（密钥不匹配或消息被篡改）";
        }
        return false;
    }
    return true;
}

bool VerifyStunFingerprint(const void* data, std::size_t length, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    // step1: 头部与 TLV 结构校验。
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    if (!ValidateStunWireHeader(bytes, length, error)) {
        return false;
    }
    // step2: FINGERPRINT 必须是最后一个属性（值 4 字节）。
    std::size_t fp_offset = 0;
    std::uint16_t fp_length = 0;
    if (!LocateStunAttribute(bytes, length, kStunAttributeFingerprint, &fp_offset,
                             &fp_length, error)) {
        if (error != nullptr && error->empty()) {
            *error = "缺少 FINGERPRINT 属性";
        }
        return false;
    }
    if (fp_length != 4) {
        if (error != nullptr) {
            *error = "FINGERPRINT 长度不是 4";
        }
        return false;
    }
    if (fp_offset + 4U + 4U != length) {
        if (error != nullptr) {
            *error = "FINGERPRINT 不是最后一个属性";
        }
        return false;
    }
    // step3: 对 [0, FP 偏移) 算 IEEE CRC-32，再 xor 0x5354554e 比较。
    const std::uint32_t expected = ReadU32(bytes + fp_offset + 4U);
    const std::uint32_t actual = Crc32Ieee(bytes, fp_offset) ^ kStunFingerprintXor;
    if (actual != expected) {
        if (error != nullptr) {
            *error = "FINGERPRINT 校验失败";
        }
        return false;
    }
    return true;
}

std::optional<StunMessage> ParseStunMessage(const void* data, std::size_t length,
                                            std::string* error) {
    if (data == nullptr || length < kStunHeaderSize) {
        if (error != nullptr) {
            *error = "STUN 消息短于 20 字节头部";
        }
        return std::nullopt;
    }
    if (length > kStunMaxMessageSize) {
        if (error != nullptr) {
            *error = "STUN 消息超过 65535 字节";
        }
        return std::nullopt;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    const std::uint16_t type = ReadU16(bytes);
    const std::uint16_t body_length = ReadU16(bytes + 2);
    if (body_length != length - kStunHeaderSize) {
        if (error != nullptr) {
            *error = "STUN 长度字段(" + std::to_string(body_length) + ")与实际(" +
                     std::to_string(length - kStunHeaderSize) + ")不一致";
        }
        return std::nullopt;
    }
    if (ReadU32(bytes + 4) != kStunMagicCookie) {
        if (error != nullptr) {
            *error = "STUN magic cookie 不匹配";
        }
        return std::nullopt;
    }
    StunMessage message;
    // 典型 STUN 响应 2~4 个属性：预留 4 个桶，省掉 vector 增长时的搬运。
    message.attributes.reserve(4);
    message.method = DecodeStunMethod(type);
    message.klass = DecodeStunClass(type);
    std::copy(bytes + 8, bytes + 8 + kStunTransactionIdSize, message.transaction_id.begin());
    std::size_t offset = kStunHeaderSize;
    while (offset < length) {
        if (offset + 4 > length) {
            if (error != nullptr) {
                *error = "STUN 属性头截断";
            }
            return std::nullopt;
        }
        const std::uint16_t attribute_type = ReadU16(bytes + offset);
        const std::uint16_t attribute_length = ReadU16(bytes + offset + 2);
        offset += 4;
        if (offset + attribute_length > length) {
            if (error != nullptr) {
                *error = "STUN 属性值截断";
            }
            return std::nullopt;
        }
        StunAttribute attribute;
        attribute.type = attribute_type;
        attribute.value.assign(bytes + offset, bytes + offset + attribute_length);
        offset += attribute_length;
        const std::size_t padding = (4U - (attribute_length % 4U)) % 4U;
        if (offset + padding > length) {
            if (error != nullptr) {
                *error = "STUN 属性填充截断";
            }
            return std::nullopt;
        }
        offset += padding;
        message.attributes.push_back(std::move(attribute));
    }
    return message;
}

std::size_t StunMessageView::attribute_count() const noexcept {
    std::size_t count = 0;
    std::size_t offset = kStunHeaderSize;
    // 边界是「首个 M-I 起点」：M-I 及其后的属性一律不计入（RFC 5389 §15.4）。
    while (offset + 4 <= m_attributes_end) {
        const std::uint16_t length = ReadU16(m_data + offset + 2);
        offset += 4 + ((static_cast<std::size_t>(length) + 3U) & ~std::size_t{3});
        if (offset > m_attributes_end) {
            return count;
        }
        ++count;
    }
    return count;
}

bool StunMessageView::attribute_at(std::size_t index, StunAttributeView* out) const noexcept {
    if (out == nullptr) {
        return false;
    }
    std::size_t offset = kStunHeaderSize;
    std::size_t current = 0;
    while (offset + 4 <= m_attributes_end) {
        const std::uint16_t type = ReadU16(m_data + offset);
        const std::uint16_t length = ReadU16(m_data + offset + 2);
        if (offset + 4 + length > m_attributes_end) {
            return false;
        }
        if (current == index) {
            out->type = type;
            out->value = m_data + offset + 4;
            out->length = length;
            return true;
        }
        offset += 4 + ((static_cast<std::size_t>(length) + 3U) & ~std::size_t{3});
        ++current;
    }
    return false;
}

bool StunMessageView::find(std::uint16_t type, StunAttributeView* out) const noexcept {
    if (out == nullptr) {
        return false;
    }
    std::size_t offset = kStunHeaderSize;
    while (offset + 4 <= m_attributes_end) {
        const std::uint16_t current_type = ReadU16(m_data + offset);
        const std::uint16_t length = ReadU16(m_data + offset + 2);
        if (offset + 4 + length > m_attributes_end) {
            return false;
        }
        if (current_type == type) {
            out->type = type;
            out->value = m_data + offset + 4;
            out->length = length;
            return true;
        }
        offset += 4 + ((static_cast<std::size_t>(length) + 3U) & ~std::size_t{3});
    }
    return false;
}

std::optional<std::uint32_t> StunMessageView::GetU32(std::uint16_t type) const noexcept {
    StunAttributeView attribute;
    if (!find(type, &attribute) || attribute.length != 4) {
        return std::nullopt;
    }
    return ReadU32(attribute.value);
}

std::optional<std::uint64_t> StunMessageView::GetU64(std::uint16_t type) const noexcept {
    StunAttributeView attribute;
    if (!find(type, &attribute) || attribute.length != 8) {
        return std::nullopt;
    }
    return ReadU64(attribute.value);
}

bool StunMessageView::has(std::uint16_t type) const noexcept {
    StunAttributeView attribute;
    return find(type, &attribute);
}

std::optional<Endpoint> StunMessageView::GetAddress(std::uint16_t type, bool xored) const noexcept {
    StunAttributeView attribute;
    if (!find(type, &attribute) || attribute.length < 4) {
        return std::nullopt;
    }
    const std::uint8_t family = attribute.value[1];
    std::uint16_t port = ReadU16(attribute.value + 2);
    if (xored) {
        port = static_cast<std::uint16_t>(port ^ kStunXorPortMask);
    }
    if (family == 0x01) {
        if (attribute.length != 8) {
            return std::nullopt;
        }
        // IPv4 的 XOR 掩码就是 magic cookie 的 4 字节：不需要构造 16 字节
        // array（旧路径在每次解码时 memset 16B + memcpy 12B）。
        static constexpr std::uint8_t kCookieBytes[4] = {0x21, 0x12, 0xA4, 0x42};
        std::uint8_t address[4] = {};
        for (std::size_t index = 0; index < 4; ++index) {
            address[index] = static_cast<std::uint8_t>(
                attribute.value[4 + index] ^ (xored ? kCookieBytes[index] : 0U));
        }
        return Endpoint::FromAddressBytes(address, sizeof(address), port);
    }
    if (family == 0x02) {
        if (attribute.length != 20) {
            return std::nullopt;
        }
        const auto mask = XorMaskFrom(m_transaction_id);
        std::uint8_t address[16] = {};
        for (std::size_t index = 0; index < 16; ++index) {
            address[index] =
                static_cast<std::uint8_t>(attribute.value[4 + index] ^ (xored ? mask[index] : 0U));
        }
        return Endpoint::FromAddressBytes(address, sizeof(address), port);
    }
    return std::nullopt;
}

std::optional<Endpoint> StunMessageView::GetMappedAddress() const noexcept {
    const auto xored = GetAddress(kStunAttributeXorMappedAddress, true);
    if (xored.has_value()) {
        return xored;
    }
    return GetAddress(kStunAttributeMappedAddress, false);
}

bool StunMessageView::GetErrorCode(std::uint16_t* code, std::string* reason) const {
    StunAttributeView attribute;
    if (!find(kStunAttributeErrorCode, &attribute) || attribute.length < 4) {
        return false;
    }
    const std::uint8_t error_class = static_cast<std::uint8_t>(attribute.value[2] & 0x07U);
    const std::uint8_t error_number = attribute.value[3];
    if (code != nullptr) {
        *code = static_cast<std::uint16_t>(error_class * 100U + error_number);
    }
    if (reason != nullptr) {
        reason->assign(reinterpret_cast<const char*>(attribute.value) + 4,
                       static_cast<std::size_t>(attribute.length) - 4);
    }
    return true;
}

std::optional<StunMessageView> ParseStunMessageView(const void* data, std::size_t length,
                                                    std::string* error) {
    if (data == nullptr || length < kStunHeaderSize) {
        if (error != nullptr) {
            *error = "STUN 消息短于 20 字节头部";
        }
        return std::nullopt;
    }
    if (length > kStunMaxMessageSize) {
        if (error != nullptr) {
            *error = "STUN 消息超过 65535 字节";
        }
        return std::nullopt;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    const std::uint16_t type = ReadU16(bytes);
    const std::uint16_t body_length = ReadU16(bytes + 2);
    if (body_length != length - kStunHeaderSize) {
        if (error != nullptr) {
            *error = "STUN 长度字段与实际不一致";
        }
        return std::nullopt;
    }
    if (ReadU32(bytes + 4) != kStunMagicCookie) {
        if (error != nullptr) {
            *error = "STUN magic cookie 不匹配";
        }
        return std::nullopt;
    }
    // 严格校验 TLV 结构与 4 字节对齐填充（保持与原解析器一致的拒绝语义）。
    // 同时记录首个 MESSAGE-INTEGRITY 的起始偏移：RFC 5389 §15.4 规定其后
    // 除 FINGERPRINT 外的属性必须忽略，业务层只能看到 M-I 之前的属性。
    std::size_t attributes_end = length;
    bool integrity_seen = false;
    std::uint16_t integrity_length = 0;
    std::size_t offset = kStunHeaderSize;
    while (offset < length) {
        if (offset + 4 > length) {
            if (error != nullptr) {
                *error = "STUN 属性头截断";
            }
            return std::nullopt;
        }
        const std::uint16_t attribute_type = ReadU16(bytes + offset);
        const std::uint16_t attribute_length = ReadU16(bytes + offset + 2);
        if (!integrity_seen && attribute_type == kStunAttributeMessageIntegrity) {
            attributes_end = offset;
            integrity_seen = true;
            integrity_length = attribute_length;
        }
        offset += 4;
        if (attribute_length > length - offset) {
            if (error != nullptr) {
                *error = "STUN 属性值截断";
            }
            return std::nullopt;
        }
        offset += attribute_length;
        const std::size_t padding = (4U - (attribute_length % 4U)) % 4U;
        if (padding > length - offset) {
            if (error != nullptr) {
                *error = "STUN 属性填充截断";
            }
            return std::nullopt;
        }
        offset += padding;
    }
    StunMessageView view;
    view.m_data = bytes;
    view.m_length = length;
    view.m_method = DecodeStunMethod(type);
    view.m_klass = DecodeStunClass(type);
    view.m_transaction_id = bytes + 8;
    view.m_attributes_end = attributes_end;
    view.m_has_integrity = integrity_seen;
    view.m_integrity_length = integrity_length;
    return view;
}

std::size_t BuildBindingRequestWire(
    std::uint8_t* out, std::size_t capacity,
    std::array<std::uint8_t, kStunTransactionIdSize>* transaction_id) {
    if (out == nullptr) {
        return 0;
    }
    std::array<std::uint8_t, kStunTransactionIdSize> local{};
    SecureRandomBytes(local.data(), local.size());
    if (transaction_id != nullptr) {
        *transaction_id = local;
    }
    const std::size_t total = kStunHeaderSize + 4 + kSoftwarePadded;
    if (capacity < total) {
        return 0;
    }
    StoreStunHeader(out, EncodeStunType(kStunMethodBinding, StunClass::kRequest),
                    static_cast<std::uint16_t>(total - kStunHeaderSize), local.data());
    std::size_t offset = WriteAttribute(out, capacity, kStunHeaderSize, kStunAttributeSoftware,
                                        reinterpret_cast<const std::uint8_t*>(kSoftwareName),
                                        kSoftwareSize);
    return offset == kStunHeaderSize ? 0 : offset;
}

std::size_t BuildBindingSuccessWire(
    std::uint8_t* out, std::size_t capacity,
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id, const Endpoint& mapped,
    const Endpoint* response_origin, const Endpoint* other_address, std::string_view software) {
    if (out == nullptr) {
        return 0;
    }
    StoreStunHeader(out, EncodeStunType(kStunMethodBinding, StunClass::kSuccessResponse), 0,
                    transaction_id.data());
    std::size_t offset = WriteAddressAttribute(out, capacity, kStunHeaderSize,
                                               kStunAttributeXorMappedAddress, mapped, true,
                                               transaction_id.data());
    if (offset == 0) {
        return 0;
    }
    offset = WriteAddressAttribute(out, capacity, offset, kStunAttributeMappedAddress, mapped, false,
                                   transaction_id.data());
    if (offset == 0) {
        return 0;
    }
    if (response_origin != nullptr) {
        offset = WriteAddressAttribute(out, capacity, offset, kStunAttributeResponseOrigin,
                                       *response_origin, false, transaction_id.data());
        if (offset == 0) {
            return 0;
        }
    }
    if (other_address != nullptr) {
        offset = WriteAddressAttribute(out, capacity, offset, kStunAttributeOtherAddress,
                                       *other_address, false, transaction_id.data());
        if (offset == 0) {
            return 0;
        }
    }
    if (!software.empty()) {
        if (software.size() > kStunMaxAttributeValue) {
            return 0;
        }
        offset = WriteAttribute(out, capacity, offset, kStunAttributeSoftware,
                                reinterpret_cast<const std::uint8_t*>(software.data()),
                                software.size());
        if (offset == 0) {
            return 0;
        }
    }
    const std::size_t body_length = offset - kStunHeaderSize;
    if (body_length > kStunMaxMessageSize - kStunHeaderSize) {
        return 0;
    }
    out[2] = static_cast<std::uint8_t>(body_length >> 8U);
    out[3] = static_cast<std::uint8_t>(body_length & 0xFFU);
    return offset;
}

std::size_t BuildIceBindingRequestWire(
    std::uint8_t* out, std::size_t capacity,
    std::array<std::uint8_t, kStunTransactionIdSize>* transaction_id, bool controlling,
    std::uint64_t tie_breaker, std::uint32_t priority, bool use_candidate) {
    // step1: 容量必须覆盖最大线格式（60 字节；带 USE-CANDIDATE 为 64 字节），
    // 同时生成事务 ID。固定 96 字节栈缓冲的调用方永远满足。
    constexpr std::size_t kMinCapacity =
        kStunHeaderSize + 4U + kSoftwarePadded + 8U + 12U + 4U;
    if (out == nullptr || capacity < kMinCapacity) {
        return 0;
    }
    std::array<std::uint8_t, kStunTransactionIdSize> local{};
    SecureRandomBytes(local.data(), local.size());
    if (transaction_id != nullptr) {
        *transaction_id = local;
    }
    // step2: 头部（body length 先留 0）+ SOFTWARE + PRIORITY。
    StoreStunHeader(out, EncodeStunType(kStunMethodBinding, StunClass::kRequest), 0, local.data());
    std::size_t offset = WriteAttribute(out, capacity, kStunHeaderSize, kStunAttributeSoftware,
                                        reinterpret_cast<const std::uint8_t*>(kSoftwareName),
                                        kSoftwareSize);
    if (offset == 0) {
        return 0;
    }
    const std::uint8_t priority_bytes[4] = {
        static_cast<std::uint8_t>((priority >> 24U) & 0xFFU),
        static_cast<std::uint8_t>((priority >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((priority >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(priority & 0xFFU)};
    offset = WriteAttribute(out, capacity, offset, kStunAttributePriority, priority_bytes,
                            sizeof(priority_bytes));
    if (offset == 0) {
        return 0;
    }
    // step3: 角色属性：controlling 写 ICE-CONTROLLING，否则写 ICE-CONTROLLED。
    std::uint8_t tie_bytes[8] = {};
    for (std::size_t index = 0; index < sizeof(tie_bytes); ++index) {
        tie_bytes[index] =
            static_cast<std::uint8_t>((tie_breaker >> (56U - 8U * index)) & 0xFFU);
    }
    offset = WriteAttribute(out, capacity, offset,
                            controlling ? kStunAttributeIceControlling
                                        : kStunAttributeIceControlled,
                            tie_bytes, sizeof(tie_bytes));
    if (offset == 0) {
        return 0;
    }
    // step4: 可选的无值 USE-CANDIDATE。
    if (use_candidate) {
        offset = WriteAttribute(out, capacity, offset, kStunAttributeUseCandidate, nullptr, 0);
        if (offset == 0) {
            return 0;
        }
    }
    // step5: 回填 body length（不含 20 字节头）。
    const std::size_t body_length = offset - kStunHeaderSize;
    if (body_length > kStunMaxMessageSize - kStunHeaderSize) {
        return 0;
    }
    out[2] = static_cast<std::uint8_t>(body_length >> 8U);
    out[3] = static_cast<std::uint8_t>(body_length & 0xFFU);
    return offset;
}

std::size_t BuildBindingErrorWire(
    std::uint8_t* out, std::size_t capacity,
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id, std::uint16_t code,
    std::string_view reason) {
    // step1: 校验参数：ERROR-CODE 值 = 4 字节固定头 + reason，属性长度上限 65535。
    if (out == nullptr || reason.size() > kStunMaxAttributeValue - 4U) {
        return 0;
    }
    const std::size_t value_length = 4U + reason.size();
    const std::size_t padded = (value_length + 3U) & ~std::size_t{3};
    const std::size_t total = kStunHeaderSize + 4U + padded;
    if (capacity < total) {
        return 0;
    }
    // step2: 写头部；body length = ERROR-CODE 的 TLV 头 + 对齐后的值。
    StoreStunHeader(out, EncodeStunType(kStunMethodBinding, StunClass::kErrorResponse),
                    static_cast<std::uint16_t>(4U + padded), transaction_id.data());
    // step3: ERROR-CODE 值：2 字节保留 + class(3 位) + number(8 位) + reason + 填充。
    std::size_t offset = kStunHeaderSize;
    out[offset] = static_cast<std::uint8_t>(kStunAttributeErrorCode >> 8U);
    out[offset + 1] = static_cast<std::uint8_t>(kStunAttributeErrorCode & 0xFFU);
    out[offset + 2] = static_cast<std::uint8_t>(value_length >> 8U);
    out[offset + 3] = static_cast<std::uint8_t>(value_length & 0xFFU);
    out[offset + 4] = 0;
    out[offset + 5] = 0;
    out[offset + 6] = static_cast<std::uint8_t>((code / 100U) & 0x07U);
    out[offset + 7] = static_cast<std::uint8_t>(code % 100U);
    if (!reason.empty()) {
        std::memcpy(out + offset + 8, reason.data(), reason.size());
    }
    if (padded > value_length) {
        std::memset(out + offset + 8U + reason.size(), 0, padded - value_length);
    }
    offset += 4U + padded;
    return offset;
}

std::string StunClassName(StunClass klass) {
    switch (klass) {
        case StunClass::kRequest:
            return "request";
        case StunClass::kIndication:
            return "indication";
        case StunClass::kSuccessResponse:
            return "success";
        case StunClass::kErrorResponse:
            return "error";
    }
    return "unknown";
}

}  // namespace go2cpp::p2p
