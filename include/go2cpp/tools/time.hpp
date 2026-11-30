/**
 * @file time.hpp
 * @brief Go `time` 包核心子集的 C++ 对应实现（语义对齐）。
 *
 * @details 复用优先的结论：C++ 侧有 `std::chrono`，但语义与 Go 的 `time` 不匹配：
 *   - Go 的 `Duration` 是**强类型 int64 纳秒**且带 `String()` 的特定格式（`1h2m3.5s` / `1.5ms` / `300ns`）；
 *   - Go 的 `Time` 带**单调时钟**读数（`monotonic` 字段），`Sub` 优先用单调读数；
 *   - `time.Sleep` 挂起的是 **goroutine**，不是线程。
 *   因此本模块自研，但**复用项目已有的两个能力**：
 *   ① 时钟用 `std::chrono`（`system_clock` 取墙钟 + `steady_clock` 取单调读数）；
 *   ② `Sleep` **直接调用 `::nanosleep`** —— 项目的 Hook 已拦截 `sleep`/`usleep`/`nanosleep`
 *      （见 `src/network/hook.cpp` 的 `cooperative_sleep_for`：临时 `eventfd` + `manager->WaitFor`），
 *      在 Fiber 上下文中会变成**协作式等待**，不会占住 M。这与 Go「挂起当前 goroutine」的语义一致。
 *
 *   语义对照来源：本机 `third_party/go1.23.0.src.tar.gz` 内的 `go/src/time/`（Go 1.23.0，BSD-3-Clause），
 *   **独立实现**。`Duration.String()` 的格式算法逐分支对照了上游 `time.go` 的 `Duration.format`
 *   （`u < Second` 时按 ns/µs/ms 选单位与精度 `prec = 0/3/6`，`u == 0` → `"0s"`；
 *   否则秒带 9 位小数并去掉尾随零，再补 `m`/`h`）。
 *
 * @note **边界**（相对 Go 的 `time`）：
 *       - `Sleep` 在**非 Hook / 非 Fiber** 上下文中会退化为真实线程睡眠（Go 不会）；
 *       - `Time.String()` 采用简化的 `"YYYY-MM-DD HH:MM:SS[.fffffffff] +0000"` 形式，
 *         **不实现** Go 的布局串（`2006-01-02 15:04:05`）、时区名（MST）与 RFC3339 家族；
 *       - `After`/`Tick`/`Ticker`/`Timer`（需要与 `Channel<Time>` 和 `core::TimerService` 对接）
 *         本轮未实现，见文件末尾的待办说明；
 *       - 未实现 `Parse`/`Format`/`LoadLocation`/`Duration.Parse`。
 *
 * ## 模块定位
 *
 * `tools` 的时间语义层：提供 Go 风格的 `Duration`/`Time`/`Sleep`，供业务代码
 * 与需要「同机单调计时 + 墙钟显示」的模块使用。下游只依赖 C++ 标准库与
 * 项目 Hook 对 `nanosleep` 的拦截。
 *
 * ## 本文件定义什么
 *
 * - `Duration`：强类型 int64 纳秒 + Go 格式的 `String()`；
 * - `Time`：墙钟 + 单调读数的双时间戳，`Sub`/`Before`/`After` 优先单调；
 * - 单位常量 `Nanosecond` ~ `Hour`；
 * - `Since`/`Until`/`Sleep`。
 *
 * ## 阅读建议
 *
 * 先读 `Duration::String` 的 4 个步骤（Go 的格式算法），再看 `Time` 的
 * 双时间戳不变量，最后看 `Sleep` 依赖 Hook 的协作式语义。
 *
 * ## 边界与陷阱
 *
 * `Sleep` 在非 Hook/非 Fiber 上下文会真的睡线程；`Time::String()` 是简化
 * 形式、不实现 Go 布局串；`Equal` 只用墙钟，`Sub`/`Before`/`After` 优先
 * 单调读数。
 */

#pragma once

#include <cerrno>
#include "go2cpp/platform/steady_clock.hpp"  // SleepNanos（Windows 路径）
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <limits>
#include <string>

