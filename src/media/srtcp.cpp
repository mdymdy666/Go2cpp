/**
 * @file srtcp.cpp
 * @brief `srtcp.hpp` 的实现：RFC 3711 §3.4 的 SRTCP 保护（AES-CM + HMAC-SHA1-80/32）、
 *        SRTCP 专用 KDF（label 0x03/0x04/0x05）与 `E`/31 位 index trailer。
 *
 * @details 复用 G8 的公开原语：`SrtpAes128EncryptBlock`（AES-128 单块）与
 *          `SrtpHmacSha1`（HMAC-SHA1）。不复制 SRTP 的密钥派生代码：SRTCP 的
 *          label 与 SRTP 不同（RFC 3711 §4.3.1），必须独立派生。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include "go2cpp/media/srtcp.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace go2cpp::media {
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

void AppendU32(std::vector<std::uint8_t>* out, std::uint32_t value) {
    out->push_back(static_cast<std::uint8_t>(value >> 24U));
    out->push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    out->push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out->push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

/// @brief 常量时间比较（SRTCP tag 长度 4/10 字节；防 timing oracle）。
bool ConstantTimeEqual(const std::uint8_t* lhs, const std::uint8_t* rhs,
                       std::size_t bytes) noexcept {
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < bytes; ++i) {
        difference = static_cast<std::uint8_t>(difference | (lhs[i] ^ rhs[i]));
    }
    return difference == 0U;
}

/// @brief AES-CM 计数器：用 AES-128 对 `block`（低 16 位为计数器）加密。
void AesCmKeystreamBlock(const std::uint8_t key[16], std::uint8_t block[16],
                         std::uint32_t counter, std::uint8_t keystream[16]) noexcept {
    block[14] = static_cast<std::uint8_t>(counter >> 8U);
    block[15] = static_cast<std::uint8_t>(counter & 0xFFU);
    SrtpAes128EncryptBlock(key, block, keystream);
}

/**
 * @brief RFC 3711 §4.3.3 的 `PRF_n(k_master, x)`：AES-CM，输出截断到 `bytes`。
 *
 * @param key [in] 16 字节 master key。
 * @param x [in] 14 字节 `label || 0^48` XOR master salt。
 * @param out [out] 输出；调用方保证 `bytes <= 32`（AES-CM 两个块足够 20 字节）。
 * @param bytes [in] 需要字节数（14/16/20）。
 */
void AesCmPrf(const std::uint8_t key[16], const std::uint8_t x[14], std::uint8_t* out,
              std::size_t bytes) noexcept {
    std::uint8_t block[16];
    std::memcpy(block, x, 14);
    block[14] = 0;
    block[15] = 0;
    std::size_t offset = 0;
    std::uint32_t counter = 0;
    std::uint8_t keystream[16];
    while (offset < bytes) {
        AesCmKeystreamBlock(key, block, counter, keystream);
        const std::size_t chunk = std::min<std::size_t>(16, bytes - offset);
        std::memcpy(out + offset, keystream, chunk);
        offset += chunk;
        ++counter;
    }
}

/**
 * @brief SRTCP 的 AES-CM 异或：`[offset, offset+bytes)` 与 keystream 异或。
 *
 * @param key [in] session cipher key。
 * @param iv [in] 16 字节 IV；低 16 位由本函数按块计数器覆盖。
 * @param input [in] 输入；不可为 nullptr（bytes>0 时）。
 * @param bytes [in] 字节数。
 * @param output [out] 输出；可与 input 相同（原地）。
 */
void AesCmXor(const std::uint8_t key[16], const std::uint8_t iv[16], const std::uint8_t* input,
              std::size_t bytes, std::uint8_t* output) noexcept {
    std::uint8_t block[16];
    std::memcpy(block, iv, 16);
    std::size_t offset = 0;
    std::uint32_t counter = 0;
    std::uint8_t keystream[16];
    while (offset < bytes) {
        AesCmKeystreamBlock(key, block, counter, keystream);
        const std::size_t chunk = std::min<std::size_t>(16, bytes - offset);
        for (std::size_t i = 0; i < chunk; ++i) {
            output[offset + i] = static_cast<std::uint8_t>(input[offset + i] ^ keystream[i]);
        }
        offset += chunk;
        ++counter;
    }
}

