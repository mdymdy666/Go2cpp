# 01 · Boost.Config：同平台双编译器如何收口（第 1 遍，宽而浅）

> 对象：**Boost 1.83.0** 系统头（`/usr/include/boost/config/`，只读分析，未改库文件）。
> 事实核对：`boost/version.hpp:22` → `BOOST_VERSION 108300`。下文所有 `file:line` 均相对 `/usr/include/`。
> 快照：分支 `feat/isolated`，HEAD `84fc72b0`（与 00-OVERVIEW 同批 pass 1/3），未提交。
> 注意两个「按清单找会踩空」的点：任务清单里的 `suffix.hpp` 在 1.83 **位于 `boost/config/detail/suffix.hpp`**（1294 行），
> `select_compiler_config.hpp` 也在 `detail/` 下——Boost 把「选择器」和「收尾层」都挪进了 detail，顶层只剩 `config.hpp`。

## ① 用什么宏区分 MSVC vs MinGW

答案是**两个正交轴**，而不是一个开关：

| 轴 | 判定宏 | 落点 | 证据 |
|---|---|---|---|
| 平台 | `_WIN32`（及 `__WIN32__`/`WIN32`） | `platform/win32.hpp` | `boost/config/detail/select_platform_config.hpp:40-42` |
| 平台例外 | `__CYGWIN__` 必须排在 `_WIN32` 之前 | `platform/cygwin.hpp` | `select_platform_config.hpp:36-38`，注释原文 `// cygwin is not win32:` |
| 编译器 | `__GNUC__` → gcc.hpp；`_MSC_VER` → visualc.hpp | `compiler/*.hpp` | `select_compiler_config.hpp:58`、`:114-119` |
| MinGW 修正 | `__MINGW32__`（32/64 位都定义；`__MINGW64__` 仅 64 位） | 追加进平台层/编译器层 | `platform/win32.hpp:16,34,43`；`compiler/gcc.hpp:76,327` |

关键结论：**MinGW 同时命中 `__GNUC__` 与 `_WIN32`，但从不定义 `_MSC_VER`**。于是它天然走
`compiler/gcc.hpp` + `platform/win32.hpp` 两个文件的**叠加**，而不是「Windows 编译器」这个第三分支。
`_MSC_VER` 被刻意放在整条 `#elif` 链的**最后一个**（`select_compiler_config.hpp:114-119`），
注释给出理由（见 ④-2）。MinGW 的版本号（`__MINGW32_MAJOR_VERSION`）必须先 `#include <_mingw.h>`
才有定义，这一步只在平台层做（`platform/win32.hpp:16-18`），编译器层不碰——分层纪律。

归一宏（供全项目消费，而不是让每个库读 `_MSC_VER`）：
`BOOST_MSVC`（`compiler/visualc.hpp:23`）、`BOOST_MSVC_FULL_VER`（`:28-32`，旧版 `_MSC_FULL_VER` 乘 10 补齐 9 位）、
`BOOST_GCC` 与 `BOOST_GCC_VERSION` 故意分成两个（`compiler/gcc.hpp:17-22`，注释 `so we know this is "real" GCC and not some pretender`）。

## ② 差异收在几层

**5 个物理层 + 1 个消费约定**，层与层之间只通过 `BOOST_*` 宏通信：

1. **契约层** `boost/config.hpp`（67 行）：固定顺序 user → compiler → stdlib → platform → suffix
   （`boost/config.hpp:20-61`），并声明 `// DO NOT MODIFY THIS FILE!`（`:13-14`）。
2. **识别层** `detail/select_{compiler,platform,stdlib}_config.hpp`：每个文件只做一件事——定义一个
   `BOOST_*_CONFIG` 字符串宏，不含任何特性判断（`select_compiler_config.hpp:16-119` 全是「选文件」逻辑）。
