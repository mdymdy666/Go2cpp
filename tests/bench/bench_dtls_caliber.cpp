/**
 * @file bench_dtls_caliber.cpp
 * @brief DTLS 握手同口径基准：项目 `DtlsTransport` vs 同版本 libssl 裸驱动。
 *
 * ## 为什么需要这个 bench
 * `bench_media_bcd dtls` 的 4.13×（208 µs vs 50.4 µs）是**口径不同**的比值：
 * 项目侧计时包含 `Start()` 内的 `SSL_CTX_new` + PSK/SRTP 配置 + `SSL_new` +
 * memory BIO 创建 + `use_srtp` 扩展协商；裸对照只计 `SSL_do_handshake` 泵，
 * `SSL_CTX_new`/`SSL_new`/`BIO_new` 全在计时窗口外。两个数字不能直接相除。
 *
 * 本 bench 定义两个**严格同口径**的对比：
 * - **A 口径（只握手）**：窗口 = 「创建全部对象 + 泵到双方握手完成」，
 *   不含 `export_keying_material`；双方都配置 `use_srtp`（项目 API 强制，
 *   裸侧显式加 `SSL_CTX_set_tlsext_use_srtp` 对齐）。另报
 *   `bare_nosrtp`（旧 52.9 µs 的口径）作为历史参考，**不参与判定**。
 * - **B 口径（完整）**：A + 双方各一次
 *   `SSL_export_keying_material("EXTRACTOR-dtls_srtp", 60 B)`。
 *
 * 另给阶段拆分（ctx 创建 / SSL+BIO 创建 / 泵 / 导出），用于归因与「理论下限」
 * 证据；裸侧另测「复用 ctx、只新建 SSL+BIO」的 pump 下限。
 *
 * 口径自证：`BENCH_OLD_CALIBER=1` 时把裸侧 ctx 创建移出计时窗口（复现旧
 * `bench_media_bcd` 的 52.9 µs 口径），A 比值应跳到 ~3.5-4×；不设该变量即
 * 同口径（~1.0×）。这是「改坏 → 红 → 还原 → 绿」的测量变异，不改变产品代码。
 *
 * ## 用法
 * ```
 *   taskset -c 2 ./bench_dtls_caliber            # 5 轮 × 200 次，A/B 两口径
 *   taskset -c 2 ./bench_dtls_caliber 5 400      # 轮数 / 每轮次数
 * ```
 * 每条样本取当轮中位；轮间 CV = 样本标准差(n-1)/均值。
 *
 * @author go2cpp contributors
 * @date 2026-11-29
 * @copyright MIT License
 */

#include <openssl/bio.h>
#include <openssl/dtls1.h>
#include <openssl/err.h>
#include <openssl/ssl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "go2cpp/media/dtls_transport.hpp"

namespace {

using namespace go2cpp::media;
using Clock = std::chrono::steady_clock;

constexpr int kDefaultRounds = 5;
constexpr int kDefaultInner = 200;
constexpr int kMaxPumpRounds = 100;
constexpr std::size_t kKeyMaterialBytes = 60;
constexpr std::size_t kRecordBufferBytes = 4096;

double NsBetween(Clock::time_point from, Clock::time_point to) {
    return static_cast<double>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(to - from).count());
}

double Median(std::vector<double> values) {
    if (values.empty()) {
        return -1.0;
    }
    std::sort(values.begin(), values.end());
    const std::size_t n = values.size();
    return n % 2 == 1 ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
}

double CvPercent(const std::vector<double>& values) {
    if (values.size() < 2) {
        return 0.0;
    }
    double sum = 0.0;
    for (const double value : values) {
        sum += value;
    }
    const double mean = sum / static_cast<double>(values.size());
    double variance = 0.0;
    for (const double value : values) {
        variance += (value - mean) * (value - mean);
    }
    variance /= static_cast<double>(values.size() - 1);
    return mean == 0.0 ? 0.0 : std::sqrt(variance) / mean * 100.0;
}

