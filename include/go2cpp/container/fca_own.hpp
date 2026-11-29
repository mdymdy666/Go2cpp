/**
 * @file fca_own.hpp
 * @brief 自研 FCA（Fast Closed Addressing）风格哈希表：**16 槽一组 + 16 位 bitmask
 *        的分组线性探测表**，零第三方依赖（本文件不包含任何 Boost 头文件）。
 *
 * ## 布局（从工业实现 FCA 移植的核心，但代码全部自研）
 *
 * ```
 *  groups_（每 2 B 一个 mask）        slots_（连续 value 数组，每组 16 槽）
 *  ┌──────────────┐                  ┌─────────────────────────────────────┐
 *  │ group 0 mask │─── bit i = 1 ───▶│ slot[0..15]  (每槽一个 pair<K,V>)   │
 *  ├──────────────┤                  ├─────────────────────────────────────┤
 *  │ group 1 mask │                  │ slot[16..31]                        │
 *  └──────────────┘                  └─────────────────────────────────────┘
 * ```
 *
 * - **bitmask（2 B/组）**：bit i 标记该组第 i 槽是否构造了 value；找候选槽 =
 *   `ctz(mask)`，迭代 = `mask &= mask - 1`，找空位 = `ctz(~mask & 可用位)`；
 * - **连续 slots**：每组 16 个槽连续存放，16 B 的 pair 一组正好 256 B（4 条
 *   cacheline），命中时比较与取 value 都在同一/相邻 cacheline；
 * - **分组线性探测**：home = hash & (cap-1)；先在 home 所在组内从 `home & 15`
 *   扫到 15，未命中且该区间无空位才进入下一组（组间环形）。查找在第一个空位
 *   处终止，与插入"放进第一个空位"的不变式一致；
 * - **删除 = 清位 + backward-shift**：不用 tombstone。删除后把后续探测链上的
 *   元素前移填补空洞（条件见 `BackwardShift`），保证"遇空位即未命中"不变式；
 * - **扩容**：负载 0.8（`limit_ = cap * 4 / 5`），容量恒为 2 的幂且是 16 的倍数，
 *   组数 = cap / 16，`group = index >> 4`、`offset = index & 15`。
 *
 * ## 为什么这样能对标工业实现
 *
 * 1. **查找只有 1 次随机访问**：没有"桶数组 → 节点"的两级指针跳转（链式哈希的
 *    第二次 cache miss 在这里不存在），value 就在槽里；
 * 2. **bitmask 在寄存器里**：一次读组 mask（2 B，同组 32 个 mask 一条 cacheline），
 *    后续候选槽由 `ctz` 逐个给出，无需 ctrl 字节；
 * 3. **工作集小**：1M 元素 = 2M 槽 × 16 B = 32 MB + 256 KiB mask（链式实现还需
 *    额外 8 MB 桶数组与每节点 next 指针）。
 *
 * ## 迭代器语义（与 `std::unordered_map` 对齐）
 *
 * - `iterator = (group, 剩余 bitmask)`；`++` 就是 `bits &= bits - 1`，bits 为 0 时
 *   跳到下一个非空组，**空组整段跳过**，迭代成本只与元素数相关；
 * - 遍历顺序**无序**（由哈希决定），不可依赖；
 * - 失效规则：`insert` 不触发扩容时**不失效**（元素不搬动）；触发扩容时**全部失效**
 *   （与 std 相同）；`erase` 只失效被删元素（backward-shift 会移动后续元素，故被
 *   移动元素的迭代器指向的位置改成新元素，语义上仍"有效但值变"）；
 *   `erase(it)` 返回删除后的下一个元素迭代器，可直接 `it = map.erase(it)` 遍历删除。
 *
 * ## 与 `std::unordered_map` 的接口差异
 *
 * | 维度 | 本实现 | `std::unordered_map` |
 * |---|---|---|
 * | `value_type` | `pair<const K, V>` | 同 |
 * | 默认 hasher | `std::hash<K>` | 同 |
 * | `bucket_count()` | 槽数（2 的幂） | 桶数（质数式） |
 * | `load_factor()` 上限 | 0.8 | 1.0 |
 * | 迭代器 | 前向迭代器 | 前向迭代器 |
 * | 异构查找 | 不支持 | C++20 起支持 |
 *
 * ## 已知边界
 *
 * - `K` 必须可哈希（`Hash{}(key)` 可调用）且可相等比较；
 * - 扩容/backward-shift 对 `value_type` 做 move 构造；`K` 为 const，move 会退化为
 *   copy（标准容器亦然）；
 * - 扩容只提供**基本异常保证**（move 构造抛异常时容器内容可能不完整），
 *   `std::unordered_map` 的强保证依赖节点独立分配，本实现不追求；
 * - **不自带分配器模板参数**（项目内不需要，简化布局与热路径）。
 *
 * ## 阅读建议
 *
 * 先看 `Probe`（查找/插入共用的核心循环），再看 `fca_own_detail::MixHash` 与
 * `BackwardShift`，最后看 `basic_iterator::Advance`（bitmask 迭代）。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <new>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>

namespace go2cpp::container {

namespace fca_own_detail {

/// @brief 每组槽数（bitmask 位宽）。固定 16：一个 `uint16_t` 刚好一组，移位/ctz 最省。
inline constexpr std::size_t kGroupSlots = 16;
inline constexpr std::uint32_t kGroupMask = 0xFFFFu;

/**
 * @brief 哈希混合：乘法 + 高半异或，把低位与高位搅在一起。
 *
 * @details 对顺序 key（0,1,2,...），`std::hash<int>` 是恒等，若直接用低位分组会
 *          产生严重的组间结构（相邻 key 挤在相邻组）；乘奇数把分布打散，再异或
 *          高半，成本 2 条整数指令（1 次 imul + 1 次 xor/shift）。
 */
