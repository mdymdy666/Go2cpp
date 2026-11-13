/**
 * @file srtcp.hpp
 * @brief SRTCP 包保护（RFC 3711 §3.4）：`E` 标志 + 31 位 SRTCP index +
 *        HMAC-SHA1-80/32 认证，密钥从 G8 的同一套 master key/salt 按
 *        RFC 3711 §4.3.1 的 SRTCP label（0x03/0x04/0x05）派生。
 *
 * ## 为什么存在
 * G8（`srtp.hpp`）只实现了 SRTP（RTP 载荷）的包保护，文件头明确写着
 * 「不实现 SRTCP……RTCP 复合包本身还不存在」。G7 现在有了 RTCP 复合包
 * （`rtcp_packet.hpp`），但没有保护它的路径：WebRTC 的 RTCP 必须在 DTLS-SRTP
 * 之后用 SRTCP 保护（RFC 5764 §5.1.2），否则对端会把明文 RTCP 丢弃。
 *
 * ## 与 G8 的复用关系
 * - **master key/salt 完全相同**：SRTCP 与 SRTP 共用 DTLS 导出的
 *   `client_write_master_key/salt` 或 `server_write_master_key/salt`；差别只在
 *   KDF label（RFC 3711 §4.3.1：0x03=SRTCP 加密键、0x04=认证键、0x05=盐）。
 *   本文件用 `DeriveSrtcpSessionKeys` 做这一步，并复用 G8 的公开原语：
 *   `SrtpAes128EncryptBlock`（AES-128 单块，用于 AES-CM PRF/CTR）与
 *   `SrtpHmacSha1`（HMAC-SHA1，截断 80/32 位）。
 * - **profile 校验/长度**复用 `SrtpProfile`、`SrtpTagBytes`、`SrtpMasterKeyBytes`、
 *   `SrtpMasterSaltBytes`、`SrtpKeyingMaterial`、`SrtpKeyDirection`，不另建枚举。
 * - 本文件**不修改** `srtp.hpp/srtp.cpp`，避免与 G8 的文件所有权冲突。
 *
 * ## SRTCP 线格式（RFC 3711 §3.4）
 * ```text
 * +-------------------------------+-------------------------------+
 * | RTCP 包（前 8 字节明文）        | E | SRTCP index (31 bit)      |
 * | 第 8 字节起加密（E=1）          | （4 字节，含 E 位）            |
 * +-------------------------------+-------------------------------+
 * | HMAC-SHA1 截断（10 或 4 字节）                                 |
 * +---------------------------------------------------------------+
 * ```
 * - 加密范围：RTCP 包的第 8 字节起（RTCP 头 4B + sender SSRC 4B 保持明文）；
 * - IV：`IV = (k_s * 2^16) XOR (0 * 2^64) XOR (i * 2^16)`，SRTCP 没有 SSRC，
 *   所以 SSRC 项为 0；`i` 是 31 位 SRTCP index；
 * - 认证覆盖 `RTCP || E||index`（不含 tag 自身，MKI 不参与）；
 * - `E=0` 表示该包未加密（但仍认证），接收端必须能把它当明文 RTCP 解析。
 *
 * ## 本轮边界（如实）
 * - 只支持 `SRTP_AES128_CM_HMAC_SHA1_80/32`；AEAD（GCM）profile 返回
 *   `kUnsupportedProfile`，**不**静默按 AES-CM 处理。
 * - 不做 SRTCP 重放窗口（31 位 index 的重放判定由调用方或 G8 的
 *   `SrtpReplayWindow` 按需组合；本类只做密码学与线格式）。
 * - 不做 SRTCP 的发送间隔/批量策略（由 `NackScheduler`/transport 决定）。
 * - 支持单块与复合 RTCP：加密前只校验第一块的 `length` 不超过总长
 *   （复合包后续块由 `rtcp_packet.hpp` 校验），不要求第一块等于整包长。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "go2cpp/media/srtp.hpp"

namespace go2cpp::media {

/// @brief SRTCP trailer 的字节数：`E`（1 bit）+ index（31 bit）。
inline constexpr std::size_t kSrtcpTrailerBytes = 4;

/// @brief SRTCP index 的最大值（31 位，`E` 占最高位）。
inline constexpr std::uint32_t kSrtcpMaxIndex = 0x7FFFFFFFU;

/// @brief 不加密的 RTCP 前缀字节数（RTCP 头 4B + sender SSRC 4B）。
inline constexpr std::size_t kSrtcpPlainPrefixBytes = 8;

/// @brief 单个 SRTCP index 的字节数（与 trailer 相同，便于阅读调用点）。
inline constexpr std::size_t kSrtcpIndexBytes = 4;

/**
 * @brief 一个方向的 SRTCP session 密钥三元组（label 0x03/0x05/0x04）。
 *
 * @details 与 `SrtpSessionKeys` 字段布局相同，但**值不同**：同一 master key
 *          下，SRTCP 的 `cipher_key` 不等于 SRTP 的 `cipher_key`。不要混用。
 */
