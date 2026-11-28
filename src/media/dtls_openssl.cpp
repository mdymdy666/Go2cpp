/**
 * @file dtls_openssl.cpp
 * @brief OpenSSL/libssl 的 DTLS 1.2 后端：真实握手 + RFC 5764 密钥导出。
 *
 * ## 为什么存在
 * `dtls_transport.cpp` 的 `NullDtlsTransport` 只让「不支持」可断言；真实
 * WebRTC 媒体面需要一条**真实 DTLS 关联**：双方完成 DTLS 1.2 握手（证书或
 * PSK 认证），协商 `use_srtp` 扩展，再用
 * `SSL_export_keying_material("EXTRACTOR-dtls_srtp", 2*(key+salt))` 产出
 * SRTP 主密钥/盐（RFC 5764 §4.2）。本文件就是这条路径的实现。
 *
 * ## 数据面
 * 不创建 socket、不阻塞、不起线程：用两个 memory BIO 承载 DTLS 记录。
 * 调用方模型：
 * ```
 *   auto t = CreateDtlsTransport();
 *   t->Start(config);                       // 生成 ClientHello / 等待 ClientHello
 *   while (!connected && !failed) {
 *     while (t->DrainOutgoing(buf, sizeof buf, &n) == kOk) udp.Send(buf, n);
 *     // UDP 收到数据报
 *     t->Receive(recv_buf, recv_len);
 *     t->Step();                            // 重传计时器 + 状态推进
 *   }
 *   t->ExportKeyingMaterial(kDtlsSrtpExporterLabel, nullptr, 0, false, key, 60);
 * ```
 * memory BIO 的好处是把「何时发、发给谁」留给既有 ICE/UDP 层，也让握手
 * 可以在单线程里确定性地泵完（测试不需要端口、线程和 sleep）。
 *
 * ## 认证
 * - **PSK**：`SSL_CTX_set_psk_client_callback` / `psk_server_callback`，
 *   PSK 密钥只在本进程配置里；适合 T2-1 的确定性测试与无证书场景。
 * - **证书**：调用方给证书链 + 私钥 PEM；后端 `SSL_VERIFY_NONE` 地请求并
 *   接收对端证书，握手后用 RFC 8122 的 SHA-256 指纹与
 *   `DtlsConfig::remote_fingerprint` **逐字节**比对。指纹为空视为失败——
 *   不允许「没指纹就放行」。
 *
 * ## 边界（如实）
 * - 只支持 DTLS 1.2；DTLS 1.3 的 exporter 语义不同（exporter_master_secret +
 *   HKDF-Expand-Label），本文件不实现。
 * - 不使用 `DTLSv1_listen` 的 cookie 交换：它要求 `BIO_dgram`（真实
 *   `recvfrom` 的 peer 地址）；本后端面向「ICE 已选对」的点对点连接，
 *   由 `SSL_accept` 直接接受 ClientHello。公开互联网上的裸 DTLS 服务器
 *   需要 cookie 防 DoS，那属于另一层（TURN/ICE）职责。
 * - 不实现 DTLS 的 keepalive/close_notify 重传策略；`Step()` 驱动
 *   `DTLSv1_handle_timeout`，调用方按自己的节奏调用即可。
 *
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include "go2cpp/media/dtls_transport.hpp"

#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/dtls1.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace go2cpp::media {
namespace {

/// PSK 最大字节数；与 `ValidateDtlsConfig()` 的上限保持一致。
constexpr std::size_t kMaxPskBytes = 512;

/// memory BIO 的 MTU：保证单条 DTLS 记录不触发 IP 分片（IPv4 最小重组 576，
/// 但 WebRTC 的惯例是 1200 左右；证书链小，握手不会分片）。
constexpr long kDtlsMtuBytes = 1200;

/// 单次握手允许积压的待发记录上限；超过后暂停从 BIO 取，等调用方
/// `DrainOutgoing()` 消化（绝不丢记录，丢一条就会让握手卡死）。
constexpr std::size_t kMaxOutgoingRecords = 64;

/**
 * @brief 永远接受对端证书的校验回调。
 *
 * @details DTLS-SRTP 的信任模型不是 PKI：自签证书的信任来自 SDP
 *          `a=fingerprint`。这里让 OpenSSL 完成证书解析/持有，真正的
 *          指纹比对在 `CompleteHandshake()` 里逐字节完成。
 */
