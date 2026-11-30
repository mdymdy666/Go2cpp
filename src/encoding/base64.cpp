/**
 * @file base64.cpp
 * @brief `go2cpp/encoding/base64.hpp` 的实现：四种 base64 编码的编解码与严格校验。
 *
 * @author DeepSeek Harness
 * @date 2026-10-18
 * @copyright BSD-3-Clause
 *
 * @details 解码状态机刻意逐 quantum 处理，而不是先过滤 `=` 再统一解码：
 *          「填充只能出现在最后一个 quantum」「填充后不能再有数据」必须在
 *          同一次扫描里判断，否则 `"Zg==Zm9v"` 这类输入会被错误接受。
 *
 * ## 汇编级优化说明（2026-11-02）
 *
 * 旧实现的热路径有三处白给的开销，已全部消除：
 *
 *  1. **编码每字节一次 `push_back`**：每次 push_back 都要做容量检查 + 更新
 *     长度。现在先 `resize` 到最终长度，再用 4 字节 `memcpy` 一次写满一个
 *     quantum（编译器生成单条 32-bit store）。
 *  2. **解码每次调用重建 256 项反查表**：`fill(-1)` + 64 次写，小输入时比
 *     解码本身还贵。反查表移到 `Base64Encoding` 构造期（`constexpr`，四个
 *     预定义实例在编译期就是常量表），Decode 只做一次 `m_decode` 取址。
 *  3. **解码两遍扫描 + 逐字节 `push_back` 到临时串**：正常路径改为单遍
 *     quantum 解码 + 4 字节 store（写完 3 字节后指针 +3，末尾多写的 1 字节
 *     落在 scratch 的预留区），并用 `thread_local` scratch 复用缓冲区，
 *     避免每次解码一次堆分配。长度错误的输入仍走「先找第一个非法字符」的
 *     慢路径，保证 `"Zm9v!"` 依旧报 `input byte 4` 而不是长度错误。
 *
 * ## 二次优化说明（2026-11-29，九阶段重滚阶段 4）
 *
 *  1. **编码 SIMD（SSSE3）**：每轮 12 字节输入 → 16 字符输出。用一条
 *     `pshufb` 把 12 个字节重排进 4 个 32-bit lane，`mulhi_epu16`/
 *     `mullo_epi16` 各一次提取高/低 6-bit 组，得到 16 个 0..63 索引；再用
 *     4 次 `pshufb`（字母表按 16 字符切 4 段）+ 比较/掩码选出字符。字母表
 *     是运行期参数（Std/URL/自定义），所以 4 段 LUT 每次调用加载一次
 *     （`loadu`，4 条），不硬编码字母表。仅当 `size >= 16` 才进入 SIMD，
 *     保证 16 字节 `loadu` 不越界；末尾 0..11 字节仍走标量。
 *  2. **解码批量（分支消除）**：完整 quantum 从「每 4 字符 4 次分支」改为
 *     「每 8 字符 1 次 OR 检测 + 2 次 32-bit chunk 打包」。非法字符的 OR
 *     结果为负，再逐字节定位第一个非法位置，错误位置语义与旧实现完全一致。
 *  3. **零拷贝 `DecodeTo`**：直接写调用方缓冲区，避免 scratch + append 的
 *     第二次拷贝；`Store3BigEndian` 改成 3 字节写（原来是 4 字节写 + 预留
 *     1 字节），因此 `DecodeTo` 只需 `DecodedLen` 大小的目标缓冲区。
 *
 * 反查表布局：`m_decode[c]` 为 0..63 表示数据字符，-1 表示非法；填充字符
 * 单独比较（它不在字母表里）。
 *
 * ## 模块定位
 *
 * `base64.hpp` 的实现层：四个预定义实例共用这里的编码/解码算法，差异只由
 * `m_alphabet`/`m_pad`/`m_strict` 决定。被所有包含 `base64.hpp` 的协议/序列化
 * 模块间接调用。
 *
 * ## 边界与陷阱
 *
 * 错误位置必须指向**第一个**非法字节；解码先写 `thread_local` scratch，全部
 * 成功后才追加到 `dst`，失败时 `dst` 不变。`Encode` 用 `resize` 一次分配，
 * 尾部分支不要漏掉 Raw 的填充差异。`DecodeTo` 失败时目标缓冲区可能已部分
 * 写入（零拷贝不回滚）。
 */

