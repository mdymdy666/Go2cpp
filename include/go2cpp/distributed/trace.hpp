#pragma once

/**
 * @file trace.hpp
 * @brief 分布式追踪上下文：`TraceId` / `SpanId` / `TraceContext`（header-only）。
 *
 * ## 模块定位
 *
 * P0 的目标是「一次跨节点调用能被串起来」，而不是完整的 OTel 实现。本文件
 * 只提供三件事：
 *
 * 1. **标识**：128 位 `TraceId`、64 位 `SpanId`，全 0 表示无效；
 * 2. **传播**：`TraceContext::ToHeader()` / `TryParseHeader()` 的文本格式
 *    （W3C traceparent 风格），以及 `InjectTrace` / `ExtractTrace` 把上下文
 *    写进/读出**请求头 map**，供任何带元数据的传输层复用；
 * 3. **当前上下文**：线程局部 `SetCurrentTraceContext` + RAII `TraceScope`，
 *    让 rpc 客户端在发请求时不需要每个调用点都显式传参。
 *
 * ## 文本格式
 *
 * ```text
 * 00-<trace-id 32hex>-<span-id 16hex>-<parent-span-id 16hex>-01
 * ```
 *
 * 与 W3C `traceparent` 的差异：多了第 4 段 parent-span-id（全 0 表示根
 * span）。这样下游既能知道「上游是谁」（parent），又能直接延续自己的
 * span，不需要额外 header。版本固定 `00`，标志固定 `01`（sampled）。
 *
 * ## 线程模型
 *
 * - 值类型全部可拷贝，比较/编解码是纯函数，任意线程安全；
 * - `CurrentTraceContext()` 是 `thread_local`：一个线程只持有一个当前
 *   span。跨线程传递时必须显式拷贝上下文（不要依赖 thread_local 继承）。
 *
 * ## 边界
 *
 * - 不做采样决策、不做导出、不做时钟/时长：这些是 OTel 集成（P2+）的事；
 * - 不校验 TraceId 的版本位（128 位全随机即可），只拒绝全 0。
 *
 * @author go2cpp contributors
 * @date 2026-11-04
 * @copyright MIT License
 */

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <string_view>

