// Go2Cpp cache 模块最小示例：LruCache<std::string,int> 的命中、淘汰与统计。
/*
 * 编译（仓库根目录）：
 *   mkdir -p .build-example-cache && g++ -std=c++17 -O2 -Iinclude \
 *     examples/cache/lru_demo.cpp -pthread -o .build-example-cache/lru_demo
 *   ./.build-example-cache/lru_demo
 *
 * 依赖：cache 模块是 header-only（CMake 里 go2cpp_cache 是 INTERFACE target），
 * 所以命令中**不需要**任何 src 目录下的 .cpp，只要 -Iinclude。
 */
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

#include "go2cpp/cache/lru.hpp"

namespace {

// 期望值集中在这里，变异时只改这一处（README 的「变异」用它演示红绿）：
// 把 kCapacity 从 2 改成 3，Put("c") 就不会再触发淘汰。
constexpr std::size_t kCapacity = 2;
constexpr std::uint64_t kExpectedHits = 3;
constexpr std::uint64_t kExpectedMisses = 1;
constexpr std::uint64_t kExpectedEvictions = 1;
constexpr std::size_t kExpectedSize = 2;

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
    go2cpp::cache::CacheOptions options;
    options.capacity = kCapacity;
    go2cpp::cache::LruCache<std::string, int> cache(options);

    // 1) 填满容量 2：a 是 MRU，b 是 LRU。
    cache.Put("a", 1);
    cache.Put("b", 2);

    // 2) Get("a") 命中，并把 a 提到 MRU；此后 b 是最久未使用条目。
    int value_a = 0;
    const bool hit_a = cache.Get("a", &value_a);
    std::printf("Get(\"a\") = %s, value = %d\n", hit_a ? "hit" : "miss",
                value_a);

    // 3) Put("c") 超出容量 → 淘汰 LRU 尾部的 b。淘汰只表示 b 不再驻留缓存，
    //    后续读取需要回源，不是数据丢失。
    cache.Put("c", 3);

    // 4) 淘汰后 b 必须 miss；a / c 必须仍命中且值不变。
    int value_b = -1;
    const bool hit_b = cache.Get("b", &value_b);
    std::printf("Get(\"b\") after Put(\"c\") = %s\n", hit_b ? "hit" : "miss");

    int value_a2 = 0;
    const bool hit_a2 = cache.Get("a", &value_a2);
    std::printf("Get(\"a\") = %s, value = %d\n", hit_a2 ? "hit" : "miss",
                value_a2);

    int value_c = 0;
    const bool hit_c = cache.Get("c", &value_c);
    std::printf("Get(\"c\") = %s, value = %d\n", hit_c ? "hit" : "miss",
                value_c);

    // 5) Stats 是自构造以来的累计值：3 次命中、1 次未命中、1 次淘汰。
    const go2cpp::cache::CacheStats stats = cache.Stats();
    std::printf("stats: hits = %llu, misses = %llu, evictions = %llu\n",
                static_cast<unsigned long long>(stats.hits),
                static_cast<unsigned long long>(stats.misses),
                static_cast<unsigned long long>(stats.evictions));
    std::printf("size = %zu, capacity = %zu\n", stats.size, stats.capacity);

    // 6) 断言：与 README「期望输出」逐行对应。
    bool ok = true;
    ok = Check(hit_a && value_a == 1, "Get(\"a\") 首次应命中且值为 1") && ok;
    ok = Check(!hit_b, "Get(\"b\") 应在 Put(\"c\") 后被淘汰（未命中）") && ok;
    ok = Check(hit_a2 && value_a2 == 1, "Get(\"a\") 淘汰后应命中且值为 1") &&
         ok;
    ok = Check(hit_c && value_c == 3, "Get(\"c\") 应命中且值为 3") && ok;
    ok = Check(stats.hits == kExpectedHits, "stats.hits 与期望不一致") && ok;
    ok = Check(stats.misses == kExpectedMisses, "stats.misses 与期望不一致") &&
         ok;
    ok = Check(stats.evictions == kExpectedEvictions,
               "stats.evictions 与期望不一致") &&
         ok;
    ok = Check(stats.size == kExpectedSize, "淘汰后 size 应等于容量") && ok;
    ok = Check(stats.capacity == kCapacity, "capacity 与构造参数不一致") && ok;
    if (!ok) {
        return 1;
    }
    std::printf("OK\n");
    return 0;
}
