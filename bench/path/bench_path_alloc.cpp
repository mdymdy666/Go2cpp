/**
 * @file bench_path_alloc.cpp
 * @brief path 模块分配计数基准：验证 Clean/Join 的「栈缓冲、无中间堆分配」。
 *
 * @details 用法：
 *   g++ -std=c++20 -O2 -Iinclude bench/path/bench_path_alloc.cpp \
 *       src/path/path.cpp -o /tmp/bench_path_alloc && /tmp/bench_path_alloc
 *
 *   基准自带全局 `operator new` 计数，因此每条用例的 allocs 是**整个调用**
 *   （含返回 std::string）的堆分配次数；assert 的期望值对应
 *   「中间缓冲 0 次 + 结果 1 次（或 SSO 0 次）」。
 *
 * @copyright BSD-3-Clause
 */
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <utility>

namespace {

std::atomic<std::size_t> g_allocations{0};

void* CountedAllocate(std::size_t size) {
    void* p = std::malloc(size == 0 ? 1 : size);
    if (p == nullptr) {
        throw std::bad_alloc();
    }
    g_allocations.fetch_add(1, std::memory_order_relaxed);
    return p;
}

}  // namespace

void* operator new(std::size_t size) { return CountedAllocate(size); }
void* operator new[](std::size_t size) { return CountedAllocate(size); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

#include "go2cpp/path/path.hpp"

namespace {

std::size_t g_failures = 0;

std::size_t AllocCount() {
    return g_allocations.load(std::memory_order_relaxed);
}

/// 执行一次调用，返回 {结果, 本次调用的堆分配次数}。
template <typename Fn>
std::pair<std::string, std::size_t> Measure(Fn fn) {
    const std::size_t before = AllocCount();
    std::string result = fn();
    const std::size_t allocs = AllocCount() - before;
    return {std::move(result), allocs};
}

void Check(const char* name, const std::string& actual,
           std::string_view expected, std::size_t allocs,
           std::size_t expected_allocs) {
    const bool value_ok = actual == expected;
    const bool alloc_ok = allocs == expected_allocs;
    if (!value_ok || !alloc_ok) {
        ++g_failures;
        std::printf(
            "[alloc] FAIL %-24s value=%s allocs=%zu (expect %zu) actual=[%s]\n",
            name, value_ok ? "ok" : "bad", allocs, expected_allocs,
            actual.c_str());
        return;
    }
    std::printf("[alloc] %-29s allocs=%zu len=%zu ok\n", name, allocs,
                actual.size());
}

}  // namespace

int main() {
    using go2cpp::path::Clean;
    using go2cpp::path::Join;

    std::printf("=== path allocation bench (operator new counter) ===\n");

    // 短结果：SSO，零堆分配。
    {
        auto [out, allocs] = Measure([] { return Join("a", "b", "c"); });
        Check("join-short-sso", out, "a/b/c", allocs, 0);
    }

    // 长结果：拼接缓冲走栈 + Clean 输入已规范不物化 + 结果 1 次。
    {
        auto [out, allocs] =
            Measure([] { return Join("src/path/module", "file.cpp"); });
        Check("join-long-normalized", out, "src/path/module/file.cpp", allocs, 1);
    }

    // 长结果且需要 Clean：连接缓冲 + Clean 中间层都走栈，只剩结果 1 次。
    {
        auto [out, allocs] =
            Measure([] { return Join("aaaaaaaaaa//bbbb", "../cccccccccc"); });
        Check("join-long-needs-clean", out, "aaaaaaaaaa/cccccccccc", allocs, 1);
    }

    // Clean 输入需要改写且结果 >15：旧实现「整串物化 + 结果」=2，新实现 1。
    {
        auto [out, allocs] = Measure(
            [] { return Clean("aaaaaaaaaa//bbbbbbbbbb/../cccccccccc"); });
        Check("clean-changed-long", out, "aaaaaaaaaa/cccccccccc", allocs, 1);
    }

    // Clean 输入已规范且结果 >15：结果本身必须分配 1 次（无法避免）。
    {
        auto [out, allocs] = Measure(
            [] { return Clean("aaaaaaaaaa/bbbbbbbbbb/cccccccccc"); });
        Check("clean-normalized-long", out, "aaaaaaaaaa/bbbbbbbbbb/cccccccccc",
              allocs, 1);
    }

    // 回溯路径专门覆盖 LazyBuffer::Index 的未物化分支（历史 bug 点）。
    {
        auto [out, allocs] =
            Measure([] { return Clean("a/b/c/../../d//./e"); });
        Check("clean-backtrack-sso", out, "a/d/e", allocs, 0);
    }

    // UTF-8 字节按原样保留（不能被缓冲物化截断）；17B 结果超过 SSO → 1 次。
    {
        auto [out, allocs] =
            Measure([] { return Clean("目录/文件.txt/../日志.log"); });
        Check("clean-utf8-backtrack", out, "目录/日志.log", allocs, 1);
    }

    // 首次物化发生在 512B 之后：栈溢出到堆，仍只 1 个中间 buffer + 结果。
    // 输入/期望在 Measure 外构造，避免把输入拼接的分配算进来。
    {
        const std::string prefix(600, 'a');
        const std::string spill_input = prefix + "//b";
        auto [out, allocs] = Measure([&spill_input] { return Clean(spill_input); });
        Check("clean-spill-600", out, prefix + "/b", allocs, 2);
    }

    // 堆缓冲上的 `..` 回溯：写指针落在堆中间时必须覆盖写而不是 append。
    {
        const std::string prefix(600, 'a');
        const std::string rewind_input = prefix + "/bbbb/../c";
        auto [out, allocs] =
            Measure([&rewind_input] { return Clean(rewind_input); });
        Check("clean-heap-rewind", out, prefix + "/c", allocs, 2);
    }

    std::printf("[alloc] %s failures=%zu\n",
                g_failures == 0 ? "all checks passed" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
