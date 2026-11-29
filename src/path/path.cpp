/**
 * @file path.cpp
 * @brief `go2cpp::path`（Go `path` 包对应实现）。
 *
 * @author DeepSeek Harness
 * @date 2026-10-18
 * @copyright BSD-3-Clause（移植自 Go 标准库，详见 path.hpp 的来源说明）
 */

/**
 * ## 模块定位（补充）
 *
 * 本文件是 `go2cpp::path` 纯词法 API 的实现层：被 `Filepath`（Linux）转发，
 * 被 `tests/path/test_path.cpp` 直接验证。它不链接 `os`/`config`/`log`，也不
 * 创建线程，因此任何模块都可以安全地在静态初始化期调用。
 *
 * ## 本文件定义什么
 *
 * - `LazyBuffer`：Go `lazybuf` 的无分配/惰性物化版本，只服务 `Clean`；
 * - `Clean`：单遍扫描 + `..` 回溯，是 `Join`/`Dir` 的共同底座；
 * - `Split`/`Ext`/`Base`/`Dir`/`IsAbs`/`JoinElements`/`Join`：薄封装；
 * - `MatchChecked`/`Match`：转发到 `match_impl.hpp` 的 chunk/star 扫描。
 *
 * ## 阅读建议
 *
 * 先看 `LazyBuffer` 的三个操作（`Append`/`Rewind`/`Index`），再看 `Clean` 的
 * 主循环 —— `dotdot` 是理解「前导 `..` 为什么保留」的关键不变量；最后看
 * `JoinElements` 为何在 `size == 0` 时直接返回空串。
 *
 * ## 边界与陷阱
 *
 * - 全部按字节处理，不校验 UTF-8；`MatchChecked` 才按 rune 计 `?`；
 * - `Clean` 的回退只到 `dotdot`，越过它会错误吞掉前导 `..`；
 * - `JoinElements` 先保留中间空元素产生的 `/`，统一交给 `Clean` 收敛。
 */
#include "go2cpp/path/path.hpp"

#include "match_impl.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

namespace go2cpp::path {

namespace {

/**
 * @brief Go `path.lazybuf` 的 C++ 版本：输出与输入前缀相同时不分配内存。
 *
 * @details Clean 的绝大多数调用都不需要改动路径（已规范化的路径），
 *          逐个字符比较、遇到第一个不同才拷贝，可把「已规范路径」的
 *          Clean 降到零分配。这是从 Go 上游保留的设计意图，不是过早优化：
 *          `Join` 的每一步都会调用 `Clean`，已规范化输入是常见路径。
 */
/**
 * ## 定位
 * `Clean` 的专用输出缓冲：输入已规范化时**零分配**，只有第一个不同的字节出现
 * 才把源串整体拷入 `m_buffer`。`Join` 的每一步都会调用 `Clean`，因此这是热路径。
 *
 * ## 不变量
 * - `m_buffer` 为空时，`[0, m_width)` 与 `m_source` 的前缀逐字节相同；
 * - `m_width` 永远不超过源串长度（`Rewind` 只有在可回退时才被调用）。
 */
/// Clean/Join 的共享栈缓冲容量：输出不超过 512B 时中间层不碰堆。
/// 512 覆盖绝大多数路径（Linux PATH_MAX 4096 的长尾走堆回退）。
inline constexpr std::size_t kStackCapacity = 512;

class LazyBuffer final {
  public:
    explicit LazyBuffer(std::string_view source) : m_source(source) {}

    /// 读取已写入位置 i 的字节（可能在尚未物化的 buffer 里）。
    char Index(std::size_t i) const {
        if (!m_materialized) {
            return m_source[i];  // 未物化时数据仍在源串前缀
        }
        return m_heap.empty() ? m_stack[i] : m_heap[i];
    }

    /// 追加一个字节；与源串同位置字节相同时只前进写指针。
    void Append(char c) {
        if (!m_materialized) {
            if (m_width < m_source.size() && m_source[m_width] == c) {
                ++m_width;
                return;
            }
            // 首个不同字节：只物化已输出的前缀（对齐 Go lazybuf 的
            // copy(buf, s[:w])），不再把源串尾部一并拷入。
            MaterializePrefix();
        }
        if (m_heap.empty() && m_width < kStackCapacity) {
            m_stack[m_width] = c;
            ++m_width;
            return;
        }
        if (m_heap.empty()) {
            // 先 reserve 再 assign：只分配一次，容量一次到位。
            m_heap.reserve(m_source.size() + 32);
            m_heap.assign(m_stack, kStackCapacity);
        }
        if (m_width < m_heap.size()) {
            // `..` 回溯后写指针可能落在堆缓冲中间，不能一律 push_back。
            m_heap[m_width] = c;
        } else {
            m_heap.push_back(c);
        }
        ++m_width;
    }

