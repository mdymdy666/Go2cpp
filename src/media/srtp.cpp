/**
 * @file srtp.cpp
 * @brief `srtp.hpp` 的实现：AES-128、HMAC-SHA1、AES-CM、KDF、重放窗口、SrtpSession。
 *
 * ## 实现层次
 * 1. AES-128（FIPS-197）：**优先 AES-NI**（`_mm_aesenc_si128` /
 *    `_mm_aeskeygenassist_si128`，运行时 `__builtin_cpu_supports("aes")` 检测），
 *    无 AES-NI 时回退到逐字节 constexpr S-box 实现（两条路径输出逐字节一致）；
 *    AES-CM 只用正向密码，不存在解密块路径，故不需要 `_mm_aesdec_si128` /
 *    `_mm_aesimc_si128`；
 * 2. HMAC-SHA1（RFC 2104）：复用 `go2cpp::hash::Sha1`，不重复实现 SHA-1；
 * 3. RFC 3711 语义层：KDF、IV 形成、CTR、包保护、重放窗口、ROC 推断。
 *
 * ## 为什么不用 OpenSSL / libsrtp
 * - 验收要求 `ldd` 无 `libssl/libcrypto`；`GO2CPP_WITH_TLS=OFF` 的构建也必须能
 *   跑 SRTP 测试；
 * - 引入 libsrtp 会新增一个需要交叉编译的第三方依赖，而 RFC 3711 的默认
 *   transform 只有 AES-CM + HMAC-SHA1，代码量与可审计性都在可控范围内；
 * - 用 RFC 3711 附录 B 的数值逐字节对拍，比「和某个库输出一致」更能证明正确性。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include "go2cpp/media/srtp.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

// AES-NI 加速：只为 x86-64 + GCC/Clang 打开；整 TU **不加** `-maes`，靠函数级
// `target("aes")` 属性，这样无 AES-NI 的机器仍能执行本文件（走逐字节回退）。
// `GO2CPP_SRTP_FORCE_SOFTWARE_AES` 是测试开关：强制关闭硬件路径以验证回退实现。
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__)) && \
    !defined(GO2CPP_SRTP_FORCE_SOFTWARE_AES)
#include <wmmintrin.h>
#define GO2CPP_SRTP_HAVE_AESNI_INTRINSICS 1
#else
#define GO2CPP_SRTP_HAVE_AESNI_INTRINSICS 0
#endif

#include "go2cpp/hash/hash.hpp"
#include "go2cpp/hash/sha1.hpp"

namespace go2cpp::media {
namespace {

// ---------------------------------------------------------------------------
// AES-128（FIPS-197）
// ---------------------------------------------------------------------------

/// FIPS-197 §5.1.1 的 S-box（由 GF(2^8) 求逆 + 仿射变换生成，非手抄）。
constexpr std::uint8_t kSbox[256] = {
    0x63, 0x7C, 0x77, 0x7B, 0xF2, 0x6B, 0x6F, 0xC5, 0x30, 0x01, 0x67, 0x2B, 0xFE, 0xD7, 0xAB, 0x76,
    0xCA, 0x82, 0xC9, 0x7D, 0xFA, 0x59, 0x47, 0xF0, 0xAD, 0xD4, 0xA2, 0xAF, 0x9C, 0xA4, 0x72, 0xC0,
    0xB7, 0xFD, 0x93, 0x26, 0x36, 0x3F, 0xF7, 0xCC, 0x34, 0xA5, 0xE5, 0xF1, 0x71, 0xD8, 0x31, 0x15,
    0x04, 0xC7, 0x23, 0xC3, 0x18, 0x96, 0x05, 0x9A, 0x07, 0x12, 0x80, 0xE2, 0xEB, 0x27, 0xB2, 0x75,
    0x09, 0x83, 0x2C, 0x1A, 0x1B, 0x6E, 0x5A, 0xA0, 0x52, 0x3B, 0xD6, 0xB3, 0x29, 0xE3, 0x2F, 0x84,
    0x53, 0xD1, 0x00, 0xED, 0x20, 0xFC, 0xB1, 0x5B, 0x6A, 0xCB, 0xBE, 0x39, 0x4A, 0x4C, 0x58, 0xCF,
    0xD0, 0xEF, 0xAA, 0xFB, 0x43, 0x4D, 0x33, 0x85, 0x45, 0xF9, 0x02, 0x7F, 0x50, 0x3C, 0x9F, 0xA8,
    0x51, 0xA3, 0x40, 0x8F, 0x92, 0x9D, 0x38, 0xF5, 0xBC, 0xB6, 0xDA, 0x21, 0x10, 0xFF, 0xF3, 0xD2,
    0xCD, 0x0C, 0x13, 0xEC, 0x5F, 0x97, 0x44, 0x17, 0xC4, 0xA7, 0x7E, 0x3D, 0x64, 0x5D, 0x19, 0x73,
    0x60, 0x81, 0x4F, 0xDC, 0x22, 0x2A, 0x90, 0x88, 0x46, 0xEE, 0xB8, 0x14, 0xDE, 0x5E, 0x0B, 0xDB,
    0xE0, 0x32, 0x3A, 0x0A, 0x49, 0x06, 0x24, 0x5C, 0xC2, 0xD3, 0xAC, 0x62, 0x91, 0x95, 0xE4, 0x79,
    0xE7, 0xC8, 0x37, 0x6D, 0x8D, 0xD5, 0x4E, 0xA9, 0x6C, 0x56, 0xF4, 0xEA, 0x65, 0x7A, 0xAE, 0x08,
    0xBA, 0x78, 0x25, 0x2E, 0x1C, 0xA6, 0xB4, 0xC6, 0xE8, 0xDD, 0x74, 0x1F, 0x4B, 0xBD, 0x8B, 0x8A,
    0x70, 0x3E, 0xB5, 0x66, 0x48, 0x03, 0xF6, 0x0E, 0x61, 0x35, 0x57, 0xB9, 0x86, 0xC1, 0x1D, 0x9E,
    0xE1, 0xF8, 0x98, 0x11, 0x69, 0xD9, 0x8E, 0x94, 0x9B, 0x1E, 0x87, 0xE9, 0xCE, 0x55, 0x28, 0xDF,
    0x8C, 0xA1, 0x89, 0x0D, 0xBF, 0xE6, 0x42, 0x68, 0x41, 0x99, 0x2D, 0x0F, 0xB0, 0x54, 0xBB, 0x16,
};

/// FIPS-197 §5.2 的轮常量（AES-128 只需 10 轮）。
constexpr std::uint8_t kRcon[10] = {0x01, 0x02, 0x04, 0x08, 0x10,
                                    0x20, 0x40, 0x80, 0x1B, 0x36};

/// 单包 payload 上限：RFC 3711 §4.1.1 规定同一 IV 的 keystream 不超过 2^16 块。
inline constexpr std::size_t kSrtpMaxPayloadBytes = 65536U * kSrtpAesBlockBytes;

/// GF(2^8) 上乘 2（AES 的 xtime）。
constexpr std::uint8_t Xtime(std::uint8_t value) noexcept {
    return static_cast<std::uint8_t>((value << 1U) ^ ((value & 0x80U) != 0U ? 0x1BU : 0x00U));
}

/// AES-128 轮密钥（11 轮 × 16 字节）。
struct Aes128KeySchedule {
    std::array<std::uint8_t, 176> round_keys{};
};

/**
 * @brief 把 16 字节 AES-128 密钥扩展成 176 字节轮密钥（FIPS-197 §5.2，逐字节回退实现）。
 *
 * @param key [in] 16 字节密钥；不可为 `nullptr`。
 * @param schedule [out] 轮密钥缓冲；不可为 `nullptr`，函数写满 176 字节。
 *
 * @return 无；不抛异常。
 *
 * ## 步骤
 * step1. 拷贝原始密钥到前 16 字节；
 * step2. 每 4 字节生成一个字：i%16==0 时做 RotWord/SubWord/Rcon；
 * step3. 与 i-16 的字异或得到新字。
 *
 * ## 并发/失败语义
 * 纯函数，无共享状态；只写 `schedule`。
 */
