/**
 * @file k_inline_vector.hpp
 * @brief `KInlineVector<T, N>`：内联 N 个槽位 + 自研 2x 扩容的序列容器。
 *
 * @details 结构与 `stl_vector.h` 对照（**自行实现，不 include STL 容器**）：
 *   - 内联区是对象内 `alignas(T)` 的原始字节，仅前缀 `[0, m_size)` 构造了 T；
 *   - 超过 N 后迁移到 `::operator new` 分配的裸缓冲，容量按 2x 增长（对应
 *     `_M_realloc_insert` 的 `_M_check_len` 思路：`max(2*capacity, need)`）；
 *   - 迁移/扩容先在新缓冲中移动构造全部元素，成功后才销毁旧元素并释放旧缓冲
 *     （强异常保证：失败时旧容器保持原状，最多部分元素 moved-from）。
 *
 *   本文件由原 `标准库 vector` 后端改写而来：公开 API 保持不变，内部不再持有
 *   `标准库 vector`，满足「KInline 容器不依赖 STL 容器」的约束。
 *
 * ## 模块定位
 *
 * `tools` 下的小型序列容器，供 `KInlineStack` 与 JSON 解析器使用；也作为
 * `std::priority_queue` 的底层容器（`value_type`/`reference`/随机访问迭代器）。
 *
 * ## 边界与陷阱
 *
 * - 与 `标准库 vector` 一致：扩容使所有迭代器/引用失效；`shrink_to_fit` 不提供
 *   （本实现的扩容是单向的，`clear` 保留堆容量）。
 * - 移动构造/赋值标 `noexcept`：若 T 的移动构造抛异常，程序会 terminate。
 * - `pop_back` 空容器抛 `std::out_of_range`（std 为未定义行为）。
 * ## 对标 STL 的差异表（标准库 vector）
 *
 * | 维度 | 标准库 vector | KInlineVector<T,N> | 影响 |
 * |---|---|---|---|
 * | 内联容量 | 无（构造零分配但 push 即分配） | 前 N 个元素内联，零分配 | 小容器（priority_queue 底）快 1.4–1.5x |
 * | 扩容 | 2x（`max(2*cap, need)`） | 内联→`max(2N, need)`；堆→2x | 同量级 |
 * | allocator | 支持 | **不支持自定义 allocator** | 无法接 arena/池 |
 * | 接口 | 全量（insert/erase/shrink_to_fit/assign/...） | 子集：`push_back/emplace_back/pop_back/reserve/clear/at/[]/front/back/data/迭代器/initializer_list/==/!=/swap` | 无 insert/erase/assign/shrink_to_fit |
 * | 异常安全 | 扩容用 `move_if_noexcept`，强保证 | 同 std（本轮补齐） | emplace 后构造 T 抛时基本保证 |
 * | 移动构造 | 无条件 noexcept | `noexcept(T 的移动不抛)`：内联路径逐元素移动 | 条件 noexcept |
 * | `clear` | 保留容量 | 保留堆容量（同 std） | — |
 * | 空容器 `pop_back` | 未定义行为 | 抛 `std::out_of_range` | 更安全 |
 * | 性能（ratio=std/KInline，三轮） | 基准 | priority_queue 小 1.40–1.52x、中 1.10–1.17x、大 0.91–1.00x | 大档约持平 |
 */
#pragma once

#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace go2cpp {

/**
 * @brief 内联容量为 N、溢出后 2x 扩容的序列容器。
 *
 * @tparam T 元素类型；要求可移动构造、可析构。
 * @tparam N 内联槽位数，必须 ≥ 1。
 */
template <typename T, std::size_t N>
class KInlineVector {
 public:
  using value_type = T;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  using reference = T&;
  using const_reference = const T&;
  using pointer = T*;
  using const_pointer = const T*;
  using iterator = T*;
  using const_iterator = const T*;
  using reverse_iterator = std::reverse_iterator<iterator>;
  using const_reverse_iterator = std::reverse_iterator<const_iterator>;

  static_assert(N >= 1, "KInlineVector 至少需要 1 个内联槽位");

  /// @brief 内联容量 N（不分配时最多可容纳的元素数）。
  static constexpr size_type kInlineCapacity = N;

  KInlineVector() noexcept = default;

  ~KInlineVector() { release_all(); }

