/**
 * @file test_error_scope_merge.cpp
 * @brief `ErrorScope::Merge` / `JoinEntries` 的验收：跨线程（Fiber 退化为线程）
 *        显式移交条目、顺序保持、聚合为 JoinError、空输入。
 *
 * @details 这里不启动 Fiber 运行时：`ErrorScope` 在普通线程上退化为
 *          thread_local，正好覆盖「子上下文收集 → 边界上取走 → 父上下文合并」
 *          的传播协议。Fiber 版本由 `test_error_scope.cpp` 的隔离/抽干用例覆盖。
 *
 * 复跑：
 *   g++ -std=c++17 -O2 -pthread -Iinclude tests/error/test_error_scope_merge.cpp \
 *       -o .build-err9/error_scope_merge && ./.build-err9/error_scope_merge
 */

#include "go2cpp/error/error_scope.hpp"

#include <atomic>
#include <chrono>
#include <mutex>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

long g_checks = 0;
long g_failures = 0;

void Check(bool condition, const char* expression, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s (test_error_scope_merge.cpp:%d)\n", expression, line);
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

using go2cpp::error::ErrorCode;
using go2cpp::error::ErrorPtr;
using go2cpp::error::ErrorScope;
using go2cpp::error::NewError;

// 子上下文（4 个线程）各自收集 3 条，TakeAll 后把值交给父上下文合并。
void TestCrossThreadMerge() {
    auto& parent = ErrorScope::Current();
    parent.Clear();
    parent.Add(NewError("parent", ErrorCode::kNotFound), "parent");

    constexpr int kThreads = 4;
    constexpr int kPerThread = 3;
    std::vector<ErrorScope::Entry> collected;
    std::mutex mutex;
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([t, &collected, &mutex] {
            auto& child = ErrorScope::Current();
            child.Clear();
            for (int i = 0; i < kPerThread; ++i) {
                child.Add(NewError("child"), "worker");
            }
            std::vector<ErrorScope::Entry> taken = child.TakeAll();
            std::lock_guard<std::mutex> lock(mutex);
            for (auto& entry : taken) {
                collected.push_back(std::move(entry));
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }
    CHECK(collected.size() == static_cast<std::size_t>(kThreads * kPerThread));
    CHECK(parent.size() == 1);

    parent.Merge(std::move(collected));
    CHECK(parent.size() == 1 + static_cast<std::size_t>(kThreads * kPerThread));

    // 顺序：父条目在前，子条目按线程完成顺序追加（不丢、不重复）。
    const auto entries = parent.TakeAll();
    CHECK(entries.size() == 1 + static_cast<std::size_t>(kThreads * kPerThread));
    CHECK(entries.size() > 0 && entries[0].context == "parent");
    for (std::size_t i = 1; i < entries.size(); ++i) {
        CHECK(entries[i].context == "worker");
    }

    // 聚合：13 条错误 → JoinError，文本 13 行。
    const ErrorPtr joined = ErrorScope::JoinEntries(entries);
    CHECK(joined != nullptr);
    if (joined) {
        std::size_t lines = 1;
        const std::string text = joined->Message();
        for (char ch : text) {
            if (ch == '\n') {
                ++lines;
            }
        }
        CHECK(lines == entries.size());
        CHECK(go2cpp::error::As<go2cpp::error::JoinError>(joined) != nullptr);
    }
}

// 空输入：Merge 空列表不变；JoinEntries 空列表返回空。
void TestEmptyInputs() {
    auto& scope = ErrorScope::Current();
    scope.Clear();
    scope.Add(NewError("only"), "x");
    scope.Merge({});
    CHECK(scope.size() == 1);
    CHECK(ErrorScope::JoinEntries({}) == nullptr);
    CHECK(ErrorScope::JoinEntries(scope.TakeAll()) != nullptr);
    CHECK(scope.empty());
}

// 重复合并保持顺序，且 Merge 不接受空 error 条目。
void TestOrderPreserved() {
    auto& scope = ErrorScope::Current();
    scope.Clear();
    std::vector<ErrorScope::Entry> first;
    first.push_back(ErrorScope::Entry{NewError("a"), "a", std::chrono::system_clock::now()});
    std::vector<ErrorScope::Entry> second;
    second.push_back(ErrorScope::Entry{NewError("b"), "b", std::chrono::system_clock::now()});
    second.push_back(ErrorScope::Entry{nullptr, "null", std::chrono::system_clock::now()});
    scope.Merge(std::move(first));
    scope.Merge(std::move(second));
    const auto entries = scope.TakeAll();
    CHECK(entries.size() == 2);
    CHECK(entries.size() == 2 && entries[0].context == "a" && entries[1].context == "b");
}

} // namespace

int main() {
    TestCrossThreadMerge();
    TestEmptyInputs();
    TestOrderPreserved();
    std::printf("checks=%ld failures=%ld\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
