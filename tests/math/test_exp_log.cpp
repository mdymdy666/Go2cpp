/**
 * @file test_exp_log.cpp
 * @brief fdlibm 移植版 `Exp`/`Log`（`src/math/exp_log.cpp`）的 ULP 对拍、特殊值
 *        矩阵与 5 轮中位基准。
 *
 * ## 为什么是独立可执行文件
 *
 * `tests/math/test_math.cpp` 已由 `cmake/Go2CppTests.cmake` 注册为
 * `go2cpp_math_test`；本任务的文件所有权只允许改 `src/math/`、
 * `include/go2cpp/math/`、`tests/math/` 三个目录（含子目录），不能改
 * `cmake/`，因此本文件
 * 不新增 CMake target，用下面的命令独立构建（`exp_log.cpp` 不带任何链接依赖，
 * 直接和测试一起编译即可）：
 *
 * ```bash
 * # Linux / MinGW-w64（在仓库根目录执行；-Werror 与库目标同档）
 * g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror \
 *     -I include tests/math/test_exp_log.cpp src/math/exp_log.cpp \
 *     -o .build-t4-exp-log/test_exp_log
 * # MinGW 的 exe 需要 D:\mingw64-13\mingw64\bin 在 PATH 里才能找到 libstdc++-6.dll
 *
 * # MSVC（x64 Native Tools Command Prompt，或先调用 vcvars64.bat）
 * cl /nologo /std:c++17 /O2 /W4 /EHsc /utf-8 /I include \
 *    tests\math\test_exp_log.cpp src\math\exp_log.cpp /Fe:test_exp_log.exe
 * ```
 *
 * ## 参考实现（oracle）的选择
 *
 * | 平台 | oracle | 理由 |
 * |---|---|---|
 * | Linux / MinGW-w64 x86-64 | `long double` 的 `expl`/`logl` 再舍入到 double | x87 80 位尾数比 double 多 11 位，参考值误差 ~2^-63，远小于 double 的半个 ULP；同平台 `std::exp` 也记录为第二参考 |
 * | MSVC / clang-cl | `std::exp`/`std::log`（UCRT） | MSVC 的 `long double == double`，UCRT 文档保证 ≤1 ULP，且此时被测实现就是 UCRT（本移植不参与路由） |
 *
 * 验收线：移植实现 vs oracle 的 **max_ulp ≤ 1**；1,000,000 个随机 double 覆盖
 * 常规区间、次正规输入/输出、溢出/下溢边界、|x|<2^-28 快路径与 log 的
 * `|f|<2^-20` 快路径。
 *
 * ## 基准
 *
 * 与 `test_math.cpp` 的 `[math][bench]` 使用同一输入域（exp ∈ [-5,5]、
 * log ∈ [1e-3,1e3]），每轮 2,000,000 次、5 轮取中位、打印轮间 CV。
 * MinGW 下 `std::exp`/`std::log` **就是移植前的 x87 实现**，所以同一份输出
 * 里同时有「移植前（ref）」与「移植后（ours）」；跨编译器的绝对 ns/op 由
 * MSVC 构建的同一测试给出，两者相除即「MinGW 相对 MSVC ≤2×」的验收数字。
 *
 * @author go2cpp contributors
 * @date 2026-11-22
 * @copyright MIT License
 */

#include "go2cpp/math/math.hpp"
#include "go2cpp/platform/compiler.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <limits>
#include <random>
#include <vector>

#include "test_math_env.hpp"

namespace {

namespace m = go2cpp::math;

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* what) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("[exp_log] FAILED: %s\n", what);
    }
}

/// `2^64-1`：ULP 距离的上界（表示 NaN/Inf 与有限值不同类）。
constexpr std::uint64_t kMaxUlp = std::numeric_limits<std::uint64_t>::max();