namespace go2cpp::time {

namespace detail {

/**
 * @brief 把 UTC 秒数可重入地拆成 `std::tm`。
 *
 * POSIX 用 `gmtime_r`；Windows CRT 只提供 `gmtime_s`，其参数顺序是
 * `(输出, 输入)`（MS 语义），与 C11 Annex K 的 `(输入, 输出)` 相反，
 * 因此两个平台必须分开写。失败时返回全零 `std::tm`（调用方按 1900/1/1 渲染）。
 */
inline std::tm GmtimeUtc(std::time_t seconds) noexcept {
    std::tm out{};
#if defined(_WIN32)
    if (gmtime_s(&out, &seconds) != 0) out = std::tm{};
#else
    gmtime_r(&seconds, &out);
#endif
    return out;
}

}  // namespace detail

// ============================================================================
// Duration（对应 time.Duration：int64 纳秒）
// ============================================================================

/**
 * @brief 对应 `time.Duration`。
 * @details 单位与 Go 一致：底层是 **int64 纳秒**；`String()` 输出 Go 的紧凑形式。
 *
 * ## 定位
 * `time` 模块的时长类型：运算、单位换算与格式化；被 `Time::Add/Sub`、
 * `Sleep` 及业务超时参数使用。
 *
 * ## 不变量
 * - `m_nanoseconds` 是唯一状态，所有运算返回新值、不修改自身；
 * - 单位换算按整数除法向零截断（与 Go 一致）；
 * - `Truncate`/`Round` 的 `unit <= 0` 时原样返回（与 Go 1.20+ 一致）。
 */
class Duration final {
public:
    constexpr Duration() noexcept = default;

    /// 从纳秒构造（对应 Go 的 `time.Duration(n)` 转换）。
    static constexpr Duration FromNanoseconds(std::int64_t nanoseconds) noexcept {
        return Duration(nanoseconds);
    }

    /// 从秒构造（浮点，对应 `time.Duration(seconds * float64(time.Second))`）。
    /**
     * @brief 把浮点秒转换为 int64 纳秒；超范围输入按边界饱和，**不产生 UB**。
     *
     * 直接 `static_cast<std::int64_t>(seconds * 1e9)` 在结果超出 int64 时是
     * 未定义行为（UBSan `float-cast-overflow`），故先判边界：
     * - `+inf` / 超过 `INT64_MAX` -> `INT64_MAX`；
     * - `-inf` / 低于 `INT64_MIN` -> `INT64_MIN`；
     * - `NaN` -> `0`（Go 对 NaN 转换结果为实现定义，这里选确定性值并写进测试）。
     */
    static constexpr Duration FromSeconds(double seconds) noexcept {
        const double nanoseconds = seconds * 1e9;
        // INT64_MAX 无法用 double 精确表示；最近的 double 是 2^63，故用 >= 判上界。
        constexpr double kMax = 9223372036854775808.0;   // 2^63
        constexpr double kMin = -9223372036854775808.0;  // -2^63
        if (nanoseconds != nanoseconds) return Duration(0);
        if (nanoseconds >= kMax) {
            return Duration(std::numeric_limits<std::int64_t>::max());
        }
        if (nanoseconds <= kMin) {
            return Duration(std::numeric_limits<std::int64_t>::min());
        }
        return Duration(static_cast<std::int64_t>(nanoseconds));
    }

    /// 对应 `Duration.Nanoseconds()`。
    constexpr std::int64_t Nanoseconds() const noexcept { return m_nanoseconds; }
    /// 对应 `Duration.Microseconds()`。
    constexpr std::int64_t Microseconds() const noexcept { return m_nanoseconds / 1000; }
    /// 对应 `Duration.Milliseconds()`。
    constexpr std::int64_t Milliseconds() const noexcept { return m_nanoseconds / 1000000; }
    /// 对应 `Duration.Seconds()`（浮点，返回秒）。
    constexpr double Seconds() const noexcept {
        return static_cast<double>(m_nanoseconds) / 1e9;
    }
    /// 对应 `Duration.Minutes()`。
    constexpr double Minutes() const noexcept {
        return static_cast<double>(m_nanoseconds) / 6e10;
    }
    /// 对应 `Duration.Hours()`。
    constexpr double Hours() const noexcept {
        return static_cast<double>(m_nanoseconds) / 3.6e12;
    }