    /// 回退一个字节（Clean 的 `..` 回溯用）。
    void Rewind() noexcept { --m_width; }

    std::size_t Width() const noexcept { return m_width; }

    std::string Str() const {
        if (!m_materialized) {
            // 输入已规范：直接取源串前缀（Go lazybuf.string 的 s[:w]），零拷贝。
            return std::string(m_source.substr(0, m_width));
        }
        if (m_heap.empty()) {
            return std::string(m_stack, m_width);
        }
        return std::string(m_heap.data(), m_width);
    }

  private:
    /// 把 [0, m_width) 从源串拷到栈（≤512B）或堆（超出时）。
    void MaterializePrefix() {
        const std::string_view prefix = m_source.substr(0, m_width);
        if (prefix.size() <= kStackCapacity) {
            if (!prefix.empty()) {
                std::memcpy(m_stack, prefix.data(), prefix.size());
            }
        } else {
            m_heap.reserve(m_source.size() + 32);
            m_heap.assign(prefix.data(), prefix.size());
        }
        m_materialized = true;
    }

    std::string_view m_source;  ///< 源路径视图；只读，生命周期由 Clean 的调用方保证（本类不拥有）
    char m_stack[kStackCapacity];  ///< 栈输出区；未初始化，只有 [0, m_width) 有效
    std::string m_heap;  ///< 溢出 512B 才启用的堆缓冲（单个对象，仍不拥有源串）
    std::size_t m_width{0};  ///< 已输出的有效前缀长度；Append/Rewind 修改，Str 按它截取结果
    bool m_materialized{false};  ///< 是否已把源前缀拷入 stack/heap
};

}  // namespace

/**
 * @brief 用 Go 的单遍 lazybuf + `..` 回溯算法，返回与输入等价的最短路径名。
 *
 * ## 步骤
 * step1. 空串直接返回 `"."`；记录 `rooted`，初始化读指针 `r` 与回溯下界 `dotdot`；
 * step2. 连续 `/` 与 `.` 元素不产生输出，只前进 `r`；
 * step3. 遇到 `..`：能回退就退到上一个 `/`；不能回退且非根时把 `..` 写回并推进 `dotdot`；
 * step4. 普通元素：按需补 `/`，整段拷贝到输出；
 * step5. 输出为空返回 `"."`，否则返回惰性缓冲的前缀。
 *
 * ## 不变量/边界
 * `dotdot` 之前的 `..` 是「不可消解的前导 ..」；回退永远不能越过它，否则
 * `Clean("a/../../b")` 会错误得到 `"b"` 而不是 `"../b"`。
 */
std::string Clean(std::string_view path) {
    if (path.empty()) {
        return ".";
    }

    const bool rooted = path.front() == '/';
    const std::size_t n = path.size();

    // 不变量（沿用 Go 注释）：
    //   r 是下一个待读字节；w 是下一个待写位置；
    //   dotdot 是 buf 中 `..` 回溯必须停下的下标 —— 要么是前导 `/`，
    //   要么是前导 `../../..` 前缀的末尾。
    LazyBuffer out(path);
    std::size_t r = 0;
    std::size_t dotdot = 0;
    if (rooted) {
        out.Append('/');
        r = 1;
        dotdot = 1;
    }

    // step2: 跳过连续 `/` 与 `.` 元素（它们不产生输出）
    while (r < n) {
        if (path[r] == '/') {
            // 空元素
            ++r;
        } else if (path[r] == '.' && (r + 1 == n || path[r + 1] == '/')) {
            // `.` 元素
            ++r;
        // step3: `..` 回溯；dotdot 是不可越过的下界
        } else if (path[r] == '.' && r + 1 < n && path[r + 1] == '.' &&
                   (r + 2 == n || path[r + 2] == '/')) {
            // `..` 元素：回退到上一个 `/`
            r += 2;
            if (out.Width() > dotdot) {
                // 可以回退
                out.Rewind();
                while (out.Width() > dotdot && out.Index(out.Width()) != '/') {
                    out.Rewind();
                }
            } else if (!rooted) {
                // 不能回退且不是根路径：保留这个 `..` 元素。
                if (out.Width() > 0) {
                    out.Append('/');
                }
                out.Append('.');
                out.Append('.');
                dotdot = out.Width();
            }
        // step4: 真实元素整段拷贝，元素之间补 `/`
        } else {
            // 真实元素：需要时补 `/`
            if ((rooted && out.Width() != 1) || (!rooted && out.Width() != 0)) {
                out.Append('/');
            }
            while (r < n && path[r] != '/') {
                out.Append(path[r]);
                ++r;
            }
        }
    }

    // step5: 空结果归一为 `.`，与 Go / POSIX 习惯一致
    if (out.Width() == 0) {
        return ".";
    }
    return out.Str();
}

std::pair<std::string, std::string> Split(std::string_view path) {
    const std::size_t i = path.rfind('/');
    if (i == std::string_view::npos) {
        return {std::string{}, std::string(path)};
    }
    return {std::string(path.substr(0, i + 1)), std::string(path.substr(i + 1))};
}

std::string Ext(std::string_view path) {
    for (std::size_t i = path.size(); i > 0; --i) {
        const char c = path[i - 1];
        if (c == '/') {
            break;
        }
        if (c == '.') {
            return std::string(path.substr(i - 1));
        }
    }
    return {};
}

std::string Base(std::string_view path) {
    if (path.empty()) {
        return ".";
    }
    while (!path.empty() && path.back() == '/') {
        path.remove_suffix(1);
    }
    const std::size_t i = path.rfind('/');
    if (i != std::string_view::npos) {
        path.remove_prefix(i + 1);
    }
    if (path.empty()) {
        return "/";
    }
    return std::string(path);
}

std::string Dir(std::string_view path) {
    return Clean(Split(path).first);
}

bool IsAbs(std::string_view path) {
    return !path.empty() && path.front() == '/';
}

namespace {

/// @brief 判断拼接结果是否已经满足 `Clean` 的不动点，可跳过 Clean 扫描。
/// @details 只排除 `Clean` 会改写的形态：`//`、`/./`、`/../`、尾随 `/`、
///          前导 `./`/`../`、尾随 `/.` 或 `/..`。纯字符串扫描，不分配。
bool IsAlreadyClean(std::string_view s) {
    if (s.empty()) {
        return false;  // 空串 Clean 后是 "."，不能跳过
    }
    if (s == "/" || s == ".") {
        return true;
    }
    if (s.back() == '/' || (s.size() >= 2 && s[0] == '.' && s[1] == '/') ||
        (s.size() >= 2 && s[0] == '.' && s[1] == '.' &&
         (s.size() == 2 || s[2] == '/'))) {
        return false;
    }
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '/') {
            continue;
        }
        if (i + 1 < s.size() && s[i + 1] == '/') {
            return false;  // 连续斜杠
        }
        if (i + 1 < s.size() && s[i + 1] == '.') {
            if (i + 2 == s.size() || s[i + 2] == '/') {
                return false;  // 尾随 "/." 或 "/./"
            }
            if (s[i + 2] == '.' && (i + 3 == s.size() || s[i + 3] == '/')) {
                return false;  // 尾随 "/.." 或 "/../"
            }
        }
    }
    return true;
}