3. **编译器层** `compiler/visualc.hpp`（391 行）与 `compiler/gcc.hpp`（383 行）：所有语言特性、内建函数、
   属性拼写差异在此收口，产出 `BOOST_NO_CXX11_*` / `BOOST_HAS_*` 断言。
4. **平台层** `platform/win32.hpp`（仅 90 行）：只补编译器层不知道的 Win32 事实（`_mingw.h` 版本、
   `stdint/dirent/unistd`、`gettimeofday`、`winthreads`、WinCE、UWP），不做语言特性判断。
5. **兜底层** `detail/suffix.hpp`（1294 行）：跨模块不变量、`BOOST_RESTRICT`/`BOOST_FORCEINLINE` 等
   语法宏的三段式兜底、最后再统一修正（如 `BOOST_DISABLE_WIN32 && _WIN32` → `BOOST_DISABLE_THREADS`，
   `detail/suffix.hpp:254-257`）。
6. **消费约定**：Boost 各库只读 `BOOST_*`；直接读 `_MSC_VER` 在 suffix 里也只剩归一后的
   `BOOST_MSVC`（`detail/suffix.hpp:1271-1277`，且用 `_MSVC_LANG` 判 C++17）。

## ③ 对「同一平台两个编译器」的策略

**正交分解 + 单点识别 + 平台补丁 + 显式拒绝**，四件事分开做：

- **不按「Windows 编译器」二选一**：MinGW = GCC 编译器 × Win32 平台，自动继承 gcc.hpp 的 C++ 特性表，
  平台层只补差值。证据：`compiler/gcc.hpp:76-78` 把 MinGW/Linux **排除**在「无条件 `BOOST_HAS_THREADS`」外，
  交给平台层 `platform/win32.hpp:60-62` 定义 `BOOST_HAS_WINTHREADS`——同一条事实只允许一个层拥有。
- **同一能力、两种拼写，先默认后覆盖**：导出符号由平台层先给 `__declspec(dllexport/dllimport)`
  （`platform/win32.hpp:28-32`，带 `#ifndef` 守卫），GCC 在 `__GNUC__ >= 4 && _WIN32` 时用
  `__attribute__((__dllexport__))` 覆盖（`compiler/gcc.hpp:101-112`），并先置 `BOOST_HAS_DECLSPEC`。
- **「先判谁」按层的目的而定，两层顺序相反**：语法兜底层把 `_MSC_VER` 放前、`__GNUC__` 放后
  （`detail/suffix.hpp:600-638`，三处重复注释 `// Clang also defines __GNUC__ (as 4)`，`:609,:633,:646`），
  于是 clang-cl 得到 `__restrict`/`__forceinline`；识别层却把 `__clang__` 放在 `_MSC_VER` **之前**
  （`select_compiler_config.hpp:42` vs `:114`），clang-cl 拿到的是 clang.hpp 的**特性表**。
  特性表按编译器家族分、语法按实际接受的拼写分——同一个 clang-cl 在两层的归类不同，是刻意设计。
- **能不支持就不支持**：`_MSC_VER < 1310` 直接 `#error`（`compiler/visualc.hpp:42-44`）；未知编译器且定义了
  `BOOST_ASSERT_CONFIG` 时 `#error`（`select_compiler_config.hpp:121-124`）。

## ④ 注释里写了什么坑（原文摘录）

1. **`_MSC_VER` 末位可能非零，只能 `>=` 或 `<` 比较**（`compiler/visualc.hpp:15-20`）：
   `// contrary to popular belief there are versions with _MSC_VER with the final digit non-zero (mainly the MIPS cross compiler).`
   `// So we either test _MSC_VER >= XXXX or else _MSC_VER < XXXX. No other comparisons (==, >, or <=) are safe.`
2. **`_MSC_VER` 必须最后判**（`select_compiler_config.hpp:117-118`）：
   `// Must remain the last #elif since some other vendors (Metrowerks, for example) also #define _MSC_VER`。
