/**
 * @file test_error_deep_expand.cpp
 * @brief 深链展平/批量展开的回归：`WrappedError::Message()` 不再递归，
 *        `UnwrapAll(0)` 对单链不逐层分配 vector。
 *
 * 复跑：
 *   g++ -std=c++17 -O2 -pthread -Iinclude tests/error/test_error_deep_expand.cpp \
 *       -o .build-err9/error_deep_expand && ./.build-err9/error_deep_expand
 */

#include "go2cpp/error/error.hpp"

#include <chrono>
#include <cstdio>
#include <string>

namespace {

long g_checks = 0;
long g_failures = 0;

void Check(bool condition, const char* expression, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s (test_error_deep_expand.cpp:%d)\n", expression, line);
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

using go2cpp::error::ErrorPtr;
using go2cpp::error::Join;
using go2cpp::error::NewError;
using go2cpp::error::Wrap;

std::uint64_t NowNs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

// 10 万层 WrappedError：Message 完整展平（旧实现每 32 层递归一次）。
void TestHundredThousandWrap() {
    constexpr int kDepth = 100000;
    ErrorPtr chain = NewError("leaf");
    for (int i = 0; i < kDepth; ++i) {
        chain = Wrap(chain, "");
    }
    const std::uint64_t begin = NowNs();
    const std::string text = chain->Message();
    const std::uint64_t elapsed = NowNs() - begin;
    CHECK(text == "leaf");
    std::printf("[expand] wrap-message depth=%d bytes=%zu us=%.2f\n", kDepth, text.size(),
                static_cast<double>(elapsed) / 1000.0);

    const std::uint64_t expand_begin = NowNs();
    const auto all = chain->UnwrapAll(0);
    const std::uint64_t expand_elapsed = NowNs() - expand_begin;
    CHECK(all.size() == static_cast<std::size_t>(kDepth));
    std::printf("[expand] wrap-unwrapall depth=%d nodes=%zu us=%.2f\n", kDepth, all.size(),
                static_cast<double>(expand_elapsed) / 1000.0);
}

// 10 万层嵌套 Join：Message 已迭代（C-26），UnwrapAll(0) 批量展开正确。
void TestHundredThousandJoin() {
    constexpr int kDepth = 100000;
    ErrorPtr chain = NewError("leaf");
    for (int i = 0; i < kDepth; ++i) {
        chain = Join({chain});
    }
    const std::uint64_t begin = NowNs();
    const std::string text = chain->Message();
    const std::uint64_t elapsed = NowNs() - begin;
    CHECK(text == "leaf");
    std::printf("[expand] join-message depth=%d bytes=%zu us=%.2f\n", kDepth, text.size(),
                static_cast<double>(elapsed) / 1000.0);

    const auto all = chain->UnwrapAll(0);
    CHECK(all.size() == static_cast<std::size_t>(kDepth));
    std::printf("[expand] join-unwrapall depth=%d nodes=%zu\n", kDepth, all.size());
}

// 语义回归：每 32 层仍应完整展平（旧实现靠递归，新实现靠迭代），
// 且空消息层不产生多余的 ": "。
void TestMessageSemantics() {
    ErrorPtr chain = NewError("leaf");
    for (int i = 0; i < 100; ++i) {
        chain = Wrap(chain, i == 99 ? "top" : "");
    }
    CHECK(chain->Message() == "top: leaf");

    ErrorPtr two = Wrap(Wrap(NewError("z"), "b"), "a");
    CHECK(two->Message() == "a: b: z");
}

} // namespace

int main() {
    TestMessageSemantics();
    TestHundredThousandWrap();
    TestHundredThousandJoin();
    std::printf("checks=%ld failures=%ld\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