namespace go2cpp::distributed {

namespace trace_detail {

/// @brief 十六进制字符转 0..15；非法返回 16。
inline int HexValue(char character) noexcept {
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return 16;
}

/// @brief SWAR：把低 32 位的 8 个十六进制字符（小写、大端）一次写到 `out[0, 8)`。
///
/// @param out [out] 目标缓冲；至少 8 字节，调用方保证非空。
/// @param value [in] 被格式化值；只取低 32 位（恰好 8 个十六进制字符）。
///
/// 原理：先把 4 个 nibble 展开成 8 个「每字节一个 nibble」的字节，再用
/// `+0x30` 与「大于 9 则再加 0x27」的按位判断一次加上 ASCII 偏移；
/// `+0x06` 不会跨字节进位（每字节最大 15+6=21），因此整批安全。
inline void WriteHex8(char* out, std::uint32_t value) noexcept {
    std::uint64_t lanes = static_cast<std::uint64_t>(value);
    // 逐级把一个 nibble 拆成独立字节：32 → 2×16 → 4×8 → 8×8。
    lanes = ((lanes << 16) | lanes) & 0x0000FFFF0000FFFFULL;  // 2 × 16 bit
    lanes = ((lanes << 8) | lanes) & 0x00FF00FF00FF00FFULL;   // 4 × 8 bit（每字节 2 nibble）
    lanes = ((lanes << 4) | lanes) & 0x0F0F0F0F0F0F0F0FULL;   // 8 × 8 bit（每字节 1 nibble）
    // 每个字节 0..15；+6 后 bit4 为 1 当且仅当原始 nibble > 9。
    const std::uint64_t above_nine =
        ((lanes + 0x0606060606060606ULL) & 0x1010101010101010ULL) >> 4;
    lanes = lanes + 0x3030303030303030ULL + above_nine * 0x27ULL;
#if defined(__GNUC__) || defined(__clang__)
    lanes = __builtin_bswap64(lanes);
#else
    lanes = ((lanes & 0x00000000000000FFULL) << 56) |
            ((lanes & 0x000000000000FF00ULL) << 40) |
            ((lanes & 0x0000000000FF0000ULL) << 24) |
            ((lanes & 0x00000000FF000000ULL) << 8) |
            ((lanes & 0x000000FF00000000ULL) >> 8) |
            ((lanes & 0x0000FF0000000000ULL) >> 24) |
            ((lanes & 0x00FF000000000000ULL) >> 40) |
            ((lanes & 0xFF00000000000000ULL) >> 56);
#endif
    std::memcpy(out, &lanes, sizeof(lanes));
}

/// @brief 把低 `digits` 个十六进制字符写进裸缓冲 `out[0, digits)`（小写）。
///
/// @param out [out] 目标缓冲；必须至少 `digits` 字节，调用方保证非空。
/// @param digits [in] 写出的字符数；取值 1..16（16 覆盖 uint64 全宽）。
/// @param value [in] 被格式化值；只取低 `4*digits` 位。
///
/// 与 `WriteHex(std::string&, ...)` 的区别：不经过 `std::string`，因此不会
/// 触发堆分配，也不会因中间字符串构造产生额外拷贝——传播热路径专用。
/// 8 字符及以上按 SWAR 批量写，尾部（<8）退回逐 nibble。
inline void WriteHexNibbles(char* out, std::size_t digits, std::uint64_t value) noexcept {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::size_t index = digits;
    while (index >= 8) {
        index -= 8;
        WriteHex8(out + index, static_cast<std::uint32_t>(value & 0xFFFFFFFFULL));
        value >>= 32;
    }
    while (index > 0) {
        --index;
        out[index] = kDigits[value & 0xFULL];
        value >>= 4;
    }
}

/// @brief 把低 `digits` 个十六进制字符写进 `out` 的 `[begin, begin+digits)`。
inline void WriteHex(std::string& out, std::size_t begin, std::size_t digits,
                     std::uint64_t value) noexcept {
    static constexpr char kDigits[] = "0123456789abcdef";
    for (std::size_t index = digits; index > 0; --index) {
        out[begin + index - 1] = kDigits[value & 0xFULL];
        value >>= 4;
    }
}

/// @brief 逐字节判断是否落在闭区间 `[low, high]`（要求每字节 <= 0x7F）。
///
/// @param value [in] 8 个 ASCII 字节（小端装载）；调用方保证每字节 < 0x80。
/// @param low [in] 区间下界；取值 0..0x7F。
/// @param high [in] 区间上界；取值 low..0x7F。
/// @return 每字节 bit7 为 1 表示该字节在区间内；其余位为 0。
///
/// 不用 Hacker's Delight 的 hasless：它的逐字节掩码会被相邻字节的减法借位
/// 污染（例如 `0x66` 借位会让后面的 `0x67` 被误判成 `< 0x67`）。这里改成
/// 「加 `0x80-low` 看 bit7」与「加 `0x7F-high` 看 bit7 取反」：value 每字节
/// <= 0x7F，加数 <= 0x50，和 <= 0xCF 不会跨字节进位，因此逐字节精确。
inline std::uint64_t ByteInRange(std::uint64_t value, std::uint64_t low,
                                 std::uint64_t high) noexcept {
    const std::uint64_t ge_low =
        (value + 0x0101010101010101ULL * (0x80 - low)) & 0x8080808080808080ULL;
    const std::uint64_t le_high =
        ~(value + 0x0101010101010101ULL * (0x7F - high)) & 0x8080808080808080ULL;
    return ge_low & le_high;
}

/// @brief 把 8 个十六进制字符（小端装载）解析成 32 位，全程无分支、无分配。
///
/// @param raw [in] 8 个字符按小端装进 uint64（text[0] 在最低字节）。
/// @param allow_upper [in] 是否接受 `A-F`；false 时只接受 `0-9a-f`。
/// @param out [out] 成功时写入解析值；失败时保持原值。
/// @return true 成功；任一字符不是允许的十六进制字符返回 false。
///
/// 算法：① `|0x20` 把大写统一成小写（数字不变）；② 用两次 SWAR 比较判断
/// 每字节是否落在 `0-9`/`a-f`；③ 额外挡掉 `0x00-0x1F`（它们经 `|0x20`
/// 会伪装成数字）与仅小写模式下的大写；④ 每字节 nibble 用 `低4位 +
/// 9×是否字母` 得到；⑤ 三次移位合并把 8 nibble 压成 32 位并翻转字节序，
/// 使 text[0] 成为最高 nibble。
inline bool ParseHex8(std::uint64_t raw, bool allow_upper, std::uint32_t* out) noexcept {
    // step0: 非 ASCII 字节（bit7 置位）一律非法；同时避免 SWAR 加法跨字节进位。
    if ((raw & 0x8080808080808080ULL) != 0) {
        return false;
    }
    // step1: 大小写归一；数字与非法字符保持不变。
    const std::uint64_t lower = raw | 0x2020202020202020ULL;
    // step2: 每字节区间校验：'0'..'9' 或 'a'..'f'（结果在每字节 bit7）。
    const std::uint64_t digits = ByteInRange(lower, 0x30, 0x39);
    const std::uint64_t letters = ByteInRange(lower, 0x61, 0x66);
    std::uint64_t valid = (digits | letters) & 0x8080808080808080ULL;
    // step3: 0x00-0x1F 会被 |0x20 伪装成 '0'-'9'，必须先挡掉。
    valid &= (raw + 0x6060606060606060ULL) & 0x8080808080808080ULL;
    // step4: 仅小写模式拒绝 'A'-'F'（|0x20 之后它们看起来是合法小写）。
    if (!allow_upper) {
        valid &= ~ByteInRange(raw, 0x41, 0x46);
    }
    if ((valid & 0x8080808080808080ULL) != 0x8080808080808080ULL) {
        return false;
    }
    // step5: 每字节 nibble：数字 = 低 4 位，字母 = 低 4 位 + 9（不跨字节）。
    const std::uint64_t is_letter = (lower >> 6) & 0x0101010101010101ULL;
    std::uint64_t nibbles =
        (lower & 0x0F0F0F0F0F0F0F0FULL) + (is_letter << 3) + is_letter;
    // step6: 8 个 nibble 合并进 32 位（text[0] 落在最低 4 位），再整体翻转。
    nibbles = (nibbles | (nibbles >> 4)) & 0x00FF00FF00FF00FFULL;
    nibbles = (nibbles | (nibbles >> 8)) & 0x0000FFFF0000FFFFULL;
    nibbles = (nibbles | (nibbles >> 16)) & 0x00000000FFFFFFFFULL;
    std::uint32_t value = static_cast<std::uint32_t>(nibbles);
#if defined(__GNUC__) || defined(__clang__)
    value = __builtin_bswap32(value);
#else
    value = ((value & 0x000000FFU) << 24) | ((value & 0x0000FF00U) << 8) |
            ((value & 0x00FF0000U) >> 8) | ((value & 0xFF000000U) >> 24);
#endif
    // 合并后 text[0] 在最低 nibble；字序与 nibble 序都要翻转，才能得到
    // 「text[0] 是最高 nibble」的大端数值。
    *out = ((value & 0x0F0F0F0FU) << 4) | ((value >> 4) & 0x0F0F0F0FU);
    return true;
}

/// @brief 把小端装载的 8 个字节从 `text` 读出；供 16 字符解析分两次调用。
inline std::uint64_t LoadEight(const char* text) noexcept {
    std::uint64_t raw = 0;
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    for (int index = 0; index < 8; ++index) {
        raw |= static_cast<std::uint64_t>(static_cast<unsigned char>(text[index]))
               << (8 * index);
    }
#else
    std::memcpy(&raw, text, sizeof(raw));
#endif
    return raw;
}

/// @brief 解析 16 个十六进制字符（仅小写 `0-9a-f`），不产生任何分配。
///
/// @param text [in] 指向至少 16 个字符；调用方保证非空，不做长度检查。
/// @param out [out] 成功时写入解析值；失败时保持原值。
/// @return true 成功；出现大写或非十六进制字符返回 false。
///
/// 语义与基线「`SpanId::Parse` 后再 `ToString()` 与原文逐字符比较」完全等价：
/// 大写字母会被 `ToString()` 规范成小写从而判定不等，因此这里直接拒绝大写。
/// 这一步替代了往返比较，省掉每段一次 16 字节 `std::string` 堆分配。
inline bool ParseHex16Lower(const char* text, std::uint64_t* out) noexcept {
    std::uint32_t high = 0;
    std::uint32_t low = 0;
    if (!ParseHex8(LoadEight(text), false, &high) ||
        !ParseHex8(LoadEight(text + 8), false, &low)) {
        return false;
    }
    *out = (static_cast<std::uint64_t>(high) << 32) | low;
    return true;
}

/// @brief 解析 16 个十六进制字符（接受大写与 `0-9`），不产生任何分配。
///
/// @param text [in] 指向至少 16 个字符；调用方保证非空，不做长度检查。
/// @param out [out] 成功时写入解析值；失败时保持原值。
/// @return true 成功；出现非十六进制字符返回 false。
///
/// 只用于 trace id 两段：基线 `TraceId::TryParse` 本身接受大写且不做往返比较，
/// 这里保持一致，避免把「原本可接受的 header」变成拒绝（收紧不属于性能优化）。
inline bool ParseHex16Any(const char* text, std::uint64_t* out) noexcept {
    std::uint32_t high = 0;
    std::uint32_t low = 0;
    if (!ParseHex8(LoadEight(text), true, &high) ||
        !ParseHex8(LoadEight(text + 8), true, &low)) {
        return false;
    }
    *out = (static_cast<std::uint64_t>(high) << 32) | low;
    return true;
}

/// @brief 原子序号源（inline 函数内的 static 在整个进程内唯一）。
inline std::atomic<std::uint64_t>& Counter() noexcept {
    static std::atomic<std::uint64_t> counter{0};
    return counter;
}

/// @brief 进程级随机种子（首次调用读一次熵源，之后只做纯计算）。
inline std::uint64_t Seed() noexcept {
    static const std::uint64_t seed = []() noexcept {
        std::uint64_t value = 0;
        try {
            std::random_device device;
            value = (static_cast<std::uint64_t>(device()) << 32) ^ device();
        } catch (...) {
            value = 0;
        }
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        value ^= static_cast<std::uint64_t>(
                     std::chrono::duration_cast<std::chrono::milliseconds>(now).count()) *
                 0xD6E8FEB86659FD93ULL;
        value ^= reinterpret_cast<std::uintptr_t>(&value) * 0x9E3779B97F4A7C15ULL;
        return value == 0 ? 0xA5A5A5A5A5A5A5A5ULL : value;
    }();
    return seed;
}

/// @brief SplitMix64 混合（无状态、雪崩好）。
inline std::uint64_t Mix(std::uint64_t value) noexcept {
    value += 0x9E3779B97F4A7C15ULL;
    value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ULL;
    value = (value ^ (value >> 27)) * 0x94D049BB133111EBULL;
    return value ^ (value >> 31);
}

/// @brief 读取下一个 64 位伪随机值（序号 + 种子混合，无系统调用）。
inline std::uint64_t NextRandom() noexcept {
    const std::uint64_t sequence = Counter().fetch_add(1, std::memory_order_relaxed);
    return Mix(Seed() + sequence * 0x9E3779B97F4A7C15ULL);
}

} // namespace trace_detail

/**
 * @brief 128 位追踪 id（一次请求跨节点保持不变的关联键）。
 */
class TraceId final {
public:
    /// 十六进制文本长度：32 个字符。
    static constexpr std::size_t kTextLength = 32;

