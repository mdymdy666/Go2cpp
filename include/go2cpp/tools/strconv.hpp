/**
 * @file strconv.hpp
 * @brief Go `strconv` 包的 C++ 对应实现（语义对齐，独立实现）。
 *
 * @details 复用优先的取舍（沿用 `strings.hpp` 的结论）：
 *   C++ 侧没有与 Go `strconv` 语义对齐的现成库（`std::stoi` 不做 base 推断、
 *   不报 errno 风格错误、不返回"范围钳制值"；`std::from_chars` 不做 base=0 推断与下划线），
 *   因此本模块自研，底层复用 `std::from_chars`/`std::to_chars`（C++17）保证 round-trip 精度。
 *
 *   语义对照来源：本机 `third_party/go1.23.0.src.tar.gz` 内的 `go/src/strconv/`
 *   （Go 1.23.0，BSD-3-Clause）。**本实现为独立实现，未复制上游代码**。
 *   已对照并落实的非显然行为：
 *     - `ParseBool` 的接受集**只有** 12 个字符串（`1 t T true TRUE True` / `0 f F false FALSE False`），
 *       连 `"True "`（带空格）都是语法错误；
 *     - `ParseInt/ParseUint` 的 `base == 0` 会**推断进制**：`0b`/`0o`/`0x` 前缀，
 *       以及"`0` 开头但无字母前缀" → **八进制**（`"0755"` → 493）；
 *     - **下划线 `_` 只在 `base == 0` 时被接受**，且必须位于数字之间（`underscoreOK` 规则）；
 *     - 越界返回 `ErrRange` **并给出钳制值**（`ParseInt("999", 10, 8)` → 127 + ErrRange）；
 *     - `ParseFloat` 接受 `inf`/`infinity`/`nan`（大小写不敏感），**不接受前后空格**。
 *
 * @note **边界**（后续可补）：
 *       - `FormatFloat` 只实现 `'f'`/`'e'`/`'g'`（Go 的 `'b'`/`'x'`/`'X'` 抛 `std::logic_error`）；
 *       - `Quote` 覆盖 ASCII 可打印 + 常见转义 + `\xNN`/`\uNNNN`，不做 Go 的完整 Unicode `IsPrint` 表。
 * @note 本模块依赖 `ErrorPtr`（`go2cpp/error.hpp`），错误按 Go 的 `ErrSyntax`/`ErrRange` 两类锚点区分，
 *       判断用身份比较 `Is(err, StrconvErrSyntax())`（与全项目一致，不做文本比较）。
 *
 * ## 模块定位
 * Go `strconv` 的对应物：数字/布尔 <-> 字符串的解析与格式化，外加 `Quote`。
 * 被 `fmt`（数字格式化与字符串引用）、JSON、配置解析和测试断言广泛使用。
 *
 * ## 本文件定义什么
 * - 错误锚点：`StrconvErrSyntax()` / `StrconvErrRange()`（身份比较，不做文本比较）；
 * - 结果结构：`StrconvIntResult` / `StrconvUintResult` / `StrconvFloatResult` /
 *   `StrconvBoolResult`（对应 Go 的多返回值 `(value, err)`）；
 * - 解析：`ParseUint` / `ParseInt` / `Atoi` / `ParseBool` / `ParseFloat`；
 * - 格式化：`FormatInt` / `FormatUint` / `Itoa` / `FormatBool` / `FormatFloat` / `Quote`。
 *
 * ## 阅读建议
 * 先看文件头「已对照并落实的非显然行为」（base=0 推断、下划线、越界钳制值），
 * 再看 `ParseUint` 的手动累加（为什么这里**不能**直接用 `std::from_chars`），
 * 最后看 `FormatFloat` 的 `to_chars` 分支与 `Quote` 的转义表。
 *
 * ## 为什么用 from_chars/to_chars 而不是 std::stoi/std::stod
 * - `std::stoi`/`std::stod` 用**异常**报错、**不返回钳制值**，且受 **locale** 影响
 *   （小数点、千分位），既无法对齐 Go 语义，也不保证 round-trip；
 * - `std::from_chars`/`std::to_chars` **locale 无关、无分配、返回明确 errc**；
 *   浮点 `to_chars` 默认就是**最短 round-trip**，正好对应 Go 的 `%g` 精度 -1；
 * - 但 `from_chars` **不认识** Go 的 `base=0` 推断与下划线，也**不会在越界时给出
 *   钳制值**，所以 `ParseUint`/`ParseInt` 在薄校验后改为**手动累加**（见其步骤），
 *   只有 `ParseFloat` 直接复用 `from_chars`（先剥符号、hex 前缀与下划线）。
 */

#pragma once

#include "go2cpp/error.hpp"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace go2cpp {

// ============================================================================
// 错误锚点（对应 Go 的 ErrSyntax / ErrRange）
// ============================================================================

/**
 * @brief 对应 `strconv.ErrSyntax` 的进程级身份锚点。
 * @note 故意泄漏（`new` 后不析构）：与 `JsonDepthExceededError` 同理，
 *       避免静态析构顺序让退出阶段的身份比较退化为「与空指针比较」。
 */
inline ErrorPtr StrconvErrSyntax() {
    static const ErrorPtr* const kError = new ErrorPtr(NewError("strconv: invalid syntax"));
    return *kError;
}

/// 对应 `strconv.ErrRange` 的进程级身份锚点。
inline ErrorPtr StrconvErrRange() {
    static const ErrorPtr* const kError = new ErrorPtr(NewError("strconv: value out of range"));
    return *kError;
}

