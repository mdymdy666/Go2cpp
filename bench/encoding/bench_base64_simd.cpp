/**
 * @file bench_base64_simd.cpp
 * @brief base64 二次优化基准：SIMD 编码 / 批量解码 / 零拷贝 DecodeTo vs OpenSSL。
 *
 * 口径：每项固定迭代次数，进程内 5 sample（nanoseconds/op），输出 median/min/CV；
 * 大缓冲另测 MiB/s。同进程同窗口交替跑「我们 / OpenSSL」，避免跨进程漂移。
 * 运行：
 *   g++ -std=c++17 -O2 -Iinclude bench/encoding/bench_base64_simd.cpp \
 *       src/encoding/base64.cpp src/error/legacy.cpp -lcrypto \
 *       -o /tmp/bench_base64 && taskset -c 2 /tmp/bench_base64
 */

#include <openssl/evp.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "go2cpp/encoding/base64.hpp"

namespace {

using Clock = std::chrono::steady_clock;
namespace e = go2cpp::encoding;

volatile std::uint64_t g_sink = 0;

struct Stats {
    double median{0.0};
    double min{0.0};
    double cv{0.0};
};

Stats Summarize(std::vector<double> samples) {
    Stats out;
    if (samples.empty()) return out;
    std::sort(samples.begin(), samples.end());
    const std::size_t n = samples.size();
    out.min = samples.front();
    out.median = (n % 2 == 1) ? samples[n / 2]
                              : (samples[n / 2 - 1] + samples[n / 2]) / 2.0;
    double mean = 0.0;
    for (double v : samples) mean += v;
    mean /= static_cast<double>(n);
    double variance = 0.0;
    for (double v : samples) variance += (v - mean) * (v - mean);
    variance /= static_cast<double>(n);
    out.cv = mean > 0.0 ? std::sqrt(variance) / mean * 100.0 : 0.0;
    return out;
}

const std::string& Payload32() {
    static const std::string payload = [] {
        std::string s;
        s.reserve(32);
        for (int i = 0; i < 32; ++i) {
            s.push_back(static_cast<char>((i * 37 + 11) & 0xff));
        }
        return s;
    }();
    return payload;
}

double TimeOnce(std::uint64_t iters, const std::function<void()>& body) {
    const auto begin = Clock::now();
    for (std::uint64_t i = 0; i < iters; ++i) body();
    const auto end = Clock::now();
    return std::chrono::duration<double, std::nano>(end - begin).count() /
           static_cast<double>(iters);
}

void Report(const char* label, const Stats& stats, double bytes_per_op) {
    const double mib_per_s =
        stats.median > 0.0 ? bytes_per_op / stats.median * 1e9 / 1048576.0 : 0.0;
    std::printf("%-34s median=%8.2f ns/op  min=%8.2f  CV=%5.2f%%  %8.1f MiB/s\n",
                label, stats.median, stats.min, stats.cv, mib_per_s);
    std::fflush(stdout);
}

}  // namespace

