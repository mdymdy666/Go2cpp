/**
 * @file test_kinline.cpp
 * @brief `KInline` 系列容器的独立测试：语义对拍、零分配、STL 算法/适配器。
 *
 * @details 测试方式：
 *   - **语义对拍**：每个容器与对应 STL 容器执行同一串操作（固定种子随机 +
 *     边界序列），逐步/最终用 `std::equal` 或内容比较确认一致；
 *   - **零分配**：本 TU 替换全局 `operator new/new[]` 并计数；在「元素数 ≤ N」
 *     的操作区间内断言计数不增长；
 *   - **STL 算法适配**：把容器迭代器直接喂给 `std::sort/stable_sort/reverse/
 *     rotate/find/count/accumulate/for_each/copy/transform/lower_bound/...`，
 *     并与 std 容器结果逐项对比；
 *   - **容器适配器**：`std::stack`/`std::queue` 直接以 `KInlineDeque` 为底层；
 *     `std::priority_queue` 尝试以已有 `go2cpp::KInlineVector` 为底层（若缺
 *     `reference/const_reference` 等成员类型，打印缺口并用补 typedef 的适配器
 *     验证算法逻辑）。
 *
 *   本文件自带 `main`，由 `go2cpp_kinline_test` 目标单独编译运行。
 */
#include "go2cpp/container/k_inline_deque.hpp"
#include "go2cpp/container/k_inline_list.hpp"
#include "go2cpp/container/k_inline_map.hpp"
#include "go2cpp/container/k_inline_queue.hpp"
#include "go2cpp/container/k_inline_set.hpp"
#include "go2cpp/container/k_inline_stack.hpp"
#include "go2cpp/container/k_inline_string.hpp"
#include "go2cpp/container/k_inline_unordered_map.hpp"
#include "go2cpp/container/k_inline_unordered_set.hpp"
#include "go2cpp/tools/k_inline_vector.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <list>
#include <new>
#include <numeric>
#include <queue>
#include <random>
#include <sstream>
#include <stack>
#include <string>
#include <type_traits>
#include <utility>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// 全局分配计数：替换可替换的全局 operator new/new[]。
// 测试只在「无其它分配源」的区间内取快照，因此计数差就是容器自身的分配数。
// ---------------------------------------------------------------------------
std::size_t g_allocations = 0;
std::size_t g_live_allocations = 0;
#if defined(GO2CPP_KINLINE_TEST_ALLOC_INJECTION) && GO2CPP_KINLINE_TEST_ALLOC_INJECTION
// 分配失败注入状态：g_fail_after=0 表示关闭；生产目标不编译钩子。
std::size_t g_fail_after = 0;
std::size_t g_injected_allocations = 0;
#endif

void* AllocateRaw(std::size_t size) {
    ++g_allocations;
    ++g_live_allocations;
    void* pointer = std::malloc(size == 0 ? 1 : size);
    if (pointer == nullptr) {
        --g_live_allocations;
        throw std::bad_alloc();
    }
    return pointer;
}

}  // namespace

void* operator new(std::size_t size) { return AllocateRaw(size); }
void* operator new[](std::size_t size) { return AllocateRaw(size); }
void operator delete(void* pointer) noexcept {
    if (pointer != nullptr) {
        --g_live_allocations;
    }
    std::free(pointer);
}
void operator delete[](void* pointer) noexcept {
    if (pointer != nullptr) {
        --g_live_allocations;
    }
    std::free(pointer);
}
void operator delete(void* pointer, std::size_t) noexcept {
    if (pointer != nullptr) {
        --g_live_allocations;
    }
    std::free(pointer);
}
void operator delete[](void* pointer, std::size_t) noexcept {
    if (pointer != nullptr) {
        --g_live_allocations;
    }
    std::free(pointer);
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return AllocateRaw(size);
    } catch (...) {
        return nullptr;
    }
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return AllocateRaw(size);
    } catch (...) {
        return nullptr;
    }
}
void operator delete(void* pointer, const std::nothrow_t&) noexcept {
    if (pointer != nullptr) {
        --g_live_allocations;
    }
    std::free(pointer);
}
void operator delete[](void* pointer, const std::nothrow_t&) noexcept {
    if (pointer != nullptr) {
        --g_live_allocations;
    }
    std::free(pointer);
}

#if defined(GO2CPP_KINLINE_TEST_ALLOC_INJECTION) && GO2CPP_KINLINE_TEST_ALLOC_INJECTION
namespace {

/// @brief 从下一次容器分配起计数，第 fail_after 次抛 std::bad_alloc。
void ArmAllocationFailure(std::size_t fail_after) {
    g_injected_allocations = 0;
    g_fail_after = fail_after;
}

void DisarmAllocationFailure() {
    g_fail_after = 0;
    g_injected_allocations = 0;
}

}  // namespace

namespace go2cpp::container::kinline_test_hook {

void OnAllocationBeforeAlloc() {
    if (g_fail_after == 0) {
        return;
    }
    ++g_injected_allocations;
    if (g_injected_allocations >= g_fail_after) {
        DisarmAllocationFailure();
        throw std::bad_alloc();
    }
}

}  // namespace go2cpp::container::kinline_test_hook
#endif  // GO2CPP_KINLINE_TEST_ALLOC_INJECTION

