/**
 * @file flat_map.hpp
 * @brief `flat_map<K, V>`：开放寻址哈希映射（SwissTable 简化版，零第三方依赖）。
 *
 * @details 设计对齐 absl `flat_hash_map` / folly `F14FastMap`（调研与取舍见
 *          `docs/research/container-industry.md` §2–§3）：
 *          - **ctrl 字节数组**：每个 slot 1 字节。`kEmpty=0x80`、`kDeleted=0xFE`、
 *            满槽存 **H2**（hash 高位 7 bit，值域 0..127）、尾部 16 字节 `kSentinel=0xFF`；
 *          - **16 slot 分组**：`Group::Match(h2)` 用 SSE2 `cmpeq_epi8 + movemask`
 *            一次筛 16 个候选（无 SSE2 时退化为标量循环，语义一致）；
 *          - **线性探测**：`pos(seq) = (h1 + seq) & mask`，`mask = slots-1` 且
 *            `slots` 为 2 的幂；每次前进 1 个槽，与 16 槽分组加载配合（同组 16 路
 *            一次筛完），去掉了三角数乘法的每轮开销；
 *          - **尾部哨兵**：group 读取最多到 `slots+15`，ctrl 数组长 `slots+16`，
 *            末尾 16 字节全 `kSentinel`，因此加载永远不越界、迭代器 `++` 永不越界；
 *          - **负载因子 ≤ 7/8**（absl 口径），超过即 2× 扩容；`kDeleted` 占比 > 1/8
 *            时同尺寸 rehash，避免墓碑累积拖慢探测。
 *
 * ## 迭代器（零开销）
 *
 * `iterator` 24 字节：`{ctrl_t* ctrl, value_type* slot, std::uint32_t mask}`，
 * `static_assert` 平凡可复制。`mask` 是当前 16 槽 group 的「满槽」位（SSE2 符号位
 * `movemask` 取反，empty/deleted/sentinel 均为负自动排除），`++` 只做 `blsr`；组耗尽
 * 才重载 16 字节并跳到下一个非空 group。`begin()` 用 group 模式；`find()/insert()`
 * 返回元素模式（`mask=0`，`++` 退化为逐字节扫描），避免为每次查找多做一次 SIMD 加载；
 * `end()` 的 ctrl 指向哨兵组。
 *
 * ## 与标准库/工业实现的差异（必须知道）
 *
 * | 维度 | absl `flat_hash_map` | 本实现 | 影响 |
 * |---|---|---|---|
 * | value_type | `pair<const K, V>` | `pair<K, V>` | 迭代器 `it->first` 可写；改 key 后必须 `rehash`，否则查找失效 |
 * | allocator | 支持 | 不支持（内部 `std::allocator`） | 无状态分配器场景够用 |
 * | 异常安全 | 强保证 | 基本保证（分配失败抛 `bad_alloc`，旧表不变） | 扩容先分配新表再搬移 |
 * | 并发 | 无（同 absl） | 无；**const find 可多线程并发**（不写 ctrl），写需外部同步 | 见 `container-arch.md` §2 所有权表 |
 * | 异构查找 | 支持 | 不支持 | 仅同型 `K` 查找 |
 *
 * ## 模块定位
 *
 * `container` 模块的哈希映射实现层：只依赖标准库与 `<emmintrin.h>`（x86-64）；
 * 上层是业务代码与 `tests/container/`；不依赖任何其他 go2cpp 模块，可单独 include。
 *
 * ## 阅读建议
 *
 * 先看 `FindSlot`（查找/插入共用的探测循环）→ `Rehash`（扩容搬移）→
 * `basic_iterator::operator++`（哨兵终止）。其余是转发壳。
 *
 * ## 边界与陷阱
 *
 * - `operator[]`/`try_emplace` 要求 `V` 可默认构造（与 std 一致）；
 * - `erase` 后其它元素的迭代器**不失效**（ctrl 只改被删槽），但被删迭代器失效；
 * - `rehash`/`reserve` 使全部迭代器失效；
 * - key 逻辑不可变：`it->first = x` 后必须 `rehash(0)` 才能被 `find` 找到；
 * - 构造不分配内存（`slot_count_=0`），首次 insert 才分配 16 槽。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace go2cpp::container {

namespace flat_map_detail {

/** @brief ctrl 字节：空槽。 */
inline constexpr signed char kEmpty = static_cast<signed char>(0x80);
/** @brief ctrl 字节：已删除（墓碑）。 */
inline constexpr signed char kDeleted = static_cast<signed char>(0xFE);
/** @brief ctrl 字节：尾部哨兵（迭代终止 + 越界保护）。 */
inline constexpr signed char kSentinel = static_cast<signed char>(0xFF);
/** @brief 分组宽度：SSE2 一次比较 16 字节。 */
inline constexpr std::size_t kWidth = 16;

