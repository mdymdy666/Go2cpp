# 01 · fmt：同平台双编译器如何收口（第 1 遍，宽而浅）

> 对象：**fmt 9.1.0** 系统头（`/usr/include/fmt/`，13 个头文件，只读分析）。
> 事实核对：`fmt/core.h:20` → `#define FMT_VERSION 90100`。下文 `file:line` 均相对 `/usr/include/`。
> 快照：分支 `feat/isolated`，HEAD `84fc72b0`（与 00-OVERVIEW 同批 pass 1/3），未提交。
> 两个先纠正的事实：① 任务清单里的 `base.h` 在 9.1.0 **不存在**（`base.h` 是 fmt 10.x 才拆出的底座），
> 9.1.0 的底座是 `core.h`(3323 行) + `format.h`(4217 行) + `format-inl.h`(1723 行)；
> ② **全库 `__MINGW32__` 只出现 1 次**（`fmt/os.h:39`），其余全部靠 `_WIN32` + 编译器能力宏推导。

## ① 用什么宏区分 MSVC vs MinGW

| 用途 | 宏 | 落点 | 证据 |
|---|---|---|---|
| 编译器身份（唯一入口） | `_MSC_VER` → `FMT_MSC_VERSION` | `fmt/core.h:52-58` | 非 MSVC 时定义为 `0`，同时 `FMT_MSC_WARNING` 空展开 |
| GCC 身份 | `__GNUC__` → `FMT_GCC_VERSION` | `core.h:28-33` | 显式排除 `__clang__`/`__INTEL_COMPILER`/`__NVCOMPILER` |
| Clang 身份 | `__clang__` → `FMT_CLANG_VERSION` | `core.h:22-26` | 与 GCC 版本分开记，供「clang 但非 clang-cl」判断 |
| C++ 标准版本 | `_MSVC_LANG` 优先，否则 `__cplusplus` | `core.h:60-64` | MSVC 2017 及以前 `__cplusplus` 恒为 `199711L`，必须分叉 |
| 平台 | `_WIN32`（DLL 导出、控制台、换行、POSIX 名） | `core.h:230-236`、`format-inl.h:1477`、`os.h:39` | 只做「Win32 才有的 API/别名」，不判编译器 |
| MinGW | **原则上不判**；唯一例外 `os.h:39` 负面名单 | `os.h:38-45` | `#if defined(_WIN32) && !defined(__MINGW32__)` → `FMT_POSIX(call) _##call` |
| 能力探测 | `FMT_HAS_INCLUDE`（`core.h:72-78`）、`FMT_HAS_CPP_ATTRIBUTE`（`:80-84`）、`FMT_HAS_BUILTIN`（`format.h:62-66`） | 三处 | MSVC 用 `FMT_MSC_VERSION > 1900` 伪造 `__has_include`，并排除 `__INTELLISENSE__` |

结论：**fmt 不用「MSVC vs MinGW」二分，而是「MSVC 身份 + GCC 能力 + Win32 平台」三件事叠加**。
MinGW 不定义 `_MSC_VER`，于是 `FMT_MSC_VERSION == 0`，自动落入 GCC 能力分支；同时 `_WIN32` 为真，
拿到 Win32 的平台代码。裸 `_MSC_VER` 出现行数（grep -c）：`core.h` 15、`format.h` 9、`format-inl.h` 4、`ranges.h` 5——
其中只有 `core.h:52` 是「定义」，其余全是消费 `FMT_MSC_VERSION`，业务代码不直写版本号。

## ② 差异收在几层

**2.5 层，没有一个独立的 `compiler/*.hpp` 目录**：

1. **契约层（core.h 前置块，`:20-291`）**：一次性定义 30+ 个 `FMT_*` 能力宏（属性、constexpr、异常、
   deprecated、导出、Unicode 默认值、consteval）。这是唯一的「编译器知识库」。
2. **站点层（使用点分支）**：各头文件在需要处才按 `FMT_MSC_VERSION` / `FMT_GCC_VERSION` 分叉——
   内建函数（`format.h:140-183`）、128 位乘法（`format.h:416`、`format-inl.h:151,182`）、
   `snprintf` 包装（`format.h:1570-1575`、`format-inl.h:1398-1407`）、控制台（`format-inl.h:1477-1499`）。