struct SrtcpSessionKeys {
    std::array<std::uint8_t, kSrtpSessionCipherKeyBytes> cipher_key{};  ///< k_e（label 0x03）。
    std::array<std::uint8_t, kSrtpSessionSaltBytes> cipher_salt{};      ///< k_s（label 0x05）。
    std::array<std::uint8_t, kSrtpAuthKeyBytes> auth_key{};            ///< k_a（label 0x04）。

    /// @brief 清零三元组；换密钥/销毁前调用。
    void Clear() noexcept;
};

/// @brief SRTCP KDF 的状态码（与 G8 的 `SrtpKdfStatus` 语义对齐）。
enum class SrtcpKdfStatus : std::uint8_t {
    kOk = 0,                 ///< 成功，`out` 已写满。
    kInvalidArgument = 1,    ///< 指针/长度违约（调用方 bug）。
    kUnsupportedProfile = 2, ///< profile 不是 AES-CM + HMAC-SHA1 的两种之一。
};

/// @brief 状态名（小写下划线），只用于日志/测试断言。
const char* SrtcpKdfStatusName(SrtcpKdfStatus status) noexcept;

/**
 * @brief 按 RFC 3711 §4.3.1 从 master key/salt 派生 SRTCP 的 session 密钥。
 *
 * @param profile [in] 已协商 profile；只接受 `_80` / `_32`。
 * @param master_key [in] master key 借用视图；长度必须等于
 *        `SrtpMasterKeyBytes(profile)`（AES-CM 为 16）；不可为 nullptr。
 * @param master_key_size [in] master key 字节数；不匹配即 `kInvalidArgument`。
 * @param master_salt [in] master salt 借用视图；长度必须等于
 *        `SrtpMasterSaltBytes(profile)`（AES-CM 为 14）；不可为 nullptr。
 * @param master_salt_size [in] master salt 字节数。
 * @param out [out] 成功时写入三元组；失败时**保持原值**，不可为 nullptr。
 *
 * @return
 * - `kOk`：三个字段已写满，可直接交给 `SrtcpSession::SetSessionKey`；
 * - `kInvalidArgument`：指针/长度违约——调用方**必须**修正调用，不要重试；
 * - `kUnsupportedProfile`：profile 未实现——调用方**必须**回到 profile 协商。
 *
 * ## 定位
 * SRTCP 密钥的唯一派生点。label 写错（例如沿用 SRTP 的 0x00/0x01/0x02）不会
 * 报错，只会让对端 SRTCP 全部认证失败——现象与「RTCP 丢包」相同，极难定位。
 * 因此测试必须断言「同一 master 下 SRTCP key != SRTP key」并且两端互通。
 *
 * ## 步骤
 * step1. 校验 profile、master key/salt 长度；
 * step2. 组装 `x = master_salt XOR (label || 0^48)`（SRTCP 的 `r` 固定为 0：
 *        RFC 3711 的 `key_derivation_rate` 默认不刷新，本轮不实现 KDR）；
 * step3. 用 `PRF_n(k_master, x)` = AES-CM(计数器 0,1,...) 依次派生
 *        `k_e`(16B，label 0x03) / `k_a`(20B，label 0x04) / `k_s`(14B，label 0x05)；
 * step4. 全部成功后才覆盖 `out`。
 *
 * ## 并发/失败语义
 * - 纯函数、无共享状态，任意线程可并发调用；
 * - 失败时 `out` 不被修改；不变量：相同输入逐字节相同。
 */
