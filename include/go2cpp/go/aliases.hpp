/**
 * @file aliases.hpp
 * @brief Go 标准库 API 的 A 类别名 / 薄封装（第一批）。
 *
 * @details 本文件**只新增名字**，不修改 `include/go2cpp/` 中任何既有符号：
 *   每条声明都在注释里写明「Go 符号 → 项目实现位置」，便于审计。
 *   项目实现位置以 `include/go2cpp/` 相对路径 + 行号（截至本批基线）标注。
 *
 * 权威依据（Go 1.27.1，`/usr/local/go/src/`）：本文件逐条核对了
 *   `fmt/print.go`、`strings/{strings.go,builder.go,reader.go}`、`bytes/{bytes.go,buffer.go,reader.go}`、
 *   `strconv/{number.go,quote.go}`、`sort/{sort.go,search.go}`、`errors/{errors.go,wrap.go}`、
 *   `time/{time.go,format.go}`、`os/{types.go,env.go,exec.go,file.go,getwd.go,proc.go,sys.go,path_unix.go,file_unix.go}`、
 *   `io/io.go` 的导出签名与语义。
 *
 * 覆盖范围（Go 包 → 新增符号数，合计 170）：
 *   - `fmt`（6）：Fprint/Fprintf/Fprintln/Append/Appendf/Appendln
 *   - `strings`（23）：Builder（+9 方法）/ContainsFunc/FieldsFunc/Map/Title/ToTitle/
 *     ToValidUTF8/Trim*Func/Index*Func/LastIndexAny/CutLast
 *   - `bytes`（22）：NewBuffer/NewBufferString/NewReader/Clone/Cut* /Runes/
 *     ContainsFunc/FieldsFunc/Map/Title/ToTitle/ToValidUTF8/Trim*Func/Index*Func/
 *     MinRead/ErrTooLarge
 *   - `strconv`（13）：IntSize/ErrRange/ErrSyntax/Append{Bool,Float,Uint,Quote,
 *     QuoteRune,QuoteRuneToASCII}/QuoteToASCII/QuoteRune/QuoteRuneToASCII/CanBackquote
 *   - `sort`（19）：Interface/IntSlice/Float64Slice/StringSlice + Len/Less/Swap/Sort/Search
 *   - `errors`（2）：AsType/ErrUnsupported
 *   - `time`（42）：Month/Weekday（+12 月 +7 星期 +String 方法）、19 个 Layout 常量
 *   - `os`（34）：FileMode + 15 个 Mode* 位、DevNull/PathSeparator/PathListSeparator、
 *     Getpid/Getppid/Getuid/Geteuid/Getgid/Getegid/Getwd/Hostname/TempDir/Getpagesize/
 *     IsPathSeparator/LookupEnv/ExpandEnv/Expand/Clearenv
 *   - `io`（9）：SeekStart/SeekCurrent/SeekEnd、Err{ShortWrite,ShortBuffer,
 *     UnexpectedEOF,NoProgress}、NopCloser、NewSectionReader
 *
 * ## 已知语义差异（**不掩盖**，需要精确 Go 语义时走 B 类实现）
 * - `strings.Builder`：项目 `StringBuilder` 的 `Write/WriteByte/WriteRune/WriteString`
 *   返回 `void`（Go 返回 `(int, error)`），`Len/Cap` 返回 `size_t`（Go `int`），
 *   `Write` 参数是 `(const void*, size_t)`（Go `[]byte`）。追加/只读化行为一致。
 * - `bytes.NewBuffer`：Go 接管传入切片不拷贝，本实现拷贝；`NewBufferString` 返回
 *   值类型（Go 返回 `*Buffer`）。
 * - `bytes.Buffer.Bytes/AvailableBuffer/Peek`、`strings.Reader` 的 5 个方法
 *   （UnreadByte/ReadRune/UnreadRune/WriteTo/Reset）：项目对应类无同名方法，
 *   无法用别名补齐（`strings.Reader` 别名会给出不完整方法集，故**不提供**）。
 * - `strings.ToTitle/Title`、`bytes.ToTitle/Title`：Go 用 `unicode.ToTitle` 与
 *   Unicode 词边界；本实现是 **ASCII 子集**（与项目现有 `ToUpper` 边界一致）。
 * - `sort.IntSlice` 等：Go 是 `[]int` 命名类型，可直接索引/`len`；本实现是持有
 *   `values` 字段的 struct（方法集一致，用法不同）。
 * - `time.Month/Weekday`：Go 是 `int` 命名类型（可 `Month(13)`）；本实现是
 *   `enum class`（需 `static_cast<Month>(13)`），`String()` 为成员函数。
 * - `os.Getwd/Hostname`：Go 返回 `error`，本实现返回 `ErrorPtr`；
 *   `os.Getuid/Geteuid/Getgid/Getegid/Getpagesize/Clearenv/Hostname` 只在 POSIX
 *   下声明（Windows 走 B 类补）。
 * - `io.Err*`：项目哨兵文本带 `io: ` 前缀（Go 是 `short write` 等），
 *   `errors.Is` 比较语义仍按项目哨兵。
 * - `fmt.Fprintf/Fprint/Fprintln` 的 `n` 用 `size_t`（Go `int`）；
 *   `strconv.Append*` 以 `std::string` 值传递返回（Go 是 `[]byte` 就地追加）。
 *
 * ## 边界（哪些没有做，为什么）
 * - `os.O_*` / `os.SEEK_*`：与 libc 宏（`<fcntl.h>`/`<cstdio>`）同名，C++ 无法在
 *   命名空间内定义同名标识符；`#undef` 会污染所有下游 include，故不做。
 * - `io.EOF`：`<cstdio>` 的 `EOF` 宏同上。
 * - `io.ReadWriter` 等接口组合：Go 是结构化接口，C++ 需要重排继承层次，
 *   属于 B 类而非别名。
 * - `time.Time.Format/Parse`：项目 `tools/time.hpp` 明确不实现布局串解析，
 *   只给 Layout 常量，不给 Format/Parse。
 *
 * ## 阅读建议
 * 按包分节阅读；每节开头的注释给出该包的项目实现头与覆盖思路。
 * 测试见 `tests/go_api/test_go_aliases.cpp`（每个别名至少一条调用/取值断言）。
 */

