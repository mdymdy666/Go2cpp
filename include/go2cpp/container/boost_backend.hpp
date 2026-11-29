/**
 * @file boost_backend.hpp
 * @brief Boost FCA 后端别名层：用 `boost::unordered_flat_map`（工业实现）承接
 *        原自研 `flat_map` 的大表路径。
 *
 * ## 为什么有这一层
 *
 * 自研 `flat_map`（SwissTable）在 100k/1M 顺序口径对 `std::unordered_map` 为
 * 2.13×/2.56×（`docs/reports/t3/module/container.md` §4）。按「不再自研、对标工业实现」
 * 的决策，四档 A/B 了 Boost 的 FCA 实现；本文件是**唯一后端切换点**：业务/测试
 * 只 include 本头文件并用 `fca_map`，将来换实现只改这里的 `using` 一行。
 *
 * ## FOA 布局要点（Boost 1.83，`/usr/include/boost/unordered/detail/foa/core.hpp`）
 *
 * Boost 1.83 的 `unordered_flat_map` 是 **FOA（Fast Open Addressing）**，不是旧
 * `detail/fca.hpp` 的「每桶链表 + 独立节点」实现：
 *
 * - **elements 连续数组**：所有 `pair<const K,V>` 直接存在一块连续 buffer 里（没有
 *   `next` 指针、不是独立节点）；rehash 会把元素搬移到新 buffer 并释放旧 buffer；
 * - **groups 控制字**：每 15 个槽一组（`group15`，SIMD 控制字 + 哨兵），groups 与
 *   elements 在**同一块分配**（`table_arrays::new_`）；find 在 group 内做 SIMD
 *   `match(hash)`，命中后取 `elements[pos*N + i]`；
 * - **迭代**：`table_iterator` 指向 elements 数组内的元素，`++` 顺序前进并借助 group
 *   控制字跳过空槽；
 * - **删除**：`destroy_element + recover_slot`，**不搬移其他元素**（其他迭代器/引用
 *   保持有效）；`rehash` 则整体搬移（**迭代器与引用全部失效**）。
 *
 * ## 与自研 `flat_map` 的接口差异（迁移必读）
 *
 * | 维度 | 自研 `flat_map` | 本别名（Boost） |
 * |---|---|---|
 * | `value_type` | `pair<K, V>`（key 可写） | `pair<const K, V>`（标准语义） |
 * | 默认 hasher | `std::hash<K>` | `boost::hash<K>`（整数与 std 等价；字符串不同） |
 * | allocator | 不支持 | 支持（第 5 模板参数） |
 * | `max_load_factor` | 固定 7/8 | 默认 0.875，可调 |
 * | `bucket_count` 粒度 | 2 的幂 | 质数式容量（size policy） |
 *
 * 因此 `it->first = x` 一类写法在迁移处会编译失败（这是对的：Boost 不允许改 key）。
 *
 * ## A/B 数据（2026-11-29，5 轮中位，`taskset -c 2`，loadavg 0.57–0.67）
 *
 * 公平口径 `findshuf`（查找序与插入序无关），`boost/std`：1k 0.99×、10k 0.93×、
 * 100k 0.87×、1M 0.68×；`boost/flat`：0.90×/0.89×/0.57×/0.87× —— Boost 全程更快，
 * 100k 快 1.75×。空间（1M，RSS 子进程）：Boost 33.0 MB / 自研 35.5 MB / std 39.7 MB。
 * 详见 `docs/reports/t3/module/container.md` 的「Boost FCA A/B」节。
 *
 * ## 边界与陷阱
 *
 * - Boost 头文件必须存在（`/usr/include/boost/unordered/unordered_flat_map.hpp`，1.81+）；
 *   本项目**不 vendor** Boost，若目标环境没有 Boost 需回退到 `flat_map.hpp`；
 * - `fca_map` 的迭代顺序由哈希与桶布局决定，**不保证**与插入顺序一致（与 Boost 一致）；
 * - 删除只失效被删元素（不搬移）；`rehash`/`reserve` 使**全部迭代器与引用失效**
 *   （FOA 连续数组搬移，弱于 `std::unordered_map` 的「rehash 后引用有效」）。
 */
#pragma once

#include <cstddef>
#include <functional>

#include <boost/functional/hash.hpp>
#include <boost/unordered/unordered_flat_map.hpp>

namespace go2cpp::container {

/// @brief 后端实现标识（薄封装变异测试的锚点：必须为 true）。
inline constexpr bool kFcaBackendIsBoost = true;

/**
 * @brief 显式名：Boost FCA 实现（`boost::unordered_flat_map`）。
 *
 * @tparam K 键类型；@tparam V 值类型；@tparam Hash hasher；@tparam Eq 相等谓词。
 */
template <class K, class V, class Hash = boost::hash<K>,
          class Eq = std::equal_to<K>>
using boost_flat_map = boost::unordered_flat_map<K, V, Hash, Eq>;

/**
 * @brief **后端切换点**：项目内统一用这个名字；当前实现 = Boost FCA。
 *
 * 换后端（例如回退自研 `flat_map` 或换 abseil）时只改本行，调用点不动。
 */
template <class K, class V, class Hash = boost::hash<K>,
          class Eq = std::equal_to<K>>
using fca_map = boost_flat_map<K, V, Hash, Eq>;

}  // namespace go2cpp::container
