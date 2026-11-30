/**
 * @file srtp.hpp
 * @brief SRTP 包保护核心（RFC 3711）：AES-128-CM 加密、HMAC-SHA1-80/32 认证、
 *        RFC 3711 §4.3 密钥派生、64 位重放窗口与 ROC 推断。
 *
 * ## 为什么存在
 * G6（`dtls_srtp.hpp`）已经把 DTLS 1.2 exporter 的 `2*(key+salt)` 字节按 RFC 5764
 * §4.2 切成 `client_write_*` / `server_write_*` 四段 **master** key/salt，但
 * 「把 master key 派生成 session key」和「用 session key 保护一个 RTP 包」这两步
 * 一直没有代码（`03-dtls-srtp.md` §9 的差距矩阵）。本文件把这两步做成**自包含**
 * 实现：AES-128、HMAC-SHA1、AES-CM 计数器模式全部不依赖 OpenSSL；SHA-1 复用
 * `go2cpp::hash::Sha1`（仓库已有的 FIPS 180-4 实现，零外部依赖）。
 *
 * 这样做的原因：
 * - `GO2CPP_WITH_TLS=OFF` 的构建里 `go2cpp_media` 不能出现 `libcrypto`，而 SRTP
 *   保护必须在**没有 TLS 后端**时也能单独测试（`ldd` 验收）；
 * - RFC 3711 附录 B 的测试向量是「独立对拍」的最佳材料：B.2 给 AES-CM keystream、
 *   B.3 给 KDF 全流程，本实现与 RFC 数值逐字节一致，能排除「测试和实现共用
 *   同一个库」的假验证；
 * - 真正握手（`DtlsTransport` 的 OpenSSL 后端）由 G6 接入，届时只要把
 *   `SrtpKeyingMaterial` 交给 `SrtpSession::SetKeyingMaterial`。
 *
 * ## 标准依据
 * - RFC 3711 §3.3.1：48 位包索引 `i = 2^16 * ROC + SEQ`，接收端用 ROC 与
 *   `s_l` 在 `{ROC-1, ROC, ROC+1}` 中选出最接近的 `v`（附录 A 伪代码）；
 * - RFC 3711 §3.3.2：重放窗口至少 64 位，窗口内未收到的索引才接受；
 * - RFC 3711 §4.1.1：`IV = (k_s * 2^16) XOR (SSRC * 2^64) XOR (i * 2^16)`，
 *   低 16 位保留给计数器，单包最多 2^16 个 AES 块；
 * - RFC 3711 §4.2.1：`HMAC(k_a, RTP header || Encrypted Portion)`，截断到
 *   n_tag 最左 80/32 位（MKI 不参与认证）；
 * - RFC 3711 §4.3.1/§4.3.3：`key_id = <label> || (index DIV kdr)` 右对齐 XOR 到
 *   master salt，`PRF_n = AES-CM(k_master, (x*2^16))` 截断；label 0x00 = 加密
 *   session key、0x01 = 认证 session key、0x02 = session salt；
 * - RFC 5764 §4.1.2 / RFC 7714 §11：profile 的 key/salt 长度（本文件只用 AES-CM）。
 *
 * ## 本轮边界（如实）
 * - 只实现 `SRTP_AES128_CM_HMAC_SHA1_80`（默认）与 `..._32`（tag 4 字节，其余相同）。
 *   `SRTP_AEAD_AES_128_GCM` / `SRTP_AEAD_AES_256_GCM` 需要 GCM 与 AAD 处理，
 *   **未实现**；`SrtpSession` 对它们返回失败而不是静默退化。
 * - 不实现 SRTCP（RFC 3711 §3.4，E-flag / 31 位索引）——RTCP 复合包本身还不存在。
 * - 不实现 AES-f8（RFC 3711 §4.1.2）与 NULL cipher：WebRTC 生态不使用。
 * - 不实现 MKI（`a=use_srtp` 的 MKI 只解析、不参与包保护）：WebRTC 默认不用 MKI。
 * - 重放窗口是**独立类**，`Unprotect` 默认不做重放判定（纯密码学、无状态）；
 *   需要重放保护的调用方在认证成功后把 `MakeSrtpIndex(roc, seq)` 交给
 *   `SrtpReplayWindow::Accept`。这样同一 session 可以被多线程并发调用。
 * - `Protect` **校验** `seq` 参数与 RTP 头里的 seq 一致，不一致直接返回失败：
 *   IV 用参数 seq、HMAC 覆盖头内 seq，两者不一致时对端认证会通过却解出垃圾
 *   明文（不是「对端认证失败」），所以必须在发送侧拒绝。
 *
 * ## 阅读建议
 * 先看 `SrtpSessionKeys` / `DeriveSrtpSessionKeys` 弄清「master → session」的切分，
 * 再看 `SrtpSession::Protect` 的步骤注释（IV → CTR → HMAC），最后看
 * `SrtpReplayWindow` / `SrtpRocState` 的接收侧状态机。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "go2cpp/media/dtls_srtp.hpp"

namespace go2cpp::media {

// ---------------------------------------------------------------------------
// Profile：复用 G6 的枚举，避免两套「同一个 16 位 profile id」互相转换出错
// ---------------------------------------------------------------------------

/**
 * @brief SRTP 保护 profile 的短别名（本文件统一用 `SrtpProfile`）。
 *
 * @details 枚举实体是 G6 `dtls_srtp.hpp` 的 `SrtpProtectionProfile`，取值就是
 *          DTLS `use_srtp` 扩展里的两字节 profile id。**不要**另建一套枚举：
 *          两套枚举在握手边界需要互相转换，转换表写错时错误会推迟到「所有包
 *          认证失败」才暴露。
 */
