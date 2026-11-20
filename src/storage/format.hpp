// Copyright 2026 Go2Cpp Authors. All rights reserved.
// 内部编码工具（header-only，全部 inline）。
//
// 热路径上的小工具全部inline、无分支可预测性问题：
//   * 定长/变长整数编解码（varint 与 LevelDB 兼容的 7-bit 格式）
//   * xxHash32 风格哈希（比 std::hash<std::string> 快一个数量级，且种子固定）
//   * CRC32C（SSE4.2 硬件指令 + 软件表回退，声明在此，实现在 wal.cpp）

#ifndef GO2CPP_STORAGE_FORMAT_HPP
#define GO2CPP_STORAGE_FORMAT_HPP

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "go2cpp/platform/compiler.hpp"  // GO2CPP_CC_* / INTRIN_HEADER / CPU_SUPPORTS

#if defined(__x86_64__) && (GO2CPP_CC_GCC || GO2CPP_CC_CLANG)
#include GO2CPP_INTRIN_HEADER  // SSE2/AVX2：短 key 比较（见 internal::CompareBytes）
#endif

namespace go2cpp {
namespace storage {
namespace internal {

// ---------------------------------------------------------------------------
// 定长小端编解码
// ---------------------------------------------------------------------------

inline void EncodeFixed32(void* dst, std::uint32_t v) {
  std::memcpy(dst, &v, sizeof(v));
}

inline void EncodeFixed64(void* dst, std::uint64_t v) {
  std::memcpy(dst, &v, sizeof(v));
}

inline std::uint32_t DecodeFixed32(const void* src) {
  std::uint32_t v;
  std::memcpy(&v, src, sizeof(v));
  return v;
}

inline std::uint64_t DecodeFixed64(const void* src) {
  std::uint64_t v;
  std::memcpy(&v, src, sizeof(v));
  return v;
}

// ---------------------------------------------------------------------------
// varint（与 LevelDB/protobuf 兼容）
// ---------------------------------------------------------------------------

inline char* EncodeVarint32(char* dst, std::uint32_t v) {
  while (v >= 0x80) {
    *dst++ = static_cast<char>(v | 0x80);
    v >>= 7;
  }
  *dst++ = static_cast<char>(v);
  return dst;
}

inline char* EncodeVarint64(char* dst, std::uint64_t v) {
  while (v >= 0x80) {
    *dst++ = static_cast<char>(v | 0x80);
    v >>= 7;
  }
  *dst++ = static_cast<char>(v);
  return dst;
}

// 解码失败（超出 5/10 字节）返回 nullptr。
inline const char* GetVarint32(const char* p, const char* limit,
                               std::uint32_t* value) {
  std::uint32_t result = 0;
  for (std::uint32_t shift = 0; shift <= 28 && p < limit; shift += 7) {
    const std::uint32_t byte = static_cast<unsigned char>(*p);
    ++p;
    if (byte & 0x80) {
      result |= (byte & 0x7f) << shift;
    } else {
      result |= byte << shift;
      *value = result;
      return p;
    }
  }
  return nullptr;
}

inline const char* GetVarint64(const char* p, const char* limit,
                               std::uint64_t* value) {
  std::uint64_t result = 0;
  for (std::uint32_t shift = 0; shift <= 63 && p < limit; shift += 7) {
    const std::uint64_t byte = static_cast<unsigned char>(*p);
    ++p;
    if (byte & 0x80) {
      result |= (byte & 0x7f) << shift;
    } else {
      result |= byte << shift;
      *value = result;
      return p;
    }
  }
  return nullptr;
}

inline std::size_t VarintLength(std::uint32_t v) {
  std::size_t n = 1;
  while (v >= 0x80) {
    v >>= 7;
    ++n;
  }
  return n;
}

inline std::size_t VarintLength(std::uint64_t v) {
  std::size_t n = 1;
  while (v >= 0x80) {
    v >>= 7;
    ++n;
  }
  return n;
}

// ---------------------------------------------------------------------------
// 哈希：xxHash32（32 位、无分支、4 路并行累加）
//
// 选它而不是 std::hash<string> 的原因：libstdc++ 的 std::hash 是逐字节
// MurmurHash2，短 key 上每字节一次乘加；xxHash 一次读 4 字节并 4 路并行，
// 16 字节 key 实测快 ~2.5x（见 docs/modules/storage-kv.md）。
// ---------------------------------------------------------------------------

inline std::uint32_t RotateBits32(std::uint32_t v, int shift) {
  return (v << shift) | (v >> (32 - shift));
}

inline std::uint32_t Read32LE(const std::uint8_t* p) {
  std::uint32_t v;
  std::memcpy(&v, p, sizeof(v));
  return v;
}

inline std::uint32_t Hash32(const char* data, std::size_t len,
                            std::uint32_t seed = 0xbc9f1d34u) {
  constexpr std::uint32_t kP1 = 0x9E3779B1u;
  constexpr std::uint32_t kP2 = 0x85EBCA77u;
  constexpr std::uint32_t kP3 = 0xC2B2AE3Du;
  constexpr std::uint32_t kP4 = 0x27D4EB2Fu;
  constexpr std::uint32_t kP5 = 0x165667B1u;

  const std::uint8_t* p = reinterpret_cast<const std::uint8_t*>(data);
  const std::uint8_t* const end = p + len;
  std::uint32_t h;

  if (len >= 16) {
    std::uint32_t v1 = seed + kP1 + kP2;
    std::uint32_t v2 = seed + kP2;
    std::uint32_t v3 = seed;
    std::uint32_t v4 = seed - kP1;
    const std::uint8_t* const limit = end - 16;
    do {
      v1 = RotateBits32(v1 + Read32LE(p) * kP2, 13) * kP1;
      p += 4;
      v2 = RotateBits32(v2 + Read32LE(p) * kP2, 13) * kP1;
      p += 4;
      v3 = RotateBits32(v3 + Read32LE(p) * kP2, 13) * kP1;
      p += 4;
      v4 = RotateBits32(v4 + Read32LE(p) * kP2, 13) * kP1;
      p += 4;
    } while (p <= limit);
    h = RotateBits32(v1, 1) + RotateBits32(v2, 7) + RotateBits32(v3, 12) +
        RotateBits32(v4, 18);
  } else {
    h = seed + kP5;
  }

  h += static_cast<std::uint32_t>(len);

  while (p + 4 <= end) {
    h = RotateBits32(h + Read32LE(p) * kP3, 17) * kP4;
    p += 4;
  }
  while (p < end) {
    h = RotateBits32(h + (*p) * kP5, 11) * kP1;
    ++p;
  }

  h ^= h >> 15;
  h *= kP2;
  h ^= h >> 13;
  h *= kP3;
  h ^= h >> 16;
  return h;
}

inline std::uint32_t Hash32(std::string_view s,
                            std::uint32_t seed = 0xbc9f1d34u) {
  return Hash32(s.data(), s.size(), seed);
}

// ---------------------------------------------------------------------------
// 短 key 比较：内联 SIMD，替代热路径上的 glibc memcmp
//
// ## 为什么需要
// 存储层 key 基本在 8~32B。glibc 在支持 AVX-512 的机器上把 memcmp 分发到
// `__memcmp_evex_movbe`：即使只比 20B 也要 bzhi 建掩码 + 两次 kmovd + 掩码
// 向量加载。perf 实测该符号占 Get 随机命中路径的 **29.4%**（单点最大热点），
// 而一次随机命中要比较 30+ 次（4KB 块内线性扫描 ~20 次 + 索引二分 ~16 次）。
//
// ## 实现分层（无 inline asm）
//   * x86-64：SSE2 16B 分块（SSE2 是 x86-64 ABI 基线，无需运行期探测），
//     块内首个不同字节用 `pcmpeqb + pmovmskb + ctz` 定位；
//   * 长度 >=32B：运行期 `GO2CPP_CPU_SUPPORTS("avx2")` 走 32B 分块，
//     否则回落 SSE2（20B 短 key 不进这个分支）；
//   * 尾部 <16B / 非 x86：8/4/2/1 字节大端 SWAR 标量回落。
//
// 语义与 memcmp(a, b, n) 完全一致：返回首个不同字节的差值符号；n 字节全等
// 返回 0。调用方负责保证 [a, a+n) / [b, b+n) 可读。
// ---------------------------------------------------------------------------

namespace keycmp_detail {

inline std::uint32_t Bswap32(std::uint32_t v) {
#if GO2CPP_CC_MSVC
  // 便携位运算：MSVC 的 _byteswap_* 声明在 <cstdlib>，此处不引入额外头。
  return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
         ((v & 0x00FF0000u) >> 8) | ((v & 0xFF000000u) >> 24);
#else
  return __builtin_bswap32(v);
#endif
}

inline std::uint64_t Bswap64(std::uint64_t v) {
#if GO2CPP_CC_MSVC
  return (static_cast<std::uint64_t>(Bswap32(static_cast<std::uint32_t>(v)))
          << 32) |
         Bswap32(static_cast<std::uint32_t>(v >> 32));
#else
  return __builtin_bswap64(v);
#endif
}

/// @brief 标量回落：定长字按大端解释后比较（等价于逐字节字典序）。
/// @param n [in] 待比较字节数；0 返回 0。只做等长前缀比较，长度差异由调用方处理。
inline int CompareScalar(const char* a, const char* b, std::size_t n) {
  while (n >= 8) {
    std::uint64_t x;
    std::uint64_t y;
    std::memcpy(&x, a, sizeof(x));
    std::memcpy(&y, b, sizeof(y));
    x = Bswap64(x);
    y = Bswap64(y);
    if (x != y) {
      return x < y ? -1 : 1;
    }
    a += 8;
    b += 8;
    n -= 8;
  }
  if (n >= 4) {
    std::uint32_t x;
    std::uint32_t y;
    std::memcpy(&x, a, sizeof(x));
    std::memcpy(&y, b, sizeof(y));
    x = Bswap32(x);
    y = Bswap32(y);
    if (x != y) {
      return x < y ? -1 : 1;
    }
    a += 4;
    b += 4;
    n -= 4;
  }
  if (n >= 2) {
    const unsigned short x =
        static_cast<unsigned short>((static_cast<unsigned char>(a[0]) << 8) |
                                    static_cast<unsigned char>(a[1]));
    const unsigned short y =
        static_cast<unsigned short>((static_cast<unsigned char>(b[0]) << 8) |
                                    static_cast<unsigned char>(b[1]));
    if (x != y) {
      return x < y ? -1 : 1;
    }
    a += 2;
    b += 2;
    n -= 2;
  }
  if (n != 0) {
    const unsigned char x = static_cast<unsigned char>(a[0]);
    const unsigned char y = static_cast<unsigned char>(b[0]);
    if (x != y) {
      return x < y ? -1 : 1;
    }
  }
  return 0;
}

#if defined(__x86_64__) && (GO2CPP_CC_GCC || GO2CPP_CC_CLANG)
#define GO2CPP_KEYCMP_X86_64 1

/// @brief SSE2 版本：16B 分块定位首个不同字节，尾部交给标量 SWAR。
inline int CompareSse2(const char* a, const char* b, std::size_t n) {
  while (n >= 16) {
    const __m128i va = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a));
    const __m128i vb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b));
    const unsigned eq =
        static_cast<unsigned>(_mm_movemask_epi8(_mm_cmpeq_epi8(va, vb)));
    if (eq != 0xFFFFu) {
      const unsigned idx = static_cast<unsigned>(__builtin_ctz((~eq) & 0xFFFFu));
      const unsigned char ca = static_cast<unsigned char>(a[idx]);
      const unsigned char cb = static_cast<unsigned char>(b[idx]);
      return ca < cb ? -1 : 1;
    }
    a += 16;
    b += 16;
    n -= 16;
  }
  return CompareScalar(a, b, n);
}