/// 把 double 的位模式映射成单调递增的整数，用于计算两个有限值之间的 ULP 距离。
std::uint64_t OrderedBits(double x) noexcept {
    const std::uint64_t bits = m::Float64bits(x);
    return (bits & 0x8000000000000000ULL) != 0U ? ~bits
                                                : (bits | 0x8000000000000000ULL);
}

/// 两个 double 之间的 ULP 距离；NaN/Inf 按「同类相等、异类无穷」处理。
std::uint64_t UlpDistance(double a, double b) noexcept {
    if (std::isnan(a) || std::isnan(b)) {
        return (std::isnan(a) && std::isnan(b)) ? 0U : kMaxUlp;
    }
    if (std::isinf(a) || std::isinf(b)) {
        return a == b ? 0U : kMaxUlp;
    }
    const std::uint64_t ka = OrderedBits(a);
    const std::uint64_t kb = OrderedBits(b);
    return ka > kb ? ka - kb : kb - ka;
}

/// 参考 e^x：非 MSVC 用 80 位 `expl` 再舍入到 double；MSVC 用 UCRT `std::exp`。
double ReferenceExp(double x) noexcept {
#if GO2CPP_CC_MSVC_SYNTAX
    return std::exp(x);
#else
    // x86-64 的 long double 是 80 位；::expl 来自 <math.h>（libstdc++ 不保证
    // 在 <cmath> 里提供 std::expl 的重载）。
    return static_cast<double>(::expl(x));
#endif
}

/// 参考 ln(x)：选择规则同 `ReferenceExp`。
double ReferenceLog(double x) noexcept {
#if GO2CPP_CC_MSVC_SYNTAX
    return std::log(x);
#else
    return static_cast<double>(::logl(x));
#endif
}

/// 记录 1M 对拍结果：样本数、最大 ULP、首个超限样本。
struct UlpResult final {
    std::uint64_t count = 0;
    std::uint64_t max_ulp = 0;
    double worst_input = 0.0;
    double worst_actual = 0.0;
    double worst_reference = 0.0;
};

void UpdateUlp(UlpResult& result, double input, double actual, double reference) noexcept {
    ++result.count;
    const std::uint64_t ulp = UlpDistance(actual, reference);
    if (ulp > result.max_ulp) {
        result.max_ulp = ulp;
        result.worst_input = input;
        result.worst_actual = actual;
        result.worst_reference = reference;
    }
}

void PrintUlp(const char* name, const UlpResult& result) {
    std::printf("[exp_log][ulp] %-3s n=%llu max_ulp=%llu", name,
                static_cast<unsigned long long>(result.count),
                static_cast<unsigned long long>(result.max_ulp));
    if (result.max_ulp > 1U) {
        std::printf(" worst_input=%.17g actual=%.17g ref=%.17g", result.worst_input,
                    result.worst_actual, result.worst_reference);
    }
    std::printf("\n");
}

// ---------------------------------------------------------------------------
// 随机输入生成
//
// 每个函数各 1,000,000 个样本，混合四种分布，保证覆盖：
// - 常规区间（主体）；
// - 溢出/下溢与次正规输出（exp 的大 |x|、log 的次正规输入）；
// - 参数归约的临界点（|x|≈0、ln2 的 0.5/1.5 倍、x≈1、√2 边界）；
// - 极值与均匀 double 位模式（log）。
// ---------------------------------------------------------------------------

/// 均匀分布 [low, high]。
void FillUniform(std::vector<double>& out, std::size_t count, double low, double high,
                 std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> dist(low, high);
    for (std::size_t i = 0; i < count; ++i) {
        out.push_back(dist(rng));
    }
}

/// 位模式均匀的正规/次正规 double（用于 log 的输入）。
void FillPositiveBits(std::vector<double>& out, std::size_t count, bool subnormal,
                      std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    for (std::size_t i = 0; i < count; ++i) {
            const std::uint64_t exponent =
            subnormal ? 0U : (rng() % 0x7FEULL) + 1ULL;  // 1..0x7FE：正规且非 Inf
        const std::uint64_t mantissa = rng() & 0x000FFFFFFFFFFFFFULL;
        out.push_back(m::Float64frombits((exponent << 52) | mantissa));
    }
}