3. **MinGW 有函数但会崩，只能禁用能力位**（`platform/win32.hpp:44-47`）：
   `// Mingw has these functions but there are persistent problems with calls to these crashing, so disable for now:`
   ——随后把 `BOOST_HAS_EXPM1`/`BOOST_HAS_LOG1P` 注释掉（`:46-47`）。这是「检测到能力 ≠ 可以启用」的样本。
4. **MinGW 32 位旧 GCC 的 `thread_local` 是坏的**（`compiler/gcc.hpp:327-332`）：
   `// thread_local was broken on mingw for all 32bit compiler releases prior to 11.x ...`
   `// Not setting this causes program termination on thread exit.` → 直接定义 `BOOST_NO_CXX11_THREAD_LOCAL`。
5. **Win32 线程模型曾因宏开关导致 TU 间不一致**（`platform/win32.hpp:51-57`）：
   `// we used to disable this when BOOST_DISABLE_WIN32 was defined but no longer - this should allow some files to be compiled`
   `// in strict mode - while maintaining a consistent setting of BOOST_HAS_THREADS across all translation units`。
6. **Cygwin 是 POSIX，不是 Win32**（`compiler/gcc.hpp:103-105`）：
   `// Note that Cygwin is a POSIX environment, so does not define _WIN32 or its variants, but still supports dllexport/dllimport.`

## 与 00-OVERVIEW 的对应（第 1 遍只标行，不展开）

- 16 类差异中，本库直接覆盖 **#2 导出符号**、**#7 紧凑结构/属性**（经 `BOOST_MAY_ALIAS` 等三段式宏）、
  **#8 强制内联**、**#9 对齐**、**#16 警告诊断**（`BOOST_MSVC_WARNING` 在 visualc.hpp 内）；
- 它**不覆盖** `poll`/`WSAPoll`、`pid_t`、`__builtin_cpu_supports`——这些属于 CRT/运行库层，
  正是本项目 `net_types.hpp` 踩坑区（00-OVERVIEW §3 第 1–10 行）。

## 本项目可借鉴的 3 条手法

1. **把散落的 `__MINGW32__` 上收为「识别层单点 + 归一宏」**：仿 `select_compiler_config.hpp:58-119` +
   `visualc.hpp:23`，建 `platform/select_compiler.hpp` 只做一次判定，产出 `GO2CPP_MSVC_VER` /
   `GO2CPP_MINGW` / `GO2CPP_MINGW_VER`；业务头（如 `include/go2cpp/platform/net_types.hpp:896`）只消费能力宏。
   现状是 10 处 MinGW 错误修补散落在业务头里（00-OVERVIEW §3），每加一个编译器就要再改一遍。
2. **版本比较只用 `>=` / `<`，并归一 `_MSC_FULL_VER`**（`visualc.hpp:15-20,28-32`）：本项目若存在
   `_MSC_VER == 1930` 类写法，第 2 遍应全量替换为 `GO2CPP_MSVC_VER >= 1930`。
3. **同一条事实只允许一个层拥有，末层做一致性兜底**（`gcc.hpp:76-78` 与 `win32.hpp:60-62` 的分工；
   `suffix.hpp:254-257` 的兜底）：本项目应把「MinGW 无 `WSAPoll`」记成平台能力位
   （`GO2CPP_HAS_WSAPOLL=0`），在 `platform` 层一次性给 select 回退，而不是在 `PollSocketsOnce` 里再判一次。

## 第 1 遍边界（第 2 遍补）

- 未读 `compiler/clang.hpp`、`compiler/intel.hpp`、`stdlib/*.hpp`、`auto_link.hpp`、`workaround.hpp`；
- 未在 MinGW 8.1 上真实预处理验证（需 Windows 侧 `g++ -E -dM` 对比 `_MSC_VER`/`__MINGW32__` 展开）；
- 行号基于 Ubuntu 24.04 的 `libboost1.83-dev` 系统包；若第 2 遍改用 Windows 侧 Boost 副本，行号可能偏移。