/// @brief AVX2 版本：32B 分块。仅当运行期探测到 AVX2 且 n>=32 时使用。
__attribute__((target("avx2"))) inline int CompareAvx2(const char* a,
                                                       const char* b,
                                                       std::size_t n) {
  while (n >= 32) {
    const __m256i va = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a));
    const __m256i vb = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b));
    const unsigned eq =
        static_cast<unsigned>(_mm256_movemask_epi8(_mm256_cmpeq_epi8(va, vb)));
    if (eq != 0xFFFFFFFFu) {
      const unsigned idx = static_cast<unsigned>(__builtin_ctz(~eq));
      const unsigned char ca = static_cast<unsigned char>(a[idx]);
      const unsigned char cb = static_cast<unsigned char>(b[idx]);
      return ca < cb ? -1 : 1;
    }
    a += 32;
    b += 32;
    n -= 32;
  }
  return CompareSse2(a, b, n);
}

/// @brief 运行期 CPU 能力：首次调用后为常量，热路径只多一次可预测的静态布尔
/// 加载。经 compiler.hpp 统一判定：MinGW 返回 0（走 SSE2 回退），GCC/Clang 走 libgcc。
inline bool CpuHasAvx2() {
  static const bool has = GO2CPP_CPU_SUPPORTS("avx2") != 0;
  return has;
}
#endif  // x86-64 + GCC/Clang

