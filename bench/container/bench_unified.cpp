// 统一入口（adaptive_map）四档 find A/B：unified vs std::unordered_map。
// 口径与 bench_robin_hood.cpp 一致：find（插入序，std 吃预取红利）、
// findshuf（独立洗牌序，公平口径）、miss（未命中）。
// 四档 1k/10k/100k/1M；每档每口径 20M 次查找。
// 可复跑：bash bench/container/run_unified.sh
// 输出：`MODE <n> large=<0|1>` + `RESULT <unified|std>_<n>_<find|findshuf|miss> <ns>`。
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
    const double ns =
        std::chrono::duration<double, std::nano>(stop - start).count();
    return ns / static_cast<double>(ops);
}

const std::vector<int>& KeysFor(int n) {
    static std::vector<int> keys;
    keys.resize(static_cast<std::size_t>(n));
    std::iota(keys.begin(), keys.end(), 0);
    std::mt19937 rng(20261129U);
    std::shuffle(keys.begin(), keys.end(), rng);
    return keys;
}

const std::vector<int>& ShufKeysFor(int n) {
    static std::vector<int> keys;
    keys.resize(static_cast<std::size_t>(n));
    std::iota(keys.begin(), keys.end(), 0);
    std::mt19937 rng(20261201U);
    std::shuffle(keys.begin(), keys.end(), rng);
    return keys;
}

const std::vector<int>& MissKeysFor(int n) {
    static std::vector<int> keys;
    keys.resize(static_cast<std::size_t>(n));
    std::iota(keys.begin(), keys.end(), 100000000);
    std::mt19937 rng(20261130U);
    std::shuffle(keys.begin(), keys.end(), rng);
    return keys;
}

bool IsLarge(const go2cpp::container::UnifiedMap<int, int>& map) {
    return map.is_large_mode();
}
template <typename M>
bool IsLarge(const M&) {
    return false;
}

template <typename Map>
void RunOne(const char* tag, int n) {
    const std::vector<int>& keys = KeysFor(n);
    const std::vector<int>& shuf = ShufKeysFor(n);
    const std::vector<int>& miss = MissKeysFor(n);
    Map map;
    map.reserve(static_cast<std::size_t>(n));
    for (int k : keys) {
        map.insert({k, k});
    }
    std::printf("MODE %s_%d large=%d\n", tag, n, IsLarge(map) ? 1 : 0);
    std::fflush(stdout);

    const long long ops = 20000000LL;
    const long long reps = ops / n;

    std::uint64_t sum = 0;
    const double find_ns = NsPerOp(reps * n, [&] {
        for (long long r = 0; r < reps; ++r) {
            for (int k : keys) {
                auto it = map.find(k);
                if (it != map.end()) {
                    sum += static_cast<std::uint64_t>(it->second);
                }
            }
        }
    });
    g_sink += sum;

    std::uint64_t msum = 0;
    const double miss_ns = NsPerOp(reps * n, [&] {
        for (long long r = 0; r < reps; ++r) {
            for (int k : miss) {
                auto it = map.find(k);
                if (it != map.end()) {
                    msum += static_cast<std::uint64_t>(it->second);
                }
            }
        }
    });
    g_sink += msum;

    std::uint64_t ssum = 0;
    const double shuf_ns = NsPerOp(reps * n, [&] {
        for (long long r = 0; r < reps; ++r) {
            for (int k : shuf) {
                auto it = map.find(k);
                if (it != map.end()) {
                    ssum += static_cast<std::uint64_t>(it->second);
                }
            }
        }
    });
    g_sink += ssum;

    std::printf("RESULT %s_%d_find %.3f\n", tag, n, find_ns);
    std::printf("RESULT %s_%d_miss %.3f\n", tag, n, miss_ns);
    std::printf("RESULT %s_%d_findshuf %.3f\n", tag, n, shuf_ns);
    std::fflush(stdout);
}

}  // namespace

int main() {
    for (int n : {1000, 10000, 100000, 1000000}) {
        RunOne<go2cpp::container::UnifiedMap<int, int>>("unified", n);
        RunOne<std::unordered_map<int, int>>("std", n);
    }
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
