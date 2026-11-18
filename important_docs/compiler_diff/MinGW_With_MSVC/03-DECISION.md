# 03 · 决策：为什么走「编译器层」（阶段 2 的依据）

> 状态：**第 1 遍决策**（基于 00-OVERVIEW + 01 五库 + 02-DIFF-MATRIX 实测）。第 2 遍回查后如有变化，
> 在本文件顶部追加修订记录；第 3 遍用真实 MinGW 错误反查确认。

## 1. 差异点计数表（本项目实测，`grep src/ include/`）

| 差异类 | 命中文件 | 命中次数 | 有效差异点（剔除注释/平台后端） | 处置 |
|---|---:|---:|---:|---|
| `_MSC_VER` 分支 | 14 | 20 | ~15（部分在注释） | **编译器层** |
| `__MINGW32__` 补丁 | 2 | 6 | 6（net_types.hpp 集中） | **编译器层** |
| `__declspec` | 2 | 3 | 3 | **编译器层** |
| `<intrin.h>` | 17 | 19 | ~17（多为 SIMD 后端） | 编译器层 + 后端例外 |
| `#pragma comment(lib)` | 1 | 1 | 1 | 删/CMake 链接 |
| `__forceinline` | 0 | 0 | 0 | — |
| `_stricmp` | 0 | 0 | 0 | — |
| `__attribute__` | 16 | 47 | ~40（多为 MinGW/Linux 侧） | **编译器层** |
| `WSAPoll` | 23 | 76 | ~20（多数在注释/后端） | 编译器层 + 后端例外 |
| `pid_t` | 13 | 80 | ~25（多数是使用点，非声明） | **编译器层 typedef** |
| `NOMINMAX` | 11 | 23 | 0（已正确） | 保持 |
| **合计（有效估计）** | — | — | **> 100** | — |

## 2. 决策规则套用

任务书标准：
- 差异点 ≤10 处 → 自由修复；
- 11–40 处且集中 ≤5 模块 → 混合；
- **>40 处或跨 >8 模块 → 强制编译器层**。

本项目实测：**有效差异点 >100、跨 10+ 模块** → **强制编译器层**。

## 3. 决策：新建编译器层

### 3.1 文件
- `include/go2cpp/platform/compiler.hpp`：**只有宏与 typedef，无运行期代码**（可被任何 TU 包含）；
- 例外（允许就地 `#if` 的「平台后端」文件，沿用 `80-platform-a1-principles.md` 的例外条款）：
  - `src/concurrency/context_backend_win32*.cpp`（fiber 汇编）
  - `src/network/socket.cpp`、`src/network/io_backend_wsa_poll.cpp`（Winsock 后端）
  - `src/hash/*.cpp` 的 SHA-NI/AES-NI 内建函数分支
  - `src/platform/*.cpp`（平台实现本体）

### 3.2 宏集（初版，第 2 遍按命中点细化）

| 宏 | 语义 | MSVC | MinGW |
|---|---|---|---|
| `GO2CPP_CC_MSVC` / `GO2CPP_CC_GCC` / `GO2CPP_CC_CLANG` | 编译器身份（**唯一真相**，业务代码禁止裸 `_MSC_VER`） | 1/0/0 | 0/1/0 |
| `GO2CPP_EXPORT` / `GO2CPP_IMPORT` | 符号可见性 | `__declspec(dllexport)` | `__attribute__((visibility("default")))` |
| `GO2CPP_FORCE_INLINE` | 强制内联 | `__forceinline` | `__attribute__((always_inline)) inline` |
| `GO2CPP_ALIGN(n)` | 对齐 | `__declspec(align(n))` | `__attribute__((aligned(n)))` |
| `GO2CPP_PACKED` | 紧凑 | `#pragma pack` 包装宏 | `__attribute__((packed))` |
| `GO2CPP_STRCASECMP` | 大小写不敏感比较 | `_stricmp` | `strcasecmp` |
| `GO2CPP_CPU_SUPPORTS(x)` | CPU 特性 | `__cpuid` 封装 | `__builtin_cpu_supports`（MinGW 8.1 不支持 `"sha"` → 返回 0） |
| `GO2CPP_HAS_POLL` | 平台 poll 可用性 | winsock2 `WSAPoll` | 0（用 select 回退） |
| `GO2CPP_PID_T_DEFINED` | pid_t 已定义守卫 | MSVC：需自定义 | MinGW：`_PID_T_` 系统已有 |
| `GO2CPP_INTRIN_HEADER` | 内建函数头 | `<intrin.h>` | `<x86intrin.h>` |

### 3.3 迁移顺序（阶段 2 第 1 遍）

1. 新建 `compiler.hpp` + 单元测试（`tests/platform/test_compiler_layer.cpp`：宏在四组合下自洽）；
2. **net_types.hpp 先迁移**（本轮 10 个 MinGW 错误的集中地）：`GO2CPP_CC_*` + `GO2CPP_PID_T_DEFINED` +
   `GO2CPP_HAS_POLL`；
3. 按 02-DIFF-MATRIX 的模块顺序滚动（platform → network → hash → concurrency → 其余）；
4. 每步「双编译器编译一次」+ 回扫 `_MSC_VER`/`__declspec`/`<intrin.h>`/`#pragma comment` 残留。

### 3.4 红线（强制）

- 不许为过 MinGW 降低 MSVC 能力（禁 `#if 0`、禁删功能、禁静默跳过）；
- 不支持的能力 → `kPlatformUnsupported` 或编译期 `#error` + 文档；
- 业务层零裸 `_MSC_VER`/`__MINGW32__`（编译器层与后端例外之外）。

## 4. 五库手法映射（01 分析 → 本项目）

| 库 | 手法 | 本项目采用 |
|---|---|---|
| Boost.Config | 5 层正交（身份/平台/编译器/收尾） | 编译器层 = 身份 + 能力宏两层 |
| fmt | 能力探测优先、身份仅黑名单 | `GO2CPP_CPU_SUPPORTS`/`GO2CPP_HAS_POLL` 走能力判定 |
| SQLite | 平台优先，`os_win.c` 零编译器分支 | 平台后端例外文件（socket/io_backend） |
| libcurl | `curl_setup.h` 单头集中能力宏 | `compiler.hpp` 单头集中 |
| OpenSSL | 只认 `_WIN32` + 标准版本，2 处 `_MSC_VER` | 尽量只认 `_WIN32` + 能力位 |