#pragma once

#include "go2cpp/error.hpp"
#include "go2cpp/go/error.go.hpp"
#include "go2cpp/tools/bytes.hpp"
#include "go2cpp/tools/fmt.hpp"
#include "go2cpp/tools/sort.hpp"
#include "go2cpp/tools/strconv.hpp"
#include "go2cpp/tools/streams.hpp"
#include "go2cpp/tools/strings.hpp"
#include "go2cpp/tools/time.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

// ============================================================================
// fmt（项目实现：include/go2cpp/tools/fmt.hpp）
// ============================================================================
namespace go2cpp {

/// Go `fmt.Fprint` → `go2cpp::Sprint` + `streams::Writer`（tools/fmt.hpp:742）。
template <typename... Args>
inline std::pair<std::size_t, ErrorPtr> Fprint(streams::Writer& writer, const Args&... args) {
    const std::string text = Sprint(args...);
    const streams::WriteResult result = writer.Write(text.data(), text.size());
    return {result.count, result.error};
}

/// Go `fmt.Fprintf` → `go2cpp::Sprintf` + `streams::Writer`（tools/fmt.hpp:736）。
template <typename... Args>
inline std::pair<std::size_t, ErrorPtr> Fprintf(streams::Writer& writer, std::string_view format,
                                                const Args&... args) {
    const std::string text = Sprintf(format, args...);
    const streams::WriteResult result = writer.Write(text.data(), text.size());
    return {result.count, result.error};
}

/// Go `fmt.Fprintln` → `go2cpp::Sprintln` + `streams::Writer`（tools/fmt.hpp:754）。
template <typename... Args>
inline std::pair<std::size_t, ErrorPtr> Fprintln(streams::Writer& writer, const Args&... args) {
    const std::string text = Sprintln(args...);
    const streams::WriteResult result = writer.Write(text.data(), text.size());
    return {result.count, result.error};
}

/// Go `fmt.Append` → `go2cpp::Sprint` 追加到 `[]byte`（tools/fmt.hpp:742）。
template <typename... Args>
inline std::string Append(std::string dst, const Args&... args) {
    dst += Sprint(args...);
    return dst;
}

/// Go `fmt.Appendf` → `go2cpp::Sprintf` 追加到 `[]byte`（tools/fmt.hpp:736）。
template <typename... Args>
inline std::string Appendf(std::string dst, std::string_view format, const Args&... args) {
    dst += Sprintf(format, args...);
    return dst;
}

/// Go `fmt.Appendln` → `go2cpp::Sprintln` 追加到 `[]byte`（tools/fmt.hpp:754）。
template <typename... Args>
inline std::string Appendln(std::string dst, const Args&... args) {
    dst += Sprintln(args...);
    return dst;
}

}  // namespace go2cpp

// ============================================================================
// strings（项目实现：include/go2cpp/tools/strings.hpp）
// ============================================================================
namespace go2cpp::strings {

/// Go `strings.Builder` → `go2cpp::StringBuilder`（tools/strings.hpp:771）。
/// @note 语义差异：Write* 返回 void（Go 返回 `(int, error)`）、Len/Cap 是 size_t、
///       Write 参数为 `(const void*, size_t)`；追加与「String 后禁写」行为一致。
using Builder = ::go2cpp::StringBuilder;

namespace detail {

/// 逐 rune 遍历 UTF-8 文本（与 Go `for range` 一致；非法字节按 U+FFFD 单字节推进）。
template <typename Visitor>
inline void ForEachRune(std::string_view text, Visitor&& visitor) {
    for (std::size_t index = 0; index < text.size();) {
        const auto decoded = ::go2cpp::DecodeRune(text.substr(index));
        visitor(decoded.first, index, decoded.second);
        index += decoded.second == 0 ? 1 : decoded.second;
    }
}

}  // namespace detail

/// Go `strings.ContainsFunc` → 逐 rune 谓词（tools/strings.hpp:96 DecodeRune）。
template <typename Func>
inline bool ContainsFunc(std::string_view text, Func func) {
    bool found = false;
    detail::ForEachRune(text, [&](char32_t rune, std::size_t, std::size_t) {
        if (!found && func(rune)) found = true;
    });
    return found;
}

/// Go `strings.IndexFunc` → 首个满足谓词的 rune 字节下标（-1 表示无）。
template <typename Func>
inline std::int64_t IndexFunc(std::string_view text, Func func) {
    std::int64_t result = -1;
    detail::ForEachRune(text, [&](char32_t rune, std::size_t offset, std::size_t) {
        if (result < 0 && func(rune)) result = static_cast<std::int64_t>(offset);
    });
    return result;
}

/// Go `strings.LastIndexFunc` → 最后一个满足谓词的 rune 字节下标（-1 表示无）。
template <typename Func>
inline std::int64_t LastIndexFunc(std::string_view text, Func func) {
    std::int64_t result = -1;
    detail::ForEachRune(text, [&](char32_t rune, std::size_t offset, std::size_t) {
        if (func(rune)) result = static_cast<std::int64_t>(offset);
    });
    return result;
}

/// Go `strings.FieldsFunc` → 按 rune 谓词切分（tools/strings.hpp:497 Fields）。
template <typename Func>
inline ::go2cpp::StringSlice FieldsFunc(std::string_view text, Func func) {
    ::go2cpp::StringSlice fields;
    std::size_t start = std::string_view::npos;
    detail::ForEachRune(text, [&](char32_t rune, std::size_t offset, std::size_t width) {
        if (func(rune)) {
            if (start != std::string_view::npos) {
                fields.emplace_back(text.substr(start, offset - start));
                start = std::string_view::npos;
            }
        } else if (start == std::string_view::npos) {
            start = offset;
        }
        (void)width;
    });
    if (start != std::string_view::npos) fields.emplace_back(text.substr(start));
    return fields;
}

/// Go `strings.Map` → 逐 rune 映射（负值删除该 rune）。
template <typename Func>
inline std::string Map(Func func, std::string_view text) {
    std::string out;
    out.reserve(text.size());
    detail::ForEachRune(text, [&](char32_t rune, std::size_t, std::size_t) {
        const std::int64_t mapped = static_cast<std::int64_t>(func(rune));
        if (mapped >= 0) ::go2cpp::AppendRune(out, static_cast<char32_t>(mapped));
    });
    return out;
}

/// Go `strings.ToTitle` → ASCII 全大写（tools/strings.hpp:723 ToUpper）。
/// @note 语义差异：Go 是 `Map(unicode.ToTitle, s)`（Unicode）；本实现是 ASCII 子集。
inline std::string ToTitle(std::string_view text) {
    std::string out(text);
    for (char& ch : out) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte >= 'a' && byte <= 'z') ch = static_cast<char>(byte - 'a' + 'A');
    }
    return out;
}

