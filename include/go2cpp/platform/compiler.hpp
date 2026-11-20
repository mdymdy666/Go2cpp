/**
 * @file compiler.hpp
 * @brief 编译器层：**编译器身份 / 方言 / 能力**的唯一判定入口（只有宏与 typedef，无运行期代码）。
 *
 * ## 为什么存在
 * `important_docs/compiler_diff/MinGW_With_MSVC/03-DECISION.md` 的实测结论：
 * 同一平台（Windows）上的两个编译器（MSVC 14.44 / MinGW-w64 GCC 8.1 与 13.2）
 * 有 **>100 处有效差异、跨 10+ 模块**（`_MSC_VER` 20 处、`__MINGW32__` 6 处、
 * `__declspec` 3 处、`<intrin.h>` 19 处、`WSAPoll` 76 处、`pid_t` 80 处 …）。
 * 按任务书规则（>40 处或跨 >8 模块 → 强制编译器层），业务代码里散落的
 * `#if defined(_MSC_VER)` / `#if defined(__MINGW32__)` 必须收口到本头：
 * 业务层只读 `GO2CPP_CC_*` 与能力宏，**禁止**再写裸编译器宏。
 *
 * ## 判定顺序（Boost.Config 式五层，本项目取前四层）
 * 1. **身份层**（互斥，恰好一个为 1）：`__clang__` → `_MSC_VER` → `__GNUC__`。
 *    - **clang 必须先于 MSVC**：clang-cl 同时定义 `__clang__` 与 `_MSC_VER`，
 *      身份应记作 Clang（`GO2CPP_CC_CLANG=1`），但方言/CRT 仍是 MSVC
 *      （`GO2CPP_CC_MSVC_SYNTAX=1`）。
 *    - **MSVC 必须先于 GCC**：MinGW 定义 `_WIN32` 但不定义 `_MSC_VER`；
 *      判定顺序不能靠 `_WIN32` 猜编译器。
 * 2. **平台层**：`GO2CPP_PLATFORM_WINDOWS`（0/1）。只回答「是不是 Windows」，
 *    不回答「哪个编译器」；两者正交，避免 `_WIN32 && __MINGW32__` 这类二维条件。
 * 3. **方言/能力层**：`GO2CPP_CC_MSVC_SYNTAX`（MSVC 语法与 CRT，含 clang-cl）
 *    驱动 `GO2CPP_EXPORT` / `GO2CPP_FORCE_INLINE` / `GO2CPP_ALIGN` /
 *    `GO2CPP_PACKED` / `GO2CPP_STRCASECMP` / `GO2CPP_INTRIN_HEADER`；
 *    能力宏 `GO2CPP_CPU_SUPPORTS` / `GO2CPP_HAS_POLL` / `GO2CPP_PID_T_DEFINED`
 *    由「编译器 + 平台」共同决定。
 * 4. **收尾层**：`static_assert` 校验身份互斥（纯编译期，不产生任何运行期代码）。
 *
 * ## 红线（与 03-DECISION §3.4 一致，违反即视为破坏跨编译器对齐）
 * - **不许为过 MinGW 降低 MSVC 能力**：禁 `#if 0`、禁删功能、禁静默跳过；
 * - **业务层零裸 `_MSC_VER` / `__MINGW32__` / `__declspec` / `<intrin.h>`**，
 *   唯一例外是本文件与下方「例外后端」清单；
 * - **不支持的能力必须显式失败**（返回 `kPlatformUnsupported` / 明确 errno /
 *   编译期 `#error` + 文档），**禁止**「看起来能跑」的静默降级；
 * - 本头**不得**包含任何系统头、不得定义函数/变量/类——它会被几乎所有 TU
 *   在 `windows.h` / `winsock2.h` 之前包含，多一行 include 都可能改变顺序语义。
 *
 * ## 例外后端（允许就地 `#if`，沿用 `docs/longrun/80-platform-a1-principles.md` §3）
 * 下列文件是「平台/指令集后端本体」，其编译器分支不是业务逻辑，保留就地判定：
 * - `src/concurrency/context_backend_win32*.cpp`（fiber 上下文汇编）；
 * - `src/network/socket.cpp`、`src/network/io_backend_wsa_poll.cpp`（Winsock 后端；
 *   后者已改用本头的 `GO2CPP_HAS_POLL` 做能力路由，仍属后端例外）；
 * - `src/hash/` 下的 `.cpp`（SHA-NI / AES-NI / CRC32 内建函数分支，含 `target("sha,…")`
 *   函数属性与 `<immintrin.h>`；CPU 特性查询已统一走 `GO2CPP_CPU_SUPPORTS`）；
 * - `src/platform/` 下的 `.cpp`（平台实现本体，如 `cpu_features.cpp` 的 `__cpuid`）；
 * - `include/go2cpp/platform/cpu_features.hpp`（MSVC `__cpuid` 探测的唯一实现点；
 *   本头的 `GO2CPP_CPU_SUPPORTS` 在 MSVC 下**故意**返回 0，不复制这段运行期逻辑）。
 * 除上述文件外，任何 `grep -rn '_MSC_VER\|__MINGW32__\|__declspec\|<intrin.h>' src/ include/`
 * 的命中都应改为本头的宏（`important_docs/compiler_diff/MinGW_With_MSVC/02-DIFF-MATRIX.md` §E）。
 *
 * ## 本宏集（03-DECISION §3.2 + 两个必要的细化位）
 * | 宏 | 语义 | 取值 |
 * |---|---|---|
 * | `GO2CPP_CC_MSVC` | 纯 MSVC 身份（**不含 clang-cl**） | 0/1 |
 * | `GO2CPP_CC_GCC` | GCC 身份（**含 MinGW**） | 0/1 |
 * | `GO2CPP_CC_CLANG` | Clang 身份（含 clang-cl） | 0/1 |
 * | `GO2CPP_CC_MINGW` | GCC 身份下的 MinGW 细化位（平台相关能力用） | 0/1 |
 * | `GO2CPP_CC_MSVC_SYNTAX` | MSVC 方言 + MSVC CRT（含 clang-cl） | 0/1 |
 * | `GO2CPP_PLATFORM_WINDOWS` | 平台层：Windows 目标 | 0/1 |
 * | `GO2CPP_EXPORT` / `GO2CPP_IMPORT` | 符号可见性 | 见下 |
 * | `GO2CPP_FORCE_INLINE` | 强制内联 | 见下 |
 * | `GO2CPP_ALIGN(n)` | 对齐 | 见下 |
 * | `GO2CPP_PACKED` / `GO2CPP_PACK_BEGIN` / `GO2CPP_PACK_END` | 紧凑布局 | 见下 |
 * | `GO2CPP_STRCASECMP` | 大小写不敏感比较的**函数名** | `_stricmp` / `strcasecmp` |
 * | `GO2CPP_CPU_SUPPORTS(feature)` | CPU 特性（编译期能力判定） | 0 或 `__builtin_cpu_supports` |
 * | `GO2CPP_HAS_POLL` | 平台 poll 可用性 | 0/1 |
 * | `GO2CPP_PID_T_DEFINED` | `pid_t` 是否已由系统/本层提供 | 0/1 |
 * | `GO2CPP_INTRIN_HEADER` | 内建函数头（供 `#include`） | 见下 |
 *
 * ## 测试钩子（**仅测试可用，生产构建禁止定义**）
 * `GO2CPP_TEST_FORCE_CC_MSVC` / `_CC_GCC` / `_CC_CLANG` / `_CC_MINGW` /
 * `GO2CPP_TEST_FORCE_PLATFORM_WIN32` / `_POSIX` 让
 * `tests/platform/test_compiler_layer.cpp` 在 Linux/MinGW 上覆盖编译器身份与
 * 平台维度，从而对 4 个组合（MSVC / MinGW / Linux-GCC / Clang）做 `static_assert`
 * 自洽校验。它们只改变宏判定，**不改变**任何 include 分支或代码生成。
 *
 * @author go2cpp contributors
 * @date 2026-11-20
 * @copyright MIT License
 */
