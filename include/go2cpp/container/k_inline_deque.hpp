/**
 * @file k_inline_deque.hpp
 * @brief `KInlineDeque<T, N>`：内联块 + 自研块地图的双端队列（不依赖 STL 容器）。
 *
 * @details 结构对照（**照结构自行实现，不 include、不复制 libstdc++ 代码**）：
 *   - 对照 `stl_deque.h` 的 `_Deque_iterator`（`cur/first/last/node` 四指针）：
 *     本实现用 `(m_map, m_map_start/finish, m_start_offset/m_finish_offset)`
 *     描述首尾游标，`operator[]` 用 `distance / N` 定位块、`distance % N`
 *     定位块内偏移（对应 libstdc++ 的 `__n / __deque_buf_size`）；
 *   - 对照 `_M_push_back_aux` / `_M_push_front_aux`：块尾/块首越界时分配新块，
 *     只改游标，不搬元素；
 *   - 对照 `_M_reallocate_map`：块地图指针数组按 2x 扩容，旧指针**居中搬迁**，
 *     元素地址不变；
 *   - 内联容量 `N` 同时是块大小：≤N 时只用对象内的 `m_inline` 块，零堆分配；
 *     第 N+1 个元素进入块地图（head==0 时把内联块直接挂进地图，**不搬元素**；
 *     head!=0 的环形跨界才线性化一次）。
 *
 *   与 libstdc++ 的差异：块大小固定为 `N`（libstdc++ 按 512B 选块）；地图节点
 *   用裸 `::operator new` + 手动析构；迭代器是「容器 + 逻辑下标」而非四指针，
 *   因此 `operator[]` 每次做一次除/模（N 为编译期常量，可由编译器优化）。
 *
 * ## 模块定位
 *
 * `container` 模块中的小规模双端队列：每连接/每协程的短任务队列。上游是业务
 * 代码；下游只有裸内存分配与 `<cstring>`/`<algorithm>` 算法。不依赖 STL 容器。
 *
 * ## 本文件定义什么
 *
 * - `KInlineDeque<T, N>`：与 `标准库 deque` 对齐的接口（`push/pop/emplace/
 *   insert/erase/front/back/at/operator[]/size/empty/clear/swap`），随机访问
 *   迭代器，拷贝/移动。
 * - `KInlineDefaultCapacity<T>()`：默认内联容量（`512 / sizeof(T)`，至少 1）。
 *
 * ## 阅读建议
 *
 * 先看 `m_map` 为空（纯内联）与 `EnterMapMode` 的挂载/线性化分支；再看
 * `operator[]` 的 `distance / N` 映射；最后看 `ReallocateMap` 的 2x 居中搬迁。
 *
 * ## 边界与陷阱
 *
 * - `pop_front`/`pop_back` 空容器抛 `std::out_of_range`（std 为未定义行为）。
 * - 迭代器是「容器指针 + 逻辑下标」：push/pop 后不要沿用旧下标假设；块分配/
 *   地图扩容不会搬元素，但 `push_front` 的环形线性化会让既有引用失效。
 * - `clear()` 释放全部块与地图，回到纯内联。
 * - 拷贝/移动是 O(size) 逐元素操作。
 */