SrtcpKdfStatus DeriveSrtcpSessionKeys(SrtpProfile profile, const std::uint8_t* master_key,
                                      std::size_t master_key_size,
                                      const std::uint8_t* master_salt,
                                      std::size_t master_salt_size, SrtcpSessionKeys* out);

/**
 * @brief 一个方向的 SRTCP 保护会话（RFC 3711 §3.4，AES-CM + HMAC-SHA1）。
 *
 * @details 生命周期与 `SrtpSession` 对齐：构造 → `SetMasterKey` /
 *          `SetKeyingMaterial` / `SetSessionKey` → 反复 `Protect`/`Unprotect`。
 *          `Protect`/`Unprotect` 是 const、无状态（内部只读密钥），同一对象可被
 *          多线程并发调用；`Set*` 不是线程安全的，必须在交给数据线程前完成。
 *
 *          与 `SrtpSession` 的关系：**不是**它的子类（避免改动 G8 头文件），
 *          但输入材料与选段规则相同；`SetKeyingMaterial` 直接接受 G6
 *          `ExportSrtpKeys` 的输出，按 DTLS 角色 + 方向选同一段 master key/salt。
 */
class SrtcpSession {
  public:
    /// @brief 默认构造：profile = `kAesCm128HmacSha1_80`，未安装密钥。
    SrtcpSession() noexcept;

    /**
     * @brief 指定 profile 构造；未安装密钥。
     * @param profile [in] 已协商 profile；GCM/未知值会在 `Set*` 时被拒绝。
     */
    explicit SrtcpSession(SrtpProfile profile) noexcept;

    /// @brief 析构时清零 session 密钥。
    ~SrtcpSession();

    SrtcpSession(const SrtcpSession&) = default;
    SrtcpSession& operator=(const SrtcpSession&) = default;
    SrtcpSession(SrtcpSession&&) = default;
    SrtcpSession& operator=(SrtcpSession&&) = default;

    /// @brief 当前 profile。
    SrtpProfile profile() const noexcept { return profile_; }

    /// @brief 当前 profile 的 tag 字节数（10/4；未实现 profile 为 0）。
    std::size_t tag_bytes() const noexcept { return SrtpTagBytes(profile_); }

    /// @brief 是否已安装密钥（未安装时 `Protect`/`Unprotect` 一律失败）。
    bool has_key() const noexcept { return has_key_; }

    /**
     * @brief 从 master key/salt 安装密钥（内部执行 SRTCP KDF，label 0x03/0x04/0x05）。
     *
     * @param master_key [in] 16 字节 master key 借用视图；不可为 nullptr。
     * @param master_key_size [in] 必须为 `SrtpMasterKeyBytes(profile_)`。
     * @param master_salt [in] 14 字节 master salt 借用视图；不可为 nullptr。
     * @param master_salt_size [in] 必须为 `SrtpMasterSaltBytes(profile_)`。
     * @return true = 密钥已安装；false = profile 未实现或长度违约（旧密钥不变）。
     */
    bool SetMasterKey(const std::uint8_t* master_key, std::size_t master_key_size,
                      const std::uint8_t* master_salt, std::size_t master_salt_size) noexcept;

