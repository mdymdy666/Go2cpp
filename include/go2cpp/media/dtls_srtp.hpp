/**
 * @file dtls_srtp.hpp
 * @brief DTLS-SRTP 的**密钥导出**（RFC 5764 §4.2）与 SDP `a=use_srtp` 解析。
 *
 * ## 为什么存在
 * G2 已经能生成自签证书与 SHA-256 指纹（`signaling.hpp` 的 `DtlsIdentity`），
 * 但「握手完成后把 TLS 主密钥变成 SRTP 主密钥/盐」和「协商保护 profile」这两步
 * 一直没有代码。本文件把这两步做成**纯函数**，不依赖 OpenSSL：
 * SHA-256 / HMAC-SHA256 / TLS 1.2 P_SHA256 全部自包含实现。
 *
 * 这样做的原因：
 * - 本机 `GO2CPP_WITH_TLS=OFF` 时 `go2cpp_media` 不能链接 libcrypto，而密钥导出
 *   必须在**没有 TLS 后端**的构建里也能单独测试；
 * - 真正握手（`SSL_export_keying_material`）由 G6 的 `DtlsTransport` 后端接入，
 *   届时只要把导出的 `2*(key+salt)` 字节交给本文件的切分逻辑即可；
 * - 自包含实现让 RFC 向量/独立实现（Python `hashlib`+`hmac`）能直接对拍，避免
 *   「测试和实现共用同一个 OpenSSL」导致的假验证。
 *
 * ## 标准依据
 * - RFC 5764 §4.2：exporter label = `"EXTRACTOR-dtls_srtp"`，无 per-association
 *   context；导出 `2*(master_key_len + master_salt_len)` 字节，切分顺序为
 *   `client_write_key`、`server_write_key`、`client_write_salt`、
 *   `server_write_salt`（各按 profile 的长度）。
 * - RFC 5705 §4：TLS 1.2 exporter = `P_SHA256(master_secret, label +
 *   client_random + server_random [+ uint16(context_len) + context])`。
 * - RFC 5764 §4.1.2 / RFC 7714 §11：profile 的 key/salt 长度。
 *
 * ## 本轮边界（如实）
 * - 只实现 **TLS 1.2 / DTLS 1.2** 的 P_SHA256 导出。DTLS 1.3 的
 *   `exporter_master_secret` + HKDF-Expand-Label 是另一条路径，**未实现**；
 * - `a=use_srtp` 的 SDP 文本形态在 RFC 5764 中没有 ABNF（RFC 5764 §4.1 定义的是
 *   DTLS 扩展，不是 SDP 属性）。本文件按 WebRTC 生态的常见写法解析
 *   `a=use_srtp:<profile> [<profile> ...] [<mki>]`，并同时接受 RFC 5764 规范名
 *   （`SRTP_AES128_CM_HMAC_SHA1_80`）与浏览器 SDP 常用别名
 *   （`SRTP_AES128_CM_SHA1_80`）。**MKI 的十六进制编码是本实现的约定**——
 *   SDP 未规定二进制 MKI 的文本编码；DTLS 扩展里 MKI 是原始字节（≤255B）。
 * - 不实现 SRTP 包保护、ROC、重放窗口（属于 G8）。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace go2cpp::media {

// ---------------------------------------------------------------------------
// SRTP protection profile
// ---------------------------------------------------------------------------

/**
 * @brief DTLS-SRTP 保护 profile（RFC 5764 §4.1.2 + RFC 7714 §11）。
 *
 * @details 枚举值就是 DTLS `use_srtp` 扩展里两字节的 profile id（网络字节序），
 *          不是本项目的自定义编号。
 */
enum class SrtpProtectionProfile : std::uint16_t {
    kAes128CmHmacSha1_80 = 0x0001,  ///< SRTP_AES128_CM_HMAC_SHA1_80。
    kAes128CmHmacSha1_32 = 0x0002,  ///< SRTP_AES128_CM_HMAC_SHA1_32。
    kAeadAes128Gcm = 0x0007,        ///< SRTP_AEAD_AES_128_GCM（RFC 7714）。
    kAeadAes256Gcm = 0x0008,        ///< SRTP_AEAD_AES_256_GCM（RFC 7714）。
};

/// @brief RFC 5764 规范名（如 `SRTP_AES128_CM_HMAC_SHA1_80`）；未知 profile 返回 `nullptr`。
const char* SrtpProtectionProfileName(SrtpProtectionProfile profile) noexcept;

