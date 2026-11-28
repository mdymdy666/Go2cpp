/**
 * @file dtls_transport.hpp
 * @brief DTLS 传输：握手状态机、`DtlsTransport` 抽象、libssl 后端与 null 后端。
 *
 * ## 为什么存在
 * 用 OpenSSL `DTLS_client_method()/DTLS_server_method()` 完成真实 DTLS 1.2
 * 握手，再用 `SSL_export_keying_material("EXTRACTOR-dtls_srtp")` 导出 SRTP
 * 密钥。公开接口（`Start/Step/Receive/Send/ExportKeyingMaterial`）保持不变，
 * 后端由 `CreateDtlsTransport()` 在运行期/编译期选择：
 *
 * - `DtlsState`：`kNew → kConnecting → kConnected | kFailed` 四态；
 * - `DtlsTransport`：非阻塞握手/收发的纯虚接口，调用方（SRTP 安装点、
 *   ICE/传输层）只依赖这个接口；
 * - `NullDtlsTransport`：没有 libssl 时的实现，所有操作返回
 *   `kPlatformUnsupported`，**绝不静默成功**；
 * - `OpenSslDtlsTransport`（`src/media/dtls_openssl.cpp`，不导出到公开头）：
 *   libssl 后端，基于 memory BIO 驱动，调用方用 `DrainOutgoing()` 取走待发送
 *   的 DTLS 记录、用 `Receive()` 投递收到的数据报。
 *
 * ## 数据面模型
 * DTLS 只承载握手（以及 keepalive），**媒体永远不走 DTLS record**：
 * 握手完成后用 `ExportKeyingMaterial(kDtlsSrtpExporterLabel, 60)` 取
 * RFC 5764 §4.2 的 key/salt，再交给 `SrtpSession`（RFC 5764 §5.1）。
 *
 * ## 凭据
 * 两种模式二选一（`DtlsConfig::psk` / `DtlsConfig::certificate`）：
 * - **PSK**：`SSL_CTX_set_psk_client_callback` / `psk_server_callback`，
 *   cipher suite 固定 `PSK-AES128-GCM-SHA256`（DTLS 1.2）；
 * - **证书**：调用方提供证书链 + 私钥 PEM（测试内生成自签 EC P-256）；
 *   后端用 `SSL_CTX_use_certificate` / `use_PrivateKey` 装载，握手后按
 *   RFC 8122 计算对端证书 SHA-256 指纹并与 `remote_fingerprint` 比对。
 *
 * **已知缺口（如实）**：G2 的 `DtlsIdentity` 只有证书 DER 与指纹，私钥仍封装
 * 在其进程内 `IdentityState` 里；本后端不读 `local_identity`（拿不到私钥），
 * 生产接入需要 G2 再暴露 PEM/`EVP_PKEY*`，或由调用方把同一份证书+私钥以
 * `DtlsCertificateCredentials` 传入。`local_identity` 字段保留语义不变。
 *
 * ## 本轮边界
 * - 只支持 **DTLS 1.2**（`Dtlsv1_2`）；DTLS 1.3 的 exporter/HKDF 路径未实现；
 * - 不实现 cookie 交换（`DTLSv1_listen` 需要 dgram BIO；本后端用
 *   `SSL_accept` 直接接受 ClientHello，适合已通过 ICE 打通的点对点连接）；
 * - 指纹校验在握手完成后进行；`remote_fingerprint` 为空**必须**失败
 *   （`kFingerprintMismatch`），不允许「没指纹就放行」。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "go2cpp/media/dtls_srtp.hpp"

namespace go2cpp::media {

/// @brief G2 的 DTLS 身份（定义在 `signaling.hpp`）；此处只前向声明。
struct DtlsIdentity;

// ---------------------------------------------------------------------------
// 状态与错误
// ---------------------------------------------------------------------------

/// @brief 本端在 DTLS 握手中的角色；由 SDP `a=setup` 协商结果决定。
enum class DtlsRole : std::uint8_t {
    kClient = 0,  ///< `a=setup:active`：主动发 ClientHello。
    kServer = 1,  ///< `a=setup:passive`：等待 ClientHello。
};

/// @brief DTLS 关联状态（单向迁移，不回到 kNew）。
enum class DtlsState : std::uint8_t {
    kNew = 0,         ///< 尚未 Start（或 Start 因平台不支持被拒，见 Null 实现）。
    kConnecting = 1,  ///< Start 已被接受，握手进行中（需要调用方驱动 Step/Receive）。
    kConnected = 2,   ///< 握手完成，可以导出 SRTP 密钥、收发 SRTP 包。
    kFailed = 3,      ///< 握手失败（超时/证书/指纹/协议错误），关联不可再用。
};

/// @brief `DtlsTransport` 操作的返回状态。
enum class DtlsStatus : std::uint8_t {
    kOk = 0,                 ///< 操作成功。
    kInvalidArgument = 1,    ///< 参数/配置违约（调用方 bug）。
    kPlatformUnsupported = 2,///< 当前构建没有 DTLS 后端（GO2CPP_WITH_TLS=OFF）。
    kWrongState = 3,         ///< 当前状态不允许该操作（例如未连接就导出密钥）。
    kHandshakeFailed = 4,    ///< 握手协议失败（对端 alert/超时/解码错误）。
    kFingerprintMismatch = 5,///< 对端证书指纹与 SDP `a=fingerprint` 不一致。
    kNotConnected = 6,       ///< 尚未完成握手。
    kBufferTooSmall = 7,     ///< 输出缓冲不足（导出密钥时）。
};

/// @brief `DtlsState` 的稳定短名（日志/测试用）；未知值返回 `"unknown"`。
const char* DtlsStateName(DtlsState state) noexcept;

/// @brief `DtlsStatus` 的稳定短名（日志/测试用）；未知值返回 `"unknown"`。
const char* DtlsStatusName(DtlsStatus status) noexcept;

/// @brief `DtlsRole` 的稳定短名（日志/测试用）；未知值返回 `"unknown"`。
const char* DtlsRoleName(DtlsRole role) noexcept;

// ---------------------------------------------------------------------------
// 配置
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// 凭据
// ---------------------------------------------------------------------------

/**
 * @brief DTLS-PSK 凭据（RFC 4279 / RFC 5489 的 PSK 模式）。
 *
 * @details 两端必须预共享同一份 `key` 且 `identity` 一致：
 *          - client 把 `identity` 发给 server；
 *          - server 的 PSK 回调只对**完全相同**的 identity 返回 `key`
 *            （点对点 WebRTC 场景不需要多用户 PSK 表；identity 不匹配时
 *            返回 0，OpenSSL 发 `handshake_failure`，不会把密钥交给
 *            任意 identity）。
 *
 *          `key` 为空表示未配置，`ValidateDtlsConfig()` 会拒绝。密钥是**借用**
 *          视图：`Start()` 返回前复制，调用方可以随后销毁。
 */