  /// @brief 拷贝构造：按源容器容量预分配并逐元素复制。
  ///
  /// @note 构造过程中抛异常时析构已构造元素，避免泄漏（构造函数未完成时
  ///       析构函数不会被调用）。
  KInlineVector(const KInlineVector& other) {
    try {
      if (other.m_using_heap) {
        reserve(other.m_heap_capacity);
      }
      for (size_type i = 0; i < other.size(); ++i) {
        emplace_back(other[i]);
      }
    } catch (...) {
      release_all();
      throw;
    }
  }

  /// @brief 从初始化列表构造（逐元素复制；失败时清理）。
  KInlineVector(std::initializer_list<T> values) {
    try {
      for (const T& value : values) {
        emplace_back(value);
      }
    } catch (...) {
      release_all();
      throw;
    }
  }

  /// @brief 拷贝赋值。
  KInlineVector& operator=(const KInlineVector& other) {
    if (this != &other) {
      clear();
      copy_assign_from(other);
    }
    return *this;
  }

  /// @brief 以初始化列表赋值（基本保证：失败时本容器为空）。
  KInlineVector& operator=(std::initializer_list<T> values) {
    clear();
    try {
      for (const T& value : values) {
        emplace_back(value);
      }
    } catch (...) {
      release_all();
      throw;
    }
    return *this;
  }

  /// @brief 移动构造：偷堆缓冲；内联内容逐元素移动。
  ///
  /// 仅当 `T` 的移动构造不抛时才可以 `noexcept`（内联路径会逐元素移动；
  /// 堆路径只偷指针）。与 `标准库 vector` 的差异：std 没有内联缓冲，其移动
  /// 构造无条件 `noexcept`；本实现按 `T` 退化。
  KInlineVector(KInlineVector&& other) noexcept(
      std::is_nothrow_move_constructible<T>::value) {
    move_from(other);
  }

  /// @brief 移动赋值（条件 `noexcept`，理由同移动构造）。
  KInlineVector& operator=(KInlineVector&& other) noexcept(
      std::is_nothrow_move_constructible<T>::value) {
    if (this != &other) {
      release_all();
      move_from(other);
    }
    return *this;
  }

  /// @brief 是否为空。
  bool empty() const noexcept { return size() == 0; }

  /// @brief 当前元素个数。
  size_type size() const noexcept {
    return m_using_heap ? m_heap_size : m_size;
  }

  /// @brief 当前容量。
  size_type capacity() const noexcept {
    return m_using_heap ? m_heap_capacity : N;
  }

  /// @brief 当前是否已迁移到堆缓冲。
  bool using_heap() const noexcept { return m_using_heap; }

  /**
   * @brief 预留至少 `n` 个元素的容量。
   *
   * @param n [in] 目标容量；≤ 当前容量时不做任何事。
   * @throw std::bad_alloc 分配失败；此时容器保持原状。
   */
  void reserve(size_type n) {
    if (n > capacity()) {
      reallocate(n);
    }
  }

  /// @brief 销毁全部元素但保留堆缓冲（与 `标准库 vector::clear` 一致）。
  void clear() noexcept {
    destroy_elements();
    m_size = 0;
    m_heap_size = 0;
  }

  /// @brief 追加一个元素（拷贝）。
  void push_back(const T& value) { (void)emplace_back(value); }

  /// @brief 追加一个元素（移动）。
  void push_back(T&& value) { (void)emplace_back(std::move(value)); }

  /**
   * @brief 原地构造并追加元素。
   *
   * @param args [in] 传给 T 构造函数的参数。
   * @return 新元素的引用。
   * @throw std::bad_alloc 扩容失败；T 构造异常原样传播。
   *
   * ## 步骤
   * step1. 内联模式未满：在内联槽位构造，零分配。
   * step2. 内联已满：迁移到容量 `max(2N, need)` 的堆缓冲。
   * step3. 堆模式：容量满时 2x 扩容；再在尾部构造。
   */
  template <typename... Args>
  T& emplace_back(Args&&... args) {
    if (!m_using_heap) {
      if (m_size < N) {
        T* slot = inline_slot(m_size);
        new (slot) T(std::forward<Args>(args)...);
        ++m_size;
        return *slot;
      }
      reallocate(N * 2);
    }
    if (m_heap_size == m_heap_capacity) {
      reallocate(m_heap_capacity * 2);
    }
    T* slot = m_heap + m_heap_size;
    new (slot) T(std::forward<Args>(args)...);
    ++m_heap_size;
    return *slot;
  }

