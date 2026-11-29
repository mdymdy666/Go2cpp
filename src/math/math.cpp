/**
 * @file math.cpp
 * @brief `go2cpp/math/math.hpp` 中**保留 out-of-line** 的两段逻辑：`Modf`/`Frexp`。
 *
 * @details 实现策略（P2 性能修复后，详细取舍见头文件）：
 *   - 绝大多数函数（26 个 libm 转发 + `Max`/`Min`/`Abs`/`IsNaN`/`IsInf`/`Signbit`/
 *     `Copysign`/`NaN`/`Ldexp`）已移到 `include/go2cpp/math/math.hpp` 并标 `inline`：
 *     跨 `libgo2cpp_math.so` 的调用无法被应用侧内联（实测 Sqrt 1.3–1.4×、
 *     Max 1.7×），放进头文件后由调用方 TU 直接内联，消除 PLT/call 边界；
 *   - 本文件只保留 `Modf`/`Frexp` 两个**有独立逻辑**（含特殊值分支）的函数；
 *   - `Max`/`Min` 的 Go 判断顺序（先 ±Inf、再 NaN、最后 ±0）仍是语义的一部分，
 *     实现在头文件里逐行保留，不能简化成 `std::max`/`std::min`；
 *   - `Modf` 对 `±Inf` 返回 `±Inf, NaN`；`Frexp` 对 `±0`/`±Inf`/`NaN` 指数固定为 0。
 *
 *   语义对照来源：`third_party/go1.23.0.src.tar.gz` 内 `go/src/math/`（Go 1.23.0，
 *   BSD-3-Clause）。本文件为独立实现，未复制上游代码。
 *
 * @author Go2Cpp project
 * @date 2026-10-18
 *
 * ## 模块定位
 *
 * `go2cpp_math` library target 的实现单元，向上支撑 `include/go2cpp/math/math.hpp`
 * 声明的全部函数。没有运行时依赖：不碰 error、不碰调度器，纯 CPU 计算。
 *
 * ## 本文件定义什么
 *
 * - 匿名命名空间的 `QuietNaN()`：本文件两个函数共用的 NaN 来源；
 * - `Modf`/`Frexp`：**不能**直接转发 libm 的两个函数（特殊值语义与 Go 不同）。
 *
 * ## 阅读建议
 *
 * 直接看 `Modf`/`Frexp` 两段。其余函数都已内联进头文件，性能相关的基线与
 * 前后对比见 `tests/math/test_math.cpp` 的 `[math][bench2]` 段。
 *
 * ## 边界与陷阱
 *
 * - `QuietNaN()` 只保证「是 NaN」，不承诺 payload（Go 用 `0x7FF8000000000001`）；
 *   依赖 NaN 位模式做序列化/哈希的代码会与 Go 不一致。
 * - `Modf`/`Frexp` 仍是 `noexcept`：libm 不会抛异常，本文件也不引入异常路径。
 */

#include "go2cpp/math/math.hpp"

#include <cmath>
#include <limits>

// 批量 Max/Min 的向量内核（阶段④）：x86 上按 SSE2 基线编译，AVX2 用 target
// attribute 单独编译（运行期检测），其他平台走纯标量回退。
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define GO2CPP_MATH_HAS_SSE2 1
#endif
#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
#include <immintrin.h>
#define GO2CPP_MATH_HAS_AVX2 1
#endif