namespace {

std::size_t g_checks = 0;
std::size_t g_failures = 0;

void Check(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (condition) {
        return;
    }
    ++g_failures;
    std::fprintf(stderr, "%s:%d: kinline check failed: %s\n", file, line, expression);
}

void Announce(const char* name) {
    std::printf("[kinline] %s\n", name);
    std::fflush(stdout);
}

#define KINLINE_CHECK(expression) Check((expression), #expression, __FILE__, __LINE__)

std::size_t Allocations() { return g_allocations; }

/// @brief 把 KInlineString 转成 std::string 便于与 std 对拍。
std::string ToStd(const go2cpp::container::KInlineString<15>& value) {
    return std::string(value.data(), value.size());
}

template <typename Container>
std::vector<typename Container::value_type> ToVector(const Container& container) {
    return std::vector<typename Container::value_type>(container.begin(),
                                                       container.end());
}

std::string RandomText(std::mt19937& rng, std::size_t max_length) {
    static const char kAlphabet[] =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
    std::uniform_int_distribution<std::size_t> length_dist(0, max_length);
    std::uniform_int_distribution<std::size_t> char_dist(0, sizeof(kAlphabet) - 2);
    std::string result;
    const std::size_t length = length_dist(rng);
    result.reserve(length);
    for (std::size_t i = 0; i < length; ++i) {
        result.push_back(kAlphabet[char_dist(rng)]);
    }
    return result;
}

// ---------------------------------------------------------------------------
// KInlineDeque
// ---------------------------------------------------------------------------
void TestDequeBasics() {
    Announce("deque basics / overflow");
    constexpr std::size_t kN = 8;
    go2cpp::container::KInlineDeque<int, kN> deque;
    std::deque<int> reference;

    KINLINE_CHECK(deque.empty());
    KINLINE_CHECK(deque.size() == 0);
    KINLINE_CHECK(deque.capacity() == kN);

    for (int i = 0; i < static_cast<int>(kN); ++i) {
        deque.push_back(i);
        reference.push_back(i);
    }
    KINLINE_CHECK(deque.size() == kN);
    KINLINE_CHECK(deque.capacity() == kN);
    for (std::size_t i = 0; i < kN; ++i) {
        KINLINE_CHECK(deque[i] == reference[i]);
    }

    deque.push_back(100);
    reference.push_back(100);
    deque.push_front(-1);
    reference.push_front(-1);
    KINLINE_CHECK(deque.size() == kN + 2);
    KINLINE_CHECK(ToVector(deque) == ToVector(reference));

    for (int i = 0; i < 20; ++i) {
        if ((i % 3) == 0) {
            deque.push_front(i);
            reference.push_front(i);
        } else {
            deque.push_back(i);
            reference.push_back(i);
        }
    }
    KINLINE_CHECK(ToVector(deque) == ToVector(reference));

    while (!reference.empty()) {
        if ((reference.size() % 2) == 0) {
            KINLINE_CHECK(deque.front() == reference.front());
            deque.pop_front();
            reference.pop_front();
        } else {
            KINLINE_CHECK(deque.back() == reference.back());
            deque.pop_back();
            reference.pop_back();
        }
        KINLINE_CHECK(deque.size() == reference.size());
    }
    KINLINE_CHECK(deque.empty());
    KINLINE_CHECK(deque.capacity() == kN);

    bool threw = false;
    try {
        (void)deque.pop_front();
    } catch (const std::out_of_range&) {
        threw = true;
    }
    KINLINE_CHECK(threw);

    // 迭代器：随机访问 + 隐式转 const_iterator。
    for (int i = 0; i < 10; ++i) {
        deque.push_back(i);
    }
    go2cpp::container::KInlineDeque<int, kN>::iterator it = deque.begin();
    KINLINE_CHECK(*it == 0);
    KINLINE_CHECK(*(it + 3) == 3);
    KINLINE_CHECK(it[4] == 4);
    KINLINE_CHECK((deque.end() - deque.begin()) == 10);
    KINLINE_CHECK(deque.begin() < deque.end());
    go2cpp::container::KInlineDeque<int, kN>::const_iterator cit = it;
    KINLINE_CHECK(*cit == 0);
    std::size_t index = 0;
    for (int value : deque) {
        KINLINE_CHECK(value == static_cast<int>(index));
        ++index;
    }
    KINLINE_CHECK(index == 10);

    // 拷贝/移动/swap。
    auto copied = deque;
    KINLINE_CHECK(ToVector(copied) == ToVector(deque));
    auto moved = std::move(copied);
    KINLINE_CHECK(ToVector(moved) == ToVector(deque));
    KINLINE_CHECK(copied.empty());
    go2cpp::container::KInlineDeque<int, kN> swapped;
    swapped.push_back(777);
    swapped.swap(moved);
    KINLINE_CHECK(swapped.size() == 10);
    KINLINE_CHECK(moved.size() == 1 && moved.front() == 777);
}

void TestDequeRandom() {
    Announce("deque random vs std::deque (100k ops)");
    constexpr std::size_t kN = 16;
    go2cpp::container::KInlineDeque<int, kN> deque;
    std::deque<int> reference;
    std::mt19937 rng(20261124U);
    std::uniform_int_distribution<int> value_dist(-10000, 10000);
    std::uniform_int_distribution<int> op_dist(0, 6);

    for (int step = 0; step < 100000; ++step) {
        const int op = op_dist(rng);
        if (deque.size() > 220) {
            // 控制规模，避免测试退化成 O(n^2) 的大容器。
            deque.pop_front();
            reference.pop_front();
            continue;
        }
        switch (op) {
            case 0: {
                const int value = value_dist(rng);
                deque.push_back(value);
                reference.push_back(value);
                break;
            }
            case 1: {
                const int value = value_dist(rng);
                deque.push_front(value);
                reference.push_front(value);
                break;
            }
            case 2: {
                if (reference.empty()) {
                    break;
                }
                KINLINE_CHECK(deque.front() == reference.front());
                deque.pop_front();
                reference.pop_front();
                break;
            }
            case 3: {
                if (reference.empty()) {
                    break;
                }
                KINLINE_CHECK(deque.back() == reference.back());
                deque.pop_back();
                reference.pop_back();
                break;
            }
            case 4: {
                const std::size_t position =
                    reference.empty() ? 0 : static_cast<std::size_t>(value_dist(rng)) %
                                                 (reference.size() + 1);
                const int value = value_dist(rng);
                deque.insert(deque.begin() + static_cast<std::ptrdiff_t>(position), value);
                reference.insert(reference.begin() + static_cast<std::ptrdiff_t>(position),
                                 value);
                break;
            }
            case 5: {
                if (reference.empty()) {
                    break;
                }
                const std::size_t position =
                    static_cast<std::size_t>(value_dist(rng)) % reference.size();
                deque.erase(deque.begin() + static_cast<std::ptrdiff_t>(position));
                reference.erase(reference.begin() + static_cast<std::ptrdiff_t>(position));
                break;
            }
            default: {
                if (reference.empty()) {
                    break;
                }
                const std::size_t position =
                    static_cast<std::size_t>(value_dist(rng)) % reference.size();
                const int value = value_dist(rng);
                deque[position] = value;
                reference[position] = value;
                break;
            }
        }
        KINLINE_CHECK(deque.size() == reference.size());
        if ((step % 97) == 0) {
            KINLINE_CHECK(std::equal(deque.begin(), deque.end(), reference.begin()));
        }
    }
    KINLINE_CHECK(std::equal(deque.begin(), deque.end(), reference.begin()));
}

void TestDequeAllocations() {
    Announce("deque zero-allocation <= N");
    constexpr std::size_t kN = 16;
    go2cpp::container::KInlineDeque<int, kN> deque;

    const std::size_t before = Allocations();
    for (int i = 0; i < static_cast<int>(kN / 2); ++i) {
        deque.push_back(i);
        deque.push_front(-i - 1);
    }
    KINLINE_CHECK(deque.size() == kN);
    KINLINE_CHECK(Allocations() == before);
    deque.clear();
    const std::size_t after_clear = Allocations();
    for (int i = 0; i < static_cast<int>(kN); ++i) {
        deque.push_back(i);
    }
    KINLINE_CHECK(Allocations() == after_clear);
    deque.clear();

    go2cpp::container::KInlineDeque<int, kN> overflow;
    for (int i = 0; i <= static_cast<int>(kN); ++i) {
        overflow.push_back(i);
    }
    KINLINE_CHECK(Allocations() > after_clear);
}

void TestDequeAlgorithms() {
    Announce("deque STL algorithms vs std::deque");
    constexpr std::size_t kN = 8;
    std::vector<int> input;
    for (int i = 0; i < 40; ++i) {
        input.push_back((i * 37 + 11) % 53 - 20);
    }
    go2cpp::container::KInlineDeque<int, kN> deque;
    std::deque<int> reference;
    for (int value : input) {
        deque.push_back(value);
        reference.push_back(value);
    }

    std::sort(deque.begin(), deque.end());
    std::sort(reference.begin(), reference.end());
    KINLINE_CHECK(std::equal(deque.begin(), deque.end(), reference.begin()));

    std::stable_sort(deque.begin(), deque.end(), std::greater<int>());
    std::stable_sort(reference.begin(), reference.end(), std::greater<int>());
    KINLINE_CHECK(std::equal(deque.begin(), deque.end(), reference.begin()));

    std::reverse(deque.begin(), deque.end());
    std::reverse(reference.begin(), reference.end());
    KINLINE_CHECK(std::equal(deque.begin(), deque.end(), reference.begin()));

    std::rotate(deque.begin(), deque.begin() + 7, deque.end());
    std::rotate(reference.begin(), reference.begin() + 7, reference.end());
    KINLINE_CHECK(std::equal(deque.begin(), deque.end(), reference.begin()));

    const int target = deque[5];
    KINLINE_CHECK(std::find(deque.begin(), deque.end(), target) != deque.end());
    const auto deque_even = std::find_if(
        deque.begin(), deque.end(), [](int value) { return value % 2 == 0; });
    const auto reference_even = std::find_if(
        reference.begin(), reference.end(), [](int value) { return value % 2 == 0; });
    KINLINE_CHECK((deque_even == deque.end()) ==
                  (reference_even == reference.end()));
    if (deque_even != deque.end()) {
        KINLINE_CHECK(*deque_even == *reference_even);
    }
    KINLINE_CHECK(std::count(deque.begin(), deque.end(), target) ==
                  std::count(reference.begin(), reference.end(), target));
    KINLINE_CHECK(std::accumulate(deque.begin(), deque.end(), 0) ==
                  std::accumulate(reference.begin(), reference.end(), 0));

    int sum = 0;
    std::for_each(deque.begin(), deque.end(), [&sum](int value) { sum += value; });
    KINLINE_CHECK(sum == std::accumulate(reference.begin(), reference.end(), 0));

    std::vector<int> copied;
    std::copy(deque.begin(), deque.end(), std::back_inserter(copied));
    KINLINE_CHECK(copied == ToVector(reference));

    std::vector<int> transformed;
    std::transform(deque.begin(), deque.end(), std::back_inserter(transformed),
                   [](int value) { return value * 2; });
    KINLINE_CHECK(transformed.size() == deque.size());

    std::sort(reference.begin(), reference.end());
    std::sort(deque.begin(), deque.end());
    for (int probe : {-30, 0, 10, 60}) {
        KINLINE_CHECK((std::lower_bound(deque.begin(), deque.end(), probe) -
                       deque.begin()) ==
                      (std::lower_bound(reference.begin(), reference.end(), probe) -
                       reference.begin()));
        KINLINE_CHECK((std::upper_bound(deque.begin(), deque.end(), probe) -
                       deque.begin()) ==
                      (std::upper_bound(reference.begin(), reference.end(), probe) -
                       reference.begin()));
        KINLINE_CHECK(std::binary_search(deque.begin(), deque.end(), probe) ==
                      std::binary_search(reference.begin(), reference.end(), probe));
    }

    go2cpp::container::KInlineDeque<int, kN> appended;
    std::copy(reference.begin(), reference.end(), std::back_inserter(appended));
    KINLINE_CHECK(appended.size() == reference.size());

    go2cpp::container::KInlineDeque<int, kN> inserted;
    std::copy(reference.begin(), reference.end(), std::inserter(inserted, inserted.begin()));
    KINLINE_CHECK(ToVector(inserted) == ToVector(reference));

    std::ostringstream deque_text;
    std::copy(deque.begin(), deque.end(), std::ostream_iterator<int>(deque_text, ","));
    std::ostringstream reference_text;
    std::copy(reference.begin(), reference.end(),
              std::ostream_iterator<int>(reference_text, ","));
    KINLINE_CHECK(deque_text.str() == reference_text.str());
}

void TestDequeAdapters() {
    Announce("std::stack / std::queue with KInlineDeque");
    using Deque = go2cpp::container::KInlineDeque<int, 8>;

    std::stack<int, Deque> stack;
    std::stack<int, std::deque<int>> stack_ref;
    for (int i = 0; i < 40; ++i) {
        stack.push(i);
        stack_ref.push(i);
        KINLINE_CHECK(stack.top() == stack_ref.top());
        KINLINE_CHECK(stack.size() == stack_ref.size());
    }
    while (!stack_ref.empty()) {
        KINLINE_CHECK(stack.top() == stack_ref.top());
        stack.pop();
        stack_ref.pop();
    }
    KINLINE_CHECK(stack.empty());

    std::queue<int, Deque> queue;
    std::queue<int, std::deque<int>> queue_ref;
    for (int i = 0; i < 40; ++i) {
        queue.push(i);
        queue_ref.push(i);
        KINLINE_CHECK(queue.front() == queue_ref.front());
        KINLINE_CHECK(queue.back() == queue_ref.back());
        KINLINE_CHECK(queue.size() == queue_ref.size());
    }
    while (!queue_ref.empty()) {
        KINLINE_CHECK(queue.front() == queue_ref.front());
        KINLINE_CHECK(queue.back() == queue_ref.back());
        queue.pop();
        queue_ref.pop();
    }
    KINLINE_CHECK(queue.empty());

    go2cpp::container::KInlineQueue<int, 8> own_queue;
    go2cpp::container::KInlineStack<int, 8> own_stack;
    for (int i = 0; i < 20; ++i) {
        own_queue.push(i);
        own_stack.push(i);
    }
    KINLINE_CHECK(own_queue.front() == 0 && own_queue.back() == 19);
    KINLINE_CHECK(own_stack.top() == 19);
    own_queue.pop();
    own_stack.pop();
    KINLINE_CHECK(own_queue.front() == 1);
    KINLINE_CHECK(own_stack.top() == 18);
}

// ---------------------------------------------------------------------------
// KInlineList
// ---------------------------------------------------------------------------
void TestListBasics() {
    Announce("list basics / overflow / iterator stability");
    constexpr std::size_t kN = 8;
    go2cpp::container::KInlineList<int, kN> list;
    std::list<int> reference;

    for (int i = 0; i < static_cast<int>(kN); ++i) {
        list.push_back(i);
        reference.push_back(i);
    }
    list.push_front(-1);
    reference.push_front(-1);
    list.push_back(100);
    reference.push_back(100);
    KINLINE_CHECK(ToVector(list) == ToVector(reference));
    KINLINE_CHECK(list.size() == kN + 2);

    // 保存一个节点的迭代器与 Node*，做其他插入/删除后仍应有效。
    auto stable = list.begin();
    ++stable;
    ++stable;
    const int stable_value = *stable;
    auto* stable_node = stable.node();
    KINLINE_CHECK(stable_node != nullptr);
    KINLINE_CHECK(&stable_node->value() == &*stable);

    for (int i = 0; i < 30; ++i) {
        list.push_back(i);
        reference.push_back(i);
        list.push_front(i);
        reference.push_front(i);
    }
    KINLINE_CHECK(*stable == stable_value);
    KINLINE_CHECK(stable.node() == stable_node);
    KINLINE_CHECK(&stable_node->value() == &*stable);

    auto before = stable;
    ++before;
    const auto erased_index = std::distance(list.begin(), before);
    list.erase(before);
    auto reference_before = reference.begin();
    std::advance(reference_before, erased_index);
    reference.erase(reference_before);
    KINLINE_CHECK(*stable == stable_value);

    // 双向迭代器：--end 得到尾元素。
    auto last = list.end();
    --last;
    KINLINE_CHECK(*last == list.back());
    auto begin = list.begin();
    KINLINE_CHECK(*begin == list.front());
    ++begin;
    --begin;
    KINLINE_CHECK(*begin == list.front());

    KINLINE_CHECK(std::distance(list.begin(), list.end()) ==
                  static_cast<std::ptrdiff_t>(list.size()));

    // 迭代器遍历与 std::list 对拍。
    std::vector<int> list_values(list.begin(), list.end());
    std::vector<int> reference_values(reference.begin(), reference.end());
    KINLINE_CHECK(list_values == reference_values);

    // erase(first, last) 与 insert(count/value) 对拍。
    auto first = list.begin();
    std::advance(first, 3);
    auto last_erase = first;
    std::advance(last_erase, 5);
    list.erase(first, last_erase);
    auto ref_first = reference.begin();
    std::advance(ref_first, 3);
    auto ref_last = ref_first;
    std::advance(ref_last, 5);
    reference.erase(ref_first, ref_last);
    KINLINE_CHECK(ToVector(list) == ToVector(reference));

    list.insert(list.begin(), 3, 42);
    reference.insert(reference.begin(), 3, 42);
    KINLINE_CHECK(ToVector(list) == ToVector(reference));

    // pop 与 take。
    const int front_value = list.front();
    KINLINE_CHECK(list.take_front() == front_value);
    reference.pop_front();
    KINLINE_CHECK(ToVector(list) == ToVector(reference));
    const int back_value = list.back();
    KINLINE_CHECK(list.take_back() == back_value);
    reference.pop_back();
    KINLINE_CHECK(ToVector(list) == ToVector(reference));

    while (!list.empty()) {
        list.pop_front();
    }
    bool threw = false;
    try {
        list.pop_back();
    } catch (const std::out_of_range&) {
        threw = true;
    }
    KINLINE_CHECK(threw);
}

void TestListRandom() {
    Announce("list random vs std::list (50k ops)");
    constexpr std::size_t kN = 8;
    go2cpp::container::KInlineList<int, kN> list;
    std::list<int> reference;
    std::mt19937 rng(20261125U);
    std::uniform_int_distribution<int> value_dist(-10000, 10000);
    std::uniform_int_distribution<int> op_dist(0, 5);

    for (int step = 0; step < 50000; ++step) {
        if (list.size() > 180) {
            list.pop_front();
            reference.pop_front();
            continue;
        }
        const int op = op_dist(rng);
        switch (op) {
            case 0: {
                const int value = value_dist(rng);
                list.push_back(value);
                reference.push_back(value);
                break;
            }
            case 1: {
                const int value = value_dist(rng);
                list.push_front(value);
                reference.push_front(value);
                break;
            }
            case 2: {
                if (reference.empty()) {
                    break;
                }
                list.pop_back();
                reference.pop_back();
                break;
            }
            case 3: {
                if (reference.empty()) {
                    break;
                }
                list.pop_front();
                reference.pop_front();
                break;
            }
            case 4: {
                const std::size_t position =
                    reference.empty() ? 0 : static_cast<std::size_t>(value_dist(rng)) %
                                                 (reference.size() + 1);
                const int value = value_dist(rng);
                auto list_pos = list.begin();
                auto ref_pos = reference.begin();
                std::advance(list_pos, static_cast<std::ptrdiff_t>(position));
                std::advance(ref_pos, static_cast<std::ptrdiff_t>(position));
                list.insert(list_pos, value);
                reference.insert(ref_pos, value);
                break;
            }
            default: {
                if (reference.empty()) {
                    break;
                }
                const std::size_t position =
                    static_cast<std::size_t>(value_dist(rng)) % reference.size();
                auto list_pos = list.begin();
                auto ref_pos = reference.begin();
                std::advance(list_pos, static_cast<std::ptrdiff_t>(position));
                std::advance(ref_pos, static_cast<std::ptrdiff_t>(position));
                list.erase(list_pos);
                reference.erase(ref_pos);
                break;
            }
        }
        KINLINE_CHECK(list.size() == reference.size());
        if ((step % 101) == 0) {
            KINLINE_CHECK(std::equal(list.begin(), list.end(), reference.begin()));
        }
    }
    KINLINE_CHECK(std::equal(list.begin(), list.end(), reference.begin()));
}

void TestListAllocations() {
    Announce("list zero-allocation <= N");
    constexpr std::size_t kN = 8;
    go2cpp::container::KInlineList<int, kN> list;
    const std::size_t before = Allocations();
    for (int i = 0; i < static_cast<int>(kN / 2); ++i) {
        list.push_back(i);
        list.push_front(-i - 1);
    }
    KINLINE_CHECK(Allocations() == before);
    list.clear();
    const std::size_t after_clear = Allocations();
    for (int i = 0; i < static_cast<int>(kN); ++i) {
        list.push_back(i);
    }
    KINLINE_CHECK(Allocations() == after_clear);
    list.clear();

    go2cpp::container::KInlineList<int, kN> overflow;
    for (int i = 0; i <= static_cast<int>(kN); ++i) {
        overflow.push_back(i);
    }
    KINLINE_CHECK(Allocations() > after_clear);
}

void TestListAlgorithms() {
    Announce("list STL algorithms vs std::list");
    constexpr std::size_t kN = 4;
    go2cpp::container::KInlineList<int, kN> list;
    std::list<int> reference;
    for (int i = 0; i < 30; ++i) {
        const int value = (i * 29 + 7) % 41;
        list.push_back(value);
        reference.push_back(value);
    }

    KINLINE_CHECK(std::find(list.begin(), list.end(), list.front()) != list.end());
    KINLINE_CHECK(std::count(list.begin(), list.end(), list.front()) ==
                  std::count(reference.begin(), reference.end(), reference.front()));
    KINLINE_CHECK(std::accumulate(list.begin(), list.end(), 0) ==
                  std::accumulate(reference.begin(), reference.end(), 0));

    int sum = 0;
    std::for_each(list.begin(), list.end(), [&sum](int value) { sum += value; });
    KINLINE_CHECK(sum == std::accumulate(reference.begin(), reference.end(), 0));

    std::vector<int> copied;
    std::copy(list.begin(), list.end(), std::back_inserter(copied));
    KINLINE_CHECK(copied == ToVector(reference));

    std::reverse(list.begin(), list.end());
    std::reverse(reference.begin(), reference.end());
    KINLINE_CHECK(std::equal(list.begin(), list.end(), reference.begin()));

    auto list_middle = list.begin();
    auto reference_middle = reference.begin();
    std::advance(list_middle, 5);
    std::advance(reference_middle, 5);
    std::rotate(list.begin(), list_middle, list.end());
    std::rotate(reference.begin(), reference_middle, reference.end());
    KINLINE_CHECK(std::equal(list.begin(), list.end(), reference.begin()));

    go2cpp::container::KInlineList<int, kN> inserted;
    std::copy(reference.begin(), reference.end(), std::inserter(inserted, inserted.begin()));
    KINLINE_CHECK(ToVector(inserted) == ToVector(reference));

    std::ostringstream list_text;
    std::copy(list.begin(), list.end(), std::ostream_iterator<int>(list_text, ","));
    std::ostringstream reference_text;
    std::copy(reference.begin(), reference.end(),
              std::ostream_iterator<int>(reference_text, ","));
    KINLINE_CHECK(list_text.str() == reference_text.str());
}

// ---------------------------------------------------------------------------
// KInlineString
// ---------------------------------------------------------------------------
void TestStringBasics() {
    Announce("string basics / long / insert / erase / find");
    go2cpp::container::KInlineString<15> string;
    std::string reference;

    KINLINE_CHECK(string.empty());
    KINLINE_CHECK(string.size() == 0);
    KINLINE_CHECK(string.capacity() == 15);
    KINLINE_CHECK(std::strcmp(string.c_str(), "") == 0);

    string.assign("hello");
    reference.assign("hello");
    KINLINE_CHECK(ToStd(string) == reference);

    string.append(" world");
    reference.append(" world");
    KINLINE_CHECK(ToStd(string) == reference);

    string.insert(5, ",");
    reference.insert(5, ",");
    KINLINE_CHECK(ToStd(string) == reference);

    string.erase(0, 1);
    reference.erase(0, 1);
    KINLINE_CHECK(ToStd(string) == reference);

    string += "!";
    reference += "!";
    KINLINE_CHECK(ToStd(string) == reference);

    KINLINE_CHECK(string.find("world") == reference.find("world"));
    KINLINE_CHECK(string.find('w') == reference.find('w'));
    KINLINE_CHECK(string.find("absent") == std::string::npos);
    KINLINE_CHECK(ToStd(string.substr(0, 5)) == reference.substr(0, 5));
    KINLINE_CHECK(ToStd(string.substr(6)) == reference.substr(6));

    string.push_back('?');
    reference.push_back('?');
    string.pop_back();
    reference.pop_back();
    KINLINE_CHECK(ToStd(string) == reference);

    // 长字符串（堆模式 + sds header 分级）。
    std::string long_text;
    for (int i = 0; i < 300; ++i) {
        long_text.push_back(static_cast<char>('a' + i % 26));
    }
    go2cpp::container::KInlineString<15> long_string(long_text.data(), long_text.size());
    KINLINE_CHECK(ToStd(long_string) == long_text);
    KINLINE_CHECK(long_string.capacity() >= long_text.size());
    long_string.append(long_text.data(), long_text.size());
    KINLINE_CHECK(ToStd(long_string) == long_text + long_text);
    long_string.assign("tiny");
    KINLINE_CHECK(ToStd(long_string) == "tiny");
    KINLINE_CHECK(long_string.capacity() == 15);

    // 4KB 字符串（64 位 header 分支）。
    std::string huge(5000, 'x');
    go2cpp::container::KInlineString<15> huge_string(huge.data(), huge.size());
    KINLINE_CHECK(ToStd(huge_string) == huge);
    huge_string.insert(0, "prefix:");
    KINLINE_CHECK(ToStd(huge_string) == "prefix:" + huge);
    huge_string.erase(0, 7);
    KINLINE_CHECK(ToStd(huge_string) == huge);

    // 迭代器 / 比较 / 拷贝移动。
    go2cpp::container::KInlineString<15> a("abc");
    go2cpp::container::KInlineString<15> b("abd");
    KINLINE_CHECK(a < b);
    KINLINE_CHECK(a != b);
    KINLINE_CHECK(a == "abc");
    KINLINE_CHECK(a.compare("abc") == 0);
    auto copied = a;
    KINLINE_CHECK(copied == a);
    auto moved = std::move(copied);
    KINLINE_CHECK(moved == a);
    KINLINE_CHECK(copied.empty());
    go2cpp::container::KInlineString<15> swapped("zzz");
    swapped.swap(moved);
    KINLINE_CHECK(moved == "zzz");
    KINLINE_CHECK(swapped == "abc");

    // 自引用 append/insert。
    go2cpp::container::KInlineString<15> self("abcdefghijklmnopqrstuvwxyz");
    self.append(self.data(), 3);
    KINLINE_CHECK(ToStd(self) == "abcdefghijklmnopqrstuvwxyzabc");
    self.insert(0, self.data(), 2);
    KINLINE_CHECK(ToStd(self) == "ababcdefghijklmnopqrstuvwxyzabc");
}

void TestStringRandom() {
    Announce("string random vs std::string (100k ops)");
    go2cpp::container::KInlineString<15> string;
    std::string reference;
    std::mt19937 rng(20261126U);
    std::uniform_int_distribution<int> op_dist(0, 7);

    for (int step = 0; step < 100000; ++step) {
        const int op = op_dist(rng);
        switch (op) {
            case 0: {
                const std::string text = RandomText(rng, 40);
                string.assign(text.data(), text.size());
                reference.assign(text);
                break;
            }
            case 1: {
                const std::string text = RandomText(rng, 20);
                string.append(text.data(), text.size());
                reference.append(text);
                break;
            }
            case 2: {
                const std::string text = RandomText(rng, 10);
                const std::size_t position =
                    reference.empty() ? 0 : static_cast<std::size_t>(rng()) % (reference.size() + 1);
                string.insert(position, text.data(), text.size());
                reference.insert(position, text);
                break;
            }
            case 3: {
                if (reference.empty()) {
                    break;
                }
                const std::size_t position =
                    static_cast<std::size_t>(rng()) % reference.size();
                const std::size_t count = static_cast<std::size_t>(rng()) % 8;
                string.erase(position, count);
                reference.erase(position, count);
                break;
            }
            case 4: {
                const char character = static_cast<char>('a' + rng() % 26);
                string.push_back(character);
                reference.push_back(character);
                break;
            }
            case 5: {
                if (reference.empty()) {
                    break;
                }
                string.pop_back();
                reference.pop_back();
                break;
            }
            case 6: {
                const std::string probe = RandomText(rng, 4);
                const std::size_t position = reference.empty()
                                                 ? 0
                                                 : static_cast<std::size_t>(rng()) %
                                                       (reference.size() + 1);
                KINLINE_CHECK(string.find(probe.data(), position) ==
                              reference.find(probe, position));
                break;
            }
            default: {
                if (reference.empty()) {
                    break;
                }
                const std::size_t position =
                    static_cast<std::size_t>(rng()) % reference.size();
                const char replacement = static_cast<char>('a' + rng() % 26);
                string[position] = replacement;
                reference[position] = replacement;
                break;
            }
        }
        KINLINE_CHECK(string.size() == reference.size());
        if ((step % 89) == 0) {
            KINLINE_CHECK(ToStd(string) == reference);
        }
    }
    KINLINE_CHECK(ToStd(string) == reference);
}

void TestStringAllocations() {
    Announce("string zero-allocation <= N");
    go2cpp::container::KInlineString<15> string;
    const std::size_t before = Allocations();
    string.assign("0123456789abcde", 15);
    KINLINE_CHECK(Allocations() == before);
    string.append("", 0);
    KINLINE_CHECK(Allocations() == before);
    string.assign("short", 5);
    KINLINE_CHECK(Allocations() == before);
    string.clear();
    KINLINE_CHECK(Allocations() == before);

    string.assign("0123456789abcdef", 16);
    KINLINE_CHECK(Allocations() > before);
    KINLINE_CHECK(string.size() == 16);
    string.assign("0123456789abcde", 15);
    KINLINE_CHECK(string.capacity() == 15);
}

void TestStringAlgorithms() {
    Announce("string STL algorithms vs std::string");
    go2cpp::container::KInlineString<15> string("hello, world");
    std::string reference("hello, world");

    std::sort(string.begin(), string.end());
    std::sort(reference.begin(), reference.end());
    KINLINE_CHECK(ToStd(string) == reference);

    std::stable_sort(string.begin(), string.end());
    std::stable_sort(reference.begin(), reference.end());
    KINLINE_CHECK(ToStd(string) == reference);

    std::reverse(string.begin(), string.end());
    std::reverse(reference.begin(), reference.end());
    KINLINE_CHECK(ToStd(string) == reference);

    std::rotate(string.begin(), string.begin() + 4, string.end());
    std::rotate(reference.begin(), reference.begin() + 4, reference.end());
    KINLINE_CHECK(ToStd(string) == reference);

    const char target = 'o';
    KINLINE_CHECK(std::find(string.begin(), string.end(), target) ==
                  string.begin() + (reference.find(target)));
    KINLINE_CHECK(std::count(string.begin(), string.end(), target) ==
                  std::count(reference.begin(), reference.end(), target));
    KINLINE_CHECK(std::accumulate(string.begin(), string.end(), 0) ==
                  std::accumulate(reference.begin(), reference.end(), 0));

    int sum = 0;
    std::for_each(string.begin(), string.end(),
                  [&sum](char character) { sum += static_cast<unsigned char>(character); });
    KINLINE_CHECK(sum == std::accumulate(reference.begin(), reference.end(), 0));

    std::string copied(reference.begin(), reference.end());
    KINLINE_CHECK(copied == reference);

    std::string transformed;
    std::transform(reference.begin(), reference.end(), std::back_inserter(transformed),
                   [](char character) {
                       return static_cast<char>(character == 'z' ? 'a' : character + 1);
                   });
    KINLINE_CHECK(transformed.size() == reference.size());

    go2cpp::container::KInlineString<15> appended;
    std::copy(reference.begin(), reference.end(), std::back_inserter(appended));
    KINLINE_CHECK(ToStd(appended) == reference);

    std::ostringstream string_text;
    std::copy(string.begin(), string.end(),
              std::ostream_iterator<char>(string_text, ""));
    std::ostringstream reference_text;
    std::copy(reference.begin(), reference.end(),
              std::ostream_iterator<char>(reference_text, ""));
    KINLINE_CHECK(string_text.str() == reference_text.str());
}

// ---------------------------------------------------------------------------
// 已有 KInlineVector 的适配器可用性
// ---------------------------------------------------------------------------
template <typename Vector, typename = void>
struct HasReference : std::false_type {};

template <typename Vector>
struct HasReference<Vector, std::void_t<typename Vector::reference>> : std::true_type {};

/// @brief 补上 std 容器要求的成员类型；仅用于验证算法逻辑，不属于交付头文件。
template <typename T, std::size_t N>
class KInlineVectorAdapter : public go2cpp::KInlineVector<T, N> {
public:
    using reference = T&;
    using const_reference = const T&;
    using pointer = T*;
    using const_pointer = const T*;
    using difference_type = std::ptrdiff_t;
};

template <typename Vector>
void RunPriorityQueueCheck(bool vector_has_reference) {
    std::priority_queue<int, Vector> queue;
    std::vector<int> pushed;
    std::mt19937 rng(20261127U);
    for (int i = 0; i < 200; ++i) {
        const int value = static_cast<int>(rng() % 1000);
        queue.push(value);
        pushed.push_back(value);
    }
    std::sort(pushed.begin(), pushed.end());
    for (std::size_t i = 0; i < pushed.size(); ++i) {
        KINLINE_CHECK(queue.top() == pushed[pushed.size() - 1 - i]);
        queue.pop();
    }
    KINLINE_CHECK(queue.empty());
    if (vector_has_reference) {
        std::printf("[kinline] KInlineVector 可直接作为 std::priority_queue 容器：可用\n");
    } else {
        std::printf(
            "[kinline] 缺口：KInlineVector 缺少 reference/const_reference 等成员类型，"
            "直接作为 std::priority_queue 容器不可用；已用补 typedef 的适配器验证算法逻辑\n");
    }
}

template <typename Vector>
void DispatchPriorityQueueCheck() {
    if constexpr (HasReference<Vector>::value) {
        RunPriorityQueueCheck<Vector>(true);
    } else {
        RunPriorityQueueCheck<KInlineVectorAdapter<int, 8>>(false);
    }
}


// ---------------------------------------------------------------------------
// KInlineUnorderedMap / KInlineMap
// ---------------------------------------------------------------------------
using IntIntMap = go2cpp::container::KInlineUnorderedMap<int, int, 8>;

std::vector<std::pair<int, int>> DumpMap(const IntIntMap& map) {
    std::vector<std::pair<int, int>> entries;
    for (const auto& entry : map) {
        entries.emplace_back(entry.first, entry.second);
    }
    std::sort(entries.begin(), entries.end());
    return entries;
}

std::vector<std::pair<int, int>> DumpStdMap(const std::unordered_map<int, int>& map) {
    std::vector<std::pair<int, int>> entries;
    for (const auto& entry : map) {
        entries.emplace_back(entry.first, entry.second);
    }
    std::sort(entries.begin(), entries.end());
    return entries;
}

void TestMapBasics() {
    Announce("unordered_map basics / overflow / STL algorithms");
    static_assert(std::is_same<IntIntMap::value_type, std::pair<const int, int>>::value,
                  "Map value_type 必须是 pair<const K, V>");
    static_assert(std::is_same<IntIntMap::key_type, int>::value, "key_type");
    static_assert(std::is_same<IntIntMap::mapped_type, int>::value, "mapped_type");

    IntIntMap map;
    std::unordered_map<int, int> reference;
    for (int i = 0; i < 6; ++i) {
        KINLINE_CHECK(map.emplace(i, i * 10).second);
        reference.emplace(i, i * 10);
    }
    KINLINE_CHECK(map.size() == 6);
    for (int i = 0; i < 6; ++i) {
        KINLINE_CHECK(map.contains(i));
        KINLINE_CHECK(map.count(i) == 1);
        KINLINE_CHECK(map.at(i) == i * 10);
        KINLINE_CHECK(map[i] == i * 10);
        KINLINE_CHECK(map.find(i) != map.end());
    }
    KINLINE_CHECK(!map.contains(99));
    KINLINE_CHECK(map.count(99) == 0);
    KINLINE_CHECK(map.find(99) == map.end());

    // 重复键：insert 不覆盖旧值。
    const auto duplicate = map.insert(IntIntMap::value_type(0, 999));
    KINLINE_CHECK(!duplicate.second);
    KINLINE_CHECK(map.at(0) == 0);

    map[100] = 1000;
    reference[100] = 1000;
    KINLINE_CHECK(map.size() == 7);
    KINLINE_CHECK(map.erase(1) == 1);
    KINLINE_CHECK(map.erase(1) == 0);
    reference.erase(1);

    for (int i = 0; i < 20; ++i) {
        map.emplace(i, i);
        reference.emplace(i, i);
    }
    KINLINE_CHECK(map.size() == reference.size());
    KINLINE_CHECK(DumpMap(map) == DumpStdMap(reference));

    auto erase_position = map.find(5);
    KINLINE_CHECK(erase_position != map.end());
    map.erase(erase_position);
    reference.erase(5);
    KINLINE_CHECK(DumpMap(map) == DumpStdMap(reference));

    // 拷贝/移动/swap。
    auto copied = map;
    KINLINE_CHECK(DumpMap(copied) == DumpMap(map));
    auto moved = std::move(copied);
    KINLINE_CHECK(DumpMap(moved) == DumpMap(map));
    KINLINE_CHECK(copied.empty());
    IntIntMap swapped;
    swapped[777] = 1;
    swapped.swap(moved);
    KINLINE_CHECK(swapped.size() == map.size());
    KINLINE_CHECK(moved.size() == 1);
    KINLINE_CHECK(moved.at(777) == 1);

    // STL 算法直接作用于 iterator。
    int sum = 0;
    std::for_each(map.begin(), map.end(), [&sum](const auto& entry) { sum += entry.second; });
    int reference_sum = 0;
    for (const auto& entry : reference) {
        reference_sum += entry.second;
    }
    KINLINE_CHECK(sum == reference_sum);
    KINLINE_CHECK(std::count_if(map.begin(), map.end(), [](const auto& entry) {
                      return entry.first % 2 == 0;
                  }) ==
                  std::count_if(reference.begin(), reference.end(), [](const auto& entry) {
                      return entry.first % 2 == 0;
                  }));
    KINLINE_CHECK(std::any_of(map.begin(), map.end(), [](const auto& entry) {
        return entry.first == 7;
    }));
    KINLINE_CHECK(std::find_if(map.begin(), map.end(), [](const auto& entry) {
                      return entry.first == 7;
                  }) != map.end());
    KINLINE_CHECK(std::none_of(map.begin(), map.end(), [](const auto& entry) {
        return entry.first < 0;
    }));
    KINLINE_CHECK(static_cast<std::size_t>(std::distance(map.begin(), map.end())) ==
                  map.size());

    std::vector<std::pair<int, int>> transformed;
    std::transform(map.begin(), map.end(), std::back_inserter(transformed),
                   [](const auto& entry) {
                       return std::make_pair(entry.first, entry.second * 2);
                   });
    KINLINE_CHECK(transformed.size() == map.size());
    const int accumulated = std::accumulate(
        map.begin(), map.end(), 0,
        [](int total, const auto& entry) { return total + entry.second; });
    KINLINE_CHECK(accumulated == reference_sum);

    // 带检查的 at：缺失键抛 out_of_range。
    bool threw = false;
    try {
        (void)map.at(9999);
    } catch (const std::out_of_range&) {
        threw = true;
    }
    KINLINE_CHECK(threw);

    map.clear();
    KINLINE_CHECK(map.empty());
    KINLINE_CHECK(map.begin() == map.end());
}

void TestMapEraseRange() {
    Announce("unordered_map erase(first,last): empty/full/middle/cross-bucket");
    // 全内联中间区间：last 为内联迭代器，旧实现删空内联后会继续 erase(end())。
    {
        IntIntMap map;
        std::unordered_map<int, int> reference;
        for (int i = 0; i < 6; ++i) {
            map.emplace(i, i * 10);
            reference.emplace(i, i * 10);
        }
        auto first = map.begin();
        ++first;
        auto last = first;
        ++last;
        ++last;
        std::vector<int> removed;
        for (auto it = first; it != last; ++it) {
            removed.push_back(it->first);
        }
        auto returned = map.erase(first, last);
        for (int key : removed) {
            reference.erase(key);
        }
        KINLINE_CHECK(DumpMap(map) == DumpStdMap(reference));
        KINLINE_CHECK(map.size() == reference.size());
        if (returned != map.end()) {
            KINLINE_CHECK(std::find(removed.begin(), removed.end(),
                                    returned->first) == removed.end());
        }
    }
    // 空区间：内联位置与堆位置都返回原迭代器，size/内容不变。
    {
        IntIntMap map;
        std::unordered_map<int, int> reference;
        for (int i = 0; i < 12; ++i) {
            map.emplace(i, i);
            reference.emplace(i, i);
        }
        auto inline_first = map.begin();
        auto inline_same = map.erase(inline_first, inline_first);
        KINLINE_CHECK(inline_same == inline_first);
        KINLINE_CHECK(map.size() == 12);
        auto heap_first = map.begin();
        for (int i = 0; i < 10; ++i) {
            ++heap_first;
        }
        auto heap_same = map.erase(heap_first, heap_first);
        KINLINE_CHECK(heap_same == heap_first);
        KINLINE_CHECK(map.size() == 12);
        KINLINE_CHECK(DumpMap(map) == DumpStdMap(reference));
    }
    // 全区间：内联 + 堆一次删空，返回 end()。
    {
        IntIntMap map;
        for (int i = 0; i < 12; ++i) {
            map.emplace(i, i);
        }
        auto returned = map.erase(map.begin(), map.end());
        KINLINE_CHECK(returned == map.end());
        KINLINE_CHECK(map.empty());
        KINLINE_CHECK(map.begin() == map.end());
    }
    // 内联 -> 堆跨界区间。
    {
        IntIntMap map;
        std::unordered_map<int, int> reference;
        for (int i = 0; i < 12; ++i) {
            map.emplace(i, i);
            reference.emplace(i, i);
        }
        auto first = map.begin();
        for (int i = 0; i < 5; ++i) {
            ++first;
        }
        auto last = first;
        for (int i = 0; i < 5; ++i) {
            ++last;
        }
        std::vector<int> removed;
        for (auto it = first; it != last; ++it) {
            removed.push_back(it->first);
        }
        auto returned = map.erase(first, last);
        for (int key : removed) {
            reference.erase(key);
        }
        KINLINE_CHECK(DumpMap(map) == DumpStdMap(reference));
        KINLINE_CHECK(map.size() == reference.size());
        if (returned != map.end()) {
            KINLINE_CHECK(std::find(removed.begin(), removed.end(),
                                    returned->first) == removed.end());
        }
    }
    // 跨桶区间：40 个元素（多桶）删前 20 个，再整体删空。
    {
        IntIntMap map;
        std::unordered_map<int, int> reference;
        for (int i = 0; i < 40; ++i) {
            map.emplace(i, i * 3);
            reference.emplace(i, i * 3);
        }
        auto last = map.begin();
        for (int i = 0; i < 20; ++i) {
            ++last;
        }
        std::vector<int> removed;
        for (auto it = map.begin(); it != last; ++it) {
            removed.push_back(it->first);
        }
        (void)map.erase(map.begin(), last);
        for (int key : removed) {
            reference.erase(key);
        }
        KINLINE_CHECK(map.size() == reference.size());
        KINLINE_CHECK(DumpMap(map) == DumpStdMap(reference));
        (void)map.erase(map.begin(), map.end());
        KINLINE_CHECK(map.empty());
    }
}


void TestMapInsertRange() {
    Announce("unordered_map insert(first,last): empty/1/8/20/duplicate");
    using Value = IntIntMap::value_type;

    // 空区间：容器保持不变。
    {
        IntIntMap map;
        const std::vector<Value> entries;
        map.insert(entries.begin(), entries.end());
        KINLINE_CHECK(map.empty());
        KINLINE_CHECK(map.size() == 0);
        KINLINE_CHECK(map.begin() == map.end());
    }

    // 单元素区间。
    {
        IntIntMap map;
        const std::vector<Value> entries{Value(7, 70)};
        map.insert(entries.begin(), entries.end());
        KINLINE_CHECK(map.size() == 1);
        KINLINE_CHECK(map.contains(7));
        KINLINE_CHECK(map.at(7) == 70);
    }

    // 8 个元素：恰好填满内联容量（N=8），不触发内联→堆迁移。
    {
        IntIntMap map;
        std::unordered_map<int, int> reference;
        std::vector<Value> entries;
        for (int i = 0; i < 8; ++i) {
            entries.emplace_back(i, i * 10);
            reference.emplace(i, i * 10);
        }
        map.insert(entries.begin(), entries.end());
        KINLINE_CHECK(map.size() == 8);
        KINLINE_CHECK(DumpMap(map) == DumpStdMap(reference));
        for (int i = 0; i < 8; ++i) {
            KINLINE_CHECK(map.at(i) == i * 10);
        }
    }

    // 20 个元素：跨内联→堆迁移边界，逐键校验。
    {
        IntIntMap map;
        std::unordered_map<int, int> reference;
        std::vector<Value> entries;
        for (int i = 0; i < 20; ++i) {
            entries.emplace_back(i, i * 100);
            reference.emplace(i, i * 100);
        }
        map.insert(entries.begin(), entries.end());
        KINLINE_CHECK(map.size() == 20);
        KINLINE_CHECK(DumpMap(map) == DumpStdMap(reference));
        for (int i = 0; i < 20; ++i) {
            KINLINE_CHECK(map.at(i) == i * 100);
        }
    }

    // 重复键：区间插入与 std 一致——保留已有值，区间内首见值也不覆盖。
    {
        IntIntMap map;
        std::unordered_map<int, int> reference;
        map.emplace(5, 500);
        reference.emplace(5, 500);
        const std::vector<Value> entries{Value(1, 10), Value(5, 999),
                                         Value(2, 20), Value(5, 555)};
        map.insert(entries.begin(), entries.end());
        reference.insert(entries.begin(), entries.end());
        KINLINE_CHECK(map.size() == 3);
        KINLINE_CHECK(map.at(5) == 500);
        KINLINE_CHECK(map.at(1) == 10);
        KINLINE_CHECK(map.at(2) == 20);
        KINLINE_CHECK(DumpMap(map) == DumpStdMap(reference));
    }
}

void TestMapInsertInitializerList() {
    Announce("unordered_map insert(initializer_list): duplicate/empty");
    // 重复键：初始化列表插入不覆盖已有值，与 std 一致。
    {
        IntIntMap map;
        std::unordered_map<int, int> reference;
        map.insert({{1, 10}, {2, 20}, {1, 999}, {3, 30}});
        reference.insert({{1, 10}, {2, 20}, {1, 999}, {3, 30}});
        KINLINE_CHECK(map.size() == 3);
        KINLINE_CHECK(map.at(1) == 10);
        KINLINE_CHECK(map.at(2) == 20);
        KINLINE_CHECK(map.at(3) == 30);
        KINLINE_CHECK(DumpMap(map) == DumpStdMap(reference));
    }
    // 空初始化列表：不改变容器。
    {
        IntIntMap map;
        map.emplace(1, 10);
        map.insert(std::initializer_list<IntIntMap::value_type>{});
        KINLINE_CHECK(map.size() == 1);
        KINLINE_CHECK(map.at(1) == 10);
    }
}

void TestMapRandom() {
    Announce("unordered_map random vs std::unordered_map (20k ops)");
    IntIntMap map;
    std::unordered_map<int, int> reference;
    std::mt19937 rng(20261128U);
    for (int step = 0; step < 20000; ++step) {
        const int key = static_cast<int>(rng() % 400);
        const int value = static_cast<int>(rng() % 10000);
        switch (rng() % 5) {
            case 0: {
                const bool inserted = map.emplace(key, value).second;
                const bool reference_inserted = reference.emplace(key, value).second;
                KINLINE_CHECK(inserted == reference_inserted);
                break;
            }
            case 1:
                map[key] = value;
                reference[key] = value;
                break;
            case 2: {
                const std::size_t erased = map.erase(key);
                const std::size_t reference_erased = reference.erase(key);
                KINLINE_CHECK(erased == reference_erased);
                break;
            }
            case 3: {
                const auto position = map.find(key);
                const auto reference_position = reference.find(key);
                KINLINE_CHECK((position == map.end()) ==
                              (reference_position == reference.end()));
                if (position != map.end()) {
                    KINLINE_CHECK(position->second == reference_position->second);
                }
                break;
            }
            default: {
                KINLINE_CHECK(map.count(key) == reference.count(key));
                KINLINE_CHECK(map.contains(key) == (reference.count(key) != 0));
                break;
            }
        }
        KINLINE_CHECK(map.size() == reference.size());
        if ((step % 997) == 0) {
            KINLINE_CHECK(DumpMap(map) == DumpStdMap(reference));
        }
    }
    KINLINE_CHECK(DumpMap(map) == DumpStdMap(reference));
}

void TestMapAllocations() {
    Announce("unordered_map zero-allocation <= N");
    IntIntMap map;
    const std::size_t before = Allocations();
    for (int i = 0; i < 8; ++i) {
        map.emplace(i, i);
    }
    KINLINE_CHECK(map.size() == 8);
    KINLINE_CHECK(Allocations() == before);
    map.emplace(8, 8);
    KINLINE_CHECK(Allocations() > before);

    map.clear();
    const std::size_t after_clear = Allocations();
    for (int i = 0; i < 8; ++i) {
        map.emplace(i, i);
    }
    KINLINE_CHECK(map.size() == 8);
    KINLINE_CHECK(Allocations() == after_clear);
}

// ---------------------------------------------------------------------------
// KInlineUnorderedSet / KInlineSet
// ---------------------------------------------------------------------------
using IntSet = go2cpp::container::KInlineUnorderedSet<int, 8>;

std::vector<int> DumpSet(const IntSet& set) {
    std::vector<int> values(set.begin(), set.end());
    std::sort(values.begin(), values.end());
    return values;
}

std::vector<int> DumpStdSet(const std::unordered_set<int>& set) {
    std::vector<int> values(set.begin(), set.end());
    std::sort(values.begin(), values.end());
    return values;
}

void TestSetBasics() {
    Announce("unordered_set basics / overflow / STL algorithms");
    static_assert(std::is_same<IntSet::value_type, int>::value, "Set value_type");
    IntSet set;
    std::unordered_set<int> reference;
    for (int i = 0; i < 6; ++i) {
        KINLINE_CHECK(set.insert(i).second);
        reference.insert(i);
    }
    KINLINE_CHECK(set.size() == 6);
    for (int i = 0; i < 6; ++i) {
        KINLINE_CHECK(set.contains(i));
        KINLINE_CHECK(set.count(i) == 1);
        KINLINE_CHECK(set.find(i) != set.end());
    }
    KINLINE_CHECK(!set.contains(99));
    KINLINE_CHECK(set.insert(0).second == false);
    KINLINE_CHECK(set.erase(3) == 1);
    KINLINE_CHECK(set.erase(3) == 0);
    reference.erase(3);

    for (int i = 0; i < 24; ++i) {
        set.emplace(i);
        reference.emplace(i);
    }
    KINLINE_CHECK(set.size() == reference.size());
    KINLINE_CHECK(DumpSet(set) == DumpStdSet(reference));

    auto erase_position = set.find(5);
    KINLINE_CHECK(erase_position != set.end());
    set.erase(erase_position);
    reference.erase(5);
    KINLINE_CHECK(DumpSet(set) == DumpStdSet(reference));

    auto copied = set;
    KINLINE_CHECK(DumpSet(copied) == DumpSet(set));
    auto moved = std::move(copied);
    KINLINE_CHECK(DumpSet(moved) == DumpSet(set));
    KINLINE_CHECK(copied.empty());
    IntSet swapped;
    swapped.insert(777);
    swapped.swap(moved);
    KINLINE_CHECK(swapped.size() == set.size());
    KINLINE_CHECK(moved.size() == 1 && moved.contains(777));

    // STL 算法。
    KINLINE_CHECK(std::find(set.begin(), set.end(), 7) != set.end());
    KINLINE_CHECK(std::count(set.begin(), set.end(), 7) ==
                  std::count(reference.begin(), reference.end(), 7));
    KINLINE_CHECK(std::accumulate(set.begin(), set.end(), 0) ==
                  std::accumulate(reference.begin(), reference.end(), 0));
    KINLINE_CHECK(std::all_of(set.begin(), set.end(),
                              [](int value) { return value >= 0; }));
    KINLINE_CHECK(std::any_of(set.begin(), set.end(),
                              [](int value) { return value == 11; }));
    int sum = 0;
    std::for_each(set.begin(), set.end(), [&sum](int value) { sum += value; });
    KINLINE_CHECK(sum == std::accumulate(reference.begin(), reference.end(), 0));
    KINLINE_CHECK(static_cast<std::size_t>(std::distance(set.begin(), set.end())) ==
                  set.size());

    std::vector<int> copied_values;
    std::copy(set.begin(), set.end(), std::back_inserter(copied_values));
    std::sort(copied_values.begin(), copied_values.end());
    KINLINE_CHECK(copied_values == DumpStdSet(reference));

    std::vector<int> transformed;
    std::transform(set.begin(), set.end(), std::back_inserter(transformed),
                   [](int value) { return value * 3; });
    KINLINE_CHECK(transformed.size() == set.size());

    set.clear();
    KINLINE_CHECK(set.empty());
    KINLINE_CHECK(set.begin() == set.end());
}

void TestSetEraseRange() {
    Announce("unordered_set erase(first,last): empty/full/middle/cross-bucket");
    // 全内联中间区间（旧实现崩溃路径）。
    {
        IntSet set;
        std::unordered_set<int> reference;
        for (int i = 0; i < 6; ++i) {
            set.insert(i);
            reference.insert(i);
        }
        auto first = set.begin();
        ++first;
        auto last = first;
        ++last;
        ++last;
        std::vector<int> removed;
        for (auto it = first; it != last; ++it) {
            removed.push_back(*it);
        }
        auto returned = set.erase(first, last);
        for (int value : removed) {
            reference.erase(value);
        }
        KINLINE_CHECK(DumpSet(set) == DumpStdSet(reference));
        KINLINE_CHECK(set.size() == reference.size());
        if (returned != set.end()) {
            KINLINE_CHECK(std::find(removed.begin(), removed.end(), *returned) ==
                          removed.end());
        }
    }
    // 空区间：内联位置与堆位置。
    {
        IntSet set;
        std::unordered_set<int> reference;
        for (int i = 0; i < 12; ++i) {
            set.insert(i);
            reference.insert(i);
        }
        auto inline_first = set.begin();
        auto inline_same = set.erase(inline_first, inline_first);
        KINLINE_CHECK(inline_same == inline_first);
        KINLINE_CHECK(set.size() == 12);
        auto heap_first = set.begin();
        for (int i = 0; i < 10; ++i) {
            ++heap_first;
        }
        auto heap_same = set.erase(heap_first, heap_first);
        KINLINE_CHECK(heap_same == heap_first);
        KINLINE_CHECK(set.size() == 12);
        KINLINE_CHECK(DumpSet(set) == DumpStdSet(reference));
    }
    // 全区间：内联 + 堆一次删空。
    {
        IntSet set;
        for (int i = 0; i < 12; ++i) {
            set.insert(i);
        }
        auto returned = set.erase(set.begin(), set.end());
        KINLINE_CHECK(returned == set.end());
        KINLINE_CHECK(set.empty());
        KINLINE_CHECK(set.begin() == set.end());
    }
    // 内联 -> 堆跨界区间。
    {
        IntSet set;
        std::unordered_set<int> reference;
        for (int i = 0; i < 12; ++i) {
            set.insert(i);
            reference.insert(i);
        }
        auto first = set.begin();
        for (int i = 0; i < 5; ++i) {
            ++first;
        }
        auto last = first;
        for (int i = 0; i < 5; ++i) {
            ++last;
        }
        std::vector<int> removed;
        for (auto it = first; it != last; ++it) {
            removed.push_back(*it);
        }
        auto returned = set.erase(first, last);
        for (int value : removed) {
            reference.erase(value);
        }
        KINLINE_CHECK(DumpSet(set) == DumpStdSet(reference));
        KINLINE_CHECK(set.size() == reference.size());
        if (returned != set.end()) {
            KINLINE_CHECK(std::find(removed.begin(), removed.end(), *returned) ==
                          removed.end());
        }
    }
    // 跨桶区间：40 个元素删前 20 个，再整体删空。
    {
        IntSet set;
        std::unordered_set<int> reference;
        for (int i = 0; i < 40; ++i) {
            set.insert(i);
            reference.insert(i);
        }
        auto last = set.begin();
        for (int i = 0; i < 20; ++i) {
            ++last;
        }
        std::vector<int> removed;
        for (auto it = set.begin(); it != last; ++it) {
            removed.push_back(*it);
        }
        (void)set.erase(set.begin(), last);
        for (int value : removed) {
            reference.erase(value);
        }
        KINLINE_CHECK(set.size() == reference.size());
        KINLINE_CHECK(DumpSet(set) == DumpStdSet(reference));
        (void)set.erase(set.begin(), set.end());
        KINLINE_CHECK(set.empty());
    }
}

void TestSetInsertRange() {
    Announce("unordered_set insert(first,last): empty/1/8/20/duplicate");

    // 空区间：容器保持不变。
    {
        IntSet set;
        const std::vector<int> values;
        set.insert(values.begin(), values.end());
        KINLINE_CHECK(set.empty());
        KINLINE_CHECK(set.size() == 0);
        KINLINE_CHECK(set.begin() == set.end());
    }

    // 单元素区间。
    {
        IntSet set;
        const std::vector<int> values{42};
        set.insert(values.begin(), values.end());
        KINLINE_CHECK(set.size() == 1);
        KINLINE_CHECK(set.contains(42));
    }

    // 8 个元素：恰好填满内联容量（N=8）。
    {
        IntSet set;
        std::unordered_set<int> reference;
        std::vector<int> values;
        for (int i = 0; i < 8; ++i) {
            values.push_back(i);
            reference.insert(i);
        }
        set.insert(values.begin(), values.end());
        KINLINE_CHECK(set.size() == 8);
        KINLINE_CHECK(DumpSet(set) == DumpStdSet(reference));
    }

    // 20 个元素：跨内联→堆迁移边界，逐值校验。
    {
        IntSet set;
        std::unordered_set<int> reference;
        std::vector<int> values;
        for (int i = 0; i < 20; ++i) {
            values.push_back(i);
            reference.insert(i);
        }
        set.insert(values.begin(), values.end());
        KINLINE_CHECK(set.size() == 20);
        KINLINE_CHECK(DumpSet(set) == DumpStdSet(reference));
        for (int i = 0; i < 20; ++i) {
            KINLINE_CHECK(set.contains(i));
        }
    }

    // 重复元素：区间插入跳过已有值，与 std 一致。
    {
        IntSet set;
        std::unordered_set<int> reference;
        set.insert(2);
        reference.insert(2);
        const std::vector<int> values{3, 1, 3, 2, 1};
        set.insert(values.begin(), values.end());
        reference.insert(values.begin(), values.end());
        KINLINE_CHECK(set.size() == 3);
        KINLINE_CHECK(DumpSet(set) == DumpStdSet(reference));
    }
}

void TestSetInsertInitializerList() {
    Announce("unordered_set insert(initializer_list): duplicate/empty");
    // 重复元素：初始化列表插入去重，与 std 一致。
    {
        IntSet set;
        std::unordered_set<int> reference;
        set.insert({1, 2, 1, 3});
        reference.insert({1, 2, 1, 3});
        KINLINE_CHECK(set.size() == 3);
        KINLINE_CHECK(set.contains(1) && set.contains(2) && set.contains(3));
        KINLINE_CHECK(DumpSet(set) == DumpStdSet(reference));
    }
    // 空初始化列表：不改变容器。
    {
        IntSet set;
        set.insert(9);
        set.insert(std::initializer_list<int>{});
        KINLINE_CHECK(set.size() == 1);
        KINLINE_CHECK(set.contains(9));
    }
}

void TestSetRandom() {
    Announce("unordered_set random vs std::unordered_set (20k ops)");
    IntSet set;
    std::unordered_set<int> reference;
    std::mt19937 rng(20261129U);
    for (int step = 0; step < 20000; ++step) {
        const int value = static_cast<int>(rng() % 400);
        switch (rng() % 4) {
            case 0: {
                const bool inserted = set.insert(value).second;
                const bool reference_inserted = reference.insert(value).second;
                KINLINE_CHECK(inserted == reference_inserted);
                break;
            }
            case 1: {
                const std::size_t erased = set.erase(value);
                const std::size_t reference_erased = reference.erase(value);
                KINLINE_CHECK(erased == reference_erased);
                break;
            }
            case 2: {
                const auto position = set.find(value);
                const auto reference_position = reference.find(value);
                KINLINE_CHECK((position == set.end()) ==
                              (reference_position == reference.end()));
                break;
            }
            default:
                KINLINE_CHECK(set.count(value) == reference.count(value));
                break;
        }
        KINLINE_CHECK(set.size() == reference.size());
        if ((step % 997) == 0) {
            KINLINE_CHECK(DumpSet(set) == DumpStdSet(reference));
        }
    }
    KINLINE_CHECK(DumpSet(set) == DumpStdSet(reference));
}

void TestSetAllocations() {
    Announce("unordered_set zero-allocation <= N");
    IntSet set;
    const std::size_t before = Allocations();
    for (int i = 0; i < 8; ++i) {
        set.emplace(i);
    }
    KINLINE_CHECK(set.size() == 8);
    KINLINE_CHECK(Allocations() == before);
    set.emplace(8);
    KINLINE_CHECK(Allocations() > before);

    set.clear();
    const std::size_t after_clear = Allocations();
    for (int i = 0; i < 8; ++i) {
        set.emplace(i);
    }
    KINLINE_CHECK(set.size() == 8);
    KINLINE_CHECK(Allocations() == after_clear);
}

void TestMapSetAliases() {
    Announce("KInlineMap / KInlineSet aliases");
    static_assert(
        std::is_same<go2cpp::container::KInlineMap<int, int, 4>,
                     go2cpp::container::KInlineUnorderedMap<int, int, 4>>::value,
        "KInlineMap 必须是 KInlineUnorderedMap 的别名");
    static_assert(
        std::is_same<go2cpp::container::KInlineSet<int, 4>,
                     go2cpp::container::KInlineUnorderedSet<int, 4>>::value,
        "KInlineSet 必须是 KInlineUnorderedSet 的别名");

    go2cpp::container::KInlineMap<int, int, 4> map;
    go2cpp::container::KInlineSet<int, 4> set;
    map[1] = 10;
    map[2] = 20;
    set.insert(1);
    set.insert(2);
    KINLINE_CHECK(map.size() == 2);
    KINLINE_CHECK(map.at(1) == 10);
    KINLINE_CHECK(set.contains(2));
    KINLINE_CHECK(!set.contains(3));
    go2cpp::container::KInlineUnorderedMap<int, int, 4> assignment_source;
    assignment_source[1] = 10;
    map = assignment_source;
    KINLINE_CHECK(map.size() == 1);
}

void TestVectorAdapter() {
    Announce("KInlineVector as priority_queue container");
    using Vector = go2cpp::KInlineVector<int, 8>;
    DispatchPriorityQueueCheck<Vector>();

    // 泛型容器场景：同一函数模板对 std::vector 与 KInlineVector 均可实例化。
    auto fill = [](auto& container) {
        for (int i = 0; i < 12; ++i) {
            container.push_back(i);
        }
    };
    std::vector<int> std_vector;
    Vector inline_vector;
    fill(std_vector);
    fill(inline_vector);
    KINLINE_CHECK(std_vector.size() == inline_vector.size());
    KINLINE_CHECK(std_vector.back() == inline_vector.back());
}

void TestSizeof() {
    Announce("sizeof report");
    std::printf(
        "[kinline] sizeof: Deque<int,64>=%zu List<int,8>=%zu String<15>=%zu "
        "Queue<int,64>=%zu Stack<int,64>=%zu KInlineVector<int,8>=%zu\n",
        sizeof(go2cpp::container::KInlineDeque<int, 64>),
        sizeof(go2cpp::container::KInlineList<int, 8>),
        sizeof(go2cpp::container::KInlineString<15>),
        sizeof(go2cpp::container::KInlineQueue<int, 64>),
        sizeof(go2cpp::container::KInlineStack<int, 64>),
        sizeof(go2cpp::KInlineVector<int, 8>));
}

void TestStress() {
    Announce("stress: 1M operations");
    go2cpp::container::KInlineDeque<int, 64> deque;
    std::size_t sink = 0;
    for (int i = 0; i < 1000000; ++i) {
        deque.push_back(i);
        if (deque.size() > 128) {
            sink += static_cast<std::size_t>(deque.front());
            deque.pop_front();
        }
    }
    KINLINE_CHECK(!deque.empty());

    go2cpp::container::KInlineList<int, 64> list;
    for (int i = 0; i < 200000; ++i) {
        list.push_back(i);
        if (list.size() > 128) {
            sink += static_cast<std::size_t>(list.front());
            list.pop_front();
        }
    }
    KINLINE_CHECK(!list.empty());

    go2cpp::container::KInlineString<32> string;
    for (int i = 0; i < 200000; ++i) {
        string.append("x", 1);
        if (string.size() >= 32) {
            sink += string.size();
            string.clear();
        }
    }
    KINLINE_CHECK(sink > 0);
}

// ==== 追加：STL 语义对齐测试（异常安全 / const / noexcept / 边界 / 接口） ====

/// @brief 可控制抛异常时机的元素类型：计数为 0 时下一次对应操作抛。
struct ThrowControl {
    static inline int copies = -1;        ///< -1 永不抛；0 下一次拷贝抛；>0 递减
    static inline int moves = -1;         ///< 移动构造
    static inline int constructions = -1; ///< 默认构造
    static void Reset() {
        copies = -1;
        moves = -1;
        constructions = -1;
    }
};

struct ThrowingType {
    int value = 0;