/// @brief RFC 3711 §4.1.1 的 SRTCP IV：SSRC 项为 0，index 为 31 位。
void FormSrtcpIv(const SrtcpSessionKeys& keys, std::uint32_t index,
                 std::uint8_t iv[16]) noexcept {
    std::memset(iv, 0, 16);
    std::memcpy(iv, keys.cipher_salt.data(), kSrtpSessionSaltBytes);
    // SRTCP 没有 SSRC（SSRC 项 = 0），只异或 48 位 index（31 位值高位补 0）。
    const std::uint64_t value = index;
    for (std::size_t i = 0; i < 6; ++i) {
        iv[8 + i] = static_cast<std::uint8_t>(iv[8 + i] ^ (value >> (40U - 8U * i)));
    }
    // 低 16 位是块计数器，由 AesCmXor 从 0 开始写，这里保持 0。
}

/**
 * @brief 校验明文 RTCP 包的基本形状（SRTCP 加密前的必要检查）。
 * @return true = `bytes >= 8`、4 字节对齐、V=2、第一块 length 不超过总长。
 */
bool ValidateRtcpPrefix(const std::uint8_t* data, std::size_t bytes) noexcept {
    if (data == nullptr || bytes < kSrtcpPlainPrefixBytes || bytes % 4U != 0U) {
        return false;
    }
    if ((data[0] >> 6U) != 2U) {
        return false;
    }
    const std::size_t block_bytes = (static_cast<std::size_t>(ReadU16(data + 2U)) + 1U) * 4U;
    return block_bytes >= kSrtcpPlainPrefixBytes && block_bytes <= bytes;
}

/// @brief 按 RFC 5764 §4.2 选 master 段：client 发送 / client 接收 / server 发送 / server 接收。
bool SelectClientWrite(bool is_dtls_client, SrtpKeyDirection direction) noexcept {
    const bool sending = direction == SrtpKeyDirection::kSend;
    return is_dtls_client == sending;
}

}  // namespace

// ---------------------------------------------------------------------------
// KDF
// ---------------------------------------------------------------------------

void SrtcpSessionKeys::Clear() noexcept {
    std::fill(cipher_key.begin(), cipher_key.end(), std::uint8_t{0});
    std::fill(cipher_salt.begin(), cipher_salt.end(), std::uint8_t{0});
    std::fill(auth_key.begin(), auth_key.end(), std::uint8_t{0});
}

const char* SrtcpKdfStatusName(SrtcpKdfStatus status) noexcept {
    switch (status) {
        case SrtcpKdfStatus::kOk:
            return "ok";
        case SrtcpKdfStatus::kInvalidArgument:
            return "invalid_argument";
        case SrtcpKdfStatus::kUnsupportedProfile:
            return "unsupported_profile";
    }
    return "unknown";
}

SrtcpKdfStatus DeriveSrtcpSessionKeys(SrtpProfile profile, const std::uint8_t* master_key,
                                      std::size_t master_key_size,
                                      const std::uint8_t* master_salt,
                                      std::size_t master_salt_size, SrtcpSessionKeys* out) {
    // step1: 参数与 profile 校验。
    if (out == nullptr || master_key == nullptr || master_salt == nullptr) {
        return SrtcpKdfStatus::kInvalidArgument;
    }
    if (!IsSrtpAesCmProfile(profile)) {
        return SrtcpKdfStatus::kUnsupportedProfile;
    }
    if (master_key_size != SrtpMasterKeyBytes(profile) ||
        master_salt_size != SrtpMasterSaltBytes(profile)) {
        return SrtcpKdfStatus::kInvalidArgument;
    }

    // step2: SRTCP 的 key_id = label || 0^48（r 固定 0），异或到 master salt。
    auto derive = [&](std::uint8_t label, std::uint8_t* destination, std::size_t bytes) noexcept {
        std::uint8_t x[kSrtpSessionSaltBytes];
        std::memcpy(x, master_salt, kSrtpSessionSaltBytes);
        x[7] = static_cast<std::uint8_t>(x[7] ^ label);
        AesCmPrf(master_key, x, destination, bytes);
    };

    // step3: label 0x03/0x05/0x04 分别派生 k_e/k_s/k_a（注意 k_s 是 0x05）。
    SrtcpSessionKeys keys;
    derive(0x03, keys.cipher_key.data(), keys.cipher_key.size());
    derive(0x05, keys.cipher_salt.data(), keys.cipher_salt.size());
    derive(0x04, keys.auth_key.data(), keys.auth_key.size());

    // step4: 全部成功后才覆盖 out。
    *out = keys;
    keys.Clear();
    return SrtcpKdfStatus::kOk;
}