/// @brief 等长前缀比较（SIMD 分层）。n 为 0 时返回 0。
inline int ComparePrefix(const char* a, const char* b, std::size_t n) {
#if defined(GO2CPP_KEYCMP_X86_64)
  if (n >= 32) {
    return CpuHasAvx2() ? CompareAvx2(a, b, n) : CompareSse2(a, b, n);
  }
  return CompareSse2(a, b, n);
#else
  return CompareScalar(a, b, n);
#endif
}

}  // namespace keycmp_detail

/**
 * @brief 按字典序比较两个字节串的前 n 字节（等价 memcmp，内联 + SIMD）。
 *
 * @param a [in] 左操作数首地址；n>0 时不可为 nullptr
 * @param b [in] 右操作数首地址；n>0 时不可为 nullptr
 * @param n [in] 比较字节数；0 直接返回 0；调用方保证两侧各 n 字节可读
 *
 * @return
 * - <0 / 0 / >0：a 的前 n 字节字典序小于 / 等于 / 大于 b；
 * - 调用方只应检查符号，数值大小无额外语义。
 *
 * ## 定位
 * SSTable 索引二分与块内扫描、MemTable 槽位校验的唯一比较原语。
 * 错了会把「不存在的 key」判成命中并把别的 value 返回给用户——数据损坏级。
 */
