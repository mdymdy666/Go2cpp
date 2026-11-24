/**
 * @file k_inline_unordered_set.hpp
 * @brief `KInlineUnorderedSet<T, N>`：内联数组 + 自研链地址哈希集合。
 *
 * @details 结构与 `KInlineUnorderedMap` 相同（**自行实现，不 include STL 容器**）：
 *   - ≤N：元素连续存放在对象内，线性查找，零堆分配；
 *   - >N：桶数组 + 单链（对照 `hashtable.h` 的桶链），负载因子 1.0，2x rehash；
 *   - 溢出后先不迁移内联，堆元素达到 N 个时再一次性迁移，降低中档成本。
 *
 * ## 模块定位
 *
 * `container` 模块的小型无序集合；下游只有 `std::hash` / `std::equal_to`
 * 与裸内存分配。迭代器只读（与 `标准库 unordered_set` 一致）。
 *
 * ## 边界与陷阱
 *
 * - 首次溢出/迁移/rehash 使迭代器与引用失效。
 * - 迭代顺序不保证；迭代器按「内联数组 → 桶数组」两段遍历。
 */
#pragma once

#include <cstddef>
#include <functional>
#include <initializer_list>
#include <new>
#include <type_traits>
#include <utility>

namespace go2cpp::container {

/**
 * @brief 内联容量 `N` 的无序集合，溢出后用自研链地址哈希表。
 *
 * @tparam T 元素类型；要求可拷贝构造、可哈希。
 * @tparam N 内联元素个数，必须 ≥ 1；默认 8。
 */
template <typename T, std::size_t N = 8>
class KInlineUnorderedSet {
    static_assert(N >= 1, "KInlineUnorderedSet 的内联容量 N 必须 >= 1");
    static_assert(std::is_copy_constructible<T>::value, "T 必须可拷贝构造");

public:
    using key_type = T;
    using value_type = T;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using hasher = std::hash<T>;
    using key_equal = std::equal_to<T>;
    using reference = const T&;
    using const_reference = const T&;
    using pointer = const T*;
    using const_pointer = const T*;

private:
    using Storage = typename std::aligned_storage<sizeof(T), alignof(T)>::type;

    struct Node {
        Node* next;
        T value;
        Node(Node* next_node, T&& v) : next(next_node), value(std::move(v)) {}
    };

    template <bool IsConst>
    class BasicIterator;

public:
    using iterator = BasicIterator<false>;
    using const_iterator = BasicIterator<true>;

    static constexpr size_type inline_capacity() noexcept { return N; }

    KInlineUnorderedSet() noexcept = default;
    ~KInlineUnorderedSet() { clear(); }

    KInlineUnorderedSet(const KInlineUnorderedSet& other) : KInlineUnorderedSet() {
        for (const T& value : other) {
            (void)insert(value);
        }
    }

    KInlineUnorderedSet& operator=(const KInlineUnorderedSet& other) {
        if (this != &other) {
            clear();
            for (const T& value : other) {
                (void)insert(value);
            }
        }
        return *this;
    }

    KInlineUnorderedSet(KInlineUnorderedSet&& other) : KInlineUnorderedSet() {
        MoveFrom(other);
    }

    KInlineUnorderedSet& operator=(KInlineUnorderedSet&& other) {
        if (this != &other) {
            clear();
            MoveFrom(other);
        }
        return *this;
    }

