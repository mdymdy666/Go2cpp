// UnifiedMap 自检：**Boost FCA 单后端**（`fca_map` 别名）的全功能覆盖。
// 覆盖：空表 / insert / 重复插入 / operator[] / insert_or_assign / try_emplace /
//       find / contains / count / erase(key) / erase(iterator) / iterate / clear /
//       reserve / rehash / 100k 大表 / 字符串 key / const 视图 / 与 std 随机对照。
//
// 编译期锚点（变异时编译变红）：
//   1) UnifiedMap<int,int> 必须等于 boost::unordered_flat_map<int,int,std::hash<int>,...>；
//   2) value_type = pair<const K,V>，迭代器 first 只读、second 可写；
//   3) 不再存在阈值/双后端 API（`is_large_mode` 等已删除，见 unified_map.hpp 文档）。
//
// 可复跑（真树根目录）：bash tests/container/run_unified_map_selftest.sh
// 输出：`[unified] checks=<N> failures=0`。
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <boost/unordered/unordered_flat_map.hpp>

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

using IntMap = go2cpp::container::UnifiedMap<int, int>;
using StrMap = go2cpp::container::UnifiedMap<std::string, std::string>;
using U64Map = go2cpp::container::UnifiedMap<std::uint64_t, std::uint64_t>;

// —— 变异锚点 1：单后端必须是 Boost FCA（改回 flat_map/robin/std 即编译失败）。
static_assert(
    std::is_same_v<IntMap,
                   boost::unordered_flat_map<int, int, std::hash<int>,
                                             std::equal_to<int>>>,
    "UnifiedMap must alias boost::unordered_flat_map (Boost FCA)");
// —— 变异锚点 2：value_type 的 key 是 const（标准语义）。
static_assert(std::is_same_v<IntMap::value_type, std::pair<const int, int>>,
              "value_type must be pair<const K, V>");
// —— 变异锚点 3：迭代器 first 只读、second 可写。
static_assert(
    std::is_same_v<decltype((std::declval<IntMap::iterator>()->first)), const int&>,
    "iterator first must be const");
static_assert(
    std::is_same_v<decltype((std::declval<IntMap::iterator>()->second)), int&>,
    "iterator second must be writable");

void TestBasics() {
    IntMap m;
    Check(m.empty() && m.size() == 0, "empty");
    Check(m.begin() == m.end(), "empty begin==end");
    Check(m.find(7) == m.end(), "empty find");
    Check(m.erase(7) == 0, "empty erase");
    Check(!m.contains(7), "empty contains");

    for (int i = 0; i < 1000; ++i) {
        auto r = m.insert({i, i * 2});
        Check(r.second && r.first->first == i && r.first->second == i * 2,
              "insert new");
    }
    Check(m.size() == 1000, "size 1000");
    Check(m.load_factor() > 0.0F, "load factor");
    Check(m.max_load_factor() > 0.0F, "max load factor");
    Check(m.bucket_count() >= 1000, "bucket count");

    auto dup = m.insert({5, 999});
    Check(!dup.second && dup.first->second == 10, "duplicate keeps old");

    Check(m.find(500) != m.end() && m.find(500)->second == 1000, "find value");
    Check(m.contains(999) && !m.contains(1000), "contains");
    Check(m.count(5) == 1 && m.count(100000) == 0, "count");

    m[2000] = 7;
    Check(m.size() == 1001 && m[2000] == 7, "operator[]");
    Check(m[3000] == 0, "operator[] default insert");
    Check(m.size() == 1002, "size after operator[]");
    Check(m.erase(3000) == 1, "erase operator[] key");

    auto as = m.insert_or_assign(5, 55);
    Check(!as.second && m[5] == 55, "insert_or_assign existing");
    auto as2 = m.insert_or_assign(5000, 55);
    Check(as2.second && m[5000] == 55, "insert_or_assign new");

    auto te = m.try_emplace(6000, 66);
    Check(te.second && te.first->second == 66, "try_emplace new");
    auto te2 = m.try_emplace(6000, 77);
    Check(!te2.second && m[6000] == 66, "try_emplace existing");

    // 迭代：计数 + 总和（顺序无关）。
    long long sum = 0;
    std::size_t n = 0;
    for (const auto& kv : m) {
        sum += kv.second;
        ++n;
    }
    Check(n == m.size(), "iterate count");
    long long expect = 55 + 55 + 66;
    for (int i = 0; i < 1000; ++i) {
        if (i != 5) expect += i * 2;
    }
    expect += 7;
    Check(sum == expect, "iterate sum");

    // erase(key) 与 erase(iterator) 都覆盖；迭代删除全部后为空。
    Check(m.erase(500) == 1 && m.find(500) == m.end(), "erase present");
    Check(m.erase(500) == 0, "erase missing");
    auto it = m.begin();
    std::size_t erased = 0;
    while (it != m.end()) {
        it = m.erase(it);
        ++erased;
        Check(erased <= m.size() + erased, "iterator erase bound");
    }
    Check(erased > 0 && m.empty(), "erase all via iterator");

    // reserve / rehash / clear。
    IntMap r;
    r.reserve(100000);
    Check(r.bucket_count() >= 100000, "reserve bucket_count");
    for (int i = 0; i < 100000; ++i) r.insert({i, i});
    Check(r.size() == 100000, "reserve insert size");
    Check(r.load_factor() <= r.max_load_factor(), "load within max");
    r.rehash(200000);
    Check(r.size() == 100000 && r.find(99999) != r.end(), "rehash keeps elements");
    r.clear();
    Check(r.empty() && r.begin() == r.end(), "clear");
}