struct DtlsPskCredentials {
    std::string identity;           ///< 客户端 PSK identity（任意非空 ASCII 串）。
    std::vector<std::uint8_t> key;  ///< 预共享密钥原始字节；不可为空。
};

/**
 * @brief X.509 证书模式凭据（自签或 CA 签发）。
 *
 * @details 证书与私钥都是 PEM 文本（以 NUL 结尾的 C 串也接受，后端按 size 读）。
 *          测试内生成自签 EC P-256 证书；生产由 G2 提供（见文件头「已知缺口」）。
 *          后端以 `SSL_VERIFY_NONE` 运行——对端证书的信任不靠 CA 链，而靠
 *          SDP `a=fingerprint` 的逐字节比对（RFC 8122 / RFC 5763）。
 */
struct DtlsCertificateCredentials {
    std::string certificate_pem;  ///< 证书链 PEM（至少一张证书）。
    std::string private_key_pem;  ///< 私钥 PEM（PKCS#8 / PKCS#1 / EC 均可）。
};

/**
 * @brief 启动一次 DTLS 关联所需的全部输入。
 *
 * @details 字段全部来自 SDP/G2：
 *          - `role` 由 `a=setup` 协商（G4 的 `NegotiateAnswerSetup`）；
 *          - `remote_fingerprint` 来自对端 `a=fingerprint`，交给 G2 校验；
 *          - `srtp_profiles` 来自 `a=use_srtp`（`ParseUseSrtpAttribute`）或本端
 *            默认列表，顺序即偏好；
 *          - `local_identity` 来自 `GetLocalDtlsIdentity()`；
 *          - `psk` / `certificate` 是本轮新增的**可选**凭据（二选一）。
 */
