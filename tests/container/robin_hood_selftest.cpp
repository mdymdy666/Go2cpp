// robin_hood_map 正确性自检：随机操作对照 std::unordered_map + Robin Hood 不变式。
// 可复跑（真树根目录）：g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude
//   tests/container/robin_hood_selftest.cpp -o .build-robin/robin_hood_selftest
//   && taskset -c 2 .build-robin/robin_hood_selftest
// 输出：`[robin_hood] checks=<N> failures=0`。
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "go2cpp/container/robin_hood_map.hpp"

namespace {

int g_checks = 0;
int g_fail = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_fail;
        if (g_fail <= 20) {
            std::fprintf(stderr, "FAIL: %s\n", what);
        }
    }
}

using IntMap = go2cpp::container::robin_hood_map<int, int>;
using StrMap = go2cpp::container::robin_hood_map<std::string, std::string>;

// 基本 API：空表、插入、重复插入、查找、operator[]、size、迭代求和。
void TestBasics() {
    IntMap m;
    Check(m.empty() && m.size() == 0, "empty");
    Check(m.begin() == m.end(), "empty iter");
    Check(m.capacity() == 0, "empty capacity");
    Check(m.find(7) == m.end(), "empty find miss");
    Check(m.erase(7) == 0, "empty erase");

    for (int i = 0; i < 1000; ++i) {
        auto r = m.insert({i, i * 3});
        Check(r.second, "insert new");
    }
    Check(m.size() == 1000, "size 1000");
    Check(m.CheckInvariant(), "invariant after 1000 insert");
    for (int i = 0; i < 1000; ++i) {
        auto it = m.find(i);
        Check(it != m.end() && it->second == i * 3, "find value");
    }
    Check(m.find(1001) == m.end(), "find miss");
    Check(!m.contains(1001) && m.contains(999), "contains");
    Check(m.count(5) == 1 && m.count(1001) == 0, "count");

    auto dup = m.insert({5, 999});
    Check(!dup.second && dup.first->second == 15, "dup keeps old");

    m[2000] = 7;
    Check(m.size() == 1001 && m[2000] == 7, "operator[]");
    m[2000] = 8;
    Check(m.size() == 1001 && m[2000] == 8, "operator[] assign");
    Check(m.CheckInvariant(), "invariant after operator[]");

    long long sum = 0;
    for (auto& kv : m) {
        sum += kv.second;
    }
    Check(m.size() == 1001, "iterate count");
    Check(sum > 0, "iterate sum");

    // erase + backward shift：连续插入同 home 的 key 后删中间。
    IntMap e;
    for (int i = 0; i < 200; ++i) {
        e.insert({i, i});
    }
    Check(e.CheckInvariant(), "invariant before erase");
    for (int i = 0; i < 200; i += 2) {
        Check(e.erase(i) == 1, "erase present");
    }
    Check(e.size() == 100, "size after erase");
    Check(e.CheckInvariant(), "invariant after erase");
    for (int i = 0; i < 200; ++i) {
        const bool want = (i % 2) == 1;
        Check(e.contains(i) == want, "erase visibility");
    }
    e.clear();
    Check(e.empty() && e.begin() == e.end(), "clear");
}

// 10 万随机操作对照 std::unordered_map（insert/erase/find/operator[]）。
void TestAgainstStd() {
    IntMap m;
    std::unordered_map<int, int> ref;
    std::mt19937 rng(20261130U);
    std::uniform_int_distribution<int> key_dist(0, 4999);
    std::uniform_int_distribution<int> op_dist(0, 99);
    int mismatches = 0;
    for (int step = 0; step < 100000; ++step) {
        const int key = key_dist(rng);
        const int op = op_dist(rng);
        if (op < 45) {
            const int val = step;
            const auto r1 = m.insert({key, val});
            const auto r2 = ref.insert({key, val});
            if (r1.second != r2.second) {
                ++mismatches;
                if (mismatches <= 10) {
                    std::fprintf(stderr, "MISMATCH insert step=%d key=%d new=%d/%d\n", step,
                                 key, static_cast<int>(r1.second),
                                 static_cast<int>(r2.second));
                }
            } else if (r1.second && r1.first->second != val) {
                ++mismatches;
                if (mismatches <= 10) {
                    std::fprintf(stderr, "MISMATCH insert value step=%d key=%d got=%d want=%d\n",
                                 step, key, r1.first->second, val);
                }
            }
        } else if (op < 65) {
            const auto r1 = m.erase(key);
            const auto r2 = ref.erase(key);
            if (r1 != r2) {
                ++mismatches;
                if (mismatches <= 10) {
                    std::fprintf(stderr, "MISMATCH erase step=%d key=%d m=%zu ref=%zu\n", step,
                                 key, r1, r2);
                }
            }
        } else if (op < 85) {
            const auto it1 = m.find(key);
            const auto it2 = ref.find(key);
            if ((it1 == m.end()) != (it2 == ref.end())) {
                ++mismatches;
                if (mismatches <= 10) {
                    std::fprintf(stderr, "MISMATCH find presence step=%d key=%d m=%d ref=%d\n",
                                 step, key, static_cast<int>(it1 != m.end()),
                                 static_cast<int>(it2 != ref.end()));
                }
            } else if (it1 != m.end() && it1->second != it2->second) {
                ++mismatches;
                if (mismatches <= 10) {
                    std::fprintf(stderr, "MISMATCH find value step=%d key=%d m=%d ref=%d\n", step,
                                 key, it1->second, it2->second);
                }
            }
        } else {
            const int val = step;
            m[key] = val;
            ref[key] = val;
        }
        if ((step % 10000) == 0 && !m.CheckInvariant()) {
            ++mismatches;
            std::fprintf(stderr, "INVARIANT BROKEN at step=%d size=%zu\n", step, m.size());
        }
    }
    if (mismatches != 0) {
        std::fprintf(stderr, "random mismatches=%d\n", mismatches);
    }
    Check(mismatches == 0, "random ops match std");
    Check(m.size() == ref.size(), "random size match");
    Check(m.CheckInvariant(), "invariant after random ops");
    int found = 0;
    int missing = 0;
    for (const auto& kv : ref) {
        auto it = m.find(kv.first);
        if (it != m.end() && it->second == kv.second) {
            ++found;
        } else {
            ++missing;
            if (missing <= 10) {
                std::fprintf(stderr, "MISSING key=%d want=%d got_end=%d\n", kv.first, kv.second,
                             static_cast<int>(it == m.end()));
            }
        }
    }
    Check(found == static_cast<int>(ref.size()), "all std keys found with values");
}

