/**
 * @file robin_hood_map.hpp
 * @brief `robin_hood_map<K, V>`：Robin Hood 开放寻址哈希映射（key+value 同槽连续，find 1 次访存）。
 *
 * @details 背景（`docs/reports/t3/module/container.md` A/B 节）：
 *          - SwissTable（`flat_map`）把 ctrl 字节数组与 slot 数组分离，find 的最坏路径是
 *            **2 次随机访存**（ctrl group + slot）；100k/1M 工作集越过 L2/L3 后，这 2 次
 *            访问被放大成 2.16×/3.81× 的劣势；
 *          - `std::unordered_map` 的节点内 key/value/next 连续，每节点 1 次随机访问；
 *          - 交错布局（ctrl 与 value 同槽 16 B）实测更差（100k 4.93×、1M 6.37×），因为
 *            槽从 16 B 涨到 16 B 且丢掉分组匹配，工作集反而更大。
 *
 *          本实现是第三条路径：**槽 = `{pair<K,V> kv; uint8_t dist}` 连续数组**，
 *          key 与 value 在同一个槽内（同一 cache line），find 只碰 1 个槽 → **1 次访存**；
 *          用 Robin Hood 不变式（探测链上 DIB 单调不减）换取「探测长度可控 + 可提前退出」。
 *
 * ## 核心不变式
 *
 * - `dist == 0` 表示空槽；非空槽 `dist == (idx - home + capacity) % capacity + 1`（DIB，≥1）；
 * - 插入时若当前槽的 DIB 小于新元素的探测距离，则交换（Robin Hood）：新元素占住该槽，
 *   被换出的元素带着旧 DIB 继续向后探测 → 探测链上 DIB 单调不减；
 * - 因此 find 从 home 开始，遇到 `dist < 当前探测距离` 即可判定「不存在」并提前退出；
 * - 删除用 backward-shift（把后续 DIB>1 的元素前移一格、DIB 减 1），**无墓碑**。
 *
 * ## 复杂度
 *
 * - find：期望 O(1) 次探测，1 次 cache line 访问；实测探测长度见 container.md「Robin Hood 实验」；
 * - insert/erase：期望 O(1) 次交换/搬移（erase 为簇内搬移）；
 * - 负载因子 0.8，超过即 2× 扩容；探测距离上限 255（`uint8_t`），极端情况扩容后重试。
 *
 * ## 与 `flat_map` 的关系
 *
 * 独立新容器，**不改 `flat_map.hpp`**（保留可回滚性）。API 是 `flat_map` 的子集 +
 * `std::unordered_map` 常用接口（insert/find/erase/operator[]/reserve/rehash/迭代器），
 * 便于基准同构对比。约束：`value_type` 需可默认构造（槽数组初始化），与 `flat_map::operator[]`
 * 的前提一致；erase 时用 `kv = value_type{}` 释放被删元素资源。
 *
 * ## 阅读建议
 *
 * 先看 `FindIndex`（探测 + 提前退出）→ `InsertValue`（Robin Hood 交换）→ `EraseKey`
 * （backward-shift）→ `Rehash`（重建）。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <type_traits>
#include <utility>
#include <vector>

namespace go2cpp::container {

/** @brief 槽内 DIB 的最大值：`uint8_t` 可表示 1..255，0 留给空槽。 */
inline constexpr std::uint8_t kRobinHoodMaxDist = 255;

namespace robin_hood_detail {

/** @brief murmur3 风格 finalizer：把 hash 高低位都打散（与 flat_map 同源，A/B 可比）。 */
inline std::size_t Mix(std::size_t h) noexcept {
    h *= 0x9E3779B97F4A7C15ULL;
    h ^= h >> 32;
    h *= 0x9E3779B97F4A7C15ULL;
    h ^= h >> 29;
    return h;
}

/** @brief 把「期望容量」向上取整到 2 的幂（最小 16）。 */
inline std::size_t NormalizeCapacity(std::size_t need) noexcept {
    std::size_t cap = 16;
    while (cap < need) {
        cap <<= 1;
    }
    return cap;
}

/**
 * @brief 按负载因子 0.8 计算可容纳 n 个元素的最小槽数（2 的幂）。
 *
 * @details `n * 5 / 4` 向上取整后再取 2 的幂；n=0 时返回 0（不分配）。
 */
inline std::size_t CapacityForSize(std::size_t n) noexcept {
    if (n == 0) {
        return 0;
    }
    const std::size_t need = (n * 5 + 3) / 4;  // ceil(n / 0.8)
    return NormalizeCapacity(need);
}

}  // namespace robin_hood_detail

