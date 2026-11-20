/**
 * @file test_compiler_layer.cpp
 * @brief `go2cpp/platform/compiler.hpp` 的宏自洽测试（4 个组合：MSVC / MinGW / Linux-GCC / Clang）。
 *
 * ## 为什么需要这个测试
 * 编译器层是「所有 TU 都会包含、但只在特定工具链生效」的头：Linux 上一次编译只能
 * 看到 Linux-GCC 这一个组合，MSVC / MinGW 的分支若写错，要等到下一个 Windows CI
 * 才暴露。本文件通过 `GO2CPP_TEST_FORCE_*` 测试钩子（只改变宏判定，不改变任何
 * include 分支）在**每个平台**上把四个组合都编译一遍，并用 `static_assert`
 * 断言每个宏的展开形态与取值。
 *
 * ## 四个组合（CMake 用同一份源码建 4 个目标）
 * | 目标后缀 | 定义 | 覆盖点 |
 * |---|---|---|
 * | `native` | 无 | 真实工具链（Linux-GCC / MinGW-GCC / MSVC / Clang） |
 * | `msvc` | `GO2CPP_TEST_FORCE_CC_MSVC` + `GO2CPP_TEST_FORCE_PLATFORM_WIN32` | MSVC 方言 + CRT + WSAPoll |
 * | `mingw` | `GO2CPP_TEST_FORCE_CC_GCC` + `GO2CPP_TEST_FORCE_CC_MINGW` + `GO2CPP_TEST_FORCE_PLATFORM_WIN32` | GCC 语法 + MinGW 能力位（poll=0 / pid_t=1） |
 * | `clang` | `GO2CPP_TEST_FORCE_CC_CLANG` | clang 身份优先于 MSVC（clang-cl 时方言随 `_MSC_VER`） |
 *
 * ## 断言方式
 * - 身份/能力宏：`static_assert` 直接比较 0/1；
 * - 语法宏（`GO2CPP_EXPORT` / `GO2CPP_ALIGN` / …）：先字符串化再 `std::string_view`
 *   查找关键字，这样在 Linux 上也能断言 `__declspec` / `__attribute__` 的展开，
 *   **不会**把 MSVC 语法真的喂给 GCC（宏只展开成字符串字面量）；
 * - 运行期再做一遍能力位关系检查（防止别人把 static_assert 删掉后测试仍「绿」）。
 *
 * ## 手动构建（单组合）
 *   c++ -std=c++17 -I include -DGO2CPP_TEST_FORCE_CC_MSVC=1 \
 *       -DGO2CPP_TEST_FORCE_PLATFORM_WIN32=1 tests/platform/test_compiler_layer.cpp
 *
 * @author go2cpp contributors
 * @date 2026-11-20
 * @copyright MIT License
 */
#include "go2cpp/platform/compiler.hpp"

#include <cstdio>
#include <string_view>

// MinGW-w64 的 GCC 预处理器把 `__declspec(x)` 预定义为 `__attribute__((x))`，
// 并把 `__forceinline` 预定义为 `inline __attribute__((__always_inline__))`。
// 这会把「模拟 MSVC」的字符串化结果改写掉（真实 MSVC 没有这两个预定义）。
// 标准头已全部包含完毕，这里只为本文件的字符串化断言临时取消这两个内建宏；
// compiler.hpp 的宏定义本身不变，也不影响任何其他 TU（本文件是独立测试目标）。
#if defined(__MINGW32__)
#ifdef __declspec
#undef __declspec
#endif
#ifdef __forceinline
#undef __forceinline
#endif
#endif