struct DtlsConfig {
    DtlsRole role = DtlsRole::kClient;
    /// `sha-256 AB:CD:...`。允许为空表示「指纹尚未随 SDP 到达」（early-media
    /// 场景）；真实后端在握手后仍为空时**必须**返回 `kFingerprintMismatch`，
    /// 不能因为「没指纹可比」就放行。
    std::string remote_fingerprint;
    /// 本端支持的 SRTP profile，按偏好降序；空表示未协商，Start 返回
    /// `kInvalidArgument`。
    std::vector<SrtpProtectionProfile> srtp_profiles;
    /// G2 的本端身份；`nullptr` 表示使用 `GetLocalDtlsIdentity()` 的进程内身份。
    /// 借用指针，调用方保证在 `Start()` 返回前有效（当前实现会复制所需 DER）。
    /// **注意**：本后端无法从该结构取得私钥，证书模式请填 `certificate`。
    const DtlsIdentity* local_identity = nullptr;
    /// 可选 PSK 凭据（借用；`Start()` 内复制）。与 `certificate` 互斥。
    const DtlsPskCredentials* psk = nullptr;
    /// 可选证书/私钥 PEM（借用；`Start()` 内复制）。与 `psk` 互斥。
    const DtlsCertificateCredentials* certificate = nullptr;
};

/**
 * @brief 校验 `DtlsConfig` 的字段（纯函数，不做任何 I/O）。
 *
 * @param config [in] 待校验配置；借用，不保留引用。
 *
 * @return
 * - `kOk`：字段合法，可以交给后端；
 * - `kInvalidArgument`：profile 为空/重复/未知、指纹格式非法、或
 *   `local_identity` 非空但证书 DER 为空——调用方**必须**修正配置；
 * - 其余值当前不会返回。
 *
 * ## 定位
 * `Start()` 与测试共用的唯一配置入口。真实后端如果跳过它，会把「空 profile 列表」
 * 当成「对端没要求 SRTP」而继续握手，最终产生一条没有任何包保护的媒体通道。
 *
 * ## 并发/失败语义
 * 只读、无共享状态、任意线程可调用；不抛异常。
 */
DtlsStatus ValidateDtlsConfig(const DtlsConfig& config) noexcept;

// ---------------------------------------------------------------------------
// DtlsTransport 抽象
// ---------------------------------------------------------------------------

/**
 * @brief DTLS 关联的非阻塞抽象。
 *
 * @details 调用方模型（与 libwebrtc 的 `DtlsTransport` 类似，但不复制其线程/
 *          所有权模型）：
 * ```
 *   auto transport = CreateDtlsTransport();
 *   if (transport->Start(config) != kOk) { ... }
 *   // 收到 UDP 数据报 -> transport->Receive(...)
 *   // 定时驱动      -> transport->Step()
 *   // 要发 UDP 数据报 -> transport->Send(...)
 *   while (transport->state() == kConnecting) { ... }
 *   if (transport->state() == kConnected) { transport->ExportKeyingMaterial(...); }
 * ```
 *
 *          所有方法都在调用方线程同步执行，不创建线程、不阻塞等待网络。
 *          实现必须把「握手消息」与「应用数据」分开：应用数据永远不走 DTLS
 *          record，而是握手完成后交给 SRTP（RFC 5764 §5.1）。
 */
class DtlsTransport {
 public:
    virtual ~DtlsTransport() = default;

