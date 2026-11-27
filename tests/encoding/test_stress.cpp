/**
 * @file test_stress.cpp
 * @brief `encoding` 模块压测：1 MiB 数据的 base64 / hex 编解码吞吐。
 *
 * @details 方法：固定 1 MiB 随机数据，预热后重复 15 轮，取**最快一轮**换算
 *          MiB/s（取最快而不是平均，是为了减少 WSL 调度抖动的影响；每轮结果
 *          都打印，便于看出离群值）。压测条件：Release/-O2、单线程。
 *
 *          这不是微基准框架，不承诺与其它机器可比；数字用于确认实现没有
 *          意外的逐字节退化（例如每字节一次字符串分配）。
 */

#include "encoding_test_support.hpp"

#include "go2cpp/encoding/base64.hpp"
#include "go2cpp/encoding/hex.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <string>
#include <string_view>
#include <thread>

namespace e = go2cpp::encoding;

namespace {

constexpr std::size_t kMiB = 1024 * 1024;

/// 对 `fn` 重复计时，打印每一轮并返回最快耗时（秒）。
template <typename Fn>
double TimeBest(const char* label, std::size_t bytes, int rounds, Fn&& fn) {
    double best = std::numeric_limits<double>::infinity();
    std::printf("[encoding] %s (%d rounds)\n", label, rounds);
    for (int round = 0; round < rounds; ++round) {
        const auto start = go2cpp_encoding_test::Clock::now();
        fn();
        const double seconds = go2cpp_encoding_test::SecondsSince(start);
        best = std::min(best, seconds);
        go2cpp_encoding_test::ReportThroughput(label, bytes, seconds);
    }
    go2cpp_encoding_test::ReportThroughput(label, bytes, best);
    return best;
}

// ===========================================================================
// B3 补测（2026-11-27）：①1e6 编解码 ②10 万随机 ④混合
// 变异靶：base64/hex 解码的非法字符校验。
// ===========================================================================

void TestB3MillionCodec() {
    std::printf("[encoding] B3-1: 1e6 base64/hex encode+decode iterations\n");
    const std::string data = "Go2Cpp-B3-payload";
    constexpr int kIterations = 1000000;
    int mismatches = 0;
    const auto start = go2cpp_encoding_test::Clock::now();
    for (int i = 0; i < kIterations; ++i) {
        std::string encoded;
        std::string decoded;
        go2cpp::ErrorPtr error;
        if ((i % 2) == 0) {
            e::StdEncoding.Encode(encoded, data);
            error = e::StdEncoding.Decode(decoded, encoded);
        } else {
            e::Hex::Encode(encoded, data);
            error = e::Hex::Decode(decoded, encoded);
        }
        if (error || decoded != data) {
            ++mismatches;
        }
        if (i % 1000 == 0) {
            ENCODING_CHECK(!error);
            ENCODING_CHECK(decoded == data);
        }
    }
    const double seconds = go2cpp_encoding_test::SecondsSince(start);
    ENCODING_CHECK(mismatches == 0);
    std::printf(
        "[encoding] B3-1 done: 1e6 iterations in %.3f s (%.0f ops/s), "
        "mismatches=%d\n",
        seconds, kIterations / seconds, mismatches);
}

void TestB3Random100k() {
    std::printf("[encoding] B3-2: 100000 fixed-seed random codec roundtrips\n");
    std::mt19937_64 rng(20261127);
    constexpr int kRounds = 100000;
    int mismatches = 0;
    for (int i = 0; i < kRounds; ++i) {
        const std::size_t len = 1 + static_cast<std::size_t>(rng() % 256);
        std::string data(len, '\0');
        for (char& ch : data) {
            ch = static_cast<char>(rng() & 0xFFU);
        }
        const bool use_base64 = (rng() % 2) == 0;
        std::string encoded;
        std::string decoded;
        go2cpp::ErrorPtr error;
        if (use_base64) {
            e::StdEncoding.Encode(encoded, data);
            error = e::StdEncoding.Decode(decoded, encoded);
        } else {
            e::Hex::Encode(encoded, data);
            error = e::Hex::Decode(decoded, encoded);
        }
        ENCODING_CHECK(!error);
        ENCODING_CHECK(decoded == data);
        if (error || decoded != data) {
            ++mismatches;
        }
    }
    ENCODING_CHECK(mismatches == 0);
    std::printf("[encoding] B3-2 done: 100000 random roundtrips, mismatches=%d\n",
                mismatches);
}

void TestB3Mixed() {
    std::printf(
        "[encoding] B3-4: mixed (4 MiB + slow chunks + invalid input + 4 "
        "threads)\n");
    std::mt19937_64 rng(20261128);

    // (a) 4 MiB 大对象 base64 往返。
    {
        const std::string big =
            go2cpp_encoding_test::RandomBytes(rng, 4 * 1024 * 1024);
        std::string encoded;
        e::StdEncoding.Encode(encoded, big);
        std::string decoded;
        const go2cpp::ErrorPtr error = e::StdEncoding.Decode(decoded, encoded);
        ENCODING_CHECK(!error);
        ENCODING_CHECK(decoded == big);
    }

    // (b) 慢分块流：1 KiB 分块 hex 编码、2 KiB 分块解码拼接。
    {
        const std::string big =
            go2cpp_encoding_test::RandomBytes(rng, 1024 * 1024);
        std::string encoded;
        for (std::size_t offset = 0; offset < big.size(); offset += 1024) {
            const std::size_t n =
                std::min<std::size_t>(1024, big.size() - offset);
            std::string piece;
            e::Hex::Encode(piece, std::string_view(big.data() + offset, n));
            encoded.append(piece);
        }
        ENCODING_CHECK(encoded.size() == big.size() * 2);
        std::string decoded;
        for (std::size_t offset = 0; offset < encoded.size(); offset += 2048) {
            const std::size_t n =
                std::min<std::size_t>(2048, encoded.size() - offset);
            std::string piece;
            const go2cpp::ErrorPtr error = e::Hex::Decode(
                piece, std::string_view(encoded.data() + offset, n));
            ENCODING_CHECK(!error);
            decoded.append(piece);
        }
        ENCODING_CHECK(decoded == big);
    }

    // (c) 部分失败：非法/截断输入必须报错。
    {
        std::string out;
        ENCODING_CHECK(e::StdEncoding.Decode(out, "!!!!") != nullptr);
        ENCODING_CHECK(e::StdEncoding.Decode(out, "AAAAA") != nullptr);
        ENCODING_CHECK(e::Hex::Decode(out, "abc") != nullptr);
        ENCODING_CHECK(e::Hex::Decode(out, "zz") != nullptr);
    }

    // (d) 4 线程并发编解码。
    {
        std::atomic<int> bad{0};
        const auto worker = [&bad](int id) {
            std::mt19937_64 local(9000 + static_cast<std::uint64_t>(id));
            for (int round = 0; round < 100; ++round) {
                std::string data =
                    go2cpp_encoding_test::RandomBytes(local, 256);
                std::string encoded;
                e::StdEncoding.Encode(encoded, data);
                std::string decoded;
                const go2cpp::ErrorPtr error =
                    e::StdEncoding.Decode(decoded, encoded);
                if (error || decoded != data) {
                    bad.fetch_add(1, std::memory_order_relaxed);
                }
            }
        };
        std::thread threads[4];
        for (int i = 0; i < 4; ++i) {
            threads[i] = std::thread(worker, i);
        }
        for (std::thread& thread : threads) {
            thread.join();
        }
        ENCODING_CHECK(bad.load(std::memory_order_relaxed) == 0);
    }
    std::printf(
        "[encoding] B3-4 done: large+slow+invalid+4 threads ok\n");
}

void TestB3GapTests() {
    TestB3MillionCodec();
    TestB3Random100k();
    TestB3Mixed();
}

}  // namespace

