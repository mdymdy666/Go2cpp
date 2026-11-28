#pragma once

/**
 * @file stun_message.hpp
 * @brief RFC 5389 STUN 消息的编解码（只覆盖本模块用到的子集）。
 * @details 支持范围：
 *          - Binding 方法（Request / Success Response / Error Response）；
 *          - XOR-MAPPED-ADDRESS、MAPPED-ADDRESS、OTHER-ADDRESS、
 *            RESPONSE-ORIGIN、CHANGE-REQUEST、ERROR-CODE、SOFTWARE、
 *            USERNAME、DATA、LIFETIME 等属性的 TLV 编解码；
 *          - 未知属性原样保留（`Find()` 可以取到），不会因为多一个属性而
 *            拒绝整条消息。
 *
 *          - MESSAGE-INTEGRITY（HMAC-SHA1，RFC 5389 §15.4）的生成与校验；
 *          - FINGERPRINT（CRC-32 xor 0x5354554e，RFC 5389 §15.5）的生成与校验，
 *            编码时可选附加（MI 之后、且必须是最后一个属性）；
 *          - ICE 连通性检查属性：PRIORITY（0x0024）、USE-CANDIDATE（0x0025）、
 *            ICE-CONTROLLED（0x8029）、ICE-CONTROLLING（0x802A），见
 *            `BuildIceBindingRequestWire()` 与 `AddU64()`/`GetU64()`。
 *
 *          **刻意不做 ROLE-CONFLICT 属性**：0x802B 已被 RFC 5780 的
 *          RESPONSE-ORIGIN 占用（`kStunAttributeResponseOrigin`），同一 type
 *          不能按语义二义复用；RFC 8445 §7.3.1.1 的角色冲突修复由
 *          **487 (Role Conflict) 错误响应**完成，不需要该属性。
 *
 *          **刻意不实现**：
 *          - TURN 的 long-term credential（本模块的 TURN 是自定义中继协议，
 *            不是 RFC 5766 的完整实现）。短/长期凭证的 key 派生
 *            （如 MD5(username:realm:password)）由调用方完成，本模块只接受
 *            已派生好的 HMAC 密钥。
 *
 *          MI/FP 只在新接口 `EncodeStunMessage()` / `VerifyMessageIntegrity()` /
 *          `VerifyStunFingerprint()` 中处理：携带空密钥编码时行为与
 *          `SerializeStunMessage()` 逐字节一致（不追加校验属性）；解析路径始终把
 *          MI/FP 当作普通 TLV 属性保留，因此旧报文仍可解析。
 *          部署在公网时应由反向代理/防火墙限制 STUN 服务只被可信网段访问。
 *
 *          类型字段的编码沿 RFC 5389 §6：method 与 class 的比特交错排列，
 *          见 `EncodeStunType()` 的注释。
 *
 * @author go2cpp contributors
 * @date 2026-10-31
 * @copyright MIT License
 */

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "go2cpp/p2p/endpoint.hpp"

