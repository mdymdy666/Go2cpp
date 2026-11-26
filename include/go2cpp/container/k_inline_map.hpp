/**
 * @file k_inline_map.hpp
 * @brief `KInlineMap<K, V, N>`：`KInlineUnorderedMap` 的别名（共享无序实现）。
 *
 * @details 命名策略（按任务要求明确写清）：
 *   - Redis 的 hash 双编码本身**不保证 field 顺序**（listpack 的插入序在转
 *     dict 后也会丢失），因此本项目把 `KInlineMap` 定义为
 *     `KInlineUnorderedMap` 的**别名**：两者共享「≤N 内联数组 + 线性查找，
 *     >N 迁移自研链地址哈希表（桶数组 + 单链，不依赖标准库容器）」实现；
 *   - **不提供**有序 `KInlineMap`（基于 `标准库 map` 的版本）——若业务需要
 *     `lower_bound/upper_bound` 等有序语义，请直接用 `标准库 map`，或后续新增
 *     `KInlineOrderedMap`；
 *   - 迭代顺序**不保证**，不要依赖插入序。
 *
 *   别名保证 `KInlineMap<K,V,N>` 与 `KInlineUnorderedMap<K,V,N>` 是**同一类型**，
 *   可以互相赋值/传参，不会出现两套语义分叉。
 *
 * ## 模块定位
 *
 * 对外的「Map」命名入口；实现与边界见 `k_inline_unordered_map.hpp`。
 *
 * ## 边界与陷阱
 *
 * - 与 `KInlineUnorderedMap` 完全相同：迁移后迭代器失效、`clear` 回内联、
 *   `operator[]` 要求 V 可默认构造。
 * ## 对标 STL 的差异表（标准库 map）
 *
 * | 维度 | 标准库 map | KInlineMap<K,V,N> | 影响 |
 * |---|---|---|---|
 * | 有序性 | 红黑树，按 key 有序 | **无序**（`KInlineUnorderedMap` 的别名） | 不支持 `lower_bound/upper_bound`，不要依赖迭代顺序 |
 * | 小表布局 | 每节点分配 | ≤N 内联数组线性扫描 | 小表快 2.4–3.2x |
 * | allocator | 支持 | **不支持自定义 allocator** | — |
 * | 接口 | 全量 | 同 `KInlineUnorderedMap` | 需要有序语义请直接用 `标准库 map` |
 * | 性能 | 基准 | 同 unordered_map 表（小 2.4–3.2x / 中 1.4–1.5x / 大 1.06–1.12x） | — |
 */
#pragma once

#include <cstddef>

#include "go2cpp/container/k_inline_unordered_map.hpp"

namespace go2cpp::container {

/// @brief `KInlineUnorderedMap` 的别名；无序、迭代顺序不保证。
template <typename K, typename V, std::size_t N = 8>
using KInlineMap = KInlineUnorderedMap<K, V, N>;

}  // namespace go2cpp::container
