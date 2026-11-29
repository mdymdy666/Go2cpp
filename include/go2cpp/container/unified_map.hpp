/**
 * @file unified_map.hpp
 * @brief `adaptive_map<K, V>` / `UnifiedMap<K, V>`：**Boost FCA 单后端**薄封装
 *        （`fca_map` = `boost::unordered_flat_map`，见 `boost_backend.hpp`）。
 *
 * @details 决策（2026-11-30，`docs/reports/t3/module/container.md`
 *          「最终选择：Boost FCA 单后端」）：
 *
 *          - 历史 `adaptive_map` 是「小表自研 `flat_map`（≤ 64 Ki）/ 大表 Boost FCA」
 *            双后端 + 一次性迁移。四档公平口径（findshuf）实测 **1.06 / 1.13 / 1.00 / 0.75×**
 *            （1k / 10k / 100k / 1M），其中 **10k 的 1.13× 超出 ≤1.1× 目标**；
 *          - 纯 Boost FCA 同口径 **1.00 / 0.99 / 0.86 / 0.65×**，四档全达标，且没有迁移成本、
 *            没有「跨阈值迭代器全部失效」的额外语义、没有两套迭代器转换；
 *          - 因此**删除双后端与 64 Ki 迁移逻辑**（`kAdaptiveMapLargeThreshold`、
 *            `small_map` / `large_map` 切换、`MigrateToLarge`、`is_large_mode`），
 *            本文件只保留一层**零包装开销**的 FCA 薄封装。
 *
 * ## 保留的两项已验证优化
 *
 * 1. `value_type = std::pair<const K, V>`（Boost 原生即此，key 不可通过迭代器改写，
 *    `it->second` 可写；`static_assert` 锁定）；
 * 2. 热路径 `always_inline`：`find` / `begin` / `end` / `erase` 直接返回 Boost 迭代器，
 *    包装函数强制内联，使 Boost FCA 的 `find` 能内联进调用方循环一起优化
 *    （历史实测：不内联时 1M 公平口径 23.3 ns → 14.8 ns，差 58%）。
 *
 * ## 迭代器语义（与 `std::unordered_map` 对齐，以 Boost 1.83 文档/实现为准）
 *
 * - `iterator` / `const_iterator` **直接是** `fca_map` 的迭代器类型（无包装、无 bool 分支），
 *   不做「统一迭代器 + 模式标记」，避免 1M 档 +13% 的包装开销；
 * - `begin()/end()/cbegin()/cend()`，前置/后置 `operator++`，`operator*` 返回
 *   `value_type&`（`pair<const K, V>&`），`operator->` 返回 `value_type*`；
 * - **遍历顺序无序**：由哈希与桶布局决定，与插入顺序无关（与 `std::unordered_map` 相同的
 *   「无序」承诺，但具体顺序不同，不可依赖）；
 * - **失效规则（与 std 的差异，重点；以 Boost 1.83 实现 + ASan 实测为准）**：
 *
 *   | 操作 | Boost FOA（本封装） | `std::unordered_map` |
 *   |---|---|---|
 *   | `insert` / `try_emplace` / `operator[]`（不触发 rehash） | 不失效任何迭代器/引用 | 不失效 |
 *   | `insert` / `try_emplace`（触发 rehash） | **迭代器与引用全部失效** | 迭代器失效，**引用/指针仍有效** |
 *   | `erase(key)` / `erase(it)` | 只失效被删元素（`recover_slot` 不搬移），**返回后继迭代器** | 只失效被删元素 |
 *   | `rehash(n)` / `reserve(n)` | **迭代器与引用全部失效**（elements 数组整体重分配） | 迭代器失效，**引用/指针仍有效** |
 *   | `clear()` | 失效全部 | 失效全部 |
 *   | `swap` | 迭代器跟随元素（与原容器绑定），不失效 | 不失效 |
 *
 *   **结论：FOA 在「rehash 后引用稳定性」上弱于 `std::unordered_map`**（std 是 node-based，
 *   rehash 只换桶、不动节点；FOA 的 `elements` 是连续数组，rehash 会搬移元素并释放旧数组，
 *   ASan 实测旧引用 heap-use-after-free）。依赖「rehash 后引用稳定」的 std 代码迁移到本封装
 *   会 UB——**必须提前 `reserve(n)`**，或在可能 rehash 的操作后重新取引用。
 * - `erase(it)` 返回**后继迭代器**（Boost 的 `erase(const_iterator) -> iterator`），
 *   可直接 `it = map.erase(it)` 遍历删除；`erase(end())` 是未定义行为（本封装显式返回 `end()`）。
 * - 编译期锚点（selftest 锁定）：`iterator` / `const_iterator` 与 Boost 类型**同一类型**
 *   （`std::is_same_v`），`*it` 的类型是 `pair<const K, V>&`、`it->first` 是 `const K&`。
 *
 * ## 接口与依赖
 *
 * - 保持原有 API：`insert` / `insert_or_assign` / `try_emplace` / `operator[]` /
 *   `erase(key)` / `erase(iterator)` / `find` / `contains` / `count` / `begin` / `end` /
 *   `cbegin` / `cend` / `empty` / `size` / `capacity` / `load_factor` / `max_load_factor` /
 *   `clear` / `reserve` / `rehash` / `CheckInvariants`；
 * - **Boost 是系统头依赖，不 vendor**：需要 `/usr/include/boost/unordered/unordered_flat_map.hpp`
 *   （Boost ≥ 1.81）。无 Boost 的环境无法编译本头文件；`boost_backend.hpp` 是唯一切换点。
 *
 * ## 阅读建议
 *
 * 本文件只有「转发 + 强制内联」两类代码：先看 `map_type` 与迭代器别名（零开销的关键），
 * 再看 `find` / `erase` / `begin` 的内联标注，最后看 `CheckInvariants`（仅测试用）。
 */
