/**
 * @file unified_map.hpp
 * @brief `UnifiedMap<K, V>`：**`std::unordered_map` 的零包装别名**（最终选择）。
 *
 * @details 决策（2026-11-29，`docs/reports/t3/module/container.md`
 *          「最终选择：std::unordered_map」）：
 *
 *          **零依赖 + 语义与 std 完全一致 > 性能优势。** 本文件只做类型别名，不引入任何
 *          第三方容器头文件，也不保留薄封装类——`UnifiedMap` 与 `std::unordered_map`
 *          是同一类型（`std::is_same_v` 成立），因此没有包装调用、没有额外内存、
 *          迭代器/引用失效规则与 std 逐条相同（**rehash 后引用/指针仍有效**）。
 *
 * ## 已探索并否决的方案（实测均为四档 findshuf 公平口径，比值 = 方案 ÷ std，≤1.1× 记为达标）
 *
 * | 方案 | 四档比值（1k / 10k / 100k / 1M） | 否决理由 |
 * |---|---|---|
 * | Boost FCA / FOA（`boost_backend.hpp`） | **0.95 / 0.96 / 0.86 / 0.63** | 四档达标，但引入 Boost 系统头依赖；FOA 是连续槽布局，rehash 后**引用也失效**，语义弱于 std（node-based）——迁移依赖引用稳定的 std 代码会 UB |
 * | Folly F14（`bench_f14_ab.cpp`） | 1.28 / 1.45 / 1.31 / 1.40 | 四档均未达标，且需 Folly 依赖 |
 * | 自研 FCA（`fca_own.hpp`） | 1.76 / 1.75 / 5.02 / 1.79 | 无 Boost 且实现正确，但四档均未达标（100k 差 5 倍） |
 * | Robin Hood（`robin_hood_map.hpp`） | 1M 0.76（达标）/ 100k 4.31 | 100k 档不达标 |
 * | SwissTable `flat_map`（`flat_map.hpp`） | 1k / 10k / 1M 达标、100k 1.51 | 100k 档不达标 |
 *
 * 上述实现文件**保留**作为「已探索并否决」的对照物（bench 可继续引用），但本头文件
 * **不再 include 它们中的任何一个**；`flat_map.hpp` 也不再传递 Boost。
 *
 * ## 语义（与 std 完全一致，无差异项）
 *
 * - `value_type = std::pair<const K, V>`：key 只读、`it->second` 可写；
 * - `insert` / `insert_or_assign` / `try_emplace` / `operator[]` / `at` / `find` /
 *   `count` / `erase(key)` / `erase(it)` / `begin` / `end` / `cbegin` /
 *   `cend` / `empty` / `size` / `bucket_count` / `load_factor` / `max_load_factor` /
 *   `clear` / `reserve` / `rehash` 全部是 std 原生接口，语义逐条等同标准；
 * - `erase(it)` 返回后继迭代器（C++11 起标准行为）；
 * - **rehash / reserve / 触发 rehash 的 insert 之后，指向元素的引用与指针仍然有效**
 *   （迭代器失效，与 std 一致）——这是 Boost FOA/F14/SwissTable 均不具备、而 std 保证的语义。
 *
 * ## 历史名称
 *
 * `adaptive_map` 是「小表 flat_map / 大表 FCA」双后端时代的名字，现保留为等价别名，
 * 仅为源码兼容；新代码请写 `UnifiedMap`。
 */
#pragma once

#include <functional>
#include <unordered_map>

namespace go2cpp::container {

/**
 * @brief 统一入口：`std::unordered_map` 的零包装别名。
 *
 * @tparam K key 类型。
 * @tparam V value 类型。
 * @tparam Hash 哈希函数，默认 `std::hash<K>`。
 * @tparam Eq key 相等比较，默认 `std::equal_to<K>`。
 *
 * @note 这是**别名**而不是派生类/包装类：`UnifiedMap<K, V, Hash, Eq>` 与
 *       `std::unordered_map<K, V, Hash, Eq>` 是同一类型，ADL、模板特化、
 *       迭代器类型、异常保证全部与 std 一致，四档 find 实测 1.0×（无包装开销）。
 */
template <class K, class V, class Hash = std::hash<K>, class Eq = std::equal_to<K>>
using UnifiedMap = std::unordered_map<K, V, Hash, Eq>;

/** @brief 历史名称（自适应双后端时代），现与 `UnifiedMap` 完全等价。 */
template <class K, class V, class Hash = std::hash<K>, class Eq = std::equal_to<K>>
using adaptive_map = UnifiedMap<K, V, Hash, Eq>;

}  // namespace go2cpp::container
