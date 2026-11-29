// 阈值变异检查：只测 100k 档公平口径（findshuf），输出 adaptive/std 比值。
// 用途：把 kAdaptiveMapLargeThreshold 改成 131072（旧值）后 100k 落入 flat 小表，
// 比值应退化到 ~1.5×（红）；还原 65536 后应回到 ~0.9×（绿）。
// 可复跑：g++ -std=c++17 -O2 -DNDEBUG -Iinclude bench/container/mutation_check.cpp \
//             -o .build-stitch-cnt/mutation_check && taskset -c 2 .build-stitch-cnt/mutation_check
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <random>
#include <unordered_map>
#include <vector>

#include "go2cpp/container/unified_map.hpp"

namespace {

template <typename F>
double NsPerOp(long long ops, F&& fn) {
    const auto start = std::chrono::steady_clock::now();
    fn();
    const auto stop = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(stop - start).count() /
           static_cast<double>(ops);
}

std::vector<std::uint64_t> MakeKeys(int n, unsigned seed) {
    std::vector<std::uint64_t> keys(static_cast<std::size_t>(n));
    std::iota(keys.begin(), keys.end(), 0);
    std::mt19937_64 rng(seed);
    std::shuffle(keys.begin(), keys.end(), rng);
    return keys;
}

}  // namespace

int main() {
    constexpr int n = 100000;
    const std::vector<std::uint64_t> keys = MakeKeys(n, 20261129U);
    const std::vector<std::uint64_t> shuf = MakeKeys(n, 20261130U);

    using Adaptive = go2cpp::container::UnifiedMap<std::uint64_t, std::uint64_t>;

    Adaptive am;
    am.reserve(n);
    for (std::uint64_t k : keys) am.insert({k, k});

    std::unordered_map<std::uint64_t, std::uint64_t> sm;
    sm.reserve(n);
    for (std::uint64_t k : keys) sm.insert({k, k});

    const long long ops = 20000000LL;
    const long long reps = ops / n;

    std::uint64_t a = 0;
    const double a_ns = NsPerOp(reps * n, [&] {
        for (long long r = 0; r < reps; ++r)
            for (std::uint64_t k : shuf) {
                auto it = am.find(k);
                if (it != am.end()) a += it->second;
            }
    });
    std::uint64_t s = 0;
    const double s_ns = NsPerOp(reps * n, [&] {
        for (long long r = 0; r < reps; ++r)
            for (std::uint64_t k : shuf) {
                auto it = sm.find(k);
                if (it != sm.end()) s += it->second;
            }
    });
    std::printf("MUTATION_CHECK large=%d adaptive_ns=%.3f std_ns=%.3f ratio=%.3f sink=%llu\n",
                am.is_large_mode() ? 1 : 0, a_ns, s_ns, a_ns / s_ns,
                static_cast<unsigned long long>(a + s));
    return 0;
}
