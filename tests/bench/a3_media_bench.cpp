/**
 * @file a3_media_bench.cpp
 * @brief media 模块 A3 基准：SRTP 保护（对 OpenSSL 同算法实现）+ JitterBuffer + RTP 解析。
 *
 * @details libwebrtc 在目标机上不可用；aiortc 的 SRTP 底层是 OpenSSL（pylibsrtp），
 *          因此 SRTP 采用 **OpenSSL 3.0.13 EVP** 的 AES-128-CTR + HMAC-SHA1 同算法
 *          实现作「组件级工业对照」，并在 `MEDIA` 输出里显式标注口径。每轮 A/B 在
 *          同一进程内交替（同窗口），消除机器漂移。
 *
 *   ./a3_media_bench --bench srtp   --rounds 5 --packets 20000   # SRTP vs OpenSSL
 *   ./a3_media_bench --bench jitter --rounds 5 --packets 200000  # 抖动缓冲 vs 朴素环形缓冲
 *   ./a3_media_bench --bench rtp    --rounds 5 --packets 500000  # RTP 头解析/编码
 *   ./a3_media_bench --bench openssl --rounds 5 --packets 20000  # 单独跑 OpenSSL（RSS 对比）
 *
 * @note 只读使用生产库；bench 不注册 ctest。
 * @author go2cpp A3 bench
 * @date 2026-11-14
 * @copyright MIT License
 */

#include "go2cpp/media/jitter_buffer.hpp"
#include "go2cpp/media/rtp_packet.hpp"
#include "go2cpp/media/srtp.hpp"

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/params.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using go2cpp::media::JitterBuffer;
using go2cpp::media::JitterBufferConfig;
using go2cpp::media::JitterPacketView;
using go2cpp::media::JitterStats;
using go2cpp::media::PopResult;
using go2cpp::media::PushResult;
using go2cpp::media::RtpPacketView;
using go2cpp::media::SrtpSession;

using Clock = std::chrono::steady_clock;

constexpr std::size_t kRtpHeader = 12;
constexpr std::size_t kPayloadBytes = 1000;
constexpr std::size_t kPacketBytes = kRtpHeader + kPayloadBytes;

struct Summary {
    double median = 0.0;
    double mean = 0.0;
    double cv = 0.0;
};

Summary Summarize(std::vector<double> values) {
    Summary out;
    if (values.empty()) {
        return out;
    }
    std::sort(values.begin(), values.end());
    const std::size_t n = values.size();
    out.median = (n % 2 == 1) ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
    double sum = 0.0;
    for (double v : values) {
        sum += v;
    }
    out.mean = sum / static_cast<double>(n);
    double var = 0.0;
    for (double v : values) {
        const double d = v - out.mean;
        var += d * d;
    }
    var /= static_cast<double>(n);
    out.cv = (out.mean == 0.0) ? 0.0 : std::sqrt(var) / out.mean * 100.0;
    return out;
}

unsigned long long PeakRssKb() {
    FILE* f = std::fopen("/proc/self/status", "r");
    if (f == nullptr) {
        return 0;
    }
    char line[256];
    unsigned long long kb = 0;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::strncmp(line, "VmHWM:", 6) == 0) {
            (void)std::sscanf(line + 6, "%llu", &kb);
            break;
        }
    }
    std::fclose(f);
    return kb;
}

/// 读 `/proc/self/smaps_rollup` 的 Rss（A3 要求的 RSS 口径）。
unsigned long long SmapsRssKb() {
    FILE* f = std::fopen("/proc/self/smaps_rollup", "r");
    if (f == nullptr) {
        return 0;
    }
    char line[256];
    unsigned long long kb = 0;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        if (std::strncmp(line, "Rss:", 4) == 0) {
            (void)std::sscanf(line + 4, "%llu", &kb);
            break;
        }
    }
    std::fclose(f);
    return kb;
}

