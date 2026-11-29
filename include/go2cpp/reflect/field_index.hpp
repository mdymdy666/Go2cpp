#pragma once

/**
 * @file field_index.hpp
 * @brief 字段名零拷贝索引：`std::string_view` 名字表 + 开放寻址哈希查找。
 *
 * @details 背景（`docs/research/reflect-industry.md` §1–§3）：
 *          - serde_derive 把字段名/字段数在编译期固化成常量，运行期只做字面量
 *            `match`；
 *          - boost.pfr 只做编译期下标，完全没有运行期元数据；
 *          - Go reflect 的 `StructField.Index` 在 i>=256 时会分配 `[]int`，
 *            `FieldByName` 是线性字符串比较。
 *
 *          本文件补的是「运行期按名查找」这条 Go 也慢的路径：
 *          - `FieldIndex<T>` 首次使用时把 `FieldList<T>::Fields()` 的
 *            `const char*` + `name_size` 转成 `std::string_view` 表——**不复制
 *            字符串**，视图指向字符串字面量，进程生命周期有效；
 *          - 开放寻址哈希表（容量 ≥ 2×字段数）把按名查找从 O(n) 次 `strcmp`
 *            降到平均 ~1 次探测；比较前先比长度，避免 `strlen`；
 *          - 索引是只读静态数据，构建一次（magic static 线程安全），之后零分配。
 *
 * @note 字段名必须唯一。若字段表里出现重名，索引保留**表中首个**同名字段，
 *       与旧线性查找 `FindField` 的语义一致。
 * @note 若 `FieldList<T>` 提供了 `kFieldCount`，构造函数断言它与
 *       `Fields(count)` 返回的 count 一致（Debug 构建）；Release 下以运行时
 *       count 为准，避免错误常量造成越界。
 *
 * @author go2cpp contributors
 * @date 2026-11-29
 * @copyright MIT License
 */

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <vector>

#include "go2cpp/reflect/field.hpp"

namespace go2cpp::reflect {

/**
 * @brief 字段名哈希（FNV-1a 64）。
 * @param name 字段名。
 * @return 64 位哈希；空串也有定义（offset basis）。
 */
constexpr std::uint64_t FieldNameHash(std::string_view name) noexcept {
    std::uint64_t hash = 0xCBF29CE484222325ULL;
    for (const char character : name) {
        hash ^= static_cast<unsigned char>(character);
        hash *= 0x100000001B3ULL;
    }
    return hash;
}

/**
 * @brief 单个类型的字段名索引（只读、构建一次）。
 *
 * @details 生命周期：`Get()` 返回的引用指向函数内静态对象，进程生命周期有效；
 *          `NameAt`/`At` 返回的视图/指针指向 `FieldList<T>` 的静态字段表或
 *          字符串字面量，同样不随调用失效。
 */
template <typename T>
class FieldIndex {
   public:
    /// @brief 取得（首次调用时构建）类型 T 的索引。
    static const FieldIndex& Get() {
        static const FieldIndex index;
        return index;
    }

    /// @brief 字段数量（运行时表中的真实数量）。
    std::size_t Count() const noexcept { return m_count; }

    /// @brief 第 index 个字段名（零拷贝视图）；越界返回空视图。
    std::string_view NameAt(std::size_t index) const noexcept {
        return index < m_names.size() ? m_names[index] : std::string_view{};
    }

    /// @brief 第 index 个字段描述；越界返回 nullptr。
    const FieldDescriptor* At(std::size_t index) const noexcept {
        return index < m_count ? &m_fields[index] : nullptr;
    }

    /// @brief 字段表首地址（只读）。
    const FieldDescriptor* data() const noexcept { return m_fields; }

    /**
     * @brief 按名称查找字段。
     * @param name 字段名。
     * @param index 非空时写入字段在表中的下标。
     * @return 找到返回描述指针，否则 nullptr。
     */
    const FieldDescriptor* Find(std::string_view name, std::size_t* index = nullptr) const noexcept {
        if (m_count == 0 || name.empty()) {
            return nullptr;
        }
        std::size_t slot = static_cast<std::size_t>(FieldNameHash(name)) & m_mask;
        for (std::size_t probe = 0; probe <= m_mask; ++probe) {
            const std::int32_t position = m_slots[slot];
            if (position < 0) {
                return nullptr;
            }
            const std::size_t offset = static_cast<std::size_t>(position);
            const std::string_view stored = m_names[offset];
            // 先比长度再比内容：被查找名字已在入口算过一次哈希，这里不再构造
            // 以 '\0' 结尾的字符串，也不调用 strlen。
            if (stored.size() == name.size() && stored == name) {
                if (index != nullptr) {
                    *index = offset;
                }
                return &m_fields[offset];
            }
            slot = (slot + 1) & m_mask;
        }
        return nullptr;
    }

