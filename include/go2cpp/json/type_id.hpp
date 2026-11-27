#pragma once

/**
 * @file type_id.hpp
 * @brief json 模块的类型身份（TypeId）适配层。
 *
 * @details 背景（`docs/reports/split/json-deps.md`）：json 只需要 reflect 的
 *          「类型 id」概念，不需要整个反射模块。为了让 json 核心在切割
 *          （S3a）时能脱离 `go2cpp/reflect/type.hpp` 独立编译，这里做**弱适配**：
 *
 *          - 编译期检测到 `go2cpp/reflect/type.hpp` 时，`json::TypeId` 是
 *            `reflect::TypeId` 的同类型别名（`std::uint32_t`），常量直接取
 *            reflect 的值，`TypeIdOf<T>()` 转发给 reflect —— **数值语义与
 *            哈希/ABI 完全不变**；
 *          - 检测不到时，退回内建 `std::uint32_t` + 固定常量，`TypeIdOf<T>()`
 *            返回 `kUnknownType`（弱化：自定义类型转换在独立项目里需要补一份
 *            简化版 `TypeTraits`，见 json-deps.md §4 方案 A）。
 *
 * @note 这是 json 对 reflect 的**唯一入口**。json 的其它头文件只允许
 *       `#include "go2cpp/json/type_id.hpp"`，不得直接包含 reflect/type.hpp；
 *       切割时删掉本文件的 reflect 分支即可，无需改调用点。
 * @note 内置 id 只增不改（reflect/type.hpp 头注释的硬约束）：本文件用
 *       `static_assert` 钉死 0..8/16 的数值，reflect 若变更会立即编译失败，
 *       避免「静默改变同一 TypeId 的语义」。
 *
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <cstdint>
#include <type_traits>

// 弱适配开关：只有 include 搜索路径里真的有 reflect 头时才启用转发。
// 用尖括号探测，跟随目标实际配置的 include 目录（主项目/安装后的 include/ 都成立）。
#if defined(__has_include)
#if __has_include(<go2cpp/reflect/type.hpp>)
#define GO2CPP_JSON_TYPE_ID_WITH_REFLECT 1
#endif
#endif
#ifndef GO2CPP_JSON_TYPE_ID_WITH_REFLECT
#define GO2CPP_JSON_TYPE_ID_WITH_REFLECT 0
#endif

#if GO2CPP_JSON_TYPE_ID_WITH_REFLECT
#include <go2cpp/reflect/type.hpp>
#endif

namespace go2cpp::json {

#if GO2CPP_JSON_TYPE_ID_WITH_REFLECT

/// @brief 运行期类型身份；等价于 `go2cpp::reflect::TypeId`（`std::uint32_t`）。
using TypeId = go2cpp::reflect::TypeId;

/// @brief 未知/未注册类型 id（0 永久保留）。
inline constexpr TypeId kUnknownType = go2cpp::reflect::kUnknownType;
/// @brief bool。
inline constexpr TypeId kBoolType = go2cpp::reflect::kBoolType;
/// @brief 有符号 32 位整数。
inline constexpr TypeId kInt32Type = go2cpp::reflect::kInt32Type;
/// @brief 有符号 64 位整数。
inline constexpr TypeId kInt64Type = go2cpp::reflect::kInt64Type;
/// @brief 无符号 32 位整数。
inline constexpr TypeId kUint32Type = go2cpp::reflect::kUint32Type;
/// @brief 无符号 64 位整数。
inline constexpr TypeId kUint64Type = go2cpp::reflect::kUint64Type;
/// @brief IEEE-754 双精度。
inline constexpr TypeId kDoubleType = go2cpp::reflect::kDoubleType;
/// @brief UTF-8 字符串。
inline constexpr TypeId kStringType = go2cpp::reflect::kStringType;
/// @brief 字节数组。
inline constexpr TypeId kBytesType = go2cpp::reflect::kBytesType;
/// @brief 动态类型 id 的起点（1..15 预留给未来内置类型）。
inline constexpr TypeId kFirstDynamicType = go2cpp::reflect::kFirstDynamicType;

/**
 * @brief 编译期类型 -> 运行期 TypeId；转发给 `reflect::TypeIdOf<T>()`。
 * @tparam T 目标类型（`const`/引用会由 reflect 归一化）。
 * @return 内置类型返回固定 id；未注册类型返回 `kUnknownType`。
 */
template <typename T>
constexpr TypeId TypeIdOf() noexcept {
  return go2cpp::reflect::TypeIdOf<T>();
}

#else  // !GO2CPP_JSON_TYPE_ID_WITH_REFLECT：独立切割后的内建分支

/// @brief 运行期类型身份；与 reflect 同底层类型（`std::uint32_t`）。
using TypeId = std::uint32_t;

/// @brief 未知/未注册类型 id（0 永久保留）。
inline constexpr TypeId kUnknownType = 0;
/// @brief bool。
inline constexpr TypeId kBoolType = 1;
/// @brief 有符号 32 位整数。
inline constexpr TypeId kInt32Type = 2;
/// @brief 有符号 64 位整数。
inline constexpr TypeId kInt64Type = 3;
/// @brief 无符号 32 位整数。
inline constexpr TypeId kUint32Type = 4;
/// @brief 无符号 64 位整数。
inline constexpr TypeId kUint64Type = 5;
/// @brief IEEE-754 双精度。
inline constexpr TypeId kDoubleType = 6;
/// @brief UTF-8 字符串。
inline constexpr TypeId kStringType = 7;
/// @brief 字节数组。
inline constexpr TypeId kBytesType = 8;
/// @brief 动态类型 id 的起点（1..15 预留给未来内置类型）。
inline constexpr TypeId kFirstDynamicType = 16;

/**
 * @brief 编译期类型 -> 运行期 TypeId 的弱化版本。
 * @tparam T 目标类型。
 * @return 恒为 `kUnknownType`；独立项目里需要把简化版 `TypeTraits` /
 *         `FieldList` 一起带进来后替换本实现，否则自定义类型转换不可用。
 */
template <typename T>
constexpr TypeId TypeIdOf() noexcept {
  return kUnknownType;
}

#endif  // GO2CPP_JSON_TYPE_ID_WITH_REFLECT

// 数值语义钉死：内置 id 只增不改。这两组断言同时覆盖 reflect 分支与内建分支，
// reflect 未来若重排常量会在编译期立刻失败，而不是线上解码错类型。
static_assert(std::is_same<TypeId, std::uint32_t>::value,
              "json::TypeId 必须与 reflect::TypeId 同底层类型（std::uint32_t），ABI 不变");
static_assert(kUnknownType == 0, "kUnknownType 数值语义必须是 0");
static_assert(kBoolType == 1, "kBoolType 数值语义必须是 1");
static_assert(kInt32Type == 2, "kInt32Type 数值语义必须是 2");
static_assert(kInt64Type == 3, "kInt64Type 数值语义必须是 3");
static_assert(kUint32Type == 4, "kUint32Type 数值语义必须是 4");
static_assert(kUint64Type == 5, "kUint64Type 数值语义必须是 5");
static_assert(kDoubleType == 6, "kDoubleType 数值语义必须是 6");
static_assert(kStringType == 7, "kStringType 数值语义必须是 7");
static_assert(kBytesType == 8, "kBytesType 数值语义必须是 8");
static_assert(kFirstDynamicType == 16, "kFirstDynamicType 数值语义必须是 16");

}  // namespace go2cpp::json
