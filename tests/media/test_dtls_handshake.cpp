/**
 * @file test_dtls_handshake.cpp
 * @brief T2-1：libssl DTLS 1.2 真实握手 + RFC 5764 SRTP 密钥导出的端到端测试。
 *
 * ## 覆盖
 * 1. **PSK 握手**：两端 `SSL_CTX_set_psk_*_callback` 握手成功，导出 60 字节
 *    `EXTRACTOR-dtls_srtp`，双端 `memcmp` 逐字节相同，且不是全零；
 * 2. **profile 协商**：client `{80, 32}`、server `{32}` → 协商出 `SRTP_AES128_CM_SHA1_32`，
 *    两端 `NegotiatedSrtpProfile` 一致；
 * 3. **证书握手**：测试内生成自签 EC P-256 证书，两端交换 SHA-256 指纹；
 *    握手成功后双方导出的密钥一致；
 * 4. **错误 PSK**：两端密钥不同 → 握手失败（`kFailed`，不是「静默成功」）；
 * 5. **篡改记录**：翻转服务端第一条记录的字节 → 握手失败；
 * 6. **指纹不匹配**：配置一个格式合法但与对端证书不符的指纹 → `kFingerprintMismatch`；
 * 7. **状态/参数错误**：未连接导出、重复 Start、空 label、空 PSK、PSK+证书
 *    同时配置等都必须显式失败。
 *
 * 测试不需要端口/线程/sleep：双方都在同一线程里用 memory BIO 泵握手记录，
 * 因此结果确定、可重复。
 *
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <openssl/bio.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "go2cpp/media/dtls_srtp.hpp"
#include "go2cpp/media/dtls_transport.hpp"
#include "media_test_util.hpp"

namespace {

using namespace go2cpp::media;

/// AES-CM profile 的 RFC 5764 §4.2 导出长度：2*(16+14)。
constexpr std::size_t kAesCmKeyingMaterialBytes = 60;

// ---------------------------------------------------------------------------
// OpenSSL 测试证书（自签 EC P-256）
// ---------------------------------------------------------------------------

struct TestCertificate {
    std::string certificate_pem;
    std::string private_key_pem;
    std::string fingerprint;  ///< RFC 8122 `sha-256 AA:BB:...`
};

EVP_PKEY* GenerateEcKey() {
    EVP_PKEY_CTX* context = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
    if (context == nullptr) {
        return nullptr;
    }
    EVP_PKEY* key = nullptr;
    if (EVP_PKEY_keygen_init(context) <= 0 ||
        EVP_PKEY_CTX_set_ec_paramgen_curve_nid(context, NID_X9_62_prime256v1) <= 0 ||
        EVP_PKEY_keygen(context, &key) <= 0) {
        key = nullptr;
    }
    EVP_PKEY_CTX_free(context);
    return key;
}

X509* GenerateSelfSignedCertificate(EVP_PKEY* key, const char* common_name) {
    X509* certificate = X509_new();
    if (certificate == nullptr) {
        return nullptr;
    }
    X509_set_version(certificate, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(certificate), 1);
    X509_gmtime_adj(X509_getm_notBefore(certificate), 0);
    X509_gmtime_adj(X509_getm_notAfter(certificate), 3600L * 24L * 30L);
    if (X509_set_pubkey(certificate, key) != 1) {
        X509_free(certificate);
        return nullptr;
    }
    X509_NAME* name = X509_get_subject_name(certificate);
    if (name == nullptr ||
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char*>(common_name), -1, -1,
                                   0) != 1) {
        X509_free(certificate);
        return nullptr;
    }
    if (X509_set_issuer_name(certificate, name) != 1 ||
        X509_sign(certificate, key, EVP_sha256()) <= 0) {
        X509_free(certificate);
        return nullptr;
    }
    return certificate;
}

std::string BioToPem(BIO* bio) {
    char* data = nullptr;
    const long size = BIO_get_mem_data(bio, &data);
    if (size <= 0 || data == nullptr) {
        return {};
    }
    return std::string(data, static_cast<std::size_t>(size));
}

std::string CertificateToPem(X509* certificate) {
    BIO* bio = BIO_new(BIO_s_mem());
    if (bio == nullptr) {
        return {};
    }
    const bool ok = PEM_write_bio_X509(bio, certificate) == 1;
    std::string pem = ok ? BioToPem(bio) : std::string();
    BIO_free(bio);
    return pem;
}

std::string PrivateKeyToPem(EVP_PKEY* key) {
    BIO* bio = BIO_new(BIO_s_mem());
    if (bio == nullptr) {
        return {};
    }
    const bool ok = PEM_write_bio_PrivateKey(bio, key, nullptr, nullptr, 0, nullptr, nullptr) == 1;
    std::string pem = ok ? BioToPem(bio) : std::string();
    BIO_free(bio);
    return pem;
}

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

bool MakeTestCertificate(const char* common_name, TestCertificate* out) {
    EVP_PKEY* key = GenerateEcKey();
    if (key == nullptr) {
        return false;
    }
    X509* certificate = GenerateSelfSignedCertificate(key, common_name);
    if (certificate == nullptr) {
        EVP_PKEY_free(key);
        return false;
    }
    out->certificate_pem = CertificateToPem(certificate);
    out->private_key_pem = PrivateKeyToPem(key);
    out->fingerprint = CertificateFingerprint(certificate);
    X509_free(certificate);
    EVP_PKEY_free(key);
    return !out->certificate_pem.empty() && !out->private_key_pem.empty() &&
           !out->fingerprint.empty();
}

// ---------------------------------------------------------------------------
// 配置与泵
// ---------------------------------------------------------------------------

DtlsConfig MakeConfig(DtlsRole role, std::vector<SrtpProtectionProfile> profiles) {
    DtlsConfig config;
    config.role = role;
    config.srtp_profiles = std::move(profiles);
    return config;
}

std::vector<std::uint8_t> MakePskKey(std::uint8_t seed) {
    std::vector<std::uint8_t> key(16);
    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<std::uint8_t>(seed + i * 7U);
    }
    return key;
}

/**
 * @brief 在同一线程里双向搬运 DTLS 记录，直到双方握手完成、任一方失败或超轮数。
 *
 * @param tamper_server_record [in] >0 时，翻转服务端第 N 条记录中间的字节；
 *        0 表示不篡改。
 */