using SrtpProfile = SrtpProtectionProfile;

/// @brief `SRTP_AES128_CM_HMAC_SHA1_80`（RFC 5764 §4.1.2），WebRTC 默认 profile。
inline constexpr SrtpProfile kAesCm128HmacSha1_80 = SrtpProtectionProfile::kAes128CmHmacSha1_80;

/// @brief `SRTP_AES128_CM_HMAC_SHA1_32`：与 80 位版唯一区别是 tag 截断到 32 位。
inline constexpr SrtpProfile kAesCm128HmacSha1_32 = SrtpProtectionProfile::kAes128CmHmacSha1_32;

/// @brief AES 块长度（字节）；AES-CM 的计数器与 KDF 的 PRF 都以它为输出单位。
inline constexpr std::size_t kSrtpAesBlockBytes = 16;

/// @brief session 加密密钥 `k_e` 长度（RFC 3711 §5.2，默认 n_e = 128 位）。
inline constexpr std::size_t kSrtpSessionCipherKeyBytes = 16;

/// @brief session 盐 `k_s` 长度（RFC 3711 §5.2，默认 n_s = 112 位）。
inline constexpr std::size_t kSrtpSessionSaltBytes = 14;

/// @brief session 认证密钥 `k_a` 长度（RFC 3711 §5.2，默认 n_a = 160 位）。
inline constexpr std::size_t kSrtpAuthKeyBytes = 20;

/// @brief HMAC-SHA1 完整摘要长度（截断前的字节数）。
inline constexpr std::size_t kSrtpFullTagBytes = 20;

/// @brief 重放窗口位数（RFC 3711 §3.3.2 要求至少 64）。
inline constexpr std::size_t kSrtpReplayWindowBits = 64;

/**
 * @brief profile 的认证 tag 字节数（80 位 → 10、32 位 → 4）。
 * @param profile [in] 已协商 profile；未知 / 未实现 profile 返回 0。
 * @return tag 字节数；返回 0 时调用方**必须**拒绝该 profile，不要按 80 位猜测。
 *
 * ## 定位
 * SRTP 包长度计算与「包尾 tag 边界」的唯一来源。若这里与 `Protect` 内部实现
 * 不一致，`Unprotect` 会把 payload 的最后几个字节当成 tag，认证必然失败。
 */
constexpr std::size_t SrtpTagBytes(SrtpProfile profile) noexcept {
    switch (profile) {
        case SrtpProtectionProfile::kAes128CmHmacSha1_80:
            return 10;
        case SrtpProtectionProfile::kAes128CmHmacSha1_32:
            return 4;
        case SrtpProtectionProfile::kAeadAes128Gcm:
        case SrtpProtectionProfile::kAeadAes256Gcm:
            return 0;
    }
    return 0;
}

/// @brief profile 是否由本文件实现（AES-CM + HMAC-SHA1 的两种截断）。
constexpr bool IsSrtpAesCmProfile(SrtpProfile profile) noexcept {
    return SrtpTagBytes(profile) != 0;
}

// ---------------------------------------------------------------------------
// 自包含密码学原语（公开是为了让测试能对拍 RFC/FIPS 向量）
// ---------------------------------------------------------------------------