namespace go2cpp::p2p {

/// STUN magic cookie（RFC 5389 §6）：`0x2112A442`。
inline constexpr std::uint32_t kStunMagicCookie = 0x2112A442U;
/// 消息头长度：type(2) + length(2) + cookie(4) + transaction id(12)。
inline constexpr std::size_t kStunHeaderSize = 20;
/// 事务 ID 长度。
inline constexpr std::size_t kStunTransactionIdSize = 12;
/// 单个属性值上限（长度字段是 16 位）。
inline constexpr std::size_t kStunMaxAttributeValue = 65535;
/// 整条消息上限（UDP 载荷上限为 65507；这里留出余量）。
inline constexpr std::size_t kStunMaxMessageSize = 65535;
/// XOR-MAPPED-ADDRESS 端口掩码（RFC 5389 §15.2）。
inline constexpr std::uint16_t kStunXorPortMask = 0x2112U;
/// MESSAGE-INTEGRITY 的 HMAC-SHA1 摘要长度（RFC 5389 §15.4）。
inline constexpr std::size_t kStunMessageIntegritySize = 20;
/// FINGERPRINT 的 CRC-32 异或掩码（RFC 5389 §15.5：0x5354554e，即 "STUN"）。
inline constexpr std::uint32_t kStunFingerprintXor = 0x5354554EU;

/// Binding 方法号。
inline constexpr std::uint16_t kStunMethodBinding = 0x0001U;

/// MAPPED-ADDRESS（RFC 3489 旧属性）。
inline constexpr std::uint16_t kStunAttributeMappedAddress = 0x0001U;
/// CHANGE-REQUEST（RFC 3489，仅 32 位低两位有效）。
inline constexpr std::uint16_t kStunAttributeChangeRequest = 0x0003U;
/// USERNAME。
inline constexpr std::uint16_t kStunAttributeUsername = 0x0006U;
/// MESSAGE-INTEGRITY（HMAC-SHA1，RFC 5389 §15.4）。
inline constexpr std::uint16_t kStunAttributeMessageIntegrity = 0x0008U;
/// ERROR-CODE。
inline constexpr std::uint16_t kStunAttributeErrorCode = 0x0009U;
/// UNKNOWN-ATTRIBUTES。
inline constexpr std::uint16_t kStunAttributeUnknownAttributes = 0x000AU;
/// CHANNEL-NUMBER（TURN 预留）。
inline constexpr std::uint16_t kStunAttributeChannelNumber = 0x000CU;
/// LIFETIME（TURN 预留）。
inline constexpr std::uint16_t kStunAttributeLifetime = 0x000DU;
/// XOR-PEER-ADDRESS（TURN 预留）。
inline constexpr std::uint16_t kStunAttributeXorPeerAddress = 0x0012U;
/// DATA（TURN 预留）。
inline constexpr std::uint16_t kStunAttributeData = 0x0013U;
/// REALM（TURN 预留）。
inline constexpr std::uint16_t kStunAttributeRealm = 0x0014U;
/// NONCE（TURN 预留）。
inline constexpr std::uint16_t kStunAttributeNonce = 0x0015U;
/// XOR-RELAYED-ADDRESS（TURN 预留）。
inline constexpr std::uint16_t kStunAttributeXorRelayedAddress = 0x0016U;
/// REQUESTED-TRANSPORT（TURN 预留）。
inline constexpr std::uint16_t kStunAttributeRequestedTransport = 0x0019U;
/// XOR-MAPPED-ADDRESS（RFC 5389）。
inline constexpr std::uint16_t kStunAttributeXorMappedAddress = 0x0020U;
/// PRIORITY（RFC 8445 §7.1.1）：4 字节候选优先级，大端。
inline constexpr std::uint16_t kStunAttributePriority = 0x0024U;
/// USE-CANDIDATE（RFC 8445 §7.1.2）：无值属性，存在即提名。
inline constexpr std::uint16_t kStunAttributeUseCandidate = 0x0025U;
/// SOFTWARE。
inline constexpr std::uint16_t kStunAttributeSoftware = 0x8022U;
/// FINGERPRINT（CRC-32 xor 0x5354554e，RFC 5389 §15.5）。
inline constexpr std::uint16_t kStunAttributeFingerprint = 0x8028U;
/// ICE-CONTROLLED（RFC 8445 §7.1.3）：8 字节 tie-breaker，大端。
inline constexpr std::uint16_t kStunAttributeIceControlled = 0x8029U;
/// ICE-CONTROLLING（RFC 8445 §7.1.3）：8 字节 tie-breaker，大端。
inline constexpr std::uint16_t kStunAttributeIceControlling = 0x802AU;
/// RESPONSE-ORIGIN（RFC 5780：响应实际使用的源地址）。
inline constexpr std::uint16_t kStunAttributeResponseOrigin = 0x802BU;
/// OTHER-ADDRESS（RFC 5780：服务器的备用地址）。
inline constexpr std::uint16_t kStunAttributeOtherAddress = 0x802CU;

/// CHANGE-REQUEST 的 change-IP 位。
inline constexpr std::uint32_t kStunChangeIp = 0x04U;
/// CHANGE-REQUEST 的 change-port 位。
inline constexpr std::uint32_t kStunChangePort = 0x02U;

/// STUN 消息类（RFC 5389 §6）。
enum class StunClass : std::uint8_t {
    kRequest = 0,
    kIndication = 1,
    kSuccessResponse = 2,
    kErrorResponse = 3,
};

/// 一个 STUN TLV 属性；`value` 已去掉 4 字节对齐填充。
struct StunAttribute {
    std::uint16_t type = 0;
    std::vector<std::uint8_t> value;
};

/**
 * @brief 一条 STUN 消息的内存表示。
 *
 * @details `transaction_id` 在构造时由 `MakeBindingRequest()` 随机生成；
 *          解析得到的消息保留原始事务 ID。`XOR-MAPPED-ADDRESS` 的 IPv6
 *          编码依赖事务 ID，因此 `AddAddress(..., xored=true)` 必须在
 *          事务 ID 确定之后调用。
 */
struct StunMessage {
    std::uint16_t method = kStunMethodBinding;
    StunClass klass = StunClass::kRequest;
    std::array<std::uint8_t, kStunTransactionIdSize> transaction_id{};
    std::vector<StunAttribute> attributes;