    /// 对应 `Duration.Abs()`。`MinInt64` 的相反数不可表示：Go 返回 `MaxInt64`，
    /// 直接取负在 C++ 是 UB（UBSan 实报），故显式特判。
    constexpr Duration Abs() const noexcept {
        if (m_nanoseconds == std::numeric_limits<std::int64_t>::min()) {
            return Duration(std::numeric_limits<std::int64_t>::max());
        }
        return m_nanoseconds < 0 ? Duration(-m_nanoseconds) : Duration(m_nanoseconds);
    }

    /// 对应 `Duration.Truncate(m)`：向零截断到 `m` 的整数倍。
    constexpr Duration Truncate(Duration unit) const noexcept {
        // Go 1.20+：unit <= 0 时原样返回（负 unit 的 % / 半值判断没有意义）。
        if (unit.m_nanoseconds <= 0) return *this;
        // `MinInt64 % -1` 在 C++ 是 UB（x86 的 idiv 触发 SIGFPE）；Go 返回 d 自身
        // （任何整数都是 -1 的整数倍），故先判掉唯一溢出组合。
        if (unit.m_nanoseconds == -1 &&
            m_nanoseconds == std::numeric_limits<std::int64_t>::min()) {
            return *this;
        }
        return Duration(m_nanoseconds - m_nanoseconds % unit.m_nanoseconds);
    }

    /// 对应 `Duration.Round(m)`：四舍五入到 `m` 的整数倍（半值远离零）。
    constexpr Duration Round(Duration unit) const noexcept {
        // Go 1.20+：unit <= 0 时原样返回。
        if (unit.m_nanoseconds <= 0) return *this;
        // 同 Truncate：先判掉 `MinInt64 % -1`（SIGFPE），该组合的舍入结果即原值。
        if (unit.m_nanoseconds == -1 &&
            m_nanoseconds == std::numeric_limits<std::int64_t>::min()) {
            return *this;
        }
        const std::int64_t remainder = m_nanoseconds % unit.m_nanoseconds;
        if (remainder == 0) return *this;
        const std::int64_t half = unit.m_nanoseconds / 2;
        Duration truncated(m_nanoseconds - remainder);
        if (m_nanoseconds < 0) {
            if (-remainder >= half) truncated = truncated - unit;
        } else {
            if (remainder >= half) truncated = truncated + unit;
        }
        return truncated;
    }

    /**
     * @brief 对应 `Duration.String()`（格式算法逐分支对照 Go 的 `Duration.format`）。
     *
     * ## 步骤
     * step1. 取绝对值并记录符号；
     * step2. `< 1s`：按 ns/µs/ms 选精度，`AppendFraction` 输出小数部分；
     * step3. `>= 1s`：秒带最多 9 位小数，再补 `m`/`h`；
     * step4. 反转逆序累积的 digits，拼上符号与后缀。
     */
    std::string String() const {
        constexpr std::int64_t kSecond = 1000000000LL;
        constexpr std::int64_t kMillisecond = 1000000LL;
        constexpr std::int64_t kMicrosecond = 1000LL;

        std::uint64_t value = static_cast<std::uint64_t>(m_nanoseconds);
        const bool negative = m_nanoseconds < 0;
        if (negative) value = ~value + 1;  // 无符号模 2^64 取负，避免 C4146

        std::string digits;                     // 逆序累积，最后翻转
        std::string suffix;

        // step2: 小于 1 秒，按 ns/µs/ms 选精度
        if (value < static_cast<std::uint64_t>(kSecond)) {
            int precision = 0;
            if (value == 0) return "0s";
            if (value < static_cast<std::uint64_t>(kMicrosecond)) {
                precision = 0;
                suffix = "ns";
            } else if (value < static_cast<std::uint64_t>(kMillisecond)) {
                precision = 3;
                suffix = "\xC2\xB5s";           // Go 用 U+00B5 'µ'（两字节 UTF-8）
            } else {
                precision = 6;
                suffix = "ms";
            }
            value = AppendFraction(digits, value, precision);
            AppendInteger(digits, value);      // Go 在 fmtFrac 之后还会调用 fmtInt 补整数部分
        } else {
            // step3: 秒级：9 位小数 + 秒/分/时
            suffix = "s";
            value = AppendFraction(digits, value, 9);       // 秒带最多 9 位小数
            AppendInteger(digits, value % 60);              // 整数秒
            value /= 60;
            if (value > 0) {
                digits.push_back('m');
                AppendInteger(digits, value % 60);
                value /= 60;
                if (value > 0) {
                    digits.push_back('h');
                    AppendInteger(digits, value);
                }
            }
        }

        // step4: 反转 digits 并拼符号/后缀
        std::string out;
        if (negative) out.push_back('-');
        for (auto it = digits.rbegin(); it != digits.rend(); ++it) out.push_back(*it);
        out += suffix;
        return out;
    }