    /// 禁止拷贝：关联拥有内部状态与（将来）BIO/SSL 句柄。
    DtlsTransport(const DtlsTransport&) = delete;
    DtlsTransport& operator=(const DtlsTransport&) = delete;

    /**
     * @brief 启动握手：校验配置并进入 `kConnecting`（或直接返回不支持）。
     *
     * @param config [in] 配置的借用视图；实现必须在返回前复制所需字段，
     *        返回后调用方可以销毁 `config`。
     * @return
     * - `kOk`：已接受，`state()` 变为 `kConnecting`，调用方开始驱动 Step/Receive；
     * - `kPlatformUnsupported`：当前构建没有后端，`state()` 保持 `kNew`；
     * - `kInvalidArgument`：配置非法，`state()` 保持 `kNew`；
     * - `kWrongState`：已经 Start 过（关联不可重用）。
     */
    virtual DtlsStatus Start(const DtlsConfig& config) = 0;

    /**
     * @brief 推进一次握手（处理定时器/重传/已缓冲的记录）。
     *
     * @return
     * - `kOk`：本次推进没有错误（可能仍在 `kConnecting`，需继续调用）；
     * - `kPlatformUnsupported`：没有后端；
     * - `kHandshakeFailed`：握手失败，`state()` 变为 `kFailed`；
     * - `kWrongState`：尚未 Start，或已经 `kConnected/kFailed`。
     */
    virtual DtlsStatus Step() = 0;

    /// @brief 当前状态；无锁读取，返回值只在调用瞬间有效。
    virtual DtlsState state() const noexcept = 0;

    /**
     * @brief 取握手协商出的 SRTP profile（server 选择、client 接受的那个）。
     *
     * @param profile [out] 成功时写入；失败时保持原值，不可为 `nullptr`。
     * @return `kOk` / `kNotConnected` / `kPlatformUnsupported` / `kInvalidArgument`。
     */
    virtual DtlsStatus NegotiatedSrtpProfile(SrtpProtectionProfile* profile) const noexcept = 0;

    /**
     * @brief 导出 TLS keying material（RFC 5705）；DTLS-SRTP 用
     *        `kDtlsSrtpExporterLabel` + 无 context。
     *
     * @param label [in] exporter label；不可为空。
     * @param context [in] 可选 context；`use_context=false` 时忽略。
     * @param context_size [in] 字节数；`use_context=true` 时 ≤65535。
     * @param use_context [in] 对应 OpenSSL `SSL_export_keying_material` 的
     *        `use_context` 参数；DTLS-SRTP 固定 false。
     * @param out [out] 输出缓冲；`out_size>0` 时不可为 `nullptr`。
     * @param out_size [in] 期望字节数。
     * @return
     * - `kOk`：输出已写满；
     * - `kNotConnected`：握手未完成（调用方**不要**提前导出）；
     * - `kPlatformUnsupported`：没有后端；
     * - `kBufferTooSmall`/`kInvalidArgument`：参数违约。
     */
    virtual DtlsStatus ExportKeyingMaterial(std::string_view label, const std::uint8_t* context,
                                            std::size_t context_size, bool use_context,
                                            std::uint8_t* out, std::size_t out_size) = 0;

    /// @brief 发送一个 DTLS 记录（握手期）或由后端决定；`size==0` 返回
    ///        `kInvalidArgument`。无后端返回 `kPlatformUnsupported`。
    virtual DtlsStatus Send(const std::uint8_t* datagram, std::size_t size) = 0;

    /// @brief 投递一个收到的 UDP 数据报；无后端返回 `kPlatformUnsupported`。
    virtual DtlsStatus Receive(const std::uint8_t* datagram, std::size_t size) = 0;