[[nodiscard]] inline std::size_t MixHash(std::size_t h) noexcept {
#if SIZE_MAX > 0xFFFFFFFFu
    h *= static_cast<std::size_t>(0x9E3779B97F4A7C15ULL);
    return h ^ (h >> 32);
#else
    h *= static_cast<std::size_t>(0x9E3779B1u);
    return h ^ (h >> 16);
#endif
}

/// @brief 16 位字内找最低置位下标（bitmask 的 ctz）。
[[nodiscard]] inline unsigned Ctz16(std::uint32_t x) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    return static_cast<unsigned>(__builtin_ctz(x));
#else
    unsigned n = 0;
    while ((x & 1u) == 0u) {
        x >>= 1;
        ++n;
    }
    return n;
#endif
}

}  // namespace fca_own_detail

/**
 * @brief 自研 FCA 哈希表（分组线性探测 + bitmask），API 对齐 `std::unordered_map`。
 *
 * @tparam K key 类型。
 * @tparam V value 类型。
 * @tparam Hash hasher，默认 `std::hash<K>`。
 * @tparam Eq key 相等谓词，默认 `std::equal_to<K>`。
 */
template <class K, class V, class Hash = std::hash<K>, class Eq = std::equal_to<K>>
class fca_own_map {
public:
    using key_type = K;
    using mapped_type = V;
    using value_type = std::pair<const K, V>;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using hasher = Hash;
    using key_equal = Eq;
    using reference = value_type&;
    using const_reference = const value_type&;
    using pointer = value_type*;
    using const_pointer = const value_type*;

    static constexpr size_type kSlotsPerGroup = fca_own_detail::kGroupSlots;

    // ------------------------------------------------------------------
    // 迭代器：前向迭代器，(group, 剩余 bitmask)
    // ------------------------------------------------------------------
    template <bool IsConst>
    class basic_iterator {
    public:
        using map_type = std::conditional_t<IsConst, const fca_own_map, fca_own_map>;
        using iterator_category = std::forward_iterator_tag;
        using value_type = typename fca_own_map::value_type;
        using difference_type = std::ptrdiff_t;
        using pointer = std::conditional_t<IsConst, const value_type*, value_type*>;
        using reference = std::conditional_t<IsConst, const value_type&, value_type&>;

        basic_iterator() = default;