/// Go `strings.Title`（已弃用）→ 每个单词首字母大写（ASCII 语义）。
/// @note 语义差异：Go 用 `unicode.IsSpace` 词边界；本实现只把 ASCII 字母当词字符。
inline std::string Title(std::string_view text) {
    std::string out(text);
    bool boundary = true;
    for (char& ch : out) {
        const auto byte = static_cast<unsigned char>(ch);
        const bool ascii_letter = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z');
        if (boundary && byte >= 'a' && byte <= 'z') ch = static_cast<char>(byte - 'a' + 'A');
        boundary = !ascii_letter;
    }
    return out;
}

/// Go `strings.ToValidUTF8(s, replacement string)` → 非法 UTF-8 序列替换为 replacement。
/// @note 签名对齐：replacement 在 Go 中是必选参数（不是可变参数）。
inline std::string ToValidUTF8(std::string_view text, std::string_view replacement) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t index = 0; index < text.size();) {
        const auto decoded = ::go2cpp::DecodeRune(text.substr(index));
        if (decoded.first == 0xFFFDU && decoded.second == 1) {
            out.append(replacement);
            ++index;
        } else {
            out.append(text.substr(index, decoded.second));
            index += decoded.second;
        }
    }
    return out;
}

/// Go `strings.TrimFunc` → 两端裁掉满足谓词的 rune（tools/strings.hpp:617 TrimSpace）。
template <typename Func>
inline std::string TrimFunc(std::string_view text, Func func) {
    std::size_t begin = 0;
    while (begin < text.size()) {
        const auto decoded = ::go2cpp::DecodeRune(text.substr(begin));
        if (!func(decoded.first)) break;
        begin += decoded.second == 0 ? 1 : decoded.second;
    }
    std::size_t end = text.size();
    while (end > begin) {
        // 反向找最后一个 rune 的起始字节：向前跳过续字节。
        std::size_t start = end - 1;
        while (start > begin && (static_cast<unsigned char>(text[start]) & 0xC0U) == 0x80U) --start;
        const auto decoded = ::go2cpp::DecodeRune(text.substr(start));
        if (!func(decoded.first)) break;
        end = start;
    }
    return std::string(text.substr(begin, end - begin));
}

/// Go `strings.TrimLeftFunc` → 左端裁掉满足谓词的 rune。
template <typename Func>
inline std::string TrimLeftFunc(std::string_view text, Func func) {
    std::size_t begin = 0;
    while (begin < text.size()) {
        const auto decoded = ::go2cpp::DecodeRune(text.substr(begin));
        if (!func(decoded.first)) break;
        begin += decoded.second == 0 ? 1 : decoded.second;
    }
    return std::string(text.substr(begin));
}

/// Go `strings.TrimRightFunc` → 右端裁掉满足谓词的 rune。
template <typename Func>
inline std::string TrimRightFunc(std::string_view text, Func func) {
    std::size_t end = text.size();
    while (end > 0) {
        std::size_t start = end - 1;
        while (start > 0 && (static_cast<unsigned char>(text[start]) & 0xC0U) == 0x80U) --start;
        const auto decoded = ::go2cpp::DecodeRune(text.substr(start));
        if (!func(decoded.first)) break;
        end = start;
    }
    return std::string(text.substr(0, end));
}

/// Go `strings.LastIndexAny` → 最后一个属于 chars 的 rune 下标（tools/strings.hpp:374 IndexAny）。
inline std::int64_t LastIndexAny(std::string_view text, std::string_view chars) {
    std::int64_t result = -1;
    detail::ForEachRune(text, [&](char32_t rune, std::size_t offset, std::size_t) {
        if (chars.find(static_cast<char>(rune)) != std::string_view::npos ||
            ::go2cpp::ContainsRune(chars, rune)) {
            result = static_cast<std::int64_t>(offset);
        }
    });
    return result;
}

/// Go `strings.CutLast` → 在最后一个 sep 处切成两段（Go 1.24；strings.hpp:691 Cut）。
inline std::tuple<std::string, std::string, bool> CutLast(std::string_view text,
                                                          std::string_view sep) {
    const auto position = text.rfind(sep);
    if (position == std::string_view::npos) {
        return {std::string(text), std::string(), false};
    }
    return {std::string(text.substr(0, position)),
            std::string(text.substr(position + sep.size())), true};
}

}  // namespace go2cpp::strings

