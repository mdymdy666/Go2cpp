// SPDX-License-Identifier: BSD-3-Clause
/**
 * @file bench_sha256_blocks.cpp
 * @brief SHA-256 的 L1/L2 基准：64 字节块（1e6 条独立消息 / 1e6 次流式 Write）
 *        与 4 MiB 大块，各 5 轮，输出中位与 CV。
 *
 * @details 三件套「第三件」的 L2 压测（≥1e6）与「第二件」的同窗口 A/B 都用本
 *          程序：改动前后各跑一次，5 轮中位 + CV<5% 才算稳定。绑核由调用方
 *          `taskset -c N` 负责；本程序只做同进程内的重复测量。
 *
 *          场景设计依据真实调用形态（见 hash.hpp「生产调用方」）：
 *          - A：1e6 条 64 B 短消息一次性摘要（ETag / key_id / 去重）；
 *          - B：1e6 次 64 B 流式 Write（帧校验逐包累加）；
 *          - C：16 次 4 MiB 一次性摘要（整文件 / 整资源校验）。
 *
 *          每条场景的 digest 首字节被累加后打印，防止编译器把整段循环消掉。
 *
 * 编译（WSL2，GCC 13）：
 *   g++ -std=c++17 -O2 -Iinclude bench/hash/bench_sha256_blocks.cpp \
 *       src/hash/sha256.cpp -o /tmp/bench_sha256 && taskset -c 4 /tmp/bench_sha256
 */

#include "go2cpp/hash/sha256.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

using go2cpp::hash::AsBytes;
using go2cpp::hash::Sha256;

constexpr std::size_t kBlock = 64;
constexpr std::size_t kMessages = 1000000;   ///< L2：≥1e6 条消息
constexpr std::size_t kBigBytes = 4u << 20;  ///< 4 MiB 大块
constexpr int kRounds = 5;                   ///< 5 轮中位 + CV

double NowNs() {
    return std::chrono::duration<double, std::nano>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/// 中位与变异系数（CV = 标准差 / 均值，百分比）。
struct Stats {
    double median_mibps;
    double cv_pct;
};

Stats Summarize(std::vector<double> samples) {
    std::sort(samples.begin(), samples.end());
    const std::size_t n = samples.size();
    double sum = 0.0;
    for (double v : samples) sum += v;
    const double mean = sum / static_cast<double>(n);
    double var = 0.0;
    for (double v : samples) var += (v - mean) * (v - mean);
    var /= static_cast<double>(n - 1);
    return {samples[n / 2], 100.0 * std::sqrt(var) / mean};
}

double MiBps(std::size_t bytes, double ns) {
    return (static_cast<double>(bytes) / 1048576.0) / (ns * 1e-9);
}

/// 一场景的 5 轮采样：`body` 内部完成一次完整遍历。
template <typename Body>
Stats RunRounds(std::size_t bytes, Body&& body) {
    std::vector<double> samples;
    samples.reserve(kRounds);
    for (int round = 0; round < kRounds; ++round) {
        const double begin = NowNs();
        body();
        samples.push_back(MiBps(bytes, NowNs() - begin));
    }
    return Summarize(std::move(samples));
}

/// 造 1e6 条 64 B 消息（64 MiB）与一个 4 MiB 大块，内容确定（xorshift 固定种子）。
struct Fixture {
    std::vector<std::uint8_t> messages;  ///< kMessages * kBlock
    std::vector<std::uint8_t> big;       ///< kBigBytes

    Fixture() : messages(kMessages * kBlock), big(kBigBytes) {
        std::uint64_t x = 0x9e3779b97f4a7c15ULL;  // 固定种子，保证可复现
        for (std::uint8_t& b : messages) {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            b = static_cast<std::uint8_t>(x >> 24);
        }
        for (std::uint8_t& b : big) {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            b = static_cast<std::uint8_t>(x >> 24);
        }
    }
};

}  // namespace