    FieldIndex(const FieldIndex&) = delete;
    FieldIndex& operator=(const FieldIndex&) = delete;

   private:
    /// @brief 最小桶数（8 个字段以下也能保持低负载因子）。
    static constexpr std::size_t kMinCapacity = 8;

    FieldIndex() {
        std::size_t count = 0;
        m_fields = FieldList<T>::Fields(count);
        m_count = count;
        if constexpr (CompileTimeFieldCount<T>() > 0) {
            // 常量与真实表不一致属于字段表写错：Debug 下立即暴露，
            // Release 下仍以真实 count 建表，避免越界。
            assert(m_count == CompileTimeFieldCount<T>() &&
                   "FieldList<T>::kFieldCount does not match Fields(count)");
        }
        if (m_count == 0) {
            m_mask = kMinCapacity - 1;
            m_slots.assign(kMinCapacity, -1);
            return;
        }
        std::size_t capacity = kMinCapacity;
        while (capacity < m_count * 2) {
            capacity <<= 1;
        }
        m_mask = capacity - 1;
        m_names.reserve(m_count);
        m_slots.assign(capacity, -1);
        for (std::size_t position = 0; position < m_count; ++position) {
            // 零拷贝：视图指向字段表里的字符串字面量。
            m_names.emplace_back(m_fields[position].name, m_fields[position].name_size);
            std::size_t slot = static_cast<std::size_t>(FieldNameHash(m_names.back())) & m_mask;
            while (m_slots[slot] >= 0) {
                slot = (slot + 1) & m_mask;
            }
            m_slots[slot] = static_cast<std::int32_t>(position);
        }
    }

    const FieldDescriptor* m_fields = nullptr;  ///< 指向 FieldList 的静态表。
    std::size_t m_count = 0;                    ///< 字段数量。
    std::vector<std::string_view> m_names;      ///< 零拷贝名字表。
    std::vector<std::int32_t> m_slots;          ///< 开放寻址桶（-1 为空）。
    std::size_t m_mask = 0;                     ///< 桶数 - 1。
};

/**
 * @brief 按名称查找字段（哈希索引快路径）。
 * @param name 字段名。
 * @param index 非空时写入字段下标。
 * @return 找到返回描述指针，否则 nullptr。
 *
 * @note 无字段表的类型返回 nullptr；`FindFieldLinear` 保留为线性基线，
 *       用于 objdump 前后对比与行为对拍。
 */
template <typename T>
const FieldDescriptor* FindFieldFast(std::string_view name, std::size_t* index = nullptr) {
    using Value = std::remove_cv_t<std::remove_reference_t<T>>;
    if constexpr (!HasFields<Value>()) {
        (void)name;
        (void)index;
        return nullptr;
    } else {
        return FieldIndex<Value>::Get().Find(name, index);
    }
}

/**
 * @brief 编译期字段数是否可用（`FieldList<T>::kFieldCount`）。
 */
template <typename T>
constexpr bool HasStaticFieldCount() noexcept {
    return CompileTimeFieldCount<T>() > 0;
}

/**
 * @brief 遍历结构体字段（运行期描述表，按表顺序）。
 * @param object 结构体对象。
 * @param visitor 回调 `void(const FieldDescriptor&, std::size_t index)`。
 *
 * @note 这是「运行期元数据」路径，语义上对应 Go 的 `NumField/Field(i)`；
 *       boost.pfr 的 `for_each_field` 是纯编译期展开，二者在 §13 的 18 类
 *       对照表里按「是否可运行期枚举」区分比较，不混为一谈。
 */
template <typename T, typename Visitor>
void ForEachField(const T& object, Visitor&& visitor) {
    using Value = std::remove_cv_t<std::remove_reference_t<T>>;
    if constexpr (!HasFields<Value>()) {
        (void)object;
        (void)visitor;
    } else {
        const FieldIndex<Value>& index = FieldIndex<Value>::Get();
        for (std::size_t position = 0; position < index.Count(); ++position) {
            visitor(*index.At(position), position);
        }
    }
}

}  // namespace go2cpp::reflect