#pragma once

// ===========================================================================
// 1 · 编译器身份层（互斥：恰好一个为 1）
// ===========================================================================
//
// 顺序不可调换：
// - clang 先判：clang-cl 同时定义 `__clang__` 与 `_MSC_VER`，必须先识别为 Clang，
//   否则会被 MSVC 分支吞掉（Boost.Config 的 `BOOST_CLANG` 同款处理）；
// - MSVC 次判：`_MSC_VER` 是 MSVC ABI/CRT 的唯一权威；MinGW 只定义 `_WIN32`，
//   不定义 `_MSC_VER`，因此不会误判；
// - GCC 最后判：`__GNUC__`（MinGW / Linux / 交叉工具链）。clang 也定义
//   `__GNUC__`（兼容宏），所以必须在 clang 之后。
#if defined(GO2CPP_TEST_FORCE_CC_MSVC)
#define GO2CPP_CC_MSVC 1
#define GO2CPP_CC_GCC 0
#define GO2CPP_CC_CLANG 0
#define GO2CPP_CC_MINGW 0
#elif defined(GO2CPP_TEST_FORCE_CC_CLANG)
#define GO2CPP_CC_MSVC 0
#define GO2CPP_CC_GCC 0
#define GO2CPP_CC_CLANG 1
#if defined(GO2CPP_TEST_FORCE_CC_MINGW)
#define GO2CPP_CC_MINGW 1
#else
#define GO2CPP_CC_MINGW 0
#endif
#elif defined(GO2CPP_TEST_FORCE_CC_GCC)
#define GO2CPP_CC_MSVC 0
#define GO2CPP_CC_GCC 1
#define GO2CPP_CC_CLANG 0
#if defined(GO2CPP_TEST_FORCE_CC_MINGW)
#define GO2CPP_CC_MINGW 1
#else
#define GO2CPP_CC_MINGW 0
#endif
#elif defined(__clang__)
#define GO2CPP_CC_MSVC 0
#define GO2CPP_CC_GCC 0
#define GO2CPP_CC_CLANG 1
#if defined(__MINGW32__)
#define GO2CPP_CC_MINGW 1
#else
#define GO2CPP_CC_MINGW 0
#endif
#elif defined(_MSC_VER)
#define GO2CPP_CC_MSVC 1
#define GO2CPP_CC_GCC 0
#define GO2CPP_CC_CLANG 0
#define GO2CPP_CC_MINGW 0
#elif defined(__GNUC__)
#define GO2CPP_CC_MSVC 0
#define GO2CPP_CC_GCC 1
#define GO2CPP_CC_CLANG 0
#if defined(__MINGW32__)
#define GO2CPP_CC_MINGW 1
#else
#define GO2CPP_CC_MINGW 0
#endif
#else
#error "go2cpp/platform/compiler.hpp: 无法识别编译器；支持 MSVC / GCC / Clang（含 MinGW-w64 与 clang-cl）"
#endif