/** @brief murmur3 finalizer：把任意 hash 混合到高低位都可用（H1/H2 同源）。 */
inline std::size_t Mix(std::size_t h) noexcept {
    h *= 0x9E3779B97F4A7C15ULL;
    h ^= h >> 32;
    return h;
}

/** @brief 取 H2：混合后 hash 的高 7 bit（值域 0..127，恒 ≥ 0）。 */
inline signed char H2Of(std::size_t mixed) noexcept {
    return static_cast<signed char>((mixed >> 57) & 0x7F);
}

/** @brief 返回 ctrl 分组中与 needle 相等的 16 位掩码。 */
inline std::uint32_t ByteMask(const signed char* ctrl, signed char needle) noexcept {
#if defined(__SSE2__)
    const __m128i group =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(ctrl));
    const __m128i key = _mm_set1_epi8(needle);
    return static_cast<std::uint32_t>(
        _mm_movemask_epi8(_mm_cmpeq_epi8(group, key)));
#else
    std::uint32_t mask = 0;
    for (std::size_t i = 0; i < kWidth; ++i) {
        if (ctrl[i] == needle) {
            mask |= (std::uint32_t{1} << i);
        }
    }
    return mask;
#endif
}

/** @brief 返回 ctrl 分组的「满槽」掩码：ctrl >= 0 的字节（排除 empty/deleted/sentinel）。 */
inline std::uint32_t FullMask(const signed char* ctrl) noexcept {
#if defined(__SSE2__)
    const __m128i group =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(ctrl));
    return static_cast<std::uint32_t>(~_mm_movemask_epi8(group)) & 0xFFFFU;
#else
    std::uint32_t mask = 0;
    for (std::size_t i = 0; i < kWidth; ++i) {
        if (ctrl[i] >= 0) {
            mask |= (std::uint32_t{1} << i);
        }
    }
    return mask;
#endif
}

/** @brief 一次 16B 加载同时给出「H2 匹配」与「空槽」掩码。 */
inline void MatchAndEmpty(const signed char* ctrl, signed char h2,
                          std::uint32_t* match,
                          std::uint32_t* empty) noexcept {
#if defined(__SSE2__)
    const __m128i group =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(ctrl));
    *match = static_cast<std::uint32_t>(_mm_movemask_epi8(
        _mm_cmpeq_epi8(group, _mm_set1_epi8(h2))));
    *empty = static_cast<std::uint32_t>(_mm_movemask_epi8(
        _mm_cmpeq_epi8(group, _mm_set1_epi8(static_cast<char>(kEmpty)))));
#else
    *match = ByteMask(ctrl, h2);
    *empty = ByteMask(ctrl, kEmpty);
#endif
}

/** @brief 掩码最低置位下标（调用方保证 mask != 0）。 */
inline std::size_t FirstBit(std::uint32_t mask) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    return static_cast<std::size_t>(__builtin_ctz(mask));
#else
    std::size_t i = 0;
    while ((mask & 1U) == 0) {
        mask >>= 1;
        ++i;
    }
    return i;
#endif
}

