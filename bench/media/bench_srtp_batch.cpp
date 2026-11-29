/**
 * @file bench_srtp_batch.cpp
 * @brief SRTP 逐包 Protect vs 批量 ProtectBatch 的同进程、同窗口微基准（九阶段 ④）。
 *
 * @details 目的不是「比工业库快」，而是验证架构改动的净收益：批量路径把
 *          AES-128 key schedule 从「每包一次」降为「每批一次」，并把输出缓冲
 *          从「每包一次 vector 分配」降为「每批一次 reserve」。加密/认证算法
 *          完全相同，因此正确性已由 test_srtp.cpp 的逐字节对拍保证。
 *
 * 口径：每轮固定 16 包 × iterations 批；输出 ns/包 与 5 轮中位 + CV；
 *       逐包与批量在同一进程、同一核上交替（先逐包后批量，各 5 轮）。
 * 复跑：g++ -O3 -DNDEBUG -std=c++20 -Iinclude bench/media/bench_srtp_batch.cpp \
 *         .build-med9/libgo2cpp_media.a -lssl -lcrypto -lpthread -o /tmp/bench_srtp_batch
 *       taskset -c 2 /tmp/bench_srtp_batch 5 8000
 *
 * @author go2cpp contributors
 * @date 2026-11-29
 * @copyright MIT License
 */

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "go2cpp/media/srtp.hpp"

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kPackets = 16;
constexpr std::size_t kPayloadBytes = 1200;

struct Summary {
    double median_ns = 0.0;
    double cv_pct = 0.0;
};

Summary Summarize(std::vector<double> values) {
    Summary s;
    if (values.empty()) {
        return s;
    }
    std::sort(values.begin(), values.end());
    s.median_ns = values[values.size() / 2];
    double mean = 0.0;
    for (double v : values) {
        mean += v;
    }
    mean /= static_cast<double>(values.size());
    double var = 0.0;
    for (double v : values) {
        const double d = v - mean;
        var += d * d;
    }
    var /= static_cast<double>(values.size());
    s.cv_pct = mean > 0.0 ? (std::sqrt(var) / mean) * 100.0 : 0.0;
    return s;
}

double NsPerPacket(const Clock::time_point& start, const Clock::time_point& end,
                   long iterations) {
    const double ns = std::chrono::duration<double>(end - start).count() * 1e9;
    return ns / (static_cast<double>(iterations) * static_cast<double>(kPackets));
}

std::vector<std::uint8_t> MakePacket(std::uint16_t seq, std::uint32_t ssrc) {
    std::vector<std::uint8_t> packet(12 + kPayloadBytes);
    packet[0] = 0x80;
    packet[1] = 96;
    packet[2] = static_cast<std::uint8_t>(seq >> 8U);
    packet[3] = static_cast<std::uint8_t>(seq & 0xFFU);
    packet[8] = static_cast<std::uint8_t>(ssrc >> 24U);
    packet[9] = static_cast<std::uint8_t>(ssrc >> 16U);
    packet[10] = static_cast<std::uint8_t>(ssrc >> 8U);
    packet[11] = static_cast<std::uint8_t>(ssrc & 0xFFU);
    for (std::size_t i = 0; i < kPayloadBytes; ++i) {
        packet[12 + i] = static_cast<std::uint8_t>((i * 31U + seq) & 0xFFU);
    }
    return packet;
}

int Run(int rounds, long iterations) {
    go2cpp::media::SrtpSession session;
    go2cpp::media::SrtpSessionKeys keys;
    std::array<std::uint8_t, 16> master_key{};
    std::array<std::uint8_t, 14> master_salt{};
    for (std::size_t i = 0; i < master_key.size(); ++i) {
        master_key[i] = static_cast<std::uint8_t>(0x10U + i);
    }
    for (std::size_t i = 0; i < master_salt.size(); ++i) {
        master_salt[i] = static_cast<std::uint8_t>(0x20U + i);
    }
    if (go2cpp::media::DeriveSrtpSessionKeys(go2cpp::media::kAesCm128HmacSha1_80,
                                             master_key.data(), master_key.size(),
                                             master_salt.data(), master_salt.size(), 0, 0,
                                             &keys) != go2cpp::media::SrtpKdfStatus::kOk) {
        std::fprintf(stderr, "derive keys failed\n");
        return 1;
    }
    if (!session.SetSessionKey(keys)) {
        std::fprintf(stderr, "set keys failed\n");
        return 1;
    }

    std::array<std::vector<std::uint8_t>, kPackets> packets;
    std::array<const std::uint8_t*, kPackets> ptrs{};
    std::array<std::size_t, kPackets> sizes{};
    std::array<std::uint32_t, kPackets> rocs{};
    std::array<std::uint16_t, kPackets> seqs{};
    for (std::size_t i = 0; i < kPackets; ++i) {
        seqs[i] = static_cast<std::uint16_t>(1000 + i);
        packets[i] = MakePacket(seqs[i], 0x11223344U);
        ptrs[i] = packets[i].data();
        sizes[i] = packets[i].size();
        rocs[i] = 0;
    }

    std::vector<double> per_ns;
    std::vector<double> batch_ns;
    std::vector<std::uint8_t> out;
    std::vector<std::size_t> out_sizes;
    for (int r = 0; r < rounds; ++r) {
        auto start = Clock::now();
        for (long it = 0; it < iterations; ++it) {
            for (std::size_t i = 0; i < kPackets; ++i) {
                if (!session.Protect(ptrs[i], sizes[i], rocs[i], seqs[i], &out)) {
                    std::fprintf(stderr, "single protect failed\n");
                    return 1;
                }
            }
        }
        auto end = Clock::now();
        const double per = NsPerPacket(start, end, iterations);
        per_ns.push_back(per);

        start = Clock::now();
        for (long it = 0; it < iterations; ++it) {
            if (!session.ProtectBatch(ptrs.data(), sizes.data(), rocs.data(), seqs.data(),
                                      kPackets, &out, &out_sizes)) {
                std::fprintf(stderr, "batch protect failed\n");
                return 1;
            }
        }
        end = Clock::now();
        const double batch = NsPerPacket(start, end, iterations);
        batch_ns.push_back(batch);
        std::printf("MEDIA_SRTP round=%d per_packet_ns=%.3f batch_ns=%.3f\n", r + 1, per, batch);
        std::fflush(stdout);
    }
    const Summary per = Summarize(per_ns);
    const Summary batch = Summarize(batch_ns);
    std::printf("MEDIA_SRTP_SUMMARY impl=per_packet median_ns=%.3f cv_pct=%.3f\n", per.median_ns,
                per.cv_pct);
    std::printf("MEDIA_SRTP_SUMMARY impl=batch median_ns=%.3f cv_pct=%.3f\n", batch.median_ns,
                batch.cv_pct);
    std::printf("MEDIA_SRTP_RATIO batch_over_per=%.4f\n", batch.median_ns / per.median_ns);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const int rounds = argc > 1 ? std::atoi(argv[1]) : 5;
    const long iterations = argc > 2 ? std::atol(argv[2]) : 8000;
    return Run(rounds, iterations);
}