/// @brief WebRTC SDP 常用别名（如 `SRTP_AES128_CM_SHA1_80`）；GCM 与规范名相同。
const char* SrtpProtectionProfileSdpName(SrtpProtectionProfile profile) noexcept;

/**
 * @brief 把 profile 名解析成枚举，规范名与 SDP 别名都接受。
 *
 * @param name [in] profile token 的借用视图；大小写**敏感**（SDP token 区分大小写），
 *        可为空字符串（直接返回 false）。
 * @param out [out] 成功时写入枚举；失败时**保持原值**，不可为 `nullptr`（为 `nullptr`
 *        时直接返回 false）。
 * @return true 表示识别成功；false 表示未知 token，调用方**不要**把它当作 profile。
 *
 * ## 定位
 * `a=use_srtp` 解析与 `use_srtp` 扩展序列化的唯一名字入口。若这里把拼写放宽，
 * 非法 SDP 会被当成合法能力，最终在 DTLS 握手阶段才失败，排查成本更高。
 *
 * ## 并发/失败语义
 * 纯函数、无状态，任意线程可并发调用；不抛异常。
 */
bool ParseSrtpProtectionProfile(std::string_view name, SrtpProtectionProfile* out) noexcept;

/// @brief AES-CM profile 的 master key / salt 长度（RFC 5764 §4.1.2）。
inline constexpr std::size_t kSrtpAesCmMasterKeyBytes = 16;
inline constexpr std::size_t kSrtpAesCmMasterSaltBytes = 14;

/// @brief AEAD-AES-128-GCM profile 的 master key / salt 长度（RFC 7714 §11）。
inline constexpr std::size_t kSrtpAead128MasterKeyBytes = 16;
inline constexpr std::size_t kSrtpAead128MasterSaltBytes = 12;

/// @brief AEAD-AES-256-GCM profile 的 master key / salt 长度（RFC 7714 §11）。
inline constexpr std::size_t kSrtpAead256MasterKeyBytes = 32;
inline constexpr std::size_t kSrtpAead256MasterSaltBytes = 12;

/// @brief SRTP master key 长度（字节）：AES-CM 16、AEAD-256 32；未知 profile 返回 0。
constexpr std::size_t SrtpMasterKeyBytes(SrtpProtectionProfile profile) noexcept {
    switch (profile) {
        case SrtpProtectionProfile::kAes128CmHmacSha1_80:
        case SrtpProtectionProfile::kAes128CmHmacSha1_32:
            return kSrtpAesCmMasterKeyBytes;
        case SrtpProtectionProfile::kAeadAes128Gcm:
            return kSrtpAead128MasterKeyBytes;
        case SrtpProtectionProfile::kAeadAes256Gcm:
            return kSrtpAead256MasterKeyBytes;
    }
    return 0;
}

/// @brief SRTP master salt 长度（字节）：AES-CM 14、AEAD 12；未知 profile 返回 0。
constexpr std::size_t SrtpMasterSaltBytes(SrtpProtectionProfile profile) noexcept {
    switch (profile) {
        case SrtpProtectionProfile::kAes128CmHmacSha1_80:
        case SrtpProtectionProfile::kAes128CmHmacSha1_32:
            return kSrtpAesCmMasterSaltBytes;
        case SrtpProtectionProfile::kAeadAes128Gcm:
            return kSrtpAead128MasterSaltBytes;
        case SrtpProtectionProfile::kAeadAes256Gcm:
            return kSrtpAead256MasterSaltBytes;
    }
    return 0;
}

/// @brief RFC 5764 §4.2 要求的导出长度 `2*(key+salt)`；未知 profile 返回 0。
constexpr std::size_t SrtpKeyingMaterialBytes(SrtpProtectionProfile profile) noexcept {
    return 2U * (SrtpMasterKeyBytes(profile) + SrtpMasterSaltBytes(profile));
}

/// @brief RFC 5764 §4.2 的 exporter label（不含结尾 NUL）。
inline constexpr std::string_view kDtlsSrtpExporterLabel = "EXTRACTOR-dtls_srtp";

/// @brief RFC 5764 §4.2 的四段字段名（只用于日志/文档，**不是** PRF 输入）。
inline constexpr std::string_view kClientWriteSrtpMasterKey = "client_write_SRTP_master_key";
inline constexpr std::string_view kServerWriteSrtpMasterKey = "server_write_SRTP_master_key";
inline constexpr std::string_view kClientWriteSrtpMasterSalt = "client_write_SRTP_master_salt";
inline constexpr std::string_view kServerWriteSrtpMasterSalt = "server_write_SRTP_master_salt";

