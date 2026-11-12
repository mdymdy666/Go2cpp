/**
 * @file dtls_srtp.cpp
 * @brief RFC 5764 §4.2 的 DTLS-SRTP 密钥导出与 `a=use_srtp` 解析实现。
 *
 * @details 密码学原语（SHA-256 / HMAC-SHA256 / TLS 1.2 P_SHA256）在本文件内
 *          **自包含**实现，不链接 OpenSSL。原因见 `dtls_srtp.hpp` 的文件头：
 *          G6 的验收环境是 `GO2CPP_WITH_TLS=OFF`，而且「实现与测试共用
 *          OpenSSL」会让测试失去独立性。
 *
 *          实现依据：
 *          - FIPS 180-4（SHA-256 常量/压缩函数）；
 *          - RFC 2104（HMAC：ipad 0x36 / opad 0x5c，密钥长于块先摘要）；
 *          - RFC 5246 §5（P_SHA256 = HMAC 迭代，A(0)=seed，输出 HMAC(A(i)+seed)）；
 *          - RFC 5705 §4（exporter 的 seed 拼接与可选 context 长度域）；
 *          - RFC 5764 §4.2（label 与四段切分顺序）。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include "go2cpp/media/dtls_srtp.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>
#include <vector>

namespace go2cpp::media {
namespace {

// ---------------------------------------------------------------------------
// 自包含 SHA-256（FIPS 180-4）
// ---------------------------------------------------------------------------

constexpr std::array<std::uint32_t, 64> kSha256Constants = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U,
    0xab1c5ed5U, 0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU,
    0x9bdc06a7U, 0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU,
    0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
    0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U, 0xa2bfe8a1U, 0xa81a664bU,
    0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U,
    0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U,
    0xc67178f2U};

/// @brief 循环右移（`bits` 必须为 1..31）。
constexpr std::uint32_t RotateRight(std::uint32_t value, unsigned bits) noexcept {
    return (value >> bits) | (value << (32U - bits));
}

/// @brief 尽力清零（`volatile` 阻止编译器把清零优化掉）。
void Wipe(void* data, std::size_t size) noexcept {
    if (data == nullptr) {
        return;
    }
    volatile std::uint8_t* bytes = static_cast<volatile std::uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = 0;
    }
}

/**
 * @brief 流式 SHA-256；只在密钥导出内部使用（不暴露为公共 API）。
 *
 * @details 状态机：吸收中 → `Finish()` 后对象不可再用（本文件每次新建实例）。
 *          不变量：`0 <= buffer_size_ < 64`，`total_bytes_` 是历史输入总字节数。
 */
class Sha256 {
 public:
    Sha256() noexcept = default;

    /// @brief 吸收 `size` 字节；`data` 可为 `nullptr` 仅当 `size==0`。
    void Update(const std::uint8_t* data, std::size_t size) noexcept {
        total_bytes_ += size;
        if (size == 0) {
            return;
        }
        // step1: 先补满上次剩下的块；step2: 整块直接压缩；step3: 余数留在缓冲。
        if (buffer_size_ > 0) {
            const std::size_t take = std::min(size, kBlockBytes - buffer_size_);
            std::memcpy(buffer_.data() + buffer_size_, data, take);
            buffer_size_ += take;
            data += take;
            size -= take;
            if (buffer_size_ == kBlockBytes) {
                Transform(buffer_.data());
                buffer_size_ = 0;
            }
        }
        while (size >= kBlockBytes) {
            Transform(data);
            data += kBlockBytes;
            size -= kBlockBytes;
        }
        if (size > 0) {
            std::memcpy(buffer_.data(), data, size);
            buffer_size_ = size;
        }
    }