void Aes128ExpandKeyGeneric(const std::uint8_t key[16], Aes128KeySchedule* schedule) noexcept {
    // step1: 前 4 个字就是原始密钥。
    std::memcpy(schedule->round_keys.data(), key, 16);
    // step2/3: 逐字扩展。
    for (std::size_t i = 16; i < schedule->round_keys.size(); i += 4) {
        std::uint8_t temp[4];
        std::memcpy(temp, schedule->round_keys.data() + i - 4, 4);
        if (i % 16 == 0) {
            const std::uint8_t first = temp[0];
            temp[0] = static_cast<std::uint8_t>(kSbox[temp[1]] ^ kRcon[i / 16 - 1]);
            temp[1] = kSbox[temp[2]];
            temp[2] = kSbox[temp[3]];
            temp[3] = kSbox[first];
        }
        for (std::size_t j = 0; j < 4; ++j) {
            schedule->round_keys[i + j] =
                static_cast<std::uint8_t>(schedule->round_keys[i - 16 + j] ^ temp[j]);
        }
    }
}

/**
 * @brief 用已扩展的轮密钥加密一个 16 字节块（FIPS-197 §5.1，逐字节回退实现）。
 *
 * @param schedule [in] 已扩展轮密钥。
 * @param input [in] 16 字节明文块；不可为 `nullptr`。
 * @param output [out] 16 字节密文；不可为 `nullptr`，可与 `input` 重叠。
 *
 * @return 无；不抛异常。失败路径不存在（指针违约是调用方 bug）。
 *
 * ## 步骤
 * step1. AddRoundKey(0)；step2. 第 1–9 轮：SubBytes+ShiftRows → MixColumns → AddRoundKey；
 * step3. 第 10 轮不做 MixColumns。
 *
 * ## 并发/失败语义
 * 纯函数；`schedule` 只读。
 */
void Aes128EncryptBlockWithScheduleGeneric(const Aes128KeySchedule& schedule,
                                           const std::uint8_t input[16],
                                           std::uint8_t output[16]) noexcept {
    std::uint8_t state[16];
    std::memcpy(state, input, 16);
    // step1: 初始 AddRoundKey。
    for (std::size_t i = 0; i < 16; ++i) {
        state[i] = static_cast<std::uint8_t>(state[i] ^ schedule.round_keys[i]);
    }
    // step2/3: 10 轮；最后一轮跳过 MixColumns。
    for (std::size_t round = 1; round <= 10; ++round) {
        std::uint8_t shifted[16];
        for (std::size_t column = 0; column < 4; ++column) {
            for (std::size_t row = 0; row < 4; ++row) {
                shifted[column * 4 + row] = kSbox[state[((column + row) % 4) * 4 + row]];
            }
        }
        std::memcpy(state, shifted, 16);
        if (round != 10) {
            for (std::size_t column = 0; column < 4; ++column) {
                std::uint8_t* col = state + column * 4;
                const std::uint8_t a0 = col[0];
                const std::uint8_t a1 = col[1];
                const std::uint8_t a2 = col[2];
                const std::uint8_t a3 = col[3];
                col[0] = static_cast<std::uint8_t>(Xtime(a0) ^ (Xtime(a1) ^ a1) ^ a2 ^ a3);
                col[1] = static_cast<std::uint8_t>(a0 ^ Xtime(a1) ^ (Xtime(a2) ^ a2) ^ a3);
                col[2] = static_cast<std::uint8_t>(a0 ^ a1 ^ Xtime(a2) ^ (Xtime(a3) ^ a3));
                col[3] = static_cast<std::uint8_t>((Xtime(a0) ^ a0) ^ a1 ^ a2 ^ Xtime(a3));
            }
        }
        for (std::size_t i = 0; i < 16; ++i) {
            state[i] = static_cast<std::uint8_t>(state[i] ^ schedule.round_keys[round * 16 + i]);
        }
    }
    std::memcpy(output, state, 16);
}

// ---------------------------------------------------------------------------
// AES-NI 加速路径（运行时选择；无 AES-NI 时使用上面的逐字节实现）
// ---------------------------------------------------------------------------
//
// 为什么用 `__attribute__((target("aes")))` 而不是给整个 TU 加 `-maes`：
//   1. 回退实现必须始终可编译、可链接——整 TU 打开 `-maes` 后，编译器被允许
//      在回退路径里也生成 AES 指令，静态上无法证明「无 AES-NI 的机器能跑」；
//   2. 只给下面几个函数加 target，GCC/Clang 会单独为它们启用 AES 指令集，
//      再由 `__builtin_cpu_supports("aes")` 在运行时确认 CPU 支持。
//
// 位级一致性（与上面的逐字节实现）：
//   - 轮密钥仍是 FIPS-197 §5.2 的 176 字节布局，11 段 `__m128i` 按 16 字节
//     直接加载（FIPS 状态字节序与 AES-NI 的 xmm 字节序一致）；
//   - AES-CM 计数器块 = IV 的前 14 字节 + 16 位**大端**块索引；
//   - CTR/PRF 只用正向密码，没有逆密码需求，所以不引入
//     `_mm_aesdec_si128` / `_mm_aesimc_si128`（那是 ECB 解密才需要的）。

#if GO2CPP_SRTP_HAVE_AESNI_INTRINSICS

/// AES-NI 函数的编译属性：单独打开 AES 指令集，不影响回退路径的代码生成。
#define GO2CPP_SRTP_AESNI_TARGET __attribute__((target("aes")))

/**
 * @brief 运行时 AES-NI 检测。
 * @return true = 当前 CPU 支持 AES-NI，可以安全调用下面带 target 的函数。
 *
 * ## 并发/失败语义
 * 无状态只读；`__builtin_cpu_supports` 读的是编译器在启动时填好的 CPUID 缓存，
 * 本函数不修改任何全局状态。
 */