void PrintRss(const char* scene) {
    std::printf("MEDIA_META scene=%s vmhwm_kb=%llu smaps_rss_kb=%llu\n", scene, PeakRssKb(),
                SmapsRssKb());
}

void BuildRtp(std::uint8_t* packet, std::uint16_t seq) {
    RtpPacketView header;
    header.version = 2;
    header.payload_type = 96;
    header.sequence = seq;
    header.timestamp = static_cast<std::uint32_t>(seq) * 3000u;
    header.ssrc = 0x11223344u;
    go2cpp::media::EncodeFixedRtpHeader(header, packet);
    for (std::size_t i = 0; i < kPayloadBytes; ++i) {
        packet[kRtpHeader + i] = static_cast<std::uint8_t>((i * 31 + seq) & 0xFF);
    }
}

unsigned long long BytesSink = 0;

// ---------------------------------------------------------------- SRTP A/B

/// 生产实现：Protect/Unprotect 各测一轮，返回 ns/包（protect+unprotect 合计）。
class Go2CppSrtp {
   public:
    Go2CppSrtp() {
        std::uint8_t key[16];
        std::uint8_t salt[14];
        for (int i = 0; i < 16; ++i) {
            key[i] = static_cast<std::uint8_t>(i + 1);
        }
        for (int i = 0; i < 14; ++i) {
            salt[i] = static_cast<std::uint8_t>(i + 0x40);
        }
        ok_ = session_.SetMasterKey(key, sizeof(key), salt, sizeof(salt));
    }
    bool ok() const { return ok_; }

    void Run(long packets, double* protect_ns, double* unprotect_ns) {
        std::uint8_t plain[kPacketBytes];
        std::vector<std::uint8_t> protected_packet;
        std::vector<std::uint8_t> restored;
        protected_packet.reserve(kPacketBytes + 32);
        restored.reserve(kPacketBytes + 32);
        BuildRtp(plain, 1);
        (void)session_.Protect(plain, sizeof(plain), 0, 1, &protected_packet);

        auto t0 = Clock::now();
        for (long i = 0; i < packets; ++i) {
            const auto seq = static_cast<std::uint16_t>(i & 0xFFFF);
            BuildRtp(plain, seq);
            if (!session_.Protect(plain, sizeof(plain), 0, seq, &protected_packet)) {
                std::fprintf(stderr, "srtp: protect failed at %ld\n", i);
                break;
            }
            BytesSink += protected_packet.size();
        }
        const double p = std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                         static_cast<double>(packets);

        t0 = Clock::now();
        for (long i = 0; i < packets; ++i) {
            const auto seq = static_cast<std::uint16_t>(i & 0xFFFF);
            BuildRtp(plain, seq);
            (void)session_.Protect(plain, sizeof(plain), 0, seq, &protected_packet);
            if (!session_.Unprotect(protected_packet.data(), protected_packet.size(), 0,
                                    &restored)) {
                std::fprintf(stderr, "srtp: unprotect failed at %ld\n", i);
                break;
            }
            BytesSink += restored.size();
        }
        const double u = std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                         static_cast<double>(packets);
        *protect_ns = p;
        *unprotect_ns = u;
    }

   private:
    SrtpSession session_;
    bool ok_ = false;
};

/// 工业对照：OpenSSL EVP（AES-128-CTR + HMAC-SHA1），与 SRTP 同算法、同包长。
class OpenSslSrtp {
   public:
    OpenSslSrtp() {
        aes_ = EVP_CIPHER_CTX_new();
        mac_ = EVP_MAC_fetch(nullptr, "HMAC", nullptr);
        mac_ctx_ = mac_ != nullptr ? EVP_MAC_CTX_new(mac_) : nullptr;
        for (int i = 0; i < 16; ++i) {
            key_[i] = static_cast<std::uint8_t>(i + 1);
        }
        for (int i = 0; i < 14; ++i) {
            salt_[i] = static_cast<std::uint8_t>(i + 0x40);
        }
        ok_ = aes_ != nullptr && mac_ctx_ != nullptr &&
              EVP_EncryptInit_ex(aes_, EVP_aes_128_ctr(), nullptr, key_, nullptr) == 1;
    }
    ~OpenSslSrtp() {
        EVP_MAC_CTX_free(mac_ctx_);
        EVP_MAC_free(mac_);
        EVP_CIPHER_CTX_free(aes_);
    }
    bool ok() const { return ok_; }