// ===========================================================================
// 2 · 平台层（与编译器身份正交）
// ===========================================================================
//
// 只回答「是不是 Windows 目标」。业务代码禁止用 `_WIN32` 猜编译器，也禁止用
// `__MINGW32__` 猜平台（MinGW 的 `_WIN32` 才是平台事实）。
// 测试钩子 `GO2CPP_TEST_FORCE_PLATFORM_WIN32` 只改变本宏与下游能力宏，
// **不会**改变 `net_types.hpp` 等文件的 `#if defined(_WIN32)` include 分支。
#if defined(GO2CPP_TEST_FORCE_PLATFORM_WIN32)
#define GO2CPP_PLATFORM_WINDOWS 1
#elif defined(GO2CPP_TEST_FORCE_PLATFORM_POSIX)
#define GO2CPP_PLATFORM_WINDOWS 0
#elif defined(_WIN32)
#define GO2CPP_PLATFORM_WINDOWS 1
#else
#define GO2CPP_PLATFORM_WINDOWS 0
#endif

// ===========================================================================
// 3 · 方言层：MSVC 语法与 CRT（含 clang-cl）
// ===========================================================================
//
// 与身份层的区别（关键）：
// - `GO2CPP_CC_MSVC`：**纯** MSVC 身份（clang-cl 为 0），用于「哪家编译器」的判断；
// - `GO2CPP_CC_MSVC_SYNTAX`：**MSVC 方言 + MSVC CRT**（clang-cl 为 1），用于
//   `__declspec` / `__pragma` / `_stricmp` / `<intrin.h>` / `msvcrt` 的 `pid_t` 缺失。
// 若把 clang-cl 当 GCC 语法处理，会生成 `__attribute__` 与 MSVC CRT 混用的非法组合。
#if defined(GO2CPP_TEST_FORCE_CC_MSVC)
#define GO2CPP_CC_MSVC_SYNTAX 1
#elif defined(GO2CPP_TEST_FORCE_CC_GCC) || defined(GO2CPP_TEST_FORCE_CC_CLANG)
// 模拟 GCC/Clang 时必须同时覆盖方言层：在 MSVC 主机上 `_MSC_VER` 仍然定义，
// 否则「MinGW 模拟」会拿到 MSVC 方言，四组合就退化为两组合。
#define GO2CPP_CC_MSVC_SYNTAX 0
#elif defined(_MSC_VER)
#define GO2CPP_CC_MSVC_SYNTAX 1
#else
#define GO2CPP_CC_MSVC_SYNTAX 0
#endif

