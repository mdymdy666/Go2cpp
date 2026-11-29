// find 分档微基准：n = 1k/10k/100k/1M，flat_map vs std::unordered_map。
// 每档固定 20 M 次查找（keys 洗牌，seed 固定），输出 `RESULT <tag>_<size>_find <ns>`。
// 可复跑：bash bench/container/run_find_sizes.sh
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <random>
#include <unordered_map>
#include <vector>

#include "go2cpp/container/flat_map.hpp"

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

const std::vector<int>& MissKeysFor(int n) {
    static std::vector<int> keys;
    keys.resize(static_cast<std::size_t>(n));
    std::iota(keys.begin(), keys.end(), 100000000);
    std::mt19937 rng(20261130U);
    std::shuffle(keys.begin(), keys.end(), rng);
    return keys;
}

template <typename Map>
void RunOne(const char* tag, int n) {
    const std::vector<int>& keys = KeysFor(n);
    const std::vector<int>& miss = MissKeysFor(n);
    Map map;
    map.reserve(static_cast<std::size_t>(n));
    for (int k : keys) {
        map.insert({k, k});
    }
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

    std::printf("RESULT %s_%d_find %.3f\n", tag, n, find_ns);
    std::printf("RESULT %s_%d_miss %.3f\n", tag, n, miss_ns);
}

}  // namespace

int main() {
    for (int n : {1000, 10000, 100000, 1000000}) {
        RunOne<go2cpp::container::flat_map<int, int>>("flat", n);
        RunOne<std::unordered_map<int, int>>("std", n);
    }
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
