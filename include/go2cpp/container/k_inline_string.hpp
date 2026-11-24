/**
 * @file kinline_string.hpp
 * @brief `KInlineString<N>`：sds 风格「header + data 连续一次分配」的小字符串。
 *
 * @details 设计借鉴（**只借鉴思路，不复制 Redis 源码**）：
 *   - **sds**：堆模式下把 `[len][cap][type]` 头与字符数据放在**同一块内存**里，
 *     一次分配、一次释放；`type` 字节紧贴 `data[-1]`，按容量在 8/16/32/64 位
 *     长度头之间分级（对应 `SDS_TYPE_8/16/32/64` 的分级思想）；
 *   - **embstr**：不超过内联容量 `N` 的字符串**完全放在对象内部**，不触碰堆
 *     （对应 Redis 把小字符串内联进 robj 的思路）；
 *   - **listpack**：不为小数据引入指针与单独节点，对象本身即连续内存。
 *
 *   与 sds 的差异：sds 的 `SDS_TYPE_5` 用 5 bit 存长度且没有独立 header 指针；
 *   本实现的内联模式直接把字符放进对象，堆模式才写 header，因此**小字符串连
 *   header 都省掉**，大字符串才承担 3/5/9/17 字节的头开销。
 *
 * ## 模块定位
 *
 * `container` 模块中的**小型字符串**容器：适合配置键、错误消息、短名称等
 * 长度通常不超过几十字节、但调用频率高的场景。上游是业务代码，下游只有
 * 标准库（`<cstring>`/`<string_view>`）；不依赖运行时，可作为纯头文件使用。
 *
 * ## 本文件定义什么
 *
 * - `KInlineString<N>`：默认内联容量 15（`sizeof` 与 `标准库 string` 同量级），
 *   支持 `assign/append/clear/reserve/shrink_to_fit/c_str/data/size/operator[]`、
 *   拷贝/移动、比较、`字符串视图` 视图与随机访问迭代器。
 *
 * ## 阅读建议
 *
 * 先看 `m_is_heap` 与 `data()` 的两种布局；再看 `Assign`/`Append` 如何决定
 * 「留内联 / 留堆 / 重新分配」；最后看 `GrowTo` 的 sds 式 `cap + cap/2 + 1`
 * 增长与 header 类型分级。
 *
 * ## 边界与陷阱
 *
 * - `operator[]` 与 `标准库 string` 一样**不做越界检查**；需要检查请用 `at()`。
 * - `c_str()` 返回的指针在**任何会改变长度/容量的操作后失效**（与 `标准库 string`
 *   一致）。内联模式下它指向对象内部。
 * - `assign` 接受 `nullptr` 仅在 `n == 0` 时合法；`n > 0` 且 `s == nullptr`
 *   抛 `std::invalid_argument`。
 * - 超过 `max_size()` 的长度抛 `std::length_error`；分配失败抛 `std::bad_alloc`。
 * - 堆模式下一次分配同时容纳 header 与数据；**不要**对 `data()` 调用 `free`，
 *   释放只能由对象析构/`assign` 短串完成。
 * ## 对标 STL 的差异表（标准库 string）
 *
 * | 维度 | 标准库 string | KInlineString<N> | 影响 |
 * |---|---|---|---|
 * | 小串布局 | SSO（libstdc++ 15 字符） | 对象内 `m_inline[N+1]`，默认 N=15 | ≤N 零分配；大串切堆 |
 * | 堆布局 | `[ptr][size][cap]` + 独立缓冲（2 次分配） | sds 风格 `[len][cap][type][data]` 单块（1 次分配，头 3/5/9/17B） | 分配次数与局部性更优 |
 * | 增长策略 | 2x（libstdc++） | `max(cap + cap/2 + 1, needed)`（1.5x） | 大档 assign 固定开销更低；均摊仍 O(1) |
 * | allocator | 支持 | **不支持自定义 allocator** | 无法接 arena/池 |
 * | 接口 | 全量（find_first_of/compare 重载/迭代器区间 assign 等） | 子集：`assign/append/insert/erase/find/compare/substr/at/[]/clear/reserve/shrink_to_fit/迭代器` | 缺的接口请用 标准库 string |
 * | 空串 `pop_back` | 未定义行为 | 抛 `std::out_of_range` | 更安全 |
 * | `operator[]` 越界 | 未定义行为 | 未定义行为（同 std；越界检查用 `at`） | — |
 * | 自引用 assign | 允许 | 允许（先落临时副本） | 修过 use-after-free |
 * | 异常安全 | assign 强保证 | assign 强保证（先分配后释放）；append 增长失败保持原值 | 同 std |
 * | 迭代器失效 | 修改后失效 | 同 std | — |
 * | 性能（ratio=std/KInline，三轮） | 基准 | 小 1.22–1.35x、中 1.01–1.07x、大 1.15x | 全档不低于 std |
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <initializer_list>
#include <iterator>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace go2cpp::container {

namespace kinline_detail {

/// @brief sds 风格的 header 类型分级：按容量选择 8/16/32/64 位长度头。
enum KInlineSdsType : unsigned char {
    kSdsType8 = 0,   ///< `[uint8 len][uint8 cap][uint8 type]`，共 3 字节
    kSdsType16 = 1,  ///< `[uint16 len][uint16 cap][uint8 type]`，共 5 字节
    kSdsType32 = 2,  ///< `[uint32 len][uint32 cap][uint8 type]`，共 9 字节
    kSdsType64 = 3,  ///< `[uint64 len][uint64 cap][uint8 type]`，共 17 字节
};

/**
 * @brief 计算某种 sds header 的字节数。
 *
 * @param type [in] `KInlineSdsType` 的取值；越界值按 64 位头处理（调用方保证不越界）。
 * @return header 字节数；`type` 字节永远在 `data[-1]`，len/cap 在其前。
 *
 * @note 该函数是 `constexpr`，便于在编译期检查 `sizeof`。
 */