// ---------------------------------------------------------------------------
// SrtcpSession
// ---------------------------------------------------------------------------

SrtcpSession::SrtcpSession() noexcept = default;

SrtcpSession::SrtcpSession(SrtpProfile profile) noexcept : profile_(profile) {}

SrtcpSession::~SrtcpSession() { ClearKeys(); }

bool SrtcpSession::SetMasterKey(const std::uint8_t* master_key, std::size_t master_key_size,
                                const std::uint8_t* master_salt,
                                std::size_t master_salt_size) noexcept {
    SrtcpSessionKeys keys;
    if (DeriveSrtcpSessionKeys(profile_, master_key, master_key_size, master_salt,
                               master_salt_size, &keys) != SrtcpKdfStatus::kOk) {
        return false;
    }
    keys_ = keys;
    keys.Clear();
    has_key_ = true;
    return true;
}

bool SrtcpSession::SetKeyingMaterial(const SrtpKeyingMaterial& material, bool is_dtls_client,
                                     SrtpKeyDirection direction) noexcept {
    // step1: profile 必须与协商结果一致；不隐式切换。
    if (material.profile != profile_ || !IsSrtpAesCmProfile(profile_)) {
        return false;
    }
    // step2: 按 RFC 5764 §4.2 选同一段 master key/salt（与 SrtpSession 规则相同）。
    const bool use_client_write = SelectClientWrite(is_dtls_client, direction);
    const std::vector<std::uint8_t>& key =
        use_client_write ? material.client_write_master_key : material.server_write_master_key;
    const std::vector<std::uint8_t>& salt =
        use_client_write ? material.client_write_master_salt : material.server_write_master_salt;
    // step3: SRTCP 专用 KDF（label 0x03/0x04/0x05）。
    return SetMasterKey(key.data(), key.size(), salt.data(), salt.size());
}

bool SrtcpSession::SetSessionKey(const SrtcpSessionKeys& keys) noexcept {
    if (!IsSrtpAesCmProfile(profile_)) {
        return false;
    }
    keys_ = keys;
    has_key_ = true;
    return true;
}

void SrtcpSession::ClearKeys() noexcept {
    keys_.Clear();
    has_key_ = false;
}

std::vector<std::uint8_t> SrtcpSession::Protect(const std::vector<std::uint8_t>& rtcp_packet,
                                                std::uint32_t index, bool encrypt) const {
    std::vector<std::uint8_t> out;
    if (!Protect(rtcp_packet.data(), rtcp_packet.size(), index, encrypt, &out)) {
        return {};
    }
    return out;
}

bool SrtcpSession::Protect(const std::uint8_t* rtcp_packet, std::size_t bytes,
                           std::uint32_t index, bool encrypt,
                           std::vector<std::uint8_t>* out) const {
    // step1: 密钥 / profile / index / RTCP 结构校验。
    if (!has_key_ || rtcp_packet == nullptr || out == nullptr) {
        return false;
    }
    const std::size_t tag_length = tag_bytes();
    if (tag_length == 0U || index > kSrtcpMaxIndex) {
        return false;
    }
    if (!ValidateRtcpPrefix(rtcp_packet, bytes)) {
        return false;
    }

    // step2: 拷贝明文并加密第 8 字节起（RTCP 头 + sender SSRC 保持明文）。
    const std::size_t trailer_offset = bytes;
    std::vector<std::uint8_t> packet(bytes);
    std::memcpy(packet.data(), rtcp_packet, bytes);
    if (encrypt && bytes > kSrtcpPlainPrefixBytes) {
        std::uint8_t iv[16];
        FormSrtcpIv(keys_, index, iv);
        AesCmXor(keys_.cipher_key.data(), iv, rtcp_packet + kSrtcpPlainPrefixBytes,
                 bytes - kSrtcpPlainPrefixBytes, packet.data() + kSrtcpPlainPrefixBytes);
    }

    // step3: 追加 E|index trailer（E 在最高位）。
    const std::uint32_t trailer =
        (encrypt ? 0x80000000U : 0U) | (index & kSrtcpMaxIndex);
    AppendU32(&packet, trailer);

    // step4: 对 RTCP || trailer 认证（不含 tag 自身），追加截断 tag。
    std::array<std::uint8_t, kSrtpFullTagBytes> mac{};
    SrtpHmacSha1(keys_.auth_key.data(), keys_.auth_key.size(), packet.data(),
                 trailer_offset + kSrtcpTrailerBytes, mac.data());
    packet.insert(packet.end(), mac.begin(), mac.begin() + static_cast<std::ptrdiff_t>(tag_length));
    *out = std::move(packet);
    return true;
}