void PrintSeries(const char* label, const std::vector<double>& medians) {
    std::printf("[caliber] %-34s rounds=%zu", label, medians.size());
    for (const double value : medians) {
        std::printf(" %.1f", value);
    }
    std::printf(" median=%.1f cv_pct=%.3f\n", Median(medians), CvPercent(medians));
}

std::vector<std::uint8_t> MakePskKey() {
    std::vector<std::uint8_t> key(16);
    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<std::uint8_t>(0x11U + i * 7U);
    }
    return key;
}

// ---------------------------------------------------------------------------
// 阶段计时结构
// ---------------------------------------------------------------------------

struct Phases {
    double create_ns = 0.0;  ///< ctx 创建（含 proto/cipher/PSK/use_srtp 配置）
    double ssl_ns = 0.0;     ///< SSL_new + memory BIO 创建 + set_bio/state
    double pump_ns = 0.0;    ///< 泵到双方握手完成
    double export_ns = 0.0;  ///< 双方各导出 60 B
    double Total() const { return create_ns + ssl_ns + pump_ns + export_ns; }
};

// ---------------------------------------------------------------------------
// 项目侧：DtlsTransport
// ---------------------------------------------------------------------------

struct ProjectFixture {
    std::vector<std::uint8_t> key = MakePskKey();
    DtlsPskCredentials client_psk{"go2cpp-psk", {}};
    DtlsPskCredentials server_psk{"go2cpp-psk", {}};
    std::unique_ptr<DtlsTransport> client = CreateDtlsTransport();
    std::unique_ptr<DtlsTransport> server = CreateDtlsTransport();
    DtlsConfig client_config;
    DtlsConfig server_config;

    ProjectFixture() {
        client_psk.key = key;
        server_psk.key = key;
        client_config.role = DtlsRole::kClient;
        client_config.srtp_profiles = {SrtpProtectionProfile::kAes128CmHmacSha1_80};
        client_config.psk = &client_psk;
        server_config.role = DtlsRole::kServer;
        server_config.srtp_profiles = {SrtpProtectionProfile::kAes128CmHmacSha1_80};
        server_config.psk = &server_psk;
    }
};

/// 模拟真实调用方：drain 双向 → 各自 Step 一次，循环到 connected。
bool PumpProject(ProjectFixture* fixture) {
    std::array<std::uint8_t, 2048> buffer{};
    for (int round = 0; round < kMaxPumpRounds; ++round) {
        for (int side = 0; side < 2; ++side) {
            DtlsTransport& from = side == 0 ? *fixture->client : *fixture->server;
            DtlsTransport& to = side == 0 ? *fixture->server : *fixture->client;
            for (;;) {
                std::size_t size = 0;
                if (from.DrainOutgoing(buffer.data(), buffer.size(), &size) != DtlsStatus::kOk) {
                    break;
                }
                if (to.Receive(buffer.data(), size) != DtlsStatus::kOk) {
                    return false;
                }
            }
        }
        fixture->client->Step();
        fixture->server->Step();
        if (fixture->client->state() == DtlsState::kConnected &&
            fixture->server->state() == DtlsState::kConnected) {
            return true;
        }
        if (fixture->client->state() == DtlsState::kFailed ||
            fixture->server->state() == DtlsState::kFailed) {
            return false;
        }
    }
    return false;
}