        /// @brief iterator → const_iterator 的隐式转换（反向不允许）。
        template <bool OtherConst, class = std::enable_if_t<IsConst && !OtherConst>>
        basic_iterator(const basic_iterator<OtherConst>& other) noexcept
            : map_(other.map_), group_(other.group_), bits_(other.bits_) {}

        reference operator*() const {
            return *map_->SlotAt((group_ << 4) + fca_own_detail::Ctz16(bits_));
        }
        pointer operator->() const { return std::addressof(**this); }

        basic_iterator& operator++() {
            Advance();
            return *this;
        }
        basic_iterator operator++(int) {
            basic_iterator copy = *this;
            Advance();
            return copy;
        }

        friend bool operator==(const basic_iterator& a, const basic_iterator& b) noexcept {
            return a.map_ == b.map_ && a.group_ == b.group_ && a.bits_ == b.bits_;
        }
        friend bool operator!=(const basic_iterator& a, const basic_iterator& b) noexcept {
            return !(a == b);
        }

        /// @brief 当前槽的全局下标（`erase` 内部用）。
        [[nodiscard]] size_type Index() const noexcept {
            return (group_ << 4) + fca_own_detail::Ctz16(bits_);
        }

        // 数据成员公开：嵌套类需要互访，且迭代器是纯值语义，无封装收益。
        map_type* map_ = nullptr;
        size_type group_ = 0;
        std::uint16_t bits_ = 0;

        /// @brief 内部构造（公开仅为让外层模板构造；语义上是实现细节）。
        basic_iterator(map_type* map, size_type group, std::uint16_t bits) noexcept
            : map_(map), group_(group), bits_(bits) {}

        /// @brief 跳过当前位；本组耗尽则跳到下一个非空组（空组 O(1) 跳过）。
        void Advance() noexcept {
            bits_ = static_cast<std::uint16_t>(bits_ & (bits_ - 1));
            if (bits_ != 0) {
                return;
            }
            const size_type group_count = (map_ == nullptr) ? 0 : map_->groups_;
            size_type g = group_ + 1;
            while (g < group_count && map_->masks_[g] == 0) {
                ++g;
            }
            group_ = g;
            bits_ = (g < group_count) ? map_->masks_[g] : 0;
        }

    };

    using iterator = basic_iterator<false>;
    using const_iterator = basic_iterator<true>;

    // ------------------------------------------------------------------
    // 构造 / 析构 / 拷贝 / 移动
    // ------------------------------------------------------------------

    fca_own_map() { InitEmpty(kSlotsPerGroup); }

    explicit fca_own_map(size_type n) {
        InitEmpty(CapacityFor(n));
    }

    fca_own_map(std::initializer_list<value_type> init) {
        InitEmpty(CapacityFor(init.size()));
        for (const value_type& item : init) {
            insert(item);
        }
    }

    fca_own_map(const fca_own_map& other) : hash_(other.hash_), eq_(other.eq_) {
        if (other.cap_ == 0) {
            return;
        }
        InitEmpty(other.cap_);
        for (size_type g = 0; g < groups_; ++g) {
            std::uint32_t m = other.masks_[g];
            masks_[g] = other.masks_[g];
            while (m != 0) {
                const unsigned b = fca_own_detail::Ctz16(m);
                const size_type idx = (g << 4) + b;
                ::new (static_cast<void*>(SlotAt(idx))) value_type(*other.SlotAt(idx));
                m &= m - 1;
            }
        }
        size_ = other.size_;
    }

    fca_own_map(fca_own_map&& other) noexcept
        : slots_(other.slots_),
          masks_(other.masks_),
          cap_(other.cap_),
          groups_(other.groups_),
          size_(other.size_),
          limit_(other.limit_),
          max_load_(other.max_load_),
          hash_(std::move(other.hash_)),
          eq_(std::move(other.eq_)) {
        other.slots_ = nullptr;
        other.masks_ = nullptr;
        other.cap_ = 0;
        other.groups_ = 0;
        other.size_ = 0;
        other.limit_ = 0;
    }

    fca_own_map& operator=(const fca_own_map& other) {
        if (this != &other) {
            fca_own_map tmp(other);
            swap(tmp);
        }
        return *this;
    }

