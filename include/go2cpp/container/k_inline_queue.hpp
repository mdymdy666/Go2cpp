/**
 * @file k_inline_queue.hpp
 * @brief `KInlineQueue<T, N>`：以 `KInlineDeque<T, N>` 为底层的队列适配器。
 *
 * @details 对齐 `std::queue` 的接口（`push/emplace/pop/front/back/size/empty`），
 *   底层复用 `KInlineDeque` 的内联容量与块链溢出。≤N 个元素时零堆分配。
 *   与 `std::queue` 一样，`pop()` 返回 `void`、空容器上调用是未定义行为；
 *   本实现选择抛 `std::out_of_range` 便于定位。
 *
 * ## 模块定位
 *
 * `container` 模块的容器适配器；用于生产者/消费者之间的小队列。上游是业务
 * 代码；下游是 `KInlineDeque`。不依赖运行时。
 *
 * ## 本文件定义什么
 *
 * - `KInlineQueue<T, N>`：成员类型 `value_type/reference/const_reference/
 *   size_type/container_type` 齐全，可直接作为 `std::queue` 的模板实参。
 *
 * ## 边界与陷阱
 *
 * - 不提供迭代器（与 `std::queue` 一致）；需要遍历请用 `container()` 扩展。
 * - `pop()` 空队列抛 `std::out_of_range`（`std::queue` 为未定义行为）。
 * ## 对标 STL 的差异表（std::queue）
 *
 * | 维度 | std::queue | KInlineQueue<T,N> | 影响 |
 * |---|---|---|---|
 * | 底层容器 | 模板参数 `Container`（默认 deque） | **固定** `KInlineDeque<T,N>` | 不能换 list 底 |
 * | allocator | 随底层容器 | **不支持自定义 allocator** | — |
 * | 接口 | push/emplace/pop/front/back/size/empty/swap/==/!= | 同 + `clear()` / `container()` 扩展 | — |
 * | 空队列 pop | 未定义行为 | 抛 `std::out_of_range` | 更安全 |
 * | swap | 随底层（O(1) noexcept） | 底层 deque O(n)，**非 noexcept** | — |
 * | 性能 | 基准 | 由 `KInlineDeque` 决定（小 1.4–1.6x / 中 1.2x / 大 1.0x） | — |
 */
#pragma once

#include <cstddef>
#include <utility>

#include "go2cpp/container/k_inline_deque.hpp"

namespace go2cpp::container {

/**
 * @brief 内联容量 `N` 的 FIFO 队列适配器。
 *
 * @tparam T 元素类型；要求可移动构造、可析构。
 * @tparam N 内联元素个数，默认 `KInlineDefaultCapacity<T>()`。
 */
template <typename T, std::size_t N = KInlineDefaultCapacity<T>()>
class KInlineQueue {
public:
    using value_type = T;
    using reference = T&;
    using const_reference = const T&;
    using size_type = std::size_t;
    using container_type = KInlineDeque<T, N>;

    /// @brief 构造空队列（零分配）。
    KInlineQueue() = default;

    /// @brief 拷贝构造（逐元素复制）。
    KInlineQueue(const KInlineQueue&) = default;
    /// @brief 拷贝赋值。
    KInlineQueue& operator=(const KInlineQueue&) = default;
    /// @brief 移动构造（逐元素移动）。
    KInlineQueue(KInlineQueue&&) = default;
    /// @brief 移动赋值。
    KInlineQueue& operator=(KInlineQueue&&) = default;
    /// @brief 析构。
    ~KInlineQueue() = default;

    /// @brief 入队（拷贝）。
    void push(const T& value) { m_data.push_back(value); }
    /// @brief 入队（移动）。
    void push(T&& value) { m_data.push_back(std::move(value)); }
    /// @brief 原地构造并入队。
    template <typename... Args>
    void emplace(Args&&... args) {
        m_data.emplace_back(std::forward<Args>(args)...);
    }

    /// @brief 出队；空队列抛 `std::out_of_range`。
    void pop() { m_data.pop_front(); }

    /// @brief 队首元素引用；空队列上调用是未定义行为。
    reference front() { return m_data.front(); }
    const_reference front() const { return m_data.front(); }
    /// @brief 队尾元素引用；空队列上调用是未定义行为。
    reference back() { return m_data.back(); }
    const_reference back() const { return m_data.back(); }

    /// @brief 元素个数。
    size_type size() const noexcept { return m_data.size(); }
    /// @brief 是否为空。
    bool empty() const noexcept { return m_data.empty(); }
    /// @brief 清空并释放堆块。
    void clear() noexcept { m_data.clear(); }

    /// @brief 与另一个队列交换内容（底层 deque 的 swap 可能分配，故不标 noexcept）。
    void swap(KInlineQueue& other) { m_data.swap(other.m_data); }

    /// @brief 逐元素相等比较（顺序敏感）。
    friend bool operator==(const KInlineQueue& lhs, const KInlineQueue& rhs) {
        return lhs.m_data == rhs.m_data;
    }
    friend bool operator!=(const KInlineQueue& lhs, const KInlineQueue& rhs) {
        return !(lhs == rhs);
    }
    /// @brief ADL `swap`。
    friend void swap(KInlineQueue& lhs, KInlineQueue& rhs) { lhs.swap(rhs); }

    /// @brief 访问底层容器（扩展接口，便于遍历/调试）。
    container_type& container() noexcept { return m_data; }
    /// @brief 访问底层容器（const 版本）。
    const container_type& container() const noexcept { return m_data; }

private:
    container_type m_data;
};

}  // namespace go2cpp::container
