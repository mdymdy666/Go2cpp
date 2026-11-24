/**
 * @file k_inline_stack.hpp
 * @brief `KInlineStack<T, N>`：以 `KInlineDeque<T, N>` 为底层的栈适配器。
 *
 * @details 对齐 `std::stack` 的接口（`push/emplace/pop/top/size/empty`），底层
 *   复用 `KInlineDeque` 的内联容量与块链溢出。≤N 个元素时零堆分配。
 *   与 `std::stack` 一样，`pop()` 返回 `void`、空容器上调用是未定义行为；
 *   本实现选择抛 `std::out_of_range` 便于定位。
 *
 *   注意：仓库里已有一份 `go2cpp::KInlineStack`（`tools/k_inline_stack.hpp`，
 *   基于 `KInlineVector`，供 JSON 解析器使用）。本类是 `go2cpp::container`
 *   命名空间下、与 STL 容器适配器对齐的版本，两者互不影响；不要混淆。
 *
 * ## 模块定位
 *
 * `container` 模块的容器适配器；用于小深度栈。上游是业务代码；下游是
 * `KInlineDeque`。不依赖运行时。
 *
 * ## 本文件定义什么
 *
 * - `KInlineStack<T, N>`：成员类型 `value_type/reference/const_reference/
 *   size_type/container_type` 齐全，可直接作为 `std::stack` 的模板实参。
 *
 * ## 边界与陷阱
 *
 * - 不提供迭代器（与 `std::stack` 一致）；需要遍历请用 `container()` 扩展。
 * - `pop()` 空栈抛 `std::out_of_range`（`std::stack` 为未定义行为）。
 * ## 对标 STL 的差异表（std::stack）
 *
 * | 维度 | std::stack | KInlineStack<T,N> | 影响 |
 * |---|---|---|---|
 * | 底层容器 | 模板参数 `Container`（默认 deque） | **固定** `KInlineDeque<T,N>` | 不能换 vector/list 底 |
 * | allocator | 随底层容器 | **不支持自定义 allocator** | — |
 * | 接口 | push/emplace/pop/top/size/empty/swap/==/!= | 同 + `clear()` / `container()` 扩展 | — |
 * | 空栈 pop | 未定义行为 | 抛 `std::out_of_range`（std::stack::pop 返回 void） | 更安全 |
 * | swap | 随底层（O(1) noexcept） | 底层 deque O(n)，**非 noexcept** | 大栈交换比 std 慢 |
 * | 性能 | 基准 | 由 `KInlineDeque` 决定（小 1.4–1.6x / 中 1.2x / 大 1.0x） | — |
 */
#pragma once

#include <cstddef>
#include <utility>

#include "go2cpp/container/k_inline_deque.hpp"

namespace go2cpp::container {

/**
 * @brief 内联容量 `N` 的 LIFO 栈适配器。
 *
 * @tparam T 元素类型；要求可移动构造、可析构。
 * @tparam N 内联元素个数，默认 `KInlineDefaultCapacity<T>()`。
 */
template <typename T, std::size_t N = KInlineDefaultCapacity<T>()>
class KInlineStack {
public:
    using value_type = T;
    using reference = T&;
    using const_reference = const T&;
    using size_type = std::size_t;
    using container_type = KInlineDeque<T, N>;

    /// @brief 构造空栈（零分配）。
    KInlineStack() = default;

    KInlineStack(const KInlineStack&) = default;
    KInlineStack& operator=(const KInlineStack&) = default;
    KInlineStack(KInlineStack&&) = default;
    KInlineStack& operator=(KInlineStack&&) = default;
    ~KInlineStack() = default;

    /// @brief 入栈（拷贝）。
    void push(const T& value) { m_data.push_back(value); }
    /// @brief 入栈（移动）。
    void push(T&& value) { m_data.push_back(std::move(value)); }
    /// @brief 原地构造并入栈。
    template <typename... Args>
    void emplace(Args&&... args) {
        m_data.emplace_back(std::forward<Args>(args)...);
    }

    /// @brief 出栈；空栈抛 `std::out_of_range`。
    void pop() { m_data.pop_back(); }

    /// @brief 栈顶元素引用；空栈上调用是未定义行为。
    reference top() { return m_data.back(); }
    const_reference top() const { return m_data.back(); }

    /// @brief 元素个数。
    size_type size() const noexcept { return m_data.size(); }
    /// @brief 是否为空。
    bool empty() const noexcept { return m_data.empty(); }
    /// @brief 清空并释放堆块。
    void clear() noexcept { m_data.clear(); }

    /// @brief 与另一个栈交换内容（底层 deque 的 swap 可能分配，故不标 noexcept）。
    void swap(KInlineStack& other) { m_data.swap(other.m_data); }

    /// @brief 逐元素相等比较（顺序敏感）。
    friend bool operator==(const KInlineStack& lhs, const KInlineStack& rhs) {
        return lhs.m_data == rhs.m_data;
    }
    friend bool operator!=(const KInlineStack& lhs, const KInlineStack& rhs) {
        return !(lhs == rhs);
    }
    /// @brief ADL `swap`。
    friend void swap(KInlineStack& lhs, KInlineStack& rhs) { lhs.swap(rhs); }

    /// @brief 访问底层容器（扩展接口，便于遍历/调试）。
    container_type& container() noexcept { return m_data; }
    /// @brief 访问底层容器（const 版本）。
    const container_type& container() const noexcept { return m_data; }

private:
    container_type m_data;
};

}  // namespace go2cpp::container