#include "go2cpp/encoding/base64.hpp"

#include "go2cpp/encoding/errors.hpp"

#include "go2cpp/platform/compiler.hpp"  // GO2CPP_CC_MSVC_SYNTAX / GO2CPP_INTRIN_HEADER

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#if GO2CPP_CC_MSVC_SYNTAX
#include GO2CPP_INTRIN_HEADER  // _byteswap_ulong：MSVC 无 __builtin_bswap32
#endif

// SIMD 路径只在 GCC/Clang 的 x86 目标上启用：函数级 target("ssse3") 让整个
// 翻译单元不必加 -mssse3（否则会在老 CPU 上非法指令），MSVC 走标量路径。
#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
#define GO2CPP_ENCODING_BASE64_SIMD 1
#include <immintrin.h>
#else
#define GO2CPP_ENCODING_BASE64_SIMD 0
#endif

namespace go2cpp::encoding {

namespace {

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
constexpr bool kLittleEndian = true;
#else
constexpr bool kLittleEndian = false;
#endif

/// 构造 `illegal base64 data at input byte N` 错误（对齐 Go 的错误文本）。
ErrorPtr CorruptAt(std::size_t index) {
    return detail::Tagged(
        "illegal base64 data at input byte " + std::to_string(index),
        Base64CorruptInput());
}

/// 把 `char` 按无符号字节读取。
inline unsigned char ByteAt(std::string_view src, std::size_t index) noexcept {
    return static_cast<unsigned char>(src[index]);
}

/// 把一个 24-bit chunk 按大端写成 3 字节（不再多写第 4 字节）。
inline void Store3BigEndian(char* out, std::uint32_t chunk) noexcept {
    if constexpr (kLittleEndian) {
#if GO2CPP_CC_MSVC_SYNTAX
        const std::uint32_t big = _byteswap_ulong(chunk << 8U);
#else
        const std::uint32_t big = __builtin_bswap32(chunk << 8U);
#endif
        std::memcpy(out, &big, 3);
    } else {
        out[0] = static_cast<char>((chunk >> 16U) & 0xffU);
        out[1] = static_cast<char>((chunk >> 8U) & 0xffU);
        out[2] = static_cast<char>(chunk & 0xffU);
    }
}

/// 把 4 个 ASCII 字节按给定顺序写成 4 字节。
inline void Store4(char* out, std::uint32_t packed) noexcept {
    if constexpr (kLittleEndian) {
        std::memcpy(out, &packed, sizeof(packed));
    } else {
        out[0] = static_cast<char>(packed & 0xffU);
        out[1] = static_cast<char>((packed >> 8U) & 0xffU);
        out[2] = static_cast<char>((packed >> 16U) & 0xffU);
        out[3] = static_cast<char>((packed >> 24U) & 0xffU);
    }
}

#if GO2CPP_ENCODING_BASE64_SIMD
/**
 * @brief SSSE3 编码：每轮 12 输入字节 → 16 字符，返回已消耗的输入字节数。
 *
 * 位拆分与 Muła 的 SIMD base64 编码同构：`pshufb` 把 3 字节一组摆进 32-bit
 * lane 的高 24 位，`mulhi_epu16`/`mullo_epi16` 各提取高/低 6-bit 组。字符
 * 映射不硬编码字母表（四种编码 + 自定义字母表共用），而是把 64 字符表按
 * 16 字符切 4 段、每组一次 `pshufb`，再按索引的高 2 位用掩码选出。
 */
__attribute__((target("ssse3"))) std::size_t EncodeSsse3(
    const char* table, const unsigned char* in, std::size_t size,
    char* out) noexcept {
    // 每个 32-bit lane：第 0 字节来自 src[3k+1]、第 1 字节 src[3k+2]、
    // 第 2 字节 src[3k+0]，即 24-bit 大端值放在 lane 低 24 位。
    const __m128i shuf = _mm_set_epi8(
        static_cast<char>(10), static_cast<char>(11), static_cast<char>(9),
        static_cast<char>(10), static_cast<char>(7), static_cast<char>(8),
        static_cast<char>(6), static_cast<char>(7), static_cast<char>(4),
        static_cast<char>(5), static_cast<char>(3), static_cast<char>(4),
        static_cast<char>(1), static_cast<char>(2), static_cast<char>(0),
        static_cast<char>(1));
    const __m128i lut0 =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(table));
    const __m128i lut1 =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(table + 16));
    const __m128i lut2 =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(table + 32));
    const __m128i lut3 =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(table + 48));
    const __m128i nibble_mask = _mm_set1_epi8(0x0f);
    const __m128i group_mask = _mm_set1_epi8(0x03);

    std::size_t i = 0;
    for (; i + 16 <= size; i += 12) {
        __m128i v =
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i));
        v = _mm_shuffle_epi8(v, shuf);

        // 高 6-bit 组：位 12..17 / 18..23；低 6-bit 组：位 0..5 / 6..11。
        const __m128i hi = _mm_mulhi_epu16(
            _mm_and_si128(v, _mm_set1_epi32(0x0fc0fc00)),
            _mm_set1_epi32(0x04000040));
        const __m128i lo = _mm_mullo_epi16(
            _mm_and_si128(v, _mm_set1_epi32(0x003f03f0)),
            _mm_set1_epi32(0x01000010));
        const __m128i idx = _mm_or_si128(hi, lo);

        // idx 0..63：低 4 位选段内偏移，高 2 位选 4 段字母表之一。
        const __m128i low_nibble = _mm_and_si128(idx, nibble_mask);
        const __m128i group = _mm_and_si128(_mm_srli_epi32(idx, 4), group_mask);
        const __m128i a0 = _mm_shuffle_epi8(lut0, low_nibble);
        const __m128i a1 = _mm_shuffle_epi8(lut1, low_nibble);
        const __m128i a2 = _mm_shuffle_epi8(lut2, low_nibble);
        const __m128i a3 = _mm_shuffle_epi8(lut3, low_nibble);

        const __m128i g1 = _mm_cmpeq_epi8(group, _mm_set1_epi8(1));
        const __m128i g2 = _mm_cmpeq_epi8(group, _mm_set1_epi8(2));
        const __m128i g3 = _mm_cmpeq_epi8(group, _mm_set1_epi8(3));
        const __m128i sel01 =
            _mm_or_si128(_mm_and_si128(g1, a1), _mm_andnot_si128(g1, a0));
        const __m128i sel23 =
            _mm_or_si128(_mm_and_si128(g2, a2), _mm_andnot_si128(g2, a3));
        const __m128i ge2 = _mm_or_si128(g2, g3);
        const __m128i chars =
            _mm_or_si128(_mm_and_si128(ge2, sel23),
                         _mm_andnot_si128(ge2, sel01));

        _mm_storeu_si128(
            reinterpret_cast<__m128i*>(out + (i / 12) * 16), chars);
    }
    return i;
}
#endif  // GO2CPP_ENCODING_BASE64_SIMD