/** @brief 去掉最低置位并返回新掩码。 */
inline std::uint32_t ClearLowest(std::uint32_t mask) noexcept {
    return mask & (mask - 1U);
}

}  // namespace flat_map_detail

/**
 * @brief 开放寻址哈希映射：`O(1)` 摊还 insert/find/erase，连续 slot 数组遍历。
 *
 * @tparam K 键类型（需 `Hash` 可用、`Eq` 可判等）。
 * @tparam V 值类型（`operator[]` 要求可默认构造）。
 * @tparam Hash 哈希函数，默认 `std::hash<K>`。
 * @tparam Eq 相等判定，默认 `std::equal_to<K>`。
 */
template <typename K, typename V, typename Hash = std::hash<K>,
          typename Eq = std::equal_to<K>>
class flat_map {
 public:
    using key_type = K;
    using mapped_type = V;
    using value_type = std::pair<K, V>;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using hasher = Hash;
    using key_equal = Eq;
    using reference = value_type&;
    using const_reference = const value_type&;

 private:
    using ctrl_t = signed char;

    template <bool IsConst>
    class basic_iterator {
     public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = typename flat_map::value_type;
        using difference_type = std::ptrdiff_t;
        using pointer =
            typename std::conditional<IsConst, const value_type*, value_type*>::type;
        using reference =
            typename std::conditional<IsConst, const value_type&, value_type&>::type;

        basic_iterator() = default;

        template <bool OtherConst,
                  typename = typename std::enable_if<OtherConst && !IsConst>::type>
        // NOLINTNEXTLINE(google-explicit-constructor)：const 转换构造是有意的。
        basic_iterator(const basic_iterator<OtherConst>& other) noexcept
            : ctrl_(other.ctrl_),
              slot_(const_cast<value_type*>(other.slot_)),
              mask_(other.mask_) {}

        reference operator*() const {
            return mask_ != 0 ? slot_[flat_map_detail::FirstBit(mask_)]
                              : *slot_;
        }
        pointer operator->() const {
            return mask_ != 0 ? slot_ + flat_map_detail::FirstBit(mask_)
                              : slot_;
        }

        basic_iterator& operator++() noexcept {
            if (mask_ == 0) {
                // 元素模式（find/insert 返回）：逐字节扫描到下一个满槽/哨兵。
                do {
                    ++ctrl_;
                    ++slot_;
                } while (*ctrl_ < 0 && *ctrl_ != flat_map_detail::kSentinel);
                return *this;
            }
            mask_ = flat_map_detail::ClearLowest(mask_);
            if (mask_ == 0) {
                AdvanceGroup();
            }
            return *this;
        }

        basic_iterator operator++(int) noexcept {
            basic_iterator tmp = *this;
            ++(*this);
            return tmp;
        }

        bool operator==(const basic_iterator& other) const noexcept {
            return ElementCtrl() == other.ElementCtrl();
        }
        bool operator!=(const basic_iterator& other) const noexcept {
            return ElementCtrl() != other.ElementCtrl();
        }

     private:
        friend class flat_map;
        template <bool OtherConst>
        friend class basic_iterator;

        basic_iterator(ctrl_t* ctrl, pointer slot, std::uint32_t mask) noexcept
            : ctrl_(ctrl), slot_(slot), mask_(mask) {}

        /** @brief 当前元素在 ctrl 中的地址（erase 用）。 */
        ctrl_t* ElementCtrl() const noexcept {
            return mask_ != 0 ? ctrl_ + flat_map_detail::FirstBit(mask_) : ctrl_;
        }

        /** @brief 当前 group 耗尽：跳到下一个含满槽的 group，或停在哨兵组。 */
        void AdvanceGroup() noexcept {
            ctrl_t* group = ctrl_ + flat_map_detail::kWidth;
            pointer base = slot_ + flat_map_detail::kWidth;
            for (;;) {
                const std::uint32_t mask = flat_map_detail::FullMask(group);
                if (mask != 0) {
                    ctrl_ = group;
                    slot_ = base;
                    mask_ = mask;
                    return;
                }
                if (*group == flat_map_detail::kSentinel) {
                    ctrl_ = group;
                    slot_ = base;
                    mask_ = 0;
                    return;
                }
                group += flat_map_detail::kWidth;
                base += flat_map_detail::kWidth;
            }
        }