/// `JoinElements` 的共用实现：拼接缓冲 ≤512B 时用栈，超出才堆分配。
/// @param elems 元素范围（`initializer_list<string_view>` 或 `vector<string>`）。
/// @note 语义与 Go `path.Join` 一致：跳过空元素、中间空元素留下 `/` 交给 Clean。
template <typename Range>
std::string JoinElementsImpl(const Range& elems) {
    std::size_t size = 0;
    for (const auto& e : elems) {
        const std::string_view v{e};
        if (v.size() > std::numeric_limits<std::size_t>::max() - size) {
            return {};  // 长度和溢出：无法构造，返回空串（Go 此处会 panic）
        }
        size += v.size();
    }
    if (size == 0) {
        return {};
    }
    const std::size_t count = elems.size();
    if (size > std::numeric_limits<std::size_t>::max() - count) {
        return {};
    }
    const std::size_t joined_size = size + count - 1;

    if (joined_size <= kStackCapacity) {
        char buffer[kStackCapacity];
        std::size_t width = 0;
        for (const auto& e : elems) {
            const std::string_view v{e};
            if (width != 0 || !v.empty()) {
                if (width != 0) {
                    buffer[width++] = '/';
                }
                if (!v.empty()) {
                    std::memcpy(buffer + width, v.data(), v.size());
                    width += v.size();
                }
            }
        }
        const std::string_view joined(buffer, width);
        if (IsAlreadyClean(joined)) {
            return std::string(joined);  // 跳过 Clean：省一次扫描 + 中间层
        }
        return Clean(joined);
    }

    std::string buffer;
    buffer.reserve(joined_size);
    for (const auto& e : elems) {
        const std::string_view v{e};
        if (!buffer.empty() || !v.empty()) {
            if (!buffer.empty()) {
                buffer.push_back('/');
            }
            buffer.append(v.data(), v.size());
        }
    }
    const std::string_view joined(buffer);
    if (IsAlreadyClean(joined)) {
        return std::string(joined);
    }
    return Clean(joined);
}

}  // namespace

