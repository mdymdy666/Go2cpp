/**
 * @file exp_log.cpp
 * @brief fdlibm（Sun）`__ieee754_exp` / `__ieee754_log` 的纯 double 移植。
 *
 * ## 来源与许可
 *
 * 本文件的算法、常量与分支顺序全部来自 Sun Microsystems 的 fdlibm，经
 * FreeBSD `lib/msun/src/e_exp.c`、`lib/msun/src/e_log.c` 取用：
 * - <https://cgit.freebsd.org/src/plain/lib/msun/src/e_exp.c>
 * - <https://cgit.freebsd.org/src/plain/lib/msun/src/e_log.c>
 *
 * 上游版权声明（两份，按 fdlibm 要求原样保留）：
 * @verbatim
 * ====================================================
 * Copyright (C) 2004 by Sun Microsystems, Inc. All rights reserved.
 *
 * Permission to use, copy, modify, and distribute this
 * software is freely granted, provided that this notice
 * is preserved.
 * ====================================================
 *
 * ====================================================
 * Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.
 *
 * Developed at SunSoft, a Sun Microsystems, Inc. business.
 * Permission to use, copy, modify, and distribute this
 * software is freely granted, provided that this notice
 * is preserved.
 * ====================================================
 * @endverbatim
 *
 * ## 为什么移植（背景）
 *
 * MinGW-w64 的 `std::exp`/`std::log` 落在 libmingwex 的 x87 实现上
 * （`__expl_internal` / `fyl2x`，80 位扩展精度 + `fpclassify`/`matherr`）；
 * MSVC 的 UCRT 则是 SSE2 查表 + 多项式。同一台机器同一输入，MinGW 版的
 * `[math][bench]` exp/log 比 MSVC 慢 9.4×/6.9×（见
 * `docs/reports/t3/TODO-INDUSTRIAL.md` 大任务 4 与
 * `docs/reports/t3/task4-phase3-report.md`）。本文件把工业库的纯 double
 * 实现搬进来，仅让 **MinGW** 的 `go2cpp::math::Exp`/`Log` 路由到它
 * （见 `math.hpp`）；MSVC 继续用 UCRT，**不降低 MSVC 性能**。
 *
 * ## 修改点（相对上游，逐条可审计）
 *
 * 1. C → C++：`GET_HIGH_WORD`/`SET_HIGH_WORD`/`INSERT_WORDS` 等宏换成
 *    项目统一的 `Float64bits`/`Float64frombits`（`std::memcpy` 位转换，
 *    避免 union / reinterpret_cast 的严格别名问题）；`u_int32_t` →
 *    `std::uint32_t`/`std::int32_t`。
 * 2. 溢出/下溢直接返回 `±Inf`/`+0` 常量，不再用 `huge*huge` /
 *    `twom1000*twom1000` 触发 IEEE 异常与 errno —— Go math 只约定返回值，
 *    不约定 errno/fenv（`math.Exp` 溢出就是 `+Inf`，下溢就是 `0`）。
 * 3. `log(±0) = -Inf`、`log(x<0) = NaN` 用显式常量返回；上游用
 *    `-two54/vzero`、`(x-x)/zero` 依赖 0/0 产生 NaN，在编译器常量折叠或
 *    非默认浮点环境下不够稳。
 * 4. 函数改名 `FdlibmExp`/`FdlibmLog` 并放进 `go2cpp::math::detail`，避免
 *    与 `<cmath>` 的 `exp`/`log` 符号冲突，也表明「这不是 libm 的转发」。
 * 5. 共享库目标 `go2cpp_math` 只列了 `src/math/math.cpp`，而
 *    `cmake/Go2CppModules.cmake` 不在本任务文件所有权内（只允许改
 *    `src/math/` 目录（含子目录））。因此 `src/math/math.cpp` 以
 *    `#include "exp_log.cpp"` 把本文件编入同一 TU；文件顶部的
 *    `GO2CPP_MATH_EXP_LOG_CPP_INCLUDED` 守卫同时允许本文件被单独编译
 *    （例如测试脚本直接 `g++ test_exp_log.cpp src/math/exp_log.cpp`）。
 * 6. 算法本体（参数归约、Remez 多项式、缩放、特殊值分支）与上游逐行一致，
 *    这是 ≤1 ULP 精度的来源；只做上述语义等价改写。
 *
 * ## 精度与平台假设
 *
 * - fdlibm 自带的误差分析：exp / log 的最大误差均 < 1 ULP；
 * - 本文件在 x86-64 上按 SSE2 双精度编译（GCC/MinGW 与 MSVC 均如此），
 *   没有 x87 80 位中间结果，因此不存在「扩展精度导致双重舍入」的问题。
 *   若将来支持 32 位 x87 目标，需要重新做 ULP 验收。
 *
 * @author go2cpp contributors（移植）
 * @date 2026-11-22
 * @copyright 上游 fdlibm：Sun Microsystems（freely redistributable，声明保留）；
 *            本文件新增的适配代码：MIT License。
 */