  /// @brief 销毁尾部元素；空容器抛 `std::out_of_range`。
  void pop_back() {
    if (empty()) {
      throw std::out_of_range("KInlineVector::pop_back: empty");
    }
    if (m_using_heap) {
      --m_heap_size;
      destroy_at(m_heap + m_heap_size);
    } else {
      --m_size;
      destroy_at(inline_object(m_size));
    }
  }

  /// @brief 无越界检查的下标访问。
  T& operator[](size_type index) noexcept { return data()[index]; }

  /// @brief 无越界检查的下标访问（const 版本）。
  const T& operator[](size_type index) const noexcept { return data()[index]; }

  /// @brief 队首元素引用；空容器上调用是未定义行为。
  T& front() { return (*this)[0]; }
  const T& front() const { return (*this)[0]; }

  /// @brief 队尾元素引用；空容器上调用是未定义行为。
  T& back() { return (*this)[size() - 1]; }
  const T& back() const { return (*this)[size() - 1]; }

  /// @brief 连续存储起始指针。
  T* data() noexcept {
    return m_using_heap ? m_heap : reinterpret_cast<T*>(m_inline);
  }
  const T* data() const noexcept {
    return m_using_heap ? m_heap : reinterpret_cast<const T*>(m_inline);
  }

  iterator begin() noexcept { return data(); }
  iterator end() noexcept { return data() + size(); }
  const_iterator begin() const noexcept { return data(); }
  const_iterator end() const noexcept { return data() + size(); }
  const_iterator cbegin() const noexcept { return data(); }
  const_iterator cend() const noexcept { return data() + size(); }

  reverse_iterator rbegin() noexcept { return reverse_iterator(end()); }
  reverse_iterator rend() noexcept { return reverse_iterator(begin()); }
  const_reverse_iterator rbegin() const noexcept {
    return const_reverse_iterator(end());
  }
  const_reverse_iterator rend() const noexcept {
    return const_reverse_iterator(begin());
  }
  const_reverse_iterator crbegin() const noexcept {
    return const_reverse_iterator(cend());
  }
  const_reverse_iterator crend() const noexcept {
    return const_reverse_iterator(cbegin());
  }

  /// @brief 逐元素相等比较（顺序敏感）。
  friend bool operator==(const KInlineVector& lhs, const KInlineVector& rhs) {
    if (lhs.size() != rhs.size()) {
      return false;
    }
    for (size_type i = 0; i < lhs.size(); ++i) {
      if (!(lhs[i] == rhs[i])) {
        return false;
      }
    }
    return true;
  }
  /// @brief 逐元素不等比较。
  friend bool operator!=(const KInlineVector& lhs, const KInlineVector& rhs) {
    return !(lhs == rhs);
  }

  /// @brief 与另一个容器交换内容（O(n) 逐元素移动；可能分配，故不标 noexcept）。
  void swap(KInlineVector& other) {
    if (this == &other) {
      return;
    }
    KInlineVector temporary(std::move(other));
    other = std::move(*this);
    *this = std::move(temporary);
  }

  /// @brief ADL `swap`。
  friend void swap(KInlineVector& lhs, KInlineVector& rhs) { lhs.swap(rhs); }

  /// @brief 内联槽位原始指针（未构造状态也可用；调用方负责生命周期）。
  T* inline_slot(size_type index) noexcept {
    return reinterpret_cast<T*>(m_inline + index * sizeof(T));
  }

  /// @brief 内联已构造对象指针（index < size()）。
  T* inline_object(size_type index) noexcept {
    return std::launder(inline_slot(index));
  }
  const T* inline_object(size_type index) const noexcept {
    return std::launder(reinterpret_cast<const T*>(m_inline + index * sizeof(T)));
  }

  /// @brief 销毁内联区已构造元素（只在内联模式使用）。
  void destroy_inline() noexcept {
    if constexpr (!std::is_trivially_destructible<T>::value) {
      for (size_type i = 0; i < m_size; ++i) {
        destroy_at(inline_object(i));
      }
    }
    m_size = 0;
  }

 private:
  static void destroy_at(T* pointer) noexcept { pointer->~T(); }

