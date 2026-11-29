// debug 资源 owner 检查单测（直编，不注册 ctest，避免改共享 cmake）：
//   g++ -std=c++20 -O2 -Iinclude -DGO2CPP_DEBUG_DUMP=1 \
//       tests/debug/test_debug_owner.cpp src/debug/debug_event_ring.cpp \
//       -lpthread -o /tmp/test_debug_owner
// 零开销验证：追加 -DNDEBUG 再编一次，side_effect 断言应变为 0。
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

using go2cpp::debug::AssertResourceOwner;
using go2cpp::debug::CheckResourceOwner;
using go2cpp::debug::kInvalidResourceId;
using go2cpp::debug::LookupResource;
using go2cpp::debug::RegisterResource;
using go2cpp::debug::ResetResourceRegistry;
using go2cpp::debug::ResourceId;
using go2cpp::debug::ResourceInfo;
using go2cpp::debug::ResourceKind;
using go2cpp::debug::ResourceOwnerState;
using go2cpp::debug::ResourceOwnerViolations;
using go2cpp::debug::SetResourceOwner;
using go2cpp::debug::UnregisterResource;

int g_side_effects = 0;
std::uint64_t SideEffect(std::uint64_t v) {
    ++g_side_effects;
    return v;
}

int State(ResourceOwnerState s) { return static_cast<int>(s); }

}  // namespace

int main() {
    ResetResourceRegistry();
    const std::uint64_t base_violations = ResourceOwnerViolations();

    // 1) 注册后 owner 未知；设置后 match；不同 gid 为 mismatch。
    int mutex_object = 0;
    const ResourceId id = RegisterResource(ResourceKind::kMutex, &mutex_object,
                                           "owner_mutex");
    CHECK_EQ(id != kInvalidResourceId, true);
    CHECK_EQ(State(CheckResourceOwner(id, 7)),
             State(ResourceOwnerState::kUnknown));
    SetResourceOwner(id, 7);
    CHECK_EQ(State(CheckResourceOwner(id, 7)),
             State(ResourceOwnerState::kMatch));
    CHECK_EQ(State(CheckResourceOwner(id, 8)),
             State(ResourceOwnerState::kMismatch));

    // 2) 快照字段与 owner 元数据。
    ResourceInfo info;
    CHECK_EQ(LookupResource(id, &info), true);
    CHECK_EQ(info.owner_gid, 7u);
    CHECK_EQ(info.owner_sets, 1u);
    CHECK_EQ(info.owner_ts_ns != 0, true);

    // 3) mismatch 计数；match/unknown 不计数。
    AssertResourceOwner(id, 8);
    CHECK_EQ(ResourceOwnerViolations(), base_violations + 1);
    AssertResourceOwner(id, 7);
    CHECK_EQ(ResourceOwnerViolations(), base_violations + 1);
    AssertResourceOwner(9999999, 7);
    CHECK_EQ(ResourceOwnerViolations(), base_violations + 1);

    // 4) 注销后 owner 回到 unknown；Set 对墓碑/无效 id 是 no-op。
    UnregisterResource(id);
    CHECK_EQ(State(CheckResourceOwner(id, 7)),
             State(ResourceOwnerState::kUnknown));
    SetResourceOwner(id, 3);
    SetResourceOwner(kInvalidResourceId, 3);
    CHECK_EQ(ResourceOwnerViolations(), base_violations + 1);

    // 5) 编译期零开销：OFF 时宏参数不得求值。
    int live_object = 0;
    const ResourceId live = RegisterResource(ResourceKind::kChannel, &live_object,
                                             "owner_channel");
    SetResourceOwner(live, 11);
    g_side_effects = 0;
    GO2CPP_DEBUG_OWNER_ASSERT(live, SideEffect(11));
#if GO2CPP_DEBUG_OWNER_CHECK && GO2CPP_DEBUG_RESOURCES
    CHECK_EQ(g_side_effects, 1);
#else
    CHECK_EQ(g_side_effects, 0);
#endif

    // 6) 并发：每线程自己的资源，断言自己的 owner 不应产生违规。
    constexpr int kThreads = 8;
    constexpr int kPerThread = 500;
    std::vector<std::thread> threads;
    std::vector<int> objects(kThreads, 0);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([t, &objects]() {
            const std::uint64_t gid = 100 + static_cast<std::uint64_t>(t);
            for (int i = 0; i < kPerThread; ++i) {
                const ResourceId rid = RegisterResource(
                    ResourceKind::kRwMutex, &objects[t], "owner_conc");
                SetResourceOwner(rid, gid);
                AssertResourceOwner(rid, gid);
                UnregisterResource(rid);
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    CHECK_EQ(ResourceOwnerViolations(), base_violations + 1);

    std::printf("checks=%d failures=%d owner_check=%d\n", checks, failures,
                GO2CPP_DEBUG_OWNER_CHECK);
    return failures == 0 ? 0 : 1;
}