        ctrl_t* ctrl_ = nullptr;
        pointer slot_ = nullptr;
        std::uint32_t mask_ = 0;
    };

 public:
    using iterator = basic_iterator<false>;
    using const_iterator = basic_iterator<true>;

    /** @brief 空构造：不分配内存，首次 insert 分配 16 槽。 */
    flat_map() = default;

    /** @brief 预留 n 个元素的容量（会分配）。 */
    explicit flat_map(size_type n) { reserve(n); }

    /** @brief 列表构造：按插入序插入，重复 key 保留首个。 */
    flat_map(std::initializer_list<value_type> init) {
        reserve(init.size());
        for (const value_type& item : init) {
            InsertUnique(item, /*overwrite=*/false);
        }
    }

    ~flat_map() { DestroyAll(); }

    /** @brief 拷贝构造：深拷贝，容量按源 size 预留。 */
    flat_map(const flat_map& other) {
        reserve(other.size_);
        for (const value_type& item : other) {
            InsertUnique(item, /*overwrite=*/false);
        }
    }

    /** @brief 拷贝赋值：copy-and-swap。 */
    flat_map& operator=(const flat_map& other) {
        if (this != &other) {
            flat_map tmp(other);
            Swap(tmp);
        }
        return *this;
    }

    /** @brief 移动构造：窃取缓冲区，源变空。 */
    flat_map(flat_map&& other) noexcept { Swap(other); }

    /** @brief 移动赋值：释放自身后窃取。 */
    flat_map& operator=(flat_map&& other) noexcept {
        if (this != &other) {
            DestroyAll();
            Swap(other);
        }
        return *this;
    }

    iterator begin() noexcept { return MakeGroupIterator(FirstFull()); }
    const_iterator begin() const noexcept {
        return MakeGroupIterator(FirstFull());
    }
    const_iterator cbegin() const noexcept { return begin(); }
    iterator end() noexcept {
        ctrl_t* ctrl = EndCtrl();
        return ctrl == nullptr ? iterator()
                               : iterator(ctrl, slots_ + slot_count_, 0);
    }
    const_iterator end() const noexcept {
        const ctrl_t* ctrl = EndCtrl();
        return ctrl == nullptr
                   ? const_iterator()
                   : const_iterator(const_cast<ctrl_t*>(ctrl),
                                    slots_ + slot_count_, 0);
    }
    const_iterator cend() const noexcept { return end(); }

    bool empty() const noexcept { return size_ == 0; }
    size_type size() const noexcept { return size_; }
    size_type capacity() const noexcept { return max_load_; }
    float load_factor() const noexcept {
        return slot_count_ == 0
                   ? 0.0F
                   : static_cast<float>(size_) / static_cast<float>(slot_count_);
    }

    /** @brief 查 key；未找到返回 end()。零拷贝、不修改 ctrl（可并发只读）。 */
    iterator find(const K& key) noexcept {
        return MakeIterator(const_cast<ctrl_t*>(FindSlot(key)));
    }
    const_iterator find(const K& key) const noexcept {
        return MakeConstIterator(FindSlot(key));
    }
    bool contains(const K& key) const noexcept { return FindSlot(key) != nullptr; }
    size_type count(const K& key) const noexcept {
        return FindSlot(key) != nullptr ? 1U : 0U;
    }

    /** @brief 插入拷贝：key 已存在时返回 {旧迭代器, false}。 */
    std::pair<iterator, bool> insert(const value_type& value) {
        return InsertUnique(value, /*overwrite=*/false);
    }

    /** @brief 插入移动：key 已存在时不消费 value。 */
    std::pair<iterator, bool> insert(value_type&& value) {
        return InsertUnique(std::move(value), /*overwrite=*/false);
    }