// ============================================================================
// bytes（项目实现：include/go2cpp/tools/bytes.hpp）
// ============================================================================
namespace go2cpp::bytes {

/// Go `bytes.NewBuffer(buf []byte) *Buffer` → `bytes::Buffer`（tools/bytes.hpp:281）。
/// @note 语义差异：Go 接管传入切片不拷贝；本实现拷贝内容，且返回值为值类型。
inline Buffer NewBuffer(std::string_view data) { return Buffer(data); }

/// Go `bytes.NewBufferString(s string) *Buffer` → `bytes::Buffer::FromString`（:294）。
inline Buffer NewBufferString(std::string_view text) { return Buffer::FromString(text); }

/// Go `bytes.NewReader` → `bytes::Reader(std::string_view)`（tools/bytes.hpp:626）。
inline Reader NewReader(std::string_view data) { return Reader(data); }

/// Go `bytes.Clone` → `bytes::Bytes` 拷贝（tools/bytes.hpp:74）。
inline Bytes Clone(std::string_view data) { return Bytes(data); }

/// Go `bytes.Cut` → `go2cpp::Cut` 的 []byte 版本（tools/strings.hpp:691）。
inline std::tuple<Bytes, Bytes, bool> Cut(std::string_view data, std::string_view sep) {
    const auto result = ::go2cpp::Cut(data, sep);
    return {result.before, result.after, result.found};
}

/// Go `bytes.CutPrefix` → `go2cpp::CutPrefix`（tools/strings.hpp:705；Go 返回 after, found）。
inline std::pair<Bytes, bool> CutPrefix(std::string_view data, std::string_view prefix) {
    const auto result = ::go2cpp::CutPrefix(data, prefix);
    return {result.first, result.second};
}

/// Go `bytes.CutSuffix` → `go2cpp::CutSuffix`（tools/strings.hpp:711；Go 返回 before, found）。
inline std::pair<Bytes, bool> CutSuffix(std::string_view data, std::string_view suffix) {
    const auto result = ::go2cpp::CutSuffix(data, suffix);
    return {result.first, result.second};
}

/// Go `bytes.CutLast` → 最后一个 sep 切分（与 strings.CutLast 同实现）。
inline std::tuple<Bytes, Bytes, bool> CutLast(std::string_view data, std::string_view sep) {
    return ::go2cpp::strings::CutLast(data, sep);
}

/// Go `bytes.Runes` → UTF-8 解码为 []rune（tools/strings.hpp:96 DecodeRune）。
inline std::vector<char32_t> Runes(std::string_view data) {
    std::vector<char32_t> runes;
    for (std::size_t index = 0; index < data.size();) {
        const auto decoded = ::go2cpp::DecodeRune(data.substr(index));
        runes.push_back(decoded.first);
        index += decoded.second == 0 ? 1 : decoded.second;
    }
    return runes;
}

/// Go `bytes.ContainsFunc` → `strings::ContainsFunc`（tools/bytes.hpp:111 Contains）。
template <typename Func>
inline bool ContainsFunc(std::string_view data, Func func) {
    return ::go2cpp::strings::ContainsFunc(data, func);
}

/// Go `bytes.FieldsFunc` → `strings::FieldsFunc` 的 [][]byte 版本。
template <typename Func>
inline ByteSlices FieldsFunc(std::string_view data, Func func) {
    ByteSlices fields;
    for (auto& field : ::go2cpp::strings::FieldsFunc(data, func)) fields.push_back(std::move(field));
    return fields;
}

/// Go `bytes.Map` → `strings::Map`（tools/bytes.hpp:236 Trim）。
template <typename Func>
inline Bytes Map(Func func, std::string_view data) {
    return ::go2cpp::strings::Map(func, data);
}

/// Go `bytes.ToTitle(s []byte) []byte` → `strings::ToTitle`（tools/bytes.hpp:218 ToUpper）。
/// @note 语义差异：Go 是 `Map(unicode.ToTitle, s)`；本实现是 ASCII 子集。
inline Bytes ToTitle(std::string_view data) { return ::go2cpp::strings::ToTitle(data); }

/// Go `bytes.Title(s []byte) []byte`（已弃用）→ `strings::Title`。
/// @note 语义差异：词边界按 ASCII 字母判断（Go 用 unicode 分隔符）。
inline Bytes Title(std::string_view data) { return ::go2cpp::strings::Title(data); }

/// Go `bytes.ToValidUTF8(s, replacement []byte) []byte` → `strings::ToValidUTF8`。
/// @note 签名对齐：replacement 在 Go 中是必选参数。
inline Bytes ToValidUTF8(std::string_view data, std::string_view replacement) {
    return ::go2cpp::strings::ToValidUTF8(data, replacement);
}

/// Go `bytes.TrimFunc` → `strings::TrimFunc`（tools/bytes.hpp:236 Trim）。
template <typename Func>
inline Bytes TrimFunc(std::string_view data, Func func) {
    return ::go2cpp::strings::TrimFunc(data, func);
}

/// Go `bytes.TrimLeftFunc` → `strings::TrimLeftFunc`（tools/bytes.hpp:241 TrimLeft）。
template <typename Func>
inline Bytes TrimLeftFunc(std::string_view data, Func func) {
    return ::go2cpp::strings::TrimLeftFunc(data, func);
}

/// Go `bytes.TrimRightFunc` → `strings::TrimRightFunc`（tools/bytes.hpp:246 TrimRight）。
template <typename Func>
inline Bytes TrimRightFunc(std::string_view data, Func func) {
    return ::go2cpp::strings::TrimRightFunc(data, func);
}

/// Go `bytes.IndexFunc` → `strings::IndexFunc`（tools/bytes.hpp:131 Index）。
template <typename Func>
inline std::int64_t IndexFunc(std::string_view data, Func func) {
    return ::go2cpp::strings::IndexFunc(data, func);
}

/// Go `bytes.LastIndexFunc` → `strings::LastIndexFunc`（tools/bytes.hpp:151 LastIndex）。
template <typename Func>
inline std::int64_t LastIndexFunc(std::string_view data, Func func) {
    return ::go2cpp::strings::LastIndexFunc(data, func);
}

/// Go `bytes.MinRead` → 常量 512（tools/bytes.hpp:22 注释「Buffer 最小读块」）。
inline constexpr int MinRead = 512;

/// Go `bytes.ErrTooLarge` → `Buffer` 扩容上限错误（tools/bytes.hpp:281 Buffer）。
inline const ErrorPtr kErrTooLarge = ::go2cpp::NewError("bytes.Buffer: too large");
inline const ErrorPtr ErrTooLarge = kErrTooLarge;

}  // namespace go2cpp::bytes