void RunStressTests() {
    go2cpp_encoding_test::Announce("stress: 1 MiB base64 / hex throughput");

    std::mt19937_64 rng(0x572e55);
    const std::string data = go2cpp_encoding_test::RandomBytes(rng, kMiB);
    std::printf(
        "[encoding] environment: 1 MiB = %zu bytes, single thread, Release/-O2\n",
        kMiB);

    volatile std::size_t sink = 0;

    // ---- base64 编码 ----
    {
        const std::string encoded = e::StdEncoding.EncodeToString(data);
        ENCODING_CHECK(encoded.size() == e::StdEncoding.EncodedLen(data.size()));
        TimeBest("base64 StdEncoding encode", data.size(), 15, [&] {
            std::string out;
            out.reserve(encoded.size());
            e::StdEncoding.Encode(out, data);
            sink += out.size();
        });
        TimeBest("base64 URLEncoding encode", data.size(), 15, [&] {
            std::string out;
            out.reserve(encoded.size());
            e::URLEncoding.Encode(out, data);
            sink += out.size();
        });

        // ---- base64 解码 ----
        TimeBest("base64 StdEncoding decode", encoded.size(), 15, [&] {
            std::string out;
            out.reserve(data.size());
            const auto error = e::StdEncoding.Decode(out, encoded);
            ENCODING_CHECK(error == nullptr);
            sink += out.size();
        });
        const std::string url_encoded = e::URLEncoding.EncodeToString(data);
        TimeBest("base64 URLEncoding decode", url_encoded.size(), 15, [&] {
            std::string out;
            out.reserve(data.size());
            const auto error = e::URLEncoding.Decode(out, url_encoded);
            ENCODING_CHECK(error == nullptr);
            sink += out.size();
        });
    }

    // ---- base64 Raw（无填充）----
    {
        const std::string raw = e::RawStdEncoding.EncodeToString(data);
        ENCODING_CHECK(raw.size() == e::RawStdEncoding.EncodedLen(data.size()));
        TimeBest("base64 RawStdEncoding encode", data.size(), 15, [&] {
            std::string out;
            out.reserve(raw.size());
            e::RawStdEncoding.Encode(out, data);
            sink += out.size();
        });
        TimeBest("base64 RawStdEncoding decode", raw.size(), 15, [&] {
            std::string out;
            out.reserve(data.size());
            const auto error = e::RawStdEncoding.Decode(out, raw);
            ENCODING_CHECK(error == nullptr);
            sink += out.size();
        });
    }

    // ---- hex ----
    {
        const std::string encoded = e::Hex::EncodeToString(data);
        ENCODING_CHECK(encoded.size() == kMiB * 2);
        TimeBest("hex encode", data.size(), 15, [&] {
            std::string out;
            out.reserve(encoded.size());
            e::Hex::Encode(out, data);
            sink += out.size();
        });
        TimeBest("hex decode", encoded.size(), 15, [&] {
            std::string out;
            out.reserve(data.size());
            const auto error = e::Hex::Decode(out, encoded);
            ENCODING_CHECK(error == nullptr);
            sink += out.size();
        });
        // 大写输入性能应与小写一致（同一查表路径）。
        std::string upper = encoded;
        for (char& c : upper) {
            if (c >= 'a' && c <= 'f') {
                c = static_cast<char>(c - 'a' + 'A');
            }
        }
        TimeBest("hex decode (uppercase)", upper.size(), 15, [&] {
            std::string out;
            out.reserve(data.size());
            const auto error = e::Hex::Decode(out, upper);
            ENCODING_CHECK(error == nullptr);
            sink += out.size();
        });
    }

    // 防止优化器把上面的计算全部删掉；同时输出一个可核对的校验值。
    std::printf("[encoding] stress sink (bytes processed, mod 2^32) = %zu\n",
                static_cast<std::size_t>(sink & 0xffffffffu));

    TestB3GapTests();
}