/// @brief TLS 1.2 master_secret 固定长度（RFC 5246 §8.1）。
inline constexpr std::size_t kTls12MasterSecretBytes = 48;

/// @brief TLS 1.2 ClientHello.random / ServerHello.random 固定长度（RFC 5246 §7.4.1.2）。
inline constexpr std::size_t kTlsRandomBytes = 32;

/// @brief SRTP MKI 最大字节数（RFC 5764 §4.1.1 的 `srtp_mki<0..255>`）。
inline constexpr std::size_t kSrtpMkiMaxBytes = 255;

/// @brief `SrtpProtectionProfile` 在能力位图中的位（未知 profile 返回 0）。
constexpr std::uint32_t SrtpProfileMaskBit(SrtpProtectionProfile profile) noexcept {
    switch (profile) {
        case SrtpProtectionProfile::kAes128CmHmacSha1_80:
            return 1U << 0U;
        case SrtpProtectionProfile::kAes128CmHmacSha1_32:
            return 1U << 1U;
        case SrtpProtectionProfile::kAeadAes128Gcm:
            return 1U << 2U;
        case SrtpProtectionProfile::kAeadAes256Gcm:
            return 1U << 3U;
    }
    return 0;
}

/// @brief 当前实现认识的全部 profile 位图。
inline constexpr std::uint32_t kAllSrtpProfilesMask =
    SrtpProfileMaskBit(SrtpProtectionProfile::kAes128CmHmacSha1_80) |
    SrtpProfileMaskBit(SrtpProtectionProfile::kAes128CmHmacSha1_32) |
    SrtpProfileMaskBit(SrtpProtectionProfile::kAeadAes128Gcm) |
    SrtpProfileMaskBit(SrtpProtectionProfile::kAeadAes256Gcm);

// ---------------------------------------------------------------------------
// TLS 1.2 exporter（RFC 5705）
// ---------------------------------------------------------------------------

/// @brief 密钥导出结果。
enum class SrtpKeyExportStatus : std::uint8_t {
    kOk = 0,               ///< 成功，输出已写满。
    kInvalidArgument = 1,  ///< 指针/长度/label/context 非法（调用方 bug）。
    kUnknownProfile = 2,   ///< profile 不是本文件定义的四个之一。
};

/// @brief 把 SrtpKeyExportStatus 枚举转成可读字符串。
const char* SrtpKeyExportStatusName(SrtpKeyExportStatus status) noexcept;

/**
 * @brief TLS 1.2 Keying Material Exporter（RFC 5705 §4）：`P_SHA256` 通用入口。
 *
 * @param master_secret [in] TLS 1.2 master_secret，**必须恰好 48 字节**；不可为
 *        `nullptr`。借用，调用返回后不保留。
 * @param master_secret_size [in] 字节数；只接受 `kTls12MasterSecretBytes`。
 * @param label [in] exporter label（ASCII，无结尾 NUL）；不可为空。label 与
 *        context 共同决定输出，同一 label 不得用于两种用途（RFC 5705 §5）。
 * @param client_random [in] ClientHello.random，**必须恰好 32 字节**；不可为 `nullptr`。
 * @param client_random_size [in] 字节数。
 * @param server_random [in] ServerHello.random，**必须恰好 32 字节**；不可为 `nullptr`。
 * @param server_random_size [in] 字节数。
 * @param context [in] RFC 5705 的 per-association context；仅当 `use_context=true`
 *        时参与计算。`use_context=true` 且长度为 0 是**合法**的（会编码 `0x0000`，
 *        与「无 context」不同）。可为 `nullptr` 当 `context_size==0`。
 * @param context_size [in] 字节数；`use_context=true` 时不得超过 65535（uint16 长度域）。
 * @param use_context [in] false = 不编码 context（DTLS-SRTP 用这个分支）；
 *        true = 编码 `uint16(context_size) + context`。
 * @param out [out] 输出缓冲，写入 `out_size` 字节；失败时**内容未定义**，调用方
 *        必须丢弃。可为 `nullptr` 仅当 `out_size==0`。
 * @param out_size [in] 期望导出字节数；0 合法（空导出，直接返回成功）。
 *
 * @return
 * - `kOk`：`out[0, out_size)` 已写满，可直接用于 SRTP 派生；
 * - `kInvalidArgument`：参数违约——调用方**必须**修正调用，**不要**重试；
 * - `kUnknownProfile`：本函数不会返回（保留给上层统一状态枚举）。
 *
 * ## 定位
 * 这是「TLS 主密钥 → 上层密钥」的唯一密码学入口；`ExportSrtpKeys` 只是它加
 * RFC 5764 的 label/长度/切分。实现错会导致两端导出的 SRTP 密钥不一致，
 * 表现为所有 SRTP 包认证失败（且没有明文报错），因此必须用独立实现对拍。
 *
 * ## 步骤
 * step1. 校验 master_secret/random 长度、label、context 与输出缓冲；
 * step2. 拼 `label || client_random || server_random`，按需追加 `uint16(len)||context`；
 * step3. 用 `P_SHA256(master_secret, seed)` 生成并截断到 `out_size`。
 *
 * ## 并发/失败语义
 * - 纯函数、无共享状态，任意线程可并发调用；
 * - 失败时不写 `out`（或写了一半也未定义），调用方不得使用部分输出；
 * - 不变量：相同输入逐字节相同；改动 master_secret/random/label/context 任一字节，
 *   输出按 PRF 性质应为完全不同的伪随机串。
 */
