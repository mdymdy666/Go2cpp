# compiler.hpp 宏层第二波迁移（network / rpc / storage / debug+p2p+error）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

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

## 第三波

- 真树：`/UserData/CodexWorkSpace/Go2cpp`（分支 `feat/isolated`，基线 HEAD `cfda5a5`，收尾 HEAD `18a9a9b`，2026-11-20）
- 范围：`src/hash/**`、`src/compress/**`、`src/network/socket.cpp`、
  `src/network/io_backend_wsa_poll.cpp`、`src/concurrency/context_backend_win32*.cpp`、
  `src/concurrency/context_x64.S`（仅注释层）、`src/os/**`、`src/tools/**`、`src/frame/**`、`src/reflect/**`
- 只读：`include/go2cpp/platform/compiler.hpp`、其他模块（未改）
- 结论：**3 批编译 0 error；替换 10 处（8 个代码位置，crc32 的 3 个 SIMD 头合并为 1 行；另 2 处注释同步）；剩余 6 处裸属性**

### 1. 分批结果

| 批次 | 模块 | 替换 | 编译验证 |
|---|---|---|---|
| 1 | hash（sha256 / sha1 / crc32） | 8 | `ninja -C .build-p204 go2cpp_tests -j8` → 20 步 0 error |
| 2 | compress（deflate_writer.hpp） | 1 | 同上 → 4 步 0 error |
| 3 | concurrency 汇编后端 + network 注释 | 1 代码 + 2 注释 | 同上 → 18 步 0 error；收尾 `no work to do` |

### 2. 替换清单（10 处）

| # | 位置 | 原写法 | 新写法 |
|---|---|---|---|
| 1 | `src/hash/sha256.cpp:24` | `(defined(__GNUC__) \|\| defined(__clang__))` | `(GO2CPP_CC_GCC \|\| GO2CPP_CC_CLANG)` |
| 2 | `src/hash/sha256.cpp:25` | `#include <immintrin.h>` | `#include GO2CPP_INTRIN_HEADER` |
| 3 | `src/hash/sha256.cpp:429` | `#if defined(_MSC_VER)` | `#if GO2CPP_CC_MSVC` |
| 4 | `src/hash/sha1.cpp:38` | `#include <immintrin.h>` | `#include GO2CPP_INTRIN_HEADER` |
| 5 | `src/hash/crc32.cpp:36` | `defined(__GNUC__) \|\| defined(__clang__)` | `GO2CPP_CC_GCC \|\| GO2CPP_CC_CLANG` |
| 6 | `src/hash/crc32.cpp:37` | `<nmmintrin.h>` + `<smmintrin.h>` + `<wmmintrin.h>` | 合并为一行 `#include GO2CPP_INTRIN_HEADER` |
| 7 | `src/compress/deflate_writer.hpp:647` | `#if defined(_MSC_VER)` | `#if GO2CPP_CC_MSVC` |
| 8 | `src/concurrency/context_backend_win32_asm.cpp:67` | `#include <intrin.h>` | `#include GO2CPP_INTRIN_HEADER` |

> 第 6 行含 3 个原头名，故按原写法计为 10 处；按代码行计为 8 行。

注释同步（不计入替换数）：
- `src/hash/sha1.cpp:25`：`替代裸 _MSC_VER / __MINGW32__` → `替代裸编译器身份宏`
- `src/network/io_backend_wsa_poll.cpp:59`：`避免 __MINGW32__ 散落` → `避免裸编译器宏散落`

新增 `compiler.hpp` 显式包含 4 处（不计入替换数）：`sha256.cpp:12`、`crc32.cpp:29`、
`deflate_writer.hpp:37`、`context_backend_win32_asm.cpp:53`（`sha1.cpp:26` 原有）。

后端例外处理：
- `src/network/socket.cpp`：0 处目标宏，未改。
- `src/network/io_backend_wsa_poll.cpp`：仅注释同步，保留 `#if GO2CPP_HAS_POLL` / `#else` 结构。
- `src/concurrency/context_backend_win32_asm.cpp`：仅换宏，保留
  `#if defined(_WIN32) && defined(GO2CPP_FIBER_BACKEND_ASM)` 结构。
- `src/concurrency/context_backend_win32.cpp`：0 处目标宏，未改。
- `src/concurrency/context_x64.S`：0 处目标宏，未改（汇编本体未动）。

