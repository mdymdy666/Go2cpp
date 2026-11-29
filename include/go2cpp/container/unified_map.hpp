/**
 * @file unified_map.hpp
 * @brief `adaptive_map<K, V>`：小表走 `flat_map`（SwissTable）、大表走 `robin_hood_map`
 *        的**统一入口**（按规模自动切换后端，调用方只写一个类型）。
 *
 * @details 背景（`docs/reports/t3/module/container.md`「Robin Hood 实验」节）：
 *          - 小表（1k/10k）：`flat_map` 的「ctrl 分组 + 顺序探测」在 L2 内命中，公平口径
 *            0.96×/0.99×，优于 Robin Hood 的 1.14×/1.26×；
 *          - 大表（1M，随机查找序）：线程内 key+value 同槽的 `robin_hood_map` 每 find
 *            只碰 1 个槽，std 节点随机访问则落到 L3 之外 → 公平口径 0.76×；
 *          - 100k 档两者都超过 1.1×（工作集 > L2 1 MiB，物理下限，见 container.md）。
 *
 *          因此默认阈值取 **131 072 个元素**（128 Ki）：`size <= 阈值` 用 `flat_map`，
 *          超过则一次性迁移到 `robin_hood_map`。取 128 Ki 而不是 64 Ki 的 bench 依据：
 *          100k 档 flat 1.37× / robin 4.22×（公平口径），100k 必须留在 flat；
 *          1M 档 robin 0.76× / flat 0.63×，两者均达标，但任务要求接入 Robin Hood
 *          以验证「1 次访存」在大表的结构优势，故 1M 走 robin。
 *
 * ## 切换语义（对调用方透明）
 *
 * - `insert`：小表模式下若「插入后 size > 阈值」→ 先迁移已有个元素再插入；迁移只发生一次；
 * - `reserve(n)`：`n > 阈值` 时直接切到大表（不先建小表再迁移，避免峰值内存翻倍）；
 * - `clear()`：释放大表缓冲、回到小表模式（大表 25 MB 级别的内存不长期占住）；
 * - 迁移后旧 `flat_map` 缓冲区被释放（`small_ = small_map{}`），大表阶段只有一份工作集。
 *
 * ## 限制
 *
 * - 迭代器只在当前后端内有效；跨越阈值的 insert 使全部迭代器失效（与 rehash 同语义）；
 * - `erase(iterator)` 只按 key 删除并返回后继（`robin_hood_map` 无迭代器 erase）；
 * - `value_type` 需可默认构造（两个后端共同的槽初始化前提）。
 *
 * ## 阅读建议
 *
 * 先看 `insert`/`MigrateToLarge`（切换点）→ `find`（一次 bool 分派）→ `basic_iterator`
 * （两个后端的迭代器包装），再看 `flat_map.hpp` 与 `robin_hood_map.hpp` 各自实现。
 */
#pragma once

#include <cstddef>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <type_traits>
#include <utility>

#include "go2cpp/container/flat_map.hpp"
#include "go2cpp/container/robin_hood_map.hpp"

namespace go2cpp::container {

/** @brief 统一入口默认的大表阈值：元素数超过它即从 `flat_map` 切到 `robin_hood_map`。 */
inline constexpr std::size_t kAdaptiveMapLargeThreshold = 131072;

/**
 * @brief 规模自适应的哈希映射：小表 `flat_map`、大表 `robin_hood_map`。
 *
 * @tparam K key 类型。
 * @tparam V value 类型（需可默认构造）。
 * @tparam Hash 哈希函数，默认 `std::hash<K>`。
 * @tparam Eq key 相等比较，默认 `std::equal_to<K>`。
 * @tparam LargeThreshold 切换阈值（元素数），默认 131 072；测试可传小值覆盖迁移路径。
 */
template <class K, class V, class Hash = std::hash<K>, class Eq = std::equal_to<K>,
          std::size_t LargeThreshold = kAdaptiveMapLargeThreshold>
class adaptive_map {
public:
    using key_type = K;
    using mapped_type = V;
    using value_type = std::pair<K, V>;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using hasher = Hash;
    using key_equal = Eq;
    /** @brief 小表后端类型。 */
    using small_map = flat_map<K, V, Hash, Eq>;
    /** @brief 大表后端类型。 */
    using large_map = robin_hood_map<K, V, Hash, Eq>;