/// 跑一次项目侧握手（可选导出），阶段耗时写入 `phases`。
bool RunProjectOnce(bool with_export, Phases* phases) {
    if (!DtlsBackendAvailable()) {
        return false;
    }
    ProjectFixture fixture;
    const auto t0 = Clock::now();
    const bool started = fixture.client->Start(fixture.client_config) == DtlsStatus::kOk &&
                         fixture.server->Start(fixture.server_config) == DtlsStatus::kOk;
    const auto t1 = Clock::now();
    if (!started) {
        return false;
    }
    const bool pumped = PumpProject(&fixture);
    const auto t2 = Clock::now();
    bool exported = true;
    if (with_export && pumped) {
        std::array<std::uint8_t, kKeyMaterialBytes> client_key{};
        std::array<std::uint8_t, kKeyMaterialBytes> server_key{};
        exported =
            fixture.client->ExportKeyingMaterial(kDtlsSrtpExporterLabel, nullptr, 0, false,
                                                client_key.data(), client_key.size()) ==
                DtlsStatus::kOk &&
            fixture.server->ExportKeyingMaterial(kDtlsSrtpExporterLabel, nullptr, 0, false,
                                                server_key.data(), server_key.size()) ==
                DtlsStatus::kOk;
        // 导出结果必须非全零，否则「成功」是假的。
        bool nonzero = false;
        for (const std::uint8_t byte : client_key) {
            nonzero = nonzero || byte != 0;
        }
        exported = exported && nonzero;
    }
    const auto t3 = Clock::now();
    // 项目 Start() 内部完成 ctx+SSL+BIO 创建与首条记录，无法再拆；全部记入 create_ns。
    phases->create_ns = NsBetween(t0, t1);
    phases->ssl_ns = 0.0;
    phases->pump_ns = NsBetween(t1, t2);
    phases->export_ns = NsBetween(t2, t3);
    return pumped && exported;
}

// ---------------------------------------------------------------------------
// 裸 libssl 侧：同一 libssl、同样 memory BIO、同样调用序列
// ---------------------------------------------------------------------------

const std::vector<std::uint8_t>& BarePsk() {
    static const std::vector<std::uint8_t> key = MakePskKey();
    return key;
}

unsigned int BareClientPsk(SSL*, const char*, char* identity, unsigned int max_identity_len,
                           unsigned char* psk, unsigned int max_psk_len) {
    const std::vector<std::uint8_t>& key = BarePsk();
    const char* name = "go2cpp-psk";
    if (std::strlen(name) + 1U > max_identity_len || key.size() > max_psk_len) {
        return 0;
    }
    std::memcpy(identity, name, std::strlen(name) + 1U);
    std::memcpy(psk, key.data(), key.size());
    return static_cast<unsigned int>(key.size());
}

unsigned int BareServerPsk(SSL*, const char* identity, unsigned char* psk,
                           unsigned int max_psk_len) {
    const std::vector<std::uint8_t>& key = BarePsk();
    if (identity == nullptr || std::strcmp(identity, "go2cpp-psk") != 0 ||
        key.size() > max_psk_len) {
        return 0;
    }
    std::memcpy(psk, key.data(), key.size());
    return static_cast<unsigned int>(key.size());
}

/// 裸侧全套对象。BIO 所有权在 `SSL_set_bio` 后归 SSL，析构只释放 SSL/CTX。
struct BareFixture {
    SSL_CTX* client_ctx = nullptr;
    SSL_CTX* server_ctx = nullptr;
    SSL* client = nullptr;
    SSL* server = nullptr;
    BIO* client_in = nullptr;   ///< SSL 拥有
    BIO* client_out = nullptr;  ///< SSL 拥有
    BIO* server_in = nullptr;   ///< SSL 拥有
    BIO* server_out = nullptr;  ///< SSL 拥有

    bool owns_ctx = true;

    ~BareFixture() {
        if (client != nullptr) {
            SSL_free(client);  // 同时释放已转移的 BIO
        }
        if (server != nullptr) {
            SSL_free(server);
        }
        if (owns_ctx) {
            SSL_CTX_free(client_ctx);
            SSL_CTX_free(server_ctx);
        }
    }
};