/**
 * @brief AES-128 单块加密（FIPS-197）：用 16 字节 key 加密一个 16 字节块。
 *
 * @param key [in] 16 字节 AES-128 密钥；不可为 `nullptr`，借用，返回后不保留。
 * @param input [in] 16 字节明文块；不可为 `nullptr`。
 * @param output [out] 16 字节密文；可与 `input` 重叠（先读入局部再写）。
 *
 * @note 失败路径不存在（指针违约是调用方 bug，不做运行时检查）。
 *
 * ## 定位
 * AES-CM 与 KDF 的唯一块函数。实现错误会同时破坏 B.2（keystream）与 B.3
 * （KDF），所以测试先用 FIPS-197 附录 C.1 向量锁定它，再往上测 SRTP。
 *
 * ## 并发/失败语义
 * - 纯函数、无共享状态（S-box/Rcon 是 `constexpr` 常量），任意线程可并发调用；
 * - 不抛异常；输出只取决于 key/input；
 * - 不变量：相同输入逐字节相同；`input` 不被修改。
 */
void SrtpAes128EncryptBlock(const std::uint8_t key[16], const std::uint8_t input[16],
                            std::uint8_t output[16]) noexcept;

/**
 * @brief HMAC-SHA1（RFC 2104 + FIPS 180-4），输出完整 20 字节。
 *
 * @param key [in] 认证密钥字节；可为 `nullptr` 仅当 `key_size == 0`（空 key 合法，
 *        等价于全零 64 字节 key）。借用，返回后不保留。
 * @param key_size [in] 密钥字节数；> 64 时先做一次 SHA-1（RFC 2104 规范）。
 * @param data [in] 被认证数据；可为 `nullptr` 仅当 `data_size == 0`。
 * @param data_size [in] 数据字节数；0 合法（HMAC 的空消息向量）。
 * @param out [out] 20 字节完整摘要；截断由调用方按 profile 做。
 *
 * @note 不抛异常。
 *
 * ## 定位
 * SRTP 认证的唯一 MAC。RFC 3711 §4.2.1 明确 MKI 不参与认证，所以调用方只传
 * `RTP header || Encrypted Portion`；把 tag 自身也算进 M 是常见实现错误。
 *
 * ## 并发/失败语义
 * 纯函数；SHA-1 复用 `go2cpp::hash::Sha1`（内部无共享状态）。
 */
void SrtpHmacSha1(const std::uint8_t* key, std::size_t key_size, const std::uint8_t* data,
                  std::size_t data_size, std::uint8_t out[20]) noexcept;

// ---------------------------------------------------------------------------
// 密钥派生（RFC 3711 §4.3）
// ---------------------------------------------------------------------------

/// @brief 一个方向上的 session 密钥三元组（AES-CM + HMAC-SHA1 profile）。
struct SrtpSessionKeys {
    std::array<std::uint8_t, kSrtpSessionCipherKeyBytes> cipher_key{};  ///< k_e（label 0x00）。
    std::array<std::uint8_t, kSrtpSessionSaltBytes> cipher_salt{};      ///< k_s（label 0x02）。
    std::array<std::uint8_t, kSrtpAuthKeyBytes> auth_key{};            ///< k_a（label 0x01）。

    /// @brief 用 volatile 写清零三元组（阻止 DSE 把清零优化掉）；换密钥 / 销毁前
    ///        调用（`SrtpSession` 析构会自动调用）。
    ///
    /// ## 为什么 inline
    /// 清零必须让**每个调用方 TU** 都看到 volatile 写，而不是依赖链接期的某个
    /// 实现；同时「析构后清零」只有在调用方可见时才能被测试观测。放在这里没有
    /// 额外 ABI 成本（仓库全部源码构建）。
    void Clear() noexcept {
        volatile std::uint8_t* cipher = cipher_key.data();
        for (std::size_t i = 0; i < cipher_key.size(); ++i) {
            cipher[i] = 0;
        }
        volatile std::uint8_t* salt = cipher_salt.data();
        for (std::size_t i = 0; i < cipher_salt.size(); ++i) {
            salt[i] = 0;
        }
        volatile std::uint8_t* auth = auth_key.data();
        for (std::size_t i = 0; i < auth_key.size(); ++i) {
            auth[i] = 0;
        }
    }
};

/// @brief 密钥派生结果。
enum class SrtpKdfStatus : std::uint8_t {
    kOk = 0,               ///< 成功，`out` 已写满。
    kInvalidArgument = 1,  ///< 指针/长度违约（调用方 bug）。
    kUnsupportedProfile = 2,  ///< profile 不是 AES-CM + HMAC-SHA1 的两种之一。
};