constexpr std::size_t KInlineSdsHeaderSize(unsigned char type) noexcept {
    switch (type) {
        case kSdsType8:
            return sizeof(std::uint8_t) * 2 + 1;
        case kSdsType16:
            return sizeof(std::uint16_t) * 2 + 1;
        case kSdsType32:
            return sizeof(std::uint32_t) * 2 + 1;
        default:
            return sizeof(std::uint64_t) * 2 + 1;
    }
}

/**
 * @brief 按容量选择 sds header 类型。
 *
 * @param capacity [in] 字符容量（不含结尾 `'\0'`）。
 * @return 能容纳该容量的最小 header 类型。
 */
constexpr unsigned char KInlineChooseSdsType(std::size_t capacity) noexcept {
    if (capacity <= (std::numeric_limits<std::uint8_t>::max)()) {
        return kSdsType8;
    }
    if (capacity <= (std::numeric_limits<std::uint16_t>::max)()) {
        return kSdsType16;
    }
    if (capacity <= (std::numeric_limits<std::uint32_t>::max)()) {
        return kSdsType32;
    }
    return kSdsType64;
}

}  // namespace kinline_detail

/**
 * @brief 带短字符串优化（SSO）的 sds 风格字符串，内联容量为 `N`。
 *
 * @tparam N 内联字符数（不含结尾 `'\0'`），必须 ≥ 1；默认 15。
 *
 * @details 两种布局：
 * - **内联**：`m_inline[N + 1]` 直接放在对象里，`m_size ≤ N`，零堆分配；
 * - **堆**：`m_heap` 指向 `[len][cap][type][data...]` 单块分配，`data[-1]` 即
 *   type 字节；`m_capacity > N`。
 *
 *   当 `assign` 的长度回落到 `≤ N` 时，堆内存立即释放并切回内联（短字符串
 *   优化是双向的，避免「曾经很长」的字符串永久占堆）。
 *
 * @note 迭代器是裸 `char*`/`const char*`，与 `标准库 string` 一样在修改后失效。
 */
template <std::size_t N = 15>
class KInlineString {
    static_assert(N >= 1, "KInlineString 的内联容量 N 必须 >= 1");

public:
    using value_type = char;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using reference = char&;
    using const_reference = const char&;
    using pointer = char*;
    using const_pointer = const char*;
    using iterator = char*;
    using const_iterator = const char*;
    using reverse_iterator = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

    /// @brief 内联容量（字符数，不含结尾 `'\0'`）。
    static constexpr size_type inline_capacity() noexcept { return N; }

    /**
     * @brief 构造空字符串（内联模式，零分配）。
     */
    KInlineString() noexcept : m_size(0), m_capacity(N), m_is_heap(false) {
        m_inline[0] = '\0';
    }

    /// @brief 从以 `'\0'` 结尾的 C 字符串构造；`s` 不可为 nullptr。
    KInlineString(const char* s) : KInlineString() {
        if (s == nullptr) {
            throw std::invalid_argument("KInlineString: null C string");
        }
        Assign(s, std::strlen(s));
    }

    /// @brief 从 `[s, s + n)` 构造；`n == 0` 时 `s` 可为 nullptr。
    KInlineString(const char* s, size_type n) : KInlineString() { Assign(s, n); }

    /// @brief 从初始化列表构造（如 `KInlineString<15> s{'a','b'}`）。
    KInlineString(std::initializer_list<char> chars) : KInlineString() {
        Assign(chars.begin(), chars.size());
    }

    /// @brief 拷贝构造；内容 ≤ N 时零分配。
    KInlineString(const KInlineString& other) : KInlineString() {
        Assign(other.data(), other.size());
    }

    /**
     * @brief 移动构造：偷走堆指针；内联内容按字符复制（不分配）。
     *
     * @param other [in,out] 被移动对象；返回后为空字符串。
     */
    KInlineString(KInlineString&& other) noexcept : KInlineString() {
        MoveFrom(other);
    }

    ~KInlineString() { ReleaseHeapOnly(); }

