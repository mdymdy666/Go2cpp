// container 架构容器基准：flat_map vs std::unordered_map vs boost::unordered_flat_map，
// small_vector<T,8> vs std::vector，迭代器 vs 裸指针。
// 输出 `RESULT name ns_per_op`，由 run_bench.sh 跑 5 轮并汇总中位/CV。
#include <boost/container/flat_map.hpp>
#include <boost/unordered/unordered_flat_map.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <random>
#include <unordered_map>
#include <vector>

#include "go2cpp/container/flat_map.hpp"
#include "go2cpp/container/small_vector.hpp"

namespace {
constexpr int kKeys = 1000 * 1000;
volatile std::uint64_t g_sink = 0;

template <typename F>
double NsPerOp(int ops, F&& fn) {
    const auto start = std::chrono::steady_clock::now();
    fn();
    const auto stop = std::chrono::steady_clock::now();
    const double ns =
        std::chrono::duration<double, std::nano>(stop - start).count();
    return ns / static_cast<double>(ops);
}

std::vector<int> MakeKeys() {
    std::vector<int> keys(static_cast<std::size_t>(kKeys));
    std::iota(keys.begin(), keys.end(), 0);
    std::mt19937 rng(20261129U);
    std::shuffle(keys.begin(), keys.end(), rng);
    return keys;
}

template <typename Map>
void BenchMap(const char* tag, const std::vector<int>& keys) {
    Map map;
    map.reserve(static_cast<std::size_t>(kKeys));
    const double insert_ns = NsPerOp(kKeys, [&] {
        for (int k : keys) {
            map.insert({k, k});
        }
    });
    std::uint64_t sum = 0;
    const double find_ns = NsPerOp(kKeys, [&] {
        for (int k : keys) {
            auto it = map.find(k);
            if (it != map.end()) {
                sum += static_cast<std::uint64_t>(it->second);
            }
        }
    });
    g_sink += sum;
    std::uint64_t isum = 0;
    const double iter_ns = NsPerOp(kKeys, [&] {
        for (const auto& kv : map) {
            isum += static_cast<std::uint64_t>(kv.second);
        }
    });
    g_sink += isum;
    const double erase_ns = NsPerOp(kKeys / 2, [&] {
        for (int i = 0; i < kKeys; i += 2) {
            map.erase(i);
        }
    });
    std::printf("RESULT %s_insert %.3f\n", tag, insert_ns);
    std::printf("RESULT %s_find %.3f\n", tag, find_ns);
    std::printf("RESULT %s_iterate %.3f\n", tag, iter_ns);
    std::printf("RESULT %s_erase %.3f\n", tag, erase_ns);
}

void BenchSmallVector() {
    constexpr int kRounds = 200 * 1000;
    const double sv8 = NsPerOp(kRounds, [] {
        for (int r = 0; r < kRounds; ++r) {
            go2cpp::container::small_vector<int, 8> v;
            for (int i = 0; i < 8; ++i) {
                v.push_back(i);
            }
            g_sink += static_cast<std::uint64_t>(v[0]);
        }
    });
    const double stdv8 = NsPerOp(kRounds, [] {
        for (int r = 0; r < kRounds; ++r) {
            std::vector<int> v;
            for (int i = 0; i < 8; ++i) {
                v.push_back(i);
            }
            g_sink += static_cast<std::uint64_t>(v[0]);
        }
    });
    std::printf("RESULT small8_push %.3f\n", sv8);
    std::printf("RESULT stdv8_push %.3f\n", stdv8);

    go2cpp::container::small_vector<int, 8> big;
    const double grow = NsPerOp(kKeys, [&] {
        for (int i = 0; i < kKeys; ++i) {
            big.push_back(i);
        }
    });
    std::printf("RESULT small_grow1m %.3f\n", grow);
    g_sink += static_cast<std::uint64_t>(big.size());
}

// 迭代器 vs 裸指针：同一份数据、同样的求和循环。
void BenchIterator() {
    go2cpp::container::flat_map<int, int> map;
    for (int i = 0; i < kKeys; ++i) {
        map.insert({i, i});
    }
    std::vector<int> values(static_cast<std::size_t>(kKeys));
    std::iota(values.begin(), values.end(), 0);

    std::uint64_t sum = 0;
    const double iter = NsPerOp(kKeys, [&] {
        for (const auto& kv : map) {
            sum += static_cast<std::uint64_t>(kv.second);
        }
    });
    std::uint64_t raw = 0;
    const double raw_ns = NsPerOp(kKeys, [&] {
        for (std::size_t i = 0; i < values.size(); ++i) {
            raw += static_cast<std::uint64_t>(values[i]);
        }
    });
    g_sink += sum + raw;
    std::printf("RESULT flatmap_iterate %.3f\n", iter);
    std::printf("RESULT raw_pointer_sum %.3f\n", raw_ns);
}

// 混合：50% insert + 50% find（容量预分配，避免扩容主导）。
void BenchMixed() {
    go2cpp::container::flat_map<int, int> map;
    map.reserve(static_cast<std::size_t>(kKeys));
    std::vector<int> keys = MakeKeys();
    const double mixed = NsPerOp(kKeys, [&] {
        for (int i = 0; i < kKeys; ++i) {
            const int k = keys[static_cast<std::size_t>(i)];
            if ((i & 1) == 0) {
                map.insert({k, k});
            } else {
                auto it = map.find(k);
                if (it != map.end()) {
                    g_sink += static_cast<std::uint64_t>(it->second);
                }
            }
        }
    });
    std::printf("RESULT flatmap_mixed %.3f\n", mixed);
}
}  // namespace

int main() {
    const std::vector<int> keys = MakeKeys();
    BenchMap<go2cpp::container::flat_map<int, int>>("flat_map", keys);
    BenchMap<std::unordered_map<int, int>>("std_unordered_map", keys);
    BenchMap<boost::unordered_flat_map<int, int>>("boost_unordered_flat", keys);
    BenchSmallVector();
    BenchIterator();
    BenchMixed();
    std::printf("SINK %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
