// fca_own_map 全功能 selftest：API / 迭代器 / 模型对照 / 非平凡类型 / 拷贝移动 /
// 扩容 / backward-shift 删除 / at 抛异常。
//
// 可复跑（真树根目录）：
//   bash tests/container/run_fca_own_selftest.sh
// 期望：两档（Release、ASan+UBSan）都输出 `[fca_own] checks=<N> failures=0`。
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <random>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "go2cpp/container/fca_own.hpp"

namespace {

using go2cpp::container::fca_own_map;
using IntMap = fca_own_map<int, int>;

int g_checks = 0;
int g_failures = 0;

void CheckImpl(bool ok, const char* expr, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        if (g_failures <= 30) {
            std::printf("FAIL line=%d expr=%s\n", line, expr);
        }
    }
}

#define CHECK(cond) CheckImpl(static_cast<bool>(cond), #cond, __LINE__)

std::vector<std::pair<int, int>> Snapshot(const IntMap& map) {
    std::vector<std::pair<int, int>> out;
    out.reserve(map.size());
    for (const auto& kv : map) {
        out.emplace_back(kv.first, kv.second);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::pair<int, int>> Snapshot(const std::unordered_map<int, int>& map) {
    std::vector<std::pair<int, int>> out;
    out.reserve(map.size());
    for (const auto& kv : map) {
        out.emplace_back(kv.first, kv.second);
    }
    std::sort(out.begin(), out.end());
    return out;
}

// ---------------------------------------------------------------------------
// 1. 基础 API
// ---------------------------------------------------------------------------
void TestBasicApi() {
    IntMap map;
    CHECK(map.empty());
    CHECK(map.size() == 0);
    CHECK(map.begin() == map.end());
    CHECK(map.cbegin() == map.cend());
    CHECK(map.bucket_count() >= 16);
    CHECK(map.load_factor() == 0.0F);
    CHECK(map.max_load_factor() > 0.79F && map.max_load_factor() <= 0.81F);
    CHECK(map.CheckInvariants());

    auto r1 = map.insert({1, 10});
    CHECK(r1.second);
    CHECK(r1.first->first == 1);
    CHECK(r1.first->second == 10);
    auto r2 = map.insert({1, 99});
    CHECK(!r2.second);
    CHECK(map.find(1)->second == 10);
    CHECK(map.size() == 1);

    CHECK(map.insert({2, 20}).second);
    CHECK(map.insert({3, 30}).second);
    CHECK(map.contains(2));
    CHECK(!map.contains(4));
    CHECK(map.count(1) == 1);
    CHECK(map.count(4) == 0);

    CHECK(map.at(1) == 10);
    map.at(2) = 21;
    CHECK(map.find(2)->second == 21);
    bool threw = false;
    try {
        (void)map.at(999);
    } catch (const std::out_of_range&) {
        threw = true;
    }
    CHECK(threw);

    map[4] = 40;
    CHECK(map.size() == 4);
    CHECK(map[4] == 40);
    CHECK(map[5] == 0);  // operator[] 默认构造
    CHECK(map.size() == 5);

    CHECK(map.try_emplace(6, 60).second);
    CHECK(!map.try_emplace(6, 61).second);
    CHECK(map.find(6)->second == 60);

    auto assigned = map.insert_or_assign(6, 62);
    CHECK(!assigned.second);
    CHECK(map.find(6)->second == 62);
    auto inserted = map.insert_or_assign(7, 70);
    CHECK(inserted.second);
    CHECK(map.find(7)->second == 70);

    auto emplaced = map.emplace(8, 80);
    CHECK(emplaced.second);
    CHECK(!map.emplace(8, 81).second);
    CHECK(map.find(8)->second == 80);

    CHECK(map.erase(8) == 1);
    CHECK(map.erase(8) == 0);
    CHECK(!map.contains(8));
    CHECK(map.CheckInvariants());

    IntMap init{{100, 1}, {101, 2}, {102, 3}};
    CHECK(init.size() == 3);
    CHECK(init.at(101) == 2);

    map.clear();
    CHECK(map.empty());
    CHECK(map.begin() == map.end());
    CHECK(map.CheckInvariants());
    map[9] = 90;  // clear 后可复用
    CHECK(map.at(9) == 90);
}

// ---------------------------------------------------------------------------
// 2. 迭代器语义
// ---------------------------------------------------------------------------
void TestIterator() {
    IntMap map;
    map.reserve(4096);
    for (int i = 0; i < 1000; ++i) {
        map.insert({i, i * 3});
    }
    CHECK(map.size() == 1000);
    CHECK(map.CheckInvariants());

    long long sum = 0;
    std::size_t count = 0;
    for (auto it = map.begin(); it != map.end(); ++it) {
        sum += it->second;
        ++count;
        CHECK(it->first * 3 == it->second);
    }
    CHECK(count == 1000);
    CHECK(sum == 3LL * (999 * 1000 / 2));

    std::size_t range_count = 0;
    for (const auto& kv : map) {
        ++range_count;
        CHECK(kv.first >= 0 && kv.first < 1000);
    }
    CHECK(range_count == 1000);

    const IntMap& cref = map;
    std::size_t const_count = 0;
    for (auto it = cref.begin(); it != cref.cend(); ++it) {
        ++const_count;
    }
    CHECK(const_count == 1000);

    std::vector<std::pair<int, int>> seen = Snapshot(map);
    CHECK(seen.size() == 1000);
    for (std::size_t i = 0; i < seen.size(); ++i) {
        CHECK(seen[i].first == static_cast<int>(i));
    }

    // 后置 ++
    auto it = map.begin();
    auto before = it++;
    CHECK(before->first != it->first || before == map.end());

    // 空表：begin == end，cbegin == cend
    IntMap empty_map;
    CHECK(empty_map.begin() == empty_map.end());
    CHECK(empty_map.cbegin() == empty_map.cend());
    std::size_t empty_steps = 0;
    for (auto e = empty_map.begin(); e != empty_map.end(); ++e) {
        ++empty_steps;
    }
    CHECK(empty_steps == 0);

    // erase(it) 返回下一个，遍历删除全部
    IntMap del_map;
    for (int i = 0; i < 500; ++i) {
        del_map.insert({i, i});
    }
    std::size_t erased = 0;
    for (auto e = del_map.begin(); e != del_map.end();) {
        e = del_map.erase(e);
        ++erased;
    }
    CHECK(erased == 500);
    CHECK(del_map.empty());
    CHECK(del_map.CheckInvariants());
    CHECK(del_map.begin() == del_map.end());

    // insert 不扩容时迭代器不失效（元素不搬动）
    IntMap stable;
    stable.reserve(1024);
    for (int i = 0; i < 100; ++i) {
        stable.insert({i, i});
    }
    auto keep = stable.find(50);
    CHECK(keep != stable.end());
    for (int i = 100; i < 200; ++i) {
        stable.insert({i, i});
    }
    CHECK(keep != stable.end());
    CHECK(keep->first == 50);
    CHECK(keep->second == 50);
}

// ---------------------------------------------------------------------------
// 3. 随机操作与 std::unordered_map 模型对照
// ---------------------------------------------------------------------------
void TestModelAgainstStd() {
    IntMap map;
    std::unordered_map<int, int> model;
    std::mt19937 rng(20261129U);
    std::uniform_int_distribution<int> key_dist(0, 6000);
    std::uniform_int_distribution<int> op_dist(0, 99);

    for (int step = 0; step < 30000; ++step) {
        const int key = key_dist(rng);
        const int op = op_dist(rng);
        if (op < 45) {
            const auto a = map.insert({key, step});
            const auto b = model.insert({key, step});
            CHECK(a.second == b.second);
            if (a.second) {
                CHECK(a.first->second == step);
            }
        } else if (op < 60) {
            map[key] = step;
            model[key] = step;
        } else if (op < 80) {
            CHECK(map.erase(key) == model.erase(key));
        } else if (op < 90) {
            CHECK(map.contains(key) == (model.find(key) != model.end()));
            if (model.find(key) != model.end()) {
                CHECK(map.at(key) == model.at(key));
            }
        } else {
            CHECK(map.count(key) == model.count(key));
        }
        if ((step % 997) == 0) {
            CHECK(map.size() == model.size());
            CHECK(map.CheckInvariants());
        }
    }
    CHECK(map.size() == model.size());
    CHECK(Snapshot(map) == Snapshot(model));

    // 遍历所有剩余 key 核对值
    for (const auto& kv : model) {
        auto it = map.find(kv.first);
        CHECK(it != map.end());
        CHECK(it->second == kv.second);
    }
}

// ---------------------------------------------------------------------------
// 4. 非平凡 key/value（std::string）
// ---------------------------------------------------------------------------
void TestStringKey() {
    fca_own_map<std::string, std::string> map;
    map.reserve(256);
    for (int i = 0; i < 200; ++i) {
        map["key_" + std::to_string(i)] = "value_" + std::to_string(i);
    }
    CHECK(map.size() == 200);
    CHECK(map.CheckInvariants());
    CHECK(map.at("key_7") == "value_7");
    CHECK(map.find("missing") == map.end());
    CHECK(map.erase("key_0") == 1);
    CHECK(map.erase("key_0") == 0);
    CHECK(map.size() == 199);

    fca_own_map<std::string, std::string> copy(map);
    CHECK(copy.size() == map.size());
    CHECK(copy.at("key_199") == "value_199");
    copy["key_1"] = "changed";
    CHECK(map.at("key_1") == "value_1");

    fca_own_map<std::string, std::string> moved(std::move(copy));
    CHECK(moved.size() == 199);
    CHECK(moved.at("key_199") == "value_199");
    CHECK(copy.empty());
    CHECK(copy.begin() == copy.end());
    copy["after_move"] = "ok";
    CHECK(copy.at("after_move") == "ok");

    std::size_t seen = 0;
    for (const auto& kv : moved) {
        CHECK(!kv.first.empty());
        CHECK(!kv.second.empty());
        ++seen;
    }
    CHECK(seen == 199);
}

// ---------------------------------------------------------------------------
// 5. 拷贝 / 移动 / swap
// ---------------------------------------------------------------------------
void TestCopyMoveSwap() {
    IntMap a;
    for (int i = 0; i < 500; ++i) {
        a.insert({i, i * 2});
    }
    IntMap b(a);
    CHECK(b.size() == a.size());
    CHECK(Snapshot(a) == Snapshot(b));
    b[0] = 999;
    CHECK(a.at(0) == 0);
    CHECK(b.at(0) == 999);
    CHECK(b.CheckInvariants());

    IntMap c;
    c = a;
    CHECK(Snapshot(c) == Snapshot(a));
    c.erase(1);
    CHECK(a.contains(1));

    IntMap d(std::move(c));
    CHECK(d.size() == a.size() - 1);
    CHECK(c.empty());
    c[42] = 42;  // 移动后源可复用
    CHECK(c.at(42) == 42);
    CHECK(c.CheckInvariants());

    IntMap e;
    e = std::move(d);
    CHECK(e.size() == a.size() - 1);
    CHECK(d.empty());
    d.insert({7, 7});
    CHECK(d.size() == 1);

    IntMap f;
    f.insert({1, 1});
    f.swap(e);
    CHECK(f.size() == a.size() - 1);
    CHECK(e.size() == 1);
    CHECK(e.at(1) == 1);
    CHECK(f.CheckInvariants());
}

// ---------------------------------------------------------------------------
// 6. 扩容 + 全量删除 + 复用
// ---------------------------------------------------------------------------
void TestGrowthAndEraseAll() {
    IntMap map;
    constexpr int kCount = 100000;
    for (int i = 0; i < kCount; ++i) {
        map.insert({i, i + 1});
    }
    CHECK(map.size() == static_cast<std::size_t>(kCount));
    CHECK(map.load_factor() <= map.max_load_factor());
    CHECK(map.bucket_count() >= static_cast<std::size_t>(kCount));
    CHECK(map.CheckInvariants());
    for (int i = 0; i < kCount; i += 97) {
        auto it = map.find(i);
        CHECK(it != map.end());
        CHECK(it->second == i + 1);
    }

    for (int i = 0; i < kCount; ++i) {
        CHECK(map.erase(i) == 1);
    }
    CHECK(map.empty());
    CHECK(map.begin() == map.end());
    CHECK(map.CheckInvariants());

    for (int i = 0; i < 1000; ++i) {
        map.insert({-i, i});
    }
    CHECK(map.size() == 1000);
    CHECK(map.at(-999) == 999);
    CHECK(map.CheckInvariants());

    map.reserve(50000);
    CHECK(map.bucket_count() >= 50000);
    CHECK(map.load_factor() <= map.max_load_factor());
    map.rehash(200000);
    CHECK(map.bucket_count() >= 200000);
    CHECK(map.size() == 1000);
    CHECK(map.CheckInvariants());
}

// ---------------------------------------------------------------------------
// 7. backward-shift 删除压力
// ---------------------------------------------------------------------------
void TestBackwardShiftStress() {
    std::mt19937 rng(20261130U);
    for (int round = 0; round < 20; ++round) {
        IntMap map;
        std::unordered_map<int, int> model;
        const int n = 200 + round * 37;
        for (int i = 0; i < n; ++i) {
            map.insert({i, i * 7});
            model.insert({i, i * 7});
        }
        std::vector<int> order(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) {
            order[static_cast<std::size_t>(i)] = i;
        }
        std::shuffle(order.begin(), order.end(), rng);
        const int remove_count = n / 2;
        for (int i = 0; i < remove_count; ++i) {
            CHECK(map.erase(order[static_cast<std::size_t>(i)]) == 1);
            model.erase(order[static_cast<std::size_t>(i)]);
        }
        CHECK(map.size() == model.size());
        CHECK(map.CheckInvariants());
        for (const auto& kv : model) {
            auto it = map.find(kv.first);
            CHECK(it != map.end());
            CHECK(it->second == kv.second);
        }
        for (int i = remove_count; i < n; ++i) {
            const int key = order[static_cast<std::size_t>(i)];
            CHECK(map.find(key) != map.end());
        }
    }
}

// ---------------------------------------------------------------------------
// 8. 迭代删除 + 迭代器与 erase 的交互
// ---------------------------------------------------------------------------
void TestEraseEveryOther() {
    IntMap map;
    map.reserve(8192);
    for (int i = 0; i < 4000; ++i) {
        map.insert({i, i});
    }
    std::size_t removed = 0;
    for (auto it = map.begin(); it != map.end();) {
        if ((it->first % 2) == 0) {
            it = map.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    CHECK(removed == 2000);
    CHECK(map.size() == 2000);
    CHECK(map.CheckInvariants());
    for (int i = 0; i < 4000; ++i) {
        if ((i % 2) == 0) {
            CHECK(map.find(i) == map.end());
        } else {
            CHECK(map.find(i) != map.end());
            CHECK(map.at(i) == i);
        }
    }
}

}  // namespace

int main() {
#define RUN_CASE(fn)                                        \
    std::printf("RUN %s\n", #fn);                           \
    std::fflush(stdout);                                    \
    try {                                                   \
        fn();                                               \
    } catch (const std::exception& exc) {                   \
        std::printf("EXCEPTION in %s: %s\n", #fn, exc.what()); \
        return 2;                                           \
    }
    RUN_CASE(TestBasicApi)
    RUN_CASE(TestIterator)
    RUN_CASE(TestModelAgainstStd)
    RUN_CASE(TestStringKey)
    RUN_CASE(TestCopyMoveSwap)
    RUN_CASE(TestGrowthAndEraseAll)
    RUN_CASE(TestBackwardShiftStress)
    RUN_CASE(TestEraseEveryOther)

    std::printf("[fca_own] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