std::vector<double> MakeExpInputs() {
    std::vector<double> values;
    values.reserve(1000000);
    FillUniform(values, 600000, -10.0, 10.0, 0xE7F0001ULL);
    FillUniform(values, 200000, -745.2, 710.0, 0xE7F0002ULL);   // 次正规输出/溢出/下溢
    FillUniform(values, 100000, -8.0e-9, 8.0e-9, 0xE7F0003ULL); // |x|<2^-28 快路径
    FillUniform(values, 100000, -1.0e-300, 1.0e-300, 0xE7F0004ULL);
    return values;
}

std::vector<double> MakeLogInputs() {
    std::vector<double> values;
    values.reserve(1000000);
    FillPositiveBits(values, 650000, false, 0xE7F0011ULL);  // 正规数（位模式均匀）
    FillPositiveBits(values, 100000, true, 0xE7F0012ULL);   // 次正规数
    FillUniform(values, 150000, 0.999, 1.001, 0xE7F0013ULL);  // f≈0 快路径
    FillUniform(values, 100000, 1.0e-300, 1.0e300, 0xE7F0014ULL);
    return values;
}

// ---------------------------------------------------------------------------
// 特殊值矩阵
// ---------------------------------------------------------------------------

void RunSpecialValues() {
    std::printf("[exp_log][specials] ±Inf / NaN / ±0 / 次正规 / 溢出下溢边界\n");
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const std::uint64_t pos_zero = 0U;

    // exp：Go math.Exp 的文档语义。
    Check(m::Float64bits(std::exp(0.0)) == 0x3FF0000000000000ULL, "std::exp(0)=1 sanity");
    Check(m::Exp(0.0) == 1.0, "Exp(+0) == 1");
    Check(m::Exp(-0.0) == 1.0 && !std::signbit(m::Exp(-0.0)), "Exp(-0) == +1");
    Check(m::Exp(inf) == inf, "Exp(+Inf) == +Inf");
    Check(m::Float64bits(m::Exp(-inf)) == pos_zero, "Exp(-Inf) == +0（位级）");
    Check(std::isnan(m::Exp(nan)), "Exp(NaN) is NaN");
    Check(m::Exp(1.0e-300) == 1.0, "Exp(1e-300) rounds to 1");
    Check(m::Exp(-1.0e-300) == 1.0, "Exp(-1e-300) rounds to 1");

    // exp：溢出/下溢阈值两侧（fdlibm 常量：709.782712893383973096 /
    // -745.133219101941108420）。阈值字面量 709.782712893384 恰好舍入到阈值
    // 本身（不是「大于」），所以溢出用 709.8 验证。
    Check(std::isinf(m::Exp(709.8)) && m::Exp(709.8) > 0.0,
          "Exp(709.8) == +Inf（溢出）");
    Check(std::isfinite(m::Exp(709.78271289338397)),
          "Exp(o_threshold) finite（阈值本身不溢出）");
    Check(std::isfinite(m::Exp(709.0)), "Exp(709) finite");
    Check(m::Exp(710.0) == inf, "Exp(710) == +Inf");
    Check(m::Float64bits(m::Exp(-746.0)) == pos_zero, "Exp(-746) == +0（下溢）");
    Check(std::isfinite(m::Exp(-708.0)) && m::Exp(-708.0) > 0.0, "Exp(-708) finite");
    const double subnormal = m::Exp(-745.0);
    Check(subnormal > 0.0 && subnormal < std::numeric_limits<double>::min(),
          "Exp(-745) is subnormal");
    Check(UlpDistance(subnormal, ReferenceExp(-745.0)) <= 1U, "Exp(-745) subnormal ulp<=1");

    // log：Go math.Log 的文档语义。
    Check(m::Log(1.0) == 0.0 && !std::signbit(m::Log(1.0)), "Log(1) == +0");
    Check(m::Log(0.0) == -inf, "Log(+0) == -Inf");
    Check(m::Log(-0.0) == -inf, "Log(-0) == -Inf");
    Check(std::isnan(m::Log(-1.0)), "Log(-1) is NaN");
    Check(std::isnan(m::Log(-inf)), "Log(-Inf) is NaN");
    Check(m::Log(inf) == inf, "Log(+Inf) == +Inf");
    Check(std::isnan(m::Log(nan)), "Log(NaN) is NaN");
    Check(m::Log(m::SmallestNonzeroFloat64) < -744.0 &&
              std::isfinite(m::Log(m::SmallestNonzeroFloat64)),
          "Log(denorm_min) finite ~ -744.44");
    Check(std::isfinite(m::Log(m::MaxFloat64)) && m::Log(m::MaxFloat64) > 709.0,
          "Log(MaxFloat64) ~ 709.78");
    Check(m::Log(2.0) == m::Ln2, "Log(2) == Ln2（bit exact）");
    Check(m::Log(m::E) > 0.999999999999999 && m::Log(m::E) < 1.000000000000001,
          "Log(E) ~ 1");
    // log 的归一化分支在 2^-0.5 / 2^0.5 附近切换，两侧都要正确。
    Check(UlpDistance(m::Log(0.7071067811865475), ReferenceLog(0.7071067811865475)) <= 1U,
          "Log(sqrt(2)/2) ulp<=1");
    Check(UlpDistance(m::Log(1.4142135623730951), ReferenceLog(1.4142135623730951)) <= 1U,
          "Log(sqrt(2)) ulp<=1");
    Check(UlpDistance(m::Log(0.9999999999999999), ReferenceLog(0.9999999999999999)) <= 1U,
          "Log(nextafter(1,0)) ulp<=1");
    Check(UlpDistance(m::Log(1.0000000000000002), ReferenceLog(1.0000000000000002)) <= 1U,
          "Log(nextafter(1,+inf)) ulp<=1");
    // -0 的位级输出也必须是 -Inf（不能丢符号）。
    Check(std::signbit(m::Log(-0.0)), "Log(-0) sign");
}

