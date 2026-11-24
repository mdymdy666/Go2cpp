/**
 * @file kinline_list.hpp
 * @brief `KInlineList<T, N>`：内联节点池 + 堆溢出的双向链表。
 *
 * @details 设计借鉴（**只借鉴思路，不复制 Redis 源码**）：
 *   - **quicklist 的节点池**：小链表不为每个元素单独向堆申请；前 `N` 个节点
 *     直接内嵌在对象里，节点地址在对象生命周期内稳定；
 *   - **listpack 的「小数据不留指针」**：≤N 时整个链表只有对象本身，节点之间
 *     的 `prev/next` 指向对象内部，cache 局部性好；
 *   - **双编码**：超过 N 个节点后新节点走堆（`new Node`），旧节点不搬移；
 *     删除后池节点回到自由链，堆节点立即释放。
 *
 *   与 quicklist 的差异：quicklist 的节点是 listpack（压缩连续块），本实现是
 *   常规双向链表节点，以便提供 `标准库 list` 级别的引用/迭代器稳定性与 O(1)
 *   中间插入删除。
 *
 * ## 模块定位
 *
 * `container` 模块中的**小型双向链表**：用于等待队列、LRU 槽位、回调链等
 * 「元素少但增删频繁」的场景。节点可被外部持有（`Node*` + `node()`），为后续
 * Channel 等待队列预留侵入式用法。上游是业务代码；下游只有标准库。
 *
 * ## 本文件定义什么
 *
 * - `KInlineList<T, N>`：与 `标准库 list` 对齐的 `push_front/push_back/
 *   emplace_front/emplace_back/emplace/insert/erase/pop_front/pop_back/front/
 *   back/size/empty/clear/swap`，双向迭代器；
 * - `KInlineList<T, N>::Node`：公开节点类型，含 `value()/next()/prev()`，
 *   外部可安全持有节点指针（`erase` 该节点前一直有效）。
 *
 * ## 阅读建议
 *
 * 先看 `Node` 的 `owner` 字段——它区分「对象内池节点」与「堆节点」，也是
 * `swap` 后节点归属仍正确的原因；再看 `Acquire/Release` 的池复用；最后看
 * `LinkBefore/Unlink` 的 O(1) 链接。
 *
 * ## 边界与陷阱
 *
 * - 与 `标准库 list` 一致：插入/删除**其他**节点不会使已有节点的引用、指针、
 *   迭代器失效；`erase` 只让被删节点的迭代器失效。
 * - `pop_front/pop_back` 空链表抛 `std::out_of_range`（std 为未定义行为）。
 * - `swap` 是 O(n) 的节点归属修正（不是 O(1)），但**节点地址不变**，交换后
 *   原迭代器仍指向原元素、只是归属容器互换（与 `标准库 list::swap` 的可用性
 *   一致）。堆节点不受归属修正影响。
 * - 不使用哨兵节点：`end()` 由「list 指针 + nullptr」表示，`--end()` 依赖
 *   list 的 `m_tail`。
 * ## 对标 STL 的差异表（标准库 list）
 *
 * | 维度 | 标准库 list | KInlineList<T,N> | 影响 |
 * |---|---|---|---|
 * | 节点分配 | 每节点一次 `operator new` | 前 N 个节点内嵌对象（零分配），溢出节点走 `::operator new` | 小链表快 1.7–2.1x |
 * | allocator | 支持 | **不支持自定义 allocator** | 无法接 arena/池 |
 * | 接口 | 全量（splice/merge/sort/unique/remove） | 子集：`push_front/back、emplace、insert、erase、pop、front/back、size/empty/clear/swap、==/!=、反向迭代器` | 无 splice/merge/sort；需要时用 标准库 list |
 * | 节点稳定性 | 插入/删除其他节点不影响 | 同 std（`Node*` 可外部持有） | — |
 * | `swap` | O(1) noexcept | O(n) 修正池节点 `owner`，**标 noexcept**（只改指针与 owner） | 大链表交换比 std 慢 |
 * | 移动构造 | O(1) noexcept | O(n) 逐元素移动且可能分配，**非 noexcept** | 容器 move 可能抛 |
 * | 空表 pop | 未定义行为 | 抛 `std::out_of_range` | 更安全 |
 * | 性能（ratio=std/KInline，三轮） | 基准 | 小 1.71–2.10x、中 1.69–1.88x、大 1.24–1.32x | 全档不低于 std |
 */
