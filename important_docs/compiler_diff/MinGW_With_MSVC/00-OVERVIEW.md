# 00 · 差异全景：MinGW × MSVC（Go2Cpp 跨编译器对齐）

> 本目录是「同一平台（Windows）、两个编译器（MSVC 14.44 / MinGW-w64 g++ 8.1.0）」的差异分析资产。
> 与 `important_docs/platform_diff/`（Linux vs Windows）互补：那个回答「平台语义是否等价」，
> 这个回答「同平台两编译器语法/头文件/ABI 差异如何收口」。
>
> 滚动状态：**第 1 遍（宽而浅）**——初稿；第 2 遍逐条回查库源码；第 3 遍用真实 MinGW 编译错误反查。
> 每遍结束提交一次（message 含 `pass N/3`）。

## 1. 两个编译器（实测版本）

| 项 | MSVC | MinGW |
|---|---|---|
| 版本 | 14.44（VS 2022 Community，`D:\Program Files\Microsoft Visual Studio\2022\Community`） | **g++ 8.1.0**（`D:\MinGW_win64\mingw64\bin\g++.exe`，x86_64-posix-seh） |
| 区分宏 | `_MSC_VER`（≥1900） | `__MINGW32__` / `__MINGW64__`（**`_WIN32` 两边都定义，不能只靠它**） |
| 异常模型 | SEH（x64） | DWARF2（posix-seh 运行时为 SEH，但**对象模型/异常 ABI 不互通**） |
| ABI | MSVC ABI（名字修饰/虚表/异常表） | Itanium ABI（GCC）——**产物不可混链** |
| CRT | `/MD`（UCRT）或 `/MT` | msvcrt/UCRT（`-static-libstdc++` 可静态） |

## 2. 差异全景（16 类，每类给「本项目已/需处置」）

| # | 差异 | MSVC 写法 | MinGW 写法 | 本项目处置 |
|---|---|---|---|---|
| 1 | `min`/`max` 宏 | `<windows.h>` 默认定义宏 | 同 | 已有 `NOMINMAX`（platform 层） |
| 2 | 导出符号 | `__declspec(dllexport/dllimport)` | `__attribute__((visibility("default")))` | 需编译器层统一（本项目当前主要静态链接） |
| 3 | `pid_t`/`ssize_t` | CRT 不提供 `pid_t`（有 `_PID_T_DEFINED` 守卫） | 用 `_PID_T_` 守卫（**已知 net_types.hpp:795 冲突样本**） | 已加 `!defined(__MINGW32__)` 守卫（c7c0660） |
| 4 | 字符串比较 | `_stricmp` | `strcasecmp`/`_stricmp`（MinGW 有兼容层） | 待查（grep） |
| 5 | 链接指令 | `#pragma comment(lib, ...)` | 不支持（需 CMake 链接） | 本项目用 CMake，无此问题 |
| 6 | 64 位整型 | `__int64` | `long long` | 本项目用 `std::int64_t` |
| 7 | 结构体紧凑 | `#pragma pack(push,1)` | `__attribute__((packed))` | 需编译器层宏（若用到） |
| 8 | 强制内联 | `__forceinline` | `__attribute__((always_inline)) inline` | 待查 |
| 9 | 对齐 | `__declspec(align(n))` | `__attribute__((aligned(n)))` | 待查 |
| 10 | 内建函数头 | `<intrin.h>` | `<x86intrin.h>`（GCC） | 已用 `<immintrin.h>`（跨编译器） |
| 11 | CPU 特性检测 | `__cpuid`/`_xgetbv`（intrin） | `__builtin_cpu_supports("sse2")` 等 | **已知 sha1.cpp：MinGW 不支持 `"sha"` 字符串 → 标量回退（50a895b）** |
| 12 | `poll`/`WSAPoll` | winsock2 有 `WSAPOLLFD`+`WSAPoll` | winsock2 **有类型但无函数/无 `<poll.h>`** | 已修：`go2cpp_pollfd` + select 回退（6d7b8bd/abffb6b） |
| 13 | 异常语义 | SEH + `/EHa` | DWARF + `-fexceptions` | 不混链即可 |
| 14 | 头文件顺序 | `windows.h` 前需 `winsock2.h` | 同（`WIN32_LEAN_AND_MEAN`） | 已有 |
| 15 | 运行库 | `/MD` 动态 UCRT | 默认 msvcrt 或 UCRT（`-static-libgcc/-static-libstdc++`） | 构建参数需记录 |
| 16 | 警告/诊断 | `#pragma warning` | `#pragma GCC diagnostic` | 待查 |

## 3. 本项目已遇到的真实 MinGW 错误（阶段 1 第 3 遍的输入）

| 轮 | 错误 | 位置 | 修法 | commit |
|---|---|---|---|---|
| 1 | `__builtin_cpu_supports("sha")` 不可用 | `src/hash/sha1.cpp:68` | MSVC/MinGW 标量回退 | 50a895b |
| 2 | `using pid_t = int` 与 MinGW sys/types 冲突 | `include/go2cpp/platform/net_types.hpp:896` | `!defined(__MINGW32__)` 守卫 | c7c0660 |
| 3 | `WSAPOLLFD` 未声明 | `net_types.hpp` | select 回退 | 4700970 |
| 4 | `::WSAPoll` 未声明 | `net_types.hpp` | MinGW 走 select | f906292 |
| 5 | `PollSocketsOnce` 直接调 WSAPoll | `net_types.hpp:776` | 同上 | 72e1c0f |
| 6 | `struct pollfd` 重定义 | `net_types.hpp:351` | 复用系统类型 | 7fe5bc9 |
| 7 | `<poll.h>` 不存在 | `net_types.hpp` | 不 include | 75525a2 |
| 8 | 系统 poll.h 不存在 | 同上 | 自定义 | abffb6b |
| 9 | `go2cpp_pollfd` 独立类型 | 同上 | select 实现 | 6d7b8bd |
| 10 | `POLLIN` 等事件宏缺失 | `net_types.hpp:372` | 补宏（**未完成，MinGW 暂停**） | 待大任务 4 |

## 4. 阶段 1 滚动计划

- **第 1 遍（进行中）**：本文件 + 每库 `01-<lib>-analysis.md`（≥3 个工业库，真实源码 + file:line）+
  `02-DIFF-MATRIX.md` 初版；
- **第 2 遍**：按 DIFF-MATRIX 逐条回查库源码，补漏/纠错/加 file:line；
- **第 3 遍**：MinGW 真实编译一次，把错误归到矩阵行，补齐未覆盖项并定稿 + `03-DECISION.md`。

## 5. 参考

- `important_docs/platform_diff/00-method.md`（「等价」五维判定方法，可迁移）；
- `docs/longrun/80-platform-a1-principles.md`（依赖顺序 / 差异关在底层 / 能力位显式）；
- `docs/longrun/81-windows-build-status.md`（MSVC 103→0 的历史）。
