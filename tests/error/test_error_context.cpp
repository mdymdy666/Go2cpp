/**
 * @file test_error_context.cpp
 * @brief `context.hpp` 的验收测试：合并语义、类型穿透、跨线程、深链、Join 组合。
 *
 * 复跑：
 *   g++ -std=c++17 -O2 -pthread -Iinclude tests/error/test_error_context.cpp \
 *       -o .build-err9/error_context_test && ./.build-err9/error_context_test
 *
 * 输出契约：最后一行 `checks=<N> failures=0`；任一断言失败退出码 1。
 */

#include "go2cpp/error/context.hpp"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<int> g_checks{0};
std::atomic<int> g_failures{0};

void CheckImpl(bool condition, const char* expression, int line) {
    g_checks.fetch_add(1, std::memory_order_relaxed);
    if (!condition) {
        g_failures.fetch_add(1, std::memory_order_relaxed);
        std::fprintf(stderr, "[FAIL] %s (test_error_context.cpp:%d)\n", expression, line);
    }
}

#define CHECK(expr) CheckImpl((expr), #expr, __LINE__)

using go2cpp::error::As;
using go2cpp::error::ContextError;
using go2cpp::error::ContextString;
using go2cpp::error::ErrorContext;
using go2cpp::error::ErrorContexts;
using go2cpp::error::ErrorPtr;
using go2cpp::error::HasContext;
using go2cpp::error::Join;
using go2cpp::error::MakeError;
using go2cpp::error::NewError;
using go2cpp::error::WalkErrors;
using go2cpp::error::WithContext;
using go2cpp::error::Wrap;

constexpr go2cpp::error::ErrorCode kNotFound = go2cpp::error::ErrorCode::kNotFound;

// 场景 1：Basic —— 上下文不改变文本/错误码/类型链，只多出结构化键值。
void TestBasic() {
    ErrorPtr leaf = NewError("disk full", kNotFound);
    ErrorPtr annotated = WithContext(leaf, "op", "save");
    CHECK(annotated != nullptr);
    CHECK(annotated->Message() == "disk full");
    CHECK(annotated->Code() == kNotFound);
    CHECK(annotated->TypeName() == "go2cpp.ContextError");
    CHECK(annotated->IsA("go2cpp.ContextError"));
    CHECK(!annotated->IsA("go2cpp.StringError")); // IsA 只看类型链，不穿透
    CHECK(ContextString(annotated) == "op=save");
    CHECK(HasContext(annotated, "op"));
    CHECK(!HasContext(annotated, "missing"));

    // 叶子仍可被图查询找到（As/Has 穿透 ContextError）。
    CHECK(As<go2cpp::error::StringError>(annotated) != nullptr);
    CHECK(ContextString(leaf).empty());
}

// 场景 2：合并 —— 不同 key 合并进一个节点，链深不随上下文条数增长。
void TestMergeDifferentKeys() {
    ErrorPtr leaf = NewError("boom");
    ErrorPtr annotated = WithContext(leaf, "a", "1");
    annotated = WithContext(annotated, "b", "2");
    annotated = WithContext(annotated, "c", "3");
    CHECK(annotated->Message() == "boom");
    CHECK(ContextString(annotated) == "a=1, b=2, c=3");

    // 只有一个 ContextError 节点（否则深链会被上下文撑爆）。
    int context_nodes = 0;
    const auto walk = WalkErrors(annotated, [&context_nodes](const ErrorPtr& node) {
        if (dynamic_cast<const ContextError*>(node.get()) != nullptr) {
            ++context_nodes;
        }
        return go2cpp::error::ErrorVisitResult::kContinue;
    });
    CHECK(walk.ok);
    CHECK(context_nodes == 1);
    CHECK(ErrorContexts(annotated).size() == 3);
}

// 场景 3：同 key 覆盖 —— 后者胜出，且顺序保持在首次出现的位置。
void TestSameKeyOverrides() {
    ErrorPtr annotated = WithContext(NewError("x"), "http.status", "500");
    annotated = WithContext(annotated, "retry", "1");
    annotated = WithContext(annotated, "http.status", "503");
    const auto contexts = ErrorContexts(annotated);
    CHECK(contexts.size() == 2);
    CHECK(contexts.size() == 2 && contexts[0].key == "http.status" && contexts[0].value == "503");
    CHECK(contexts.size() == 2 && contexts[1].key == "retry" && contexts[1].value == "1");
    CHECK(ContextString(annotated) == "http.status=503, retry=1");
}