    /** @brief 插入或覆盖：key 存在时赋值。 */
    template <typename M>
    std::pair<iterator, bool> insert_or_assign(const K& key, M&& value) {
        return InsertOrAssign(key, std::forward<M>(value));
    }

    /** @brief 原地构造：key 存在时不构造 value。 */
    template <typename... Args>
    std::pair<iterator, bool> try_emplace(K&& key, Args&&... args) {
        return TryEmplaceImpl(std::move(key), std::forward<Args>(args)...);
    }

    template <typename... Args>
    std::pair<iterator, bool> try_emplace(const K& key, Args&&... args) {
        return TryEmplaceImpl(key, std::forward<Args>(args)...);
    }

    /** @brief 下标访问：不存在则默认构造 V 并插入。 */
    V& operator[](const K& key) { return TryEmplaceImpl(key).first->second; }
    V& operator[](K&& key) {
        return TryEmplaceImpl(std::move(key)).first->second;
    }

    /** @brief 删除 key；返回删除个数（0/1）。 */
    size_type erase(const K& key) {
        ctrl_t* slot = const_cast<ctrl_t*>(FindSlot(key));
        if (slot == nullptr) {
            return 0;
        }
        EraseAt(slot);
        return 1;
    }

    /** @brief 删除迭代器指向元素；返回下一个迭代器。 */
    iterator erase(iterator pos) {
        if (pos == end()) {
            return pos;
        }
        iterator next = pos;
        ++next;
        EraseAt(pos.ElementCtrl());
        return next;
    }

    /** @brief 清空：析构全部元素、ctrl 重置为空，**保留**已分配缓冲区。 */
    void clear() noexcept {
        for (size_type i = 0; i < slot_count_; ++i) {
            if (ctrl_[i] >= 0) {
                slots_[i].~value_type();
            }
        }
        if (ctrl_ != nullptr) {
            std::memset(ctrl_, static_cast<unsigned char>(flat_map_detail::kEmpty),
                        slot_count_);
            std::memset(ctrl_ + slot_count_,
                        static_cast<unsigned char>(flat_map_detail::kSentinel),
                        flat_map_detail::kWidth);
        }
        size_ = 0;
        deleted_ = 0;
    }

    /** @brief 预留容量：保证 n 个元素不扩容。 */
    void reserve(size_type n) {
        if (n <= max_load_) {
            return;
        }
        size_type needed = 16;
        while (CapacityFor(needed) < n) {
            needed *= 2;
        }
        Rehash(needed);
    }

    /** @brief 强制 rehash 到至少 n 个 slot（n=0 表示按当前 size 重算）。 */
    void rehash(size_type n) {
        size_type needed = 16;
        if (n == 0) {
            while (CapacityFor(needed) < size_) {
                needed *= 2;
            }
        } else {
            while (needed < n) {
                needed *= 2;
            }
        }
        if (needed != slot_count_ || deleted_ != 0) {
            Rehash(needed);
        }
    }

    /** @brief 与另一表交换（容量、元素、哈希器）。 */
    void swap(flat_map& other) noexcept { Swap(other); }

    /** @brief 交换自由函数。 */
    friend void swap(flat_map& lhs, flat_map& rhs) noexcept { lhs.Swap(rhs); }

 private:
    /** @brief 给定 slot 数时可容纳的元素上限（7/8 负载）。 */
    static size_type CapacityFor(size_type slot_count) noexcept {
        return slot_count - slot_count / 8;
    }

    /** @brief 首个满槽 ctrl；空表返回哨兵首。 */
    ctrl_t* FirstFull() noexcept {
        if (ctrl_ == nullptr) {
            return nullptr;
        }
        ctrl_t* c = ctrl_;
        while (c < ctrl_ + slot_count_ && *c < 0) {
            ++c;
        }
        return c;
    }
    const ctrl_t* FirstFull() const noexcept {
        return const_cast<flat_map*>(this)->FirstFull();
    }

