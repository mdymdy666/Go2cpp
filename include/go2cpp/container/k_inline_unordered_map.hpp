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
 */
#pragma once

#include <cstddef>
#include <functional>
#include <initializer_list>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace go2cpp::container {

/**
 * @brief 内联容量 `N` 的无序映射，溢出后用自研链地址哈希表。
 *
 * @tparam K 键类型；要求可拷贝构造、可哈希。
 * @tparam V 值类型；要求可移动构造、可析构。
 * @tparam N 内联键值对个数，必须 ≥ 1；默认 8。
 */
template <typename K, typename V, std::size_t N = 8>
class KInlineUnorderedMap {
    static_assert(N >= 1, "KInlineUnorderedMap 的内联容量 N 必须 >= 1");
    static_assert(std::is_copy_constructible<K>::value, "K 必须可拷贝构造");
    static_assert(std::is_move_constructible<V>::value, "V 必须可移动构造");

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

    template <bool IsConst>
    class BasicIterator;

public:
    using iterator = BasicIterator<false>;
    using const_iterator = BasicIterator<true>;

    static constexpr size_type inline_capacity() noexcept { return N; }

    KInlineUnorderedMap() noexcept = default;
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
        delete node;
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
        delete node;
        --m_heap_size;
        return 1;
    }

    iterator erase(const_iterator first, const_iterator last) {
        while (first != last) {
            first = erase(first);
        }
        if (last.m_heap_mode) {
            return iterator(this, true, last.m_bucket, last.m_node);
        }
        return iterator(this, last.m_index);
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
                    delete node;
                    node = next;
                }
            }
            delete[] m_buckets;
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
        Node* node = new Node(m_buckets[bucket], std::move(value));
        m_buckets[bucket] = node;
        ++m_heap_size;
        return node;
    }

    void Rehash(size_type new_count) {
        Node** new_buckets = new Node*[new_count]();
        for (size_type i = 0; i < m_bucket_count; ++i) {
            Node* node = m_buckets[i];
            while (node != nullptr) {
                Node* next = node->next;
                const size_type bucket =
                    hasher{}(node->value.first) & (new_count - 1);
                node->next = new_buckets[bucket];
                new_buckets[bucket] = node;
                node = next;
            }
        }
        delete[] m_buckets;
        m_buckets = new_buckets;
        m_bucket_count = new_count;
    }

    void MigrateInlineToHeap() {
        for (size_type i = 0; i < m_size; ++i) {
            value_type* entry = EntryPtr(i);
            (void)InsertNode(std::move(*entry));
            entry->~value_type();
        }
        m_size = 0;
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
