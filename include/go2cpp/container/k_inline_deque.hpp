/**
 * @file kinline_deque.hpp
 * @brief `KInlineDeque<T, N>`：内联环形缓冲 + 堆块链的双端队列。
 *
 * @details 设计借鉴（**只借鉴思路，不复制 Redis 源码**）：
 *   - **listpack 的连续内存**：内联区就是对象内一段 `N` 个元素的连续存储，
 *     不引入逐元素指针；元素≤N 时整个容器只有对象本身，cache 友好；
 *   - **quicklist 的分块链表**：内联区满后，按「每块 N 个元素」分配堆块，块与
 *     块之间用 `std::deque<Block>` 目录串起来；扩容是**整块分配**，不是每次
 *     push 都 realloc，也不是逐元素 new；
 *   - **双编码**：≤N 走内联环，>N 走块目录。两种模式对调用方完全透明。
 *
 *   与 quicklist 的差异：quicklist 的节点本身也是 `listpack`（压缩编码）；本
 *   实现为了 C++ 的值语义与异常安全，块内直接存放已构造的 `T` 对象，不做
 *   序列化/压缩。
 *
 * ## 模块定位
 *
 * `container` 模块中的**小规模双端队列**：典型场景是每连接/每协程一个待处理
 * 任务队列，长度通常远小于内联容量。上游是业务代码；下游只有标准库。不依赖
 * 运行时，可作为纯头文件使用。
 *
 * ## 本文件定义什么
 *
 * - `KInlineDeque<T, N>`：`push_front/push_back/pop_front/pop_back/front/back/
 *   operator[]/at/size/empty/clear`，随机访问迭代器（`begin/end/cbegin/cend`），
 *   拷贝/移动。
 * - `KInlineDefaultCapacity<T>()`：默认内联容量的计算函数（`512 / sizeof(T)`，
 *   至少 1），供本文件与 queue/stack 封装复用。
 *
 * ## 阅读建议
 *
 * 先看 `m_blocks` 何时为空（纯内联）与何时非空（块目录）；再看 `StorageAt`
 * 的索引映射（首块可能未满、中间块恒满、尾块可能未满）；最后看 `PopFront` 的
 * `CollapseIfPossible`——它负责在元素回落到 ≤N 时释放整条块链。
 *
 * ## 边界与陷阱
 *
 * - `pop_front`/`pop_back` 在空容器上抛 `std::out_of_range`（`std::deque` 是
 *   未定义行为；本实现选择显式失败，便于定位）。
 * - 迭代器是「容器指针 + 下标」的随机访问迭代器：**任何 push/pop 都可能让
 *   既有迭代器指向别的位置**；`clear` 后全部失效。
 * - 块容量恒为 `N`。`N` 很小时（如 2）溢出后每 2 个元素一次堆分配；默认
 *   `512 / sizeof(T)` 已按 cache line 量级选取。
 * - 拷贝/移动是 O(size) 逐元素操作，不共享存储。
 */
#pragma once

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <vector>
#include <iterator>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace go2cpp::container {

/**
 * @brief 计算默认内联容量：`512 / sizeof(T)`，结果至少为 1。
 *
 * @tparam T 元素类型。
 * @return 默认内联元素个数；`sizeof(T) > 512` 时为 1。
 */
template <typename T>
constexpr std::size_t KInlineDefaultCapacity() noexcept {
    return (sizeof(T) >= 512) ? 1 : (512 / sizeof(T));
}

