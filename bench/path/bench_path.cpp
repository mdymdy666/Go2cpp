/**
 * @file bench_path.cpp
 * @brief path 模块微基准：L2 1e6 延迟分位、L3 10 万固定种子、L5 混合、
 *        18 类前 5 类 + 5 维对照（ours 侧）。
 *
 * 用法：
 *   g++ -std=c++20 -O2 -Iinclude bench/path/bench_path.cpp src/path/path.cpp \
 *       -o /tmp/bench_path && taskset -c 2 /tmp/bench_path
 *
 * 输出 `RESULT` 行供 driver 汇总中位/CV；`CLASS` 行给 18 类前 5 类。
 */
#include "go2cpp/path/filepath.hpp"
#include "go2cpp/path/path.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

std::size_t g_sink = 0;

/// @brief 批量计时：每批 100 次，返回 ns/op。
template <typename Fn>
double NsPerOp(int iterations, Fn fn) {
    constexpr int kBatch = 100;
    const auto start = Clock::now();
    for (int i = 0; i < iterations; i += kBatch) {
        for (int j = 0; j < kBatch; ++j) {
            g_sink += fn(i + j);
        }
    }
    const auto end = Clock::now();
    const double ns =
        std::chrono::duration<double, std::nano>(end - start).count();
    return ns / static_cast<double>(iterations);
}

void Report(const char* op, double ns) {
    std::printf("RESULT impl=ours op=%s ns=%.3f mops=%.2f\n", op, ns,
                1000.0 / ns);
}

struct Rng final {
    std::uint64_t state;
    std::uint64_t Next() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
};

}  // namespace

