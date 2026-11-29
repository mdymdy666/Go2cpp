// debug 泄漏批量扫描单测（直编，不注册 ctest）：
//   g++ -std=c++20 -O2 -Iinclude -DGO2CPP_DEBUG_DUMP=1 \
//       tests/debug/test_debug_leak.cpp src/debug/debug_event_ring.cpp \
//       -lpthread -o /tmp/test_debug_leak
#include "go2cpp/debug/debug_resources.hpp"

#include <atomic>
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

using go2cpp::debug::RegisterResource;
using go2cpp::debug::ResetResourceRegistry;
using go2cpp::debug::ResourceId;
using go2cpp::debug::ResourceInfo;
using go2cpp::debug::ResourceKind;
using go2cpp::debug::ScanLeakedResources;
using go2cpp::debug::UnregisterResource;

constexpr int kN = 100;
int g_objects[kN];

}  // namespace

int main() {
    ResetResourceRegistry();
    std::vector<ResourceId> ids;
    ids.reserve(kN);
    for (int i = 0; i < kN; ++i) {
        ids.push_back(RegisterResource(ResourceKind::kMutex, &g_objects[i],
                                       "leak_mutex"));
    }
    for (int i = 0; i < 20; ++i) {
        UnregisterResource(ids[i]);
    }

    // 1) 全量扫描：100 条（含 20 墓碑），80 存活全部达到 age=0 阈值。
    std::vector<ResourceInfo> out;
    auto r1 = ScanLeakedResources(&out, 1000, 0);
    CHECK_EQ(r1.scanned, 100u);
    CHECK_EQ(r1.alive, 80u);
    CHECK_EQ(r1.leaked, 80u);
    CHECK_EQ(r1.reported, 80u);
    CHECK_EQ(r1.truncated, false);
    CHECK_EQ(out.size(), 80u);

    // 2) max_entries 截断：leaked 仍是总数，reported 受限。
    out.clear();
    auto r2 = ScanLeakedResources(&out, 10, 0);
    CHECK_EQ(r2.leaked, 80u);
    CHECK_EQ(r2.reported, 10u);
    CHECK_EQ(out.size(), 10u);
    CHECK_EQ(r2.truncated, true);

    // 3) 年龄阈值：刚注册的资源不应被当作泄漏。
    out.clear();
    auto r3 = ScanLeakedResources(&out, 1000, 1000000000ULL);
    CHECK_EQ(r3.leaked, 0u);
    CHECK_EQ(r3.reported, 0u);

    // 4) out=nullptr 只统计，不崩溃、不分配。
    auto r4 = ScanLeakedResources(nullptr, 0, 0);
    CHECK_EQ(r4.alive, 80u);
    CHECK_EQ(r4.reported, 0u);

    // 5) 注销后不再计入。
    UnregisterResource(ids[20]);
    auto r5 = ScanLeakedResources(nullptr, 0, 0);
    CHECK_EQ(r5.alive, 79u);
    CHECK_EQ(r5.leaked, 79u);

    // 6) 并发注册/注销 + 扫描线程：只验证不崩溃、最终计数一致。
    std::atomic<bool> stop{false};
    std::thread scanner([&stop]() {
        while (!stop.load(std::memory_order_relaxed)) {
            auto stats = ScanLeakedResources(nullptr, 0, 0);
            (void)stats;
        }
    });
    constexpr int kThreads = 4;
    constexpr int kPerThread = 200;
    std::vector<std::thread> workers;
    std::vector<int> local(kThreads, 0);
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([t, &local]() {
            for (int i = 0; i < kPerThread; ++i) {
                const ResourceId rid = RegisterResource(
                    ResourceKind::kChannel, &local[t], "leak_conc");
                UnregisterResource(rid);
            }
        });
    }
    for (auto& w : workers) {
        w.join();
    }
    stop.store(true, std::memory_order_relaxed);
    scanner.join();
    auto fin = ScanLeakedResources(nullptr, 0, 0);
    CHECK_EQ(fin.alive, 79u);

    std::printf("checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
