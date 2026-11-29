/**
 * @file unified_map.hpp
 * @brief `adaptive_map<K, V>`：小表走自研 `flat_map`（SwissTable）、大表走
 *        **Boost FCA**（`fca_map` = `boost::unordered_flat_map`）的统一入口。
 *
 * @details 背景（`docs/reports/t3/module/container.md`「自适应后端（缝合）」节）：
 *          - 小表（1k/10k）：`flat_map` 的「ctrl 分组 + 顺序探测」在 L2 内命中，
 *            公平口径（findshuf，key/value 均 `uint64_t`）0.96×/0.99×；
 *          - 大表（100k/1M）：Boost FCA 公平口径 **0.87×/0.68×**（vs `std::unordered_map`），
 *            是同窗口实测里唯一在 100k 档不退化到 1.1× 以上的实现；
 *          - 自研 `robin_hood_map` 在 100k 档 4.31×（公平口径），因此**不再作为大表后端**。
 *
 *          **阈值 64 Ki（65 536）**：`size <= 64 Ki` 用 `flat_map`，超过则一次性迁移到
 *          `fca_map`。取 64 Ki 而不是 128 Ki 的原因：100k 档的 flat 公平口径 1.51×
 *          （> 1.1× 目标），而 100k > 64 Ki 必须走 FCA（0.87×）；若仍用 128 Ki，
 *          100k 会留在 flat 而直接不达标。阈值取「工作集刚离开 L2（1 MiB）」附近：
 *          64 Ki × 16 B ≈ 1 MiB，是 flat 的探测优势开始消失的位置。
 *
 * ## 切换语义（对调用方透明）
 *
 * - `insert`：小表模式下若「插入后 size > 阈值」→ 先迁移已有元素再插入；迁移只发生一次；
 * - `reserve(n)`：`n > 阈值` 时直接切到大表（不先建小表再迁移，避免峰值内存翻倍）；
 * - `clear()`：释放大表缓冲、回到小表模式（大表 25 MB 级别的内存不长期占住）；
 * - 迁移后旧 `flat_map` 缓冲区被释放（`small_ = small_map{}`），大表阶段只有一份工作集。
 *
 * ## 接口与语义
 *
 * - `value_type = std::pair<const K, V>`（与 `std::unordered_map` / Boost 一致）：
 *   **key 不可通过迭代器改写**，`it->second` 可写；
 * - 自研 `flat_map` 的内部 `value_type` 是 `pair<K, V>`，迭代器解引用时按
 *   「布局兼容的只读视图」转换成 `pair<const K, V>&`（`static_assert` 校验
 *   `sizeof`/`alignof` 一致，只读 first，不写存储）；
 * - 迭代器只在当前后端内有效；跨越阈值的 insert 使全部迭代器失效（与 rehash 同语义）；
 * - `erase(iterator)` 只按 key 删除并返回后继（两个后端都无「迭代器 erase 后原位」保证）；
 * - `value_type` 的 value 部分需可默认构造（两个后端共同的槽初始化前提）。
 *
 * ## 阅读建议
 *
 * 先看 `InsertImpl`/`MigrateToLarge`（切换点）→ `find`（一次 bool 分派）→
 * `basic_iterator`（两个后端的迭代器包装与 const 视图转换），再看
 * `flat_map.hpp` 与 `boost_backend.hpp` 各自实现。
 */
#pragma once

#include <cstddef>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <type_traits>
#include <utility>

#include "go2cpp/container/boost_backend.hpp"
#include "go2cpp/container/flat_map.hpp"

namespace go2cpp::container {

#if defined(__GNUC__) || defined(__clang__)
// 统一迭代器/分派必须在调用方内联：Boost FCA 的 find 只有内联后才能与调用方循环
// 一起优化；不内联时四档热路径会多出 1.5–10 ns/op（2026-11-30 实测）。
#define GO2CPP_ADAPTIVE_FORCE_INLINE inline __attribute__((always_inline))
#else
#define GO2CPP_ADAPTIVE_FORCE_INLINE inline
#endif

/**
 * @brief 统一入口默认的大表阈值：元素数超过它即从 `flat_map` 切到 `fca_map`。
 *
 * @details 64 Ki = 65 536：100k 档必须走 FCA（flat 1.51× 不达标）；1k/10k 留在 flat。
 */
inline constexpr std::size_t kAdaptiveMapLargeThreshold = 65536;

/**
 * @brief 规模自适应的哈希映射：小表 `flat_map`、大表 Boost FCA。
 *
 * @tparam K key 类型。
 * @tparam V value 类型（需可默认构造）。
 * @tparam Hash 哈希函数，默认 `std::hash<K>`。
 * @tparam Eq key 相等比较，默认 `std::equal_to<K>`。
 * @tparam LargeThreshold 切换阈值（元素数），默认 65 536；测试可传小值覆盖迁移路径。
 */
template <class K, class V, class Hash = std::hash<K>, class Eq = std::equal_to<K>,
          std::size_t LargeThreshold = kAdaptiveMapLargeThreshold>
class adaptive_map {
public:
    using key_type = K;
    using mapped_type = V;
    /** @brief 对外 value_type：key const（标准语义），value 可写。 */
    using value_type = std::pair<const K, V>;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using hasher = Hash;
    using key_equal = Eq;
    /** @brief 小表后端类型（自研 SwissTable，`value_type` 为 `pair<K,V>`）。 */
    using small_map = flat_map<K, V, Hash, Eq>;
    /** @brief 大表后端类型（Boost FCA；`fca_map` 是唯一后端切换点）。 */
    using large_map = fca_map<K, V, Hash, Eq>;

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

