/**
 * @file base64.hpp
 * @brief Go `encoding/base64` 的 C++ 对应实现（Std / URL / Raw 四种编码）。
 *
 * @author DeepSeek Harness
 * @date 2026-10-18
 * @copyright BSD-3-Clause（语义对齐 Go 标准库；本文件为独立实现）
 *
 * @details 复用优先的结论（检索日期 2026-10-18）：
 *   | 候选 | 结论 |
 *   |---|---|
 *   | Go 标准库 `encoding/base64`（Go 1.23.0，BSD-3-Clause，见
 *     `third_party/go1.23.0.src.tar.gz`） | **语义参照**：本模块按其文档与测试语料
 *     对齐 API、字母表、填充与错误分类，但代码为独立实现，未复制上游 |
 *   | [cppcodec](https://github.com/tplgy/cppcodec)（BSD-2，header-only） | **不采用**：
 *     它的返回类型是 `std::vector<uint8_t>`、错误用异常 / 返回码表达，且没有与
 *     Go 一一对应的 `EncodedLen`/`DecodedLen` 与「输入字节位置」错误语义；为一个
 *     纯函数模块引入第三方头文件树不划算 |
 *   | OpenSSL `EVP_EncodeBlock`/`EVP_DecodeBlock` | **不采用**：引入 libcrypto 依赖；
 *     `EVP_DecodeBlock` 不区分 URL 安全字母表，也不报告非法字节位置 |
 *   | 自研 | **采用**：算法只有几十行，严格校验规则（字母表、长度、填充位置）
 *     必须与 Go 对齐，自研反而最容易验证清楚 |
 *
 * ## 关键语义（容易写错的地方）
 *
 * - 四种预定义编码与 Go 同名：`StdEncoding`（`+/`、`=`）、`URLEncoding`（`-_`、`=`）、
 *   `RawStdEncoding`（`+/`、无填充）、`RawURLEncoding`（`-_`、无填充）。
 * - `Encode(dst, src)` / `Decode(dst, src)` **追加**到 `dst` 末尾并返回追加的字节数，
 *   不覆盖 `dst` 原有内容；这与 Go 的 `AppendEncode`/`AppendDecode` 一致，
 *   但不同于 Go `Encode` 要求 `dst` 预先足够大的写法（C++ 没有 `panic`）。
 * - `Decode` 失败时 **不修改 `dst`**（先解码到临时缓冲，成功才追加）；Go 的
 *   `Decode` 会返回已解出的部分字节，这里选择强异常安全，差异已在测试中固化。
 *   `DecodeTo` 是零拷贝变体：直接写调用方缓冲区，失败时可能部分写入。
 * - **严格校验**（比 Go 默认更严，与 Go 的 `Encoding.Strict()` 对齐的部分另行标注）：
 *   1. 只接受字母表字符与填充符 `=`，**不接受** `\r`/`\n`/空格（Go 默认会忽略
 *      `\r` 和 `\n`；本模块按需求选择严格模式）；
 *   2. 带填充编码的输入长度必须是 4 的倍数；
 *   3. `=` 只能出现在**最后一个** quantum 的第 3、4 位，且形如 `xx==` / `xxx=`；
 *      数据后继续出现 `=` 或填充后还有数据都报错；
 *   4. 无填充编码（Raw）禁止出现 `=`，且长度 `% 4 == 1` 非法。
 * - **默认不校验尾部填充位**：`"Zh=="` 会解出 `'f'`，与 Go 默认 `Decode` 一致；
 *   需要拒绝这种输入时链式调用 `StdEncoding.Strict()`（对应 Go `Encoding.Strict()`），
 *   四个预定义实例本身保持非严格，避免破坏与常见编码器的互操作。
 * - 错误用 `ErrorPtr` + 身份锚点 `Base64CorruptInput()` 表达，文本形如
 *   `illegal base64 data at input byte 3`（对齐 Go `CorruptInputError`）。
 *
 * ## 示例
 * @code
 * using go2cpp::encoding::RawURLEncoding;
 * std::string out = RawURLEncoding.EncodeToString("hello");  // "aGVsbG8"
 * auto decoded = RawURLEncoding.DecodeString("aGVsbG8");     // decoded.data == "hello"
 *
 * std::string buffer(go2cpp::encoding::StdEncoding.DecodedLen(encoded.size()), '\0');
 * std::size_t written = 0;
 * if (go2cpp::encoding::StdEncoding.DecodeTo(buffer.data(), buffer.size(), written,
 *                                           encoded) == nullptr) {
 *     buffer.resize(written);
 * }
 * @endcode
 *
 * ## 模块定位
 *
 * `encoding` 的 base64 编解码器：把任意字节编码成可放进 URL / JSON / HTTP 头
 * 的文本，或反向解码。上游是需要传输二进制载荷的协议与序列化模块，下游只有
 * `go2cpp::tools::error`。本文件是 header-only 的接口与预定义实例，算法在
 * `src/encoding/base64.cpp`。
 *
 * ## 本文件定义什么
 *
 * - `Base64Encoding`：一种「字母表 + 填充字符 + 严格模式」的编码器；
 * - `Base64DecodeResult`：`DecodeString` 的 `(data, error)` 返回；
 * - `Base64CorruptInput()`：错误身份锚点；
 * - `StdEncoding` / `URLEncoding` / `RawStdEncoding` / `RawURLEncoding`：
 *   四个预定义实例。
 *
 * ## 阅读建议
 *
 * 先读「关键语义」里严格校验与填充规则，再看 `Base64Encoding` 的不变量；
 * `Encode`/`Decode` 的逐 quantum 流程在 .cpp 里用 step 标注。
 *
 * ## 边界与陷阱
 *
 * - 默认**不**校验尾部填充位（`"Zh=="` → `"f"`），需要时用 `Strict()`；
 * - 默认**不**忽略 `\r`/`\n`/空格（Go 默认会忽略），这是有意的严格模式；
 * - `Decode` 失败时 `dst` 保持不变（强异常安全），与 Go 的「返回部分结果」不同。
 * - `DecodeTo` 失败时 `dst` 可能已被部分写入（零拷贝不回滚），见其文档。
 */

