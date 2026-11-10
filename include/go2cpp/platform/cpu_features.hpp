/**
 * @file cpu_features.hpp
 * @brief x86 CPU 特性的运行期探测：GCC/Clang 内建与 MSVC CPUID 的统一入口。
 *
 * ## 为什么存在
 * `bento/net/crypto.cpp`（ChaCha20/Poly1305 的 AVX2/AVX-512 分派）与
 * `media/pixel.cpp`（BGRA↔I420 的 SSE2/SSSE3 分派）都需要在运行期问一句
 * "本机 CPU 支持某条指令集吗"。GCC/Clang 的答案是 `__builtin_cpu_supports`，
 * MSVC 没有这组内建——若在两个业务文件里各写一份 `#if defined(_MSC_VER)`，
 * 平台差异会散落多处，且 MSVC 侧很容易漏掉 OS 状态校验（见下）。
 *
 * 本头把两平台收敛到同一个 `CpuSupports(CpuFeature)`：
 * - **GCC/Clang（x86）**：`__builtin_cpu_supports`，首次调用前由本头内部执行一次
 *   `__builtin_cpu_init()`（共享库里首次调用可能早于构造器）；
 * - **MSVC（x86/x64）**：`__cpuidex` 读 CPUID，并用 `_xgetbv(0)` 校验操作系统
 *   是否启用了对应的 XSAVE 状态（AVX 需要 XCR0[2:1]=11，AVX-512 还需要
 *   XCR0[7:5]=111）。**只查 CPUID 不查 XCR0 是错的**：Hyper-V/旧内核可能屏蔽
 *   AVX 状态保存，此时执行 AVX 指令会 #UD；
 * - **其它平台（ARM 等）**：一律 false——本头只服务 x86 分派，不假装支持。
 *
 * ## 边界
 * - 只回答"能不能执行某条指令集"，不提供指令集之间的包含关系推断
 *   （调用方要自己按 AVX-512F/DQ/BW/VL 的组合判断，与本项目现有分派逻辑一致）；
 * - 返回值在进程生命周期内稳定，但本头**不缓存**——GCC 的 `__builtin_cpu_supports`
 *   本身就查静态表，MSVC 侧每次 CPUID 约几十周期；调用点都是"首次分派时算一次"，
 *   不需要额外缓存层；
 * - 本头不导出 `__builtin_*` 的任何包装名，业务文件只依赖 `CpuSupports`。
 *
 * ## 用法
 * ```cpp
 * if (go2cpp::platform::CpuSupports(go2cpp::platform::CpuFeature::kAvx2)) { ... }
 * ```
 */
#pragma once

#include <cstdint>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#endif

