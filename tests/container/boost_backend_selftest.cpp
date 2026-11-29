// boost_backend 薄封装自检：类型锚点 + 与 std::unordered_map 的模型对照。
// 覆盖：空表/插入/重复插入/operator[]/迭代/erase/clear/reserve/大表对照。
//
// 变异锚点（本文件顶部的 static_assert）：`fca_map` 必须真的别名到
// `boost::unordered_flat_map`；把 boost_backend.hpp 的 `fca_map` 改成
// `std::map`/`std::unordered_map` 后本测试必须变红。
//
// 可复跑：bash tests/container/run_boost_backend_selftest.sh
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <boost/unordered/unordered_flat_map.hpp>

#include "go2cpp/container/boost_backend.hpp"

namespace {

int g_fail = 0;
int g_checks = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_fail;
    }
}

using Backend = go2cpp::container::fca_map<std::uint64_t, std::uint64_t>;

// —— 变异锚点 1：薄封装必须指向 Boost FCA，不是 std::map/unordered_map。
static_assert(
    std::is_same_v<Backend,
                   boost::unordered_flat_map<std::uint64_t, std::uint64_t>>,
    "fca_map must alias boost::unordered_flat_map (FCA backend)");
// —— 变异锚点 2：后端标识必须为 true。
static_assert(go2cpp::container::kFcaBackendIsBoost,
              "kFcaBackendIsBoost must be true for the Boost FCA backend");
// —— 变异锚点 3：显式名与切换点指向同一类型。
static_assert(
    std::is_same_v<Backend,
                   go2cpp::container::boost_flat_map<std::uint64_t,
                                                     std::uint64_t>>,
    "fca_map and boost_flat_map must be the same backend");

}  // namespace

int main() {
    Backend m;
    Check(m.empty(), "empty");
    Check(m.size() == 0, "size 0");
    Check(m.begin() == m.end(), "empty begin==end");

    for (std::uint64_t i = 0; i < 1000; ++i) {
        auto r = m.insert({i, i * 3});
        Check(r.second, "insert new");
    }
    Check(m.size() == 1000, "size 1000");

    for (std::uint64_t i = 0; i < 1000; ++i) {
        auto it = m.find(i);
        Check(it != m.end() && it->second == i * 3, "find value");
    }
    Check(m.find(1001) == m.end(), "find miss");

    auto dup = m.insert({5, 999});
    Check(!dup.second && dup.first->second == 15, "dup keeps old");

    m[2000] = 7;
    Check(m.size() == 1001 && m[2000] == 7, "operator[]");
    Check(m[3000] == 0, "operator[] default insert");
    Check(m.size() == 1002, "size after operator[]");
    m.erase(3000);

    // 迭代：计数与总和（顺序无关）。
    long long sum = 0;
    std::size_t n = 0;
    for (const auto& kv : m) {
        sum += static_cast<long long>(kv.second);
        ++n;
    }
    Check(n == m.size(), "iter count");
    long long expect = 0;
    for (std::uint64_t i = 0; i < 1000; ++i) {
        expect += static_cast<long long>(i * 3);
    }
    expect += 7;
    Check(sum == expect, "iter sum");

    // 删除一半。
    for (std::uint64_t i = 0; i < 1000; i += 2) {
        Check(m.erase(i) == 1, "erase hit");
    }
    Check(m.size() == 501, "size after erase");
    Check(m.erase(99999) == 0, "erase miss");
    for (std::uint64_t i = 0; i < 1000; i += 2) {
        Check(m.find(i) == m.end(), "erased not found");
    }
    for (std::uint64_t i = 1; i < 1000; i += 2) {
        auto it = m.find(i);
        Check(it != m.end() && it->second == i * 3, "kept found");
    }

    // reserve / max_load_factor（Boost FCA 默认 0.875）。
    Backend r;
    r.reserve(100000);
    Check(r.bucket_count() >= 100000, "reserve bucket_count");
    Check(r.max_load_factor() < 1.0f, "max_load_factor < 1");
    for (std::uint64_t i = 0; i < 100000; ++i) r.insert({i, i});
    Check(r.size() == 100000, "reserve insert size");
    Check(r.load_factor() <= r.max_load_factor(), "load_factor within limit");

    // 大表模型对照：与 std::unordered_map 逐 key 比对（独立容器 big，
    // 避免与上面 r 的全量 key 混用）。
    Backend big;
    big.reserve(100000);
    std::unordered_map<std::uint64_t, std::uint64_t> ref;
    for (std::uint64_t i = 0; i < 100000; i += 3) {
        ref[i] = i * 7;
        big[i] = i * 7;
    }
    Check(big.size() == ref.size(), "model size");
    std::uint64_t rsum = 0;
    std::uint64_t refsum = 0;
    for (const auto& kv : ref) {
        auto it = big.find(kv.first);
        Check(it != big.end() && it->second == kv.second, "model find value");
        if (it != big.end()) rsum += it->second;
        refsum += kv.second;
    }
    Check(rsum == refsum, "model sum");

    // 未命中扫描。
    std::size_t misses = 0;
    for (std::uint64_t i = 1; i < 100000; i += 3) {
        misses += (big.find(1000000 + i) == big.end()) ? 1 : 0;
    }
    Check(misses == 33333, "model miss count");

    // clear 后回到空表。
    r.clear();
    Check(r.empty() && r.size() == 0, "clear");
    Check(r.begin() == r.end(), "clear begin==end");

    std::printf("SPACE fca_map sizeof=%zu\n", sizeof(Backend));
    if (g_fail == 0) {
        std::printf("[boost-backend-selftest] checks=%d failures=0\n", g_checks);
        return 0;
    }
    std::fprintf(stderr, "[boost-backend-selftest] checks=%d failures=%d\n",
                 g_checks, g_fail);
    return 1;
}
