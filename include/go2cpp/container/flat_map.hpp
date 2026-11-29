/**
 * @file flat_map.hpp
 * @brief `flat_map<K, V>`：开放寻址哈希映射（SwissTable 简化版，零第三方依赖）。
 *
 * @details 设计对齐 absl `flat_hash_map` / folly `F14FastMap` 的取舍，但布局按
 *          本机实测（`docs/reports/t3/module/container.md`「find 布局级重构」）做了
 *          **单访问交错**：
 *          - **交错槽 `Slot`**：`{ctrl(1 B), pad[7], value}`，`pair<int,int>` 时
 *            `sizeof(Slot)==16`，4 槽 / 64 B cache line。ctrl 与该槽 value **同一行**，
 *            一次随机行访问即可同时取回 tag 与值——这是本实现与 absl/Boost 的关键差异：
 *            它们的 ctrl 仍是独立数组，find 需两次串行随机访存；本机裸数组实测
 *            「1 次随机读 0.53–0.90 ns vs 2 次独立随机读 12.9–14.0 ns（14×）」，故
 *            **减少访问次数优先于 16 路 SIMD 组匹配**（二者不可兼得）。
 *          - **按槽线性探测**：`pos(seq) = (h1 + seq) & mask`，`mask = slots-1`（2 的幂）。
 *            每步只读 1 字节 ctrl；`ctrl == h2` 才比较 key（同 cache line），
 *            `ctrl == kEmpty` 即终止（不存在的 key 必在首个 empty 前）；`kDeleted`
 *            不终止（墓碑）。相邻 4 槽同行，命中平均 1–3 步 → 约 1 次行访问。
 *          - **ctrl 取值**：`kEmpty=0x80`、`kDeleted=0xFE`、`kSentinel=0xFF`、
 *            满槽存 **H2**（hash 高位 7 bit，值域 0..127，恒 ≥ 0），三者均为负值，
 *            故 `ctrl >= 0` 即「满槽」。
 *          - **尾部哨兵**：槽数组实际分配 `slot_count + 4`，末尾 4 槽 ctrl 置
 *            `kSentinel`；`end()` 指向 `slots + slot_count`，迭代 `++` 永不越界。
 *          - **负载因子 ≤ 7/8**（absl 口径），超过即 2× 扩容；`kDeleted` 占比 > 1/8
 *            时同尺寸 rehash，避免墓碑累积拖慢探测。
 *
 * ## 迭代器（16 B，零额外分配）
 *
 * `iterator` = `{Slot* slot, Slot* end}` 两个指针（`static_assert` 平凡可复制）。
 * `++` 先前进一槽、再跳过 `ctrl < 0` 的槽，停在下一个满槽或 `end`。逐槽扫描而非
 * 16 槽组掩码：交错布局下 ctrl 不再连续，组掩码需 16 次分散加载，实测不划算；
 * 1 M 档 iterate 仍需 < 1.1× std（见报告）。
 *
 * ## 与标准库/工业实现的差异（必须知道）
 *
 * | 维度 | absl `flat_hash_map` | 本实现 | 影响 |
 * |---|---|---|---|
 * | 布局 | ctrl 数组 + slot 数组分离 | **ctrl 与 value 同槽交错** | find 少一次随机访存；槽占用 8+sizeof(V) 字节 |
 * | 组匹配 | 16 路 SSE2 | 按槽标量（4 槽/行） | 指令更多，但小表仍 ≤1.1×（实测） |
 * | value_type | `pair<const K, V>` | `pair<K, V>` | 迭代器 `it->first` 可写；改 key 后必须 `rehash`，否则查找失效 |
 * | allocator | 支持 | 不支持（内部 `std::allocator`） | 无状态分配器场景够用 |
 * | 异常安全 | 强保证 | 基本保证（分配失败抛 `bad_alloc`，旧表不变） | 扩容先分配新表再搬移 |
 * | 并发 | 无（同 absl） | 无；**const find 可多线程并发**（不写 ctrl），写需外部同步 | 见 `container-arch.md` §2 所有权表 |
 * | 异构查找 | 支持 | 不支持 | 仅同型 `K` 查找 |
 *
 * ## 模块定位
 *
 * `container` 模块的哈希映射实现层：只依赖标准库（无 intrinsic、无第三方）；
 * 上层是业务代码与 `tests/container/`；不依赖任何其他 go2cpp 模块，可单独 include。
 *
 * ## 阅读建议
 *
 * 先看 `FindSlot`（查找/插入共用的探测循环）→ `Rehash`（扩容搬移）→
 * `basic_iterator::operator++`（跳过空槽/终止）。其余是转发壳。
 *
 * ## 边界与陷阱
 *
 * - `operator[]`/`try_emplace` 要求 `V` 可默认构造（与 std 一致）；
 * - `erase` 后其它元素的迭代器**不失效**（ctrl 只改被删槽），但被删迭代器失效；
 * - `rehash`/`reserve` 使全部迭代器失效；
 * - key 逻辑不可变：`it->first = x` 后必须 `rehash(0)` 才能被 `find` 找到；
 * - 构造不分配内存（`slot_count_=0`），首次 insert 才分配 16 槽；
 * - 槽大小 = `8 + sizeof(value_type)` 向上对齐；value 对齐 > 8 时 ctrl 与 value
 *   可能跨行（如 `long double`），普通键值类型（≤8 B 对齐）必同行。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>

namespace go2cpp::container {

namespace flat_map_detail {

/** @brief ctrl 字节：空槽。 */
inline constexpr signed char kEmpty = static_cast<signed char>(0x80);
/** @brief ctrl 字节：已删除（墓碑）。 */
inline constexpr signed char kDeleted = static_cast<signed char>(0xFE);
/** @brief ctrl 字节：尾部哨兵（迭代终止 + 越界保护）。 */
inline constexpr signed char kSentinel = static_cast<signed char>(0xFF);

