/**
 * @file test_dtls.cpp
 * @brief G6 DTLS 传输骨架的单元测试：SRTP 密钥导出、use_srtp 解析、null 后端。
 *
 * @details 覆盖：
 *  1. **RFC 5764 §4.2 密钥导出**：两组固定输入（V1/V2）× 四个 profile，与
 *     Python `hashlib`+`hmac` 独立实现的期望值逐字节对拍；另测 exporter 的
 *     context/无 context 分支（RFC 5705）。
 *  2. **雪崩/确定性**：同输入两次一致；master_secret / client_random /
 *     server_random 各改 1 字节，输出至少 50/60 字节不同；不同长度 profile
 *     的输出不同。
 *  3. **切分与失败语义**：client key → server key → client salt → server salt；
 *     非法长度/指针返回 `kInvalidArgument` 且不改 `out`。
 *  4. **`a=use_srtp` 解析**：5 个正例（含 MKI/别名/空白）+ 5 个反例
 *     （空/未知 profile/无共同 profile/坏 MKI/重复 profile）+ MKI 255/256 边界。
 *  5. **null DTLS 后端**：`Start/Step/Export/Send/Receive` 全部返回
 *     `kPlatformUnsupported`，状态永远不是 `kConnected`；非法配置返回
 *     `kInvalidArgument`；与 G2 `DtlsIdentity` 的指针衔接可编译、可校验。
 *
 * 随机性：不使用随机数；所有输入是固定字节序列，测试可重复。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "go2cpp/media/dtls_srtp.hpp"
#include "go2cpp/media/dtls_transport.hpp"
#include "go2cpp/media/signaling.hpp"
#include "media_test_util.hpp"

namespace {

using namespace go2cpp::media;

// ---------------------------------------------------------------------------
// 固定输入与期望值
// ---------------------------------------------------------------------------

/// Python 3 `hashlib`/`hmac` 独立实现的 P_SHA256 导出结果（2026-11-13 生成）。
/// 生成脚本：`p_hash(ms, b"EXTRACTOR-dtls_srtp" + cr + sr, n)`，逐字节对拍。
constexpr std::string_view kSrtp60V1 =
    "67b0ab30b4b8d36ad5bb75cac0602c7be63f68a3b101ff4e29e39c24011e9742"
    "c87da8fe810d4753dc958d05931418f59ff82e2073a803d3e3e25789";
constexpr std::string_view kSrtp56V1 =
    "67b0ab30b4b8d36ad5bb75cac0602c7be63f68a3b101ff4e29e39c24011e9742"
    "c87da8fe810d4753dc958d05931418f59ff82e2073a803d3";
constexpr std::string_view kSrtp88V1 =
    "67b0ab30b4b8d36ad5bb75cac0602c7be63f68a3b101ff4e29e39c24011e9742"
    "c87da8fe810d4753dc958d05931418f59ff82e2073a803d3e3e25789bcdd090e"
    "dac940faca2f915f0d994da0e319236c62f928b6af9d7e3a";
constexpr std::string_view kSrtp60V2 =
    "f8a516f32f85c02addef6248b9117c4877605f53da48a1059432809e09160ff2"
    "0a9498ea3fb98f7cdc3471bc940ba27ae273ca84f2e6edc7dd1cb373";
constexpr std::string_view kSrtp56V2 =
    "f8a516f32f85c02addef6248b9117c4877605f53da48a1059432809e09160ff2"
    "0a9498ea3fb98f7cdc3471bc940ba27ae273ca84f2e6edc7";
constexpr std::string_view kSrtp88V2 =
    "f8a516f32f85c02addef6248b9117c4877605f53da48a1059432809e09160ff2"
    "0a9498ea3fb98f7cdc3471bc940ba27ae273ca84f2e6edc7dd1cb3733c780cd5"
    "67f7524e3f7bf9bbb0fc147b99b6a6413e3acbfb33f2b632";
constexpr std::string_view kCtxV1 =
    "e4acbdd8546f988ee76c6f562099c4cb55be8a57100b493b634aa5a1260a9c6c"
    "fa2e25a3856463e3";
constexpr std::string_view kNoCtxV1 =
    "49048731a68726be65c7647cad7ac62a48d474d60a5efbcfac73c477f22a45aa"
    "03a3ebf174243fb7";
constexpr std::string_view kCtxV2 =
    "4dde3e92d1b87e3e4b1478f30495f980dc59990fe11099fb64ecd5aed7e97020"
    "c70745ffacd03e0c";
constexpr std::string_view kNoCtxV2 =
    "70cf91919aa670481963a60e172a7575b0694fe920fab6fdb78b17d613782f78"
    "9cb76baab35b512f";


std::vector<std::uint8_t> HexToBytes(std::string_view hex) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(hex.size() / 2U);
    auto value = [](char c) -> std::uint8_t {
        if (c >= '0' && c <= '9') {
            return static_cast<std::uint8_t>(c - '0');
        }
        if (c >= 'a' && c <= 'f') {
            return static_cast<std::uint8_t>(c - 'a' + 10);
        }
        return static_cast<std::uint8_t>(c - 'A' + 10);
    };
    for (std::size_t i = 0; i + 1U < hex.size(); i += 2U) {
        bytes.push_back(static_cast<std::uint8_t>((value(hex[i]) << 4U) | value(hex[i + 1U])));
    }
    return bytes;
}

std::vector<std::uint8_t> Sequence(std::uint8_t start, std::size_t count) {
    std::vector<std::uint8_t> bytes(count);
    for (std::size_t i = 0; i < count; ++i) {
        bytes[i] = static_cast<std::uint8_t>(start + i);
    }
    return bytes;
}

std::vector<std::uint8_t> MasterSecretV1() {
    return Sequence(0x00, 48);
}

std::vector<std::uint8_t> ClientRandomV1() {
    return Sequence(0x40, 32);
}

std::vector<std::uint8_t> ServerRandomV1() {
    return Sequence(0xA0, 32);
}

std::vector<std::uint8_t> MasterSecretV2() {
    return std::vector<std::uint8_t>(48, 0x5A);
}

std::vector<std::uint8_t> ClientRandomV2() {
    return std::vector<std::uint8_t>(32, 0x11);
}

std::vector<std::uint8_t> ServerRandomV2() {
    return std::vector<std::uint8_t>(32, 0x22);
}

std::string MakeFingerprint() {
    static constexpr char kDigits[] = "0123456789ABCDEF";
    std::string fingerprint = "sha-256 ";
    for (std::size_t i = 0; i < 32; ++i) {
        if (i != 0) {
            fingerprint.push_back(':');
        }
        fingerprint.push_back(kDigits[i / 16U]);
        fingerprint.push_back(kDigits[i % 16U]);
    }
    return fingerprint;
}

// ---------------------------------------------------------------------------
// 断言辅助
// ---------------------------------------------------------------------------

void CheckBytes(const char* what, const std::vector<std::uint8_t>& actual,
                const std::vector<std::uint8_t>& expected) {
    MEDIA_CHECK_EQ(actual.size(), expected.size());
    if (actual.size() != expected.size()) {
        std::printf("[dtls] %s size mismatch: %zu vs %zu\n", what, actual.size(), expected.size());
        return;
    }
    std::size_t mismatches = 0;
    for (std::size_t i = 0; i < actual.size(); ++i) {
        if (actual[i] != expected[i]) {
            if (mismatches < 8U) {
                std::printf("[dtls] %s byte %zu: %02x != %02x\n", what, i, actual[i],
                            expected[i]);
            }
            ++mismatches;
        }
    }
    MEDIA_CHECK_EQ(mismatches, std::size_t{0});
}

std::vector<std::uint8_t> Concat(const SrtpKeyingMaterial& material) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(material.total_bytes());
    bytes.insert(bytes.end(), material.client_write_master_key.begin(),
                 material.client_write_master_key.end());
    bytes.insert(bytes.end(), material.server_write_master_key.begin(),
                 material.server_write_master_key.end());
    bytes.insert(bytes.end(), material.client_write_master_salt.begin(),
                 material.client_write_master_salt.end());
    bytes.insert(bytes.end(), material.server_write_master_salt.begin(),
                 material.server_write_master_salt.end());
    return bytes;
}

SrtpKeyingMaterial ExportOrEmpty(const std::vector<std::uint8_t>& master_secret,
                                 const std::vector<std::uint8_t>& client_random,
                                 const std::vector<std::uint8_t>& server_random,
                                 SrtpProtectionProfile profile) {
    SrtpKeyingMaterial material;
    const SrtpKeyExportStatus status =
        ExportSrtpKeys(master_secret.data(), master_secret.size(), client_random.data(),
                       client_random.size(), server_random.data(), server_random.size(), profile,
                       &material);
    MEDIA_CHECK_EQ(status, SrtpKeyExportStatus::kOk);
    return material;
}

std::vector<std::uint8_t> RawExport(const std::vector<std::uint8_t>& master_secret,
                                    const std::vector<std::uint8_t>& client_random,
                                    const std::vector<std::uint8_t>& server_random,
                                    std::string_view label, const std::vector<std::uint8_t>& context,
                                    bool use_context, std::size_t out_size) {
    std::vector<std::uint8_t> out(out_size);
    const SrtpKeyExportStatus status = ExportTlsKeyingMaterial(
        master_secret.data(), master_secret.size(), label, client_random.data(),
        client_random.size(), server_random.data(), server_random.size(),
        context.empty() ? nullptr : context.data(), context.size(), use_context,
        out.empty() ? nullptr : out.data(), out.size());
    MEDIA_CHECK_EQ(status, SrtpKeyExportStatus::kOk);
    return out;
}

std::size_t DifferentBytes(const std::vector<std::uint8_t>& left,
                           const std::vector<std::uint8_t>& right) {
    const std::size_t common = std::min(left.size(), right.size());
    std::size_t count = 0;
    for (std::size_t i = 0; i < common; ++i) {
        if (left[i] != right[i]) {
            ++count;
        }
    }
    return count + (left.size() > right.size() ? left.size() - right.size() : 0U) +
           (right.size() > left.size() ? right.size() - left.size() : 0U);
}

DtlsConfig MakeValidConfig() {
    DtlsConfig config;
    config.role = DtlsRole::kClient;
    config.remote_fingerprint = MakeFingerprint();
    config.srtp_profiles = {SrtpProtectionProfile::kAes128CmHmacSha1_80,
                            SrtpProtectionProfile::kAeadAes128Gcm};
    return config;
}

// ---------------------------------------------------------------------------
// 1. RFC 5764 §4.2 密钥导出：固定向量
// ---------------------------------------------------------------------------

void TestExportKnownVectors() {
    const std::vector<std::uint8_t> ms1 = MasterSecretV1();
    const std::vector<std::uint8_t> cr1 = ClientRandomV1();
    const std::vector<std::uint8_t> sr1 = ServerRandomV1();
    const std::vector<std::uint8_t> ms2 = MasterSecretV2();
    const std::vector<std::uint8_t> cr2 = ClientRandomV2();
    const std::vector<std::uint8_t> sr2 = ServerRandomV2();

    const auto cm80_v1 = ExportOrEmpty(ms1, cr1, sr1, SrtpProtectionProfile::kAes128CmHmacSha1_80);
    const auto cm32_v1 = ExportOrEmpty(ms1, cr1, sr1, SrtpProtectionProfile::kAes128CmHmacSha1_32);
    const auto gcm128_v1 = ExportOrEmpty(ms1, cr1, sr1, SrtpProtectionProfile::kAeadAes128Gcm);
    const auto gcm256_v1 = ExportOrEmpty(ms1, cr1, sr1, SrtpProtectionProfile::kAeadAes256Gcm);
    CheckBytes("cm80/v1", Concat(cm80_v1), HexToBytes(kSrtp60V1));
    CheckBytes("cm32/v1", Concat(cm32_v1), HexToBytes(kSrtp60V1));
    CheckBytes("gcm128/v1", Concat(gcm128_v1), HexToBytes(kSrtp56V1));
    CheckBytes("gcm256/v1", Concat(gcm256_v1), HexToBytes(kSrtp88V1));

    const auto cm80_v2 = ExportOrEmpty(ms2, cr2, sr2, SrtpProtectionProfile::kAes128CmHmacSha1_80);
    const auto gcm128_v2 = ExportOrEmpty(ms2, cr2, sr2, SrtpProtectionProfile::kAeadAes128Gcm);
    const auto gcm256_v2 = ExportOrEmpty(ms2, cr2, sr2, SrtpProtectionProfile::kAeadAes256Gcm);
    CheckBytes("cm80/v2", Concat(cm80_v2), HexToBytes(kSrtp60V2));
    CheckBytes("gcm128/v2", Concat(gcm128_v2), HexToBytes(kSrtp56V2));
    CheckBytes("gcm256/v2", Concat(gcm256_v2), HexToBytes(kSrtp88V2));

    // 同长度 profile 的导出字节必须一致（profile 只影响长度/包保护，不影响 PRF 输入）。
    CheckBytes("cm32 == cm80", Concat(cm32_v1), Concat(cm80_v1));
    MEDIA_CHECK_EQ(std::string_view(kDtlsSrtpExporterLabel), std::string_view("EXTRACTOR-dtls_srtp"));

    // 名称/别名/长度常量。
    MEDIA_CHECK_EQ(std::string_view(SrtpProtectionProfileName(SrtpProtectionProfile::kAes128CmHmacSha1_80)),
                   std::string_view("SRTP_AES128_CM_HMAC_SHA1_80"));
    MEDIA_CHECK_EQ(std::string_view(SrtpProtectionProfileSdpName(SrtpProtectionProfile::kAes128CmHmacSha1_80)),
                   std::string_view("SRTP_AES128_CM_SHA1_80"));
    MEDIA_CHECK_EQ(SrtpMasterKeyBytes(SrtpProtectionProfile::kAes128CmHmacSha1_80), std::size_t{16});
    MEDIA_CHECK_EQ(SrtpMasterSaltBytes(SrtpProtectionProfile::kAes128CmHmacSha1_80), std::size_t{14});
    MEDIA_CHECK_EQ(SrtpKeyingMaterialBytes(SrtpProtectionProfile::kAes128CmHmacSha1_80),
                   std::size_t{60});
    MEDIA_CHECK_EQ(SrtpKeyingMaterialBytes(SrtpProtectionProfile::kAeadAes128Gcm), std::size_t{56});
    MEDIA_CHECK_EQ(SrtpKeyingMaterialBytes(SrtpProtectionProfile::kAeadAes256Gcm), std::size_t{88});
    MEDIA_CHECK_EQ(kSrtpAesCmMasterKeyBytes, std::size_t{16});
    MEDIA_CHECK_EQ(kSrtpAesCmMasterSaltBytes, std::size_t{14});
    MEDIA_CHECK_EQ(kSrtpAead256MasterKeyBytes, std::size_t{32});
    MEDIA_CHECK_EQ(std::string_view(kClientWriteSrtpMasterKey),
                   std::string_view("client_write_SRTP_master_key"));
    MEDIA_CHECK_EQ(std::string_view(kServerWriteSrtpMasterSalt),
                   std::string_view("server_write_SRTP_master_salt"));
    MEDIA_CHECK_EQ(cm80_v1.total_bytes(), std::size_t{60});
    MEDIA_CHECK_EQ(gcm256_v1.total_bytes(), std::size_t{88});

    std::printf("[dtls] export vectors: cm80/cm32/gcm128/gcm256 v1+v2 OK\n");
}

void TestExportContextVectors() {
    const std::vector<std::uint8_t> ms1 = MasterSecretV1();
    const std::vector<std::uint8_t> cr1 = ClientRandomV1();
    const std::vector<std::uint8_t> sr1 = ServerRandomV1();
    const std::vector<std::uint8_t> ms2 = MasterSecretV2();
    const std::vector<std::uint8_t> cr2 = ClientRandomV2();
    const std::vector<std::uint8_t> sr2 = ServerRandomV2();
    const std::vector<std::uint8_t> context = {'g', 'o', '2', 'c', 'p', 'p'};
    const std::vector<std::uint8_t> empty;

    CheckBytes("ctx/v1", RawExport(ms1, cr1, sr1, "EXPORTER-test", context, true, 40),
               HexToBytes(kCtxV1));
    CheckBytes("noctx/v1", RawExport(ms1, cr1, sr1, "EXPORTER-test", empty, false, 40),
               HexToBytes(kNoCtxV1));
    CheckBytes("ctx/v2", RawExport(ms2, cr2, sr2, "EXPORTER-test", context, true, 40),
               HexToBytes(kCtxV2));
    CheckBytes("noctx/v2", RawExport(ms2, cr2, sr2, "EXPORTER-test", empty, false, 40),
               HexToBytes(kNoCtxV2));

    // RFC 5705：零长度 context（编码 0x0000）与「无 context」必须不同。
    const auto zero_ctx = RawExport(ms1, cr1, sr1, "EXPORTER-test", empty, true, 40);
    const auto no_ctx = RawExport(ms1, cr1, sr1, "EXPORTER-test", empty, false, 40);
    MEDIA_CHECK(zero_ctx != no_ctx);
    MEDIA_CHECK_GE(DifferentBytes(zero_ctx, no_ctx), std::size_t{32});

    std::printf("[dtls] exporter context/no-context vectors OK\n");
}

// ---------------------------------------------------------------------------
// 2. 确定性与雪崩
// ---------------------------------------------------------------------------

void TestExportDeterminismAndAvalanche() {
    const std::vector<std::uint8_t> ms = MasterSecretV1();
    const std::vector<std::uint8_t> cr = ClientRandomV1();
    const std::vector<std::uint8_t> sr = ServerRandomV1();
    const auto baseline =
        Concat(ExportOrEmpty(ms, cr, sr, SrtpProtectionProfile::kAes128CmHmacSha1_80));
    const auto repeat =
        Concat(ExportOrEmpty(ms, cr, sr, SrtpProtectionProfile::kAes128CmHmacSha1_80));
    CheckBytes("deterministic", repeat, baseline);

    // master_secret 的 48 个位置逐字节改 1 位。
    for (std::size_t i = 0; i < ms.size(); ++i) {
        std::vector<std::uint8_t> mutated = ms;
        mutated[i] = static_cast<std::uint8_t>(mutated[i] ^ 0x01U);
        const auto output =
            Concat(ExportOrEmpty(mutated, cr, sr, SrtpProtectionProfile::kAes128CmHmacSha1_80));
        MEDIA_CHECK(output != baseline);
        MEDIA_CHECK_GE(DifferentBytes(output, baseline), std::size_t{50});
    }
    // client_random / server_random 各 32 个位置。
    for (std::size_t i = 0; i < cr.size(); ++i) {
        std::vector<std::uint8_t> mutated = cr;
        mutated[i] = static_cast<std::uint8_t>(mutated[i] ^ 0x80U);
        const auto output =
            Concat(ExportOrEmpty(ms, mutated, sr, SrtpProtectionProfile::kAes128CmHmacSha1_80));
        MEDIA_CHECK(output != baseline);
        MEDIA_CHECK_GE(DifferentBytes(output, baseline), std::size_t{50});
    }
    for (std::size_t i = 0; i < sr.size(); ++i) {
        std::vector<std::uint8_t> mutated = sr;
        mutated[i] = static_cast<std::uint8_t>(mutated[i] ^ 0x80U);
        const auto output =
            Concat(ExportOrEmpty(ms, cr, mutated, SrtpProtectionProfile::kAes128CmHmacSha1_80));
        MEDIA_CHECK(output != baseline);
        MEDIA_CHECK_GE(DifferentBytes(output, baseline), std::size_t{50});
    }

    // 不同 profile：长度不同，且同长度前缀不应相等（GCM 与 AES-CM 的 key/salt 切分不同）。
    const auto gcm =
        Concat(ExportOrEmpty(ms, cr, sr, SrtpProtectionProfile::kAeadAes128Gcm));
    MEDIA_CHECK(gcm.size() != baseline.size());
    MEDIA_CHECK(gcm != baseline);

    std::printf("[dtls] avalanche: 48+32+32 mutations, all >= 50/60 bytes differ\n");
}

// ---------------------------------------------------------------------------
// 3. 切分 + 失败语义
// ---------------------------------------------------------------------------

void TestExportSplitAndInvalidArguments() {
    const std::vector<std::uint8_t> ms = MasterSecretV1();
    const std::vector<std::uint8_t> cr = ClientRandomV1();
    const std::vector<std::uint8_t> sr = ServerRandomV1();

    struct Case {
        SrtpProtectionProfile profile;
        std::size_t key;
        std::size_t salt;
    };
    const Case cases[] = {
        {SrtpProtectionProfile::kAes128CmHmacSha1_80, 16, 14},
        {SrtpProtectionProfile::kAes128CmHmacSha1_32, 16, 14},
        {SrtpProtectionProfile::kAeadAes128Gcm, 16, 12},
        {SrtpProtectionProfile::kAeadAes256Gcm, 32, 12},
    };
    for (const Case& item : cases) {
        const SrtpKeyingMaterial material = ExportOrEmpty(ms, cr, sr, item.profile);
        MEDIA_CHECK_EQ(material.profile, item.profile);
        MEDIA_CHECK_EQ(material.client_write_master_key.size(), item.key);
        MEDIA_CHECK_EQ(material.server_write_master_key.size(), item.key);
        MEDIA_CHECK_EQ(material.client_write_master_salt.size(), item.salt);
        MEDIA_CHECK_EQ(material.server_write_master_salt.size(), item.salt);
        MEDIA_CHECK_EQ(material.total_bytes(), 2U * (item.key + item.salt));

        const auto raw = RawExport(ms, cr, sr, kDtlsSrtpExporterLabel, {}, false,
                                   SrtpKeyingMaterialBytes(item.profile));
        CheckBytes("split == raw exporter", Concat(material), raw);

        // client/server 两端用同一组 random 导出，材料必须完全一致。
        const SrtpKeyingMaterial again = ExportOrEmpty(ms, cr, sr, item.profile);
        CheckBytes("two peers identical", Concat(again), Concat(material));
    }

    // 失败时 out 保持原值（不能把半套密钥交给调用方）。
    SrtpKeyingMaterial sentinel;
    sentinel.profile = SrtpProtectionProfile::kAeadAes256Gcm;
    sentinel.client_write_master_key = {0xAA, 0xBB};
    std::vector<std::uint8_t> bad_secret = ms;
    bad_secret.pop_back();
    const SrtpKeyExportStatus short_secret =
        ExportSrtpKeys(bad_secret.data(), bad_secret.size(), cr.data(), cr.size(), sr.data(),
                       sr.size(), SrtpProtectionProfile::kAes128CmHmacSha1_80, &sentinel);
    MEDIA_CHECK_EQ(short_secret, SrtpKeyExportStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(sentinel.profile, SrtpProtectionProfile::kAeadAes256Gcm);
    MEDIA_CHECK_EQ(sentinel.client_write_master_key.size(), std::size_t{2});

    MEDIA_CHECK_EQ(ExportSrtpKeys(ms.data(), ms.size(), cr.data(), cr.size(), sr.data(), sr.size(),
                                  SrtpProtectionProfile::kAes128CmHmacSha1_80, nullptr),
                   SrtpKeyExportStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(ExportSrtpKeys(nullptr, ms.size(), cr.data(), cr.size(), sr.data(), sr.size(),
                                  SrtpProtectionProfile::kAes128CmHmacSha1_80, &sentinel),
                   SrtpKeyExportStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(ExportSrtpKeys(ms.data(), ms.size(), cr.data(), cr.size() - 1U, sr.data(),
                                  sr.size(), SrtpProtectionProfile::kAes128CmHmacSha1_80,
                                  &sentinel),
                   SrtpKeyExportStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(ExportSrtpKeys(ms.data(), ms.size(), cr.data(), cr.size(), sr.data(),
                                  sr.size() + 1U, SrtpProtectionProfile::kAes128CmHmacSha1_80,
                                  &sentinel),
                   SrtpKeyExportStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(ExportSrtpKeys(ms.data(), ms.size(), cr.data(), cr.size(), sr.data(), sr.size(),
                                  static_cast<SrtpProtectionProfile>(0x0003), &sentinel),
                   SrtpKeyExportStatus::kUnknownProfile);

    // 通用 exporter 的参数校验。
    MEDIA_CHECK_EQ(ExportTlsKeyingMaterial(ms.data(), ms.size(), "", cr.data(), cr.size(),
                                           sr.data(), sr.size(), nullptr, 0, false, nullptr, 0),
                   SrtpKeyExportStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(ExportTlsKeyingMaterial(ms.data(), ms.size(), "label", cr.data(), cr.size(),
                                           sr.data(), sr.size(), nullptr, 0, false, nullptr, 1),
                   SrtpKeyExportStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(ExportTlsKeyingMaterial(ms.data(), ms.size(), "label", cr.data(), cr.size(),
                                           sr.data(), sr.size(), nullptr, 70000, true, nullptr, 0),
                   SrtpKeyExportStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(ExportTlsKeyingMaterial(ms.data(), ms.size(), "label", cr.data(), cr.size(),
                                           sr.data(), sr.size(), nullptr, 1, true, nullptr, 0),
                   SrtpKeyExportStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(ExportTlsKeyingMaterial(ms.data(), ms.size(), "label", cr.data(), cr.size(),
                                           sr.data(), sr.size(), nullptr, 0, false, nullptr, 0),
                   SrtpKeyExportStatus::kOk);

    // Clear() 清零并释放。
    SrtpKeyingMaterial clearable = ExportOrEmpty(ms, cr, sr,
                                                 SrtpProtectionProfile::kAes128CmHmacSha1_80);
    clearable.Clear();
    MEDIA_CHECK_EQ(clearable.total_bytes(), std::size_t{0});
    MEDIA_CHECK(clearable.client_write_master_key.empty());

    std::printf("[dtls] split order + invalid-argument semantics OK\n");
}

// ---------------------------------------------------------------------------
// 4. a=use_srtp 解析
// ---------------------------------------------------------------------------

void TestUseSrtpPositives() {
    UseSrtpAttribute parsed;

    // 正例 1：RFC 5764 规范名，无 MKI。
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute("a=use_srtp:SRTP_AES128_CM_HMAC_SHA1_80",
                                         kAllSrtpProfilesMask, &parsed),
                   UseSrtpParseStatus::kOk);
    MEDIA_CHECK_EQ(parsed.profiles.size(), std::size_t{1});
    MEDIA_CHECK_EQ(parsed.profiles[0], SrtpProtectionProfile::kAes128CmHmacSha1_80);
    MEDIA_CHECK(!parsed.has_mki);
    MEDIA_CHECK(parsed.mki.empty());

    // 正例 2：两个规范名，顺序即偏好。
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute(
                       "a=use_srtp:SRTP_AES128_CM_HMAC_SHA1_80 SRTP_AES128_CM_HMAC_SHA1_32",
                       kAllSrtpProfilesMask, &parsed),
                   UseSrtpParseStatus::kOk);
    MEDIA_CHECK_EQ(parsed.profiles.size(), std::size_t{2});
    MEDIA_CHECK_EQ(parsed.profiles[0], SrtpProtectionProfile::kAes128CmHmacSha1_80);
    MEDIA_CHECK_EQ(parsed.profiles[1], SrtpProtectionProfile::kAes128CmHmacSha1_32);

    // 正例 3：SDP 别名（浏览器写法）+ GCM。
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute(
                       "a=use_srtp:SRTP_AES128_CM_SHA1_80 SRTP_AEAD_AES_128_GCM",
                       kAllSrtpProfilesMask, &parsed),
                   UseSrtpParseStatus::kOk);
    MEDIA_CHECK_EQ(parsed.profiles.size(), std::size_t{2});
    MEDIA_CHECK_EQ(parsed.profiles[0], SrtpProtectionProfile::kAes128CmHmacSha1_80);
    MEDIA_CHECK_EQ(parsed.profiles[1], SrtpProtectionProfile::kAeadAes128Gcm);

    // 正例 4：AEAD-256 + 十六进制 MKI。
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute(
                       "a=use_srtp:SRTP_AEAD_AES_256_GCM 0123456789ABCDEF",
                       kAllSrtpProfilesMask, &parsed),
                   UseSrtpParseStatus::kOk);
    MEDIA_CHECK_EQ(parsed.profiles.size(), std::size_t{1});
    MEDIA_CHECK_EQ(parsed.profiles[0], SrtpProtectionProfile::kAeadAes256Gcm);
    MEDIA_CHECK(parsed.has_mki);
    CheckBytes("mki 8B", parsed.mki, HexToBytes("0123456789abcdef"));

    // 正例 5：前后空白/Tab、连续空格、0x 前缀、小写 hex。
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute(
                       "  a=use_srtp:\tSRTP_AES128_CM_SHA1_32  SRTP_AEAD_AES_128_GCM   0x00ff  ",
                       kAllSrtpProfilesMask, &parsed),
                   UseSrtpParseStatus::kOk);
    MEDIA_CHECK_EQ(parsed.profiles.size(), std::size_t{2});
    MEDIA_CHECK_EQ(parsed.profiles[0], SrtpProtectionProfile::kAes128CmHmacSha1_32);
    MEDIA_CHECK_EQ(parsed.profiles[1], SrtpProtectionProfile::kAeadAes128Gcm);
    CheckBytes("mki 2B", parsed.mki, HexToBytes("00ff"));

    // 仅接受以 use_srtp: 开头的完整属性；其他 a= 属性必须拒绝。
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute("a=crypto:1 AES_CM_128_HMAC_SHA1_80 inline:AAAA",
                                         kAllSrtpProfilesMask, &parsed),
                   UseSrtpParseStatus::kMalformed);

    std::printf("[dtls] use_srtp positives: 5/5 OK\n");
}

void TestUseSrtpNegatives() {
    UseSrtpAttribute sentinel;
    sentinel.profiles = {SrtpProtectionProfile::kAeadAes256Gcm};
    sentinel.has_mki = true;
    sentinel.mki = {0xDE, 0xAD};

    // 反例 1：空输入。
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute("", kAllSrtpProfilesMask, &sentinel),
                   UseSrtpParseStatus::kEmpty);
    // 反例 2：未知 profile。
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute("a=use_srtp:SRTP_FOO", kAllSrtpProfilesMask, &sentinel),
                   UseSrtpParseStatus::kUnknownProfile);
    // 反例 3：语法合法但本端不支持（只支持 AES-CM-80）。
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute(
                       "a=use_srtp:SRTP_AES128_CM_SHA1_32",
                       SrtpProfileMaskBit(SrtpProtectionProfile::kAes128CmHmacSha1_80), &sentinel),
                   UseSrtpParseStatus::kNoSupportedProfile);
    // 反例 4：MKI 是奇数位十六进制。
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute("a=use_srtp:SRTP_AES128_CM_SHA1_80 abc",
                                         kAllSrtpProfilesMask, &sentinel),
                   UseSrtpParseStatus::kInvalidMki);
    // 反例 5：重复 profile。
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute(
                       "a=use_srtp:SRTP_AES128_CM_SHA1_80 SRTP_AES128_CM_SHA1_80",
                       kAllSrtpProfilesMask, &sentinel),
                   UseSrtpParseStatus::kDuplicateProfile);

    // 失败时 out 保持原值。
    MEDIA_CHECK_EQ(sentinel.profiles.size(), std::size_t{1});
    MEDIA_CHECK_EQ(sentinel.profiles[0], SrtpProtectionProfile::kAeadAes256Gcm);
    MEDIA_CHECK(sentinel.has_mki);
    MEDIA_CHECK_EQ(sentinel.mki.size(), std::size_t{2});

    // 额外边界：MKI 后跟 profile、只有 MKI、空支持位图、0x 后非 hex。
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute(
                       "a=use_srtp:0123 SRTP_AES128_CM_SHA1_80", kAllSrtpProfilesMask, &sentinel),
                   UseSrtpParseStatus::kInvalidMki);
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute("a=use_srtp:0123", kAllSrtpProfilesMask, &sentinel),
                   UseSrtpParseStatus::kMissingProfile);
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute("a=use_srtp:SRTP_AES128_CM_SHA1_80", 0U, &sentinel),
                   UseSrtpParseStatus::kNoSupportedProfile);
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute("a=use_srtp:SRTP_AES128_CM_SHA1_80 0xzz",
                                         kAllSrtpProfilesMask, &sentinel),
                   UseSrtpParseStatus::kInvalidMki);
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute("a=use_srtp:SRTP_AES128_CM_SHA1_80\n",
                                         kAllSrtpProfilesMask, &sentinel),
                   UseSrtpParseStatus::kMalformed);

    // MKI 255 字节接受、256 字节拒绝。
    std::string max_mki(510, 'a');
    const std::string max_line = "a=use_srtp:SRTP_AES128_CM_SHA1_80 " + max_mki;
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute(max_line, kAllSrtpProfilesMask, &sentinel),
                   UseSrtpParseStatus::kOk);
    MEDIA_CHECK_EQ(sentinel.mki.size(), std::size_t{255});

    std::string over_mki(512, 'a');
    const std::string over_line = "a=use_srtp:SRTP_AES128_CM_SHA1_80 " + over_mki;
    MEDIA_CHECK_EQ(ParseUseSrtpAttribute(over_line, kAllSrtpProfilesMask, &sentinel),
                   UseSrtpParseStatus::kInvalidMki);

    MEDIA_CHECK_EQ(std::string_view(UseSrtpParseStatusName(UseSrtpParseStatus::kOk)),
                   std::string_view("ok"));
    MEDIA_CHECK_EQ(std::string_view(UseSrtpParseStatusName(UseSrtpParseStatus::kNoSupportedProfile)),
                   std::string_view("no_supported_profile"));

    std::printf("[dtls] use_srtp negatives + MKI boundaries OK\n");
}

// ---------------------------------------------------------------------------
// 5. null DTLS 后端
// ---------------------------------------------------------------------------

void TestNullTransport() {
    if (DtlsBackendAvailable()) {
        // T2-1 之后默认构建（有 OpenSSL）走真实后端：null 后端的
        // 「平台不支持」语义不再适用，真实握手路径由 media_test_dtls_handshake
        // 覆盖；这里只断言工厂选择了真实实现、且配置错误仍显式失败。
        std::unique_ptr<DtlsTransport> real = CreateDtlsTransport();
        MEDIA_CHECK(real != nullptr);
        MEDIA_CHECK(dynamic_cast<NullDtlsTransport*>(real.get()) == nullptr);
        MEDIA_CHECK_EQ(real->state(), DtlsState::kNew);
        const DtlsConfig no_credentials = MakeValidConfig();
        MEDIA_CHECK_EQ(ValidateDtlsConfig(no_credentials), DtlsStatus::kOk);
        MEDIA_CHECK_EQ(real->Start(no_credentials), DtlsStatus::kInvalidArgument);
        MEDIA_CHECK_EQ(real->state(), DtlsState::kNew);
        MEDIA_CHECK_EQ(real->Step(), DtlsStatus::kWrongState);
        std::size_t drained = 0;
        std::uint8_t outgoing[16] = {};
        MEDIA_CHECK_EQ(real->DrainOutgoing(outgoing, sizeof(outgoing), &drained),
                       DtlsStatus::kWrongState);
        std::printf("[dtls] libssl backend present; null-backend assertions skipped\n");
        return;
    }

    MEDIA_CHECK(!DtlsBackendAvailable());

    std::unique_ptr<DtlsTransport> transport = CreateDtlsTransport();
    MEDIA_CHECK(transport != nullptr);
    MEDIA_CHECK(dynamic_cast<NullDtlsTransport*>(transport.get()) != nullptr);
    MEDIA_CHECK_EQ(transport->state(), DtlsState::kNew);
    MEDIA_CHECK_EQ(std::string_view(DtlsStateName(transport->state())), std::string_view("new"));

    const DtlsConfig config = MakeValidConfig();
    MEDIA_CHECK_EQ(ValidateDtlsConfig(config), DtlsStatus::kOk);
    DtlsConfig server_config = config;
    server_config.role = DtlsRole::kServer;
    MEDIA_CHECK_EQ(ValidateDtlsConfig(server_config), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(transport->Start(config), DtlsStatus::kPlatformUnsupported);
    MEDIA_CHECK_EQ(transport->state(), DtlsState::kNew);
    MEDIA_CHECK(transport->state() != DtlsState::kConnected);
    MEDIA_CHECK_EQ(transport->Step(), DtlsStatus::kPlatformUnsupported);
    MEDIA_CHECK_EQ(transport->state(), DtlsState::kNew);

    SrtpProtectionProfile profile = SrtpProtectionProfile::kAeadAes256Gcm;
    MEDIA_CHECK_EQ(transport->NegotiatedSrtpProfile(&profile), DtlsStatus::kPlatformUnsupported);
    MEDIA_CHECK_EQ(profile, SrtpProtectionProfile::kAeadAes256Gcm);
    MEDIA_CHECK_EQ(transport->NegotiatedSrtpProfile(nullptr), DtlsStatus::kInvalidArgument);

    std::uint8_t buffer[60] = {};
    MEDIA_CHECK_EQ(transport->ExportKeyingMaterial(kDtlsSrtpExporterLabel, nullptr, 0, false,
                                                   buffer, sizeof(buffer)),
                   DtlsStatus::kPlatformUnsupported);
    MEDIA_CHECK_EQ(transport->ExportKeyingMaterial("", nullptr, 0, false, buffer, sizeof(buffer)),
                   DtlsStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(transport->ExportKeyingMaterial("label", nullptr, 0, false, nullptr, 1),
                   DtlsStatus::kInvalidArgument);

    const std::uint8_t datagram[4] = {0x16, 0xFE, 0xFD, 0x00};
    MEDIA_CHECK_EQ(transport->Send(datagram, sizeof(datagram)), DtlsStatus::kPlatformUnsupported);
    MEDIA_CHECK_EQ(transport->Receive(datagram, sizeof(datagram)),
                   DtlsStatus::kPlatformUnsupported);
    MEDIA_CHECK_EQ(transport->Send(nullptr, 0), DtlsStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(transport->Receive(nullptr, 0), DtlsStatus::kInvalidArgument);

    // 配置校验：空 profile / 重复 profile / 坏指纹 / 非法枚举。
    DtlsConfig invalid = config;
    invalid.srtp_profiles.clear();
    MEDIA_CHECK_EQ(ValidateDtlsConfig(invalid), DtlsStatus::kInvalidArgument);
    MEDIA_CHECK_EQ(transport->Start(invalid), DtlsStatus::kInvalidArgument);

    invalid = config;
    invalid.srtp_profiles.push_back(SrtpProtectionProfile::kAes128CmHmacSha1_80);
    MEDIA_CHECK_EQ(ValidateDtlsConfig(invalid), DtlsStatus::kInvalidArgument);

    invalid = config;
    invalid.remote_fingerprint = "sha-256 00:11:22";
    MEDIA_CHECK_EQ(ValidateDtlsConfig(invalid), DtlsStatus::kInvalidArgument);

    // P2-03：指纹格式与 G2 统一为「恰好 103 字符」。
    // 规范值（`sha-256 ` + 32 组两位 hex）必须被接受。
    DtlsConfig canonical = config;
    canonical.remote_fingerprint = MakeFingerprint();
    MEDIA_CHECK_EQ(canonical.remote_fingerprint.size(), std::size_t{103});
    MEDIA_CHECK_EQ(ValidateDtlsConfig(canonical), DtlsStatus::kOk);

    // 算法名大小写不敏感（RFC 8122 语义不变）。
    canonical.remote_fingerprint = "SHA-256 " + MakeFingerprint().substr(8);
    MEDIA_CHECK_EQ(ValidateDtlsConfig(canonical), DtlsStatus::kOk);

    // 旧实现 Trim + 跳过多余空格，会接受下面这些非规范串；统一口径后必须拒绝。
    const std::string canonical_hex = MakeFingerprint().substr(8);
    const std::string non_canonical_fingerprints[] = {
        "sha-256  " + canonical_hex,          // 104 字符：多一个空格
        "sha-256 " + canonical_hex + " ",     // 104 字符：尾随空格
        " sha-256 " + canonical_hex,          // 104 字符：前导空格
        "sha-256\t" + canonical_hex,          // 103 字符但分隔符是 tab
        "sha-256 " + canonical_hex + ":00",   // 105 字符：33 组
    };
    for (const std::string& value : non_canonical_fingerprints) {
        DtlsConfig rejected = config;
        rejected.remote_fingerprint = value;
        MEDIA_CHECK(ValidateDtlsConfig(rejected) == DtlsStatus::kInvalidArgument);
    }

    invalid = config;
    invalid.srtp_profiles = {static_cast<SrtpProtectionProfile>(0x0003)};
    MEDIA_CHECK_EQ(ValidateDtlsConfig(invalid), DtlsStatus::kInvalidArgument);

    invalid = config;
    invalid.role = static_cast<DtlsRole>(9);
    MEDIA_CHECK_EQ(ValidateDtlsConfig(invalid), DtlsStatus::kInvalidArgument);

    // 与 G2 身份衔接：非空证书 DER 的 DtlsIdentity 被接受（返回平台不支持而非参数错）。
    DtlsIdentity identity;
    identity.certificate_der = {0x30, 0x00};
    identity.fingerprint = MakeFingerprint();
    DtlsConfig with_identity = config;
    with_identity.local_identity = &identity;
    MEDIA_CHECK_EQ(ValidateDtlsConfig(with_identity), DtlsStatus::kOk);
    MEDIA_CHECK_EQ(transport->Start(with_identity), DtlsStatus::kPlatformUnsupported);

    // 空证书 DER 的身份是非法的。
    DtlsIdentity empty_identity;
    DtlsConfig bad_identity = config;
    bad_identity.local_identity = &empty_identity;
    MEDIA_CHECK_EQ(ValidateDtlsConfig(bad_identity), DtlsStatus::kInvalidArgument);

    MEDIA_CHECK_EQ(std::string_view(DtlsStatusName(DtlsStatus::kPlatformUnsupported)),
                   std::string_view("platform_unsupported"));
    MEDIA_CHECK_EQ(std::string_view(DtlsRoleName(DtlsRole::kClient)), std::string_view("client"));
    MEDIA_CHECK_EQ(std::string_view(DtlsRoleName(DtlsRole::kServer)), std::string_view("server"));
    MEDIA_CHECK_EQ(std::string_view(DtlsStateName(DtlsState::kFailed)), std::string_view("failed"));

    // 工厂每次返回独立对象（无共享状态）。
    std::unique_ptr<DtlsTransport> second = CreateDtlsTransport();
    MEDIA_CHECK(second != nullptr);
    MEDIA_CHECK(second.get() != transport.get());

    std::printf("[dtls] null transport: Start/Step/Export/Send/Receive -> unsupported\n");
}

}  // namespace

int main() {
    std::printf("[dtls] G6 DTLS skeleton: srtp export / use_srtp / null transport\n");
    TestExportKnownVectors();
    TestExportContextVectors();
    TestExportDeterminismAndAvalanche();
    TestExportSplitAndInvalidArguments();
    TestUseSrtpPositives();
    TestUseSrtpNegatives();
    TestNullTransport();
    return media_test::Finish("test_dtls");
}
