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
 */
#pragma once

#include <cstddef>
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

  static_assert(N >= 1, "KInlineVector 至少需要 1 个内联槽位");

  /// @brief 内联容量 N（不分配时最多可容纳的元素数）。
  static constexpr size_type kInlineCapacity = N;

  KInlineVector() noexcept = default;

  ~KInlineVector() { release_all(); }

  /// @brief 拷贝构造：按源容器容量预分配并逐元素复制。
  KInlineVector(const KInlineVector& other) {
    if (other.m_using_heap) {
      reserve(other.m_heap_capacity);
    }
    for (size_type i = 0; i < other.size(); ++i) {
      emplace_back(other[i]);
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

  /// @brief 移动构造：偷堆缓冲；内联内容逐元素移动。
  KInlineVector(KInlineVector&& other) noexcept { move_from(other); }

  /// @brief 移动赋值。
  KInlineVector& operator=(KInlineVector&& other) noexcept {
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
    T* buffer = static_cast<T*>(::operator new(sizeof(T) * new_capacity));
    const size_type count = size();
    size_type constructed = 0;
    try {
      for (; constructed < count; ++constructed) {
        new (buffer + constructed) T(std::move((*this)[constructed]));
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

  void move_from(KInlineVector& other) noexcept {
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
    for (size_type i = 0; i < other.m_size; ++i) {
      new (inline_object(i)) T(std::move(*other.inline_object(i)));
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