### 3. 剩余清单（6 处裸属性 + 3 类保留）

| 位置 | 内容 | 原因 |
|---|---|---|
| `src/hash/sha256.cpp:186`、`:410` | `__attribute__((target("sha,sse4.1")))` | `compiler.hpp` 无 target 多版本属性宏；仅 GCC/Clang 分支可见，02-DIFF-MATRIX §E 判为「保留给 GCC 侧」 |
| `src/hash/sha1.cpp:62` | `GO2CPP_SHA1_SHANI_TARGET __attribute__((target("sha,ssse3,sse4.1")))` | 同上 |
| `src/hash/crc32.cpp:100`、`:107` | `__attribute__((target("sse4.2")))` / `__attribute__((target("sse4.1,pclmul")))` | 同上 |
| `src/concurrency/context_backend_win32_asm.cpp:236` | `__declspec(noinline)` | `compiler.hpp` 无 noinline 宏；本波清单只含 `dllexport`/`dllimport`；该文件属后端例外 |

按设计保留（非编译器身份宏）：
- 平台/架构/特性宏：`_WIN32`、`__x86_64__`、`__i386__`、`_M_ARM64`、`__SSE4_2__`、
  `__PCLMUL__`、`__SSE4_1__`、`__BYTE_ORDER__`（沿用 wave2 口径）。
- 内建函数：`__builtin_cpu_supports` / `__builtin_cpu_init` / `__builtin_ctzll` /
  `__builtin_clzll`。`crc32.cpp` 若改用 `GO2CPP_CPU_SUPPORTS` 会在 MinGW 固定返回 0，
  关闭硬件 CRC 路径（行为/性能变化），故保留。
- `GO2CPP_EXPORT` / `GO2CPP_IMPORT` / `GO2CPP_FORCE_INLINE` / `GO2CPP_ALIGN` /
  `GO2CPP_STRCASECMP`：本波范围内 0 处对应原写法，无需替换。

其余范围内文件（`src/os/**`、`src/tools/**`、`src/frame/**`、`src/reflect/**`）复扫 0 处目标宏，未改。

### 4. 验证记录

- 规定命令：`wsl bash -lc "cd /UserData/CodexWorkSpace/Go2cpp && ninja -C .build-p204 go2cpp_tests -j8"`；
  三批分别 20 / 4 / 18 步，0 error；收尾在 `18a9a9b` 再次执行 → `ninja: no work to do.`
- `cfda5a5..18a9a9b` 仅改 `docs/longrun/98-handoff.md`、`docs/reports/t3/TODO-INDUSTRIAL.md`
  （并行 docs 提交），与本波源码范围无重叠；HEAD 满足 ≥ `cfda5a5`。
- `./.build-p204/go2cpp_hash_test` → `all checks passed`；SHA-256 2032.53 MiB/s、CRC32 18233.28 MiB/s，
  证明 SHA-NI 与 CRC32 硬件路径在 `GO2CPP_INTRIN_HEADER` 替换后仍生效。
- `./.build-p204/go2cpp_compress_test` → `all checks passed (checks=1540)`。
- `./.build-p204/go2cpp_compiler_layer_native_test` → `OK 5 checks, 0 failures`。
- 复扫命令：`grep -rnE '_MSC_VER|__MINGW32__|__declspec\(dllexport\)|__declspec\(dllimport\)|__forceinline|__attribute__\(\(aligned|<intrin\.h>|_stricmp|__GNUC__|__clang__|immintrin\.h'`
  对上述范围 → **0 命中**（剩余项仅 target/noinline 属性，见 §3）。
- `git diff --stat`：6 个代码文件，+15/−12（不含本报告）；未提交（父 agent 未授权 commit）。
- 环境：WSL Linux GCC（`/usr/bin/c++`，Release，`.build-p204`）。Windows/MSVC/MinGW 与 clang-cl
  未在本轮实机复验；`context_backend_win32_asm.cpp` 受 `_WIN32` 守卫，Linux 构建不编译该文件，
  仅做静态审阅。clang-cl 侧 `GO2CPP_CC_MSVC=0`，`sha256` 的 CPUID 分支与 `deflate_writer` 的
  ctz 分支改走 GCC/Clang 路径（clang 支持 `__builtin_ctzll` / `__BYTE_ORDER__`），沿用 wave2 口径。