/// @brief 状态名（小写下划线），只用于日志/测试断言。
const char* SrtpKdfStatusName(SrtpKdfStatus status) noexcept;

/**
 * @brief RFC 3711 §4.3 的 SRTP session 密钥派生（初始派生 + 可选密钥刷新）。
 *
 * @param profile [in] 已协商 profile；只接受 `_80` / `_32`，其余返回
 *        `kUnsupportedProfile`。
 * @param master_key [in] master key 借用视图；长度必须等于
 *        `SrtpMasterKeyBytes(profile)`（AES-CM 为 16）；不可为 `nullptr`。
 * @param master_key_size [in] master key 字节数；不匹配即 `kInvalidArgument`。
 * @param master_salt [in] master salt 借用视图；长度必须等于
 *        `SrtpMasterSaltBytes(profile)`（AES-CM 为 14）；不可为 `nullptr`。
 * @param master_salt_size [in] master salt 字节数。
 * @param index [in] 48 位包索引 `(ROC << 16) | SEQ`；只用于计算
 *        `r = index DIV key_derivation_rate`。`key_derivation_rate == 0` 时（RFC 默认）
 *        该参数被忽略（`DIV 0 = 0`）。
 * @param key_derivation_rate [in] RFC 3711 的 `key_derivation_rate`，单位是包索引；
 *        0 = 不刷新（每次会话只派生一次）；非 0 时必须是 2 的幂（本函数按整数除法
 *        处理，不额外校验，调用方应遵守 RFC 的取值约束）。
 * @param out [out] 成功时写入三个 session 密钥；失败时**保持原值**，不可为
 *        `nullptr`。
 *
 * @return
 * - `kOk`：三个字段已写满，可直接交给 `SrtpSession::SetSessionKey`；
 * - `kInvalidArgument`：指针/长度违约——调用方**必须**修正调用，**不要**重试；
 * - `kUnsupportedProfile`：profile 未实现——调用方**必须**回到 profile 协商阶段，
 *   不要用 80 位参数硬跑 GCM。
 *
 * ## 定位
 * `master key` 到 `session key` 的唯一转换点。RFC 3711 §4.3.1 规定 label
 * 0x00/0x01/0x02 分别派生 `k_e`/`k_a`/`k_s`；label 写错或 key_id 对齐错
 * 不会报错，只会让两端解不开包（现象与网络丢包相同），必须用 RFC B.3 向量锁定。
 *
 * ## 步骤
 * step1. 校验 profile 与 master key/salt 长度；
 * step2. 组装 `x = master_salt XOR (label || r)`（右对齐，`r` 为 48 位）；
 * step3. 用 `PRF_n(k_master, x)` = AES-CM(key=master_key, IV=x*2^16) 依次派生
 *        `k_e`(16B) / `k_s`(14B) / `k_a`(20B)；
 * step4. 全部成功后才覆盖 `out`（避免半套密钥被调用方误用）。
 *
 * ## 并发/失败语义
 * - 纯函数、无共享状态，任意线程可并发调用；
 * - 失败时 `out` 不被修改；
 * - 不变量：相同输入逐字节相同；`out->cipher_key` 等字段长度固定。
 */
SrtpKdfStatus DeriveSrtpSessionKeys(SrtpProfile profile, const std::uint8_t* master_key,
                                    std::size_t master_key_size,
                                    const std::uint8_t* master_salt,
                                    std::size_t master_salt_size, std::uint64_t index,
                                    std::uint32_t key_derivation_rate,
                                    SrtpSessionKeys* out);

// ---------------------------------------------------------------------------
// 包索引与接收侧状态
// ---------------------------------------------------------------------------

/**
 * @brief 由 ROC 与 SEQ 组合 48 位 SRTP 包索引（RFC 3711 §3.3.1）。
 * @param roc [in] 32 位 rollover counter。
 * @param seq [in] 16 位 RTP 序号。
 * @return `(uint64(roc) << 16) | seq`，范围 `[0, 2^48)`。
 */
constexpr std::uint64_t MakeSrtpIndex(std::uint32_t roc, std::uint16_t seq) noexcept {
    return (static_cast<std::uint64_t>(roc) << 16U) | static_cast<std::uint64_t>(seq);
}