inline bool SrtpHasAesNi() noexcept {
    return __builtin_cpu_supports("aes") != 0;
}

/**
 * @brief AES-128 密钥扩展的一轮（Intel AES-NI 白皮书 keyexp-128 的 ASSIST）。
 *
 * @param key [in] 当前轮密钥（4 个字）。
 * @param assist [in] `_mm_aeskeygenassist_si128(key, rcon)` 的结果。
 * @return 下一轮密钥（4 个字）。
 *
 * ## 步骤
 * step1. 取 assist 的第 3 个 32 位字广播到 4 个字（SubWord/RotWord/Rcon 已在
 *        aeskeygenassist 内完成）；
 * step2. 用 key 的 4/8/12 字节左移版本做 GF(2) 上的字间异或；
 * step3. 与 step1 的结果异或。
 */
GO2CPP_SRTP_AESNI_TARGET inline __m128i AesNiKeyStep(__m128i key, __m128i assist) noexcept {
    __m128i expanded = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    expanded = _mm_xor_si128(expanded, _mm_slli_si128(key, 8));
    expanded = _mm_xor_si128(expanded, _mm_slli_si128(key, 12));
    return _mm_xor_si128(expanded, _mm_shuffle_epi32(assist, 0xFF));
}

/**
 * @brief 用 `_mm_aeskeygenassist_si128` 扩展 AES-128 密钥（FIPS-197 §5.2）。
 *
 * @param key [in] 16 字节密钥；不可为 `nullptr`。
 * @param schedule [out] 写满 176 字节；与 `Aes128ExpandKeyGeneric` **逐字节相同**。
 *
 * ## 步骤
 * step1. 第 0 段轮密钥 = 原始 key；
 * step2. rcon 依次取 0x01/0x02/0x04/0x08/0x10/0x20/0x40/0x80/0x1B/0x36；
 * step3. 每轮写 16 字节，共 10 轮。
 */
GO2CPP_SRTP_AESNI_TARGET void Aes128ExpandKeyAesNi(const std::uint8_t key[16],
                                                  Aes128KeySchedule* schedule) noexcept {
    std::uint8_t* out = schedule->round_keys.data();
    __m128i word = _mm_loadu_si128(reinterpret_cast<const __m128i*>(key));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out), word);
    word = AesNiKeyStep(word, _mm_aeskeygenassist_si128(word, 0x01));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 16), word);
    word = AesNiKeyStep(word, _mm_aeskeygenassist_si128(word, 0x02));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 32), word);
    word = AesNiKeyStep(word, _mm_aeskeygenassist_si128(word, 0x04));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 48), word);
    word = AesNiKeyStep(word, _mm_aeskeygenassist_si128(word, 0x08));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 64), word);
    word = AesNiKeyStep(word, _mm_aeskeygenassist_si128(word, 0x10));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 80), word);
    word = AesNiKeyStep(word, _mm_aeskeygenassist_si128(word, 0x20));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 96), word);
    word = AesNiKeyStep(word, _mm_aeskeygenassist_si128(word, 0x40));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 112), word);
    word = AesNiKeyStep(word, _mm_aeskeygenassist_si128(word, 0x80));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 128), word);
    word = AesNiKeyStep(word, _mm_aeskeygenassist_si128(word, 0x1B));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 144), word);
    word = AesNiKeyStep(word, _mm_aeskeygenassist_si128(word, 0x36));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 160), word);
}

/**
 * @brief 用 AES-NI 轮密钥加密一个块（单块版本，供 PRF 与 CTR 余块使用）。
 *
 * @param round_keys [in] 指向 11 段 16 字节轮密钥的**首字节**；不要求 16 字节对齐
 *        （内部用 `_mm_loadu_si128`）。
 * @param block [in] 16 字节明文块。
 * @return 16 字节密文块。
 */
GO2CPP_SRTP_AESNI_TARGET inline __m128i AesNiEncryptBlock(const __m128i* round_keys,
                                                         __m128i block) noexcept {
    block = _mm_xor_si128(block, _mm_loadu_si128(round_keys));
    for (int round = 1; round <= 9; ++round) {
        block = _mm_aesenc_si128(block, _mm_loadu_si128(round_keys + round));
    }
    return _mm_aesenclast_si128(block, _mm_loadu_si128(round_keys + 10));
}

/**
 * @brief 构造第 `block_index` 个 AES-CM 计数器块（RFC 3711 §4.1.1）。
 *
 * @param iv_base [in] IV 去掉低 16 位后的计数器模板（低 16 位已清零）。
 * @param block_index [in] 0 起的块索引；调用方保证 < 2^16。
 * @return 16 字节计数器块，低 16 位是块索引的**大端**表示。
 *
 * ## 为什么不能直接用 `_mm_add_epi64` 递增
 * 计数器在 xmm 的**最高**两个字节（byte 14/15），而 64 位加法从 byte 8 开始
 * 进位，加 1 会变成「改 48 位包索引的低字节」，keystream 从第 2 块起就错。
 * 这里按块索引重建低 16 位：`_mm_insert_epi16` 在 x86 上按**小端**写入
 * element 7，所以先把索引做 16 位字节交换，等价于逐字节实现的
 * `counter_block[14] = index >> 8; counter_block[15] = index & 0xFF`。
 */
GO2CPP_SRTP_AESNI_TARGET inline __m128i AesNiCounterBlock(__m128i iv_base,
                                                          std::uint32_t block_index) noexcept {
    const std::uint16_t big_endian = static_cast<std::uint16_t>(
        ((block_index & 0xFFU) << 8U) | ((block_index >> 8U) & 0xFFU));
    return _mm_insert_epi16(iv_base, static_cast<int>(big_endian), 7);
}

/**
 * @brief AES-CM 异或的 AES-NI 实现（4 块流水）。
 *
 * @param schedule [in] 已扩展轮密钥（AES-NI 版本；与逐字节版本布局相同）。
 * @param iv [in] 16 字节 IV；低 16 位由本函数按块索引覆盖（与逐字节实现一致）。
 * @param input [in] 明文/密文；`bytes == 0` 时可为 `nullptr`。
 * @param bytes [in] 字节数；调用方保证 ≤ `kSrtpMaxPayloadBytes`（块索引 < 2^16）。
 * @param output [out] 结果；可与 `input` 完全重叠。
 *
 * ## 步骤
 * step1. 计数器块 = `iv`，低 16 位清零；
 * step2. 每 64 字节一组：4 条独立 AES 链 + 同一轮内交错，掩盖 aesenc 延迟；
 * step3. 余下整块用单块版本，尾字节逐字节异或。
 *
 * ## 并发/失败语义
 * 纯函数；只写 `output`。
 */