namespace go2cpp::math {

namespace {

/// 平台 quiet NaN。Go 使用 0x7FF8000000000001，这里只保证「是 NaN」而不承诺 payload。
double QuietNaN() noexcept {
    return std::numeric_limits<double>::quiet_NaN();
}

}  // namespace

/**
 * @brief 按 Go 的特殊值规则拆分整数/小数部分。
 *
 * ## 步骤
 * step1. `±Inf` 直接返回 `{f, NaN}` —— `std::modf` 给的是 `±0`，与 Go 文档冲突；
 * step2. `NaN` 直接返回 `{f, f}`，不依赖 libm 如何写 `*iptr`；
 * step3. 其余（含 `±0`、次正规数）交给 `std::modf`，其符号约定与 Go 一致。
 */
ModfResult Modf(double f) noexcept {
    // step1: Go 要求 Modf(±Inf) = ±Inf, NaN。
    if (std::isinf(f)) {
        return ModfResult{f, QuietNaN()};
    }
    // step2: Go 要求 Modf(NaN) = NaN, NaN；显式返回两份，避免依赖 libm 的 *iptr 赋值。
    if (std::isnan(f)) {
        return ModfResult{f, f};
    }
    // step3: ±0 显式返回 {f, f} 保留符号。不能交给 std::modf：-O3 会把
    //        它内联成常量折叠，对 -0 的 fractional 产出 +0（实测 GCC -O3
    //        丢符号位，与 Go 的 Modf(-0) = (-0, -0) 冲突）。
    if (f == 0.0) {
        return ModfResult{f, f};
    }
    // step4: 有限非零值委托 libm。
    double integral = 0.0;
    const double fractional = std::modf(f, &integral);
    return ModfResult{integral, fractional};
}

/**
 * @brief 按 Go 的特殊值规则拆出尾数与指数。
 *
 * ## 步骤
 * step1. `±0` 直接返回 `{f, 0}`：必须保留 `-0` 的符号位，不能让 `std::frexp` 处理；
 * step2. `±Inf` / `NaN` 返回 `{f, 0}`（Go 文档规定指数为 0）；
 * step3. 有限非零值委托 `std::frexp`，其归一化规则（含次正规数）与 Go 一致。
 */
FrexpResult Frexp(double f) noexcept {
    // step1: ±0 保留符号，指数 0。
    if (f == 0.0) {
        return FrexpResult{f, 0};
    }
    // step2: ±Inf / NaN 的指数固定为 0。
    if (std::isinf(f) || std::isnan(f)) {
        return FrexpResult{f, 0};
    }
    // step3: 有限非零值走 libm。
    int exp = 0;
    const double frac = std::frexp(f, &exp);
    return FrexpResult{frac, exp};
}

// ============================================================================
// 批量 Max/Min（阶段④，2026-11-29）：SSE2/AVX2 内核 + 标量回退
//
// 语义约束：必须与标量 `Max`/`Min` 逐位一致，尤其
//   - `Max(+Inf, NaN) = +Inf`（+Inf 优先于 NaN，所以 +Inf 掩码最后覆盖）；
//   - `Max(+0, -0) = +0` / `Min(-0, +0) = -0`（双零时取符号位 AND/OR）；
//   - NaN 返回 quiet NaN（payload 与标量相同的平台默认值）。
// `maxpd`/`vmaxpd` 对相等返回第二操作数、对 NaN 返回第二操作数，因此不能单独
// 使用：先用它们算常规值，再用三个掩码按上面顺序覆盖。
// ============================================================================

namespace {

#if defined(GO2CPP_MATH_HAS_SSE2)
/// SSE2 版 `Max` 内核（2 double），覆写顺序与标量 `Max` 相同。
inline __m128d MaxKernelSse2(__m128d x, __m128d y) noexcept {
    const __m128d pos_inf = _mm_set1_pd(std::numeric_limits<double>::infinity());
    const __m128d zero = _mm_setzero_pd();
    const __m128d both_zero = _mm_and_pd(_mm_cmpeq_pd(x, zero), _mm_cmpeq_pd(y, zero));
    const __m128d bits_and =
        _mm_castsi128_pd(_mm_and_si128(_mm_castpd_si128(x), _mm_castpd_si128(y)));
    __m128d r = _mm_max_pd(x, y);
    r = _mm_or_pd(_mm_and_pd(both_zero, bits_and), _mm_andnot_pd(both_zero, r));
    const __m128d nan_mask = _mm_or_pd(_mm_cmpunord_pd(x, x), _mm_cmpunord_pd(y, y));
    const __m128d qnan = _mm_set1_pd(std::numeric_limits<double>::quiet_NaN());
    r = _mm_or_pd(_mm_and_pd(nan_mask, qnan), _mm_andnot_pd(nan_mask, r));
    const __m128d pinf_mask =
        _mm_or_pd(_mm_cmpeq_pd(x, pos_inf), _mm_cmpeq_pd(y, pos_inf));
    r = _mm_or_pd(_mm_and_pd(pinf_mask, pos_inf), _mm_andnot_pd(pinf_mask, r));
    return r;
}

/// SSE2 版 `Min` 内核（2 double），覆写顺序与标量 `Min` 相同。
inline __m128d MinKernelSse2(__m128d x, __m128d y) noexcept {
    const __m128d neg_inf = _mm_set1_pd(-std::numeric_limits<double>::infinity());
    const __m128d zero = _mm_setzero_pd();
    const __m128d both_zero = _mm_and_pd(_mm_cmpeq_pd(x, zero), _mm_cmpeq_pd(y, zero));
    const __m128d bits_or =
        _mm_castsi128_pd(_mm_or_si128(_mm_castpd_si128(x), _mm_castpd_si128(y)));
    __m128d r = _mm_min_pd(x, y);
    r = _mm_or_pd(_mm_and_pd(both_zero, bits_or), _mm_andnot_pd(both_zero, r));
    const __m128d nan_mask = _mm_or_pd(_mm_cmpunord_pd(x, x), _mm_cmpunord_pd(y, y));
    const __m128d qnan = _mm_set1_pd(std::numeric_limits<double>::quiet_NaN());
    r = _mm_or_pd(_mm_and_pd(nan_mask, qnan), _mm_andnot_pd(nan_mask, r));
    const __m128d ninf_mask =
        _mm_or_pd(_mm_cmpeq_pd(x, neg_inf), _mm_cmpeq_pd(y, neg_inf));
    r = _mm_or_pd(_mm_and_pd(ninf_mask, neg_inf), _mm_andnot_pd(ninf_mask, r));
    return r;
}
#endif  // GO2CPP_MATH_HAS_SSE2

#if defined(GO2CPP_MATH_HAS_AVX2)
/// AVX2 版 `Max` 内核（4 double）。`target("avx2")` 只作用于本函数，不要求全项目 -mavx2。
__attribute__((target("avx2"))) inline __m256d MaxKernelAvx2(__m256d x, __m256d y) noexcept {
    const __m256d pos_inf = _mm256_set1_pd(std::numeric_limits<double>::infinity());
    const __m256d zero = _mm256_setzero_pd();
    const __m256d both_zero =
        _mm256_and_pd(_mm256_cmp_pd(x, zero, _CMP_EQ_OQ), _mm256_cmp_pd(y, zero, _CMP_EQ_OQ));
    const __m256d bits_and = _mm256_castsi256_pd(
        _mm256_and_si256(_mm256_castpd_si256(x), _mm256_castpd_si256(y)));
    __m256d r = _mm256_max_pd(x, y);
    r = _mm256_or_pd(_mm256_and_pd(both_zero, bits_and), _mm256_andnot_pd(both_zero, r));
    const __m256d nan_mask = _mm256_or_pd(_mm256_cmp_pd(x, x, _CMP_UNORD_Q),
                                          _mm256_cmp_pd(y, y, _CMP_UNORD_Q));
    const __m256d qnan = _mm256_set1_pd(std::numeric_limits<double>::quiet_NaN());
    r = _mm256_or_pd(_mm256_and_pd(nan_mask, qnan), _mm256_andnot_pd(nan_mask, r));
    const __m256d pinf_mask = _mm256_or_pd(_mm256_cmp_pd(x, pos_inf, _CMP_EQ_OQ),
                                           _mm256_cmp_pd(y, pos_inf, _CMP_EQ_OQ));
    r = _mm256_or_pd(_mm256_and_pd(pinf_mask, pos_inf), _mm256_andnot_pd(pinf_mask, r));
    return r;
}

/// AVX2 版 `Min` 内核（4 double）。
__attribute__((target("avx2"))) inline __m256d MinKernelAvx2(__m256d x, __m256d y) noexcept {
    const __m256d neg_inf = _mm256_set1_pd(-std::numeric_limits<double>::infinity());
    const __m256d zero = _mm256_setzero_pd();
    const __m256d both_zero =
        _mm256_and_pd(_mm256_cmp_pd(x, zero, _CMP_EQ_OQ), _mm256_cmp_pd(y, zero, _CMP_EQ_OQ));
    const __m256d bits_or = _mm256_castsi256_pd(
        _mm256_or_si256(_mm256_castpd_si256(x), _mm256_castpd_si256(y)));
    __m256d r = _mm256_min_pd(x, y);
    r = _mm256_or_pd(_mm256_and_pd(both_zero, bits_or), _mm256_andnot_pd(both_zero, r));
    const __m256d nan_mask = _mm256_or_pd(_mm256_cmp_pd(x, x, _CMP_UNORD_Q),
                                          _mm256_cmp_pd(y, y, _CMP_UNORD_Q));
    const __m256d qnan = _mm256_set1_pd(std::numeric_limits<double>::quiet_NaN());
    r = _mm256_or_pd(_mm256_and_pd(nan_mask, qnan), _mm256_andnot_pd(nan_mask, r));
    const __m256d ninf_mask = _mm256_or_pd(_mm256_cmp_pd(x, neg_inf, _CMP_EQ_OQ),
                                           _mm256_cmp_pd(y, neg_inf, _CMP_EQ_OQ));
    r = _mm256_or_pd(_mm256_and_pd(ninf_mask, neg_inf), _mm256_andnot_pd(ninf_mask, r));
    return r;
}

/// AVX2 遍历（调用前已确保 CPU 支持且 n ≥ 8），尾部交回标量。
__attribute__((target("avx2"))) void MaxArrayAvx2(const double* x, const double* y, double* out,
                                                  std::size_t n) noexcept {
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        _mm256_storeu_pd(out + i,
                         MaxKernelAvx2(_mm256_loadu_pd(x + i), _mm256_loadu_pd(y + i)));
    }
    for (; i < n; ++i) {
        out[i] = Max(x[i], y[i]);
    }
}

__attribute__((target("avx2"))) void MinArrayAvx2(const double* x, const double* y, double* out,
                                                  std::size_t n) noexcept {
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        _mm256_storeu_pd(out + i,
                         MinKernelAvx2(_mm256_loadu_pd(x + i), _mm256_loadu_pd(y + i)));
    }
    for (; i < n; ++i) {
        out[i] = Min(x[i], y[i]);
    }
}

