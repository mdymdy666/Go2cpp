/**
 * @file small_vector.hpp
 * @brief `small_vector<T, N>`：小规模内联存储（SSO）序列容器，溢出后转堆。
 *
 * @details 设计对齐 folly `small_vector`（调研见 `docs/research/container-industry.md`
 *          §1）：
 *          - **内联区 + 溢出指针**：`alignas(T) unsigned char inline_[sizeof(T)*N]`
 *            是 folly `union { T* ptr_; T inlineStorage_[N]; }` 的等价安全形式
 *            （避免非平凡类型 union 成员的构造/析构限制）；
 *          - **双态容量**：`heap_==nullptr` 表示内联态（容量 N）；一旦
 *            `size()+1 > capacity()` 就分配堆区、把元素 **move** 过去，此后
 *            `capacity()` 走 2× 增长；`shrink_to_fit()` 在 `size()<=N` 时搬回内联并释放堆；
 *          - **零堆分配**：`N` 次 `push_back` 全程不调用分配器（selftest 用全局
 *            `operator new` 计数验证）；
 *          - **迭代器零开销**：`iterator = T*`，`begin()/end()` 直接返回指针，
 *            `static_assert` 其与裸指针同宽、平凡可复制。
 *
 * ## 与标准库的差异
 *
 * | 维度 | `std::vector` | `small_vector<T,N>` | 影响 |
 * |---|---|---|---|
 * | 小规模布局 | 堆分配 | ≤N 内联，0 分配 | 小对象快、无碎片 |
 * | allocator | 支持 | 不支持 | 无状态分配器场景够用 |
 * | 异常安全 | 强保证（move_if_noexcept） | 基本保证 | 扩容先分配后搬移 |
 * | 接口 | 全量 | push/pop/reserve/shrink/clear/[]/data/迭代 | 缺 insert/erase/resize |
 *
 * ## 模块定位
 *
 * `container` 模块的序列容器实现层：只依赖标准库；不依赖其他 go2cpp 模块。
 *
 * ## 边界与陷阱
 *
 * - `N` 必须 ≥ 1（`N==0` 用 `std::vector` 更合适）；
 * - `data()` 在内联态返回内联区地址，**扩容后失效**（与 vector 一致）；
 * - `shrink_to_fit()` 会 move 元素，引用/指针全部失效；
 * - `sizeof(small_vector<int,8>) == 56`（x86-64：32 字节内联 + 3 个字），编译期断言 ≤64。
 */
#pragma once

#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <type_traits>
#include <utility>

namespace go2cpp::container {

/**
 * @brief 内联容量为 `N` 的序列容器：≤N 个元素零堆分配，溢出转堆并 2× 增长。
 *
 * @tparam T 元素类型；要求可移动构造（扩容搬移）。
 * @tparam N 内联容量（必须 ≥1）。
 */
template <typename T, std::size_t N>
class small_vector {
    static_assert(N >= 1, "small_vector 的 N 必须 >= 1；N==0 请直接用 std::vector");

 public:
    using value_type = T;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using reference = T&;
    using const_reference = const T&;
    using pointer = T*;
    using const_pointer = const T*;
    using iterator = T*;
    using const_iterator = const T*;
    using reverse_iterator = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

    small_vector() noexcept = default;

    /** @brief 构造 n 个默认值（超过 N 时堆分配）。 */
    explicit small_vector(size_type n) { ResizeFill(n); }

    small_vector(std::initializer_list<T> init) {
        reserve(init.size());
        for (const T& value : init) {
            emplace_back(value);
        }
    }

    ~small_vector() { DestroyAndFree(); }

    small_vector(const small_vector& other) {
        reserve(other.size_);
        for (size_type i = 0; i < other.size_; ++i) {
            emplace_back(other.Data()[i]);
        }
    }

    small_vector& operator=(const small_vector& other) {
        if (this != &other) {
            small_vector tmp(other);
            swap(tmp);
        }
        return *this;
    }

    small_vector(small_vector&& other) noexcept { MoveFrom(other); }

    small_vector& operator=(small_vector&& other) noexcept {
        if (this != &other) {
            DestroyAndFree();
            MoveFrom(other);
        }
        return *this;
    }

    iterator begin() noexcept { return Data(); }
    const_iterator begin() const noexcept { return Data(); }
    const_iterator cbegin() const noexcept { return Data(); }
    iterator end() noexcept { return Data() + size_; }
    const_iterator end() const noexcept { return Data() + size_; }
    const_iterator cend() const noexcept { return Data() + size_; }

    bool empty() const noexcept { return size_ == 0; }
    size_type size() const noexcept { return size_; }
    size_type capacity() const noexcept { return capacity_; }
    size_type inline_capacity() const noexcept { return N; }
    bool using_heap() const noexcept { return heap_ != nullptr; }

    pointer data() noexcept { return Data(); }
    const_pointer data() const noexcept { return Data(); }

    reference operator[](size_type i) noexcept { return Data()[i]; }
    const_reference operator[](size_type i) const noexcept { return Data()[i]; }
    reference front() noexcept { return Data()[0]; }
    const_reference front() const noexcept { return Data()[0]; }
    reference back() noexcept { return Data()[size_ - 1]; }
    const_reference back() const noexcept { return Data()[size_ - 1]; }