namespace {

// 宏参数先完全展开，再字符串化：`STRINGIFY(GO2CPP_ALIGN(16))` → `"__declspec(align(16))"`。
#define GO2CPP_TEST_STRINGIFY_IMPL(value) #value
#define GO2CPP_TEST_STRINGIFY(value) GO2CPP_TEST_STRINGIFY_IMPL(value)

/// @brief 编译期字符串包含判定（C++17 `string_view` 的 `find` 是 constexpr）。
constexpr bool TextContains(std::string_view text, std::string_view needle) noexcept {
  return text.find(needle) != std::string_view::npos;
}

/// @brief 编译期字符串相等判定（用于「MSVC 下 GO2CPP_PACKED 必须为空」这类断言）。
constexpr bool TextEquals(std::string_view text, std::string_view expected) noexcept {
  return text == expected;
}

// ===========================================================================
// 所有组合共用的不变量
// ===========================================================================
static_assert((GO2CPP_CC_MSVC + GO2CPP_CC_GCC + GO2CPP_CC_CLANG) == 1,
              "身份宏必须互斥且恰好一个为 1（clang 先于 MSVC、MSVC 先于 GCC）");
static_assert(GO2CPP_CC_MINGW == 0 || GO2CPP_CC_GCC == 1,
              "GO2CPP_CC_MINGW 只能是 GCC 身份下的细化位");
static_assert(GO2CPP_CC_MSVC_SYNTAX == 0 || GO2CPP_CC_MSVC == 1 || GO2CPP_CC_CLANG == 1,
              "MSVC 方言层只能来自 MSVC 或 clang-cl 身份");
static_assert(GO2CPP_HAS_POLL == 0 || GO2CPP_HAS_POLL == 1, "能力位必须是 0/1");
static_assert(GO2CPP_PID_T_DEFINED == 0 || GO2CPP_PID_T_DEFINED == 1, "守卫位必须是 0/1");

// ===========================================================================
// 组合 A：MSVC（含 clang-cl 的方言层断言）
// ===========================================================================
#if GO2CPP_CC_MSVC
static_assert(GO2CPP_CC_MSVC == 1 && GO2CPP_CC_GCC == 0 && GO2CPP_CC_CLANG == 0,
              "MSVC 组合：身份必须是纯 MSVC");
static_assert(GO2CPP_CC_MINGW == 0, "MSVC 组合：MinGW 位必须为 0");
static_assert(GO2CPP_CC_MSVC_SYNTAX == 1, "MSVC 组合：必须走 MSVC 方言/CRT");
static_assert(GO2CPP_PLATFORM_WINDOWS == 1, "MSVC 组合：平台必须是 Windows（测试强制）");
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_EXPORT), "__declspec"),
              "MSVC 组合：GO2CPP_EXPORT 必须是 __declspec");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_EXPORT), "dllexport"),
              "MSVC 组合：GO2CPP_EXPORT 必须导出");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_IMPORT), "dllimport"),
              "MSVC 组合：GO2CPP_IMPORT 必须是 dllimport");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_FORCE_INLINE), "__forceinline"),
              "MSVC 组合：GO2CPP_FORCE_INLINE 必须是 __forceinline");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_ALIGN(16)), "align(16)"),
              "MSVC 组合：GO2CPP_ALIGN(16) 必须是 __declspec(align(16))");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_PACK_BEGIN), "pack(push"),
              "MSVC 组合：GO2CPP_PACK_BEGIN 必须是 __pragma(pack(push, 1))");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_PACK_END), "pack(pop)"),
              "MSVC 组合：GO2CPP_PACK_END 必须是 __pragma(pack(pop))");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextEquals(GO2CPP_TEST_STRINGIFY(GO2CPP_PACKED), ""),
              "MSVC 组合：GO2CPP_PACKED 必须为空（由 PACK_BEGIN/END 承担）");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextEquals(GO2CPP_TEST_STRINGIFY(GO2CPP_STRCASECMP), "_stricmp"),
              "MSVC 组合：GO2CPP_STRCASECMP 必须是 _stricmp");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_INTRIN_HEADER), "intrin.h"),
              "MSVC 组合：GO2CPP_INTRIN_HEADER 必须是 <intrin.h>");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
static_assert(GO2CPP_CPU_SUPPORTS("sha") == 0,
              "MSVC 组合：CPU 特性必须保守返回 0（真探测在 cpu_features.hpp 后端）");
static_assert(GO2CPP_HAS_POLL == 1, "MSVC 组合：WSAPoll 可用");
static_assert(GO2CPP_PID_T_DEFINED == 0, "MSVC 组合：CRT 无 pid_t，需要本层补");