inline int CompareBytes(const char* a, const char* b, std::size_t n) {
  return keycmp_detail::ComparePrefix(a, b, n);
}

/**
 * @brief 判断两段等长字节是否完全相同（等价 memcmp(a,b,n)==0，内联 + SIMD）。
 *
 * @param a [in] 首地址；n>0 时不可为 nullptr
 * @param b [in] 首地址；n>0 时不可为 nullptr
 * @param n [in] 字节数；调用方保证两侧各 n 字节可读
 * @return true 表示 n 字节全等。
 *
 * ## 定位
 * MemTable 开放寻址槽位的 key 校验；错了会把哈希冲突的别的 key 当成命中。
 */
inline bool EqualBytes(const char* a, const char* b, std::size_t n) {
#if defined(GO2CPP_KEYCMP_X86_64)
  while (n >= 16) {
    const __m128i va = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a));
    const __m128i vb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b));
    if (_mm_movemask_epi8(_mm_cmpeq_epi8(va, vb)) != 0xFFFF) {
      return false;
    }
    a += 16;
    b += 16;
    n -= 16;
  }
#endif
  return keycmp_detail::CompareScalar(a, b, n) == 0;
}

#undef GO2CPP_KEYCMP_X86_64

// ---------------------------------------------------------------------------
// CRC32C（Castagnoli）。实现见 wal.cpp：SSE4.2 指令 + 软件表回退。
// ---------------------------------------------------------------------------

std::uint32_t Crc32cExtend(std::uint32_t init, const char* data, std::size_t n);
std::uint32_t Crc32cValue(const char* data, std::size_t n);

// 存储到磁盘前做掩码，与 LevelDB 一致（避免 CRC 本身为 0 时的歧义）。
inline std::uint32_t Crc32cMask(std::uint32_t crc) {
  return ((crc >> 15) | (crc << 17)) + 0xa282ead8u;
}

// ---------------------------------------------------------------------------
// 条目类型：SSTable 里 value 为空与删除必须可区分。
// ---------------------------------------------------------------------------

enum class ValueType : std::uint8_t {
  kDeletion = 0,
  kValue = 1,
};

// 查找结果：区分「不存在」与「已删除」（tombstone）。
enum class Lookup {
  kNotFound = 0,
  kFound = 1,
  kDeleted = 2,
};

}  // namespace internal
}  // namespace storage
}  // namespace go2cpp

#endif  // GO2CPP_STORAGE_FORMAT_HPP