bool ConfigureCtx(SSL_CTX* ctx, bool with_srtp) {
    if (SSL_CTX_set_min_proto_version(ctx, DTLS1_2_VERSION) != 1 ||
        SSL_CTX_set_max_proto_version(ctx, DTLS1_2_VERSION) != 1) {
        return false;
    }
    if (SSL_CTX_set_cipher_list(ctx, "PSK-AES128-GCM-SHA256") != 1) {
        return false;
    }
    if (with_srtp &&
        SSL_CTX_set_tlsext_use_srtp(ctx, "SRTP_AES128_CM_SHA1_80") != 0) {
        return false;
    }
    // 项目侧固定 MTU，裸侧对齐，避免分片判断差异。
    SSL_CTX_set_options(ctx, SSL_OP_NO_QUERY_MTU);
    return true;
}

/// 创建两个 ctx（不含 SSL/BIO）。失败返回 false。
bool CreateCtx(BareFixture* fixture, bool with_srtp) {
    fixture->client_ctx = SSL_CTX_new(DTLS_client_method());
    fixture->server_ctx = SSL_CTX_new(DTLS_server_method());
    if (fixture->client_ctx == nullptr || fixture->server_ctx == nullptr) {
        return false;
    }
    if (!ConfigureCtx(fixture->client_ctx, with_srtp) ||
        !ConfigureCtx(fixture->server_ctx, with_srtp)) {
        return false;
    }
    SSL_CTX_set_psk_client_callback(fixture->client_ctx, &BareClientPsk);
    SSL_CTX_set_psk_server_callback(fixture->server_ctx, &BareServerPsk);
    return true;
}

/// 在已有 ctx 上创建 SSL + 4 个 memory BIO 并接线（对应项目 Start 的 step4）。
bool CreateSsl(BareFixture* fixture) {
    fixture->client = SSL_new(fixture->client_ctx);
    fixture->server = SSL_new(fixture->server_ctx);
    if (fixture->client == nullptr || fixture->server == nullptr) {
        return false;
    }
    BIO* client_in = BIO_new(BIO_s_mem());
    BIO* client_out = BIO_new(BIO_s_mem());
    BIO* server_in = BIO_new(BIO_s_mem());
    BIO* server_out = BIO_new(BIO_s_mem());
    if (client_in == nullptr || client_out == nullptr || server_in == nullptr ||
        server_out == nullptr) {
        BIO_free(client_in);
        BIO_free(client_out);
        BIO_free(server_in);
        BIO_free(server_out);
        return false;
    }
    fixture->client_in = client_in;
    fixture->client_out = client_out;
    fixture->server_in = server_in;
    fixture->server_out = server_out;
    BIO_set_mem_eof_return(fixture->client_in, -1);
    BIO_set_mem_eof_return(fixture->server_in, -1);
    SSL_set_bio(fixture->client, fixture->client_in, fixture->client_out);
    SSL_set_bio(fixture->server, fixture->server_in, fixture->server_out);
    SSL_set_options(fixture->client, SSL_OP_NO_QUERY_MTU);
    SSL_set_options(fixture->server, SSL_OP_NO_QUERY_MTU);
    SSL_set_mtu(fixture->client, 1200);
    SSL_set_mtu(fixture->server, 1200);
    SSL_set_connect_state(fixture->client);
    SSL_set_accept_state(fixture->server);
    return true;
}

/// 与 `PumpProject` 完全同序：先 drain 双向，再各自 SSL_do_handshake 一次。
bool PumpBare(BareFixture* fixture) {
    std::array<unsigned char, kRecordBufferBytes> buffer{};
    for (int round = 0; round < kMaxPumpRounds; ++round) {
        for (int side = 0; side < 2; ++side) {
            BIO* from = side == 0 ? fixture->client_out : fixture->server_out;
            BIO* to = side == 0 ? fixture->server_in : fixture->client_in;
            for (;;) {
                const int bytes = BIO_read(from, buffer.data(), static_cast<int>(buffer.size()));
                if (bytes <= 0) {
                    break;
                }
                if (BIO_write(to, buffer.data(), bytes) != bytes) {
                    return false;
                }
            }
        }
        for (SSL* ssl : {fixture->client, fixture->server}) {
            ERR_clear_error();
            const int result = SSL_do_handshake(ssl);
            if (result != 1) {
                const int error = SSL_get_error(ssl, result);
                if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) {
                    return false;
                }
            }
        }
        if (SSL_is_init_finished(fixture->client) && SSL_is_init_finished(fixture->server)) {
            return true;
        }
    }
    return false;
}