SrtpKeyExportStatus ExportTlsKeyingMaterial(
    const std::uint8_t* master_secret, std::size_t master_secret_size, std::string_view label,
    const std::uint8_t* client_random, std::size_t client_random_size,
    const std::uint8_t* server_random, std::size_t server_random_size,
    const std::uint8_t* context, std::size_t context_size, bool use_context, std::uint8_t* out,
    std::size_t out_size) noexcept;

// ---------------------------------------------------------------------------
// DTLS-SRTP 密钥材料（RFC 5764 §4.2）
// ---------------------------------------------------------------------------

/// @brief RFC 5764 §4.2 的四段 SRTP 密钥材料（每段长度由 profile 决定）。
struct SrtpKeyingMaterial {
    SrtpProtectionProfile profile = SrtpProtectionProfile::kAes128CmHmacSha1_80;
    std::vector<std::uint8_t> client_write_master_key;  ///< DTLS client 发送方向。
    std::vector<std::uint8_t> server_write_master_key;  ///< DTLS server 发送方向。
    std::vector<std::uint8_t> client_write_master_salt;
    std::vector<std::uint8_t> server_write_master_salt;

    /// @brief 四段总字节数（等于 `SrtpKeyingMaterialBytes(profile)`）。
    std::size_t total_bytes() const noexcept {
        return client_write_master_key.size() + server_write_master_key.size() +
               client_write_master_salt.size() + server_write_master_salt.size();
    }

    /// @brief 清零并释放四段密钥；换密钥/销毁前调用。
    void Clear() noexcept;
};

/**
 * @brief 按 RFC 5764 §4.2 从 TLS 1.2 主密钥导出 SRTP 密钥材料。
 *
 * @param master_secret [in] 48 字节 TLS master_secret 的借用视图；不可为 `nullptr`。
 * @param master_secret_size [in] 必须为 48。
 * @param client_random [in] 32 字节 ClientHello.random；不可为 `nullptr`。
 * @param client_random_size [in] 必须为 32。
 * @param server_random [in] 32 字节 ServerHello.random；不可为 `nullptr`。
 * @param server_random_size [in] 必须为 32。
 * @param profile [in] 已协商的 profile；未知枚举值返回 `kUnknownProfile`。
 * @param out [out] 成功时写入 profile 与四段密钥；失败时**保持原值**，不可为 `nullptr`。
 *
 * @return
 * - `kOk`：四段长度分别等于 `SrtpMasterKeyBytes/SaltBytes(profile)`，
 *   且四段拼接后与 `ExportTlsKeyingMaterial(..., kDtlsSrtpExporterLabel, 无 context)`
 *   的输出逐字节相同；调用方可以按 DTLS 角色选择 send/recv；
 * - `kInvalidArgument`：长度/指针违约——调用方**必须**修正调用；
 * - `kUnknownProfile`：profile 非法——调用方**不要**猜测长度。
 *
 * ## 定位
 * 握手完成后的唯一密钥切分点。切分顺序错（例如 key/salt 交错）不会报错，
 * 只会让对端 SRTP 认证全部失败，因此顺序必须与 RFC 5764 §4.2 完全一致。
 *
 * ## 步骤
 * step1. 校验 profile 与三个输入长度；step2. 用 RFC 5764 label 做无 context 导出；
 * step3. 按 client key → server key → client salt → server salt 切分；
 * step4. 全部成功后才覆盖 `out`（避免半套密钥泄漏给调用方）。
 *
 * ## 并发/失败语义
 * - 纯函数，任意线程可并发调用；
 * - 失败时 `out` 不被修改（调用方可以安全保留旧密钥）；
 * - 不变量：`out->total_bytes() == SrtpKeyingMaterialBytes(profile)`。
 */