    /** @brief 切换阈值（元素数）。 */
    static constexpr size_type kLargeThreshold = LargeThreshold;

private:
    /**
     * @brief 统一迭代器：内部持有当前后端的迭代器 + 一个 bool 标记。
     *
     * @details 任一时刻只有一个后端持有元素，因此两个迭代器只有一个是有效的；
     *          比较时先比后端标记，避免 `small == large` 误判相等。
     */
    template <bool IsConst>
    class basic_iterator {
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = typename adaptive_map::value_type;
        using difference_type = std::ptrdiff_t;
        using pointer =
            typename std::conditional<IsConst, const value_type*, value_type*>::type;
        using reference =
            typename std::conditional<IsConst, const value_type&, value_type&>::type;
        using small_iterator =
            typename std::conditional<IsConst, typename small_map::const_iterator,
                                      typename small_map::iterator>::type;
        using large_iterator =
            typename std::conditional<IsConst, typename large_map::const_iterator,
                                      typename large_map::iterator>::type;

        basic_iterator() = default;

        reference operator*() const noexcept { return large_mode_ ? *large_it_ : *small_it_; }
        pointer operator->() const noexcept {
            return large_mode_ ? large_it_.operator->() : small_it_.operator->();
        }

        basic_iterator& operator++() noexcept {
            if (large_mode_) {
                ++large_it_;
            } else {
                ++small_it_;
            }
            return *this;
        }

        basic_iterator operator++(int) noexcept {
            basic_iterator tmp = *this;
            ++(*this);
            return tmp;
        }

        friend bool operator==(const basic_iterator& a, const basic_iterator& b) noexcept {
            if (a.large_mode_ != b.large_mode_) {
                return false;
            }
            return a.large_mode_ ? a.large_it_ == b.large_it_ : a.small_it_ == b.small_it_;
        }
        friend bool operator!=(const basic_iterator& a, const basic_iterator& b) noexcept {
            return !(a == b);
        }

    private:
        friend class adaptive_map;

        explicit basic_iterator(small_iterator it) noexcept : small_it_(it) {}
        explicit basic_iterator(large_iterator it) noexcept : large_it_(it), large_mode_(true) {}

        small_iterator small_it_{};
        large_iterator large_it_{};
        bool large_mode_ = false;
    };

public:
    using iterator = basic_iterator<false>;
    using const_iterator = basic_iterator<true>;

    // ---- 构造 ----

    adaptive_map() = default;
    explicit adaptive_map(size_type n) { reserve(n); }
    adaptive_map(std::initializer_list<value_type> init) {
        reserve(init.size());
        for (const value_type& item : init) {
            insert(item);
        }
    }

    adaptive_map(const adaptive_map&) = default;
    adaptive_map(adaptive_map&&) noexcept = default;
    adaptive_map& operator=(const adaptive_map&) = default;
    adaptive_map& operator=(adaptive_map&&) noexcept = default;
    ~adaptive_map() = default;

    // ---- 观测 ----

    [[nodiscard]] bool is_large_mode() const noexcept { return large_mode_; }

    /** @brief 校验当前后端的不变式（小表恒 true；大表校验 Robin Hood DIB 链）。 */
    [[nodiscard]] bool CheckInvariants() const noexcept {
        return large_mode_ ? large_.CheckInvariant() : true;
    }
    [[nodiscard]] bool empty() const noexcept {
        return large_mode_ ? large_.empty() : small_.empty();
    }
    [[nodiscard]] size_type size() const noexcept {
        return large_mode_ ? large_.size() : small_.size();
    }
    [[nodiscard]] size_type capacity() const noexcept {
        return large_mode_ ? large_.capacity() : small_.capacity();
    }
    [[nodiscard]] float load_factor() const noexcept {
        return large_mode_ ? large_.load_factor() : small_.load_factor();
    }
    [[nodiscard]] float max_load_factor() const noexcept {
        return large_mode_ ? large_.max_load_factor() : small_.max_load_factor();
    }

    // ---- 迭代 ----

