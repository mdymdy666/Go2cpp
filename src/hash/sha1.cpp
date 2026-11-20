/**
 * @file sha1.cpp
 * @brief SHA-1（FIPS 180-4）的实现。
 *
 * @author DeepSeek Harness
 * @date 2026-10-18
 * @copyright BSD-3-Clause（算法按 FIPS 180-4 独立实现）
 *
 * @warning SHA-1 已不适合安全用途（有实际碰撞），详见 sha1.hpp 文件头。
 *
 * ## 实现层次
 * - 计算核心：x86-64 + GCC/Clang 且 CPU 支持 SHA 扩展时走 **SHA-NI**
 *   （`sha1rnds4` / `sha1nexte` / `sha1msg1` / `sha1msg2`，运行时
 *   `GO2CPP_CPU_SUPPORTS("sha")` 检测——编译器层统一判定；MinGW / MSVC
 *   保守返回 0，走标量实现）；否则走标量 80 轮实现；
 * - 两条路径输出逐字节一致；标量实现**始终保留**（非 x86 / 无 SHA 扩展可跑，
 *   且 `GO2CPP_SHA1_FORCE_SOFTWARE` 可强制回退做对拍）。
 */

#include "go2cpp/hash/sha1.hpp"

#include "go2cpp/hash/hash.hpp"
#include "go2cpp/network/endian.hpp"

// 编译器身份 / CPU 特性能力宏（大任务 4 阶段 2：替代裸编译器身份宏）。
#include "go2cpp/platform/compiler.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>

// SHA-NI 加速：只为 x86-64 + GCC/Clang 打开；整 TU **不加** `-msha`，靠函数级
// `target("sha,ssse3,sse4.1")`，这样无 SHA 扩展的机器仍能执行本文件（走标量）。
// `GO2CPP_SHA1_FORCE_SOFTWARE` 是测试开关：强制关闭硬件路径以验证回退实现。
#if defined(__x86_64__) && (GO2CPP_CC_GCC || GO2CPP_CC_CLANG) && \
    !defined(GO2CPP_SHA1_FORCE_SOFTWARE)
#include GO2CPP_INTRIN_HEADER  // SHA-NI intrinsics：sha1rnds4 / sha1msg1 / sha1msg2
#define GO2CPP_SHA1_HAVE_SHANI_INTRINSICS 1
#else
#define GO2CPP_SHA1_HAVE_SHANI_INTRINSICS 0
#endif