    // ---- 运算符（与 Go 一致：Duration 之间可加减乘除、可与整数比较） ----
    // 溢出语义：Go 的 time.Duration 是 int64 具名类型，+ - * 与一元取负都按
    // 二进制补码**回绕**，不 panic、不饱和。C++ 的有符号溢出是 UB（A4 审查 P1-3，
    // UBSan 实测 `MaxInt64 + 1ns` 在 time.hpp:226 报错），所以先转 uint64 做
    // 定义良好的无符号回绕，再转回 int64；GCC/Clang/MSVC 的二进制补码平台上
    // 结果与 Go 的 wrap 逐位一致。
    /// @brief 算术加法。
    constexpr Duration operator+(Duration other) const noexcept {
        return Duration(static_cast<std::int64_t>(
            static_cast<std::uint64_t>(m_nanoseconds) +
            static_cast<std::uint64_t>(other.m_nanoseconds)));
    }
    /// @brief 算术减法。
    constexpr Duration operator-(Duration other) const noexcept {
        return Duration(static_cast<std::int64_t>(
            static_cast<std::uint64_t>(m_nanoseconds) -
            static_cast<std::uint64_t>(other.m_nanoseconds)));
    }
    /// @brief 解引用，返回内部值。
    constexpr Duration operator*(std::int64_t factor) const noexcept {
        return Duration(static_cast<std::int64_t>(
            static_cast<std::uint64_t>(m_nanoseconds) *
            static_cast<std::uint64_t>(factor)));
    }
    /// @brief 算术除法。
    constexpr Duration operator/(std::int64_t divisor) const noexcept {
        // `MinInt64 / -1` 在 x86 的 idiv 上触发 SIGFPE；Go 按补码回绕得到 MinInt64。
        if (divisor == -1 &&
            m_nanoseconds == std::numeric_limits<std::int64_t>::min()) {
            return Duration(std::numeric_limits<std::int64_t>::min());
        }
        return Duration(m_nanoseconds / divisor);
    }
    /// @brief 算术除法。
    constexpr double operator/(Duration other) const noexcept {
        return static_cast<double>(m_nanoseconds) / static_cast<double>(other.m_nanoseconds);
    }
    // 一元取负同样按 Go 的 wrap 语义：-MinInt64 == MinInt64（旧写法是 UB）。
    /// @brief 算术减法。
    constexpr Duration operator-() const noexcept {
        return Duration(static_cast<std::int64_t>(std::uint64_t{0} -
                                                  static_cast<std::uint64_t>(m_nanoseconds)));
    }
    constexpr bool operator==(Duration other) const noexcept {
        return m_nanoseconds == other.m_nanoseconds;
    }
    constexpr bool operator!=(Duration other) const noexcept {
        return m_nanoseconds != other.m_nanoseconds;
    }
    /// @brief 小于比较，用于有序容器排序。
    constexpr bool operator<(Duration other) const noexcept {
        return m_nanoseconds < other.m_nanoseconds;
    }
    constexpr bool operator<=(Duration other) const noexcept {
        return m_nanoseconds <= other.m_nanoseconds;
    }
    /// @brief 大于比较。
    constexpr bool operator>(Duration other) const noexcept {
        return m_nanoseconds > other.m_nanoseconds;
    }
    constexpr bool operator>=(Duration other) const noexcept {
        return m_nanoseconds >= other.m_nanoseconds;
    }

