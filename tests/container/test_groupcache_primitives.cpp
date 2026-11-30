/**
 * @file test_groupcache_primitives.cpp
 * @brief groupcache 前置组件测试：singleflight + consistent hash。
 *
 * @details 覆盖：
 *   - singleflight：单 key 合并（100 并发，fn 执行 1 次、shared=99）、不同 key
 *     各自执行、异常广播给全部等待者且之后可重试、void 返回、Forget/Size；
 *   - consistent hash：空环、3 节点 1000 key 分布、Add 幂等、删除/新增节点
 *     的迁移比例与落点；
 *   - 压测：singleflight 1e5 次 Do、consistent hash 1e6 次 Get（ns/op）。
 *
 * 构建与运行：`tests/container/build_and_run_gc_primitives.sh`。
 */
#include "go2cpp/concurrency/singleflight.hpp"
#include "go2cpp/container/consistent_hash.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

std::atomic<int> g_failures{0};

void Check(bool condition, const char* expression, const char* file, int line) {
    if (condition) {
        return;
    }
    g_failures.fetch_add(1, std::memory_order_relaxed);
    std::fprintf(stderr, "%s:%d: gc-primitives check failed: %s\n", file, line,
                 expression);
}

void Require(bool condition, const char* expression, const char* file, int line) {
    if (condition) {
        return;
    }
    std::fprintf(stderr, "%s:%d: gc-primitives REQUIRE failed: %s\n", file, line,
                 expression);
    std::fflush(stderr);
    std::abort();
}

#define GC_CHECK(expression) \
    ::Check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