    fca_own_map& operator=(fca_own_map&& other) noexcept {
        if (this != &other) {
            Release();
            slots_ = other.slots_;
            masks_ = other.masks_;
            cap_ = other.cap_;
            groups_ = other.groups_;
            size_ = other.size_;
            limit_ = other.limit_;
            max_load_ = other.max_load_;
            hash_ = std::move(other.hash_);
            eq_ = std::move(other.eq_);
            other.slots_ = nullptr;
            other.masks_ = nullptr;
            other.cap_ = 0;
            other.groups_ = 0;
            other.size_ = 0;
            other.limit_ = 0;
        }
        return *this;
    }

    ~fca_own_map() { Release(); }

    void swap(fca_own_map& other) noexcept {
        using std::swap;
        swap(slots_, other.slots_);
        swap(masks_, other.masks_);
        swap(cap_, other.cap_);
        swap(groups_, other.groups_);
        swap(size_, other.size_);
        swap(limit_, other.limit_);
        swap(max_load_, other.max_load_);
        swap(hash_, other.hash_);
        swap(eq_, other.eq_);
    }

    // ------------------------------------------------------------------
    // 观测
    // ------------------------------------------------------------------

    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] size_type size() const noexcept { return size_; }
    [[nodiscard]] size_type bucket_count() const noexcept { return cap_; }
    [[nodiscard]] size_type max_size() const noexcept { return static_cast<size_type>(-1); }

    [[nodiscard]] float load_factor() const noexcept {
        if (cap_ == 0) {
            return 0.0F;
        }
        return static_cast<float>(size_) / static_cast<float>(cap_);
    }
    [[nodiscard]] float max_load_factor() const noexcept { return max_load_; }

    [[nodiscard]] hasher hash_function() const { return hash_; }
    [[nodiscard]] key_equal key_eq() const { return eq_; }

    // ------------------------------------------------------------------
    // 迭代
    // ------------------------------------------------------------------

    [[nodiscard]] iterator begin() noexcept {
        if (size_ == 0) {
            return end();
        }
        return MakeIterator(FirstOccupied());
    }
    [[nodiscard]] iterator end() noexcept { return iterator(this, groups_, 0); }
    [[nodiscard]] const_iterator begin() const noexcept {
        if (size_ == 0) {
            return end();
        }
        return MakeConstIterator(FirstOccupied());
    }
    [[nodiscard]] const_iterator end() const noexcept {
        return const_iterator(this, groups_, 0);
    }
    [[nodiscard]] const_iterator cbegin() const noexcept { return begin(); }
    [[nodiscard]] const_iterator cend() const noexcept { return end(); }

    // ------------------------------------------------------------------
    // 查找
    // ------------------------------------------------------------------

    [[nodiscard]] iterator find(const K& key) {
        if (size_ == 0) {
            return end();
        }
        const ProbeResult r = Probe(key);
        return r.found ? MakeIterator(r.index) : end();
    }
    [[nodiscard]] const_iterator find(const K& key) const {
        if (size_ == 0) {
            return end();
        }
        const ProbeResult r = Probe(key);
        return r.found ? MakeConstIterator(r.index) : end();
    }
    [[nodiscard]] bool contains(const K& key) const {
        return size_ != 0 && Probe(key).found;
    }
    [[nodiscard]] size_type count(const K& key) const { return contains(key) ? 1 : 0; }

    [[nodiscard]] V& at(const K& key) {
        const ProbeResult r = Probe(key);
        if (!r.found) {
            throw std::out_of_range("fca_own_map::at: key not found");
        }
        return SlotAt(r.index)->second;
    }
    [[nodiscard]] const V& at(const K& key) const {
        const ProbeResult r = Probe(key);
        if (!r.found) {
            throw std::out_of_range("fca_own_map::at: key not found");
        }
        return SlotAt(r.index)->second;
    }

    // ------------------------------------------------------------------
    // 插入
    // ------------------------------------------------------------------

    std::pair<iterator, bool> insert(const value_type& value) {
        EnsureCapacityForInsert();
        const ProbeResult r = Probe(value.first);
        if (r.found) {
            return {MakeIterator(r.index), false};
        }
        const size_type idx = r.index;
        ::new (static_cast<void*>(SlotAt(idx))) value_type(value);
        SetBit(idx);
        ++size_;
        return {MakeIterator(idx), true};
    }

    std::pair<iterator, bool> insert(value_type&& value) {
        EnsureCapacityForInsert();
        const ProbeResult r = Probe(value.first);
        if (r.found) {
            return {MakeIterator(r.index), false};
        }
        const size_type idx = r.index;
        ::new (static_cast<void*>(SlotAt(idx))) value_type(std::move(value));
        SetBit(idx);
        ++size_;
        return {MakeIterator(idx), true};
    }

    std::pair<iterator, bool> insert(std::initializer_list<value_type> init) {
        std::pair<iterator, bool> last(end(), false);
        for (const value_type& item : init) {
            const std::pair<iterator, bool> r = insert(item);
            if (r.second) {
                last = r;
            }
        }
        return last;
    }

    template <class... Args>
    std::pair<iterator, bool> emplace(Args&&... args) {
        value_type tmp(std::forward<Args>(args)...);
        return insert(std::move(tmp));
    }

    template <class... Args>
    std::pair<iterator, bool> try_emplace(const K& key, Args&&... args) {
        EnsureCapacityForInsert();
        const ProbeResult r = Probe(key);
        if (r.found) {
            return {MakeIterator(r.index), false};
        }
        const size_type idx = r.index;
        ::new (static_cast<void*>(SlotAt(idx)))
            value_type(std::piecewise_construct, std::forward_as_tuple(key),
                       std::forward_as_tuple(std::forward<Args>(args)...));
        SetBit(idx);
        ++size_;
        return {MakeIterator(idx), true};
    }

    template <class M>
    std::pair<iterator, bool> insert_or_assign(const K& key, M&& value) {
        EnsureCapacityForInsert();
        const ProbeResult r = Probe(key);
        if (r.found) {
            value_type* slot = SlotAt(r.index);
            slot->second = std::forward<M>(value);
            return {MakeIterator(r.index), false};
        }
        const size_type idx = r.index;
        ::new (static_cast<void*>(SlotAt(idx)))
            value_type(std::piecewise_construct, std::forward_as_tuple(key),
                       std::forward_as_tuple(std::forward<M>(value)));
        SetBit(idx);
        ++size_;
        return {MakeIterator(idx), true};
    }

    V& operator[](const K& key) {
        EnsureCapacityForInsert();
        const ProbeResult r = Probe(key);
        if (r.found) {
            return SlotAt(r.index)->second;
        }
        const size_type idx = r.index;
        ::new (static_cast<void*>(SlotAt(idx)))
            value_type(std::piecewise_construct, std::forward_as_tuple(key), std::tuple<>());
        SetBit(idx);
        ++size_;
        return SlotAt(idx)->second;
    }

    // ------------------------------------------------------------------
    // 删除
    // ------------------------------------------------------------------

    size_type erase(const K& key) {
        if (size_ == 0) {
            return 0;
        }
        const ProbeResult r = Probe(key);
        if (!r.found) {
            return 0;
        }
        EraseAt(r.index);
        return 1;
    }

    /**
     * @brief 删除迭代器指向元素，返回删除后的下一个元素迭代器。
     *
     * @details 删除会触发 backward-shift（后续探测链上的元素前移），因此"下一个
     *          元素"按删除后的容器重新定位（从原位置线性向后找第一个占用槽，环形）。
     */
    iterator erase(const_iterator pos) {
        if (pos.map_ != this || pos == cend()) {
            return end();
        }
        const size_type idx = pos.Index();
        EraseAt(idx);
        return FindNextFrom(idx);
    }

    iterator erase(iterator pos) { return erase(const_iterator(pos)); }

    // ------------------------------------------------------------------
    // 容量控制
    // ------------------------------------------------------------------

    void clear() noexcept {
        ClearElements();
        size_ = 0;
    }

    void reserve(size_type n) {
        const size_type want = CapacityFor(n);
        if (want > cap_) {
            RehashTo(want);
        }
    }

    void rehash(size_type n) {
        size_type want = CapacityFor(n);
        const size_type min_needed = CapacityFor(size_);
        if (want < min_needed) {
            want = min_needed;
        }
        if (want != cap_) {
            RehashTo(want);
        }
    }

    // ------------------------------------------------------------------
    // 测试用自检
    // ------------------------------------------------------------------

    /// @brief O(n) 自检：mask 占用位数 == size()，且每个元素都能被 find 到。
    [[nodiscard]] bool CheckInvariants() const {
        size_type mask_bits = 0;
        for (size_type g = 0; g < groups_; ++g) {
#if defined(__GNUC__) || defined(__clang__)
            mask_bits += static_cast<size_type>(__builtin_popcount(
                static_cast<unsigned>(masks_[g])));
#else
            std::uint32_t m = masks_[g];
            while (m != 0) {
                m &= m - 1;
                ++mask_bits;
            }
#endif
        }
        if (mask_bits != size_) {
            return false;
        }
        size_type seen = 0;
        for (size_type g = 0; g < groups_; ++g) {
            std::uint32_t m = masks_[g];
            while (m != 0) {
                const unsigned b = fca_own_detail::Ctz16(m);
                const value_type* item = SlotAt((g << 4) + b);
                const ProbeResult r = Probe(item->first);
                if (!r.found || r.index != ((g << 4) + b)) {
                    return false;
                }
                ++seen;
                m &= m - 1;
            }
        }
        return seen == size_;
    }