    /** @brief 尾部追加（拷贝）。 */
    void push_back(const T& value) { emplace_back(value); }
    /** @brief 尾部追加（移动）。 */
    void push_back(T&& value) { emplace_back(std::move(value)); }

    /** @brief 尾部原地构造；内联态不分配，溢出先扩容再构造。 */
    template <typename... Args>
    reference emplace_back(Args&&... args) {
        if (size_ == capacity_) {
            Grow(size_ + 1);
        }
        T* slot = Data() + size_;
        new (slot) T(std::forward<Args>(args)...);
        ++size_;
        return *slot;
    }

    /** @brief 弹出尾部（空容器为未定义，与 std 一致）。 */
    void pop_back() noexcept {
        --size_;
        Data()[size_].~T();
    }

    /** @brief 清空但保留容量。 */
    void clear() noexcept {
        for (size_type i = 0; i < size_; ++i) {
            Data()[i].~T();
        }
        size_ = 0;
    }

    /** @brief 预留至少 n 个元素容量；只增不减。 */
    void reserve(size_type n) {
        if (n > capacity_) {
            Grow(n);
        }
    }

    /**
     * @brief 缩到最小：堆态且 size ≤ N 时搬回内联并释放堆；否则堆态缩到 size。
     */
    void shrink_to_fit() {
        if (heap_ == nullptr) {
            return;
        }
        if (size_ <= N) {
            T* old = heap_;
            const size_type old_capacity = capacity_;
            const size_type old_size = size_;
            heap_ = nullptr;
            capacity_ = N;
            for (size_type i = 0; i < old_size; ++i) {
                new (Data() + i) T(std::move(old[i]));
                old[i].~T();
            }
            slot_alloc_.deallocate(old, old_capacity);
            return;
        }
        if (size_ == capacity_) {
            return;
        }
        T* fresh = slot_alloc_.allocate(size_);
        for (size_type i = 0; i < size_; ++i) {
            new (fresh + i) T(std::move(Data()[i]));
            Data()[i].~T();
        }
        slot_alloc_.deallocate(heap_, capacity_);
        heap_ = fresh;
        capacity_ = size_;
    }

    /** @brief 与另一容器交换（O(size)，内联态不额外分配）。 */
    void swap(small_vector& other) noexcept {
        if (this == &other) {
            return;
        }
        small_vector tmp(std::move(*this));
        *this = std::move(other);
        other = std::move(tmp);
    }

 private:
    T* Data() noexcept {
        return heap_ != nullptr ? heap_
                                : reinterpret_cast<T*>(inline_storage_);
    }
    const T* Data() const noexcept {
        return heap_ != nullptr ? heap_
                                : reinterpret_cast<const T*>(inline_storage_);
    }

    /** @brief 扩容到至少 need：新容量 = max(2*capacity, need)，move 迁移。 */
    void Grow(size_type need) {
        size_type new_cap = capacity_ * 2;
        if (new_cap < need) {
            new_cap = need;
        }
        if (new_cap < N) {
            new_cap = N;
        }
        T* fresh = slot_alloc_.allocate(new_cap);
        for (size_type i = 0; i < size_; ++i) {
            new (fresh + i) T(std::move(Data()[i]));
            Data()[i].~T();
        }
        if (heap_ != nullptr) {
            slot_alloc_.deallocate(heap_, capacity_);
        }
        heap_ = fresh;
        capacity_ = new_cap;
    }

    /** @brief 构造 n 个默认值（供 explicit 构造）。 */
    void ResizeFill(size_type n) {
        reserve(n);
        for (size_type i = 0; i < n; ++i) {
            new (Data() + i) T();
        }
        size_ = n;
    }

    /**
     * @brief 从 other 窃取：堆态换指针 O(1)，内联态逐元素 move 并清空 other。
     *
     * @note GCC 在内联后无法证明  指向堆区（内联区只有 sizeof(T)*N 字节），
     *       会对内联循环里的 placement new 误报 -Warray-bounds；此处局部抑制。
     */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#endif
    void MoveFrom(small_vector& other) noexcept {
        if (other.heap_ != nullptr) {
            heap_ = other.heap_;
            size_ = other.size_;
            capacity_ = other.capacity_;
            other.heap_ = nullptr;
            other.size_ = 0;
            other.capacity_ = N;
            return;
        }
        for (size_type i = 0; i < other.size_; ++i) {
            new (Data() + i) T(std::move(other.Data()[i]));
        }
        size_ = other.size_;
        other.clear();
    }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

    void DestroyAndFree() noexcept {
        clear();
        if (heap_ != nullptr) {
            slot_alloc_.deallocate(heap_, capacity_);
            heap_ = nullptr;
        }
        capacity_ = N;
    }

    alignas(T) unsigned char inline_storage_[sizeof(T) * N] = {};
    T* heap_ = nullptr;
    size_type size_ = 0;
    size_type capacity_ = N;
    std::allocator<T> slot_alloc_{};
};

static_assert(sizeof(typename small_vector<int, 8>::iterator) == sizeof(void*),
              "small_vector 迭代器必须与裸指针同宽（零开销）");
static_assert(std::is_trivially_copyable<typename small_vector<int, 8>::iterator>::value,
              "small_vector 迭代器必须平凡可复制");
static_assert(sizeof(small_vector<int, 8>) <= 64,
              "small_vector<int,8> 必须能放进一个 cache line");

}  // namespace go2cpp::container