int main() {
    using go2cpp::path::Clean;
    using go2cpp::path::CompiledPattern;
    using go2cpp::path::Join;
    using go2cpp::path::Match;
    using go2cpp::path::MatchChecked;
    namespace fp = go2cpp::path::Filepath;

    static const char* const kCleanPaths[] = {
        "/usr/local/share/app.ini",
        "./config/../conf/app.ini",
        "a/b/c/../../d//./e",
        "../a/./b/../../c",
        "目录/文件.txt/../日志.log",
    };

    // 5 维（ours 侧）：Join/Clean/Match/ToSlash/IsAbs。
    Report("Join", NsPerOp(1000000, [](int i) {
               const int row = i & 3;
               static const char* const parts[4][4] = {
                   {"usr", "local", "share", "app.ini"},
                   {"etc", "go2cpp", "", "config.toml"},
                   {"", "var", "log", "app.log"},
                   {"opt", "app", "bin", "run"},
               };
               return Join(parts[row][0], parts[row][1], parts[row][2],
                           parts[row][3])
                   .size();
           }));
    Report("Clean", NsPerOp(1000000, [](int i) {
               return Clean(kCleanPaths[i % 5]).size();
           }));
    Report("Match", NsPerOp(1000000, [](int i) {
               static const char* const pairs[4][2] = {
                   {"*.cpp", "file.cpp"},
                   {"src/*.h", "src/a.h"},
                   {"a?c", "abc"},
                   {"[a-z]*", "hello"},
               };
               const int row = i & 3;
               return Match(pairs[row][0], pairs[row][1]) ? 1u : 0u;
           }));
    Report("ToSlash", NsPerOp(1000000, [](int) {
               return fp::ToSlash("src/path/module/file.cpp").size();
           }));
    Report("IsAbs", NsPerOp(1000000, [](int i) {
               return fp::IsAbs(kCleanPaths[i % 5]) ? 1u : 0u;
           }));
    Report("Base", NsPerOp(1000000, [](int i) {
               return fp::Base(kCleanPaths[i % 5]).size();
           }));
    Report("Dir", NsPerOp(1000000, [](int i) {
               return fp::Dir(kCleanPaths[i % 5]).size();
           }));
    Report("Rel", NsPerOp(1000000, [](int) {
               std::string out;
               return fp::Rel("/usr/local/share/app.ini",
                              "/usr/local/conf/app.ini", &out)
                          ? out.size()
                          : 0u;
           }));
    const CompiledPattern compiled_cpp("*.cpp");
    Report("CompiledMatch", NsPerOp(1000000, [&compiled_cpp](int) {
               return compiled_cpp.Match("file.cpp").matched ? 1u : 0u;
           }));

    // L2：1e6 次 Join，批大小 100 → 1 万样本，报 ns/op 的 p50/p99。
    {
        constexpr int kIterations = 1000000;
        constexpr int kBatch = 100;
        std::vector<double> samples;
        samples.reserve(kIterations / kBatch);
        const char* const parts[4] = {"usr", "local", "share", "app.ini"};
        for (int i = 0; i < kIterations; i += kBatch) {
            const auto start = Clock::now();
            for (int j = 0; j < kBatch; ++j) {
                g_sink += Join(parts[0], parts[1], parts[2], parts[3]).size();
            }
            const auto end = Clock::now();
            samples.push_back(
                std::chrono::duration<double, std::nano>(end - start).count() /
                kBatch);
        }
        std::sort(samples.begin(), samples.end());
        const double p50 = samples[samples.size() * 50 / 100];
        const double p99 = samples[samples.size() * 99 / 100];
        std::printf("L2 op=Join samples=%zu p50_ns=%.3f p99_ns=%.3f\n",
                    samples.size(), p50, p99);
    }

    // L3：10 万步固定种子；每步生成 0..3 个 `..`，校验不变量与幂等。
    {
        constexpr std::uint64_t kSeed = 0x9A7F2026ULL;
        constexpr int kSteps = 100000;
        Rng rng{kSeed};
        std::size_t failures = 0;
        for (int i = 0; i < kSteps; ++i) {
            const std::uint64_t r = rng.Next();
            std::string input = "p" + std::to_string(r % 7) + "/x" +
                                std::to_string((r >> 8) % 13);
            for (int k = 0; k < static_cast<int>(r % 4); ++k) {
                input += "/..";
            }
            input += "//./tail" + std::to_string((r >> 16) % 5);
            const std::string first = Clean(input);
            const std::string second = Clean(first);
            if (first != second || first.find("//") != std::string::npos ||
                first.find("/./") != std::string::npos) {
                ++failures;
            }
        }
        std::printf("L3 seed=%llu steps=%d failures=%zu\n",
                    static_cast<unsigned long long>(kSeed), kSteps, failures);
    }

    // L5：1 万条混合流水线（Join + Clean + Match + 1% 非法模式）。
    {
        constexpr int kItems = 10000;
        std::size_t produced = 0;
        std::size_t bad_patterns = 0;
        Rng rng{0x5EED2026A2ULL};
        for (int i = 0; i < kItems; ++i) {
            const std::uint64_t r = rng.Next();
            const std::string dir = "p" + std::to_string(r % 5);
            const std::string joined = Join(dir, "sub", "f" + std::to_string(i % 17) + ".cpp");
            const std::string cleaned = Clean(joined + "/../" + "leaf.h");
            const bool bad = (i % 100) == 0;
            const auto m = MatchChecked(bad ? "[" : "*.cpp", "f.cpp");
            bad_patterns += m.bad_pattern ? 1 : 0;
            produced += (cleaned.size() > 0 && !m.bad_pattern ? 1 : 0) +
                        (bad ? 0 : 0);
        }
        std::printf("L5 items=%d produced=%zu bad_patterns=%zu\n", kItems,
                    produced, bad_patterns);
    }

    // 18 类前 5 类 + memcpy 物理下限（24B）。
    {
        const std::string src(24, 'a');
        char dst[24];
        const double memcpy24 = NsPerOp(1000000, [&](int) {
            std::memcpy(dst, src.data(), sizeof(dst));
            return static_cast<std::size_t>(dst[0]);
        });
        std::printf("BASELINE op=memcpy24 ns=%.3f\n", memcpy24);

        const double c1 = NsPerOp(1000000, [](int) {
            return Clean("/usr/local/share/app.ini").size();
        });
        const double c2 = NsPerOp(1000000, [](int) {
            return Clean("a/b/c/../../d//./e").size();
        });
        const double c3 = NsPerOp(1000000, [](int) {
            return Join("usr", "local", "share", "app.ini").size();
        });
        const double c4 = NsPerOp(1000000, [](int) {
            return Join("src/path/module", "file.cpp").size();
        });
        const double c5 = NsPerOp(1000000, [](int) {
            return Match("*.cpp", "file.cpp") ? 1u : 0u;
        });
        std::printf("CLASS 1 clean-normalized ns=%.3f lower_bound_ns=%.3f\n",
                    c1, memcpy24);
        std::printf("CLASS 2 clean-collapse ns=%.3f lower_bound_ns=%.3f\n", c2,
                    memcpy24 * 0.5);
        std::printf("CLASS 3 join-short-sso ns=%.3f lower_bound_ns=%.3f\n", c3,
                    memcpy24 * 0.5);
        std::printf("CLASS 4 join-long ns=%.3f lower_bound_ns=%.3f\n", c4,
                    memcpy24);
        std::printf("CLASS 5 match-glob ns=%.3f lower_bound_ns=%.3f\n", c5, 2.0);
    }

    std::printf("SINK %zu\n", g_sink);
    return 0;
}