3. **例外层（os.h）**：POSIX 名字兼容是唯一保留「MinGW 显式例外」的地方（`os.h:38-45`）。
   注意同文件 `os.h:47-58` 的 `FMT_POSIX_CALL` 在 `_WIN32` 下**不**排除 MinGW（生成 `::_open`），
   依赖 MinGW 的 msvcrt 兼容别名——同一文件宽严不一致，第 2 遍需实测确认（能编，但是隐含假设）。

与 Boost 的对比：Boost 用「识别器 + 每编译器一个文件」把差异**物理隔离**；fmt 用「宏别名 + 使用点分支」
把差异**逻辑隔离**。前者适合 20+ 编译器，后者适合 5 个主流编译器 + 密集的能力探测。

## ③ 对「同一平台两个编译器」的策略

**能力探测优先，身份判断只作负面名单（黑名单）**：

- 先问「有没有这个 builtin/属性/头文件」，没有才退化到 MSVC 专有实现。原文注释
  `format.h:168-170`：`// Some compilers masquerade as both MSVC and GCC-likes or otherwise support __builtin_clz ...`
  `// so only define FMT_BUILTIN_CLZ using the MSVC intrinsics if the clz and clzll builtins are not available.`
- 身份只用于三种事：① **禁用**已知会坏的 GCC 扩展（`format.h:142` 的 `#if !FMT_MSC_VERSION`，因 clang-cl 的
  `__builtin_clz` 坏了）；② **抑制** MSVC 专有警告（`core.h:54-57` 的 `__pragma(warning(...))`）；③ **调用**
  MSVC CRT 专有 API（`format.h:1570-1575` 声明 `fmt_snprintf` 包装，实现 `format-inl.h:1398-1407` 用 `vsnprintf_s`）。
- **MinGW 被当作「普通 GCC + Win32」**，不做特判：唯一显式分支是 `os.h:39` 的**排除**
  （MSVC 的 `_open` 前缀在 MinGW 下不必要，反而会破坏 `::open`）。
- **默认行为可按编译器分叉，但必须可覆盖**：`FMT_UNICODE` 默认为 `!FMT_MSC_VERSION`（`core.h:259-261`）——
  MSVC 默认关 Unicode、GCC/MinGW 默认开，用户可 `-DFMT_UNICODE=0/1` 覆盖。这是「同平台两编译器行为不同」
  的最直白样本：不是能力差异，而是**默认值差异**。
- **平台 + 架构双条件**：`_MSC_VER && _M_X64` 才用 `_addcarry_u64`/`_umul128`/`__umulh`
  （`format.h:416-418`、`format-inl.h:151-154,182-183`），x86 与非 MSVC 走可移植实现。
- **不支持就硬拒**：`format.h:74-78` 的 `FMT_MSC_DEFAULT` 在 MSVC 下展开为 `= default`、其余编译器为空（MSVC 需显式缺省化）；
  `core.h:1489-1494` 对 `FMT_MSC_VERSION < 1910` 整段退化模板约束（Issue 2746）。

## ④ 注释里写了什么坑（原文摘录）

1. **clang-cl 的 `__builtin_clz` 是坏的**（`format.h:140-141`）：
   `// __builtin_clz is broken in clang with Microsoft CodeGen:` `// https://github.com/fmtlib/fmt/issues/519.`
   → 整个 builtin 区块用 `#if !FMT_MSC_VERSION` 包住（`:142`），连带把 clang-cl 一起禁用。
2. **「冒充 MSVC 又冒充 GCC」的编译器**（`format.h:168-170`）：见 ③ 引文，解法是「能力优先于身份」。
3. **MSVC/NVCC 的 unreachable 警告在泛型代码里无法消除**（`format.h:86-87`）：
   `// Silence unreachable code warnings in MSVC and NVCC because these are nearly impossible to fix in a generic code.`
   → 用 `volatile bool b = true; if (b) throw x;` 绕开优化器（`:88-89`）。