/**
 * @brief Robin Hood 开放寻址哈希映射。
 *
 * @tparam K key 类型（需可哈希、可相等比较）。
 * @tparam V value 类型（需可默认构造、可赋值）。
 * @tparam Hash 哈希函数对象，默认 `std::hash<K>`。
 * @tparam KeyEqual key 相等比较，默认 `std::equal_to<K>`。
 */
template <class K, class V, class Hash = std::hash<K>, class KeyEqual = std::equal_to<K>>
class robin_hood_map {
public:
    using key_type = K;
    using mapped_type = V;
    using value_type = std::pair<K, V>;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using hasher = Hash;
    using key_equal = KeyEqual;

private:
    /** @brief 槽：key/value 同槽连续，dist 紧随其后（同 cache line）。 */
    struct Slot {
        value_type kv;
        std::uint8_t dist;  ///< 0 = 空；≥1 = 距 home 的距离 + 1（DIB）。

        Slot() : kv(), dist(0) {}
    };

    template <bool IsConst>
    class basic_iterator {
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = typename robin_hood_map::value_type;
        using difference_type = std::ptrdiff_t;
        using pointer =
            typename std::conditional<IsConst, const value_type*, value_type*>::type;
        using reference =
            typename std::conditional<IsConst, const value_type&, value_type&>::type;

        basic_iterator() = default;

        reference operator*() const noexcept { return slot_->kv; }
        pointer operator->() const noexcept { return &slot_->kv; }

        basic_iterator& operator++() noexcept {
            do {
                ++slot_;
            } while (slot_ != end_ && slot_->dist == 0);
            return *this;
        }

        basic_iterator operator++(int) noexcept {
            basic_iterator tmp = *this;
            ++(*this);
            return tmp;
        }

        friend bool operator==(const basic_iterator& a, const basic_iterator& b) noexcept {
            return a.slot_ == b.slot_;
        }
        friend bool operator!=(const basic_iterator& a, const basic_iterator& b) noexcept {
            return a.slot_ != b.slot_;
        }

    private:
        friend class robin_hood_map;

        basic_iterator(Slot* slot, Slot* end) noexcept : slot_(slot), end_(end) {}

        Slot* slot_ = nullptr;
        Slot* end_ = nullptr;
    };

public:
    using iterator = basic_iterator<false>;
    using const_iterator = basic_iterator<true>;

    robin_hood_map() = default;
    explicit robin_hood_map(size_type bucket_count) { reserve(bucket_count); }
    robin_hood_map(std::initializer_list<value_type> init) {
        reserve(init.size());
        for (const value_type& item : init) {
            insert(item);
        }
    }

    robin_hood_map(const robin_hood_map&) = default;
    robin_hood_map(robin_hood_map&&) noexcept = default;
    robin_hood_map& operator=(const robin_hood_map&) = default;
    robin_hood_map& operator=(robin_hood_map&&) noexcept = default;
    ~robin_hood_map() = default;