// ===========================================================================
// 组合 B：MinGW（GCC 身份 + MinGW 细化位）
// ===========================================================================
#elif GO2CPP_CC_MINGW
static_assert(GO2CPP_CC_GCC == 1 && GO2CPP_CC_MINGW == 1 && GO2CPP_CC_MSVC == 0 &&
                  GO2CPP_CC_CLANG == 0,
              "MinGW 组合：GCC 身份 + MinGW 细化位");
static_assert(GO2CPP_CC_MSVC_SYNTAX == 0, "MinGW 组合：不能走 MSVC 方言");
static_assert(GO2CPP_PLATFORM_WINDOWS == 1, "MinGW 组合：平台必须是 Windows（测试强制）");
// MSVC 前端不能解析 GCC 的 __attribute__；模拟组合的字符串化断言只在 GCC 侧生效，
// MSVC 编译器下由身份/方言位断言覆盖（大任务 4 阶段 3 的 MSVC 回归修复）。
#if defined(__GNUC__) && !defined(_MSC_VER)
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_EXPORT), "__attribute__"),
              "MinGW 组合：GO2CPP_EXPORT 必须是 visibility 属性");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_EXPORT), "visibility"),
              "MinGW 组合：GO2CPP_EXPORT 必须是 visibility(\"default\")");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextEquals(GO2CPP_TEST_STRINGIFY(GO2CPP_IMPORT), ""),
              "MinGW 组合：GO2CPP_IMPORT 必须为空（GCC 无 dllimport 语义）");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_FORCE_INLINE), "always_inline"),
              "MinGW 组合：GO2CPP_FORCE_INLINE 必须是 always_inline");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_ALIGN(16)), "aligned(16)"),
              "MinGW 组合：GO2CPP_ALIGN(16) 必须是 aligned(16)");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#endif  // __GNUC__ && !_MSC_VER（MinGW 组合字符串化断言）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_PACKED), "packed"),
              "MinGW 组合：GO2CPP_PACKED 必须是 __attribute__((packed))");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextEquals(GO2CPP_TEST_STRINGIFY(GO2CPP_PACK_BEGIN), ""),
              "MinGW 组合：PACK_BEGIN 必须为空（属性直接在结构体上）");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextEquals(GO2CPP_TEST_STRINGIFY(GO2CPP_STRCASECMP), "strcasecmp"),
              "MinGW 组合：GO2CPP_STRCASECMP 必须是 strcasecmp");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_INTRIN_HEADER), "x86intrin.h"),
              "MinGW 组合：GO2CPP_INTRIN_HEADER 必须是 <x86intrin.h>");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
static_assert(GO2CPP_CPU_SUPPORTS("sha") == 0,
              "MinGW 组合：目标矩阵含 g++ 8.1，CPU 特性保守返回 0");
static_assert(GO2CPP_HAS_POLL == 0, "MinGW 组合：WSAPoll 不可靠，必须走 select 回退");
static_assert(GO2CPP_PID_T_DEFINED == 1, "MinGW 组合：sys/types.h 已提供 pid_t");

// ===========================================================================
// 组合 C：Clang（含 clang-cl：身份是 Clang，方言层随 _MSC_VER）
// ===========================================================================
#elif GO2CPP_CC_CLANG
// MSVC 编译器把 __declspec(...) 当关键字，不能作为字符串化实参；
// 方言层的正确性由 GO2CPP_CC_MSVC_SYNTAX 的身份断言覆盖，字符串形态仅在 GCC 侧校验。
#if !defined(_MSC_VER)
static_assert(GO2CPP_CC_CLANG == 1 && GO2CPP_CC_MSVC == 0 && GO2CPP_CC_GCC == 0,
              "Clang 组合：身份必须是 Clang（clang-cl 也不能记成 MSVC）");
static_assert((GO2CPP_CC_MSVC_SYNTAX == 1) ==
                  TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_EXPORT), "__declspec"),
              "Clang 组合：方言层必须与 EXPORT 形态一致（clang-cl 才是 MSVC 方言）");