/**
 * @brief 接收端 ROC / `s_l` 推断（RFC 3711 §3.3.1 + 附录 A 伪代码）。
 *
 * @details 线程模型：每个 SRTP 流一个实例，由接收线程独占（非线程安全）。
 *          这不是密码学对象，只维护两个标量，拷贝语义安全。
 */
class SrtpRocState {
  public:
    /// @brief 回到「尚未收到任何包」的状态：`initialized == false`、ROC = 0。
    void Reset() noexcept;

    /// @brief 是否已观察到第一个包（第一个包直接设 `s_l`，不做推断）。
    bool initialized() const noexcept { return initialized_; }

    /// @brief 当前 ROC（未初始化时为 0）。
    std::uint32_t roc() const noexcept { return roc_; }

    /// @brief 当前 `s_l`（未初始化时为 0）。
    std::uint16_t highest_seq() const noexcept { return s_l_; }

    /**
     * @brief 估计序号 `seq` 对应的 48 位包索引（不修改状态）。
     *
     * @param seq [in] 收到包的 RTP 序号。
     * @return 估计索引；未初始化时返回 `MakeSrtpIndex(0, seq)`。调用方在认证
     *         成功后再调用 `Commit` 更新状态。
     */
    std::uint64_t EstimateIndex(std::uint16_t seq) const noexcept;

    /**
     * @brief 按 RFC 3711 §3.3.1 用 `seq` 更新 ROC 与 `s_l`。
     *
     * @param seq [in] 已**认证成功**的包序号；认证失败时**不要**调用（攻击者
     *        可以用伪造序号拖走 ROC，导致后续合法包全部失步）。
     * @return 该包的 48 位索引（与 `EstimateIndex` 一致）。
     *
     * ## 状态转移
     * - v = ROC-1：不更新（迟到的旧包）；
     * - v = ROC：`s_l = max(s_l, seq)`；
     * - v = ROC+1：`s_l = seq`、`ROC = v`。
     */
    std::uint64_t Commit(std::uint16_t seq) noexcept;

  private:
    std::uint32_t roc_{0};             ///< 当前 rollover counter。
    std::uint16_t s_l_{0};             ///< 已认证包的最高序号。
    bool initialized_{false};          ///< 是否已收到第一个包。
};

/**
 * @brief 64 位滑动重放窗口（RFC 3711 §3.3.2）。
 *
 * @details 语义：窗口覆盖 `[highest-63, highest]`（未初始化时无窗口）。
 *          `WouldAccept` 只判定、不改状态；`Accept` 判定并置位，返回 false 时
 *          状态不变。窗口外（落后超过 63）的索引一律拒绝。
 *
 * 线程模型：每个 SRTP 流一个实例，接收线程独占。
 */
class SrtpReplayWindow {
  public:
    /// @brief 窗口位数（固定 64，满足 RFC 3711 的「至少 64」）。
    static constexpr std::size_t kWindowBits = kSrtpReplayWindowBits;

    /// @brief 清空窗口，回到「未收到任何包」。
    void Reset() noexcept;

    /// @brief 是否已接受过至少一个索引。
    bool initialized() const noexcept { return initialized_; }

    /// @brief 窗口右端（最高已接受索引）；未初始化时为 0。
    std::uint64_t highest_index() const noexcept { return highest_; }

    /**
     * @brief 判断索引是否可接受（不修改窗口）。
     * @param index [in] 48 位 SRTP 索引（`MakeSrtpIndex` 的结果）。
     * @return true = 应接受（窗口前方，或窗口内未收到）；false = 重放或过旧。
     */
    bool WouldAccept(std::uint64_t index) const noexcept;

    /**
     * @brief 判定并记录索引。
     * @param index [in] 已认证包的索引。
     * @return true = 首次收到并已记录；false = 重放/过旧，窗口不变。
     */
    bool Accept(std::uint64_t index) noexcept;

  private:
    std::uint64_t highest_{0};   ///< 最高已接受索引。
    std::uint64_t bitmap_{0};    ///< bit 0 = highest，bit k = highest-k。
    bool initialized_{false};    ///< 是否已接受过索引。
};

// ---------------------------------------------------------------------------
// SrtpSession
// ---------------------------------------------------------------------------

/// @brief `SetKeyingMaterial` 的密钥方向。
enum class SrtpKeyDirection : std::uint8_t {
    kSend = 0,     ///< 本端发送方向：DTLS client 用 client_write_*，server 用 server_write_*。
    kReceive = 1,  ///< 本端接收方向：DTLS client 用 server_write_*，server 用 client_write_*。
};

