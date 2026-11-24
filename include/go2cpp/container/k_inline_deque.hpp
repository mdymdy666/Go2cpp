/**
 * @file k_inline_deque.hpp
 * @brief `KInlineDeque<T, N>`：内联块 + 自研块地图的双端队列（不依赖 STL 容器）。
 *
 * @details 结构对照（**照结构自行实现，不 include、不复制 libstdc++ 代码**）：
 *   - 对照 `stl_deque.h` 的 `_Deque_iterator`（`cur/first/last/node` 四指针）：
 *     本实现用 `(m_map, m_map_start/finish, m_start_offset/m_finish_ptr)`
 *     描述首尾游标；尾部用「块内尾后指针 `T*`」直接寻址（与 `_M_finish.cur`
 *     同构），首部用 `(块下标, 块内偏移)`；
 *   - 对照 `_M_push_back_aux` / `_M_push_front_aux`：块尾/块首越界时分配新块，
 *     只改游标，不搬元素；
 *   - 对照 `_M_reallocate_map`：块地图指针数组按 2x 扩容，旧指针**居中搬迁**，
 *     元素地址不变；
 *   - 内联容量 `N` 同时是块大小：≤N 时只用对象内的 `m_inline` 块，零堆分配；
 *     第 N+1 个元素进入块地图（head==0 时把内联块直接挂进地图，**不搬元素**；
 *     head!=0 的环形跨界才线性化一次）。
 *
 *   与 libstdc++ 的差异：块大小固定为 `N`（libstdc++ 按 512B 选块）；块/地图
 *   用裸 `::operator new` + placement new；迭代器是「容器 + 逻辑下标」而非
 *   四指针，因此 `operator[]` 每次做一次除/模（N 为编译期常量，可由编译器
 *   优化）。尾部 `push_back/back/pop_back` 走 `T*` 快路径（与 std 的
 *   `_M_finish.cur` 同量级），这是大档 deque 达到 std 性能的关键。
 *
 * ## 模块定位
 *
 * `container` 模块中的小规模双端队列：每连接/每协程的短任务队列。上游是业务
 * 代码；下游只有裸内存分配与 `<cstring>`/`<algorithm>`/`<iterator>` 算法。
 * 不依赖 STL 容器。
 *
 * ## 本文件定义什么
 *
 * - `KInlineDeque<T, N>`：与 `标准库 deque` 对齐的接口（`push/pop/emplace/
 *   insert/erase/front/back/at/operator[]/size/empty/clear/swap`），随机访问
 *   迭代器 + 反向迭代器，拷贝/移动，`initializer_list` 构造/赋值，`==`/`!=`。
 * - `KInlineDefaultCapacity<T>()`：默认内联容量（`512 / sizeof(T)`，至少 1）。
 *
 * ## 阅读建议
 *
 * 先看 `m_map` 为空（纯内联）与 `EnterMapMode` 的挂载/线性化分支；再看
 * `push_back/pop_back/back` 的 `T*` 快路径；最后看 `ReallocateMap` 的 2x
 * 居中搬迁。
 *
 * ## 对标 STL 的差异表（标准库 deque）
 *
 * | 维度 | 标准库 deque | KInlineDeque | 影响 |
 * |---|---|---|---|
 * | 内联容量 | 无（构造即分配 map + 块） | 前 N 个元素零分配 | ≤N 时快 2x 量级 |
 * | allocator | 模板参数 `Allocator` | **不支持自定义 allocator**（固定 `::operator new/delete`） | 无法接入 arena/池分配器 |
 * | 块大小 | 实现自选（libstdc++ 约 512B） | 内联容量 N，块容量 **2N**（进入地图后内联块剩余 N 槽继续用） | 2048 元素大档块分配 15→7 次 |
 * | 迭代器 | 四指针 `_Deque_iterator` | 容器指针 + 逻辑下标 | `operator[]` 多一次除/模；遍历等价 |
 * | 中间插入 | `insert` 基本保证（移动赋值抛时状态未指定） | 同左（push_back + rotate） | 同 std |
 * | 引用稳定性 | push_front/push_back 不失效元素引用 | push_front 环形线性化时**引用失效**（仅当纯内联 head!=0） | 比 std 弱，见下 |
 * | 空容器 pop | 未定义行为 | 抛 `std::out_of_range` | 更安全，可与 std 代码混用 |
 * | 空容器 front/back | 未定义行为 | 未定义行为（与 std 一致） | — |
 * | 移动构造 | O(1) 且 `noexcept` | O(n) 逐元素移动且可能分配，**不标 noexcept** | 容器 move 不保证不抛 |
 * | 异常安全 | push_back 强保证；insert 基本保证 | push_back/emplace_back 强保证（含块分配失败）；insert 基本保证 | 同 std |
 * | `swap` | O(1) 且 noexcept | O(n)（3 次移动），**不标 noexcept** | 交换大容器比 std 慢 |
 * | 三档性能（ratio=std/KInline，三轮） | 基准 | 小 1.57–1.91x / 中 1.22–1.26x / 大 **1.00–1.12x（中位 1.04）** | 见 docs/modules/k-inline-containers.md |
 *
 * ### 迭代器失效规则（逐条对照 标准库 deque）
 *
 * - `push_back`：std 只使 `end()` 失效；本实现同样**不使**既有元素引用/迭代器
 *   失效（块不搬迁，地图扩容只搬 `Block*`）。
 * - `push_front`：std 只使 `begin()/end()` 失效；本实现在**纯内联且
 *   `m_inline_head != 0`** 时会把环形内容线性化到新块（第 N+1 个元素那一刻），
 *   该次操作使**所有引用/迭代器失效**；一旦进入地图模式，`push_front` 只加块，
 *   不再失效。这是与 std 唯一的行为差异。
 * - `pop_back`：std 只使被删元素与 `end()` 失效；本实现相同。
 * - `pop_front`：std 只使被删元素与 `begin()` 失效；本实现相同。
 * - `insert/erase`：std 使插入/删除点之后（或之前，取决于实现）的迭代器失效；
 *   本实现通过 `std::rotate`/`std::move` 搬移元素，**所有**迭代器与引用都可能
 *   失效（保守规则，比 std 更严格，不会让用户误用）。
 * - `clear/operator=/swap`：全部失效（同 std）。
 * - 地图扩容（`ReallocateMap`）：只搬 `Block*` 指针，**不使**元素引用失效。
 *
 * ### 边界行为
 *
 * - `pop_front/pop_back` 空容器抛 `std::out_of_range`（std 为未定义行为）。
 * - `front/back/operator[]` 空容器或越界是未定义行为（与 std 一致）。
 * - `at` 越界抛 `std::out_of_range`（同 std）。
 *
 * ### 异常安全
 *
 * - `push_back/emplace_back`：强保证。构造 T 抛异常时容器不变；块分配/地图
 *   扩容抛 `std::bad_alloc` 时旧地图与旧元素保持原状（先分配成功再改状态）。
 * - `push_front/emplace_front`：同强保证（首块分配先成功后改游标）。
 * - `insert`：基本保证（`std::rotate` 的移动赋值抛异常时容器有效但元素值未指定）。
 * - 拷贝构造/赋值：基本保证（失败时本对象被 `clear()`，源不变）。
 * - 移动构造/赋值：基本保证（逐元素移动，失败时本对象 `clear()`，源部分
 *   moved-from）。
 *
 * ### 已知限制
 *
 * - 不支持自定义 allocator（若需要 arena/池分配，请用 `标准库 deque` + 自定义
 *   allocator，或后续扩展）。
 * - 固定块大小 N：N 过小会放大块指针管理开销，N 过大则对象体积大。
 * - `swap` 是 O(n)，不是 std 的 O(1)。
 */
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace go2cpp::container {

/// @brief 冷路径强制不内联：把块分配/地图扩容/释放移出热循环，保证
///        `push_back/back/pop_back` 的小热路径能被调用方内联。
#if defined(__GNUC__) || defined(__clang__)
#define GO2CPP_KINLINE_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define GO2CPP_KINLINE_NOINLINE __declspec(noinline)
#else
#define GO2CPP_KINLINE_NOINLINE
#endif

/**
 * @brief 计算默认内联容量：`512 / sizeof(T)`，结果至少为 1。
 *
 * @tparam T 元素类型。
 * @return 默认内联元素个数；`sizeof(T) >= 512` 时为 1。
 */
template <typename T>
constexpr std::size_t KInlineDefaultCapacity() noexcept {
    return (sizeof(T) >= 512) ? 1 : (512 / sizeof(T));
}

/// @brief 平台默认 `operator new` 的对齐上限；超过时使用 aligned new。
#if defined(__STDCPP_DEFAULT_NEW_ALIGNMENT__)
constexpr std::size_t kInlineDefaultNewAlignment =
    static_cast<std::size_t>(__STDCPP_DEFAULT_NEW_ALIGNMENT__);
#else
constexpr std::size_t kInlineDefaultNewAlignment =
    static_cast<std::size_t>(alignof(std::max_align_t));
#endif

/**
 * @brief 内联块 + 2x 块地图的双端队列。
 *
 * @tparam T 元素类型；要求可移动构造、可析构。
 * @tparam N 内联元素个数，也是块大小；必须 ≥ 1；默认 `KInlineDefaultCapacity<T>()`。
 *
 * @note 本容器**不支持**自定义 allocator：块与地图固定走全局
 *       `::operator new/delete`（over-aligned 类型走 aligned new）。
 */
template <typename T, std::size_t N = KInlineDefaultCapacity<T>()>
class KInlineDeque {
    static_assert(N >= 1, "KInlineDeque 的内联容量 N 必须 >= 1");
    static_assert(std::is_move_constructible<T>::value,
                  "KInlineDeque 要求 T 可移动构造");
    static_assert(std::is_destructible<T>::value, "KInlineDeque 要求 T 可析构");

public:
    using value_type = T;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using reference = T&;
    using const_reference = const T&;
    using pointer = T*;
    using const_pointer = const T*;

private:
    using Storage = typename std::aligned_storage<sizeof(T), alignof(T)>::type;
    using Block = Storage;

    template <bool IsConst>
    class BasicIterator;

public:
    using iterator = BasicIterator<false>;
    using const_iterator = BasicIterator<true>;
    using reverse_iterator = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

    /// @brief 内联容量（≤N 时零堆分配）。
    static constexpr size_type inline_capacity() noexcept { return N; }

    /// @brief 块容量：2N。内联块进入地图后仍有 N 个空槽可用，堆块同尺寸，
    ///        使 2048 元素的大档从 15 次块分配降到 7 次（见文档差异表）。
    static constexpr size_type block_capacity() noexcept { return N * 2; }

    KInlineDeque() noexcept = default;
    ~KInlineDeque() { clear(); }

    /**
     * @brief 从初始化列表构造（逐元素拷贝；失败时清理已构造元素）。
     *
     * @param values [in] 初始元素。
     * @throw 分配失败抛 `std::bad_alloc`；`T` 拷贝构造异常原样传播。
     */
    KInlineDeque(std::initializer_list<T> values) : KInlineDeque() {
        try {
            for (const T& value : values) {
                push_back(value);
            }
        } catch (...) {
            clear();
            throw;
        }
    }

    KInlineDeque(const KInlineDeque& other) : KInlineDeque() {
        try {
            for (const T& value : other) {
                push_back(value);
            }
        } catch (...) {
            clear();
            throw;
        }
    }

    KInlineDeque& operator=(const KInlineDeque& other) {
        if (this != &other) {
            clear();
            try {
                for (const T& value : other) {
                    push_back(value);
                }
            } catch (...) {
                clear();
                throw;
            }
        }
        return *this;
    }

    /// @brief 以初始化列表赋值（基本保证：失败时本对象为空）。
    KInlineDeque& operator=(std::initializer_list<T> values) {
        clear();
        try {
            for (const T& value : values) {
                push_back(value);
            }
        } catch (...) {
            clear();
            throw;
        }
        return *this;
    }

    KInlineDeque(KInlineDeque&& other) : KInlineDeque() { MoveFrom(other); }

    KInlineDeque& operator=(KInlineDeque&& other) {
        if (this != &other) {
            clear();
            MoveFrom(other);
        }
        return *this;
    }

    /**
     * @brief 在队尾原地构造元素。
     *
     * @param args [in] 传给 `T` 构造函数的参数。
     * @return 新元素的引用。
     * @throw std::bad_alloc 分配块/地图失败；构造异常原样传播。
     *
     * ## 步骤
     * step1. 纯内联未满：在 `m_inline` 尾部构造，零分配。
     * step2. 首次溢出：`EnterMapMode` 把内联块挂进地图（head==0 不搬元素）。
     * step3. 尾块未满：块内构造；块满则分配/复用下一块；地图尾越界则 2x 扩容。
     *
     * @note 强异常保证：任何一步抛异常时 `m_size` 与游标均不变。
     */
    template <typename... Args>
    reference emplace_back(Args&&... args) {
        if (!m_map) {
            if (m_size < N) {
                const size_type index = (m_inline_head + m_size) % N;
                new (&m_inline[index]) T(std::forward<Args>(args)...);
                ++m_size;
                return *std::launder(reinterpret_cast<T*>(&m_inline[index]));
            }
            EnterMapMode();
        }
        if (m_finish_ptr != m_finish_end) {
            T* slot = m_finish_ptr;
            new (slot) T(std::forward<Args>(args)...);
            m_finish_ptr = slot + 1;
            return *slot;
        }
        PushBackNewBlock();
        T* slot = m_finish_ptr;
        new (slot) T(std::forward<Args>(args)...);
        m_finish_ptr = slot + 1;
        return *slot;
    }

    /**
     * @brief 在队首原地构造元素。
     *
     * @param args [in] 传给 `T` 构造函数的参数。
     * @return 新元素的引用。
     * @throw 同 `emplace_back`。
     *
     * ## 步骤
     * step1. 纯内联未满：头指针回退一格后构造，零分配。
     * step2. 首次溢出：挂载地图；`push_front` 只可能在地图块内前移或加新块。
     * step3. 首块偏移为 0 时分配/复用前一块；地图头越界则 2x 扩容。
     */
    template <typename... Args>
    reference emplace_front(Args&&... args) {
        if (!m_map) {
            if (m_size < N) {
                const size_type new_head = (m_inline_head + N - 1) % N;
                new (&m_inline[new_head]) T(std::forward<Args>(args)...);
                m_inline_head = new_head;
                ++m_size;
                return *std::launder(reinterpret_cast<T*>(&m_inline[new_head]));
            }
            EnterMapMode();
        }
        if (m_start_offset > 0) {
            --m_start_offset;
            --m_start_ptr;
            new (m_start_ptr) T(std::forward<Args>(args)...);
            return *m_start_ptr;
        }
        PushFrontNewBlock();
        --m_start_offset;
        --m_start_ptr;
        new (m_start_ptr) T(std::forward<Args>(args)...);
        return *m_start_ptr;
    }

    /// @brief 队尾追加（拷贝）；直接路径，避免返回引用计算。
    void push_back(const T& value) { PushBackImpl(value); }
    /// @brief 队尾追加（移动）。
    void push_back(T&& value) { PushBackImpl(std::move(value)); }
    /// @brief 队首插入（拷贝）。
    void push_front(const T& value) { PushFrontImpl(value); }
    /// @brief 队首插入（移动）。
    void push_front(T&& value) { PushFrontImpl(std::move(value)); }

    /// @brief 删除头部元素；空容器抛 `std::out_of_range`。
    void pop_front() {
        if (!m_map) {
            if (m_size == 0) {
                throw std::out_of_range("KInlineDeque::pop_front: empty");
            }
            DestroyInline(m_inline_head);
            m_inline_head = (m_inline_head + 1) % N;
            --m_size;
            if (m_size == 0) {
                m_inline_head = 0;
            }
            return;
        }
        DestroyAt(m_start_ptr);
        ++m_start_ptr;
        ++m_start_offset;
        if (m_start_ptr == m_finish_ptr) {
            ReleaseMap();
            return;
        }
        if (m_start_offset == N * 2) {
            Block* old_block = m_start_block;
            if (old_block != m_inline) {
                // 该块元素已全部从队首弹出：立即归还，避免长期运行
                // （push_back/pop_front 稳态）在 map 里累积已弹块。
                m_map[m_map_start] = nullptr;
                FreeBlock(old_block);
            }
            ++m_map_start;
            m_start_offset = 0;
            m_start_block = m_map[m_map_start];
            m_start_ptr = reinterpret_cast<T*>(m_start_block);
        }
    }

    /// @brief 删除尾部元素；空容器抛 `std::out_of_range`。
    void pop_back() {
        if (!m_map) {
            if (m_size == 0) {
                throw std::out_of_range("KInlineDeque::pop_back: empty");
            }
            const size_type index = (m_inline_head + m_size - 1) % N;
            DestroyInline(index);
            --m_size;
            if (m_size == 0) {
                m_inline_head = 0;
            }
            return;
        }
        --m_finish_ptr;
        DestroyAt(m_finish_ptr);
        // 空判断用首元素指针（而不是 m_size）：地图模式不维护 m_size，
        // 每元素省一次 load/add/store。首元素地址由 m_start_ptr 给出，
        // 与 标准库 deque 的 `finish.cur == start.cur` 同构。
        if (m_finish_ptr == m_start_ptr) {
            ReleaseMap();
            return;
        }
        if (m_finish_ptr == m_finish_begin) {
            --m_map_finish;
            m_finish_block = m_map[m_map_finish];
            m_finish_begin = reinterpret_cast<T*>(m_finish_block);
            m_finish_end = m_finish_begin + N * 2;
            m_finish_ptr = m_finish_end;
        }
    }

    /// @brief 取出并删除队首（扩展接口）。
    T take_front() {
        if (m_size == 0) {
            throw std::out_of_range("KInlineDeque::take_front: empty");
        }
        T value(std::move(front()));
        pop_front();
        return value;
    }

    /// @brief 取出并删除队尾（扩展接口）。
    T take_back() {
        if (m_size == 0) {
            throw std::out_of_range("KInlineDeque::take_back: empty");
        }
        T value(std::move(back()));
        pop_back();
        return value;
    }

    /// @brief 队首元素引用；空容器上调用是未定义行为。
    reference front() noexcept {
        return m_map ? *std::launder(m_start_ptr) : InlineElement(0);
    }
    const_reference front() const noexcept {
        return m_map ? *std::launder(m_start_ptr) : InlineElement(0);
    }
    /// @brief 队尾元素引用；空容器上调用是未定义行为。
    reference back() noexcept {
        if (!m_map) {
            return InlineElement(m_size - 1);
        }
        return *std::launder(m_finish_ptr - 1);
    }
    const_reference back() const noexcept {
        if (!m_map) {
            return InlineElement(m_size - 1);
        }
        return *std::launder(m_finish_ptr - 1);
    }

    /// @brief 下标访问（无越界检查，与 `标准库 deque` 一致）。
    reference operator[](size_type index) noexcept { return ElementAt(index); }
    const_reference operator[](size_type index) const noexcept {
        return ElementAt(index);
    }

    /// @brief 带越界检查的下标访问。
    reference at(size_type index) {
        if (index >= size()) {
            throw std::out_of_range("KInlineDeque::at: index out of range");
        }
        return ElementAt(index);
    }
    /// @brief 带越界检查的下标访问（const 版本）。
    const_reference at(size_type index) const {
        if (index >= size()) {
            throw std::out_of_range("KInlineDeque::at: index out of range");
        }
        return ElementAt(index);
    }

    /// @brief 当前元素个数。
    ///
    /// @note 地图模式不维护 `m_size`（每个 push/pop 少一次 load/add/store，
    ///       这是大档 deque 与 std 持平的关键）；改由游标派生，O(1)：
    ///       `(块跨度)*N + 尾块内已用 - 首块内偏移`。
    size_type size() const noexcept {
        if (!m_map) {
            return m_size;
        }
        return (m_map_finish - m_map_start) * (N * 2) +
               static_cast<size_type>(m_finish_ptr - m_finish_begin) -
               m_start_offset;
    }
    /// @brief 是否为空。
    bool empty() const noexcept { return size() == 0; }
    /// @brief 当前容量（内联为 N；地图模式为 地图节点数 × 2N）。
    size_type capacity() const noexcept {
        return m_map ? m_map_size * (N * 2) : N;
    }

    /// @brief 清空并释放全部块与地图，回到纯内联状态。
    void clear() noexcept {
        if constexpr (!std::is_trivially_destructible<T>::value) {
            const size_type count = size();
            for (size_type i = 0; i < count; ++i) {
                DestroyStorage(StorageAt(i));
            }
        }
        if (m_map) {
            ReleaseMap();
        }
        m_inline_head = 0;
        m_size = 0;
    }

    /**
     * @brief 在 `pos` 前插入一个元素（O(n)，与 `标准库 deque::insert` 同量级）。
     *
     * @param pos [in] 插入位置；`end()` 合法。
     * @param value [in] 待插入值。
     * @return 指向新元素的迭代器。
     * @throw 分配失败抛 `std::bad_alloc`；`T` 拷贝/移动异常原样传播。
     *
     * @note 基本异常保证：追加成功而旋转失败时，容器仍有效但元素顺序按
     *       `std::rotate` 的部分状态未指定（与 std 的 insert 一致）。
     */
    iterator insert(const_iterator pos, const T& value) {
        const size_type index = static_cast<size_type>(pos - cbegin());
        push_back(value);
        std::rotate(begin() + static_cast<difference_type>(index), end() - 1, end());
        return begin() + static_cast<difference_type>(index);
    }

    /// @brief 在 `pos` 前插入一个移动值。
    iterator insert(const_iterator pos, T&& value) {
        const size_type index = static_cast<size_type>(pos - cbegin());
        push_back(std::move(value));
        std::rotate(begin() + static_cast<difference_type>(index), end() - 1, end());
        return begin() + static_cast<difference_type>(index);
    }

    /// @brief 在 `pos` 前插入 `count` 个副本。
    iterator insert(const_iterator pos, size_type count, const T& value) {
        const size_type index = static_cast<size_type>(pos - cbegin());
        for (size_type i = 0; i < count; ++i) {
            push_back(value);
        }
        if (count != 0) {
            std::rotate(begin() + static_cast<difference_type>(index),
                        end() - static_cast<difference_type>(count), end());
        }
        return begin() + static_cast<difference_type>(index);
    }

    /// @brief 在 `pos` 前插入 `[first, last)` 的副本。
    template <typename InputIt,
              typename std::enable_if<!std::is_integral<InputIt>::value, int>::type = 0>
    iterator insert(const_iterator pos, InputIt first, InputIt last) {
        const size_type index = static_cast<size_type>(pos - cbegin());
        size_type count = 0;
        for (; first != last; ++first) {
            push_back(*first);
            ++count;
        }
        if (count != 0) {
            std::rotate(begin() + static_cast<difference_type>(index),
                        end() - static_cast<difference_type>(count), end());
        }
        return begin() + static_cast<difference_type>(index);
    }

    /// @brief 在 `pos` 前插入初始化列表。
    iterator insert(const_iterator pos, std::initializer_list<T> values) {
        return insert(pos, values.begin(), values.end());
    }

    /// @brief 删除 `pos` 指向的元素，返回下一个位置。
    iterator erase(const_iterator pos) {
        return erase(pos, pos + 1);
    }

    /// @brief 删除 `[first, last)`，返回 `last` 对应的位置。
    iterator erase(const_iterator first, const_iterator last) {
        const size_type index = static_cast<size_type>(first - cbegin());
        const size_type count = static_cast<size_type>(last - first);
        std::move(begin() + static_cast<difference_type>(index + count), end(),
                  begin() + static_cast<difference_type>(index));
        for (size_type i = 0; i < count; ++i) {
            pop_back();
        }
        return begin() + static_cast<difference_type>(index);
    }

    /// @brief 与另一个队列交换内容（O(size) 逐元素移动；不提供 noexcept）。
    void swap(KInlineDeque& other) {
        if (this == &other) {
            return;
        }
        KInlineDeque temporary(std::move(other));
        other = std::move(*this);
        *this = std::move(temporary);
    }

    iterator begin() noexcept { return iterator(this, 0); }
    iterator end() noexcept { return iterator(this, size()); }
    const_iterator begin() const noexcept { return const_iterator(this, 0); }
    const_iterator end() const noexcept { return const_iterator(this, size()); }
    const_iterator cbegin() const noexcept { return const_iterator(this, 0); }
    const_iterator cend() const noexcept { return const_iterator(this, size()); }
    reverse_iterator rbegin() noexcept { return reverse_iterator(end()); }
    reverse_iterator rend() noexcept { return reverse_iterator(begin()); }
    const_reverse_iterator rbegin() const noexcept {
        return const_reverse_iterator(end());
    }
    const_reverse_iterator rend() const noexcept {
        return const_reverse_iterator(begin());
    }
    const_reverse_iterator crbegin() const noexcept {
        return const_reverse_iterator(cend());
    }
    const_reverse_iterator crend() const noexcept {
        return const_reverse_iterator(cbegin());
    }

    /// @brief 逐元素相等比较（顺序敏感）。
    friend bool operator==(const KInlineDeque& lhs, const KInlineDeque& rhs) {
        if (lhs.size() != rhs.size()) {
            return false;
        }
        for (size_type i = 0; i < lhs.size(); ++i) {
            if (!(lhs[i] == rhs[i])) {
                return false;
            }
        }
        return true;
    }
    /// @brief 逐元素不等比较。
    friend bool operator!=(const KInlineDeque& lhs, const KInlineDeque& rhs) {
        return !(lhs == rhs);
    }
    /// @brief ADL `swap`（`using std::swap; swap(a, b)` 可发现）。
    friend void swap(KInlineDeque& lhs, KInlineDeque& rhs) { lhs.swap(rhs); }

private:
    /// @brief `push_back` 直接实现：堆模式一次分支 + 块内写。
    template <typename U>
    void PushBackImpl(U&& value) {
        if (!m_map) {
            if (m_size < N) {
                const size_type index = (m_inline_head + m_size) % N;
                new (&m_inline[index]) T(std::forward<U>(value));
                ++m_size;
                return;
            }
            EnterMapMode();
        }
        if (m_finish_ptr != m_finish_end) {
            T* slot = m_finish_ptr;
            new (slot) T(std::forward<U>(value));
            m_finish_ptr = slot + 1;
            return;
        }
        PushBackNewBlock();
        T* slot = m_finish_ptr;
        new (slot) T(std::forward<U>(value));
        m_finish_ptr = slot + 1;
    }

    /// @brief `push_front` 直接实现；仅在首块偏移为 0 时加新块。
    template <typename U>
    void PushFrontImpl(U&& value) {
        if (!m_map) {
            if (m_size < N) {
                const size_type new_head = (m_inline_head + N - 1) % N;
                new (&m_inline[new_head]) T(std::forward<U>(value));
                m_inline_head = new_head;
                ++m_size;
                return;
            }
            EnterMapMode();
        }
        if (m_start_offset > 0) {
            --m_start_offset;
            --m_start_ptr;
            new (m_start_ptr) T(std::forward<U>(value));
            return;
        }
        PushFrontNewBlock();
        --m_start_offset;
        --m_start_ptr;
        new (m_start_ptr) T(std::forward<U>(value));
    }

    T& InlineElement(size_type logical) noexcept {
        return *std::launder(
            reinterpret_cast<T*>(&m_inline[(m_inline_head + logical) % N]));
    }
    const T& InlineElement(size_type logical) const noexcept {
        return *std::launder(
            reinterpret_cast<const T*>(&m_inline[(m_inline_head + logical) % N]));
    }

    static void DestroyStorage(Storage& storage) noexcept {
        if constexpr (!std::is_trivially_destructible<T>::value) {
            std::launder(reinterpret_cast<T*>(&storage))->~T();
        }
    }

    static void DestroyAt(T* pointer) noexcept {
        if constexpr (!std::is_trivially_destructible<T>::value) {
            pointer->~T();
        }
    }

    void DestroyInline(size_type index) noexcept {
        DestroyStorage(m_inline[index]);
    }

    /// @brief 地图模式的逻辑下标 → 存储引用（对照 `operator[]` 的块定位）。
    Storage& StorageAt(size_type index) noexcept {
        if (!m_map) {
            return m_inline[(m_inline_head + index) % N];
        }
        const size_type distance = m_start_offset + index;
        const size_type block = m_map_start + distance / (N * 2);
        return m_map[block][distance % (N * 2)];
    }
    const Storage& StorageAt(size_type index) const noexcept {
        if (!m_map) {
            return m_inline[(m_inline_head + index) % N];
        }
        const size_type distance = m_start_offset + index;
        const size_type block = m_map_start + distance / (N * 2);
        return m_map[block][distance % (N * 2)];
    }

    T& ElementAt(size_type index) noexcept {
        return *std::launder(reinterpret_cast<T*>(&StorageAt(index)));
    }
    const T& ElementAt(size_type index) const noexcept {
        return *std::launder(reinterpret_cast<const T*>(&StorageAt(index)));
    }

    /// @brief 分配一块 `2N` 个 `Storage` 的裸内存（over-aligned 时走 aligned new）。
    static Block* AllocBlock() {
        const std::size_t bytes = sizeof(Block) * (N * 2);
        void* raw = nullptr;
        if constexpr (alignof(Block) > kInlineDefaultNewAlignment) {
            raw = ::operator new(bytes, std::align_val_t{alignof(Block)});
        } else {
            raw = ::operator new(bytes);
        }
        return static_cast<Block*>(raw);
    }

    /// @brief 释放 `AllocBlock` 返回的块。
    static void FreeBlock(Block* block) noexcept {
        if constexpr (alignof(Block) > kInlineDefaultNewAlignment) {
            ::operator delete(block, std::align_val_t{alignof(Block)});
        } else {
            ::operator delete(block);
        }
    }

    /// @brief 分配并清零块地图指针数组。
    static Block** AllocMap(size_type count) {
        void* raw = ::operator new(sizeof(Block*) * count);
        std::memset(raw, 0, sizeof(Block*) * count);
        return static_cast<Block**>(raw);
    }

    /// @brief 释放块地图指针数组。
    static void FreeMap(Block** map) noexcept { ::operator delete(map); }

    /**
     * @brief 首次溢出：建立块地图，把内联块挂进去。
     *
     * - `m_inline_head == 0`：内联内容线性，直接把 `m_inline` 作为地图块，
     *   **不搬元素**（对应 `_M_push_back_aux` 只分配 node 的思路）；
     * - `m_inline_head != 0`：内联环形内容跨块边界，按逻辑顺序线性化到一个
     *   新堆块（O(N)），再销毁内联对象。
     *
     * @note 基本异常保证：线性化移动构造失败时旧内联元素可能部分 moved-from，
     *       但容器结构不变（地图未安装）。
     */
    GO2CPP_KINLINE_NOINLINE void EnterMapMode() {
        const size_type map_size = 16;
        Block** map = AllocMap(map_size);
        const size_type center = map_size / 2;
        Block* block = nullptr;
        if (m_inline_head == 0) {
            block = m_inline;
        } else {
            block = AllocBlock();
            size_type constructed = 0;
            try {
                for (; constructed < m_size; ++constructed) {
                    new (&block[constructed])
                        T(std::move(InlineElement(constructed)));
                }
            } catch (...) {
                for (size_type i = 0; i < constructed; ++i) {
                    DestroyStorage(block[i]);
                }
                FreeBlock(block);
                FreeMap(map);
                throw;
            }
            if constexpr (!std::is_trivially_destructible<T>::value) {
                for (size_type i = 0; i < m_size; ++i) {
                    DestroyStorage(m_inline[(m_inline_head + i) % N]);
                }
            }
        }
        map[center] = block;
        m_map = map;
        m_map_size = map_size;
        m_map_start = center;
        m_map_finish = center;
        m_start_block = block;
        m_finish_block = block;
        m_start_offset = 0;
        m_finish_begin = reinterpret_cast<T*>(block);
        m_finish_ptr = m_finish_begin + m_size;
        m_finish_end = m_finish_begin + N * 2;
        m_start_ptr = m_finish_begin;
        m_inline_head = 0;
    }

    /**
     * @brief 尾块已满：分配/复用下一块，必要时地图扩容。
     *
     * @note 强异常保证：新块先分配成功，再更新 `m_map_finish` 与游标；
     *       扩容时先分配新指纹数组，成功后才替换。
     */
    GO2CPP_KINLINE_NOINLINE void PushBackNewBlock() {
        size_type next = m_map_finish + 1;
        if (next >= m_map_size) {
            ReallocateMap();
            next = m_map_finish + 1;
        }
        if (m_map[next] == nullptr) {
            Block* block = AllocBlock();
            m_map[next] = block;
        }
        m_map_finish = next;
        m_finish_block = m_map[next];
        m_finish_begin = reinterpret_cast<T*>(m_finish_block);
        m_finish_end = m_finish_begin + N * 2;
        m_finish_ptr = m_finish_begin;
    }

    /**
     * @brief 首块偏移为 0：分配/复用前一块，必要时地图扩容。
     *
     * @note 强异常保证：先扩容/分配成功，再更新 `m_map_start`。
     */
    GO2CPP_KINLINE_NOINLINE void PushFrontNewBlock() {
        if (m_map_start == 0) {
            ReallocateMap();
        }
        const size_type previous = m_map_start - 1;
        if (m_map[previous] == nullptr) {
            Block* block = AllocBlock();
            m_map[previous] = block;
        }
        m_map_start = previous;
        m_start_block = m_map[previous];
        m_start_offset = N * 2;
        m_start_ptr = reinterpret_cast<T*>(m_start_block) + N * 2;
    }

    /**
     * @brief 块地图 2x 扩容；旧指针居中搬迁，元素地址不变。
     *
     * @note 对应 `_M_reallocate_map`：只搬 `Block*` 指针，不搬 `T` 对象。
     *       新尺寸会持续翻倍，直到居中搬迁后的 `m_map_finish` 仍留有一格
     *       （大档 2048 元素一次扩到 32，而不是 8→16→32 两次分配）。
     */
    GO2CPP_KINLINE_NOINLINE void ReallocateMap() {
        size_type new_size = m_map_size * 2;
        size_type shift = (new_size - m_map_size) / 2;
        while (m_map_finish + shift + 1 >= new_size) {
            new_size *= 2;
            shift = (new_size - m_map_size) / 2;
        }
        Block** new_map = AllocMap(new_size);
        // 必须搬迁**整个**旧地图，不能只搬 [m_map_start, m_map_finish]：
        // pop_front/pop_back 会把活动区间收窄，区间外仍可能挂着已分配块
        // （尤其是内联块与尚未释放的堆块）。只搬活动区间会丢掉这些指针，
        // 造成块泄漏（ASan 曾报 4094 个 512B 块未释放）。
        for (size_type i = 0; i < m_map_size; ++i) {
            new_map[shift + i] = m_map[i];
        }
        FreeMap(m_map);
        m_map = new_map;
        m_map_size = new_size;
        m_map_start += shift;
        m_map_finish += shift;
        m_start_block = m_map[m_map_start];
        m_finish_block = m_map[m_map_finish];
    }

    /// @brief 释放地图与全部堆块，回到纯内联（调用时 m_size 必须为 0）。
    ///
    /// @note 必须遍历**整个**地图，不能只遍历 `[m_map_start, m_map_finish]`：
    ///       `pop_back` 会让 `m_map_finish` 回退、`pop_front` 会让
    ///       `m_map_start` 前进，已经弹出的块仍在区间外持有堆内存。只遍历
    ///       收窄后的区间会泄漏这些块（ASan 可检出，长期运行会把 page fault
    ///       放大到 5x 慢）。
    GO2CPP_KINLINE_NOINLINE void ReleaseMap() noexcept {
        for (size_type i = 0; i < m_map_size; ++i) {
            Block* block = m_map[i];
            if (block != nullptr && block != m_inline) {
                FreeBlock(block);
            }
        }
        FreeMap(m_map);
        m_map = nullptr;
        m_map_size = 0;
        m_map_start = 0;
        m_map_finish = 0;
        m_start_block = nullptr;
        m_start_ptr = nullptr;
        m_finish_block = nullptr;
        m_finish_begin = nullptr;
        m_finish_ptr = nullptr;
        m_finish_end = nullptr;
        m_start_offset = 0;
        m_inline_head = 0;
        m_size = 0;
    }

    void MoveFrom(KInlineDeque& other) {
        try {
            for (T& value : other) {
                push_back(std::move(value));
            }
        } catch (...) {
            clear();
            throw;
        }
        other.clear();
    }

    Storage m_inline[N * 2];    ///< 内联块（纯内联只用前 N 个；进地图后整块 2N 可用）
    Block** m_map = nullptr;    ///< 块地图；nullptr 表示纯内联
    Block* m_start_block = nullptr;  ///< 首元素所在块
    Block* m_finish_block = nullptr; ///< 尾块
    T* m_start_ptr = nullptr;        ///< 首元素地址（地图模式游标）
    T* m_finish_begin = nullptr;     ///< 尾块首元素地址
    T* m_finish_ptr = nullptr;       ///< 尾元素之后的位置（快路径游标）
    T* m_finish_end = nullptr;       ///< 尾块尾后地址
    size_type m_map_size = 0;   ///< 地图节点数
    size_type m_map_start = 0;  ///< 首元素所在块的地图下标
    size_type m_map_finish = 0; ///< 尾块的地图下标
    size_type m_start_offset = 0;  ///< 首元素在首块内的偏移
    size_type m_inline_head = 0;   ///< 纯内联模式的逻辑队首
    size_type m_size = 0;          ///< 元素总数

    /**
     * @brief 随机访问迭代器：持容器指针 + 逻辑下标，`operator*` 走 `operator[]`。
     */
    template <bool IsConst>
    class BasicIterator {
    public:
        using iterator_category = std::random_access_iterator_tag;
        using value_type = T;
        using difference_type = std::ptrdiff_t;
        using reference = typename std::conditional<IsConst, const T&, T&>::type;
        using pointer = typename std::conditional<IsConst, const T*, T*>::type;

        BasicIterator() noexcept : m_owner(nullptr), m_index(0) {}

        template <bool OtherConst,
                  typename std::enable_if<IsConst && !OtherConst, int>::type = 0>
        BasicIterator(const BasicIterator<OtherConst>& other) noexcept
            : m_owner(other.m_owner), m_index(other.m_index) {}

        reference operator*() const { return (*m_owner)[m_index]; }
        pointer operator->() const { return &(*m_owner)[m_index]; }
        reference operator[](difference_type offset) const {
            return (*m_owner)[static_cast<size_type>(
                static_cast<difference_type>(m_index) + offset)];
        }

        BasicIterator& operator++() noexcept {
            ++m_index;
            return *this;
        }
        BasicIterator operator++(int) noexcept {
            BasicIterator copy(*this);
            ++m_index;
            return copy;
        }
        BasicIterator& operator--() noexcept {
            --m_index;
            return *this;
        }
        BasicIterator operator--(int) noexcept {
            BasicIterator copy(*this);
            --m_index;
            return copy;
        }
        BasicIterator& operator+=(difference_type offset) noexcept {
            m_index = static_cast<size_type>(
                static_cast<difference_type>(m_index) + offset);
            return *this;
        }
        BasicIterator& operator-=(difference_type offset) noexcept {
            return *this += -offset;
        }
        friend BasicIterator operator+(BasicIterator it, difference_type offset) noexcept {
            it += offset;
            return it;
        }
        friend BasicIterator operator+(difference_type offset, BasicIterator it) noexcept {
            it += offset;
            return it;
        }
        friend BasicIterator operator-(BasicIterator it, difference_type offset) noexcept {
            it -= offset;
            return it;
        }
        friend difference_type operator-(const BasicIterator& lhs,
                                         const BasicIterator& rhs) noexcept {
            return static_cast<difference_type>(lhs.m_index) -
                   static_cast<difference_type>(rhs.m_index);
        }
        friend bool operator==(const BasicIterator& lhs,
                               const BasicIterator& rhs) noexcept {
            return lhs.m_index == rhs.m_index;
        }
        friend bool operator!=(const BasicIterator& lhs,
                               const BasicIterator& rhs) noexcept {
            return !(lhs == rhs);
        }
        friend bool operator<(const BasicIterator& lhs,
                              const BasicIterator& rhs) noexcept {
            return lhs.m_index < rhs.m_index;
        }
        friend bool operator<=(const BasicIterator& lhs,
                               const BasicIterator& rhs) noexcept {
            return lhs.m_index <= rhs.m_index;
        }
        friend bool operator>(const BasicIterator& lhs,
                              const BasicIterator& rhs) noexcept {
            return lhs.m_index > rhs.m_index;
        }
        friend bool operator>=(const BasicIterator& lhs,
                               const BasicIterator& rhs) noexcept {
            return lhs.m_index >= rhs.m_index;
        }

    private:
        template <bool>
        friend class BasicIterator;
        friend class KInlineDeque;
        using Owner = typename std::conditional<IsConst, const KInlineDeque*,
                                                KInlineDeque*>::type;
        BasicIterator(Owner owner, size_type index) noexcept
            : m_owner(owner), m_index(index) {}

        Owner m_owner;
        size_type m_index;
    };
};

#undef GO2CPP_KINLINE_NOINLINE

}  // namespace go2cpp::container
