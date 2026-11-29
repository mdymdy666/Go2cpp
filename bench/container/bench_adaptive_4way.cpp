// 四档验收 A/B：自适应容器（adaptive_map）vs std::unordered_map vs 纯 flat_map vs 纯 Boost FCA。
//
// 口径与 bench_boost_ab.cpp 完全一致（key/value 均 uint64_t、四档 1k/10k/100k/1M、
// 每档每口径 20M 次查找、find/findshuf/miss 三序），保证与历史 0.87×/0.68× 数据可比。
// 同进程同窗口顺序跑四个容器，5 轮由 run_adaptive_4way.sh 驱动（taskset -c 2）。
//
// 输出：
//   MIGRATE_NS <ns>                          —— 64 Ki 小表插入第 65537 个元素的开销
//   MODE <tag>_<n> large=<0|1>               —— 自适应容器是否切到大表
//   RESULT <tag>_<n>_<find|findshuf|miss> <ns>
//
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

bool IsLarge(const go2cpp::container::UnifiedMap<std::uint64_t, std::uint64_t>& map) {
    return map.is_large_mode();
}
template <typename M>
bool IsLarge(const M&) {
    return false;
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
        std::printf("MODE %s_%d large=%d\n", tag, n, IsLarge(map) ? 1 : 0);
        std::fflush(stdout);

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

// 64 Ki 小表插满后，插入第 65537 个元素的一次 insert 开销（迁移 + 1 插入）。
double MeasureMigrateNs() {
    using M = go2cpp::container::UnifiedMap<std::uint64_t, std::uint64_t>;
    M m;
    for (std::uint64_t i = 0; i < 65536; ++i) {
        m.insert({i, i});
    }
    if (m.is_large_mode()) return -1.0;
    const auto start = std::chrono::steady_clock::now();
    m.insert({65536, 65536});
    const auto stop = std::chrono::steady_clock::now();
    if (!m.is_large_mode()) return -1.0;
    return std::chrono::duration<double, std::nano>(stop - start).count();
}

}  // namespace

int main() {
    // 迁移开销只测一次（不影响后面四档测量，但会占用约 2 MB 堆，先做）。
    std::printf("MIGRATE_NS %.1f\n", MeasureMigrateNs());
    std::fflush(stdout);

    using Adaptive = go2cpp::container::UnifiedMap<std::uint64_t, std::uint64_t>;
    using Flat = go2cpp::container::flat_map<std::uint64_t, std::uint64_t>;
    using Fca = boost::unordered_flat_map<std::uint64_t, std::uint64_t>;
    using Std = std::unordered_map<std::uint64_t, std::uint64_t>;

    for (int n : {1000, 10000, 100000, 1000000}) {
        RunOne<Adaptive>("adaptive", n);
        RunOne<Std>("std", n);
        RunOne<Flat>("flat", n);
        RunOne<Fca>("fca", n);
    }
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
