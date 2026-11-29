// 10k 档阈值对照：默认 64 Ki（走 flat）vs 8 Ki（走 FCA）vs std。
// 目的：确认 10k 1.13× 的根因是「flat 小表后端本身 1.16×」，而不是统一包装开销；
// 并给出「若四档全 ≤1.1× 为硬目标」时的可选阈值证据。
// 可复跑：g++ -std=c++17 -O2 -DNDEBUG -Iinclude bench/container/threshold_check.cpp \
//             -o .build-stitch-cnt/threshold_check && taskset -c 2 .build-stitch-cnt/threshold_check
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
    constexpr int n = 10000;
    const std::vector<std::uint64_t> keys = MakeKeys(n, 20261129U);
    const std::vector<std::uint64_t> shuf = MakeKeys(n, 20261130U);

    using Default64k = go2cpp::container::UnifiedMap<std::uint64_t, std::uint64_t>;
    using Small8k = go2cpp::container::adaptive_map<
        std::uint64_t, std::uint64_t, std::hash<std::uint64_t>,
        std::equal_to<std::uint64_t>, 8192>;

    Default64k a;
    Small8k b;
    std::unordered_map<std::uint64_t, std::uint64_t> s;
    for (std::uint64_t k : keys) {
        a.insert({k, k});
        b.insert({k, k});
        s.insert({k, k});
    }
    const double a_ns = FindNs(a, shuf);
    const double b_ns = FindNs(b, shuf);
    const double s_ns = FindNs(s, shuf);
    std::printf(
        "THRESH_CHECK n=%d a64k_large=%d b8k_large=%d a_ns=%.3f b_ns=%.3f std_ns=%.3f "
        "a_ratio=%.3f b_ratio=%.3f\n",
        n, a.is_large_mode() ? 1 : 0, b.is_large_mode() ? 1 : 0, a_ns, b_ns, s_ns,
        a_ns / s_ns, b_ns / s_ns);
    return 0;
}