    void Protect(const std::uint8_t* plain, long index, std::vector<std::uint8_t>* out) {
        std::uint8_t iv[16];
        BuildIv(static_cast<std::uint16_t>(index & 0xFFFF), iv);
        out->resize(kPacketBytes + 10);
        std::memcpy(out->data(), plain, kRtpHeader);
        int written = 0;
        (void)EVP_EncryptInit_ex(aes_, nullptr, nullptr, nullptr, iv);
        (void)EVP_EncryptUpdate(aes_, out->data() + kRtpHeader, &written, plain + kRtpHeader,
                                static_cast<int>(kPayloadBytes));
        std::uint8_t tag[EVP_MAX_MD_SIZE];
        std::size_t tag_len = 0;
        OSSL_PARAM params[2];
        params[0] = OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_DIGEST,
                                                     const_cast<char*>("SHA1"), 0);
        params[1] = OSSL_PARAM_construct_end();
        (void)EVP_MAC_init(mac_ctx_, key_, sizeof(key_), params);
        (void)EVP_MAC_update(mac_ctx_, out->data(), kPacketBytes);
        (void)EVP_MAC_final(mac_ctx_, tag, &tag_len, sizeof(tag));
        std::memcpy(out->data() + kPacketBytes, tag, 10);
    }

    void Run(long packets, double* protect_ns, double* unprotect_ns) {
        std::uint8_t plain[kPacketBytes];
        std::vector<std::uint8_t> protected_packet;
        protected_packet.reserve(kPacketBytes + 32);
        const auto t0 = Clock::now();
        for (long i = 0; i < packets; ++i) {
            BuildRtp(plain, static_cast<std::uint16_t>(i & 0xFFFF));
            Protect(plain, i, &protected_packet);
            BytesSink += protected_packet.size();
        }
        *protect_ns = std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                      static_cast<double>(packets);

        std::vector<std::uint8_t> restored;
        restored.reserve(kPacketBytes + 32);
        const auto t1 = Clock::now();
        for (long i = 0; i < packets; ++i) {
            BuildRtp(plain, static_cast<std::uint16_t>(i & 0xFFFF));
            Protect(plain, i, &protected_packet);
            Unprotect(protected_packet.data(), i, &restored);
        }
        *unprotect_ns = std::chrono::duration<double>(Clock::now() - t1).count() * 1e9 /
                        static_cast<double>(packets);
    }

   private:
    void Unprotect(const std::uint8_t* packet, long index, std::vector<std::uint8_t>* out) {
        const auto seq = static_cast<std::uint16_t>(index & 0xFFFF);
        std::uint8_t iv[16];
        BuildIv(seq, iv);
        out->resize(kPacketBytes);
        std::memcpy(out->data(), packet, kRtpHeader);
        int written = 0;
        (void)EVP_DecryptInit_ex(aes_, nullptr, nullptr, nullptr, iv);
        (void)EVP_DecryptUpdate(aes_, out->data() + kRtpHeader, &written, packet + kRtpHeader,
                                static_cast<int>(kPayloadBytes));
        std::uint8_t tag[EVP_MAX_MD_SIZE];
        std::size_t tag_len = 0;
        OSSL_PARAM params[2];
        params[0] = OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_DIGEST,
                                                     const_cast<char*>("SHA1"), 0);
        params[1] = OSSL_PARAM_construct_end();
        (void)EVP_MAC_init(mac_ctx_, key_, sizeof(key_), params);
        (void)EVP_MAC_update(mac_ctx_, packet, kPacketBytes);
        (void)EVP_MAC_final(mac_ctx_, tag, &tag_len, sizeof(tag));
        BytesSink += std::memcmp(tag, packet + kPacketBytes, 10) == 0 ? 1u : 0u;
    }
    void BuildIv(std::uint16_t seq, std::uint8_t iv[16]) const {
        std::memset(iv, 0, 16);
        std::memcpy(iv, salt_, 14);
        iv[14] = static_cast<std::uint8_t>(seq >> 8);
        iv[15] = static_cast<std::uint8_t>(seq & 0xFF);
    }

    EVP_CIPHER_CTX* aes_ = nullptr;
    EVP_MAC* mac_ = nullptr;
    EVP_MAC_CTX* mac_ctx_ = nullptr;
    std::uint8_t key_[16]{};
    std::uint8_t salt_[14]{};
    bool ok_ = false;
};

