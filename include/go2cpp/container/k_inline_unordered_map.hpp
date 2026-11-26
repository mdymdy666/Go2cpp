/**
 * @file k_inline_unordered_map.hpp
 * @brief `KInlineUnorderedMap<K, V, N>`：内联数组 + 自研链地址哈希表。
 *
 * @details 结构对照（**自行实现，不 include STL 容器**）：
 *   - Redis hash 双编码思路：≤N 时 field/value 连续存放、线性扫描（listpack）；
 *     超过 N 后进入哈希表（dict）；
 *   - 哈希表采用**桶数组 + 单链**（对照 `hashtable.h` 的 `_Hash_node`/桶链）：
 *     `m_buckets` 是 `Node*` 数组（2 的幂），每个节点带 `next`；负载因子 1.0，
 *     超过时 2x rehash，节点地址不变（只重挂链）；
 *   - 溢出后**不立即迁移**内联元素：新元素先进入哈希表，等堆元素达到 N 个
 *     （总 2N）再一次性迁移内联，减少中档的迁移成本。
 *
 * ## 模块定位
 *
 * `container` 模块的小型无序映射。上游是业务代码；下游只有 `std::hash` /
 * `std::equal_to`（哈希函数与比较器，不是容器）与裸内存分配。
 *
 * ## 本文件定义什么
 *
 * - `KInlineUnorderedMap<K, V, N>`：`insert/emplace/erase/find/contains/count/
 *   at/operator[]/size/empty/clear/begin/end/swap`，`value_type=pair<const K,V>`。
 *
 * ## 边界与陷阱
 *
 * - 首次溢出、迁移、rehash 会使既有迭代器/引用失效（与标准库哈希表一致）。
 * - `operator[]` 要求 V 可默认构造；`at` 缺失键抛 `std::out_of_range`。
 * - 迭代顺序不保证；迭代器按「内联数组 → 桶数组」两段遍历。
 * ## 对标 STL 的差异表（标准库 unordered_map）
 *
 * | 维度 | 标准库 unordered_map | KInlineUnorderedMap<K,V,N> | 影响 |
 * |---|---|---|---|
 * | 小表布局 | 恒为桶数组 + 链（一次分配） | ≤N 内联数组线性扫描（零分配） | 小表快 2.4–3.2x |
 * | 溢出结构 | 桶数组 + 链，负载因子 1.0 | 同（自研链地址哈希，2 的幂桶） | 大表 1.06–1.12x |
 * | allocator | 支持 | **不支持自定义 allocator** | 无法接 arena/池 |
 * | hasher/equal | 模板参数 | 固定 `std::hash<K>` / `std::equal_to<K>` | 不能换哈希函数 |
 * | 接口 | 全量（rehash/reserve/bucket_xxx/emplace_hint/try_emplace） | 子集：`insert/emplace/erase/find/contains/count/at/[]/size/empty/clear/swap/==/!=` | 无 rehash/reserve/bucket_xxx 公开接口 |
 * | 迭代器 | forward，`rehash` 失效 | forward（无 rbegin/rend）；迁移/rehash 失效 | — |
 * | 异常安全 | emplace 强、rehash 基本 | emplace 强、迁移强（先拷贝后挂链）、rehash 强（hash 不抛前提，两阶段） | 比 std 更明确 |
 * | 性能（ratio=std/KInline，三轮） | 基准 | 小 2.37–3.17x、中 1.38–1.51x、大 1.06–1.12x | 全档不低于 std |
 */
#pragma once

#include <cstddef>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

// 测试专用分配失败注入（P2）：仅当测试目标定义
// GO2CPP_KINLINE_TEST_ALLOC_INJECTION=1 时声明钩子；生产构建中钩子为空，
// 不引入任何全局状态或额外分支（不改公开签名 / ABI）。
#if defined(GO2CPP_KINLINE_TEST_ALLOC_INJECTION) && GO2CPP_KINLINE_TEST_ALLOC_INJECTION
namespace go2cpp::container::kinline_test_hook {
/// @brief 每次容器裸分配前调用；测试实现可抛 std::bad_alloc 模拟 OOM。
void OnAllocationBeforeAlloc();
}  // namespace go2cpp::container::kinline_test_hook
#define GO2CPP_KINLINE_TEST_ALLOC_HOOK() \
    ::go2cpp::container::kinline_test_hook::OnAllocationBeforeAlloc()