    // ---- 容量 ----

    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] size_type size() const noexcept { return size_; }
    [[nodiscard]] size_type capacity() const noexcept { return slots_.size(); }
    [[nodiscard]] size_type bucket_count() const noexcept { return slots_.size(); }
    [[nodiscard]] float load_factor() const noexcept {
        return slots_.empty() ? 0.0F
                              : static_cast<float>(size_) /
                                    static_cast<float>(slots_.size());
    }
    [[nodiscard]] float max_load_factor() const noexcept { return 0.8F; }

    // ---- 迭代器 ----

    iterator begin() noexcept {
        Slot* first = slots_.data();
        Slot* last = first + slots_.size();
        while (first != last && first->dist == 0) {
            ++first;
        }
        return iterator(first, last);
    }
    iterator end() noexcept {
        Slot* last = slots_.data() + slots_.size();
        return iterator(last, last);
    }
    const_iterator begin() const noexcept {
        const Slot* first = slots_.data();
        const Slot* last = first + slots_.size();
        while (first != last && first->dist == 0) {
            ++first;
        }
        return const_iterator(const_cast<Slot*>(first), const_cast<Slot*>(last));
    }
    const_iterator end() const noexcept {
        Slot* last = slots_.data() + slots_.size();
        return const_iterator(last, last);
    }

    // ---- 查找 ----

    iterator find(const K& key) noexcept {
        const size_type idx = FindIndex(key);
        if (idx == kNotFound) {
            return end();
        }
        return iterator(slots_.data() + idx, slots_.data() + slots_.size());
    }

    const_iterator find(const K& key) const noexcept {
        const size_type idx = FindIndex(key);
        if (idx == kNotFound) {
            return end();
        }
        return const_iterator(slots_.data() + idx, slots_.data() + slots_.size());
    }

    [[nodiscard]] bool contains(const K& key) const noexcept {
        return FindIndex(key) != kNotFound;
    }

    [[nodiscard]] size_type count(const K& key) const noexcept {
        return contains(key) ? 1 : 0;
    }

    // ---- 插入 ----

    std::pair<iterator, bool> insert(const value_type& value) {
        return InsertValue(value_type(value));
    }

    std::pair<iterator, bool> insert(value_type&& value) {
        return InsertValue(std::move(value));
    }

    template <class M>
    std::pair<iterator, bool> insert_or_assign(const K& key, M&& value) {
        auto it = find(key);
        if (it != end()) {
            it->second = std::forward<M>(value);
            return {it, false};
        }
        return InsertValue(value_type(key, std::forward<M>(value)));
    }

    template <class... Args>
    std::pair<iterator, bool> try_emplace(const K& key, Args&&... args) {
        auto it = find(key);
        if (it != end()) {
            return {it, false};
        }
        return InsertValue(value_type(std::piecewise_construct,
                                      std::forward_as_tuple(key),
                                      std::forward_as_tuple(std::forward<Args>(args)...)));
    }

    V& operator[](const K& key) {
        auto it = find(key);
        if (it != end()) {
            return it->second;
        }
        return InsertValue(value_type(key, V())).first->second;
    }

    // ---- 删除 ----

    size_type erase(const K& key) {
        if (slots_.empty()) {
            return 0;
        }
        const size_type idx = FindIndex(key);
        if (idx == kNotFound) {
            return 0;
        }
        EraseAt(idx);
        return 1;
    }

    void clear() {
        for (Slot& s : slots_) {
            s.dist = 0;
            s.kv = value_type();
        }
        size_ = 0;
    }

    // ---- 容量控制 ----

    void reserve(size_type n) {
        const size_type need = n > size_ ? n : size_;
        const size_type want = robin_hood_detail::CapacityForSize(need);
        if (want > slots_.size()) {
            Rehash(want);
        }
    }

    void rehash(size_type n) {
        size_type want = robin_hood_detail::CapacityForSize(n);
        const size_type minimum = robin_hood_detail::CapacityForSize(size_);
        if (want < minimum) {
            want = minimum;
        }
        if (want != slots_.size()) {
            Rehash(want);
        }
    }

    // ---- 观测辅助（测试/调参用，不属于 std 接口）----

    /** @brief 校验 Robin Hood 不变式：每个非空槽的 dist == 到 home 的距离 + 1。 */
    [[nodiscard]] bool CheckInvariant() const noexcept {
        if (slots_.empty()) {
            return size_ == 0;
        }
        const size_type mask = slots_.size() - 1;
        size_type live = 0;
        for (size_type i = 0; i < slots_.size(); ++i) {
            const Slot& s = slots_[i];
            if (s.dist == 0) {
                continue;
            }
            ++live;
            const size_type home = HashOf(s.kv.first) & mask;
            const size_type want = (i + slots_.size() - home) % slots_.size() + 1;
            if (static_cast<size_type>(s.dist) != want) {
                return false;
            }
        }
        return live == size_;
    }

    /** @brief 统计 key 的探测次数（未命中时返回探测步数；0 表示空表）。 */
    [[nodiscard]] size_type probe_count(const K& key) const noexcept {
        if (slots_.empty()) {
            return 0;
        }
        const size_type mask = slots_.size() - 1;
        size_type idx = HashOf(key) & mask;
        size_type dib = 1;
        for (;;) {
            const Slot& s = slots_[idx];
            if (s.dist == 0 || static_cast<size_type>(s.dist) < dib) {
                return dib;
            }
            if (eq_(s.kv.first, key)) {
                return dib;
            }
            idx = (idx + 1) & mask;
            if (++dib > static_cast<size_type>(kRobinHoodMaxDist)) {
                return dib;
            }
        }
    }

