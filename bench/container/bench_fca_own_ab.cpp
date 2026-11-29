// 四档 A/B：自研 fca_own_map vs std::unordered_map（公平口径 findshuf）。
//
// 口径与 bench_boost_ab.cpp 的 findshuf 完全一致：n = 1k/10k/100k/1M，
// 每档固定 20M 次 find，查找序为独立固定洗牌排列（与插入序无关）。
// 输出 `RESULT <tag>_<n>_findshuf <ns_per_op>`，由 run_fca_own_ab.sh 跑 5 轮
// 取中位并计算 fca_own/std 比值。
//
// 注意：本文件不包含任何 Boost 头文件，编译命令也不需要 Boost include 路径。
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <random>
#include <unordered_map>
#include <vector>

#include "go2cpp/container/fca_own.hpp"

namespace {

volatile std::uint64_t g_sink = 0;

template <typename F>
double NsPerOp(long long ops, F&& fn) {
    const auto start = std::chrono::steady_clock::now();
    fn();
    const auto stop = std::chrono::steady_clock::now();
    const double ns = std::chrono::duration<double, std::nano>(stop - start).count();
    return ns / static_cast<double>(ops);
}

std::vector<std::uint64_t> MakeKeys(int n, unsigned seed) {
    std::vector<std::uint64_t> keys(static_cast<std::size_t>(n));
    std::iota(keys.begin(), keys.end(), 0ULL);
    std::mt19937_64 rng(seed);
    std::shuffle(keys.begin(), keys.end(), rng);
    return keys;
}

const std::vector<std::uint64_t>& KeysFor(int n) {
    static std::vector<std::vector<std::uint64_t>> cache;
    const std::size_t idx = static_cast<std::size_t>(n);
    if (cache.size() <= idx) {
        cache.resize(idx + 1);
    }
    if (cache[idx].empty()) {
        cache[idx] = MakeKeys(n, 20261129U);
    }
    return cache[idx];
}

const std::vector<std::uint64_t>& ShufFor(int n) {
    static std::vector<std::vector<std::uint64_t>> cache;
    const std::size_t idx = static_cast<std::size_t>(n);
    if (cache.size() <= idx) {
        cache.resize(idx + 1);
    }
    if (cache[idx].empty()) {
        cache[idx] = MakeKeys(n, 20261130U);
    }
    return cache[idx];
}

template <typename Map>
void RunOne(const char* tag, int n) {
    const std::vector<std::uint64_t>& keys = KeysFor(n);
    const std::vector<std::uint64_t>& shuf = ShufFor(n);

    Map map;
    map.reserve(static_cast<std::size_t>(n));
    for (std::uint64_t k : keys) {
        map.insert({k, k});
    }

    const long long ops = 20000000LL;
    const long long reps = ops / n;
    std::uint64_t sum = 0;
    const double shuf_ns = NsPerOp(reps * n, [&] {
        for (long long r = 0; r < reps; ++r) {
            for (std::uint64_t k : shuf) {
                auto it = map.find(k);
                if (it != map.end()) {
                    sum += it->second;
                }
            }
        }
    });
    g_sink += sum;
    std::printf("RESULT %s_%d_findshuf %.3f\n", tag, n, shuf_ns);
    std::fflush(stdout);
}

}  // namespace

int main() {
    for (int n : {1000, 10000, 100000, 1000000}) {
        RunOne<go2cpp::container::fca_own_map<std::uint64_t, std::uint64_t>>("fca_own", n);
        RunOne<std::unordered_map<std::uint64_t, std::uint64_t>>("std", n);
    }
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