bool ExportBare(BareFixture* fixture) {
    std::array<unsigned char, kKeyMaterialBytes> client_key{};
    std::array<unsigned char, kKeyMaterialBytes> server_key{};
    const bool ok =
        SSL_export_keying_material(fixture->client, client_key.data(), client_key.size(),
                                   kDtlsSrtpExporterLabel.data(),
                                   kDtlsSrtpExporterLabel.size(), nullptr, 0, 0) == 1 &&
        SSL_export_keying_material(fixture->server, server_key.data(), server_key.size(),
                                   kDtlsSrtpExporterLabel.data(),
                                   kDtlsSrtpExporterLabel.size(), nullptr, 0, 0) == 1;
    bool nonzero = false;
    for (const unsigned char byte : client_key) {
        nonzero = nonzero || byte != 0;
    }
    return ok && nonzero;
}

/// 裸侧：创建 ctx + SSL + BIO，泵到完成，可选导出；阶段耗时写入 `phases`。
/// `reuse_ctx` 为 true 时把 ctx 创建排除在计时之外（用调用方提供的 ctx）。
bool RunBareOnce(bool with_srtp, bool with_export, BareFixture* fixture, Phases* phases) {
    // 口径自证开关：`BENCH_OLD_CALIBER=1` 把 ctx 创建移到计时窗口外，复现旧
    // `bench_media_bcd` 的 52.9 µs 口径（仅用于证明 4.168× 的来源，不参与判定）。
    const bool old_caliber = std::getenv("BENCH_OLD_CALIBER") != nullptr;
    bool ctx_ok = true;
    if (old_caliber) {
        ctx_ok = CreateCtx(fixture, with_srtp);
        if (!ctx_ok) {
            return false;
        }
    }
    const auto t0 = Clock::now();
    if (!old_caliber) {
        ctx_ok = CreateCtx(fixture, with_srtp);
    }
    const auto t1 = Clock::now();
    if (!ctx_ok) {
        return false;
    }
    const bool ssl_ok = CreateSsl(fixture);
    const auto t2 = Clock::now();
    if (!ssl_ok) {
        return false;
    }
    const bool pumped = PumpBare(fixture);
    const auto t3 = Clock::now();
    bool exported = true;
    if (with_export && pumped) {
        exported = ExportBare(fixture);
    }
    // 与项目侧一致：use_srtp 必须真的协商成功，否则「同口径」是假的。
    const bool srtp_ok = !with_srtp || SSL_get_selected_srtp_profile(fixture->client) != nullptr;
    const auto t4 = Clock::now();
    phases->create_ns = NsBetween(t0, t1);
    phases->ssl_ns = NsBetween(t1, t2);
    phases->pump_ns = NsBetween(t2, t3);
    phases->export_ns = NsBetween(t3, t4);
    return pumped && exported && srtp_ok;
}