    /// @brief 写入 padding 与大端比特长度，返回 32 字节摘要；调用后状态无效。
    std::array<std::uint8_t, 32> Finish() noexcept {
        const std::uint64_t bit_length = total_bytes_ * 8U;
        buffer_[buffer_size_++] = 0x80U;
        if (buffer_size_ > 56U) {
            std::memset(buffer_.data() + buffer_size_, 0, kBlockBytes - buffer_size_);
            Transform(buffer_.data());
            buffer_size_ = 0;
        }
        std::memset(buffer_.data() + buffer_size_, 0, 56U - buffer_size_);
        for (std::size_t i = 0; i < 8; ++i) {
            buffer_[56U + i] = static_cast<std::uint8_t>(bit_length >> (56U - 8U * i));
        }
        Transform(buffer_.data());

        std::array<std::uint8_t, 32> digest{};
        for (std::size_t word = 0; word < state_.size(); ++word) {
            digest[word * 4U + 0U] = static_cast<std::uint8_t>(state_[word] >> 24U);
            digest[word * 4U + 1U] = static_cast<std::uint8_t>(state_[word] >> 16U);
            digest[word * 4U + 2U] = static_cast<std::uint8_t>(state_[word] >> 8U);
            digest[word * 4U + 3U] = static_cast<std::uint8_t>(state_[word]);
        }
        Wipe(buffer_.data(), buffer_.size());
        return digest;
    }

    static constexpr std::size_t kBlockBytes = 64;