#pragma once

#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace go2cpp::container {

/**
 * @brief 内联节点池大小为 `N` 的双向链表，溢出节点分配在堆上。
 *
 * @tparam T 元素类型；要求可移动构造、可析构。
 * @tparam N 内联节点个数，必须 ≥ 1；默认 8。
 */
template <typename T, std::size_t N = 8>
class KInlineList {
    static_assert(N >= 1, "KInlineList 的内联节点数 N 必须 >= 1");
    static_assert(std::is_move_constructible<T>::value,
                  "KInlineList 要求 T 可移动构造");
    static_assert(std::is_destructible<T>::value, "KInlineList 要求 T 可析构");

    using Storage = typename std::aligned_storage<sizeof(T), alignof(T)>::type;

public:
    /**
     * @brief 链表节点；池节点内嵌于对象，堆节点由容器独占。
     *
     * @note 外部持有 `Node*` 时，只能通过 `value()` 访问元素；节点在 `erase`
     *       或容器析构后失效。`owner` 为内部字段，不要修改。
     */
    struct Node {
        Node* prev = nullptr;       ///< 前驱；头节点为 nullptr
        Node* next = nullptr;       ///< 后继；尾节点为 nullptr
        KInlineList* owner = nullptr;  ///< 非空表示本节点属于该对象的池
        unsigned char flags = 0;    ///< bit0：storage 中是否有已构造的 T
        Storage storage;            ///< 原始存储；仅 flags 置位时可当 T 用

        /// @brief 已构造元素的引用；节点未持有元素时调用是未定义行为。
        T& value() noexcept {
            return *std::launder(reinterpret_cast<T*>(&storage));
        }
        /// @brief 已构造元素的 const 引用。
        const T& value() const noexcept {
            return *std::launder(reinterpret_cast<const T*>(&storage));
        }
        /// @brief 下一个节点；尾节点返回 nullptr。
        Node* next_node() const noexcept { return next; }
        /// @brief 上一个节点；头节点返回 nullptr。
        Node* prev_node() const noexcept { return prev; }
    };

    using value_type = T;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using reference = T&;
    using const_reference = const T&;
    using pointer = T*;
    using const_pointer = const T*;

private:
    template <bool IsConst>
    class BasicIterator;

public:
    using iterator = BasicIterator<false>;
    using const_iterator = BasicIterator<true>;
    using reverse_iterator = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

    /// @brief 内联节点数（编译期常量）。
    static constexpr size_type inline_capacity() noexcept { return N; }

    /// @brief 构造空链表；池节点全部挂在自由链上，零堆分配。
    KInlineList() noexcept { InitializePool(); }

    /// @brief 从初始化列表构造（逐元素拷贝；失败时清理已构造节点）。
    KInlineList(std::initializer_list<T> values) : KInlineList() {
        try {
            for (const T& value : values) {
                push_back(value);
            }
        } catch (...) {
            clear();
            throw;
        }
    }

    ~KInlineList() { clear(); }

    /**
     * @brief 拷贝构造：逐元素复制；≤N 时零分配。
     *
     * @param other [in] 源链表。
     */
    KInlineList(const KInlineList& other) : KInlineList() {
        try {
            for (const T& value : other) {
                push_back(value);
            }
        } catch (...) {
            clear();
            throw;
        }
    }