/// AVX2 运行期检测（首调用初始化；GCC/Clang 的 CPU 模型内建）。
bool CpuHasAvx2() noexcept {
    static const bool has = __builtin_cpu_supports("avx2") != 0;
    return has;
}
#endif  // GO2CPP_MATH_HAS_AVX2

}  // namespace

void MaxArray(const double* x, const double* y, double* out, std::size_t n) noexcept {
    std::size_t i = 0;
#if defined(GO2CPP_MATH_HAS_AVX2)
    if (n >= 8 && CpuHasAvx2()) {
        MaxArrayAvx2(x, y, out, n);
        return;
    }
#endif
#if defined(GO2CPP_MATH_HAS_SSE2)
    for (; i + 2 <= n; i += 2) {
        _mm_storeu_pd(out + i,
                      MaxKernelSse2(_mm_loadu_pd(x + i), _mm_loadu_pd(y + i)));
    }
#endif
    for (; i < n; ++i) {
        out[i] = Max(x[i], y[i]);
    }
}

void MinArray(const double* x, const double* y, double* out, std::size_t n) noexcept {
    std::size_t i = 0;
#if defined(GO2CPP_MATH_HAS_AVX2)
    if (n >= 8 && CpuHasAvx2()) {
        MinArrayAvx2(x, y, out, n);
        return;
    }
#endif
#if defined(GO2CPP_MATH_HAS_SSE2)
    for (; i + 2 <= n; i += 2) {
        _mm_storeu_pd(out + i,
                      MinKernelSse2(_mm_loadu_pd(x + i), _mm_loadu_pd(y + i)));
    }
#endif
    for (; i < n; ++i) {
        out[i] = Min(x[i], y[i]);
    }
}

}  // namespace go2cpp::math
