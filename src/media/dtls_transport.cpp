/**
 * @file dtls_transport.cpp
 * @brief DTLS 传输骨架实现：配置校验、状态/错误名与 null 后端。
 *
 * @details 本文件**不包含**任何 TLS 握手代码。真实后端（OpenSSL
 *          `DTLS_method()` + `SSL_export_keying_material`）接入时，只需要：
 *          1. 在 `CreateDtlsTransport()` 里按编译开关返回真实实现；
 *          2. 真实实现复用本文件的 `ValidateDtlsConfig()`；
 *          3. 握手完成后用 G2 的 `VerifyFingerprint()` 校验对端证书，
 *             失败返回 `kFingerprintMismatch` 并把状态置 `kFailed`。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include "go2cpp/media/dtls_transport.hpp"

#include "go2cpp/media/signaling.hpp"

#include <cstddef>

namespace go2cpp::media {
namespace {

char LowerAscii(char value) noexcept {
    if (value >= 'A' && value <= 'Z') {
        return static_cast<char>(value - 'A' + 'a');
    }
    return value;
}

bool StartsWithIgnoreCase(std::string_view text, std::string_view prefix) noexcept {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (LowerAscii(text[i]) != LowerAscii(prefix[i])) {
            return false;
        }
    }
    return true;
}

bool IsHexDigit(char value) noexcept {
    return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f') ||
           (value >= 'A' && value <= 'F');
}

/**
 * @brief 校验 RFC 8122 的 `sha-256 AB:CD:...`（恰好 103 字符）。
 *
 * @param text [in] `a=fingerprint` 的属性值（不含 `a=fingerprint:` 前缀）。
 * @return true 表示格式合法；算法名与十六进制大小写不敏感。
 *
 * @note 这里只校验**格式**；真正的摘要比对在 G2 的 `VerifyFingerprint()`。
 *       指纹允许为空（SDP 尚未到达），由真实后端在握手后拒绝空指纹。
 *
 * ## 为什么必须恰好 103 字符（P2-03）
 * G2 signalling 的 `IsCanonicalFingerprint`（signaling.cpp）定义的口径是
 * `sha-256 ` + 32 组两位十六进制 + 31 个冒号 = 8 + 64 + 31 = 103 字符，
 * 不接受任何额外空白。G6 的旧实现先 Trim、再**跳过多余空格**，于是
 * `"sha-256    AB:..."` 在 G6 被接受、在 G2 被拒绝——同一条 SDP 属性
 * 在两个模块得到相反结论。这里改为与 G2 逐字符一致：长度必须 103，
 * 前缀恰好 `sha-256 `（算法名大小写不敏感），其后 32 组两位 hex。
 *
 * ## 并发/失败语义
 * 纯函数、无分配、任意线程可调用；不抛异常。
 */
bool IsValidSha256Fingerprint(std::string_view text) noexcept {
    constexpr std::string_view kPrefix = "sha-256 ";
    if (text.size() != kPrefix.size() + 95U) {
        return false;
    }
    if (!StartsWithIgnoreCase(text.substr(0, kPrefix.size()), kPrefix)) {
        return false;
    }
    for (std::size_t group = 0; group < 32U; ++group) {
        const std::size_t offset = kPrefix.size() + group * 3U;
        if (!IsHexDigit(text[offset]) || !IsHexDigit(text[offset + 1])) {
            return false;
        }
        if (group + 1U < 32U && text[offset + 2] != ':') {
            return false;
        }
    }
    return true;
}

}  // namespace

const char* DtlsStateName(DtlsState state) noexcept {
    switch (state) {
        case DtlsState::kNew:
            return "new";
        case DtlsState::kConnecting:
            return "connecting";
        case DtlsState::kConnected:
            return "connected";
        case DtlsState::kFailed:
            return "failed";
    }
    return "unknown";
}

const char* DtlsStatusName(DtlsStatus status) noexcept {
    switch (status) {
        case DtlsStatus::kOk:
            return "ok";
        case DtlsStatus::kInvalidArgument:
            return "invalid_argument";
        case DtlsStatus::kPlatformUnsupported:
            return "platform_unsupported";
        case DtlsStatus::kWrongState:
            return "wrong_state";
        case DtlsStatus::kHandshakeFailed:
            return "handshake_failed";
        case DtlsStatus::kFingerprintMismatch:
            return "fingerprint_mismatch";
        case DtlsStatus::kNotConnected:
            return "not_connected";
        case DtlsStatus::kBufferTooSmall:
            return "buffer_too_small";
    }
    return "unknown";
}