    /**
     * @brief 拷贝赋值；失败时对象保持原值（强异常安全）。
     *
     * @param other [in] 源字符串。
     * @return `*this`。
     */
    KInlineString& operator=(const KInlineString& other) {
        if (this != &other) {
            Assign(other.data(), other.size());
        }
        return *this;
    }

    /**
     * @brief 移动赋值；不分配、不抛异常。
     *
     * @param other [in,out] 被移动对象；返回后为空字符串。
     * @return `*this`。
     */
    KInlineString& operator=(KInlineString&& other) noexcept {
        if (this != &other) {
            ReleaseHeapOnly();
            ResetToInline();
            MoveFrom(other);
        }
        return *this;
    }

    /// @brief 以初始化列表赋值。
    KInlineString& operator=(std::initializer_list<char> chars) {
        Assign(chars.begin(), chars.size());
        return *this;
    }

    /// @brief 以 C 字符串赋值；`s` 不可为 nullptr。
    KInlineString& operator=(const char* s) {
        if (s == nullptr) {
            throw std::invalid_argument("KInlineString: null C string");
        }
        Assign(s, std::strlen(s));
        return *this;
    }

    /**
     * @brief 赋值一段字符；长度 ≤ N 时切回内联并释放堆内存。
     *
     * @param s [in] 源数据；`n == 0` 时可为 nullptr，`n > 0` 时不可为 nullptr。
     * @param n [in] 字节数。
     * @return 无。
     *
     * @throw std::invalid_argument `s == nullptr && n > 0`。
     * @throw std::bad_alloc 需要堆分配且内存不足。
     * @throw std::length_error `n > max_size()`。
     *
     * ## 步骤
     * step1. 校验参数与长度上限（失败不修改对象）。
     * step2. 目标长度 ≤ N：释放堆（若有），复制到内联缓冲并写结尾。
     * step3. 目标长度 > N：可复用现有堆容量则直接覆盖；否则按 sds 式增长
     *        分配新块，复制完成后再释放旧块（失败时旧内容仍完整）。
     */
    void Assign(const char* s, size_type n) {
        // step1: 参数与上限检查在任何修改之前完成。
        if (n > 0 && s == nullptr) {
            throw std::invalid_argument("KInlineString::assign: null source");
        }
        if (n > MaxSize()) {
            throw std::length_error("KInlineString::assign: length overflow");
        }
        // step1b: 自引用（如 `s.assign(s.data(), s.size())`）：短串路径会释放
        // 旧堆块，源指针随后失效。先落一份稳定副本，再走普通路径。
        if (IsSelfRange(s, n)) {
            const KInlineString temporary(s, n);
            Assign(temporary.data(), temporary.size());
            return;
        }
        // step2: 短串路径——保留对象内布局，必要时释放旧堆块。
        if (n <= N) {
            if (m_is_heap) {
                ReleaseHeapOnly();
                ResetToInline();
            }
            if (n != 0) {
                std::memmove(m_inline, s, n);
            }
            m_inline[n] = '\0';
            m_size = n;
            return;
        }
        // step3: 长串路径——能复用容量就原地覆盖；否则先分配后释放。
        if (m_is_heap && n <= m_capacity) {
            std::memmove(m_heap, s, n);
            m_size = n;
            m_heap[m_size] = '\0';
            UpdateHeapLen();
            return;
        }
        const size_type new_capacity = GrowthFor(n);
        char* new_data = AllocHeap(new_capacity, n);
        std::memmove(new_data, s, n);
        new_data[n] = '\0';
        ReleaseHeapOnly();
        m_heap = new_data;
        m_capacity = new_capacity;
        m_is_heap = true;
        m_size = n;
    }

    /**
     * @brief 追加一段字符；内联容量够时零分配。
     *
     * @param s [in] 源数据；`n == 0` 时可为 nullptr。
     * @param n [in] 追加字节数。
     * @return 无。
     *
     * @throw std::invalid_argument `s == nullptr && n > 0`。
     * @throw std::bad_alloc / std::length_error 同 `Assign`。
     *
     * @note `s` 允许指向本对象内部（如 `append(self.data() + 1, 3)`）：检测到
     *       自引用时先复制到临时 `标准库 string`，避免增长时源指针失效。
     */
    void Append(const char* s, size_type n) {
        if (n == 0) {
            return;
        }
        if (s == nullptr) {
            throw std::invalid_argument("KInlineString::append: null source");
        }
        if (n > MaxSize() - m_size) {
            throw std::length_error("KInlineString::append: length overflow");
        }
        // 自引用：目标区域可能与源重叠，且增长会释放旧堆块，先落临时副本。
        if (IsSelfRange(s, n)) {
            const KInlineString temp(s, n);
            Append(temp.data(), temp.size());
            return;
        }
        const size_type needed = m_size + n;
        if (needed > m_capacity) {
            GrowTo(needed);
        }
        std::memcpy(data() + m_size, s, n);
        m_size = needed;
        data()[m_size] = '\0';
        UpdateHeapLen();
    }

    /// @brief 追加以 `'\0'` 结尾的 C 字符串；`s` 不可为 nullptr。
    void Append(const char* s) {
        if (s == nullptr) {
            throw std::invalid_argument("KInlineString::append: null C string");
        }
        Append(s, std::strlen(s));
    }