// ---------------------------------------------------------------------------
// 1M 随机对拍
// ---------------------------------------------------------------------------

void RunRandomUlp() {
    const std::vector<double> exp_inputs = MakeExpInputs();
    const std::vector<double> log_inputs = MakeLogInputs();

    UlpResult exp_port;
    UlpResult exp_vs_std;
    for (double x : exp_inputs) {
        const double actual = m::detail::FdlibmExp(x);
        UpdateUlp(exp_port, x, actual, ReferenceExp(x));
        UpdateUlp(exp_vs_std, x, actual, std::exp(x));
    }
    PrintUlp("exp", exp_port);
    std::printf("[exp_log][ulp] exp  vs std::exp（MinGW 上即移植前 x87 实现）max_ulp=%llu\n",
                static_cast<unsigned long long>(exp_vs_std.max_ulp));
    Check(exp_port.max_ulp <= 1U, "exp port vs oracle: max_ulp <= 1");

    UlpResult log_port;
    UlpResult log_vs_std;
    for (double x : log_inputs) {
        const double actual = m::detail::FdlibmLog(x);
        UpdateUlp(log_port, x, actual, ReferenceLog(x));
        UpdateUlp(log_vs_std, x, actual, std::log(x));
    }
    PrintUlp("log", log_port);
    std::printf("[exp_log][ulp] log  vs std::log（MinGW 上即移植前 x87 实现）max_ulp=%llu\n",
                static_cast<unsigned long long>(log_vs_std.max_ulp));
    Check(log_port.max_ulp <= 1U, "log port vs oracle: max_ulp <= 1");
}

// ---------------------------------------------------------------------------
// 路由检查：MinGW 的 m::Exp/m::Log 必须调用移植实现；其他平台保持 libm。
// ---------------------------------------------------------------------------

