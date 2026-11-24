/**
 * @file maps.hpp
 * @brief Go 1.21 `maps` 包的 C++ 等价实现（Go API 覆盖第二批·映射部分）。
 *
 * @details 语义对齐 Go 1.21 `maps`：
 *   - `Clone`：复制（新分配）；
 *   - `Keys`/`Values`：返回键/值快照（Go 1.21 的 `Keys` 是 `iter.Seq`，本项目按**已落地的 1.23 语义**
 *     返回物化序列，便于直接使用；文档标注差异）；
 *   - `Equal`：两 map 键值集合完全相同；
 *   - `DeleteFunc`：按谓词删除；
 *   - `Copy`：把 `src` 的键值覆盖写入 `dst`。
 *
 * 与 Go 的差异（如实标注）：
 *   1. Go 的 map 是无序哈希表；C++ 用 `std::unordered_map` 承载（`std::map` 也可用，键有序）；
 *   2. `Keys`/`Values` 返回 `std::vector`（Go 1.21 是迭代器，1.23 才改为 slice）。
 *
 * @note 本文件只新增名字，不改既有符号。
 */
#pragma once

#include <cstddef>
#include <unordered_map>
#include <utility>
#include <vector>

namespace go2cpp {
namespace maps {

/// Go `maps.Clone`：返回 `m` 的副本。
template <typename M>
M Clone(const M& m) {
    return m;
}

/// Go `maps.Keys`（1.23 语义）：返回键快照。
template <typename M>
std::vector<typename M::key_type> Keys(const M& m) {
    std::vector<typename M::key_type> out;
    out.reserve(m.size());
    for (const auto& kv : m) {
        out.push_back(kv.first);
    }
    return out;
}

/// Go `maps.Values`：返回值快照。
template <typename M>
std::vector<typename M::mapped_type> Values(const M& m) {
    std::vector<typename M::mapped_type> out;
    out.reserve(m.size());
    for (const auto& kv : m) {
        out.push_back(kv.second);
    }
    return out;
}

/// Go `maps.Equal`：键值集合完全相同。
template <typename M>
bool Equal(const M& a, const M& b) {
    return a == b;
}

/// Go `maps.DeleteFunc`：删除满足 `pred(key, value)` 的项，返回删除数。
template <typename M, typename Pred>
std::size_t DeleteFunc(M& m, Pred pred) {
    std::size_t removed = 0;
    for (auto it = m.begin(); it != m.end();) {
        if (pred(it->first, it->second)) {
            it = m.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

/// Go `maps.Copy`：把 `src` 的键值写入 `dst`（覆盖同名键）。
template <typename M>
void Copy(M& dst, const M& src) {
    for (const auto& kv : src) {
        dst[kv.first] = kv.second;
    }
}

}  // namespace maps
}  // namespace go2cpp