int main() {
    Fixture fx;
    std::uint8_t sink = 0;

    // 正确性自检：DigestMany 与逐条 Digest 逐字节一致（固定种子、长度 0..199）。
    {
        std::uint32_t rng = 0x5eed1234u;
        std::uint8_t expect[7 * 32];
        std::uint8_t got[7 * 32];
        go2cpp::hash::ByteSpan batch[7];
        int mismatches = 0;
        for (int t = 0; t < 142; ++t) {
            for (int k = 0; k < 7; ++k) {
                rng = rng * 1664525u + 1013904223u;
                const std::size_t len = rng % 200;
                const std::size_t off = (rng >> 9) % (fx.big.size() - len);
                batch[k] = AsBytes(fx.big.data() + off, len);
                const auto d = Sha256::Digest(AsBytes(fx.big.data() + off, len));
                std::memcpy(expect + k * 32, d.data(), 32);
            }
            Sha256::DigestMany(batch, 7, got);
            for (int k = 0; k < 7; ++k) {
                if (std::memcmp(expect + k * 32, got + k * 32, 32) != 0) ++mismatches;
            }
        }
        std::printf("[bench] digestmany-vs-digest: checks=%d mismatches=%d\n",
                    142 * 7, mismatches);
    }

    // 场景 A：1e6 条 64 B 独立消息，一次性 Digest（无对象复用）。
    const Stats a = RunRounds(kMessages * kBlock, [&]() {
        for (std::size_t i = 0; i < kMessages; ++i) {
            const auto digest = Sha256::Digest(
                AsBytes(fx.messages.data() + i * kBlock, kBlock));
            sink ^= digest[0];
        }
    });

    // 场景 B：1e6 次 64 B 流式 Write（单实例、单消息 64 MiB）。
    const Stats b = RunRounds(kMessages * kBlock, [&]() {
        Sha256 h;
        for (std::size_t i = 0; i < kMessages; ++i) {
            h.Write(AsBytes(fx.messages.data() + i * kBlock, kBlock));
        }
        sink ^= h.Sum()[0];
    });

    // 场景 C：16 次 4 MiB 一次性 Digest（64 MiB 总量）。
    const Stats c = RunRounds(kBigBytes * 16, [&]() {
        for (std::size_t i = 0; i < 16; ++i) {
            const auto digest = Sha256::Digest(AsBytes(fx.big.data(), kBigBytes));
            sink ^= digest[0];
        }
    });

    // 场景 D：1e6 条 64 B 独立消息，一次 DigestMany 批量调用。
    std::vector<go2cpp::hash::ByteSpan> spans;
    spans.reserve(kMessages);
    for (std::size_t i = 0; i < kMessages; ++i) {
        spans.emplace_back(fx.messages.data() + i * kBlock, kBlock);
    }
    std::vector<std::uint8_t> digests(kMessages * Sha256::kSize);
    const Stats d = RunRounds(kMessages * kBlock, [&]() {
        Sha256::DigestMany(spans.data(), spans.size(), digests.data());
        for (std::size_t i = 0; i < kMessages; i += 4096) {
            sink ^= digests[i * Sha256::kSize];
        }
    });

    std::printf("[bench] sha256 hardware=%d\n", Sha256::HardwareAccelerated() ? 1 : 0);
    std::printf("[bench] A 1e6x64B Digest      : median %8.2f MiB/s  CV %5.2f%%\n",
                a.median_mibps, a.cv_pct);
    std::printf("[bench] B 1e6x64B streaming   : median %8.2f MiB/s  CV %5.2f%%\n",
                b.median_mibps, b.cv_pct);
    std::printf("[bench] C 16x4MiB Digest      : median %8.2f MiB/s  CV %5.2f%%\n",
                c.median_mibps, c.cv_pct);
    std::printf("[bench] D 1e6x64B DigestMany  : median %8.2f MiB/s  CV %5.2f%%\n",
                d.median_mibps, d.cv_pct);
    std::printf("[bench] sink=%02x\n", static_cast<unsigned>(sink));
    return 0;
}