/**
 * @brief 一个方向上的 SRTP 保护会话（RFC 3711 AES-CM + HMAC-SHA1）。
 *
 * @details 生命周期：构造 → `SetMasterKey`/`SetKeyingMaterial`/`SetSessionKey`
 *          → 反复 `Protect`/`Unprotect` → 析构（自动清零密钥）。
 *          `Protect`/`Unprotect` 是 const、无状态，同一对象可被多线程并发调用；
 *          `Set*` 不是线程安全的，必须在交给数据线程之前完成。
 */
class SrtpSession {
  public:
    /// @brief 默认构造：profile = `kAesCm128HmacSha1_80`，未安装密钥。
    SrtpSession() noexcept;

    /**
     * @brief 指定 profile 构造；未安装密钥。
     * @param profile [in] 已协商 profile；GCM 与未知值会在 `Set*` 时被拒绝。
     */
    explicit SrtpSession(SrtpProfile profile) noexcept;

    /// @brief 析构时清零 session 密钥。
    ~SrtpSession();

    SrtpSession(const SrtpSession&) = default;
    SrtpSession& operator=(const SrtpSession&) = default;
    SrtpSession(SrtpSession&&) = default;
    SrtpSession& operator=(SrtpSession&&) = default;

    /// @brief 当前 profile。
    SrtpProfile profile() const noexcept { return profile_; }

    /// @brief 当前 profile 的 tag 字节数（10/4；未实现 profile 为 0）。
    std::size_t tag_bytes() const noexcept { return SrtpTagBytes(profile_); }

    /// @brief 是否已安装密钥（未安装时 `Protect`/`Unprotect` 一律失败）。
    bool has_key() const noexcept { return has_key_; }

    /**
     * @brief 从 master key/salt 安装密钥（内部执行 RFC 3711 §4.3 初始派生）。
     *
     * @param master_key [in] 16 字节 master key 借用视图；不可为 `nullptr`。
     * @param master_key_size [in] 必须为 `SrtpMasterKeyBytes(profile_)`。
     * @param master_salt [in] 14 字节 master salt 借用视图；不可为 `nullptr`。
     * @param master_salt_size [in] 必须为 `SrtpMasterSaltBytes(profile_)`。
     * @return true = 密钥已安装；false = profile 未实现或长度违约（旧密钥保持不变）。
     *
     * ## 定位
     * G6 `ExportSrtpKeys` 的直接消费点之一。长度必须与 profile 一致：把 16+14
     * 的 AES-CM 材料喂给 GCM profile 时，这里拒绝而不是截断。
     */
    bool SetMasterKey(const std::uint8_t* master_key, std::size_t master_key_size,
                      const std::uint8_t* master_salt, std::size_t master_salt_size) noexcept;

    /**
     * @brief 按本端 DTLS 角色与方向，从 G6 的四段 material 选一段安装。
     *
     * @param material [in] `ExportSrtpKeys` 的输出；其 `profile` 必须等于
     *        `profile()`（否则返回 false，不做隐式切换）；四段长度必须与 profile 一致。
     * @param is_dtls_client [in] 本端在 DTLS 中是否为 client（由 SDP `a=setup`
     *        协商决定，不是 ICE controlling）。
     * @param direction [in] `kSend` = 本端发送用；`kReceive` = 本端接收用。
     * @return true = 已安装；false = profile 不匹配 / 材料不完整（旧密钥保持不变）。
     *
     * ## 选择规则（RFC 5764 §4.2）
     * client 发送 = client_write_*；client 接收 = server_write_*；
     * server 发送 = server_write_*；server 接收 = client_write_*。
     */
    bool SetKeyingMaterial(const SrtpKeyingMaterial& material, bool is_dtls_client,
                           SrtpKeyDirection direction) noexcept;

    /**
     * @brief 直接安装已派生好的 session 密钥（用于 RFC 附录 B 向量与外部 KDF）。
     * @param keys [in] 三元组；空 key 合法（全零），但调用方必须知道自己在做什么。
     * @return true = 已安装；false = profile 未实现。
     */
    bool SetSessionKey(const SrtpSessionKeys& keys) noexcept;

    /// @brief 清零并标记为未安装密钥。
    void ClearKeys() noexcept;

