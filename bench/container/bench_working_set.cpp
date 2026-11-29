// 工作集阶梯实验（100k 物理下限归因）：同一 Robin Hood 实现，仅改工作集大小，
// 看公平口径（findshuf）比值是否在「槽数组 <= L2 1 MiB」处达标。
//   - robin16_30000：int16 key/value，槽 6 B × 65 536 = 384 KiB（远小于 L2）
//   - robin_52000 ：int key/value，槽 12 B × 65 536 = 768 KiB（< L2 1 MiB）
//   - robin_100000：槽 12 B × 131 072 = 1.5 MiB（> L2，历史 4.22×）
//   - robin_1000000：槽 12 B × 2 097 152 = 24 MiB（< L3 32 MiB，历史 0.76×）
// 每档都配 std::unordered_map 对照，输出绝对 ns/op（不是比值）。
// 可复跑：g++ ... bench/container/bench_working_set.cpp -o .build-cnt-unify/bench_ws
//          && taskset -c 2 .build-cnt-unify/bench_ws
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <random>
#include <unordered_map>
#include <vector>

#include "go2cpp/container/robin_hood_map.hpp"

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

template <typename Key>
std::vector<Key> MakeKeys(int n, std::uint32_t seed, int base = 0) {
    std::vector<Key> keys(static_cast<std::size_t>(n));
    std::iota(keys.begin(), keys.end(), static_cast<Key>(base));
    std::mt19937 rng(seed);
    std::shuffle(keys.begin(), keys.end(), rng);
    return keys;
}

template <typename M>
std::size_t Slots(const M& map) {
    return map.capacity();
}
template <typename K, typename V>
std::size_t Slots(const std::unordered_map<K, V>& map) {
    return map.bucket_count();
}

template <typename Map, typename Key>
void RunOne(const char* tag, const std::vector<Key>& keys, const std::vector<Key>& shuf,
            const std::vector<Key>& miss) {
    Map map;
    map.reserve(keys.size());
    using V = typename Map::mapped_type;
    for (Key k : keys) {
        map.insert({k, static_cast<V>(k)});
    }
    const long long ops = 20000000LL;
    const long long reps = ops / static_cast<long long>(keys.size());

    std::uint64_t sum = 0;
    const double shuf_ns = NsPerOp(reps * static_cast<long long>(keys.size()), [&] {
        for (long long r = 0; r < reps; ++r) {
            for (Key k : shuf) {
                auto it = map.find(k);
                if (it != map.end()) {
                    sum += static_cast<std::uint64_t>(it->second);
                }
            }
        }
    });
    g_sink += sum;

    std::uint64_t msum = 0;
    const double miss_ns = NsPerOp(reps * static_cast<long long>(keys.size()), [&] {
        for (long long r = 0; r < reps; ++r) {
            for (Key k : miss) {
                auto it = map.find(k);
                if (it != map.end()) {
                    msum += static_cast<std::uint64_t>(it->second);
                }
            }
        }
    });
    g_sink += msum;

    std::printf("RESULT %s_slots=%zu_findshuf %.3f\n", tag, Slots(map), shuf_ns);
    std::printf("RESULT %s_slots=%zu_miss %.3f\n", tag, Slots(map), miss_ns);
    std::fflush(stdout);
}

}  // namespace

int main() {
    const std::vector<std::int16_t> k16 = MakeKeys<std::int16_t>(30000, 20261202U);
    const std::vector<std::int16_t> s16 = MakeKeys<std::int16_t>(30000, 20261203U);
    const std::vector<std::int16_t> m16 = MakeKeys<std::int16_t>(30000, 20261204U, -30000);
    RunOne<go2cpp::container::robin_hood_map<std::int16_t, std::int16_t>>("robin16_30000", k16, s16, m16);
    RunOne<std::unordered_map<std::int16_t, std::int16_t>>("std16_30000", k16, s16, m16);

    for (int n : {52000, 100000}) {
        const std::vector<int> keys = MakeKeys<int>(n, 20261129U);
        const std::vector<int> shuf = MakeKeys<int>(n, 20261201U);
        const std::vector<int> miss = MakeKeys<int>(n, 20261130U, 100000000);
        if (n == 52000) {
            RunOne<go2cpp::container::robin_hood_map<int, int>>("robin_52000", keys, shuf, miss);
            RunOne<std::unordered_map<int, int>>("std_52000", keys, shuf, miss);
        } else {
            RunOne<go2cpp::container::robin_hood_map<int, int>>("robin_100000", keys, shuf, miss);
            RunOne<std::unordered_map<int, int>>("std_100000", keys, shuf, miss);
        }
    }

    const int big = 1000000;
    const std::vector<int> bkeys = MakeKeys<int>(big, 20261129U);
    const std::vector<int> bshuf = MakeKeys<int>(big, 20261201U);
    const std::vector<int> bmiss = MakeKeys<int>(big, 20261130U, 100000000);
    RunOne<go2cpp::container::robin_hood_map<int, int>>("robin_1000000", bkeys, bshuf, bmiss);
    RunOne<std::unordered_map<int, int>>("std_1000000", bkeys, bshuf, bmiss);

    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