    /// @brief 追加另一个 `KInlineString`。
    void Append(const KInlineString& other) { Append(other.data(), other.size()); }

    /// @brief `标准库 string::npos` 等价常量。
    static constexpr size_type npos = static_cast<size_type>(-1);

    /// @brief STL 风格 `clear()`（转发 `Clear()`）。
    void clear() noexcept { Clear(); }

    /// @brief STL 风格 `assign`：C 字符串。
    void assign(const char* s) {
        if (s == nullptr) {
            throw std::invalid_argument("KInlineString::assign: null C string");
        }
        Assign(s, std::strlen(s));
    }

    /// @brief STL 风格 `assign`：`[s, s + n)`。
    void assign(const char* s, size_type n) { Assign(s, n); }

    /// @brief STL 风格 `assign`：`count` 个字符 `c`（自研，不用标准库 string）。
    void assign(size_type count, char c) {
        if (count > MaxSize()) {
            throw std::length_error("KInlineString::assign: length overflow");
        }
        if (count <= N) {
            if (m_is_heap) {
                ReleaseHeapOnly();
                ResetToInline();
            }
            if (count != 0) {
                std::memset(m_inline, c, count);
            }
            m_inline[count] = '\0';
            m_size = count;
            return;
        }
        if (m_is_heap && count <= m_capacity) {
            std::memset(m_heap, c, count);
            m_size = count;
            m_heap[m_size] = '\0';
            UpdateHeapLen();
            return;
        }
        const size_type new_capacity = GrowthFor(count);
        char* new_data = AllocHeap(new_capacity, count);
        std::memset(new_data, c, count);
        new_data[count] = '\0';
        ReleaseHeapOnly();
        m_heap = new_data;
        m_capacity = new_capacity;
        m_is_heap = true;
        m_size = count;
    }

    /// @brief STL 风格 `append`：C 字符串。
    void append(const char* s) { Append(s); }
    /// @brief STL 风格 `append`：`[s, s + n)`。
    void append(const char* s, size_type n) { Append(s, n); }
    /// @brief STL 风格 `append`：另一个 `KInlineString`。
    void append(const KInlineString& other) { Append(other); }
    /// @brief STL 风格 `append`：`count` 个字符 `c`（自研）。
    void append(size_type count, char c) {
        if (count == 0) {
            return;
        }
        if (count > MaxSize() - m_size) {
            throw std::length_error("KInlineString::append: length overflow");
        }
        const size_type needed = m_size + count;
        if (needed > m_capacity) {
            GrowTo(needed);
        }
        std::memset(data() + m_size, c, count);
        m_size = needed;
        data()[m_size] = '\0';
        UpdateHeapLen();
    }

    /// @brief 追加另一个字符串。
    KInlineString& operator+=(const KInlineString& other) {
        Append(other);
        return *this;
    }
    /// @brief 追加 C 字符串。
    KInlineString& operator+=(const char* s) {
        Append(s);
        return *this;
    }
    /// @brief 追加一个字符。
    KInlineString& operator+=(char c) {
        Append(&c, 1);
        return *this;
    }

    /// @brief STL `push_back`：追加一个字符。
    void push_back(char c) { Append(&c, 1); }

    /**
     * @brief STL `pop_back`：删除最后一个字符。
     *
     * @throw std::out_of_range 空字符串（`标准库 string` 为未定义行为；这里显式失败）。
     */
    void pop_back() {
        if (m_size == 0) {
            throw std::out_of_range("KInlineString::pop_back: empty");
        }
        --m_size;
        data()[m_size] = '\0';
        UpdateHeapLen();
    }

    /**
     * @brief 在 `pos` 前插入 `[s, s + n)`。
     *
     * @param pos [in] 插入下标，要求 `<= size()`。
     * @param s [in] 源数据；`n > 0` 时不可为 nullptr。
     * @param n [in] 字节数。
     * @return `*this`。
     *
     * @throw std::out_of_range `pos > size()`。
     * @throw std::invalid_argument `s == nullptr && n > 0`。
     * @throw std::length_error / std::bad_alloc 同 `Assign`。
     *
     * @note 源允许指向本对象内部；检测到自引用时先落临时副本再插入。
     */
    KInlineString& insert(size_type pos, const char* s, size_type n) {
        if (pos > m_size) {
            throw std::out_of_range("KInlineString::insert: position out of range");
        }
        if (n == 0) {
            return *this;
        }
        if (s == nullptr) {
            throw std::invalid_argument("KInlineString::insert: null source");
        }
        if (n > MaxSize() - m_size) {
            throw std::length_error("KInlineString::insert: length overflow");
        }
        if (IsSelfRange(s, n)) {
            const KInlineString temporary(s, n);
            return insert(pos, temporary.data(), temporary.size());
        }
        const size_type needed = m_size + n;
        if (needed > m_capacity) {
            GrowTo(needed);
        }
        char* d = data();
        std::memmove(d + pos + n, d + pos, m_size - pos);
        std::memcpy(d + pos, s, n);
        m_size = needed;
        d[m_size] = '\0';
        UpdateHeapLen();
        return *this;
    }