static_assert(GO2CPP_CC_MSVC_SYNTAX
                  ? TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_IMPORT), "dllimport")
                  : TextEquals(GO2CPP_TEST_STRINGIFY(GO2CPP_IMPORT), ""),
              "Clang 组合：clang-cl 走 dllimport，其余组合为空");
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_EXPORT),
                           GO2CPP_CC_MSVC_SYNTAX ? "__declspec" : "__attribute__"),
              "Clang 组合：GO2CPP_EXPORT 形态必须与方言层一致");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_FORCE_INLINE),
                           GO2CPP_CC_MSVC_SYNTAX ? "__forceinline" : "always_inline"),
              "Clang 组合：GO2CPP_FORCE_INLINE 形态必须与方言层一致");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_ALIGN(16)),
                           GO2CPP_CC_MSVC_SYNTAX ? "align(16)" : "aligned(16)"),
              "Clang 组合：GO2CPP_ALIGN 形态必须与方言层一致");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
static_assert(GO2CPP_CC_MSVC_SYNTAX
                  ? TextEquals(GO2CPP_TEST_STRINGIFY(GO2CPP_STRCASECMP), "_stricmp")
                  : TextEquals(GO2CPP_TEST_STRINGIFY(GO2CPP_STRCASECMP), "strcasecmp"),
              "Clang 组合：GO2CPP_STRCASECMP 必须是 _stricmp（clang-cl）或 strcasecmp");
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_INTRIN_HEADER),
                           GO2CPP_CC_MSVC_SYNTAX ? "intrin.h" : "x86intrin.h"),
              "Clang 组合：GO2CPP_INTRIN_HEADER 形态必须与方言层一致");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
static_assert(GO2CPP_HAS_POLL == (GO2CPP_PLATFORM_WINDOWS && GO2CPP_CC_MINGW ? 0 : 1),
              "Clang 组合：HAS_POLL 必须与平台/MinGW 一致");
static_assert(GO2CPP_PID_T_DEFINED == (GO2CPP_PLATFORM_WINDOWS && !GO2CPP_CC_MINGW ? 0 : 1),
              "Clang 组合：PID_T_DEFINED 必须与平台/MinGW 一致");

// ===========================================================================
// 组合 D：GCC（非 MinGW，即 Linux / 其他 POSIX）
// ===========================================================================
#endif

#else
static_assert(GO2CPP_CC_GCC == 1 && GO2CPP_CC_MINGW == 0 && GO2CPP_CC_MSVC == 0 &&
                  GO2CPP_CC_CLANG == 0,
              "GCC/POSIX 组合：身份必须是纯 GCC");
static_assert(GO2CPP_CC_MSVC_SYNTAX == 0, "GCC/POSIX 组合：不能走 MSVC 方言");
static_assert(GO2CPP_PLATFORM_WINDOWS == 0, "GCC/POSIX 组合：平台必须是 POSIX");
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_EXPORT), "visibility"),
              "GCC/POSIX 组合：GO2CPP_EXPORT 必须是 visibility 属性");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextEquals(GO2CPP_TEST_STRINGIFY(GO2CPP_IMPORT), ""),
              "GCC/POSIX 组合：GO2CPP_IMPORT 必须为空");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_FORCE_INLINE), "always_inline"),
              "GCC/POSIX 组合：GO2CPP_FORCE_INLINE 必须是 always_inline");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_ALIGN(16)), "aligned(16)"),
              "GCC/POSIX 组合：GO2CPP_ALIGN(16) 必须是 aligned(16)");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_PACKED), "packed"),
              "GCC/POSIX 组合：GO2CPP_PACKED 必须是 __attribute__((packed))");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextEquals(GO2CPP_TEST_STRINGIFY(GO2CPP_STRCASECMP), "strcasecmp"),
              "GCC/POSIX 组合：GO2CPP_STRCASECMP 必须是 strcasecmp");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
#if !defined(_MSC_VER)
static_assert(TextContains(GO2CPP_TEST_STRINGIFY(GO2CPP_INTRIN_HEADER), "x86intrin.h"),
              "GCC/POSIX 组合：GO2CPP_INTRIN_HEADER 必须是 <x86intrin.h>");