const char* DtlsRoleName(DtlsRole role) noexcept {
    switch (role) {
        case DtlsRole::kClient:
            return "client";
        case DtlsRole::kServer:
            return "server";
    }
    return "unknown";
}

DtlsStatus ValidateDtlsConfig(const DtlsConfig& config) noexcept {
    // step1: role 必须是枚举内值（防止调用方把 int 强转进来）。
    if (config.role != DtlsRole::kClient && config.role != DtlsRole::kServer) {
        return DtlsStatus::kInvalidArgument;
    }

    // step2: 至少一个合法 profile，且不允许重复（重复会让协商结果依赖顺序）。
    if (config.srtp_profiles.empty()) {
        return DtlsStatus::kInvalidArgument;
    }
    for (const SrtpProtectionProfile profile : config.srtp_profiles) {
        if (SrtpMasterKeyBytes(profile) == 0 || SrtpMasterSaltBytes(profile) == 0) {
            return DtlsStatus::kInvalidArgument;
        }
    }
    for (std::size_t i = 0; i < config.srtp_profiles.size(); ++i) {
        for (std::size_t j = i + 1U; j < config.srtp_profiles.size(); ++j) {
            if (config.srtp_profiles[i] == config.srtp_profiles[j]) {
                return DtlsStatus::kInvalidArgument;
            }
        }
    }

    // step3: 指纹格式（空串合法，表示 SDP 尚未到达；真实后端握手后仍为空必须拒绝）。
    if (!config.remote_fingerprint.empty() &&
        !IsValidSha256Fingerprint(config.remote_fingerprint)) {
        return DtlsStatus::kInvalidArgument;
    }

    // step4: 本端身份非空时，证书 DER 必须非空（私钥句柄由 G2 内部保证）。
    if (config.local_identity != nullptr && config.local_identity->certificate_der.empty()) {
        return DtlsStatus::kInvalidArgument;
    }
    return DtlsStatus::kOk;
}

// ---------------------------------------------------------------------------
// NullDtlsTransport
// ---------------------------------------------------------------------------

DtlsStatus NullDtlsTransport::Start(const DtlsConfig& config) {
    const DtlsStatus validation = ValidateDtlsConfig(config);
    if (validation != DtlsStatus::kOk) {
        return validation;
    }
    return DtlsStatus::kPlatformUnsupported;
}

DtlsStatus NullDtlsTransport::Step() {
    return DtlsStatus::kPlatformUnsupported;
}

DtlsState NullDtlsTransport::state() const noexcept {
    return DtlsState::kNew;
}

DtlsStatus NullDtlsTransport::NegotiatedSrtpProfile(SrtpProtectionProfile* profile) const noexcept {
    if (profile == nullptr) {
        return DtlsStatus::kInvalidArgument;
    }
    return DtlsStatus::kPlatformUnsupported;
}

DtlsStatus NullDtlsTransport::ExportKeyingMaterial(std::string_view label,
                                                   const std::uint8_t* context,
                                                   std::size_t context_size, bool use_context,
                                                   std::uint8_t* out, std::size_t out_size) {
    if (label.empty()) {
        return DtlsStatus::kInvalidArgument;
    }
    if (use_context && context_size > 0xFFFFU) {
        return DtlsStatus::kInvalidArgument;
    }
    if (use_context && context_size > 0 && context == nullptr) {
        return DtlsStatus::kInvalidArgument;
    }
    if (out == nullptr && out_size > 0) {
        return DtlsStatus::kInvalidArgument;
    }
    return DtlsStatus::kPlatformUnsupported;
}

DtlsStatus NullDtlsTransport::Send(const std::uint8_t* datagram, std::size_t size) {
    if (datagram == nullptr || size == 0) {
        return DtlsStatus::kInvalidArgument;
    }
    return DtlsStatus::kPlatformUnsupported;
}

DtlsStatus NullDtlsTransport::Receive(const std::uint8_t* datagram, std::size_t size) {
    if (datagram == nullptr || size == 0) {
        return DtlsStatus::kInvalidArgument;
    }
    return DtlsStatus::kPlatformUnsupported;
}

bool DtlsBackendAvailable() noexcept {
    // G6 本轮只做骨架：真实 OpenSSL 后端接入后改为编译期常量 true。
    return false;
}

std::unique_ptr<DtlsTransport> CreateDtlsTransport() {
    // 后端选择点：将来在这里按 GO2CPP_MEDIA_HAVE_OPENSSL_DTLS 分支返回真实实现。
    return std::make_unique<NullDtlsTransport>();
}

}  // namespace go2cpp::media
