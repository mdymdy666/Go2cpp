// tests/error/test_error_deep_join.cpp
// 目的（C26）：`JoinError::Message()` 原实现对嵌套 `JoinError` 递归展平，
// 深链（>=10 万层）在 8 MiB 栈上直接段错误。修复后用显式工作表（先序栈）
// 迭代展平，本用例回归三件事：
//   1. 小规模嵌套 Join 的展平顺序 / 空文本跳过 / 与 WrappedError 混排语义不变；
//   2. 10 万层与 100 万层 Join 链的 Message() 不崩，且耗时在预算内；
//   3. UnwrapAll(0) 仍是迭代实现（后代数量正确）。
//
// 纯 header-only，C++17，-Wall -Wextra -Wpedantic -Werror 零警告。
#include "go2cpp/error.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (condition) {
        return;
    }
    std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", file, line, expression);
    ++g_failures;
}

#define CHECK(condition) Check((condition), #condition, __FILE__, __LINE__)

using go2cpp::error::ErrorPtr;
using go2cpp::error::Join;
using go2cpp::error::NewError;
using go2cpp::error::Wrap;

using Clock = std::chrono::steady_clock;

double ElapsedMs(Clock::time_point begin, Clock::time_point end) {
    return std::chrono::duration<double, std::milli>(end - begin).count();
}

// ---------------------------------------------------------------------------
// 1. 展平语义：与修复前递归实现逐字节一致
// ---------------------------------------------------------------------------
void TestFlattenSemantics() {
    // 先序展开，子项以 '\n' 连接。
    CHECK(Join({Join({NewError("a"), NewError("b")}), NewError("c")})->Message() == "a\nb\nc");
    CHECK(Join({NewError("a"), Join({NewError("b"), Join({NewError("c")})})})->Message() ==
          "a\nb\nc");
    // 空文本子项被跳过，不产生多余换行。
    CHECK(Join({Join({NewError("")}), NewError("c")})->Message() == "c");
    CHECK(Join({}) == nullptr);
    CHECK(Join({ErrorPtr{}, ErrorPtr{}}) == nullptr);
    // 与 WrappedError 混排：`": "` 连接语义不受影响。
    const ErrorPtr wrapped = Wrap(Join({NewError("a"), NewError("b")}), "ctx");
    CHECK(wrapped->Message() == "ctx: a\nb");
    CHECK(Join({wrapped, NewError("d")})->Message() == "ctx: a\nb\nd");
    // 类型/错误码语义不变。
    const ErrorPtr joined = Join({NewError("x")});
    CHECK(joined->Code() == go2cpp::error::ErrorCode::kWrappedError);
    CHECK(joined->IsWrapping());
    CHECK(joined->IsA("go2cpp.JoinError"));
}

// ---------------------------------------------------------------------------
// 2. 深链：迭代展平不崩 + 耗时预算 + 全文正确
// ---------------------------------------------------------------------------
void TestDeepJoin(std::size_t depth, const char* label, double budget_ms) {
    ErrorPtr node = NewError("leaf");
    const auto build_begin = Clock::now();
    for (std::size_t i = 0; i < depth; ++i) {
        node = Join({node});
    }
    const auto build_end = Clock::now();

    const std::string text = node->Message();
    const auto message_end = Clock::now();

    const double message_ms = ElapsedMs(build_end, message_end);
    std::printf("deep_join: %s depth=%zu build=%.2fms message=%.2fms bytes=%zu\n", label, depth,
                ElapsedMs(build_begin, build_end), message_ms, text.size());
    std::fflush(stdout);

    CHECK(text == "leaf");
    CHECK(message_ms < budget_ms);

    const std::vector<ErrorPtr> descendants = node->UnwrapAll(0);
    CHECK(descendants.size() == depth);
    node.reset();
}

}  // namespace

int main() {
    TestFlattenSemantics();
    TestDeepJoin(100000, "100k", 5000.0);
    TestDeepJoin(1000000, "1m", 30000.0);

    if (g_failures != 0) {
        std::fprintf(stderr, "error_deep_join: %d failure(s) in %d checks\n", g_failures, g_checks);
        return EXIT_FAILURE;
    }
    std::printf("error_deep_join: all %d checks passed\n", g_checks);
    return EXIT_SUCCESS;
}
