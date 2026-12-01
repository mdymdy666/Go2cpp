// Go2Cpp container 模块最小示例：UnifiedMap<std::string,int> 插入/查找/遍历/erase。
//
// 编译（仓库根目录）：
//   mkdir -p .build-example-container && g++ -std=c++17 -O2 -Iinclude \
//     examples/container/unified_map_demo.cpp \
//     -pthread -o .build-example-container/unified_map_demo
//   ./.build-example-container/unified_map_demo
//
// 依赖：UnifiedMap 是 std::unordered_map 的类型别名（header-only），所以**不需要**
// 链接 src/container/container.cpp —— 那个 TU 只是模块 target 的锚点，没有运行时代码。
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "go2cpp/container/unified_map.hpp"

namespace {

// 期望值集中在这里，变异时只改这一处（README 的「变异」用它演示红绿）。
constexpr char kLookupKey[] = "banana";
constexpr int kLookupValue = 2;
constexpr char kMissingKey[] = "durian";
constexpr std::size_t kExpectedSize = 4;
constexpr std::size_t kExpectedSizeAfterErase = 3;
constexpr char kExpectedEntries[] = "apple=1,banana=2,cherry=3,date=4";
constexpr char kErasedKey[] = "banana";

using DemoMap = go2cpp::container::UnifiedMap<std::string, int>;

// unordered_map 的遍历顺序由哈希与桶数决定，跨实现/跨版本都不稳定；
// 示例把键值对排序后再打印，期望输出才可复现。
std::string SortedEntries(const DemoMap& map) {
    std::vector<std::string> entries;
    entries.reserve(map.size());
    for (const auto& kv : map) {
        entries.push_back(kv.first + "=" + std::to_string(kv.second));
    }
    std::sort(entries.begin(), entries.end());
    std::string joined;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (i != 0) {
            joined.push_back(',');
        }
        joined += entries[i];
    }
    return joined;
}

// 任一条断言失败就打印 MISMATCH，main 汇总后返回 1。
bool Check(bool condition, const char* what) {
    if (condition) {
        return true;
    }
    std::printf("MISMATCH: %s\n", what);
    return false;
}

}  // namespace

int main() {
    // 1) UnifiedMap 与 std::unordered_map 是同一类型（零包装别名），编译期即可确认。
    static_assert(
        std::is_same<DemoMap, std::unordered_map<std::string, int>>::value,
        "UnifiedMap 必须是 std::unordered_map 的别名");
    std::printf("UnifiedMap<std::string,int> is std::unordered_map = true\n");

    // 2) 插入：try_emplace 对已存在的键不插入、不覆盖。
    DemoMap map;
    map.try_emplace("apple", 1);
    map.try_emplace("banana", 2);
    map.try_emplace("cherry", 3);
    map.try_emplace("date", 4);
    map.try_emplace("apple", 99);  // 已存在：保持旧值 1
    const std::size_t inserted_size = map.size();
    std::printf("size = %zu\n", inserted_size);

    // 3) 查找：find 命中返回迭代器，未命中返回 end()。
    const auto found = map.find(kLookupKey);
    const bool lookup_hit = found != map.end();
    const int lookup_value = lookup_hit ? found->second : -1;
    std::printf("find(\"%s\") = %d\n", kLookupKey, lookup_value);
    const bool missing = map.find(kMissingKey) == map.end();
    std::printf("find(\"%s\") = %s\n", kMissingKey,
                missing ? "not found" : "unexpected hit");

    // 4) 遍历：先收集再排序，避免依赖 unordered_map 的遍历顺序。
    const std::string entries = SortedEntries(map);
    std::printf("sorted entries = %s\n", entries.c_str());

    // 5) erase(key) 返回删除个数；删除后再查应为 end()。
    const std::size_t removed = map.erase(kErasedKey);
    const bool erased_gone = map.find(kErasedKey) == map.end();
    std::printf("erase(\"%s\") removed = %zu, size = %zu\n", kErasedKey,
                removed, map.size());
    std::printf("find(\"%s\") after erase = %s\n", kErasedKey,
                erased_gone ? "not found" : "unexpected hit");

    // 6) 断言：与 README「期望输出」逐行对应。
    bool ok = true;
    ok = Check(inserted_size == kExpectedSize, "插入后 size 与期望不一致") && ok;
    ok = Check(lookup_hit && lookup_value == kLookupValue,
               "find(kLookupKey) 未命中或值与期望不一致") &&
         ok;
    ok = Check(missing, "find(kMissingKey) 应未命中") && ok;
    ok = Check(entries == kExpectedEntries, "遍历输出的键值对与期望不一致") && ok;
    ok = Check(removed == 1, "erase(kErasedKey) 应删除 1 项") && ok;
    ok = Check(map.size() == kExpectedSizeAfterErase,
               "erase 后 size 与期望不一致") &&
         ok;
    ok = Check(erased_gone, "erase 后 find(kErasedKey) 应未命中") && ok;
    ok = Check(map.at("apple") == 1, "重复 try_emplace 不应覆盖旧值") && ok;
    if (!ok) {
        return 1;
    }
    std::printf("OK\n");
    return 0;
}
