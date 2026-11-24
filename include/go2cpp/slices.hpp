/**
 * @file slices.hpp
 * @brief Go 1.21 `slices` 包的 C++ 等价实现（Go API 覆盖第二批·切片部分）。
 *
 * @details 语义对齐 Go 1.21 `slices`：
 *   - `Clone`：复制（新分配）；
 *   - `Equal`：逐元素相等（长度不同即 false）；
 *   - `Contains`/`Index`：查找（未找到 `Index` 返回 -1）；
 *   - `Delete`：删除 `[i, j)`（**原地**，返回缩短后的 vector 视图由调用方持有）；
 *   - `Reverse`：原地反转；
 *   - `Sort`：稳定排序（Go 的 `Sort` 是 pdqsort，不保证稳定；这里用稳定排序保证可预测性，
 *     文档注明与 Go 的差异）；
 *   - `BinarySearch`：要求已排序，返回 (位置, 是否存在)。
 *
 * 与 Go 的差异（按项目惯例如实标注）：
 *   1. Go 的 slice 是三字（ptr/len/cap）视图，C++ 用 `std::vector<T>` 承载；
 *   2. `Sort` 用 `std::stable_sort`（Go 用 pdqsort，不稳定但更快）；若需 Go 语义请用 `SortUnstable`。
 *
 * @note 本文件只新增名字，不改既有符号。
 */
#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace go2cpp {
namespace slices {

/// Go `slices.Clone`：返回 `s` 的副本（新分配）。
template <typename T>
std::vector<T> Clone(const std::vector<T>& s) {
    return s;
}

/// Go `slices.Equal`：长度相同且逐元素 `==`。
template <typename T>
bool Equal(const std::vector<T>& a, const std::vector<T>& b) {
    return a == b;
}

/// Go `slices.Contains`：是否包含 `v`。
template <typename T>
bool Contains(const std::vector<T>& s, const T& v) {
    return std::find(s.begin(), s.end(), v) != s.end();
}

/// Go `slices.Index`：首次出现位置；未找到返回 -1。
template <typename T>
std::ptrdiff_t Index(const std::vector<T>& s, const T& v) {
    const auto it = std::find(s.begin(), s.end(), v);
    return it == s.end() ? -1 : static_cast<std::ptrdiff_t>(it - s.begin());
}

/// Go `slices.Delete`：删除 `[i, j)`（原地，`i<=j<=size`）。
template <typename T>
void Delete(std::vector<T>& s, std::size_t i, std::size_t j) {
    if (i >= j || i >= s.size()) {
        return;
    }
    if (j > s.size()) {
        j = s.size();
    }
    s.erase(s.begin() + static_cast<std::ptrdiff_t>(i),
            s.begin() + static_cast<std::ptrdiff_t>(j));
}

/// Go `slices.Reverse`：原地反转。
template <typename T>
void Reverse(std::vector<T>& s) {
    std::reverse(s.begin(), s.end());
}

/// Go `slices.Sort`（本项目用稳定排序，见文件头「与 Go 的差异」）。
template <typename T>
void Sort(std::vector<T>& s) {
    std::stable_sort(s.begin(), s.end());
}

/// Go `slices.SortUnstable`：对应 Go pdqsort 的不稳定语义。
template <typename T>
void SortUnstable(std::vector<T>& s) {
    std::sort(s.begin(), s.end());
}

/// Go `slices.BinarySearch`：要求已按 `operator<` 排序；返回 (位置, 是否存在)。
template <typename T>
std::pair<std::ptrdiff_t, bool> BinarySearch(const std::vector<T>& s, const T& v) {
    const auto it = std::lower_bound(s.begin(), s.end(), v);
    const bool found = it != s.end() && !(v < *it);
    return {static_cast<std::ptrdiff_t>(it - s.begin()), found};
}

}  // namespace slices
}  // namespace go2cpp