    /// 构造一个随机事务 ID 的 Binding Request（带 SOFTWARE）。
    static StunMessage MakeBindingRequest();

    /// 构造 Binding Success Response（XOR-MAPPED-ADDRESS + MAPPED-ADDRESS + SOFTWARE）。
    static StunMessage MakeBindingSuccess(const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
                                          const Endpoint& mapped);

    /// 构造 Binding Error Response；`code` 形如 400/420，`reason` 为 UTF-8 原因短语。
    static StunMessage MakeBindingError(const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id,
                                        std::uint16_t code, std::string_view reason);

    /// 查找第一个指定类型的属性；不存在返回 nullptr。
    const StunAttribute* Find(std::uint16_t type) const noexcept;

    /// 追加一个属性；长度超过 65535 或 `length > 0 && data == nullptr` 时失败。
    bool AddAttribute(std::uint16_t type, const void* data, std::size_t length);

    /// 追加一个 32 位大端属性。
    bool AddU32(std::uint16_t type, std::uint32_t value);

    /// 追加一个 64 位大端属性（ICE tie-breaker 用，RFC 8445 §7.1.3）。
    bool AddU64(std::uint16_t type, std::uint64_t value);

    /// 追加字符串属性（不含结尾 NUL）。
    bool AddString(std::uint16_t type, std::string_view text);

    /**
     * @brief 追加地址属性。
     * @param xored true 时按 XOR-MAPPED-ADDRESS 规则编码（IPv4 用 cookie，
     *        IPv6 用 cookie + transaction id 做掩码）。
     */
    bool AddAddress(std::uint16_t type, const Endpoint& endpoint, bool xored);

    /// 读取 32 位大端属性；不存在或长度不是 4 时返回 nullopt。
    std::optional<std::uint32_t> GetU32(std::uint16_t type) const;

    /// 读取 64 位大端属性；不存在或长度不是 8 时返回 nullopt。
    std::optional<std::uint64_t> GetU64(std::uint16_t type) const;

    /// 读取地址属性；`xored` 必须与属性类型匹配。
    std::optional<Endpoint> GetAddress(std::uint16_t type, bool xored) const;

    /// 优先返回 XOR-MAPPED-ADDRESS，退化到 MAPPED-ADDRESS。
    std::optional<Endpoint> GetMappedAddress() const;

    /// 解析 ERROR-CODE 属性；返回是否成功。
    bool GetErrorCode(std::uint16_t* code, std::string* reason) const;
};

/// 一个 STUN 属性的零拷贝视图：`value` 指向原始线格式缓冲区，不拥有内存。
struct StunAttributeView {
    std::uint16_t type = 0;
    const std::uint8_t* value = nullptr;
    std::uint16_t length = 0;
};

/**
 * @brief STUN 消息的零拷贝视图。
 * @details 解析阶段不做任何堆分配，属性按需顺序扫描 TLV。视图只在原始数据报
 *          缓冲区的生命周期内有效，因此适合「接收缓冲 → 就地解析 → 就地回包」
 *          的热路径（STUN echo 服务器、打洞连通性检查）。
 */
class StunMessageView {
public:
    StunMessageView() = default;

    /// @brief 返回是否有效。
    bool valid() const noexcept { return m_data != nullptr; }
    /// @brief 完整方法名（`"User.Get"`）；空上下文返回空视图。
    std::uint16_t method() const noexcept { return m_method; }
    /// @brief 返回 STUN 消息类别。
    StunClass klass() const noexcept { return m_klass; }
    /// 12 字节事务 ID（指向原始缓冲区，不拷贝）。
    const std::uint8_t* transaction_id() const noexcept { return m_transaction_id; }

