# 01 · SQLite：MinGW × MSVC 编译器差异处理

> 分析对象：系统头 `/usr/include/sqlite3.h`（3.45.1）+ 上游源码 `sqlite/sqlite` tag `version-3.45.1`
> 抓取方式：GitHub raw（2026-11-18），`src/sqliteInt.h` 5767 行、`src/os_win.c` 6212 行、`src/msvc.h` 46 行
> 一句话结论：**平台优先、编译器其次**——Windows 只有一条代码路径，编译器差异全部收在类型/属性宏和 `msvc.h` 里。

## ① 用什么宏区分 MSVC vs MinGW

| 宏 | 谁定义 | 在 SQLite 中的位置 | 用途 |
|---|---|---|---|
| `_MSC_VER` | MSVC（含 clang-cl 兼容定义） | `src/sqliteInt.h:117`、`src/msvc.h:18`、`/usr/include/sqlite3.h:297` | MSVC 分支总开关 |
| `__GNUC__` | GCC / MinGW / clang | `src/sqliteInt.h:112`、`:287`、`:308` | 所有 GCC 系（含 MinGW）统一走属性分支 |
| `__MINGW32__` | MinGW / MinGW-w64 | 仅 `src/os_setup.h:41` | 只用于「这是 Windows」的平台归类，**不做编译器分支** |
| `__MINGW_MAJOR_VERSION` / `__MSVCRT__` | MinGW 头（`mingw.h`） | `src/sqliteInt.h:179-180` | MinGW 版本 + CRT 判别 |
| `GCC_VERSION` / `MSVC_VERSION` | SQLite 归一化 | `src/sqliteInt.h:112`、`:117` | 版本比较（0 表示非该编译器） |

要点：SQLite **不把 MinGW 当独立编译器**。MinGW 同时定义 `_WIN32`/`__GNUC__`/`__MINGW32__`，
它落入 `__GNUC__` 分支；只有「要不要为 MSVC CRT 兼容 `time_t`」这类 CRT 问题时才看 `__MSVCRT__`。

## ② 差异收在几层

| 层 | 文件:行 | 内容 | 编译器判断 |
|---|---|---|---|
| L1 公开 ABI | `/usr/include/sqlite3.h:290-303` | `sqlite3_int64`：`__int64`(MSVC) vs `long long` | 仅 1 处 |
| L2 归一化 | `src/sqliteInt.h:112-137` | `GCC_VERSION`/`MSVC_VERSION`/C99 math 判定 | 2 处 |
| L3 能力宏 | `src/sqliteInt.h:269-329` | 指针转换、inline、intrin、SEH | 5 处 |
| L4 MSVC 补丁 | `src/msvc.h:18-43` | 屏蔽 15 个警告、32 位 4 字节对齐、`log2` | 集中一处 |
| L5 平台层 | `src/os_setup.h:38-48`、`src/os_win.h:77-86` | `_WIN32`→`SQLITE_OS_WIN`；线程 API | 只看 OS |

`src/os_win.c`（6212 行）中 `_MSC_VER`/`__MINGW32__`/`__GNUC__` 出现 **0 次**——Windows VFS 两编译器完全共用，
这是「差异收在头文件层」的最强证据。

## ③ 对同一平台两编译器的策略

1. **平台判定两编译器并列**：`defined(_WIN32) || defined(WIN32) || defined(__CYGWIN__) ||
   defined(__MINGW32__) || defined(__BORLANDC__)` → `SQLITE_OS_WIN=1`（`src/os_setup.h:40-44`）。
2. **能力能开则开、不能开则关**：SEH 只给 MSVC（`sqliteInt.h:325-329`）；intrin 只给 `_MSC_VER>=1400`
   （`:307-319`）；GCC 系走 `__attribute__`（`:287-296`）。
3. **版本门槛降级而非报错**：MSVC<1800 关 C99 math（`:127-131`）；MSVC>=1310 才有
   `__declspec(noinline)`/`__forceinline`（`:290-292`）；
   MinGW 只有 32 位 + `__MSVCRT__` 才补 `_USE_32BIT_TIME_T`（`:177-182`）。
4. **MSVC 的 pragma 全部关进 `msvc.h`**：业务 `.c` 文件不写 `#pragma warning`（`src/msvc.h:18-34`）。
5. **CRT 兼容按 CRT 宏判断，不按编译器名**：`__MSVCRT__` 决定 `time_t` 宽度（`sqliteInt.h:173-181`）。