private:
    // 未构造状态的槽：按 value_type 对齐的原始字节。
    struct alignas(value_type) SlotStorage {
        unsigned char bytes[sizeof(value_type)];
    };

    struct ProbeResult {
        size_type index;
        bool found;
    };

    // ---- 槽访问 / 位操作 ----

    [[nodiscard]] value_type* SlotAt(size_type i) noexcept {
        return std::launder(reinterpret_cast<value_type*>(slots_[i].bytes));
    }
    [[nodiscard]] const value_type* SlotAt(size_type i) const noexcept {
        return std::launder(reinterpret_cast<const value_type*>(slots_[i].bytes));
    }

    [[nodiscard]] bool Occupied(size_type i) const noexcept {
        return ((masks_[i >> 4] >> (i & 15)) & 1u) != 0;
    }
    void SetBit(size_type i) noexcept { masks_[i >> 4] |= static_cast<std::uint16_t>(1u << (i & 15)); }
    void ClearBit(size_type i) noexcept {
        masks_[i >> 4] &= static_cast<std::uint16_t>(~(1u << (i & 15)));
    }

    // ---- 哈希 / 容量 ----

    [[nodiscard]] size_type HomeIndex(const K& key) const {
        return static_cast<size_type>(
                   fca_own_detail::MixHash(static_cast<size_type>(hash_(key)))) &
               (cap_ - 1);
    }

    [[nodiscard]] static size_type ComputeLimit(size_type cap) noexcept {
        return cap * 4 / 5;  // 负载因子 0.8
    }

    /// @brief 装下 n 个元素所需的最小 2 的幂容量（按 0.8 负载向上取整）。
    [[nodiscard]] static size_type CapacityFor(size_type n) noexcept {
        const size_type need = n + n / 4 + 1;
        size_type cap = kSlotsPerGroup;
        while (cap < need) {
            if (cap > (static_cast<size_type>(-1) >> 1)) {
                return cap;
            }
            cap <<= 1;
        }
        return cap;
    }

    // ---- 核心探测 ----

    /**
     * @brief 从 home 开始按组扫描：命中返回槽下标；未命中返回**第一个空位**下标。
     *
     * @details 探测顺序与插入时"放进第一个空位"严格一致：
     *          组内从 `home & 15` 到 15，然后环形进入下一组的 0..15。
     *          某组内出现空位即说明 key 不在表中（插入一定占了更早的空位）。
     */
    [[nodiscard]] ProbeResult Probe(const K& key) const {
        if (groups_ == 0) {
            return {0, false};
        }
        const size_type home = HomeIndex(key);
        size_type g = home >> 4;
        unsigned off = static_cast<unsigned>(home & 15);
        const size_type group_mask = groups_ - 1;
        // 从 off 开始绕一圈最多需要 groups_+1 次组访问：起始组被切成
        // [off, 15] 与 [0, off) 两段，回绕后还要再进一次起始组。
        for (size_type scanned = 0; scanned <= groups_; ++scanned) {
            const std::uint32_t m = masks_[g];
            std::uint32_t bits = m & (fca_own_detail::kGroupMask << off);
            while (bits != 0) {
                const unsigned b = fca_own_detail::Ctz16(bits);
                const size_type idx = (g << 4) + b;
                if (eq_(SlotAt(idx)->first, key)) {
                    return {idx, true};
                }
                bits &= bits - 1;
            }
            const std::uint32_t empties =
                (~m) & fca_own_detail::kGroupMask & (fca_own_detail::kGroupMask << off);
            if (empties != 0) {
                const unsigned b = fca_own_detail::Ctz16(empties);
                return {(g << 4) + b, false};
            }
            g = (g + 1) & group_mask;
            off = 0;
        }
        return {0, false};  // 表满（正常路径不会发生：扩容前保证有空位）
    }

    [[nodiscard]] size_type FirstOccupied() const noexcept {
        for (size_type g = 0; g < groups_; ++g) {
            if (masks_[g] != 0) {
                return (g << 4) + fca_own_detail::Ctz16(masks_[g]);
            }
        }
        return 0;
    }

    [[nodiscard]] iterator MakeIterator(size_type idx) noexcept {
        const size_type g = idx >> 4;
        const unsigned b = static_cast<unsigned>(idx & 15);
        return iterator(this, g,
                        static_cast<std::uint16_t>(masks_[g] &
                                                   (fca_own_detail::kGroupMask << b)));
    }
    [[nodiscard]] const_iterator MakeConstIterator(size_type idx) const noexcept {
        const size_type g = idx >> 4;
        const unsigned b = static_cast<unsigned>(idx & 15);
        return const_iterator(this, g,
                              static_cast<std::uint16_t>(masks_[g] &
                                                         (fca_own_detail::kGroupMask << b)));
    }

    [[nodiscard]] iterator FindNextFrom(size_type idx) {
        if (size_ == 0) {
            return end();
        }
        const size_type mask = cap_ - 1;
        size_type i = idx & mask;
        for (size_type step = 0; step < cap_; ++step) {
            if (Occupied(i)) {
                return MakeIterator(i);
            }
            i = (i + 1) & mask;
        }
        return end();
    }

    // ---- 删除 ----

    /**
     * @brief 删除槽 idx：销毁、清位，并把后续探测链上的元素前移填补空洞。
     *
     * @details 前移条件：设 hole 为空位、next = hole+1（环形）处有元素 x，home 为
     *          x 的初始探测位置。若 hole 落在 home→next 的环形路径上（含端点），
     *          则 x 必须前移，否则查找 x 会在 hole 处提前遇到空位而失败。用环形
     *          距离比较：`(hole - home) mod cap <= (next - home) mod cap`。
     */
    void EraseAt(size_type idx) {
        value_type* victim = SlotAt(idx);
        victim->~value_type();
        ClearBit(idx);
        --size_;

        const size_type mask = cap_ - 1;
        size_type hole = idx;
        size_type next = (hole + 1) & mask;
        while (Occupied(next)) {
            value_type* p = SlotAt(next);
            const size_type home = HomeIndex(p->first);
            if (((hole - home) & mask) <= ((next - home) & mask)) {
                ::new (static_cast<void*>(SlotAt(hole))) value_type(std::move(*p));
                p->~value_type();
                ClearBit(next);
                SetBit(hole);
                hole = next;
            }
            // 不 break：即使当前元素不能前移，也要继续看后续元素——回绕区段
            // （hole 之前、next 之后的元素）可能仍需要前移填补 hole。
            next = (next + 1) & mask;
        }
    }

    // ---- 扩容 ----

    void EnsureCapacityForInsert() {
        if (cap_ == 0) {
            RehashTo(kSlotsPerGroup);
            return;
        }
        if (size_ + 1 > limit_) {
            RehashTo(cap_ * 2);
        }
    }

    /// @brief 重新分配到 new_cap 槽并搬移全部元素（group/offset 全部重算）。
    void RehashTo(size_type new_cap) {
        SlotStorage* old_slots = slots_;
        std::uint16_t* old_masks = masks_;
        const size_type old_cap = cap_;
        const size_type old_groups = groups_;

        SlotStorage* new_slots = AllocSlots(new_cap);
        std::uint16_t* new_masks = AllocMasks(new_cap / kSlotsPerGroup);
        std::memset(new_masks, 0, sizeof(std::uint16_t) * (new_cap / kSlotsPerGroup));

        slots_ = new_slots;
        masks_ = new_masks;
        cap_ = new_cap;
        groups_ = new_cap / kSlotsPerGroup;
        size_ = 0;
        limit_ = ComputeLimit(new_cap);

        for (size_type g = 0; g < old_groups; ++g) {
            std::uint32_t m = old_masks[g];
            while (m != 0) {
                const unsigned b = fca_own_detail::Ctz16(m);
                value_type* src =
                    std::launder(reinterpret_cast<value_type*>(old_slots[(g << 4) + b].bytes));
                const ProbeResult r = Probe(src->first);
                const size_type idx = r.index;
                ::new (static_cast<void*>(SlotAt(idx))) value_type(std::move(*src));
                SetBit(idx);
                ++size_;
                src->~value_type();
                m &= m - 1;
            }
        }
        FreeSlots(old_slots, old_cap);
        FreeMasks(old_masks, old_groups);
    }

    // ---- 内存 ----

    [[nodiscard]] static SlotStorage* AllocSlots(size_type n) {
        return std::allocator<SlotStorage>{}.allocate(n);
    }
    static void FreeSlots(SlotStorage* p, size_type n) noexcept {
        if (p != nullptr) {
            std::allocator<SlotStorage>{}.deallocate(p, n);
        }
    }
    [[nodiscard]] static std::uint16_t* AllocMasks(size_type n) {
        return std::allocator<std::uint16_t>{}.allocate(n);
    }
    static void FreeMasks(std::uint16_t* p, size_type n) noexcept {
        if (p != nullptr) {
            std::allocator<std::uint16_t>{}.deallocate(p, n);
        }
    }

    void InitEmpty(size_type cap) {
        cap_ = cap;
        groups_ = cap / kSlotsPerGroup;
        slots_ = AllocSlots(cap);
        masks_ = AllocMasks(groups_);
        std::memset(masks_, 0, sizeof(std::uint16_t) * groups_);
        size_ = 0;
        limit_ = ComputeLimit(cap);
    }

    void ClearElements() noexcept {
        for (size_type g = 0; g < groups_; ++g) {
            std::uint32_t m = masks_[g];
            while (m != 0) {
                const unsigned b = fca_own_detail::Ctz16(m);
                SlotAt((g << 4) + b)->~value_type();
                m &= m - 1;
            }
            masks_[g] = 0;
        }
    }

    void Release() noexcept {
        ClearElements();
        FreeSlots(slots_, cap_);
        FreeMasks(masks_, groups_);
        slots_ = nullptr;
        masks_ = nullptr;
        cap_ = 0;
        groups_ = 0;
        size_ = 0;
        limit_ = 0;
    }

    SlotStorage* slots_ = nullptr;
    std::uint16_t* masks_ = nullptr;
    size_type cap_ = 0;
    size_type groups_ = 0;
    size_type size_ = 0;
    size_type limit_ = 0;
    float max_load_ = 0.8F;
    Hash hash_{};
    Eq eq_{};
};

/// @brief 编译期锚点：本后端不含 Boost 依赖（变异/验证脚本可检查）。
inline constexpr bool kFcaOwnIsBoostFree = true;

template <class K, class V, class Hash = std::hash<K>, class Eq = std::equal_to<K>>
void swap(fca_own_map<K, V, Hash, Eq>& a, fca_own_map<K, V, Hash, Eq>& b) noexcept {
    a.swap(b);
}

}  // namespace go2cpp::container
