# 02 · 差异点 × 本项目模块（DIFF-MATRIX，第 1 遍初版）

> 状态：**第 1 遍（宽而浅）**。来源：00-OVERVIEW 的 16 类差异 + 01 各库分析 + 本项目真实编译错误。
> 第 2 遍逐条回查库源码；第 3 遍用 MinGW 真实编译错误反查补齐。

## A. 本项目宏使用统计（阶段 1 第 1 遍实测，`grep src/ include/`）

| 模式 | 命中文件数 | 命中次数 | 说明 |
|---|---:|---:|---|
| `_MSC_VER` | 14 | 20 | |
| `__MINGW32__` | 2 | 6 | |
| `__declspec` | 2 | 3 | |
| `intrin.h` | 17 | 19 | |
| `pragma comment` | 1 | 1 | |
| `__forceinline` | 0 | 0 | |
| `_stricmp` | 0 | 0 | |
| `__attribute__` | 16 | 47 | |
| `WSAPoll` | 23 | 76 | |
| `pid_t` | 13 | 80 | |
| `NOMINMAX` | 11 | 23 | |


## B. 矩阵：差异点 → 本模块处置

| # | 差异点 | 本项目受影响位置（代表） | 处置手法 | 状态 |
|---|---|---|---|---|
| 1 | `_MSC_VER` 分支 | 见上表统计（需第 2 遍逐文件归类） | 统一编译器层 `detail/compiler.hpp`（Boost 式）或就地 `#if` | 待第 2 遍 |
| 2 | `__MINGW32__` 补丁 | `include/go2cpp/platform/net_types.hpp`（10 处，本轮已加） | **归一宏**（`GO2CPP_CC_MSVC`/`GO2CPP_CC_GCC`）+ 平台层收口（参照 fmt 的「能力优先」） | 部分（MinGW 暂停） |
| 3 | `__declspec(dllexport/import)` | 待 grep 归类 | 编译器层 `GO2CPP_EXPORT` 宏 | 待第 2 遍 |
| 4 | `<intrin.h>` | 待 grep 归类 | 统一 `<immintrin.h>` 或编译器层包装 | 待第 2 遍 |
| 5 | `#pragma comment(lib)` | 待 grep 归类（预期 0：本项目用 CMake） | 无（CMake 链接） | 待确认 |
| 6 | `__forceinline` | 待 grep 归类 | 编译器层 `GO2CPP_FORCE_INLINE` | 待第 2 遍 |
| 7 | `_stricmp` | 待 grep 归类 | 编译器层 `GO2CPP_STRCASECMP` | 待第 2 遍 |
| 8 | `__attribute__` | 待 grep 归类（MinGW/Linux 侧大量） | 编译器层 `GO2CPP_ALIGN/GO2CPP_PACKED/GO2CPP_DEPRECATED` | 待第 2 遍 |
| 9 | `WSAPoll` / `poll` | `net_types.hpp`（3 处，已修路径） | `go2cpp_pollfd` + select 回退（MinGW） | 部分（POLLIN 宏未完成） |
| 10 | `pid_t` / `ssize_t` | `net_types.hpp:896`（已加 `!defined(__MINGW32__)` 守卫） | 编译器层 typedef + 守卫统一 | 部分 |
| 11 | `NOMINMAX` / min-max 宏 | platform 层已有 | 保持 | ✅ |
| 12 | CPU 特性检测（`__builtin_cpu_supports`） | `src/hash/sha1.cpp:68`（已加标量回退） | 编译器层 `GO2CPP_CPU_SUPPORTS_SHA` | 部分 |

## C. 第 2 遍待办（deep pass）

1. 逐文件归类 `__MSC_VER`/`__declspec`/`<intrin.h>`/`__forceinline`/`_stricmp` 的命中点（上表空白列）；
2. 对每处给出「改哪行 + 用什么宏」；
3. 与 01 各库的「可借鉴手法」对齐（Boost 5 层 / fmt 能力优先 / SQLite 顶部集中 / libcurl 单头收口 / OpenSSL 配置层）。

## D. 第 3 遍输入（MinGW 真实编译错误）

待 `03-DECISION.md` 定稿后，用 MinGW 8.1.0 对 HEAD 编译一次，把每条错误映射到本矩阵行；未覆盖项补行。
