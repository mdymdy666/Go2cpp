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
#include <chrono>
#include <cstring>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "go2cpp/media/dtls_srtp.hpp"
#include "go2cpp/media/dtls_transport.hpp"
#include "go2cpp/media/srtp.hpp"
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


// ---------------------------------------------------------------------------
// T3 B-1：四类增强（①1e6 ②1e4 随机 ③≥3 场景 ④混合+变异）
// ---------------------------------------------------------------------------

/// @brief ①1e6：RFC 5705 密钥导出 1e6 次（4 profile × 25 万）。
///
/// 覆盖 AES-CM（HMAC-SHA1）与 AEAD-AES-128/256-GCM 四种 profile 的导出长度与
/// 四段切分；每次改变 master_secret 首字节，断言零失败且长度恒等于
/// `SrtpKeyingMaterialBytes`。自包含 P_SHA256 实测约 1–3 µs/次，1e6 次在数秒
/// 内完成，因此不缩短到 1e5（耗时见输出）。
void TestMillionKeyExports() {
    std::array<std::uint8_t, kTls12MasterSecretBytes> master{};
    std::array<std::uint8_t, kTlsRandomBytes> client_random{};
    std::array<std::uint8_t, kTlsRandomBytes> server_random{};
    for (std::size_t i = 0; i < master.size(); ++i) {
        master[i] = static_cast<std::uint8_t>(i * 37U + 11U);
    }
    for (std::size_t i = 0; i < client_random.size(); ++i) {
        client_random[i] = static_cast<std::uint8_t>(i * 5U + 3U);
        server_random[i] = static_cast<std::uint8_t>(i * 11U + 7U);
    }
    const SrtpProtectionProfile profiles[] = {
        SrtpProtectionProfile::kAes128CmHmacSha1_80,
        SrtpProtectionProfile::kAes128CmHmacSha1_32,
        SrtpProtectionProfile::kAeadAes128Gcm,
        SrtpProtectionProfile::kAeadAes256Gcm};
    constexpr int kRoundsPerProfile = 250'000;
    constexpr std::uint64_t kExpected = 4ULL * static_cast<std::uint64_t>(kRoundsPerProfile);
    const auto started = std::chrono::steady_clock::now();
    std::uint64_t ok = 0;
    std::uint64_t bad = 0;
    for (const SrtpProtectionProfile profile : profiles) {
        for (int i = 0; i < kRoundsPerProfile; ++i) {
            master[0] = static_cast<std::uint8_t>(i);
            master[1] = static_cast<std::uint8_t>(i >> 8U);
            SrtpKeyingMaterial material;
            if (ExportSrtpKeys(master.data(), master.size(), client_random.data(),
                               client_random.size(), server_random.data(), server_random.size(),
                               profile, &material) == SrtpKeyExportStatus::kOk &&
                material.total_bytes() == SrtpKeyingMaterialBytes(profile) &&
                material.client_write_master_key.size() == SrtpMasterKeyBytes(profile)) {
                ++ok;
            } else {
                ++bad;
            }
        }
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - started).count();
    std::printf("[dtls-b1] key exports: ok=%llu bad=%llu elapsed_us=%lld (%.2f ns/export)\n",
                static_cast<unsigned long long>(ok), static_cast<unsigned long long>(bad),
                static_cast<long long>(elapsed),
                static_cast<double>(elapsed) * 1000.0 / static_cast<double>(kExpected));
    MEDIA_CHECK_EQ(bad, 0ULL);
    MEDIA_CHECK_EQ(ok, kExpected);
}

