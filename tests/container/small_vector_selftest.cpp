// small_vector 冒烟自检：正确性 + SSO 零分配 + 大规模 + 非平凡类型。
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <vector>

#include "go2cpp/container/small_vector.hpp"

namespace {
int g_fail = 0;
std::size_t g_allocs = 0;

void Check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_fail;
    }
}
}  // namespace

void* operator new(std::size_t n) {
    ++g_allocs;
    void* p = std::malloc(n == 0 ? 1 : n);
    if (p == nullptr) {
        throw std::bad_alloc();
    }
    return p;
}
void* operator new[](std::size_t n) { return operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

int main() {
    using go2cpp::container::small_vector;

    // 1) 内联态：8 个元素零堆分配。
    small_vector<int, 8> v;
    Check(v.empty() && v.capacity() == 8 && !v.using_heap(), "inline init");
    const std::size_t before = g_allocs;
    for (int i = 0; i < 8; ++i) {
        v.push_back(i);
    }
    const std::size_t after = g_allocs;
    Check(after == before, "zero heap alloc within N");
    Check(v.size() == 8 && v.back() == 7 && v[0] == 0, "inline values");
    Check(!v.using_heap(), "still inline");

    // 2) 第 9 个元素溢出到堆。
    v.push_back(8);
    Check(v.size() == 9 && v.using_heap(), "overflow to heap");
    Check(v.capacity() >= 16, "grow doubled");

    // 3) 大规模增长 + 值校验。
    small_vector<int, 8> big;
    for (int i = 0; i < 100000; ++i) {
        big.push_back(i);
    }
    Check(big.size() == 100000, "big size");
    bool ok = true;
    for (int i = 0; i < 100000; ++i) {
        ok = ok && (big[static_cast<std::size_t>(i)] == i);
    }
    Check(ok, "big values");

    // 4) shrink_to_fit 回内联。
    big.shrink_to_fit();
    Check(big.size() == 100000 && big.capacity() == 100000, "shrink heap");
    small_vector<int, 8> shrink_test;
    for (int i = 0; i < 100; ++i) {
        shrink_test.push_back(i);
    }
    shrink_test.shrink_to_fit();
    Check(shrink_test.using_heap() && shrink_test.size() == 100, "shrink to size");

    small_vector<int, 8> inline_test;
    for (int i = 0; i < 5; ++i) {
        inline_test.push_back(i);
    }
    inline_test.shrink_to_fit();
    Check(!inline_test.using_heap() && inline_test.capacity() == 8, "shrink to inline");
    Check(inline_test[4] == 4 && inline_test.size() == 5, "shrink keeps values");

    // 5) 拷贝 / 移动。
    small_vector<int, 8> copy_test;
    for (int i = 0; i < 20; ++i) {
        copy_test.push_back(i);
    }
    auto copied = copy_test;
    Check(copied.size() == 20 && copied[19] == 19, "copy");
    auto moved = std::move(copied);
    Check(moved.size() == 20 && copied.empty(), "move");

    // 6) 非平凡类型（析构/迁移；ASan 会抓泄漏与 UAF）。
    small_vector<std::string, 4> names;
    names.emplace_back("alice");
    names.push_back(std::string("bob"));
    names.emplace_back(3, 'x');
    Check(names.size() == 3 && names[0] == "alice" && names[1] == "bob", "strings");
    names.pop_back();
    names.shrink_to_fit();
    Check(names.size() == 2 && names.back() == "bob", "strings after pop");

    // 7) 与 std::vector 对拍（固定种子 push/pop 序列）。
    std::vector<int> ref;
    small_vector<int, 8> fm;
    unsigned seed = 20261129U;
    auto rnd = [&seed]() {
        seed = seed * 1664525U + 1013904223U;
        return seed;
    };
    for (int step = 0; step < 200000; ++step) {
        if (rnd() % 3U != 0U || ref.empty()) {
            const int value = static_cast<int>(rnd() % 1000U);
            ref.push_back(value);
            fm.push_back(value);
        } else {
            ref.pop_back();
            fm.pop_back();
        }
    }
    Check(fm.size() == ref.size(), "model size");
    bool same = true;
    for (std::size_t i = 0; i < ref.size(); ++i) {
        same = same && (fm[i] == ref[i]);
    }
    Check(same, "model values");

    if (g_fail == 0) {
        std::printf("[small_vector-selftest] checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "[small_vector-selftest] failures=%d\n", g_fail);
    return 1;
}