GO2CPP_SRTP_AESNI_TARGET void Aes128CtrXorAesNi(const Aes128KeySchedule& schedule,
                                               const std::uint8_t iv[16],
                                               const std::uint8_t* input, std::size_t bytes,
                                               std::uint8_t* output) noexcept {
    const __m128i* round_keys =
        reinterpret_cast<const __m128i*>(schedule.round_keys.data());
    const __m128i first_key = _mm_loadu_si128(round_keys);
    const __m128i last_key = _mm_loadu_si128(round_keys + 10);
    // RFC 3711 §4.1.1：低 16 位保留给块计数器（大端），从 0 开始。
    const __m128i iv_base =
        _mm_insert_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(iv)), 0, 7);
    std::size_t offset = 0;
    std::uint32_t block_index = 0;
    // 4 块流水：同一轮内 4 条独立链，把 aesenc 的 4 周期延迟摊平。
    while (bytes - offset >= 64) {
        __m128i b0 = _mm_xor_si128(AesNiCounterBlock(iv_base, block_index), first_key);
        __m128i b1 = _mm_xor_si128(AesNiCounterBlock(iv_base, block_index + 1), first_key);
        __m128i b2 = _mm_xor_si128(AesNiCounterBlock(iv_base, block_index + 2), first_key);
        __m128i b3 = _mm_xor_si128(AesNiCounterBlock(iv_base, block_index + 3), first_key);
        for (int round = 1; round <= 9; ++round) {
            const __m128i key = _mm_loadu_si128(round_keys + round);
            b0 = _mm_aesenc_si128(b0, key);
            b1 = _mm_aesenc_si128(b1, key);
            b2 = _mm_aesenc_si128(b2, key);
            b3 = _mm_aesenc_si128(b3, key);
        }
        b0 = _mm_aesenclast_si128(b0, last_key);
        b1 = _mm_aesenclast_si128(b1, last_key);
        b2 = _mm_aesenclast_si128(b2, last_key);
        b3 = _mm_aesenclast_si128(b3, last_key);
        b0 = _mm_xor_si128(b0, _mm_loadu_si128(
                                   reinterpret_cast<const __m128i*>(input + offset)));
        b1 = _mm_xor_si128(b1, _mm_loadu_si128(
                                   reinterpret_cast<const __m128i*>(input + offset + 16)));
        b2 = _mm_xor_si128(b2, _mm_loadu_si128(
                                   reinterpret_cast<const __m128i*>(input + offset + 32)));
        b3 = _mm_xor_si128(b3, _mm_loadu_si128(
                                   reinterpret_cast<const __m128i*>(input + offset + 48)));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(output + offset), b0);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(output + offset + 16), b1);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(output + offset + 32), b2);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(output + offset + 48), b3);
        block_index += 4;
        offset += 64;
    }
    // 余下整块：单块链（最多 3 块，延迟影响可忽略）。
    while (bytes - offset >= 16) {
        __m128i block =
            AesNiEncryptBlock(round_keys, AesNiCounterBlock(iv_base, block_index));
        block = _mm_xor_si128(
            block, _mm_loadu_si128(reinterpret_cast<const __m128i*>(input + offset)));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(output + offset), block);
        ++block_index;
        offset += 16;
    }
    // 尾字节（0–15）：只异或前 `bytes - offset` 字节。
    if (offset < bytes) {
        std::uint8_t keystream[16];
        _mm_storeu_si128(reinterpret_cast<__m128i*>(keystream),
                         AesNiEncryptBlock(round_keys, AesNiCounterBlock(iv_base, block_index)));
        for (std::size_t i = 0; offset + i < bytes; ++i) {
            output[offset + i] = static_cast<std::uint8_t>(input[offset + i] ^ keystream[i]);
        }
    }
}

#undef GO2CPP_SRTP_AESNI_TARGET

#endif  // GO2CPP_SRTP_HAVE_AESNI_INTRINSICS

/**
 * @brief AES-128 密钥扩展的唯一入口：运行时在 AES-NI 与逐字节实现间选择。
 *
 * @param key [in] 16 字节密钥；不可为 `nullptr`。
 * @param schedule [out] 写满 176 字节；两条路径输出逐字节相同。
 *
 * ## 并发/失败语义
 * 纯函数；只写 `schedule`。
 */
void Aes128ExpandKey(const std::uint8_t key[16], Aes128KeySchedule* schedule) noexcept {
#if GO2CPP_SRTP_HAVE_AESNI_INTRINSICS
    if (SrtpHasAesNi()) {
        Aes128ExpandKeyAesNi(key, schedule);
        return;
    }
#endif
    Aes128ExpandKeyGeneric(key, schedule);
}

/**
 * @brief 单块 AES-128 加密的唯一入口：运行时在 AES-NI 与逐字节实现间选择。
 *
 * @param schedule [in] 已扩展轮密钥。
 * @param input [in] 16 字节明文块。
 * @param output [out] 16 字节密文；可与 `input` 完全重叠。
 */
void Aes128EncryptBlock(const Aes128KeySchedule& schedule, const std::uint8_t input[16],
                        std::uint8_t output[16]) noexcept {
#if GO2CPP_SRTP_HAVE_AESNI_INTRINSICS
    if (SrtpHasAesNi()) {
        const __m128i block = AesNiEncryptBlock(
            reinterpret_cast<const __m128i*>(schedule.round_keys.data()),
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(input)));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(output), block);
        return;
    }
#endif
    Aes128EncryptBlockWithScheduleGeneric(schedule, input, output);
}

/**
 * @brief AES-CM 异或：`output = input XOR keystream(IV, IV+1, ...)`（RFC 3711 §4.1.1）。
 *
 * @param schedule [in] AES 轮密钥。
 * @param iv [in] 16 字节初始计数器；低 16 位是块计数起点 0。
 * @param input [in] 明文/密文；可为 `nullptr` 当 `bytes == 0`。
 * @param bytes [in] 字节数；**必须** ≤ `kSrtpMaxPayloadBytes`（调用方保证）。
 * @param output [out] 结果；可与 `input` 重叠。
 *
 * @return 无。
 *
 * ## 并发/失败语义
 * 纯函数；计数器只在局部变量里推进，不修改 `iv`。
 */
void Aes128CtrXor(const Aes128KeySchedule& schedule, const std::uint8_t iv[16],
                  const std::uint8_t* input, std::size_t bytes,
                  std::uint8_t* output) noexcept {
#if GO2CPP_SRTP_HAVE_AESNI_INTRINSICS
    // AES-NI：与下面逐字节实现位级等价（同一 IV 构造、同一 16 位块计数器）。
    if (SrtpHasAesNi()) {
        Aes128CtrXorAesNi(schedule, iv, input, bytes, output);
        return;
    }
#endif
    std::uint8_t counter_block[16];
    std::memcpy(counter_block, iv, 16);
    std::size_t offset = 0;
    std::uint32_t block_index = 0;
    while (offset < bytes) {
        // RFC 3711 §4.1.1：IV 的低 16 位保留给块计数器。
        counter_block[14] = static_cast<std::uint8_t>(block_index >> 8U);
        counter_block[15] = static_cast<std::uint8_t>(block_index & 0xFFU);
        std::uint8_t keystream[16];
        Aes128EncryptBlockWithScheduleGeneric(schedule, counter_block, keystream);
        const std::size_t chunk = std::min<std::size_t>(16, bytes - offset);
        for (std::size_t i = 0; i < chunk; ++i) {
            output[offset + i] = static_cast<std::uint8_t>(input[offset + i] ^ keystream[i]);
        }
        offset += chunk;
        ++block_index;
    }
}

