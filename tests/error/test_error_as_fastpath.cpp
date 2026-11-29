/**
 * @file test_error_as_fastpath.cpp
 * @brief `As<T>` / `Has<T>` / `HasErrorCode` 的快路径基准与正确性（L2 1e6）。
 *
 * 覆盖两类形态：
 *   1. 根命中（最常见）：目标就是起点类型/错误码 → 期望零堆分配、常数时间；
 *   2. 深链尾命中：1000 层 WrappedError，目标在链尾 → 走通用 BFS，仍正确。
 *
 * 复跑：
 *   g++ -std=c++17 -O2 -pthread -Iinclude tests/error/test_error_as_fastpath.cpp \
 *       -o .build-err9/error_as_fastpath && ./.build-err9/error_as_fastpath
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
        std::fprintf(stderr, "[FAIL] %s (test_error_as_fastpath.cpp:%d)\n", expression, line);
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

using go2cpp::error::As;
using go2cpp::error::ErrorCode;
using go2cpp::error::ErrorPtr;
using go2cpp::error::Has;
using go2cpp::error::HasErrorCode;
using go2cpp::error::NewError;
using go2cpp::error::Wrap;
using go2cpp::error::WrappedError;

std::uint64_t NowNs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

// 根命中：1e6 次 As<WrappedError>(root)，每次应零堆分配并立即返回。
void BenchRootHitAs() {
    constexpr int kIterations = 1000000;
    ErrorPtr root = Wrap(NewError("leaf"), "outer");
    const std::uint64_t begin = NowNs();
    long hits = 0;
    for (int i = 0; i < kIterations; ++i) {
        const auto found = As<WrappedError>(root);
        hits += found != nullptr ? 1 : 0;
    }
    const std::uint64_t elapsed = NowNs() - begin;
    CHECK(hits == kIterations);
    std::printf("[as] root-hit As<WrappedError> n=%d ns/op=%.2f\n", kIterations,
                static_cast<double>(elapsed) / kIterations);
}

// 根命中：1e6 次 HasErrorCode(leaf)，起点即目标。
void BenchRootHitCode() {
    constexpr int kIterations = 1000000;
    ErrorPtr leaf = NewError("leaf", ErrorCode::kNotFound);
    const std::uint64_t begin = NowNs();
    long hits = 0;
    for (int i = 0; i < kIterations; ++i) {
        hits += HasErrorCode(leaf, ErrorCode::kNotFound) ? 1 : 0;
    }
    const std::uint64_t elapsed = NowNs() - begin;
    CHECK(hits == kIterations);
    std::printf("[as] root-hit HasErrorCode n=%d ns/op=%.2f\n", kIterations,
                static_cast<double>(elapsed) / kIterations);
}

// 根命中：1e6 次 As<StringError>(leaf)。
void BenchRootHitLeaf() {
    constexpr int kIterations = 1000000;
    ErrorPtr leaf = NewError("leaf");
    const std::uint64_t begin = NowNs();
    long hits = 0;
    for (int i = 0; i < kIterations; ++i) {
        hits += As<go2cpp::error::StringError>(leaf) != nullptr ? 1 : 0;
    }
    const std::uint64_t elapsed = NowNs() - begin;
    CHECK(hits == kIterations);
    std::printf("[as] root-hit As<StringError> n=%d ns/op=%.2f\n", kIterations,
                static_cast<double>(elapsed) / kIterations);
}

// 深链尾命中：1000 层，1e4 次，验证通用路径仍正确（非 1e6，避免超时）。
void BenchDeepTailHit() {
    constexpr int kDepth = 1000;
    constexpr int kIterations = 10000;
    ErrorPtr chain = NewError("leaf", ErrorCode::kNotFound);
    for (int i = 0; i < kDepth; ++i) {
        chain = Wrap(chain, "");
    }
    CHECK(As<go2cpp::error::StringError>(chain) != nullptr);
    CHECK(HasErrorCode(chain, ErrorCode::kNotFound));
    CHECK(!HasErrorCode(chain, ErrorCode::kPermissionDenied));
    const std::uint64_t begin = NowNs();
    long hits = 0;
    for (int i = 0; i < kIterations; ++i) {
        hits += As<go2cpp::error::StringError>(chain) != nullptr ? 1 : 0;
    }
    const std::uint64_t elapsed = NowNs() - begin;
    CHECK(hits == kIterations);
    std::printf("[as] deep-tail As<StringError> depth=%d n=%d ns/op=%.1f\n", kDepth, kIterations,
                static_cast<double>(elapsed) / kIterations);
}

// 嵌套 Join：As/Has 在聚合图上按先序找到第一个匹配。
void TestJoinGraph() {
    ErrorPtr inner = go2cpp::error::Join(
        {NewError("a", ErrorCode::kPermissionDenied), NewError("b", ErrorCode::kNotFound)});
    ErrorPtr root = go2cpp::error::Join({NewError("c"), inner});
    CHECK(As<go2cpp::error::StringError>(root) != nullptr);
    CHECK(HasErrorCode(root, ErrorCode::kPermissionDenied));
    CHECK(HasErrorCode(root, ErrorCode::kNotFound));
    CHECK(!HasErrorCode(root, ErrorCode::kTimeout));
    CHECK(go2cpp::error::ErrorCodeOf(root) == ErrorCode::kWrappedError);
}

} // namespace

int main() {
    TestJoinGraph();
    BenchRootHitAs();
    BenchRootHitCode();
    BenchRootHitLeaf();
    BenchDeepTailHit();
    std::printf("checks=%ld failures=%ld\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