    ThrowingType() { MaybeThrow(ThrowControl::constructions); }
    explicit ThrowingType(int v) : value(v) {}
    ThrowingType(const ThrowingType& other) : value(other.value) {
        MaybeThrow(ThrowControl::copies);
    }
    ThrowingType(ThrowingType&& other) : value(other.value) {
        MaybeThrow(ThrowControl::moves);
    }
    ThrowingType& operator=(const ThrowingType&) = default;
    ThrowingType& operator=(ThrowingType&&) = default;
    ~ThrowingType() = default;

    static void MaybeThrow(int& counter) {
        if (counter == 0) {
            throw std::runtime_error("ThrowingType: injected failure");
        }
        if (counter > 0) {
            --counter;
        }
    }
};

/// @brief 大于块尺寸（默认 512B）的大对象。
struct BigElement {
    char payload[1024];
    int id = 0;

    BigElement() : payload{}, id(0) {}
    explicit BigElement(int v) : payload{}, id(v) { payload[0] = static_cast<char>(v); }
    bool operator==(const BigElement& other) const {
        return id == other.id && payload[0] == other.payload[0];
    }
    bool operator!=(const BigElement& other) const { return !(*this == other); }
};

/// @brief 非平凡元素：内部 std::string（>15 字符）触发堆分配，统计存活数。
struct Counted {
    static inline int alive = 0;
    static inline long long constructed = 0;
    std::string payload;