int RunSrtp(int rounds, long packets, bool only_openssl) {
    Go2CppSrtp app;
    OpenSslSrtp ossl;
    if (!app.ok() || !ossl.ok()) {
        std::fprintf(stderr, "srtp init failed app=%d openssl=%d\n", app.ok() ? 1 : 0,
                     ossl.ok() ? 1 : 0);
        return 2;
    }
    std::vector<double> app_p, app_u, ossl_p, ossl_pu;
    const long block = packets / 4;
    for (int r = 0; r < rounds; ++r) {
        double app_protect = 0.0;
        double app_unprotect = 0.0;
        double ossl_protect = 0.0;
        double ossl_unprotect = 0.0;
        for (int b = 0; b < 4; ++b) {
            if (!only_openssl) {
                double p = 0.0;
                double u = 0.0;
                app.Run(block, &p, &u);
                app_protect += p * static_cast<double>(block);
                app_unprotect += u * static_cast<double>(block);
            }
            double op = 0.0;
            double ou = 0.0;
            ossl.Run(block, &op, &ou);
            ossl_protect += op * static_cast<double>(block);
            ossl_unprotect += ou * static_cast<double>(block);
        }
        if (!only_openssl) {
            app_p.push_back(app_protect / static_cast<double>(packets));
            app_u.push_back(app_unprotect / static_cast<double>(packets));
            std::printf("MEDIA round=%d scene=srtp impl=go2cpp protect_ns_per_pkt=%.1f "
                        "protect_unprotect_ns_per_pkt=%.1f MBps=%.2f note=software-AES\n",
                        r + 1, app_p.back(), app_u.back(),
                        static_cast<double>(kPacketBytes) / app_p.back() * 1000.0);
        }
        ossl_p.push_back(ossl_protect / static_cast<double>(packets));
        ossl_pu.push_back(ossl_unprotect / static_cast<double>(packets));
        std::printf("MEDIA round=%d scene=srtp impl=openssl protect_ns_per_pkt=%.1f "
                    "protect_unprotect_ns_per_pkt=%.1f MBps=%.2f note=EVP_AES128_CTR+HMAC_SHA1\n",
                    r + 1, ossl_p.back(), ossl_pu.back(),
                    static_cast<double>(kPacketBytes) / ossl_p.back() * 1000.0);
        std::fflush(stdout);
    }
    if (!only_openssl) {
        const Summary p = Summarize(app_p);
        const Summary u = Summarize(app_u);
        std::printf("MEDIA_SUMMARY scene=srtp impl=go2cpp protect_median_ns=%.1f cv_pct=%.3f "
                    "unprotect_median_ns=%.1f cv_pct=%.3f\n",
                    p.median, p.cv, u.median, u.cv);
    }
    const Summary o = Summarize(ossl_p);
    const Summary ou = Summarize(ossl_pu);
    std::printf("MEDIA_SUMMARY scene=srtp impl=openssl protect_median_ns=%.1f cv_pct=%.3f "
                "protect_unprotect_median_ns=%.1f cv_pct=%.3f\n",
                o.median, o.cv, ou.median, ou.cv);
    if (!only_openssl) {
        std::printf("MEDIA_RATIO scene=srtp go2cpp_over_openssl_protect=%.3f "
                    "go2cpp_over_openssl_roundtrip=%.3f rss_kb=%llu\n",
                    Summarize(app_p).median / o.median,
                    Summarize(app_u).median / ou.median, PeakRssKb());
    } else {
        std::printf("MEDIA_META scene=srtp_openssl rss_kb=%llu\n", PeakRssKb());
    }
    PrintRss(only_openssl ? "srtp_openssl" : "srtp");
    return 0;
}