    /**
     * @brief 按本端 DTLS 角色与方向，从 G6 的四段 material 选一段安装 SRTCP。
     *
     * @param material [in] `ExportSrtpKeys` 的输出；其 `profile` 必须等于
     *        `profile()`（否则 false，不做隐式切换）。
     * @param is_dtls_client [in] 本端在 DTLS 中是否为 client（由 SDP `a=setup`
     *        决定，不是 ICE controlling）。
     * @param direction [in] `kSend` = 本端发送用；`kReceive` = 本端接收用。
     * @return true = 已安装；false = profile 不匹配 / 材料长度不合 profile
     *         （旧密钥保持不变）。
     *
     * ## 步骤
     * step1. 校验 material.profile 与四段长度；
     * step2. 按 RFC 5764 §4.2 选段：client 发送 = client_write、client 接收 =
     *        server_write、server 发送 = server_write、server 接收 = client_write；
     * step3. 调 `DeriveSrtcpSessionKeys`（label 与 SRTP 不同，**不能**复用 SRTP 的
     *        session key）。
     */
    bool SetKeyingMaterial(const SrtpKeyingMaterial& material, bool is_dtls_client,
                           SrtpKeyDirection direction) noexcept;

    /**
     * @brief 直接安装已派生好的 SRTCP session 密钥（测试/RFC 向量用）。
     * @param keys [in] 三元组；不可为 nullptr。
     * @return true = 已安装；false = profile 未实现。
     */
    bool SetSessionKey(const SrtcpSessionKeys& keys) noexcept;

    /// @brief 清零并标记为未安装密钥。
    void ClearKeys() noexcept;

    /**
     * @brief 保护一个 RTCP 包：加密（可选）+ 追加 `E|index` 与认证 tag。
     *
     * @param rtcp_packet [in] 明文 RTCP 包（单块或复合包）；长度必须 ≥ 8、
     *        是 4 的倍数、V=2，且第一块的 `length` 不超过总长。借用。
     * @param index [in] 本包的 31 位 SRTCP index；`> kSrtcpMaxIndex` 视为非法。
     *        调用方负责递增（SRTCP index 是每方向独立的计数）。
     * @param encrypt [in] true = E=1（加密第 8 字节起）；false = E=0（明文，
     *        但仍认证）。默认 true。
     *
     * @return 线格式字节 = `RTCP || (E|index) || tag`；失败返回**空 vector**
     *         （合法输出至少 8+4+4 字节，空值无歧义）。调用方**必须**检查。
     *
     * ## 定位
     * 发送方向的唯一保护点（`Unprotect` 是唯一解保护点）。先加密后认证的顺序
     * 与 SRTP 一致（RFC 3711 §3.1）；反了会认证明文并把密文泄漏给对端。
     *
     * ## 步骤
     * step1. 校验密钥/profile/index/RTCP 结构（≥8、4 字节对齐、V=2、首块长度）；
     * step2. 拷贝 RTCP 包，E=1 时用 SRTCP IV 对 `[8, bytes)` 做 AES-CM；
     * step3. 追加 4 字节 trailer（`E<<31 | index`）；
     * step4. 对 `RTCP || trailer` 做 HMAC-SHA1 并截断 tag，追加到包尾。
     *
     * ## 并发/失败语义
     * - const、不修改对象；失败不抛异常、不部分写出（返回空）；
     * - 不变量：返回非空时 `size == rtcp_packet.size() + 4 + tag_bytes()`，
     *   且 trailer 的 index 与入参一致。
     */
    std::vector<std::uint8_t> Protect(const std::vector<std::uint8_t>& rtcp_packet,
                                      std::uint32_t index, bool encrypt = true) const;

    /**
     * @brief `Protect` 的指针/输出参数版本（零拷贝调用方使用）。
     * @param rtcp_packet [in] 明文 RTCP 包；不可为 nullptr。
     * @param bytes [in] 包字节数。
     * @param index [in] 31 位 SRTCP index。
     * @param encrypt [in] true = E=1 加密；false = E=0 明文。
     * @param out [out] 成功时替换为 SRTCP 包；失败时**保持原值**，不可为 nullptr。
     * @return true = 成功；false = 参数/结构/长度错误。
     */
    bool Protect(const std::uint8_t* rtcp_packet, std::size_t bytes, std::uint32_t index,
                 bool encrypt, std::vector<std::uint8_t>* out) const;

