/**
 * @file signaling.cpp
 * @brief SDP 子集解析/序列化、ICE 候选、信令消息与 offer/answer 状态机实现。
 * @details 解析器是严格的**行状态机**：
 *
 *          - 会话级行（v/o/s/t/a=group）只允许出现在第一个 `m=` 之前；
 *          - 媒体级行（m/c/a）归入当前媒体段，`m=` 出现即切段；
 *          - 未知属性（`a=rtcp-mux` 等）直接忽略，保证与浏览器 SDP 互通；
 *          - 已知但非法的行（坏 candidate、坏 rtpmap、坏方向）整体失败，
 *            不做「尽量解析」——半套候选比没有候选更难排查。
 *
 *          序列化按固定顺序输出，保证同一描述多次 `ToSdp()` 逐字节一致，
 *          测试可以对整段文本做断言。
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include "go2cpp/media/signaling.hpp"

#include "go2cpp/tools/strconv_core.hpp"
#include "go2cpp/tools/strings.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// 本端 DTLS 证书：libcrypto 用动态加载（go2cpp_media 不链接 OpenSSL，
// audio.cpp 的 Opus 也是同一模式），这样「运行时没有 libcrypto」可以
// 显式返回 kPlatformUnsupported，而不是链接期失败。
#if defined(_WIN32)
// 本文件用了 std::min/std::max，必须屏蔽 windows.h 的 min/max 宏。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace go2cpp::media {
namespace {

constexpr std::string_view kSignalMagic = "g2p-signal/1";

// ---------------------------------------------------------------------------
// 字符串/数字工具
// ---------------------------------------------------------------------------

std::string_view TrimView(std::string_view text) { return AsciiTrimView(text); }

std::string ToLower(std::string_view text) { return AsciiToLower(text); }

bool StartsWith(std::string_view text, std::string_view prefix) {
    return HasPrefix(text, prefix);
}

bool ParseUint(std::string_view text, std::uint64_t limit, std::uint64_t* value) {
    // 旧实现的「长度 > 20 直接拒绝」前置条件原样保留（u64 十进制最多 20 位；
    // 保留它才能维持对前导零长串的既有拒绝行为），数值语义交给 strconv_core。
    if (text.size() > 20) {
        return false;
    }
    return strconv_core::ParseU64Within(text, limit, value);
}

bool ParseU8(std::string_view text, std::uint8_t* value) {
    std::uint64_t parsed = 0;
    if (!ParseUint(text, 255, &parsed)) {
        return false;
    }
    *value = static_cast<std::uint8_t>(parsed);
    return true;
}

bool ParseU16(std::string_view text, std::uint16_t* value) {
    std::uint64_t parsed = 0;
    if (!ParseUint(text, 65535, &parsed)) {
        return false;
    }
    *value = static_cast<std::uint16_t>(parsed);
    return true;
}

bool ParseU32(std::string_view text, std::uint32_t* value) {
    std::uint64_t parsed = 0;
    if (!ParseUint(text, 0xFFFFFFFFULL, &parsed)) {
        return false;
    }
    *value = static_cast<std::uint32_t>(parsed);
    return true;
}

bool ParseU64(std::string_view text, std::uint64_t* value) {
    return ParseUint(text, 0xFFFFFFFFFFFFFFFFULL, value);
}

/// @brief 按空白切分；token 只引用输入，不分配字符串（控制面解析热点）。
std::vector<std::string_view> SplitWhitespace(std::string_view text) {
    std::vector<std::string_view> tokens;
    tokens.reserve(8);
    std::size_t index = 0;
    while (index < text.size()) {
        while (index < text.size() && std::isspace(static_cast<unsigned char>(text[index])) != 0) {
            ++index;
        }
        const std::size_t begin = index;
        while (index < text.size() && std::isspace(static_cast<unsigned char>(text[index])) == 0) {
            ++index;
        }
        if (index > begin) {
            tokens.push_back(text.substr(begin, index - begin));
        }
    }
    return tokens;
}

std::vector<std::string_view> SplitChar(std::string_view text, char separator) {
    std::vector<std::string_view> parts;
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const std::size_t end = text.find(separator, begin);
        if (end == std::string_view::npos) {
            parts.push_back(text.substr(begin));
            break;
        }
        parts.push_back(text.substr(begin, end - begin));
        begin = end + 1;
    }
    return parts;
}

/// @brief 按 `\n` 切行；行视图直接指向输入 SDP，避免逐行拷贝。
std::vector<std::string_view> SplitLines(std::string_view text) {
    std::vector<std::string_view> lines;
    lines.reserve(text.size() / 32 + 1);
    std::size_t begin = 0;
    while (begin < text.size()) {
        std::size_t end = text.find('\n', begin);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        std::string_view line = text.substr(begin, end - begin);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        lines.push_back(line);
        begin = end + 1;
    }
    return lines;
}

void SetError(std::string* error, std::string_view message) {
    if (error != nullptr) {
        *error = std::string(message);
    }
}

bool IsValidAddress(std::string_view address) {
    if (address.empty() || address.size() > 64) {
        return false;
    }
    if (address.find(':') != std::string_view::npos) {
        std::size_t colons = 0;
        bool has_hex = false;
        for (const char ch : address) {
            if (ch == ':') {
                ++colons;
                continue;
            }
            if (ch == '.') {
                continue;
            }
            if (ch == '%') {
                return has_hex;
            }
            if (std::isxdigit(static_cast<unsigned char>(ch)) == 0) {
                return false;
            }
            has_hex = true;
        }
        return colons >= 2 && has_hex;
    }
    const std::vector<std::string_view> parts = SplitChar(address, '.');
    if (parts.size() != 4) {
        return false;
    }
    for (const std::string_view part : parts) {
        std::uint64_t value = 0;
        if (part.empty() || !ParseUint(part, 255, &value)) {
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// 随机凭据（ICE ufrag/pwd、session id）
// ---------------------------------------------------------------------------

std::mt19937& Rng() {
    static std::mt19937 engine([] {
        std::random_device device;
        std::seed_seq seed{device(), device(), device(), device()};
        return std::mt19937(seed);
    }());
    return engine;
}

std::string RandomToken(std::size_t length, std::string_view alphabet) {
    std::uniform_int_distribution<std::size_t> distribution(0, alphabet.size() - 1);
    std::string token(length, ' ');
    for (char& ch : token) {
        ch = alphabet[distribution(Rng())];
    }
    return token;
}

std::string GenerateSessionId() {
    return RandomToken(16, "0123456789abcdef");
}

std::string GenerateUfrag() {
    return RandomToken(8, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+/");
}

std::string GeneratePwd() {
    return RandomToken(24, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+/");
}

// ---------------------------------------------------------------------------
// 本端 DTLS 身份：libcrypto 动态加载 + 自签 P-256 证书
// ---------------------------------------------------------------------------
//
// 为什么不用 `#include <openssl/x509.h>` 直接链接：`go2cpp_media` 的 CMake
// 目标没有链接 libcrypto，而本模块的约定是「缺失依赖 → 显式降级」。动态加载
// 让「运行时没有 libcrypto」变成可上报的 kPlatformUnsupported，与 audio.cpp
// 的 Opus 处理一致；有 libcrypto 时走的是同一套 OpenSSL API。
//
// 为什么进程内临时而不落盘：私钥一旦落盘就有权限/残留/多实例一致性问题，
// WebRTC 的证书本来就是「一次会话、用完即弃」（libwebrtc 也是进程内内存）。
// 会话生命周期内共用同一份身份，保证 SDP 指纹与握手证书一致。

/// @brief libcrypto 的运行时句柄；只有全部必需符号都拿到时 available 才为 true。
struct CryptoApi {
    bool available = false;
    void* handle = nullptr;

    // EVP：EC 密钥对生成。
    void* (*pkey_ctx_new_id)(int type, void* engine) = nullptr;
    void (*pkey_ctx_free)(void* ctx) = nullptr;
    int (*pkey_keygen_init)(void* ctx) = nullptr;
    int (*pkey_ctx_set_ec_paramgen_curve_nid)(void* ctx, int nid) = nullptr;
    int (*pkey_keygen)(void* ctx, void** key) = nullptr;
    void (*pkey_free)(void* key) = nullptr;

    // X509：证书构造与签名。
    void* (*x509_new)() = nullptr;
    void (*x509_free)(void* certificate) = nullptr;
    int (*x509_set_version)(void* certificate, long version) = nullptr;
    void* (*x509_get_serial_number)(void* certificate) = nullptr;
    int (*asn1_integer_set)(void* integer, long value) = nullptr;
    int (*x509_set_pubkey)(void* certificate, void* key) = nullptr;
    void* (*x509_name_new)() = nullptr;
    void (*x509_name_free)(void* name) = nullptr;
    int (*x509_name_add_entry_by_txt)(void* name, const char* field, int type,
                                      const unsigned char* bytes, int length, int location,
                                      int set) = nullptr;
    int (*x509_set_subject_name)(void* certificate, void* name) = nullptr;
    int (*x509_set_issuer_name)(void* certificate, void* name) = nullptr;
    void* (*x509_getm_not_before)(void* certificate) = nullptr;
    void* (*x509_getm_not_after)(void* certificate) = nullptr;
    void* (*x509_gmtime_adj)(void* time, long offset_seconds) = nullptr;
    int (*x509_sign)(void* certificate, void* key, const void* digest) = nullptr;
    const void* (*evp_sha256)() = nullptr;

    // 证书扩展：让自签证书的结构与真实 WebRTC 身份一致（失败不影响指纹）。
    int (*obj_txt2nid)(const char* name) = nullptr;
    void* (*x509v3_ext_conf_nid)(void* conf, void* ctx, int nid, const char* value) = nullptr;
    int (*x509_add_ext)(void* certificate, void* extension, int location) = nullptr;
    void (*x509_extension_free)(void* extension) = nullptr;

    // DER 序列化与 SHA-256。
    int (*i2d_x509)(const void* certificate, unsigned char** out) = nullptr;
    /// OpenSSL 1.1+ 的释放入口：`OPENSSL_free` 是宏，真实符号是
    /// `CRYPTO_free(ptr, file, line)`（file/line 只用于内存调试日志）。
    void (*crypto_free)(void* block, const char* file, int line) = nullptr;
    unsigned char* (*sha256)(const unsigned char* data, std::size_t size,
                             unsigned char* out) = nullptr;
};

/// @brief 解析一个符号；平台差异只在这里出现。
void* CryptoAddress(void* handle, const char* symbol) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(handle), symbol));
#else
    return ::dlsym(handle, symbol);
#endif
}

#if defined(_WIN32)
/// @brief 判断路径是否为 Windows 绝对路径（`X:\...` 或 `\\server\share`）。
bool IsAbsoluteWindowsPath(const std::string& path) noexcept {
    if (path.size() >= 3) {
        const char drive = path[0];
        const bool drive_letter =
            (drive >= 'a' && drive <= 'z') || (drive >= 'A' && drive <= 'Z');
        if (drive_letter && path[1] == ':' && (path[2] == '\\' || path[2] == '/')) {
            return true;
        }
    }
    return path.size() >= 2 && path[0] == '\\' && path[1] == '\\';
}

/// @brief 取可执行文件所在目录（带末尾分隔符）；失败返回空串。
std::string ExecutableDirectory() {
    std::string buffer(static_cast<std::size_t>(MAX_PATH) * 4U, '\0');
    const DWORD length =
        ::GetModuleFileNameA(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || static_cast<std::size_t>(length) >= buffer.size()) {
        return {};
    }
    buffer.resize(static_cast<std::size_t>(length));
    const std::size_t slash = buffer.find_last_of("\\/");
    if (slash == std::string::npos) {
        return {};
    }
    return buffer.substr(0, slash + 1);
}

/// @brief 取系统目录（System32，带末尾分隔符）；失败返回空串。
std::string SystemDirectory() {
    std::string buffer(static_cast<std::size_t>(MAX_PATH) * 2U, '\0');
    const UINT length =
        ::GetSystemDirectoryA(buffer.data(), static_cast<UINT>(buffer.size()));
    if (length == 0 || static_cast<std::size_t>(length) >= buffer.size()) {
        return {};
    }
    buffer.resize(static_cast<std::size_t>(length));
    return buffer + "\\";
}
#endif

/**
 * @brief 从**受信白名单目录**加载动态库；Linux 仍用 soname 交给 dlopen。
 *
 * @param name [in] 库文件名（如 `libcrypto-3-x64.dll` / `libcrypto.so.3`）。
 * @return 成功返回句柄；找不到或平台不支持返回 nullptr。
 *
 * ## 为什么 Windows 不再把裸名交给 LoadLibraryA（P2-03）
 * `LoadLibraryA("libcrypto-3-x64.dll")` 按默认搜索顺序解析，其中包含
 * **应用当前目录**与 `PATH`。任意可写的当前目录（用户下载目录、临时
 * 目录、被解压的工程目录）都能放一个同名 DLL，进程加载即执行其
 * `DllMain`——这是经典的 DLL 搜索劫持。修复后只接受两个绝对路径：
 * 1) 本可执行文件所在目录（部署时把 libcrypto 放在 exe 旁边）；
 * 2) `System32`（系统安装的 OpenSSL）。
 * 两者都由系统 API 给出绝对路径，当前目录与 `PATH` 不再参与解析；
 * `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32`
 * 同时把**依赖 DLL** 的解析也约束在这两个目录内。
 *
 * ## 边界
 * - 文件不存在时跳过该候选（不调用 LoadLibrary，避免错误弹窗/日志噪音）；
 * - 相对名在没有上述目录命中时返回 nullptr，绝不回退到裸名加载；
 * - Linux 的 `dlopen(soname)` 由 `ld.so` 缓存解析，不搜索当前目录，
 *   与 Windows 的默认搜索顺序语义不同，故保持原样。
 */
