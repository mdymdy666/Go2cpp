// debug 资源表无锁读快路径单测（直编，不注册 ctest）：
//   g++ -std=c++20 -O2 -Iinclude -DGO2CPP_DEBUG_DUMP=1 \
//       tests/debug/test_debug_cache.cpp src/debug/debug_event_ring.cpp \
//       -lpthread -o /tmp/test_debug_cache
#include "go2cpp/debug/debug_resources.hpp"

#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

namespace {

int checks = 0;
int failures = 0;

template <typename A, typename B>
void CheckEq(const char* file, int line, const char* expr, const A& a,
             const B& b) {
    ++checks;
    if (!(a == b)) {
        ++failures;
        std::printf("FAIL %s:%d %s\n", file, line, expr);
    }
}

#define CHECK_EQ(a, b) CheckEq(__FILE__, __LINE__, #a " == " #b, (a), (b))

using go2cpp::debug::FindResourceByAddress;
using go2cpp::debug::kInvalidResourceId;
using go2cpp::debug::RegisterResource;
using go2cpp::debug::ResetResourceRegistry;
using go2cpp::debug::ResourceId;
using go2cpp::debug::ResourceKind;
using go2cpp::debug::UnregisterResource;
using go2cpp::debug::UnregisterResourceByAddress;

}  // namespace

int main() {
    ResetResourceRegistry();
    int a = 0;
    int b = 0;

    // 1) 注册 -> 命中 -> 注销 -> 必须立即失效（缓存不得返回旧 id）。
    const ResourceId ida = RegisterResource(ResourceKind::kMutex, &a, "cache_a");
    CHECK_EQ(ida != kInvalidResourceId, true);
    CHECK_EQ(FindResourceByAddress(&a), ida); // 首次 miss 填充缓存
    CHECK_EQ(FindResourceByAddress(&a), ida); // 命中缓存
    UnregisterResource(ida);
    CHECK_EQ(FindResourceByAddress(&a), kInvalidResourceId);
    CHECK_EQ(FindResourceByAddress(&a), kInvalidResourceId); // 负缓存命中

    // 2) 地址复用：新 id 生效，旧 id 不复用。
    const ResourceId ida2 =
        RegisterResource(ResourceKind::kRwMutex, &a, "cache_a2");
    CHECK_EQ(ida2 != ida, true);
    CHECK_EQ(FindResourceByAddress(&a), ida2);

    // 3) 按地址注销后立即失效。
    UnregisterResourceByAddress(&a);
    CHECK_EQ(FindResourceByAddress(&a), kInvalidResourceId);

    // 4) 无地址 / 未注册地址返回 0。
    CHECK_EQ(FindResourceByAddress(nullptr), kInvalidResourceId);
    CHECK_EQ(FindResourceByAddress(&b), kInvalidResourceId);

    // 5) 注册表重置后缓存失效。
    const ResourceId idb =
        RegisterResource(ResourceKind::kChannel, &b, "cache_b");
    CHECK_EQ(FindResourceByAddress(&b), idb);
    ResetResourceRegistry();
    CHECK_EQ(FindResourceByAddress(&b), kInvalidResourceId);

    // 6) 并发：每线程 1000 次注册/查找/注销，查找结果必须等于自己的 id。
    constexpr int kThreads = 8;
    constexpr int kPerThread = 1000;
    std::vector<std::thread> threads;
    std::vector<int> objects(kThreads, 0);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([t, &objects]() {
            for (int i = 0; i < kPerThread; ++i) {
                const ResourceId rid = RegisterResource(
                    ResourceKind::kSpinMutex, &objects[t], "cache_conc");
                if (FindResourceByAddress(&objects[t]) != rid) {
                    std::printf("FAIL concurrent find t=%d i=%d\n", t, i);
                    ++failures;
                }
                UnregisterResource(rid);
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    ++checks; // 并发失败由 failures 直接计数
    CHECK_EQ(failures, 0);

    std::printf("checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