// 场景 4：跨节点收集 —— Wrap 外层 + ContextError 内层，上下文仍可找到。
void TestAcrossWrapNodes() {
    ErrorPtr inner = WithContext(NewError("e", kNotFound), "file", "/etc/x");
    ErrorPtr outer = Wrap(inner, "load config");
    CHECK(outer->Message() == "load config: e");
    CHECK(ErrorContexts(outer).size() == 1);
    CHECK(ContextString(outer) == "file=/etc/x");
    CHECK(As<go2cpp::error::StringError>(outer) != nullptr);
}

// 场景 5：空输入 —— 空原因返回空，空 key 不建节点且保持同一对象。
void TestEmptyInputs() {
    CHECK(WithContext(nullptr, "k", "v") == nullptr);
    ErrorPtr leaf = NewError("keep");
    ErrorPtr same = WithContext(leaf, "", "v");
    CHECK(same.get() == leaf.get());
    CHECK(ContextString(same).empty());

    // 空 value 合法：键存在、值为空，与「键缺失」不同。
    ErrorPtr empty_value = WithContext(NewError("q"), "flag", "");
    CHECK(HasContext(empty_value, "flag"));
    CHECK(ContextString(empty_value) == "flag=");
}

// 场景 6：UnwrapAll —— level=1 只给直接原因，level=0 给全部后代。
void TestUnwrapAll() {
    ErrorPtr chain = NewError("root");
    chain = Wrap(chain, "mid");
    chain = Wrap(chain, "outer");
    ErrorPtr annotated = WithContext(chain, "k", "v");
    CHECK(annotated->UnwrapAll().size() == 1);
    CHECK(annotated->UnwrapAll(0).size() == 3);
}

// 场景 7：跨线程 —— 不可变 ErrorPtr 可跨线程传递，上下文按值持有。
void TestCrossThread() {
    constexpr int kRounds = 200;
    std::atomic<int> matched{0};
    std::vector<std::thread> workers;
    workers.reserve(4);
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([t, &matched] {
            for (int i = 0; i < kRounds; ++i) {
                ErrorPtr annotated = WithContext(NewError("net"), "worker", std::to_string(t));
                annotated = WithContext(annotated, "iter", std::to_string(i));
                if (annotated->Message() == "net" &&
                    ContextString(annotated) == "worker=" + std::to_string(t) +
                                                   ", iter=" + std::to_string(i)) {
                    matched.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }
    CHECK(matched.load() == 4 * kRounds);
}

// 场景 8：与 Join 组合 —— 多原因各自带上下文，收集不串味。
void TestJoinCombination() {
    ErrorPtr first = WithContext(NewError("a"), "branch", "1");
    ErrorPtr second = WithContext(NewError("b"), "branch", "2");
    ErrorPtr joined = Join({first, second});
    CHECK(joined != nullptr);
    const auto contexts = ErrorContexts(joined);
    CHECK(contexts.size() == 2);
    CHECK(contexts.size() == 2 && contexts[0].value == "1" && contexts[1].value == "2");
    CHECK(joined->Message() == "a\nb");
}

// 场景 9：深链 —— 1 万层 Wrap + 上下文，Message/Contexts 都不爆栈。
void TestDeepChain() {
    constexpr int kDepth = 10000;
    ErrorPtr chain = NewError("leaf");
    for (int i = 0; i < kDepth; ++i) {
        chain = Wrap(chain, "");
    }
    ErrorPtr annotated = WithContext(chain, "depth", std::to_string(kDepth));
    CHECK(annotated->Message() == "leaf");
    CHECK(ContextString(annotated) == "depth=10000");
    CHECK(annotated->UnwrapAll(0).size() == static_cast<std::size_t>(kDepth) + 1);
}

} // namespace

int main() {
    TestBasic();
    TestMergeDifferentKeys();
    TestSameKeyOverrides();
    TestAcrossWrapNodes();
    TestEmptyInputs();
    TestUnwrapAll();
    TestCrossThread();
    TestJoinCombination();
    TestDeepChain();
    std::printf("checks=%d failures=%d\n", g_checks.load(), g_failures.load());
    return g_failures.load() == 0 ? 0 : 1;
}