// ===========================================================================
// 4 · 符号可见性 / 内联 / 对齐 / 紧凑 / 字符串比较 / 内建头
// ===========================================================================

/// @brief 导出符号（DLL）。静态链接构建下等价于「默认可见」，无副作用。
#if GO2CPP_CC_MSVC_SYNTAX
#define GO2CPP_EXPORT __declspec(dllexport)
#else
#define GO2CPP_EXPORT __attribute__((visibility("default")))
#endif

/// @brief 导入符号（DLL）。
/// @note GCC/Clang（ELF/PE）没有 `dllimport` 语义，定义为空：链接器按符号解析，
///       不伪造平台不存在的导入属性（03-DECISION §3.4「不许静默降级」的反面：
///       这里是**语义等价**，不是降级——MinGW 本就不需要 `dllimport`）。
#if GO2CPP_CC_MSVC_SYNTAX
#define GO2CPP_IMPORT __declspec(dllimport)
#else
#define GO2CPP_IMPORT
#endif

/// @brief 强制内联。用于热路径小函数；**不保证**一定内联（编译器有权拒绝递归等）。
#if GO2CPP_CC_MSVC_SYNTAX
#define GO2CPP_FORCE_INLINE __forceinline
#else
#define GO2CPP_FORCE_INLINE __attribute__((always_inline)) inline
#endif

/// @brief 对齐声明：`GO2CPP_ALIGN(64) struct CacheLine { ... };`
#if GO2CPP_CC_MSVC_SYNTAX
#define GO2CPP_ALIGN(n) __declspec(align(n))
#else
#define GO2CPP_ALIGN(n) __attribute__((aligned(n)))
#endif

// 紧凑结构体：两种写法（**不要混用**）
//   1. 单结构体：`struct GO2CPP_PACKED WireHeader { ... };`（GCC/Clang 直接生效；
//      MSVC 的 `GO2CPP_PACKED` 为空，**必须**配合下面的 BEGIN/END）；
//   2. 区间：`GO2CPP_PACK_BEGIN struct A {...}; struct B {...}; GO2CPP_PACK_END`
//      （MSVC 用 `__pragma(pack(push,1/pop))`；GCC/Clang 的 BEGIN/END 为空）。
// MSVC 没有可写在声明上的 `packed` 属性，`__pragma` 是它的等价物（clang-cl 同样支持）。
#if GO2CPP_CC_MSVC_SYNTAX
#define GO2CPP_PACK_BEGIN __pragma(pack(push, 1))
#define GO2CPP_PACK_END __pragma(pack(pop))
#define GO2CPP_PACKED
#else
#define GO2CPP_PACK_BEGIN
#define GO2CPP_PACK_END
#define GO2CPP_PACKED __attribute__((packed))
#endif

/// @brief 大小写不敏感比较的**函数名**（不是完整调用）。
/// @note 本头不引入声明所在的头：调用点负责
///       - MSVC / clang-cl：`<string.h>` 或 `<cstring>`（`_stricmp`）；
///       - GCC / Clang（POSIX / MinGW）：`<strings.h>`（`strcasecmp`）。
///       用法：`GO2CPP_STRCASECMP(a, b) == 0`。
#if GO2CPP_CC_MSVC_SYNTAX
#define GO2CPP_STRCASECMP _stricmp
#else
#define GO2CPP_STRCASECMP strcasecmp
#endif

/// @brief 内建函数头的**头名**，供 `#include GO2CPP_INTRIN_HEADER` 使用。
/// @note 仅对 x86/x86-64 后端有意义（SHA-NI / AES-NI / SSE 探测）。非 x86 目标
///       不要包含它；这是「后端例外」的责任，不是本头的自动探测。
#if GO2CPP_CC_MSVC_SYNTAX
#define GO2CPP_INTRIN_HEADER <intrin.h>
#else
#define GO2CPP_INTRIN_HEADER <x86intrin.h>
#endif

// ===========================================================================
// 5 · 能力层：CPU 特性 / poll / pid_t
// ===========================================================================