    /**
     * @brief 保护一个 RTP 包（加密 payload + 追加认证 tag）。
     *
     * @param rtp_packet [in] 完整明文 RTP 包（含 RTP 头与 payload；payload 可含
     *        RTP padding）。借用，返回后不保留。长度必须 ≥ 12。
     * @param roc [in] 该包的 32 位 rollover counter。
     * @param seq [in] 该包的 16 位序号；**必须**与 `rtp_packet` 头中的 seq 一致，
     *        不一致时本函数**返回失败**（不会发出「认证通过但解出垃圾」的包）。
     * @return SRTP 包（= 原 RTP 头 + 密文 payload + 10/4 字节 tag）；失败（含
     *         seq 与头内不一致）返回 **空 vector**（合法输出至少 12+tag 字节）。
     *
     * ## 定位
     * 发送路径的唯一加密点。顺序必须是「先加密后认证」（RFC 3711 §3.1），
     * 反过来会把明文 MAC 放进包里，接收端验不过且泄漏明文摘要。
     *
     * ## 步骤
     * step1. 校验密钥、profile、RTP 头（V=2、CSRC/扩展边界）、参数 seq 与头内
     *        seq 一致，以及 payload 上限；
     * step2. 按 §4.1.1 形成 IV（salt、SSRC、48 位索引）；
     * step3. AES-CM 加密 `[payload_offset, end)`（含 RTP padding）；
     * step4. 对 `header || ciphertext` 做 HMAC-SHA1 并截断 tag，追加到包尾。
     *
     * ## 并发/失败语义
     * const、不修改对象；失败不抛异常、不部分写出（返回空）。
     */
    std::vector<std::uint8_t> Protect(const std::vector<std::uint8_t>& rtp_packet,
                                      std::uint32_t roc, std::uint16_t seq) const;

    /**
     * @brief 解保护一个 SRTP 包（**先验 tag，再解密**）。
     *
     * @param packet [in] 完整 SRTP 包（RTP 头 + 密文 payload + tag）。借用。
     * @param roc [in] 该包的 32 位 rollover counter（由 `SrtpRocState` 推断）。
     * @return 成功时返回明文 RTP 包；认证失败 / 结构非法 / 密钥未安装时返回
     *         `std::nullopt`。**认证失败时绝不返回部分解密结果**。
     *
     * ## 定位
     * 接收路径的唯一解密点，也是防篡改的唯一关口。实现必须在解密前完成
     * 常量时间 tag 比较：先解密再比较会把明文交给攻击者可控的 oracle。
     *
     * ## 步骤
     * step1. 校验密钥、RTP 头（**不读 padding**：padding 已被加密，读它会误判）；
     * step2. 定位 tag（包尾 10/4 字节）并计算 `HMAC(k_a, 包去掉 tag)`；
     * step3. 常量时间比较，不等则返回 `nullopt`；
     * step4. 用同一 IV 解密 payload，返回明文包。
     *
     * ## 并发/失败语义
     * const、不修改对象；不做重放判定（见 `SrtpReplayWindow`）。
     */
    std::optional<std::vector<std::uint8_t>> Unprotect(const std::vector<std::uint8_t>& packet,
                                                       std::uint32_t roc) const;

    /**
     * @brief `Protect` 的指针/输出参数版本（零拷贝调用方使用）。
     * @param rtp_packet [in] 明文 RTP 包；不可为 `nullptr`。
     * @param bytes [in] 包字节数。
     * @param roc [in] ROC。
     * @param seq [in] 序号；必须等于 `rtp_packet` 头内 seq，否则返回 false。
     * @param out [out] 成功时替换为 SRTP 包；失败时**保持原值**，不可为 `nullptr`。
     * @return true = 成功；false = 参数/结构/长度错误，或 seq 与头内 seq 不一致。
     */
    bool Protect(const std::uint8_t* rtp_packet, std::size_t bytes, std::uint32_t roc,
                 std::uint16_t seq, std::vector<std::uint8_t>* out) const;

