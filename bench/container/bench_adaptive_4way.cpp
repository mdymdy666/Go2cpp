// 四档验收 A/B：UnifiedMap（Boost FCA 单后端）vs std::unordered_map vs 纯 flat_map vs 纯 Boost FCA。
//
// 口径与 bench_boost_ab.cpp 一致（key/value 均 uint64_t、四档 1k/10k/100k/1M、
// 每档每口径 20M 次查找、find/findshuf/miss 三序），保证与历史 FCA 0.87×/0.68× 数据可比。
// `adaptive` 标签现在是 `UnifiedMap`（别名到 fca_map），与 `fca` 标签应几乎相同
// —— 二者一致即证明「别名层零开销」。
//
// 输出：`RESULT <tag>_<n>_<find|findshuf|miss> <ns>`。
// 可复跑：bash bench/container/run_adaptive_4way.sh
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <random>
#include <unordered_map>
#include <vector>

#include <boost/unordered/unordered_flat_map.hpp>

#include "go2cpp/container/flat_map.hpp"
#include "go2cpp/container/unified_map.hpp"

namespace {

volatile std::uint64_t g_sink = 0;

template <typename F>
double NsPerOp(long long ops, F&& fn) {
    const auto start = std::chrono::steady_clock::now();
    fn();
    const auto stop = std::chrono::steady_clock::now();
    const double ns =
        std::chrono::duration<double, std::nano>(stop - start).count();
    return ns / static_cast<double>(ops);
}

std::vector<std::uint64_t> MakeKeys(int n, unsigned seed, std::uint64_t base) {
    std::vector<std::uint64_t> keys(static_cast<std::size_t>(n));
    std::iota(keys.begin(), keys.end(), base);
    std::mt19937_64 rng(seed);
    std::shuffle(keys.begin(), keys.end(), rng);
    return keys;
}

const std::vector<std::uint64_t>& KeysFor(int n) {
    static std::vector<std::vector<std::uint64_t>> cache;
    const std::size_t idx = static_cast<std::size_t>(n);
    if (cache.size() <= idx) cache.resize(idx + 1);
    if (cache[idx].empty()) cache[idx] = MakeKeys(n, 20261129U, 0);
    return cache[idx];
}

const std::vector<std::uint64_t>& ShufFor(int n) {
    static std::vector<std::vector<std::uint64_t>> cache;
    const std::size_t idx = static_cast<std::size_t>(n);
    if (cache.size() <= idx) cache.resize(idx + 1);
    if (cache[idx].empty()) cache[idx] = MakeKeys(n, 20261130U, 0);
    return cache[idx];
}

const std::vector<std::uint64_t>& MissFor(int n) {
    static std::vector<std::vector<std::uint64_t>> cache;
    const std::size_t idx = static_cast<std::size_t>(n);
    if (cache.size() <= idx) cache.resize(idx + 1);
    if (cache[idx].empty()) cache[idx] = MakeKeys(n, 20261201U, 1000000000ULL);
    return cache[idx];
}

template <typename Map>
void RunOne(const char* tag, int n) {
    const std::vector<std::uint64_t>& keys = KeysFor(n);
    const std::vector<std::uint64_t>& shuf = ShufFor(n);
    const std::vector<std::uint64_t>& miss = MissFor(n);

    double find_ns = 0, shuf_ns = 0, miss_ns = 0;
    {
        Map map;
        map.reserve(static_cast<std::size_t>(n));
        for (std::uint64_t k : keys) {
            map.insert({k, k});
        }

        const long long ops = 20000000LL;
        const long long reps = ops / n;

        std::uint64_t sum = 0;
        find_ns = NsPerOp(reps * n, [&] {
            for (long long r = 0; r < reps; ++r) {
                for (std::uint64_t k : keys) {
                    auto it = map.find(k);
                    if (it != map.end()) sum += it->second;
                }
            }
        });
        g_sink += sum;

        std::uint64_t ssum = 0;
        shuf_ns = NsPerOp(reps * n, [&] {
            for (long long r = 0; r < reps; ++r) {
                for (std::uint64_t k : shuf) {
                    auto it = map.find(k);
                    if (it != map.end()) ssum += it->second;
                }
            }
        });
        g_sink += ssum;

        std::uint64_t msum = 0;
        miss_ns = NsPerOp(reps * n, [&] {
            for (long long r = 0; r < reps; ++r) {
                for (std::uint64_t k : miss) {
                    auto it = map.find(k);
                    if (it != map.end()) msum += it->second;
                }
            }
        });
        g_sink += msum;
    }

    std::printf("RESULT %s_%d_find %.3f\n", tag, n, find_ns);
    std::printf("RESULT %s_%d_findshuf %.3f\n", tag, n, shuf_ns);
    std::printf("RESULT %s_%d_miss %.3f\n", tag, n, miss_ns);
    std::fflush(stdout);
}

}  // namespace

int main() {
    using Unified = go2cpp::container::UnifiedMap<std::uint64_t, std::uint64_t>;
    using Flat = go2cpp::container::flat_map<std::uint64_t, std::uint64_t>;
    using Fca = boost::unordered_flat_map<std::uint64_t, std::uint64_t>;
    using Std = std::unordered_map<std::uint64_t, std::uint64_t>;

    for (int n : {1000, 10000, 100000, 1000000}) {
        RunOne<Unified>("unified", n);
        RunOne<Std>("std", n);
        RunOne<Flat>("flat", n);
        RunOne<Fca>("fca", n);
    }
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