 private:
    void Transform(const std::uint8_t* block) noexcept {
        std::array<std::uint32_t, 64> schedule{};
        for (std::size_t i = 0; i < 16; ++i) {
            schedule[i] = (static_cast<std::uint32_t>(block[i * 4U + 0U]) << 24U) |
                          (static_cast<std::uint32_t>(block[i * 4U + 1U]) << 16U) |
                          (static_cast<std::uint32_t>(block[i * 4U + 2U]) << 8U) |
                          static_cast<std::uint32_t>(block[i * 4U + 3U]);
        }
        for (std::size_t i = 16; i < 64; ++i) {
            const std::uint32_t s0 = RotateRight(schedule[i - 15U], 7U) ^
                                     RotateRight(schedule[i - 15U], 18U) ^
                                     (schedule[i - 15U] >> 3U);
            const std::uint32_t s1 = RotateRight(schedule[i - 2U], 17U) ^
                                     RotateRight(schedule[i - 2U], 19U) ^
                                     (schedule[i - 2U] >> 10U);
            schedule[i] = schedule[i - 16U] + s0 + schedule[i - 7U] + s1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];
        for (std::size_t i = 0; i < 64; ++i) {
            const std::uint32_t sigma1 =
                RotateRight(e, 6U) ^ RotateRight(e, 11U) ^ RotateRight(e, 25U);
            const std::uint32_t choose = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = h + sigma1 + choose + kSha256Constants[i] + schedule[i];
            const std::uint32_t sigma0 =
                RotateRight(a, 2U) ^ RotateRight(a, 13U) ^ RotateRight(a, 22U);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = sigma0 + majority;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
        Wipe(schedule.data(), schedule.size() * sizeof(std::uint32_t));
    }

    std::array<std::uint32_t, 8> state_ = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
                                           0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
    std::array<std::uint8_t, kBlockBytes> buffer_{};
    std::size_t buffer_size_ = 0;
    std::uint64_t total_bytes_ = 0;
};

/// @brief HMAC-SHA256（RFC 2104），返回 32 字节。
std::array<std::uint8_t, 32> HmacSha256(const std::uint8_t* key, std::size_t key_size,
                                        const std::uint8_t* data,
                                        std::size_t data_size) noexcept {
    std::array<std::uint8_t, Sha256::kBlockBytes> key_block{};
    if (key_size > key_block.size()) {
        Sha256 hasher;
        hasher.Update(key, key_size);
        const auto digest = hasher.Finish();
        std::memcpy(key_block.data(), digest.data(), digest.size());
    } else if (key_size > 0) {
        std::memcpy(key_block.data(), key, key_size);
    }

    std::array<std::uint8_t, Sha256::kBlockBytes> inner_pad{};
    std::array<std::uint8_t, Sha256::kBlockBytes> outer_pad{};
    for (std::size_t i = 0; i < key_block.size(); ++i) {
        inner_pad[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x36U);
        outer_pad[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x5cU);
    }

    Sha256 inner;
    inner.Update(inner_pad.data(), inner_pad.size());
    inner.Update(data, data_size);
    const auto inner_digest = inner.Finish();

    Sha256 outer;
    outer.Update(outer_pad.data(), outer_pad.size());
    outer.Update(inner_digest.data(), inner_digest.size());
    const auto digest = outer.Finish();

    Wipe(key_block.data(), key_block.size());
    Wipe(inner_pad.data(), inner_pad.size());
    Wipe(outer_pad.data(), outer_pad.size());
    return digest;
}

/**
 * @brief TLS 1.2 P_SHA256（RFC 5246 §5）：把 `seed` 扩展成任意长度。
 *
 * @param secret [in] master_secret；借用到返回。
 * @param seed [in] `label || client_random || server_random [...]`；借用到返回。
 * @param out [out] 输出缓冲；调用方保证 `out_size` 字节可写，失败路径不涉及。
 * @param out_size [in] 期望字节数；0 合法。
 *
 * ## 步骤
 * step1. `A(1) = HMAC(secret, seed)`；
 * step2. 循环：输出 `HMAC(secret, A(i) || seed)`，再 `A(i+1) = HMAC(secret, A(i))`；
 * step3. 截断到 `out_size`。
 *
 * ## 并发/失败语义
 * 纯函数；仅依赖调用方提供的缓冲；`out` 与 `seed` 不得重叠。
 */
void PHashSha256(const std::uint8_t* secret, std::size_t secret_size, const std::uint8_t* seed,
                 std::size_t seed_size, std::uint8_t* out, std::size_t out_size) noexcept {
    if (out_size == 0) {
        return;
    }
    std::array<std::uint8_t, 32> a = HmacSha256(secret, secret_size, seed, seed_size);
    std::vector<std::uint8_t> input(32U + seed_size);
    std::size_t written = 0;
    while (written < out_size) {
        std::memcpy(input.data(), a.data(), a.size());
        if (seed_size > 0) {
            std::memcpy(input.data() + a.size(), seed, seed_size);
        }
        const auto block = HmacSha256(secret, secret_size, input.data(), input.size());
        const std::size_t take = std::min(block.size(), out_size - written);
        std::memcpy(out + written, block.data(), take);
        written += take;
        a = HmacSha256(secret, secret_size, a.data(), a.size());
    }
    Wipe(input.data(), input.size());
    Wipe(a.data(), a.size());
}

// ---------------------------------------------------------------------------
// profile 元数据（名称/长度常量集中的唯一来源）
// ---------------------------------------------------------------------------

struct ProfileInfo {
    SrtpProtectionProfile profile;
    const char* canonical_name;
    const char* sdp_name;
};

constexpr std::array<ProfileInfo, 4> kProfiles = {{
    {SrtpProtectionProfile::kAes128CmHmacSha1_80, "SRTP_AES128_CM_HMAC_SHA1_80",
     "SRTP_AES128_CM_SHA1_80"},
    {SrtpProtectionProfile::kAes128CmHmacSha1_32, "SRTP_AES128_CM_HMAC_SHA1_32",
     "SRTP_AES128_CM_SHA1_32"},
    {SrtpProtectionProfile::kAeadAes128Gcm, "SRTP_AEAD_AES_128_GCM", "SRTP_AEAD_AES_128_GCM"},
    {SrtpProtectionProfile::kAeadAes256Gcm, "SRTP_AEAD_AES_256_GCM", "SRTP_AEAD_AES_256_GCM"},
}};

// ---------------------------------------------------------------------------
// 文本工具
// ---------------------------------------------------------------------------

bool IsAsciiSpace(char value) noexcept {
    return value == ' ' || value == '\t';
}

std::string_view Trim(std::string_view text) noexcept {
    while (!text.empty() && IsAsciiSpace(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && IsAsciiSpace(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

bool IsHexDigit(char value) noexcept {
    return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f') ||
           (value >= 'A' && value <= 'F');
}

std::uint8_t HexValue(char value) noexcept {
    if (value >= '0' && value <= '9') {
        return static_cast<std::uint8_t>(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return static_cast<std::uint8_t>(value - 'a' + 10);
    }
    return static_cast<std::uint8_t>(value - 'A' + 10);
}

/// @brief 判断 token 是否"看起来像 MKI"：可带 `0x` 前缀，其余必须全是十六进制。
bool LooksLikeMki(std::string_view token) noexcept {
    if (token.size() >= 2 && token[0] == '0' && (token[1] == 'x' || token[1] == 'X')) {
        return true;
    }
    if (token.empty()) {
        return false;
    }
    for (const char value : token) {
        if (!IsHexDigit(value)) {
            return false;
        }
    }
    return true;
}

/// @brief 解析十六进制 MKI（可带 `0x` 前缀）；长度必须为偶数且 ≤255 字节。
bool ParseMki(std::string_view token, std::vector<std::uint8_t>* out) {
    if (token.size() >= 2 && token[0] == '0' && (token[1] == 'x' || token[1] == 'X')) {
        token.remove_prefix(2);
    }
    if (token.empty() || token.size() % 2U != 0U || token.size() / 2U > kSrtpMkiMaxBytes) {
        return false;
    }
    std::vector<std::uint8_t> bytes(token.size() / 2U);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        const char high = token[i * 2U];
        const char low = token[i * 2U + 1U];
        if (!IsHexDigit(high) || !IsHexDigit(low)) {
            return false;
        }
        bytes[i] = static_cast<std::uint8_t>((HexValue(high) << 4U) | HexValue(low));
    }
    *out = std::move(bytes);
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// profile 名称
// ---------------------------------------------------------------------------

const char* SrtpProtectionProfileName(SrtpProtectionProfile profile) noexcept {
    for (const ProfileInfo& info : kProfiles) {
        if (info.profile == profile) {
            return info.canonical_name;
        }
    }
    return nullptr;
}

const char* SrtpProtectionProfileSdpName(SrtpProtectionProfile profile) noexcept {
    for (const ProfileInfo& info : kProfiles) {
        if (info.profile == profile) {
            return info.sdp_name;
        }
    }
    return nullptr;
}

bool ParseSrtpProtectionProfile(std::string_view name, SrtpProtectionProfile* out) noexcept {
    if (out == nullptr || name.empty()) {
        return false;
    }
    for (const ProfileInfo& info : kProfiles) {
        if (name == info.canonical_name || name == info.sdp_name) {
            *out = info.profile;
            return true;
        }
    }
    return false;
}

const char* SrtpKeyExportStatusName(SrtpKeyExportStatus status) noexcept {
    switch (status) {
        case SrtpKeyExportStatus::kOk:
            return "ok";
        case SrtpKeyExportStatus::kInvalidArgument:
            return "invalid_argument";
        case SrtpKeyExportStatus::kUnknownProfile:
            return "unknown_profile";
    }
    return nullptr;
}

const char* UseSrtpParseStatusName(UseSrtpParseStatus status) noexcept {
    switch (status) {
        case UseSrtpParseStatus::kOk:
            return "ok";
        case UseSrtpParseStatus::kEmpty:
            return "empty";
        case UseSrtpParseStatus::kMalformed:
            return "malformed";
        case UseSrtpParseStatus::kUnknownProfile:
            return "unknown_profile";
        case UseSrtpParseStatus::kDuplicateProfile:
            return "duplicate_profile";
        case UseSrtpParseStatus::kInvalidMki:
            return "invalid_mki";
        case UseSrtpParseStatus::kMissingProfile:
            return "missing_profile";
        case UseSrtpParseStatus::kNoSupportedProfile:
            return "no_supported_profile";
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// 密钥导出
// ---------------------------------------------------------------------------

SrtpKeyExportStatus ExportTlsKeyingMaterial(
    const std::uint8_t* master_secret, std::size_t master_secret_size, std::string_view label,
    const std::uint8_t* client_random, std::size_t client_random_size,
    const std::uint8_t* server_random, std::size_t server_random_size,
    const std::uint8_t* context, std::size_t context_size, bool use_context, std::uint8_t* out,
    std::size_t out_size) noexcept {
    // step1: 校验契约。DTLS 1.2 的 master_secret/random 长度是固定的，写死可以
    //        在调用方传错时立刻失败，而不是导出一段"看起来正常"的错误密钥。
    if (master_secret == nullptr || master_secret_size != kTls12MasterSecretBytes) {
        return SrtpKeyExportStatus::kInvalidArgument;
    }
    if (client_random == nullptr || client_random_size != kTlsRandomBytes) {
        return SrtpKeyExportStatus::kInvalidArgument;
    }
    if (server_random == nullptr || server_random_size != kTlsRandomBytes) {
        return SrtpKeyExportStatus::kInvalidArgument;
    }
    if (label.empty()) {
        return SrtpKeyExportStatus::kInvalidArgument;
    }
    if (use_context && context_size > 0xFFFFU) {
        return SrtpKeyExportStatus::kInvalidArgument;
    }
    if (use_context && context_size > 0 && context == nullptr) {
        return SrtpKeyExportStatus::kInvalidArgument;
    }
    if (out == nullptr && out_size > 0) {
        return SrtpKeyExportStatus::kInvalidArgument;
    }
    if (out_size == 0) {
        return SrtpKeyExportStatus::kOk;
    }

    // step2: seed = label || client_random || server_random [|| uint16(len) || context]。
    //        RFC 5705 的「无 context」与「零长度 context」是两种不同输入。
    std::vector<std::uint8_t> seed;
    seed.reserve(label.size() + kTlsRandomBytes * 2U + (use_context ? 2U + context_size : 0U));
    for (const char value : label) {
        seed.push_back(static_cast<std::uint8_t>(value));
    }
    seed.insert(seed.end(), client_random, client_random + client_random_size);
    seed.insert(seed.end(), server_random, server_random + server_random_size);
    if (use_context) {
        seed.push_back(static_cast<std::uint8_t>(context_size >> 8U));
        seed.push_back(static_cast<std::uint8_t>(context_size & 0xFFU));
        if (context_size > 0) {
            seed.insert(seed.end(), context, context + context_size);
        }
    }

    // step3: P_SHA256 直接写满 out；失败路径已在前面返回，不会留下半套输出。
    PHashSha256(master_secret, master_secret_size, seed.data(), seed.size(), out, out_size);
    Wipe(seed.data(), seed.size());
    return SrtpKeyExportStatus::kOk;
}

SrtpKeyExportStatus ExportSrtpKeys(const std::uint8_t* master_secret,
                                   std::size_t master_secret_size, const std::uint8_t* client_random,
                                   std::size_t client_random_size,
                                   const std::uint8_t* server_random,
                                   std::size_t server_random_size, SrtpProtectionProfile profile,
                                   SrtpKeyingMaterial* out) {
    if (out == nullptr) {
        return SrtpKeyExportStatus::kInvalidArgument;
    }
    const std::size_t key_bytes = SrtpMasterKeyBytes(profile);
    const std::size_t salt_bytes = SrtpMasterSaltBytes(profile);
    if (key_bytes == 0 || salt_bytes == 0) {
        return SrtpKeyExportStatus::kUnknownProfile;
    }

    // step2: 按 RFC 5764 §4.2 一次性导出 2*(key+salt)；无 context。
    const std::size_t total_bytes = 2U * (key_bytes + salt_bytes);
    std::vector<std::uint8_t> material(total_bytes);
    const SrtpKeyExportStatus status = ExportTlsKeyingMaterial(
        master_secret, master_secret_size, kDtlsSrtpExporterLabel, client_random,
        client_random_size, server_random, server_random_size, nullptr, 0, false, material.data(),
        material.size());
    if (status != SrtpKeyExportStatus::kOk) {
        Wipe(material.data(), material.size());
        return status;
    }

    // step3: 切分顺序固定：client key、server key、client salt、server salt。
    SrtpKeyingMaterial parsed;
    parsed.profile = profile;
    std::size_t offset = 0;
    auto take = [&material, &offset](std::size_t count) {
        std::vector<std::uint8_t> part(material.begin() + static_cast<std::ptrdiff_t>(offset),
                                       material.begin() +
                                           static_cast<std::ptrdiff_t>(offset + count));
        offset += count;
        return part;
    };
    parsed.client_write_master_key = take(key_bytes);
    parsed.server_write_master_key = take(key_bytes);
    parsed.client_write_master_salt = take(salt_bytes);
    parsed.server_write_master_salt = take(salt_bytes);
    Wipe(material.data(), material.size());

    // step4: 全部成功后才覆盖 out。
    *out = std::move(parsed);
    return SrtpKeyExportStatus::kOk;
}

void SrtpKeyingMaterial::Clear() noexcept {
    for (std::vector<std::uint8_t>* part :
         {&client_write_master_key, &server_write_master_key, &client_write_master_salt,
          &server_write_master_salt}) {
        if (!part->empty()) {
            Wipe(part->data(), part->size());
            part->clear();
        }
    }
}

// ---------------------------------------------------------------------------
// a=use_srtp 解析
// ---------------------------------------------------------------------------

UseSrtpParseStatus ParseUseSrtpAttribute(std::string_view value,
                                         std::uint32_t supported_profiles,
                                         UseSrtpAttribute* out) {
    if (out == nullptr) {
        return UseSrtpParseStatus::kMalformed;
    }

    // step1: 去前缀 + 裁剪空白；带换行说明调用方没有按行切分，直接拒绝。
    if (value.find('\n') != std::string_view::npos || value.find('\r') != std::string_view::npos) {
        return UseSrtpParseStatus::kMalformed;
    }
    std::string_view text = Trim(value);
    if (text.rfind("a=use_srtp:", 0) == 0) {
        text.remove_prefix(std::string_view("a=use_srtp:").size());
    } else if (text.rfind("use_srtp:", 0) == 0) {
        text.remove_prefix(std::string_view("use_srtp:").size());
    } else if (text.rfind("a=", 0) == 0) {
        return UseSrtpParseStatus::kMalformed;
    }
    text = Trim(text);
    if (text.empty()) {
        return UseSrtpParseStatus::kEmpty;
    }

    // step2: 按空白分词（SDP 规范用单空格，这里容忍连续空格/Tab）。
    std::vector<std::string_view> tokens;
    std::size_t position = 0;
    while (position < text.size()) {
        while (position < text.size() && IsAsciiSpace(text[position])) {
            ++position;
        }
        const std::size_t start = position;
        while (position < text.size() && !IsAsciiSpace(text[position])) {
            ++position;
        }
        if (start != position) {
            tokens.push_back(text.substr(start, position - start));
        }
    }
    if (tokens.empty()) {
        return UseSrtpParseStatus::kEmpty;
    }

    // step3/step4: profile 列表在前，MKI 只能出现在最后；任何未知/重复/错位都失败。
    UseSrtpAttribute parsed;
    bool mki_seen = false;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        SrtpProtectionProfile profile = SrtpProtectionProfile::kAes128CmHmacSha1_80;
        if (ParseSrtpProtectionProfile(tokens[i], &profile)) {
            if (mki_seen) {
                return UseSrtpParseStatus::kMalformed;
            }
            for (const SrtpProtectionProfile existing : parsed.profiles) {
                if (existing == profile) {
                    return UseSrtpParseStatus::kDuplicateProfile;
                }
            }
            parsed.profiles.push_back(profile);
            continue;
        }

        if (mki_seen) {
            return UseSrtpParseStatus::kMalformed;
        }
        if (!LooksLikeMki(tokens[i])) {
            return UseSrtpParseStatus::kUnknownProfile;
        }
        if (i + 1U != tokens.size()) {
            // MKI 后面还有 token：MKI 必须在最后（不能把后面的东西当第二个 MKI）。
            return UseSrtpParseStatus::kInvalidMki;
        }
        if (!ParseMki(tokens[i], &parsed.mki)) {
            return UseSrtpParseStatus::kInvalidMki;
        }
        parsed.has_mki = true;
        mki_seen = true;
    }
    if (parsed.profiles.empty()) {
        return UseSrtpParseStatus::kMissingProfile;
    }

    // step5: 至少一个 profile 被本地支持；否则不能建立 SRTP（不允许退化成明文）。
    std::uint32_t offered = 0;
    for (const SrtpProtectionProfile profile : parsed.profiles) {
        offered |= SrtpProfileMaskBit(profile);
    }
    if ((offered & supported_profiles) == 0) {
        return UseSrtpParseStatus::kNoSupportedProfile;
    }

    // step6: 全部成功后才写 out。
    *out = std::move(parsed);
    return UseSrtpParseStatus::kOk;
}

}  // namespace go2cpp::media
