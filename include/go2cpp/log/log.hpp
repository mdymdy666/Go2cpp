#pragma once

/**
 * @file log.hpp
 * @brief 编译期裁剪的零开销日志门面（宏 + 单一 `Log` 入口）。
 *
 * ## 定位
 * 与 `go2cpp/logging/log.hpp` 的流式宏（`GO2CPP_LOG_INFO(logger) << ...`，
 * 运行期过滤、实参总被求值）互补：本门面是**函数式**（printf 风格），
 * 级别在编译期用 `GO2CPP_LOG_COMPILE_LEVEL` 裁剪，关闭态的宏展开为
 * `(void)0`——实参不求值、目标文件里 0 条指令。
 *
 * ## 用法
 * ```cpp
 * #include "go2cpp/log/log.hpp"
 * G2C_LOG_INFO("connected {} socks", n);      // 运行时按 MinLevel 二次过滤
 * G2C_LOG_IF(verbose, Debug, "dump {}", hex); // 条件 + 编译期裁剪
 * G2C_LOG_EVERY_N(1000, Warn, "slow tick");   // 每 1000 次打一条
 * if (G2C_LOG_ENABLED(Trace)) { 昂贵准备; }
 * ```
 *
 * ## 不变量
 * - `GO2CPP_LOG_COMPILE_LEVEL` ∈ [0,9]；低于某级别阈值时该级别宏**无代码**；
 * - 关闭态**不**求值任何实参，也**不**求值 `file`/`line` 之外的任何表达式；
 * - 开启态先过运行期 `MinLevel`（默认 Trace），再格式化——避免 level=Off 时
 *   仍付出 `vsnprintf` 成本；
 * - `G2C_LOG_EVERY_N` 的计数器是该宏调用点的函数级静态对象，线程安全。
 */

#include "go2cpp/log/sink.hpp"

/**
 * @brief 编译期级别阈值（0=Trace … 8=Critical，9=Off 全关）。
 * @details 可在编译命令加 `-DGO2CPP_LOG_COMPILE_LEVEL=2` 关闭 Trace/Debug。
 */
#ifndef GO2CPP_LOG_COMPILE_LEVEL
#define GO2CPP_LOG_COMPILE_LEVEL 0
#endif

namespace go2cpp::clog {

/**
 * @brief 写一条日志；`fmt` 为 printf 格式串。
 * @details 先查运行期 `MinLevel`，不通过直接返回（不格式化）；通过则
 *          在线程局部缓冲里 `vsnprintf` 一次，再 `Dispatch`。
 * @param level  级别；`Off` 直接丢弃
 * @param file   调用点文件（`__FILE__`）
 * @param line   调用点行号（`__LINE__`）
 * @param func   调用点函数（`__func__`）
 * @param fmt    printf 格式串；参数不匹配由编译器 `format` 属性告警
 * @return 无；异常不外泄（格式化失败时正文为空串）
 */
void Log(Level level, const char* file, int line, const char* func, const char* fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 5, 6)))
#endif
    ;

/// @brief 运行期最低级别（原子，默认 `Level::Trace`）。
void SetMinLevel(Level level) noexcept;
/// @brief 当前运行期最低级别。
Level MinLevel() noexcept;
/// @brief 编译期与运行期都允许才返回 true；供调用点包裹昂贵准备。
bool ShouldLog(Level level) noexcept;

}  // namespace go2cpp::clog

// ---------------------------------------------------------------------------
// 编译期裁剪：每个宏独立 #if，关闭态展开为 (void)0，实参完全不求值。
// 阈值语义：GO2CPP_LOG_COMPILE_LEVEL <= 级别 时保留。
// ---------------------------------------------------------------------------

#if GO2CPP_LOG_COMPILE_LEVEL > 0
#define G2C_LOG_TRACE(...) ((void)0)
#else
#define G2C_LOG_TRACE(...) \
    ::go2cpp::clog::Log(::go2cpp::clog::Level::Trace, __FILE__, __LINE__, __func__, __VA_ARGS__)
#endif

#if GO2CPP_LOG_COMPILE_LEVEL > 1
#define G2C_LOG_DEBUG(...) ((void)0)
#else
#define G2C_LOG_DEBUG(...) \
    ::go2cpp::clog::Log(::go2cpp::clog::Level::Debug, __FILE__, __LINE__, __func__, __VA_ARGS__)
#endif

#if GO2CPP_LOG_COMPILE_LEVEL > 2
#define G2C_LOG_INFO(...) ((void)0)
#else
#define G2C_LOG_INFO(...) \
    ::go2cpp::clog::Log(::go2cpp::clog::Level::Info, __FILE__, __LINE__, __func__, __VA_ARGS__)