    /**
     * @brief 取出一条后端已生成、等待调用方发到网络的 DTLS 记录。
     *
     * @details libssl 的 memory BIO 会把握手输出写进内部 BIO；调用方在
     *          `Start()`、`Step()`、`Receive()` 之后**循环**调用本方法，直到
     *          返回 `kWrongState`（队列已空）或 `kBufferTooSmall`（放大缓冲）。
     *          取出的记录就绪后由调用方按 UDP 数据报发送（`SendTo`）。
     *
     *          null 后端（以及没有 libssl 的构建）返回 `kPlatformUnsupported`。
     *          默认实现即 `kPlatformUnsupported`，已有调用方无需实现。
     *
     * @param out [out] 输出缓冲；`capacity>0` 时不可为 `nullptr`。
     * @param capacity [in] 缓冲字节数；小于队首记录时返回 `kBufferTooSmall`
     *        且**不出队**。
     * @param out_size [out] 成功时写入记录字节数；不可为 `nullptr`。
     * @return `kOk`（取到一条）、`kWrongState`（当前没有待发记录）、
     *         `kBufferTooSmall`、`kInvalidArgument`、`kPlatformUnsupported`。
     */
    virtual DtlsStatus DrainOutgoing(std::uint8_t* out, std::size_t capacity,
                                     std::size_t* out_size) {
        (void)out;
        (void)capacity;
        (void)out_size;
        return DtlsStatus::kPlatformUnsupported;
    }

 protected:
    DtlsTransport() = default;
};

// ---------------------------------------------------------------------------
// null 后端（无 OpenSSL 时必须显式失败）
// ---------------------------------------------------------------------------

/**
 * @brief 没有 DTLS 后端时的实现：每个操作都返回 `kPlatformUnsupported`。
 *
 * @details 存在的意义是「让不支持变成可断言的行为」：调用方拿到的是正常的
 *          `DtlsTransport&`，但 `Start()` 明确返回 `kPlatformUnsupported`，
 *          `state()` 永远不是 `kConnected`。这样上层不会因为拿到 `nullptr`
 *          而走另一条未测试的分支，也不会误以为「没报错就是握手成功」。
 *
 *          配置校验仍然生效：非法配置返回 `kInvalidArgument`（而不是把调用方
 *          的 bug 伪装成平台限制）。
 */
class NullDtlsTransport final : public DtlsTransport {
 public:
    NullDtlsTransport() = default;
    ~NullDtlsTransport() override = default;

    /// @brief 启动。
    DtlsStatus Start(const DtlsConfig& config) override;
    /// @brief 推进 DTLS 状态机一步。
    DtlsStatus Step() override;
    /// @brief 返回当前状态。
    DtlsState state() const noexcept override;
    /// @brief 返回协商出的 SRTP profile。
    DtlsStatus NegotiatedSrtpProfile(SrtpProtectionProfile* profile) const noexcept override;
    /// @brief 导出。
    DtlsStatus ExportKeyingMaterial(std::string_view label, const std::uint8_t* context,
                                    std::size_t context_size, bool use_context,
                                    std::uint8_t* out, std::size_t out_size) override;
    /// @brief 发送数据。
    DtlsStatus Send(const std::uint8_t* datagram, std::size_t size) override;
    /// @brief 接收 DTLS 记录。
    DtlsStatus Receive(const std::uint8_t* datagram, std::size_t size) override;
};

/// @brief 当前构建是否包含真实 DTLS 后端（OpenSSL/libssl）。
///
/// @return 构建时找到 OpenSSL 且 `GO2CPP_MEDIA_HAVE_OPENSSL_DTLS=1` 时为
///         `true`（工厂返回 libssl 实现）；否则 `false`（工厂返回 null 实现）。
bool DtlsBackendAvailable() noexcept;

/**
 * @brief 创建 DTLS 传输实例。
 *
 * @return 后端可用时返回 `OpenSslDtlsTransport`；否则返回 `NullDtlsTransport`
 *         （永不为 `nullptr`）。调用方**必须**检查 `Start()` 的返回值，
 *         不能假设创建成功即可握手。
 *
 * ## 并发/失败语义
 * 可在任意线程调用；返回对象只能在创建它的线程使用（当前实现无内部线程）。
 */
std::unique_ptr<DtlsTransport> CreateDtlsTransport();

}  // namespace go2cpp::media