#else
#define GO2CPP_KINLINE_TEST_ALLOC_HOOK() ((void)0)
#endif

namespace go2cpp::container {

/**
 * @brief 内联容量 `N` 的无序映射，溢出后用自研链地址哈希表。
 *
 * @tparam K 键类型；要求可拷贝构造、可哈希。
 * @tparam V 值类型；要求可拷贝构造、可析构（迁移按拷贝实现，不支持 move-only）。
 * @tparam N 内联键值对个数，必须 ≥ 1；默认 8。
 */
template <typename K, typename V, std::size_t N = 8>
class KInlineUnorderedMap {
    static_assert(N >= 1, "KInlineUnorderedMap 的内联容量 N 必须 >= 1");
    static_assert(std::is_copy_constructible<K>::value, "K 必须可拷贝构造");
    // 迁移路径按拷贝构造实现（见 MigrateInlineToHeap）：拷贝是强异常保证的
    // 前提；代价是 V 必须可拷贝。move-only 类型（unique_ptr 等）在这一行
    // 直接失败，而不是在堆增长的 Migrate 深处报难定位的模板错误。
    static_assert(std::is_copy_constructible<V>::value,
                  "V 必须可拷贝构造：KInlineUnorderedMap 的迁移按拷贝实现，"
                  "不支持 move-only 值类型");

public:
    using key_type = K;
    using mapped_type = V;
    using value_type = std::pair<const K, V>;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using hasher = std::hash<K>;
    using key_equal = std::equal_to<K>;
    using reference = value_type&;
    using const_reference = const value_type&;
    using pointer = value_type*;
    using const_pointer = const value_type*;

private:
    using Storage = typename std::aligned_storage<sizeof(value_type),
                                                  alignof(value_type)>::type;

    struct Node {
        Node* next;
        value_type value;
        Node(Node* next_node, value_type&& v)
            : next(next_node), value(std::move(v)) {}
    };