bool SrtcpSession::Unprotect(const std::uint8_t* packet, std::size_t bytes,
                             std::vector<std::uint8_t>* rtcp_packet, std::uint32_t* index,
                             bool* encrypted) const {
    // step1: 密钥 / 长度 / trailer 读取。
    if (!has_key_ || packet == nullptr || rtcp_packet == nullptr) {
        return false;
    }
    const std::size_t tag_length = tag_bytes();
    // 注意：SRTCP 包总长 = RTCP 长度 + 4 + tag，tag 为 10/4 字节，
    // 所以**不能**要求总长是 4 的倍数（只有 RTCP 明文部分必须是）。
    if (tag_length == 0U ||
        bytes < kSrtcpPlainPrefixBytes + kSrtcpTrailerBytes + tag_length) {
        return false;
    }
    const std::size_t plain_bytes = bytes - kSrtcpTrailerBytes - tag_length;
    const std::uint32_t trailer = ReadU32(packet + plain_bytes);
    const bool is_encrypted = (trailer & 0x80000000U) != 0U;
    const std::uint32_t packet_index = trailer & kSrtcpMaxIndex;

    // step2: 先验 tag（常量时间），失败绝不解密。
    std::array<std::uint8_t, kSrtpFullTagBytes> mac{};
    SrtpHmacSha1(keys_.auth_key.data(), keys_.auth_key.size(), packet, bytes - tag_length,
                 mac.data());
    if (!ConstantTimeEqual(mac.data(), packet + bytes - tag_length, tag_length)) {
        return false;
    }

    // step3: 认证通过；E=1 解密第 8 字节起，E=0 直接使用明文。
    std::vector<std::uint8_t> plaintext(plain_bytes);
    if (is_encrypted) {
        std::memcpy(plaintext.data(), packet, kSrtcpPlainPrefixBytes);
        std::uint8_t iv[16];
        FormSrtcpIv(keys_, packet_index, iv);
        AesCmXor(keys_.cipher_key.data(), iv, packet + kSrtcpPlainPrefixBytes,
                 plain_bytes - kSrtcpPlainPrefixBytes,
                 plaintext.data() + kSrtcpPlainPrefixBytes);
    } else {
        std::memcpy(plaintext.data(), packet, plain_bytes);
    }

    // step4: 还原出的 RTCP 结构必须合法（防认证通过的畸形包进入解析器）。
    if (!ValidateRtcpPrefix(plaintext.data(), plaintext.size())) {
        return false;
    }

    // step5: 成功才写出参。
    *rtcp_packet = std::move(plaintext);
    if (index != nullptr) {
        *index = packet_index;
    }
    if (encrypted != nullptr) {
        *encrypted = is_encrypted;
    }
    return true;
}

bool SrtcpSession::Unprotect(const std::vector<std::uint8_t>& packet,
                             std::vector<std::uint8_t>* rtcp_packet, std::uint32_t* index,
                             bool* encrypted) const {
    return Unprotect(packet.data(), packet.size(), rtcp_packet, index, encrypted);
}

bool SrtcpSession::PeekIndex(const std::uint8_t* packet, std::size_t bytes, std::uint32_t* index,
                             bool* encrypted) const noexcept {
    if (!has_key_ || packet == nullptr || index == nullptr || encrypted == nullptr) {
        return false;
    }
    const std::size_t tag_length = tag_bytes();
    if (tag_length == 0U ||
        bytes < kSrtcpPlainPrefixBytes + kSrtcpTrailerBytes + tag_length) {
        return false;
    }
    const std::uint32_t trailer = ReadU32(packet + bytes - tag_length - kSrtcpTrailerBytes);
    *index = trailer & kSrtcpMaxIndex;
    *encrypted = (trailer & 0x80000000U) != 0U;
    return true;
}

}  // namespace go2cpp::media