void* LoadTrustedLibrary(const char* name) {
#if defined(_WIN32)
    const std::string application_dir = ExecutableDirectory();
    const std::string system_dir = SystemDirectory();
    const std::string candidates[] = {application_dir + name, system_dir + name};
    for (const std::string& path : candidates) {
        if (!IsAbsoluteWindowsPath(path)) {
            continue;
        }
        if (::GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            continue;
        }
        const HMODULE module = ::LoadLibraryExA(
            path.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (module != nullptr) {
            return reinterpret_cast<void*>(module);
        }
    }
    return nullptr;
#else
    return ::dlopen(name, RTLD_NOW | RTLD_LOCAL);
#endif
}

template <typename Function>
bool BindCryptoSymbol(void* handle, const char* symbol, Function& target) {
    target = reinterpret_cast<Function>(CryptoAddress(handle, symbol));
    return target != nullptr;
}

/// @brief 打开 libcrypto 并绑定全部必需符号；缺任何一个都视为不可用。
CryptoApi LoadCryptoApi() {
    CryptoApi api;
    constexpr const char* kLibraries[] = {
#if defined(_WIN32)
        "libcrypto-3-x64.dll",
        "libcrypto-1_1-x64.dll",
        "libcrypto.dll",
#else
        "libcrypto.so.3",
        "libcrypto.so.1.1",
        "libcrypto.so",
#endif
    };
    for (const char* name : kLibraries) {
        // 平台差异收敛在 LoadTrustedLibrary：Windows 只从白名单目录取绝对
        // 路径，Linux 仍交给 dlopen。
        api.handle = LoadTrustedLibrary(name);
        if (api.handle != nullptr) {
            break;
        }
    }
    if (api.handle == nullptr) {
        return api;
    }

    bool ok = true;
    const auto bind = [&api, &ok](const char* symbol, auto& target) {
        ok = BindCryptoSymbol(api.handle, symbol, target) && ok;
    };
    bind("EVP_PKEY_CTX_new_id", api.pkey_ctx_new_id);
    bind("EVP_PKEY_CTX_free", api.pkey_ctx_free);
    bind("EVP_PKEY_keygen_init", api.pkey_keygen_init);
    bind("EVP_PKEY_CTX_set_ec_paramgen_curve_nid", api.pkey_ctx_set_ec_paramgen_curve_nid);
    bind("EVP_PKEY_keygen", api.pkey_keygen);
    bind("EVP_PKEY_free", api.pkey_free);
    bind("X509_new", api.x509_new);
    bind("X509_free", api.x509_free);
    bind("X509_set_version", api.x509_set_version);
    bind("X509_get_serialNumber", api.x509_get_serial_number);
    bind("ASN1_INTEGER_set", api.asn1_integer_set);
    bind("X509_set_pubkey", api.x509_set_pubkey);
    bind("X509_NAME_new", api.x509_name_new);
    bind("X509_NAME_free", api.x509_name_free);
    bind("X509_NAME_add_entry_by_txt", api.x509_name_add_entry_by_txt);
    bind("X509_set_subject_name", api.x509_set_subject_name);
    bind("X509_set_issuer_name", api.x509_set_issuer_name);
    bind("X509_getm_notBefore", api.x509_getm_not_before);
    bind("X509_getm_notAfter", api.x509_getm_not_after);
    bind("X509_gmtime_adj", api.x509_gmtime_adj);
    bind("X509_sign", api.x509_sign);
    bind("EVP_sha256", api.evp_sha256);
    bind("OBJ_txt2nid", api.obj_txt2nid);
    bind("X509V3_EXT_conf_nid", api.x509v3_ext_conf_nid);
    bind("X509_add_ext", api.x509_add_ext);
    bind("X509_EXTENSION_free", api.x509_extension_free);
    bind("i2d_X509", api.i2d_x509);
    bind("CRYPTO_free", api.crypto_free);
    bind("SHA256", api.sha256);
    api.available = ok;
    return api;
}

/// @brief 进程内唯一的 libcrypto 句柄（首次使用时加载，之后只读）。
const CryptoApi& Crypto() {
    static const CryptoApi api = LoadCryptoApi();
    return api;
}

/// @brief OpenSSL `EVP_PKEY_EC`（<openssl/evp.h>，1.1/3.x 取值稳定）。
constexpr int kEvpPkeyEc = 408;
/// @brief X.509 版本字段是 0-based：2 表示 v3。
constexpr int kX509Version3 = 2;
/// @brief OpenSSL `MBSTRING_ASC`（`MBSTRING_FLAG | 1`）。
constexpr int kMbstringAsc = 0x1001;
/// @brief 自签证书有效期 30 天（与 WebRTC 常见实现一致）。
constexpr long kCertificateValiditySeconds = 30L * 24L * 3600L;
/// @brief notBefore 回拨 1 小时，容忍两端时钟偏差。
constexpr long kCertificateClockSkewSeconds = 3600L;

/// @brief 进程级身份状态；失败状态也被缓存，避免重试时换证书。
struct IdentityState {
    DtlsIdentityStatus status = DtlsIdentityStatus::kGenerationFailed;
    DtlsIdentity identity;
    /// `EVP_PKEY*`；G6 建 DTLS 时消费，进程退出时由 OS 回收（不单独释放）。
    void* private_key = nullptr;
};

long NextCertificateSerial() {
    std::uniform_int_distribution<long> distribution(1, 0x7FFFFFFFL);
    return distribution(Rng());
}

/// @brief 加 basicConstraints/keyUsage；任一步失败都返回 false（缺失即报错）。
///
/// ## 为什么不能再「静默降级」（P2-03）
/// 旧实现遇到 `OBJ_txt2nid` 返回 0、`X509V3_EXT_conf_nid` 返回 nullptr 或
/// `X509_add_ext` 失败时直接 `return` / 丢弃返回值，证书照常签发——指纹
/// 随之改变，但对端看到的是一个**缺少 basicConstraints/keyUsage 的身份**，
/// 而本端日志里没有任何失败痕迹。这两条扩展是自签根结构的一部分
/// （libwebrtc `OpenSSLIdentity::GenerateCertificate` 也写），缺失时必须
/// 让 `GenerateIdentity` 走失败路径（kGenerationFailed），而不是发一张
/// 结构可疑的证书。
///
/// @return 两条扩展都成功添加返回 true；任一 NID/配置/添加失败返回 false。
bool AddCertificateExtensions(const CryptoApi& api, void* certificate) {
    const auto add = [&api, certificate](const char* nid_name, const char* value) -> bool {
        const int nid = api.obj_txt2nid(nid_name);
        if (nid == 0) {
            return false;
        }
        void* extension = api.x509v3_ext_conf_nid(nullptr, nullptr, nid, value);
        if (extension == nullptr) {
            return false;
        }
        const int added = api.x509_add_ext(certificate, extension, -1);
        api.x509_extension_free(extension);
        return added == 1;
    };
    // 与 libwebrtc `OpenSSLIdentity::GenerateCertificate` 的自签根形态一致。
    if (!add("basicConstraints", "critical,CA:TRUE")) {
        return false;
    }
    return add("keyUsage", "critical,digitalSignature,keyEncipherment");
}

/// @brief 32 字节摘要 → `sha-256 AB:CD:...`（RFC 8122，大写十六进制）。
std::string FormatFingerprint(const std::uint8_t* digest, std::size_t size) {
    if (digest == nullptr || size != 32) {
        return {};
    }
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string fingerprint = "sha-256 ";
    fingerprint.reserve(8 + 95);
    for (std::size_t index = 0; index < size; ++index) {
        if (index != 0) {
            fingerprint.push_back(':');
        }
        fingerprint.push_back(kHex[(digest[index] >> 4) & 0x0F]);
        fingerprint.push_back(kHex[digest[index] & 0x0F]);
    }
    return fingerprint;
}

/**
 * @brief 生成自签 EC P-256 身份（证书 DER + SHA-256 指纹 + 私钥）。
 *
 * @return 成功时 status=kOk，identity 填充且 fingerprint 与 DER 一致；
 *         libcrypto 不可用返回 kPlatformUnsupported；其余失败返回
 *         kGenerationFailed。所有中间 OpenSSL 对象都在返回前释放。
 *
 * ## 步骤
 * step1. 先建 EVP_PKEY_CTX 并 keygen P-256；ctx 用后立即释放；
 * step2. 填 X509 v3：序列号、CN/O、notBefore/notAfter、公钥、扩展、自签名；
 * step3. i2d_X509 得 DER，对 DER 求 SHA-256 并格式化；
 * step4. 失败路径统一释放 name/cert/key，不泄漏也不返回半成品。
 */
IdentityState GenerateIdentity() {
    IdentityState state;
    const CryptoApi& api = Crypto();
    if (!api.available) {
        state.status = DtlsIdentityStatus::kPlatformUnsupported;
        return state;
    }

    void* key = nullptr;
    void* certificate = nullptr;
    void* name = nullptr;
    bool ok = false;
    do {
        // step1: EC P-256 密钥对（曲线 NID 用名字查，避免硬编码 obj_mac.h 常量）。
        void* ctx = api.pkey_ctx_new_id(kEvpPkeyEc, nullptr);
        if (ctx == nullptr) {
            break;
        }
        const int curve = api.obj_txt2nid("prime256v1");
        const bool keygen_ok = api.pkey_keygen_init(ctx) == 1 && curve != 0 &&
                               api.pkey_ctx_set_ec_paramgen_curve_nid(ctx, curve) == 1 &&
                               api.pkey_keygen(ctx, &key) == 1 && key != nullptr;
        api.pkey_ctx_free(ctx);
        if (!keygen_ok) {
            break;
        }

        // step2: X.509 v3 自签证书。
        certificate = api.x509_new();
        name = api.x509_name_new();
        if (certificate == nullptr || name == nullptr) {
            break;
        }
        if (api.x509_set_version(certificate, kX509Version3) != 1) {
            break;
        }
        if (api.asn1_integer_set(api.x509_get_serial_number(certificate),
                                 NextCertificateSerial()) != 1) {
            break;
        }
        if (api.x509_name_add_entry_by_txt(name, "CN", kMbstringAsc,
                                           reinterpret_cast<const unsigned char*>("go2cpp"), -1,
                                           -1, 0) != 1) {
            break;
        }
        if (api.x509_name_add_entry_by_txt(
                name, "O", kMbstringAsc,
                reinterpret_cast<const unsigned char*>("go2cpp-webrtc"), -1, -1, 0) != 1) {
            break;
        }
        if (api.x509_set_subject_name(certificate, name) != 1 ||
            api.x509_set_issuer_name(certificate, name) != 1) {
            break;
        }
        if (api.x509_getm_not_before(certificate) == nullptr ||
            api.x509_getm_not_after(certificate) == nullptr ||
            api.x509_gmtime_adj(api.x509_getm_not_before(certificate),
                                -kCertificateClockSkewSeconds) == nullptr ||
            api.x509_gmtime_adj(api.x509_getm_not_after(certificate),
                                kCertificateValiditySeconds) == nullptr) {
            break;
        }
        if (api.x509_set_pubkey(certificate, key) != 1) {
            break;
        }
        if (!AddCertificateExtensions(api, certificate)) {
            break;
        }
        if (api.x509_sign(certificate, key, api.evp_sha256()) <= 0) {
            break;
        }

        // step3: DER + 指纹。
        unsigned char* buffer = nullptr;
        const int length = api.i2d_x509(certificate, &buffer);
        if (length <= 0 || buffer == nullptr) {
            break;
        }
        state.identity.certificate_der.assign(buffer, buffer + length);
        api.crypto_free(buffer, nullptr, 0);
        if (state.identity.certificate_der.empty()) {
            break;
        }
        std::uint8_t digest[32] = {};
        if (api.sha256(state.identity.certificate_der.data(),
                       state.identity.certificate_der.size(), digest) == nullptr) {
            break;
        }
        state.identity.fingerprint = FormatFingerprint(digest, sizeof(digest));
        if (state.identity.fingerprint.empty()) {
            break;
        }
        ok = true;
    } while (false);

    // step4: 失败路径统一释放；成功时私钥移交给进程级状态。
    if (name != nullptr) {
        api.x509_name_free(name);
    }
    if (certificate != nullptr) {
        api.x509_free(certificate);
    }
    if (!ok) {
        if (key != nullptr) {
            api.pkey_free(key);
        }
        return IdentityState{};
    }
    state.status = DtlsIdentityStatus::kOk;
    state.private_key = key;
    return state;
}

/// @brief 公开 API 的唯一状态来源；首次调用生成，之后恒定。
const IdentityState& LocalIdentityState() {
    static const IdentityState state = GenerateIdentity();
    return state;
}

/// @brief 十六进制字符（严格 ASCII，不接受 `+`/`-` 等）。
bool IsHexDigit(char ch) noexcept {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

/// @brief 严格校验 `sha-256 ` + 32 组两位十六进制、冒号分隔（RFC 8122）。
bool IsCanonicalFingerprint(std::string_view text) {
    constexpr std::string_view kPrefix = "sha-256 ";
    if (text.size() != kPrefix.size() + 95) {
        return false;
    }
    if (ToLower(text.substr(0, kPrefix.size())) != "sha-256 ") {
        return false;
    }
    for (std::size_t group = 0; group < 32; ++group) {
        const std::size_t offset = kPrefix.size() + group * 3;
        if (!IsHexDigit(text[offset]) || !IsHexDigit(text[offset + 1])) {
            return false;
        }
        if (group + 1 < 32 && text[offset + 2] != ':') {
            return false;
        }
    }
    return true;
}

std::uint64_t SteadyNowMs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

// ---------------------------------------------------------------------------
// 默认媒体与描述填充
// ---------------------------------------------------------------------------

MediaDescription DefaultVideoMedia() {
    MediaDescription media;
    media.kind = MediaKind::kVideo;
    media.mid = "0";
    media.direction = SdpDirection::kSendRecv;
    media.codecs.push_back(RtpCodec{96, "H264", 90000, 1, "packetization-mode=1"});
    return media;
}

MediaDescription DefaultAudioMedia() {
    MediaDescription media;
    media.kind = MediaKind::kAudio;
    media.mid = "1";
    media.direction = SdpDirection::kSendRecv;
    media.codecs.push_back(RtpCodec{111, "opus", 48000, 2, "minptime=10;useinbandfec=1"});
    return media;
}

std::vector<MediaDescription> DefaultMediaList() {
    std::vector<MediaDescription> media;
    media.push_back(DefaultVideoMedia());
    media.push_back(DefaultAudioMedia());
    return media;
}

std::string ConnectionLine(std::string_view address) {
    const char* version = address.find(':') == std::string_view::npos ? "IP4" : "IP6";
    std::ostringstream line;
    line << "c=IN " << version << ' ' << address << '\n';
    return line.str();
}

std::string RtpmapLine(const RtpCodec& codec) {
    std::ostringstream line;
    line << "a=rtpmap:" << static_cast<int>(codec.payload_type) << ' ' << codec.encoding_name << '/'
         << codec.clock_rate;
    if (codec.channels > 1) {
        line << '/' << static_cast<int>(codec.channels);
    }
    line << '\n';
    return line.str();
}

bool IsSetupCompatible(DtlsSetup offer_setup, DtlsSetup answer_setup) noexcept {
    switch (offer_setup) {
        case DtlsSetup::kActpass:
            return answer_setup == DtlsSetup::kActive || answer_setup == DtlsSetup::kPassive;
        case DtlsSetup::kActive:
            return answer_setup == DtlsSetup::kPassive;
        case DtlsSetup::kPassive:
            return answer_setup == DtlsSetup::kActive;
    }
    return false;
}

void AddCandidateToDescription(SessionDescription* description, const IceCandidate& candidate) {
    for (MediaDescription& media : description->media) {
        if (std::find(media.candidates.begin(), media.candidates.end(), candidate) ==
            media.candidates.end()) {
            media.candidates.push_back(candidate);
        }
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// 本端 DTLS 身份：公开 API
// ---------------------------------------------------------------------------

const char* DtlsIdentityStatusName(DtlsIdentityStatus status) noexcept {
    switch (status) {
        case DtlsIdentityStatus::kOk:
            return "ok";
        case DtlsIdentityStatus::kPlatformUnsupported:
            return "platform-unsupported";
        case DtlsIdentityStatus::kGenerationFailed:
            return "generation-failed";
    }
    return "unknown";
}

DtlsIdentityStatus GetLocalDtlsIdentity(DtlsIdentity* identity) {
    const IdentityState& state = LocalIdentityState();
    if (identity != nullptr && state.status == DtlsIdentityStatus::kOk) {
        *identity = state.identity;
    }
    return state.status;
}

std::string LocalFingerprint() {
    const IdentityState& state = LocalIdentityState();
    return state.status == DtlsIdentityStatus::kOk ? state.identity.fingerprint : std::string();
}

std::string ComputeCertificateFingerprint(const std::uint8_t* certificate_der,
                                          std::size_t certificate_der_size) {
    if (certificate_der == nullptr || certificate_der_size == 0) {
        return {};
    }
    const CryptoApi& api = Crypto();
    if (!api.available) {
        return {};
    }
    std::uint8_t digest[32] = {};
    if (api.sha256(certificate_der, certificate_der_size, digest) == nullptr) {
        return {};
    }
    return FormatFingerprint(digest, sizeof(digest));
}

bool VerifyFingerprint(const std::uint8_t* certificate_der, std::size_t certificate_der_size,
                       std::string_view expected_fingerprint) {
    // step1: 空输入与非法格式直接拒绝——避免「前缀相同的短串」混过比较。
    if (certificate_der == nullptr || certificate_der_size == 0) {
        return false;
    }
    if (!IsCanonicalFingerprint(expected_fingerprint)) {
        return false;
    }
    // step2: 对 DER 字节求摘要（不解析证书结构；改一字节必然失败）。
    const std::string actual = ComputeCertificateFingerprint(certificate_der, certificate_der_size);
    if (actual.empty()) {
        return false;
    }
    // step3: RFC 8122 只规定输出大写；比较时容忍大小写差异。
    return ToLower(actual) == ToLower(std::string(expected_fingerprint));
}

// ---------------------------------------------------------------------------
// 枚举名
// ---------------------------------------------------------------------------

const char* IceCandidateTypeName(IceCandidateType type) noexcept {
    switch (type) {
        case IceCandidateType::kHost:
            return "host";
        case IceCandidateType::kSrflx:
            return "srflx";
        case IceCandidateType::kPrflx:
            return "prflx";
        case IceCandidateType::kRelay:
            return "relay";
    }
    return "unknown";
}

std::optional<IceCandidateType> ParseIceCandidateType(std::string_view name) {
    const std::string lowered = ToLower(name);
    if (lowered == "host") {
        return IceCandidateType::kHost;
    }
    if (lowered == "srflx") {
        return IceCandidateType::kSrflx;
    }
    if (lowered == "prflx") {
        return IceCandidateType::kPrflx;
    }
    if (lowered == "relay") {
        return IceCandidateType::kRelay;
    }
    return std::nullopt;
}

std::uint32_t IceCandidateTypePreference(IceCandidateType type) noexcept {
    switch (type) {
        case IceCandidateType::kHost:
            return 126;
        case IceCandidateType::kPrflx:
            return 110;
        case IceCandidateType::kSrflx:
            return 100;
        case IceCandidateType::kRelay:
            return 0;
    }
    return 0;
}

std::uint32_t ComputeIceCandidatePriority(IceCandidateType type, std::uint32_t local_pref,
                                          std::uint8_t component) noexcept {
    const std::uint32_t type_pref = IceCandidateTypePreference(type);
    const std::uint32_t local = local_pref & 0xFFFFU;
    const std::uint32_t component_value = 256U - (component == 0 ? 1U : component);
    return (type_pref << 24U) | (local << 8U) | (component_value & 0xFFU);
}

const char* SdpTypeName(SdpType type) noexcept {
    return type == SdpType::kOffer ? "offer" : "answer";
}

std::optional<SdpType> ParseSdpType(std::string_view name) {
    const std::string lowered = ToLower(name);
    if (lowered == "offer") {
        return SdpType::kOffer;
    }
    if (lowered == "answer") {
        return SdpType::kAnswer;
    }
    return std::nullopt;
}

const char* MediaKindName(MediaKind kind) noexcept {
    switch (kind) {
        case MediaKind::kVideo:
            return "video";
        case MediaKind::kAudio:
            return "audio";
        case MediaKind::kApplication:
            return "application";
    }
    return "unknown";
}

std::optional<MediaKind> ParseMediaKind(std::string_view name) {
    const std::string lowered = ToLower(name);
    if (lowered == "video") {
        return MediaKind::kVideo;
    }
    if (lowered == "audio") {
        return MediaKind::kAudio;
    }
    if (lowered == "application") {
        return MediaKind::kApplication;
    }
    return std::nullopt;
}

const char* SdpDirectionName(SdpDirection direction) noexcept {
    switch (direction) {
        case SdpDirection::kSendRecv:
            return "sendrecv";
        case SdpDirection::kSendOnly:
            return "sendonly";
        case SdpDirection::kRecvOnly:
            return "recvonly";
        case SdpDirection::kInactive:
            return "inactive";
    }
    return "unknown";
}

std::optional<SdpDirection> ParseSdpDirection(std::string_view name) {
    const std::string lowered = ToLower(name);
    if (lowered == "sendrecv") {
        return SdpDirection::kSendRecv;
    }
    if (lowered == "sendonly") {
        return SdpDirection::kSendOnly;
    }
    if (lowered == "recvonly") {
        return SdpDirection::kRecvOnly;
    }
    if (lowered == "inactive") {
        return SdpDirection::kInactive;
    }
    return std::nullopt;
}

SdpDirection ReverseDirection(SdpDirection direction) noexcept {
    switch (direction) {
        case SdpDirection::kSendRecv:
            return SdpDirection::kSendRecv;
        case SdpDirection::kSendOnly:
            return SdpDirection::kRecvOnly;
        case SdpDirection::kRecvOnly:
            return SdpDirection::kSendOnly;
        case SdpDirection::kInactive:
            return SdpDirection::kInactive;
    }
    return SdpDirection::kInactive;
}

bool IsDirectionCompatible(SdpDirection offer, SdpDirection answer) noexcept {
    switch (offer) {
        case SdpDirection::kSendRecv:
            return true;
        case SdpDirection::kSendOnly:
            return answer == SdpDirection::kRecvOnly || answer == SdpDirection::kInactive;
        case SdpDirection::kRecvOnly:
            return answer == SdpDirection::kSendOnly || answer == SdpDirection::kInactive;
        case SdpDirection::kInactive:
            return answer == SdpDirection::kInactive;
    }
    return false;
}

const char* DtlsSetupName(DtlsSetup setup) noexcept {
    switch (setup) {
        case DtlsSetup::kActpass:
            return "actpass";
        case DtlsSetup::kActive:
            return "active";
        case DtlsSetup::kPassive:
            return "passive";
    }
    return "unknown";
}

std::optional<DtlsSetup> ParseDtlsSetup(std::string_view name) {
    const std::string lowered = ToLower(name);
    if (lowered == "actpass") {
        return DtlsSetup::kActpass;
    }
    if (lowered == "active") {
        return DtlsSetup::kActive;
    }
    if (lowered == "passive") {
        return DtlsSetup::kPassive;
    }
    return std::nullopt;
}

DtlsSetup NegotiateAnswerSetup(DtlsSetup offer_setup, DtlsSetup preferred) noexcept {
    switch (offer_setup) {
        case DtlsSetup::kActpass:
            return preferred == DtlsSetup::kActpass ? DtlsSetup::kActive : preferred;
        case DtlsSetup::kActive:
            return DtlsSetup::kPassive;
        case DtlsSetup::kPassive:
            return DtlsSetup::kActive;
    }
    return DtlsSetup::kActive;
}

const char* SignalingRoleName(SignalingRole role) noexcept {
    return role == SignalingRole::kOfferer ? "offerer" : "answerer";
}

const char* SignalingStateName(SignalingState state) noexcept {
    switch (state) {
        case SignalingState::kIdle:
            return "idle";
        case SignalingState::kOffering:
            return "offering";
        case SignalingState::kAnswering:
            return "answering";
        case SignalingState::kConnected:
            return "connected";
        case SignalingState::kFailed:
            return "failed";
        case SignalingState::kClosed:
            return "closed";
    }
    return "unknown";
}

const char* SignalingStatusName(SignalingStatus status) noexcept {
    switch (status) {
        case SignalingStatus::kOk:
            return "ok";
        case SignalingStatus::kInvalidState:
            return "invalid-state";
        case SignalingStatus::kInvalidRole:
            return "invalid-role";
        case SignalingStatus::kInvalidArgument:
            return "invalid-argument";
        case SignalingStatus::kInvalidDescription:
            return "invalid-description";
        case SignalingStatus::kNoLocalDescription:
            return "no-local-description";
        case SignalingStatus::kNoRemoteDescription:
            return "no-remote-description";
        case SignalingStatus::kMediaMismatch:
            return "media-mismatch";
        case SignalingStatus::kCandidateRejected:
            return "candidate-rejected";
        case SignalingStatus::kAlreadyConnected:
            return "already-connected";
        case SignalingStatus::kTimeout:
            return "timeout";
        case SignalingStatus::kClosed:
            return "closed";
    }
    return "unknown";
}

const char* SignalingMessageTypeName(SignalingMessageType type) noexcept {
    switch (type) {
        case SignalingMessageType::kOffer:
            return "offer";
        case SignalingMessageType::kAnswer:
            return "answer";
        case SignalingMessageType::kCandidate:
            return "candidate";
        case SignalingMessageType::kEndOfCandidates:
            return "end-of-candidates";
        case SignalingMessageType::kBye:
            return "bye";
    }
    return "unknown";
}

std::optional<SignalingMessageType> ParseSignalingMessageType(std::string_view name) {
    const std::string lowered = ToLower(name);
    if (lowered == "offer") {
        return SignalingMessageType::kOffer;
    }
    if (lowered == "answer") {
        return SignalingMessageType::kAnswer;
    }
    if (lowered == "candidate") {
        return SignalingMessageType::kCandidate;
    }
    if (lowered == "end-of-candidates") {
        return SignalingMessageType::kEndOfCandidates;
    }
    if (lowered == "bye") {
        return SignalingMessageType::kBye;
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// ICE 候选
// ---------------------------------------------------------------------------

std::string IceCandidate::ToString() const {
    std::ostringstream line;
    line << "candidate:" << (foundation.empty() ? "0" : foundation) << ' ' << component << ' '
         << (transport.empty() ? "udp" : transport) << ' ' << priority << ' ' << address << ' '
         << port << " typ " << IceCandidateTypeName(type);
    if (!related_address.empty() && related_port != 0) {
        line << " raddr " << related_address << " rport " << related_port;
    }
    if (generation != 0) {
        line << " generation " << generation;
    }
    return line.str();
}

std::string IceCandidate::ToAttribute() const {
    return "a=" + ToString();
}

std::optional<IceCandidate> IceCandidate::Parse(std::string_view line, std::string* error) {
    std::string_view text = TrimView(line);
    if (StartsWith(text, "a=")) {
        text.remove_prefix(2);
    }
    if (!StartsWith(text, "candidate:")) {
        SetError(error, "候选行缺少 candidate: 前缀");
        return std::nullopt;
    }
    text.remove_prefix(10);
    const std::vector<std::string_view> tokens = SplitWhitespace(text);
    if (tokens.size() < 8) {
        SetError(error, "候选行字段不足（至少 8 个）");
        return std::nullopt;
    }
    IceCandidate candidate;
    candidate.foundation = tokens[0];
    std::uint64_t component = 0;
    if (!ParseUint(tokens[1], 256, &component) || component == 0) {
        SetError(error, "候选 component 非法");
        return std::nullopt;
    }
    candidate.component = static_cast<std::uint32_t>(component);
    candidate.transport = ToLower(tokens[2]);
    if (candidate.transport.empty()) {
        SetError(error, "候选 transport 为空");
        return std::nullopt;
    }
    if (!ParseU32(tokens[3], &candidate.priority)) {
        SetError(error, "候选 priority 非法");
        return std::nullopt;
    }
    candidate.address = tokens[4];
    if (!ParseU16(tokens[5], &candidate.port) || candidate.port == 0) {
        SetError(error, "候选 port 非法");
        return std::nullopt;
    }
    if (tokens[6] != "typ") {
        SetError(error, "候选行缺少 typ 关键字");
        return std::nullopt;
    }
    const auto type = ParseIceCandidateType(tokens[7]);
    if (!type.has_value()) {
        SetError(error, "候选类型未知");
        return std::nullopt;
    }
    candidate.type = *type;
    for (std::size_t index = 8; index < tokens.size();) {
        const std::string_view key = tokens[index];
        if (key == "raddr" || key == "rport" || key == "generation") {
            if (index + 1 >= tokens.size()) {
                SetError(error, "候选扩展字段缺少值");
                return std::nullopt;
            }
            const std::string_view value = tokens[index + 1];
            if (key == "raddr") {
                candidate.related_address = value;
            } else if (key == "rport") {
                if (!ParseU16(value, &candidate.related_port)) {
                    SetError(error, "候选 rport 非法");
                    return std::nullopt;
                }
            } else if (!ParseU32(value, &candidate.generation)) {
                SetError(error, "候选 generation 非法");
                return std::nullopt;
            }
            index += 2;
            continue;
        }
        // ufrag / network-cost / tcptype 等扩展：有值则跳过两段，无值跳一段。
        index += (index + 1 < tokens.size()) ? 2 : 1;
    }
    if (!IsValidIceCandidate(candidate, error)) {
        return std::nullopt;
    }
    return candidate;
}

bool IceCandidate::operator==(const IceCandidate& other) const noexcept {
    return type == other.type && foundation == other.foundation && component == other.component &&
           transport == other.transport && priority == other.priority && address == other.address &&
           port == other.port && related_address == other.related_address &&
           related_port == other.related_port && generation == other.generation;
}

bool IsValidIceCandidate(const IceCandidate& candidate, std::string* error) {
    if (!IsValidAddress(candidate.address)) {
        SetError(error, "候选地址非法");
        return false;
    }
    if (candidate.port == 0) {
        SetError(error, "候选端口为 0");
        return false;
    }
    if (candidate.component == 0 || candidate.component > 256) {
        SetError(error, "候选 component 越界");
        return false;
    }
    const std::string transport = ToLower(candidate.transport);
    if (transport != "udp" && transport != "tcp") {
        SetError(error, "候选 transport 只支持 udp/tcp");
        return false;
    }
    if (!candidate.related_address.empty() &&
        (!IsValidAddress(candidate.related_address) || candidate.related_port == 0)) {
        SetError(error, "候选 raddr/rport 非法");
        return false;
    }
    return true;
}

void SortCandidatesByPriority(std::vector<IceCandidate>* candidates) {
    if (candidates == nullptr) {
        return;
    }
    std::stable_sort(candidates->begin(), candidates->end(),
                     [](const IceCandidate& left, const IceCandidate& right) {
                         return left.priority > right.priority;
                     });
}

#if defined(GO2CPP_MEDIA_HAVE_P2P)
namespace {

p2p::CandidateType ToP2PType(IceCandidateType type) noexcept {
    switch (type) {
        case IceCandidateType::kHost:
            return p2p::CandidateType::kHost;
        case IceCandidateType::kSrflx:
            return p2p::CandidateType::kSrflx;
        case IceCandidateType::kPrflx:
            return p2p::CandidateType::kPrflx;
        case IceCandidateType::kRelay:
            return p2p::CandidateType::kRelay;
    }
    return p2p::CandidateType::kHost;
}

IceCandidateType FromP2PType(p2p::CandidateType type) noexcept {
    switch (type) {
        case p2p::CandidateType::kHost:
            return IceCandidateType::kHost;
        case p2p::CandidateType::kSrflx:
            return IceCandidateType::kSrflx;
        case p2p::CandidateType::kPrflx:
            return IceCandidateType::kPrflx;
        case p2p::CandidateType::kRelay:
            return IceCandidateType::kRelay;
    }
    return IceCandidateType::kHost;
}

p2p::Endpoint MakeEndpoint(std::string_view address, std::uint16_t port) {
    std::ostringstream text;
    if (address.find(':') != std::string_view::npos) {
        text << '[' << address << "]:" << port;
    } else {
        text << address << ':' << port;
    }
    const auto parsed = p2p::Endpoint::Parse(text.str());
    return parsed.has_value() ? *parsed : p2p::Endpoint{};
}

}  // namespace

p2p::Candidate ToP2PCandidate(const IceCandidate& candidate) {
    p2p::Candidate converted;
    converted.type = ToP2PType(candidate.type);
    converted.endpoint = MakeEndpoint(candidate.address, candidate.port);
    if (!candidate.related_address.empty() && candidate.related_port != 0) {
        converted.base = MakeEndpoint(candidate.related_address, candidate.related_port);
    }
    converted.foundation = candidate.foundation;
    converted.priority = candidate.priority != 0 ? candidate.priority
                                                 : p2p::ComputeCandidatePriority(converted.type);
    converted.component =
        static_cast<std::uint8_t>(std::min<std::uint32_t>(candidate.component, 255));
    return converted;
}

std::optional<IceCandidate> FromP2PCandidate(const p2p::Candidate& candidate) {
    if (!candidate.endpoint.valid()) {
        return std::nullopt;
    }
    IceCandidate converted;
    converted.type = FromP2PType(candidate.type);
    converted.foundation = candidate.foundation;
    converted.component = candidate.component;
    converted.priority = candidate.priority;
    converted.address = candidate.endpoint.AddressString();
    converted.port = candidate.endpoint.port();
    if (candidate.base.valid()) {
        converted.related_address = candidate.base.AddressString();
        converted.related_port = candidate.base.port();
    }
    return converted;
}
#endif

// ---------------------------------------------------------------------------
// SDP 序列化
// ---------------------------------------------------------------------------

std::string MediaDescription::ToSdp() const {
    std::ostringstream out;
    out << "m=" << MediaKindName(kind) << ' ' << port << ' ' << protocol;
    if (kind == MediaKind::kApplication) {
        out << " webrtc-datachannel";
    } else {
        for (const RtpCodec& codec : codecs) {
            out << ' ' << static_cast<int>(codec.payload_type);
        }
    }
    out << '\n';
    if (!connection_address.empty()) {
        out << ConnectionLine(connection_address);
    }
    out << "a=mid:" << mid << '\n';
    for (const RtpCodec& codec : codecs) {
        out << RtpmapLine(codec);
        if (!codec.fmtp.empty()) {
            out << "a=fmtp:" << static_cast<int>(codec.payload_type) << ' ' << codec.fmtp << '\n';
        }
    }
    if (kind == MediaKind::kApplication) {
        out << "a=sctp-port:5000\n";
    }
    out << "a=" << SdpDirectionName(direction) << '\n';
    out << "a=ice-ufrag:" << ice_ufrag << '\n';
    out << "a=ice-pwd:" << ice_pwd << '\n';
    out << "a=ice-options:trickle\n";
    if (!fingerprint.empty()) {
        out << "a=fingerprint:" << fingerprint << '\n';
    }
    out << "a=setup:" << DtlsSetupName(setup) << '\n';
    if (!msid.empty()) {
        out << "a=msid:" << msid << '\n';
    }
    for (const IceCandidate& candidate : candidates) {
        out << candidate.ToAttribute() << '\n';
    }
    if (end_of_candidates) {
        out << "a=end-of-candidates\n";
    }
    return out.str();
}

bool MediaDescription::Validate(std::string* error) const {
    if (mid.empty()) {
        SetError(error, "媒体段 mid 为空");
        return false;
    }
    if (port == 0) {
        SetError(error, "媒体段端口为 0");
        return false;
    }
    if (protocol.empty()) {
        SetError(error, "媒体段协议为空");
        return false;
    }
    if (!connection_address.empty() && !IsValidAddress(connection_address)) {
        SetError(error, "媒体段 c= 地址非法");
        return false;
    }
    if (kind != MediaKind::kApplication && codecs.empty()) {
        SetError(error, "音视频媒体段没有编解码");
        return false;
    }
    for (const RtpCodec& codec : codecs) {
        if (codec.payload_type > 127) {
            SetError(error, "payload type 超过 127");
            return false;
        }
        if (codec.encoding_name.empty() || codec.clock_rate == 0) {
            SetError(error, "rtpmap 字段非法");
            return false;
        }
    }
    if (ice_ufrag.size() < 4 || ice_ufrag.size() > 256) {
        SetError(error, "ICE ufrag 长度非法（4..256）");
        return false;
    }
    if (ice_pwd.size() < 22 || ice_pwd.size() > 256) {
        SetError(error, "ICE pwd 长度非法（22..256）");
        return false;
    }
    for (const IceCandidate& candidate : candidates) {
        if (!IsValidIceCandidate(candidate, error)) {
            return false;
        }
    }
    return true;
}

std::string SessionDescription::ToSdp() const {
    std::ostringstream out;
    out << "v=0\n";
    out << "o=- " << session_id << ' ' << session_version << " IN "
        << (origin_address.find(':') == std::string::npos ? "IP4" : "IP6") << ' ' << origin_address
        << '\n';
    out << "s=" << (session_name.empty() ? "go2cpp-media" : session_name) << '\n';
    out << "t=0 0\n";
    if (!bundle_mids.empty()) {
        out << "a=group:BUNDLE";
        for (const std::string& mid : bundle_mids) {
            out << ' ' << mid;
        }
        out << '\n';
    }
    for (const MediaDescription& media : this->media) {
        out << media.ToSdp();
    }
    return out.str();
}

bool SessionDescription::Validate(std::string* error) const {
    if (session_id.empty()) {
        SetError(error, "会话 id 为空");
        return false;
    }
    if (media.empty()) {
        SetError(error, "会话没有媒体段");
        return false;
    }
    std::vector<std::string_view> mids;
    mids.reserve(media.size());
    for (const MediaDescription& description : media) {
        if (!description.Validate(error)) {
            return false;
        }
        if (std::find(mids.begin(), mids.end(), description.mid) != mids.end()) {
            SetError(error, "媒体段 mid 重复");
            return false;
        }
        mids.push_back(description.mid);
    }
    for (const std::string& mid : bundle_mids) {
        if (std::find(mids.begin(), mids.end(), mid) == mids.end()) {
            SetError(error, "BUNDLE 引用了不存在的 mid");
            return false;
        }
    }
    return true;
}

const MediaDescription* SessionDescription::FindMedia(std::string_view mid) const {
    for (const MediaDescription& description : media) {
        if (description.mid == mid) {
            return &description;
        }
    }
    return nullptr;
}

MediaDescription* SessionDescription::FindMedia(std::string_view mid) {
    for (MediaDescription& description : media) {
        if (description.mid == mid) {
            return &description;
        }
    }
    return nullptr;
}

std::vector<IceCandidate> SessionDescription::AllCandidates() const {
    std::vector<IceCandidate> candidates;
    for (const MediaDescription& description : media) {
        candidates.insert(candidates.end(), description.candidates.begin(),
                          description.candidates.end());
    }
    return candidates;
}

// ---------------------------------------------------------------------------
// SDP 解析
// ---------------------------------------------------------------------------

namespace {

/// @brief 在文本进入结构解析之前执行 G4 语义闸门，失败时写一条可读原因。
///
/// @param sdp   [in] 完整 SDP 文本；借用，返回后不保留任何视图。
/// @param error [out] 失败时写入首条语义错误（含问题总数）；可为 nullptr，
///              此时只返回 false；成功时不改动。
/// @return
/// - `true`：5 项跨行校验全部通过——调用方可以继续结构解析；
/// - `false`：至少一项不满足——调用方**必须**整体拒绝，不要跳过错误继续用。
///
/// ## 定位
/// `SessionDescription::ParseSdp` 的唯一前置闸门，保证「结构可解析、语义非法」
/// 的描述不会流到协商层（例如 rtpmap 指向 m= 行不存在的 payload、BUNDLE 引用
/// 不存在的 mid）。漏接的后果是错误描述一路走到媒体面才以「连不上」暴露。
///
/// ## 并发/失败语义
/// 无状态、只读，可从任意线程并发调用；只分配错误串，不抛异常。
bool EnforceSdpSemantics(std::string_view sdp, std::string* error) {
    const SdpValidationResult result = ValidateSdpSemantics(std::string(sdp));
    if (result.ok) {
        return true;
    }
    std::string message = "SDP 语义校验失败";
    if (!result.errors.empty()) {
        message += "：";
        message += result.errors.front();
        if (result.errors.size() > 1) {
            message += "（共 " + std::to_string(result.errors.size()) + " 条问题）";
        }
    }
    SetError(error, message);
    return false;
}

}  // namespace

std::optional<SessionDescription> SessionDescription::ParseSdp(std::string_view text,
                                                               std::string* error) {
    // 语义闸门先于结构解析：5 项跨行校验失败时直接整体拒绝，不产出
    // 「m= 行能解析、但 rtpmap/BUNDLE/ICE 关系非法」的半合法描述。
    if (!EnforceSdpSemantics(text, error)) {
        return std::nullopt;
    }
    SessionDescription description;
    MediaDescription current;
    current.mid.clear();
    bool media_open = false;
    bool saw_version = false;
    std::vector<std::uint8_t> pending_payloads;

    for (const std::string_view raw_line : SplitLines(text)) {
        const std::string_view line = TrimView(raw_line);
        if (line.empty() || line.front() == '#') {
            continue;
        }
        if (StartsWith(line, "v=")) {
            if (line != "v=0") {
                SetError(error, "只支持 SDP v=0");
                return std::nullopt;
            }
            saw_version = true;
            continue;
        }
        if (StartsWith(line, "o=")) {
            const std::vector<std::string_view> tokens = SplitWhitespace(line.substr(2));
            if (tokens.size() < 6) {
                SetError(error, "o= 行字段不足");
                return std::nullopt;
            }
            description.session_id = tokens[1];
            if (!ParseU64(tokens[2], &description.session_version)) {
                SetError(error, "o= 行版本号非法");
                return std::nullopt;
            }
            description.origin_address = tokens[5];
            continue;
        }
        if (StartsWith(line, "s=")) {
            description.session_name = std::string(line.substr(2));
            continue;
        }
        if (StartsWith(line, "c=")) {
            const std::vector<std::string_view> tokens = SplitWhitespace(line.substr(2));
            if (tokens.size() < 3) {
                SetError(error, "c= 行字段不足");
                return std::nullopt;
            }
            if (media_open) {
                current.connection_address = tokens.back();
            }
            continue;
        }
        if (StartsWith(line, "m=")) {
            if (media_open) {
                for (const std::uint8_t payload_type : pending_payloads) {
                    const bool exists = std::any_of(current.codecs.begin(), current.codecs.end(),
                                                    [payload_type](const RtpCodec& codec) {
                                                        return codec.payload_type == payload_type;
                                                    });
                    if (!exists) {
                        current.codecs.push_back(RtpCodec{payload_type, "unknown", 90000, 1, ""});
                    }
                }
                description.media.push_back(std::move(current));
            }
            const std::vector<std::string_view> tokens = SplitWhitespace(line.substr(2));
            if (tokens.size() < 3) {
                SetError(error, "m= 行字段不足");
                return std::nullopt;
            }
            const auto kind = ParseMediaKind(tokens[0]);
            if (!kind.has_value()) {
                SetError(error, "m= 媒体类型未知");
                return std::nullopt;
            }
            current = MediaDescription{};
            current.mid.clear();
            current.kind = *kind;
            if (!ParseU16(tokens[1], &current.port)) {
                SetError(error, "m= 端口非法");
                return std::nullopt;
            }
            current.protocol = tokens[2];
            pending_payloads.clear();
            if (current.kind != MediaKind::kApplication) {
                for (std::size_t index = 3; index < tokens.size(); ++index) {
                    std::uint8_t payload_type = 0;
                    if (!ParseU8(tokens[index], &payload_type) || payload_type > 127) {
                        SetError(error, "m= payload type 非法");
                        return std::nullopt;
                    }
                    pending_payloads.push_back(payload_type);
                }
            }
            media_open = true;
            continue;
        }
        if (!StartsWith(line, "a=")) {
            continue;  // b=/i=/k= 等未知会话行：忽略
        }
        const std::string_view attribute = line.substr(2);
        if (StartsWith(attribute, "group:BUNDLE")) {
            std::string_view rest = attribute.substr(12);
            for (const std::string_view mid : SplitWhitespace(rest)) {
                description.bundle_mids.emplace_back(mid);
            }
            continue;
        }
        if (!media_open) {
            continue;  // 媒体段之外的其它属性（ice-options 等）忽略
        }
        if (StartsWith(attribute, "mid:")) {
            current.mid = std::string(attribute.substr(4));
            continue;
        }
        if (attribute == "sendrecv" || attribute == "sendonly" || attribute == "recvonly" ||
            attribute == "inactive") {
            current.direction = *ParseSdpDirection(attribute);
            continue;
        }
        if (StartsWith(attribute, "ice-ufrag:")) {
            current.ice_ufrag = std::string(attribute.substr(10));
            continue;
        }
        if (StartsWith(attribute, "ice-pwd:")) {
            current.ice_pwd = std::string(attribute.substr(8));
            continue;
        }
        if (StartsWith(attribute, "fingerprint:")) {
            current.fingerprint = std::string(attribute.substr(12));
            continue;
        }
        if (StartsWith(attribute, "setup:")) {
            const auto setup = ParseDtlsSetup(attribute.substr(6));
            if (!setup.has_value()) {
                SetError(error, "a=setup 值未知");
                return std::nullopt;
            }
            current.setup = *setup;
            continue;
        }
        if (StartsWith(attribute, "msid:")) {
            current.msid = std::string(attribute.substr(5));
            continue;
        }
        if (StartsWith(attribute, "rtpmap:")) {
            const std::string_view rest = attribute.substr(7);
            const std::size_t space = rest.find(' ');
            if (space == std::string_view::npos) {
                SetError(error, "a=rtpmap 缺少编码名");
                return std::nullopt;
            }
            RtpCodec codec;
            if (!ParseU8(rest.substr(0, space), &codec.payload_type) || codec.payload_type > 127) {
                SetError(error, "a=rtpmap payload type 非法");
                return std::nullopt;
            }
            const std::vector<std::string_view> parts = SplitChar(rest.substr(space + 1), '/');
            if (parts.size() < 2 || parts.size() > 3 || parts[0].empty()) {
                SetError(error, "a=rtpmap 编码格式非法");
                return std::nullopt;
            }
            codec.encoding_name = std::string(parts[0]);
            if (!ParseU32(parts[1], &codec.clock_rate) || codec.clock_rate == 0) {
                SetError(error, "a=rtpmap 时钟频率非法");
                return std::nullopt;
            }
            if (parts.size() == 3 && !ParseU8(parts[2], &codec.channels)) {
                SetError(error, "a=rtpmap 通道数非法");
                return std::nullopt;
            }
            const bool replaced = std::any_of(current.codecs.begin(), current.codecs.end(),
                                              [&codec](const RtpCodec& existing) {
                                                  if (existing.payload_type != codec.payload_type) {
                                                      return false;
                                                  }
                                                  return true;
                                              });
            if (replaced) {
                for (RtpCodec& existing : current.codecs) {
                    if (existing.payload_type == codec.payload_type) {
                        existing = codec;
                    }
                }
            } else {
                current.codecs.push_back(codec);
            }
            continue;
        }
        if (StartsWith(attribute, "fmtp:")) {
            const std::string_view rest = attribute.substr(5);
            const std::size_t space = rest.find(' ');
            if (space == std::string_view::npos) {
                SetError(error, "a=fmtp 缺少参数");
                return std::nullopt;
            }
            std::uint8_t payload_type = 0;
            if (!ParseU8(rest.substr(0, space), &payload_type) || payload_type > 127) {
                SetError(error, "a=fmtp payload type 非法");
                return std::nullopt;
            }
            for (RtpCodec& codec : current.codecs) {
                if (codec.payload_type == payload_type) {
                    codec.fmtp = std::string(rest.substr(space + 1));
                    break;
                }
            }
            continue;
        }
        if (StartsWith(attribute, "candidate:")) {
            auto candidate = IceCandidate::Parse(attribute, error);
            if (!candidate.has_value()) {
                return std::nullopt;
            }
            current.candidates.push_back(std::move(*candidate));
            continue;
        }
        if (attribute == "end-of-candidates") {
            current.end_of_candidates = true;
            continue;
        }
        // a=rtcp-mux / a=extmap / a=ice-options 等：忽略。
    }

    if (media_open) {
        for (const std::uint8_t payload_type : pending_payloads) {
            const bool exists = std::any_of(current.codecs.begin(), current.codecs.end(),
                                            [payload_type](const RtpCodec& codec) {
                                                return codec.payload_type == payload_type;
                                            });
            if (!exists) {
                current.codecs.push_back(RtpCodec{payload_type, "unknown", 90000, 1, ""});
            }
        }
        description.media.push_back(std::move(current));
    }
    if (!saw_version) {
        SetError(error, "缺少 v=0 行");
        return std::nullopt;
    }
    if (!description.Validate(error)) {
        return std::nullopt;
    }
    return description;
}

// ---------------------------------------------------------------------------
// SDP 语义校验
// ---------------------------------------------------------------------------

namespace {

/// @brief 语义校验扫描到的一段媒体状态（只保留校验需要的信息）。
struct SdpSemanticSection {
    std::size_t index = 0;                   ///< m= 出现顺序（从 0 起）。
    std::string mid;                         ///< a=mid 值；空表示未声明。
    std::vector<int> payloads;               ///< m= 行声明的 RTP payload 编号。
    std::vector<int> rtpmap_payloads;        ///< a=rtpmap 声明的 payload 编号。
    std::vector<int> fmtp_payloads;          ///< a=fmtp 引用的 payload 编号。
    std::vector<std::string> directions;     ///< 合法方向属性（a= 之后的名字）。
    std::string invalid_direction;           ///< 第一个非法方向属性。
    bool has_ufrag = false;                  ///< 是否出现 a=ice-ufrag。
    bool has_pwd = false;                    ///< 是否出现 a=ice-pwd。
    std::size_t ufrag_size = 0;              ///< ufrag 字节数。
    std::size_t pwd_size = 0;                ///< pwd 字节数。
    std::vector<std::uint32_t> ssrcs;        ///< a=ssrc 声明的 SSRC。
    std::vector<std::uint32_t> fid_members;  ///< a=ssrc-group:FID 引用的 SSRC。

    /// @brief 错误文本里的段标识，如 "m= 段 #0(mid=0)"。
    std::string Label() const {
        std::ostringstream label;
        label << "m= 段 #" << index;
        if (!mid.empty()) {
            label << "(mid=" << mid << ')';
        }
        return label.str();
    }
};

/// @brief 是否是 SDP 定义的四个方向属性之一。
bool IsValidDirectionName(std::string_view attribute) {
    return attribute == "sendrecv" || attribute == "sendonly" || attribute == "recvonly" ||
           attribute == "inactive";
}

/// @brief 是否看起来像方向属性（用于抓拼写错误，如 a=sendrecvonly）。
bool LooksLikeDirectionName(std::string_view attribute) {
    return StartsWith(attribute, "send") || StartsWith(attribute, "recv") ||
           StartsWith(attribute, "inactive");
}

/// @brief 解析 `a=rtpmap:<pt> ...` / `a=fmtp:<pt> ...` 行首的 payload 编号。
bool ParseRtpAttributePayload(std::string_view attribute, std::string_view prefix, int* payload) {
    const std::string_view rest = attribute.substr(prefix.size());
    const std::size_t space = rest.find(' ');
    const std::string_view token = space == std::string_view::npos ? rest : rest.substr(0, space);
    std::uint8_t parsed = 0;
    if (!ParseU8(token, &parsed) || parsed > 127) {
        return false;
    }
    *payload = static_cast<int>(parsed);
    return true;
}

}  // namespace

SdpValidationResult ValidateSdpSemantics(const std::string& sdp) {
    SdpValidationResult result;

    // step1: 空文本没有可校验的语义，直接拒绝。
    if (TrimView(sdp).empty()) {
        result.errors.emplace_back("SDP 文本为空");
        return result;
    }

    std::vector<SdpSemanticSection> sections;
    std::vector<std::string> bundle_mids;
    bool saw_version = false;
    bool in_media = false;

    // step2: 逐行扫描；m= 切段，其余按前缀归位，未知属性忽略。
    for (const std::string_view raw_line : SplitLines(sdp)) {
        const std::string_view line = TrimView(raw_line);
        if (line.empty() || line.front() == '#') {
            continue;
        }
        if (StartsWith(line, "v=")) {
            saw_version = true;
            if (line != "v=0") {
                result.errors.emplace_back("SDP 版本行必须为 v=0");
            }
            continue;
        }
        if (StartsWith(line, "m=")) {
            SdpSemanticSection section;
            section.index = sections.size();
            const std::vector<std::string_view> tokens = SplitWhitespace(line.substr(2));
            if (tokens.size() < 3) {
                result.errors.emplace_back(section.Label() +
                                           ": m= 行字段不足（至少 kind/port/protocol）");
            } else {
                for (std::size_t token_index = 3; token_index < tokens.size(); ++token_index) {
                    std::uint8_t payload = 0;
                    if (ParseU8(tokens[token_index], &payload) && payload <= 127) {
                        section.payloads.push_back(static_cast<int>(payload));
                        continue;
                    }
                    // webrtc-datachannel 等格式名不是 RTP payload；以数字开头的
                    // 非法编号仍要报错，避免把 "300" 当格式名静默放过。
                    if (!tokens[token_index].empty() &&
                        std::isdigit(static_cast<unsigned char>(tokens[token_index].front())) != 0) {
                        result.errors.emplace_back(section.Label() + ": m= 行 payload 非法");
                    }
                }
            }
            sections.push_back(std::move(section));
            in_media = true;
            continue;
        }
        if (!StartsWith(line, "a=")) {
            continue;  // b=/i=/k= 等未知会话行：忽略。
        }
        const std::string_view attribute = line.substr(2);
        if (StartsWith(attribute, "group:BUNDLE")) {
            for (const std::string_view mid : SplitWhitespace(attribute.substr(12))) {
                bundle_mids.emplace_back(mid);
            }
            continue;
        }
        if (!in_media || sections.empty()) {
            continue;  // 媒体段之外的其它属性（ice-options 等）忽略。
        }
        SdpSemanticSection& section = sections.back();
        if (StartsWith(attribute, "mid:")) {
            section.mid = std::string(TrimView(attribute.substr(4)));
            continue;
        }
        if (IsValidDirectionName(attribute)) {
            section.directions.emplace_back(attribute);
            continue;
        }
        if (LooksLikeDirectionName(attribute) && section.invalid_direction.empty()) {
            section.invalid_direction = std::string(attribute);
            continue;
        }
        if (StartsWith(attribute, "ice-ufrag:")) {
            section.has_ufrag = true;
            section.ufrag_size = TrimView(attribute.substr(10)).size();
            continue;
        }
        if (StartsWith(attribute, "ice-pwd:")) {
            section.has_pwd = true;
            section.pwd_size = TrimView(attribute.substr(8)).size();
            continue;
        }
        if (StartsWith(attribute, "rtpmap:")) {
            int payload = 0;
            if (ParseRtpAttributePayload(attribute, "rtpmap:", &payload)) {
                section.rtpmap_payloads.push_back(payload);
            } else {
                result.errors.emplace_back(section.Label() + ": a=rtpmap payload 非法");
            }
            continue;
        }
        if (StartsWith(attribute, "fmtp:")) {
            int payload = 0;
            if (ParseRtpAttributePayload(attribute, "fmtp:", &payload)) {
                section.fmtp_payloads.push_back(payload);
            } else {
                result.errors.emplace_back(section.Label() + ": a=fmtp payload 非法");
            }
            continue;
        }
        if (StartsWith(attribute, "ssrc-group:")) {
            const std::vector<std::string_view> tokens = SplitWhitespace(attribute.substr(11));
            if (tokens.empty() || ToLower(tokens[0]) != "fid") {
                continue;  // 只校验 RTX 用的 FID 组。
            }
            for (std::size_t token_index = 1; token_index < tokens.size(); ++token_index) {
                std::uint32_t ssrc = 0;
                if (!ParseU32(tokens[token_index], &ssrc)) {
                    result.errors.emplace_back(section.Label() +
                                               ": a=ssrc-group:FID 含非法 SSRC");
                    continue;
                }
                section.fid_members.push_back(ssrc);
            }
            continue;
        }
        if (StartsWith(attribute, "ssrc:")) {
            const std::vector<std::string_view> tokens = SplitWhitespace(attribute.substr(5));
            std::uint32_t ssrc = 0;
            if (!tokens.empty() && ParseU32(tokens[0], &ssrc)) {
                section.ssrcs.push_back(ssrc);
            } else {
                result.errors.emplace_back(section.Label() + ": a=ssrc 行缺少合法 SSRC");
            }
            continue;
        }
        // a=rtcp-mux / a=extmap / a=candidate 等：与语义校验无关，忽略。
    }

    // step3: 基础结构（旧校验只看这两项，这里保留但不再是全部）。
    if (!saw_version) {
        result.errors.emplace_back("缺少 v=0 行");
    }
    if (sections.empty()) {
        result.errors.emplace_back("SDP 没有 m= 媒体段");
    }

    for (const SdpSemanticSection& section : sections) {
        const std::string label = section.Label();

        // step4a: 方向枚举合法且每段唯一（缺省 sendrecv 视为合法）。
        if (!section.invalid_direction.empty()) {
            result.errors.emplace_back(label + ": 方向属性非法: a=" + section.invalid_direction);
        }
        if (section.directions.size() > 1) {
            std::string joined;
            for (const std::string& direction : section.directions) {
                if (!joined.empty()) {
                    joined += ", ";
                }
                joined += "a=" + direction;
            }
            result.errors.emplace_back(label + ": 方向属性重复: " + joined);
        }

        // step4b: rtpmap 的 payload 必须在同段 m= 列表；fmtp 只引用已有 rtpmap。
        for (const int payload : section.rtpmap_payloads) {
            if (std::find(section.payloads.begin(), section.payloads.end(), payload) ==
                section.payloads.end()) {
                result.errors.emplace_back(label + ": a=rtpmap:" + std::to_string(payload) +
                                           " 的 payload 不在 m= 行 payload 列表中");
            }
        }
        for (const int payload : section.fmtp_payloads) {
            if (std::find(section.rtpmap_payloads.begin(), section.rtpmap_payloads.end(), payload) ==
                section.rtpmap_payloads.end()) {
                result.errors.emplace_back(label + ": a=fmtp:" + std::to_string(payload) +
                                           " 引用了同段不存在的 a=rtpmap");
            }
        }

        // step5a: RFC 8839 的 ICE 凭据下限。
        if (!section.has_ufrag) {
            result.errors.emplace_back(label + ": 缺少 a=ice-ufrag");
        } else if (section.ufrag_size < 4) {
            result.errors.emplace_back(label + ": a=ice-ufrag 长度 " +
                                       std::to_string(section.ufrag_size) +
                                       " 小于 RFC 8839 下限 4");
        }
        if (!section.has_pwd) {
            result.errors.emplace_back(label + ": 缺少 a=ice-pwd");
        } else if (section.pwd_size < 22) {
            result.errors.emplace_back(label + ": a=ice-pwd 长度 " +
                                       std::to_string(section.pwd_size) +
                                       " 小于 RFC 8839 下限 22");
        }

        // step5b: RTX 的 FID 组只能引用同段已声明的 SSRC。
        for (const std::uint32_t ssrc : section.fid_members) {
            if (std::find(section.ssrcs.begin(), section.ssrcs.end(), ssrc) ==
                section.ssrcs.end()) {
                result.errors.emplace_back(label + ": a=ssrc-group:FID 引用了未声明的 SSRC " +
                                           std::to_string(ssrc));
            }
        }
    }

    // step6: BUNDLE 组里的每个 mid 必须能找到同值 a=mid。
    std::vector<std::string> mids;
    mids.reserve(sections.size());
    for (const SdpSemanticSection& section : sections) {
        if (!section.mid.empty()) {
            mids.push_back(section.mid);
        }
    }
    for (const std::string& mid : bundle_mids) {
        if (std::find(mids.begin(), mids.end(), mid) == mids.end()) {
            result.errors.emplace_back("a=group:BUNDLE 引用了不存在的 mid: " + mid);
        }
    }

    result.ok = result.errors.empty();
    return result;
}

// ---------------------------------------------------------------------------
// 信令消息
// ---------------------------------------------------------------------------

std::string SignalingMessage::ToText() const {
    std::string text(kSignalMagic);
    text += ' ';
    text += SignalingMessageTypeName(type);
    text += '\n';
    switch (type) {
        case SignalingMessageType::kOffer:
        case SignalingMessageType::kAnswer:
            text += sdp;
            break;
        case SignalingMessageType::kCandidate:
            text += candidate.ToString();
            break;
        case SignalingMessageType::kEndOfCandidates:
        case SignalingMessageType::kBye:
            break;
    }
    return text;
}

std::optional<SignalingMessage> SignalingMessage::Parse(std::string_view text, std::string* error) {
    const std::size_t newline = text.find('\n');
    const std::string_view header = TrimView(text.substr(0, newline));
    const std::string_view body =
        newline == std::string_view::npos ? std::string_view{} : text.substr(newline + 1);
    const std::vector<std::string_view> tokens = SplitWhitespace(header);
    if (tokens.size() != 2 || tokens[0] != kSignalMagic) {
        SetError(error, "信令消息头非法");
        return std::nullopt;
    }
    const auto type = ParseSignalingMessageType(tokens[1]);
    if (!type.has_value()) {
        SetError(error, "信令消息类型未知");
        return std::nullopt;
    }
    SignalingMessage message;
    message.type = *type;
    switch (message.type) {
        case SignalingMessageType::kOffer:
        case SignalingMessageType::kAnswer: {
            if (TrimView(body).empty()) {
                SetError(error, "offer/answer 消息没有 SDP 正文");
                return std::nullopt;
            }
            message.sdp = std::string(body);
            break;
        }
        case SignalingMessageType::kCandidate: {
            auto candidate = IceCandidate::Parse(body, error);
            if (!candidate.has_value()) {
                return std::nullopt;
            }
            message.candidate = std::move(*candidate);
            break;
        }
        case SignalingMessageType::kEndOfCandidates:
        case SignalingMessageType::kBye:
            break;
    }
    return message;
}

// ---------------------------------------------------------------------------
// SignalingSession
// ---------------------------------------------------------------------------

struct SignalingSession::Impl {
    explicit Impl(SignalingConfig cfg) : config(std::move(cfg)) {
        role = config.role;
        if (config.local_media.empty()) {
            config.local_media = DefaultMediaList();
        }
        if (config.session_id.empty()) {
            config.session_id = GenerateSessionId();
        }
        if (config.ice_ufrag.empty()) {
            config.ice_ufrag = GenerateUfrag();
        }
        if (config.ice_pwd.empty()) {
            config.ice_pwd = GeneratePwd();
        }
        // 指纹不在构造时生成：libcrypto 不可用时必须让 CreateOffer/CreateAnswer
        // 显式失败（见 EnsureFingerprint），而不是构造出一个没有 a=fingerprint 的会话。
        local_candidates = config.local_candidates;
        // 初始候选也计入「已添加」，让统计口径等于「本端候选总数」。
        stats.local_candidates_added = local_candidates.size();
    }

    std::uint64_t Now() const {
        return config.clock ? config.clock() : SteadyNowMs();
    }

    void FillSession(SessionDescription* description, SdpType type) const {
        description->type = type;
        description->session_id = config.session_id;
        description->session_version = 1;
        description->origin_address = config.origin_address;
        description->session_name = config.session_name;
    }

    /// @brief 确保 config.fingerprint 是真实证书指纹；不可用时写 error 并返回 false。
    bool EnsureFingerprint(std::string* error) {
        if (!config.fingerprint.empty()) {
            // 非空不等于合法：配置里的指纹会原样写进 a=fingerprint，非法值
            // 只在远端的 VerifyFingerprint 才暴露，错误位置离配置点很远。
            // 这里按 RFC 8122 严格校验（`sha-256 ` + 32 组两位十六进制，
            // 共 103 字符），非法即拒绝生成 SDP（P2-03）。
            if (!IsCanonicalFingerprint(config.fingerprint)) {
                SetError(error, std::string("配置的 DTLS 指纹格式非法（要求 `sha-256 ` + "
                                            "32 组两位十六进制、共 103 字符）：") +
                                    config.fingerprint);
                return false;
            }
            return true;
        }
        const std::string fingerprint = LocalFingerprint();
        if (fingerprint.empty()) {
            SetError(error, std::string("本端 DTLS 证书不可用（") +
                                DtlsIdentityStatusName(GetLocalDtlsIdentity(nullptr)) +
                                "）：拒绝生成不含真实 a=fingerprint 的 SDP");
            return false;
        }
        config.fingerprint = fingerprint;
        return true;
    }

    void ApplyCredentials(MediaDescription* media, DtlsSetup setup) const {
        media->ice_ufrag = config.ice_ufrag;
        media->ice_pwd = config.ice_pwd;
        media->fingerprint = config.fingerprint;
        media->setup = setup;
        media->candidates = local_candidates;
        media->end_of_candidates = false;
    }

    const MediaDescription* FindLocalTemplate(std::string_view mid) const {
        for (const MediaDescription& media : config.local_media) {
            if (media.mid == mid) {
                return &media;
            }
        }
        return nullptr;
    }

    SessionDescription BuildOffer() const {
        SessionDescription description;
        FillSession(&description, SdpType::kOffer);
        for (const MediaDescription& template_media : config.local_media) {
            MediaDescription media = template_media;
            ApplyCredentials(&media, config.offer_setup);
            description.bundle_mids.push_back(media.mid);
            description.media.push_back(std::move(media));
        }
        return description;
    }

    SessionDescription BuildAnswer() const {
        SessionDescription description;
        FillSession(&description, SdpType::kAnswer);
        for (const MediaDescription& remote_media : remote->media) {
            MediaDescription media;
            media.kind = remote_media.kind;
            media.mid = remote_media.mid;
            media.port = remote_media.port;
            media.protocol = remote_media.protocol;
            media.connection_address = "0.0.0.0";
            media.direction = ReverseDirection(remote_media.direction);
            media.msid = remote_media.msid;
            const MediaDescription* local_template = FindLocalTemplate(remote_media.mid);
            if (remote_media.kind != MediaKind::kApplication) {
                if (local_template != nullptr) {
                    for (const RtpCodec& remote_codec : remote_media.codecs) {
                        for (const RtpCodec& local_codec : local_template->codecs) {
                            if (local_codec.payload_type == remote_codec.payload_type &&
                                local_codec.encoding_name == remote_codec.encoding_name) {
                                RtpCodec chosen = local_codec;
                                if (!remote_codec.fmtp.empty()) {
                                    chosen.fmtp = remote_codec.fmtp;
                                }
                                media.codecs.push_back(std::move(chosen));
                                break;
                            }
                        }
                    }
                }
                if (media.codecs.empty()) {
                    media.codecs = remote_media.codecs;
                }
            }
            ApplyCredentials(&media, NegotiateAnswerSetup(remote_media.setup, config.answer_setup));
            description.bundle_mids.push_back(media.mid);
            description.media.push_back(std::move(media));
        }
        return description;
    }

    void MergeRemoteCandidates(const std::vector<IceCandidate>& candidates) {
        std::vector<IceCandidate> merged;
        for (const IceCandidate& candidate : candidates) {
            // 同一份 SDP 每条 m= 行都重复列出同一组候选（BUNDLE 语义），
            // 先按「本次输入」去重，只有跨消息重复才计入 duplicate。
            if (std::find(merged.begin(), merged.end(), candidate) != merged.end()) {
                continue;
            }
            merged.push_back(candidate);
            if (std::find(remote_candidates.begin(), remote_candidates.end(), candidate) !=
                remote_candidates.end()) {
                ++stats.remote_candidates_duplicate;
                continue;
            }
            remote_candidates.push_back(candidate);
            ++stats.remote_candidates_added;
        }
    }

    std::uint64_t started_ms = 0;
    SignalingConfig config;
    SignalingRole role = SignalingRole::kOfferer;
    SignalingState state = SignalingState::kIdle;
    SignalingStats stats;
    std::optional<SessionDescription> local;
    std::optional<SessionDescription> remote;
    std::vector<IceCandidate> local_candidates;
    std::vector<IceCandidate> remote_candidates;
    bool remote_end_of_candidates = false;
    std::optional<IceCandidate> selected_local;
    std::optional<IceCandidate> selected_remote;
};

SignalingSession::SignalingSession(SignalingConfig config)
    : m_impl(std::make_unique<Impl>(std::move(config))) {}

SignalingSession::~SignalingSession() = default;

std::optional<SessionDescription> SignalingSession::CreateOffer(std::string* error) {
    if (m_impl->role != SignalingRole::kOfferer) {
        SetError(error, "answerer 不能创建 offer");
        return std::nullopt;
    }
    if (m_impl->state != SignalingState::kIdle) {
        SetError(error, "当前状态不允许创建 offer");
        return std::nullopt;
    }
    if (!m_impl->EnsureFingerprint(error)) {
        return std::nullopt;
    }
    SessionDescription description = m_impl->BuildOffer();
    if (!description.Validate(error)) {
        return std::nullopt;
    }
    // 生成路径同样过语义闸门：自定义 local_media 等配置也不能产出
    // 「结构合法、跨行语义非法」的 offer。
    if (!EnforceSdpSemantics(description.ToSdp(), error)) {
        return std::nullopt;
    }
    m_impl->local = description;
    m_impl->state = SignalingState::kOffering;
    m_impl->started_ms = m_impl->Now();
    ++m_impl->stats.offers_created;
    return description;
}

SignalingStatus SignalingSession::SetRemoteOffer(const SessionDescription& offer,
                                                 std::string* error) {
    if (m_impl->role != SignalingRole::kAnswerer) {
        SetError(error, "offerer 不能接收 offer");
        return SignalingStatus::kInvalidRole;
    }
    if (m_impl->state != SignalingState::kIdle) {
        SetError(error, "当前状态不允许接收 offer");
        return SignalingStatus::kInvalidState;
    }
    if (!offer.Validate(error)) {
        return SignalingStatus::kInvalidDescription;
    }
    m_impl->remote = offer;
    m_impl->state = SignalingState::kOffering;
    m_impl->started_ms = m_impl->Now();
    m_impl->MergeRemoteCandidates(offer.AllCandidates());
    ++m_impl->stats.offers_received;
    return SignalingStatus::kOk;
}

std::optional<SessionDescription> SignalingSession::CreateAnswer(std::string* error) {
    if (m_impl->role != SignalingRole::kAnswerer) {
        SetError(error, "offerer 不能创建 answer");
        return std::nullopt;
    }
    if (m_impl->state != SignalingState::kOffering) {
        SetError(error, "需要先接收 offer 才能创建 answer");
        return std::nullopt;
    }
    if (!m_impl->remote.has_value()) {
        SetError(error, "没有对端 offer");
        return std::nullopt;
    }
    if (!m_impl->EnsureFingerprint(error)) {
        return std::nullopt;
    }
    SessionDescription description = m_impl->BuildAnswer();
    if (!description.Validate(error)) {
        return std::nullopt;
    }
    // answer 的媒体段来自对端 offer，同样可能存在跨行语义问题（例如对端
    // rtpmap 指向不存在的 payload），能生成就必须能通过同一闸门。
    if (!EnforceSdpSemantics(description.ToSdp(), error)) {
        return std::nullopt;
    }
    m_impl->local = description;
    m_impl->state = SignalingState::kAnswering;
    ++m_impl->stats.answers_created;
    return description;
}

SignalingStatus SignalingSession::SetRemoteAnswer(const SessionDescription& answer,
                                                  std::string* error) {
    if (m_impl->role != SignalingRole::kOfferer) {
        SetError(error, "answerer 不能接收 answer");
        return SignalingStatus::kInvalidRole;
    }
    if (m_impl->state != SignalingState::kOffering) {
        SetError(error, "当前状态不允许接收 answer");
        return SignalingStatus::kInvalidState;
    }
    if (!m_impl->local.has_value()) {
        SetError(error, "没有本端 offer");
        return SignalingStatus::kNoLocalDescription;
    }
    if (!answer.Validate(error)) {
        return SignalingStatus::kInvalidDescription;
    }
    if (answer.media.size() != m_impl->local->media.size()) {
        SetError(error, "answer 的媒体段数量与 offer 不一致");
        return SignalingStatus::kMediaMismatch;
    }
    for (std::size_t index = 0; index < answer.media.size(); ++index) {
        const MediaDescription& offer_media = m_impl->local->media[index];
        const MediaDescription& answer_media = answer.media[index];
        if (offer_media.mid != answer_media.mid) {
            SetError(error, "answer 的 mid 与 offer 不一致");
            return SignalingStatus::kMediaMismatch;
        }
        if (!IsDirectionCompatible(offer_media.direction, answer_media.direction)) {
            SetError(error, "answer 的媒体方向与 offer 不兼容");
            return SignalingStatus::kMediaMismatch;
        }
        if (!IsSetupCompatible(offer_media.setup, answer_media.setup)) {
            SetError(error, "answer 的 DTLS 角色与 offer 不兼容");
            return SignalingStatus::kMediaMismatch;
        }
    }
    m_impl->remote = answer;
    m_impl->state = SignalingState::kAnswering;
    m_impl->MergeRemoteCandidates(answer.AllCandidates());
    ++m_impl->stats.answers_received;
    return SignalingStatus::kOk;
}

SignalingStatus SignalingSession::AddLocalCandidate(const IceCandidate& candidate,
                                                    std::string* error) {
    if (m_impl->state == SignalingState::kClosed) {
        return SignalingStatus::kClosed;
    }
    if (m_impl->state == SignalingState::kFailed) {
        SetError(error, "会话已失败，不能再添加候选");
        return SignalingStatus::kInvalidState;
    }
    if (!IsValidIceCandidate(candidate, error)) {
        return SignalingStatus::kCandidateRejected;
    }
    if (std::find(m_impl->local_candidates.begin(), m_impl->local_candidates.end(), candidate) !=
        m_impl->local_candidates.end()) {
        return SignalingStatus::kOk;
    }
    m_impl->local_candidates.push_back(candidate);
    if (m_impl->local.has_value()) {
        AddCandidateToDescription(&*m_impl->local, candidate);
    }
    ++m_impl->stats.local_candidates_added;
    return SignalingStatus::kOk;
}

SignalingStatus SignalingSession::AddRemoteCandidate(const IceCandidate& candidate,
                                                     std::string* error) {
    if (m_impl->state == SignalingState::kIdle) {
        SetError(error, "还没有对端描述，不能添加远端候选");
        return SignalingStatus::kNoRemoteDescription;
    }
    if (m_impl->state == SignalingState::kClosed) {
        return SignalingStatus::kClosed;
    }
    if (m_impl->state == SignalingState::kFailed) {
        SetError(error, "会话已失败，不能再添加候选");
        return SignalingStatus::kInvalidState;
    }
    if (!IsValidIceCandidate(candidate, error)) {
        ++m_impl->stats.remote_candidates_rejected;
        return SignalingStatus::kCandidateRejected;
    }
    if (std::find(m_impl->remote_candidates.begin(), m_impl->remote_candidates.end(), candidate) !=
        m_impl->remote_candidates.end()) {
        ++m_impl->stats.remote_candidates_duplicate;
        return SignalingStatus::kOk;
    }
    m_impl->remote_candidates.push_back(candidate);
    if (m_impl->remote.has_value()) {
        AddCandidateToDescription(&*m_impl->remote, candidate);
    }
    ++m_impl->stats.remote_candidates_added;
    return SignalingStatus::kOk;
}

void SignalingSession::EndOfRemoteCandidates() {
    m_impl->remote_end_of_candidates = true;
    if (m_impl->remote.has_value()) {
        for (MediaDescription& media : m_impl->remote->media) {
            media.end_of_candidates = true;
        }
    }
}

SignalingStatus SignalingSession::OnIceConnected(const IceCandidate& local,
                                                 const IceCandidate& remote, std::string* error) {
    if (m_impl->state == SignalingState::kConnected) {
        return SignalingStatus::kAlreadyConnected;
    }
    if (m_impl->state != SignalingState::kAnswering) {
        SetError(error, "需要完成 offer/answer 后才能标记 connected");
        return SignalingStatus::kInvalidState;
    }
    if (!m_impl->local.has_value()) {
        return SignalingStatus::kNoLocalDescription;
    }
    if (!m_impl->remote.has_value()) {
        return SignalingStatus::kNoRemoteDescription;
    }
    if (!IsValidIceCandidate(local, error) || !IsValidIceCandidate(remote, error)) {
        return SignalingStatus::kCandidateRejected;
    }
    if (std::find(m_impl->local_candidates.begin(), m_impl->local_candidates.end(), local) ==
        m_impl->local_candidates.end()) {
        m_impl->local_candidates.push_back(local);
        AddCandidateToDescription(&*m_impl->local, local);
        ++m_impl->stats.local_candidates_added;
    }
    if (std::find(m_impl->remote_candidates.begin(), m_impl->remote_candidates.end(), remote) ==
        m_impl->remote_candidates.end()) {
        // ICE 检查发现的对端反射地址（prflx）在 SDP 里没有，需要补录。
        m_impl->remote_candidates.push_back(remote);
        AddCandidateToDescription(&*m_impl->remote, remote);
        ++m_impl->stats.remote_candidates_added;
    }
    m_impl->selected_local = local;
    m_impl->selected_remote = remote;
    m_impl->state = SignalingState::kConnected;
    ++m_impl->stats.ice_connected;
    return SignalingStatus::kOk;
}

SignalingStatus SignalingSession::OnIceFailed() {
    if (m_impl->state != SignalingState::kOffering && m_impl->state != SignalingState::kAnswering) {
        return SignalingStatus::kInvalidState;
    }
    m_impl->state = SignalingState::kFailed;
    ++m_impl->stats.ice_failed;
    return SignalingStatus::kOk;
}

SignalingStatus SignalingSession::Tick() {
    if (m_impl->state != SignalingState::kOffering && m_impl->state != SignalingState::kAnswering) {
        return SignalingStatus::kOk;
    }
    if (m_impl->started_ms == 0) {
        return SignalingStatus::kOk;
    }
    const std::uint64_t now = m_impl->Now();
    if (now >= m_impl->started_ms &&
        now - m_impl->started_ms >= m_impl->config.negotiation_timeout_ms) {
        m_impl->state = SignalingState::kFailed;
        ++m_impl->stats.ice_failed;
        return SignalingStatus::kTimeout;
    }
    return SignalingStatus::kOk;
}

void SignalingSession::Close() {
    m_impl->state = SignalingState::kClosed;
}

SignalingRole SignalingSession::role() const noexcept {
    return m_impl->role;
}

SignalingState SignalingSession::state() const noexcept {
    return m_impl->state;
}

bool SignalingSession::connected() const noexcept {
    return m_impl->state == SignalingState::kConnected;
}

const SignalingConfig& SignalingSession::config() const noexcept {
    return m_impl->config;
}

const SignalingStats& SignalingSession::stats() const noexcept {
    return m_impl->stats;
}

const SessionDescription* SignalingSession::local_description() const noexcept {
    return m_impl->local.has_value() ? &*m_impl->local : nullptr;
}

const SessionDescription* SignalingSession::remote_description() const noexcept {
    return m_impl->remote.has_value() ? &*m_impl->remote : nullptr;
}

std::vector<IceCandidate> SignalingSession::local_candidates() const {
    return m_impl->local_candidates;
}

std::vector<IceCandidate> SignalingSession::remote_candidates() const {
    return m_impl->remote_candidates;
}

bool SignalingSession::remote_end_of_candidates() const noexcept {
    return m_impl->remote_end_of_candidates;
}

std::optional<IceCandidate> SignalingSession::BestRemoteCandidate() const {
    if (m_impl->remote_candidates.empty()) {
        return std::nullopt;
    }
    return *std::max_element(m_impl->remote_candidates.begin(), m_impl->remote_candidates.end(),
                             [](const IceCandidate& left, const IceCandidate& right) {
                                 return left.priority < right.priority;
                             });
}

const std::optional<IceCandidate>& SignalingSession::selected_local_candidate() const noexcept {
    return m_impl->selected_local;
}

const std::optional<IceCandidate>& SignalingSession::selected_remote_candidate() const noexcept {
    return m_impl->selected_remote;
}

DtlsSetup SignalingSession::local_setup() const noexcept {
    if (m_impl->local.has_value() && !m_impl->local->media.empty()) {
        return m_impl->local->media.front().setup;
    }
    return DtlsSetup::kActpass;
}

DtlsSetup SignalingSession::remote_setup() const noexcept {
    if (m_impl->remote.has_value() && !m_impl->remote->media.empty()) {
        return m_impl->remote->media.front().setup;
    }
    return DtlsSetup::kActpass;
}

}  // namespace go2cpp::media