    constexpr explicit Duration(std::int64_t nanoseconds) noexcept : m_nanoseconds(nanoseconds) {}

private:
    /// 把 `value / 10^precision` 的小数部分（去掉尾随零、必要时含小数点）追加到 `digits`，
    /// 返回剩下的小数位（即整数部分）。对应 Go 的 `fmtFrac`。
    static std::uint64_t AppendFraction(std::string& digits, std::uint64_t value, int precision) {
        // 从最低位向上累积小数位，去掉尾随零；printing 为真后才开始输出。
        bool printing = false;
        for (int i = 0; i < precision; ++i) {
            const std::uint64_t digit = value % 10;
            printing = printing || digit != 0;
            if (printing) digits.push_back(static_cast<char>('0' + digit));
            value /= 10;
        }
        if (printing) digits.push_back('.');
        return value;
    }

    /// 把十进制整数追加到 `digits`（逆序）。对应 Go 的 `fmtInt`。
    static void AppendInteger(std::string& digits, std::uint64_t value) {
        if (value == 0) {
            digits.push_back('0');
            return;
        }
        while (value > 0) {
            digits.push_back(static_cast<char>('0' + value % 10));
            value /= 10;
        }
    }

    std::int64_t m_nanoseconds{0}; ///< 时长（纳秒）；构造/运算写入，所有取值接口读取
};

/// 对应 Go 的 `2 * time.Second` 写法（Go 允许整数在左、Duration 在右）。
constexpr Duration operator*(std::int64_t factor, Duration duration) noexcept {
    return duration * factor;
}

// ---- 单位常量（对应 time.Nanosecond ~ time.Hour） ----
inline constexpr Duration Nanosecond{std::int64_t{1}};
inline constexpr Duration Microsecond{std::int64_t{1000}};
inline constexpr Duration Millisecond{std::int64_t{1000000}};
inline constexpr Duration Second{std::int64_t{1000000000}};
inline constexpr Duration Minute{std::int64_t{60} * 1000000000LL};
inline constexpr Duration Hour{std::int64_t{3600} * 1000000000LL};

// ============================================================================
// Time（对应 time.Time）
// ============================================================================

/**
 * @brief 对应 `time.Time`。
 * @details 同时保存**墙钟**（`system_clock`，用于 `Unix*` 与显示）与**单调读数**
 *          （`steady_clock`，用于 `Sub`/`Since`）—— 与 Go 的 `Time` 同时带 wall/ext 字段同理，
 *          这样系统时钟被调整时 `Since` 仍然单调。
 * @note `IsZero()` 对应 Go 的零值判断（Go 的零 Time 是 1 年 1 月 1 日 00:00:00 UTC）。
 *
 * ## 定位
 * `time` 模块的时间点类型：同时携带墙钟与单调读数，供超时、耗时统计与
 * 日志时间戳使用。
 *
 * ## 生命周期与线程模型
 * 纯值类型，可拷贝；不可变语义（所有修改返回新对象）。不提供线程安全承诺，
 * 但拷贝/只读可并发。
 *
 * ## 不变量
 * - `m_has_monotonic` 为真时 `m_monotonic` 有效；`From*`/默认构造为假；
 * - `m_is_zero` 只对默认构造为真；`Time()` 与 Unix 0 不是同一概念；
 * - `Equal` 只比较墙钟；`Sub`/`Before`/`After` 在双方都有单调读数时优先用它。
 */
class Time final {
public:
    using SystemClock = std::chrono::system_clock;
    using SteadyClock = std::chrono::steady_clock;

    constexpr Time() noexcept = default;

    /// @brief 从墙钟构造（无单调读数）。`FromUnix` / `FromSystemClock` 的公共路径。
    /// @note 它不是 Go 的 `time.Unix(sec, nsec)`（那是 `FromUnix`）：本重载只接收
    ///       `system_clock` 的 `time_point`，不做秒/纳秒的进位规范化。
    /// @note 单独立这个重载是为了绕开 MSVC 的重载决议问题：
    ///       `Time(wall, SteadyClock::time_point{})` 在 MSVC 下被当「聚合并初始化」，
    ///       `Time(wall, SteadyClock::time_point())` 是 most vexing parse（函数声明），
    ///       两者都报 C2440。单参版本没有二义性。
    Time(SystemClock::time_point wall) noexcept  // NOLINT(google-explicit-constructor)：时间构造需隐式
        : Time(wall, SteadyClock::time_point{}) {}