std::string JoinElements(std::initializer_list<std::string_view> elems) {
    return JoinElementsImpl(elems);
}

std::string JoinElements(const std::vector<std::string>& elems) {
    return JoinElementsImpl(elems);
}

std::string Join(const std::vector<std::string>& elems) {
    return JoinElements(elems);
}

MatchResult MatchChecked(std::string_view pattern, std::string_view name) {
    return detail::MatchWithSeparator(pattern, name, '/', true);
}

bool Match(std::string_view pattern, std::string_view name) {
    return MatchChecked(pattern, name).matched;
}

namespace {

/// @brief 仅含 `*` 的模式：按字面量段匹配，`*` 不跨 `/`。
/// @details 各段均为纯字面量，逐段「最早出现」贪心即最优：越早匹配，剩余
///          空间越大，不会挤掉后面的段。分隔符检查保证 `*` 不吞 `/`。
bool MatchStarOnly(std::string_view name,
                   const std::vector<std::string>& literals) {
    const std::string& first = literals.front();
    if (name.size() < first.size() ||
        name.compare(0, first.size(), first) != 0) {
        return false;
    }
    std::size_t pos = first.size();
    for (std::size_t i = 1; i + 1 < literals.size(); ++i) {
        const std::string& lit = literals[i];
        if (lit.empty()) {
            continue;
        }
        const std::size_t idx = name.find(lit, pos);
        if (idx == std::string_view::npos) {
            return false;
        }
        // `*` 只能吞非 `/` 字节：字面量之前出现分隔符即失败。
        if (name.find('/', pos) < idx) {
            return false;
        }
        pos = idx + lit.size();
    }
    const std::string& last = literals.back();
    if (name.size() < pos + last.size()) {
        return false;
    }
    const std::size_t last_start = name.size() - last.size();
    if (name.compare(last_start, last.size(), last) != 0) {
        return false;
    }
    return name.find('/', pos) >= last_start;
}

}  // namespace

CompiledPattern::CompiledPattern(std::string_view pattern)
    : m_pattern(pattern) {
    // 用空名字跑一遍通用算法：Go 的 failed 标志会在不匹配时继续扫完剩余
    // 模式，因此这一步同时完成全模式语法校验（尾随 `*` 的早退与 Go 一致）。
    const MatchResult probe =
        detail::MatchWithSeparator(m_pattern, std::string_view{}, '/', true);
    if (probe.bad_pattern) {
        m_bad = true;
        return;
    }
    if (m_pattern.find_first_of("?[\\") != std::string::npos) {
        return;  // 需要 ?/字符类/转义：保留通用算法
    }
    m_literals.clear();
    std::size_t start = 0;
    while (true) {
        const std::size_t star = m_pattern.find('*', start);
        if (star == std::string::npos) {
            m_literals.push_back(m_pattern.substr(start));
            break;
        }
        m_literals.push_back(m_pattern.substr(start, star - start));
        start = star + 1;
    }
    m_kind = m_literals.size() == 1 ? Kind::kLiteral : Kind::kGlob;
}

MatchResult CompiledPattern::Match(std::string_view name) const {
    MatchResult result{};
    if (m_bad) {
        result.bad_pattern = true;
        return result;
    }
    switch (m_kind) {
        case Kind::kLiteral:
            result.matched = name == m_literals.front();
            return result;
        case Kind::kGlob:
            result.matched = MatchStarOnly(name, m_literals);
            return result;
        case Kind::kGeneral:
            return detail::MatchWithSeparator(m_pattern, name, '/', true);
    }
    return result;
}

}  // namespace go2cpp::path