    /** @brief end() 的 ctrl：第一个哨兵。 */
    ctrl_t* EndCtrl() noexcept {
        return ctrl_ == nullptr ? nullptr : ctrl_ + slot_count_;
    }
    const ctrl_t* EndCtrl() const noexcept {
        return const_cast<flat_map*>(this)->EndCtrl();
    }

    iterator MakeIterator(ctrl_t* ctrl) noexcept {
        return ctrl == nullptr ? end()
                               : iterator(ctrl, slots_ + (ctrl - ctrl_), 0);
    }
    const_iterator MakeConstIterator(const ctrl_t* ctrl) const noexcept {
        return ctrl == nullptr ? end()
                               : const_iterator(const_cast<ctrl_t*>(ctrl),
                                                slots_ + (ctrl - ctrl_), 0);
    }
    iterator MakeGroupIterator(ctrl_t* ctrl) noexcept {
        if (ctrl == nullptr) {
            return end();
        }
        const size_type idx = static_cast<size_type>(ctrl - ctrl_);
        const size_type base = idx & ~(flat_map_detail::kWidth - 1);
        const std::uint32_t mask = flat_map_detail::FullMask(ctrl_ + base) >>
                                   (idx - base) << (idx - base);
        return iterator(ctrl_ + base, slots_ + base, mask);
    }
    const_iterator MakeGroupIterator(const ctrl_t* ctrl) const noexcept {
        if (ctrl == nullptr) {
            return end();
        }
        const size_type idx = static_cast<size_type>(ctrl - ctrl_);
        const size_type base = idx & ~(flat_map_detail::kWidth - 1);
        const std::uint32_t mask = flat_map_detail::FullMask(ctrl_ + base) >>
                                   (idx - base) << (idx - base);
        return const_iterator(const_cast<ctrl_t*>(ctrl_ + base), slots_ + base,
                              mask);
    }

    /** @brief 分配 slot_count 个槽 + 16 字节哨兵；全部置空。强异常保证。 */
    void Allocate(size_type slot_count) {
        ctrl_t* new_ctrl = new ctrl_t[slot_count + flat_map_detail::kWidth];
        value_type* new_slots = nullptr;
        try {
            new_slots = slot_alloc_.allocate(slot_count);
        } catch (...) {
            delete[] new_ctrl;
            throw;
        }
        ctrl_ = new_ctrl;
        slots_ = new_slots;
        slot_count_ = slot_count;
        max_load_ = CapacityFor(slot_count);
        size_ = 0;
        deleted_ = 0;
        std::memset(ctrl_, static_cast<unsigned char>(flat_map_detail::kEmpty),
                    slot_count);
        std::memset(ctrl_ + slot_count,
                    static_cast<unsigned char>(flat_map_detail::kSentinel),
                    flat_map_detail::kWidth);
    }

    /** @brief 释放缓冲区（不析构元素；调用方负责）。 */
    void Deallocate() noexcept {
        if (ctrl_ != nullptr) {
            delete[] ctrl_;
            ctrl_ = nullptr;
        }
        if (slots_ != nullptr) {
            slot_alloc_.deallocate(slots_, slot_count_);
            slots_ = nullptr;
        }
        slot_count_ = 0;
        max_load_ = 0;
        size_ = 0;
        deleted_ = 0;
    }

    void DestroyAll() noexcept {
        if (slots_ != nullptr) {
            for (size_type i = 0; i < slot_count_; ++i) {
                if (ctrl_[i] >= 0) {
                    slots_[i].~value_type();
                }
            }
        }
        Deallocate();
    }

    void Swap(flat_map& other) noexcept {
        std::swap(ctrl_, other.ctrl_);
        std::swap(slots_, other.slots_);
        std::swap(slot_count_, other.slot_count_);
        std::swap(size_, other.size_);
        std::swap(deleted_, other.deleted_);
        std::swap(max_load_, other.max_load_);
        std::swap(hash_, other.hash_);
        std::swap(eq_, other.eq_);
    }

    /** @brief 探针序列：线性探测（group 内 16 路，组间步进 1）。 */
    size_type ProbeSeq(size_type hash_low, size_type seq) const noexcept {
        return (hash_low + seq) & (slot_count_ - 1);
    }

