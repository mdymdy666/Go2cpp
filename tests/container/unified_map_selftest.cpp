// UnifiedMap 自检：**std::unordered_map 零包装别名**（最终选择）的全功能覆盖。
// 覆盖：空表 / insert / 重复插入 / operator[] / at / insert_or_assign / try_emplace /
//       find / count / erase(key) / erase(iterator) / iterate / clear /
//       reserve / rehash / bucket_count / 100k 大表 / 字符串 key / const 视图 /
//       与 std 随机对照 / **rehash 后引用稳定**。
//
// 编译期锚点（变异时编译变红）：
//   1) UnifiedMap<int,int> 必须与 std::unordered_map<int,int,std::hash<int>,...> 同一类型；
//   2) value_type = pair<const K,V>，迭代器 first 只读、second 可写；
//   3) 不再引用 Boost / FCA / flat_map / robin_hood / F14 任一后端。
//
// 可复跑（真树根目录）：bash tests/container/run_unified_map_selftest.sh
// 输出：`[unified] checks=<N> failures=0`。
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <random>
#include <string>
#include <type_traits>
#include <stdexcept>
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

// std::unordered_map 没有 CheckInvariants；测试侧做 O(n) 自洽检查。
template <typename M>
bool AllFindable(const M& m) {
    std::size_t seen = 0;
    for (const auto& kv : m) {
        ++seen;
        if (m.find(kv.first) == m.end()) {
            return false;
        }
    }
    return seen == m.size();
}

using IntMap = go2cpp::container::UnifiedMap<int, int>;
using StrMap = go2cpp::container::UnifiedMap<std::string, std::string>;
using U64Map = go2cpp::container::UnifiedMap<std::uint64_t, std::uint64_t>;

// —— 变异锚点 1：UnifiedMap 必须就是 std::unordered_map（换成任何包装类即编译失败）。
static_assert(
    std::is_same_v<IntMap,
                   std::unordered_map<int, int, std::hash<int>, std::equal_to<int>>>,
    "UnifiedMap must be an alias of std::unordered_map");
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
    Check(m.count(7) == 0, "empty count");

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
    Check(m.count(999) == 1 && m.count(1000) == 0, "count presence");
    Check(m.count(5) == 1 && m.count(100000) == 0, "count");

    m[2000] = 7;
    Check(m.size() == 1001 && m[2000] == 7, "operator[]");
    Check(m[3000] == 0, "operator[] default insert");
    Check(m.size() == 1002, "size after operator[]");
    Check(m.at(2000) == 7, "at present");
    bool at_threw = false;
    try {
        (void)m.at(999999);
    } catch (const std::out_of_range&) {
        at_threw = true;
    }
    Check(at_threw, "at missing throws");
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