SrtpKeyExportStatus ExportSrtpKeys(const std::uint8_t* master_secret,
                                   std::size_t master_secret_size, const std::uint8_t* client_random,
                                   std::size_t client_random_size,
                                   const std::uint8_t* server_random,
                                   std::size_t server_random_size, SrtpProtectionProfile profile,
                                   SrtpKeyingMaterial* out);

// ---------------------------------------------------------------------------
// SDP a=use_srtp
// ---------------------------------------------------------------------------

/// @brief `a=use_srtp` 解析结果。
enum class UseSrtpParseStatus : std::uint8_t {
    kOk = 0,                 ///< 解析成功且至少一个 profile 被本地支持。
    kEmpty = 1,              ///< 输入为空（或去掉前缀后为空）。
    kMalformed = 2,          ///< 前缀不是 use_srtp / 结构非法（如 MKI 后又跟 profile）。
    kUnknownProfile = 3,     ///< 出现无法识别的 profile 名。
    kDuplicateProfile = 4,   ///< 同一个 profile 出现多次。
    kInvalidMki = 5,         ///< MKI 不是偶数位十六进制，或超过 255 字节。
    kMissingProfile = 6,     ///< 只有 MKI、没有任何 profile。
    kNoSupportedProfile = 7, ///< 语法合法，但与本地支持位图无交集。
};

/// @brief 把 UseSrtpParseStatus 枚举转成可读字符串。
const char* UseSrtpParseStatusName(UseSrtpParseStatus status) noexcept;

/// @brief 解析后的 `a=use_srtp`：profile 列表（保持 SDP 中的顺序）+ 可选 MKI。
struct UseSrtpAttribute {
    std::vector<SrtpProtectionProfile> profiles;  ///< 已识别的 profile，按偏好顺序。
    bool has_mki = false;                         ///< SDP 中是否出现 MKI token。
    std::vector<std::uint8_t> mki;                ///< MKI 原始字节（≤255）；无 MKI 时为空。
};

/**
 * @brief 解析 SDP `a=use_srtp:<profile> [<profile> ...] [<mki>]`。
 *
 * @param value [in] 属性文本的借用视图。可传完整行（`a=use_srtp:...`）、
 *        `use_srtp:...` 或只传冒号后的值；前后空白会被裁剪。不可包含换行。
 * @param supported_profiles [in] 本端能力位图（用 `SrtpProfileMaskBit` 组合）；
 *        `0` 表示本端不支持任何 profile，任何输入都会得到 `kNoSupportedProfile`。
 * @param out [out] 成功时写入 profile 列表与 MKI；失败时**保持原值**，不可为 `nullptr`。
 *
 * @return
 * - `kOk`：`out` 已填充，且至少一个 profile 与 `supported_profiles` 有交集；
 * - `kEmpty/kMalformed/kUnknownProfile/kDuplicateProfile/kInvalidMki/kMissingProfile`：
 *   输入或语法错误——调用方**必须**丢弃该 SDP，不要"尽量解析"；
 * - `kNoSupportedProfile`：语法对但无共同 profile——调用方**必须**按 RFC 5764 §4.1
 *   拒绝建立 SRTP（不能退化成明文 RTP）。
 *
 * ## 定位
 * SDP → DTLS `use_srtp` 扩展的唯一解析入口。这里放宽（例如接受未知 profile 并
 * 继续）会让本端在 DTLS 握手里提出对端不认识的 profile，握手失败点被推迟，
 * 甚至被误判成网络问题。
 *
 * ## 步骤
 * step1. 裁剪空白并去掉可选前缀；step2. 按空白分词；step3. 逐个识别 profile
 *         （重复即失败）；step4. 最后一个非 profile token 按十六进制 MKI 解析；
 * step5. 校验与本地支持位图有交集；step6. 全部成功后才写 `out`。
 *
 * ## 并发/失败语义
 * - 纯函数、无共享状态，任意线程可并发调用；
 * - MKI 上限 255 字节（RFC 5764 §4.1.1），超过即失败而不是截断；
 * - 不变量：返回 `kOk` 时 `out->profiles` 非空且顺序与 SDP 一致。
 */
UseSrtpParseStatus ParseUseSrtpAttribute(std::string_view value,
                                         std::uint32_t supported_profiles,
                                         UseSrtpAttribute* out);

}  // namespace go2cpp::media