    /**
     * @brief 批量 Protect：一次 AES-128 key schedule + 连续输出缓冲，语义与逐包
     *        `Protect` 逐字节一致。
     *
     * @param rtp_packets [in] `count` 个明文 RTP 包指针（借用，解引用前校验空）。
     * @param sizes [in] 每包字节数。
     * @param rocs [in] 每包 ROC。
     * @param seqs [in] 每包序号；必须等于对应包 RTP 头内 seq。
     * @param count [in] 包数；0 视为失败（无意义调用）。
     * @param out [out] 成功时**替换**为所有 SRTP 包首尾相接；失败时保持原值。
     * @param out_sizes [out] 成功时替换为每包输出字节数（输入 + tag）；失败时保持原值。
     * @return true = 全部成功；任一包校验失败则整批失败且不写出。
     *
     * @details 为什么需要批量：逐包 `Protect` 每包都展开一次 176 字节 key schedule，
     *          并单独分配输出 vector；批量路径把这两项成本摊到 `count` 个包上。
     *          加密/认证算法与逐包路径完全相同（AES-CM 同 IV、HMAC-SHA1 同覆盖范围），
     *          因此输出可直接与逐包结果逐字节对拍。
     */
    bool ProtectBatch(const std::uint8_t* const* rtp_packets, const std::size_t* sizes,
                      const std::uint32_t* rocs, const std::uint16_t* seqs, std::size_t count,
                      std::vector<std::uint8_t>* out,
                      std::vector<std::size_t>* out_sizes) const;

    /**
     * @brief `Unprotect` 的指针/输出参数版本；失败时 `out` 保持原值。
     * @param packet [in] SRTP 包；不可为 `nullptr`。
     * @param bytes [in] 包字节数。
     * @param roc [in] ROC。
     * @param out [out] 成功时替换为明文 RTP 包；失败时保持原值。
     * @return true = 认证通过并已解密；false = 认证失败/结构非法。
     */
    bool Unprotect(const std::uint8_t* packet, std::size_t bytes, std::uint32_t roc,
                   std::vector<std::uint8_t>* out) const;

  private:
    SrtpProfile profile_{SrtpProtectionProfile::kAes128CmHmacSha1_80};  ///< 协商 profile。
    SrtpSessionKeys keys_{};                                           ///< session 密钥。
    bool has_key_{false};                                              ///< 是否已安装。
};

/**
 * @brief 带 ROC 推断与重放窗口的 SRTP 接收器（接收路径的安全入口）。
 *
 * @details 裸 `SrtpSession::Unprotect` 是无状态解密，**不防重放**。本类在认证
 *          之后接上 `SrtpRocState`（序号 → 48 位索引）与 `SrtpReplayWindow`
 *          （64 位滑动窗口）：同一包第二次到达返回 `nullopt`，过旧包同样拒绝。
 *          生产接收路径应使用本类，而不是自己拼 `Unprotect` + 窗口。
 *
 *          状态机顺序（重要）：**先认证解密，再占窗口，最后推进 ROC**。
 *          认证失败不污染任何状态；被窗口拒绝的包不推进 ROC。
 *
 * 线程模型：有状态，单接收线程独占；`Unprotect` 不可与 `SetSession`/`Reset` 并发。
 */
class SrtpReceiver {
  public:
    /// @brief 未安装密钥的空接收器。
    SrtpReceiver() noexcept = default;

    /// @brief 接管一个已配置密钥的 session（拷贝构造，调用方仍可继续用原对象）。
    explicit SrtpReceiver(SrtpSession session);

    ~SrtpReceiver() = default;

    SrtpReceiver(const SrtpReceiver&) = delete;
    SrtpReceiver& operator=(const SrtpReceiver&) = delete;
    SrtpReceiver(SrtpReceiver&&) = delete;
    SrtpReceiver& operator=(SrtpReceiver&&) = delete;

    /// @brief 安装/替换密钥；同时清空 ROC 与重放窗口（新密钥视为新流）。
    void SetSession(SrtpSession session);

    /// @brief 清空 ROC 与重放窗口（保留密钥）；用于流重建/SSRC 切换。
    void Reset() noexcept;

    /// @brief 密钥是否已安装。
    bool has_key() const noexcept { return session_.has_key(); }

    /**
     * @brief 认证、解密并做重放判定。
     * @param packet [in] 完整 SRTP 包（RTP 头 + 密文 + tag）。
     * @return 明文 RTP 包；结构非法/认证失败/重放/过旧时返回 `nullopt`。
     * @note 返回值不区分「认证失败」与「重放」——两者都不应交付上层；需要
     *       分别计数时由调用方在读 `replay_window().highest_index()` 前后对比。
     */
    std::optional<std::vector<std::uint8_t>> Unprotect(const std::vector<std::uint8_t>& packet);

    /// @brief 只读 ROC 状态（诊断/测试用）。
    const SrtpRocState& roc_state() const noexcept { return roc_; }

    /// @brief 只读重放窗口（诊断/测试用）。
    const SrtpReplayWindow& replay_window() const noexcept { return window_; }

  private:
    SrtpSession session_;
    SrtpRocState roc_;
    SrtpReplayWindow window_;
};

}  // namespace go2cpp::media
