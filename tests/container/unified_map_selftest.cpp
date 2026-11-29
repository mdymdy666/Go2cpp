// adaptive_map 统一入口自检：小阈值（16）强制覆盖「小表 → 大表」迁移路径，
// 再测默认阈值下的基本功能，并与 std::unordered_map 随机对照。
// 可复跑（真树根目录）：
//   g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Iinclude \
//       tests/container/unified_map_selftest.cpp -o .build-cnt-unify/unified_map_selftest \
//       && taskset -c 2 .build-cnt-unify/unified_map_selftest
// 输出：`[unified] checks=<N> failures=0`。
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "go2cpp/container/unified_map.hpp"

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

// 阈值 16：插入第 17 个元素即触发迁移，便于覆盖两条后端路径。
using TinyMap = go2cpp::container::adaptive_map<int, int, std::hash<int>,
                                                std::equal_to<int>, 16>;
using DefaultMap = go2cpp::container::UnifiedMap<int, int>;
using StrMap = go2cpp::container::UnifiedMap<std::string, std::string>;

void TestMigrate() {
    TinyMap m;
    Check(m.empty() && m.size() == 0, "tiny empty");
    Check(!m.is_large_mode(), "tiny starts small");
    Check(m.begin() == m.end(), "tiny empty iter");
    Check(m.find(7) == m.end(), "tiny empty find");
    Check(m.erase(7) == 0, "tiny empty erase");
    Check(m.capacity() == 0, "tiny empty capacity");

    for (int i = 0; i < 16; ++i) {
        auto r = m.insert({i, i * 2});
        Check(r.second && r.first->first == i && r.first->second == i * 2,
              "tiny insert within threshold");
    }
    Check(!m.is_large_mode(), "at threshold still small");
    Check(m.size() == 16 && m.CheckInvariants(), "tiny size 16");
    Check(m.find(15) != m.end() && m.find(15)->second == 30, "tiny find 15");

    // 第 17 个元素：先迁移再插入。
    auto r17 = m.insert({16, 32});
    Check(r17.second, "tiny insert triggers migrate");
    Check(m.is_large_mode(), "tiny large mode after migrate");
    Check(m.size() == 17, "tiny size 17");
    for (int i = 0; i < 17; ++i) {
        auto it = m.find(i);
        Check(it != m.end() && it->second == i * 2, "tiny find after migrate");
    }
    Check(m.find(100) == m.end(), "tiny miss after migrate");

    // 迭代：迁移后应恰好遍历 17 个元素，和 = 2*(0+..+16)。
    long long sum = 0;
    std::size_t count = 0;
    for (const auto& kv : m) {
        sum += kv.second;
        ++count;
    }
    Check(count == 17, "tiny iterate count");
    Check(sum == 272, "tiny iterate sum");

    // 删除：大表路径 + 小表路径。
    Check(m.erase(3) == 1, "tiny erase present");
    Check(m.erase(3) == 0, "tiny erase missing");
    Check(m.find(3) == m.end(), "tiny erased not found");
    Check(m.size() == 16, "tiny size after erase");
    Check(m.erase(16) == 1 && m.size() == 15, "tiny erase latest");

    m.clear();
    Check(m.empty() && m.size() == 0, "tiny clear empty");
    Check(!m.is_large_mode(), "tiny clear returns to small");
    Check(!m.is_large_mode() && m.begin() == m.end(), "tiny clear released large");
    m.insert({1, 1});
    Check(m.find(1) != m.end(), "tiny reuse after clear");

    // operator[] / insert_or_assign / try_emplace 跨阈值。
    TinyMap a;
    a[5] = 50;
    Check(a.find(5) != a.end() && a.find(5)->second == 50, "tiny operator[]");
    Check(a[5] == 50, "tiny operator[] existing");
    auto rr = a.insert_or_assign(5, 51);
    Check(!rr.second && a[5] == 51, "tiny insert_or_assign existing");
    auto te = a.try_emplace(6, 60);
    Check(te.second && te.first->second == 60, "tiny try_emplace");
    for (int i = 0; i < 40; ++i) {
        a[i] = i;
    }
    Check(a.is_large_mode() && a.size() == 40, "tiny grow to large");
    Check(a[39] == 39, "tiny large operator[]");
    a.clear();
}