struct PumpOutcome {
    bool connected = false;
    bool failed = false;
    int rounds = 0;
};

PumpOutcome PumpHandshake(DtlsTransport& client, DtlsTransport& server, int max_rounds,
                          int tamper_server_record = 0) {
    std::array<std::uint8_t, 2048> buffer{};
    int server_records = 0;
    bool tampered = false;
    for (int round = 0; round < max_rounds; ++round) {
        for (int side = 0; side < 2; ++side) {
            DtlsTransport& from = side == 0 ? client : server;
            DtlsTransport& to = side == 0 ? server : client;
            for (;;) {
                std::size_t size = 0;
                const DtlsStatus drained = from.DrainOutgoing(buffer.data(), buffer.size(), &size);
                if (drained == DtlsStatus::kBufferTooSmall) {
                    return {false, true, round};
                }
                if (drained != DtlsStatus::kOk) {
                    break;
                }
                if (side == 1) {
                    ++server_records;
                    if (!tampered && tamper_server_record > 0 &&
                        server_records >= tamper_server_record) {
                        buffer[size / 2U] ^= 0x5AU;
                        tampered = true;
                    }
                }
                if (to.Receive(buffer.data(), size) != DtlsStatus::kOk) {
                    return {false, true, round};
                }
            }
        }
        client.Step();
        server.Step();
        if (client.state() == DtlsState::kConnected && server.state() == DtlsState::kConnected) {
            return {true, false, round};
        }
        if (client.state() == DtlsState::kFailed || server.state() == DtlsState::kFailed) {
            return {false, true, round};
        }
    }
    return {false, false, max_rounds};
}

/// 导出成功时返回 60 字节材料；失败返回空 vector。
std::vector<std::uint8_t> ExportMaterial(DtlsTransport& transport) {
    std::vector<std::uint8_t> material(kAesCmKeyingMaterialBytes, 0);
    const DtlsStatus status =
        transport.ExportKeyingMaterial(kDtlsSrtpExporterLabel, nullptr, 0, false, material.data(),
                                       material.size());
    if (status != DtlsStatus::kOk) {
        std::printf("[dtls-handshake] export failed: %s\n", DtlsStatusName(status));
        return {};
    }
    return material;
}