namespace detail {

/// 构造一条 `Wrap(锚点, "strconv.Xxx: parsing \"<num>\"")` 形式的错误（对齐 Go 的 `NumError`）。
inline ErrorPtr StrconvError(const ErrorPtr& kind, const char* function, std::string_view num) {
    std::string message = "strconv.";
    message += function;
    message += ": parsing ";
    message += std::string(num);
    return Wrap(kind, std::move(message));
}

/// `underscoreOK` 的等价实现（Go `atoi.go`）：下划线必须在数字之间，且不能出现在进制前缀前。
inline bool UnderscoreOk(std::string_view text) {
    char saw = '^';                       // '^' 起始 / '0' 数字（含进制前缀）/ '_' 下划线 / '!' 其它
    std::size_t i = 0;
    if (!text.empty() && (text[0] == '-' || text[0] == '+')) text.remove_prefix(1);
    bool hex = false;
    if (text.size() >= 2 && text[0] == '0' &&
        (text[1] == 'b' || text[1] == 'B' || text[1] == 'o' || text[1] == 'O' ||
         text[1] == 'x' || text[1] == 'X')) {
        i = 2;
        saw = '0';
        hex = (text[1] == 'x' || text[1] == 'X');
    }
    for (; i < text.size(); ++i) {
        const char c = text[i];
        const bool digit = (c >= '0' && c <= '9') ||
                           (hex && ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')));
        if (digit) {
            saw = '0';
            continue;
        }
        if (c == '_') {
            if (saw != '0') return false;
            saw = '_';
            continue;
        }
        if (saw == '_') return false;
        saw = '!';
    }
    return saw != '_';
}

/// 单个字符到数字值（`base` 进制内合法时返回 0..35，否则 -1）。
inline int DigitValue(char c, int base) noexcept {
    int value = -1;
    if (c >= '0' && c <= '9') value = c - '0';
    else if (c >= 'a' && c <= 'z') value = c - 'a' + 10;
    else if (c >= 'A' && c <= 'Z') value = c - 'A' + 10;
    if (value < 0 || value >= base) return -1;
    return value;
}

/**
 * @brief 判断 8 字节块（小端读入）是否全为 ASCII 数字 `'0'..'9'`（SWAR）。
 *
 * @param chunk [in] `memcpy` 自输入文本的 8 字节；调用方保证可读 8 字节。
 * @return true 表示 8 个字节全部落在 `'0'..'9'`；否则返回 false（交由标量路径判定错误类型）。
 *
 * ## 步骤
 * step1. 先查最高位：任一字节 >= 0x80 都不是十进制数字（同时排除 UTF-8 多字节）；
 * step2. 每字节 `| 0x80` 后减 `'0'`：消除跨字节借位，`'0'..'9'` 落在 `0x80..0x89`；
 * step3. 两次高位判定：减 `'0'` 后高位为 0 => 字节 < `'0'`；再减 `':'` 后高位为 1 => 字节 > `'9'`。
 *
 * ## 并发/失败语义
 * 纯函数、无分配、无异常（`noexcept`）；对任意 8 字节输入都返回确定的布尔值。
 */
inline bool IsEightAsciiDigits(std::uint64_t chunk) noexcept {
    constexpr std::uint64_t kHighBits = 0x8080808080808080ULL;
    if ((chunk & kHighBits) != 0) return false;                   // 非 ASCII
    const std::uint64_t biased = (chunk | kHighBits) - 0x3030303030303030ULL;
    if ((biased & kHighBits) != kHighBits) return false;          // 存在 < '0'
    return ((biased - 0x0A0A0A0A0A0A0A0AULL) & kHighBits) == 0;   // 存在 > '9'
}

/**
 * @brief 把 8 个 ASCII 数字（小端）折叠为 0..99999999 的数值（SWAR）。
 *
 * @param chunk [in] 8 字节，必须已由 `IsEightAsciiDigits()` 判定为全数字。
 * @return 8 位十进制数值，`d0*10^7 + ... + d7`（`d0` 是低地址字节，即文本首字符）。
 *
 * ## 步骤
 * step1. 每字节减 `'0'` 得到 0..9（无借位，调用方已保证）；
 * step2. `v*10 + (v>>8)`：每字节变成相邻两位数字的十进制值 0..99；
 * step3. 掩码取出字节 0/4 与 2/6，用 `100 + 10^6<<32`、`1 + 10^4<<32` 两个常数乘加，
 *        右移 32 位即得 8 位结果（各中间项 < 2^32，无溢出）。
 */
inline std::uint32_t EightAsciiDigitsValue(std::uint64_t chunk) noexcept {
    std::uint64_t value = chunk - 0x3030303030303030ULL;   // 每字节 0..9
    value = (value * 10) + (value >> 8);                   // 每字节 0..99
    constexpr std::uint64_t kMask = 0x000000FF000000FFULL;
    constexpr std::uint64_t kMul1 = 0x000F424000000064ULL;  // 100 + (1000000 << 32)
    constexpr std::uint64_t kMul2 = 0x0000271000000001ULL;  // 1   + (10000  << 32)
    const std::uint64_t combined =
        (((value & kMask) * kMul1) + (((value >> 16) & kMask) * kMul2)) >> 32;
    return static_cast<std::uint32_t>(combined);
}

/**
 * @brief 判断 4 字节块（小端读入）是否全为 ASCII 数字 `'0'..'9'`（SWAR）。
 *
 * @param chunk [in] `memcpy` 自输入文本的 4 字节；调用方保证可读 4 字节。
 * @return true 表示 4 个字节全部落在 `'0'..'9'`。
 *
 * ## 并发/失败语义
 * 纯函数、`noexcept`、无分配。
 */
inline bool IsFourAsciiDigits(std::uint32_t chunk) noexcept {
    constexpr std::uint32_t kHighBits = 0x80808080U;
    if ((chunk & kHighBits) != 0) return false;                   // 非 ASCII
    const std::uint32_t biased = (chunk | kHighBits) - 0x30303030U;
    if ((biased & kHighBits) != kHighBits) return false;          // 存在 < '0'
    return ((biased - 0x0A0A0A0AU) & kHighBits) == 0;             // 存在 > '9'
}

/**
 * @brief 把 4 个 ASCII 数字（小端）折叠为 0..9999 的数值（SWAR）。
 *
 * @param chunk [in] 4 字节，必须已由 `IsFourAsciiDigits()` 判定为全数字。
 * @return 4 位十进制数值，`d0*10^3 + d1*10^2 + d2*10 + d3`。
 */
inline std::uint32_t FourAsciiDigitsValue(std::uint32_t chunk) noexcept {
    std::uint32_t value = chunk - 0x30303030U;   // 每字节 0..9
    value = (value * 10) + (value >> 8);         // byte0 = d0d1, byte2 = d2d3
    return (value & 0xFFU) * 100U + ((value >> 16) & 0xFFU);
}

/**
 * @brief base=10 的单遍解析（8/4 字节 SWAR 块 + 尾部标量），无堆分配。
 *
 * @param text [in] 已剥离符号/进制前缀的十进制数字文本（可为空）。
 * @param max_value [in] `bit_size` 对应的上限（64 位时为 `UINT64_MAX`）。
 * @param out [out] 成功时为解析值，溢出时为钳制值 `max_value`；语法错误时不变。
 * @return 0 = 成功；1 = 语法错误；2 = 溢出（`*out = max_value`）。
 *
 * ## 步骤
 * step1. `size > 19` 才需要块级溢出预判：19 位十进制上界 9.99e18 < `UINT64_MAX`；
 * step2. 先按 8 字节块批量解析，块内全数字才走快路径，否则退回标量以精确定位错误；
 * step3. 尾部再按 4 字节块批量解析，最后 <4 位逐位；
 * step4. 每块做 `acc*10^k+chunk` 的除法式溢出预判（不依赖 `__int128`，MSVC 可用）。
 *
 * ## 并发/失败语义
 * 纯函数、`noexcept`、无分配；返回 2 时调用方必须按 `ErrRange` 构造错误并给出钳制值。
 */
inline int ParseBase10(std::string_view text, std::uint64_t max_value,
                       std::uint64_t& out) noexcept {
    std::uint64_t accumulator = 0;
    std::size_t index = 0;
    const std::size_t size = text.size();
    constexpr std::uint64_t kBase = 10;
    if (size == 0) return 1;                        // 空文本是语法错误（如 ParseInt("-")）
    const std::uint64_t uint_max = std::numeric_limits<std::uint64_t>::max();
    // 19 位十进制最大 9999999999999999999 < UINT64_MAX：短串块级累加必不溢出。
    const bool may_overflow = size > 19;
    // 只有 64 位上限才启用大块：其余 bit_size 的上限 < 10^9 时块级预判会退化。
    if (max_value == uint_max) {
        while (index + 8 <= size) {
            std::uint64_t chunk = 0;
            std::memcpy(&chunk, text.data() + index, 8);
            if (!IsEightAsciiDigits(chunk)) break;
            const std::uint32_t chunk_value = EightAsciiDigitsValue(chunk);
            if (may_overflow) {
                const std::uint64_t room = uint_max - chunk_value;
                if (accumulator > room / 100000000ULL) {
                    out = max_value;
                    return 2;
                }
            }
            accumulator = accumulator * 100000000ULL + chunk_value;
            index += 8;
        }
        while (index + 4 <= size) {
            std::uint32_t chunk = 0;
            std::memcpy(&chunk, text.data() + index, 4);
            if (!IsFourAsciiDigits(chunk)) break;
            const std::uint32_t chunk_value = FourAsciiDigitsValue(chunk);
            if (may_overflow) {
                const std::uint64_t room = uint_max - chunk_value;
                if (accumulator > room / 10000ULL) {
                    out = max_value;
                    return 2;
                }
            }
            accumulator = accumulator * 10000ULL + chunk_value;
            index += 4;
        }
    }
    const std::uint64_t cutoff = max_value / kBase;
    const unsigned max_digit = static_cast<unsigned>(max_value % kBase);
    for (; index < size; ++index) {
        const unsigned digit = static_cast<unsigned>(text[index] - '0');
        if (digit > 9U) return 1;
        if (accumulator > cutoff || (accumulator == cutoff && digit > max_digit)) {
            out = max_value;
            return 2;
        }
        accumulator = accumulator * kBase + digit;
    }
    out = accumulator;
    return 0;
}

}  // namespace detail

// ============================================================================
// 结果类型（对应 Go 的多返回值 `(value, error)`）
// ============================================================================

/**
 * @brief `Atoi`/`ParseInt` 的结果。
 *
 * ## 定位
 * 被 `Parse*` 系列返回；调用方应同时检查 `error` 与 `value`（越界时 `value` 是
 * 钳制值而不是未定义内容）。
 *
 * ## 不变量
 * `ok()` 为真等价于 `error` 为空；`error` 非空时 `value` 仍有定义（Go 语义）。
 */
struct StrconvIntResult {
    std::int64_t value{0};
    ErrorPtr error;
    /// @brief 返回本次操作是否成功。
    bool ok() const noexcept { return !error; }
};

/**
 * @brief `ParseUint` 的结果。
 *
 * ## 定位
 * 被 `Parse*` 系列返回；调用方应同时检查 `error` 与 `value`（越界时 `value` 是
 * 钳制值而不是未定义内容）。
 *
 * ## 不变量
 * `ok()` 为真等价于 `error` 为空；`error` 非空时 `value` 仍有定义（Go 语义）。
 */
struct StrconvUintResult {
    std::uint64_t value{0};
    ErrorPtr error;
    /// @brief 返回本次操作是否成功。
    bool ok() const noexcept { return !error; }
};

/**
 * @brief `ParseFloat` 的结果。
 *
 * ## 定位
 * 被 `Parse*` 系列返回；调用方应同时检查 `error` 与 `value`（越界时 `value` 是
 * 钳制值而不是未定义内容）。
 *
 * ## 不变量
 * `ok()` 为真等价于 `error` 为空；`error` 非空时 `value` 仍有定义（Go 语义）。
 */
struct StrconvFloatResult {
    double value{0};
    ErrorPtr error;
    /// @brief 返回本次操作是否成功。
    bool ok() const noexcept { return !error; }
};

/**
 * @brief `ParseBool` 的结果。
 *
 * ## 定位
 * 被 `Parse*` 系列返回；调用方应同时检查 `error` 与 `value`（越界时 `value` 是
 * 钳制值而不是未定义内容）。
 *
 * ## 不变量
 * `ok()` 为真等价于 `error` 为空；`error` 非空时 `value` 仍有定义（Go 语义）。
 */
struct StrconvBoolResult {
    bool value{false};
    ErrorPtr error;
    /// @brief 返回本次操作是否成功。
    bool ok() const noexcept { return !error; }
};

// ============================================================================
// 解析
// ============================================================================

/**
 * @brief 对应 `strconv.ParseUint`。
 * @param text 待解析文本（不允许前后空格）。
 * @param base 2..36，或 0 表示自动推断（`0b`/`0o`/`0x` 前缀，或前导 `0` → 八进制）。
 * @param bit_size 0（视作 64）/8/16/32/64；越界值时返回 `ErrRange` **并给出钳制值**。
 *
 * ## 步骤
 * step1. 空串 -> `ErrSyntax`；
 * step2. `base == 0` 时推断进制（`0b`/`0o`/`0x` 前缀，或前导 `0` -> 八进制）；
 * step3. 校验 `base` 范围与 `bit_size`（0 视作 64）；
 * step4. 只在 `base == 0` 时允许 `_`，并用 `UnderscoreOk()` 校验位置；
 * step5. 手动逐位累加：先用 `cutoff`/`max_digit` 预判溢出；
 * step6. 溢出 -> 返回**钳制值** + `ErrRange`（这正是不能直接用 `from_chars` 的原因）。
 */
inline StrconvUintResult ParseUint(std::string_view text, int base, int bit_size) {
    StrconvUintResult result;
    if (text.empty()) {
        result.error = detail::StrconvError(StrconvErrSyntax(), "ParseUint", text);
        return result;
    }
    const std::string_view original = text;
    const bool base_zero = (base == 0);
    if (base_zero) {
        base = 10;
        if (text[0] == '0') {
            if (text.size() >= 3 && (text[1] == 'b' || text[1] == 'B')) {
                base = 2;
                text.remove_prefix(2);
            } else if (text.size() >= 3 && (text[1] == 'o' || text[1] == 'O')) {
                base = 8;
                text.remove_prefix(2);
            } else if (text.size() >= 3 && (text[1] == 'x' || text[1] == 'X')) {
                base = 16;
                text.remove_prefix(2);
            } else {
                base = 8;                      // ★ Go 语义：前导 0 但无字母前缀 → 八进制
                text.remove_prefix(1);
            }
        }
    } else if (base < 2 || base > 36) {
        result.error = detail::StrconvError(StrconvErrSyntax(), "ParseUint", original);
        return result;
    }
    if (bit_size == 0) bit_size = 64;
    if (bit_size < 0 || bit_size > 64) {
        result.error = detail::StrconvError(StrconvErrRange(), "ParseUint", original);
        return result;
    }
    if (text.empty()) {
        // "0"：base=0 下剥掉前导 0 后为空，但这是合法的零值（Go 返回 (0,nil)）。
        // 其它空串（如 "0x"）仍是语法错误。
        if (base_zero && original.size() == 1 && original[0] == '0') {
            result.value = 0;
            return result;
        }
        result.error = detail::StrconvError(StrconvErrSyntax(), "ParseUint", original);
        return result;
    }

    // 手动累加：既做语法校验，也做"越界时给出钳制值"（Go 行为）。
    const std::uint64_t max_value = bit_size == 64
                                        ? std::numeric_limits<std::uint64_t>::max()
                                        : ((std::uint64_t{1} << bit_size) - 1U);
    std::uint64_t accumulator = 0;
    if (!base_zero) {
        // 单遍快路径：base != 0 时 `_` 本身就是语法错误，无需先拷贝清洗。
        // base=10 走 8 字节 SWAR 块；其余进制逐位，语义与下方 cleaned 路径一致。
        if (base == 10) {
            const int status = detail::ParseBase10(text, max_value, accumulator);
            if (status == 0) {
                result.value = accumulator;
                return result;
            }
            if (status == 2) {
                result.value = accumulator;            // 钳制值
                result.error = detail::StrconvError(StrconvErrRange(), "ParseUint", original);
            } else {
                result.error = detail::StrconvError(StrconvErrSyntax(), "ParseUint", original);
            }
            return result;
        }
        const std::uint64_t cutoff = max_value / static_cast<std::uint64_t>(base);
        const int max_digit = static_cast<int>(max_value % static_cast<std::uint64_t>(base));
        for (const char c : text) {
            const int digit = detail::DigitValue(c, base);
            if (digit < 0) {
                result.error = detail::StrconvError(StrconvErrSyntax(), "ParseUint", original);
                return result;
            }
            if (accumulator > cutoff || (accumulator == cutoff && digit > max_digit)) {
                result.value = max_value;
                result.error = detail::StrconvError(StrconvErrRange(), "ParseUint", original);
                return result;
            }
            accumulator = accumulator * static_cast<std::uint64_t>(base) +
                          static_cast<std::uint64_t>(digit);
        }
        result.value = accumulator;
        return result;
    }

    // base==0：下划线可出现在数字之间，需要先清洗并校验位置（保留原行为）。
    bool saw_underscore = false;
    std::string cleaned;
    cleaned.reserve(text.size());
    for (const char c : text) {
        if (c == '_') {
            if (!base_zero) {                  // ★ 只有 base==0 才接受下划线
                result.error = detail::StrconvError(StrconvErrSyntax(), "ParseUint", original);
                return result;
            }
            saw_underscore = true;
            continue;
        }
        cleaned.push_back(c);
    }
    if (cleaned.empty()) {
        result.error = detail::StrconvError(StrconvErrSyntax(), "ParseUint", original);
        return result;
    }
    if (saw_underscore && !detail::UnderscoreOk(original)) {
        result.error = detail::StrconvError(StrconvErrSyntax(), "ParseUint", original);
        return result;
    }

    const std::uint64_t cutoff = max_value / static_cast<std::uint64_t>(base);
    const int max_digit = static_cast<int>(max_value % static_cast<std::uint64_t>(base));
    bool overflow = false;
    for (const char c : cleaned) {
        const int digit = detail::DigitValue(c, base);
        if (digit < 0) {
            result.error = detail::StrconvError(StrconvErrSyntax(), "ParseUint", original);
            return result;
        }
        if (accumulator > cutoff || (accumulator == cutoff && digit > max_digit)) {
            overflow = true;
            break;
        }
        accumulator = accumulator * static_cast<std::uint64_t>(base) + static_cast<std::uint64_t>(digit);
    }
    if (overflow) {
        result.value = max_value;
        result.error = detail::StrconvError(StrconvErrRange(), "ParseUint", original);
        return result;
    }
    result.value = accumulator;
    return result;
}

/**
 * @brief 对应 `strconv.ParseInt`。
 * @details 负号只在 `bitSize` 的**有符号**范围内检查（Go 用 `cutoff = 1 << (bitSize-1)`，
 *          允许 `-128` 但 `+127` 已是 `ErrRange`）。
 *
 * ## 步骤
 * step1. 剥前导 `+`/`-`，记录符号；
 * step2. 用 `ParseUint()` 解析绝对值（复用进制推断/下划线/钳制逻辑）；
 * step3. 按有符号范围检查：正数上限 `2^(n-1)-1`，负数下限 `-2^(n-1)`；
 * step4. 越界返回钳制值 + `ErrRange`；正常则应用符号返回。
 *
 * ## 边界
 * `bit_size` 的负边界允许 `-128`，正边界不允许 `+128`（与 Go 的 cutoff 语义一致）。
 */
inline StrconvIntResult ParseInt(std::string_view text, int base, int bit_size) {
    StrconvIntResult result;
    if (text.empty()) {
        result.error = detail::StrconvError(StrconvErrSyntax(), "ParseInt", text);
        return result;
    }
    const std::string_view original = text;
    bool negative = false;
    if (text[0] == '+') {
        text.remove_prefix(1);
    } else if (text[0] == '-') {
        negative = true;
        text.remove_prefix(1);
    }
    // 快速路径（base=10、64 位）：直接单遍 SWAR 解析绝对值，跳过 `ParseUint()` 的
    // `StrconvUintResult` 中间对象，成功路径只剩范围检查与符号应用。
    if (base == 10 && (bit_size == 0 || bit_size == 64)) {
        std::uint64_t magnitude_value = 0;
        const int status =
            detail::ParseBase10(text, std::numeric_limits<std::uint64_t>::max(), magnitude_value);
        if (status == 1) {
            result.error = detail::StrconvError(StrconvErrSyntax(), "ParseInt", original);
            return result;
        }
        // status == 2 时 `magnitude_value` 是 UINT64_MAX，必然超出有符号范围。
        constexpr std::uint64_t kCutoff = std::uint64_t{1} << 63;
        if (!negative) {
            if (magnitude_value >= kCutoff) {
                result.value = std::numeric_limits<std::int64_t>::max();
                result.error = detail::StrconvError(StrconvErrRange(), "ParseInt", original);
                return result;
            }
            result.value = static_cast<std::int64_t>(magnitude_value);
            return result;
        }
        if (magnitude_value > kCutoff) {
            result.value = std::numeric_limits<std::int64_t>::min();
            result.error = detail::StrconvError(StrconvErrRange(), "ParseInt", original);
            return result;
        }
        result.value = magnitude_value == kCutoff
                           ? std::numeric_limits<std::int64_t>::min()
                           : -static_cast<std::int64_t>(magnitude_value);
        return result;
    }
    const StrconvUintResult magnitude = ParseUint(text, base, bit_size);
    if (!magnitude.ok() && !Is(magnitude.error, StrconvErrRange())) {
        result.error = detail::StrconvError(StrconvErrSyntax(), "ParseInt", original);
        return result;
    }
    // Go 的 ParseInt 在 ParseUint 之后拒绝越界 bitSize（syntaxError、值 0）。
    // 必须先于 cutoff 计算返回：旧实现把 bitSize=65 算成 `1 << (65-1)`、把
    // bitSize=-1 算成 `1 << unsigned(-2)`，两者都是移位 UB（P2-10，UBSan 实测）。
    if (bit_size < 0 || bit_size > 64) {
        result.value = 0;
        result.error = detail::StrconvError(StrconvErrSyntax(), "ParseInt", original);
        return result;
    }
    const int size = (bit_size == 0) ? 64 : bit_size;
    // 此处 size ∈ [1, 64]，size-1 ∈ [0, 63]；`uint64_t{1} << 63` 是合法的，
    // 不再有负数/64 位移风险。
    const std::uint64_t cutoff = std::uint64_t{1} << static_cast<unsigned>(size - 1);
    if (!negative && magnitude.value >= cutoff) {
        result.value = static_cast<std::int64_t>(cutoff - 1);
        result.error = detail::StrconvError(StrconvErrRange(), "ParseInt", original);
        return result;
    }
    if (negative && magnitude.value > cutoff) {
        result.value = -static_cast<std::int64_t>(cutoff);
        result.error = detail::StrconvError(StrconvErrRange(), "ParseInt", original);
        return result;
    }
    if (!magnitude.ok()) {                       // 上游已给出 ErrRange 的钳制值
        result.value = static_cast<std::int64_t>(magnitude.value);
        result.error = magnitude.error;
        return result;
    }
    std::int64_t value = static_cast<std::int64_t>(magnitude.value);
    if (negative) value = -value;
    result.value = value;
    return result;
}

/// 对应 `strconv.Atoi`（等价于 `ParseInt(s, 10, 0)`）。
inline StrconvIntResult Atoi(std::string_view text) { return ParseInt(text, 10, 0); }

/**
 * @brief 对应 `strconv.ParseBool`。
 * @details 接受集**精确**为：`1 t T true TRUE True` / `0 f F false FALSE False`；其余（含带空格）→ `ErrSyntax`。
 */
inline StrconvBoolResult ParseBool(std::string_view text) {
    StrconvBoolResult result;
    if (text == "1" || text == "t" || text == "T" || text == "true" || text == "TRUE" ||
        text == "True") {
        result.value = true;
        return result;
    }
    if (text == "0" || text == "f" || text == "F" || text == "false" || text == "FALSE" ||
        text == "False") {
        result.value = false;
        return result;
    }
    result.error = detail::StrconvError(StrconvErrSyntax(), "ParseBool", text);
    return result;
}

/// 内部：大小写不敏感的前缀比较（供特殊浮点值识别）。
namespace detail {
inline bool EqualIgnoreCase(std::string_view text, std::string_view expected) {
    if (text.size() != expected.size()) return false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        char a = text[i];
        char b = expected[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}
}  // namespace detail

/**
 * @brief 对应 `strconv.ParseFloat`。
 * @details 接受十进制/十六进制浮点、科学计数法、数字间的下划线，以及
 *          `inf`/`infinity`/`nan`（大小写不敏感，可带符号）；**不接受前后空格**。
 * @param bit_size 32 或 64（32 时按 `float` 精度校验，超出返回 `ErrRange`）。
 *
 * ## 步骤
 * step1. 校验 `bit_size`（只允许 32/64）与空串；
 * step2. 剥前导符号（`from_chars` 不接受 `+`）；
 * step3. 识别特殊值 `inf`/`infinity`/`nan`（大小写不敏感）；
 * step4. 校验并剥离下划线（`from_chars` 不认识 `_`），剥 hex 的 `0x` 前缀；
 * step5. `std::from_chars()` 解析，要求消费完整个输入（`ptr == end`）；
 * step6. `bit_size == 32` 时按 float 收窄，溢出返回 `ErrRange`。
 */
inline StrconvFloatResult ParseFloat(std::string_view text, int bit_size) {
    StrconvFloatResult result;
    if (bit_size != 32 && bit_size != 64) {
        result.error = detail::StrconvError(StrconvErrSyntax(), "ParseFloat", text);
        return result;
    }
    const std::string_view original = text;
    if (text.empty()) {
        result.error = detail::StrconvError(StrconvErrSyntax(), "ParseFloat", text);
        return result;
    }

    // 符号剥离（std::from_chars 不接受前导 '+'）。
    bool negative = false;
    std::string_view body = text;
    if (body[0] == '+' || body[0] == '-') {
        negative = body[0] == '-';
        body.remove_prefix(1);
        if (body.empty()) {
            result.error = detail::StrconvError(StrconvErrSyntax(), "ParseFloat", original);
            return result;
        }
    }

    // 特殊值（Go：inf / infinity / nan，大小写不敏感）。
    if (detail::EqualIgnoreCase(body, "inf") || detail::EqualIgnoreCase(body, "infinity")) {
        result.value = negative ? -std::numeric_limits<double>::infinity()
                                : std::numeric_limits<double>::infinity();
        return result;
    }
    if (detail::EqualIgnoreCase(body, "nan")) {
        result.value = std::numeric_limits<double>::quiet_NaN();
        return result;
    }

    // 下划线：按 Go 规则校验后剥离（from_chars 不认识 '_'）。
    std::string cleaned;
    bool saw_underscore = false;
    for (const char c : body) {
        if (c == '_') {
            saw_underscore = true;
            continue;
        }
        cleaned.push_back(c);
    }
    if (cleaned.empty()) {
        result.error = detail::StrconvError(StrconvErrSyntax(), "ParseFloat", original);
        return result;
    }
    if (saw_underscore && !detail::UnderscoreOk(body)) {
        result.error = detail::StrconvError(StrconvErrSyntax(), "ParseFloat", original);
        return result;
    }

    bool hex = cleaned.size() > 2 && cleaned[0] == '0' &&
               (cleaned[1] == 'x' || cleaned[1] == 'X');
    if (hex) {
        // ★ std::from_chars 的 hex 浮点格式**不含** `0x` 前缀，而 Go 的输入含前缀。
        cleaned.erase(0, 2);
    }
    double value = 0;
    const char* const begin = cleaned.data();
    const char* const end = cleaned.data() + cleaned.size();
    const auto format = hex ? std::chars_format::hex : std::chars_format::general;
    const auto parsed = std::from_chars(begin, end, value, format);
    if (parsed.ec != std::errc() || parsed.ptr != end) {
        result.error = detail::StrconvError(StrconvErrSyntax(), "ParseFloat", original);
        return result;
    }
    if (negative) value = -value;
    if (bit_size == 32) {
        const float narrowed = static_cast<float>(value);
        if (std::isinf(narrowed) && !std::isinf(value)) {
            result.value = narrowed > 0 ? std::numeric_limits<double>::infinity()
                                        : -std::numeric_limits<double>::infinity();
            result.error = detail::StrconvError(StrconvErrRange(), "ParseFloat", original);
            return result;
        }
        value = static_cast<double>(narrowed);
    }
    result.value = value;
    return result;
}

// ============================================================================
// 格式化
// ============================================================================

/// 对应 `strconv.FormatInt`（`base` 2..36，小写字母；非法 base 抛 `std::logic_error`）。
/**
 * @brief 对应 `strconv.FormatInt`（base 2..36，小写字母）。
 *
 * ## 步骤
 * step1. 非法 base 抛 `std::logic_error`（与 Go 的 panic 对齐）；
 * step2. 取绝对值时用 `~x + 1`，避免 `INT64_MIN` 取负溢出；
 * step3. 从缓冲区尾部向前填数字，最后补 `-`，再构造字符串。
 */
inline std::string FormatInt(std::int64_t value, int base) {
    if (base < 2 || base > 36) throw std::logic_error("strconv.FormatInt: invalid base");
    const bool negative = value < 0;
    std::uint64_t magnitude = negative
                                  ? (~static_cast<std::uint64_t>(value) + 1U)   // 避免 INT64_MIN 取负溢出
                                  : static_cast<std::uint64_t>(value);
    char buffer[70];
    char* cursor = buffer + sizeof(buffer);
    do {
        const int digit = static_cast<int>(magnitude % static_cast<std::uint64_t>(base));
        *--cursor = static_cast<char>(digit < 10 ? ('0' + digit) : ('a' + digit - 10));
        magnitude /= static_cast<std::uint64_t>(base);
    } while (magnitude != 0);
    if (negative) *--cursor = '-';
    return std::string(cursor, buffer + sizeof(buffer));
}

/// 对应 `strconv.FormatUint`。
inline std::string FormatUint(std::uint64_t value, int base) {
    if (base < 2 || base > 36) throw std::logic_error("strconv.FormatUint: invalid base");
    char buffer[70];
    char* cursor = buffer + sizeof(buffer);
    do {
        const int digit = static_cast<int>(value % static_cast<std::uint64_t>(base));
        *--cursor = static_cast<char>(digit < 10 ? ('0' + digit) : ('a' + digit - 10));
        value /= static_cast<std::uint64_t>(base);
    } while (value != 0);
    return std::string(cursor, buffer + sizeof(buffer));
}

/// 对应 `strconv.Itoa`（等价 `FormatInt(i, 10)`）。
inline std::string Itoa(std::int64_t value) { return FormatInt(value, 10); }

/// 对应 `strconv.FormatBool`。
inline std::string FormatBool(bool value) { return value ? "true" : "false"; }

/**
 * @brief 对应 `strconv.FormatFloat`（子集）。
 * @param format `'f'`（定点）、`'e'`（指数）、`'g'`（通用/最短）。
 * @param precision `'f'`/`'e'` 为小数位数；`'g'` 为有效数字位；**-1 表示最短可往返表示**。
 * @param bit_size 32 或 64。
 * @note Go 的 `'b'`/`'x'`/`'X'` 未实现 —— 抛 `std::logic_error`（已在文件头列为边界）。
 *
 * ## 步骤
 * step1. 校验 `bit_size` 与 format（只支持 `f`/`e`/`g`）；
 * step2. 特殊值直接返回 `NaN`/`+Inf`/`-Inf`（Go 的拼写）；
 * step3. `g` + precision -1 -> `to_chars()` 默认的最短 round-trip；
 * step4. 其它组合 -> `to_chars` 的 fixed/scientific/general + precision 重载；
 * step5. `to_chars` 失败抛 `std::runtime_error`（缓冲区足够大，正常不会发生）。
 */
inline std::string FormatFloat(double value, char format, int precision, int bit_size) {
    if (bit_size != 32 && bit_size != 64) throw std::logic_error("strconv.FormatFloat: bad bitSize");
    if (format != 'f' && format != 'e' && format != 'g') {
        throw std::logic_error("strconv.FormatFloat: only 'f'/'e'/'g' are supported");
    }
    if (std::isnan(value)) return "NaN";
    if (std::isinf(value)) return value < 0 ? "-Inf" : "+Inf";

    const double rounded = (bit_size == 32) ? static_cast<double>(static_cast<float>(value)) : value;
    if (format == 'g' && precision == -1) {
        // 最短可往返表示：C++17 的 to_chars 默认即 shortest round-trip。
        char buffer[64];
        const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), rounded);
        if (converted.ec == std::errc()) return std::string(buffer, converted.ptr);
        throw std::runtime_error("strconv.FormatFloat: to_chars failed");
    }