    iterator begin() noexcept {
        return large_mode_ ? iterator(large_.begin()) : iterator(small_.begin());
    }
    iterator end() noexcept {
        return large_mode_ ? iterator(large_.end()) : iterator(small_.end());
    }
    const_iterator begin() const noexcept {
        return large_mode_ ? const_iterator(large_.begin()) : const_iterator(small_.begin());
    }
    const_iterator end() const noexcept {
        return large_mode_ ? const_iterator(large_.end()) : const_iterator(small_.end());
    }

    // ---- 查找（一次 bool 分派）----

    iterator find(const K& key) noexcept {
        return large_mode_ ? iterator(large_.find(key)) : iterator(small_.find(key));
    }
    const_iterator find(const K& key) const noexcept {
        return large_mode_ ? const_iterator(large_.find(key)) : const_iterator(small_.find(key));
    }
    [[nodiscard]] bool contains(const K& key) const noexcept {
        return large_mode_ ? large_.contains(key) : small_.contains(key);
    }
    [[nodiscard]] size_type count(const K& key) const noexcept {
        return contains(key) ? 1U : 0U;
    }

    // ---- 插入 ----

    std::pair<iterator, bool> insert(const value_type& value) {
        return InsertImpl(value);
    }
    std::pair<iterator, bool> insert(value_type&& value) {
        return InsertImpl(std::move(value));
    }
    template <class M>
    std::pair<iterator, bool> insert_or_assign(const K& key, M&& value) {
        auto it = find(key);
        if (it != end()) {
            it->second = std::forward<M>(value);
            return {it, false};
        }
        return InsertImpl(value_type(key, std::forward<M>(value)));
    }
    template <class... Args>
    std::pair<iterator, bool> try_emplace(const K& key, Args&&... args) {
        auto it = find(key);
        if (it != end()) {
            return {it, false};
        }
        return InsertImpl(value_type(key, V(std::forward<Args>(args)...)));
    }
    V& operator[](const K& key) {
        auto it = find(key);
        if (it != end()) {
            return it->second;
        }
        return InsertImpl(value_type(key, V())).first->second;
    }

    // ---- 删除 ----

    size_type erase(const K& key) {
        return large_mode_ ? large_.erase(key) : small_.erase(key);
    }

    /** @brief 删除迭代器指向元素：先取 key 再删，返回后继（与 `flat_map` 语义近似）。 */
    iterator erase(iterator pos) {
        if (pos == end()) {
            return pos;
        }
        const K key = pos->first;
        iterator next = pos;
        ++next;
        erase(key);
        return next;
    }

    /** @brief 清空并释放大表缓冲、回到小表模式。 */
    void clear() noexcept {
        if (large_mode_) {
            large_ = large_map{};
            large_mode_ = false;
        }
        small_.clear();
    }

    // ---- 容量控制 ----

    /** @brief 预留 n 个元素：n 超过阈值时直接切大表（不先建小表）。 */
    void reserve(size_type n) {
        if (n > kLargeThreshold) {
            MigrateToLarge();
        }
        if (large_mode_) {
            large_.reserve(n);
        } else {
            small_.reserve(n);
        }
    }

    void rehash(size_type n) {
        if (large_mode_) {
            large_.rehash(n);
        } else {
            small_.rehash(n);
        }
    }

private:
    /** @brief 小表迁到大表：逐个移动元素、释放小表缓冲，只发生一次。 */
    void MigrateToLarge() {
        if (large_mode_) {
            return;
        }
        large_.reserve(small_.size());
        for (auto& kv : small_) {
            large_.insert(std::move(kv));
        }
        small_ = small_map{};
        large_mode_ = true;
    }

    /** @brief 插入总入口：按当前模式与阈值分派，必要时先迁移。 */
    template <class P>
    std::pair<iterator, bool> InsertImpl(P&& value) {
        if (!large_mode_ && small_.size() + 1 > kLargeThreshold) {
            MigrateToLarge();
        }
        if (large_mode_) {
            auto result = large_.insert(std::forward<P>(value));
            return {iterator(result.first), result.second};
        }
        auto result = small_.insert(std::forward<P>(value));
        return {iterator(result.first), result.second};
    }

    small_map small_{};
    large_map large_{};
    bool large_mode_ = false;
};

/** @brief 统一入口的便捷别名（推荐业务代码写这个）。 */
template <class K, class V, class Hash = std::hash<K>, class Eq = std::equal_to<K>>
using UnifiedMap = adaptive_map<K, V, Hash, Eq>;

}  // namespace go2cpp::container