    constexpr TraceId() noexcept = default;

    /// @brief 由两个半区构造（反序列化/测试用）。
    static constexpr TraceId FromParts(std::uint64_t high, std::uint64_t low) noexcept {
        TraceId id;
        id.m_high = high;
        id.m_low = low;
        return id;
    }

    /**
     * @brief 生成新的追踪 id（128 位，无锁、无系统调用）。
     * @return 新的 id；同一进程内连续调用不相等。
     */
    static TraceId Generate() noexcept {
        const std::uint64_t high = trace_detail::NextRandom();
        const std::uint64_t low = trace_detail::Mix(high ^ trace_detail::NextRandom());
        return FromParts(high, low);
    }

    /// @brief 是否非全 0。
    constexpr bool IsValid() const noexcept { return m_high != 0 || m_low != 0; }
    /// @brief 返回高 64 位。
    constexpr std::uint64_t high() const noexcept { return m_high; }
    /// @brief 返回低 64 位。
    constexpr std::uint64_t low() const noexcept { return m_low; }

    /// @brief 32 个小写十六进制字符；无效 id 输出全 0。
    std::string ToString() const {
        std::string text(kTextLength, '0');
        trace_detail::WriteHex(text, 0, 16, m_high);
        trace_detail::WriteHex(text, 16, 16, m_low);
        return text;
    }