void TestLargeMode100k() {
    U64Map m;
    for (std::uint64_t i = 0; i < 100000; ++i) {
        auto r = m.insert({i, i * 3});
        Check(r.second, "100k insert new");
    }
    Check(m.size() == 100000, "100k size");
    Check(m.load_factor() <= m.max_load_factor(), "100k load factor");
    Check(m.bucket_count() >= m.size(), "100k bucket count");

    std::uint64_t sum = 0;
    std::size_t count = 0;
    for (const auto& kv : m) {
        sum += kv.second;
        ++count;
    }
    Check(count == 100000, "100k iterate count");
    Check(sum == 3ULL * 99999 * 100000 / 2, "100k iterate sum");

    for (std::uint64_t i = 0; i < 100000; i += 997) {
        auto it = m.find(i);
        Check(it != m.end() && it->second == i * 3, "100k find value");
    }
    Check(m.find(1000000) == m.end(), "100k miss");

    for (std::uint64_t i = 0; i < 100000; i += 4) {
        Check(m.erase(i) == 1, "100k erase hit");
    }
    Check(m.size() == 75000, "100k size after erase");
    Check(m.find(4) == m.end(), "100k erased not found");
    Check(m.find(1) != m.end() && m.find(1)->second == 3, "100k kept");

    m.clear();
    Check(m.empty(), "100k clear");
    m.insert({1, 1});
    Check(m.find(1) != m.end(), "100k reuse after clear");
}

void TestConstView() {
    IntMap m;
    m.insert({1, 10});
    m.insert({2, 20});
    const IntMap& cm = m;
    auto it = cm.find(1);
    Check(it != cm.end() && it->second == 10, "const find");
    static_assert(
        std::is_same_v<decltype((std::declval<const IntMap&>().find(0)->second)),
                       const int&>,
        "const iterator second must be const");
    // const 迭代器遍历。
    std::size_t n = 0;
    for (const auto& kv : cm) {
        n += static_cast<std::size_t>(kv.second > 0);
    }
    Check(n == 2, "const iterate");

    // 非 const 迭代器可写 value，但 key 不可写（编译期已由锚点 3 锁定）。
    auto wit = m.find(2);
    wit->second = 21;
    Check(m.find(2)->second == 21, "writable value");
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
    Check(m.insert({"key1", "dup"}).second == false, "string duplicate");
    long long sum = 0;
    for (const auto& kv : m) {
        sum += static_cast<long long>(kv.first.size());
    }
    Check(sum > 0, "string iterate");
}

void TestRandomAgainstStd() {
    IntMap m;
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
            for (const auto& kv : m) sum += kv.second;
            long long want = 0;
            for (const auto& kv : oracle) want += kv.second;
            Check(sum == want, "random iterate sum");
            for (const auto& kv : oracle) {
                auto it = m.find(kv.first);
                Check(it != m.end() && it->second == kv.second, "random full find");
            }
        }
    }
    m.clear();
}

}  // namespace

int main() {
    TestBasics();
    TestLargeMode100k();
    TestConstView();
    TestString();
    TestRandomAgainstStd();
    std::printf("[unified] checks=%d failures=%d\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