// ---------------------------------------------------------------- jitter

int RunJitter(int rounds, long packets) {
    JitterBufferConfig config;
    config.capacity = 512;
    config.max_payload_bytes = 1200;
    config.base_delay_ns = 20'000'000;
    config.min_delay_ns = 10'000'000;
    config.adaptive = true;
    config.startup_buffering = true;

    std::vector<std::uint8_t> payload(kPayloadBytes, 0x7E);
    std::vector<double> app_ns;
    std::vector<double> base_ns;
    for (int r = 0; r < rounds; ++r) {
        JitterBuffer buffer(config);
        // 朴素对照：512 槽环形缓冲，只做 memcpy + 顺序弹出（无乱序/抖动逻辑）。
        std::vector<std::vector<std::uint8_t>> ring(512, std::vector<std::uint8_t>(kPayloadBytes));
        std::size_t ring_head = 0;
        std::size_t ring_count = 0;
        std::uint64_t app_delivered = 0;
        std::uint64_t base_delivered = 0;

        auto t0 = Clock::now();
        for (long i = 0; i < packets; ++i) {
            const auto seq = static_cast<std::uint32_t>(i);
            const std::int64_t arrival = static_cast<std::int64_t>(i) * 1'000'000;
            const auto pushed = buffer.Push(seq, seq * 90, payload.data(), payload.size(), arrival);
            if (pushed == PushResult::kAccepted || pushed == PushResult::kLateQueued) {
                // ok
            }
            if (i >= 40) {
                const std::int64_t now = (static_cast<std::int64_t>(i) - 40) * 1'000'000;
                JitterPacketView view;
                while (buffer.Pop(&view, now) == PopResult::kOk) {
                    ++app_delivered;
                    BytesSink += view.bytes;
                }
            }
        }
        const double a = std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                         static_cast<double>(packets);

        t0 = Clock::now();
        for (long i = 0; i < packets; ++i) {
            std::memcpy(ring[ring_head].data(), payload.data(), payload.size());
            ring_head = (ring_head + 1) % ring.size();
            if (ring_count < ring.size()) {
                ++ring_count;
            }
            if (ring_count > 40) {
                --ring_count;
                ++base_delivered;
                BytesSink += payload.size();
            }
        }
        const double b = std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                         static_cast<double>(packets);

        app_ns.push_back(a);
        base_ns.push_back(b);
        const JitterStats stats = buffer.Snapshot();
        std::printf("MEDIA round=%d scene=jitter impl=go2cpp ns_per_pkt=%.2f delivered=%llu "
                    "accepted=%llu dropped_late=%llu\n",
                    r + 1, a, static_cast<unsigned long long>(app_delivered),
                    static_cast<unsigned long long>(stats.accepted),
                    static_cast<unsigned long long>(stats.dropped_late));
        std::printf("MEDIA round=%d scene=jitter impl=naive_ring ns_per_pkt=%.2f delivered=%llu\n",
                    r + 1, b, static_cast<unsigned long long>(base_delivered));
        std::fflush(stdout);
    }
    const Summary a = Summarize(app_ns);
    const Summary b = Summarize(base_ns);
    std::printf("MEDIA_SUMMARY scene=jitter impl=go2cpp median_ns=%.2f cv_pct=%.3f\n", a.median,
                a.cv);
    std::printf("MEDIA_SUMMARY scene=jitter impl=naive_ring median_ns=%.2f cv_pct=%.3f\n", b.median,
                b.cv);
    std::printf("MEDIA_RATIO scene=jitter go2cpp_over_naive=%.3f rss_kb=%llu\n", a.median / b.median,
                PeakRssKb());
    JitterBuffer mem_probe(config);
    std::printf("MEDIA_JITTER_MEM allocated_bytes=%zu naive_ring_bytes=%zu\n",
                mem_probe.allocated_bytes(), 512 * kPayloadBytes);
    PrintRss("jitter");
    return 0;
}

