# compiler.hpp 宏层第二波迁移（network / rpc / storage / debug+p2p+error）

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（分支 `feat/isolated`，基线 HEAD `b06acb3`，2026-11-20）
- 范围：`src/network/**`、`include/go2cpp/network/**`、`src/rpc/**`、`include/go2cpp/rpc/**`、
  `src/storage/**`、`include/go2cpp/storage/**`、`src/debug/**`、`src/p2p/**`、`src/error/**`
- 只读：`include/go2cpp/platform/compiler.hpp`、`src/concurrency/**`、`cmake/**`（未改）
- 结论：**4 批编译 0 error；替换 11 处（代码条件/头/能力宏）；剩余 3 处代码 + 1 处注释**

## 1. 分批结果

| 批次 | 模块 | 替换 | 编译验证 |
|---|---|---|---|
| 1 | network（含 socket/io_backend 后端例外） | 0 | `ninja -C .build-p204 go2cpp_tests -j8` → 0 error（无源码改动） |
| 2 | rpc | 0 | 同上 → 0 error（无源码改动） |
| 3 | storage | 8 | `ninja -C .build-p204 go2cpp_kv go2cpp_storage_cross_test -j8` → 19 步 0 error |
| 4 | debug / p2p / error | 3 | `ninja -C .build-p204 go2cpp_tests go2cpp_p2p -j8` → 6 步 0 error |

> 说明：`go2cpp_tests` 不链接 `go2cpp_kv`/`go2cpp_p2p`，故第 3/4 批额外编译实际承载目标；
> 收尾仍执行规定命令 `ninja -C .build-p204 go2cpp_tests -j8`（no work to do，0 error）。

## 2. 替换清单（11 处）

### 批次 3 · storage（8 处，+2 处注释同步）
| # | 位置 | 原写法 | 新写法 |
|---|---|---|---|
| 1 | `src/storage/format.hpp:19` | `#if defined(__x86_64__) && (defined(__GNUC__) \|\| defined(__clang__))` | `#if defined(__x86_64__) && (GO2CPP_CC_GCC \|\| GO2CPP_CC_CLANG)` |
| 2 | `src/storage/format.hpp:20` | `#include <immintrin.h>` | `#include GO2CPP_INTRIN_HEADER` |
| 3 | `src/storage/format.hpp:225` | `#if defined(_MSC_VER)` | `#if GO2CPP_CC_MSVC` |
| 4 | `src/storage/format.hpp:235` | `#if defined(_MSC_VER)` | `#if GO2CPP_CC_MSVC` |
| 5 | `src/storage/format.hpp:299` | `#if defined(__x86_64__) && (defined(__GNUC__) \|\| defined(__clang__))` | `#if defined(__x86_64__) && (GO2CPP_CC_GCC \|\| GO2CPP_CC_CLANG)` |
| 6 | `src/storage/format.hpp:347` | `__builtin_cpu_supports("avx2")` | `GO2CPP_CPU_SUPPORTS("avx2")` |
| 7 | `src/storage/wal.cpp:20` | `#include <nmmintrin.h>` | `#include GO2CPP_INTRIN_HEADER` |
| 8 | `src/storage/wal.cpp:130` | `__builtin_cpu_supports("sse4.2")` | `GO2CPP_CPU_SUPPORTS("sse4.2")` |

注释同步（不计入替换数）：`format.hpp:214`、`format.hpp` 的 CpuHasAvx2 注释；`__builtin_cpu_supports` → `GO2CPP_CPU_SUPPORTS`。

### 批次 4 · debug / p2p（3 处）
| # | 位置 | 原写法 | 新写法 |
|---|---|---|---|
| 9 | `src/debug/debug_dump.cpp:1592` | `#if defined(__GNUC__) && !defined(__clang__)` | `#if GO2CPP_CC_GCC` |
| 10 | `src/debug/debug_dump.cpp:1826` | 同上 | `#if GO2CPP_CC_GCC` |
| 11 | `src/p2p/p2p_channel.cpp:54` | `#if defined(_MSC_VER)` | `#if GO2CPP_CC_MSVC` |

新增 include 4 处（不计入替换数）：`format.hpp:17`、`wal.cpp:12`、`debug_dump.cpp:13`、`p2p_channel.cpp:28`。

## 3. 剩余清单（M=3 代码 + 1 注释）

| 位置 | 内容 | 原因 |
|---|---|---|
| `src/storage/format.hpp:323` | `__attribute__((target("avx2")))` | compiler.hpp 无 target 多版本属性宏；02-DIFF-MATRIX §E 标注「保留给 GCC 侧」；该块仅 GCC/Clang 编译，MSVC 不可见 |
| `src/storage/wal.cpp:100` | `__attribute__((target("sse4.2")))` | 同上（SSE4.2 多版本函数属性） |
| `src/network/websocket.cpp:33` | `#include <emmintrin.h>`（`#if defined(__SSE2__)`） | 02-DIFF-MATRIX §E 判为「后端例外（保留 #if）」；SSE2 SIMD 后端，非 `<intrin.h>`，无对应能力宏 |
| `src/network/io_backend_wsa_poll.cpp:59` | 注释提及 `__MINGW32__` | 仅注释，非代码；该文件已全部走 `#if GO2CPP_HAS_POLL`（3 处） |

- 后端例外 `src/network/socket.cpp`、`src/network/io_backend_wsa_poll.cpp`：**0 处裸编译器宏**；
  `io_backend_wsa_poll.cpp` 保留 `#if`，宏已换为 `GO2CPP_HAS_POLL`（本波未再改）。
- 平台/架构宏按设计保留：`_WIN32`（平台层）、`__x86_64__`/`__i386__`/`__SSE2__`（架构/特性），
  不属于 `_MSC_VER`/`__MINGW32__`/`__declspec`/`<intrin.h>`/`__attribute__` 编译器身份宏。
- `src/p2p/turn_server.cpp` 的 `::WSAPoll` 属平台 API 分支（`#if defined(_WIN32)`），
  改成 `GO2CPP_HAS_POLL` 会改变 MinGW 行为（select 回退 FD_SETSIZE=64），按「不改逻辑」保留。

## 4. 验证记录

- `grep -rnE '_MSC_VER|__MINGW32__|__declspec|__attribute__|<intrin\.h>|__builtin_cpu_supports'`
  上述 4 模块 → 剩余仅 `format.hpp:323`、`wal.cpp:100`（target 属性）与 `io_backend_wsa_poll.cpp:59`（注释）。
- `./.build-p204/go2cpp_storage_cross_test` → `checks=1872 failures=0`，`RESULT: PASS`。
- `git diff --stat`：4 文件，+18/−13；未提交（父 agent 未授权 commit）。
- 语义说明：`GO2CPP_CPU_SUPPORTS` 在 MinGW 按 03-DECISION §3.2 固定返回 0，
  storage 的 AVX2/SSE4.2 硬件路径在 MinGW 回退标量，输出不变（性能差异已由决策接受）。
- 环境：验证构建为 WSL Linux GCC（`/usr/bin/c++`，Release，`.build-p204`）；MSVC/MinGW 未在本轮实机复验。
- clang-cl：`GO2CPP_CC_MSVC=0`，`p2p_channel`/`format.hpp` 的 bswap 分支改走 `__builtin_bswap*`（clang-cl 支持，等价）；按 02-DIFF-MATRIX 指定未改用 `GO2CPP_CC_MSVC_SYNTAX`。