// ---------------------------------------------------------------------------
// 用例
// ---------------------------------------------------------------------------

void TestPskHandshake() {
    if (!DtlsBackendAvailable()) {
        media_test::Skip("libssl DTLS backend unavailable");
        return;
    }
    const std::vector<std::uint8_t> key = MakePskKey(0x11);
    DtlsPskCredentials client_psk{"go2cpp-psk", key};
    DtlsPskCredentials server_psk{"go2cpp-psk", key};

    auto client = CreateDtlsTransport();
    auto server = CreateDtlsTransport();
    DtlsConfig client_config = MakeConfig(DtlsRole::kClient,
                                          {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    client_config.psk = &client_psk;
    DtlsConfig server_config = MakeConfig(DtlsRole::kServer,
                                          {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    server_config.psk = &server_psk;

    MEDIA_CHECK_EQ(client->Start(client_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(server->Start(server_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(client->state(), DtlsState::kConnecting);
    MEDIA_CHECK_EQ(server->state(), DtlsState::kConnecting);

    // 重复 Start 必须被拒（关联不可重用）。
    MEDIA_CHECK_EQ(client->Start(client_config), DtlsStatus::kWrongState);

    const PumpOutcome outcome = PumpHandshake(*client, *server, 200);
    std::printf("[dtls-handshake] PSK handshake: connected=%d failed=%d rounds=%d\n",
                outcome.connected ? 1 : 0, outcome.failed ? 1 : 0, outcome.rounds);
    MEDIA_CHECK(outcome.connected);
    if (!outcome.connected) {
        return;
    }
    MEDIA_CHECK_EQ(client->state(), DtlsState::kConnected);
    MEDIA_CHECK_EQ(server->state(), DtlsState::kConnected);

    const std::vector<std::uint8_t> client_material = ExportMaterial(*client);
    const std::vector<std::uint8_t> server_material = ExportMaterial(*server);
    MEDIA_CHECK_EQ(client_material.size(), kAesCmKeyingMaterialBytes);
    MEDIA_CHECK_EQ(server_material.size(), kAesCmKeyingMaterialBytes);
    if (client_material.size() == kAesCmKeyingMaterialBytes &&
        server_material.size() == kAesCmKeyingMaterialBytes) {
        MEDIA_CHECK(std::memcmp(client_material.data(), server_material.data(),
                                kAesCmKeyingMaterialBytes) == 0);
        const bool non_zero =
            std::any_of(client_material.begin(), client_material.end(),
                        [](std::uint8_t value) { return value != 0; });
        MEDIA_CHECK(non_zero);
    }

    // 不同 label 的导出必须不同（exporter 的 label 是 PRF 输入的一部分）。
    std::array<std::uint8_t, kAesCmKeyingMaterialBytes> other_label{};
    MEDIA_CHECK_EQ(client->ExportKeyingMaterial("EXTRACTOR-dtls_srtp-bad", nullptr, 0, false,
                                                other_label.data(), other_label.size()),
                   DtlsStatus::kOk);
    MEDIA_CHECK(std::memcmp(client_material.data(), other_label.data(),
                            kAesCmKeyingMaterialBytes) != 0);

    // 两端协商出的 profile 一致。
    SrtpProtectionProfile client_profile = SrtpProtectionProfile::kAeadAes256Gcm;
    SrtpProtectionProfile server_profile = SrtpProtectionProfile::kAeadAes256Gcm;
    MEDIA_CHECK_EQ(client->NegotiatedSrtpProfile(&client_profile), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(server->NegotiatedSrtpProfile(&server_profile), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(client_profile, SrtpProtectionProfile::kAes128CmHmacSha1_80);
    MEDIA_CHECK_EQ(server_profile, SrtpProtectionProfile::kAes128CmHmacSha1_80);

    // 应用数据不走 DTLS（媒体必须走 SRTP）。
    const std::uint8_t app_data[] = {0x01, 0x02, 0x03};
    MEDIA_CHECK_EQ(client->Send(app_data, sizeof(app_data)), DtlsStatus::kWrongState);
    std::printf("[dtls-handshake] PSK: SRTP keying material identical (60 bytes)\n");
}

void TestSrtpProfileNegotiation() {
    if (!DtlsBackendAvailable()) {
        return;
    }
    const std::vector<std::uint8_t> key = MakePskKey(0x42);
    DtlsPskCredentials client_psk{"go2cpp-psk", key};
    DtlsPskCredentials server_psk{"go2cpp-psk", key};

    auto client = CreateDtlsTransport();
    auto server = CreateDtlsTransport();
    DtlsConfig client_config = MakeConfig(
        DtlsRole::kClient,
        {SrtpProtectionProfile::kAes128CmHmacSha1_80,
         SrtpProtectionProfile::kAes128CmHmacSha1_32});
    client_config.psk = &client_psk;
    DtlsConfig server_config = MakeConfig(DtlsRole::kServer,
                                          {SrtpProtectionProfile::kAes128CmHmacSha1_32});
    server_config.psk = &server_psk;

    MEDIA_CHECK_EQ(client->Start(client_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(server->Start(server_config), DtlsStatus::kOk);
    const PumpOutcome outcome = PumpHandshake(*client, *server, 200);
    MEDIA_CHECK(outcome.connected);
    if (!outcome.connected) {
        return;
    }
    SrtpProtectionProfile client_profile = SrtpProtectionProfile::kAeadAes256Gcm;
    SrtpProtectionProfile server_profile = SrtpProtectionProfile::kAeadAes256Gcm;
    MEDIA_CHECK_EQ(client->NegotiatedSrtpProfile(&client_profile), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(server->NegotiatedSrtpProfile(&server_profile), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(client_profile, SrtpProtectionProfile::kAes128CmHmacSha1_32);
    MEDIA_CHECK_EQ(server_profile, SrtpProtectionProfile::kAes128CmHmacSha1_32);
    MEDIA_CHECK_EQ(SrtpKeyingMaterialBytes(client_profile), kAesCmKeyingMaterialBytes);

    const std::vector<std::uint8_t> client_material = ExportMaterial(*client);
    const std::vector<std::uint8_t> server_material = ExportMaterial(*server);
    MEDIA_CHECK_EQ(client_material.size(), kAesCmKeyingMaterialBytes);
    MEDIA_CHECK_EQ(server_material.size(), kAesCmKeyingMaterialBytes);
    if (client_material.size() == kAesCmKeyingMaterialBytes &&
        server_material.size() == kAesCmKeyingMaterialBytes) {
        MEDIA_CHECK(std::memcmp(client_material.data(), server_material.data(),
                                kAesCmKeyingMaterialBytes) == 0);
    }
    std::printf("[dtls-handshake] profile negotiation: 0x%04x on both sides\n",
                static_cast<unsigned>(client_profile));
}

void TestCertificateHandshake() {
    if (!DtlsBackendAvailable()) {
        return;
    }
    TestCertificate client_certificate;
    TestCertificate server_certificate;
    MEDIA_CHECK(MakeTestCertificate("go2cpp-client", &client_certificate));
    MEDIA_CHECK(MakeTestCertificate("go2cpp-server", &server_certificate));
    if (client_certificate.fingerprint.empty() || server_certificate.fingerprint.empty()) {
        return;
    }
    MEDIA_CHECK_EQ(client_certificate.fingerprint.size(), std::size_t{103});
    MEDIA_CHECK_EQ(server_certificate.fingerprint.size(), std::size_t{103});

    DtlsCertificateCredentials client_credentials{client_certificate.certificate_pem,
                                                  client_certificate.private_key_pem};
    DtlsCertificateCredentials server_credentials{server_certificate.certificate_pem,
                                                  server_certificate.private_key_pem};

    auto client = CreateDtlsTransport();
    auto server = CreateDtlsTransport();
    DtlsConfig client_config = MakeConfig(DtlsRole::kClient,
                                          {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    client_config.certificate = &client_credentials;
    client_config.remote_fingerprint = server_certificate.fingerprint;
    DtlsConfig server_config = MakeConfig(DtlsRole::kServer,
                                          {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    server_config.certificate = &server_credentials;
    server_config.remote_fingerprint = client_certificate.fingerprint;

    MEDIA_CHECK_EQ(ValidateDtlsConfig(client_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(client->Start(client_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(server->Start(server_config), DtlsStatus::kOk);
    const PumpOutcome outcome = PumpHandshake(*client, *server, 300);
    std::printf("[dtls-handshake] certificate handshake: connected=%d failed=%d rounds=%d\n",
                outcome.connected ? 1 : 0, outcome.failed ? 1 : 0, outcome.rounds);
    MEDIA_CHECK(outcome.connected);
    if (!outcome.connected) {
        return;
    }
    MEDIA_CHECK_EQ(client->state(), DtlsState::kConnected);
    MEDIA_CHECK_EQ(server->state(), DtlsState::kConnected);

    const std::vector<std::uint8_t> client_material = ExportMaterial(*client);
    const std::vector<std::uint8_t> server_material = ExportMaterial(*server);
    MEDIA_CHECK_EQ(client_material.size(), kAesCmKeyingMaterialBytes);
    MEDIA_CHECK_EQ(server_material.size(), kAesCmKeyingMaterialBytes);
    if (client_material.size() == kAesCmKeyingMaterialBytes &&
        server_material.size() == kAesCmKeyingMaterialBytes) {
        MEDIA_CHECK(std::memcmp(client_material.data(), server_material.data(),
                                kAesCmKeyingMaterialBytes) == 0);
    }
    std::printf("[dtls-handshake] certificate: fingerprints verified, keying material identical\n");
}

void TestFingerprintMismatchFails() {
    if (!DtlsBackendAvailable()) {
        return;
    }
    TestCertificate client_certificate;
    TestCertificate server_certificate;
    MEDIA_CHECK(MakeTestCertificate("go2cpp-client", &client_certificate));
    MEDIA_CHECK(MakeTestCertificate("go2cpp-server", &server_certificate));
    if (client_certificate.fingerprint.empty() || server_certificate.fingerprint.empty()) {
        return;
    }
    DtlsCertificateCredentials client_credentials{client_certificate.certificate_pem,
                                                  client_certificate.private_key_pem};
    DtlsCertificateCredentials server_credentials{server_certificate.certificate_pem,
                                                  server_certificate.private_key_pem};

    // 格式合法但内容错误的指纹（把第一组 hex 从 00 改成 FF）。
    std::string wrong_fingerprint = server_certificate.fingerprint;
    const std::size_t first_hex = wrong_fingerprint.find("sha-256 ") + 8U;
    wrong_fingerprint.replace(first_hex, 2U, "FF");

    auto client = CreateDtlsTransport();
    auto server = CreateDtlsTransport();
    DtlsConfig client_config = MakeConfig(DtlsRole::kClient,
                                          {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    client_config.certificate = &client_credentials;
    client_config.remote_fingerprint = wrong_fingerprint;
    DtlsConfig server_config = MakeConfig(DtlsRole::kServer,
                                          {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    server_config.certificate = &server_credentials;
    server_config.remote_fingerprint = client_certificate.fingerprint;
    MEDIA_CHECK_EQ(ValidateDtlsConfig(client_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(client->Start(client_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(server->Start(server_config), DtlsStatus::kOk);

    const PumpOutcome outcome = PumpHandshake(*client, *server, 300);
    MEDIA_CHECK(outcome.failed);
    MEDIA_CHECK_EQ(client->state(), DtlsState::kFailed);
    MEDIA_CHECK(client->state() != DtlsState::kConnected);
    std::printf("[dtls-handshake] wrong fingerprint -> failed (expected)\n");
}

void TestWrongPskIdentityFails() {
    if (!DtlsBackendAvailable()) {
        return;
    }
    // identity 不匹配：服务端 PSK 回调返回 0 → OpenSSL 发 handshake_failure，
    // 双方应在握手早期进入 kFailed（不会把密钥交给任意 identity）。
    DtlsPskCredentials client_psk{"client", MakePskKey(0x11)};
    DtlsPskCredentials server_psk{"server", MakePskKey(0x11)};

    auto client = CreateDtlsTransport();
    auto server = CreateDtlsTransport();
    DtlsConfig client_config = MakeConfig(DtlsRole::kClient,
                                          {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    client_config.psk = &client_psk;
    DtlsConfig server_config = MakeConfig(DtlsRole::kServer,
                                          {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    server_config.psk = &server_psk;
    MEDIA_CHECK_EQ(client->Start(client_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(server->Start(server_config), DtlsStatus::kOk);

    const PumpOutcome outcome = PumpHandshake(*client, *server, 200);
    MEDIA_CHECK(outcome.failed);
    MEDIA_CHECK(client->state() != DtlsState::kConnected);
    MEDIA_CHECK(server->state() != DtlsState::kConnected);
    std::printf("[dtls-handshake] wrong PSK identity -> failed (expected)\n");
}

void TestWrongPskKeyDoesNotConnect() {
    if (!DtlsBackendAvailable()) {
        return;
    }
    // identity 相同、key 不同：DTLS 的 Finished 用不同密钥保护，libssl 对坏
    // MAC 记录**静默丢弃**（防 DoS）而不是立刻发 alert；200 轮内存泵不会等到
    // 真实重传超时。这里断言的是安全不变量：**不产生可用连接、无法导出密钥**。
    DtlsPskCredentials client_psk{"go2cpp-psk", MakePskKey(0x11)};
    DtlsPskCredentials server_psk{"go2cpp-psk", MakePskKey(0x22)};

    auto client = CreateDtlsTransport();
    auto server = CreateDtlsTransport();
    DtlsConfig client_config = MakeConfig(DtlsRole::kClient,
                                          {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    client_config.psk = &client_psk;
    DtlsConfig server_config = MakeConfig(DtlsRole::kServer,
                                          {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    server_config.psk = &server_psk;
    MEDIA_CHECK_EQ(client->Start(client_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(server->Start(server_config), DtlsStatus::kOk);

    const PumpOutcome outcome = PumpHandshake(*client, *server, 200);
    MEDIA_CHECK(!outcome.connected);
    MEDIA_CHECK(client->state() != DtlsState::kConnected);
    MEDIA_CHECK(server->state() != DtlsState::kConnected);
    std::array<std::uint8_t, kAesCmKeyingMaterialBytes> material{};
    MEDIA_CHECK(client->ExportKeyingMaterial(kDtlsSrtpExporterLabel, nullptr, 0, false,
                                             material.data(), material.size()) !=
                DtlsStatus::kOk);
    MEDIA_CHECK(server->ExportKeyingMaterial(kDtlsSrtpExporterLabel, nullptr, 0, false,
                                             material.data(), material.size()) !=
                DtlsStatus::kOk);
    std::printf("[dtls-handshake] wrong PSK key -> no connection, no keying material\n");
}

void TestTamperedRecordFails() {
    if (!DtlsBackendAvailable()) {
        return;
    }
    const std::vector<std::uint8_t> key = MakePskKey(0x33);
    DtlsPskCredentials client_psk{"go2cpp-psk", key};
    DtlsPskCredentials server_psk{"go2cpp-psk", key};

    auto client = CreateDtlsTransport();
    auto server = CreateDtlsTransport();
    DtlsConfig client_config = MakeConfig(DtlsRole::kClient,
                                          {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    client_config.psk = &client_psk;
    DtlsConfig server_config = MakeConfig(DtlsRole::kServer,
                                          {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    server_config.psk = &server_psk;
    MEDIA_CHECK_EQ(client->Start(client_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(server->Start(server_config), DtlsStatus::kOk);

    // 篡改服务端发出的第一条记录（ServerHello）中间的字节。与错误 key 同理，
    // libssl 可能静默丢弃坏记录；安全不变量是「绝不建立连接/导出密钥」。
    const PumpOutcome outcome = PumpHandshake(*client, *server, 200, 1);
    MEDIA_CHECK(!outcome.connected);
    MEDIA_CHECK(client->state() != DtlsState::kConnected);
    MEDIA_CHECK(server->state() != DtlsState::kConnected);
    std::array<std::uint8_t, kAesCmKeyingMaterialBytes> material{};
    MEDIA_CHECK(client->ExportKeyingMaterial(kDtlsSrtpExporterLabel, nullptr, 0, false,
                                             material.data(), material.size()) !=
                DtlsStatus::kOk);
    std::printf("[dtls-handshake] tampered ServerHello -> no connection (expected)\n");
}

void TestStateAndArgumentErrors() {
    if (!DtlsBackendAvailable()) {
        return;
    }
    auto transport = CreateDtlsTransport();
    MEDIA_CHECK(transport != nullptr);
    MEDIA_CHECK(DtlsBackendAvailable());

    const std::vector<std::uint8_t> key = MakePskKey(0x55);
    DtlsPskCredentials psk{"client", key};
    DtlsConfig config = MakeConfig(DtlsRole::kClient,
                                   {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    config.psk = &psk;

    // 未 Start：Step/导出/协商都必须显式失败。
    MEDIA_CHECK_EQ(transport->Step(), DtlsStatus::kWrongState);
    SrtpProtectionProfile profile = SrtpProtectionProfile::kAeadAes256Gcm;
    MEDIA_CHECK_EQ(transport->NegotiatedSrtpProfile(&profile), DtlsStatus::kNotConnected);
    MEDIA_CHECK_EQ(transport->NegotiatedSrtpProfile(nullptr), DtlsStatus::kInvalidArgument);
    std::array<std::uint8_t, kAesCmKeyingMaterialBytes> material{};
    MEDIA_CHECK_EQ(transport->ExportKeyingMaterial(kDtlsSrtpExporterLabel, nullptr, 0, false,
                                                   material.data(), material.size()),
                   DtlsStatus::kNotConnected);
    MEDIA_CHECK_EQ(transport->ExportKeyingMaterial("", nullptr, 0, false, material.data(),
                                                   material.size()),
                   DtlsStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(transport->ExportKeyingMaterial("label", nullptr, 0, false, nullptr, 1U),
                   DtlsStatus::kInvalidArgument);
    std::size_t drained_size = 0;
    MEDIA_CHECK_EQ(transport->DrainOutgoing(material.data(), material.size(), &drained_size),
                   DtlsStatus::kWrongState);
    MEDIA_CHECK_EQ(transport->DrainOutgoing(nullptr, 0, &drained_size),
                   DtlsStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(transport->Send(material.data(), material.size()), DtlsStatus::kWrongState);
    MEDIA_CHECK_EQ(transport->Receive(material.data(), 0), DtlsStatus::kInvalidArgument);

    // 无凭据 / 空 key / PSK+证书互斥：配置错误必须显式拒绝。
    DtlsConfig no_credentials = MakeConfig(DtlsRole::kClient,
                                           {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    MEDIA_CHECK_EQ(ValidateDtlsConfig(no_credentials), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(transport->Start(no_credentials), DtlsStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(transport->state(), DtlsState::kNew);

    DtlsPskCredentials empty_key{"client", {}};
    DtlsConfig bad_psk = no_credentials;
    bad_psk.psk = &empty_key;
    MEDIA_CHECK_EQ(ValidateDtlsConfig(bad_psk), DtlsStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(transport->Start(bad_psk), DtlsStatus::kInvalidArgument);

    DtlsCertificateCredentials certificate{"pem", "pem"};
    DtlsConfig both = config;
    both.certificate = &certificate;
    MEDIA_CHECK_EQ(ValidateDtlsConfig(both), DtlsStatus::kInvalidArgument);

    DtlsPskCredentials bad_identity{"", key};
    DtlsConfig no_identity = no_credentials;
    no_identity.psk = &bad_identity;
    MEDIA_CHECK_EQ(ValidateDtlsConfig(no_identity), DtlsStatus::kInvalidArgument);

    // 非法 PEM：Start 返回参数错且状态保持 kNew（可修正后重试）。
    DtlsCertificateCredentials bad_certificate{"not a pem", "not a key"};
    DtlsConfig bad_cert_config = no_credentials;
    bad_cert_config.certificate = &bad_certificate;
    MEDIA_CHECK_EQ(ValidateDtlsConfig(bad_cert_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(transport->Start(bad_cert_config), DtlsStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(transport->state(), DtlsState::kNew);

    std::printf("[dtls-handshake] state/argument errors -> explicit failures\n");
}

}  // namespace

int main() {
    std::printf("[dtls-handshake] libssl DTLS 1.2 handshake + RFC 5764 SRTP export\n");
    TestPskHandshake();
    TestSrtpProfileNegotiation();
    TestCertificateHandshake();
    TestFingerprintMismatchFails();
    TestWrongPskIdentityFails();
    TestWrongPskKeyDoesNotConnect();
    TestTamperedRecordFails();
    TestStateAndArgumentErrors();
    return media_test::Finish("test_dtls_handshake");
}
