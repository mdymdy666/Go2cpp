/**
 * @file dtls_transport.hpp
 * @brief DTLS 传输骨架：握手状态机、`DtlsTransport` 抽象与 null 后端。
 *
 * ## 为什么存在
 * G6 的最终形态是用 OpenSSL `DTLS_method()` 在现有 UDP socket 上完成握手，
 * 再用 `SSL_export_keying_material("EXTRACTOR-dtls_srtp")` 导出 SRTP 密钥。
 * 但本机验收构建是 `GO2CPP_WITH_TLS=OFF`（`go2cpp_media` 不能链接 libcrypto），
 * 所以本轮先把**调用方与真实后端之间的缝**定下来：
 *
 * - `DtlsState`：`kNew → kConnecting → kConnected | kFailed` 四态；
 * - `DtlsTransport`：非阻塞握手/收发的纯虚接口，调用方（g8 的 SRTP 安装点、
 *   将来的 ICE/传输层）只依赖这个接口；
 * - `NullDtlsTransport`：没有 TLS 后端时的实现，所有操作返回
 *   `kPlatformUnsupported`，**绝不静默成功**；
 * - `CreateDtlsTransport()`：后端选择点。OpenSSL 可用时返回真实实现，
 *   否则返回 null 实现；调用方不需要条件编译。
 *
 * ## 与 G2 的衔接
 * `DtlsConfig::local_identity` 指向 `signaling.hpp` 里的 `DtlsIdentity`
 * （证书 DER + RFC 8122 指纹，由 `GetLocalDtlsIdentity()` 提供）。这里只前向
 * 声明 `DtlsIdentity`，避免让「DTLS 传输」反向依赖整个 SDP 头文件。
 *
 * **已知缺口（如实）**：G2 目前只暴露证书 DER 与指纹，私钥仍封装在其进程内
 * `IdentityState` 里；真实 OpenSSL 后端需要 G2 再暴露一个不透明私钥句柄
 * （`EVP_PKEY*` 或等价物）。本轮不改 `signaling.cpp`，因此真实握手未接入。
 *
 * ## 本轮边界
 * - **没有** ClientHello/ServerHello、cookie、分片/重传、epoch、证书校验；
 * - **没有** OpenSSL/libssl 依赖（`DtlsBackendAvailable()` 恒为 false）；
 * - 远端指纹的**比对**仍由 G2 的 `VerifyFingerprint()` 完成；本文件的
 *   `DtlsConfig` 只做格式校验，真实后端必须在握手后调用 G2 校验并据此返回
 *   `kFingerprintMismatch`。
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

/**
 * @brief 启动一次 DTLS 关联所需的全部输入。
 *
 * @details 字段全部来自 SDP/G2：
 *          - `role` 由 `a=setup` 协商（G4 的 `NegotiateAnswerSetup`）；
 *          - `remote_fingerprint` 来自对端 `a=fingerprint`，交给 G2 校验；
 *          - `srtp_profiles` 来自 `a=use_srtp`（`ParseUseSrtpAttribute`）或本端
 *            默认列表，顺序即偏好；
 *          - `local_identity` 来自 `GetLocalDtlsIdentity()`。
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
    const DtlsIdentity* local_identity = nullptr;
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
/// @return 目前恒为 `false`：G6 本轮只做骨架；接入 OpenSSL 后由真实后端返回 true。
bool DtlsBackendAvailable() noexcept;

/**
 * @brief 创建 DTLS 传输实例。
 *
 * @return 后端可用时返回真实实现；否则返回 `NullDtlsTransport`（永不为 `nullptr`）。
 *         调用方**必须**检查 `Start()` 的返回值，不能假设创建成功即可握手。
 *
 * ## 并发/失败语义
 * 可在任意线程调用；返回对象只能在创建它的线程使用（当前实现无内部线程）。
 */
std::unique_ptr<DtlsTransport> CreateDtlsTransport();

}  // namespace go2cpp::media
