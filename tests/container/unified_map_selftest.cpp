// adaptive_map 统一入口自检：
// 1) 小阈值（16）强制覆盖「小表 → 大表」迁移路径与全功能；
// 2) 默认阈值 64 Ki 的边界（65536 仍小表 / 65537 切大表）与 100k 大表全功能；
// 3) 与 std::unordered_map 随机对照；
// 4) 迁移开销（64 Ki 小表插入第 65537 个元素那一次 insert 的耗时）；
// 5) 编译期锚点：大表后端必须是 Boost FCA（不是 robin_hood_map），阈值必须是 65536。
//
// 可复跑（真树根目录）：
//   bash tests/container/run_unified_map_selftest.sh
// 输出：`MIGRATE_NS <ns>` + `[unified] checks=<N> failures=0`。
#include <chrono>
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

// 阈值 16：插入第 17 个元素即触发迁移，便于覆盖两条后端路径。
using TinyMap = go2cpp::container::adaptive_map<int, int, std::hash<int>,
                                                std::equal_to<int>, 16>;
using DefaultMap = go2cpp::container::UnifiedMap<int, int>;
using StrMap = go2cpp::container::UnifiedMap<std::string, std::string>;
using U64Map = go2cpp::container::UnifiedMap<std::uint64_t, std::uint64_t>;

// —— 变异锚点 1：大表后端必须是 Boost FCA（改回 robin_hood_map 即编译失败）。
static_assert(
    std::is_same_v<DefaultMap::large_map,
                   boost::unordered_flat_map<int, int, std::hash<int>,
                                             std::equal_to<int>>>,
    "adaptive_map large backend must be Boost FCA (fca_map)");
// —— 变异锚点 2：默认阈值必须是 64 Ki（改成 131072 即编译失败）。
static_assert(DefaultMap::kLargeThreshold == 65536,
              "adaptive_map default threshold must be 64 Ki");
// —— 变异锚点 3：对外 value_type 的 key 是 const（标准语义，不可改 key）。
static_assert(std::is_same_v<DefaultMap::value_type, std::pair<const int, int>>,
              "value_type must be pair<const K, V>");
// —— 变异锚点 4：迭代器 first 只读、second 可写。
static_assert(std::is_same_v<decltype((std::declval<DefaultMap::iterator>()->first)),
                             const int&>,
              "iterator first must be const");
static_assert(std::is_same_v<decltype((std::declval<DefaultMap::iterator>()->second)),
                             int&>,
              "iterator second must be writable");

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
    Check(m.CheckInvariants(), "tiny large invariants");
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

void TestThresholdBoundary() {
    // 默认阈值 64 Ki：第 65536 个仍小表，第 65537 个切大表。
    DefaultMap m;
    for (int i = 0; i < 65536; ++i) {
        m.insert({i, i});
    }
    Check(m.size() == 65536, "boundary size 65536");
    Check(!m.is_large_mode(), "boundary 65536 stays small");
    m.insert({65536, 65536});
    Check(m.is_large_mode(), "boundary 65537 switches to large");
    Check(m.size() == 65537, "boundary size 65537");
    Check(m.CheckInvariants(), "boundary large invariants");
    Check(m.find(0) != m.end() && m.find(0)->second == 0, "boundary find 0");
    Check(m.find(65536) != m.end() && m.find(65536)->second == 65536,
          "boundary find last");
    Check(m.find(65537) == m.end(), "boundary miss");
    m.clear();
    Check(!m.is_large_mode() && m.empty(), "boundary clear returns small");
}

void TestLargeMode100k() {
    // 100k：> 64 Ki，必须走 Boost FCA；覆盖 insert/find/erase/iterate/迁移后继续插入。
    U64Map m;
    for (std::uint64_t i = 0; i < 100000; ++i) {
        auto r = m.insert({i, i * 3});
        Check(r.second, "100k insert new");
    }
    Check(m.is_large_mode(), "100k large mode");
    Check(m.size() == 100000, "100k size");
    Check(m.CheckInvariants(), "100k invariants");
    Check(m.load_factor() <= m.max_load_factor(), "100k load factor");
    Check(m.capacity() >= m.size(), "100k capacity");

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

    // 删除 1/4。
    for (std::uint64_t i = 0; i < 100000; i += 4) {
        Check(m.erase(i) == 1, "100k erase hit");
    }
    Check(m.size() == 75000, "100k size after erase");
    Check(m.CheckInvariants(), "100k invariants after erase");
    Check(m.find(4) == m.end(), "100k erased not found");
    Check(m.find(1) != m.end() && m.find(1)->second == 3, "100k kept");

    // 迁移后继续插入（大表路径）。
    for (std::uint64_t i = 200000; i < 200010; ++i) {
        Check(m.insert({i, i}).second, "100k post-migrate insert");
    }
    Check(m.size() == 75010, "100k size after post insert");

    m.clear();
    Check(m.empty() && !m.is_large_mode(), "100k clear");
    m.insert({1, 1});
    Check(!m.is_large_mode() && m.find(1) != m.end(), "100k reuse after clear");
}

void TestReserveDirectLarge() {
    // reserve(n > 阈值) 直接切大表，不先建小表。
    DefaultMap m(100000);
    Check(m.is_large_mode(), "reserve direct large");
    Check(m.empty(), "reserve direct large empty");
    for (int i = 0; i < 1000; ++i) {
        m.insert({i, i});
    }
    Check(m.is_large_mode() && m.size() == 1000, "reserve direct large insert");
    Check(m.find(999) != m.end() && m.find(999)->second == 999,
          "reserve direct large find");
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

// 迁移开销：64 Ki 小表已满后，插入第 65537 个元素那一次 insert 的耗时
// （= 64 Ki 个元素搬进 FCA + 释放 flat 缓冲 + 1 次插入）。只测一次，仅作量级参考。
double MeasureMigrateNs() {
    using M = go2cpp::container::adaptive_map<std::uint64_t, std::uint64_t>;
    M m;
    for (std::uint64_t i = 0; i < 65536; ++i) {
        m.insert({i, i});
    }
    if (m.is_large_mode()) {
        return -1.0;
    }
    const auto start = std::chrono::steady_clock::now();
    m.insert({65536, 65536});
    const auto stop = std::chrono::steady_clock::now();
    if (!m.is_large_mode()) {
        return -1.0;
    }
    return std::chrono::duration<double, std::nano>(stop - start).count();
}

}  // namespace

int main() {
    const double migrate_ns = MeasureMigrateNs();
    std::printf("MIGRATE_NS %.1f\n", migrate_ns);
    TestMigrate();
    TestThresholdBoundary();
    TestLargeMode100k();
    TestReserveDirectLarge();
    TestRandomAgainstStd();
    TestString();
    std::printf("[unified] checks=%d failures=%d\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
