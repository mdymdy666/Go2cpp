// 后端变异检查：100k 档公平口径（findshuf），UnifiedMap vs std::unordered_map。
// 用途：把 boost_backend.hpp 的 `fca_map` 改成 `std::unordered_map` 后，UnifiedMap 退化为
// std（绝对 ns 变慢、ratio→1.0，红）；还原后回到 ~0.86×（绿）。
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

volatile std::uint64_t g_sink = 0;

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

template <typename Map>
double FindNs(Map& map, const std::vector<std::uint64_t>& shuf) {
    const long long ops = 20000000LL;
    const long long reps = ops / static_cast<long long>(shuf.size());
    return NsPerOp(reps * static_cast<long long>(shuf.size()), [&] {
        for (long long r = 0; r < reps; ++r)
            for (std::uint64_t k : shuf) {
                auto it = map.find(k);
                if (it != map.end()) g_sink += it->second;
            }
    });
}

}  // namespace

int main() {
    constexpr int n = 100000;
    const std::vector<std::uint64_t> keys = MakeKeys(n, 20261129U);
    const std::vector<std::uint64_t> shuf = MakeKeys(n, 20261130U);

    using Unified = go2cpp::container::UnifiedMap<std::uint64_t, std::uint64_t>;
    Unified um;
    um.reserve(n);
    for (std::uint64_t k : keys) um.insert({k, k});

    std::unordered_map<std::uint64_t, std::uint64_t> sm;
    sm.reserve(n);
    for (std::uint64_t k : keys) sm.insert({k, k});

    const double u_ns = FindNs(um, shuf);
    const double s_ns = FindNs(sm, shuf);
    std::printf("MUTATION_CHECK unified_ns=%.3f std_ns=%.3f ratio=%.3f sink=%llu\n",
                u_ns, s_ns, u_ns / s_ns,
                static_cast<unsigned long long>(g_sink));
    return 0;
}