## ④ 注释里的坑（原文 + file:line）

**坑 1：MinGW 没有可靠的编译器宏，检测会静默失效**
> "This entire #if block would be completely unnecessary if there was any other way of detecting
> MinGW via their preprocessor ... When compiling for MinGW, either the _HAVE_MINGW_H or
> _HAVE__MINGW_H (note the extra underscore) macro must be defined; otherwise, detection of
> conditions specific to MinGW will be disabled." — `src/sqliteInt.h:158-164`

坑：漏定义 `_HAVE_MINGW_H` 不报错，只是 MinGW 分支**悄悄不生效**；`_HAVE__MINGW_H` 还多一个下划线。

**坑 2：MinGW 的 `time_t` 与 MSVC CRT 的 ABI 不一致**
> "For MinGW version 4.x (and higher), check to see if the _USE_32BIT_TIME_T define is required to
> maintain binary compatibility with the MSVC runtime library in use (e.g. for Windows XP)."
> — `src/sqliteInt.h:172-176`

坑：只在 `_WIN32 && !_WIN64 && __MINGW_MAJOR_VERSION>=4 && __MSVCRT__` 时补 32 位 `time_t`
（`:177-182`）；64 位不补。跨编译器传递 `time_t` 的结构体/回调会错位。

**坑 3：指针↔整数没有一种写法通吃**
> "Ticket #3860: The llvm-gcc-4.2 compiler from Apple chokes on the ((void*)&((char*)0)[X]) construct.
> But MSVC chokes on ((void*)(X)). So we have to define the macros in different ways depending on
> the compiler." — `src/sqliteInt.h:264-267`

坑：判定顺序是 `HAVE_STDINT_H` → `__PTRDIFF_TYPE__` → `!__GNUC__` → else（`:269-281`）；
当前 MSVC 有 `stdint.h` 时走第一分支 `(void*)(intptr_t)`；只有构建未定义 `HAVE_STDINT_H` 时，
MSVC 才落到 `!__GNUC__` 的 `((void*)&((char*)0)[X])` 写法（注释记录的是历史 Ticket）。

**坑 4：注释比代码宽**
> "For some Windows sub-platforms, the _beginthreadex() / _endthreadex() functions are not available
> (e.g. those not using MSVC, Cygwin, etc)." — `src/os_win.h:77-79`

坑：条件只有 `!defined(__CYGWIN__)`（`:81-86`），MinGW 实际有 `_beginthreadex` 所以保留线程路径；
真正排除的是 Cygwin/WinCE/WinRT。按注释字面理解会误判 MinGW。

## ⑤ 本项目可借鉴（3 条）

1. **建 `platform/compiler.hpp` 归一化层**：仿 `GCC_VERSION`/`MSVC_VERSION`，提供
   `GO2CPP_CC_MSVC`/`GO2CPP_CC_GNU` 与能力位（`HAS_INLINE`/`HAS_SEH`/`HAS_INTRIN`），
   业务代码只判能力位，不判编译器品牌——直接替换本项目散落的 `#ifdef _MSC_VER`。
2. **MinGW 探测要 fail-fast**：若要按 MinGW 版本分支，用
   `#if defined(__MINGW32__) && !defined(__MINGW64_VERSION_MAJOR) → #error`（curl 式），
   不要学 SQLite 的「漏宏静默失效」；本项目的 `net_types.hpp` 已因 `__MINGW32__` 守卫踩过坑。
3. **MSVC 警告抑制集中一处**：把 `#pragma warning(disable:...)` 收进单个 `msvc_compat.hpp`，
   避免散落各 `.cpp` 导致 MinGW 编译时出现未知 pragma 警告。

## ⑥ 核验备注

- 材料说「sqlite3.h 顶部 OS/编译器宏段」——实际核验：`sqlite3.h` **没有 OS 宏段**，唯一编译器分支
  是 `:290-303` 的 INT64 类型；OS 选择在 `src/os_setup.h`，本文件已纠正。
- `SQLITE_API`/`SQLITE_EXTERN` 默认都是空（`/usr/include/sqlite3.h:71-76`），Windows DLL 导出宏由
  使用方定义，SQLite 本身不按编译器生成 `__declspec`。