#pragma once

#include <cstddef>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <type_traits>
#include <utility>

#include "go2cpp/container/boost_backend.hpp"

namespace go2cpp::container {

#if defined(__GNUC__) || defined(__clang__)
// 薄封装必须让 Boost FCA 的 find/迭代器访问内联进调用方：如果包装函数不内联，
// 四档热路径会多出 1.5–10 ns/op（2026-11-30 实测，1M 公平口径差 58%）。
#define GO2CPP_ADAPTIVE_FORCE_INLINE inline __attribute__((always_inline))
#else
#define GO2CPP_ADAPTIVE_FORCE_INLINE inline
#endif

/**
 * @brief 统一入口：Boost FCA 单后端薄封装（`fca_map`）。
 *
 * @tparam K key 类型。
 * @tparam V value 类型。
 * @tparam Hash 哈希函数，默认 `std::hash<K>`（保持历史 API；与 `std::unordered_map` 对照同口径）。
 * @tparam Eq key 相等比较，默认 `std::equal_to<K>`。
 *
 * @note 默认 `Hash` 是 `std::hash<K>` 而不是 `boost::hash<K>`：对整数两者等价，对字符串
 *       分布不同但都是合法 hasher；保持历史默认可让既有调用点零改动。
 */
template <class K, class V, class Hash = std::hash<K>, class Eq = std::equal_to<K>>
class adaptive_map {
public:
    /** @brief 唯一后端类型（Boost FCA）。换实现只改 `boost_backend.hpp` 的 `fca_map`。 */
    using map_type = fca_map<K, V, Hash, Eq>;

    using key_type = K;
    using mapped_type = V;
    /** @brief 对外 value_type：key const（标准语义），value 可写。 */
    using value_type = typename map_type::value_type;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using hasher = Hash;
    using key_equal = Eq;
    /** @brief 迭代器**直接暴露底层**（Boost FCA），不做包装——这是零开销的关键。 */
    using iterator = typename map_type::iterator;
    using const_iterator = typename map_type::const_iterator;

    static_assert(std::is_same_v<value_type, std::pair<const K, V>>,
                  "fca_map value_type must be pair<const K, V>");

    // ---- 构造 / 析构 ----

    adaptive_map() = default;
    /** @brief 预留 n 个元素（直接落到 FCA 的 reserve，无迁移）。 */
    explicit adaptive_map(size_type n) { map_.reserve(n); }
    adaptive_map(std::initializer_list<value_type> init) {
        map_.reserve(init.size());
        for (const value_type& item : init) {
            map_.insert(item);
        }
    }

    adaptive_map(const adaptive_map&) = default;
    adaptive_map(adaptive_map&&) noexcept = default;
    adaptive_map& operator=(const adaptive_map&) = default;
    adaptive_map& operator=(adaptive_map&&) noexcept = default;
    ~adaptive_map() = default;

    // ---- 观测 ----