    /**
     * @brief 解析 32 个十六进制字符。
     * @param text [in] 待解析文本（借用；不保留）。
     * @return 解析结果；长度或字符非法时返回无效 id（全 0）。
     */
    static TraceId Parse(std::string_view text) noexcept {
        TraceId id;
        if (TryParse(text, &id)) {
            return id;
        }
        return TraceId{};
    }

    /**
     * @brief `Parse` 的出参版本。
     * @param text [in] 待解析文本（长度必须恰为 32）。
     * @param out [out] 成功写入；失败时保持原值，可为 nullptr。
     * @return 成功 true；`out == nullptr` 或文本非法返回 false。
     */
    static bool TryParse(std::string_view text, TraceId* out) noexcept {
        if (out == nullptr || text.size() != kTextLength) {
            return false;
        }
        std::uint64_t high = 0;
        std::uint64_t low = 0;
        for (std::size_t index = 0; index < text.size(); ++index) {
            const int value = trace_detail::HexValue(text[index]);
            if (value >= 16) {
                return false;
            }
            if (index < 16) {
                high = (high << 4) | static_cast<std::uint64_t>(value);
            } else {
                low = (low << 4) | static_cast<std::uint64_t>(value);
            }
        }
        *out = FromParts(high, low);
        return true;
    }