    /// 对应 `time.Now()`：同时取墙钟与单调读数。
    static Time Now() {
        return Time(SystemClock::now(), SteadyClock::now());
    }

    /// 对应 `time.Unix(sec, nsec)`：`nanoseconds` 允许超出 [0, 1e9]，与 Go 一样
    /// 按秒进位/借位规范化（`(0, 1e9)` 等于 1 秒，`(0, -1)` 等于 -1ns）。
    /// @note 落盘精度受 `SystemClock::duration` 限制（Windows 100ns、Linux ns）；
    ///       秒数超出 `system_clock` 表示范围时其内部 rep 会溢出，调用方需自行限幅。
    static Time FromUnix(std::int64_t seconds, std::int64_t nanoseconds = 0) {
        // MSVC 的 system_clock::duration 在 Win32 上是 100ns 周期（不是 nanoseconds），
        // 直接 time_point(seconds + nanoseconds) 会报 C2440；先 duration_cast 到目标周期。
        const auto point = SystemClock::time_point(
            std::chrono::duration_cast<SystemClock::duration>(
                std::chrono::seconds(seconds) + std::chrono::nanoseconds(nanoseconds)));
        // 不能写 `Time(point, SteadyClock::time_point())`——most vexing parse
        // （被解析成函数声明）。也不能写 `{}`——MSVC 当聚合并初始化，重载决议落错。
        return Time(point);
    }

    /// 从 `system_clock` 时间点构造（无单调读数）。
    static Time FromSystemClock(SystemClock::time_point point) {
        return Time(point);
    }

    /// 对应 `Time.Unix()`（秒）。
    std::int64_t Unix() const {
        return std::chrono::duration_cast<std::chrono::seconds>(m_wall.time_since_epoch()).count();
    }
    /// 对应 `Time.UnixMilli()`。
    std::int64_t UnixMilli() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(m_wall.time_since_epoch())
            .count();
    }
    /// 对应 `Time.UnixMicro()`。
    std::int64_t UnixMicro() const {
        return std::chrono::duration_cast<std::chrono::microseconds>(m_wall.time_since_epoch())
            .count();
    }
    /// 对应 `Time.UnixNano()`。
    std::int64_t UnixNano() const {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(m_wall.time_since_epoch())
            .count();
    }

    /// 对应 `Time.Add(d)`（保留单调读数）。
    Time Add(Duration delta) const {
        // `m_wall + nanoseconds` 的 common_type 是「纳秒周期」的 time_point，与
        // SystemClock::time_point **不是同一类型**。Linux 上 system_clock 周期本就是
        // nanoseconds，两者恰好相同；MSVC 的 Win32 system_clock 周期是 100ns，
        // nano→100ns 属收窄，time_point 的转换构造要求 is_convertible=false，于是报 C2440。
        // 显式 duration_cast 回本平台周期——这正是该平台墙钟的真实精度。
        const SystemClock::time_point wall =
            m_wall + std::chrono::duration_cast<SystemClock::duration>(
                         std::chrono::nanoseconds(delta.Nanoseconds()));
        // 单调读数只在"非零 Time"时才有意义；零值 Time 的 Add 结果仍无单调读数。
        if (!m_has_monotonic) {
            return Time(wall);
        }
        return Time(wall, m_monotonic + std::chrono::nanoseconds(delta.Nanoseconds()));
    }