namespace go2cpp::platform {

/// @brief 本头能探测的 x86 指令集特性（只列项目实际分派用到的）。
enum class CpuFeature : std::uint8_t {
    kSsse3 = 0,   ///< SSSE3（`_mm_shuffle_epi8` 等）
    kAvx2,        ///< AVX2（256 位整数）
    kAvx512f,     ///< AVX-512 基础
    kAvx512dq,    ///< AVX-512 双字/四字
    kAvx512bw,    ///< AVX-512 字节/字
    kAvx512vl,    ///< AVX-512 向量长度扩展
    kAvx512ifma,  ///< AVX-512 IFMA（52 位整数乘加）
};

namespace detail {

#if (defined(__GNUC__) || defined(__clang__)) && \
    (defined(__x86_64__) || defined(__i386__))
/// @brief GCC/Clang 内建查询；`feature` 是编译期枚举，字符串必须字面量。
inline bool BuiltinCpuSupports(CpuFeature feature) noexcept {
    switch (feature) {
        case CpuFeature::kSsse3:
            return __builtin_cpu_supports("ssse3") != 0;
        case CpuFeature::kAvx2:
            return __builtin_cpu_supports("avx2") != 0;
        case CpuFeature::kAvx512f:
            return __builtin_cpu_supports("avx512f") != 0;
        case CpuFeature::kAvx512dq:
            return __builtin_cpu_supports("avx512dq") != 0;
        case CpuFeature::kAvx512bw:
            return __builtin_cpu_supports("avx512bw") != 0;
        case CpuFeature::kAvx512vl:
            return __builtin_cpu_supports("avx512vl") != 0;
        case CpuFeature::kAvx512ifma:
            return __builtin_cpu_supports("avx512ifma") != 0;
    }
    return false;
}
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
/// @brief MSVC：CPUID leaf 1/7 + XGETBV 校验。
inline bool MsvcCpuSupports(CpuFeature feature) noexcept {
    int max_leaf[4] = {0, 0, 0, 0};
    __cpuidex(max_leaf, 0, 0);
    if (max_leaf[0] < 1) {
        return false;
    }
    int leaf1[4] = {0, 0, 0, 0};
    __cpuidex(leaf1, 1, 0);
    if (feature == CpuFeature::kSsse3) {
        return (leaf1[2] & (1 << 9)) != 0;  // ECX bit 9
    }
    if (max_leaf[0] < 7) {
        return false;
    }
    // OSXSAVE（leaf1 ECX bit 27）：没有它就不能用 XGETBV，也不能保存 AVX 状态。
    if ((leaf1[2] & (1 << 27)) == 0) {
        return false;
    }
    const unsigned long long xcr0 = _xgetbv(0);
    int leaf7[4] = {0, 0, 0, 0};
    __cpuidex(leaf7, 7, 0);
    const unsigned ebx = static_cast<unsigned>(leaf7[1]);
    const bool avx_state = (xcr0 & 0x6ULL) == 0x6ULL;       // SSE + AVX
    const bool avx512_state = (xcr0 & 0xE6ULL) == 0xE6ULL;  // + opmask/ZMM
    switch (feature) {
        case CpuFeature::kAvx2:
            return avx_state && ((ebx >> 5) & 1U) != 0;
        case CpuFeature::kAvx512f:
            return avx512_state && ((ebx >> 16) & 1U) != 0;
        case CpuFeature::kAvx512dq:
            return avx512_state && ((ebx >> 17) & 1U) != 0;
        case CpuFeature::kAvx512bw:
            return avx512_state && ((ebx >> 30) & 1U) != 0;
        case CpuFeature::kAvx512vl:
            return avx512_state && ((ebx >> 31) & 1U) != 0;
        case CpuFeature::kAvx512ifma:
            return avx512_state && ((ebx >> 21) & 1U) != 0;
        default:
            return false;
    }
}
#endif

}  // namespace detail

/// @brief 查询本机 CPU 是否支持某个 x86 指令集特性。
/// @param feature [in] 待查询特性；调用方保证常量有效（枚举无非法值）。
/// @return true = 支持且 OS 已启用状态保存，可以调用对应指令集的内核；
///         false = 不支持/OS 未启用/非 x86 平台——调用方**必须**退回标量路径。
/// @note 线程安全（GCC 的初始化由函数内 static 保证只执行一次）。
inline bool CpuSupports(CpuFeature feature) noexcept {
#if (defined(__GNUC__) || defined(__clang__)) && \
    (defined(__x86_64__) || defined(__i386__))
    static const bool kInitialized = []() noexcept {
        __builtin_cpu_init();  // 共享库里首次调用可能早于构造器
        return true;
    }();
    (void)kInitialized;
    return detail::BuiltinCpuSupports(feature);
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    return detail::MsvcCpuSupports(feature);
#else
    (void)feature;
    return false;
#endif
}

/// @brief 一次性 CPU 特性初始化（幂等，可重复调用）。
/// @note GCC/Clang 需要 `__builtin_cpu_init()`（共享库里首次调用可能早于构造器）；
///       MSVC 的 CPUID 无需初始化，本函数为空操作。`CpuSupports()` 内部已保证
///       初始化，显式调用只是为了给「先初始化、后批量查询」的调用点一个入口。
inline void CpuInit() noexcept {
#if (defined(__GNUC__) || defined(__clang__)) && \
    (defined(__x86_64__) || defined(__i386__))
    __builtin_cpu_init();
#endif
}

/// @brief 本机是否支持 AVX2（= `CpuSupports(CpuFeature::kAvx2)`）。
/// @return true = 支持且 OS 已启用 AVX 状态保存；false = 不支持/非 x86。
inline bool CpuSupportsAvx2() noexcept { return CpuSupports(CpuFeature::kAvx2); }

}  // namespace go2cpp::platform