    // 'f' / 'e' 用定点或科学计数法；'g' 带 precision 时用 to_chars 的 precision 重载。
    // 快路径仍是 512B 栈缓冲（绝大多数调用都能容纳）；大精度/大指数需要的
    // 字符数超过 512 时，按 `precision + 400` 动态扩容后重试——400B 覆盖
    // double 最长整数部分（309 位）、符号、小数点与 `e+308` 指数。旧实现
    // 固定 `char buffer[512]`，`FormatFloat(1e308, 'f', 350, 64)` 需要 660
    // 字符，to_chars 返回 value_too_large 后直接抛异常（P2-10）。
    const int effective = precision < 0 ? 6 : precision;
    const std::chars_format charset = format == 'f'   ? std::chars_format::fixed
                                     : format == 'e' ? std::chars_format::scientific
                                                     : std::chars_format::general;
    char buffer[512];
    const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), rounded, charset,
                                         effective);
    if (converted.ec == std::errc()) return std::string(buffer, converted.ptr);
    if (converted.ec != std::errc::value_too_large) {
        throw std::runtime_error("strconv.FormatFloat: to_chars failed");
    }
    const std::uint64_t precision_bound =
        static_cast<std::uint64_t>(effective < 0 ? 0 : effective) + 400U;
    std::vector<char> dynamic_buffer(static_cast<std::size_t>(precision_bound));
    const auto retried = std::to_chars(dynamic_buffer.data(),
                                       dynamic_buffer.data() + dynamic_buffer.size(),
                                       rounded, charset, effective);
    if (retried.ec == std::errc()) {
        return std::string(dynamic_buffer.data(), retried.ptr);
    }
    throw std::runtime_error("strconv.FormatFloat: to_chars failed");
}