#pragma once

#include "go2cpp/error/legacy.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace go2cpp::encoding {

/**
 * @brief 对应 Go `base64.CorruptInputError` 的进程级身份锚点。
 * @note 故意泄漏（`new` 后不析构）：避免静态析构顺序让退出阶段的身份比较失效。
 */
inline ErrorPtr Base64CorruptInput() {
    static const ErrorPtr* const kError =
        new ErrorPtr(NewError("illegal base64 data"));
    return *kError;
}

/**
 * @brief `DecodeString` 的返回值：对应 Go 的 `([]byte, error)`。
 *
 * ## 定位
 * `Base64Encoding::DecodeString()` 的返回类型；调用方用 `operator bool`
 * 判成功，失败时 `error` 是带「输入字节位置」的 `Base64CorruptInput()`。
 */
struct Base64DecodeResult {
    /// 解码结果；`error` 非空时为空串。
    std::string data;
    /// 成功为 `nullptr`；失败为包装了 `Base64CorruptInput()` 的错误。
    ErrorPtr error;

    /// 便于 `if (auto r = ...DecodeString(s))` 直接判断成功。
    explicit operator bool() const noexcept { return error == nullptr; }
};

/**
 * @brief 一种 base64 编码（字母表 + 填充字符），对应 Go 的 `*base64.Encoding`。
 *
 * @details 实例是不可变的：字母表在构造时固定，之后所有操作都是 `const`。
 *          四个预定义实例由本头文件以 `inline constexpr` 提供。
 *
 * ## 定位
 * `encoding` 的 base64 编解码器，供需要把二进制放进文本的协议/序列化调用。
 * `Encode`/`Decode` 是纯函数式接口，不持有缓冲、不做 IO。
 *
 * ## 生命周期与线程模型
 * 不可变值类型，可自由拷贝；`m_alphabet` 是**非拥有**视图，必须保证字母表
 * 字符串比本对象活得久（四个预定义实例指向静态字面量，天然满足）。所有
 * `const` 方法可并发调用，彼此不共享可变状态。
 *
 * ## 不变量
 * - `m_alphabet.size() == 64` 且 64 个字符互不相同（构造方保证，不做运行期校验）；
 * - `m_pad == '\0'` 当且仅当是 Raw 编码；否则填充只允许出现在最后一个 quantum；
 * - `m_strict` 只影响解码时尾部填充位的校验，不影响编码；
 * - `EncodedLen`/`DecodedLen` 只依赖 `m_pad` 与输入长度，不检查内容。
 */
class Base64Encoding {
 public:
    /**
     * @brief 用 64 字符字母表与填充字符构造编码。
     * @param alphabet 必须恰好 64 个互不相同的字符（不做运行期校验）。
     * @param pad 填充字符；传 `'\0'` 表示无填充（Raw 编码）。
     * @param strict 是否校验尾部填充位（默认 false，对应 Go 的默认行为）。
     * @warning 若 `alphabet` 指向临时字符串，必须保证其生命周期长于本对象。
     */
    constexpr Base64Encoding(std::string_view alphabet, char pad,
                             bool strict = false) noexcept
        : m_alphabet(alphabet), m_pad(pad), m_strict(strict) {
        for (std::size_t i = 0; i < m_decode.size(); ++i) {
            m_decode[i] = -1;
        }
        for (std::size_t i = 0; i < 64; ++i) {
            m_decode[static_cast<unsigned char>(alphabet[i])] =
                static_cast<std::int8_t>(i);
        }
    }

    /// 对应 Go `EncodedLen`：`src_len` 字节编码后的长度（含填充）。
    std::size_t EncodedLen(std::size_t src_len) const noexcept;

    /// 对应 Go `DecodedLen`：长度为 `src_len` 的合法输入解码后的长度上界。
    std::size_t DecodedLen(std::size_t src_len) const noexcept;

