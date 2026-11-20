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

}  // namespace go2cpp::math
