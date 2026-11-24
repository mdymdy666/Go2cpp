/**
 * @file k_inline_set.hpp
 * @brief `KInlineSet<T, N>`：`KInlineUnorderedSet` 的别名（共享无序实现）。
 *
 * @details 命名策略：
 *   - `KInlineSet` 定义为 `KInlineUnorderedSet` 的**别名**：≤N 内联数组 +
 *     线性查找，>N 迁移 `标准库 unordered_set`；迭代顺序不保证；
 *   - **不提供**有序 `KInlineSet`（基于 `标准库 set` 的版本）；需要有序语义
 *     （`lower_bound/upper_bound`）请直接用 `标准库 set`；
 *   - 别名保证两者是同一类型，可互相赋值/传参。
 *
 * ## 模块定位
 *
 * 对外的「Set」命名入口；实现与边界见 `k_inline_unordered_set.hpp`。
 *
 * ## 边界与陷阱
 *
 * - 与 `KInlineUnorderedSet` 完全相同：迁移后迭代器失效、`clear` 回内联。
 */
#pragma once

#include <cstddef>

#include "go2cpp/container/k_inline_unordered_set.hpp"

namespace go2cpp::container {

/// @brief `KInlineUnorderedSet` 的别名；无序、迭代顺序不保证。
template <typename T, std::size_t N = 8>
using KInlineSet = KInlineUnorderedSet<T, N>;

}  // namespace go2cpp::container