    friend constexpr bool operator==(const TraceId& lhs, const TraceId& rhs) noexcept {
        return lhs.m_high == rhs.m_high && lhs.m_low == rhs.m_low;
    }
    friend constexpr bool operator!=(const TraceId& lhs, const TraceId& rhs) noexcept {
        return !(lhs == rhs);
    }
    /// @brief 小于比较，用于有序容器排序。
    friend constexpr bool operator<(const TraceId& lhs, const TraceId& rhs) noexcept {
        return lhs.m_high < rhs.m_high ||
               (lhs.m_high == rhs.m_high && lhs.m_low < rhs.m_low);
    }

private:
    std::uint64_t m_high{0};  ///< 高 64 位。
    std::uint64_t m_low{0};   ///< 低 64 位。
};

/**
 * @brief 64 位 span id（一次调用内的节点；0 表示「无父 span」）。
 */
class SpanId final {
public:
    /// 十六进制文本长度：16 个字符。
    static constexpr std::size_t kTextLength = 16;

    constexpr SpanId() noexcept = default;
    explicit constexpr SpanId(std::uint64_t value) noexcept : m_value(value) {}

    /// @brief 生成新的 span id（64 位，无锁、无系统调用）。
    static SpanId Generate() noexcept {
        std::uint64_t value = trace_detail::NextRandom();
        // 全 0 保留给「无父 span」，极小概率命中时换一个非 0 值。
        if (value == 0) {
            value = 1;
        }
        return SpanId(value);
    }

    /// @brief 是否非 0。
    constexpr bool IsValid() const noexcept { return m_value != 0; }
    /// @brief 返回值。
    constexpr std::uint64_t value() const noexcept { return m_value; }

    /// @brief 16 个小写十六进制字符；无效 id 输出全 0。
    std::string ToString() const {
        std::string text(kTextLength, '0');
        trace_detail::WriteHex(text, 0, kTextLength, m_value);
        return text;
    }

    /**
     * @brief 解析 16 个十六进制字符。
     * @param text [in] 待解析文本（长度必须恰为 16）。
     * @return 解析结果；非法文本返回无效 id（0）。
     */
    static SpanId Parse(std::string_view text) noexcept {
        if (text.size() != kTextLength) {
            return SpanId{};
        }
        std::uint64_t value = 0;
        for (const char character : text) {
            const int digit = trace_detail::HexValue(character);
            if (digit >= 16) {
                return SpanId{};
            }
            value = (value << 4) | static_cast<std::uint64_t>(digit);
        }
        return SpanId(value);
    }

    friend constexpr bool operator==(const SpanId& lhs, const SpanId& rhs) noexcept {
        return lhs.m_value == rhs.m_value;
    }
    friend constexpr bool operator!=(const SpanId& lhs, const SpanId& rhs) noexcept {
        return !(lhs == rhs);
    }
    /// @brief 小于比较，用于有序容器排序。
    friend constexpr bool operator<(const SpanId& lhs, const SpanId& rhs) noexcept {
        return lhs.m_value < rhs.m_value;
    }

private:
    std::uint64_t m_value{0};  ///< 0 表示无效/无父。
};

/**
 * @brief 一次调用的追踪上下文：当前 span + 父 span + 整条链路 id。
 *
 * @details 跨节点传播时只传这三个值；下游用 `ChildSpan()` 生成自己的
 *          span（trace 不变、parent 变成上游 span），从而形成父子链。
 */
struct TraceContext {
    TraceId trace;    ///< 整条链路 id（跨节点不变）。
    SpanId span;      ///< 当前节点的 span id。
    SpanId parent;    ///< 上游 span id；无效表示根 span。