#ifndef GO2CPP_MATH_EXP_LOG_CPP_INCLUDED
#define GO2CPP_MATH_EXP_LOG_CPP_INCLUDED

#include "go2cpp/math/math.hpp"

#include <cstdint>
#include <limits>

namespace go2cpp::math {
namespace detail {

namespace {

/// 双精度 `ln2` 的高位部分（低 21 位为 0，`k*ln2_hi` 对 |k|<2^21 精确）。
constexpr double kLn2Hi = 6.93147180369123816490e-01;  /* 0x3fe62e42, 0xfee00000 */
/// `ln2 - kLn2Hi` 的补偿项。
constexpr double kLn2Lo = 1.90821492927058770002e-10;  /* 0x3dea39ef, 0x35793c76 */

// ---- fdlibm e_exp.c 的常量 -------------------------------------------------
/// exp 溢出阈值：x > 709.78271289338397 时结果必为 +Inf。
constexpr double kExpOverflowThreshold = 7.09782712893383973096e+02;
/// exp 下溢阈值：x < -745.13321910194111 时结果必为 +0。
constexpr double kExpUnderflowThreshold = -7.45133219101941108420e+02;
/// 1/ln2。
constexpr double kInvLn2 = 1.44269504088896338700e+00;  /* 0x3ff71547, 0x652b82fe */
/// exp 归约区间的 halF[0]/halF[1]（+0.5 / -0.5）。
constexpr double kHalf[2] = {0.5, -0.5};
/// exp 的 ln2 拆分（按符号索引）。
constexpr double kExpLn2Hi[2] = {kLn2Hi, -kLn2Hi};
constexpr double kExpLn2Lo[2] = {kLn2Lo, -kLn2Lo};
/// exp 有理逼近 R(z) 的 Remez 系数 P1..P5（z = r^2）。
constexpr double kP1 = 1.66666666666666019037e-01;   /* 0x3FC55555, 0x5555553E */
constexpr double kP2 = -2.77777777770155933842e-03;  /* 0xBF66C16C, 0x16BEBD93 */
constexpr double kP3 = 6.61375632143793436117e-05;   /* 0x3F11566A, 0xAF25DE2C */
constexpr double kP4 = -1.65339022054652515390e-06;  /* 0xBEBBBD41, 0xC5D26BF1 */
constexpr double kP5 = 4.13813679705723846039e-08;   /* 0x3E663769, 0x72BEA4D0 */
/// 2^-1000，供 k < -1021 的两段缩放使用。
constexpr double kTwoMinus1000 = 9.33263618503218878990e-302;

// ---- fdlibm e_log.c 的常量 -------------------------------------------------
/// 把次正规数放大到正规区间的因子 2^54。
constexpr double kTwo54 = 1.80143985094819840000e+16;  /* 0x43500000, 0x00000000 */
/// log(1+f) 的 Remez 系数 Lg1..Lg7（f 为归约后的尾数偏移）。
constexpr double kLg1 = 6.666666666666735130e-01;  /* 0x3FE55555, 0x55555593 */
constexpr double kLg2 = 3.999999999940941908e-01;  /* 0x3FD99999, 0x9997FA04 */
constexpr double kLg3 = 2.857142874366239149e-01;  /* 0x3FD24924, 0x94229359 */
constexpr double kLg4 = 2.222219843214978396e-01;  /* 0x3FCC71C5, 0x1D8E78AF */
constexpr double kLg5 = 1.818357216161805012e-01;  /* 0x3FC74664, 0x96CB03DE */
constexpr double kLg6 = 1.531383769920937332e-01;  /* 0x3FC39A09, 0xD078C69F */
constexpr double kLg7 = 1.479819860511658591e-01;  /* 0x3FC2F112, 0xDF3E5244 */

/// 构造 2^k（|k| 在 double 正规指数范围内；k 非法时由调用方先行处理）。
inline double Pow2(int k) noexcept {
    // 上游 INSERT_WORDS(twopk, (0x3ff+k)<<20, 0)：等价于把指数域写进高 32 位。
    return Float64frombits(static_cast<std::uint64_t>(0x3ff + k) << 52);
}

}  // namespace

/**
 * @brief fdlibm `__ieee754_exp`：返回 e^x（纯 double，不依赖 libm）。
 *
 * @details 步骤与上游一致：
 *  1. **特殊值/大参数**：NaN 原样传播；`exp(+Inf)=+Inf`、`exp(-Inf)=+0`；
 *     `x > 709.7827...` 返回 `+Inf`，`x < -745.1332...` 返回 `+0`。
 *  2. **参数归约**：把 x 拆成 `k*ln2 + r`，`|r| <= 0.5*ln2`。|x| 在
 *     `(0.5*ln2, 1.5*ln2)` 时用 `ln2` 的 hi/lo 拆分直接构造，避免一次乘法的
 *     舍入；否则 `k = round(x/ln2)`（用 `+0.5/-0.5` 实现四舍五入）。
 *  3. **有理逼近**：`exp(r) = 1 + r + r*R1(r)/(2-R1(r))`，R1 为 5 次多项式；
 *     上游注释给出多项式误差 <= 2^-59，最终误差 < 1 ULP。
 *  4. **缩放**：`exp(x) = 2^k * exp(r)`；k < -1021 时拆成 `2^(k+1000) * 2^-1000`
 *     两段，避免中间指数越界（下溢到次正规数仍保持 < 1 ULP）。
 *
 * @param x 自变量（任意 double，含 NaN/±Inf/±0/次正规数）。
 * @return e^x；溢出 `+Inf`，下溢 `+0`，NaN 输入返回 NaN。
 * @note 与上游的差异：溢出/下溢返回常量而非用 `huge*huge` 触发 IEEE 异常，
 *       因为 Go `math.Exp` 的契约只约定返回值。
 */
double FdlibmExp(double x) noexcept {
    std::uint64_t bits = Float64bits(x);
    std::uint32_t hx = static_cast<std::uint32_t>(bits >> 32);
    std::uint32_t lx = static_cast<std::uint32_t>(bits);
    const int xsb = static_cast<int>(hx >> 31);  // 符号位：0 = 正，1 = 负
    hx &= 0x7fffffffU;                           // |x| 的高 32 位

    // step1: 非有限参数与溢出/下溢（|x| >= 709.78...）。
    if (hx >= 0x40862E42U) {
        if (hx >= 0x7ff00000U) {
            // 高 20 位尾数或低 32 位非零 => NaN；否则是 ±Inf。
            if (((hx & 0xfffffU) | lx) != 0U) {
                return x + x;  // NaN：保留 payload，quiet 化
            }
            return xsb == 0 ? x : 0.0;  // exp(+Inf)=+Inf, exp(-Inf)=+0
        }
        if (x > kExpOverflowThreshold) {
            return std::numeric_limits<double>::infinity();
        }
        if (x < kExpUnderflowThreshold) {
            return 0.0;
        }
    }

    // step2: 参数归约 x = k*ln2 + r。
    double hi = 0.0;
    double lo = 0.0;
    int k = 0;
    if (hx > 0x3fd62e42U) {          // |x| > 0.5*ln2
        if (hx < 0x3FF0A2B2U) {      // |x| < 1.5*ln2：直接构造 k=±1 的归约
            hi = x - kExpLn2Hi[xsb];
            lo = kExpLn2Lo[xsb];
            k = 1 - xsb - xsb;
        } else {
            k = static_cast<int>(kInvLn2 * x + kHalf[xsb]);
            const double t = static_cast<double>(k);
            hi = x - t * kExpLn2Hi[0];  // t*ln2_hi 在此精确
            lo = t * kExpLn2Lo[0];
        }
        x = hi - lo;
    } else if (hx < 0x3e300000U) {   // |x| < 2^-28：exp(x) = 1 + x（舍入后）
        return 1.0 + x;
    }

    // step3: exp(r) 的有理逼近。twopk = 2^k。
    const double t = x * x;
    const double twopk = Pow2(k >= -1021 ? k : k + 1000);
    const double c = x - t * (kP1 + t * (kP2 + t * (kP3 + t * (kP4 + t * kP5))));
    if (k == 0) {
        return 1.0 - ((x * c) / (c - 2.0) - x);
    }
    const double y = 1.0 - ((lo - (x * c) / (2.0 - c)) - hi);
    // step4: 缩放回 2^k。k == 1024 时 2^k 本身溢出，先乘 2 再乘 2^1023。
    if (k >= -1021) {
        if (k == 1024) {
            return y * 2.0 * 0x1p1023;
        }
        return y * twopk;
    }
    return y * twopk * kTwoMinus1000;
}

/**
 * @brief fdlibm `__ieee754_log`：返回 ln(x)（纯 double，不依赖 libm）。
 *
 * @details 步骤与上游一致：
 *  1. **特殊值**：`ln(±0) = -Inf`、`ln(x<0) = NaN`、`ln(+Inf) = +Inf`、
 *     `ln(NaN) = NaN`；次正规数先乘 2^54 放大到正规区间（k 记 -54）。
 *  2. **参数归约**：把 x 写成 `2^k * (1+f)`，其中 `sqrt(2)/2 < 1+f < sqrt(2)`；
 *     若尾数在 `[sqrt(2)-1, ...)` 一侧则先除以 2（尾数归一化），k 相应 +1。
 *  3. **逼近**：`s = f/(2+f)`，`log(1+f) = f - s*(f-R)`（或高精度分支
 *     `f - (hfsq - s*(hfsq+R))`），R 为 s^2 的 7 次多项式；上游误差 < 1 ULP。
 *  4. **还原**：`ln(x) = k*ln2_hi + (f - (...))`，ln2 拆成 hi/lo 保证大 k 时
 *     不丢有效位。
 *
 * @param x 自变量（任意 double）。
 * @return ln(x)；x=±0 返回 `-Inf`，x<0 或 -Inf 返回 NaN，+Inf 返回 +Inf。
 * @note 与上游的差异：负参数/±0 用显式 `-Inf`/NaN 常量返回，不依赖
 *       `0/0` 或除以 `volatile` 零产生 NaN（见文件头修改点 3）。
 */
double FdlibmLog(double x) noexcept {
    std::uint64_t bits = Float64bits(x);
    std::int32_t hx = static_cast<std::int32_t>(bits >> 32);
    std::uint32_t lx = static_cast<std::uint32_t>(bits);
    int k = 0;

    // step1: 次正规数、±0、负参数。
    if (hx < 0x00100000) {  // x < 2^-1022（含全部负数与 ±0）
        if (((static_cast<std::uint32_t>(hx) & 0x7fffffffU) | lx) == 0U) {
            return -std::numeric_limits<double>::infinity();  // log(±0)
        }
        if (hx < 0) {
            return std::numeric_limits<double>::quiet_NaN();  // log(x<0)，含 -Inf
        }
        k -= 54;
        x *= kTwo54;  // 次正规数放大到正规区间
        // 注意：必须同时刷新 hx 与 lx。fdlibm 的 SET_HIGH_WORD 只改高 32 位、
        // 低 32 位沿用缩放后的 x；若继续用缩放前的 lx 重新拼 x，尾数会错位
        // （实测次正规输入 1.4e-309 的 log 误差达 1e-6）。
        const std::uint64_t scaled = Float64bits(x);
        hx = static_cast<std::int32_t>(scaled >> 32);
        lx = static_cast<std::uint32_t>(scaled);
    }
    if (hx >= 0x7ff00000) {
        return x + x;  // +Inf 或 NaN（负 Inf 已在上面返回 NaN）
    }

    // step2: 拆分 x = 2^k * (1+f)。
    k += static_cast<int>(hx >> 20) - 1023;
    hx &= 0x000fffff;  // 去掉符号/指数，只留尾数
    // i 为 0x100000 时说明 1+f 落在 [sqrt(2)/2, 1) 一侧，需要把 x 翻倍归一化。
    const std::int32_t i = (hx + 0x95f64) & 0x100000;
    x = Float64frombits((static_cast<std::uint64_t>(hx | (i ^ 0x3ff00000)) << 32) |
                        lx);
    k += static_cast<int>(i >> 20);
    const double f = x - 1.0;

    // step3a: |f| < 2^-20 的快路径：log(1+f) = f - f^2*(1/2 - f/3)。
    if ((0x000fffff & (2 + hx)) < 3) {
        if (f == 0.0) {
            if (k == 0) {
                return 0.0;
            }
            const double dk = static_cast<double>(k);
            return dk * kLn2Hi + dk * kLn2Lo;
        }
        const double r = f * f * (0.5 - 0.33333333333333333 * f);
        if (k == 0) {
            return f - r;
        }
        const double dk = static_cast<double>(k);
        return dk * kLn2Hi - ((r - dk * kLn2Lo) - f);
    }

    // step3b: 一般路径：s = f/(2+f)，R 为 s^2 的 7 次多项式。
    const double s = f / (2.0 + f);
    const double dk = static_cast<double>(k);
    const double z = s * s;
    const double w = z * z;
    const std::int32_t i2 = hx - 0x6147a;
    const std::int32_t j = 0x6b851 - hx;
    const double t1 = w * (kLg2 + w * (kLg4 + w * kLg6));
    const double t2 = z * (kLg1 + w * (kLg3 + w * (kLg5 + w * kLg7)));
    const std::int32_t sel = i2 | j;
    const double r = t2 + t1;
    if (sel > 0) {
        const double hfsq = 0.5 * f * f;
        if (k == 0) {
            return f - (hfsq - s * (hfsq + r));
        }
        return dk * kLn2Hi - ((hfsq - (s * (hfsq + r) + dk * kLn2Lo)) - f);
    }
    if (k == 0) {
        return f - s * (f - r);
    }
    return dk * kLn2Hi - ((s * (f - r) - dk * kLn2Lo) - f);
}

}  // namespace detail
}  // namespace go2cpp::math

#endif  // GO2CPP_MATH_EXP_LOG_CPP_INCLUDED
