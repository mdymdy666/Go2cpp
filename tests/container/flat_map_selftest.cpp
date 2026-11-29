// flat_map 冒烟自检（编译期/运行期快速验证；正式回归见 test_scenarios.cpp）。
#include <cstdio>
#include <string>
#include <unordered_map>

#include "go2cpp/container/flat_map.hpp"

namespace {
int g_fail = 0;

void Check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_fail;
    }
}
}  // namespace

int main() {
    go2cpp::container::flat_map<int, int> m;
    Check(m.empty() && m.size() == 0, "empty");
    Check(m.begin() == m.end(), "empty iter");

    for (int i = 0; i < 1000; ++i) {
        auto r = m.insert({i, i * 3});
        Check(r.second, "insert new");
    }
    Check(m.size() == 1000, "size 1000");
    for (int i = 0; i < 1000; ++i) {
        auto it = m.find(i);
        Check(it != m.end() && it->second == i * 3, "find value");
    }
    Check(m.find(1001) == m.end(), "find miss");

    auto dup = m.insert({5, 999});
    Check(!dup.second && dup.first->second == 15, "dup keeps old");

    m[2000] = 7;
    Check(m.size() == 1001 && m[2000] == 7, "operator[]");

    // 迭代遍历：总和与计数。
    long long sum = 0;
    std::size_t n = 0;
    for (auto& kv : m) {
        sum += kv.second;
        ++n;
    }
    Check(n == m.size(), "iter count");
    long long expect = 0;
    for (int i = 0; i < 1000; ++i) {
        expect += i * 3;
    }
    expect += 7;
    Check(sum == expect, "iter sum");

    // 删除一半，检查残留与不存在的键。
    for (int i = 0; i < 1000; i += 2) {
        Check(m.erase(i) == 1, "erase hit");
    }
    Check(m.size() == 501, "size after erase");
    for (int i = 0; i < 1000; ++i) {
        const bool present = (i % 2) == 1;
        Check(m.contains(i) == present, "contains after erase");
    }

    // 大规模：100k，触发多次扩容。
    go2cpp::container::flat_map<int, int> big;
    for (int i = 0; i < 100000; ++i) {
        big[i] = i;
    }
    Check(big.size() == 100000, "big size");
    Check(big.load_factor() <= 0.875F, "load factor");
    for (int i = 0; i < 100000; i += 997) {
        Check(big.find(i) != big.end() && big.find(i)->second == i, "big find");
    }

    // 拷贝 / 移动。
    auto copy = big;
    Check(copy.size() == big.size() && copy.find(12345)->second == 12345, "copy");
    auto moved = std::move(copy);
    Check(moved.size() == 100000 && copy.empty(), "move");

    // 字符串键。
    go2cpp::container::flat_map<std::string, int> names;
    names["alice"] = 1;
    names["bob"] = 2;
    names[std::string("carol")] = 3;
    Check(names.size() == 3, "string keys");
    Check(names.find("bob") != names.end() && names.find("bob")->second == 2,
          "string find");

    // 对拍 std::unordered_map（固定种子随机操作）。
    std::unordered_map<int, int> ref;
    go2cpp::container::flat_map<int, int> fm;
    unsigned seed = 20261129U;
    auto rnd = [&seed]() {
        seed = seed * 1664525U + 1013904223U;
        return seed;
    };
    for (int step = 0; step < 100000; ++step) {
        const int key = static_cast<int>(rnd() % 5000U);
        switch (rnd() % 4U) {
            case 0:
            case 1:
                fm[key] = step;
                ref[key] = step;
                break;
            case 2:
                Check(fm.erase(key) == ref.erase(key), "model erase");
                break;
            case 3: {
                auto a = fm.find(key);
                auto b = ref.find(key);
                Check((a == fm.end()) == (b == ref.end()), "model find presence");
                if (a != fm.end()) {
                    Check(b != ref.end() && a->second == b->second, "model find value");
                }
                break;
            }
            default:
                break;
        }
    }
    Check(fm.size() == ref.size(), "model size");
    for (const auto& kv : ref) {
        auto it = fm.find(kv.first);
        Check(it != fm.end() && it->second == kv.second, "model full scan");
    }

    if (g_fail == 0) {
        std::printf("[flat_map-selftest] checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "[flat_map-selftest] failures=%d\n", g_fail);
    return 1;
}