/// 解码结果：错误 + 已写字节数（`Decode` 与 `DecodeTo` 共用）。
struct DecodeOutcome {
    ErrorPtr error;
    std::size_t written{0};
};

/**
 * @brief 解码核心：把 `src` 解到 `out`（容量由调用方保证 `DecodedLen`）。
 *
 * ## 步骤
 * step1. 长度非法时先扫第一个非法字符（错误位置与旧实现一致）；
 * step2. 带填充编码：每 8 字符（2 quantum）一次 OR 检测 + 两次 3 字节写，
 *        非法时逐字节定位第一个非法位置；
 * step3. 末尾 quantum 处理 `xx==`/`xxx=`/Raw 的 2~3 字符尾巴，strict 时校验
 *        未使用低位为 0；
 * step4. 返回写入长度（`out` 之后不追加，追加由调用方做）。
 */
DecodeOutcome DecodeCore(const std::int8_t* decode, bool raw, char pad,
                         bool strict, char* out, std::string_view src) {
    const std::size_t len = src.size();
    if (len == 0) {
        return {};
    }
    const char* data = src.data();
    char* begin = out;

    // step1: 长度不合法时才扫描非法字符，保证错误位置语义不变。
    if (!raw) {
        if (len % 4 != 0) {
            for (std::size_t k = 0; k < len; ++k) {
                const unsigned char c = static_cast<unsigned char>(data[k]);
                if (decode[c] < 0 && c != static_cast<unsigned char>(pad)) {
                    return {CorruptAt(k), 0};
                }
            }
            return {CorruptAt(len), 0};
        }
    } else if (len % 4 == 1) {
        for (std::size_t k = 0; k < len; ++k) {
            if (decode[static_cast<unsigned char>(data[k])] < 0) {
                return {CorruptAt(k), 0};
            }
        }
        return {CorruptAt(len - 1), 0};
    }

    std::size_t i = 0;
    if (!raw) {
        // step2: 批量 8 字符 = 2 个完整 quantum；i+8<len 保证后面仍有尾 quantum。
        while (i + 8 < len) {
            const int v0 = decode[static_cast<unsigned char>(data[i])];
            const int v1 = decode[static_cast<unsigned char>(data[i + 1])];
            const int v2 = decode[static_cast<unsigned char>(data[i + 2])];
            const int v3 = decode[static_cast<unsigned char>(data[i + 3])];
            const int v4 = decode[static_cast<unsigned char>(data[i + 4])];
            const int v5 = decode[static_cast<unsigned char>(data[i + 5])];
            const int v6 = decode[static_cast<unsigned char>(data[i + 6])];
            const int v7 = decode[static_cast<unsigned char>(data[i + 7])];
            if ((v0 | v1 | v2 | v3 | v4 | v5 | v6 | v7) < 0) {
                for (std::size_t k = 0; k < 8; ++k) {
                    if (decode[static_cast<unsigned char>(data[i + k])] < 0) {
                        return {CorruptAt(i + k), 0};
                    }
                }
            }
            const std::uint32_t chunk0 =
                (static_cast<std::uint32_t>(v0) << 18) |
                (static_cast<std::uint32_t>(v1) << 12) |
                (static_cast<std::uint32_t>(v2) << 6) |
                static_cast<std::uint32_t>(v3);
            const std::uint32_t chunk1 =
                (static_cast<std::uint32_t>(v4) << 18) |
                (static_cast<std::uint32_t>(v5) << 12) |
                (static_cast<std::uint32_t>(v6) << 6) |
                static_cast<std::uint32_t>(v7);
            Store3BigEndian(out, chunk0);
            Store3BigEndian(out + 3, chunk1);
            out += 6;
            i += 8;
        }
        // 除最后一个 quantum 外的完整 quantum：四位都必须是数据字符。
        while (i + 4 < len) {
            const int v0 = decode[static_cast<unsigned char>(data[i])];
            const int v1 = decode[static_cast<unsigned char>(data[i + 1])];
            const int v2 = decode[static_cast<unsigned char>(data[i + 2])];
            const int v3 = decode[static_cast<unsigned char>(data[i + 3])];
            if (v0 < 0) return {CorruptAt(i), 0};
            if (v1 < 0) return {CorruptAt(i + 1), 0};
            if (v2 < 0) {
                // 填充 quantum 必须位于输入末尾：交给 step3a 处理；若其后
                // 仍有数据，由 step3c 报「第一个多余字符」位置（对齐 Go）。
                if (data[i + 2] == pad) break;
                return {CorruptAt(i + 2), 0};
            }
            if (v3 < 0) {
                if (data[i + 3] == pad) break;
                return {CorruptAt(i + 3), 0};
            }
            const std::uint32_t chunk = (static_cast<std::uint32_t>(v0) << 18) |
                                        (static_cast<std::uint32_t>(v1) << 12) |
                                        (static_cast<std::uint32_t>(v2) << 6) |
                                        static_cast<std::uint32_t>(v3);
            Store3BigEndian(out, chunk);
            out += 3;
            i += 4;
        }
        // step3a: 末尾 quantum：允许 `xx==` 与 `xxx=` 两种填充形态。
        const int v0 = decode[static_cast<unsigned char>(data[i])];
        const int v1 = decode[static_cast<unsigned char>(data[i + 1])];
        if (v0 < 0) return {CorruptAt(i), 0};
        if (v1 < 0) return {CorruptAt(i + 1), 0};
        const char c2 = data[i + 2];
        const char c3 = data[i + 3];
        if (c2 == pad) {
            if (c3 != pad) {
                return {CorruptAt(i + 3), 0};
            }
            // Strict：`xx==` 只用 v1 的高 4 位，低 4 位必须为 0。
            if (strict && (v1 & 0x0f) != 0) {
                return {CorruptAt(i + 1), 0};
            }
            out[0] = static_cast<char>((v0 << 2) | (v1 >> 4));
            out += 1;
        } else {
            const int v2 = decode[static_cast<unsigned char>(c2)];
            if (v2 < 0) return {CorruptAt(i + 2), 0};
            if (c3 == pad) {
                // Strict：`xxx=` 只用 v2 的高 6 位，低 2 位必须为 0。
                if (strict && (v2 & 0x03) != 0) {
                    return {CorruptAt(i + 2), 0};
                }
                out[0] = static_cast<char>((v0 << 2) | (v1 >> 4));
                out[1] = static_cast<char>(((v1 & 0x0f) << 4) | (v2 >> 2));
                out += 2;
            } else {
                const int v3 = decode[static_cast<unsigned char>(c3)];
                if (v3 < 0) return {CorruptAt(i + 3), 0};
                const std::uint32_t chunk =
                    (static_cast<std::uint32_t>(v0) << 18) |
                    (static_cast<std::uint32_t>(v1) << 12) |
                    (static_cast<std::uint32_t>(v2) << 6) |
                    static_cast<std::uint32_t>(v3);
                Store3BigEndian(out, chunk);
                out += 3;
            }
        }
        // step3c: 填充 quantum 之后仍有数据 → 报第一个多余字符的位置。
        // 不能静默忽略，也不能把错误位置停在填充字符本身（Go 语义）。
        if (i + 4 < len) {
            return {CorruptAt(i + 4), 0};
        }
    } else {
        // step2b: 无填充编码的批量 8 字符。
        while (i + 8 <= len) {
            const int v0 = decode[static_cast<unsigned char>(data[i])];
            const int v1 = decode[static_cast<unsigned char>(data[i + 1])];
            const int v2 = decode[static_cast<unsigned char>(data[i + 2])];
            const int v3 = decode[static_cast<unsigned char>(data[i + 3])];
            const int v4 = decode[static_cast<unsigned char>(data[i + 4])];
            const int v5 = decode[static_cast<unsigned char>(data[i + 5])];
            const int v6 = decode[static_cast<unsigned char>(data[i + 6])];
            const int v7 = decode[static_cast<unsigned char>(data[i + 7])];
            if ((v0 | v1 | v2 | v3 | v4 | v5 | v6 | v7) < 0) {
                for (std::size_t k = 0; k < 8; ++k) {
                    if (decode[static_cast<unsigned char>(data[i + k])] < 0) {
                        return {CorruptAt(i + k), 0};
                    }
                }
            }
            const std::uint32_t chunk0 =
                (static_cast<std::uint32_t>(v0) << 18) |
                (static_cast<std::uint32_t>(v1) << 12) |
                (static_cast<std::uint32_t>(v2) << 6) |
                static_cast<std::uint32_t>(v3);
            const std::uint32_t chunk1 =
                (static_cast<std::uint32_t>(v4) << 18) |
                (static_cast<std::uint32_t>(v5) << 12) |
                (static_cast<std::uint32_t>(v6) << 6) |
                static_cast<std::uint32_t>(v7);
            Store3BigEndian(out, chunk0);
            Store3BigEndian(out + 3, chunk1);
            out += 6;
            i += 8;
        }
        // 无填充编码：完整 quantum。
        while (i + 4 <= len) {
            const int v0 = decode[static_cast<unsigned char>(data[i])];
            const int v1 = decode[static_cast<unsigned char>(data[i + 1])];
            const int v2 = decode[static_cast<unsigned char>(data[i + 2])];
            const int v3 = decode[static_cast<unsigned char>(data[i + 3])];
            if (v0 < 0) return {CorruptAt(i), 0};
            if (v1 < 0) return {CorruptAt(i + 1), 0};
            if (v2 < 0) return {CorruptAt(i + 2), 0};
            if (v3 < 0) return {CorruptAt(i + 3), 0};
            const std::uint32_t chunk = (static_cast<std::uint32_t>(v0) << 18) |
                                        (static_cast<std::uint32_t>(v1) << 12) |
                                        (static_cast<std::uint32_t>(v2) << 6) |
                                        static_cast<std::uint32_t>(v3);
            Store3BigEndian(out, chunk);
            out += 3;
            i += 4;
        }
        // step3b: 无填充编码的末尾 quantum：只剩 2 或 3 个字符。
        if (i < len) {
            const std::size_t remaining = len - i;
            const int v0 = decode[static_cast<unsigned char>(data[i])];
            const int v1 = decode[static_cast<unsigned char>(data[i + 1])];
            if (v0 < 0) return {CorruptAt(i), 0};
            if (v1 < 0) return {CorruptAt(i + 1), 0};
            if (strict && (v1 & 0x0f) != 0) {
                return {CorruptAt(i + 1), 0};
            }
            out[0] = static_cast<char>((v0 << 2) | (v1 >> 4));
            out += 1;
            if (remaining == 3) {
                const int v2 = decode[static_cast<unsigned char>(data[i + 2])];
                if (v2 < 0) return {CorruptAt(i + 2), 0};
                if (strict && (v2 & 0x03) != 0) {
                    return {CorruptAt(i + 2), 0};
                }
                out[0] = static_cast<char>(((v1 & 0x0f) << 4) | (v2 >> 2));
                out += 1;
            }
        }
    }

    // step4: 返回实际写入长度。
    return {nullptr, static_cast<std::size_t>(out - begin)};
}

}  // namespace

