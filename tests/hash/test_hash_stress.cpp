/**
 * @file test_hash_stress.cpp
 * @brief 压测：1 GiB 数据流，量化 CRC32 / Adler32 / SHA-256 的吞吐（MB/s）。
 *
 * ## 条件
 * - Release（库 `-O3`，测试 TU `-O2`），单线程；
 * - 输入为 4 MiB 的确定性缓冲（LCG 生成），重复喂入到 1 GiB；不分配 1 GiB 连续内存，
 *   避免把「内存带宽」误当成「哈希吞吐」；
 * - 每个算法先跑 8 MiB 预热，再计时 1 GiB；
 * - MB/s 同时给出 MiB/s（1 MiB = 1,048,576 B）与 MB/s（1 MB = 1,000,000 B）。
 *
 * ## 验收
 * - CRC32（IEEE）查表 + slicing-by-8 的实测值应显著高于 1 GB/s；
 * - SHA-256 为纯标量实现（未用 SHA-NI），200~500 MB/s 属预期区间；
 * - 只对「灾难性退化」设下限（CRC32 ≥ 1000 MB/s、SHA-256 ≥ 100 MB/s），
 *   避免不同机器/负载下把性能抖动误报成功能失败；真实数值见输出与交付报告。
 */
#include "hash_test_support.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

// 性能下限只在**未插桩**构建里断言：ASan/TSan/UBSan 会把查表与轮函数拖慢
// 2~4 倍（实测 ASan 下 CRC32 只有 800 MB/s），此时用固定吞吐阈值判失败
// 是误报，不是功能退化。插桩时仍打印实测值供人工比对。
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define GO2CPP_HASH_INSTRUMENTED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define GO2CPP_HASH_INSTRUMENTED 1
#endif
#endif
#ifndef GO2CPP_HASH_INSTRUMENTED
#define GO2CPP_HASH_INSTRUMENTED 0
#endif

namespace {

using namespace go2cpp::hash;
using Clock = go2cpp_hash_test::Clock;

constexpr std::uint64_t kGigaByte = 1024ull * 1024ull * 1024ull;
constexpr std::size_t kBufferBytes = 4u * 1024u * 1024u;

struct Measurement {
    double mib_per_second = 0.0;
    double mb_per_second = 0.0;
    std::vector<std::uint8_t> digest;
};

/// 把 `buffer` 重复喂入 `total_bytes`，计时并返回摘要。
template <typename H>
Measurement MeasureStream(ByteSpan buffer, std::uint64_t total_bytes) {
    H hash;
    const auto start = Clock::now();
    std::uint64_t written = 0;
    while (written < total_bytes) {
        hash.Write(buffer);
        written += buffer.size();
    }
    const double seconds = go2cpp_hash_test::SecondsSince(start);

    Measurement result;
    result.digest.resize(hash.Size());
    hash.Sum(ByteSpan(result.digest.data(), result.digest.size()));
    result.mib_per_second = go2cpp_hash_test::MibPerSecond(total_bytes, seconds);
    result.mb_per_second = go2cpp_hash_test::MbPerSecond(total_bytes, seconds);
    return result;
}

template <typename H>
void WarmUp(ByteSpan buffer) {
    H hash;
    for (int i = 0; i < 2; ++i) {
        hash.Write(buffer);
    }
}

void Report(const char* name, const Measurement& result,
            std::uint64_t total_bytes) {
    std::printf("[hash]   %-14s %8.2f MiB/s  %8.2f MB/s  (%llu B, digest %s)\n",
                name, result.mib_per_second, result.mb_per_second,
                static_cast<unsigned long long>(total_bytes),
                go2cpp_hash_test::Hex(AsBytes(result.digest)).c_str());
    std::fflush(stdout);
}

/// ④ 混合场景用的确定性数据（独立 LCG，不依赖 oracle 生成器）。
std::vector<std::uint8_t> MixedData(std::uint64_t seed, std::size_t size) {
    std::vector<std::uint8_t> data(size);
    std::uint64_t state = seed;
    for (std::uint8_t& byte : data) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        byte = static_cast<std::uint8_t>(state >> 56);
    }
    return data;
}

}  // namespace