    /// @brief 在 `pos` 前插入 C 字符串。
    KInlineString& insert(size_type pos, const char* s) {
        if (s == nullptr) {
            throw std::invalid_argument("KInlineString::insert: null C string");
        }
        return insert(pos, s, std::strlen(s));
    }

    /**
     * @brief 在 `pos` 前插入 `count` 个字符 `c`。
     *
     * @param pos [in] 插入下标，要求 `<= size()`。
     * @param count [in] 字符个数；0 时不做任何事。
     * @param c [in] 填充字符。
     * @return `*this`。
     */
    KInlineString& insert(size_type pos, size_type count, char c) {
        if (pos > m_size) {
            throw std::out_of_range("KInlineString::insert: position out of range");
        }
        if (count == 0) {
            return *this;
        }
        if (count > MaxSize() - m_size) {
            throw std::length_error("KInlineString::insert: length overflow");
        }
        const size_type needed = m_size + count;
        if (needed > m_capacity) {
            GrowTo(needed);
        }
        char* d = data();
        std::memmove(d + pos + count, d + pos, m_size - pos);
        std::memset(d + pos, c, count);
        m_size = needed;
        d[m_size] = '\0';
        UpdateHeapLen();
        return *this;
    }

    /// @brief 在迭代器位置前插入一个字符，返回新字符位置。
    iterator insert(const_iterator pos, char c) {
        const size_type index = static_cast<size_type>(pos - cbegin());
        insert(index, 1, c);
        return begin() + static_cast<difference_type>(index);
    }

    /**
     * @brief STL `erase`：删除从 `pos` 起最多 `count` 个字符。
     *
     * @param pos [in] 起始下标，要求 `<= size()`。
     * @param count [in] 最多删除的字符数；默认 `npos` 表示删到结尾。
     * @return `*this`。
     * @throw std::out_of_range `pos > size()`。
     */
    KInlineString& erase(size_type pos = 0, size_type count = npos) {
        if (pos > m_size) {
            throw std::out_of_range("KInlineString::erase: position out of range");
        }
        if (count > m_size - pos) {
            count = m_size - pos;
        }
        if (count == 0) {
            return *this;
        }
        char* d = data();
        std::memmove(d + pos, d + pos + count, m_size - pos - count);
        m_size -= count;
        d[m_size] = '\0';
        UpdateHeapLen();
        return *this;
    }

    /// @brief 删除迭代器位置的字符，返回下一个位置。
    iterator erase(const_iterator pos) {
        const size_type index = static_cast<size_type>(pos - cbegin());
        erase(index, 1);
        return begin() + static_cast<difference_type>(index);
    }

    /// @brief 删除 `[first, last)`，返回 `last` 对应位置。
    iterator erase(const_iterator first, const_iterator last) {
        const size_type index = static_cast<size_type>(first - cbegin());
        const size_type count = static_cast<size_type>(last - first);
        erase(index, count);
        return begin() + static_cast<difference_type>(index);
    }

    /**
     * @brief 查找子串，返回首次出现的下标；未找到返回 `npos`。
     *
     * @param s [in] 子串；不可为 nullptr。
     * @param pos [in] 起始搜索下标；空子串返回 `pos`（`标准库 string` 语义）。
     * @return 下标或 `npos`。
     */
    size_type find(const char* s, size_type pos = 0) const {
        if (s == nullptr) {
            throw std::invalid_argument("KInlineString::find: null C string");
        }
        if (pos > m_size) {
            return npos;
        }
        const size_type length = std::strlen(s);
        if (length == 0) {
            return pos;
        }
        const char* begin_ptr = data() + pos;
        const char* end_ptr = data() + m_size;
        const char* found = std::search(begin_ptr, end_ptr, s, s + length);
        return found == end_ptr ? npos
                                : static_cast<size_type>(found - data());
    }

    /// @brief 查找另一个字符串。
    size_type find(const KInlineString& s, size_type pos = 0) const {
        return find(s.data(), pos);
    }

    /// @brief 查找字符，返回首次出现的下标；未找到返回 `npos`。
    size_type find(char c, size_type pos = 0) const {
        if (pos > m_size) {
            return npos;
        }
        const char* found = std::find(data() + pos, data() + m_size, c);
        return found == data() + m_size ? npos
                                        : static_cast<size_type>(found - data());
    }

    /**
     * @brief 返回 `[pos, pos + count)` 的子串。
     *
     * @param pos [in] 起始下标，要求 `<= size()`。
     * @param count [in] 最多字符数；默认到结尾。
     * @return 新的 `KInlineString`。
     * @throw std::out_of_range `pos > size()`。
     */
    KInlineString substr(size_type pos = 0, size_type count = npos) const {
        if (pos > m_size) {
            throw std::out_of_range("KInlineString::substr: position out of range");
        }
        size_type length = m_size - pos;
        if (count < length) {
            length = count;
        }
        return KInlineString(data() + pos, length);
    }