// ---------------------------------------------------------------- rtp

int RunRtp(int rounds, long packets) {
    std::vector<std::uint8_t> packet(kPacketBytes);
    BuildRtp(packet.data(), 1);
    std::vector<double> parse_ns;
    std::vector<double> encode_ns;
    for (int r = 0; r < rounds; ++r) {
        RtpPacketView view;
        std::uint64_t parsed = 0;
        auto t0 = Clock::now();
        for (long i = 0; i < packets; ++i) {
            if (RtpPacketView::Parse(packet.data(), packet.size(), &view)) {
                ++parsed;
                BytesSink += static_cast<unsigned long long>(view.payload_bytes);
            }
        }
        const double p = std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                         static_cast<double>(packets);
        parse_ns.push_back(p);
        std::uint8_t out[kRtpHeader];
        RtpPacketView header;
        header.version = 2;
        header.payload_type = 96;
        header.sequence = 1000;
        header.timestamp = 90000;
        header.ssrc = 0x11223344u;
        t0 = Clock::now();
        // 编码极快（<0.5 ns/次），单独放大 10 倍迭代，保证样本窗口 ≥0.1 s。
        const long encode_iters = packets * 10;
        for (long i = 0; i < encode_iters; ++i) {
            header.sequence = static_cast<std::uint16_t>(i & 0xFFFF);
            header.timestamp = static_cast<std::uint32_t>(i) * 3000u;
            go2cpp::media::EncodeFixedRtpHeader(header, out);
            BytesSink += out[i & 0x3];
        }
        const double e = std::chrono::duration<double>(Clock::now() - t0).count() * 1e9 /
                         static_cast<double>(encode_iters);
        encode_ns.push_back(e);
        std::printf("MEDIA round=%d scene=rtp parse_ns=%.2f encode_ns=%.2f encode_iters=%ld "
                    "parsed=%llu\n",
                    r + 1, p, e, encode_iters, static_cast<unsigned long long>(parsed));
        std::fflush(stdout);
    }
    const Summary p = Summarize(parse_ns);
    const Summary e = Summarize(encode_ns);
    std::printf("MEDIA_SUMMARY scene=rtp parse_median_ns=%.2f cv_pct=%.3f encode_median_ns=%.2f "
                "cv_pct=%.3f\n",
                p.median, p.cv, e.median, e.cv);
    std::printf("MEDIA_META scene=rtp rss_kb=%llu\n", PeakRssKb());
    PrintRss("rtp");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::string bench = "srtp";
    int rounds = 5;
    long packets = 20000;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--bench") == 0 && i + 1 < argc) {
            bench = argv[++i];
        } else if (std::strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) {
            rounds = static_cast<int>(std::strtol(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--packets") == 0 && i + 1 < argc) {
            packets = std::strtol(argv[++i], nullptr, 10);
        }
    }
    if (bench == "srtp") {
        return RunSrtp(rounds, packets, false);
    }
    if (bench == "openssl") {
        return RunSrtp(rounds, packets, true);
    }
    if (bench == "jitter") {
        return RunJitter(rounds, packets);
    }
    if (bench == "rtp") {
        return RunRtp(rounds, packets);
    }
    std::fprintf(stderr, "unknown --bench %s\n", bench.c_str());
    return 2;
}