    /**
     * @brief 追加编码结果到 `dst`。
     * @return 追加的字节数（等于 `EncodedLen(src.size())`）。
     */
    std::size_t Encode(std::string& dst, std::string_view src) const;

    /// 对应 Go `EncodeToString`：返回编码后的新字符串。
    std::string EncodeToString(std::string_view src) const;

    /**
     * @brief 严格解码 `src` 并追加到 `dst`。
     * @return 成功返回 `nullptr`；失败返回包装了 `Base64CorruptInput()` 的错误，
     *         且 `dst` 保持不变。
     *
     * @note 默认**不**校验尾部填充位是否为零（`"Zh=="` → `"f"`，与 Go 默认一致）。
     *       需要该检查时用 `Strict()` 得到严格副本（对应 Go 的 `Encoding.Strict()`）。
     */
    ErrorPtr Decode(std::string& dst, std::string_view src) const;

    /**
     * @brief 零拷贝解码：直接写调用方缓冲区，不分配、不经过中间缓冲。
     *
     * 与 `Decode` 的区别：`Decode` 先解到 `thread_local` scratch、成功后才
     * `append` 到 `dst`（强异常安全，代价是每字节一次额外拷贝 + 一次分配）；
     * `DecodeTo` 直接写 `dst`，适合已经知道输出长度的大负载（如 HTTP body、
     * 协议帧），热路径 0 分配、0 拷贝。
     *
     * @param dst      目标缓冲区，容量至少 `DecodedLen(src.size())` 字节。
     * @param capacity `dst` 可写字节数；不足时返回错误（不写越界）。
     * @param written  成功时写入 `dst` 的字节数；失败时置 0。
     * @return 成功 `nullptr`；失败为带输入字节位置的 `Base64CorruptInput()`。
     * @warning 失败时 `dst` 可能已被**部分写入**（零拷贝不做回滚）；需要
     *          「失败不改输出」语义时用 `Decode`/`DecodeString`。
     */
    ErrorPtr DecodeTo(char* dst, std::size_t capacity, std::size_t& written,
                      std::string_view src) const;

    /// 对应 Go `DecodeString`：返回 `(data, error)`。
    Base64DecodeResult DecodeString(std::string_view src) const;

    /**
     * @brief 对应 Go `Encoding.Strict()`：返回启用尾部填充位校验的副本。
     * @details 启用后，最后一个 quantum 中未使用的低位必须为 0：
     *          `"xx=="` 检查第 2 个字符的低 4 位、`"xxx="` 检查第 3 个字符的低 2 位；
     *          Raw 编码的 2/3 字符尾巴同理。非零时报 `Base64CorruptInput()`。
     *          预定义实例本身不变（`StdEncoding` 仍是非严格），与 Go 一致。
     */
    constexpr Base64Encoding Strict() const noexcept {
        return Base64Encoding(m_alphabet, m_pad, true);
    }

    /// 是否启用严格模式。
    constexpr bool IsStrict() const noexcept { return m_strict; }

    /// 是否为无填充（Raw）编码。
    bool IsRaw() const noexcept { return m_pad == '\0'; }

    /// 64 字符字母表。
    std::string_view Alphabet() const noexcept { return m_alphabet; }

    /// 填充字符；无填充时为 `'\0'`。
    char Padding() const noexcept { return m_pad; }

 private:
    std::string_view m_alphabet; ///< 64 字符字母表（非拥有）；构造时设置，Encode/Decode/Strict 读取
    char m_pad;                  ///< 填充字符，'\0' 表示 Raw；构造时设置，Encode/IsRaw/Decode 读取
    bool m_strict{false};        ///< 是否校验尾部填充位；构造/Strict() 设置，Decode 读取
    /// 256 项反查表（-1=非法）：构造期由字母表展开，Decode 热路径直接索引。
    std::array<std::int8_t, 256> m_decode{};
};

/// Go 包名 `encoding/base64` 的类型别名；四种预定义实例见下方常量。
using Base64 = Base64Encoding;

namespace detail {

inline constexpr std::string_view kStdBase64Alphabet =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
inline constexpr std::string_view kURLBase64Alphabet =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

}  // namespace detail

/// 对应 Go `base64.StdEncoding`：标准字母表 + `=` 填充。
inline constexpr Base64Encoding StdEncoding{detail::kStdBase64Alphabet, '='};
/// 对应 Go `base64.URLEncoding`：URL 安全字母表 + `=` 填充。
inline constexpr Base64Encoding URLEncoding{detail::kURLBase64Alphabet, '='};
/// 对应 Go `base64.RawStdEncoding`：标准字母表、无填充。
inline constexpr Base64Encoding RawStdEncoding{detail::kStdBase64Alphabet, '\0'};
/// 对应 Go `base64.RawURLEncoding`：URL 安全字母表、无填充。
inline constexpr Base64Encoding RawURLEncoding{detail::kURLBase64Alphabet, '\0'};

}  // namespace go2cpp::encoding