/// 读取 RTP 固定头里的 SSRC（调用方已保证长度 ≥ 12）。
constexpr std::uint32_t ReadRtpSsrc(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[8]) << 24U) |
           (static_cast<std::uint32_t>(data[9]) << 16U) |
           (static_cast<std::uint32_t>(data[10]) << 8U) |
           static_cast<std::uint32_t>(data[11]);
}

/// 读取 RTP 固定头里的序号（调用方已保证长度 ≥ 12）。
constexpr std::uint16_t ReadRtpSequence(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[2]) << 8U) | data[3]);
}

/**
 * @brief 只计算 RTP 头长度（payload 起始偏移），**不读 padding**。
 *
 * @param data [in] RTP/SRTP 包首字节；不可为 `nullptr`。
 * @param bytes [in] 包字节数。
 * @param payload_offset [out] 成功时写入 `[12, bytes]` 内的偏移；失败时保持原值。
 *
 * @return true = 合法 RTP 版本 2 且 CSRC/扩展在界内；false = 结构非法。
 *
 * ## 定位
 * `RtpPacketView::Parse` 会校验并扣除 RTP padding，但接收侧 SRTP 包的 padding
 * 字节**已被加密**，按明文读会得到随机长度并误判整包非法。因此 SRTP 层必须用
 * 本函数只算头长度；对合法明文包，本函数的偏移与 `RtpPacketView::Parse` 一致
 * （测试覆盖两者对拍）。
 *
 * ## 步骤
 * step1. 校验最小长度与 V=2；step2. 跳过 CSRC；step3. 跳过扩展头与扩展数据；
 * step4. 写偏移。
 *
 * ## 并发/失败语义
 * 纯函数；不抛异常；`payload_offset` 只在成功时写。
 */
bool ParseRtpPayloadOffset(const std::uint8_t* data, std::size_t bytes,
                           std::size_t* payload_offset) noexcept {
    if (data == nullptr || payload_offset == nullptr || bytes < 12) {
        return false;
    }
    if ((data[0] >> 6U) != 2U) {
        return false;
    }
    std::size_t offset = 12 + 4 * static_cast<std::size_t>(data[0] & 0x0FU);
    if (offset > bytes) {
        return false;
    }
    if ((data[0] & 0x10U) != 0U) {
        if (offset + 4 > bytes) {
            return false;
        }
        const std::size_t extension_words =
            (static_cast<std::size_t>(data[offset + 2]) << 8U) |
            static_cast<std::size_t>(data[offset + 3]);
        const std::size_t extension_bytes = 4 + 4 * extension_words;
        if (bytes - offset < extension_bytes) {
            return false;
        }
        offset += extension_bytes;
    }
    *payload_offset = offset;
    return true;
}

/**
 * @brief 形成 RFC 3711 §4.1.1 的 AES-CM IV。
 *
 * @param keys [in] session 密钥（用其中的 `cipher_salt`）。
 * @param ssrc [in] RTP 同步源。
 * @param roc [in] 32 位 rollover counter。
 * @param seq [in] 16 位序号。
 * @param iv [out] 16 字节 IV；低 16 位保持 0，留给块计数器。
 *
 * @return 无。
 *
 * ## 步骤
 * step1. `IV = salt || 0x0000`；step2. `IV[4..7] ^= SSRC`；step3. `IV[8..13] ^= index`。
 *
 * ## 并发/失败语义
 * 纯函数；不抛异常。
 */
void FormSrtpIv(const SrtpSessionKeys& keys, std::uint32_t ssrc, std::uint32_t roc,
                std::uint16_t seq, std::uint8_t iv[16]) noexcept {
    std::memset(iv, 0, 16);
    std::memcpy(iv, keys.cipher_salt.data(), kSrtpSessionSaltBytes);
    iv[4] = static_cast<std::uint8_t>(iv[4] ^ (ssrc >> 24U));
    iv[5] = static_cast<std::uint8_t>(iv[5] ^ (ssrc >> 16U));
    iv[6] = static_cast<std::uint8_t>(iv[6] ^ (ssrc >> 8U));
    iv[7] = static_cast<std::uint8_t>(iv[7] ^ ssrc);
    const std::uint64_t index = MakeSrtpIndex(roc, seq);
    for (std::size_t i = 0; i < 6; ++i) {
        iv[8 + i] = static_cast<std::uint8_t>(iv[8 + i] ^ (index >> (40U - 8U * i)));
    }
}

/// 常量时间比较（防 timing oracle；tag 长度只有 4/10 字节，实现保持简单）。
bool ConstantTimeEqual(const std::uint8_t* lhs, const std::uint8_t* rhs,
                       std::size_t bytes) noexcept {
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < bytes; ++i) {
        difference = static_cast<std::uint8_t>(difference | (lhs[i] ^ rhs[i]));
    }
    return difference == 0U;
}

/**
 * @brief RFC 3711 §4.3.3 的 `PRF_n(k_master, x)`：AES-CM，输出截断到 `bytes`。
 *
 * @param schedule [in] master key 的 AES 轮密钥。
 * @param x [in] 14 字节 `key_id XOR master_salt`；不可为 `nullptr`。
 * @param out [out] 输出缓冲；不可为 `nullptr`。
 * @param bytes [in] 需要字节数（16/14/20）。
 *
 * @return 无。
 *
 * ## 步骤
 * step1. 输入块 = `x || 0x0000`（即 x*2^16）；
 * step2. 依次 AES-CM 加密计数器 0,1,... 拼接；
 * step3. 截断到 `bytes`。
 *
 * ## 并发/失败语义
 * 纯函数；`bytes` 由调用方固定为 session 密钥长度，不检查上限（最大 20 < 16*2）。
 */