    /// @brief 分配一个裸节点（over-aligned 时走 aligned new）。
    static Node* AllocNode() {
        GO2CPP_KINLINE_TEST_ALLOC_HOOK();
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

    /// @brief 释放节点（显式析构 value）。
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

    /// @brief 分配并清零桶数组。
    static Node** AllocBuckets(size_type count) {
        GO2CPP_KINLINE_TEST_ALLOC_HOOK();
        void* raw = ::operator new(sizeof(Node*) * count);
        std::memset(raw, 0, sizeof(Node*) * count);
        return static_cast<Node**>(raw);
    }

    /// @brief 释放桶数组。
    static void FreeBuckets(Node** buckets) noexcept { ::operator delete(buckets); }

    template <bool IsConst>
    class BasicIterator;

public:
    using iterator = BasicIterator<false>;
    using const_iterator = BasicIterator<true>;

    static constexpr size_type inline_capacity() noexcept { return N; }

    KInlineUnorderedMap() noexcept = default;

    /// @brief 从初始化列表构造（逐元素插入；失败时清理）。
    KInlineUnorderedMap(std::initializer_list<value_type> values)
        : KInlineUnorderedMap() {
        try {
            for (const value_type& entry : values) {
                (void)emplace(entry);
            }
        } catch (...) {
            clear();
            throw;
        }
    }

    ~KInlineUnorderedMap() { clear(); }

    KInlineUnorderedMap(const KInlineUnorderedMap& other) : KInlineUnorderedMap() {
        for (const value_type& entry : other) {
            (void)emplace(entry);
        }
    }

    KInlineUnorderedMap& operator=(const KInlineUnorderedMap& other) {
        if (this != &other) {
            clear();
            for (const value_type& entry : other) {
                (void)emplace(entry);
            }
        }
        return *this;
    }

    /// @brief 以初始化列表赋值（基本保证：失败时本容器为空）。
    KInlineUnorderedMap& operator=(std::initializer_list<value_type> values) {
        clear();
        try {
            for (const value_type& entry : values) {
                (void)emplace(entry);
            }
        } catch (...) {
            clear();
            throw;
        }
        return *this;
    }

    KInlineUnorderedMap(KInlineUnorderedMap&& other) : KInlineUnorderedMap() {
        MoveFrom(other);
    }

    KInlineUnorderedMap& operator=(KInlineUnorderedMap&& other) {
        if (this != &other) {
            clear();
            MoveFrom(other);
        }
        return *this;
    }

    /**
     * @brief 原地构造并插入；键已存在时不覆盖（标准库 emplace 语义）。
     *
     * @param args [in] 传给 `value_type` 构造函数的参数。
     * @return `{迭代器, 是否新插入}`。
     */
    template <typename... Args>
    std::pair<iterator, bool> emplace(Args&&... args) {
        value_type candidate(std::forward<Args>(args)...);
        if (m_size > 0) {
            const size_type index = FindInline(candidate.first);
            if (index != npos) {
                return {iterator(this, index), false};
            }
        }
        Node* existing = FindNode(candidate.first);
        if (existing != nullptr) {
            return {iterator(this, true, BucketOf(existing->value.first), existing), false};
        }
        if (m_heap_size == 0 && m_size < N) {
            new (&m_inline[m_size]) value_type(std::move(candidate));
            ++m_size;
            return {iterator(this, m_size - 1), true};
        }
        if (m_buckets == nullptr) {
            Rehash(16);
        }
        if (m_size > 0 && m_heap_size >= N) {
            MigrateInlineToHeap();
        }
        Node* node = InsertNode(std::move(candidate));
        return {iterator(this, true, BucketOf(node->value.first), node), true};
    }

    std::pair<iterator, bool> insert(const value_type& value) {
        return emplace(value);
    }
    std::pair<iterator, bool> insert(value_type&& value) {
        return emplace(std::move(value));
    }
    template <typename InputIt>
    void insert(InputIt first, InputIt last) {
        for (; first != last; ++first) {
            (void)insert(*first);
        }
    }
    void insert(std::initializer_list<value_type> values) {
        insert(values.begin(), values.end());
    }

    /// @brief 删除迭代器指向的元素，返回下一个位置。
    iterator erase(const_iterator pos) {
        if (!pos.m_heap_mode) {
            const size_type index = pos.m_index;
            value_type* entry = EntryPtr(index);
            entry->~value_type();
            for (size_type i = index + 1; i < m_size; ++i) {
                value_type* source = EntryPtr(i);
                new (&m_inline[i - 1]) value_type(std::move(*source));
                source->~value_type();
            }
            --m_size;
            return index < m_size ? iterator(this, index) : end();
        }
        Node* node = pos.m_node;
        const size_type bucket = pos.m_bucket;
        Node** link = &m_buckets[bucket];
        while (*link != node) {
            link = &((*link)->next);
        }
        *link = node->next;
        Node* next = node->next;
        FreeNode(node);
        --m_heap_size;
        return next != nullptr ? iterator(this, true, bucket, next)
                               : NextHeapIterator(bucket + 1);
    }

    /// @brief 按键删除，返回删除个数（0 或 1）。
    size_type erase(const K& key) {
        if (m_size > 0) {
            const size_type index = FindInline(key);
            if (index != npos) {
                (void)erase(const_iterator(this, index));
                return 1;
            }
        }
        if (m_buckets == nullptr) {
            return 0;
        }
        const size_type bucket = BucketOf(key);
        Node** link = &m_buckets[bucket];
        while (*link != nullptr && !key_equal{}((*link)->value.first, key)) {
            link = &((*link)->next);
        }
        if (*link == nullptr) {
            return 0;
        }
        Node* node = *link;
        *link = node->next;
        FreeNode(node);
        --m_heap_size;
        return 1;
    }

    /**
     * @brief 删除区间 [first, last)，返回 last 之后的位置。
     *
     * @details 内联元素删除会把后续元素前移，`last` 携带的 `m_index` 因此
     *          不再指向原位置：删空内联后 `first` 会变成 `end()`（heap 模式），
     *          与仍处内联模式的 `last` 永不相等，继续 `erase(end())` 会解
     *          引用空桶数组（ASan/UBSan 实测 SEGV）。因此不能简单
     *          `while (first != last) first = erase(first)`，改为拆两段：
     *          - 内联段：按固定下标反复删，每删一个后移元素前移一格，
     *            删 count 次即删完 [begin_index, inline_end)；
     *          - 哈希段：节点地址稳定，从 first（或内联清空后的堆首）逐个
     *            `erase(pos)`，返回的 next 始终有效，直到命中 last。
     */
    iterator erase(const_iterator first, const_iterator last) {
        if (first == last) {
            return last.m_heap_mode
                       ? iterator(this, true, last.m_bucket, last.m_node)
                       : iterator(this, last.m_index);
        }
        if (!first.m_heap_mode) {
            const size_type begin_index = first.m_index;
            size_type inline_end = last.m_heap_mode ? m_size : last.m_index;
            if (inline_end > m_size) {
                inline_end = m_size;
            }
            const size_type count =
                inline_end > begin_index ? inline_end - begin_index : 0;
            for (size_type i = 0; i < count; ++i) {
                (void)erase(const_iterator(this, begin_index));
            }
            if (!last.m_heap_mode) {
                const size_type remaining = last.m_index - count;
                return remaining < m_size ? iterator(this, remaining)
                                          : NextHeapIterator(0);
            }
        }
        const_iterator cursor =
            first.m_heap_mode ? first : const_iterator(NextHeapIterator(0));
        while (cursor != last) {
            cursor = erase(cursor);
        }
        return iterator(this, true, cursor.m_bucket, cursor.m_node);
    }

    /// @brief 查找键；缺失返回 `end()`。
    iterator find(const K& key) {
        if (m_size > 0) {
            const size_type index = FindInline(key);
            if (index != npos) {
                return iterator(this, index);
            }
        }
        Node* node = FindNode(key);
        return node == nullptr
                   ? end()
                   : iterator(this, true, BucketOf(key), node);
    }

    const_iterator find(const K& key) const {
        if (m_size > 0) {
            const size_type index = FindInline(key);
            if (index != npos) {
                return const_iterator(this, index);
            }
        }
        Node* node = FindNode(key);
        return node == nullptr
                   ? end()
                   : const_iterator(this, true, BucketOf(key), node);
    }

    bool contains(const K& key) const { return find(key) != end(); }
    size_type count(const K& key) const { return contains(key) ? 1 : 0; }

    V& at(const K& key) {
        iterator position = find(key);
        if (position == end()) {
            throw std::out_of_range("KInlineUnorderedMap::at: key not found");
        }
        return position->second;
    }

    const V& at(const K& key) const {
        const_iterator position = find(key);
        if (position == end()) {
            throw std::out_of_range("KInlineUnorderedMap::at: key not found");
        }
        return position->second;
    }

    V& operator[](const K& key) {
        iterator position = find(key);
        if (position != end()) {
            return position->second;
        }
        return emplace(key, V()).first->second;
    }

    size_type size() const noexcept { return m_size + m_heap_size; }
    bool empty() const noexcept { return size() == 0; }

    void clear() noexcept {
        for (size_type i = 0; i < m_size; ++i) {
            EntryPtr(i)->~value_type();
        }
        m_size = 0;
        if (m_buckets != nullptr) {
            for (size_type i = 0; i < m_bucket_count; ++i) {
                Node* node = m_buckets[i];
                while (node != nullptr) {
                    Node* next = node->next;
                    FreeNode(node);
                    node = next;
                }
            }
            FreeBuckets(m_buckets);
            m_buckets = nullptr;
            m_bucket_count = 0;
            m_heap_size = 0;
        }
    }

    void swap(KInlineUnorderedMap& other) {
        if (this == &other) {
            return;
        }
        KInlineUnorderedMap temporary(std::move(other));
        other = std::move(*this);
        *this = std::move(temporary);
    }

    /// @brief 无序相等比较：大小相等且每个键在对方存在、值相等。
    friend bool operator==(const KInlineUnorderedMap& lhs,
                           const KInlineUnorderedMap& rhs) {
        if (lhs.size() != rhs.size()) {
            return false;
        }
        for (const value_type& entry : lhs) {
            const_iterator position = rhs.find(entry.first);
            if (position == rhs.end() || !(position->second == entry.second)) {
                return false;
            }
        }
        return true;
    }
    friend bool operator!=(const KInlineUnorderedMap& lhs,
                           const KInlineUnorderedMap& rhs) {
        return !(lhs == rhs);
    }
    /// @brief ADL `swap`（可能分配，不标 noexcept）。
    friend void swap(KInlineUnorderedMap& lhs, KInlineUnorderedMap& rhs) {
        lhs.swap(rhs);
    }

    iterator begin() {
        if (m_size > 0) {
            return iterator(this, 0);
        }
        return NextHeapIterator(0);
    }
    iterator end() { return iterator(this, true, 0, nullptr); }
    const_iterator begin() const {
        if (m_size > 0) {
            return const_iterator(this, 0);
        }
        return NextHeapConstIterator(0);
    }
    const_iterator end() const { return const_iterator(this, true, 0, nullptr); }
    const_iterator cbegin() const { return begin(); }
    const_iterator cend() const { return end(); }

private:
    static constexpr size_type npos = static_cast<size_type>(-1);

    value_type* EntryPtr(size_type index) noexcept {
        return std::launder(reinterpret_cast<value_type*>(&m_inline[index]));
    }
    const value_type* EntryPtr(size_type index) const noexcept {
        return std::launder(
            reinterpret_cast<const value_type*>(&m_inline[index]));
    }

    size_type FindInline(const K& key) const {
        const key_equal equal;
        for (size_type i = 0; i < m_size; ++i) {
            if (equal(EntryPtr(i)->first, key)) {
                return i;
            }
        }
        return npos;
    }

    size_type BucketOf(const K& key) const noexcept {
        return hasher{}(key) & (m_bucket_count - 1);
    }

    Node* FindNode(const K& key) const {
        if (m_buckets == nullptr) {
            return nullptr;
        }
        const key_equal equal;
        const size_type bucket = BucketOf(key);
        for (Node* node = m_buckets[bucket]; node != nullptr; node = node->next) {
            if (equal(node->value.first, key)) {
                return node;
            }
        }
        return nullptr;
    }

    Node* InsertNode(value_type&& value) {
        if (m_heap_size + 1 > m_bucket_count) {
            Rehash(m_bucket_count == 0 ? 16 : m_bucket_count * 2);
        }
        const size_type bucket = BucketOf(value.first);
        Node* node = new (AllocNode()) Node(m_buckets[bucket], std::move(value));
        m_buckets[bucket] = node;
        ++m_heap_size;
        return node;
    }

    /**
     * @brief 2x 重建桶数组并重挂全部节点。
     *
     * @note 强异常保证：先把全部节点收集到临时数组、算好新桶号，再统一
     *       改写 `next`。哈希函数在改写之前调用，抛异常时旧链未被触碰，
     *       只释放临时数组与新桶（旧实现边遍历边改写，hash 抛异常会留下
     *       断裂/成环的链）。
     */
    void Rehash(size_type new_count) {
        Node** new_buckets = AllocBuckets(new_count);
        if (m_heap_size == 0) {
            FreeBuckets(m_buckets);
            m_buckets = new_buckets;
            m_bucket_count = new_count;
            return;
        }
        Node** nodes = nullptr;
        size_type* bucket_ids = nullptr;
        try {
            GO2CPP_KINLINE_TEST_ALLOC_HOOK();
            nodes = static_cast<Node**>(
                ::operator new(sizeof(Node*) * m_heap_size));
            GO2CPP_KINLINE_TEST_ALLOC_HOOK();
            bucket_ids = static_cast<size_type*>(
                ::operator new(sizeof(size_type) * m_heap_size));
            size_type count = 0;
            for (size_type i = 0; i < m_bucket_count; ++i) {
                for (Node* node = m_buckets[i]; node != nullptr;
                     node = node->next) {
                    nodes[count++] = node;
                }
            }
            for (size_type i = 0; i < count; ++i) {
                bucket_ids[i] =
                    hasher{}(nodes[i]->value.first) & (new_count - 1);
            }
            for (size_type i = 0; i < count; ++i) {
                nodes[i]->next = new_buckets[bucket_ids[i]];
                new_buckets[bucket_ids[i]] = nodes[i];
            }
        } catch (...) {
            ::operator delete(nodes);
            ::operator delete(bucket_ids);
            FreeBuckets(new_buckets);
            throw;
        }
        ::operator delete(nodes);
        ::operator delete(bucket_ids);
        FreeBuckets(m_buckets);
        m_buckets = new_buckets;
        m_bucket_count = new_count;
    }

    /**
     * @brief 把内联元素迁移到哈希表。
     *
     * @note 强异常保证：先用**拷贝**构造全部独立节点（不挂链），全部成功
     *       并算好桶号后才统一挂链、析构源元素。任何一步抛异常只释放临时
     *       节点，内联元素与容器状态不变（旧实现边移边析构，失败会留下
     *       已析构但计数未减的槽位，`clear()` 会二次析构）。
     * @note 临时数组放堆上（`::operator new` 裸内存块），不用
     *       `Node* staging[N]` 栈数组：N 是模板参数，取大值会爆栈；也不用
     *       `std::vector`，本容器禁止 STL 容器依赖。
     */
    void MigrateInlineToHeap() {
        GO2CPP_KINLINE_TEST_ALLOC_HOOK();
        Node** staging =
            static_cast<Node**>(::operator new(sizeof(Node*) * N));
        size_type* buckets = nullptr;
        size_type count = 0;
        try {
            GO2CPP_KINLINE_TEST_ALLOC_HOOK();
            buckets =
                static_cast<size_type*>(::operator new(sizeof(size_type) * N));
            for (; count < m_size; ++count) {
                value_type copy(*EntryPtr(count));
                staging[count] =
                    new (AllocNode()) Node(nullptr, std::move(copy));
            }
            for (size_type i = 0; i < m_size; ++i) {
                buckets[i] = BucketOf(staging[i]->value.first);
            }
        } catch (...) {
            for (size_type i = 0; i < count; ++i) {
                FreeNode(staging[i]);
            }
            ::operator delete(buckets);
            ::operator delete(staging);
            throw;
        }
        for (size_type i = 0; i < m_size; ++i) {
            staging[i]->next = m_buckets[buckets[i]];
            m_buckets[buckets[i]] = staging[i];
            ++m_heap_size;
        }
        for (size_type i = 0; i < m_size; ++i) {
            EntryPtr(i)->~value_type();
        }
        m_size = 0;
        ::operator delete(buckets);
        ::operator delete(staging);
    }

    iterator NextHeapIterator(size_type bucket) {
        while (bucket < m_bucket_count && m_buckets[bucket] == nullptr) {
            ++bucket;
        }
        return bucket < m_bucket_count
                   ? iterator(this, true, bucket, m_buckets[bucket])
                   : end();
    }

    const_iterator NextHeapConstIterator(size_type bucket) const {
        while (bucket < m_bucket_count && m_buckets[bucket] == nullptr) {
            ++bucket;
        }
        return bucket < m_bucket_count
                   ? const_iterator(this, true, bucket, m_buckets[bucket])
                   : end();
    }

    void MoveFrom(KInlineUnorderedMap& other) {
        for (value_type& entry : other) {
            (void)emplace(std::move(entry));
        }
        other.clear();
    }

    Storage m_inline[N];
    Node** m_buckets = nullptr;
    size_type m_size = 0;
    size_type m_heap_size = 0;
    size_type m_bucket_count = 0;

    template <bool IsConst>
    class BasicIterator {
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = typename KInlineUnorderedMap::value_type;
        using difference_type = std::ptrdiff_t;
        using reference = typename std::conditional<IsConst, const value_type&,
                                                    value_type&>::type;
        using pointer = typename std::conditional<IsConst, const value_type*,
                                                  value_type*>::type;

        BasicIterator() noexcept
            : m_owner(nullptr), m_heap_mode(false), m_index(0), m_bucket(0),
              m_node(nullptr) {}

        template <bool OtherConst,
                  typename std::enable_if<IsConst && !OtherConst, int>::type = 0>
        BasicIterator(const BasicIterator<OtherConst>& other) noexcept
            : m_owner(other.m_owner),
              m_heap_mode(other.m_heap_mode),
              m_index(other.m_index),
              m_bucket(other.m_bucket),
              m_node(other.m_node) {}

        reference operator*() const {
            return m_heap_mode ? m_node->value : *m_owner->EntryPtr(m_index);
        }
        pointer operator->() const { return &(**this); }

        BasicIterator& operator++() {
            if (m_heap_mode) {
                m_node = m_node->next;
                if (m_node == nullptr) {
                    ++m_bucket;
                    while (m_bucket < m_owner->m_bucket_count &&
                           m_owner->m_buckets[m_bucket] == nullptr) {
                        ++m_bucket;
                    }
                    if (m_bucket < m_owner->m_bucket_count) {
                        m_node = m_owner->m_buckets[m_bucket];
                    }
                }
                return *this;
            }
            ++m_index;
            if (m_index >= m_owner->m_size) {
                m_heap_mode = true;
                m_bucket = 0;
                while (m_bucket < m_owner->m_bucket_count &&
                       m_owner->m_buckets[m_bucket] == nullptr) {
                    ++m_bucket;
                }
                m_node = m_bucket < m_owner->m_bucket_count
                             ? m_owner->m_buckets[m_bucket]
                             : nullptr;
            }
            return *this;
        }

        BasicIterator operator++(int) {
            BasicIterator copy(*this);
            ++(*this);
            return copy;
        }

        friend bool operator==(const BasicIterator& lhs,
                               const BasicIterator& rhs) {
            if (lhs.m_heap_mode != rhs.m_heap_mode) {
                return false;
            }
            return lhs.m_heap_mode ? lhs.m_node == rhs.m_node
                                   : lhs.m_index == rhs.m_index;
        }
        friend bool operator!=(const BasicIterator& lhs,
                               const BasicIterator& rhs) {
            return !(lhs == rhs);
        }

    private:
        template <bool>
        friend class BasicIterator;
        friend class KInlineUnorderedMap;
        using Owner = typename std::conditional<IsConst, const KInlineUnorderedMap*,
                                                KInlineUnorderedMap*>::type;

        BasicIterator(Owner owner, size_type index) noexcept
            : m_owner(owner), m_heap_mode(false), m_index(index), m_bucket(0),
              m_node(nullptr) {}
        BasicIterator(Owner owner, bool heap_mode, size_type bucket,
                      Node* node) noexcept
            : m_owner(owner), m_heap_mode(heap_mode), m_index(0),
              m_bucket(bucket), m_node(node) {}

        Owner m_owner;
        bool m_heap_mode;
        size_type m_index;
        size_type m_bucket;
        Node* m_node;
    };
};

}  // namespace go2cpp::container
