/**
 * @file bench_media_bcd.cpp
 * @brief T3 C 维：media 的 5 轮性能基准（DTLS 握手 / 视频编解码）+ OpenSSL 裸
 *        `SSL_do_handshake` 对照。
 *
 * ## 用法
 * ```
 *   bench_media_bcd dtls     # PSK 握手 5 轮 × 200 次，输出每轮 median 与 CV
 *   bench_media_bcd video    # 4 后端 5 轮 × 100 帧编码+解码，输出 ns/帧与 CV
 *   bench_media_bcd all
 * ```
 * 绑核由调用方负责（`taskset -c 2`）。CV = 样本标准差(n-1) / 均值。
 *
 * ## 口径
 * - dtransport：走项目 `DtlsTransport`（libssl memory BIO），每次新建
 *   client+server、完整 PSK 握手、不导出密钥；
 * - openssl_bare：同一 libssl 上直接 `SSL_do_handshake` 泵 memory BIO，
 *   不经项目封装——衡量「封装 + 回调」相对 OpenSSL 下限的开销；
 * - video：`VideoCodec::Encode` + `Decode` 一帧（320×240 渐变帧），
 *   libavcodec 真实后端。
 *
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <openssl/bio.h>
#include <openssl/ssl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "go2cpp/media/dtls_transport.hpp"
#include "go2cpp/media/frame.hpp"
#include "go2cpp/media/video_codec.hpp"

namespace {

using namespace go2cpp::media;

constexpr std::size_t kAesCmKeyingMaterialBytes = 60;
constexpr int kRounds = 5;

std::vector<std::uint8_t> MakePskKey() {
    std::vector<std::uint8_t> key(16);
    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<std::uint8_t>(0x11U + i * 7U);
    }
    return key;
}

DtlsConfig MakeConfig(DtlsRole role) {
    DtlsConfig config;
    config.role = role;
    config.srtp_profiles = {SrtpProtectionProfile::kAes128CmHmacSha1_80};
    return config;
}

/// 同线程双向搬运记录，直到双方 connected / failed / 轮数耗尽。
bool PumpHandshake(DtlsTransport& client, DtlsTransport& server, int max_rounds) {
    std::array<std::uint8_t, 2048> buffer{};
    for (int round = 0; round < max_rounds; ++round) {
        for (int side = 0; side < 2; ++side) {
            DtlsTransport& from = side == 0 ? client : server;
            DtlsTransport& to = side == 0 ? server : client;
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
        client.Step();
        server.Step();
        if (client.state() == DtlsState::kConnected && server.state() == DtlsState::kConnected) {
            return true;
        }
        if (client.state() == DtlsState::kFailed || server.state() == DtlsState::kFailed) {
            return false;
        }
    }
    return false;
}

double Median(std::vector<double> values) {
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

void PrintRounds(const char* label, const std::vector<double>& medians) {
    std::printf("[bench] %s rounds=%zu", label, medians.size());
    for (const double value : medians) {
        std::printf(" %.1f", value);
    }
    std::printf(" median=%.1f cv_pct=%.3f\n", Median(medians), CvPercent(medians));
}

// ---------------------------------------------------------------------------
// C-1：DTLS 握手
// ---------------------------------------------------------------------------

/// @brief 项目 `DtlsTransport` 的 PSK 握手，返回单次握手纳秒数。
double OneDtlsHandshakeNs() {
    const std::vector<std::uint8_t> key = MakePskKey();
    DtlsPskCredentials client_psk{"go2cpp-psk", key};
    DtlsPskCredentials server_psk{"go2cpp-psk", key};
    auto client = CreateDtlsTransport();
    auto server = CreateDtlsTransport();
    DtlsConfig client_config = MakeConfig(DtlsRole::kClient);
    DtlsConfig server_config = MakeConfig(DtlsRole::kServer);
    client_config.psk = &client_psk;
    server_config.psk = &server_psk;
    const auto started = std::chrono::steady_clock::now();
    const bool connected = client->Start(client_config) == DtlsStatus::kOk &&
                           server->Start(server_config) == DtlsStatus::kOk &&
                           PumpHandshake(*client, *server, 100);
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - started).count();
    return connected ? static_cast<double>(elapsed) : -1.0;
}

// OpenSSL 裸对照：同一 libssl，不经过项目 DtlsTransport。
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
    if (identity == nullptr || std::strcmp(identity, "go2cpp-psk") != 0 || key.size() > max_psk_len) {
        return 0;
    }
    std::memcpy(psk, key.data(), key.size());
    return static_cast<unsigned int>(key.size());
}

/// @brief 纯 SSL_do_handshake + memory BIO 的握手，返回纳秒数（失败 -1）。
double OneBareHandshakeNs() {
    SSL_CTX* client_ctx = SSL_CTX_new(DTLS_client_method());
    SSL_CTX* server_ctx = SSL_CTX_new(DTLS_server_method());
    if (client_ctx == nullptr || server_ctx == nullptr) {
        SSL_CTX_free(client_ctx);
        SSL_CTX_free(server_ctx);
        return -1.0;
    }
    for (SSL_CTX* ctx : {client_ctx, server_ctx}) {
        SSL_CTX_set_min_proto_version(ctx, DTLS1_2_VERSION);
        SSL_CTX_set_max_proto_version(ctx, DTLS1_2_VERSION);
        SSL_CTX_set_cipher_list(ctx, "PSK-AES128-GCM-SHA256");
    }
    SSL_CTX_set_psk_client_callback(client_ctx, &BareClientPsk);
    SSL_CTX_set_psk_server_callback(server_ctx, &BareServerPsk);
    SSL* client = SSL_new(client_ctx);
    SSL* server = SSL_new(server_ctx);
    // 每个 SSL 必须有独立的入/出 memory BIO：同一个 BIO 当 rbio+wbio 会让
    // SSL 读到对端未消费的自产记录（握手必然失败）。
    BIO* client_in = BIO_new(BIO_s_mem());
    BIO* client_out = BIO_new(BIO_s_mem());
    BIO* server_in = BIO_new(BIO_s_mem());
    BIO* server_out = BIO_new(BIO_s_mem());
    if (client == nullptr || server == nullptr || client_in == nullptr ||
        client_out == nullptr || server_in == nullptr || server_out == nullptr) {
        SSL_free(client);
        SSL_free(server);
        BIO_free(client_in);
        BIO_free(client_out);
        BIO_free(server_in);
        BIO_free(server_out);
        SSL_CTX_free(client_ctx);
        SSL_CTX_free(server_ctx);
        return -1.0;
    }
    for (BIO* bio : {client_in, client_out, server_in, server_out}) {
        BIO_set_mem_eof_return(bio, -1);
    }
    SSL_set_bio(client, client_in, client_out);
    SSL_set_bio(server, server_in, server_out);
    SSL_set_connect_state(client);
    SSL_set_accept_state(server);

    const auto started = std::chrono::steady_clock::now();
    bool ok = true;
    std::array<unsigned char, 4096> buffer{};
    for (int round = 0; round < 50 && ok; ++round) {
        for (int side = 0; side < 2; ++side) {
            SSL* from = side == 0 ? client : server;
            BIO* from_bio = side == 0 ? client_out : server_out;
            BIO* to_bio = side == 0 ? server_in : client_in;
            for (;;) {
                const int written = SSL_do_handshake(from);
                if (written != 1 && SSL_get_error(from, written) != SSL_ERROR_WANT_READ) {
                    ok = false;
                    break;
                }
                const int bytes = BIO_read(from_bio, buffer.data(), static_cast<int>(buffer.size()));
                if (bytes <= 0) {
                    break;
                }
                BIO_write(to_bio, buffer.data(), bytes);
            }
            if (!ok) {
                break;
            }
        }
        if (SSL_is_init_finished(client) && SSL_is_init_finished(server)) {
            break;
        }
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - started).count();
    const bool finished = SSL_is_init_finished(client) && SSL_is_init_finished(server);
    SSL_free(client);
    SSL_free(server);
    SSL_CTX_free(client_ctx);
    SSL_CTX_free(server_ctx);
    return finished ? static_cast<double>(elapsed) : -1.0;
}

double OneRoundHandshakeNs(int handshakes, bool bare) {
    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(handshakes));
    for (int i = 0; i < handshakes; ++i) {
        samples.push_back(bare ? OneBareHandshakeNs() : OneDtlsHandshakeNs());
    }
    std::sort(samples.begin(), samples.end());
    // 去掉最慢 5%，减少调度噪声，再取中位；负值（失败）计为 0 由调用方判。
    const std::size_t keep = samples.size() * 95U / 100U;
    std::vector<double> trimmed(samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(keep));
    return Median(trimmed);
}

void BenchDtls() {
    constexpr int kHandshakes = 200;
    std::printf("[bench] dtls backend_available=%d handshakes_per_round=%d\n",
                DtlsBackendAvailable() ? 1 : 0, kHandshakes);
    if (!DtlsBackendAvailable()) {
        std::printf("[bench] dtls SKIP (no libssl DTLS backend)\n");
        return;
    }
    std::vector<double> project;
    std::vector<double> bare;
    for (int round = 0; round < kRounds; ++round) {
        project.push_back(OneRoundHandshakeNs(kHandshakes, false));
        bare.push_back(OneRoundHandshakeNs(kHandshakes, true));
    }
    PrintRounds("dtls_dtransport", project);
    PrintRounds("dtls_openssl_bare", bare);
    const double ratio = Median(bare) > 0.0 ? Median(project) / Median(bare) : 0.0;
    std::printf("[bench] dtls overhead_vs_openssl_bare=%.3fx\n", ratio);
}

// ---------------------------------------------------------------------------
// C-2：视频编解码 ns/帧
// ---------------------------------------------------------------------------

void BenchVideo() {
    constexpr int kWidth = 320;
    constexpr int kHeight = 240;
    constexpr int kFrames = 100;
    const VideoCodecAvailability availability = ProbeVideoCodecAvailability();
    struct Backend {
        VideoCodecId id;
        bool available;
    };
    const Backend backends[] = {
        {VideoCodecId::kH264, availability.h264},
        {VideoCodecId::kMjpeg, availability.mjpeg},
        {VideoCodecId::kMpeg4, availability.mpeg4},
        {VideoCodecId::kVp8, availability.vp8},
    };
    std::printf("[bench] video libavcodec=%d frames_per_round=%d size=%dx%d\n",
                availability.libavcodec ? 1 : 0, kFrames, kWidth, kHeight);
    for (const Backend& backend : backends) {
        if (!backend.available) {
            std::printf("[bench] video %s SKIP\n", VideoCodecIdName(backend.id));
            continue;
        }
        std::vector<VideoFrame> frames;
        frames.reserve(static_cast<std::size_t>(kFrames));
        for (int i = 0; i < kFrames; ++i) {
            frames.push_back(MakeGradientTestFrame(kWidth, kHeight, static_cast<std::uint32_t>(i + 1)));
        }
        std::vector<double> medians;
        for (int round = 0; round < kRounds; ++round) {
            VideoCodecConfig config;
            config.id = backend.id;
            config.width = kWidth;
            config.height = kHeight;
            config.fps = 30;
            config.bitrate = 2'000'000;
            config.gop = 30;
            std::unique_ptr<VideoCodec> encoder = VideoCodec::CreateEncoder(config);
            std::unique_ptr<VideoCodec> decoder =
                VideoCodec::CreateDecoder(backend.id, kWidth, kHeight);
            if (encoder == nullptr || decoder == nullptr) {
                medians.push_back(-1.0);
                continue;
            }
            std::vector<double> per_frame;
            per_frame.reserve(static_cast<std::size_t>(kFrames));
            for (int i = 0; i < kFrames; ++i) {
                VideoPacket packet;
                VideoFrame decoded;
                const auto started = std::chrono::steady_clock::now();
                const bool ok =
                    encoder->Encode(frames[static_cast<std::size_t>(i)], &packet) &&
                    decoder->Decode(packet, &decoded);
                const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - started).count();
                if (ok) {
                    per_frame.push_back(static_cast<double>(elapsed));
                }
            }
            medians.push_back(per_frame.empty() ? -1.0 : Median(per_frame));
        }
        char label[64] = {};
        std::snprintf(label, sizeof(label), "video_%s", VideoCodecIdName(backend.id));
        PrintRounds(label, medians);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "all";
    if (mode == "dtls" || mode == "all") {
        BenchDtls();
    }
    if (mode == "video" || mode == "all") {
        BenchVideo();
    }
    return 0;
}