void RunRouting() {
#if GO2CPP_CC_MINGW
    std::printf("[exp_log][route] GO2CPP_CC_MINGW=1：m::Exp/m::Log -> fdlibm 移植\n");
    const double samples[] = {-5.0, -0.25, 0.0, 1.0, 3.5, 100.0};
    for (double x : samples) {
        Check(m::Float64bits(m::Exp(x)) == m::Float64bits(m::detail::FdlibmExp(x)),
              "MinGW Exp routes to FdlibmExp");
    }
    const double logs[] = {1.0e-300, 0.5, 1.0, 2.0, 1000.0};
    for (double x : logs) {
        Check(m::Float64bits(m::Log(x)) == m::Float64bits(m::detail::FdlibmLog(x)),
              "MinGW Log routes to FdlibmLog");
    }
#else
    std::printf("[exp_log][route] GO2CPP_CC_MINGW=0：m::Exp/m::Log 保持系统 libm\n");
    const double samples[] = {-5.0, -0.25, 0.0, 1.0, 3.5, 100.0};
    for (double x : samples) {
        Check(m::Float64bits(m::Exp(x)) == m::Float64bits(std::exp(x)),
              "non-MinGW Exp keeps std::exp");
    }
    const double logs[] = {1.0e-300, 0.5, 1.0, 2.0, 1000.0};
    for (double x : logs) {
        Check(m::Float64bits(m::Log(x)) == m::Float64bits(std::log(x)),
              "non-MinGW Log keeps std::log");
    }
#endif
}

// ---------------------------------------------------------------------------
// 基准：5 轮中位 + CV
// ---------------------------------------------------------------------------

/// 单调时钟秒数；Linux 用本线程 CPU 时间，避免并行构建的调度抖动（同
/// test_math.cpp 的 `NowSeconds`）。
double NowSeconds() noexcept {
#if defined(__linux__)
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
#else
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
#endif
}

struct BenchmarkSample final {
    double median_ns = 0.0;
    double cv_percent = 0.0;
};

/**
 * @brief 对一元可调用对象做 5 轮直接调用微基准。
 *
 * ## 步骤
 * step1. 每轮把 `iterations` 次调用拆成 4 条独立累加链（只靠输入数组的掩码取
 *        下标，循环内没有分支），避免单条 FP 加法链把函数延迟串行化；
 * step2. 每轮独立计时并换算成 ns/op；
 * step3. 5 轮排序取中位，另算均值与标准差得到 CV（判断测量是否可信）。
 */
template <typename Fn>
BenchmarkSample Benchmark5(const std::vector<double>& inputs, std::size_t iterations, Fn fn) {
    std::vector<double> samples;
    samples.reserve(5);
    volatile double sink = 0.0;
    const std::size_t mask = inputs.size() - 1;
    for (int round = 0; round < 5; ++round) {
        double acc0 = 0.0;
        double acc1 = 0.0;
        double acc2 = 0.0;
        double acc3 = 0.0;
        const double start = NowSeconds();
        for (std::size_t i = 0; i < iterations; i += 4) {
            const std::size_t index = i & mask;
            acc0 += fn(inputs[index]);
            acc1 += fn(inputs[(index + 1) & mask]);
            acc2 += fn(inputs[(index + 2) & mask]);
            acc3 += fn(inputs[(index + 3) & mask]);
        }
        const double stop = NowSeconds();
        sink = sink + acc0 + acc1 + acc2 + acc3;
        samples.push_back((stop - start) / static_cast<double>(iterations) * 1e9);
    }
    std::sort(samples.begin(), samples.end());
    BenchmarkSample result;
    result.median_ns = samples[samples.size() / 2];
    double mean = 0.0;
    for (double sample : samples) {
        mean += sample;
    }
    mean /= static_cast<double>(samples.size());
    double variance = 0.0;
    for (double sample : samples) {
        variance += (sample - mean) * (sample - mean);
    }
    variance /= static_cast<double>(samples.size());
    result.cv_percent = mean > 0.0 ? std::sqrt(variance) / mean * 100.0 : 100.0;
    return result;
}