// 迭代器语义：类型锚点 + begin/end/cbegin/cend + 前置/后置 ++ +
// operator* 的 pair<const K,V>& + 失效规则。
//
// 失效规则以 C++ 标准（std::unordered_map）为准：
//   - insert **不触发 rehash**：迭代器/引用均有效（本用例断言）；
//   - insert 触发 rehash / `rehash()` / `reserve()`：迭代器失效，但
//     **引用与指针仍然有效**（node-based，node 不搬移；本用例在 UnifiedMap 上断言）；
//   - `erase(it)` / `erase(key)`：只失效被删元素，其余迭代器/引用有效；
//   - `clear()`：全部失效。
//
// 与已否决后端的差异：Boost FOA / F14 / SwissTable 在 rehash 后会搬移元素，
// 引用也失效——这正是 std 最终胜出的语义理由。
void TestIteratorSemantics() {
    // ---- 编译期锚点：迭代器直接是 Boost 类型；*it 是 pair<const K,V>&；++ 返回引用 ----
    static_assert(
        std::is_same_v<IntMap::iterator, std::unordered_map<int, int>::iterator>,
        "iterator must be the std::unordered_map iterator");
    static_assert(
        std::is_same_v<IntMap::const_iterator,
                       std::unordered_map<int, int>::const_iterator>,
        "const_iterator must be the std::unordered_map const_iterator");
    static_assert(
        std::is_same_v<decltype(*std::declval<IntMap::iterator>()),
                       std::pair<const int, int>&>,
        "operator* must return pair<const K,V>&");
    static_assert(
        std::is_same_v<decltype(*std::declval<IntMap::const_iterator>()),
                       const std::pair<const int, int>&>,
        "const operator* must return const pair<const K,V>&");
    static_assert(
        std::is_same_v<decltype(++std::declval<IntMap::iterator&>()),
                       IntMap::iterator&>,
        "pre-increment must return iterator&");
    static_assert(
        std::is_same_v<decltype(std::declval<IntMap::iterator&>()++),
                       IntMap::iterator>,
        "post-increment must return iterator");
    static_assert(
        std::is_same_v<decltype(++std::declval<IntMap::const_iterator&>()),
                       IntMap::const_iterator&>,
        "const pre-increment must return const_iterator&");
    static_assert(
        std::is_same_v<decltype(std::declval<IntMap::const_iterator&>()++),
                       IntMap::const_iterator>,
        "const post-increment must return const_iterator");

    // ---- 空表：begin==end / cbegin==cend / distance 0 ----
    IntMap empty_map;
    Check(empty_map.begin() == empty_map.end(), "it empty begin==end");
    Check(empty_map.cbegin() == empty_map.cend(), "it empty cbegin==cend");
    const IntMap& cempty = empty_map;
    Check(cempty.begin() == cempty.end(), "it empty const begin==end");
    Check(std::distance(empty_map.begin(), empty_map.end()) == 0,
          "it empty distance 0");

    // ---- 遍历累加：手写循环 / range-for / const 遍历 / distance ----
    IntMap m;
    for (int i = 0; i < 100; ++i) m.insert({i, i * 10});
    Check(std::distance(m.begin(), m.end()) == 100, "it distance 100");
    Check(std::distance(m.cbegin(), m.cend()) == 100, "it cbegin distance 100");
    long long sum = 0;
    for (auto it = m.begin(); it != m.end(); ++it) sum += it->second;
    Check(sum == 49500, "it manual loop sum");
    long long range_sum = 0;
    for (const auto& kv : m) range_sum += kv.second;
    Check(range_sum == sum, "it range-for sum");
    const IntMap& cm = m;
    long long const_sum = 0;
    for (auto it = cm.cbegin(); it != cm.cend(); ++it) const_sum += it->second;
    Check(const_sum == sum, "it const loop sum");

    // ---- 前置/后置 ++ 与 operator* 的引用稳定 ----
    auto first = m.begin();
    auto second = first;
    ++second;
    Check(first != second, "it pre++ advances");
    auto old = first++;
    Check(old == m.begin() && first == second, "it post++ returns old value");
    Check(&old->second == &m.begin()->second, "it operator* stable pair ref");
    Check(&(*first).second == &first->second, "it operator-> matches operator*");

    // ---- erase(it)：返回后继、只失效被删元素、其余迭代器/引用有效 ----
    {
        IntMap h;
        for (int i = 0; i < 50; ++i) h.insert({i, i});
        auto pos = h.find(10);
        Check(pos != h.end(), "it erase(it) find");
        auto expect_next = pos;
        ++expect_next;
        auto survivor = h.find(40);
        int* survivor_ref = &survivor->second;
        auto next = h.erase(pos);
        Check(next == expect_next, "it erase(it) returns successor");
        Check(h.size() == 49 && h.find(10) == h.end(),
              "it erase(it) removes exactly one");
        Check(survivor->first == 40 && *survivor_ref == 40,
              "it erase(it) keeps other iterator/ref");
        Check(AllFindable(h), "it erase(it) invariants");
    }

    // ---- erase(key)：其他迭代器有效；std 对照（两者都只失效被删元素）----
    {
        IntMap h;
        std::unordered_map<int, int> s;
        for (int i = 0; i < 50; ++i) {
            h.insert({i, i});
            s.insert({i, i});
        }
        auto h_keep = h.find(20);
        auto s_keep = s.find(20);
        Check(h.erase(10) == 1 && s.erase(10) == 1, "it erase(key) both hit");
        Check(h_keep->second == 20 && s_keep->second == 20,
              "it erase(key) keeps other iterators");
    }

    // ---- insert 不触发 rehash：迭代器/引用不失效（reserve 足够大）----
    {
        IntMap h;
        h.reserve(100000);
        for (int i = 0; i < 100; ++i) h.insert({i, i});
        auto it = h.find(7);
        int* ref = &it->second;
        for (int i = 1000; i < 50000; ++i) h.insert({i, i});
        Check(it->first == 7 && it->second == 7,
              "it insert w/o rehash keeps iterator");
        Check(ref == &h.find(7)->second, "it insert w/o rehash keeps ref");
        Check(AllFindable(h), "it insert w/o rehash invariants");
    }

    // ---- rehash 后引用/指针仍有效（std 的 node-based 保证；已否决的开放寻址后端没有）----
    {
        IntMap h;
        h.reserve(1000);
        for (int i = 0; i < 100; ++i) h.insert({i, i});
        auto it = h.find(7);
        int* ref = &it->second;
        const int* cref = &h.find(8)->second;
        h.rehash(100000);
        Check(*ref == 7, "unified rehash keeps ref");
        Check(*cref == 8, "unified rehash keeps const ref");
        Check(&h.find(7)->second == ref, "unified rehash ref address stable");

        std::unordered_map<int, int> s = h;  // 同一类型，语义必然一致
        int* sref = &s.find(7)->second;
        s.rehash(200000);
        Check(*sref == 7, "std rehash keeps ref");
    }

    // ---- erase(it) 循环删全表：返回值必须推进，否则提前退出（变异靶）----
    {
        IntMap h;
        for (int i = 0; i < 1000; ++i) h.insert({i, i});
        std::size_t n = 0;
        for (auto it = h.begin(); it != h.end();) {
            it = h.erase(it);
            ++n;
        }
        Check(n == 1000 && h.empty(), "it erase(it) loop erases all");
    }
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
    TestIteratorSemantics();
    TestString();
    TestRandomAgainstStd();
    std::printf("[unified] checks=%d failures=%d\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