#pragma once

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace go2cpp::container {

/**
 * @brief 计算默认内联容量：`512 / sizeof(T)`，结果至少为 1。
 *
 * @tparam T 元素类型。
 * @return 默认内联元素个数；`sizeof(T) >= 512` 时为 1。
 */
template <typename T>
constexpr std::size_t KInlineDefaultCapacity() noexcept {
    return (sizeof(T) >= 512) ? 1 : (512 / sizeof(T));
}

/**
 * @brief 内联块 + 2x 块地图的双端队列。
 *
 * @tparam T 元素类型；要求可移动构造、可析构。
 * @tparam N 内联元素个数，也是块大小；必须 ≥ 1；默认 `KInlineDefaultCapacity<T>()`。
 */
template <typename T, std::size_t N = KInlineDefaultCapacity<T>()>
class KInlineDeque {
    static_assert(N >= 1, "KInlineDeque 的内联容量 N 必须 >= 1");
    static_assert(std::is_move_constructible<T>::value,
                  "KInlineDeque 要求 T 可移动构造");
    static_assert(std::is_destructible<T>::value, "KInlineDeque 要求 T 可析构");

public:
    using value_type = T;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using reference = T&;
    using const_reference = const T&;
    using pointer = T*;
    using const_pointer = const T*;

private:
    using Storage = typename std::aligned_storage<sizeof(T), alignof(T)>::type;
    using Block = Storage;

    template <bool IsConst>
    class BasicIterator;

public:
    using iterator = BasicIterator<false>;
    using const_iterator = BasicIterator<true>;

    /// @brief 内联容量（也是块大小）。
    static constexpr size_type inline_capacity() noexcept { return N; }

    KInlineDeque() noexcept = default;
    ~KInlineDeque() { clear(); }

    KInlineDeque(const KInlineDeque& other) : KInlineDeque() {
        try {
            for (const T& value : other) {
                push_back(value);
            }
        } catch (...) {
            clear();
            throw;
        }
    }

    KInlineDeque& operator=(const KInlineDeque& other) {
        if (this != &other) {
            clear();
            try {
                for (const T& value : other) {
                    push_back(value);
                }
            } catch (...) {
                clear();
                throw;
            }
        }
        return *this;
    }

    KInlineDeque(KInlineDeque&& other) : KInlineDeque() { MoveFrom(other); }

    KInlineDeque& operator=(KInlineDeque&& other) {
        if (this != &other) {
            clear();
            MoveFrom(other);
        }
        return *this;
    }

    /**
     * @brief 在队尾原地构造元素。
     *
     * @param args [in] 传给 `T` 构造函数的参数。
     * @return 新元素的引用。
     * @throw std::bad_alloc 分配块/地图失败；构造异常原样传播。
     *
     * ## 步骤
     * step1. 纯内联未满：在 `m_inline` 尾部构造，零分配。
     * step2. 首次溢出：`EnterMapMode` 把内联块挂进地图（head==0 不搬元素）。
     * step3. 尾块未满：块内构造；块满则分配/复用下一块；地图尾越界则 2x 扩容。
     */
    template <typename... Args>
    reference emplace_back(Args&&... args) {
        if (!m_map) {
            if (m_size < N) {
                const size_type index = (m_inline_head + m_size) % N;
                new (&m_inline[index]) T(std::forward<Args>(args)...);
                ++m_size;
                return *std::launder(reinterpret_cast<T*>(&m_inline[index]));
            }
            EnterMapMode();
        }
        if (m_finish_offset < N) {
            new (&m_finish_block[m_finish_offset])
                T(std::forward<Args>(args)...);
            ++m_finish_offset;
            ++m_size;
            return *std::launder(reinterpret_cast<T*>(
                &m_finish_block[m_finish_offset - 1]));
        }
        PushBackNewBlock();
        new (&m_finish_block[0]) T(std::forward<Args>(args)...);
        m_finish_offset = 1;
        ++m_size;
        return *std::launder(reinterpret_cast<T*>(&m_finish_block[0]));
    }

    /**
     * @brief 在队首原地构造元素。
     *
     * @param args [in] 传给 `T` 构造函数的参数。
     * @return 新元素的引用。
     * @throw 同 `emplace_back`。
     *
     * ## 步骤
     * step1. 纯内联未满：头指针回退一格后构造，零分配。
     * step2. 首次溢出：挂载地图；`push_front` 只可能在地图块内前移或加新块。
     * step3. 首块偏移为 0 时分配/复用前一块；地图头越界则 2x 扩容。
     */
    template <typename... Args>
    reference emplace_front(Args&&... args) {
        if (!m_map) {
            if (m_size < N) {
                const size_type new_head = (m_inline_head + N - 1) % N;
                new (&m_inline[new_head]) T(std::forward<Args>(args)...);
                m_inline_head = new_head;
                ++m_size;
                return *std::launder(reinterpret_cast<T*>(&m_inline[new_head]));
            }
            EnterMapMode();
        }
        if (m_start_offset > 0) {
            --m_start_offset;
            new (&m_start_block[m_start_offset])
                T(std::forward<Args>(args)...);
            ++m_size;
            return *std::launder(reinterpret_cast<T*>(
                &m_start_block[m_start_offset]));
        }
        PushFrontNewBlock();
        --m_start_offset;
        new (&m_start_block[m_start_offset])
            T(std::forward<Args>(args)...);
        ++m_size;
        return *std::launder(reinterpret_cast<T*>(
            &m_start_block[m_start_offset]));
    }

    /// @brief 队尾追加（拷贝）；直接路径，避免返回引用计算。
    void push_back(const T& value) { PushBackImpl(value); }
    /// @brief 队尾追加（移动）。
    void push_back(T&& value) { PushBackImpl(std::move(value)); }
    /// @brief 队首插入（拷贝）。
    void push_front(const T& value) { PushFrontImpl(value); }
    /// @brief 队首插入（移动）。
    void push_front(T&& value) { PushFrontImpl(std::move(value)); }

    /// @brief 删除头部元素；空容器抛 `std::out_of_range`。
    void pop_front() {
        if (m_size == 0) {
            throw std::out_of_range("KInlineDeque::pop_front: empty");
        }
        if (!m_map) {
            DestroyStorage(m_inline[m_inline_head]);
            m_inline_head = (m_inline_head + 1) % N;
            --m_size;
            if (m_size == 0) {
                m_inline_head = 0;
            }
            return;
        }
        DestroyStorage(m_start_block[m_start_offset]);
        ++m_start_offset;
        --m_size;
        if (m_size == 0) {
            ReleaseMap();
            return;
        }
        if (m_start_offset == N) {
            ++m_map_start;
            m_start_offset = 0;
            m_start_block = m_map[m_map_start];
        }
    }

    /// @brief 删除尾部元素；空容器抛 `std::out_of_range`。
    void pop_back() {
        if (m_size == 0) {
            throw std::out_of_range("KInlineDeque::pop_back: empty");
        }
        if (!m_map) {
            const size_type index = (m_inline_head + m_size - 1) % N;
            DestroyStorage(m_inline[index]);
            --m_size;
            if (m_size == 0) {
                m_inline_head = 0;
            }
            return;
        }
        if (m_finish_offset == 0) {
            --m_map_finish;
            m_finish_offset = N;
            m_finish_block = m_map[m_map_finish];
        }
        --m_finish_offset;
        DestroyStorage(m_finish_block[m_finish_offset]);
        --m_size;
        if (m_size == 0) {
            ReleaseMap();
        }
    }

    /// @brief 取出并删除队首（扩展接口）。
    T take_front() {
        if (m_size == 0) {
            throw std::out_of_range("KInlineDeque::take_front: empty");
        }
        T value(std::move(front()));
        pop_front();
        return value;
    }

    /// @brief 取出并删除队尾（扩展接口）。
    T take_back() {
        if (m_size == 0) {
            throw std::out_of_range("KInlineDeque::take_back: empty");
        }
        T value(std::move(back()));
        pop_back();
        return value;
    }

    /// @brief 队首元素引用；空容器上调用是未定义行为。
    reference front() noexcept {
        return !m_map ? InlineElement(0)
                      : *std::launder(reinterpret_cast<T*>(
                            &m_start_block[m_start_offset]));
    }
    const_reference front() const noexcept {
        return !m_map ? InlineElement(0)
                      : *std::launder(reinterpret_cast<const T*>(
                            &m_start_block[m_start_offset]));
    }
    /// @brief 队尾元素引用；空容器上调用是未定义行为。
    reference back() noexcept {
        if (!m_map) {
            return InlineElement(m_size - 1);
        }
        if (m_finish_offset == 0) {
            return *std::launder(reinterpret_cast<T*>(
                &m_map[m_map_finish - 1][N - 1]));
        }
        return *std::launder(
            reinterpret_cast<T*>(&m_finish_block[m_finish_offset - 1]));
    }
    const_reference back() const noexcept {
        if (!m_map) {
            return InlineElement(m_size - 1);
        }
        if (m_finish_offset == 0) {
            return *std::launder(reinterpret_cast<const T*>(
                &m_map[m_map_finish - 1][N - 1]));
        }
        return *std::launder(
            reinterpret_cast<const T*>(&m_finish_block[m_finish_offset - 1]));
    }

    /// @brief 下标访问（无越界检查，与 `标准库 deque` 一致）。
    reference operator[](size_type index) noexcept { return ElementAt(index); }
    const_reference operator[](size_type index) const noexcept {
        return ElementAt(index);
    }

    /// @brief 带越界检查的下标访问。
    reference at(size_type index) {
        if (index >= m_size) {
            throw std::out_of_range("KInlineDeque::at: index out of range");
        }
        return ElementAt(index);
    }
    /// @brief 带越界检查的下标访问（const 版本）。
    const_reference at(size_type index) const {
        if (index >= m_size) {
            throw std::out_of_range("KInlineDeque::at: index out of range");
        }
        return ElementAt(index);
    }

    /// @brief 当前元素个数。
    size_type size() const noexcept { return m_size; }
    /// @brief 是否为空。
    bool empty() const noexcept { return m_size == 0; }
    /// @brief 当前容量（内联块 N；地图模式为 地图节点数 × N）。
    size_type capacity() const noexcept {
        return m_map ? m_map_size * N : N;
    }

    /// @brief 清空并释放全部块与地图，回到纯内联状态。
    void clear() noexcept {
        if constexpr (!std::is_trivially_destructible<T>::value) {
            for (size_type i = 0; i < m_size; ++i) {
                DestroyStorage(StorageAt(i));
            }
        }
        if (m_map) {
            for (size_type i = 0; i < m_map_size; ++i) {
                if (m_map[i] != nullptr && m_map[i] != m_inline) {
                    delete[] m_map[i];
                }
            }
            delete[] m_map;
            m_map = nullptr;
            m_map_size = 0;
            m_map_start = 0;
            m_map_finish = 0;
            m_start_offset = 0;
            m_finish_offset = 0;
        }
        m_inline_head = 0;
        m_size = 0;
    }

    /**
     * @brief 在 `pos` 前插入一个元素（O(n)，与 `标准库 deque::insert` 同量级）。
     *
     * @param pos [in] 插入位置；`end()` 合法。
     * @param value [in] 待插入值。
     * @return 指向新元素的迭代器。
     */
    iterator insert(const_iterator pos, const T& value) {
        const size_type index = static_cast<size_type>(pos - cbegin());
        push_back(value);
        std::rotate(begin() + static_cast<difference_type>(index), end() - 1, end());
        return begin() + static_cast<difference_type>(index);
    }

    /// @brief 在 `pos` 前插入一个移动值。
    iterator insert(const_iterator pos, T&& value) {
        const size_type index = static_cast<size_type>(pos - cbegin());
        push_back(std::move(value));
        std::rotate(begin() + static_cast<difference_type>(index), end() - 1, end());
        return begin() + static_cast<difference_type>(index);
    }

    /// @brief 在 `pos` 前插入 `count` 个副本。
    iterator insert(const_iterator pos, size_type count, const T& value) {
        const size_type index = static_cast<size_type>(pos - cbegin());
        for (size_type i = 0; i < count; ++i) {
            push_back(value);
        }
        if (count != 0) {
            std::rotate(begin() + static_cast<difference_type>(index),
                        end() - static_cast<difference_type>(count), end());
        }
        return begin() + static_cast<difference_type>(index);
    }

    /// @brief 在 `pos` 前插入 `[first, last)` 的副本。
    template <typename InputIt,
              typename std::enable_if<!std::is_integral<InputIt>::value, int>::type = 0>
    iterator insert(const_iterator pos, InputIt first, InputIt last) {
        const size_type index = static_cast<size_type>(pos - cbegin());
        size_type count = 0;
        for (; first != last; ++first) {
            push_back(*first);
            ++count;
        }
        if (count != 0) {
            std::rotate(begin() + static_cast<difference_type>(index),
                        end() - static_cast<difference_type>(count), end());
        }
        return begin() + static_cast<difference_type>(index);
    }

    /// @brief 在 `pos` 前插入初始化列表。
    iterator insert(const_iterator pos, std::initializer_list<T> values) {
        return insert(pos, values.begin(), values.end());
    }

    /// @brief 删除 `pos` 指向的元素，返回下一个位置。
    iterator erase(const_iterator pos) {
        return erase(pos, pos + 1);
    }

    /// @brief 删除 `[first, last)`，返回 `last` 对应的位置。
    iterator erase(const_iterator first, const_iterator last) {
        const size_type index = static_cast<size_type>(first - cbegin());
        const size_type count = static_cast<size_type>(last - first);
        std::move(begin() + static_cast<difference_type>(index + count), end(),
                  begin() + static_cast<difference_type>(index));
        for (size_type i = 0; i < count; ++i) {
            pop_back();
        }
        return begin() + static_cast<difference_type>(index);
    }

    /// @brief 与另一个队列交换内容（O(size) 逐元素移动）。
    void swap(KInlineDeque& other) {
        if (this == &other) {
            return;
        }
        KInlineDeque temporary(std::move(other));
        other = std::move(*this);
        *this = std::move(temporary);
    }

    iterator begin() noexcept { return iterator(this, 0); }
    iterator end() noexcept { return iterator(this, m_size); }
    const_iterator begin() const noexcept { return const_iterator(this, 0); }
    const_iterator end() const noexcept { return const_iterator(this, m_size); }
    const_iterator cbegin() const noexcept { return const_iterator(this, 0); }
    const_iterator cend() const noexcept { return const_iterator(this, m_size); }

private:
    /// @brief `push_back` 直接实现：堆模式一次分支 + 块内写。
    template <typename U>
    void PushBackImpl(U&& value) {
        if (!m_map) {
            if (m_size < N) {
                const size_type index = (m_inline_head + m_size) % N;
                new (&m_inline[index]) T(std::forward<U>(value));
                ++m_size;
                return;
            }
            EnterMapMode();
        }
        if (m_finish_offset < N) {
            new (&m_finish_block[m_finish_offset]) T(std::forward<U>(value));
            ++m_finish_offset;
            ++m_size;
            return;
        }
        PushBackNewBlock();
        new (&m_finish_block[0]) T(std::forward<U>(value));
        m_finish_offset = 1;
        ++m_size;
    }

    /// @brief `push_front` 直接实现；仅在首块偏移为 0 时加新块。
    template <typename U>
    void PushFrontImpl(U&& value) {
        if (!m_map) {
            if (m_size < N) {
                const size_type new_head = (m_inline_head + N - 1) % N;
                new (&m_inline[new_head]) T(std::forward<U>(value));
                m_inline_head = new_head;
                ++m_size;
                return;
            }
            EnterMapMode();
        }
        if (m_start_offset > 0) {
            --m_start_offset;
            new (&m_start_block[m_start_offset]) T(std::forward<U>(value));
            ++m_size;
            return;
        }
        PushFrontNewBlock();
        --m_start_offset;
        new (&m_start_block[m_start_offset]) T(std::forward<U>(value));
        ++m_size;
    }

    T& InlineElement(size_type logical) noexcept {
        return *std::launder(
            reinterpret_cast<T*>(&m_inline[(m_inline_head + logical) % N]));
    }
    const T& InlineElement(size_type logical) const noexcept {
        return *std::launder(
            reinterpret_cast<const T*>(&m_inline[(m_inline_head + logical) % N]));
    }

    static void DestroyStorage(Storage& storage) noexcept {
        std::launder(reinterpret_cast<T*>(&storage))->~T();
    }

    /// @brief 地图模式的逻辑下标 → 存储引用（对照 `operator[]` 的块定位）。
    Storage& StorageAt(size_type index) noexcept {
        if (!m_map) {
            return m_inline[(m_inline_head + index) % N];
        }
        const size_type distance = m_start_offset + index;
        const size_type block = m_map_start + distance / N;
        return m_map[block][distance % N];
    }
    const Storage& StorageAt(size_type index) const noexcept {
        if (!m_map) {
            return m_inline[(m_inline_head + index) % N];
        }
        const size_type distance = m_start_offset + index;
        const size_type block = m_map_start + distance / N;
        return m_map[block][distance % N];
    }

    T& ElementAt(size_type index) noexcept {
        return *std::launder(reinterpret_cast<T*>(&StorageAt(index)));
    }
    const T& ElementAt(size_type index) const noexcept {
        return *std::launder(reinterpret_cast<const T*>(&StorageAt(index)));
    }

    /**
     * @brief 首次溢出：建立块地图，把内联块挂进去。
     *
     * - `m_inline_head == 0`：内联内容线性，直接把 `m_inline` 作为地图块，
     *   **不搬元素**（对应 `_M_push_back_aux` 只分配 node 的思路）；
     * - `m_inline_head != 0`：内联环形内容跨块边界，按逻辑顺序线性化到一个
     *   新堆块（O(N)），再销毁内联对象。
     */
    void EnterMapMode() {
        const size_type map_size = 8;
        Block** map = new Block*[map_size]();
        const size_type center = map_size / 2;
        if (m_inline_head == 0) {
            map[center] = m_inline;
        } else {
            Block* block = new Block[N];
            size_type constructed = 0;
            try {
                for (; constructed < m_size; ++constructed) {
                    new (&block[constructed])
                        T(std::move(InlineElement(constructed)));
                }
            } catch (...) {
                for (size_type i = 0; i < constructed; ++i) {
                    DestroyStorage(block[i]);
                }
                delete[] block;
                delete[] map;
                throw;
            }
            if constexpr (!std::is_trivially_destructible<T>::value) {
                for (size_type i = 0; i < m_size; ++i) {
                    DestroyStorage(m_inline[(m_inline_head + i) % N]);
                }
            }
            map[center] = block;
        }
        m_map = map;
        m_map_size = map_size;
        m_map_start = center;
        m_map_finish = center;
        m_start_block = map[center];
        m_finish_block = map[center];
        m_start_offset = 0;
        m_finish_offset = m_size;
        m_inline_head = 0;
    }

    /// @brief 尾块已满：分配/复用下一块，必要时 2x 扩容地图。
    void PushBackNewBlock() {
        if (m_map_finish + 1 >= m_map_size) {
            ReallocateMap(true);
        }
        ++m_map_finish;
        if (m_map[m_map_finish] == nullptr) {
            m_map[m_map_finish] = new Block[N];
        }
        m_finish_block = m_map[m_map_finish];
        m_finish_offset = 0;
    }

    /// @brief 首块偏移为 0：分配/复用前一块，必要时 2x 扩容地图。
    void PushFrontNewBlock() {
        if (m_map_start == 0) {
            ReallocateMap(false);
        }
        --m_map_start;
        if (m_map[m_map_start] == nullptr) {
            m_map[m_map_start] = new Block[N];
        }
        m_start_block = m_map[m_map_start];
        m_start_offset = N;
    }

    /**
     * @brief 块地图 2x 扩容；旧指针居中搬迁，元素地址不变。
     *
     * @param at_back [in] true 表示尾端越界触发，false 表示首端越界触发。
     *
     * @note 对应 `_M_reallocate_map`：只搬 `Block*` 指针，不搬 `T` 对象。
     */
    void ReallocateMap(bool at_back) {
        (void)at_back;
        const size_type new_size = m_map_size * 2;
        const size_type shift = (new_size - m_map_size) / 2;
        Block** new_map = new Block*[new_size]();
        for (size_type i = 0; i < m_map_size; ++i) {
            new_map[shift + i] = m_map[i];
        }
        delete[] m_map;
        m_map = new_map;
        m_map_size = new_size;
        m_map_start += shift;
        m_map_finish += shift;
        m_start_block = m_map[m_map_start];
        m_finish_block = m_map[m_map_finish];
    }

    /// @brief 释放地图与全部堆块，回到纯内联（调用时 m_size 必须为 0）。
    void ReleaseMap() noexcept {
        for (size_type i = 0; i < m_map_size; ++i) {
            if (m_map[i] != nullptr && m_map[i] != m_inline) {
                delete[] m_map[i];
            }
        }
        delete[] m_map;
        m_map = nullptr;
        m_map_size = 0;
        m_map_start = 0;
        m_map_finish = 0;
        m_start_block = nullptr;
        m_finish_block = nullptr;
        m_start_offset = 0;
        m_finish_offset = 0;
        m_inline_head = 0;
        m_size = 0;
    }

    void MoveFrom(KInlineDeque& other) {
        try {
            for (T& value : other) {
                push_back(std::move(value));
            }
        } catch (...) {
            clear();
            throw;
        }
        other.clear();
    }

    Storage m_inline[N];        ///< 内联块（纯内联模式的环形缓冲）
    Block** m_map = nullptr;    ///< 块地图；nullptr 表示纯内联
    Block* m_start_block = nullptr;  ///< 首元素所在块
    Block* m_finish_block = nullptr; ///< 尾块
    size_type m_map_size = 0;   ///< 地图节点数
    size_type m_map_start = 0;  ///< 首元素所在块的地图下标
    size_type m_map_finish = 0; ///< 尾块的地图下标
    size_type m_start_offset = 0;  ///< 首元素在首块内的偏移
    size_type m_finish_offset = 0; ///< 尾块下一个空位（0..N）
    size_type m_inline_head = 0;   ///< 纯内联模式的逻辑队首
    size_type m_size = 0;          ///< 元素总数

    /**
     * @brief 随机访问迭代器：持容器指针 + 逻辑下标，`operator*` 走 `operator[]`。
     */
    template <bool IsConst>
    class BasicIterator {
    public:
        using iterator_category = std::random_access_iterator_tag;
        using value_type = T;
        using difference_type = std::ptrdiff_t;
        using reference = typename std::conditional<IsConst, const T&, T&>::type;
        using pointer = typename std::conditional<IsConst, const T*, T*>::type;

        BasicIterator() noexcept : m_owner(nullptr), m_index(0) {}

        template <bool OtherConst,
                  typename std::enable_if<IsConst && !OtherConst, int>::type = 0>
        BasicIterator(const BasicIterator<OtherConst>& other) noexcept
            : m_owner(other.m_owner), m_index(other.m_index) {}

        reference operator*() const { return (*m_owner)[m_index]; }
        pointer operator->() const { return &(*m_owner)[m_index]; }
        reference operator[](difference_type offset) const {
            return (*m_owner)[static_cast<size_type>(
                static_cast<difference_type>(m_index) + offset)];
        }

        BasicIterator& operator++() noexcept {
            ++m_index;
            return *this;
        }
        BasicIterator operator++(int) noexcept {
            BasicIterator copy(*this);
            ++m_index;
            return copy;
        }
        BasicIterator& operator--() noexcept {
            --m_index;
            return *this;
        }
        BasicIterator operator--(int) noexcept {
            BasicIterator copy(*this);
            --m_index;
            return copy;
        }
        BasicIterator& operator+=(difference_type offset) noexcept {
            m_index = static_cast<size_type>(
                static_cast<difference_type>(m_index) + offset);
            return *this;
        }
        BasicIterator& operator-=(difference_type offset) noexcept {
            return *this += -offset;
        }
        friend BasicIterator operator+(BasicIterator it, difference_type offset) noexcept {
            it += offset;
            return it;
        }
        friend BasicIterator operator+(difference_type offset, BasicIterator it) noexcept {
            it += offset;
            return it;
        }
        friend BasicIterator operator-(BasicIterator it, difference_type offset) noexcept {
            it -= offset;
            return it;
        }
        friend difference_type operator-(const BasicIterator& lhs,
                                         const BasicIterator& rhs) noexcept {
            return static_cast<difference_type>(lhs.m_index) -
                   static_cast<difference_type>(rhs.m_index);
        }
        friend bool operator==(const BasicIterator& lhs,
                               const BasicIterator& rhs) noexcept {
            return lhs.m_index == rhs.m_index;
        }
        friend bool operator!=(const BasicIterator& lhs,
                               const BasicIterator& rhs) noexcept {
            return !(lhs == rhs);
        }
        friend bool operator<(const BasicIterator& lhs,
                              const BasicIterator& rhs) noexcept {
            return lhs.m_index < rhs.m_index;
        }
        friend bool operator<=(const BasicIterator& lhs,
                               const BasicIterator& rhs) noexcept {
            return lhs.m_index <= rhs.m_index;
        }
        friend bool operator>(const BasicIterator& lhs,
                              const BasicIterator& rhs) noexcept {
            return lhs.m_index > rhs.m_index;
        }
        friend bool operator>=(const BasicIterator& lhs,
                               const BasicIterator& rhs) noexcept {
            return lhs.m_index >= rhs.m_index;
        }

    private:
        template <bool>
        friend class BasicIterator;
        friend class KInlineDeque;
        using Owner = typename std::conditional<IsConst, const KInlineDeque*,
                                                KInlineDeque*>::type;
        BasicIterator(Owner owner, size_type index) noexcept
            : m_owner(owner), m_index(index) {}

        Owner m_owner;
        size_type m_index;
    };
};

}  // namespace go2cpp::container