std::size_t Base64Encoding::EncodedLen(std::size_t src_len) const noexcept {
    const std::size_t full = src_len / 3 * 4;
    const std::size_t rest = src_len % 3;
    if (rest == 0) {
        return full;
    }
    // 剩余 1 字节 -> 2 个字符；剩余 2 字节 -> 3 个字符。
    return full + (IsRaw() ? rest + 1 : 4);
}

std::size_t Base64Encoding::DecodedLen(std::size_t src_len) const noexcept {
    if (IsRaw()) {
        // 对齐 Go：n/4*3 + (n%4)*6/8；不校验输入是否合法。
        return src_len / 4 * 3 + src_len % 4 * 6 / 8;
    }
    return src_len / 4 * 3;
}

/**
 * @brief 把 `src` 编码后追加到 `dst`。
 *
 * ## 步骤
 * step1. 记录追加起点，按 `EncodedLen` 一次性 `resize`；
 * step2. 有 SIMD 且输入 ≥16 字节：每 12 字节 → 16 字符批量写；
 * step3. 剩余完整 quantum：每 3 字节拼成 24-bit chunk，查字母表后一次 32-bit
 *        store 写出 4 字符；
 * step4. 尾部剩 1/2 字节：输出 2/3 个字符，非 Raw 时补 `=`；
 * step5. 返回本次追加的字节数。
 */