    /**
     * @brief 查找 key 所在 ctrl；未找到返回 nullptr。
     *
     * @details 探测循环：每个 group 先匹配 H2（16 路），逐个候选比较 key；
     *          若 group 含 kEmpty 则终止（不存在的 key 必然在首个 empty 前）。
     *          kDeleted 不终止探测（墓碑）。
     */
    const ctrl_t* FindSlot(const K& key) const noexcept {
        if (size_ == 0) {
            return nullptr;
        }
        const size_type mixed = flat_map_detail::Mix(hash_(key));
        const signed char h2 = flat_map_detail::H2Of(mixed);
        size_type seq = 0;
        while (true) {
            const size_type pos = ProbeSeq(mixed, seq);
            std::uint32_t match = 0;
            std::uint32_t empty = 0;
            flat_map_detail::MatchAndEmpty(ctrl_ + pos, h2, &match, &empty);
            std::uint32_t bits = match;
            while (bits != 0) {
                const size_type idx = pos + flat_map_detail::FirstBit(bits);
                if (eq_(slots_[idx].first, key)) {
                    return ctrl_ + idx;
                }
                bits = flat_map_detail::ClearLowest(bits);
            }
            if (empty != 0) {
                return nullptr;
            }
            ++seq;
        }
    }

    /**
     * @brief 查找 key 的插入位置：命中返回 true 并写 *out；否则写首个墓碑/空槽。
     *
     * @param mixed 调用方已混合的 hash（避免重复哈希）。
     */
    bool FindSlotForInsert(const K& key, size_type mixed, signed char h2,
                           ctrl_t** out) noexcept {
        ctrl_t* first_deleted = nullptr;
        size_type seq = 0;
        while (true) {
            const size_type pos = ProbeSeq(mixed, seq);
            const ctrl_t* group = ctrl_ + pos;
            const std::uint32_t match = flat_map_detail::ByteMask(group, h2);
            const std::uint32_t empty =
                flat_map_detail::ByteMask(group, flat_map_detail::kEmpty);
            std::uint32_t bits = match;
            while (bits != 0) {
                const size_type idx = pos + flat_map_detail::FirstBit(bits);
                if (eq_(slots_[idx].first, key)) {
                    *out = ctrl_ + idx;
                    return true;
                }
                bits = flat_map_detail::ClearLowest(bits);
            }
            if (first_deleted == nullptr) {
                const std::uint32_t deleted =
                    flat_map_detail::ByteMask(group, flat_map_detail::kDeleted);
                if (deleted != 0) {
                    first_deleted = ctrl_ + pos + flat_map_detail::FirstBit(deleted);
                }
            }
            if (empty != 0) {
                const size_type idx = pos + flat_map_detail::FirstBit(empty);
                *out = first_deleted != nullptr ? first_deleted : ctrl_ + idx;
                return false;
            }
            ++seq;
        }
    }

    /** @brief 确保再插入 1 个元素前容量足够（必要时扩容或同尺寸 rehash）。 */
    void EnsureCapacityForOne() {
        if (slot_count_ == 0) {
            Allocate(16);
            return;
        }
        if (size_ + 1 > max_load_) {
            Rehash(slot_count_ * 2);
        } else if (deleted_ > slot_count_ / 8) {
            Rehash(slot_count_);
        }
    }

    /** @brief 插入/覆盖共用实现。 */
    template <typename T>
    std::pair<iterator, bool> InsertUnique(T&& value, bool overwrite) {
        EnsureCapacityForOne();
        const size_type mixed = flat_map_detail::Mix(hash_(value.first));
        const signed char h2 = flat_map_detail::H2Of(mixed);
        ctrl_t* target = nullptr;
        if (FindSlotForInsert(value.first, mixed, h2, &target)) {
            if (overwrite) {
                slots_[target - ctrl_].second = std::forward<T>(value).second;
            }
            return {MakeIterator(target), false};
        }
        new (slots_ + (target - ctrl_)) value_type(std::forward<T>(value));
        *target = h2;
        ++size_;
        return {MakeIterator(target), true};
    }