    /// 属性个数（线性扫描，不分配）。
    std::size_t attribute_count() const noexcept;
    /// 取第 index 个属性；越界返回 false。
    bool attribute_at(std::size_t index, StunAttributeView* out) const noexcept;
    /// 查找第一个指定类型的属性；不存在返回 false。
    /// @note MESSAGE-INTEGRITY 及其后的属性不在扫描范围内（RFC 5389 §15.4）；
    ///       需要判断 M-I 是否存在请用 `has_message_integrity()`。
    bool find(std::uint16_t type, StunAttributeView* out) const noexcept;
    /// 是否带 MESSAGE-INTEGRITY（该属性不参与 attribute_count/find）。
    bool has_message_integrity() const noexcept { return m_has_integrity; }
    /// MESSAGE-INTEGRITY 的值长度（不含 4 B 属性头）；无 M-I 时为 0。
    std::uint16_t message_integrity_length() const noexcept {
        return m_integrity_length;
    }

    /// @brief 读取 32 位无符号整数。
    std::optional<std::uint32_t> GetU32(std::uint16_t type) const noexcept;
    /// 读取 64 位大端属性；不存在或长度不是 8 时返回 nullopt。
    std::optional<std::uint64_t> GetU64(std::uint16_t type) const noexcept;
    /// 是否存在指定类型的属性（不关心值；无值属性用这个判断）。
    bool has(std::uint16_t type) const noexcept;
    /// @brief 获取地址。
    std::optional<Endpoint> GetAddress(std::uint16_t type, bool xored) const noexcept;
    /// 优先返回 XOR-MAPPED-ADDRESS，退化到 MAPPED-ADDRESS。
    std::optional<Endpoint> GetMappedAddress() const noexcept;
    /// 解析 ERROR-CODE；`reason` 非空时才构造字符串。
    bool GetErrorCode(std::uint16_t* code, std::string* reason) const;

private:
    friend std::optional<StunMessageView> ParseStunMessageView(const void*, std::size_t,
                                                               std::string*);
    const std::uint8_t* m_data = nullptr;            ///< 消息起始（含 20 字节头）。
    std::size_t m_length = 0;                        ///< 整条消息字节数。
    std::uint16_t m_method = kStunMethodBinding;
    StunClass m_klass = StunClass::kRequest;
    const std::uint8_t* m_transaction_id = nullptr;  ///< 指向原始缓冲区内 12 字节。
    /**
     * @brief 属性扫描的**右开边界**（首个 MESSAGE-INTEGRITY 属性的起始偏移；
     *        无 M-I 时为整条消息长度）。
     * @details RFC 5389 §15.4：MESSAGE-INTEGRITY 之后除 FINGERPRINT 外的属性
     *          必须忽略（它们不在 HMAC 覆盖范围内，可被 on-path 攻击者追加）。
     *          `attribute_count()`/`attribute_at()`/`find()` 一律以该边界为准，
     *          业务层因此永远看不到 M-I 之后的属性。
     */
    std::size_t m_attributes_end = 0;
    bool m_has_integrity = false;                 ///< 是否存在 MESSAGE-INTEGRITY。
    std::uint16_t m_integrity_length = 0;         ///< M-I 的值长度（不含属性头）。
};

/// 零拷贝解析：校验头部与属性 TLV 结构，属性指针指向原始缓冲区。
std::optional<StunMessageView> ParseStunMessageView(const void* data, std::size_t length,
                                                    std::string* error = nullptr);

/**
 * @brief 直接把 Binding Request 写进调用方缓冲区（零堆分配）。
 * @param transaction_id 非空时输出本次事务 ID（供后续匹配响应）。
 * @return 写入字节数；容量不足或参数非法返回 0。
 * @note 线格式长度固定为 `kStunHeaderSize + 4 + 20`（当前 SOFTWARE 15 字节 +
 *       1 字节填充）；调用方给 ≥64 字节缓冲即可。
 */
std::size_t BuildBindingRequestWire(std::uint8_t* out, std::size_t capacity,
                                    std::array<std::uint8_t, kStunTransactionIdSize>* transaction_id);

/**
 * @brief 直接把 Binding Success Response 写进调用方缓冲区（零堆分配）。
 * @param response_origin 非空时附加 RESPONSE-ORIGIN。
 * @param other_address  非空时附加 OTHER-ADDRESS。
 * @param software       非空时附加 SOFTWARE。
 * @return 写入字节数；容量不足或参数非法返回 0。
 */
std::size_t BuildBindingSuccessWire(
    std::uint8_t* out, std::size_t capacity,
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id, const Endpoint& mapped,
    const Endpoint* response_origin, const Endpoint* other_address, std::string_view software);

/**
 * @brief 构造带 ICE 属性的 Binding Request（零堆分配）。
 *
 * @param out [out] 目标缓冲区起始地址；**不可为 nullptr**，容量至少 64 字节
 *        （推荐 96，给未来属性留余量）。所有权不移交，函数只在调用期间写入
 *        `[0, 返回值)`。
 * @param capacity [in] `out` 的可写字节数；< 64 时直接失败（返回 0）。
 * @param transaction_id [out] 非空时写入本次 12 字节事务 ID；可为 nullptr
 *        （调用方不需要匹配响应时）。数组所有权仍在调用方。
 * @param controlling [in] true 写 ICE-CONTROLLING，false 写 ICE-CONTROLLED
 *        （RFC 8445 §7.1.3）；二者互斥且必写一个。
 * @param tie_breaker [in] 64 位 tie-breaker（同一会话内稳定；§7.3.1.1 比较用）。
 * @param priority [in] 本端候选的 32 位 priority（§5.1.2.1、§7.1.1）。
 * @param use_candidate [in] true 追加无值 USE-CANDIDATE（§7.1.2，提名用）。
 *
 * @return
 * - `> 0`：线格式字节数（固定 60；带 USE-CANDIDATE 时 64），可直接发送；
 *   需要匹配响应的调用方**必须**把事务 ID 记入待匹配表；
 * - `0`：参数非法或容量不足——调用方**不要**发送，按编程错误处理。
 *
 * ## 定位
 * ICE 连通性检查的唯一零分配构造点。属性顺序固定为
 * SOFTWARE → PRIORITY → ICE-* → [USE-CANDIDATE]；漏写角色属性会让对端
 * 无法检测角色冲突（双方都 controlling 时永不收敛），漏写 PRIORITY 会让
 * 对端算出的 pair priority 退化为 0。
 *
 * ## 步骤
 * step1. 校验 `out`/`capacity`，生成并向调用方输出事务 ID；
 * step2. 写 20 字节头（body length 先留 0），依次写 SOFTWARE、PRIORITY；
 * step3. 按 `controlling` 写 8 字节 tie-breaker 的 ICE-CONTROLLING/ICE-CONTROLLED；
 * step4. `use_candidate` 为 true 时写 4 字节空值 USE-CANDIDATE；
 * step5. 回填头部 body length（不含 20 字节头）。
 *
 * ## 并发/失败语义
 * - 纯函数：只写调用方缓冲区，不读写全局可变状态，可任意线程并发调用；
 * - 失败原子性：返回 0 时 `out` 内容未定义，调用方不得发送；
 * - 不变量：返回非 0 时 `out[2..3]` 等于 `返回值 - 20`，属性 TLV 完整。
 */
std::size_t BuildIceBindingRequestWire(
    std::uint8_t* out, std::size_t capacity,
    std::array<std::uint8_t, kStunTransactionIdSize>* transaction_id, bool controlling,
    std::uint64_t tie_breaker, std::uint32_t priority, bool use_candidate);

/**
 * @brief 构造 Binding Error Response（零堆分配；角色冲突 487 的回包）。
 *
 * @param out [out] 目标缓冲区；不可为 nullptr。所有权不移交。
 * @param capacity [in] 可写字节数；必须容纳 20 + 8 + 4 + 对齐后的 reason。
 * @param transaction_id [in] 被拒绝请求的 12 字节事务 ID，原样回写。
 * @param code [in] 三位错误码（如 487）；按 RFC 5389 §15.6 编码 class/number。
 * @param reason [in] UTF-8 原因短语（不保证 NUL 结尾）；借用，调用期间有效。
 *
 * @return `> 0` 线格式字节数；0 表示容量不足/参数非法（**不要**发送）。
 *
 * ## 定位
 * 角色冲突（RFC 8445 §7.3.1.1）的唯一回包构造点。必须原样回填事务 ID，
 * 否则发起方无法把 487 关联到自己的检查，会按冲突角色持续重发。
 *
 * ## 并发/失败语义
 * - 纯函数、零分配；失败时 `out` 内容未定义；
 * - 不变量：返回非 0 时消息 class 为 Error，ERROR-CODE 解出的 code 等于入参。
 */
std::size_t BuildBindingErrorWire(
    std::uint8_t* out, std::size_t capacity,
    const std::array<std::uint8_t, kStunTransactionIdSize>& transaction_id, std::uint16_t code,
    std::string_view reason);

/// 组合 method 与 class 为 16 位 type（RFC 5389 §6 的比特交错布局）。
std::uint16_t EncodeStunType(std::uint16_t method, StunClass klass) noexcept;

/// 从 16 位 type 解出 method。
std::uint16_t DecodeStunMethod(std::uint16_t type) noexcept;

/// 从 16 位 type 解出 class。
StunClass DecodeStunClass(std::uint16_t type) noexcept;

/**
 * @brief 序列化一条 STUN 消息。
 * @param error 失败时写入原因（可为空）。
 * @return 线格式字节；失败返回空 vector。
 */
std::vector<std::uint8_t> SerializeStunMessage(const StunMessage& message, std::string* error = nullptr);

/**
 * @brief 生成带 MESSAGE-INTEGRITY（可选带 FINGERPRINT）的 STUN 线格式。
 *
 * @param message [in] 待编码消息；属性按既有顺序写入，MI/FP 追加在末尾。
 *        调用方的 `attributes` 里**不要**预先放 MI/FP（重复签名会被拒绝）。
 * @param integrity_key [in] HMAC-SHA1 密钥；空串表示沿用旧行为——不追加
 *        MI/FP，输出与 `SerializeStunMessage()` 逐字节一致。借用，调用期间有效。
 * @param add_fingerprint [in] true 时在 MI 之后追加 FINGERPRINT（最后一个属性）；
 *        false 时消息以 MI 结束。
 * @param error [out] 失败时写入 UTF-8 原因；可为 nullptr。成功时被清空。
 *        借用，调用方持有。
 *
 * @return
 * - 非空：可直接发送；同一 key 调用 `VerifyMessageIntegrity()` 必然通过；
 * - 空：**不要**发送，按 `error` 处理（属性超长、消息超 65535、重复 MI 等）。
 *
 * ## 定位
 * 客户端/服务器生成受保护 STUN 消息的唯一入口。HMAC 的覆盖范围是「消息头 +
 * 到 MI 之前的全部属性」，计算时头部 length 必须回填为「到 MI 末尾」（不含
 * FINGERPRINT），否则真实 TURN/STUN 服务器会以 401/438 拒绝；FINGERPRINT
 * 的 length 则回填为完整消息长度（含 FP）。两者长度语义不同，见 RFC 5769
 * 附录 A 的向量。
 *
 * ## 步骤
 * step1. 空 key 直接走旧序列化，保证兼容；
 * step2. 旧序列化生成不含校验属性的基础消息（header length 已正确）；
 * step3. 追加 MI 属性（type + length=20 + 20 字节零占位），回填 length 为
 *        「MI 末尾 - 20」；
 * step4. 对 `[0, MI 偏移)` 做 HMAC-SHA1，20 字节摘要写进 MI 值区；
 * step5. 需要 FP 时追加 8 字节 FP 属性，回填 length 为「总长 - 20」，
 *        对 `[0, FP 偏移)` 算 CRC-32 后 xor `0x5354554e` 写入。
 *
 * ## 并发/失败语义
 * - 纯函数：不读写全局可变状态，可任意线程并发调用；
 * - 失败原子性：返回空 vector 时不修改 `message`，也不返回半成品；
 * - 不变量：成功且 `add_fingerprint=false` 时，最后 24 字节必是 MI；
 *   成功且 `add_fingerprint=true` 时，最后 8 字节必是 FP，FP 之前 24 字节
 *   必是 MI；中间不会有其它属性。
 */
std::vector<std::uint8_t> EncodeStunMessage(const StunMessage& message,
                                            std::string_view integrity_key,
                                            bool add_fingerprint = false,
                                            std::string* error = nullptr);

/**
 * @brief 校验 STUN 消息的 MESSAGE-INTEGRITY（HMAC-SHA1）。
 *
 * @param data [in] 收到的完整线格式；可为 nullptr（直接返回 false）。
 *        借用，只在调用期间读取。
 * @param length [in] 字节数；必须与头部 length 字段严格满足
 *        `length == 20 + 头部 length`，否则视为畸形消息。
 * @param integrity_key [in] 与发送方一致的 HMAC 密钥；空串直接失败
 *        （STUN 没有「空密钥」的凭证用法）。借用，调用期间有效。
 * @param error [out] 失败原因（缺 MI / 长度错误 / 格式错误 / 校验不匹配）；
 *        可为 nullptr。成功时被清空。
 *
 * @return
 * - true：MI 存在且长度为 20、消息头/属性 TLV 结构合法、HMAC 逐字节相等；
 * - false：缺 MI、格式错误、密钥不匹配或消息被篡改。
 *   调用方**必须丢弃**该报文（鉴权失败不是「可忽略」）。
 *
 * ## 定位
 * 鉴权唯一判定点。允许 MI 之后跟着 FINGERPRINT（RFC 5389 允许的唯一后继
 * 属性）：计算 HMAC 时把 length 回填为「MI 末尾」而不是线上完整长度，
 * 否则与 RFC 5769 向量及真实服务器不一致；MI 之后的其它属性按 RFC 忽略。
 *
 * ## 步骤
 * step1. 校验头部长度字段、magic cookie 与 TLV/填充边界；
 * step2. 线性扫描定位第一个 MESSAGE-INTEGRITY，长度必须为 20；
 * step3. 线上 length 含 FINGERPRINT 时复制前缀并把 length 回填为 MI 末尾；
 * step4. 计算 HMAC-SHA1，与 MI 值做常量时间比较。
 *
 * ## 并发/失败语义
 * - 纯函数：可并发调用，不修改输入缓冲区；
 * - 只读 `[0, MI 末尾)`，MI 之后只做 TLV 结构校验；
 * - 不变量：返回 true 时，同 key 重算的 HMAC 与 MI 值相等。
 */
bool VerifyMessageIntegrity(const void* data, std::size_t length,
                            std::string_view integrity_key, std::string* error = nullptr);

/**
 * @brief 校验 STUN 消息末尾的 FINGERPRINT（CRC-32 xor 0x5354554e）。
 *
 * @param data [in] 收到的完整线格式；可为 nullptr（直接返回 false）。
 * @param length [in] 字节数；必须与头部 length 字段一致。
 * @param error [out] 失败原因；可为 nullptr。成功时被清空。
 * @return true：FP 存在、长度 4、是最后一个属性且 CRC 匹配；
 *         false：缺 FP、位置错误或 CRC 不匹配。
 *
 * ## 定位
 * FINGERPRINT 是传输完整性提示而非鉴权：攻击者可伪造，只用于快速区分
 * STUN 与其它 UDP 流量、发现链路上的位翻转。与 MI 独立校验。
 *
 * ## 步骤
 * step1. 校验头部与 TLV 结构；
 * step2. 定位 FINGERPRINT，长度必须 4 且必须位于消息末尾；
 * step3. 对 `[0, FP 偏移)` 算 IEEE CRC-32、xor 掩码后与线上值比较。
 *
 * ## 并发/失败语义
 * - 纯函数、无分配、不修改输入；
 * - 失败时 `error` 给出可日志化的原因。
 */
bool VerifyStunFingerprint(const void* data, std::size_t length, std::string* error = nullptr);

/**
 * @brief 反序列化一条 STUN 消息。
 * @param data 收到的字节。
 * @param length 字节数。
 * @param error 失败时写入原因（可为空）。
 * @return 成功返回消息；头不完整、magic cookie 不符、长度字段越界、
 *         属性截断时返回 nullopt。
 * @note 严格校验「头部 length 字段 == 实际字节数 - 20」，因此带尾部垃圾的
 *       数据报会被拒绝而不是被宽容解析。
 */
std::optional<StunMessage> ParseStunMessage(const void* data, std::size_t length,
                                            std::string* error = nullptr);

/// 消息类名（用于日志/诊断）。
std::string StunClassName(StunClass klass);

}  // namespace go2cpp::p2p