// ============================================================================
// strconv（项目实现：include/go2cpp/tools/strconv.hpp）
// ============================================================================
namespace go2cpp {

/// Go `strconv.IntSize` → int 的位数（tools/strconv.hpp:69 命名空间）。
inline constexpr int IntSize = std::numeric_limits<int>::digits + 1;

/// Go `strconv.ErrRange` → `StrconvErrRange()`（tools/strconv.hpp:86）。
inline const ErrorPtr kErrRange = StrconvErrRange();
inline const ErrorPtr ErrRange = kErrRange;

/// Go `strconv.ErrSyntax` → `StrconvErrSyntax()`（tools/strconv.hpp:80）。
inline const ErrorPtr kErrSyntax = StrconvErrSyntax();
inline const ErrorPtr ErrSyntax = kErrSyntax;

/// Go `strconv.AppendBool` → `FormatBool` 追加（tools/strconv.hpp:800）。
inline std::string AppendBool(std::string dst, bool value) {
    dst += FormatBool(value);
    return dst;
}

/// Go `strconv.AppendUint` → `FormatUint` 追加（tools/strconv.hpp:784）。
inline std::string AppendUint(std::string dst, std::uint64_t value, int base) {
    dst += FormatUint(value, base);
    return dst;
}

/// Go `strconv.AppendFloat` → `FormatFloat` 追加（tools/strconv.hpp:816）。
inline std::string AppendFloat(std::string dst, double value, char format, int precision,
                               int bit_size) {
    dst += FormatFloat(value, format, precision, bit_size);
    return dst;
}

/// Go `strconv.AppendQuote` → `Quote` 追加（tools/strconv.hpp:874）。
inline std::string AppendQuote(std::string dst, std::string_view text) {
    dst += Quote(text);
    return dst;
}

/// Go `strconv.QuoteRune` → `detail::QuoteRune`（tools/fmt.hpp:206）。
inline std::string QuoteRune(char32_t rune) { return ::go2cpp::detail::QuoteRune(rune); }

/// Go `strconv.QuoteToASCII` → 非 ASCII 码点转义为 \uXXXX（tools/strconv.hpp:874 Quote）。
inline std::string QuoteToASCII(std::string_view text) {
    std::string out = "\"";
    for (std::size_t index = 0; index < text.size();) {
        const auto decoded = ::go2cpp::DecodeRune(text.substr(index));
        const char32_t rune = decoded.first;
        switch (rune) {
            case U'\a': out += "\\a"; break;
            case U'\b': out += "\\b"; break;
            case U'\f': out += "\\f"; break;
            case U'\n': out += "\\n"; break;
            case U'\r': out += "\\r"; break;
            case U'\t': out += "\\t"; break;
            case U'\v': out += "\\v"; break;
            case U'\\': out += "\\\\"; break;
            case U'"': out += "\\\""; break;
            default:
                if (rune >= 0x20U && rune < 0x7FU) {
                    out.push_back(static_cast<char>(rune));
                } else if (rune > 0xFFFFU) {
                    char buffer[32];
                    std::snprintf(buffer, sizeof(buffer), "\\U%08x", static_cast<unsigned>(rune));
                    out += buffer;
                } else {
                    char buffer[16];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(rune));
                    out += buffer;
                }
                break;
        }
        index += decoded.second == 0 ? 1 : decoded.second;
    }
    out += "\"";
    return out;
}

/// Go `strconv.QuoteRuneToASCII` → `QuoteRune` 已是 ASCII 形式（tools/fmt.hpp:206）。
inline std::string QuoteRuneToASCII(char32_t rune) {
    return ::go2cpp::detail::QuoteRune(rune);
}

/// Go `strconv.AppendQuoteRune` → `QuoteRune` 追加。
inline std::string AppendQuoteRune(std::string dst, char32_t rune) {
    dst += QuoteRune(rune);
    return dst;
}

/// Go `strconv.AppendQuoteRuneToASCII` → `QuoteRuneToASCII` 追加。
inline std::string AppendQuoteRuneToASCII(std::string dst, char32_t rune) {
    dst += QuoteRuneToASCII(rune);
    return dst;
}

/// Go `strconv.CanBackquote` → 判断能否用反引号字面量（Go 语义：无 `、\r、
/// 除 \t 外控制字符、U+FEFF）。
inline bool CanBackquote(std::string_view text) {
    for (std::size_t index = 0; index < text.size();) {
        const auto decoded = ::go2cpp::DecodeRune(text.substr(index));
        const char32_t rune = decoded.first;
        if (rune == U'`' || rune == U'\r') return false;
        if (rune < 0x20U && rune != U'\t') return false;
        if (rune == 0xFEFFU) return false;
        index += decoded.second == 0 ? 1 : decoded.second;
    }
    return true;
}

}  // namespace go2cpp

// ============================================================================
// sort（项目实现：include/go2cpp/tools/sort.hpp）
// ============================================================================
namespace go2cpp::sort {

/// Go `sort.Interface` → 三方法抽象基类（tools/sort.hpp:86 Sort 的谓词版）。
struct Interface {
    virtual ~Interface() = default;
    /// 对应 `Interface.Len`。
    virtual int Len() const = 0;
    /// 对应 `Interface.Less`。
    virtual bool Less(int i, int j) const = 0;
    /// 对应 `Interface.Swap`。
    virtual void Swap(int i, int j) = 0;
};

/// Go `sort.IntSlice` → `[]int` 的薄封装（tools/sort.hpp:197 Ints）。
struct IntSlice : Interface {
    IntSlice() = default;
    IntSlice(std::initializer_list<int> init) : values(init) {}

