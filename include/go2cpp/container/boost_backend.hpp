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
 * ## FCA 布局要点（Boost 1.83，`/usr/include/boost/unordered/detail/fca.hpp`）
 *
 * - **buckets 连续数组**：每桶 8 B（`node_pointer next`），长度 `size_+1`；节点单独
 *   分配（`node` 含 `pair<const K,V>` + `next`），所以 find 是「1 次桶数组访问 +
 *   链遍历」，不是开放寻址的探测；
 * - **bucket_group**：每 64 桶一组，`{bucket_pointer buckets; size_t bitmask; next; prev;}`
 *   = 32 B；`bitmask` 每 bit 标记对应桶非空（`fca.hpp:181-187`），非空 group 用
 *   双向链表串联；
 * - **迭代**：`ctz(bitmask & reset_first_bits(offset+1))` 直接跳下一个非空桶
 *   （`fca.hpp:279-292`），空 group 整段跳过 —— 迭代成本只与元素数相关；
 * - **find**：`position(hash) = hash & (size_-1)`（`fca.hpp:723`），命中即
 *   `buckets[pos].next` 链头，无需 ctrl 字节二次筛选。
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
 * - 删除 `fca_map` 元素的迭代器失效，其余元素迭代器在 Boost FCA 下**不失效**（链式语义）。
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