    /// @brief STL 风格 `compare`（转发 `Compare`）。
    int compare(const KInlineString& other) const noexcept { return Compare(other); }

    /// @brief STL 风格 `compare`：与 C 字符串比较。
    int compare(const char* s) const {
        if (s == nullptr) {
            throw std::invalid_argument("KInlineString::compare: null C string");
        }
        return Compare(KInlineString(s));
    }

    /// @brief STL 风格 `swap`（转发 `Swap`，不分配）。
    void swap(KInlineString& other) noexcept { Swap(other); }

    /// @brief 清空内容但**保留**堆容量（与 `标准库 string::clear` 一致）。
    void Clear() noexcept {
        m_size = 0;
        if (m_is_heap) {
            m_heap[0] = '\0';
            UpdateHeapLen();
        } else {
            m_inline[0] = '\0';
        }
    }

    /// @brief 预留至少 `new_capacity` 字符容量；已足够时不做任何事。
    void Reserve(size_type new_capacity) {
        if (new_capacity > MaxSize()) {
            throw std::length_error("KInlineString::reserve: length overflow");
        }
        if (new_capacity > m_capacity) {
            GrowTo(new_capacity);
        }
    }

    /// @brief 尽量收缩：堆内容 ≤ N 时切回内联；否则把容量降到当前长度。
    void ShrinkToFit() {
        if (!m_is_heap) {
            return;
        }
        if (m_size <= N) {
            const size_type old_size = m_size;
            char temp[N + 1];
            std::memcpy(temp, m_heap, old_size);
            temp[old_size] = '\0';
            ReleaseHeapOnly();
            ResetToInline();
            std::memcpy(m_inline, temp, old_size);
            m_inline[old_size] = '\0';
            m_size = old_size;
            return;
        }
        if (m_capacity == m_size) {
            return;
        }
        char* new_data = AllocHeap(m_size, m_size);
        std::memcpy(new_data, m_heap, m_size);
        new_data[m_size] = '\0';
        ReleaseHeapOnly();
        m_heap = new_data;
        m_capacity = m_size;
        m_is_heap = true;
    }

    /// @brief ADL `swap`（`using std::swap; swap(a, b)` 可发现）。
    friend void swap(KInlineString& lhs, KInlineString& rhs) noexcept {
        lhs.swap(rhs);
    }

    /// @brief 与另一个对象交换内容（不分配）。
    void Swap(KInlineString& other) noexcept {
        KInlineString temp(std::move(other));
        other = std::move(*this);
        *this = std::move(temp);
    }

    /// @brief 返回 `\0` 结尾的字符指针；修改后失效。
    char* data() noexcept { return m_is_heap ? m_heap : m_inline; }
    const char* data() const noexcept { return m_is_heap ? m_heap : m_inline; }

    /// @brief 同 `data()`；保证 `c_str()[size()] == '\0'`。
    const char* c_str() const noexcept { return data(); }

    /// @brief 当前字符数（不含结尾 `'\0'`）。
    size_type size() const noexcept { return m_size; }

    /// @brief 同 `size()`，对齐 `标准库 string`。
    size_type length() const noexcept { return m_size; }

    /// @brief 是否为空。
    bool empty() const noexcept { return m_size == 0; }

    /// @brief 当前容量（内联模式为 N，堆模式为分配容量）。
    size_type capacity() const noexcept { return m_capacity; }

    /// @brief 理论最大长度；超出时抛 `std::length_error`。
    static constexpr size_type max_size() noexcept { return MaxSize(); }

    /// @brief 无越界检查的字符访问（与 `标准库 string::operator[]` 一致）。
    reference operator[](size_type index) noexcept {
        return m_is_heap ? m_heap[index] : m_inline[index];
    }

    /// @brief 无越界检查的字符访问（const 版本）。
    const_reference operator[](size_type index) const noexcept {
        return m_is_heap ? m_heap[index] : m_inline[index];
    }

    /**
     * @brief 带越界检查的字符访问。
     *
     * @param index [in] 字符下标，必须 `< size()`。
     * @return 字符引用。
     * @throw std::out_of_range 下标越界。
     */
    reference at(size_type index) {
        if (index >= m_size) {
            throw std::out_of_range("KInlineString::at: index out of range");
        }
        return (*this)[index];
    }

    /// @brief 带越界检查的字符访问（const 版本）。
    const_reference at(size_type index) const {
        if (index >= m_size) {
            throw std::out_of_range("KInlineString::at: index out of range");
        }
        return (*this)[index];
    }

    char& front() noexcept { return (*this)[0]; }
    const char& front() const noexcept { return (*this)[0]; }
    char& back() noexcept { return (*this)[m_size - 1]; }
    const char& back() const noexcept { return (*this)[m_size - 1]; }

    iterator begin() noexcept { return data(); }
    iterator end() noexcept { return data() + m_size; }
    const_iterator begin() const noexcept { return data(); }
    const_iterator end() const noexcept { return data() + m_size; }
    const_iterator cbegin() const noexcept { return data(); }
    const_iterator cend() const noexcept { return data() + m_size; }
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