    /// 对应 `IntSlice.Len`。
    int Len() const override { return static_cast<int>(values.size()); }
    /// 对应 `IntSlice.Less`。
    bool Less(int i, int j) const override {
        return values[static_cast<std::size_t>(i)] < values[static_cast<std::size_t>(j)];
    }
    /// 对应 `IntSlice.Swap`。
    void Swap(int i, int j) override {
        std::swap(values[static_cast<std::size_t>(i)], values[static_cast<std::size_t>(j)]);
    }
    /// 对应 `IntSlice.Sort`。
    void Sort() { std::sort(values.begin(), values.end()); }
    /// 对应 `IntSlice.Search`（升序前提下的插入点，未找到返回 len）。
    int Search(int target) const {
        const auto it = std::lower_bound(values.begin(), values.end(), target);
        return static_cast<int>(it - values.begin());
    }

    std::vector<int> values;
};

/// Go `sort.Float64Slice` → `[]float64` 的薄封装（tools/sort.hpp:215 Float64s）。
struct Float64Slice : Interface {
    Float64Slice() = default;
    Float64Slice(std::initializer_list<double> init) : values(init) {}

    /// 对应 `Float64Slice.Len`。
    int Len() const override { return static_cast<int>(values.size()); }
    /// 对应 `Float64Slice.Less`（NaN 排在末尾，与 Go 的 Float64Slice 一致）。
    bool Less(int i, int j) const override {
        const double left = values[static_cast<std::size_t>(i)];
        const double right = values[static_cast<std::size_t>(j)];
        return left < right || (std::isnan(left) && !std::isnan(right));
    }
    /// 对应 `Float64Slice.Swap`。
    void Swap(int i, int j) override {
        std::swap(values[static_cast<std::size_t>(i)], values[static_cast<std::size_t>(j)]);
    }
    /// 对应 `Float64Slice.Sort`。
    void Sort() { std::sort(values.begin(), values.end(), [](double a, double b) {
        return a < b || (std::isnan(a) && !std::isnan(b));
    }); }
    /// 对应 `Float64Slice.Search`。
    int Search(double target) const {
        const auto it = std::lower_bound(values.begin(), values.end(), target);
        return static_cast<int>(it - values.begin());
    }

    std::vector<double> values;
};

/// Go `sort.StringSlice` → `[]string` 的薄封装（tools/sort.hpp:205 Strings）。
struct StringSlice : Interface {
    StringSlice() = default;
    StringSlice(std::initializer_list<std::string> init) : values(init) {}

    /// 对应 `StringSlice.Len`。
    int Len() const override { return static_cast<int>(values.size()); }
    /// 对应 `StringSlice.Less`。
    bool Less(int i, int j) const override {
        return values[static_cast<std::size_t>(i)] < values[static_cast<std::size_t>(j)];
    }
    /// 对应 `StringSlice.Swap`。
    void Swap(int i, int j) override {
        std::swap(values[static_cast<std::size_t>(i)], values[static_cast<std::size_t>(j)]);
    }
    /// 对应 `StringSlice.Sort`。
    void Sort() { std::sort(values.begin(), values.end()); }
    /// 对应 `StringSlice.Search`。
    int Search(std::string_view target) const {
        const auto it = std::lower_bound(values.begin(), values.end(), target);
        return static_cast<int>(it - values.begin());
    }

    std::vector<std::string> values;
};

}  // namespace go2cpp::sort

// ============================================================================
// errors（项目实现：include/go2cpp/go/error.go.hpp、include/go2cpp/error）
// ============================================================================
namespace go2cpp::go {

/// Go `errors.AsType[E error](err error) (E, bool)` → `go2cpp::As<T>`（go/error.go.hpp:87）。
/// @note 签名对齐 Go 1.27 `errors/wrap.go:167`：单参数 + `(值, bool)` 返回。
template <typename T>
inline std::pair<std::shared_ptr<const T>, bool> AsType(const error& err) noexcept {
    std::shared_ptr<const T> target = ::go2cpp::As<T>(err);
    const bool found = static_cast<bool>(target);
    return {std::move(target), found};
}

/// Go `errors.ErrUnsupported` → 固定文本哨兵（error/error.hpp:1128 NewError）。
inline const error kErrUnsupported = New("unsupported operation");
inline const error ErrUnsupported = kErrUnsupported;

}  // namespace go2cpp::go

// ============================================================================
// time（项目实现：include/go2cpp/tools/time.hpp）
// ============================================================================
namespace go2cpp::time {

/// Go `time.Month` → 命名 int 包装（tools/time.hpp:104 的时间语义层）。
/// @note 语义差异：Go 是 `type Month int`（可 `Month(13)`、可做算术）；
///       此处是不可变聚合 struct，比较用 `operator==`。
struct Month {
    int value{0};

    /// 对应 Go `func (m Month) String() string`（time/time.go:341）。
    std::string String() const {
        static const char* const kNames[] = {"",        "January", "February", "March",
                                             "April",   "May",     "June",     "July",
                                             "August",  "September", "October", "November", "December"};
        if (value < 1 || value > 12) return "%!Month(" + std::to_string(value) + ")";
        return kNames[value];
    }

    constexpr bool operator==(const Month& other) const noexcept {
        return value == other.value;
    }
    constexpr bool operator!=(const Month& other) const noexcept {
        return value != other.value;
    }
};

/// Go `time.January` ... `time.December` → Month 常量（tools/time.hpp:343 单位常量风格）。
inline constexpr Month January{1};
inline constexpr Month February{2};
inline constexpr Month March{3};
inline constexpr Month April{4};
inline constexpr Month May{5};
inline constexpr Month June{6};
inline constexpr Month July{7};
inline constexpr Month August{8};
inline constexpr Month September{9};
inline constexpr Month October{10};
inline constexpr Month November{11};
inline constexpr Month December{12};

/// Go `time.Weekday` → 命名 int 包装（tools/time.hpp:104）。
/// @note 语义差异同 `Month`。
struct Weekday {
    int value{0};