std::size_t Base64Encoding::Encode(std::string& dst,
                                   std::string_view src) const {
    // step1: 记录追加起点并一次性扩展到最终长度
    const std::size_t start = dst.size();
    const std::size_t encoded = EncodedLen(src.size());
    if (encoded == 0) {
        return 0;
    }
    dst.resize(start + encoded);
    char* out = dst.data() + start;
    const char* table = m_alphabet.data();
    const auto* in = reinterpret_cast<const unsigned char*>(src.data());
    const std::size_t size = src.size();

    std::size_t i = 0;
#if GO2CPP_ENCODING_BASE64_SIMD
    // step2: 12 字节一组，SIMD 路径只在能安全 loadu 16 字节时启用
    if (size >= 16) {
        i = EncodeSsse3(table, in, size, out);
        out += i / 12 * 16;
    }
#endif

    // step3: 完整的 3 字节 -> 4 字符（单次 32-bit store）
    for (; i + 3 <= size; i += 3) {
        const std::uint32_t chunk =
            (static_cast<std::uint32_t>(in[i]) << 16) |
            (static_cast<std::uint32_t>(in[i + 1]) << 8) |
            static_cast<std::uint32_t>(in[i + 2]);
        const std::uint32_t packed =
            static_cast<std::uint32_t>(
                static_cast<unsigned char>(table[(chunk >> 18) & 0x3f])) |
            (static_cast<std::uint32_t>(
                 static_cast<unsigned char>(table[(chunk >> 12) & 0x3f]))
             << 8) |
            (static_cast<std::uint32_t>(
                 static_cast<unsigned char>(table[(chunk >> 6) & 0x3f]))
             << 16) |
            (static_cast<std::uint32_t>(
                 static_cast<unsigned char>(table[chunk & 0x3f]))
             << 24);
        Store4(out, packed);
        out += 4;
    }

    // step4: 尾部 1/2 字节，按是否 Raw 决定补几个 '='
    const std::size_t rest = size - i;
    if (rest == 1) {
        const std::uint32_t chunk = static_cast<std::uint32_t>(in[i]) << 16;
        out[0] = table[(chunk >> 18) & 0x3f];
        out[1] = table[(chunk >> 12) & 0x3f];
        if (!IsRaw()) {
            out[2] = m_pad;
            out[3] = m_pad;
        }
    } else if (rest == 2) {
        const std::uint32_t chunk =
            (static_cast<std::uint32_t>(in[i]) << 16) |
            (static_cast<std::uint32_t>(in[i + 1]) << 8);
        out[0] = table[(chunk >> 18) & 0x3f];
        out[1] = table[(chunk >> 12) & 0x3f];
        out[2] = table[(chunk >> 6) & 0x3f];
        if (!IsRaw()) {
            out[3] = m_pad;
        }
    }
    // step5: 返回追加长度（含填充）
    return encoded;
}