/// @brief CPU 特性探测（`"sse2"` / `"ssse3"` / `"sse4.1"` / `"sha"` / `"avx2"` …）。
/// @return 0 = 不支持；非 0 = 支持。**不保证**是编译期常量，可用于运行期分支。
///
/// 三个分支的理由：
/// - **MSVC / clang-cl**：没有 `__builtin_cpu_supports`。真正的 `__cpuid` 探测在
///   后端 `include/go2cpp/platform/cpu_features.hpp`（唯一实现点），本头若内联
///   `__cpuid` 就变成「带运行期代码的头」，违反本文件「只有宏/typedef」的约束。
///   因此这里**保守返回 0**：调用方走标量路径，正确性不变，只是不用硬件加速。
///   需要 MSVC 硬件加速的代码必须显式走 `cpu_features.hpp` 的能力查询（后端例外）。
/// - **MinGW（`GO2CPP_CC_MINGW`）**：03-DECISION §3.2 与 00-OVERVIEW §3 实测
///   「MinGW 8.1 的 GCC 不接受 `"sha"` 特性字符串」；项目目标工具链矩阵同时含
///   g++ 8.1 与 13.2，若按版本分支会让「同一 MinGW 平台两种行为」。统一返回 0
///   是可验证的确定语义（sha1 走标量、输出逐字节一致）。未来若提高 MinGW 最低
///   版本，必须同时更新 03-DECISION 与 `tests/platform/test_compiler_layer.cpp`。
/// - **GCC / Clang（非 MinGW，含 Linux）**：`__builtin_cpu_supports` 读编译器启动
///   时填好的 CPUID 缓存，无额外运行期代码（它是内建表达式）。
#if GO2CPP_CC_MSVC_SYNTAX
#define GO2CPP_CPU_SUPPORTS(feature) 0
#elif GO2CPP_CC_MINGW
#define GO2CPP_CPU_SUPPORTS(feature) 0
#else
#define GO2CPP_CPU_SUPPORTS(feature) __builtin_cpu_supports(feature)
#endif

/// @brief 平台是否提供可用的 `poll` 语义（`net_types.hpp` 的 `poll()` 包装）。
/// - 1：Windows + MSVC/clang-cl（`winsock2.h` 的 `WSAPoll`）或非 Windows（原生 `<poll.h>`）；
/// - 0：MinGW（`winsock2.h` 有 `WSAPOLLFD` 类型，但 `WSAPoll` 函数声明在目标工具链
///   矩阵中不可靠；`net_types.hpp` 改用 `select` 回退，`io_backend_wsa_poll.cpp`
///   同样经本宏路由到同一个回退，见 03-DECISION §3.2）。
#if GO2CPP_PLATFORM_WINDOWS
#if GO2CPP_CC_MINGW
#define GO2CPP_HAS_POLL 0
#else
#define GO2CPP_HAS_POLL 1
#endif
#else
#define GO2CPP_HAS_POLL 1
#endif

/// @brief 系统/平台是否**已经**提供 `pid_t`（0 = 需要本层补 `using pid_t = int;`）。
/// - Windows + 非 MinGW（MSVC / clang-cl 的 CRT）：0（`<sys/types.h>` 没有 `pid_t`）；
/// - Windows + MinGW：1（MinGW-w64 的 `<sys/types.h>` 已 typedef 并置 `_PID_T_DEFINED`）；
/// - 非 Windows：1（POSIX 头提供）。
/// @note 使用点仍应叠加 `!defined(_PID_T_DEFINED)` 二重守卫：本宏在 include 本头时
///       判定，而系统头可能在之后才被包含（`net_types.hpp` 的顺序正是如此）。
#if GO2CPP_PLATFORM_WINDOWS && !GO2CPP_CC_MINGW
#define GO2CPP_PID_T_DEFINED 0
#else
#define GO2CPP_PID_T_DEFINED 1
#endif

// ===========================================================================
// 6 · 收尾层：身份互斥自检（纯编译期，无运行期代码）
// ===========================================================================
//
// 用 `static_assert` 而不是 `#if`，是因为它对「测试钩子组合」同样生效：
// 若未来有人新增 `GO2CPP_CC_*` 分支却漏了某个值，这里会直接编译失败。
static_assert((GO2CPP_CC_MSVC + GO2CPP_CC_GCC + GO2CPP_CC_CLANG) == 1,
              "compiler.hpp: 编译器身份宏必须恰好一个为 1（clang 先于 MSVC、MSVC 先于 GCC）");
static_assert((GO2CPP_CC_MINGW <= 1) && (GO2CPP_PLATFORM_WINDOWS <= 1) &&
                  (GO2CPP_CC_MSVC_SYNTAX <= 1) && (GO2CPP_HAS_POLL <= 1) &&
                  (GO2CPP_PID_T_DEFINED <= 1),
              "compiler.hpp: 所有能力/身份位必须是 0 或 1");