#endif

#if GO2CPP_LOG_COMPILE_LEVEL > 3
#define G2C_LOG_NOTICE(...) ((void)0)
#else
#define G2C_LOG_NOTICE(...) \
    ::go2cpp::clog::Log(::go2cpp::clog::Level::Notice, __FILE__, __LINE__, __func__, __VA_ARGS__)
#endif

#if GO2CPP_LOG_COMPILE_LEVEL > 4
#define G2C_LOG_WARN(...) ((void)0)
#else
#define G2C_LOG_WARN(...) \
    ::go2cpp::clog::Log(::go2cpp::clog::Level::Warn, __FILE__, __LINE__, __func__, __VA_ARGS__)
#endif

#if GO2CPP_LOG_COMPILE_LEVEL > 5
#define G2C_LOG_ERROR(...) ((void)0)
#else
#define G2C_LOG_ERROR(...) \
    ::go2cpp::clog::Log(::go2cpp::clog::Level::Error, __FILE__, __LINE__, __func__, __VA_ARGS__)
#endif

#if GO2CPP_LOG_COMPILE_LEVEL <= 8
#define G2C_LOG_CRITICAL(...) \
    ::go2cpp::clog::Log(::go2cpp::clog::Level::Critical, __FILE__, __LINE__, __func__, __VA_ARGS__)
#else
#define G2C_LOG_CRITICAL(...) ((void)0)
#endif

// ---------------------------------------------------------------------------
// 条件 / 节流 / 一次性（同样受编译期裁剪约束）
// ---------------------------------------------------------------------------

// 注意：下面三个宏的 lvl 是参数，`#if` 无法按参数裁剪，故改为「编译期常量 &&
// 运行期判断」的短路表达式：关闭态首项为常量 false，编译器删除整个分支，
// 且 cond/实参**不被求值**；开启态行为与 `G2C_LOG_*` 一致。

#define G2C_LOG_IF(cond, lvl, ...)                                                         \
    do {                                                                                   \
        if ((GO2CPP_LOG_COMPILE_LEVEL <= static_cast<int>(::go2cpp::clog::Level::lvl)) &&   \
            (cond) &&                                                                      \
            ::go2cpp::clog::ShouldLog(::go2cpp::clog::Level::lvl)) {                       \
            ::go2cpp::clog::Log(::go2cpp::clog::Level::lvl, __FILE__, __LINE__, __func__, __VA_ARGS__); \
        }                                                                                  \
    } while (0)

#define G2C_LOG_EVERY_N(n, lvl, ...)                                                       \
    do {                                                                                   \
        static ::std::atomic<::std::uint64_t> g2c_every_n_counter_{0};                     \
        if ((GO2CPP_LOG_COMPILE_LEVEL <= static_cast<int>(::go2cpp::clog::Level::lvl)) &&   \
            ::go2cpp::clog::ShouldLog(::go2cpp::clog::Level::lvl)) {                       \
            const ::std::uint64_t g2c_every_n_seen_ =                                      \
                g2c_every_n_counter_.fetch_add(1, ::std::memory_order_relaxed);            \
            if (g2c_every_n_seen_ % static_cast<::std::uint64_t>(n) == 0u) {               \
                ::go2cpp::clog::Log(::go2cpp::clog::Level::lvl, __FILE__, __LINE__, __func__, __VA_ARGS__); \
            }                                                                              \
        }                                                                                  \
    } while (0)

#define G2C_LOG_ONCE(lvl, ...)                                                             \
    do {                                                                                   \
        static ::std::atomic<bool> g2c_once_flag_{false};                                  \
        if ((GO2CPP_LOG_COMPILE_LEVEL <= static_cast<int>(::go2cpp::clog::Level::lvl)) &&   \
            !g2c_once_flag_.exchange(true, ::std::memory_order_acq_rel) &&                 \
            ::go2cpp::clog::ShouldLog(::go2cpp::clog::Level::lvl)) {                       \
            ::go2cpp::clog::Log(::go2cpp::clog::Level::lvl, __FILE__, __LINE__, __func__, __VA_ARGS__); \
        }                                                                                  \
    } while (0)

/**
 * @brief 编译期可判的级别开关；关闭态是常量 `false`，`if` 包裹的代码被优化掉。
 * @param lvl 不带 `Level::` 的级别名（`TRACE`/`DEBUG`/`INFO`/`WARN`/`ERROR`）。
 */
#define G2C_LOG_ENABLED(lvl)                                                                 \
    (GO2CPP_LOG_COMPILE_LEVEL <= static_cast<int>(::go2cpp::clog::Level::lvl) &&             \
     ::go2cpp::clog::ShouldLog(::go2cpp::clog::Level::lvl))