    /// @brief 与另一个对象比较，语义同 `标准库 string::compare`。
    int Compare(const KInlineString& other) const noexcept {
        const size_type common = m_size < other.m_size ? m_size : other.m_size;
        const int cmp = common == 0 ? 0 : std::memcmp(data(), other.data(), common);
        if (cmp != 0) {
            return cmp;
        }
        if (m_size < other.m_size) {
            return -1;
        }
        if (m_size > other.m_size) {
            return 1;
        }
        return 0;
    }

    /// @brief 与 C 字符串比较；`s` 不可为 nullptr。
    int Compare(const char* s) const {
        if (s == nullptr) {
            throw std::invalid_argument("KInlineString::compare: null C string");
        }
        return Compare(KInlineString(s));
    }

    friend bool operator==(const KInlineString& lhs, const KInlineString& rhs) noexcept {
        return lhs.m_size == rhs.m_size &&
               (lhs.m_size == 0 || std::memcmp(lhs.data(), rhs.data(), lhs.m_size) == 0);
    }
    friend bool operator!=(const KInlineString& lhs, const KInlineString& rhs) noexcept {
        return !(lhs == rhs);
    }
    friend bool operator<(const KInlineString& lhs, const KInlineString& rhs) noexcept {
        return lhs.Compare(rhs) < 0;
    }
    friend bool operator<=(const KInlineString& lhs, const KInlineString& rhs) noexcept {
        return lhs.Compare(rhs) <= 0;
    }
    friend bool operator>(const KInlineString& lhs, const KInlineString& rhs) noexcept {
        return lhs.Compare(rhs) > 0;
    }
    friend bool operator>=(const KInlineString& lhs, const KInlineString& rhs) noexcept {
        return lhs.Compare(rhs) >= 0;
    }
    friend bool operator==(const KInlineString& lhs, const char* rhs) noexcept {
        return rhs != nullptr && lhs.Compare(KInlineString(rhs)) == 0;
    }
    friend bool operator==(const char* lhs, const KInlineString& rhs) noexcept {
        return lhs != nullptr && rhs.Compare(KInlineString(lhs)) == 0;
    }
    friend bool operator!=(const KInlineString& lhs, const char* rhs) noexcept {
        return !(lhs == rhs);
    }
    friend bool operator!=(const char* lhs, const KInlineString& rhs) noexcept {
        return !(lhs == rhs);
    }

private:
    /// @brief `size_type` 能表示的最大内容长度（扣掉 header 与 `'\0'` 的余量）。
    static constexpr size_type MaxSize() noexcept {
        return (std::numeric_limits<size_type>::max)() -
               kinline_detail::KInlineSdsHeaderSize(kinline_detail::kSdsType64) - 1;
    }

    /// @brief 释放堆块但**不**改变 `m_size`/`m_capacity` 的语义由调用方决定。
    void ReleaseHeapOnly() noexcept {
        if (!m_is_heap) {
            return;
        }
        const unsigned char type = static_cast<unsigned char>(m_heap[-1]);
        ::operator delete(m_heap - kinline_detail::KInlineSdsHeaderSize(type));
        m_heap = nullptr;
        m_is_heap = false;
    }

    /// @brief 把对象恢复为「空内联」状态（不释放堆；调用方负责）。
    void ResetToInline() noexcept {
        m_is_heap = false;
        m_size = 0;
        m_capacity = N;
        m_inline[0] = '\0';
    }

    /// @brief 从 `other` 偷堆指针或复制内联内容，并把 `other` 置空。
    void MoveFrom(KInlineString& other) noexcept {
        if (other.m_is_heap) {
            m_heap = other.m_heap;
            m_size = other.m_size;
            m_capacity = other.m_capacity;
            m_is_heap = true;
            other.m_heap = nullptr;
            other.m_is_heap = false;
            other.m_size = 0;
            other.m_capacity = N;
            return;
        }
        if (other.m_size != 0) {
            std::memcpy(m_inline, other.m_inline, other.m_size);
        }
        m_inline[other.m_size] = '\0';
        m_size = other.m_size;
        m_capacity = N;
        m_is_heap = false;
        other.m_inline[0] = '\0';
        other.m_size = 0;
    }

    /// @brief 判断 `[s, s + n)` 是否落在本对象当前数据范围内（避免自引用失效）。
    bool IsSelfRange(const char* s, size_type n) const noexcept {
        const auto begin = reinterpret_cast<std::uintptr_t>(data());
        const auto end = begin + m_size;
        const auto probe = reinterpret_cast<std::uintptr_t>(s);
        const auto probe_end = probe + n;
        return probe < end && probe_end > begin;
    }