void AesCmPrf(const Aes128KeySchedule& schedule, const std::uint8_t x[14], std::uint8_t* out,
              std::size_t bytes) noexcept {
    std::uint8_t block[16];
    std::memcpy(block, x, 14);
    block[14] = 0;
    block[15] = 0;
    std::size_t offset = 0;
    std::uint32_t counter = 0;
    while (offset < bytes) {
        block[14] = static_cast<std::uint8_t>(counter >> 8U);
        block[15] = static_cast<std::uint8_t>(counter & 0xFFU);
        std::uint8_t keystream[16];
        Aes128EncryptBlock(schedule, block, keystream);
        const std::size_t chunk = std::min<std::size_t>(16, bytes - offset);
        std::memcpy(out + offset, keystream, chunk);
        offset += chunk;
        ++counter;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// 公开原语
// ---------------------------------------------------------------------------

void SrtpAes128EncryptBlock(const std::uint8_t key[16], const std::uint8_t input[16],
                            std::uint8_t output[16]) noexcept {
    Aes128KeySchedule schedule;
    Aes128ExpandKey(key, &schedule);
    Aes128EncryptBlock(schedule, input, output);
}

void SrtpHmacSha1(const std::uint8_t* key, std::size_t key_size, const std::uint8_t* data,
                  std::size_t data_size, std::uint8_t out[20]) noexcept {
    std::array<std::uint8_t, go2cpp::hash::Sha1::kBlockSize> key_block{};
    if (key_size > go2cpp::hash::Sha1::kBlockSize) {
        // RFC 2104：密钥长于块大小时先哈希一次。
        const auto digest =
            go2cpp::hash::Sha1::Digest(go2cpp::hash::AsBytes(key, key_size));
        std::memcpy(key_block.data(), digest.data(), digest.size());
    } else if (key_size > 0) {
        std::memcpy(key_block.data(), key, key_size);
    }

    std::array<std::uint8_t, go2cpp::hash::Sha1::kBlockSize> inner_pad{};
    std::array<std::uint8_t, go2cpp::hash::Sha1::kBlockSize> outer_pad{};
    for (std::size_t i = 0; i < key_block.size(); ++i) {
        inner_pad[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x36U);
        outer_pad[i] = static_cast<std::uint8_t>(key_block[i] ^ 0x5CU);
    }

    go2cpp::hash::Sha1 inner;
    inner.Write(go2cpp::hash::AsBytes(inner_pad.data(), inner_pad.size()));
    if (data_size > 0) {
        inner.Write(go2cpp::hash::AsBytes(data, data_size));
    }
    std::array<std::uint8_t, go2cpp::hash::Sha1::kSize> inner_digest{};
    inner.Sum(go2cpp::hash::AsBytes(inner_digest));

    go2cpp::hash::Sha1 outer;
    outer.Write(go2cpp::hash::AsBytes(outer_pad.data(), outer_pad.size()));
    outer.Write(go2cpp::hash::AsBytes(inner_digest.data(), inner_digest.size()));
    std::array<std::uint8_t, go2cpp::hash::Sha1::kSize> digest{};
    outer.Sum(go2cpp::hash::AsBytes(digest));
    std::memcpy(out, digest.data(), digest.size());
}

// ---------------------------------------------------------------------------
// 密钥派生
// ---------------------------------------------------------------------------

const char* SrtpKdfStatusName(SrtpKdfStatus status) noexcept {
    switch (status) {
        case SrtpKdfStatus::kOk:
            return "ok";
        case SrtpKdfStatus::kInvalidArgument:
            return "invalid_argument";
        case SrtpKdfStatus::kUnsupportedProfile:
            return "unsupported_profile";
    }
    return "unknown";
}

SrtpKdfStatus DeriveSrtpSessionKeys(SrtpProfile profile, const std::uint8_t* master_key,
                                    std::size_t master_key_size,
                                    const std::uint8_t* master_salt,
                                    std::size_t master_salt_size, std::uint64_t index,
                                    std::uint32_t key_derivation_rate,
                                    SrtpSessionKeys* out) {
    // step1: 参数与 profile 校验。
    if (out == nullptr || master_key == nullptr || master_salt == nullptr) {
        return SrtpKdfStatus::kInvalidArgument;
    }
    if (!IsSrtpAesCmProfile(profile)) {
        return SrtpKdfStatus::kUnsupportedProfile;
    }
    if (master_key_size != SrtpMasterKeyBytes(profile) ||
        master_salt_size != SrtpMasterSaltBytes(profile)) {
        return SrtpKdfStatus::kInvalidArgument;
    }

    // step2: r = index DIV kdr（kdr=0 时 DIV 0 = 0，RFC 3711 §4.3.1）。
    const std::uint64_t rate_index =
        key_derivation_rate == 0 ? 0 : (index / static_cast<std::uint64_t>(key_derivation_rate));
    const std::uint8_t r_high = static_cast<std::uint8_t>((rate_index >> 40U) & 0xFFU);
    const std::uint8_t r5 = static_cast<std::uint8_t>((rate_index >> 32U) & 0xFFU);
    const std::uint8_t r4 = static_cast<std::uint8_t>((rate_index >> 24U) & 0xFFU);
    const std::uint8_t r3 = static_cast<std::uint8_t>((rate_index >> 16U) & 0xFFU);
    const std::uint8_t r2 = static_cast<std::uint8_t>((rate_index >> 8U) & 0xFFU);
    const std::uint8_t r1 = static_cast<std::uint8_t>(rate_index & 0xFFU);

    Aes128KeySchedule schedule;
    Aes128ExpandKey(master_key, &schedule);

    // step3: label 0x00/0x02/0x01 分别派生 k_e/k_s/k_a。key_id 右对齐到 14 字节 salt：
    // salt[7] 是 label，salt[8..13] 是 48 位 r。
    auto derive = [&](std::uint8_t label, std::uint8_t* destination,
                      std::size_t bytes) noexcept {
        std::uint8_t x[14];
        std::memcpy(x, master_salt, kSrtpSessionSaltBytes);
        x[7] = static_cast<std::uint8_t>(x[7] ^ label);
        x[8] = static_cast<std::uint8_t>(x[8] ^ r_high);
        x[9] = static_cast<std::uint8_t>(x[9] ^ r5);
        x[10] = static_cast<std::uint8_t>(x[10] ^ r4);
        x[11] = static_cast<std::uint8_t>(x[11] ^ r3);
        x[12] = static_cast<std::uint8_t>(x[12] ^ r2);
        x[13] = static_cast<std::uint8_t>(x[13] ^ r1);
        AesCmPrf(schedule, x, destination, bytes);
    };

    // step4: 全部成功后才覆盖 out（此时已无失败路径）。
    SrtpSessionKeys keys;
    derive(0x00, keys.cipher_key.data(), keys.cipher_key.size());
    derive(0x02, keys.cipher_salt.data(), keys.cipher_salt.size());
    derive(0x01, keys.auth_key.data(), keys.auth_key.size());
    *out = keys;
    keys.Clear();
    return SrtpKdfStatus::kOk;
}

// ---------------------------------------------------------------------------
// ROC 推断与重放窗口
// ---------------------------------------------------------------------------

void SrtpRocState::Reset() noexcept {
    roc_ = 0;
    s_l_ = 0;
    initialized_ = false;
}

std::uint64_t SrtpRocState::EstimateIndex(std::uint16_t seq) const noexcept {
    if (!initialized_) {
        // RFC 3711 §3.3.1：第一个观察到的包直接决定 s_l（ROC 保持 0）。
        return MakeSrtpIndex(0, seq);
    }
    std::uint32_t v = roc_;
    if (s_l_ < 0x8000U) {
        if (static_cast<std::int32_t>(seq) - static_cast<std::int32_t>(s_l_) > 32768) {
            // RFC 3711 的 (roc-1) 依赖模 2^32 语义，但接收端用它构造 48 位索引时
            // roc_==0 会下溢成 0xFFFFFFFF（≈2^48），重放窗口随后永久拒绝合法包。
            v = (roc_ == 0) ? 0U : roc_ - 1U;
        }
    } else {
        if (static_cast<std::int32_t>(s_l_) - 32768 > static_cast<std::int32_t>(seq)) {
            v = roc_ + 1U;
        }
    }
    return MakeSrtpIndex(v, seq);
}

std::uint64_t SrtpRocState::Commit(std::uint16_t seq) noexcept {
    const std::uint64_t index = EstimateIndex(seq);
    if (!initialized_) {
        initialized_ = true;
        roc_ = 0;
        s_l_ = seq;
        return index;
    }
    const std::uint32_t v = static_cast<std::uint32_t>(index >> 16U);
    if (v == roc_ - 1U) {
        // 迟到的旧包：按 RFC 不更新 s_l/ROC。
    } else if (v == roc_) {
        if (seq > s_l_) {
            s_l_ = seq;
        }
    } else {
        s_l_ = seq;
        roc_ = v;
    }
    return index;
}

void SrtpReplayWindow::Reset() noexcept {
    highest_ = 0;
    bitmap_ = 0;
    initialized_ = false;
}

bool SrtpReplayWindow::WouldAccept(std::uint64_t index) const noexcept {
    if (!initialized_) {
        return true;
    }
    if (index > highest_) {
        return true;
    }
    const std::uint64_t distance = highest_ - index;
    if (distance >= kSrtpReplayWindowBits) {
        return false;
    }
    return (bitmap_ & (std::uint64_t{1} << distance)) == 0U;
}

bool SrtpReplayWindow::Accept(std::uint64_t index) noexcept {
    if (!WouldAccept(index)) {
        return false;
    }
    if (!initialized_) {
        initialized_ = true;
        highest_ = index;
        bitmap_ = 1;
        return true;
    }
    if (index > highest_) {
        const std::uint64_t shift = index - highest_;
        bitmap_ = shift >= kSrtpReplayWindowBits ? std::uint64_t{1}
                                                 : ((bitmap_ << shift) | std::uint64_t{1});
        highest_ = index;
    } else {
        bitmap_ |= std::uint64_t{1} << (highest_ - index);
    }
    return true;
}

// ---------------------------------------------------------------------------
// SrtpSession
// ---------------------------------------------------------------------------

SrtpSession::SrtpSession() noexcept = default;

SrtpSession::SrtpSession(SrtpProfile profile) noexcept : profile_(profile) {}

SrtpSession::~SrtpSession() { ClearKeys(); }

bool SrtpSession::SetMasterKey(const std::uint8_t* master_key,
                               std::size_t master_key_size,
                               const std::uint8_t* master_salt,
                               std::size_t master_salt_size) noexcept {
    if (!IsSrtpAesCmProfile(profile_) || master_key == nullptr || master_salt == nullptr) {
        return false;
    }
    if (master_key_size != SrtpMasterKeyBytes(profile_) ||
        master_salt_size != SrtpMasterSaltBytes(profile_)) {
        return false;
    }
    SrtpSessionKeys derived;
    if (DeriveSrtpSessionKeys(profile_, master_key, master_key_size, master_salt,
                              master_salt_size, 0, 0, &derived) != SrtpKdfStatus::kOk) {
        derived.Clear();
        return false;
    }
    keys_ = derived;
    derived.Clear();
    has_key_ = true;
    return true;
}

bool SrtpSession::SetKeyingMaterial(const SrtpKeyingMaterial& material, bool is_dtls_client,
                                    SrtpKeyDirection direction) noexcept {
    if (material.profile != profile_ || !IsSrtpAesCmProfile(profile_)) {
        return false;
    }
    // RFC 5764 §4.2：client 发 client_write_*、server 发 server_write_*；接收相反。
    const bool use_client_keys =
        (is_dtls_client == (direction == SrtpKeyDirection::kSend));
    const std::vector<std::uint8_t>& key =
        use_client_keys ? material.client_write_master_key : material.server_write_master_key;
    const std::vector<std::uint8_t>& salt =
        use_client_keys ? material.client_write_master_salt : material.server_write_master_salt;
    return SetMasterKey(key.data(), key.size(), salt.data(), salt.size());
}

bool SrtpSession::SetSessionKey(const SrtpSessionKeys& keys) noexcept {
    if (!IsSrtpAesCmProfile(profile_)) {
        return false;
    }
    keys_ = keys;
    has_key_ = true;
    return true;
}

void SrtpSession::ClearKeys() noexcept {
    keys_.Clear();
    has_key_ = false;
}

std::vector<std::uint8_t> SrtpSession::Protect(const std::vector<std::uint8_t>& rtp_packet,
                                               std::uint32_t roc, std::uint16_t seq) const {
    std::vector<std::uint8_t> out;
    if (!Protect(rtp_packet.data(), rtp_packet.size(), roc, seq, &out)) {
        return {};
    }
    return out;
}

std::optional<std::vector<std::uint8_t>> SrtpSession::Unprotect(
    const std::vector<std::uint8_t>& packet, std::uint32_t roc) const {
    std::vector<std::uint8_t> out;
    if (!Unprotect(packet.data(), packet.size(), roc, &out)) {
        return std::nullopt;
    }
    return out;
}

bool SrtpSession::Protect(const std::uint8_t* rtp_packet, std::size_t bytes, std::uint32_t roc,
                          std::uint16_t seq, std::vector<std::uint8_t>* out) const {
    // step1: 密钥 / 结构 / 长度校验。
    if (!has_key_ || rtp_packet == nullptr || out == nullptr) {
        return false;
    }
    const std::size_t tag_length = tag_bytes();
    if (tag_length == 0) {
        return false;
    }
    std::size_t payload_offset = 0;
    if (!ParseRtpPayloadOffset(rtp_packet, bytes, &payload_offset)) {
        return false;
    }
    // 参数 seq 必须等于头内 seq：IV 由参数 seq 形成，而 HMAC 覆盖的是头内 seq。
    // 不一致时对端**认证会通过**（tag 对得上），却用错误 IV 解出垃圾明文——
    // 这不是「对端认证失败」，必须在发送侧明确拒绝，而不是静默发出坏包。
    if (ReadRtpSequence(rtp_packet) != seq) {
        return false;
    }
    const std::size_t payload_bytes = bytes - payload_offset;
    if (payload_bytes > kSrtpMaxPayloadBytes) {
        return false;
    }

    // step2: 预留 tag 空间并拷贝 RTP 头。
    std::vector<std::uint8_t> packet(bytes + tag_length);
    std::memcpy(packet.data(), rtp_packet, bytes);
    Aes128KeySchedule schedule;
    Aes128ExpandKey(keys_.cipher_key.data(), &schedule);
    std::uint8_t iv[16];
    FormSrtpIv(keys_, ReadRtpSsrc(rtp_packet), roc, seq, iv);

    // step3: 只加密 payload（RTP 头保持明文，供头压缩/路由使用）。
    if (payload_bytes > 0) {
        Aes128CtrXor(schedule, iv, rtp_packet + payload_offset, payload_bytes,
                     packet.data() + payload_offset);
    }

    // step4: 对 header || ciphertext 认证（MKI 不参与），追加截断 tag。
    std::array<std::uint8_t, kSrtpFullTagBytes> mac{};
    SrtpHmacSha1(keys_.auth_key.data(), keys_.auth_key.size(), packet.data(), bytes, mac.data());
    std::memcpy(packet.data() + bytes, mac.data(), tag_length);
    *out = std::move(packet);
    return true;
}

bool SrtpSession::ProtectBatch(const std::uint8_t* const* rtp_packets,
                               const std::size_t* sizes, const std::uint32_t* rocs,
                               const std::uint16_t* seqs, std::size_t count,
                               std::vector<std::uint8_t>* out,
                               std::vector<std::size_t>* out_sizes) const {
    // 批量路径只省两件事：key schedule 一次展开、输出缓冲一次 reserve。
    // 语义必须与逐包 Protect 完全一致：先把全部包校验完再写 out，
    // 失败时 out/out_sizes 保持原值（调用方不会看到半批数据）。
    if (!has_key_ || out == nullptr || out_sizes == nullptr || count == 0) {
        return false;
    }
    if (rtp_packets == nullptr || sizes == nullptr || rocs == nullptr || seqs == nullptr) {
        return false;
    }
    const std::size_t tag_length = tag_bytes();
    if (tag_length == 0) {
        return false;
    }
    std::size_t total = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t* packet = rtp_packets[i];
        if (packet == nullptr) {
            return false;
        }
        std::size_t payload_offset = 0;
        if (!ParseRtpPayloadOffset(packet, sizes[i], &payload_offset)) {
            return false;
        }
        if (ReadRtpSequence(packet) != seqs[i]) {
            return false;
        }
        if (sizes[i] - payload_offset > kSrtpMaxPayloadBytes) {
            return false;
        }
        total += sizes[i] + tag_length;
        if (total < sizes[i]) {  // 尺寸和溢出保护（调用方传超大 sizes 时）。
            return false;
        }
    }
    out->clear();
    out->reserve(total);
    out_sizes->clear();
    out_sizes->reserve(count);

    // 唯一与逐包路径不同的初始化：key schedule 在整个批次内只展开一次。
    Aes128KeySchedule schedule;
    Aes128ExpandKey(keys_.cipher_key.data(), &schedule);
    std::size_t offset = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t* packet = rtp_packets[i];
        const std::size_t bytes = sizes[i];
        std::size_t payload_offset = 0;
        (void)ParseRtpPayloadOffset(packet, bytes, &payload_offset);  // 第一遍已校验。
        out->resize(offset + bytes + tag_length);
        std::memcpy(out->data() + offset, packet, bytes);
        std::uint8_t iv[16];
        FormSrtpIv(keys_, ReadRtpSsrc(packet), rocs[i], seqs[i], iv);
        const std::size_t payload_bytes = bytes - payload_offset;
        if (payload_bytes > 0) {
            Aes128CtrXor(schedule, iv, packet + payload_offset, payload_bytes,
                         out->data() + offset + payload_offset);
        }
        std::array<std::uint8_t, kSrtpFullTagBytes> mac{};
        SrtpHmacSha1(keys_.auth_key.data(), keys_.auth_key.size(), out->data() + offset, bytes,
                     mac.data());
        std::memcpy(out->data() + offset + bytes, mac.data(), tag_length);
        out_sizes->push_back(bytes + tag_length);
        offset += bytes + tag_length;
    }
    return true;
}