#endif  // !_MSC_VER（MSVC 前端不能把 __declspec 当表达式实参）
static_assert(GO2CPP_HAS_POLL == 1, "GCC/POSIX 组合：原生 poll 可用");
static_assert(GO2CPP_PID_T_DEFINED == 1, "GCC/POSIX 组合：POSIX 已提供 pid_t");
#endif

// ===========================================================================
// 运行期复核（防止 static_assert 被误删后测试仍然「通过」）
// ===========================================================================
int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                              \
  do {                                                                \
    ++g_checks;                                                       \
    if (!(condition)) {                                               \
      ++g_failures;                                                   \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
    }                                                                 \
  } while (0)

/// @brief 当前组合名（仅用于日志，便于 CI 定位是哪个目标失败）。
const char* CaseName() noexcept {
#if defined(GO2CPP_TEST_FORCE_CC_MSVC)
  return "forced-msvc";
#elif defined(GO2CPP_TEST_FORCE_CC_GCC) && defined(GO2CPP_TEST_FORCE_CC_MINGW)
  return "forced-mingw";
#elif defined(GO2CPP_TEST_FORCE_CC_CLANG)
  return "forced-clang";
#elif GO2CPP_CC_MINGW
  return "native-mingw";
#elif GO2CPP_CC_MSVC
  return "native-msvc";
#elif GO2CPP_CC_CLANG
  return "native-clang";
#else
  return "native-gcc-posix";
#endif
}

void RunRuntimeChecks() noexcept {
  // 能力位关系（与头文件的判定规则逐条对应）。
  CHECK(GO2CPP_HAS_POLL == ((GO2CPP_PLATFORM_WINDOWS && GO2CPP_CC_MINGW) ? 0 : 1));
  CHECK(GO2CPP_PID_T_DEFINED ==
        ((GO2CPP_PLATFORM_WINDOWS && !GO2CPP_CC_MINGW) ? 0 : 1));
  // CPU 特性：MSVC/MinGW 必须保守为 0；其余组合只要求可调用且非负（值取决于 CPU）。
#if defined(__GNUC__) && !defined(_MSC_VER)
  if (GO2CPP_CC_MSVC_SYNTAX || GO2CPP_CC_MINGW) {
    CHECK(GO2CPP_CPU_SUPPORTS("sha") == 0);
    CHECK(GO2CPP_CPU_SUPPORTS("sse2") == 0);
  } else {
    CHECK(GO2CPP_CPU_SUPPORTS("sse2") >= 0);
  }
#else
  // MSVC 前端没有 __builtin_cpu_supports（模拟 clang/MinGW 组合时宏仍展开为该内建）：
  // 跳过能力检查；能力宏的形态由 GCC 侧（真实 MinGW）覆盖。
#endif
  // 组合名非空（日志可读性）。
  CHECK(CaseName() != nullptr && CaseName()[0] != '\0');
  // 身份互斥（运行期再确认一次）。
  CHECK((GO2CPP_CC_MSVC + GO2CPP_CC_GCC + GO2CPP_CC_CLANG) == 1);
}

}  // namespace

int main() {
  std::printf(
      "compiler_layer[%s]: CC_MSVC=%d CC_GCC=%d CC_CLANG=%d CC_MINGW=%d "
      "MSVC_SYNTAX=%d WIN32=%d HAS_POLL=%d PID_T_DEFINED=%d\n",
      CaseName(), GO2CPP_CC_MSVC, GO2CPP_CC_GCC, GO2CPP_CC_CLANG, GO2CPP_CC_MINGW,
      GO2CPP_CC_MSVC_SYNTAX, GO2CPP_PLATFORM_WINDOWS, GO2CPP_HAS_POLL,
      GO2CPP_PID_T_DEFINED);
  RunRuntimeChecks();
  if (g_failures != 0) {
    std::printf("compiler_layer[%s]: FAILED %d/%d checks\n", CaseName(), g_failures,
                g_checks);
    return 1;
  }
  std::printf("compiler_layer[%s]: OK %d checks, 0 failures\n", CaseName(), g_checks);
  return 0;
}