/** @brief murmur3 finalizer 简化版：把任意 hash 混合到高低位都可用（H1/H2 同源）。 */
inline std::size_t Mix(std::size_t h) noexcept {
    h *= 0x9E3779B97F4A7C15ULL;
    h ^= h >> 32;
    return h;
}

/** @brief 取 H2：混合后 hash 的高 7 bit（值域 0..127，恒 ≥ 0）。 */
inline signed char H2Of(std::size_t mixed) noexcept {
    return static_cast<signed char>((mixed >> 57) & 0x7F);
}

}  // namespace flat_map_detail

/**
 * @brief 开放寻址哈希映射：`O(1)` 摊还 insert/find/erase，连续槽数组遍历。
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

    /**
     * @brief 交错槽：ctrl 与 value 相邻（同一 cache line）。
     *
     * `pair<int,int>` 时 `sizeof(Slot)==16`：ctrl@0、value@8，4 槽 / 64 B 行。
     * `pad[7]` 保证 value 至少从偏移 8 开始（对齐 ≥8 的类型由编译器继续填充）。
     * 槽数组只构造 `value` 子对象（placement new），`ctrl` 直接写字节；
     * `Slot` 本身从不整体构造/析构。
     */
    struct Slot {
        ctrl_t ctrl;
        std::uint8_t pad[7];
        value_type value;
    };

    /** @brief 尾部哨兵槽数（`end()` 目标 + 探测越界余量）。 */
    static constexpr size_type kTrailSlots = 4;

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
                  typename = typename std::enable_if<IsConst && !OtherConst>::type>
        // NOLINTNEXTLINE(google-explicit-constructor)：const 转换构造是有意的。
        basic_iterator(const basic_iterator<OtherConst>& other) noexcept
            : slot_(const_cast<Slot*>(other.slot_)),
              end_(const_cast<Slot*>(other.end_)) {}

        reference operator*() const { return slot_->value; }
        pointer operator->() const { return &slot_->value; }

        basic_iterator& operator++() noexcept {
            ++slot_;
            SkipEmpty();
            return *this;
        }

        basic_iterator operator++(int) noexcept {
            basic_iterator tmp = *this;
            ++(*this);
            return tmp;
        }

        bool operator==(const basic_iterator& other) const noexcept {
            return slot_ == other.slot_;
        }
        bool operator!=(const basic_iterator& other) const noexcept {
            return slot_ != other.slot_;
        }

     private:
        friend class flat_map;
        template <bool OtherConst>
        friend class basic_iterator;

        basic_iterator(Slot* slot, Slot* end) noexcept : slot_(slot), end_(end) {}

        /** @brief 跳过 ctrl < 0 的槽（empty/deleted/sentinel），停在满槽或 end_。 */
        void SkipEmpty() noexcept {
            while (slot_ != end_ && slot_->ctrl < 0) {
                ++slot_;
            }
        }

        Slot* slot_ = nullptr;
        Slot* end_ = nullptr;
    };

 public:
    using iterator = basic_iterator<false>;
    using const_iterator = basic_iterator<true>;

    static_assert(sizeof(iterator) == 2 * sizeof(void*),
                  "flat_map::iterator 必须保持两个指针（64 位下 16 B）");
    static_assert(std::is_trivially_copyable<iterator>::value,
                  "flat_map::iterator 必须平凡可复制");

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

    iterator begin() noexcept { return iterator(FirstFull(), EndSlot()); }
    const_iterator begin() const noexcept {
        return const_iterator(FirstFull(), EndSlot());
    }
    const_iterator cbegin() const noexcept { return begin(); }
    iterator end() noexcept { return iterator(EndSlot(), EndSlot()); }
    const_iterator end() const noexcept {
        return const_iterator(EndSlot(), EndSlot());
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
        return MakeIterator(const_cast<Slot*>(FindSlot(key)));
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
        Slot* slot = const_cast<Slot*>(FindSlot(key));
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
        EraseAt(pos.slot_);
        return next;
    }

    /** @brief 清空：析构全部元素、ctrl 重置为空，**保留**已分配缓冲区。 */
    void clear() noexcept {
        for (size_type i = 0; i < slot_count_; ++i) {
            if (slots_[i].ctrl >= 0) {
                slots_[i].value.~value_type();
            }
        }
        if (slots_ != nullptr) {
            for (size_type i = 0; i < slot_count_; ++i) {
                slots_[i].ctrl = flat_map_detail::kEmpty;
            }
            for (size_type i = 0; i < kTrailSlots; ++i) {
                slots_[slot_count_ + i].ctrl = flat_map_detail::kSentinel;
            }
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

    /** @brief 与另一表交换（缓冲区、元素、哈希器）。 */
    void swap(flat_map& other) noexcept { Swap(other); }

    /** @brief 交换自由函数。 */
    friend void swap(flat_map& lhs, flat_map& rhs) noexcept { lhs.Swap(rhs); }

 private:
    /** @brief 给定 slot 数时可容纳的元素上限（7/8 负载）。 */
    static size_type CapacityFor(size_type slot_count) noexcept {
        return slot_count - slot_count / 8;
    }

    /** @brief 首个满槽；空表返回 nullptr。 */
    Slot* FirstFull() const noexcept {
        if (slots_ == nullptr) {
            return nullptr;
        }
        Slot* s = slots_;
        Slot* e = slots_ + slot_count_;
        while (s != e && s->ctrl < 0) {
            ++s;
        }
        return s;
    }

    /** @brief end() 所在槽：首个哨兵槽。 */
    Slot* EndSlot() const noexcept {
        return slots_ == nullptr ? nullptr : slots_ + slot_count_;
    }

    iterator MakeIterator(Slot* slot) noexcept {
        return slot == nullptr ? end() : iterator(slot, EndSlot());
    }
    const_iterator MakeConstIterator(const Slot* slot) const noexcept {
        return slot == nullptr ? end()
                               : const_iterator(const_cast<Slot*>(slot), EndSlot());
    }

    /**
     * @brief 分配 slot_count 个槽 + kTrailSlots 个哨兵槽；ctrl 初始化，value 不构造。
     *
     * @details 先分配后写成员：分配失败时旧表保持不变（基本异常保证）。
     */
    void Allocate(size_type slot_count) {
        Slot* new_slots = slot_alloc_.allocate(slot_count + kTrailSlots);
        for (size_type i = 0; i < slot_count; ++i) {
            new_slots[i].ctrl = flat_map_detail::kEmpty;
        }
        for (size_type i = 0; i < kTrailSlots; ++i) {
            new_slots[slot_count + i].ctrl = flat_map_detail::kSentinel;
        }
        slots_ = new_slots;
        slot_count_ = slot_count;
        max_load_ = CapacityFor(slot_count);
        size_ = 0;
        deleted_ = 0;
    }

    /** @brief 释放缓冲区（不析构元素；调用方负责）。 */
    void Deallocate() noexcept {
        if (slots_ != nullptr) {
            slot_alloc_.deallocate(slots_, slot_count_ + kTrailSlots);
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
                if (slots_[i].ctrl >= 0) {
                    slots_[i].value.~value_type();
                }
            }
        }
        Deallocate();
    }

    void Swap(flat_map& other) noexcept {
        std::swap(slots_, other.slots_);
        std::swap(slot_count_, other.slot_count_);
        std::swap(size_, other.size_);
        std::swap(deleted_, other.deleted_);
        std::swap(max_load_, other.max_load_);
        std::swap(hash_, other.hash_);
        std::swap(eq_, other.eq_);
    }

    /**
     * @brief 查找 key 所在槽；未找到返回 nullptr。
     *
     * @details 按槽线性探测：每步 1 字节 ctrl 加载。`ctrl == h2` 时比较 key——
     *          value 与 ctrl 同槽（同一 cache line），命中路径只有 1 次行访问；
     *          `kEmpty` 终止；`kDeleted` 继续（墓碑）。尾哨兵保证不越界。
     */
    const Slot* FindSlot(const K& key) const noexcept {
        if (size_ == 0) {
            return nullptr;
        }
        const size_type mixed = flat_map_detail::Mix(hash_(key));
        const ctrl_t h2 = flat_map_detail::H2Of(mixed);
        const size_type mask = slot_count_ - 1;
        size_type pos = mixed & mask;
        for (;;) {
            const Slot* slot = slots_ + pos;
            const ctrl_t c = slot->ctrl;
            if (c == h2 && eq_(slot->value.first, key)) {
                return slot;
            }
            if (c == flat_map_detail::kEmpty) {
                return nullptr;
            }
            pos = (pos + 1) & mask;
        }
    }

    /**
     * @brief 查找 key 的插入位置：命中返回 true 并写 *out；否则写首个墓碑/空槽。
     *
     * @param mixed 调用方已混合的 hash（避免重复哈希）。
     */
    bool FindSlotForInsert(const K& key, size_type mixed, ctrl_t h2,
                           Slot** out) noexcept {
        Slot* first_deleted = nullptr;
        const size_type mask = slot_count_ - 1;
        size_type pos = mixed & mask;
        for (;;) {
            Slot* slot = slots_ + pos;
            const ctrl_t c = slot->ctrl;
            if (c == h2 && eq_(slot->value.first, key)) {
                *out = slot;
                return true;
            }
            if (c == flat_map_detail::kDeleted && first_deleted == nullptr) {
                first_deleted = slot;
            }
            if (c == flat_map_detail::kEmpty) {
                *out = first_deleted != nullptr ? first_deleted : slot;
                return false;
            }
            pos = (pos + 1) & mask;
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
        const ctrl_t h2 = flat_map_detail::H2Of(mixed);
        Slot* target = nullptr;
        if (FindSlotForInsert(value.first, mixed, h2, &target)) {
            if (overwrite) {
                target->value.second = std::forward<T>(value).second;
            }
            return {MakeIterator(target), false};
        }
        new (&target->value) value_type(std::forward<T>(value));
        target->ctrl = h2;
        ++size_;
        return {MakeIterator(target), true};
    }

    template <typename T>
    std::pair<iterator, bool> InsertOrAssign(const K& key, T&& value) {
        EnsureCapacityForOne();
        const size_type mixed = flat_map_detail::Mix(hash_(key));
        const ctrl_t h2 = flat_map_detail::H2Of(mixed);
        Slot* target = nullptr;
        if (FindSlotForInsert(key, mixed, h2, &target)) {
            target->value.second = std::forward<T>(value);
            return {MakeIterator(target), false};
        }
        new (&target->value) value_type(key, std::forward<T>(value));
        target->ctrl = h2;
        ++size_;
        return {MakeIterator(target), true};
    }

    template <typename KeyArg, typename... Args>
    std::pair<iterator, bool> TryEmplaceImpl(KeyArg&& key, Args&&... args) {
        EnsureCapacityForOne();
        const size_type mixed = flat_map_detail::Mix(hash_(key));
        const ctrl_t h2 = flat_map_detail::H2Of(mixed);
        Slot* target = nullptr;
        if (FindSlotForInsert(key, mixed, h2, &target)) {
            return {MakeIterator(target), false};
        }
        new (&target->value)
            value_type(std::piecewise_construct,
                       std::forward_as_tuple(std::forward<KeyArg>(key)),
                       std::forward_as_tuple(std::forward<Args>(args)...));
        target->ctrl = h2;
        ++size_;
        return {MakeIterator(target), true};
    }

    /** @brief 删除槽：析构 value、设墓碑、size--。 */
    void EraseAt(Slot* slot) noexcept {
        slot->value.~value_type();
        slot->ctrl = flat_map_detail::kDeleted;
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
        Slot* old_slots = slots_;
        const size_type old_count = slot_count_;

        Allocate(new_count);
        for (size_type i = 0; i < old_count; ++i) {
            if (old_slots[i].ctrl < 0) {
                continue;
            }
            value_type* src = &old_slots[i].value;
            const size_type mixed = flat_map_detail::Mix(hash_(src->first));
            const ctrl_t h2 = flat_map_detail::H2Of(mixed);
            Slot* target = nullptr;
            FindSlotForInsert(src->first, mixed, h2, &target);
            new (&target->value) value_type(std::move(*src));
            target->ctrl = h2;
            ++size_;
            src->~value_type();
        }
        if (old_slots != nullptr) {
            slot_alloc_.deallocate(old_slots, old_count + kTrailSlots);
        }
    }

    Slot* slots_ = nullptr;
    size_type slot_count_ = 0;
    size_type max_load_ = 0;
    size_type size_ = 0;
    size_type deleted_ = 0;
    std::allocator<Slot> slot_alloc_{};
    Hash hash_{};
    Eq eq_{};
};

}  // namespace go2cpp::container