    [[nodiscard]] bool empty() const noexcept { return map_.empty(); }
    [[nodiscard]] size_type size() const noexcept { return map_.size(); }
    /** @brief 桶数（Boost 的 `bucket_count()`，恒 >= size()）。 */
    [[nodiscard]] size_type capacity() const noexcept { return map_.bucket_count(); }
    [[nodiscard]] float load_factor() const noexcept { return map_.load_factor(); }
    [[nodiscard]] float max_load_factor() const noexcept { return map_.max_load_factor(); }

    /**
     * @brief 自洽性校验（仅测试/断言用，不要放进热路径）。
     *
     * @details Boost FCA 没有公开的不变式检查接口，这里做 O(n) 自检：
     *          全量遍历计数必须等于 `size()`，且每个元素的 key 都能 `find` 到。
     */
    [[nodiscard]] bool CheckInvariants() const {
        size_type seen = 0;
        for (auto it = map_.begin(); it != map_.end(); ++it) {
            ++seen;
            if (map_.find(it->first) == map_.end()) {
                return false;
            }
        }
        return seen == map_.size();
    }

    // ---- 迭代（直接返回底层迭代器）----

    GO2CPP_ADAPTIVE_FORCE_INLINE iterator begin() noexcept { return map_.begin(); }
    GO2CPP_ADAPTIVE_FORCE_INLINE iterator end() noexcept { return map_.end(); }
    GO2CPP_ADAPTIVE_FORCE_INLINE const_iterator begin() const noexcept {
        return map_.begin();
    }
    GO2CPP_ADAPTIVE_FORCE_INLINE const_iterator end() const noexcept {
        return map_.end();
    }
    GO2CPP_ADAPTIVE_FORCE_INLINE const_iterator cbegin() const noexcept {
        return map_.cbegin();
    }
    GO2CPP_ADAPTIVE_FORCE_INLINE const_iterator cend() const noexcept {
        return map_.cend();
    }

    // ---- 查找 ----

    GO2CPP_ADAPTIVE_FORCE_INLINE iterator find(const K& key) noexcept {
        return map_.find(key);
    }
    GO2CPP_ADAPTIVE_FORCE_INLINE const_iterator find(const K& key) const noexcept {
        return map_.find(key);
    }
    [[nodiscard]] bool contains(const K& key) const noexcept {
        return map_.find(key) != map_.end();
    }
    [[nodiscard]] size_type count(const K& key) const noexcept {
        return map_.count(key);
    }

    // ---- 插入 ----

    std::pair<iterator, bool> insert(const value_type& value) {
        return map_.insert(value);
    }
    std::pair<iterator, bool> insert(value_type&& value) {
        return map_.insert(std::move(value));
    }
    template <class M>
    std::pair<iterator, bool> insert_or_assign(const K& key, M&& value) {
        return map_.insert_or_assign(key, std::forward<M>(value));
    }
    template <class... Args>
    std::pair<iterator, bool> try_emplace(const K& key, Args&&... args) {
        return map_.try_emplace(key, std::forward<Args>(args)...);
    }
    V& operator[](const K& key) { return map_[key]; }

    // ---- 删除 ----

    size_type erase(const K& key) { return map_.erase(key); }

    /**
     * @brief 删除迭代器指向元素，返回**后继迭代器**（可直接 `it = map.erase(it)`）。
     *
     * @details 转发 Boost 的 `erase(const_iterator) -> iterator`；`pos == end()` 时
     *          直接返回 `end()`（Boost 对 `erase(end())` 是未定义行为，这里显式拦截）。
     *          其余元素的迭代器在 FCA 下保持有效。
     */
    GO2CPP_ADAPTIVE_FORCE_INLINE iterator erase(iterator pos) {
        if (pos == map_.end()) {
            return map_.end();
        }
        return map_.erase(pos);
    }
    GO2CPP_ADAPTIVE_FORCE_INLINE iterator erase(const_iterator pos) {
        if (pos == map_.cend()) {
            return map_.end();
        }
        return map_.erase(pos);
    }

    // ---- 容量控制 ----

    void clear() noexcept { map_.clear(); }
    void reserve(size_type n) { map_.reserve(n); }
    void rehash(size_type n) { map_.rehash(n); }

private:
    map_type map_{};
};

/** @brief 统一入口的便捷别名（推荐业务代码写这个）。 */
template <class K, class V, class Hash = std::hash<K>, class Eq = std::equal_to<K>>
using UnifiedMap = adaptive_map<K, V, Hash, Eq>;

}  // namespace go2cpp::container