namespace go2cpp::hash {

namespace {

inline std::uint32_t Rotl(std::uint32_t value, int shift) noexcept {
    return (value << shift) | (value >> (32 - shift));
}

/// 读 4 字节 big-endian（委托 network/endian.hpp 的唯一实现）。
inline std::uint32_t LoadBE32(const std::uint8_t* p) noexcept {
    return go2cpp::net::ReadBE32(p);
}


#if GO2CPP_SHA1_HAVE_SHANI_INTRINSICS

/// SHA-NI 函数的编译属性：单独打开 SHA 扩展（同时需要 SSSE3 的 pshufb 与
/// SSE4.1 的 extract），不影响标量路径的代码生成。
#define GO2CPP_SHA1_SHANI_TARGET __attribute__((target("sha,ssse3,sse4.1")))

/**
 * @brief 运行时 SHA 扩展（SHA-NI）检测。
 * @return true = 当前 CPU 支持 `sha1rnds4` 等指令，可调用下面的 target 函数。
 *
 * ## 并发/失败语义
 * 无状态只读；GCC/Clang 下 `GO2CPP_CPU_SUPPORTS` 展开为
 * `__builtin_cpu_supports`（读编译器启动时填好的 CPUID 缓存）；MinGW / MSVC
 * 由编译器层直接返回 0，不进入任何 CPUID 指令。
 */
inline bool Sha1HasShani() noexcept {
    // 编译器层统一判定（03-DECISION §3.2）：
    // - GCC/Clang（非 MinGW）：`__builtin_cpu_supports("sha")`；
    // - MinGW：目标工具链矩阵含 g++ 8.1，不接受 "sha" 字符串 → 保守 0（标量）；
    // - MSVC / clang-cl：无内建函数，且本函数所在分支已按 GNU/Clang 排除。
    return GO2CPP_CPU_SUPPORTS("sha") != 0;
}

// 一组 4 轮：E 侧输入 → ABCD 侧 4 轮 → 消息调度（msg1/msg2/xor 三者轮转）。
// 参数顺序与 Intel SHA-NI 白皮书的寄存器角色一一对应。
#define GO2CPP_SHA1_GROUP4(e_use, e_other, msg_x, msg_next, msg_src, msg_xor, func) \
    do {                                                                             \
        e_use = _mm_sha1nexte_epu32(e_use, msg_x);                                   \
        e_other = abcd;                                                              \
        msg_next = _mm_sha1msg2_epu32(msg_next, msg_x);                              \
        abcd = _mm_sha1rnds4_epu32(abcd, e_use, func);                               \
        msg_src = _mm_sha1msg1_epu32(msg_src, msg_x);                                \
        msg_xor = _mm_xor_si128(msg_xor, msg_x);                                     \
    } while (0)

// 最后 8 轮不再需要完整的消息调度：72-75 只算 W72-75，76-79 不再算消息。
#define GO2CPP_SHA1_GROUP4_MSG_ONLY(e_use, e_other, msg_x, msg_next, func) \
    do {                                                                   \
        e_use = _mm_sha1nexte_epu32(e_use, msg_x);                         \
        e_other = abcd;                                                    \
        msg_next = _mm_sha1msg2_epu32(msg_next, msg_x);                    \
        abcd = _mm_sha1rnds4_epu32(abcd, e_use, func);                     \
    } while (0)

#define GO2CPP_SHA1_GROUP4_LAST(e_use, e_other, msg_x, func) \
    do {                                                     \
        e_use = _mm_sha1nexte_epu32(e_use, msg_x);           \
        e_other = abcd;                                      \
        abcd = _mm_sha1rnds4_epu32(abcd, e_use, func);       \
    } while (0)

/**
 * @brief 用 SHA-NI 连续处理 `blocks` 个 64 字节块（FIPS 180-4 §6.1.2）。
 *
 * @param state [in,out] 5 个链接变量 A/B/C/D/E（本机小端 uint32）；就地更新。
 * @param data [in] 至少 `blocks * 64` 字节的输入；不可为 `nullptr`（blocks>0 时）。
 * @param blocks [in] 块数；0 合法（状态不变）。
 *
 * ## 状态打包
 * SHA 扩展的 XMM 状态是 **DCBA**（A 在最高 32 位），而 `m_state` 是 A,B,C,D，
 * 所以进入时 `_mm_shuffle_epi32(…, 0x1B)` 反转、退出时再反转回来。
 *
 * ## 位级一致性
 * 与标量实现逐位相同：同一 80 轮、同一 W 递推、同一模 2^32 加法；差别只在
 * 一次算 4 轮并把消息调度交给硬件。
 *
 * ## 并发/失败语义
 * 纯函数；只写 `state` 与读 `data`；不抛异常。
 */
GO2CPP_SHA1_SHANI_TARGET void Sha1TransformShaniBlocks(std::uint32_t state[5],
                                                       const std::uint8_t* data,
                                                       std::size_t blocks) noexcept {
    // pshufb 掩码：把 16 字节整体反转 = 4 个大端 32 位字。
    const __m128i byte_swap =
        _mm_set_epi64x(0x0001020304050607ULL, 0x08090A0B0C0D0E0FULL);
    __m128i abcd = _mm_shuffle_epi32(
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(state)), 0x1B);
    __m128i e0 = _mm_set_epi32(static_cast<int>(state[4]), 0, 0, 0);
    while (blocks != 0) {
        --blocks;
        const __m128i abcd_save = abcd;
        const __m128i e0_save = e0;
        __m128i msg0 = _mm_shuffle_epi8(
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(data)), byte_swap);
        __m128i msg1 = _mm_shuffle_epi8(
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + 16)), byte_swap);
        __m128i msg2 = _mm_shuffle_epi8(
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + 32)), byte_swap);
        __m128i msg3 = _mm_shuffle_epi8(
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + 48)), byte_swap);

        // Rounds 0-3：E0 直接加 W0-3；E1 保存本轮前的 ABCD。
        __m128i e1 = abcd;
        e0 = _mm_add_epi32(e0, msg0);
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 0);
        // Rounds 4-7
        e1 = _mm_sha1nexte_epu32(e1, msg1);
        e0 = abcd;
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 0);
        msg0 = _mm_sha1msg1_epu32(msg0, msg1);
        // Rounds 8-11
        e0 = _mm_sha1nexte_epu32(e0, msg2);
        e1 = abcd;
        abcd = _mm_sha1rnds4_epu32(abcd, e0, 0);
        msg1 = _mm_sha1msg1_epu32(msg1, msg2);
        msg0 = _mm_xor_si128(msg0, msg2);
        // Rounds 12-15：算出 W16-19（msg0）
        e1 = _mm_sha1nexte_epu32(e1, msg3);
        e0 = abcd;
        msg0 = _mm_sha1msg2_epu32(msg0, msg3);
        abcd = _mm_sha1rnds4_epu32(abcd, e1, 0);
        msg2 = _mm_sha1msg1_epu32(msg2, msg3);
        msg1 = _mm_xor_si128(msg1, msg3);

        // Rounds 16-19（f0 的最后 4 轮）
        GO2CPP_SHA1_GROUP4(e0, e1, msg0, msg1, msg3, msg2, 0);
        // Rounds 20-23
        GO2CPP_SHA1_GROUP4(e1, e0, msg1, msg2, msg0, msg3, 1);
        // Rounds 24-27
        GO2CPP_SHA1_GROUP4(e0, e1, msg2, msg3, msg1, msg0, 1);
        // Rounds 28-31
        GO2CPP_SHA1_GROUP4(e1, e0, msg3, msg0, msg2, msg1, 1);
        // Rounds 32-35
        GO2CPP_SHA1_GROUP4(e0, e1, msg0, msg1, msg3, msg2, 1);
        // Rounds 36-39
        GO2CPP_SHA1_GROUP4(e1, e0, msg1, msg2, msg0, msg3, 1);
        // Rounds 40-43
        GO2CPP_SHA1_GROUP4(e0, e1, msg2, msg3, msg1, msg0, 2);
        // Rounds 44-47
        GO2CPP_SHA1_GROUP4(e1, e0, msg3, msg0, msg2, msg1, 2);
        // Rounds 48-51
        GO2CPP_SHA1_GROUP4(e0, e1, msg0, msg1, msg3, msg2, 2);
        // Rounds 52-55
        GO2CPP_SHA1_GROUP4(e1, e0, msg1, msg2, msg0, msg3, 2);
        // Rounds 56-59
        GO2CPP_SHA1_GROUP4(e0, e1, msg2, msg3, msg1, msg0, 2);
        // Rounds 60-63
        GO2CPP_SHA1_GROUP4(e1, e0, msg3, msg0, msg2, msg1, 3);
        // Rounds 64-67
        GO2CPP_SHA1_GROUP4(e0, e1, msg0, msg1, msg3, msg2, 3);
        // Rounds 68-71
        GO2CPP_SHA1_GROUP4(e1, e0, msg1, msg2, msg0, msg3, 3);
        // Rounds 72-75：只补 W72-75，后面没有轮次再消费消息
        GO2CPP_SHA1_GROUP4_MSG_ONLY(e0, e1, msg2, msg3, 3);
        // Rounds 76-79
        GO2CPP_SHA1_GROUP4_LAST(e1, e0, msg3, 3);

        // 合并回链接变量：E 由最后一组的 SHA1NEXTE 补上，ABCD 模 2^32 相加。
        e0 = _mm_sha1nexte_epu32(e0, e0_save);
        abcd = _mm_add_epi32(abcd, abcd_save);
        data += 64;
    }
    _mm_storeu_si128(reinterpret_cast<__m128i*>(state),
                     _mm_shuffle_epi32(abcd, 0x1B));
    state[4] = static_cast<std::uint32_t>(_mm_extract_epi32(e0, 3));
}