/**
 * @brief 内联容量 `N`、满后按块溢出到堆的双端队列。
 *
 * @tparam T 元素类型；要求可移动构造、可析构。
 * @tparam N 内联元素个数，必须 ≥ 1；默认 `KInlineDefaultCapacity<T>()`。
 *
 * @note 元素≤N 时**零堆分配**；第 N+1 个元素触发第一次块分配。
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

    /// @brief 块元数据；数据本身可以是内联区或 `new Storage[N]`。
    struct Block {
        Storage* data = nullptr;  ///< 块数据起始地址
        size_type head = 0;       ///< 块内环形头（逻辑第一个元素）
        size_type count = 0;      ///< 块内元素个数（0..N）
        bool owned = false;       ///< true：data 为堆分配，销毁时 delete[]
    };

    using BlockDirectory = std::vector<Block>;

    template <bool IsConst>
    class BasicIterator;

public:
    using iterator = BasicIterator<false>;
    using const_iterator = BasicIterator<true>;

    /// @brief 内联容量（编译期常量）。
    static constexpr size_type inline_capacity() noexcept { return N; }

    /// @brief 构造空队列（零分配）。
    KInlineDeque() noexcept : m_inline_head(0), m_size(0) {}

    ~KInlineDeque() { clear(); }

    /**
     * @brief 拷贝构造：逐元素复制；≤N 时保持零分配。
     *
     * @param other [in] 源队列。
     */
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

    /**
     * @brief 拷贝赋值；失败时本对象为空（基本异常保证）。
     *
     * @param other [in] 源队列。
     * @return `*this`。
     */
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

    /**
     * @brief 移动构造：逐元素移动；源队列被清空。
     *
     * @param other [in,out] 源队列。
     */
    KInlineDeque(KInlineDeque&& other) : KInlineDeque() { MoveFrom(other); }

    /**
     * @brief 移动赋值；源队列被清空。
     *
     * @param other [in,out] 源队列。
     * @return `*this`。
     */
    KInlineDeque& operator=(KInlineDeque&& other) {
        if (this != &other) {
            clear();
            MoveFrom(other);
        }
        return *this;
    }

    /**
     * @brief 在队尾追加一个元素。
     *
     * @param value [in] 待追加元素（左值复制或右值移动）。
     * @return 无。
     * @throw std::bad_alloc 需要新块时分配失败；`T` 的构造异常原样传播。
     *
     * ## 步骤
     * step1. 纯内联且未满：在 `(head + size) % N` 处构造，零分配。
     * step2. 纯内联已满：先建立块目录（内联块作为第一块），再走块路径。
     * step3. 尾块未满：在尾块环形尾部构造；否则分配新块并追加到目录。
     */
    template <typename U>
    void push_back(U&& value) {
        if (!m_blocks) {
            if (m_size < N) {
                Storage& slot = m_inline[(m_inline_head + m_size) % N];
                new (&slot) T(std::forward<U>(value));
                ++m_size;
                return;
            }
            EnterBlockMode();
        }
        Block& tail = m_blocks->back();
        if (tail.count < N) {
            Storage& slot = tail.data[(tail.head + tail.count) % N];
            new (&slot) T(std::forward<U>(value));
            ++tail.count;
            ++m_size;
            return;
        }
        AppendNewBlock(std::forward<U>(value));
    }

    /**
     * @brief 在队首插入一个元素。
     *
     * @param value [in] 待插入元素（左值复制或右值移动）。
     * @return 无。
     * @throw std::bad_alloc 需要新块时分配失败；`T` 的构造异常原样传播。
     *
     * ## 步骤
     * step1. 纯内联且未满：头指针回退一格后构造，零分配。
     * step2. 纯内联已满：建立块目录后走块路径。
     * step3. 首块未满：在首块环形头部构造；否则分配新块并插到目录最前。
     */
    template <typename U>
    void push_front(U&& value) {
        if (!m_blocks) {
            if (m_size < N) {
                const size_type new_head = (m_inline_head + N - 1) % N;
                new (&m_inline[new_head]) T(std::forward<U>(value));
                m_inline_head = new_head;
                ++m_size;
                return;
            }
            EnterBlockMode();
        }
        Block& front = m_blocks->front();
        if (front.count < N) {
            const size_type new_head = (front.head + N - 1) % N;
            new (&front.data[new_head]) T(std::forward<U>(value));
            front.head = new_head;
            ++front.count;
            ++m_size;
            return;
        }
        PrependNewBlock(std::forward<U>(value));
    }

    /**
     * @brief 移除并返回队首元素。
     *
     * @return 被移除元素的副本/移动结果。
     * @throw std::out_of_range 容器为空。
     *
     * ## 步骤
     * step1. 先移动构造返回值（失败则容器不变）。
     * step2. 销毁原元素并推进块内头指针；纯内联路径同步 `m_inline_head`。
     * step3. 块空则释放；若目录收缩到只剩内联块，切回纯内联模式。
     */
    T take_front() {
        if (empty()) {
            throw std::out_of_range("KInlineDeque::take_front: empty");
        }
        T value(std::move(front()));
        pop_front();
        return value;
    }

    /**
     * @brief 移除并返回队尾元素。
     *
     * @return 被移除元素的副本/移动结果。
     * @throw std::out_of_range 容器为空。
     *
     * @note 步骤与 `pop_front` 对称；块内尾下标为 `(head + count - 1) % N`。
     */
    T take_back() {
        if (empty()) {
            throw std::out_of_range("KInlineDeque::take_back: empty");
        }
        T value(std::move(back()));
        pop_back();
        return value;
    }

    /// @brief 队首元素引用；空容器上调用是未定义行为。
    reference front() noexcept { return ElementAt(0); }
    const_reference front() const noexcept { return ElementAt(0); }

    /// @brief 队尾元素引用；空容器上调用是未定义行为。
    reference back() noexcept { return ElementAt(m_size - 1); }
    const_reference back() const noexcept { return ElementAt(m_size - 1); }

    /**
     * @brief 下标访问（无越界检查，与 `std::deque` 一致）。
     *
     * @param index [in] 逻辑下标，要求 `< size()`；0 是队首。
     * @return 元素引用。
     */
    reference operator[](size_type index) noexcept { return ElementAt(index); }
    const_reference operator[](size_type index) const noexcept {
        return ElementAt(index);
    }

    /**
     * @brief 带越界检查的下标访问。
     *
     * @param index [in] 逻辑下标。
     * @return 元素引用。
     * @throw std::out_of_range 下标越界。
     */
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

    /// @brief 当前总容量（内联 N + 堆块数 × N）。
    size_type capacity() const noexcept {
        return m_blocks ? m_blocks->size() * N : N;
    }

    /// @brief 删除头部元素；空容器抛 `std::out_of_range`（STL `pop_front` 语义）。
    void pop_front() {
        if (empty()) {
            throw std::out_of_range("KInlineDeque::pop_front: empty");
        }
        if (!m_blocks) {
            DestroyStorage(m_inline[m_inline_head]);
            m_inline_head = (m_inline_head + 1) % N;
            --m_size;
            if (m_size == 0) {
                m_inline_head = 0;
            }
            return;
        }
        Block& front = m_blocks->front();
        Storage* data = front.data;
        const bool owned = front.owned;
        DestroyStorage(data[front.head]);
        front.head = (front.head + 1) % N;
        --front.count;
        --m_size;
        if (front.count == 0) {
            if (owned) {
                delete[] data;
            }
            m_blocks->erase(m_blocks->begin());
            CollapseIfPossible();
        }
    }

    /// @brief 删除尾部元素；空容器抛 `std::out_of_range`（STL `pop_back` 语义）。
    void pop_back() {
        if (empty()) {
            throw std::out_of_range("KInlineDeque::pop_back: empty");
        }
        if (!m_blocks) {
            const size_type index = (m_inline_head + m_size - 1) % N;
            DestroyStorage(m_inline[index]);
            --m_size;
            if (m_size == 0) {
                m_inline_head = 0;
            }
            return;
        }
        Block& tail = m_blocks->back();
        const size_type index = (tail.head + tail.count - 1) % N;
        Storage* data = tail.data;
        const bool owned = tail.owned;
        DestroyStorage(data[index]);
        --tail.count;
        --m_size;
        if (tail.count == 0) {
            if (owned) {
                delete[] data;
            }
            m_blocks->pop_back();
            CollapseIfPossible();
        }
    }

    /**
     * @brief 在尾部原地构造元素。
     *
     * @param args [in] 传给 `T` 构造函数的参数。
     * @return 新元素的引用。
     * @throw 分配失败抛 `std::bad_alloc`；构造异常原样传播。
     */
    template <typename... Args>
    reference emplace_back(Args&&... args) {
        push_back(T(std::forward<Args>(args)...));
        return back();
    }

    /**
     * @brief 在头部原地构造元素。
     *
     * @param args [in] 传给 `T` 构造函数的参数。
     * @return 新元素的引用。
     * @throw 同 `emplace_back`。
     */
    template <typename... Args>
    reference emplace_front(Args&&... args) {
        push_front(T(std::forward<Args>(args)...));
        return front();
    }

    /**
     * @brief 在 `pos` 前插入一个元素（O(n)，与 `std::deque::insert` 同量级）。
     *
     * @param pos [in] 插入位置；`end()` 合法。
     * @param value [in] 待插入值。
     * @return 指向新元素的迭代器。
     *
     * @note 实现为「追加到尾部 + `std::rotate` 到目标下标」，要求 `T` 可移动赋值。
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

    /**
     * @brief 在 `pos` 前插入 `count` 个副本。
     *
     * @param pos [in] 插入位置。
     * @param count [in] 副本数量；0 时不做任何事。
     * @param value [in] 副本来源。
     * @return 第一个新元素的迭代器。
     */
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

    /**
     * @brief 在 `pos` 前插入 `[first, last)` 的副本。
     *
     * @param pos [in] 插入位置。
     * @param first [in] 源范围起始。
     * @param last [in] 源范围结束。
     * @return 第一个新元素的迭代器；空范围时返回 `pos` 对应位置。
     */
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

    /**
     * @brief 删除 `pos` 指向的元素。
     *
     * @param pos [in] 待删位置；必须可解引用。
     * @return 被删元素的下一个位置。
     */
    iterator erase(const_iterator pos) {
        return erase(pos, pos + 1);
    }

    /**
     * @brief 删除 `[first, last)`。
     *
     * @param first [in] 起始位置。
     * @param last [in] 结束位置（不含）。
     * @return `last` 对应的位置（删除后）。
     */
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

    /**
     * @brief 与另一个队列交换内容。
     *
     * @param other [in,out] 另一队列。
     *
     * @note O(size) 逐元素移动；交换后既有迭代器/引用全部失效（std::deque 的
     *       `swap` 保证引用/迭代器仍指向原元素，但本实现不满足，使用前请注意）。
     */
    void swap(KInlineDeque& other) {
        if (this == &other) {
            return;
        }
        KInlineDeque temporary(std::move(other));
        other = std::move(*this);
        *this = std::move(temporary);
    }

    /// @brief 清空所有元素并释放全部堆块；容器回到纯内联状态。
    void clear() noexcept {
        if (m_blocks) {
            // trivial 析构类型没有可观察的析构副作用，跳过逐元素循环。
            if constexpr (!std::is_trivially_destructible<T>::value) {
                for (Block& block : *m_blocks) {
                    for (size_type i = 0; i < block.count; ++i) {
                        DestroyStorage(block.data[(block.head + i) % N]);
                    }
                }
            }
            for (Block& block : *m_blocks) {
                if (block.owned) {
                    delete[] block.data;
                }
            }
            m_blocks.reset();
        } else if constexpr (!std::is_trivially_destructible<T>::value) {
            for (size_type i = 0; i < m_size; ++i) {
                DestroyStorage(m_inline[(m_inline_head + i) % N]);
            }
        }
        m_inline_head = 0;
        m_size = 0;
    }

    iterator begin() noexcept { return iterator(this, 0); }
    iterator end() noexcept { return iterator(this, m_size); }
    const_iterator begin() const noexcept { return const_iterator(this, 0); }
    const_iterator end() const noexcept { return const_iterator(this, m_size); }
    const_iterator cbegin() const noexcept { return const_iterator(this, 0); }
    const_iterator cend() const noexcept { return const_iterator(this, m_size); }