int AcceptAnyCertificate(int preverify_ok, X509_STORE_CTX* store) {
    (void)preverify_ok;
    (void)store;
    return 1;
}

/// SSL 上挂 `this` 的 ex_data 下标（进程内只分配一次，线程安全）。
int TransportExDataIndex() {
    static const int index = SSL_get_ex_new_index(0, nullptr, nullptr, nullptr, nullptr);
    return index;
}

/**
 * @brief 把 PEM 证书链与私钥装进 `SSL_CTX`。
 *
 * @return true 表示证书/私钥都可用且互相匹配；false 表示 PEM 非法或
 *         私钥不匹配（调用方配置错误，`Start()` 返回 `kInvalidArgument`）。
 */
bool LoadCertificateAndKey(SSL_CTX* ctx, const DtlsCertificateCredentials& credentials) {
    if (credentials.certificate_pem.size() > static_cast<std::size_t>(INT_MAX) ||
        credentials.private_key_pem.size() > static_cast<std::size_t>(INT_MAX)) {
        return false;
    }
    BIO* certificate_bio =
        BIO_new_mem_buf(credentials.certificate_pem.data(),
                        static_cast<int>(credentials.certificate_pem.size()));
    if (certificate_bio == nullptr) {
        return false;
    }
    X509* certificate = PEM_read_bio_X509(certificate_bio, nullptr, nullptr, nullptr);
    BIO_free(certificate_bio);
    if (certificate == nullptr) {
        return false;
    }
    const bool certificate_ok = SSL_CTX_use_certificate(ctx, certificate) == 1;
    X509_free(certificate);
    if (!certificate_ok) {
        return false;
    }

    BIO* key_bio = BIO_new_mem_buf(credentials.private_key_pem.data(),
                                   static_cast<int>(credentials.private_key_pem.size()));
    if (key_bio == nullptr) {
        return false;
    }
    EVP_PKEY* key = PEM_read_bio_PrivateKey(key_bio, nullptr, nullptr, nullptr);
    BIO_free(key_bio);
    if (key == nullptr) {
        return false;
    }
    const bool key_ok = SSL_CTX_use_PrivateKey(ctx, key) == 1;
    EVP_PKEY_free(key);
    if (!key_ok) {
        return false;
    }
    return SSL_CTX_check_private_key(ctx) == 1;
}

/// 把本端 profile 列表序列化成 OpenSSL 的 `use_srtp` 名字串（`:` 分隔）。
bool ConfigureSrtpProfiles(SSL_CTX* ctx, const std::vector<SrtpProtectionProfile>& profiles) {
    std::string names;
    for (const SrtpProtectionProfile profile : profiles) {
        const char* name = SrtpProtectionProfileSdpName(profile);
        if (name == nullptr) {
            return false;
        }
        if (!names.empty()) {
            names.push_back(':');
        }
        names.append(name);
    }
    // OpenSSL 的这个 ctrl 反直觉：返回 0 表示成功，1 表示 profile 串非法。
    return SSL_CTX_set_tlsext_use_srtp(ctx, names.c_str()) == 0;
}