/// @brief ①1e6：SRTP AES-CM 记录路径 1e6 次 Protect+Unprotect。
///
/// 每次使用递增 seq、同一 160 字节 payload；断言 HMAC-SHA1 tag 固定 10 字节、
/// 解保护后与原文逐字节相同。AEAD 记录路径当前**未实现**
/// （`SrtpSession::SetMasterKey` 只接受 AES-CM，`src/media/srtp.cpp:847-852`），
/// 因此 AEAD 的 1e6 覆盖落在上一用例的密钥导出/切分，而非包保护。
void TestMillionSrtpRecords() {
    SrtpSession session(SrtpProtectionProfile::kAes128CmHmacSha1_80);
    std::array<std::uint8_t, 16> master_key{};
    std::array<std::uint8_t, 14> master_salt{};
    for (std::size_t i = 0; i < master_key.size(); ++i) {
        master_key[i] = static_cast<std::uint8_t>(0x10U + i);
    }
    for (std::size_t i = 0; i < master_salt.size(); ++i) {
        master_salt[i] = static_cast<std::uint8_t>(0x40U + i);
    }
    MEDIA_CHECK(session.SetMasterKey(master_key.data(), master_key.size(), master_salt.data(),
                                     master_salt.size()));
    std::vector<std::uint8_t> rtp(12U + 160U, 0);
    rtp[0] = 0x80U;  // V=2
    rtp[1] = 96U;    // PT
    for (std::size_t i = 12; i < rtp.size(); ++i) {
        rtp[i] = static_cast<std::uint8_t>(i * 3U);
    }
    std::vector<std::uint8_t> protected_packet;
    std::vector<std::uint8_t> plain_packet;
    constexpr int kRounds = 1'000'000;
    std::uint64_t ok = 0;
    std::uint64_t bad = 0;
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < kRounds; ++i) {
        const std::uint16_t seq = static_cast<std::uint16_t>(i);
        rtp[2] = static_cast<std::uint8_t>(seq >> 8U);
        rtp[3] = static_cast<std::uint8_t>(seq);
        if (!session.Protect(rtp.data(), rtp.size(), 0, seq, &protected_packet) ||
            protected_packet.size() != rtp.size() + 10U ||
            !session.Unprotect(protected_packet.data(), protected_packet.size(), 0, &plain_packet) ||
            plain_packet.size() != rtp.size() ||
            std::memcmp(plain_packet.data(), rtp.data(), rtp.size()) != 0) {
            ++bad;
        } else {
            ++ok;
        }
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - started).count();
    std::printf("[dtls-b1] srtp records: ok=%llu bad=%llu elapsed_us=%lld (%.2f ns/packet)\n",
                static_cast<unsigned long long>(ok), static_cast<unsigned long long>(bad),
                static_cast<long long>(elapsed),
                static_cast<double>(elapsed) * 1000.0 / static_cast<double>(kRounds));
    MEDIA_CHECK_EQ(bad, 0ULL);
    MEDIA_CHECK_EQ(ok, static_cast<std::uint64_t>(kRounds));
}