void TestDefaultThreshold() {
    DefaultMap m;
    Check(!m.is_large_mode(), "default starts small");
    for (int i = 0; i < 1000; ++i) {
        auto r = m.insert({i, i * 3});
        Check(r.second, "default insert");
    }
    Check(m.size() == 1000 && !m.is_large_mode(), "default 1000 stays small");
    Check(m.load_factor() > 0.0F, "default load factor");
    for (int i = 0; i < 1000; i += 7) {
        auto it = m.find(i);
        Check(it != m.end() && it->second == i * 3, "default find");
    }
    Check(m.contains(999) && !m.contains(1000), "default contains");
    Check(m.count(5) == 1 && m.count(100000) == 0, "default count");

    long long sum = 0;
    for (const auto& kv : m) {
        sum += kv.second;
    }
    Check(sum == 3LL * 999 * 1000 / 2, "default iterate sum");

    // 迭代器 erase 返回后继后仍可继续遍历。
    auto it = m.begin();
    std::size_t erased = 0;
    while (it != m.end()) {
        it = m.erase(it);
        ++erased;
        Check(erased <= 1000, "default iter erase bound");
    }
    Check(erased == 1000 && m.empty(), "default erase all via iterator");
    m.clear();
}

void TestRandomAgainstStd() {
    TinyMap m;
    std::unordered_map<int, int> oracle;
    std::mt19937 rng(20261130U);
    for (int step = 0; step < 20000; ++step) {
        const int key = static_cast<int>(rng() % 512);
        switch (rng() % 4) {
            case 0: {
                const int value = static_cast<int>(rng() % 10000);
                auto a = m.insert({key, value});
                auto b = oracle.insert({key, value});
                Check(a.second == b.second, "random insert flag");
                Check(a.first->second == b.first->second, "random insert value");
                break;
            }
            case 1: {
                const std::size_t a = m.erase(key);
                const std::size_t b = oracle.erase(key);
                Check(a == b, "random erase result");
                break;
            }
            case 2: {
                const int value = static_cast<int>(rng() % 10000);
                auto a = m.insert_or_assign(key, value);
                auto b = oracle.insert_or_assign(key, value);
                Check(a.second == b.second && a.first->second == b.first->second,
                      "random assign");
                break;
            }
            default: {
                auto a = m.find(key);
                auto b = oracle.find(key);
                Check((a == m.end()) == (b == oracle.end()), "random find presence");
                if (a != m.end() && b != oracle.end()) {
                    Check(a->second == b->second, "random find value");
                }
                break;
            }
        }
        Check(m.size() == oracle.size(), "random size");
        if (step % 1000 == 0) {
            long long sum = 0;
            for (const auto& kv : m) {
                sum += kv.second;
            }
            long long want = 0;
            for (const auto& kv : oracle) {
                want += kv.second;
            }
            Check(sum == want, "random iterate sum");
            for (const auto& kv : oracle) {
                auto it = m.find(kv.first);
                Check(it != m.end() && it->second == kv.second, "random full find");
            }
        }
    }
    Check(m.is_large_mode(), "random ended large");
    m.clear();
}

void TestString() {
    StrMap m;
    for (int i = 0; i < 500; ++i) {
        m.insert({"key" + std::to_string(i), "v" + std::to_string(i)});
    }
    Check(m.size() == 500, "string size");
    Check(m.find("key250") != m.end() && m.find("key250")->second == "v250",
          "string find");
    Check(m.erase("key250") == 1 && m.find("key250") == m.end(), "string erase");
    long long sum = 0;
    for (const auto& kv : m) {
        sum += static_cast<long long>(kv.first.size());
    }
    Check(sum > 0, "string iterate");
}

}  // namespace

int main() {
    TestMigrate();
    TestDefaultThreshold();
    TestRandomAgainstStd();
    TestString();
    std::printf("[unified] checks=%d failures=%d\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