int main() {
    const std::uint64_t kOps = 1000000;
    const std::string payload = Payload32();
    const std::string encoded = e::StdEncoding.EncodeToString(payload);
    std::string dst;
    dst.reserve(encoded.size() + 64);
    std::string decoded;
    decoded.reserve(256);
    std::string zero_copy(256, '\0');
    std::vector<unsigned char> openssl_out(512);

    std::printf("[bench] loadavg-driven, ops=%llu, payload=32B, encoded=%zuB\n",
                static_cast<unsigned long long>(kOps), encoded.size());

    // 1) 我们：EncodeToString
    std::vector<double> ours_enc;
    for (int r = 0; r < 5; ++r) {
        ours_enc.push_back(TimeOnce(kOps, [&] {
            const std::string out = e::StdEncoding.EncodeToString(payload);
            g_sink += out.size();
        }));
    }
    // 2) 我们：Decode(dst, src)（scratch + append）
    std::vector<double> ours_dec;
    for (int r = 0; r < 5; ++r) {
        ours_dec.push_back(TimeOnce(kOps, [&] {
            decoded.clear();
            const auto error = e::StdEncoding.Decode(decoded, encoded);
            if (error != nullptr) std::abort();
            g_sink += decoded.size();
        }));
    }
    // 3) 我们：DecodeTo（零拷贝）
    std::vector<double> ours_zerocopy;
    for (int r = 0; r < 5; ++r) {
        ours_zerocopy.push_back(TimeOnce(kOps, [&] {
            std::size_t written = 0;
            const auto error = e::StdEncoding.DecodeTo(
                zero_copy.data(), zero_copy.size(), written, encoded);
            if (error != nullptr) std::abort();
            g_sink += written;
        }));
    }
    // 4) OpenSSL：EVP_EncodeBlock
    std::vector<double> ssl_enc;
    for (int r = 0; r < 5; ++r) {
        ssl_enc.push_back(TimeOnce(kOps, [&] {
            const int n = EVP_EncodeBlock(openssl_out.data(),
                                          reinterpret_cast<const unsigned char*>(
                                              payload.data()),
                                          static_cast<int>(payload.size()));
            if (n <= 0) std::abort();
            g_sink += static_cast<std::uint64_t>(n);
        }));
    }
    // 5) OpenSSL：EVP_DecodeBlock
    std::vector<double> ssl_dec;
    for (int r = 0; r < 5; ++r) {
        ssl_dec.push_back(TimeOnce(kOps, [&] {
            const int n = EVP_DecodeBlock(
                openssl_out.data(),
                reinterpret_cast<const unsigned char*>(encoded.data()),
                static_cast<int>(encoded.size()));
            if (n < 0) std::abort();
            g_sink += static_cast<std::uint64_t>(n);
        }));
    }

    Report("ours encode 32B", Summarize(ours_enc), 32.0);
    Report("ours decode 44B", Summarize(ours_dec), 32.0);
    Report("ours decode-to 44B (zero-copy)", Summarize(ours_zerocopy), 32.0);
    Report("openssl encode 32B", Summarize(ssl_enc), 32.0);
    Report("openssl decode 44B", Summarize(ssl_dec), 32.0);

    // 6) 大缓冲吞吐：16 MiB，3 轮（编码 + 解码）
    std::string big(16u << 20, '\0');
    for (std::size_t i = 0; i < big.size(); ++i) {
        big[i] = static_cast<char>((i * 131 + 7) & 0xff);
    }
    const std::string big_encoded = e::StdEncoding.EncodeToString(big);
    std::printf("[bench] big payload=%zuB encoded=%zuB\n", big.size(),
                big_encoded.size());
    {
        std::vector<double> rates;
        for (int r = 0; r < 3; ++r) {
            const auto begin = Clock::now();
            std::string out = e::StdEncoding.EncodeToString(big);
            const double sec = std::chrono::duration<double>(Clock::now() - begin).count();
            rates.push_back(static_cast<double>(big.size()) / sec / 1048576.0);
            g_sink += out.size();
        }
        std::sort(rates.begin(), rates.end());
        std::printf("big encode: median=%.1f MiB/s min=%.1f\n", rates[1], rates[0]);
    }
    {
        std::vector<double> rates;
        for (int r = 0; r < 3; ++r) {
            std::string out;
            out.reserve(big.size());
            const auto begin = Clock::now();
            const auto error = e::StdEncoding.Decode(out, big_encoded);
            const double sec = std::chrono::duration<double>(Clock::now() - begin).count();
            if (error != nullptr) std::abort();
            rates.push_back(static_cast<double>(big.size()) / sec / 1048576.0);
            g_sink += out.size();
        }
        std::sort(rates.begin(), rates.end());
        std::printf("big decode: median=%.1f MiB/s min=%.1f\n", rates[1], rates[0]);
    }
    std::printf("[bench] sink=%llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