#define GC_REQUIRE(expression) \
    ::Require(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

using Clock = std::chrono::steady_clock;

double NsPerOp(Clock::time_point start, std::size_t operations) {
    const double ns =
        std::chrono::duration<double, std::nano>(Clock::now() - start).count();
    return ns / static_cast<double>(operations);
}

using go2cpp::concurrency::Group;
using go2cpp::container::Map;

/**
 * @brief D4 异常注入：前 `budget` 次调用正常哈希，之后抛 `std::bad_alloc`。
 * @details `budget` 为负表示不抛。用共享计数让测试在 `Add` 铺第 4 个虚拟
 *          节点时精确失败——此时 `m_nodes.insert` 已成功、环上已有 3 个该
 *          节点的虚拟节点，正好覆盖「节点已登记但环未铺完」的回滚分支。
 */
struct ThrowingHash {
    std::shared_ptr<int> budget;  ///< 剩余成功次数；<0 表示关闭注入

    std::uint32_t operator()(std::string_view data) const {
        if (*budget >= 0) {
            if (*budget == 0) {
                throw std::bad_alloc();
            }
            --*budget;
        }
        return go2cpp::hash::Crc32::ChecksumIEEE(go2cpp::hash::AsBytes(data));
    }
};

// ---------------------------------------------------------------------------
// singleflight
// ---------------------------------------------------------------------------

void TestSingleflightBasics() {
    Group group;
    int calls = 0;
    int value = 0;

    const auto [result, shared, error] =
        group.Do("answer", [&calls, &value]() {
            ++calls;
            value = 42;
            return value;
        });
    GC_CHECK(!shared);
    GC_CHECK(error == nullptr);
    GC_CHECK(result.HasValue());
    GC_CHECK(result.Get<int>() == 42);
    GC_CHECK(calls == 1);
    GC_CHECK(value == 42);
    GC_CHECK(group.Size() == 0);

    // void 返回：结果为空、无错误、fn 确实执行。
    bool ran = false;
    const auto [void_result, void_shared, void_error] =
        group.Do("void", [&ran] { ran = true; });
    GC_CHECK(!void_shared);
    GC_CHECK(void_error == nullptr);
    GC_CHECK(!void_result.HasValue());
    GC_CHECK(ran);
    GC_CHECK(group.Size() == 0);
}

void TestSingleflightCoalesce() {
    constexpr int kThreads = 100;
    Group group;

    std::atomic<int> fn_calls{0};
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::atomic<int> shared_count{0};
    std::atomic<int> wrong_results{0};
    std::vector<int> results(kThreads, 0);
    std::vector<go2cpp::error::ErrorPtr> errors(kThreads);
    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int i = 0; i < kThreads; ++i) {
        threads.emplace_back([&, i] {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            const auto [result, shared, error] = group.Do("hot-key", [&]() {
                fn_calls.fetch_add(1, std::memory_order_relaxed);
                // 留出足够窗口，让其余线程都进入本 key 的等待队列。
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                return 42;
            });
            errors[i] = error;
            if (shared) {
                shared_count.fetch_add(1, std::memory_order_relaxed);
            }
            results[i] = result.HasValue() ? result.Get<int>() : -1;
            if (results[i] != 42) {
                wrong_results.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    while (ready.load(std::memory_order_acquire) < kThreads) {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);
    for (auto& thread : threads) {
        thread.join();
    }

    const int calls = fn_calls.load(std::memory_order_relaxed);
    const int merged = shared_count.load(std::memory_order_relaxed);
    std::printf(
        "[gc-primitives] singleflight 100 threads same key: fn_calls=%d "
        "shared=%d wrong_results=%d\n",
        calls, merged, wrong_results.load(std::memory_order_relaxed));
    GC_CHECK(calls == 1);
    GC_CHECK(merged == kThreads - 1);
    GC_CHECK(wrong_results.load(std::memory_order_relaxed) == 0);
    for (const auto& error : errors) {
        GC_CHECK(error == nullptr);
    }
    GC_CHECK(group.Size() == 0);
}

void TestSingleflightDistinctKeys() {
    constexpr int kThreads = 8;
    Group group;
    std::atomic<int> fn_calls{0};
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::vector<int> results(kThreads, -1);
    std::vector<char> shared_flags(kThreads, 0);
    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int i = 0; i < kThreads; ++i) {
        threads.emplace_back([&, i] {
            const std::string key = "key-" + std::to_string(i);
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            const auto [result, shared, error] = group.Do(key, [&]() {
                fn_calls.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                return i;
            });
            GC_CHECK(error == nullptr);
            results[i] = result.HasValue() ? result.Get<int>() : -1;
            shared_flags[i] = shared ? 1 : 0;
        });
    }
    while (ready.load(std::memory_order_acquire) < kThreads) {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);
    for (auto& thread : threads) {
        thread.join();
    }

    std::printf("[gc-primitives] singleflight distinct keys: fn_calls=%d\n",
                fn_calls.load(std::memory_order_relaxed));
    GC_CHECK(fn_calls.load(std::memory_order_relaxed) == kThreads);
    for (int i = 0; i < kThreads; ++i) {
        GC_CHECK(results[i] == i);
        GC_CHECK(shared_flags[i] == 0);
    }
    GC_CHECK(group.Size() == 0);
}

void TestSingleflightException() {
    constexpr int kThreads = 32;
    Group group;
    std::atomic<int> fn_calls{0};
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::atomic<int> with_error{0};
    std::atomic<int> with_result{0};
    std::atomic<int> bad_message{0};
    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int i = 0; i < kThreads; ++i) {
        threads.emplace_back([&] {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            const auto [result, shared, error] = group.Do("boom-key", [&]() -> int {
                fn_calls.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                throw std::runtime_error("boom");
            });
            if (error != nullptr) {
                with_error.fetch_add(1, std::memory_order_relaxed);
                if (error->Message().find("boom") == std::string::npos) {
                    bad_message.fetch_add(1, std::memory_order_relaxed);
                }
            }
            if (result.HasValue()) {
                with_result.fetch_add(1, std::memory_order_relaxed);
            }
            (void)shared;
        });
    }
    while (ready.load(std::memory_order_acquire) < kThreads) {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);
    for (auto& thread : threads) {
        thread.join();
    }

    std::printf(
        "[gc-primitives] singleflight exception: fn_calls=%d with_error=%d\n",
        fn_calls.load(std::memory_order_relaxed),
        with_error.load(std::memory_order_relaxed));
    GC_CHECK(fn_calls.load(std::memory_order_relaxed) == 1);
    GC_CHECK(with_error.load(std::memory_order_relaxed) == kThreads);
    GC_CHECK(with_result.load(std::memory_order_relaxed) == 0);
    GC_CHECK(bad_message.load(std::memory_order_relaxed) == 0);
    GC_CHECK(group.Size() == 0);

    // 错误不缓存：同一个 key 可以再次执行并成功。
    const auto [result, shared, error] =
        group.Do("boom-key", [&fn_calls]() {
            fn_calls.fetch_add(1, std::memory_order_relaxed);
            return 7;
        });
    GC_CHECK(error == nullptr);
    GC_CHECK(!shared);
    GC_CHECK(result.HasValue() && result.Get<int>() == 7);
    GC_CHECK(fn_calls.load(std::memory_order_relaxed) == 2);
    GC_CHECK(group.Size() == 0);
}

void TestSingleflightForget() {
    Group group;
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    std::thread worker([&] {
        const auto [result, shared, error] = group.Do("forget-me", [&] {
            entered.store(true, std::memory_order_release);
            while (!release.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            return 1;
        });
        GC_CHECK(error == nullptr);
        GC_CHECK(!shared);
        GC_CHECK(result.Get<int>() == 1);
    });
    while (!entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    GC_CHECK(group.Size() == 1);
    group.Forget("forget-me");
    GC_CHECK(group.Size() == 0);
    release.store(true, std::memory_order_release);
    worker.join();
    GC_CHECK(group.Size() == 0);
}

// ---------------------------------------------------------------------------
// consistent hash
// ---------------------------------------------------------------------------

/**
 * @brief Map 的拷贝/移动语义：拷贝被删除，Clone 与移动后仍可用。
 * @details P1（默认拷贝后 `Get` 读悬垂内存，报告定位 `consistent_hash.hpp:140`）
 *          的回归测试：编译期确认拷贝构造/赋值被删除，运行期确认 `Clone()` 的
 *          副本在源析构后仍可安全查询、移动后的目标对象完全可用。
 */
void TestConsistentHashCopyMoveSemantics() {
    static_assert(!std::is_copy_constructible_v<Map>,
                  "Map 拷贝构造必须被删除（默认拷贝会让 Get 悬垂）");
    static_assert(!std::is_copy_assignable_v<Map>, "Map 拷贝赋值必须被删除");
    static_assert(std::is_move_constructible_v<Map>, "Map 必须可移动构造");
    static_assert(std::is_move_assignable_v<Map>, "Map 必须可移动赋值");
    static_assert(std::is_nothrow_move_constructible_v<Map>,
                  "移动构造不应抛异常");
    static_assert(std::is_nothrow_move_assignable_v<Map>, "移动赋值不应抛异常");

    // Clone 的副本在源析构后仍可查询（旧默认拷贝在这里是 heap-use-after-free）。
    std::string expected;
    Map clone = [&expected]() {
        Map source(10);
        source.Add({"alpha", "beta", "gamma"});
        expected = source.Get("user:42");
        return source.Clone();
    }();
    GC_REQUIRE(!expected.empty());
    GC_CHECK(clone.Size() == 30);
    GC_CHECK(clone.Get("user:42") == expected);

    // 副本与源相互独立：给第二份副本加节点，不影响第一份。
    Map second = clone.Clone();
    second.Add({"delta"});
    GC_CHECK(second.Size() == 40);
    GC_CHECK(clone.Size() == 30);
    GC_CHECK(clone.Get("user:42") == expected);
    GC_CHECK(second.Get("user:42") == expected);

    // 移动构造：目标接管内容；被移动对象可重新赋值并继续使用。
    Map moved(std::move(clone));
    GC_CHECK(moved.Size() == 30);
    GC_CHECK(moved.Get("user:42") == expected);
    clone = Map(2);
    GC_CHECK(clone.Size() == 0);
    GC_CHECK(clone.Get("anything").empty());

    // 移动赋值：覆盖目标原有环，目标随后可正常查询。
    Map target(3);
    target.Add({"z"});
    target = std::move(moved);
    GC_CHECK(target.Size() == 30);
    GC_CHECK(target.Get("user:42") == expected);

    // 空环的 Clone / 移动。
    Map empty;
    Map empty_clone = empty.Clone();
    GC_CHECK(empty_clone.Size() == 0);
    GC_CHECK(empty_clone.Get("anything").empty());
    Map empty_moved(std::move(empty_clone));
    GC_CHECK(empty_moved.Size() == 0);
}

/**
 * @brief D4 回归：`Add` 铺虚拟节点中途抛 `bad_alloc` 时整体回滚。
 * @details 旧实现在 `m_nodes.insert` 成功后直接 `m_ring.push_back`；push/哈希
 *          抛出时该名字已登记，后续 `Add` 因幂等跳过 → 节点永久缺席环。
 *          修复后异常时环尺寸回到调用前、真实节点注销，重试可成功铺满。
 */
void TestConsistentHashAddExceptionSafety() {
    auto budget = std::make_shared<int>(-1);
    Map map(10, ThrowingHash{budget});
    map.Add({"alpha"});
    GC_REQUIRE(map.Size() == 10);
    const std::string before = map.Get("user:42");
    GC_REQUIRE(!before.empty());

    // 允许 3 次哈希（replica 0..2），第 4 次抛 bad_alloc：m_nodes 已插入
    // "beta"，环上已有 3 个 beta 虚拟节点。
    *budget = 3;
    bool threw = false;
    try {
        map.Add({"beta"});
    } catch (const std::bad_alloc&) {
        threw = true;
    }
    *budget = -1;  // Get 也走同一个哈希，先关闭注入再查询
    GC_CHECK(threw);
    GC_CHECK(map.Size() == 10);            // 已 push 的 3 个虚拟节点被回滚
    GC_CHECK(map.Get("user:42") == before);  // 查询结果不受影响

    // 关闭注入后重试：若 m_nodes 未注销，幂等分支会跳过 beta，Size 仍为 10。
    map.Add({"beta"});
    GC_CHECK(map.Size() == 20);
    const std::string owner = map.Get("user:42");
    GC_CHECK(owner == "alpha" || owner == "beta");

    // 环仍自洽：连续查询/再加节点都不崩。
    map.Add({"gamma"});
    GC_CHECK(map.Size() == 30);
    GC_CHECK(!map.Get("user:42").empty());
}

/**
 * @brief D10 边界：replicas 的最小合法值 1（0 由构造函数 assert 拦截）。
 */
void TestConsistentHashReplicasBoundary() {
    Map map(1);
    map.Add({"alpha", "beta"});
    GC_CHECK(map.Size() == 2);
    const std::string owner = map.Get("user:42");
    GC_CHECK(owner == "alpha" || owner == "beta");
}

void TestConsistentHashBasics() {
    Map empty;
    GC_CHECK(empty.Size() == 0);
    GC_CHECK(empty.Get("anything").empty());

    Map map(50);
    map.Add({"node-a", "node-b", "node-c"});
    GC_REQUIRE(map.Size() == 150);
    const std::string owner = map.Get("user:42");
    GC_CHECK(owner == "node-a" || owner == "node-b" || owner == "node-c");

    // Add 幂等：重复加入已有节点不改变环。
    const std::size_t before = map.Size();
    const std::string before_owner = map.Get("user:42");
    map.Add({"node-a", "node-b", "node-c"});
    GC_CHECK(map.Size() == before);
    GC_CHECK(map.Get("user:42") == before_owner);

    // 自定义 hash：全部 key 都落到同一个虚拟节点的后继上（仍应返回已加入节点）。
    Map identity(3, [](std::string_view data) {
        return static_cast<std::uint32_t>(data.size());
    });
    identity.Add({"x", "y"});
    GC_CHECK(identity.Get("abc") == "x" || identity.Get("abc") == "y");
}

void TestConsistentHashDistribution() {
    constexpr int kKeys = 1000;
    Map map(50);
    map.Add({"node-a", "node-b", "node-c"});

    std::vector<std::string> keys;
    keys.reserve(kKeys);
    int counts[3] = {0, 0, 0};
    const char* names[3] = {"node-a", "node-b", "node-c"};
    for (int i = 0; i < kKeys; ++i) {
        keys.push_back("key-" + std::to_string(i));
        const std::string owner = map.Get(keys.back());
        int index = -1;
        for (int n = 0; n < 3; ++n) {
            if (owner == names[n]) {
                index = n;
            }
        }
        GC_CHECK(index >= 0);
        if (index >= 0) {
            ++counts[index];
        }
    }
    std::printf(
        "[gc-primitives] consistent hash distribution (3 nodes, 1000 keys): "
        "a=%d b=%d c=%d\n",
        counts[0], counts[1], counts[2]);
    for (int n = 0; n < 3; ++n) {
        GC_CHECK(counts[n] >= 200);
        GC_CHECK(counts[n] <= 600);
    }
}

void TestConsistentHashMigration() {
    constexpr int kKeys = 1000;
    Map with_three(50);
    with_three.Add({"node-a", "node-b", "node-c"});
    Map with_two(50);
    with_two.Add({"node-a", "node-b"});
    Map with_four(50);
    with_four.Add({"node-a", "node-b", "node-c", "node-d"});

    int removed_moved = 0;
    int removed_wrong_target = 0;
    int removed_untouched_changed = 0;
    int added_moved = 0;
    int added_wrong_target = 0;
    int added_untouched_changed = 0;

    for (int i = 0; i < kKeys; ++i) {
        const std::string key = "key-" + std::to_string(i);
        const std::string owner3 = with_three.Get(key);
        const std::string owner2 = with_two.Get(key);
        const std::string owner4 = with_four.Get(key);

        if (owner2 != owner3) {
            ++removed_moved;
            if (owner2 == "node-c" || (owner2 != "node-a" && owner2 != "node-b")) {
                ++removed_wrong_target;
            }
            if (owner3 != "node-c") {
                ++removed_untouched_changed;
            }
        } else if (owner3 == "node-c") {
            // 删除 node-c 后，原本属于它的 key 必须迁移。
            ++removed_untouched_changed;
        }

        if (owner4 != owner3) {
            ++added_moved;
            if (owner4 != "node-d") {
                ++added_wrong_target;
            }
            if (owner3 == "node-d") {
                ++added_untouched_changed;
            }
        }
    }

    std::printf(
        "[gc-primitives] consistent hash migration: remove=%d/1000 "
        "(wrong_target=%d untouched_changed=%d), add=%d/1000 "
        "(wrong_target=%d untouched_changed=%d)\n",
        removed_moved, removed_wrong_target, removed_untouched_changed,
        added_moved, added_wrong_target, added_untouched_changed);
    // 删掉一个 3 节点中的节点：约 1/3 迁移，且只影响原本属于它的 key。
    GC_CHECK(removed_moved >= 100);
    GC_CHECK(removed_moved <= 600);
    GC_CHECK(removed_wrong_target == 0);
    GC_CHECK(removed_untouched_changed == 0);
    // 新增一个第 4 节点：约 1/4 迁移，且迁移的 key 全部落到新节点。
    GC_CHECK(added_moved >= 100);
    GC_CHECK(added_moved <= 600);
    GC_CHECK(added_wrong_target == 0);
    GC_CHECK(added_untouched_changed == 0);
}

// ---------------------------------------------------------------------------
// 压测
// ---------------------------------------------------------------------------

void BenchmarkSingleflight() {
    constexpr std::size_t kOps = 100000;
    Group group;
    std::size_t sink = 0;
    const auto start = Clock::now();
    for (std::size_t i = 0; i < kOps; ++i) {
        const auto [result, shared, error] =
            group.Do("hot-key", []() { return 1; });
        (void)shared;
        (void)error;
        sink += static_cast<std::size_t>(result.Get<int>());
    }
    const double ns = NsPerOp(start, kOps);
    std::printf(
        "[bench] singleflight Do x%zu (hot key, single thread): %.1f ns/op "
        "(sink=%zu)\n",
        kOps, ns, sink);
    GC_CHECK(sink == kOps);
}

void BenchmarkConsistentHash() {
    constexpr std::size_t kOps = 1000000;
    constexpr std::size_t kKeys = 1000;
    Map map(50);
    map.Add({"node-a", "node-b", "node-c"});
    std::vector<std::string> keys;
    keys.reserve(kKeys);
    for (std::size_t i = 0; i < kKeys; ++i) {
        keys.push_back("key-" + std::to_string(i));
    }

    std::size_t sink = 0;
    const auto start = Clock::now();
    for (std::size_t i = 0; i < kOps; ++i) {
        sink += map.Get(keys[i % kKeys]).size();
    }
    const double ns = NsPerOp(start, kOps);
    std::printf(
        "[bench] consistenthash Get x%zu (3 nodes, 1000 keys): %.1f ns/op "
        "(sink=%zu)\n",
        kOps, ns, sink);
    GC_CHECK(sink > 0);
}

}  // namespace

int main() {
    std::printf("[gc-primitives] === groupcache primitives tests ===\n");
    std::fflush(stdout);

    TestSingleflightBasics();
    TestSingleflightCoalesce();
    TestSingleflightDistinctKeys();
    TestSingleflightException();
    TestSingleflightForget();
    TestConsistentHashBasics();
    TestConsistentHashCopyMoveSemantics();
    TestConsistentHashAddExceptionSafety();
    TestConsistentHashReplicasBoundary();
    TestConsistentHashDistribution();
    TestConsistentHashMigration();
    BenchmarkSingleflight();
    BenchmarkConsistentHash();

    const int failures = g_failures.load(std::memory_order_relaxed);
    if (failures != 0) {
        std::fprintf(stderr, "[gc-primitives] failures=%d\n", failures);
        return 1;
    }
    std::printf("[gc-primitives] all checks passed\n");
    return 0;
}