/// 裸侧「复用 ctx、只新建 SSL+BIO」的 pump 下限（ctx 在计时外）。
bool RunBareReuseCtxOnce(bool with_export, BareFixture* ctx_owner, BareFixture* fresh,
                         Phases* phases) {
    fresh->client_ctx = ctx_owner->client_ctx;
    fresh->server_ctx = ctx_owner->server_ctx;
    fresh->owns_ctx = false;
    const auto t0 = Clock::now();
    const bool ssl_ok = CreateSsl(fresh);
    const auto t1 = Clock::now();
    if (!ssl_ok) {
        return false;
    }
    const bool pumped = PumpBare(fresh);
    const auto t2 = Clock::now();
    bool exported = true;
    if (with_export && pumped) {
        exported = ExportBare(fresh);
    }
    const auto t3 = Clock::now();
    phases->create_ns = 0.0;
    phases->ssl_ns = NsBetween(t0, t1);
    phases->pump_ns = NsBetween(t1, t2);
    phases->export_ns = NsBetween(t2, t3);
    return pumped && exported;
}

// ---------------------------------------------------------------------------
// 统计
// ---------------------------------------------------------------------------

template <typename Fn>
std::vector<double> CollectPerRound(int rounds, int inner, Fn&& fn, Phases* phase_median_out) {
    std::vector<double> totals;
    std::vector<double> create;
    std::vector<double> ssl;
    std::vector<double> pump;
    std::vector<double> export_ns;
    totals.reserve(static_cast<std::size_t>(rounds));
    for (int round = 0; round < rounds; ++round) {
        std::vector<double> samples;
        std::vector<double> create_samples;
        std::vector<double> ssl_samples;
        std::vector<double> pump_samples;
        std::vector<double> export_samples;
        samples.reserve(static_cast<std::size_t>(inner));
        for (int i = 0; i < inner; ++i) {
            Phases phases;
            if (!fn(&phases)) {
                samples.push_back(-1.0);
                continue;
            }
            samples.push_back(phases.Total());
            create_samples.push_back(phases.create_ns);
            ssl_samples.push_back(phases.ssl_ns);
            pump_samples.push_back(phases.pump_ns);
            export_samples.push_back(phases.export_ns);
        }
        totals.push_back(Median(samples));
        create.push_back(Median(create_samples));
        ssl.push_back(Median(ssl_samples));
        pump.push_back(Median(pump_samples));
        export_ns.push_back(Median(export_samples));
    }
    phase_median_out->create_ns = Median(create);
    phase_median_out->ssl_ns = Median(ssl);
    phase_median_out->pump_ns = Median(pump);
    phase_median_out->export_ns = Median(export_ns);
    return totals;
}

void PrintPhases(const char* label, const Phases& phases) {
    std::printf("[caliber]   phase %-24s create=%.1f ssl=%.1f pump=%.1f export=%.1f total=%.1f\n",
                label, phases.create_ns, phases.ssl_ns, phases.pump_ns, phases.export_ns,
                phases.Total());
}

double Ratio(double numerator, double denominator) {
    return denominator > 0.0 ? numerator / denominator : 0.0;
}

}  // namespace