/**
 * @brief 对应 `strconv.Quote`（子集：双引号 + Go 常用转义）。
 * @note ASCII 可打印字符直出；`\a\b\f\n\r\t\v\\\"` 用短转义；
 *       其余字节用 `\xNN`，非 ASCII 的合法 UTF-8 序列用 `\uNNNN`（见文件头边界说明）。
 *
 * ## 步骤
 * step1. 输出开引号；
 * step2. 短转义表（`\a\b\f\n\r\t\v\\\"`）直接映射；
 * step3. ASCII 可打印字符原样输出；
 * step4. 其余字节输出 `\xNN`（不区分是否合法 UTF-8，见文件头边界）；
 * step5. 输出闭引号。
 */
inline std::string Quote(std::string_view text) {
    std::string result;
    result.reserve(text.size() + 2);
    result.push_back('"');
    for (std::size_t i = 0; i < text.size();) {
        const auto byte = static_cast<unsigned char>(text[i]);
        switch (byte) {
            case '\a': result += "\\a"; ++i; continue;
            case '\b': result += "\\b"; ++i; continue;
            case '\f': result += "\\f"; ++i; continue;
            case '\n': result += "\\n"; ++i; continue;
            case '\r': result += "\\r"; ++i; continue;
            case '\t': result += "\\t"; ++i; continue;
            case '\v': result += "\\v"; ++i; continue;
            case '\\': result += "\\\\"; ++i; continue;
            case '"': result += "\\\""; ++i; continue;
            default: break;
        }
        if (byte >= 0x20U && byte < 0x7FU) {
            result.push_back(static_cast<char>(byte));
            ++i;
            continue;
        }
        static const char* const kHexDigits = "0123456789abcdef";
        result += "\\x";
        result.push_back(kHexDigits[(byte >> 4) & 0x0FU]);
        result.push_back(kHexDigits[byte & 0x0FU]);
        ++i;
    }
    result.push_back('"');
    return result;
}

/// 对应 `strconv.AppendInt` 的便捷形式（本项目直接返回字符串，语义等价于 `Itoa` 的 base 版本）。
inline std::string AppendInt(std::int64_t value, int base) { return FormatInt(value, base); }

}  // namespace go2cpp