// 大表：20 万插入 + 全查 + 删一半 + 再全查（覆盖多次扩容与 backward shift）。
void TestLarge() {
    IntMap m;
    constexpr int kN = 200000;
    for (int i = 0; i < kN; ++i) {
        m.insert({i * 7, i});
    }
    Check(m.size() == static_cast<std::size_t>(kN), "large size");
    Check(m.CheckInvariant(), "large invariant");
    int miss = 0;
    for (int i = 0; i < kN; ++i) {
        const auto it = m.find(i * 7);
        if (it == m.end() || it->second != i) {
            ++miss;
        }
    }
    Check(miss == 0, "large find all");
    for (int i = 0; i < kN; i += 2) {
        if (m.erase(i * 7) != 1) {
            ++miss;
        }
    }
    Check(miss == 0, "large erase half");
    Check(m.size() == static_cast<std::size_t>(kN / 2), "large size after erase");
    Check(m.CheckInvariant(), "large invariant after erase");
    for (int i = 1; i < kN; i += 2) {
        const auto it = m.find(i * 7);
        if (it == m.end() || it->second != i) {
            ++miss;
        }
    }
    Check(miss == 0, "large find after erase");
    m.rehash(0);
    Check(m.size() == static_cast<std::size_t>(kN / 2), "rehash keeps size");
    Check(m.CheckInvariant(), "rehash invariant");
    for (int i = 1; i < kN; i += 2) {
        if (m.find(i * 7) == m.end()) {
            ++miss;
        }
    }
    Check(miss == 0, "rehash find after");
}

// 非平凡 key/value：string。
void TestString() {
    StrMap m;
    for (int i = 0; i < 5000; ++i) {
        m.insert({"key-" + std::to_string(i), "val-" + std::to_string(i)});
    }
    Check(m.size() == 5000, "string size");
    int bad = 0;
    for (int i = 0; i < 5000; ++i) {
        auto it = m.find("key-" + std::to_string(i));
        if (it == m.end() || it->second != "val-" + std::to_string(i)) {
            ++bad;
        }
    }
    Check(bad == 0, "string find");
    for (int i = 0; i < 5000; i += 3) {
        m.erase("key-" + std::to_string(i));
    }
    Check(m.size() == 5000 - (5000 + 2) / 3, "string size after erase");
    Check(m.CheckInvariant(), "string invariant");
}

// 探测长度分布观测（报告用）：1k/10k/100k/1M 命中/未命中的平均与最大探测次数。
void ProbeStats() {
    for (int n : {1000, 10000, 100000}) {
        IntMap m;
        m.reserve(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) {
            m.insert({i, i});
        }
        std::size_t total = 0;
        std::size_t maximum = 0;
        for (int i = 0; i < n; ++i) {
            const std::size_t p = m.probe_count(i);
            total += p;
            maximum = p > maximum ? p : maximum;
        }
        const double avg = static_cast<double>(total) / static_cast<double>(n);
        std::size_t miss_total = 0;
        std::size_t miss_max = 0;
        for (int i = n; i < 2 * n; ++i) {
            const std::size_t p = m.probe_count(i);
            miss_total += p;
            miss_max = p > miss_max ? p : miss_max;
        }
        const double miss_avg = static_cast<double>(miss_total) / static_cast<double>(n);
        std::printf("PROBE n=%d hit_avg=%.3f hit_max=%zu miss_avg=%.3f miss_max=%zu\n", n,
                    avg, maximum, miss_avg, miss_max);
        Check(maximum < 255, "probe max bounded");
    }
}

}  // namespace

int main() {
    TestBasics();
    TestAgainstStd();
    TestLarge();
    TestString();
    ProbeStats();
    std::printf("[robin_hood] checks=%d failures=%d\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