    /// @brief 是否可用于传播：trace 与 span 都必须有效。
    bool IsValid() const noexcept { return trace.IsValid() && span.IsValid(); }

    /// @brief 创建根上下文（新的 trace + 新的 span，无父）。
    static TraceContext CreateRoot() noexcept {
        TraceContext context;
        context.trace = TraceId::Generate();
        context.span = SpanId::Generate();
        return context;
    }

    /**
     * @brief 派生下游 span。
     * @return 新上下文：`trace` 不变、`parent` 为当前 `span`、`span` 为新值。
     *         当前上下文无效时返回无效上下文（不抛异常）。
     */
    TraceContext ChildSpan() const noexcept {
        if (!IsValid()) {
            return TraceContext{};
        }
        TraceContext child;
        child.trace = trace;
        child.parent = span;
        child.span = SpanId::Generate();
        return child;
    }

    /// 传播文本总长度：`00-` + 32 + `-` + 16 + `-` + 16 + `-01` = 72 字节。
    static constexpr std::size_t kHeaderLength = 72;

    /// 单个 64 位 id 段的十六进制文本长度；trace 由两段拼成 32，span/parent 各一段。
    /// 注意不要与 `TraceId::kTextLength`(32) 混用——那是整条 trace 的两段合计。
    static constexpr std::size_t kSegmentHexLength = 16;

    /**
     * @brief 把上下文写成定长 72 字节传播文本（不写结尾 '\0'）。
     *
     * @param out [out] 目标缓冲；调用方保证至少 `kHeaderLength` 字节，无对齐要求；
     *        要求 `IsValid() == true`（无效上下文没有可传播文本）。
     *
     * ## 定位
     * `ToHeader()` 与 `InjectTrace()` 的唯一格式化点：两处共用同一份字节布局，
     * 避免「编码一套、写 header 时再拼一套」导致线上格式漂移。
     * 写越界会破坏调用方栈/堆，所以长度由 `kHeaderLength` 在编译期约束。
     */
    void WriteHeaderText(char* out) const noexcept {
        // step1: 版本与首分隔符是常量，直接落位。
        out[0] = '0';
        out[1] = '0';
        out[2] = '-';
        // step2: trace 128 位拆高低两段各 16 字符，避免中间 std::string。
        trace_detail::WriteHexNibbles(out + 3, kSegmentHexLength, trace.high());
        trace_detail::WriteHexNibbles(out + 19, kSegmentHexLength, trace.low());
        // step3: span 段与分隔符；span 必然非 0（IsValid 已保证）。
        out[35] = '-';
        trace_detail::WriteHexNibbles(out + 36, kSegmentHexLength, span.value());
        // step4: parent 段允许全 0（根 span），格式化结果就是 16 个 '0'。
        out[52] = '-';
        trace_detail::WriteHexNibbles(out + 53, kSegmentHexLength, parent.value());
        // step5: 尾分隔符与固定 flags。
        out[69] = '-';
        out[70] = '0';
        out[71] = '1';
    }

    /**
     * @brief 编码为 `00-<trace>-<span>-<parent>-01` 文本。
     * @return 定长 2+1+32+1+16+1+16+1+2 = 72 字节（00- + trace32 + - + span16 + - +
     *         parent16 + - + flags2）；无效上下文返回空串。
     */
    std::string ToHeader() const {
        if (!IsValid()) {
            return {};
        }
        // 栈缓冲先写满 72 字节，再一次性构造 std::string：4 次堆分配降为 1 次，
        // 同时省掉三段 ToString() 中间串的构造与逐段 append 拷贝。
        char buffer[kHeaderLength];
        WriteHeaderText(buffer);
        return std::string(buffer, kHeaderLength);
    }

    /**
     * @brief 解析 `ToHeader()` 的文本。
     * @param text [in] 待解析文本（借用；不保留）。
     * @return 解析结果；段数/长度/版本/标志/十六进制任一非法都返回无效上下文。
     */
    static TraceContext ParseHeader(std::string_view text) noexcept {
        TraceContext context;
        if (TryParseHeader(text, &context)) {
            return context;
        }
        return TraceContext{};
    }