std::string Base64Encoding::EncodeToString(std::string_view src) const {
    std::string out;
    Encode(out, src);
    return out;
}

/**
 * @brief 严格解码 `src`，成功后才把结果追加到 `dst`。
 *
 * ## 步骤
 * step1. 长度错误时走慢路径：先找第一个非法字符（保证错误位置与旧实现一致），
 *        找不到才报长度错误；
 * step2. 解码到线程本地 scratch（复用容量，避免每次分配）；
 * step3. 只有 `DecodeCore` 成功后才 `append`，失败时 `dst` 保持不变。
 */
ErrorPtr Base64Encoding::Decode(std::string& dst, std::string_view src) const {
    const std::size_t len = src.size();
    if (len == 0) {
        return nullptr;
    }

    // step1: 解码到线程本地 scratch（复用容量，避免每次分配）。
    // 直接对象而非 nothrow new：线程退出时随 TLS 析构释放，避免 LeakSanitizer
    // 把每线程一份的 scratch 报成泄漏（旧实现 4 线程共泄漏 1164 B）；分配
    // 失败按 std::string 常规契约抛 std::bad_alloc，不再有「返回 nullptr 被
    // 当成解码成功」的空指针风险。
    static thread_local std::string scratch;
    scratch.resize(DecodedLen(len));

    // step2: 共享解码核心（批量 + 严格校验）。
    const DecodeOutcome outcome =
        DecodeCore(m_decode.data(), IsRaw(), m_pad, m_strict, scratch.data(), src);
    if (outcome.error) {
        return outcome.error;
    }

    // step3: 全部成功后才追加，失败时 dst 保持原样。
    scratch.resize(outcome.written);
    dst.append(scratch);
    return nullptr;
}