    /// @brief 拷贝赋值；失败时本对象为空（基本异常保证）。
    KInlineList& operator=(const KInlineList& other) {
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

    /// @brief 以初始化列表赋值（基本保证：失败时本链表为空）。
    KInlineList& operator=(std::initializer_list<T> values) {
        clear();
        try {
            for (const T& value : values) {
                push_back(value);
            }
        } catch (...) {
            clear();
            throw;
        }
        return *this;
    }

    /// @brief 移动构造：逐元素移动，源链表清空。
    KInlineList(KInlineList&& other) : KInlineList() { MoveFrom(other); }

    /// @brief 移动赋值：逐元素移动，源链表清空。
    KInlineList& operator=(KInlineList&& other) {
        if (this != &other) {
            clear();
            MoveFrom(other);
        }
        return *this;
    }

    /**
     * @brief 在头部原地构造元素。
     *
     * @param args [in] 传给 `T` 构造函数的参数。
     * @return 新元素的引用。
     * @throw 分配失败抛 `std::bad_alloc`；`T` 构造异常原样传播。
     */
    template <typename... Args>
    reference emplace_front(Args&&... args) {
        Node* node = Acquire();
        try {
            new (&node->storage) T(std::forward<Args>(args)...);
        } catch (...) {
            Release(node);
            throw;
        }
        node->flags |= kEngaged;
        LinkBefore(m_head, node);
        ++m_size;
        return node->value();
    }

    /**
     * @brief 在尾部原地构造元素。
     *
     * @param args [in] 传给 `T` 构造函数的参数。
     * @return 新元素的引用。
     * @throw 同 `emplace_front`。
     */
    template <typename... Args>
    reference emplace_back(Args&&... args) {
        Node* node = Acquire();
        try {
            new (&node->storage) T(std::forward<Args>(args)...);
        } catch (...) {
            Release(node);
            throw;
        }
        node->flags |= kEngaged;
        LinkBefore(nullptr, node);
        ++m_size;
        return node->value();
    }

    /// @brief 头部插入副本。
    void push_front(const T& value) { (void)emplace_front(value); }
    /// @brief 头部插入移动值。
    void push_front(T&& value) { (void)emplace_front(std::move(value)); }
    /// @brief 尾部插入副本。
    void push_back(const T& value) { (void)emplace_back(value); }
    /// @brief 尾部插入移动值。
    void push_back(T&& value) { (void)emplace_back(std::move(value)); }

    /**
     * @brief 在 `pos` 前原地构造元素；`pos == end()` 等价于 `emplace_back`。
     *
     * @param pos [in] 插入位置；`end()` 合法。
     * @param args [in] 传给 `T` 构造函数的参数。
     * @return 指向新元素的迭代器。
     * @throw 同 `emplace_back`。
     */
    template <typename... Args>
    iterator emplace(const_iterator pos, Args&&... args) {
        Node* node = Acquire();
        try {
            new (&node->storage) T(std::forward<Args>(args)...);
        } catch (...) {
            Release(node);
            throw;
        }
        node->flags |= kEngaged;
        LinkBefore(const_cast<Node*>(pos.node()), node);
        ++m_size;
        return iterator(this, node);
    }

    /**
     * @brief 在 `pos` 前插入一个元素。
     *
     * @param pos [in] 插入位置；`end()` 合法。
     * @param value [in] 待插入值（左值复制或右值移动）。
     * @return 指向新元素的迭代器。
     */
    iterator insert(const_iterator pos, const T& value) {
        return emplace(pos, value);
    }
    /// @brief 在 `pos` 前插入一个移动值。
    iterator insert(const_iterator pos, T&& value) {
        return emplace(pos, std::move(value));
    }

    /**
     * @brief 在 `pos` 前插入 `count` 个副本。
     *
     * @param pos [in] 插入位置。
     * @param count [in] 副本数量；0 时不做任何事。
     * @param value [in] 副本来源。
     * @return 第一个新元素的迭代器；`count == 0` 时返回 `pos` 对应的迭代器。
     */
    iterator insert(const_iterator pos, size_type count, const T& value) {
        iterator first = iterator(this, const_cast<Node*>(pos.node()));
        for (size_type i = 0; i < count; ++i) {
            iterator inserted = insert(pos, value);
            if (i == 0) {
                first = inserted;
            }
        }
        return first;
    }

    /**
     * @brief 在 `pos` 前插入 `[first, last)` 的副本。
     *
     * @param pos [in] 插入位置。
     * @param first [in] 源范围起始。
     * @param last [in] 源范围结束。
     * @return 第一个新元素的迭代器；空范围时返回 `pos` 对应的迭代器。
     */
    template <typename InputIt,
              typename std::enable_if<!std::is_integral<InputIt>::value, int>::type = 0>
    iterator insert(const_iterator pos, InputIt first, InputIt last) {
        iterator result = iterator(this, const_cast<Node*>(pos.node()));
        bool first_inserted = false;
        for (; first != last; ++first) {
            iterator inserted = insert(pos, *first);
            if (!first_inserted) {
                result = inserted;
                first_inserted = true;
            }
        }
        return result;
    }

    /// @brief 在 `pos` 前插入初始化列表。
    iterator insert(const_iterator pos, std::initializer_list<T> values) {
        return insert(pos, values.begin(), values.end());
    }

    /**
     * @brief 删除 `pos` 指向的节点。
     *
     * @param pos [in] 待删位置；必须可解引用。
     * @return 被删元素的下一个位置（可能是 `end()`）。
     *
     * @note 只使 `pos` 失效；其他节点的引用/指针/迭代器保持有效。
     */
    iterator erase(const_iterator pos) {
        Node* node = const_cast<Node*>(pos.node());
        Node* next = node->next;
        Unlink(node);
        DestroyNodeValue(node);
        --m_size;
        Release(node);
        return iterator(this, next);
    }

    /**
     * @brief 删除 `[first, last)`。
     *
     * @param first [in] 起始位置。
     * @param last [in] 结束位置（不含）；可以是 `end()`。
     * @return `last` 对应的迭代器。
     */
    iterator erase(const_iterator first, const_iterator last) {
        while (first != last) {
            first = erase(first);
        }
        return iterator(this, const_cast<Node*>(last.node()));
    }

    /**
     * @brief 删除头部元素；空链表抛 `std::out_of_range`。
     */
    void pop_front() {
        if (empty()) {
            throw std::out_of_range("KInlineList::pop_front: empty");
        }
        Node* node = m_head;
        Unlink(node);
        DestroyNodeValue(node);
        --m_size;
        Release(node);
    }

    /**
     * @brief 删除尾部元素；空链表抛 `std::out_of_range`。
     */
    void pop_back() {
        if (empty()) {
            throw std::out_of_range("KInlineList::pop_back: empty");
        }
        Node* node = m_tail;
        Unlink(node);
        DestroyNodeValue(node);
        --m_size;
        Release(node);
    }

    /// @brief 取出并删除头部元素（本实现的扩展，非 STL 接口）。
    T take_front() {
        if (empty()) {
            throw std::out_of_range("KInlineList::take_front: empty");
        }
        T value(std::move(front()));
        pop_front();
        return value;
    }

    /// @brief 取出并删除尾部元素（本实现的扩展，非 STL 接口）。
    T take_back() {
        if (empty()) {
            throw std::out_of_range("KInlineList::take_back: empty");
        }
        T value(std::move(back()));
        pop_back();
        return value;
    }

    /// @brief 头元素引用；空链表上调用是未定义行为。
    reference front() noexcept { return m_head->value(); }
    const_reference front() const noexcept { return m_head->value(); }
    /// @brief 尾元素引用；空链表上调用是未定义行为。
    reference back() noexcept { return m_tail->value(); }
    const_reference back() const noexcept { return m_tail->value(); }

    /// @brief 元素个数。
    size_type size() const noexcept { return m_size; }
    /// @brief 是否为空。
    bool empty() const noexcept { return m_size == 0; }

    /// @brief 清空并释放全部堆节点；池节点回到自由链。
    void clear() noexcept {
        Node* node = m_head;
        while (node != nullptr) {
            Node* next = node->next;
            DestroyNodeValue(node);
            Release(node);
            node = next;
        }
        m_head = nullptr;
        m_tail = nullptr;
        m_size = 0;
    }

    /**
     * @brief 与另一个链表交换内容。
     *
     * @param other [in,out] 另一条链表。
     *
     * @note O(n)：需要修正池节点的 `owner`，但**节点地址不变**；交换后原迭代器
     *       仍指向原元素，只是归属容器互换（与 `标准库 list::swap` 的可用性一致）。
     */
    void swap(KInlineList& other) noexcept {
        if (this == &other) {
            return;
        }
        using std::swap;
        swap(m_head, other.m_head);
        swap(m_tail, other.m_tail);
        swap(m_free, other.m_free);
        swap(m_size, other.m_size);
        for (Node* node = m_head; node != nullptr; node = node->next) {
            if (node->owner != nullptr) {
                node->owner = this;
            }
        }
        for (Node* node = other.m_head; node != nullptr; node = node->next) {
            if (node->owner != nullptr) {
                node->owner = &other;
            }
        }
        for (Node* node = m_free; node != nullptr; node = node->next) {
            if (node->owner != nullptr) {
                node->owner = this;
            }
        }
        for (Node* node = other.m_free; node != nullptr; node = node->next) {
            if (node->owner != nullptr) {
                node->owner = &other;
            }
        }
    }

    iterator begin() noexcept { return iterator(this, m_head); }
    iterator end() noexcept { return iterator(this, nullptr); }
    const_iterator begin() const noexcept { return const_iterator(this, m_head); }
    const_iterator end() const noexcept { return const_iterator(this, nullptr); }
    const_iterator cbegin() const noexcept { return const_iterator(this, m_head); }
    const_iterator cend() const noexcept { return const_iterator(this, nullptr); }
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
    friend bool operator==(const KInlineList& lhs, const KInlineList& rhs) {
        if (lhs.size() != rhs.size()) {
            return false;
        }
        auto left = lhs.begin();
        auto right = rhs.begin();
        for (; left != lhs.end(); ++left, ++right) {
            if (!(*left == *right)) {
                return false;
            }
        }
        return true;
    }
    /// @brief 逐元素不等比较。
    friend bool operator!=(const KInlineList& lhs, const KInlineList& rhs) {
        return !(lhs == rhs);
    }
    /// @brief ADL `swap`（`using std::swap; swap(a, b)` 可发现）。
    friend void swap(KInlineList& lhs, KInlineList& rhs) noexcept {
        lhs.swap(rhs);
    }

private:
    static constexpr unsigned char kEngaged = 0x01;

    /// @brief 把所有池节点串成自由链，并标记归属。
    void InitializePool() noexcept {
        for (size_type i = 0; i < N; ++i) {
            m_pool[i].owner = this;
            m_pool[i].flags = 0;
            m_pool[i].prev = nullptr;
            m_pool[i].next = (i + 1 < N) ? &m_pool[i + 1] : nullptr;
        }
        m_free = &m_pool[0];
    }

    /// @brief 分配一个裸节点内存（over-aligned 时走 aligned new）。
    static Node* AllocNode() {
        void* raw = nullptr;
#if defined(__STDCPP_DEFAULT_NEW_ALIGNMENT__)
        constexpr std::size_t kDefaultNewAlignment =
            static_cast<std::size_t>(__STDCPP_DEFAULT_NEW_ALIGNMENT__);
#else
        constexpr std::size_t kDefaultNewAlignment =
            static_cast<std::size_t>(alignof(std::max_align_t));
#endif
        if constexpr (alignof(Node) > kDefaultNewAlignment) {
            raw = ::operator new(sizeof(Node), std::align_val_t{alignof(Node)});
        } else {
            raw = ::operator new(sizeof(Node));
        }
        return static_cast<Node*>(raw);
    }

    /// @brief 释放 `AllocNode` 返回的节点（先显式析构 value）。
    ///
    /// @note noinline：`Release` 已把池节点分流，只有堆节点会走到这里；
    ///       GCC 的路径分析无法证明这一点，会对内联后的 `operator delete`
    ///       报 `-Wfree-nonheap-object` 误报。
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((noinline))
#endif
    static void FreeNode(Node* node) noexcept {
#if defined(__STDCPP_DEFAULT_NEW_ALIGNMENT__)
        constexpr std::size_t kDefaultNewAlignment =
            static_cast<std::size_t>(__STDCPP_DEFAULT_NEW_ALIGNMENT__);
#else
        constexpr std::size_t kDefaultNewAlignment =
            static_cast<std::size_t>(alignof(std::max_align_t));
#endif
        node->~Node();
        if constexpr (alignof(Node) > kDefaultNewAlignment) {
            ::operator delete(node, std::align_val_t{alignof(Node)});
        } else {
            ::operator delete(node);
        }
    }

    /// @brief 取一个节点：优先池自由链，否则堆分配。
    Node* Acquire() {
        if (m_free != nullptr) {
            Node* node = m_free;
            m_free = node->next;
            node->prev = nullptr;
            node->next = nullptr;
            node->flags = 0;
            return node;
        }
        Node* node = new (AllocNode()) Node();
        node->owner = nullptr;
        return node;
    }

    /// @brief 释放节点：池节点回自由链，堆节点 delete。
    void Release(Node* node) noexcept {
        if (node->owner == this) {
            node->prev = nullptr;
            node->next = m_free;
            m_free = node;
            return;
        }
        FreeNode(node);
    }

    /// @brief 把 `node` 链接到 `pos` 前；`pos == nullptr` 表示尾部。
    void LinkBefore(Node* pos, Node* node) noexcept {
        node->prev = (pos != nullptr) ? pos->prev : m_tail;
        node->next = pos;
        if (node->prev != nullptr) {
            node->prev->next = node;
        } else {
            m_head = node;
        }
        if (pos != nullptr) {
            pos->prev = node;
        } else {
            m_tail = node;
        }
    }

    /// @brief 从链表摘除节点，不改动其存储。
    void Unlink(Node* node) noexcept {
        if (node->prev != nullptr) {
            node->prev->next = node->next;
        } else {
            m_head = node->next;
        }
        if (node->next != nullptr) {
            node->next->prev = node->prev;
        } else {
            m_tail = node->prev;
        }
        node->prev = nullptr;
        node->next = nullptr;
    }

    /// @brief 若节点持有元素则调用析构并清标志。
    static void DestroyNodeValue(Node* node) noexcept {
        if ((node->flags & kEngaged) != 0) {
            node->value().~T();
            node->flags &= static_cast<unsigned char>(~kEngaged);
        }
    }

    /// @brief 逐元素移动 `other` 到空的本对象，然后清空 `other`。
    void MoveFrom(KInlineList& other) {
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

    Node m_pool[N];          ///< 内联节点池
    Node* m_head = nullptr;  ///< 头节点
    Node* m_tail = nullptr;  ///< 尾节点
    Node* m_free = nullptr;  ///< 池自由链
    size_type m_size = 0;    ///< 元素个数

    /**
     * @brief 双向迭代器：持链表指针 + 节点指针；`end()` 的节点为 nullptr。
     *
     * @tparam IsConst true 为 const_iterator。
     */
    template <bool IsConst>
    class BasicIterator {
    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using value_type = T;
        using difference_type = std::ptrdiff_t;
        using reference = typename std::conditional<IsConst, const T&, T&>::type;
        using pointer = typename std::conditional<IsConst, const T*, T*>::type;

        BasicIterator() noexcept : m_owner(nullptr), m_node(nullptr) {}

        /// @brief 非 const 到 const 的隐式转换。
        template <bool OtherConst,
                  typename std::enable_if<IsConst && !OtherConst, int>::type = 0>
        BasicIterator(const BasicIterator<OtherConst>& other) noexcept
            : m_owner(other.m_owner), m_node(other.m_node) {}

        reference operator*() const { return m_node->value(); }
        pointer operator->() const { return &m_node->value(); }

        BasicIterator& operator++() noexcept {
            m_node = m_node->next;
            return *this;
        }
        BasicIterator operator++(int) noexcept {
            BasicIterator copy(*this);
            ++(*this);
            return copy;
        }
        BasicIterator& operator--() noexcept {
            m_node = (m_node != nullptr) ? m_node->prev : m_owner->m_tail;
            return *this;
        }
        BasicIterator operator--(int) noexcept {
            BasicIterator copy(*this);
            --(*this);
            return copy;
        }

        friend bool operator==(const BasicIterator& lhs,
                               const BasicIterator& rhs) noexcept {
            return lhs.m_node == rhs.m_node;
        }
        friend bool operator!=(const BasicIterator& lhs,
                               const BasicIterator& rhs) noexcept {
            return !(lhs == rhs);
        }

        /// @brief 访问底层节点（侵入式用法）；`end()` 返回 nullptr。
        ///
        /// `const_iterator` 返回 `const Node*`，避免通过 const 迭代器改写元素
        /// （原来的 `Node* node() const` 是 const 漏洞）。
        typename std::conditional<IsConst, const Node*, Node*>::type node() const
            noexcept {
            return m_node;
        }

    private:
        template <bool>
        friend class BasicIterator;
        friend class KInlineList;

        using Owner = typename std::conditional<IsConst, const KInlineList*,
                                                KInlineList*>::type;
        BasicIterator(Owner owner, Node* node) noexcept
            : m_owner(owner), m_node(node) {}

        Owner m_owner;
        Node* m_node;
    };
};

}  // namespace go2cpp::container