    template <typename... Args>
    std::pair<iterator, bool> emplace(Args&&... args) {
        T candidate(std::forward<Args>(args)...);
        if (m_size > 0) {
            const size_type index = FindInline(candidate);
            if (index != npos) {
                return {iterator(this, index), false};
            }
        }
        Node* existing = FindNode(candidate);
        if (existing != nullptr) {
            return {iterator(this, true, BucketOf(existing->value), existing),
                    false};
        }
        if (m_heap_size == 0 && m_size < N) {
            new (&m_inline[m_size]) T(std::move(candidate));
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
        return {iterator(this, true, BucketOf(node->value), node), true};
    }

    std::pair<iterator, bool> insert(const T& value) { return emplace(value); }
    std::pair<iterator, bool> insert(T&& value) {
        return emplace(std::move(value));
    }
    template <typename InputIt>
    void insert(InputIt first, InputIt last) {
        for (; first != last; ++first) {
            (void)insert(*first);
        }
    }
    void insert(std::initializer_list<T> values) {
        insert(values.begin(), values.end());
    }

    iterator erase(const_iterator pos) {
        if (!pos.m_heap_mode) {
            const size_type index = pos.m_index;
            T* entry = EntryPtr(index);
            entry->~T();
            for (size_type i = index + 1; i < m_size; ++i) {
                T* source = EntryPtr(i);
                new (&m_inline[i - 1]) T(std::move(*source));
                source->~T();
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

    size_type erase(const T& value) {
        if (m_size > 0) {
            const size_type index = FindInline(value);
            if (index != npos) {
                (void)erase(const_iterator(this, index));
                return 1;
            }
        }
        if (m_buckets == nullptr) {
            return 0;
        }
        const size_type bucket = BucketOf(value);
        Node** link = &m_buckets[bucket];
        while (*link != nullptr && !key_equal{}((*link)->value, value)) {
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

    iterator find(const T& value) {
        if (m_size > 0) {
            const size_type index = FindInline(value);
            if (index != npos) {
                return iterator(this, index);
            }
        }
        Node* node = FindNode(value);
        return node == nullptr
                   ? end()
                   : iterator(this, true, BucketOf(value), node);
    }

    const_iterator find(const T& value) const {
        if (m_size > 0) {
            const size_type index = FindInline(value);
            if (index != npos) {
                return const_iterator(this, index);
            }
        }
        Node* node = FindNode(value);
        return node == nullptr
                   ? end()
                   : const_iterator(this, true, BucketOf(value), node);
    }

    bool contains(const T& value) const { return find(value) != end(); }
    size_type count(const T& value) const { return contains(value) ? 1 : 0; }

    size_type size() const noexcept { return m_size + m_heap_size; }
    bool empty() const noexcept { return size() == 0; }

    void clear() noexcept {
        for (size_type i = 0; i < m_size; ++i) {
            EntryPtr(i)->~T();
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

    void swap(KInlineUnorderedSet& other) {
        if (this == &other) {
            return;
        }
        KInlineUnorderedSet temporary(std::move(other));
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

    T* EntryPtr(size_type index) noexcept {
        return std::launder(reinterpret_cast<T*>(&m_inline[index]));
    }
    const T* EntryPtr(size_type index) const noexcept {
        return std::launder(reinterpret_cast<const T*>(&m_inline[index]));
    }

    size_type FindInline(const T& value) const {
        const key_equal equal;
        for (size_type i = 0; i < m_size; ++i) {
            if (equal(*EntryPtr(i), value)) {
                return i;
            }
        }
        return npos;
    }

    size_type BucketOf(const T& value) const noexcept {
        return hasher{}(value) & (m_bucket_count - 1);
    }

    Node* FindNode(const T& value) const {
        if (m_buckets == nullptr) {
            return nullptr;
        }
        const key_equal equal;
        const size_type bucket = BucketOf(value);
        for (Node* node = m_buckets[bucket]; node != nullptr; node = node->next) {
            if (equal(node->value, value)) {
                return node;
            }
        }
        return nullptr;
    }

    Node* InsertNode(T&& value) {
        if (m_heap_size + 1 > m_bucket_count) {
            Rehash(m_bucket_count == 0 ? 16 : m_bucket_count * 2);
        }
        const size_type bucket = BucketOf(value);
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
                    hasher{}(node->value) & (new_count - 1);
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
            T* entry = EntryPtr(i);
            (void)InsertNode(std::move(*entry));
            entry->~T();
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

    void MoveFrom(KInlineUnorderedSet& other) {
        for (const T& value : other) {
            (void)insert(value);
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
        using value_type = T;
        using difference_type = std::ptrdiff_t;
        using reference = const T&;
        using pointer = const T*;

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
        friend class KInlineUnorderedSet;
        using Owner = typename std::conditional<IsConst, const KInlineUnorderedSet*,
                                                KInlineUnorderedSet*>::type;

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