    /// 对应 `Time.Sub(u)`：优先用单调读数（两者都有时），否则回落到墙钟。
    Duration Sub(const Time& other) const {
        // 为什么优先单调读数：Sub 回答「流逝了多久」。墙钟会被 NTP/adjtime/手动改时间
        // 回拨，可能算出负数或跳变；steady_clock 只增不减。两个 Time 都由 Now() 产生
        // （都带单调读数）时才可用，否则退回墙钟 —— 与 Go 在 ext 缺失时退回 wall 一致。
        if (m_has_monotonic && other.m_has_monotonic) {
            const auto delta = m_monotonic - other.m_monotonic;
            return Duration(std::chrono::duration_cast<std::chrono::nanoseconds>(delta).count());
        }
        // 退化路径：至少一方来自 FromUnix/FromSystemClock，只能比墙钟。
        const auto delta = m_wall - other.m_wall;
        return Duration(std::chrono::duration_cast<std::chrono::nanoseconds>(delta).count());
    }

    /// 对应 `Time.Before(u)`。
    bool Before(const Time& other) const {
        if (m_has_monotonic && other.m_has_monotonic) return m_monotonic < other.m_monotonic;
        return m_wall < other.m_wall;
    }
    /// 对应 `Time.After(u)`。
    bool After(const Time& other) const {
        if (m_has_monotonic && other.m_has_monotonic) return m_monotonic > other.m_monotonic;
        return m_wall > other.m_wall;
    }
    // 为什么 Equal 只比较墙钟：Go 的 Time.Equal 语义是「是否表示同一时刻」，
    // 只比较 wall + location，明确忽略单调读数；而 Sub 恰好相反，优先单调读数。
    // 因此「Equal 为真但 Sub 非零」是合法组合：两个 Time 表示同一时刻，但单调读数
    // 来自不同起点（或一方根本没有）。若把单调读数塞进 Equal，两个表示同一时刻的
    // 对象会不相等，破坏以 Time 为键的 map 与去重逻辑。
    /// 对应 `Time.Equal(u)`（只用墙钟，与 Go 一致：单调读数不参与 Equal）。
    bool Equal(const Time& other) const { return m_wall == other.m_wall; }
    /// 对应 `Time.IsZero()`（Go 的零 Time 是 0001-01-01T00:00:00Z）。
    bool IsZero() const noexcept { return m_is_zero; }

    /// 返回底层 `system_clock` 时间点（便于与 C++ 生态互操作）。
    SystemClock::time_point ToSystemClock() const noexcept { return m_wall; }

    /**
     * @brief 对应 `Time.String()` 的**简化形式**（见文件头边界说明）。
     *
     * ## 步骤
     * step1. 取墙钟秒数与纳秒余数；
     * step2. `gmtime_r` 拆成年月日时分秒；
     * step3. 纳秒非零时追加 9 位小数并去掉尾随零；
     * step4. 追加固定 `+0000` 时区。
     */
    std::string String() const {
        // step1: 秒 + 纳秒余数
        const std::time_t seconds = static_cast<std::time_t>(Unix());
        const std::int64_t nanos = UnixNano() - static_cast<std::int64_t>(seconds) * 1000000000LL;
        const std::tm broken = detail::GmtimeUtc(seconds);
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d %02d:%02d:%02d", broken.tm_year + 1900,
                      broken.tm_mon + 1, broken.tm_mday, broken.tm_hour, broken.tm_min, broken.tm_sec);
        std::string out(buffer);
        // step3: 可选小数秒
        if (nanos != 0) {
            char fraction[24];
            std::snprintf(fraction, sizeof(fraction), ".%09lld", static_cast<long long>(nanos));
            std::string digits(fraction);
            while (!digits.empty() && digits.back() == '0') digits.pop_back();
            if (digits == ".") digits.clear();
            out += digits;
        }
        // step4: 固定 UTC 偏移
        out += " +0000";
        return out;
    }

    bool operator==(const Time& other) const { return Equal(other); }
    bool operator!=(const Time& other) const { return !Equal(other); }
    /// @brief 小于比较，用于有序容器排序。
    bool operator<(const Time& other) const { return Before(other); }
    bool operator<=(const Time& other) const { return Before(other) || Equal(other); }
    /// @brief 大于比较。
    bool operator>(const Time& other) const { return After(other); }
    bool operator>=(const Time& other) const { return After(other) || Equal(other); }

