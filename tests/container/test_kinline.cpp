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

void* AllocateRaw(std::size_t size) {
    ++g_allocations;
    void* pointer = std::malloc(size == 0 ? 1 : size);
    if (pointer == nullptr) {
        throw std::bad_alloc();
    }
    return pointer;
}

}  // namespace

void* operator new(std::size_t size) { return AllocateRaw(size); }
void* operator new[](std::size_t size) { return AllocateRaw(size); }
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }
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
void operator delete(void* pointer, const std::nothrow_t&) noexcept { std::free(pointer); }
void operator delete[](void* pointer, const std::nothrow_t&) noexcept { std::free(pointer); }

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
    TestMapRandom();
    TestMapAllocations();
    TestSetBasics();
    TestSetRandom();
    TestSetAllocations();
    TestMapSetAliases();
    TestSizeof();
    TestStress();

    std::printf("[kinline] checks=%zu failures=%zu\n", g_checks, g_failures);
    if (g_failures != 0) {
        return 1;
    }
    std::printf("[kinline] all checks passed\n");
    return 0;
}