bool SrtpSession::Unprotect(const std::uint8_t* packet, std::size_t bytes, std::uint32_t roc,
                            std::vector<std::uint8_t>* out) const {
    // step1: 密钥 / 结构校验；payload 偏移不能依赖 padding（padding 已加密）。
    if (!has_key_ || packet == nullptr || out == nullptr) {
        return false;
    }
    const std::size_t tag_length = tag_bytes();
    if (tag_length == 0) {
        return false;
    }
    std::size_t payload_offset = 0;
    if (!ParseRtpPayloadOffset(packet, bytes, &payload_offset)) {
        return false;
    }
    if (bytes < payload_offset + tag_length) {
        return false;
    }
    const std::size_t body_bytes = bytes - tag_length;
    const std::size_t payload_bytes = body_bytes - payload_offset;
    if (payload_bytes > kSrtpMaxPayloadBytes) {
        return false;
    }

    // step2: 先验 tag（常量时间），失败绝不解密。
    std::array<std::uint8_t, kSrtpFullTagBytes> mac{};
    SrtpHmacSha1(keys_.auth_key.data(), keys_.auth_key.size(), packet, body_bytes, mac.data());
    if (!ConstantTimeEqual(mac.data(), packet + body_bytes, tag_length)) {
        return false;
    }

    // step3: 认证通过后才解密；seq 必须从包内 RTP 头读取（Unprotect 不接收 seq）。
    std::vector<std::uint8_t> plaintext(body_bytes);
    std::memcpy(plaintext.data(), packet, body_bytes);
    Aes128KeySchedule schedule;
    Aes128ExpandKey(keys_.cipher_key.data(), &schedule);
    std::uint8_t iv[16];
    FormSrtpIv(keys_, ReadRtpSsrc(packet), roc, ReadRtpSequence(packet), iv);
    if (payload_bytes > 0) {
        Aes128CtrXor(schedule, iv, packet + payload_offset, payload_bytes,
                     plaintext.data() + payload_offset);
    }
    *out = std::move(plaintext);
    return true;
}