    /**
     * @brief `ParseHeader` 的出参版本，便于区分「无 trace」与「解析失败」。
     *
     * @param text [in] 待解析文本；长度必须恰为 72，版本 `00`、标志 `01`；
     *        借用，调用返回后不保留。
     * @param out [out] 成功时写入解析结果；失败时**保持原值不变**，可为 nullptr。
     *
     * @return
     * - true：`out` 已写入且 `IsValid() == true`；调用方可继续 `ChildSpan()`。
     * - false：长度/版本/标志/分隔符/十六进制任一非法；调用方**不要**使用
     *   `out`（它仍是旧值）。
     *
     * ## 定位
     * 跨节点追踪的**唯一反序列化入口**。如果这里宽松（例如接受错位字符），
     * 下游会把不同链路的 span 拼到同一棵树上，排障时的因果链就是错的。
     *
     * ## 步骤
     * step1. 长度必须恰为 72（`00-` + 32 + `-` + 16 + `-` + 16 + `-01`）；
     * step2. 固定位置校验版本/标志/4 个分隔符，避免用 split 带来的容错；
     * step3. 四段 hex 逐段就地解析：trace 段接受大小写（与 `TraceId::TryParse`
     *        历史行为一致），span/parent 段只接受小写（与基线「原文 ==
     *        `ToString()`」等价），任何非法字符当场返回 false；
     * step4. 语义校验：trace 非全 0、span 非 0，parent 允许全 0（根 span）；
     * step5. 全部通过才写 `out`，保证失败时出参不被污染。
     *
     * ## 并发/失败语义
     * - 调用约束：任意线程，纯函数，不共享可变状态。
     * - 失败语义：`noexcept`，不抛异常；失败时 `out` 保持原值。
     * - 不变量：`ParseHeader(ctx.ToHeader()) == ctx` 对任意有效 ctx 成立。
     */
    static bool TryParseHeader(std::string_view text, TraceContext* out) noexcept {
        if (out == nullptr || text.size() != 72) {
            return false;
        }
        if (text[0] != '0' || text[1] != '0' || text[2] != '-' || text[35] != '-' ||
            text[52] != '-' || text[69] != '-' || text[70] != '0' || text[71] != '1') {
            return false;
        }
        const char* data = text.data();
        std::uint64_t high = 0;
        std::uint64_t low = 0;
        std::uint64_t span_value = 0;
        std::uint64_t parent_value = 0;
        // step3: 逐段解析。trace 两段允许大写；span/parent 只允许小写。
        if (!trace_detail::ParseHex16Any(data + 3, &high) ||
            !trace_detail::ParseHex16Any(data + 19, &low) ||
            !trace_detail::ParseHex16Lower(data + 36, &span_value) ||
            !trace_detail::ParseHex16Lower(data + 53, &parent_value)) {
            return false;
        }
        // step4: trace/span 必须非 0；parent 全 0 是合法的根语义。
        if ((high == 0 && low == 0) || span_value == 0) {
            return false;
        }
        // step5: 构造完整上下文后才一次性写 out，失败路径不污染出参。
        TraceContext context;
        context.trace = TraceId::FromParts(high, low);
        context.span = SpanId(span_value);
        context.parent = SpanId(parent_value);
        *out = context;
        return true;
    }
};

/// @brief 追踪上下文的请求头键（HTTP 风格 map，rpc/传输层可复用）。
inline constexpr std::string_view kTraceHeader = "g2c-traceparent";

/**
 * @brief 把追踪上下文写入请求头 map。
 *
 * @param headers [in,out] 目标头 map（键 `kTraceHeader`）；已有值被原地覆盖。
 * @param context [in] 上下文；无效时**不写入**并删除已有键。
 *
 * ## 定位
 * 客户端发起跨节点调用的唯一注入点。稳态下（同一 map 连续注入）不分配：
 * 已有 value 的 `std::string` 缓冲被复用，直接就地写 72 字节。
 *
 * ## 步骤
 * step1. 无效上下文：删除已有键后返回（与「不传播」语义一致）；
 * step2. 在栈缓冲格式化 72 字节，不做任何堆分配；
 * step3. 用 15 字符键（SSO，不触发堆分配）查找一次；
 * step4. 未命中：emplace 新节点（节点与 value 各一次分配，不可避免）；
 * step5. 已命中：`assign` 复用容量写回，容量足够时不分配。
 *
 * ## 并发/失败语义
 * - 调用约束：调用方保证 `headers` 独占（std::map 非线程安全）。
 * - 失败语义：不抛异常；异常时 map 可能已被部分修改。
 */
inline void InjectTrace(std::map<std::string, std::string>& headers,
                        const TraceContext& context) {
    // step1: 无效上下文不传播：删除旧键（临时 key 为 15 字符，SSO 不分配）。
    if (!context.IsValid()) {
        headers.erase(std::string(kTraceHeader));
        return;
    }
    // step2: 格式化到栈缓冲，避免先构造 72 字节临时 std::string。
    char buffer[TraceContext::kHeaderLength];
    context.WriteHeaderText(buffer);
    // step3: 查找已有节点；key 15 字符走 SSO，不产生堆分配。
    const auto it = headers.find(std::string(kTraceHeader));
    // step4: 未命中：新节点只能分配（节点 + value 字符串）。
    if (it == headers.end()) {
        headers.emplace(std::string(kTraceHeader),
                        std::string(buffer, TraceContext::kHeaderLength));
        return;
    }
    // step5: 已命中：resize + memcpy 复用现有容量，稳态（容量 >= 72）零分配。
    it->second.resize(TraceContext::kHeaderLength);
    std::memcpy(it->second.data(), buffer, TraceContext::kHeaderLength);
}

/**
 * @brief 从请求头 map 读取追踪上下文。
 * @param headers [in] 请求头 map（借用；不保留）。
 * @param out [out] 成功写入；失败时保持原值，可为 nullptr。
 * @return 成功 true；没有该键、值为空或格式非法返回 false。
 */
inline bool ExtractTrace(const std::map<std::string, std::string>& headers,
                         TraceContext* out) noexcept {
    if (out == nullptr) {
        return false;
    }
    const auto it = headers.find(std::string(kTraceHeader));
    if (it == headers.end()) {
        return false;
    }
    // 空值由 TryParseHeader 的长度检查拒绝（长度 != 72），无需单独判空。
    return TraceContext::TryParseHeader(it->second, out);
}

/**
 * @brief 本线程当前上下文的唯一存储（所有读写都经过它）。
 * @return 线程局部对象的引用；同一线程内所有调用共享同一实例。
 */
inline TraceContext& CurrentTraceContextStorage() noexcept {
    static thread_local TraceContext* current_slot = nullptr;
    if (current_slot == nullptr) current_slot = new (std::nothrow) TraceContext();
    TraceContext& current = *current_slot;
    return current;
}

/**
 * @brief 返回本线程当前的追踪上下文（默认无效；只读）。
 * @return 当前上下文引用；线程退出前有效，调用方不得跨线程持有。
 */
inline const TraceContext& CurrentTraceContext() noexcept {
    return CurrentTraceContextStorage();
}

/**
 * @brief 设置本线程当前追踪上下文（覆盖旧值）。
 * @param context [in] 新上下文；无效值会清空当前上下文。
 */
inline void SetCurrentTraceContext(const TraceContext& context) noexcept {
    CurrentTraceContextStorage() = context;
}

/**
 * @brief 清空本线程当前追踪上下文。
 */
inline void ClearCurrentTraceContext() noexcept {
    SetCurrentTraceContext(TraceContext{});
}

/**
 * @brief 作用域内设置当前追踪上下文，析构时恢复旧值（RAII，不可拷贝）。
 *
 * @details 用于「客户端发起一次调用」：进入作用域设置父上下文，调用返回
 *          后自动恢复，避免污染调用方的上下文。析构函数是 `noexcept`。
 */
class TraceScope final {
public:
    /// @brief 设置当前上下文并记录旧值。
    explicit TraceScope(const TraceContext& context) noexcept : m_previous(CurrentTraceContext()) {
        SetCurrentTraceContext(context);
    }

    ~TraceScope() { SetCurrentTraceContext(m_previous); }

    TraceScope(const TraceScope&) = delete;
    TraceScope& operator=(const TraceScope&) = delete;
    TraceScope(TraceScope&&) = delete;
    TraceScope& operator=(TraceScope&&) = delete;

private:
    TraceContext m_previous;  ///< 进入作用域前的上下文，析构时恢复。
};

} // namespace go2cpp::distributed