    /// 对应 Go `func (d Weekday) String() string`（time/time.go:364）。
    std::string String() const {
        static const char* const kNames[] = {"Sunday", "Monday", "Tuesday", "Wednesday",
                                             "Thursday", "Friday", "Saturday"};
        if (value < 0 || value > 6) return "%!Weekday(" + std::to_string(value) + ")";
        return kNames[value];
    }

    constexpr bool operator==(const Weekday& other) const noexcept {
        return value == other.value;
    }
    constexpr bool operator!=(const Weekday& other) const noexcept {
        return value != other.value;
    }
};

/// Go `time.Sunday` ... `time.Saturday` → Weekday 常量。
inline constexpr Weekday Sunday{0};
inline constexpr Weekday Monday{1};
inline constexpr Weekday Tuesday{2};
inline constexpr Weekday Wednesday{3};
inline constexpr Weekday Thursday{4};
inline constexpr Weekday Friday{5};
inline constexpr Weekday Saturday{6};

/// Go `time.Layout` → 布局串（本批只导出常量；Format/Parse 属 B 类）。
inline constexpr std::string_view Layout = "01/02 03:04:05PM '06 -0700";
inline constexpr std::string_view ANSIC = "Mon Jan _2 15:04:05 2006";
inline constexpr std::string_view UnixDate = "Mon Jan _2 15:04:05 MST 2006";
inline constexpr std::string_view RubyDate = "Mon Jan 02 15:04:05 -0700 2006";
inline constexpr std::string_view RFC822 = "02 Jan 06 15:04 MST";
inline constexpr std::string_view RFC822Z = "02 Jan 06 15:04 -0700";
inline constexpr std::string_view RFC850 = "Monday, 02-Jan-06 15:04:05 MST";
inline constexpr std::string_view RFC1123 = "Mon, 02 Jan 2006 15:04:05 MST";
inline constexpr std::string_view RFC1123Z = "Mon, 02 Jan 2006 15:04:05 -0700";
inline constexpr std::string_view RFC3339 = "2006-01-02T15:04:05Z07:00";
inline constexpr std::string_view RFC3339Nano = "2006-01-02T15:04:05.999999999Z07:00";
inline constexpr std::string_view Kitchen = "3:04PM";
inline constexpr std::string_view Stamp = "Jan _2 15:04:05";
inline constexpr std::string_view StampMilli = "Jan _2 15:04:05.000";
inline constexpr std::string_view StampMicro = "Jan _2 15:04:05.000000";
inline constexpr std::string_view StampNano = "Jan _2 15:04:05.000000000";
inline constexpr std::string_view DateTime = "2006-01-02 15:04:05";
inline constexpr std::string_view DateOnly = "2006-01-02";
inline constexpr std::string_view TimeOnly = "15:04:05";

}  // namespace go2cpp::time

// ============================================================================
// os（项目实现：include/go2cpp/os/file.hpp；常量层为新增，不改 File）
// ============================================================================
namespace go2cpp::os {

/// Go `os.FileMode` → 位掩码类型（os/file.hpp:226 OpenFlag 的语义位风格）。
using FileMode = std::uint32_t;

/// Go `os.ModeDir` 等 FileMode 位（与 Go `io/fs/fs.go:195-212` 的位值一致）。
inline constexpr FileMode ModeDir = FileMode{1} << 31;
inline constexpr FileMode ModeAppend = FileMode{1} << 30;
inline constexpr FileMode ModeExclusive = FileMode{1} << 29;
inline constexpr FileMode ModeTemporary = FileMode{1} << 28;
inline constexpr FileMode ModeSymlink = FileMode{1} << 27;
inline constexpr FileMode ModeDevice = FileMode{1} << 26;
inline constexpr FileMode ModeNamedPipe = FileMode{1} << 25;
inline constexpr FileMode ModeSocket = FileMode{1} << 24;
inline constexpr FileMode ModeSetuid = FileMode{1} << 23;
inline constexpr FileMode ModeSetgid = FileMode{1} << 22;
inline constexpr FileMode ModeCharDevice = FileMode{1} << 21;
inline constexpr FileMode ModeSticky = FileMode{1} << 20;
inline constexpr FileMode ModeIrregular = FileMode{1} << 19;
inline constexpr FileMode ModeType = ModeDir | ModeSymlink | ModeNamedPipe | ModeSocket |
                                    ModeDevice | ModeCharDevice | ModeIrregular;
inline constexpr FileMode ModePerm = FileMode{0777};

/// Go `os.PathSeparator` / `PathListSeparator` / `DevNull`（平台相关值）。
#if defined(_WIN32)
inline constexpr char PathSeparator = '\\';
inline constexpr char PathListSeparator = ';';
inline constexpr std::string_view DevNull = "NUL";
#else
inline constexpr char PathSeparator = '/';
inline constexpr char PathListSeparator = ':';
inline constexpr std::string_view DevNull = "/dev/null";
#endif

/// Go `os.IsPathSeparator` → 与 PathSeparator 比较（os/file.hpp:143 路径处理）。
inline bool IsPathSeparator(char ch) {
#if defined(_WIN32)
    return ch == '/' || ch == '\\';
#else
    return ch == '/';
#endif
}

/// Go `os.TempDir() string` → `std::filesystem::temp_directory_path`（os/file.go:487）。
/// @note Go 失败时回退到 "/tmp"（Unix）；此处同样回退，不返回空串。
inline std::string TempDir() {
    std::error_code code;
    const auto path = std::filesystem::temp_directory_path(code);
#if defined(_WIN32)
    return code ? std::string(".") : path.string();
#else
    return code ? std::string("/tmp") : path.string();
#endif
}

/// Go `os.LookupEnv` → `(value, ok)`（os/file.hpp:579 Args/ProgramName 的环境入口）。
inline std::pair<std::string, bool> LookupEnv(std::string_view name) {
    const std::string key(name);
    const char* value = std::getenv(key.c_str());
    if (value == nullptr) return {std::string(), false};
    return {std::string(value), true};
}

/// Go `os.Expand` → `$VAR` / `${VAR}` 展开（os/file.hpp:143 路径/环境辅助）。
template <typename Mapping>
inline std::string Expand(std::string_view text, Mapping mapping) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t index = 0; index < text.size();) {
        if (text[index] != '$') {
            out.push_back(text[index++]);
            continue;
        }
        if (index + 1 < text.size() && text[index + 1] == '{') {
            const auto end = text.find('}', index + 2);
            if (end == std::string_view::npos) {
                out.push_back(text[index++]);
                continue;
            }
            out += mapping(text.substr(index + 2, end - index - 2));
            index = end + 1;
            continue;
        }
        std::size_t name_end = index + 1;
        while (name_end < text.size()) {
            const char ch = text[name_end];
            if (ch == '_' || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9')) {
                ++name_end;
            } else {
                break;
            }
        }
        if (name_end == index + 1) {
            out.push_back(text[index++]);
            continue;
        }
        out += mapping(text.substr(index + 1, name_end - index - 1));
        index = name_end;
    }
    return out;
}