// ---------------------------------------------------------------------------
// SrtpReceiver：认证 + ROC 推断 + 重放窗口
// ---------------------------------------------------------------------------

SrtpReceiver::SrtpReceiver(SrtpSession session) : session_(std::move(session)) {}

void SrtpReceiver::SetSession(SrtpSession session) {
    session_ = std::move(session);
    roc_.Reset();
    window_.Reset();
}

void SrtpReceiver::Reset() noexcept {
    roc_.Reset();
    window_.Reset();
}

std::optional<std::vector<std::uint8_t>> SrtpReceiver::Unprotect(
    const std::vector<std::uint8_t>& packet) {
    // RTP 固定头 12 字节；短于它连 seq 都读不出，直接拒绝（不猜 ROC）。
    if (packet.size() < 12U) {
        return std::nullopt;
    }
    const std::uint16_t seq = ReadRtpSequence(packet.data());
    const std::uint64_t index = roc_.EstimateIndex(seq);
    const std::uint32_t roc = static_cast<std::uint32_t>(index >> 16U);

    std::optional<std::vector<std::uint8_t>> plaintext = session_.Unprotect(packet, roc);
    if (!plaintext.has_value()) {
        return std::nullopt;  // 认证失败：ROC/窗口都不动
    }
    if (!window_.Accept(index)) {
        return std::nullopt;  // 重放/过旧：认证通过也不交付
    }
    roc_.Commit(seq);
    return plaintext;
}

}  // namespace go2cpp::media