    template <typename T>
    std::pair<iterator, bool> InsertOrAssign(const K& key, T&& value) {
        EnsureCapacityForOne();
        const size_type mixed = flat_map_detail::Mix(hash_(key));
        const signed char h2 = flat_map_detail::H2Of(mixed);
        ctrl_t* target = nullptr;
        if (FindSlotForInsert(key, mixed, h2, &target)) {
            slots_[target - ctrl_].second = std::forward<T>(value);
            return {MakeIterator(target), false};
        }
        new (slots_ + (target - ctrl_)) value_type(key, std::forward<T>(value));
        *target = h2;
        ++size_;
        return {MakeIterator(target), true};
    }

    template <typename KeyArg, typename... Args>
    std::pair<iterator, bool> TryEmplaceImpl(KeyArg&& key, Args&&... args) {
        EnsureCapacityForOne();
        const size_type mixed = flat_map_detail::Mix(hash_(key));
        const signed char h2 = flat_map_detail::H2Of(mixed);
        ctrl_t* target = nullptr;
        if (FindSlotForInsert(key, mixed, h2, &target)) {
            return {MakeIterator(target), false};
        }
        new (slots_ + (target - ctrl_))
            value_type(std::piecewise_construct,
                       std::forward_as_tuple(std::forward<KeyArg>(key)),
                       std::forward_as_tuple(std::forward<Args>(args)...));
        *target = h2;
        ++size_;
        return {MakeIterator(target), true};
    }

    /** @brief 删除 ctrl 指向的槽：设墓碑、析构、size--。 */
    void EraseAt(ctrl_t* ctrl) noexcept {
        const size_type idx = static_cast<size_type>(ctrl - ctrl_);
        slots_[idx].~value_type();
        *ctrl = flat_map_detail::kDeleted;
        --size_;
        ++deleted_;
    }

    /**
     * @brief 扩容/重排：分配 new_count 个槽，按旧表顺序搬移（move）所有满槽元素。
     *
     * @details 先分配新缓冲区再搬移：分配失败时旧表保持不变。搬移只做 move 构造 +
     *          写 ctrl，除哈希一次外无额外拷贝。
     */
    void Rehash(size_type new_count) {
        ctrl_t* old_ctrl = ctrl_;
        value_type* old_slots = slots_;
        const size_type old_count = slot_count_;

        Allocate(new_count);
        for (size_type i = 0; i < old_count; ++i) {
            if (old_ctrl[i] < 0) {
                continue;
            }
            value_type* src = old_slots + i;
            const size_type mixed = flat_map_detail::Mix(hash_(src->first));
            const signed char h2 = flat_map_detail::H2Of(mixed);
            ctrl_t* target = nullptr;
            FindSlotForInsert(src->first, mixed, h2, &target);
            new (slots_ + (target - ctrl_)) value_type(std::move(*src));
            *target = h2;
            ++size_;
            src->~value_type();
        }
        if (old_ctrl != nullptr) {
            delete[] old_ctrl;
            slot_alloc_.deallocate(old_slots, old_count);
        }
    }

    ctrl_t* ctrl_ = nullptr;
    value_type* slots_ = nullptr;
    size_type slot_count_ = 0;
    size_type max_load_ = 0;
    size_type size_ = 0;
    size_type deleted_ = 0;
    std::allocator<value_type> slot_alloc_{};
    Hash hash_{};
    Eq eq_{};
};

}  // namespace go2cpp::container

// 统一入口 UnifiedMap 现为 `std::unordered_map` 的零包装别名（见 unified_map.hpp），
// 不依赖 Boost、也不依赖本文件的定义。文件末尾保留该 include 仅为源码兼容
// （历史调用点可能只 include flat_map.hpp 就使用 UnifiedMap），不改变 flat_map 实现。
#include "go2cpp/container/unified_map.hpp"