// ④ 8 线程流式哈希 + 慢喂入 + 中途取消 + 部分数据不一致。
void RunConcurrentMixedTests() {
    using go2cpp::hash::ByteSpan;
    using go2cpp::hash::Sha256;
    go2cpp_hash_test::Announce(
        "=== mixed: 8 threads streaming + slow feed + cancel + partial mismatch ===");

    constexpr int kThreads = 8;
    constexpr std::size_t kBytes = 192u * 1024u;
    // 取消同步参数：取消组每线程喂入 kCancelFeedBlocks 块后阻塞等待 cancel，
    // 主线程等 `started` 达标的最大预算为 kCancelWaitMs；超时即失败并打印诊断。
    constexpr int kCancelFeedBlocks = 4;
    constexpr int kCancelWaitMs = 10000;
    constexpr auto kCancelWait = std::chrono::milliseconds(kCancelWaitMs);
    std::atomic<bool> cancel{false};
    std::atomic<int> started{0};
    std::atomic<int> completed{0};
    std::atomic<int> canceled{0};
    std::atomic<int> mismatches{0};
    std::atomic<int> checks{0};
    // 同步超时计数：任何一侧等不到对方（10s）都记一次并让断言失败，
    // 不允许「悄悄跑完成路径」把平台时序问题伪装成通过。
    std::atomic<int> sync_timeouts{0};

    auto run_job = [&](int id, bool cancellable) {
        const std::uint64_t seed =
            0xC0FFEE0000ULL + static_cast<std::uint64_t>(id) * 0x9E3779B1ULL;
        const std::vector<std::uint8_t> data = MixedData(seed, kBytes);
        const ByteSpan span = go2cpp::hash::AsBytes(data);
        const std::array<std::uint8_t, 32> expected = Sha256::Digest(span);
        Sha256 hash;
        std::size_t offset = 0;
        bool aborted = false;
        int fed_blocks = 0;
        while (offset < data.size()) {
            if (cancellable && cancel.load(std::memory_order_relaxed)) {
                aborted = true;
                break;
            }
            const std::size_t take = std::min<std::size_t>(
                data.size() - offset, 1u + offset % 4093u);
            hash.Write(span.subspan(offset, take));
            offset += take;
            if (cancellable) {
                started.fetch_add(1, std::memory_order_relaxed);
                ++fed_blocks;
                if (fed_blocks >= kCancelFeedBlocks) {
                    // 条件等待，而不是靠墙钟猜时序：取消组喂入 4 块后停在这里
                    // 等主线程置位。原实现会继续喂完 96 块 —— Windows 上
                    // sub-ms 睡眠被 round 到 ~0，主线程 1ms 轮询醒来前 4 线程
                    // 早已跑完，cancel 到达时已无工作可取消
                    // （completed=8 / canceled=0）。超时记录诊断并让断言失败。
                    const auto deadline = Clock::now() + kCancelWait;
                    while (!cancel.load(std::memory_order_acquire)) {
                        if (Clock::now() >= deadline) {
                            sync_timeouts.fetch_add(1,
                                                    std::memory_order_relaxed);
                            std::fprintf(
                                stderr,
                                "[hash] mixed: cancel not observed within %d ms"
                                " (thread %d, offset=%zu/%zu)\n",
                                kCancelWaitMs, id, offset, data.size());
                            break;
                        }
                        std::this_thread::sleep_for(
                            std::chrono::milliseconds(1));
                    }
                    if (cancel.load(std::memory_order_acquire)) {
                        aborted = true;
                        break;
                    }
                }
            }
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }

        // Sum() 两次：不得改变状态，且结果必须稳定。
        const std::vector<std::uint8_t> first = hash.Sum();
        const std::vector<std::uint8_t> second = hash.Sum();
        checks.fetch_add(2, std::memory_order_relaxed);
        if (first != second || first.size() != expected.size()) {
            mismatches.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (aborted) {
            canceled.fetch_add(1, std::memory_order_relaxed);
            const ByteSpan prefix = span.subspan(0, offset);
            Sha256 prefix_hash;
            prefix_hash.Write(prefix);
            const std::array<std::uint8_t, 32> want = Sha256::Digest(prefix);
            checks.fetch_add(2, std::memory_order_relaxed);
            if (prefix_hash.Sum() !=
                std::vector<std::uint8_t>(want.begin(), want.end())) {
                mismatches.fetch_add(1, std::memory_order_relaxed);
            }
            // 取消后停在半途：前缀摘要不得等于全量摘要。
            if (first ==
                std::vector<std::uint8_t>(expected.begin(), expected.end())) {
                mismatches.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }

        checks.fetch_add(1, std::memory_order_relaxed);
        if (!std::equal(first.begin(), first.end(), expected.begin())) {
            mismatches.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        // Sum 之后继续写：状态未被破坏，拼接摘要必须等于一次性摘要。
        const std::vector<std::uint8_t> tail =
            MixedData(seed ^ 0x9E3779B97F4A7C15ULL, 4096);
        hash.Write(go2cpp::hash::AsBytes(tail));
        std::vector<std::uint8_t> combined(data);
        combined.insert(combined.end(), tail.begin(), tail.end());
        const auto combined_expected =
            Sha256::Digest(go2cpp::hash::AsBytes(combined));
        checks.fetch_add(2, std::memory_order_relaxed);
        if (!(hash.Sum() == std::vector<std::uint8_t>(
                                 combined_expected.begin(),
                                 combined_expected.end()))) {
            mismatches.fetch_add(1, std::memory_order_relaxed);
        }
        // 部分数据不一致：篡改尾部一个字节，摘要必须改变。
        std::vector<std::uint8_t> tampered_tail = tail;
        tampered_tail[tampered_tail.size() / 2u] ^= 0x01u;
        Sha256 tampered;
        tampered.Write(span);
        tampered.Write(go2cpp::hash::AsBytes(tampered_tail));
        checks.fetch_add(1, std::memory_order_relaxed);
        if (tampered.Sum() == hash.Sum()) {
            mismatches.fetch_add(1, std::memory_order_relaxed);
        }
        completed.fetch_add(1, std::memory_order_relaxed);
    };

    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        const bool cancellable = t >= kThreads / 2;
        threads.emplace_back([&, t, cancellable] { run_job(t, cancellable); });
    }
    // 等取消组各喂入 kCancelFeedBlocks 块再取消（上限 kCancelWaitMs）。
    // 取消组喂满后自身阻塞等待，两边构成确定性同步点：既不依赖 Windows
    // 定时器粒度，也不会让「取消路径」退化成「全部完成」。
    const auto sync_deadline = Clock::now() + kCancelWait;
    while (started.load(std::memory_order_relaxed) <
           kCancelFeedBlocks * (kThreads / 2)) {
        if (Clock::now() >= sync_deadline) {
            sync_timeouts.fetch_add(1, std::memory_order_relaxed);
            std::fprintf(stderr,
                         "[hash] mixed: wait started>=%d timed out after %d ms"
                         " (started=%d)\n",
                         kCancelFeedBlocks * (kThreads / 2), kCancelWaitMs,
                         started.load(std::memory_order_relaxed));
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    cancel.store(true, std::memory_order_release);
    for (auto& thread : threads) {
        thread.join();
    }

    std::printf(
        "[hash] mixed: completed=%d canceled=%d mismatches=%d checks=%d\n",
        completed.load(std::memory_order_relaxed),
        canceled.load(std::memory_order_relaxed),
        mismatches.load(std::memory_order_relaxed),
        checks.load(std::memory_order_relaxed));
    std::fflush(stdout);
    HASH_CHECK(completed.load(std::memory_order_relaxed) == kThreads / 2);
    HASH_CHECK(canceled.load(std::memory_order_relaxed) == kThreads / 2);
    HASH_CHECK(mismatches.load(std::memory_order_relaxed) == 0);
    HASH_CHECK(sync_timeouts.load(std::memory_order_relaxed) == 0);
}

void RunStressTests() {
    RunConcurrentMixedTests();
    go2cpp_hash_test::Announce(
        "=== stress: 1 GiB streaming throughput (single thread, Release) ===");
    const std::vector<std::uint8_t> buffer =
        go2cpp_hash_test::Generate(kBufferBytes, 0x9e3779b97f4a7c15ULL);
    const ByteSpan span = AsBytes(buffer);

    WarmUp<Crc32>(span);
    WarmUp<Adler32>(span);
    WarmUp<Sha256>(span);
    WarmUp<Md5>(span);
    WarmUp<Sha1>(span);

    std::printf("[hash] streaming 1 GiB through a %zu-byte buffer\n",
                kBufferBytes);

    const Measurement crc = MeasureStream<Crc32>(span, kGigaByte);
    Report("crc32(IEEE)", crc, kGigaByte);

    const Measurement adler = MeasureStream<Adler32>(span, kGigaByte);
    Report("adler32", adler, kGigaByte);

    const Measurement sha256 = MeasureStream<Sha256>(span, kGigaByte);
    Report("sha256", sha256, kGigaByte);

    // MD5 / SHA-1 只作为参考，用 256 MiB 以免测试总时长过长。
    constexpr std::uint64_t kQuarterGigaByte = kGigaByte / 4;
    const Measurement md5 = MeasureStream<Md5>(span, kQuarterGigaByte);
    Report("md5 (256 MiB)", md5, kQuarterGigaByte);

    const Measurement sha1 = MeasureStream<Sha1>(span, kQuarterGigaByte);
    Report("sha1 (256 MiB)", sha1, kQuarterGigaByte);

    // 功能一致性：流式 1 GiB 的 CRC 必须等于「先算 4 MiB 缓冲的 CRC，再把同一
    // 缓冲追加 255 次」的 Update 链——防止压测循环写错（例如少喂一块）。
    std::uint32_t chained = 0;
    const std::uint32_t block_crc = Crc32::ChecksumIEEE(span);
    for (std::uint64_t done = 0; done < kGigaByte; done += buffer.size()) {
        if (done == 0) {
            chained = block_crc;
        } else {
            chained = Crc32::Update(chained, IEEETable, span);
        }
    }
    HASH_CHECK(chained ==
               ((static_cast<std::uint32_t>(crc.digest[0]) << 24) |
                (static_cast<std::uint32_t>(crc.digest[1]) << 16) |
                (static_cast<std::uint32_t>(crc.digest[2]) << 8) |
                static_cast<std::uint32_t>(crc.digest[3])));

    // 灾难性退化下限（打印的实测值才是验收依据）。插桩构建跳过，见文件头说明。
#if !GO2CPP_HASH_INSTRUMENTED
    HASH_CHECK(crc.mb_per_second >= 1000.0);
    HASH_CHECK(adler.mb_per_second >= 500.0);
    HASH_CHECK(sha256.mb_per_second >= 100.0);
    HASH_CHECK(md5.mb_per_second >= 100.0);
    HASH_CHECK(sha1.mb_per_second >= 100.0);
#else
    std::printf("[hash] instrumented build: throughput thresholds skipped\n");
#endif

    // 硬件路径 vs 表驱动：1e7 随机数据、随机分段。
    // x86-64 上 IEEE 走 PCLMULQDQ 折叠、Castagnoli 走 crc32q；把 polynomial
    // 置 0 可强制同一个 Update 走表驱动，二者必须逐字节一致（含分段拼接）。
    {
        std::uint64_t rng = 0x243f6a8885a308d3ull;
        const auto next = [&rng]() {
            rng ^= rng << 13;
            rng ^= rng >> 7;
            rng ^= rng << 17;
            return rng;
        };
        constexpr std::size_t kRandomBytes = 10000000;
        std::vector<std::uint8_t> random(kRandomBytes);
        for (auto& byte : random) {
            byte = static_cast<std::uint8_t>(next());
        }
        Table ieee_table = MakeTable(IEEE);
        ieee_table.polynomial = 0;
        Table castagnoli_table = MakeTable(Castagnoli);
        castagnoli_table.polynomial = 0;

        std::uint32_t hw_ieee = 0;
        std::uint32_t tab_ieee = 0;
        std::uint32_t hw_cast = 0;
        std::uint32_t tab_cast = 0;
        std::size_t offset = 0;
        std::size_t segments = 0;
        while (offset < kRandomBytes) {
            const std::size_t take =
                std::min<std::size_t>(kRandomBytes - offset, 1 + next() % 4096u);
            const ByteSpan piece = AsBytes(random.data() + offset, take);
            hw_ieee = Crc32::Update(hw_ieee, IEEETable, piece);
            tab_ieee = Crc32::Update(tab_ieee, ieee_table, piece);
            hw_cast = Crc32::Update(hw_cast, CastagnoliTable, piece);
            tab_cast = Crc32::Update(tab_cast, castagnoli_table, piece);
            offset += take;
            ++segments;
        }
        HASH_CHECK(hw_ieee == tab_ieee);
        HASH_CHECK(hw_cast == tab_cast);
        // 与一次性结果一致（同一数据、从 0 开始），验证分段拼接语义。
        HASH_CHECK(hw_ieee == Crc32::ChecksumIEEE(AsBytes(random)));
        HASH_CHECK(hw_cast == Crc32::Checksum(AsBytes(random), CastagnoliTable));
        std::printf("[hash] hw-vs-table 1e7: segments=%zu ieee=%08x castagnoli=%08x %s\n",
                    segments, hw_ieee, hw_cast,
                    (hw_ieee == tab_ieee && hw_cast == tab_cast) ? "OK" : "FAIL");
        std::fflush(stdout);
    }
}