    explicit Counted(int seed = 0) : payload(32, static_cast<char>('a' + seed % 26)) {
        ++alive;
        ++constructed;
    }
    Counted(const Counted& other) : payload(other.payload) {
        ++alive;
        ++constructed;
    }
    Counted(Counted&& other) noexcept : payload(std::move(other.payload)) {
        ++alive;
        ++constructed;
    }
    Counted& operator=(const Counted&) = default;
    Counted& operator=(Counted&&) = default;
    ~Counted() { --alive; }
    bool operator==(const Counted& other) const { return payload == other.payload; }
};

void TestExceptionSafety() {
    Announce("exception safety: push/emplace/insert/realloc");
    // deque：构造抛（内联 + 溢出后）都不改变 size。
    {
        ThrowControl::Reset();
        go2cpp::container::KInlineDeque<ThrowingType, 4> deque;
        for (int i = 0; i < 4; ++i) {
            deque.emplace_back(i);
        }
        ThrowControl::constructions = 0;
        bool threw = false;
        try {
            deque.emplace_back();  // 默认构造抛
        } catch (const std::runtime_error&) {
            threw = true;
        }
        ThrowControl::Reset();
        KINLINE_CHECK(threw);
        KINLINE_CHECK(deque.size() == 4);
        for (int i = 0; i < 4; ++i) {
            KINLINE_CHECK(deque[static_cast<std::size_t>(i)].value == i);
        }
    }
    // vector：扩容拷贝抛 → 强保证（旧元素原值）。
    {
        ThrowControl::Reset();
        go2cpp::KInlineVector<ThrowingType, 2> vector;
        vector.emplace_back(1);
        vector.emplace_back(2);
        ThrowControl::copies = 0;
        bool threw = false;
        try {
            vector.emplace_back(3);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        ThrowControl::Reset();
        KINLINE_CHECK(threw);
        KINLINE_CHECK(vector.size() == 2);
        KINLINE_CHECK(vector[0].value == 1 && vector[1].value == 2);
    }
    // list：节点构造抛 → size 不变，已有元素不变。
    {
        ThrowControl::Reset();
        go2cpp::container::KInlineList<ThrowingType, 2> list;
        list.emplace_back(1);
        ThrowControl::constructions = 0;
        bool threw = false;
        try {
            list.emplace_back();
        } catch (const std::runtime_error&) {
            threw = true;
        }
        ThrowControl::Reset();
        KINLINE_CHECK(threw);
        KINLINE_CHECK(list.size() == 1 && list.front().value == 1);
    }
    // map：value_type 构造抛 → size 不变。
    {
        ThrowControl::Reset();
        go2cpp::container::KInlineUnorderedMap<int, ThrowingType, 4> map;
        map.emplace(1, ThrowingType(10));
        ThrowingType existing(20);
        ThrowControl::copies = 0;
        bool threw = false;
        try {
            map.emplace(2, existing);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        ThrowControl::Reset();
        KINLINE_CHECK(threw);
        KINLINE_CHECK(map.size() == 1);
        KINLINE_CHECK(map.at(1).value == 10);
    }
    // string：参数错误/越界/超长（不修改对象）。
    {
        go2cpp::container::KInlineString<8> string("abc", 3);
        bool null_threw = false;
        try {
            string.assign(nullptr, 1);
        } catch (const std::invalid_argument&) {
            null_threw = true;
        }
        bool range_threw = false;
        try {
            (void)string.at(99);
        } catch (const std::out_of_range&) {
            range_threw = true;
        }
        KINLINE_CHECK(null_threw);
        KINLINE_CHECK(range_threw);
        KINLINE_CHECK(string.size() == 3 && string == "abc");
    }
}

void TestConstCorrectness() {
    Announce("const correctness: cbegin/crbegin/const 访问");
    const go2cpp::container::KInlineDeque<int, 8> deque{1, 2, 3, 4};
    static_assert(std::is_same<decltype(deque.begin()),
                               go2cpp::container::KInlineDeque<int, 8>::const_iterator>::value,
                  "const begin 必须返回 const_iterator");
    static_assert(std::is_same<decltype(deque[0]), const int&>::value,
                  "const operator[] 必须返回 const&");
    KINLINE_CHECK(std::equal(deque.cbegin(), deque.cend(), std::begin({1, 2, 3, 4})));
    KINLINE_CHECK(*deque.crbegin() == 4);
    KINLINE_CHECK(deque.front() == 1 && deque.back() == 4);
    KINLINE_CHECK(deque.at(2) == 3);

    const go2cpp::container::KInlineList<int, 4> list{5, 6, 7};
    static_assert(std::is_same<decltype(list.begin()),
                               go2cpp::container::KInlineList<int, 4>::const_iterator>::value,
                  "const list begin 必须是 const_iterator");
    KINLINE_CHECK(*list.crbegin() == 7);
    KINLINE_CHECK(list.front() == 5 && list.back() == 7);

    const go2cpp::KInlineVector<int, 4> vector{8, 9};
    static_assert(std::is_same<decltype(vector.begin()),
                               go2cpp::KInlineVector<int, 4>::const_iterator>::value,
                  "const vector begin 必须是 const_iterator");
    KINLINE_CHECK(*vector.crbegin() == 9);
    KINLINE_CHECK(vector.front() == 8 && vector.back() == 9);

    const go2cpp::container::KInlineString<15> string("const-text", 10);
    static_assert(std::is_same<decltype(string.begin()),
                               go2cpp::container::KInlineString<15>::const_iterator>::value,
                  "const string begin 必须是 const_iterator");
    KINLINE_CHECK(*string.crbegin() == 't');
    KINLINE_CHECK(string[0] == 'c' && string.back() == 't');

    const go2cpp::container::KInlineUnorderedMap<int, int, 4> map{{1, 10}, {2, 20}};
    KINLINE_CHECK(map.at(1) == 10);
    KINLINE_CHECK(map.find(2) != map.end());
    std::size_t sum = 0;
    for (auto it = map.cbegin(); it != map.cend(); ++it) {
        sum += static_cast<std::size_t>(it->second);
    }
    KINLINE_CHECK(sum == 30);

    const go2cpp::container::KInlineUnorderedSet<int, 4> set{1, 2, 3};
    KINLINE_CHECK(set.contains(2));
    std::size_t count = 0;
    for (auto it = set.cbegin(); it != set.cend(); ++it) {
        ++count;
    }
    KINLINE_CHECK(count == 3);
}

// ---------------------------------------------------------------------------
// KInlineUnorderedMap / KInlineUnorderedSet：inline_capacity()
// ---------------------------------------------------------------------------
void TestMapInlineCapacity() {
    Announce("unordered_map inline_capacity: 默认 8 / 显式 16 / N=1 边界 / const");
    using MapDefault = go2cpp::container::KInlineUnorderedMap<int, int>;
    using Map16 = go2cpp::container::KInlineUnorderedMap<int, int, 16>;
    using Map1 = go2cpp::container::KInlineUnorderedMap<int, int, 1>;
    static_assert(std::is_same<decltype(MapDefault::inline_capacity()),
                               MapDefault::size_type>::value,
                  "inline_capacity 必须返回 size_type");
    static_assert(std::is_same<MapDefault::size_type, std::size_t>::value,
                  "size_type 必须是 std::size_t");
    static_assert(noexcept(MapDefault::inline_capacity()),
                  "inline_capacity 必须是 noexcept");
    // 编译期即可求值：默认 N=8 来自模板默认实参，显式 N 原样返回。
    static_assert(MapDefault::inline_capacity() == 8, "默认内联容量必须是 8");
    static_assert(Map16::inline_capacity() == 16, "显式 N=16 必须原样返回");
    static_assert(Map1::inline_capacity() == 1, "下边界 N=1 必须原样返回");
    KINLINE_CHECK(MapDefault::inline_capacity() == 8);
    KINLINE_CHECK(Map16::inline_capacity() == 16);
    KINLINE_CHECK(Map1::inline_capacity() == 1);
    // const 对象与 const 引用均可调用；结果只依赖类型参数、不依赖实例状态。
    const MapDefault map{{1, 10}};
    const auto& map_ref = map;
    KINLINE_CHECK(map.inline_capacity() == 8);
    KINLINE_CHECK(map_ref.inline_capacity() == MapDefault::inline_capacity());
}

void TestSetInlineCapacity() {
    Announce("unordered_set inline_capacity: 默认 8 / 显式 16 / N=1 边界 / const");
    using SetDefault = go2cpp::container::KInlineUnorderedSet<int>;
    using Set16 = go2cpp::container::KInlineUnorderedSet<int, 16>;
    using Set1 = go2cpp::container::KInlineUnorderedSet<int, 1>;
    static_assert(std::is_same<decltype(SetDefault::inline_capacity()),
                               SetDefault::size_type>::value,
                  "inline_capacity 必须返回 size_type");
    static_assert(std::is_same<SetDefault::size_type, std::size_t>::value,
                  "size_type 必须是 std::size_t");
    static_assert(noexcept(SetDefault::inline_capacity()),
                  "inline_capacity 必须是 noexcept");
    static_assert(SetDefault::inline_capacity() == 8, "默认内联容量必须是 8");
    static_assert(Set16::inline_capacity() == 16, "显式 N=16 必须原样返回");
    static_assert(Set1::inline_capacity() == 1, "下边界 N=1 必须原样返回");
    KINLINE_CHECK(SetDefault::inline_capacity() == 8);
    KINLINE_CHECK(Set16::inline_capacity() == 16);
    KINLINE_CHECK(Set1::inline_capacity() == 1);
    // const 对象与 const 引用均可调用。
    const SetDefault set{1, 2};
    const auto& set_ref = set;
    KINLINE_CHECK(set.inline_capacity() == 8);
    KINLINE_CHECK(set_ref.inline_capacity() == SetDefault::inline_capacity());
}

void TestNoexceptTraits() {
    Announce("noexcept: clear/移动/swap 逐容器标注");
    using go2cpp::container::KInlineDeque;
    using go2cpp::container::KInlineList;
    using go2cpp::container::KInlineString;
    using go2cpp::container::KInlineUnorderedMap;
    using go2cpp::container::KInlineUnorderedSet;

    static_assert(noexcept(std::declval<KInlineDeque<int, 8>&>().clear()),
                  "deque clear 必须 noexcept");
    static_assert(!std::is_nothrow_move_constructible<KInlineDeque<int, 8>>::value,
                  "deque 移动构造会分配，不能 noexcept");
    static_assert(!std::is_nothrow_move_constructible<KInlineList<int, 4>>::value,
                  "list 移动构造会分配，不能 noexcept");
    static_assert(noexcept(std::declval<KInlineList<int, 4>&>().clear()),
                  "list clear 必须 noexcept");
    static_assert(!std::is_nothrow_move_constructible<
                      KInlineUnorderedMap<int, int, 4>>::value,
                  "map 移动构造会分配，不能 noexcept");
    static_assert(!std::is_nothrow_move_constructible<KInlineUnorderedSet<int, 4>>::value,
                  "set 移动构造会分配，不能 noexcept");
    static_assert(noexcept(std::declval<KInlineUnorderedMap<int, int, 4>&>().clear()),
                  "map clear 必须 noexcept");
    static_assert(noexcept(std::declval<KInlineUnorderedSet<int, 4>&>().clear()),
                  "set clear 必须 noexcept");

    static_assert(std::is_nothrow_move_constructible<KInlineString<15>>::value,
                  "string 移动构造必须 noexcept");
    static_assert(std::is_nothrow_move_assignable<KInlineString<15>>::value,
                  "string 移动赋值必须 noexcept");
    static_assert(noexcept(std::declval<KInlineString<15>&>().swap(
                      std::declval<KInlineString<15>&>())),
                  "string swap 必须 noexcept");

    static_assert(std::is_nothrow_move_constructible<go2cpp::KInlineVector<int, 4>>::value,
                  "vector<int> 移动构造应 noexcept");
    static_assert(!std::is_nothrow_move_constructible<
                      go2cpp::KInlineVector<ThrowingType, 4>>::value,
                  "vector<ThrowingType> 移动构造不能 noexcept");
    static_assert(noexcept(std::declval<go2cpp::KInlineVector<int, 4>&>().clear()),
                  "vector clear 必须 noexcept");
}

void TestBoundaries() {
    Announce("boundaries: empty / 1 / N / N+1 / 4N / 大对象");
    // 空容器 pop/at 行为（本实现抛 out_of_range，std 为 UB）。
    {
        go2cpp::container::KInlineDeque<int, 4> deque;
        bool a = false, b = false;
        try { deque.pop_back(); } catch (const std::out_of_range&) { a = true; }
        try { deque.pop_front(); } catch (const std::out_of_range&) { b = true; }
        KINLINE_CHECK(a && b);

        go2cpp::container::KInlineList<int, 4> list;
        bool c = false;
        try { list.pop_back(); } catch (const std::out_of_range&) { c = true; }
        KINLINE_CHECK(c);

        go2cpp::KInlineVector<int, 4> vector;
        bool d = false;
        try { (void)vector.pop_back(); } catch (const std::out_of_range&) { d = true; }
        KINLINE_CHECK(d);

        go2cpp::container::KInlineString<4> string;
        bool e = false;
        try { string.pop_back(); } catch (const std::out_of_range&) { e = true; }
        KINLINE_CHECK(e);

        go2cpp::container::KInlineUnorderedMap<int, int, 4> map;
        bool f = false;
        try { (void)map.at(1); } catch (const std::out_of_range&) { f = true; }
        KINLINE_CHECK(f);
        KINLINE_CHECK(map.erase(1) == 0);
    }
    // deque 的 N / N+1 / 4N 边界。
    {
        constexpr std::size_t kN = 8;
        go2cpp::container::KInlineDeque<int, kN> deque;
        std::deque<int> reference;
        for (int i = 0; i < 32; ++i) {
            deque.push_back(i);
            reference.push_back(i);
            if (i == 7 || i == 8 || i == 31) {
                KINLINE_CHECK(ToVector(deque) == ToVector(reference));
                KINLINE_CHECK(deque.size() == reference.size());
            }
        }
        while (!reference.empty()) {
            deque.pop_front();
            reference.pop_front();
            KINLINE_CHECK(ToVector(deque) == ToVector(reference));
        }
    }
    // list 的 N / N+1 / 4N。
    {
        go2cpp::container::KInlineList<int, 4> list;
        std::list<int> reference;
        for (int i = 0; i < 16; ++i) {
            list.push_back(i);
            reference.push_back(i);
            if (i == 3 || i == 4 || i == 15) {
                KINLINE_CHECK(ToVector(list) == ToVector(reference));
            }
        }
        KINLINE_CHECK(list.size() == reference.size());
    }
    // vector 的 N / N+1 / 4N。
    {
        go2cpp::KInlineVector<int, 4> vector;
        std::vector<int> reference;
        for (int i = 0; i < 16; ++i) {
            vector.push_back(i);
            reference.push_back(i);
            if (i == 3 || i == 4 || i == 15) {
                KINLINE_CHECK(ToVector(vector) == ToVector(reference));
            }
        }
        KINLINE_CHECK(vector.capacity() >= vector.size());
    }
    // string 的 N / N+1 / 4N（内联↔堆双向切换）。
    {
        go2cpp::container::KInlineString<8> string;
        for (int length : {0, 1, 8, 9, 32, 8, 0}) {
            const std::string text(static_cast<std::size_t>(length), 'x');
            string.assign(text.data(), text.size());
            KINLINE_CHECK(string.size() == text.size());
            KINLINE_CHECK(std::string(string.data(), string.size()) == text);
        }
    }
    // map/set 的 N / N+1 / 4N（内联→哈希迁移）。
    {
        go2cpp::container::KInlineUnorderedMap<int, int, 4> map;
        for (int i = 0; i < 16; ++i) {
            map.emplace(i, i * 3);
            if (i == 3 || i == 4 || i == 15) {
                for (int k = 0; k <= i; ++k) {
                    KINLINE_CHECK(map.at(k) == k * 3);
                }
            }
        }
        KINLINE_CHECK(map.size() == 16);

        go2cpp::container::KInlineUnorderedSet<int, 4> set;
        for (int i = 0; i < 16; ++i) {
            set.insert(i);
        }
        for (int i = 0; i < 16; ++i) {
            KINLINE_CHECK(set.contains(i));
        }
    }
    // 大对象（> 默认块 512B）。
    {
        go2cpp::container::KInlineDeque<BigElement, 1> deque;
        for (int i = 0; i < 6; ++i) deque.emplace_back(i);
        KINLINE_CHECK(deque.size() == 6);
        for (int i = 0; i < 6; ++i) KINLINE_CHECK(deque[static_cast<std::size_t>(i)].id == i);

        go2cpp::container::KInlineList<BigElement, 1> list;
        for (int i = 0; i < 4; ++i) list.emplace_back(i);
        KINLINE_CHECK(list.back().id == 3);

        go2cpp::KInlineVector<BigElement, 1> vector;
        for (int i = 0; i < 4; ++i) vector.emplace_back(i);
        KINLINE_CHECK(vector.front().id == 0 && vector.back().id == 3);
    }
}

void TestStlInterfaces() {
    Announce("interfaces: initializer_list / == / ADL swap / emplace");
    // initializer_list 构造与赋值。
    {
        go2cpp::container::KInlineDeque<int, 8> deque{1, 2, 3};
        KINLINE_CHECK(deque.size() == 3 && deque[2] == 3);
        deque = {4, 5, 6, 7};
        KINLINE_CHECK(deque.size() == 4 && deque.front() == 4 && deque.back() == 7);

        go2cpp::container::KInlineList<int, 4> list{1, 2, 3};
        KINLINE_CHECK(list.size() == 3 && list.back() == 3);
        list = {9, 8};
        KINLINE_CHECK(list.size() == 2 && list.front() == 9);

        go2cpp::KInlineVector<int, 4> vector{1, 2, 3};
        KINLINE_CHECK(vector.size() == 3 && vector[2] == 3);
        vector = {5, 6};
        KINLINE_CHECK(vector.size() == 2 && vector.front() == 5);

        go2cpp::container::KInlineString<8> string{'a', 'b', 'c'};
        KINLINE_CHECK(string.size() == 3 && string == "abc");
        string = {'x', 'y'};
        KINLINE_CHECK(string == "xy");

        go2cpp::container::KInlineUnorderedMap<int, int, 4> map{{1, 10}, {2, 20}};
        KINLINE_CHECK(map.size() == 2 && map.at(2) == 20);
        map = {{3, 30}};
        KINLINE_CHECK(map.size() == 1 && map.at(3) == 30);

        go2cpp::container::KInlineUnorderedSet<int, 4> set{1, 2, 3};
        KINLINE_CHECK(set.size() == 3 && set.contains(2));
        set = {7, 8};
        KINLINE_CHECK(set.size() == 2 && set.contains(8));
    }
    // == / !=（同类型）。
    {
        go2cpp::container::KInlineDeque<int, 8> a{1, 2, 3}, b{1, 2, 3}, c{1, 2};
        KINLINE_CHECK(a == b && a != c && !(a == c));
        go2cpp::container::KInlineList<int, 4> la{1, 2}, lb{1, 2}, lc{2, 1};
        KINLINE_CHECK(la == lb && la != lc);
        go2cpp::KInlineVector<int, 4> va{1, 2}, vb{1, 2}, vc{1};
        KINLINE_CHECK(va == vb && va != vc);
        go2cpp::container::KInlineString<8> sa("abc"), sb("abc"), sc("abd");
        KINLINE_CHECK(sa == sb && sa != sc);
        go2cpp::container::KInlineUnorderedMap<int, int, 4> ma{{1, 10}, {2, 20}};
        go2cpp::container::KInlineUnorderedMap<int, int, 4> mb{{2, 20}, {1, 10}};
        KINLINE_CHECK(ma == mb);
        mb.emplace(3, 30);
        KINLINE_CHECK(ma != mb);
        go2cpp::container::KInlineUnorderedSet<int, 4> ta{1, 2}, tb{2, 1}, tc{1, 3};
        KINLINE_CHECK(ta == tb && ta != tc);
    }
    // ADL swap（`using std::swap; swap(a, b)`）。
    {
        using std::swap;
        go2cpp::container::KInlineDeque<int, 8> a{1, 2}, b{3};
        swap(a, b);
        KINLINE_CHECK(a.size() == 1 && a.front() == 3 && b.size() == 2);

        go2cpp::container::KInlineList<int, 4> l1{1}, l2{2, 3};
        swap(l1, l2);
        KINLINE_CHECK(l1.size() == 2 && l2.front() == 1);

        go2cpp::KInlineVector<int, 4> v1{1}, v2{2, 3};
        swap(v1, v2);
        KINLINE_CHECK(v1.size() == 2 && v2.front() == 1);

        go2cpp::container::KInlineString<8> s1("a"), s2("longer");
        swap(s1, s2);
        KINLINE_CHECK(s1 == "longer" && s2 == "a");

        go2cpp::container::KInlineUnorderedMap<int, int, 4> m1{{1, 1}}, m2{{2, 2}, {3, 3}};
        swap(m1, m2);
        KINLINE_CHECK(m1.size() == 2 && m2.size() == 1 && m2.at(1) == 1);

        go2cpp::container::KInlineUnorderedSet<int, 4> t1{1}, t2{2, 3};
        swap(t1, t2);
        KINLINE_CHECK(t1.size() == 2 && t2.size() == 1);
    }
    // emplace 完美转发（含非平凡参数）。
    {
        struct Multi {
            int number;
            std::string text;
            Multi(int n, std::string t) : number(n), text(std::move(t)) {}
            bool operator==(const Multi& other) const {
                return number == other.number && text == other.text;
            }
        };
        go2cpp::container::KInlineDeque<Multi, 2> deque;
        deque.emplace_back(7, "seven");
        KINLINE_CHECK(deque.front().number == 7 && deque.front().text == "seven");
        go2cpp::container::KInlineList<Multi, 2> list;
        list.emplace_back(8, "eight");
        KINLINE_CHECK(list.front().text == "eight");
        go2cpp::KInlineVector<Multi, 2> vector;
        vector.emplace_back(9, "nine");
        KINLINE_CHECK(vector.front().number == 9);
        go2cpp::container::KInlineUnorderedMap<int, Multi, 2> map;
        map.emplace(1, Multi(10, "ten"));
        KINLINE_CHECK(map.at(1).text == "ten");
    }
}

void TestNonTrivialElements() {
    Announce("non-trivial: std::string 元素与构造/析构平衡");
    {
        const int alive_before = Counted::alive;
        {
            go2cpp::container::KInlineDeque<Counted, 3> deque;
            for (int i = 0; i < 10; ++i) deque.emplace_back(i);
            deque.pop_front();
            deque.pop_back();
            KINLINE_CHECK(deque.size() == 8);
            KINLINE_CHECK(deque.front().payload.size() == 32);
        }
        KINLINE_CHECK(Counted::alive == alive_before);

        {
            go2cpp::container::KInlineList<Counted, 3> list;
            for (int i = 0; i < 10; ++i) list.emplace_back(i);
            list.erase(++list.begin());
            KINLINE_CHECK(list.size() == 9);
        }
        KINLINE_CHECK(Counted::alive == alive_before);

        {
            go2cpp::KInlineVector<Counted, 3> vector;
            for (int i = 0; i < 10; ++i) vector.emplace_back(i);
            vector.pop_back();
            KINLINE_CHECK(vector.size() == 9);
            KINLINE_CHECK(vector.front().payload.size() == 32);
        }
        KINLINE_CHECK(Counted::alive == alive_before);

        {
            go2cpp::container::KInlineUnorderedMap<int, Counted, 3> map;
            for (int i = 0; i < 10; ++i) map.emplace(i, Counted(i));
            KINLINE_CHECK(map.size() == 10);
            KINLINE_CHECK(map.at(3).payload.size() == 32);
        }
        KINLINE_CHECK(Counted::alive == alive_before);

        go2cpp::container::KInlineString<15> string;
        for (int i = 0; i < 100; ++i) {
            string.append("0123456789abcdef", 16);
            if (string.size() > 64) string.clear();
        }
        KINLINE_CHECK(string.size() <= 64);
    }
}

void TestIteratorStabilityRules() {
    Announce("iterator rules: deque/list 稳定引用、vector 扩容失效边界");
    // deque 地图模式下 push_back/push_front 不使已有元素引用失效。
    {
        go2cpp::container::KInlineDeque<int, 4> deque;
        for (int i = 0; i < 16; ++i) deque.push_back(i);
        int* address = &deque[0];
        const int value = deque[0];
        deque.push_back(99);
        deque.push_front(-1);
        KINLINE_CHECK(&deque[1] == address);
        KINLINE_CHECK(*address == value);
    }
    // list 插入/删除其他节点不使节点地址失效。
    {
        go2cpp::container::KInlineList<int, 4> list{1, 2, 3};
        auto middle = ++list.begin();
        int* address = &*middle;
        list.push_back(4);
        list.push_front(0);
        list.erase(list.begin());
        KINLINE_CHECK(&*middle == address);
        KINLINE_CHECK(*middle == 2);
    }
    // vector 未扩容时地址稳定；扩容后旧地址不可依赖（只验证新容器正确）。
    {
        go2cpp::KInlineVector<int, 4> vector;
        vector.push_back(1);
        int* address = &vector[0];
        vector.push_back(2);
        KINLINE_CHECK(&vector[0] == address);
        vector.reserve(64);
        KINLINE_CHECK(vector[0] == 1 && vector[1] == 2);
    }
}

#if defined(GO2CPP_KINLINE_TEST_ALLOC_INJECTION) && GO2CPP_KINLINE_TEST_ALLOC_INJECTION
// ---------------------------------------------------------------------------
// 分配失败注入（P2）：钩子在第 N 次裸分配前抛 std::bad_alloc，验证
// insert/emplace 的强异常保证（size/内容不变、可继续插入）与析构无泄漏。
// ---------------------------------------------------------------------------
void TestAllocationFailureInjection() {
    Announce("allocation failure injection: bad_alloc / strong guarantee");
    using Map = go2cpp::container::KInlineUnorderedMap<int, int, 4>;
    using Set = go2cpp::container::KInlineUnorderedSet<int, 4>;

    auto fill_map = [](Map& map) {
        for (int i = 0; i < 8; ++i) {
            map.emplace(i, i * 10);
        }
    };
    auto check_map = [](const Map& map, std::size_t expected_size) {
        KINLINE_CHECK(map.size() == expected_size);
        for (int i = 0; i < static_cast<int>(expected_size); ++i) {
            const auto it = map.find(i);
            KINLINE_CHECK(it != map.end() && it->second == i * 10);
        }
    };
    auto fill_set = [](Set& set) {
        for (int i = 0; i < 8; ++i) {
            set.emplace(i);
        }
    };
    auto check_set = [](const Set& set, std::size_t expected_size) {
        KINLINE_CHECK(set.size() == expected_size);
        for (int i = 0; i < static_cast<int>(expected_size); ++i) {
            KINLINE_CHECK(set.find(i) != set.end());
        }
    };

    // 1) map：第 9 个元素触发 MigrateInlineToHeap，staging（第 1 次）失败。
    {
        const std::size_t live_before = g_live_allocations;
        {
            Map map;
            fill_map(map);
            check_map(map, 8);
            ArmAllocationFailure(1);
            bool threw = false;
            try {
                map.emplace(8, 80);
            } catch (const std::bad_alloc&) {
                threw = true;
            }
            DisarmAllocationFailure();
            KINLINE_CHECK(threw);
            check_map(map, 8);
            KINLINE_CHECK(map.emplace(8, 80).second);
            KINLINE_CHECK(map.emplace(9, 90).second);
            check_map(map, 10);
            KINLINE_CHECK(map.at(8) == 80 && map.at(9) == 90);
        }
        KINLINE_CHECK(g_live_allocations == live_before);
    }

    // 2) map：Migrate 的 buckets（第 2 次）失败；已分配的 staging 须回收。
    {
        const std::size_t live_before = g_live_allocations;
        {
            Map map;
            fill_map(map);
            ArmAllocationFailure(2);
            bool threw = false;
            try {
                map.emplace(8, 80);
            } catch (const std::bad_alloc&) {
                threw = true;
            }
            DisarmAllocationFailure();
            KINLINE_CHECK(threw);
            check_map(map, 8);
            KINLINE_CHECK(map.emplace(8, 80).second);
            check_map(map, 9);
        }
        KINLINE_CHECK(g_live_allocations == live_before);
    }

    // 3) map：Migrate 的首个节点分配（第 3 次）失败；临时数组须回收。
    {
        const std::size_t live_before = g_live_allocations;
        {
            Map map;
            fill_map(map);
            ArmAllocationFailure(3);
            bool threw = false;
            try {
                map.emplace(8, 80);
            } catch (const std::bad_alloc&) {
                threw = true;
            }
            DisarmAllocationFailure();
            KINLINE_CHECK(threw);
            check_map(map, 8);
            KINLINE_CHECK(map.emplace(8, 80).second);
            check_map(map, 9);
        }
        KINLINE_CHECK(g_live_allocations == live_before);
    }

    // 4) map：16 个元素后第 17 个触发 Rehash(32)，桶数组（第 1 次）失败。
    {
        const std::size_t live_before = g_live_allocations;
        {
            Map map;
            for (int i = 0; i < 16; ++i) {
                map.emplace(i, i * 10);
            }
            check_map(map, 16);
            ArmAllocationFailure(1);
            bool threw = false;
            try {
                map.emplace(16, 160);
            } catch (const std::bad_alloc&) {
                threw = true;
            }
            DisarmAllocationFailure();
            KINLINE_CHECK(threw);
            check_map(map, 16);
            KINLINE_CHECK(map.emplace(16, 160).second);
            check_map(map, 17);
        }
        KINLINE_CHECK(g_live_allocations == live_before);
    }

    // 5) set：第 9 个元素触发 Migrate，staging（第 1 次）失败。
    {
        const std::size_t live_before = g_live_allocations;
        {
            Set set;
            fill_set(set);
            check_set(set, 8);
            ArmAllocationFailure(1);
            bool threw = false;
            try {
                set.emplace(8);
            } catch (const std::bad_alloc&) {
                threw = true;
            }
            DisarmAllocationFailure();
            KINLINE_CHECK(threw);
            check_set(set, 8);
            KINLINE_CHECK(set.emplace(8).second);
            KINLINE_CHECK(set.emplace(9).second);
            check_set(set, 10);
        }
        KINLINE_CHECK(g_live_allocations == live_before);
    }

    // 6) set：Migrate 的 buckets（第 2 次）失败。
    {
        const std::size_t live_before = g_live_allocations;
        {
            Set set;
            fill_set(set);
            ArmAllocationFailure(2);
            bool threw = false;
            try {
                set.emplace(8);
            } catch (const std::bad_alloc&) {
                threw = true;
            }
            DisarmAllocationFailure();
            KINLINE_CHECK(threw);
            check_set(set, 8);
            KINLINE_CHECK(set.emplace(8).second);
            check_set(set, 9);
        }
        KINLINE_CHECK(g_live_allocations == live_before);
    }

    // 7) map：Rehash(32) 的 nodes 数组（第 2 次分配）失败；已分配的新桶
    //    数组须回收，旧桶与 16 个元素保持不变。
    {
        const std::size_t live_before = g_live_allocations;
        {
            Map map;
            for (int i = 0; i < 16; ++i) {
                map.emplace(i, i * 10);
            }
            check_map(map, 16);
            ArmAllocationFailure(2);
            bool threw = false;
            try {
                map.emplace(16, 160);
            } catch (const std::bad_alloc&) {
                threw = true;
            }
            DisarmAllocationFailure();
            KINLINE_CHECK(threw);
            check_map(map, 16);
            KINLINE_CHECK(map.emplace(16, 160).second);
            check_map(map, 17);
        }
        KINLINE_CHECK(g_live_allocations == live_before);
    }

    // 8) map：Rehash(32) 的 bucket_ids 数组（第 3 次分配）失败；nodes 与
    //    新桶数组均须回收。
    {
        const std::size_t live_before = g_live_allocations;
        {
            Map map;
            for (int i = 0; i < 16; ++i) {
                map.emplace(i, i * 10);
            }
            check_map(map, 16);
            ArmAllocationFailure(3);
            bool threw = false;
            try {
                map.emplace(16, 160);
            } catch (const std::bad_alloc&) {
                threw = true;
            }
            DisarmAllocationFailure();
            KINLINE_CHECK(threw);
            check_map(map, 16);
            KINLINE_CHECK(map.emplace(16, 160).second);
            check_map(map, 17);
        }
        KINLINE_CHECK(g_live_allocations == live_before);
    }

    // 9) set：Rehash(32) 的 nodes 数组（第 2 次分配）失败。
    {
        const std::size_t live_before = g_live_allocations;
        {
            Set set;
            for (int i = 0; i < 16; ++i) {
                set.emplace(i);
            }
            check_set(set, 16);
            ArmAllocationFailure(2);
            bool threw = false;
            try {
                set.emplace(16);
            } catch (const std::bad_alloc&) {
                threw = true;
            }
            DisarmAllocationFailure();
            KINLINE_CHECK(threw);
            check_set(set, 16);
            KINLINE_CHECK(set.emplace(16).second);
            check_set(set, 17);
        }
        KINLINE_CHECK(g_live_allocations == live_before);
    }

    // 10) set：Rehash(32) 的 bucket_ids 数组（第 3 次分配）失败。
    {
        const std::size_t live_before = g_live_allocations;
        {
            Set set;
            for (int i = 0; i < 16; ++i) {
                set.emplace(i);
            }
            check_set(set, 16);
            ArmAllocationFailure(3);
            bool threw = false;
            try {
                set.emplace(16);
            } catch (const std::bad_alloc&) {
                threw = true;
            }
            DisarmAllocationFailure();
            KINLINE_CHECK(threw);
            check_set(set, 16);
            KINLINE_CHECK(set.emplace(16).second);
            check_set(set, 17);
        }
        KINLINE_CHECK(g_live_allocations == live_before);
    }
}
#endif  // GO2CPP_KINLINE_TEST_ALLOC_INJECTION

}  // namespace

int main() {
    std::printf("[kinline] === KInline container tests ===\n");
    TestDequeBasics();
    TestDequeRandom();
    TestDequeAllocations();
    TestDequeAlgorithms();
    TestDequeAdapters();
    TestListBasics();
    TestListRandom();
    TestListAllocations();
    TestListAlgorithms();
    TestStringBasics();
    TestStringRandom();
    TestStringAllocations();
    TestStringAlgorithms();
    TestVectorAdapter();
    TestMapBasics();
    TestMapEraseRange();
    TestMapInsertRange();
    TestMapInsertInitializerList();
    TestMapRandom();
    TestMapAllocations();
    TestSetBasics();
    TestSetEraseRange();
    TestSetInsertRange();
    TestSetInsertInitializerList();
    TestSetRandom();
    TestSetAllocations();
    TestMapSetAliases();
    TestSizeof();
    TestStress();
    TestExceptionSafety();
#if defined(GO2CPP_KINLINE_TEST_ALLOC_INJECTION) && GO2CPP_KINLINE_TEST_ALLOC_INJECTION
    TestAllocationFailureInjection();
#endif
    TestConstCorrectness();
    TestMapInlineCapacity();
    TestSetInlineCapacity();
    TestNoexceptTraits();
    TestBoundaries();
    TestStlInterfaces();
    TestNonTrivialElements();
    TestIteratorStabilityRules();

    std::printf("[kinline] checks=%zu failures=%zu\n", g_checks, g_failures);
    if (g_failures != 0) {
        return 1;
    }
    std::printf("[kinline] all checks passed\n");
    return 0;
}