#undef GO2CPP_SHA1_GROUP4
#undef GO2CPP_SHA1_GROUP4_MSG_ONLY
#undef GO2CPP_SHA1_GROUP4_LAST

#endif  // GO2CPP_SHA1_HAVE_SHANI_INTRINSICS

}  // namespace

void Sha1::Reset() {
    m_state[0] = 0x67452301u;
    m_state[1] = 0xefcdab89u;
    m_state[2] = 0x98badcfeu;
    m_state[3] = 0x10325476u;
    m_state[4] = 0xc3d2e1f0u;
    m_length = 0;
    m_buffer_len = 0;
}

void Sha1::Transform(const std::uint8_t* block) noexcept {
#if GO2CPP_SHA1_HAVE_SHANI_INTRINSICS
    // SHA-NI：与下面标量实现位级等价（同一 FIPS 180-4 §6.1.2 的 80 轮）。
    if (Sha1HasShani()) {
        Sha1TransformShaniBlocks(m_state, block, 1);
        return;
    }
#endif
    std::uint32_t w[80];
    for (std::size_t i = 0; i < 16; ++i) {
        w[i] = LoadBE32(block + i * 4);
    }
    for (std::size_t i = 16; i < 80; ++i) {
        w[i] = Rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    std::uint32_t a = m_state[0];
    std::uint32_t b = m_state[1];
    std::uint32_t c = m_state[2];
    std::uint32_t d = m_state[3];
    std::uint32_t e = m_state[4];

    for (std::size_t i = 0; i < 80; ++i) {
        std::uint32_t f = 0;
        std::uint32_t k = 0;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5a827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdcu;
        } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6u;
        }
        const std::uint32_t temp = Rotl(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = Rotl(b, 30);
        b = a;
        a = temp;
    }

    m_state[0] += a;
    m_state[1] += b;
    m_state[2] += c;
    m_state[3] += d;
    m_state[4] += e;
}