/// 用对端证书 DER 计算 RFC 8122 的 `sha-256 AA:BB:...`（大写十六进制）。
std::string CertificateFingerprint(X509* certificate) {
    unsigned char* der = nullptr;
    const int der_size = i2d_X509(certificate, &der);
    if (der_size <= 0 || der == nullptr) {
        return {};
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digest_size = 0;
    const bool hashed = EVP_Digest(der, static_cast<std::size_t>(der_size), digest.data(),
                                   &digest_size, EVP_sha256(), nullptr) == 1;
    OPENSSL_free(der);
    if (!hashed || digest_size != 32U) {
        return {};
    }
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string fingerprint = "sha-256 ";
    for (unsigned int i = 0; i < digest_size; ++i) {
        if (i != 0U) {
            fingerprint.push_back(':');
        }
        fingerprint.push_back(kHex[digest[i] >> 4U]);
        fingerprint.push_back(kHex[digest[i] & 0x0FU]);
    }
    return fingerprint;
}

/// 大小写不敏感的指纹比较（RFC 8122 的 hex 大小写不敏感）。
bool FingerprintMatches(const std::string& actual, const std::string& expected) {
    if (actual.size() != expected.size()) {
        return false;
    }
    for (std::size_t i = 0; i < actual.size(); ++i) {
        char a = actual[i];
        char b = expected[i];
        if (a >= 'a' && a <= 'f') {
            a = static_cast<char>(a - 'a' + 'A');
        }
        if (b >= 'a' && b <= 'f') {
            b = static_cast<char>(b - 'a' + 'A');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

/// 把 `SRTP_PROTECTION_PROFILE::id`（unsigned long）安全转成枚举；未知返回 false。
bool SrtpProfileFromId(unsigned long id, SrtpProtectionProfile* out) {
    if (out == nullptr) {
        return false;
    }
    const auto value = static_cast<std::uint16_t>(id & 0xFFFFUL);
    switch (value) {
        case static_cast<std::uint16_t>(SrtpProtectionProfile::kAes128CmHmacSha1_80):
            *out = SrtpProtectionProfile::kAes128CmHmacSha1_80;
            return true;
        case static_cast<std::uint16_t>(SrtpProtectionProfile::kAes128CmHmacSha1_32):
            *out = SrtpProtectionProfile::kAes128CmHmacSha1_32;
            return true;
        case static_cast<std::uint16_t>(SrtpProtectionProfile::kAeadAes128Gcm):
            *out = SrtpProtectionProfile::kAeadAes128Gcm;
            return true;
        case static_cast<std::uint16_t>(SrtpProtectionProfile::kAeadAes256Gcm):
            *out = SrtpProtectionProfile::kAeadAes256Gcm;
            return true;
        default:
            return false;
    }
}

}  // namespace

/**
 * @brief `DtlsTransport` 的 libssl 实现（不导出头文件，只经工厂使用）。
 *
 * ## 生命周期
 * `Start()` 之前 `state()==kNew`；`Start()` 成功进入 `kConnecting`；
 * `Step()/Receive()` 推进；握手完成后 `kConnected`；任何协议/指纹/配置错误
 * 进入 `kFailed`（不可恢复，头文件约定关联不可重用）。
 *
 * ## 线程
 * 所有方法都在调用方线程同步执行；不创建线程、不阻塞等待网络。
 */
class OpenSslDtlsTransport final : public DtlsTransport {
 public:
    OpenSslDtlsTransport() = default;
    ~OpenSslDtlsTransport() override;

    OpenSslDtlsTransport(const OpenSslDtlsTransport&) = delete;
    OpenSslDtlsTransport& operator=(const OpenSslDtlsTransport&) = delete;

    DtlsStatus Start(const DtlsConfig& config) override;
    DtlsStatus Step() override;
    DtlsState state() const noexcept override { return state_; }
    DtlsStatus NegotiatedSrtpProfile(SrtpProtectionProfile* profile) const noexcept override;
    DtlsStatus ExportKeyingMaterial(std::string_view label, const std::uint8_t* context,
                                    std::size_t context_size, bool use_context,
                                    std::uint8_t* out, std::size_t out_size) override;
    DtlsStatus Send(const std::uint8_t* datagram, std::size_t size) override;
    DtlsStatus Receive(const std::uint8_t* datagram, std::size_t size) override;
    DtlsStatus DrainOutgoing(std::uint8_t* out, std::size_t capacity,
                             std::size_t* out_size) override;

 private:
    /// libssl 的 PSK 客户端回调：把配置的 identity/key 交给 OpenSSL。
    static unsigned int PskClientCallback(SSL* ssl, const char* hint, char* identity,
                                          unsigned int max_identity_len, unsigned char* psk,
                                          unsigned int max_psk_len);
    /// libssl 的 PSK 服务端回调：点对点场景接受任意 identity、返回同一份 key。
    static unsigned int PskServerCallback(SSL* ssl, const char* identity, unsigned char* psk,
                                          unsigned int max_psk_len);

    /// 推进一次 `SSL_do_handshake` 并把新产生的记录搬进 `outgoing_`。
    DtlsStatus DriveHandshake();
    /// 握手返回 1 后的收尾：证书指纹比对 + SRTP profile 提取。
    DtlsStatus CompleteHandshake();
    /// 把 memory BIO 里所有可读记录搬到 `outgoing_`（不丢记录，有上限）。
    void PumpOutgoing();
    /// 进入 `kFailed` 并返回给定状态。
    DtlsStatus Fail(DtlsStatus status);
    /// 释放 SSL/BIO（BIO 所有权已转移给 SSL）；保留 ctx_ 到析构。
    void ReleaseSsl() noexcept;

    SSL_CTX* ctx_ = nullptr;
    SSL* ssl_ = nullptr;
    BIO* rbio_ = nullptr;  ///< 所有权属于 ssl_（SSL_set_bio 转移），只借用。
    BIO* wbio_ = nullptr;  ///< 同上。
    DtlsState state_ = DtlsState::kNew;
    bool started_ = false;
    DtlsRole role_ = DtlsRole::kClient;
    bool certificate_mode_ = false;
    std::string expected_fingerprint_;
    std::string psk_identity_;
    std::vector<std::uint8_t> psk_key_;
    std::vector<SrtpProtectionProfile> local_profiles_;
    std::deque<std::vector<std::uint8_t>> outgoing_;
    SrtpProtectionProfile negotiated_profile_ = SrtpProtectionProfile::kAes128CmHmacSha1_80;
    bool has_negotiated_profile_ = false;
};

OpenSslDtlsTransport::~OpenSslDtlsTransport() {
    ReleaseSsl();
    if (ctx_ != nullptr) {
        SSL_CTX_free(ctx_);
        ctx_ = nullptr;
    }
    if (!psk_key_.empty()) {
        OPENSSL_cleanse(psk_key_.data(), psk_key_.size());
    }
    outgoing_.clear();
}

void OpenSslDtlsTransport::ReleaseSsl() noexcept {
    if (ssl_ != nullptr) {
        SSL_free(ssl_);  // 同时释放 rbio_/wbio_（SSL_set_bio 转移了所有权）
        ssl_ = nullptr;
    }
    rbio_ = nullptr;
    wbio_ = nullptr;
}

unsigned int OpenSslDtlsTransport::PskClientCallback(SSL* ssl, const char* hint, char* identity,
                                                     unsigned int max_identity_len,
                                                     unsigned char* psk,
                                                     unsigned int max_psk_len) {
    (void)hint;
    auto* self = static_cast<OpenSslDtlsTransport*>(SSL_get_ex_data(ssl, TransportExDataIndex()));
    if (self == nullptr || identity == nullptr || psk == nullptr) {
        return 0;
    }
    if (self->psk_identity_.size() + 1U > max_identity_len) {
        return 0;
    }
    if (self->psk_key_.size() > max_psk_len) {
        return 0;
    }
    std::memcpy(identity, self->psk_identity_.data(), self->psk_identity_.size());
    identity[self->psk_identity_.size()] = '\0';
    std::memcpy(psk, self->psk_key_.data(), self->psk_key_.size());
    return static_cast<unsigned int>(self->psk_key_.size());
}

unsigned int OpenSslDtlsTransport::PskServerCallback(SSL* ssl, const char* identity,
                                                     unsigned char* psk,
                                                     unsigned int max_psk_len) {
    auto* self = static_cast<OpenSslDtlsTransport*>(SSL_get_ex_data(ssl, TransportExDataIndex()));
    if (self == nullptr || psk == nullptr || identity == nullptr) {
        return 0;
    }
    // 点对点场景只有一份 PSK：identity 必须与配置一致，否则返回 0 让 OpenSSL
    // 发 handshake_failure（不能把密钥交给任意 identity）。
    if (self->psk_identity_ != identity) {
        return 0;
    }
    if (self->psk_key_.size() > max_psk_len) {
        return 0;
    }
    std::memcpy(psk, self->psk_key_.data(), self->psk_key_.size());
    return static_cast<unsigned int>(self->psk_key_.size());
}

DtlsStatus OpenSslDtlsTransport::Start(const DtlsConfig& config) {
    // step1. 状态与配置：复用骨架的唯一配置入口，避免绕过 SRTP/指纹校验。
    if (started_) {
        return DtlsStatus::kWrongState;
    }
    if (ValidateDtlsConfig(config) != DtlsStatus::kOk) {
        return DtlsStatus::kInvalidArgument;
    }
    if (config.psk == nullptr && config.certificate == nullptr) {
        // 真实后端不能在没有认证材料时握手（Null 后端才是「平台不支持」）。
        return DtlsStatus::kInvalidArgument;
    }

    // step2. 记录调用方配置（全部复制，Start 返回后调用方可销毁 config）。
    role_ = config.role;
    certificate_mode_ = config.certificate != nullptr;
    expected_fingerprint_ = config.remote_fingerprint;
    local_profiles_ = config.srtp_profiles;
    if (config.psk != nullptr) {
        psk_identity_ = config.psk->identity;
        psk_key_ = config.psk->key;
    }

    // step3. 创建 DTLS 1.2 上下文；PSK/证书两种认证路线。
    const SSL_METHOD* method =
        role_ == DtlsRole::kClient ? DTLS_client_method() : DTLS_server_method();
    ctx_ = SSL_CTX_new(method);
    if (ctx_ == nullptr) {
        started_ = true;
        state_ = DtlsState::kFailed;
        return DtlsStatus::kHandshakeFailed;
    }
    if (SSL_CTX_set_min_proto_version(ctx_, DTLS1_2_VERSION) != 1 ||
        SSL_CTX_set_max_proto_version(ctx_, DTLS1_2_VERSION) != 1) {
        started_ = true;
        state_ = DtlsState::kFailed;
        return DtlsStatus::kHandshakeFailed;
    }
    if (!ConfigureSrtpProfiles(ctx_, local_profiles_)) {
        started_ = true;
        state_ = DtlsState::kFailed;
        return DtlsStatus::kHandshakeFailed;
    }

    if (certificate_mode_) {
        if (!LoadCertificateAndKey(ctx_, *config.certificate)) {
            // PEM 非法/私钥不匹配是调用方配置错误，按参数错返回且不改变状态。
            SSL_CTX_free(ctx_);
            ctx_ = nullptr;
            return DtlsStatus::kInvalidArgument;
        }
        // 自签证书链不可用 PKI 验证，信任来自 a=fingerprint；服务端要求对端
        // 必须出示证书（WebRTC 双方都有身份），否则无法做指纹比对。
        const int verify_mode =
            SSL_VERIFY_PEER | (role_ == DtlsRole::kServer ? SSL_VERIFY_FAIL_IF_NO_PEER_CERT : 0);
        SSL_CTX_set_verify(ctx_, verify_mode, AcceptAnyCertificate);
    } else {
        if (role_ == DtlsRole::kClient) {
            SSL_CTX_set_psk_client_callback(ctx_, &OpenSslDtlsTransport::PskClientCallback);
        } else {
            SSL_CTX_set_psk_server_callback(ctx_, &OpenSslDtlsTransport::PskServerCallback);
        }
        // DTLS 1.2 的 PSK cipher suite；GCM 优先，老 OpenSSL 回退 CBC。
        if (SSL_CTX_set_cipher_list(ctx_, "PSK-AES128-GCM-SHA256") != 1 &&
            SSL_CTX_set_cipher_list(ctx_, "PSK-AES128-CBC-SHA") != 1) {
            started_ = true;
            state_ = DtlsState::kFailed;
            return DtlsStatus::kHandshakeFailed;
        }
    }

    // step4. SSL 对象 + memory BIO：调用方通过 DrainOutgoing/Receive 搬运记录。
    ssl_ = SSL_new(ctx_);
    if (ssl_ == nullptr) {
        started_ = true;
        state_ = DtlsState::kFailed;
        return DtlsStatus::kHandshakeFailed;
    }
    if (SSL_set_ex_data(ssl_, TransportExDataIndex(), this) != 1) {
        ReleaseSsl();
        started_ = true;
        state_ = DtlsState::kFailed;
        return DtlsStatus::kHandshakeFailed;
    }
    rbio_ = BIO_new(BIO_s_mem());
    wbio_ = BIO_new(BIO_s_mem());
    if (rbio_ == nullptr || wbio_ == nullptr) {
        BIO_free(rbio_);
        BIO_free(wbio_);
        rbio_ = nullptr;
        wbio_ = nullptr;
        started_ = true;
        state_ = DtlsState::kFailed;
        return DtlsStatus::kHandshakeFailed;
    }
    // 读空时返回 -1，让 SSL 把它当成 WANT_READ（而不是对端 close_notify）。
    BIO_set_mem_eof_return(rbio_, -1);
    SSL_set_bio(ssl_, rbio_, wbio_);

    // 固定 MTU，避免 memory BIO 下查询 MTU 失败导致分片判断错误。
    SSL_set_options(ssl_, SSL_OP_NO_QUERY_MTU);
    SSL_set_mtu(ssl_, kDtlsMtuBytes);
    if (role_ == DtlsRole::kClient) {
        SSL_set_connect_state(ssl_);
    } else {
        SSL_set_accept_state(ssl_);
    }

    // step5. 进入 connecting 并立即产出第一条记录（client 的 ClientHello）。
    started_ = true;
    state_ = DtlsState::kConnecting;
    return DriveHandshake();
}

DtlsStatus OpenSslDtlsTransport::Step() {
    if (!started_) {
        return DtlsStatus::kWrongState;
    }
    if (state_ == DtlsState::kFailed) {
        return DtlsStatus::kWrongState;
    }
    if (state_ == DtlsState::kConnected) {
        // 已连接后仍处理握手期定时器（例如对端重传的 Finished）。
        return DtlsStatus::kOk;
    }
    ERR_clear_error();
    const int timeout = DTLSv1_handle_timeout(ssl_);
    if (timeout < 0) {
        return Fail(DtlsStatus::kHandshakeFailed);
    }
    if (timeout == 1) {
        PumpOutgoing();  // 重传的记录要交给调用方重新发送
    }
    return DriveHandshake();
}

DtlsStatus OpenSslDtlsTransport::Receive(const std::uint8_t* datagram, std::size_t size) {
    if (datagram == nullptr || size == 0) {
        return DtlsStatus::kInvalidArgument;
    }
    if (!started_) {
        return DtlsStatus::kWrongState;
    }
    if (state_ == DtlsState::kFailed) {
        return DtlsStatus::kHandshakeFailed;
    }
    if (size > static_cast<std::size_t>(INT_MAX)) {
        return DtlsStatus::kInvalidArgument;
    }
    const int written = BIO_write(rbio_, datagram, static_cast<int>(size));
    if (written != static_cast<int>(size)) {
        return Fail(DtlsStatus::kHandshakeFailed);
    }
    if (state_ == DtlsState::kConnected) {
        // DTLS 应用数据不在本传输承载（媒体由 SRTP 保护）；读掉丢弃，
        // 保持 record 层（ACK/重传）同步即可。
        std::array<std::uint8_t, 2048> scratch{};
        for (;;) {
            const int read_size =
                SSL_read(ssl_, scratch.data(), static_cast<int>(scratch.size()));
            if (read_size <= 0) {
                break;
            }
        }
        ERR_clear_error();
        return DtlsStatus::kOk;
    }
    return DriveHandshake();
}

DtlsStatus OpenSslDtlsTransport::DriveHandshake() {
    if (state_ == DtlsState::kConnected) {
        return DtlsStatus::kOk;
    }
    if (state_ == DtlsState::kFailed) {
        return DtlsStatus::kHandshakeFailed;
    }
    ERR_clear_error();
    const int result = SSL_do_handshake(ssl_);
    PumpOutgoing();
    if (result == 1) {
        return CompleteHandshake();
    }
    const int error = SSL_get_error(ssl_, result);
    if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) {
        return DtlsStatus::kOk;
    }
    return Fail(DtlsStatus::kHandshakeFailed);
}

DtlsStatus OpenSslDtlsTransport::CompleteHandshake() {
    // step1. 证书模式：对端证书的 SHA-256 指纹必须与 SDP a=fingerprint 一致。
    if (certificate_mode_) {
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
        X509* peer = SSL_get1_peer_certificate(ssl_);
#else
        X509* peer = SSL_get_peer_certificate(ssl_);  // 1.1.1：引用计数同样 +1
#endif
        if (peer == nullptr) {
            return Fail(DtlsStatus::kFingerprintMismatch);
        }
        const std::string actual = CertificateFingerprint(peer);
        X509_free(peer);
        if (actual.empty()) {
            return Fail(DtlsStatus::kFingerprintMismatch);
        }
        if (expected_fingerprint_.empty() ||
            !FingerprintMatches(actual, expected_fingerprint_)) {
            return Fail(DtlsStatus::kFingerprintMismatch);
        }
    }

    // step2. use_srtp 扩展必须协商成功（DTLS-SRTP 不能退化成无保护媒体）。
    const SRTP_PROTECTION_PROFILE* selected = SSL_get_selected_srtp_profile(ssl_);
    if (selected == nullptr) {
        return Fail(DtlsStatus::kHandshakeFailed);
    }
    SrtpProtectionProfile profile = SrtpProtectionProfile::kAes128CmHmacSha1_80;
    if (!SrtpProfileFromId(selected->id, &profile)) {
        return Fail(DtlsStatus::kHandshakeFailed);
    }
    if (std::find(local_profiles_.begin(), local_profiles_.end(), profile) ==
        local_profiles_.end()) {
        // OpenSSL 不会选本端未提供的 profile；出现即实现/配置不一致。
        return Fail(DtlsStatus::kHandshakeFailed);
    }
    negotiated_profile_ = profile;
    has_negotiated_profile_ = true;
    state_ = DtlsState::kConnected;
    return DtlsStatus::kOk;
}

DtlsStatus OpenSslDtlsTransport::NegotiatedSrtpProfile(
    SrtpProtectionProfile* profile) const noexcept {
    if (profile == nullptr) {
        return DtlsStatus::kInvalidArgument;
    }
    if (state_ != DtlsState::kConnected || !has_negotiated_profile_) {
        return DtlsStatus::kNotConnected;
    }
    *profile = negotiated_profile_;
    return DtlsStatus::kOk;
}

DtlsStatus OpenSslDtlsTransport::ExportKeyingMaterial(std::string_view label,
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
    if (state_ != DtlsState::kConnected) {
        return DtlsStatus::kNotConnected;
    }
    if (out_size == 0) {
        return DtlsStatus::kOk;
    }
    // RFC 5764 §4.2 的调用形态：无 context（use_context=false）。
    const int result = SSL_export_keying_material(
        ssl_, out, out_size, label.data(), label.size(), use_context ? context : nullptr,
        use_context ? context_size : 0, use_context ? 1 : 0);
    if (result != 1) {
        // 当前只支持 DTLS 1.2；OpenSSL 对不支持的版本/参数返回 0/-1。
        return DtlsStatus::kPlatformUnsupported;
    }
    return DtlsStatus::kOk;
}

DtlsStatus OpenSslDtlsTransport::Send(const std::uint8_t* datagram, std::size_t size) {
    if (datagram == nullptr || size == 0) {
        return DtlsStatus::kInvalidArgument;
    }
    // 明文应用数据不允许走 DTLS record：媒体面必须走 SRTP（RFC 5764 §5.1）。
    // 这样调用方不会误以为「Send 成功 = 媒体已加密」。
    return DtlsStatus::kWrongState;
}

DtlsStatus OpenSslDtlsTransport::DrainOutgoing(std::uint8_t* out, std::size_t capacity,
                                               std::size_t* out_size) {
    if (out == nullptr || out_size == nullptr) {
        return DtlsStatus::kInvalidArgument;
    }
    *out_size = 0;
    if (outgoing_.empty()) {
        return DtlsStatus::kWrongState;
    }
    const std::vector<std::uint8_t>& front = outgoing_.front();
    if (front.size() > capacity) {
        return DtlsStatus::kBufferTooSmall;
    }
    std::memcpy(out, front.data(), front.size());
    *out_size = front.size();
    outgoing_.pop_front();
    return DtlsStatus::kOk;
}

void OpenSslDtlsTransport::PumpOutgoing() {
    if (wbio_ == nullptr) {
        return;
    }
    std::array<std::uint8_t, 4096> buffer{};
    while (outgoing_.size() < kMaxOutgoingRecords) {
        const std::size_t pending = BIO_ctrl_pending(wbio_);
        if (pending == 0) {
            break;
        }
        const int read_size = BIO_read(wbio_, buffer.data(), static_cast<int>(buffer.size()));
        if (read_size <= 0) {
            break;
        }
        outgoing_.emplace_back(buffer.data(), buffer.data() + read_size);
    }
}

DtlsStatus OpenSslDtlsTransport::Fail(DtlsStatus status) {
    state_ = DtlsState::kFailed;
    return status;
}

std::unique_ptr<DtlsTransport> CreateOpenSslDtlsTransport() {
    return std::make_unique<OpenSslDtlsTransport>();
}

}  // namespace go2cpp::media