private:

    Time(SystemClock::time_point wall, SteadyClock::time_point monotonic) noexcept
        : m_wall(wall),
          m_monotonic(monotonic),
          m_has_monotonic(monotonic != SteadyClock::time_point{}),
          m_is_zero(false) {}

    SystemClock::time_point m_wall{};        ///< 墙钟时间点；Unix*/String/Equal 读取，Now/From* 写入
    SteadyClock::time_point m_monotonic{};   ///< 单调读数；仅 Now/Add 写入，Sub/Before/After 在双方都有时读取
    bool m_has_monotonic{false};             ///< 单调读数是否有效；默认/From* 构造为 false，Now 构造为 true
    /// Go 的零 Time 是「1 年 1 月 1 日 00:00:00 UTC」，与 Unix 0 不同，故用显式标记。
    bool m_is_zero{true};
};

/// 对应 `time.Since(t)`。
inline Duration Since(const Time& start) { return Time::Now().Sub(start); }

/// 对应 `time.Until(t)`。
inline Duration Until(const Time& deadline) { return deadline.Sub(Time::Now()); }

// ============================================================================
// Sleep（挂起当前 goroutine，而不是阻塞线程）
// ============================================================================

/**
 * @brief 对应 `time.Sleep(d)`：`d <= 0` 立即返回。
 * @details 实现直接调用 `::nanosleep`。**项目的 Hook 已拦截 `sleep`/`usleep`/`nanosleep`**
 *          （`src/network/hook.cpp` 的 `cooperative_sleep_for`：临时 `eventfd` + `manager->WaitFor`），
 *          因此当 Hook 启用且当前执行流绑定在 `IOManager` 上时，这里是**协作式等待**：
 *          M 会被让给其他可运行的 G，而不是被睡住。
 * @note 在**未启用 Hook**（或纯线程上下文）时，它会退化为真实的线程睡眠 —— 这是与 Go 的差异，
 *       已写入文件头边界；跨平台方面 `nanosleep` 是 POSIX 接口（本项目目标平台为 Linux）。
 */
inline void Sleep(Duration duration) {
    // 非正时长立即返回；Hook 启用时 nanosleep 会被转成协作式等待。
    if (duration <= Duration{}) return;                 // Go：非正时长立即返回
    const std::int64_t total = duration.Nanoseconds();
#if defined(_WIN32)
    // Windows 没有 ::nanosleep；且 hook 是 Linux 专有（hook_win32_stub.cpp），
    // 这里就是真实睡眠。platform::SleepNanos 在 Win10 1803+ 用高精度可等待定时器
    // （CREATE_WAITABLE_TIMER_HIGH_RESOLUTION），退化路径才是 Sleep（15.6ms 粒度）。
    ::go2cpp::platform::SleepNanos(total);
#else
    // POSIX：保留 ::nanosleep —— 项目的 Hook 会拦截它并转成协作式等待
    // （src/network/hook.cpp 的 cooperative_sleep_for），换掉会丢失该语义。
    timespec request{};
    request.tv_sec = static_cast<std::time_t>(total / 1000000000LL);
    request.tv_nsec = static_cast<long>(total % 1000000000LL);
    timespec remaining{};
    while (::nanosleep(&request, &remaining) == -1 && errno == EINTR) {
        request = remaining;                            // 被信号打断则继续睡剩余时间
    }
#endif
}

}  // namespace go2cpp::time

/**
 * @brief 本轮未实现、已明确列入待办的 Go `time` 成员。
 *
 * | 未实现 | 原因 / 前置 |
 * |---|---|
 * | `After(d)` / `Tick(d)` / `NewTicker` / `NewTimer` | 需要与 `Channel<Time>`（`go2cpp::Channel`）和 `core::TimerService` 对接；接口形态要先定「返回的通道由谁持有」 |
 * | `Format` / `Parse` | Go 的布局串（`2006-01-02`）是一套独立小语言，且与 `Time.String()` 的完整形式绑定 |
 * | `LoadLocation` / `FixedZone` | 依赖 tzdata 与 Go 的时区数据库语义 |
 * | `Duration.Parse` | 需要实现 Go 的 `ParseDuration` 文法（`1h2m3.5s`、`-1.5s`、`1µs`） |
 * | 单调读数的完整语义 | 当前 `Time` 已保存单调读数并用于 `Sub`/`Since`，但未实现 Go 的 wall/ext 剥离规则 |
 */