private:
    /// @brief 建立块目录，把已满的内联环作为第一块（不复制元素）。
    void EnterBlockMode() {
        std::unique_ptr<BlockDirectory> directory(new BlockDirectory());
        Block inline_block;
        inline_block.data = m_inline;
        inline_block.head = m_inline_head;
        inline_block.count = N;
        inline_block.owned = false;
        directory->push_back(inline_block);
        m_blocks = std::move(directory);
    }

    /// @brief 追加一个新的堆块，并在块内构造第一个元素。
    template <typename U>
    void AppendNewBlock(U&& value) {
        Block block;
        block.data = new Storage[N];
        block.head = 0;
        block.count = 0;
        block.owned = true;
        bool constructed = false;
        try {
            new (&block.data[0]) T(std::forward<U>(value));
            constructed = true;
            block.count = 1;
            m_blocks->push_back(block);
        } catch (...) {
            if (constructed) {
                DestroyStorage(block.data[0]);
            }
            delete[] block.data;
            throw;
        }
        ++m_size;
    }

    /// @brief 在目录最前插入一个新的堆块，并在块内构造第一个元素。
    template <typename U>
    void PrependNewBlock(U&& value) {
        Block block;
        block.data = new Storage[N];
        block.head = 0;
        block.count = 0;
        block.owned = true;
        bool constructed = false;
        try {
            new (&block.data[0]) T(std::forward<U>(value));
            constructed = true;
            block.count = 1;
            m_blocks->insert(m_blocks->begin(), block);
        } catch (...) {
            if (constructed) {
                DestroyStorage(block.data[0]);
            }
            delete[] block.data;
            throw;
        }
        ++m_size;
    }

    /// @brief 目录只剩内联块时切回纯内联模式（释放目录，不复制元素）。
    void CollapseIfPossible() noexcept {
        if (!m_blocks) {
            return;
        }
        if (m_blocks->empty()) {
            m_blocks.reset();
            m_inline_head = 0;
            m_size = 0;
            return;
        }
        if (m_blocks->size() == 1 && !m_blocks->front().owned) {
            m_inline_head = m_blocks->front().head;
            m_blocks.reset();
        }
    }

    /// @brief 首个块之后的逻辑下标映射：`j` 为扣掉首块 count 后的偏移。
    const Storage& StorageAtImpl(size_type index) const noexcept {
        if (!m_blocks) {
            return m_inline[(m_inline_head + index) % N];
        }
        const Block& first = m_blocks->front();
        if (index < first.count) {
            return first.data[(first.head + index) % N];
        }
        const size_type offset = index - first.count;
        const size_type block_index = 1 + offset / N;
        const Block& block = (*m_blocks)[block_index];
        return block.data[(block.head + (offset % N)) % N];
    }

    Storage& StorageAt(size_type index) noexcept {
        return const_cast<Storage&>(
            static_cast<const KInlineDeque&>(*this).StorageAtImpl(index));
    }

    const Storage& StorageAt(size_type index) const noexcept {
        return StorageAtImpl(index);
    }

    T& ElementAt(size_type index) noexcept {
        return *std::launder(reinterpret_cast<T*>(&StorageAt(index)));
    }
    const T& ElementAt(size_type index) const noexcept {
        return *std::launder(reinterpret_cast<const T*>(&StorageAt(index)));
    }

    /// @brief 显式调用 `T` 的析构（storage 是原始字节，不自动析构）。
    static void DestroyStorage(Storage& storage) noexcept {
        std::launder(reinterpret_cast<T*>(&storage))->~T();
    }

    /// @brief 逐元素移动 `other` 的内容到空的本对象，然后清空 `other`。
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

    Storage m_inline[N];                  ///< 内联环形缓冲（原始字节）
    size_type m_inline_head = 0;          ///< 纯内联模式的逻辑队首下标
    size_type m_size = 0;                 ///< 元素总数
    std::unique_ptr<BlockDirectory> m_blocks;  ///< 溢出后的块目录；空=纯内联

    /**
     * @brief 随机访问迭代器：持容器指针 + 逻辑下标，`operator*` 走 `operator[]`。
     *
     * @tparam IsConst true 为 const_iterator。
     *
     * @note 解引用不检查下标；`end()` 只可与其它迭代器比较，不可解引用。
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

        /// @brief 非 const 到 const 的隐式转换（erase/insert 接受 const_iterator）。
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