double ReportPair(const char* name, const BenchmarkSample& ours, const BenchmarkSample& ref) {
    const double ratio = ref.median_ns > 0.0 ? ours.median_ns / ref.median_ns : 0.0;
    std::printf("[exp_log][bench] %-3s ours=%7.3f ns/op (CV %.1f%%)  ref=%7.3f ns/op "
                "(CV %.1f%%)  ratio=%.2fx\n",
                name, ours.median_ns, ours.cv_percent, ref.median_ns, ref.cv_percent, ratio);
    return ratio;
}

void RunBenchmarks() {
    constexpr std::size_t kInputs = 4096;
    constexpr std::size_t kIterations = 2000000;
    std::printf("[exp_log][bench] 5 轮中位，每轮 %zu 次；输入域 exp∈[-5,5]、log∈[1e-3,1e3]\n",
                kIterations);
    std::vector<double> exp_inputs;
    std::vector<double> log_inputs;
    std::mt19937_64 rng(0xC0FFEEULL);
    std::uniform_real_distribution<double> exp_dist(-5.0, 5.0);
    std::uniform_real_distribution<double> log_dist(1.0e-3, 1.0e3);
    for (std::size_t i = 0; i < kInputs; ++i) {
        exp_inputs.push_back(exp_dist(rng));
        log_inputs.push_back(log_dist(rng));
    }

    const BenchmarkSample exp_ours =
        Benchmark5(exp_inputs, kIterations, [](double x) { return m::Exp(x); });
    const BenchmarkSample exp_ref =
        Benchmark5(exp_inputs, kIterations, [](double x) { return std::exp(x); });
    const BenchmarkSample log_ours =
        Benchmark5(log_inputs, kIterations, [](double x) { return m::Log(x); });
    const BenchmarkSample log_ref =
        Benchmark5(log_inputs, kIterations, [](double x) { return std::log(x); });

    const double exp_ratio = ReportPair("exp", exp_ours, exp_ref);
    const double log_ratio = ReportPair("log", log_ours, log_ref);

    // 移植实现本身的绝对值（即使当前平台 m::Exp 未路由到它，也记录一份，供
    // 「MinGW 移植版 vs MSVC UCRT」的横向比较；MSVC 上 port 不参与生产路径）。
    const BenchmarkSample exp_port =
        Benchmark5(exp_inputs, kIterations, [](double x) { return m::detail::FdlibmExp(x); });
    const BenchmarkSample log_port =
        Benchmark5(log_inputs, kIterations, [](double x) { return m::detail::FdlibmLog(x); });
    ReportPair("exp*", exp_port, exp_ref);
    ReportPair("log*", log_port, log_ref);

    // 健全性门禁：移植版不能比同平台参考实现慢（MinGW 上 ref 就是移植前 x87）。
    Check(exp_ratio > 0.0 && exp_ratio <= 1.5, "bench exp ratio <= 1.5x");
    Check(log_ratio > 0.0 && log_ratio <= 1.5, "bench log ratio <= 1.5x");
    // 绝对性能记录：MSVC 构建同一测试的对应数字由验收脚本横向比较。
    std::printf("[exp_log][bench] compiler=%s exp_med=%.3f ns log_med=%.3f ns\n",
#if GO2CPP_CC_MSVC
                "MSVC",
#elif GO2CPP_CC_MINGW
                "MinGW",
#else
                "GCC",
#endif
                exp_ours.median_ns, log_ours.median_ns);
}

}  // namespace

int main() {
    std::printf("=== go2cpp::math Exp/Log fdlibm 移植测试 ===\n");
    go2cpp_math_test::PrintEnvironment("exp_log");
    RunSpecialValues();
    RunRandomUlp();
    RunRouting();
    RunBenchmarks();
    std::printf("\n[exp_log] checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