/**
 * @brief 零拷贝解码：直接写调用方缓冲区。
 *
 * ## 步骤
 * step1. 容量不足直接报错（不写越界）；
 * step2. `DecodeCore` 直接写 `dst`，不分配、不经过 scratch；
 * step3. 成功时回填 `written`，失败时置 0（dst 可能已部分写入）。
 */
ErrorPtr Base64Encoding::DecodeTo(char* dst, std::size_t capacity,
                                  std::size_t& written,
                                  std::string_view src) const {
    written = 0;
    if (src.empty()) {
        return nullptr;
    }
    // step1: 零拷贝不预留尾部，容量必须覆盖 DecodedLen。
    if (dst == nullptr || capacity < DecodedLen(src.size())) {
        return NewError("base64: destination buffer too small");
    }
    // step2: 直接写目标缓冲区。
    const DecodeOutcome outcome =
        DecodeCore(m_decode.data(), IsRaw(), m_pad, m_strict, dst, src);
    if (outcome.error) {
        return outcome.error;
    }
    written = outcome.written;
    return nullptr;
}

Base64DecodeResult Base64Encoding::DecodeString(std::string_view src) const {
    Base64DecodeResult result;
    result.error = Decode(result.data, src);
    if (result.error) {
        result.data.clear();
    }
    return result;
}

}  // namespace go2cpp::encoding
