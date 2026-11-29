// find 分档 A/B：Robin Hood（同槽 key+value，1 次访存）vs SwissTable flat_map
// （ctrl+slot 分离，2 次访存）vs std::unordered_map（链式，1 次节点访存）。
// 四档 1k/10k/100k/1M；每档固定 20M 次 find + 20M 次 miss + 20M 次乱序 find。
//
// 两种查找顺序口径（关键）：
// - `find`：使用与插入顺序相同的 keys 数组。std::unordered_map 的节点按插入顺序分配，
//   因此该口径下节点访问是**顺序流**（硬件预取命中），std 被系统性优待；
// - `findshuf`：使用另一套固定洗牌排列，查找顺序与插入/分配顺序无关，节点访问变成
//   真随机。该口径消除「分配序 = 访问序」的预取红利，是公平对比。
//
// 可复跑：bash bench/container/run_robin_hood.sh
// 输出：每轮 ROUND/loadavg + `RESULT <tag>_<n>_<find|miss|findshuf> <ns>` + PROBE 分布行。
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <random>
#include <unordered_map>
#include <vector>

#include "go2cpp/container/flat_map.hpp"
#include "go2cpp/container/robin_hood_map.hpp"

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

// 与 KeysFor 不同的排列：消除「查找顺序 = 插入顺序」的顺序预取红利。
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

// 探测长度分布（仅 Robin Hood）；用于解释大表行为。
void ProbeStats(int n) {
    go2cpp::container::robin_hood_map<int, int> map;
    map.reserve(static_cast<std::size_t>(n));
    const std::vector<int>& keys = KeysFor(n);
    for (int k : keys) {
        map.insert({k, k});
    }
    std::size_t total = 0;
    std::size_t maximum = 0;
    for (int k : keys) {
        const std::size_t p = map.probe_count(k);
        total += p;
        maximum = p > maximum ? p : maximum;
    }
    const std::vector<int>& miss = MissKeysFor(n);
    std::size_t miss_total = 0;
    std::size_t miss_max = 0;
    for (int k : miss) {
        const std::size_t p = map.probe_count(k);
        miss_total += p;
        miss_max = p > miss_max ? p : miss_max;
    }
    std::printf("PROBE %d hit_avg=%.3f hit_max=%zu miss_avg=%.3f miss_max=%zu\n", n,
                static_cast<double>(total) / static_cast<double>(n), maximum,
                static_cast<double>(miss_total) / static_cast<double>(n), miss_max);
    std::fflush(stdout);
}

}  // namespace

int main() {
    for (int n : {1000, 10000, 100000, 1000000}) {
        RunOne<go2cpp::container::robin_hood_map<int, int>>("robin", n);
        RunOne<go2cpp::container::flat_map<int, int>>("flat", n);
        RunOne<std::unordered_map<int, int>>("std", n);
        ProbeStats(n);
    }
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