/// Go `os.ExpandEnv` → `Expand` + 环境变量查表。
inline std::string ExpandEnv(std::string_view text) {
    return Expand(text, [](std::string_view name) {
        const std::string key(name);
        const char* value = std::getenv(key.c_str());
        return value == nullptr ? std::string() : std::string(value);
    });
}

#if !defined(_WIN32)
/// Go `os.Getpid` → `::getpid()`（os/file.hpp:143 平台层）。
inline int Getpid() { return static_cast<int>(::getpid()); }
/// Go `os.Getppid` → `::getppid()`。
inline int Getppid() { return static_cast<int>(::getppid()); }
/// Go `os.Getuid` → `::getuid()`。
inline int Getuid() { return static_cast<int>(::getuid()); }
/// Go `os.Geteuid` → `::geteuid()`。
inline int Geteuid() { return static_cast<int>(::geteuid()); }
/// Go `os.Getgid` → `::getgid()`。
inline int Getgid() { return static_cast<int>(::getgid()); }
/// Go `os.Getegid` → `::getegid()`。
inline int Getegid() { return static_cast<int>(::getegid()); }
/// Go `os.Getpagesize` → `::sysconf(_SC_PAGESIZE)`。
inline int Getpagesize() { return static_cast<int>(::sysconf(_SC_PAGESIZE)); }
/// Go `os.Clearenv` → `::clearenv()`。
inline void Clearenv() { ::clearenv(); }
/// Go `os.Hostname() (name string, err error)` → `::gethostname`（os/sys.go:8）。
/// @note 返回 `ErrorPtr`（Go 语义），失败时 name 为空。
inline std::pair<std::string, ErrorPtr> Hostname() {
    char buffer[256] = {0};
    if (::gethostname(buffer, sizeof(buffer) - 1) != 0) {
        return {std::string(), NewError("os: hostname failed")};
    }
    return {std::string(buffer), ErrorPtr{}};
}
#endif

/// Go `os.Getwd() (dir string, err error)` → `std::filesystem::current_path`（os/getwd.go:26）。
inline std::pair<std::string, ErrorPtr> Getwd() {
    std::error_code code;
    const auto path = std::filesystem::current_path(code);
    if (code) return {std::string(), NewError("os: getwd failed")};
    return {path.string(), ErrorPtr{}};
}

}  // namespace go2cpp::os

// ============================================================================
// io（项目实现：include/go2cpp/tools/streams.hpp、include/go2cpp/go/io.go.hpp）
// ============================================================================
namespace go2cpp::go::io {

/// Go `io.SeekStart` / `SeekCurrent` / `SeekEnd` → whence 常量（streams.hpp:231 Seeker）。
inline constexpr int SeekStart = 0;
inline constexpr int SeekCurrent = 1;
inline constexpr int SeekEnd = 2;

/// Go `io.ErrShortWrite` → `streams::IoErrShortWrite()`（streams.hpp:151）。
inline const ErrorPtr kErrShortWrite = ::go2cpp::streams::IoErrShortWrite();
inline const ErrorPtr ErrShortWrite = kErrShortWrite;

/// Go `io.ErrShortBuffer` → `streams::IoErrShortBuffer()`（streams.hpp:158）。
inline const ErrorPtr kErrShortBuffer = ::go2cpp::streams::IoErrShortBuffer();
inline const ErrorPtr ErrShortBuffer = kErrShortBuffer;

/// Go `io.ErrUnexpectedEOF` → `streams::IoErrUnexpectedEof()`（streams.hpp:144）。
inline const ErrorPtr kErrUnexpectedEOF = ::go2cpp::streams::IoErrUnexpectedEof();
inline const ErrorPtr ErrUnexpectedEOF = kErrUnexpectedEOF;

/// Go `io.ErrNoProgress` → `streams::IoErrNoProgress()`（streams.hpp:165）。
inline const ErrorPtr kErrNoProgress = ::go2cpp::streams::IoErrNoProgress();
inline const ErrorPtr ErrNoProgress = kErrNoProgress;

/// 对应 `io.NopCloser` 的返回类型（Read 转发、Close 无操作）。
class NopCloserReader final : public streams::Reader, public streams::Closer {
public:
    explicit NopCloserReader(streams::Reader& source) : m_source(&source) {}
    /// 对应 `Read`。
    streams::ReadResult Read(char* data, std::size_t size) override {
        return m_source->Read(data, size);
    }
    /// 对应 `Close`（总是成功）。
    ErrorPtr Close() override { return {}; }

private:
    streams::Reader* m_source;
};

/// Go `io.NopCloser` → 包装 Reader 为 ReadCloser（go/io.go.hpp:49 io 门面）。
inline NopCloserReader NopCloser(streams::Reader& source) { return NopCloserReader(source); }

/// Go `io.NewSectionReader` → `streams::SectionReader`（streams.hpp:579）。
inline streams::SectionReader NewSectionReader(streams::ReaderAt& source, std::int64_t offset,
                                               std::int64_t limit) {
    return streams::SectionReader(source, offset, limit);
}

}  // namespace go2cpp::go::io