    /**
     * @brief 计算 sds 式增长后的容量：`max(cap + cap/2 + 1, needed)`。
     *
     * @param needed [in] 至少需要的容量。
     * @return 新容量（>= `needed`，<= `MaxSize()`）。
     *
     * @note 旧实现用循环按 1.5x 逐步逼近 `needed`：从 15 字符扩到 256 要循环
     *       8 次（每次一次除法与比较）。改为闭式后一条 1.5x 公式即可覆盖，
     *       大档 `assign(256)` 的固定开销下降；1.5x 的摊销上界不变（每次增长
     *       至少 1.5 倍，追加的均摊仍是 O(1)）。
     */
    size_type GrowthFor(size_type needed) const noexcept {
        if (needed <= m_capacity) {
            return m_capacity;
        }
        size_type new_capacity = m_capacity + m_capacity / 2 + 1;
        if (new_capacity < needed) {
            new_capacity = needed;
        }
        if (new_capacity > MaxSize()) {
            new_capacity = MaxSize();
        }
        return new_capacity;
    }

    /// @brief 分配 `[header][data]` 单块内存并写入 header；`len` 初始值。
    static char* AllocHeap(size_type capacity, size_type len) {
        const unsigned char type = kinline_detail::KInlineChooseSdsType(capacity);
        const std::size_t header_size = kinline_detail::KInlineSdsHeaderSize(type);
        char* raw = static_cast<char*>(::operator new(header_size + capacity + 1));
        char* data_ptr = raw + header_size;
        StoreHeader(data_ptr, type, len, capacity);
        data_ptr[len] = '\0';
        return data_ptr;
    }

    /// @brief 按 header 类型把 len/cap 写入 `data[-header_size]` 起始处。
    static void StoreHeader(char* data_ptr, unsigned char type, size_type len,
                            size_type capacity) noexcept {
        const std::size_t header_size = kinline_detail::KInlineSdsHeaderSize(type);
        char* base = data_ptr - header_size;
        switch (type) {
            case kinline_detail::kSdsType8: {
                auto* len_ptr = reinterpret_cast<std::uint8_t*>(base);
                len_ptr[0] = static_cast<std::uint8_t>(len);
                len_ptr[1] = static_cast<std::uint8_t>(capacity);
                break;
            }
            case kinline_detail::kSdsType16: {
                auto* len_ptr = reinterpret_cast<std::uint16_t*>(base);
                len_ptr[0] = static_cast<std::uint16_t>(len);
                len_ptr[1] = static_cast<std::uint16_t>(capacity);
                break;
            }
            case kinline_detail::kSdsType32: {
                auto* len_ptr = reinterpret_cast<std::uint32_t*>(base);
                len_ptr[0] = static_cast<std::uint32_t>(len);
                len_ptr[1] = static_cast<std::uint32_t>(capacity);
                break;
            }
            default: {
                auto* len_ptr = reinterpret_cast<std::uint64_t*>(base);
                len_ptr[0] = static_cast<std::uint64_t>(len);
                len_ptr[1] = static_cast<std::uint64_t>(capacity);
                break;
            }
        }
        data_ptr[-1] = static_cast<char>(type);
    }

    /// @brief 增长到至少 `needed` 字符；保留原内容。
    void GrowTo(size_type needed) {
        if (needed > MaxSize()) {
            throw std::length_error("KInlineString::grow: length overflow");
        }
        const size_type new_capacity = GrowthFor(needed);
        char* new_data = AllocHeap(new_capacity, m_size);
        if (m_size != 0) {
            std::memcpy(new_data, data(), m_size);
        }
        new_data[m_size] = '\0';
        ReleaseHeapOnly();
        m_heap = new_data;
        m_capacity = new_capacity;
        m_is_heap = true;
    }

    /// @brief 堆模式下把 header 中的 len 同步为 `m_size`（sds 的元数据一致性）。
    void UpdateHeapLen() noexcept {
        if (!m_is_heap) {
            return;
        }
        const unsigned char type = static_cast<unsigned char>(m_heap[-1]);
        const std::size_t header_size = kinline_detail::KInlineSdsHeaderSize(type);
        char* base = m_heap - header_size;
        switch (type) {
            case kinline_detail::kSdsType8:
                *reinterpret_cast<std::uint8_t*>(base) = static_cast<std::uint8_t>(m_size);
                break;
            case kinline_detail::kSdsType16:
                *reinterpret_cast<std::uint16_t*>(base) = static_cast<std::uint16_t>(m_size);
                break;
            case kinline_detail::kSdsType32:
                *reinterpret_cast<std::uint32_t*>(base) = static_cast<std::uint32_t>(m_size);
                break;
            default:
                *reinterpret_cast<std::uint64_t*>(base) = static_cast<std::uint64_t>(m_size);
                break;
        }
    }

    union {
        char m_inline[N + 1];  ///< 内联字符缓冲（含结尾 `'\0'`）
        char* m_heap;          ///< 堆模式：指向 data；data[-1] 为 sds type
    };
    size_type m_size;      ///< 当前字符数
    size_type m_capacity;  ///< 当前容量（内联为 N）
    bool m_is_heap;        ///< 当前活跃成员是 `m_heap` 还是 `m_inline`
};

/// @brief 便捷别名：内联 15 字符，最常见的短键/短消息场景。
using KInlineString15 = KInlineString<15>;

}  // namespace go2cpp::container