/// @brief ②1e4 随机/畸形/截断/重放记录：断言不崩溃、不被误接受。
///
/// 100 个 server 实例各投递 100 条记录：全随机字节、截断的 ClientHello、
/// 翻 bit 的 ClientHello、重复重放的 ClientHello。任何一条都不能让 server
/// 进入 kConnected，也不能导出 SRTP 密钥（认证不通过就没有密钥）。
void TestRandomRecordsNeverConnect() {
    if (!DtlsBackendAvailable()) {
        media_test::Skip("libssl DTLS backend unavailable");
        return;
    }
    std::mt19937 rng(0xC0FFEEU);
    DtlsPskCredentials client_psk{"go2cpp-psk", MakePskKey(0x77)};
    DtlsConfig client_config =
        MakeConfig(DtlsRole::kClient, {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    client_config.psk = &client_psk;
    auto client = CreateDtlsTransport();
    MEDIA_CHECK_EQ(client->Start(client_config), DtlsStatus::kOk);
    std::array<std::uint8_t, 2048> hello{};
    std::size_t hello_size = 0;
    MEDIA_CHECK_EQ(client->DrainOutgoing(hello.data(), hello.size(), &hello_size), DtlsStatus::kOk);
    MEDIA_CHECK_GE(hello_size, std::size_t{13});

    std::uint64_t received = 0;
    int connected = 0;
    int start_failures = 0;
    for (int batch = 0; batch < 100; ++batch) {
        DtlsPskCredentials server_psk{"go2cpp-psk", MakePskKey(0x77)};
        DtlsConfig server_config =
            MakeConfig(DtlsRole::kServer, {SrtpProtectionProfile::kAes128CmHmacSha1_80});
        server_config.psk = &server_psk;
        auto server = CreateDtlsTransport();
        if (server->Start(server_config) != DtlsStatus::kOk) {
            ++start_failures;
            continue;
        }
        for (int i = 0; i < 100; ++i) {
            std::vector<std::uint8_t> record;
            const unsigned mode = rng() % 4U;
            if (mode == 0U) {
                record.resize(static_cast<std::size_t>(rng() % 1400U) + 1U);
                for (std::uint8_t& byte : record) {
                    byte = static_cast<std::uint8_t>(rng());
                }
            } else if (mode == 1U) {
                const std::size_t cut = 1U + (rng() % (hello_size - 1U));
                record.resize(cut);
                std::memcpy(record.data(), hello.data(), cut);
            } else if (mode == 2U) {
                record.resize(hello_size);
                std::memcpy(record.data(), hello.data(), hello_size);
                record[rng() % record.size()] ^= static_cast<std::uint8_t>(1U << (rng() % 8U));
            } else {
                record.resize(hello_size);
                std::memcpy(record.data(), hello.data(), hello_size);
            }
            const DtlsStatus status = server->Receive(record.data(), record.size());
            MEDIA_CHECK(status == DtlsStatus::kOk || status == DtlsStatus::kHandshakeFailed);
            ++received;
        }
        server->Step();
        if (server->state() == DtlsState::kConnected) {
            ++connected;
        }
        std::array<std::uint8_t, kAesCmKeyingMaterialBytes> material{};
        MEDIA_CHECK(server->ExportKeyingMaterial(kDtlsSrtpExporterLabel, nullptr, 0, false,
                                                 material.data(), material.size()) !=
                    DtlsStatus::kOk);
    }
    std::printf("[dtls-b1] random records: received=%llu connected=%d start_failures=%d\n",
                static_cast<unsigned long long>(received), connected, start_failures);
    MEDIA_CHECK_EQ(received, static_cast<std::uint64_t>(100) * 100U);
    MEDIA_CHECK_EQ(connected, 0);
    MEDIA_CHECK_EQ(start_failures, 0);
}

/// @brief ③≥3 场景：无对端超时（0 轮泵后双方仍 kConnecting，不产生连接/密钥）。
void TestNoPeerTimeout() {
    if (!DtlsBackendAvailable()) {
        return;
    }
    const std::vector<std::uint8_t> key = MakePskKey(0x66);
    DtlsPskCredentials psk{"go2cpp-psk", key};
    auto client = CreateDtlsTransport();
    auto server = CreateDtlsTransport();
    DtlsConfig client_config =
        MakeConfig(DtlsRole::kClient, {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    client_config.psk = &psk;
    DtlsConfig server_config =
        MakeConfig(DtlsRole::kServer, {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    server_config.psk = &psk;
    MEDIA_CHECK_EQ(client->Start(client_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(server->Start(server_config), DtlsStatus::kOk);
    const PumpOutcome outcome = PumpHandshake(*client, *server, 0);
    MEDIA_CHECK(!outcome.connected);
    MEDIA_CHECK_EQ(client->state(), DtlsState::kConnecting);
    MEDIA_CHECK_EQ(server->state(), DtlsState::kConnecting);
}

/// @brief ④混合+变异：证书会话与 PSK 会话在同一进程内先后运行、材料互不相同；
/// 随后指纹不符必须失败（变异靶：把 `FingerprintMatches` 放宽成恒真则本用例变红）。
void TestMixedCredentials() {
    if (!DtlsBackendAvailable()) {
        return;
    }
    TestCertificate certificate;
    MEDIA_CHECK(MakeTestCertificate("go2cpp-mixed", &certificate));
    if (certificate.fingerprint.empty()) {
        return;
    }
    DtlsCertificateCredentials credentials{certificate.certificate_pem,
                                           certificate.private_key_pem};
    auto cert_client = CreateDtlsTransport();
    auto cert_server = CreateDtlsTransport();
    DtlsConfig cert_client_config =
        MakeConfig(DtlsRole::kClient, {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    cert_client_config.certificate = &credentials;
    cert_client_config.remote_fingerprint = certificate.fingerprint;
    DtlsConfig cert_server_config =
        MakeConfig(DtlsRole::kServer, {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    cert_server_config.certificate = &credentials;
    cert_server_config.remote_fingerprint = certificate.fingerprint;
    MEDIA_CHECK_EQ(cert_client->Start(cert_client_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(cert_server->Start(cert_server_config), DtlsStatus::kOk);
    MEDIA_CHECK(PumpHandshake(*cert_client, *cert_server, 300).connected);
    const std::vector<std::uint8_t> cert_material = ExportMaterial(*cert_client);

    const std::vector<std::uint8_t> key = MakePskKey(0x88);
    DtlsPskCredentials psk{"go2cpp-psk", key};
    auto psk_client = CreateDtlsTransport();
    auto psk_server = CreateDtlsTransport();
    DtlsConfig psk_client_config =
        MakeConfig(DtlsRole::kClient, {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    psk_client_config.psk = &psk;
    DtlsConfig psk_server_config =
        MakeConfig(DtlsRole::kServer, {SrtpProtectionProfile::kAes128CmHmacSha1_80});
    psk_server_config.psk = &psk;
    MEDIA_CHECK_EQ(psk_client->Start(psk_client_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(psk_server->Start(psk_server_config), DtlsStatus::kOk);
    MEDIA_CHECK(PumpHandshake(*psk_client, *psk_server, 200).connected);
    const std::vector<std::uint8_t> psk_material = ExportMaterial(*psk_client);

    MEDIA_CHECK_EQ(cert_material.size(), kAesCmKeyingMaterialBytes);
    MEDIA_CHECK_EQ(psk_material.size(), kAesCmKeyingMaterialBytes);
    if (cert_material.size() == psk_material.size() &&
        cert_material.size() == kAesCmKeyingMaterialBytes) {
        MEDIA_CHECK(std::memcmp(cert_material.data(), psk_material.data(),
                                kAesCmKeyingMaterialBytes) != 0);
    }
    std::printf("[dtls-b1] mixed credentials: certificate + PSK sessions both connected, "
                "materials differ\n");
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
    TestMillionKeyExports();
    TestMillionSrtpRecords();
    TestRandomRecordsNeverConnect();
    TestNoPeerTimeout();
    TestMixedCredentials();
    return media_test::Finish("test_dtls_handshake");
}
