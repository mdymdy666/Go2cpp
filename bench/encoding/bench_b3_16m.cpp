/**
 * @file bench_b3_16m.cpp
 * @brief B3：16 MiB base64 编码/解码 5 轮基准（compute 与 alloc 两口径）。
 *
 * 口径：1 轮预热 + 5 轮采样；每轮输出 MiB/s，统计 median/min/CV。
 * 配方：taskset -c 5 /tmp/bench_b3_16m；Go 对照见 go_b3_16m.go（同窗口）。
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "go2cpp/encoding/base64.hpp"

namespace e = go2cpp::encoding;
using Clock = std::chrono::steady_clock;
volatile unsigned long long sink = 0;

static void stats(const char* name, std::vector<double> xs) {
    std::sort(xs.begin(), xs.end());
    double sum = 0;
    for (double v : xs) sum += v;
    double mean = sum / xs.size(), var = 0;
    for (double v : xs) var += (v - mean) * (v - mean);
    var /= xs.size();
    std::printf("%-24s median=%.2f min=%.2f CV=%.2f%% samples=", name,
                xs[xs.size() / 2], xs.front(), 100 * std::sqrt(var) / mean);
    for (double v : xs) std::printf("%.2f ", v);
    std::printf("\n");
}

int main() {
    const std::size_t n = 16u << 20;
    std::string big(n, '\0');
    for (std::size_t i = 0; i < n; ++i) big[i] = static_cast<char>((i * 131 + 7) & 0xff);
    std::string enc(e::StdEncoding.EncodedLen(n), '\0');
    std::string dec(e::StdEncoding.DecodedLen(e::StdEncoding.EncodedLen(n)), '\0');
    std::size_t written = 0;
    enc.clear();
    e::StdEncoding.Encode(enc, big);
    const auto setup_error = e::StdEncoding.DecodeTo(dec.data(), dec.size(), written, enc);
    if (setup_error != nullptr || written != n) {
        std::fprintf(stderr, "setup err=%s written=%zu enc=%zu\n",
                     setup_error ? setup_error->Message().c_str() : "null", written, enc.size());
        return 2;
    }
    std::vector<double> enc_t, dec_t, enca_t, deca_t;
    for (int r = 0; r < 6; ++r) {
        enc.clear();
        auto t0 = Clock::now();
        e::StdEncoding.Encode(enc, big);
        auto t1 = Clock::now();
        e::StdEncoding.DecodeTo(dec.data(), dec.size(), written, enc);
        auto t2 = Clock::now();
        if (r == 0) continue;
        enc_t.push_back(n / std::chrono::duration<double>(t1 - t0).count() / 1048576.0);
        dec_t.push_back(n / std::chrono::duration<double>(t2 - t1).count() / 1048576.0);
    }
    for (int r = 0; r < 6; ++r) {
        auto t0 = Clock::now();
        std::string out = e::StdEncoding.EncodeToString(big);
        auto t1 = Clock::now();
        std::string back;
        auto err = e::StdEncoding.Decode(back, enc);
        auto t2 = Clock::now();
        if (err != nullptr) return 3;
        sink += out.size() + back.size();
        if (r == 0) continue;
        enca_t.push_back(n / std::chrono::duration<double>(t1 - t0).count() / 1048576.0);
        deca_t.push_back(n / std::chrono::duration<double>(t2 - t1).count() / 1048576.0);
    }
    stats("encode compute MiB/s", enc_t);
    stats("decode compute MiB/s", dec_t);
    stats("encode alloc MiB/s", enca_t);
    stats("decode alloc MiB/s", deca_t);
    std::printf("sink=%llu\n", sink);
    return 0;
}