4. **`[[noreturn]]` 在 MSVC/NVCC 上会引出假警告**（`core.h:157-158`）：
   `// [[noreturn]] is disabled on MSVC and NVCC because of bogus unreachable code warnings.`
5. **`consteval` 在 VS2022 之前是坏的**（`core.h:268`）：`// consteval is broken in MSVC before VS2022 and Apple clang 13.`
   → 条件写成 `(!FMT_MSC_VERSION || _MSC_FULL_VER >= 193030704)`（`:266-267`）。
6. **MSVC 的 `vsnprintf_s` 在 buffer 容量为 0 时直接失败**（`format.h:1581`）：
   `// Buffer capacity must be non-zero, otherwise MSVC's vsnprintf_s will fail.`
   → 先 `FMT_ASSERT(buf.capacity() > buf.size())`（`:1582`），实现见 `format-inl.h:1398-1407`（`_TRUNCATE`）。
7. **clang-cl 不认 MSVC 的 `#pragma intrinsic`**（`format.h:175-183`）：
   `// Avoid Clang with Microsoft CodeGen's -Wunknown-pragmas warning.` → `#if !defined(__clang__)` 包住 pragma。
8. **MSVC < 1910 的模板重载 bug**（`core.h:1491`）：`// Workaround a bug in MSVC and Intel (Issue 2746).`

## 与 00-OVERVIEW 的对应（第 1 遍只标行，不展开）

- 直接覆盖 **#2 导出符号**（`core.h:230-236`）、**#10 内建函数头**（`format.h:164-166` `#include <intrin.h>`）、
  **#11 CPU 特性/内建**（clz/ctz/addcarry，`format.h:140-183,416`）、**#16 警告诊断**（`FMT_MSC_WARNING`）；
- 提供 **#5 链接指令**的反例（本库用显式 `FMT_API`，不用 `#pragma comment(lib)`）；
- **不覆盖** `poll`/`pid_t`/`WSAPoll`——同 Boost，这些在 CRT 层。

## 本项目可借鉴的 3 条手法

1. **一处归一、全库消费**：仿 `core.h:52-64`，在 `go2cpp` 建单头 `compiler.h`，产出
   `GO2CPP_MSC_VER`（0 表示非 MSVC）/`GO2CPP_MINGW`/`GO2CPP_CPLUSPLUS`（MinGW 也要取 `__cplusplus`，
   MSVC 取 `_MSVC_LANG`）；业务代码禁止再出现裸 `_MSC_VER`/`__MINGW32__`。这与本项目现状
   （`net_types.hpp` 里 10 处按 `__MINGW32__` 打补丁，见 00-OVERVIEW §3）正好相反。
2. **能力位 + 负面名单，而不是正向双分支**：像 `os.h:39` 那样，MinGW 只出现在「排除项」；
   正例写成 `GO2CPP_HAS_WSAPOLL`/`GO2CPP_HAS_POLL_H` 由探测宏给出。这样新增 clang-cl 或 MSVC 新版本时，
   业务头零改动（对应 `format.h:168-172` 的「别按身份猜，按能力判」）。
3. **默认值分叉 + 可覆盖 + 告警抑制局部化**：`FMT_UNICODE !FMT_MSC_VERSION`（`core.h:259-261`）示范了
   「同平台两编译器允许不同默认，但必须 `#ifndef` 可覆盖」；`FMT_MSC_WARNING` 在非 MSVC 空展开
   （`core.h:54-57`）、`#pragma intrinsic` 用 `!defined(__clang__)` 包住（`format.h:175-183`），
   避免「为 MSVC 写的 pragma 在 MinGW 上变成 unknown pragma 告警」。本项目可直接照抄这个「警告宏空展开」层。

## 第 1 遍边界（第 2 遍补）

- 未细读 `chrono.h`/`ostream.h`/`ranges.h` 里的 `_MSC_VER`（各 2–5 处，均为局部 API 选择）；
- 未在 MinGW 8.1 上编译验证 `os.h:47-58` 的 `::_open` 是否真能链接（第 1 遍仅标「隐含假设」）；
- fmt 10.x 已拆 `base.h`、`FMT_USE_CONSTEXPR` 体系也改了；若第 2 遍引入新版本需重查，不能照搬 9.1.0 行号。