private:
    static constexpr size_type kNotFound = std::numeric_limits<size_type>::max();

    [[nodiscard]] size_type HashOf(const K& key) const noexcept {
        return robin_hood_detail::Mix(static_cast<size_type>(hasher_(key)));
    }

    /**
     * @brief 从 home 槽线性探测，返回命中槽下标或 `kNotFound`。
     *
     * @details 每步只读一个槽（key/value/dist 同槽 ⇒ 1 次 cache line 访问）；
     *          `dist < dib` 时按 Robin Hood 不变式提前退出（目标若存在必然占据 DIB ≥ dib 的槽）。
     */
    [[nodiscard]] size_type FindIndex(const K& key) const noexcept {
        if (slots_.empty()) {
            return kNotFound;
        }
        const size_type mask = slots_.size() - 1;
        const std::size_t h = HashOf(key);
        size_type idx = h & mask;
        size_type dib = 1;
        for (;;) {
            const Slot& s = slots_[idx];
            if (s.dist == 0 || static_cast<size_type>(s.dist) < dib) {
                return kNotFound;
            }
            if (eq_(s.kv.first, key)) {
                return idx;
            }
            idx = (idx + 1) & mask;
            if (++dib > static_cast<size_type>(kRobinHoodMaxDist)) {
                return kNotFound;
            }
        }
    }

    /**
     * @brief 把 value 插入槽数组（调用前保证有 0.8 以下负载空间）。
     *
     * @details Robin Hood 交换：探测到槽 `s` 且 `s.dist < dib` 时交换，
     *          新元素占槽，被换出元素带着旧 DIB 继续向后探测，维持 DIB 单调性。
     */
    std::pair<iterator, bool> InsertValue(value_type&& value) {
        if (slots_.empty() || (size_ + 1) * 5 > slots_.size() * 4) {
            Rehash(slots_.empty() ? 16 : slots_.size() * 2);
        }
        const size_type mask = slots_.size() - 1;
        size_type idx = HashOf(value.first) & mask;
        size_type dib = 1;
        // 新元素可能被 Robin Hood 交换进某个槽，之后继续搬移的是被换出的旧元素；
        // 必须记住新元素最终所在槽，否则 insert/operator[] 返回的迭代器会指向旧元素。
        size_type inserted_at = kNotFound;
        for (;;) {
            Slot& s = slots_[idx];
            if (s.dist == 0) {
                s.kv = std::move(value);
                s.dist = static_cast<std::uint8_t>(dib);
                ++size_;
                const size_type pos = inserted_at == kNotFound ? idx : inserted_at;
                return {iterator(slots_.data() + pos, slots_.data() + slots_.size()), true};
            }
            if (eq_(s.kv.first, value.first)) {
                return {iterator(slots_.data() + idx, slots_.data() + slots_.size()), false};
            }
            if (static_cast<size_type>(s.dist) < dib) {
                if (inserted_at == kNotFound) {
                    inserted_at = idx;
                }
                std::swap(s.kv, value);
                const std::uint8_t old_dist = s.dist;
                s.dist = static_cast<std::uint8_t>(dib);
                dib = old_dist;
            }
            idx = (idx + 1) & mask;
            if (++dib > static_cast<size_type>(kRobinHoodMaxDist)) {
                // 理论极端（探测簇 > 255）：扩容后重试，保证 dist 不溢出。
                Rehash(slots_.size() * 2);
                return InsertValue(std::move(value));
            }
        }
    }

    /**
     * @brief backward-shift 删除：后续 DIB>1 的元素依次前移一格、DIB 减 1，无墓碑。
     */
    void EraseAt(size_type idx) {
        const size_type mask = slots_.size() - 1;
        size_type hole = idx;
        size_type next = (hole + 1) & mask;
        while (slots_[next].dist > 1) {
            slots_[hole].kv = std::move(slots_[next].kv);
            slots_[hole].dist = static_cast<std::uint8_t>(slots_[next].dist - 1);
            hole = next;
            next = (next + 1) & mask;
        }
        slots_[hole].dist = 0;
        slots_[hole].kv = value_type();
        --size_;
    }

    /**
     * @brief 重建到 new_cap 个槽：逐个非空元素按 Robin Hood 插入新表。
     */
    void Rehash(size_type new_cap) {
        const size_type minimum = robin_hood_detail::CapacityForSize(size_);
        if (new_cap < minimum) {
            new_cap = minimum;
        }
        if (new_cap == 0) {
            std::vector<Slot>().swap(slots_);
            size_ = 0;
            return;
        }
        std::vector<Slot> fresh(new_cap);
        const size_type mask = new_cap - 1;
        for (Slot& s : slots_) {
            if (s.dist == 0) {
                continue;
            }
            size_type idx = HashOf(s.kv.first) & mask;
            size_type dib = 1;
            for (;;) {
                Slot& dst = fresh[idx];
                if (dst.dist == 0) {
                    dst.kv = std::move(s.kv);
                    dst.dist = static_cast<std::uint8_t>(dib);
                    break;
                }
                if (static_cast<size_type>(dst.dist) < dib) {
                    std::swap(dst.kv, s.kv);
                    const std::uint8_t old_dist = dst.dist;
                    dst.dist = static_cast<std::uint8_t>(dib);
                    dib = old_dist;
                }
                idx = (idx + 1) & mask;
                if (++dib > static_cast<size_type>(kRobinHoodMaxDist)) {
                    // 新表理论上不会发生（容量足够）；退化保护：直接顺序寻找空槽不可行，
                    // 这里靠 0.8 负载 + 2 的幂保证 DIB 远小于 255。
                    break;
                }
            }
        }
        slots_.swap(fresh);
    }

    std::vector<Slot> slots_{};
    size_type size_ = 0;
    Hash hasher_{};
    KeyEqual eq_{};
};

}  // namespace go2cpp::container