    /**
     * @brief 解保护一个 SRTCP 包（**先验 tag，再解密**）。
     *
     * @param packet [in] 完整 SRTCP 包（`RTCP || E|index || tag`）。借用。
     * @param bytes [in] 包字节数；必须 ≥ 8 + 4 + tag 且是 4 的倍数。
     * @param rtcp_packet [out] 成功时写入明文 RTCP 包（E=0 时与输入 RTCP 部分
     *        逐字节相同）；失败时**保持原值**。不可为 nullptr。
     * @param index [out] 可选。成功时写入 trailer 里的 31 位 index；失败不改。
     * @param encrypted [out] 可选。成功时写入 E 位（true = 该包原本加密）。
     *
     * @return
     * - true：tag 校验通过，`rtcp_packet` 已写入；`encrypted=false` 表示 E=0；
     * - false：认证失败 / 结构非法 / 密钥未安装 / 解密后 RTCP 头非法。
     *   调用方**必须**丢弃该包，绝不使用部分结果。
     *
     * ## 定位
     * 接收方向的唯一解保护点，也是防篡改关口。必须先做常量时间 tag 比较再解密
     * （与 G8 的 `SrtpSession::Unprotect` 相同），否则会把明文交给 oracle。
     *
     * ## 步骤
     * step1. 校验密钥/长度/4 字节对齐，读 trailer 的 E 与 index；
     * step2. 对 `packet[0, bytes - tag)` 做 HMAC-SHA1，常量时间比较；
     * step3. 认证通过后：E=1 → 解密 `[8, bytes - tag - 4)`；E=0 → 直接拷贝明文；
     * step4. 校验还原出的 RTCP 头（V=2、首块 length ≤ 明文长度）；
     * step5. 成功才写 `rtcp_packet`/`index`/`encrypted`。
     *
     * ## 并发/失败语义
     * - const、不修改对象；不做重放判定（见文件头「边界」）；
     * - 失败不抛异常、不部分写出；
     * - 不变量：返回 true 时 `rtcp_packet->size() == bytes - 4 - tag_bytes()`。
     */
    bool Unprotect(const std::uint8_t* packet, std::size_t bytes,
                   std::vector<std::uint8_t>* rtcp_packet, std::uint32_t* index = nullptr,
                   bool* encrypted = nullptr) const;

    /// @brief `Unprotect` 的 vector 入参版本；语义与指针版完全一致。
    bool Unprotect(const std::vector<std::uint8_t>& packet,
                   std::vector<std::uint8_t>* rtcp_packet, std::uint32_t* index = nullptr,
                   bool* encrypted = nullptr) const;

    /**
     * @brief 只读取 SRTCP trailer 的 `E` 与 index，**不认证**。
     *
     * @param packet [in] SRTCP 包借用视图；不可为 nullptr。
     * @param bytes [in] 包字节数；至少 4 + tag。
     * @param index [out] trailer 的 31 位 index；成功时写入。
     * @param encrypted [out] trailer 的 E 位；成功时写入。
     * @return true = 成功；false = 长度/密钥/profile 非法。
     *
     * @warning 这是**未认证**的元数据，只能用于日志/统计；任何安全判定都必须
     *          走 `Unprotect`。攻击者可随意伪造该字段。
     */
    bool PeekIndex(const std::uint8_t* packet, std::size_t bytes, std::uint32_t* index,
                   bool* encrypted) const noexcept;

  private:
    SrtpProfile profile_{kAesCm128HmacSha1_80};  ///< 协商 profile。
    SrtcpSessionKeys keys_{};                    ///< session 密钥（label 0x03/0x04/0x05）。
    bool has_key_{false};                        ///< 是否已安装。
};

}  // namespace go2cpp::media