void Sha1::Write(ByteSpan p) {
    const std::uint8_t* data = p.data();
    std::size_t remaining = p.size();
    m_length += remaining;

    if (m_buffer_len != 0) {
        const std::size_t need = kBlockSize - m_buffer_len;
        const std::size_t take = remaining < need ? remaining : need;
        if (take != 0) {
            std::memcpy(m_buffer + m_buffer_len, data, take);
        }
        m_buffer_len += take;
        // 空 Write 时 p.data() 可以是 nullptr；C++ 对 nullptr 做 `+ 0`
        // 也是未定义行为，因此只有真的拷贝了字节才推进指针。
        if (take != 0) {
            data += take;
            remaining -= take;
        }
        if (m_buffer_len == kBlockSize) {
            Transform(m_buffer);
            m_buffer_len = 0;
        }
    }

#if GO2CPP_SHA1_HAVE_SHANI_INTRINSICS
    if (remaining >= kBlockSize && Sha1HasShani()) {
        // 一次调用处理全部整块，避免每 64 字节一次函数调用与状态存取。
        const std::size_t blocks = remaining / kBlockSize;
        Sha1TransformShaniBlocks(m_state, data, blocks);
        data += blocks * kBlockSize;
        remaining -= blocks * kBlockSize;
    }
#endif
    while (remaining >= kBlockSize) {
        Transform(data);
        data += kBlockSize;
        remaining -= kBlockSize;
    }

    if (remaining != 0) {
        std::memcpy(m_buffer, data, remaining);
        m_buffer_len = remaining;
    }
}

void Sha1::Finish(std::uint8_t* out) noexcept {
    const std::uint64_t bit_length = m_length * 8;

    std::uint8_t pad[64] = {};
    pad[0] = 0x80;
    const std::size_t pad_len =
        m_buffer_len < 56 ? 56 - m_buffer_len : 120 - m_buffer_len;
    Write(ByteSpan(pad, pad_len));

    // 64 位比特长度，big-endian。
    std::uint8_t length_bytes[8];
    for (std::size_t i = 0; i < 8; ++i) {
        length_bytes[i] = static_cast<std::uint8_t>(bit_length >> (8 * (7 - i)));
    }
    Write(ByteSpan(length_bytes, 8));

    // 按大端写出 5 个状态字。
    for (std::size_t i = 0; i < 5; ++i) {
        const std::uint32_t value = m_state[i];
        out[i * 4 + 0] = static_cast<std::uint8_t>(value >> 24);
        out[i * 4 + 1] = static_cast<std::uint8_t>(value >> 16);
        out[i * 4 + 2] = static_cast<std::uint8_t>(value >> 8);
        out[i * 4 + 3] = static_cast<std::uint8_t>(value);
    }
}

void Sha1::Sum(ByteSpan out) const {
    detail::CheckSumBuffer(out, kSize);
    Sha1 copy = *this;
    std::uint8_t digest[kSize];
    copy.Finish(digest);
    std::memcpy(out.data(), digest, kSize);
}

std::array<std::uint8_t, Sha1::kSize> Sha1::Digest(ByteSpan data) {
    Sha1 hash;
    hash.Write(data);
    std::array<std::uint8_t, kSize> out{};
    hash.Sum(AsBytes(out));
    return out;
}

}  // namespace go2cpp::hash