        GO2CPP_ADAPTIVE_FORCE_INLINE reference operator*() const noexcept {
            return large_mode_ ? *large_it_ : ToValueRef(*small_it_);
        }
        GO2CPP_ADAPTIVE_FORCE_INLINE pointer operator->() const noexcept {
            return large_mode_ ? large_it_.operator->()
                               : std::addressof(ToValueRef(*small_it_));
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

        friend GO2CPP_ADAPTIVE_FORCE_INLINE bool operator==(const basic_iterator& a, const basic_iterator& b) noexcept {
            if (a.large_mode_ != b.large_mode_) {
                return false;
            }
            return a.large_mode_ ? a.large_it_ == b.large_it_ : a.small_it_ == b.small_it_;
        }
        friend GO2CPP_ADAPTIVE_FORCE_INLINE bool operator!=(const basic_iterator& a, const basic_iterator& b) noexcept {
            return !(a == b);
        }

    private:
        friend class adaptive_map;

        explicit basic_iterator(small_iterator it) noexcept : small_it_(it) {}
        explicit basic_iterator(large_iterator it) noexcept : large_it_(it), large_mode_(true) {}

        /**
         * @brief 小表后端 `pair<K,V>&` → 对外 `pair<const K,V>&` 的只读视图。
         *
         * @details 两个类型只差 key 的 const 限定，`sizeof`/`alignof` 由 `static_assert`
         *          锁定一致；只读 first，因此不会写 const 存储。使用方不应依赖此转换的
         *          可移植性（换成非标准布局的 pair 实现会触发断言）。
         */
        static value_type& ToValueRef(typename small_map::value_type& kv) noexcept {
            static_assert(sizeof(typename small_map::value_type) == sizeof(value_type),
                          "small backend value_type must be layout-compatible");
            static_assert(alignof(typename small_map::value_type) == alignof(value_type),
                          "small backend value_type must be layout-compatible");
            return reinterpret_cast<value_type&>(kv);
        }
        static const value_type& ToValueRef(
            const typename small_map::value_type& kv) noexcept {
            return reinterpret_cast<const value_type&>(kv);
        }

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

    /**
     * @brief 校验当前后端的自洽性（小表恒 true；大表全量遍历 + 逐 key 回查）。
     *
     * @details Boost FCA 没有公开的不变式检查接口，因此这里做 O(n) 的自检：
     *          遍历计数必须等于 `size()`，且每个元素的 key 都能 `find` 到。
     *          仅供测试/断言使用，不要放进热路径。
     */
    [[nodiscard]] bool CheckInvariants() const noexcept {
        if (!large_mode_) {
            return true;
        }
        size_type seen = 0;
        for (auto it = large_.begin(); it != large_.end(); ++it) {
            ++seen;
            if (large_.find(it->first) == large_.end()) {
                return false;
            }
        }
        return seen == large_.size();
    }
    [[nodiscard]] bool empty() const noexcept {
        return large_mode_ ? large_.empty() : small_.empty();
    }
    [[nodiscard]] size_type size() const noexcept {
        return large_mode_ ? large_.size() : small_.size();
    }
    /** @brief 当前后端的容量近似值（大表返回 Boost 的桶数，恒 >= size()）。 */
    [[nodiscard]] size_type capacity() const noexcept {
        return large_mode_ ? large_.bucket_count() : small_.capacity();
    }
    [[nodiscard]] float load_factor() const noexcept {
        return large_mode_ ? large_.load_factor() : small_.load_factor();
    }
    [[nodiscard]] float max_load_factor() const noexcept {
        // 小表 flat_map 的装载因子固定 7/8（无可调接口），大表用 Boost 的实际值。
        return large_mode_ ? large_.max_load_factor() : 0.875F;
    }

    // ---- 迭代 ----

    iterator begin() noexcept {
        return large_mode_ ? iterator(large_.begin()) : iterator(small_.begin());
    }
    GO2CPP_ADAPTIVE_FORCE_INLINE iterator end() noexcept {
        return large_mode_ ? iterator(large_.end()) : iterator(small_.end());
    }
    const_iterator begin() const noexcept {
        return large_mode_ ? const_iterator(large_.begin()) : const_iterator(small_.begin());
    }
    GO2CPP_ADAPTIVE_FORCE_INLINE const_iterator end() const noexcept {
        return large_mode_ ? const_iterator(large_.end()) : const_iterator(small_.end());
    }

    // ---- 查找（一次 bool 分派）----

    GO2CPP_ADAPTIVE_FORCE_INLINE iterator find(const K& key) noexcept {
        return large_mode_ ? iterator(large_.find(key)) : iterator(small_.find(key));
    }
    GO2CPP_ADAPTIVE_FORCE_INLINE const_iterator find(const K& key) const noexcept {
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
        if (small_.size() != 0) {
            large_.reserve(small_.size());
            for (auto& kv : small_) {
                large_.insert(std::move(kv));
            }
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