int main(int argc, char** argv) {
    const int rounds = argc > 1 ? std::atoi(argv[1]) : kDefaultRounds;
    const int inner = argc > 2 ? std::atoi(argv[2]) : kDefaultInner;
    std::printf(
        "[caliber] dtls backend_available=%d inner=%d rounds=%d "
        "compiled=%s runtime=%s\n",
        DtlsBackendAvailable() ? 1 : 0, inner, rounds, OPENSSL_VERSION_TEXT,
        OpenSSL_version(OPENSSL_VERSION));
    if (!DtlsBackendAvailable()) {
        std::printf("[caliber] SKIP: no libssl DTLS backend\n");
        return 77;
    }

    Phases project_a_phases;
    Phases project_b_phases;
    Phases bare_nosrtp_phases;
    Phases bare_a_phases;
    Phases bare_b_phases;
    Phases bare_reuse_phases;

    // 预热一轮，避免首轮页错误污染第 1 轮。
    Phases warm;
    for (int i = 0; i < 20; ++i) {
        RunProjectOnce(false, &warm);
        BareFixture warm_fixture;
        RunBareOnce(true, true, &warm_fixture, &warm);
    }
    std::printf("[caliber] warmup done\n");

    // bare 复用 ctx 的下限：ctx 创建一次，计时窗口内只 SSL+BIO+泵。
    BareFixture reuse_ctx_fixture;
    if (!CreateCtx(&reuse_ctx_fixture, true)) {
        std::printf("[caliber] FATAL: reuse-ctx setup failed\n");
        return 1;
    }

    const std::vector<double> project_a = CollectPerRound(
        rounds, inner,
        [](Phases* phases) { return RunProjectOnce(false, phases); }, &project_a_phases);
    const std::vector<double> project_b = CollectPerRound(
        rounds, inner,
        [](Phases* phases) { return RunProjectOnce(true, phases); }, &project_b_phases);
    const std::vector<double> bare_nosrtp = CollectPerRound(
        rounds, inner,
        [](Phases* phases) {
            BareFixture fixture;
            return RunBareOnce(false, false, &fixture, phases);
        },
        &bare_nosrtp_phases);
    const std::vector<double> bare_a = CollectPerRound(
        rounds, inner,
        [](Phases* phases) {
            BareFixture fixture;
            return RunBareOnce(true, false, &fixture, phases);
        },
        &bare_a_phases);
    const std::vector<double> bare_b = CollectPerRound(
        rounds, inner,
        [](Phases* phases) {
            BareFixture fixture;
            return RunBareOnce(true, true, &fixture, phases);
        },
        &bare_b_phases);
    const std::vector<double> bare_reuse = CollectPerRound(
        rounds, inner,
        [&reuse_ctx_fixture](Phases* phases) {
            BareFixture fixture;
            return RunBareReuseCtxOnce(false, &reuse_ctx_fixture, &fixture, phases);
        },
        &bare_reuse_phases);

    PrintSeries("A_project_handshake", project_a);
    PrintSeries("A_bare_handshake_nosrtp(OLD)", bare_nosrtp);
    PrintSeries("A_bare_handshake_srtp", bare_a);
    PrintSeries("A_bare_reuse_ctx_pump_floor", bare_reuse);
    PrintSeries("B_project_full", project_b);
    PrintSeries("B_bare_full", bare_b);

    std::printf("[caliber] ratio_A_project_over_bare_srtp=%.3fx\n",
                Ratio(Median(project_a), Median(bare_a)));
    std::printf("[caliber] ratio_A_project_over_bare_nosrtp(OLD calibre)=%.3fx\n",
                Ratio(Median(project_a), Median(bare_nosrtp)));
    std::printf("[caliber] ratio_B_project_over_bare_full=%.3fx\n",
                Ratio(Median(project_b), Median(bare_b)));

    PrintPhases("A_project", project_a_phases);
    PrintPhases("A_bare_srtp", bare_a_phases);
    PrintPhases("A_bare_reuse_ctx", bare_reuse_phases);
    PrintPhases("B_project", project_b_phases);
    PrintPhases("B_bare_full", bare_b_phases);

    std::printf(
        "[caliber] overhead_srtp_extension=%.1f ns (bare_a - bare_nosrtp)\n",
        Median(bare_a) - Median(bare_nosrtp));
    std::printf(
        "[caliber] overhead_export_60b_project=%.1f ns, bare=%.1f ns\n",
        Median(project_b) - Median(project_a), Median(bare_b) - Median(bare_a));
    std::printf(
        "[caliber] project_setup_share=%.1f%% (create+ssl / total, A calibre)\n",
        100.0 * (project_a_phases.create_ns + project_a_phases.ssl_ns) /
            (project_a_phases.Total() > 0.0 ? project_a_phases.Total() : 1.0));
    std::printf(
        "[caliber] bare_ctx_share=%.1f%% (create / total, A calibre)\n",
        100.0 * bare_a_phases.create_ns /
            (bare_a_phases.Total() > 0.0 ? bare_a_phases.Total() : 1.0));
    return 0;
}