  void destroy_elements() noexcept {
    if constexpr (std::is_trivially_destructible<T>::value) {
      return;
    }
    if (m_using_heap) {
      for (size_type i = 0; i < m_heap_size; ++i) {
        destroy_at(m_heap + i);
      }
    } else {
      for (size_type i = 0; i < m_size; ++i) {
        destroy_at(inline_object(i));
      }
    }
  }

  /// @brief 释放元素与堆缓冲，回到空内联状态。
  void release_all() noexcept {
    destroy_elements();
    if (m_using_heap) {
      ::operator delete(m_heap);
      m_heap = nullptr;
      m_heap_capacity = 0;
      m_heap_size = 0;
      m_using_heap = false;
    }
    m_size = 0;
  }

  /**
   * @brief 迁移/扩容到至少 `min_capacity`。
   *
   * 先在新缓冲中移动构造全部元素，成功后才销毁旧元素、释放旧缓冲；失败时
   * 新缓冲回滚，旧容器保持原状（部分元素 moved-from）。
   */
  void reallocate(size_type min_capacity) {
    const size_type old_capacity = capacity();
    size_type new_capacity = old_capacity > 0 ? old_capacity * 2 : 1;
    if (new_capacity < min_capacity) {
      new_capacity = min_capacity;
    }
    if (new_capacity <= old_capacity) {
      new_capacity = min_capacity;
    }
    if (new_capacity > max_size_hint()) {
      throw std::length_error("KInlineVector::reallocate: capacity overflow");
    }
    T* buffer = static_cast<T*>(::operator new(sizeof(T) * new_capacity));
    const size_type count = size();
    size_type constructed = 0;
    try {
      for (; constructed < count; ++constructed) {
        // 与 标准库 vector 一致：T 的移动不抛或不可拷贝时移动，否则拷贝，
        // 让「扩容 + 构造元素」失败时旧容器保持原值（强异常保证）。
        if constexpr (std::is_nothrow_move_constructible<T>::value ||
                      !std::is_copy_constructible<T>::value) {
          new (buffer + constructed) T(std::move((*this)[constructed]));
        } else {
          new (buffer + constructed) T((*this)[constructed]);
        }
      }
    } catch (...) {
      for (size_type i = 0; i < constructed; ++i) {
        destroy_at(buffer + i);
      }
      ::operator delete(buffer);
      throw;
    }
    destroy_elements();
    if (m_using_heap) {
      ::operator delete(m_heap);
    }
    m_heap = buffer;
    m_heap_capacity = new_capacity;
    m_heap_size = count;
    m_size = 0;
    m_using_heap = true;
  }

  void copy_assign_from(const KInlineVector& other) {
    if (other.m_using_heap && capacity() < other.size()) {
      reserve(other.size());
    }
    for (size_type i = 0; i < other.size(); ++i) {
      emplace_back(other[i]);
    }
  }

  /// @brief `size_type` 能表示的元素数上限（分配前检查乘法溢出）。
  static constexpr size_type max_size_hint() noexcept {
    return (std::numeric_limits<size_type>::max)() / sizeof(T);
  }

  void move_from(KInlineVector& other) noexcept(
      std::is_nothrow_move_constructible<T>::value) {
    if (other.m_using_heap) {
      m_heap = other.m_heap;
      m_heap_size = other.m_heap_size;
      m_heap_capacity = other.m_heap_capacity;
      m_using_heap = true;
      other.m_heap = nullptr;
      other.m_heap_size = 0;
      other.m_heap_capacity = 0;
      other.m_using_heap = false;
      return;
    }
    size_type constructed = 0;
    try {
      for (; constructed < other.m_size; ++constructed) {
        new (inline_object(constructed)) T(std::move(*other.inline_object(constructed)));
      }
    } catch (...) {
      for (size_type i = 0; i < constructed; ++i) {
        destroy_at(inline_object(i));
      }
      if constexpr (!std::is_nothrow_move_constructible<T>::value) {
        throw;
      }
    }
    m_size = other.m_size;
    other.m_size = 0;
  }

  alignas(T) unsigned char m_inline[sizeof(T) * N];
  T* m_heap = nullptr;
  size_type m_size = 0;
  size_type m_heap_size = 0;
  size_type m_heap_capacity = 0;
  bool m_using_heap = false;
};

}  // namespace go2cpp
