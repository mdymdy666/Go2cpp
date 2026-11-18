# 01 · OpenSSL：MinGW × MSVC 编译器差异处理

> 分析对象：系统 `/usr/include/openssl/e_os2.h`（OpenSSL 3.0.13，307 行）、
> `/usr/include/x86_64-linux-gnu/openssl/configuration.h`、`opensslconf.h`
> 交叉核对：`openssl/openssl` master 的 `include/openssl/e_os2.h`（306 行，2026-11-18 抓取）
> 一句话结论：**只认 OS 与标准版本，几乎不认编译器品牌**——全文件仅 2 处 `_MSC_VER`，且都是旧版兜底。

## ① 用什么宏区分 MSVC vs MinGW

| 宏 | 谁定义 | 在 OpenSSL 中的位置 | 用途 |
|---|---|---|---|
| `_WIN32` / `_WIN64` | MSVC **和** MinGW 都定义 | `e_os2.h:60-71`、`:187` | OS 判定（→`OPENSSL_SYS_WIN32/WIN64`） |
| `__CYGWIN__` | Cygwin | `e_os2.h:57-58` | 单独归为 `OPENSSL_SYS_WIN32_CYGWIN` |
| `_MSC_VER` | MSVC | `e_os2.h:238`、`:272` | 仅旧版 stdint / C 模式 inline 兜底 |
| `__GNUC__` | GCC / MinGW | `e_os2.h:271`、`:290`、`:297` | 属性与 `__inline__` |
| `__STDC_VERSION__` | C 编译器 | `e_os2.h:207`、`:267`、`:287` | C99/C11 优先于编译器品牌 |

要点：MinGW **没有专门分支**。它定义 `_WIN32` 走 Windows OS 分支，同时定义 `__GNUC__`/C99
走通用属性分支——OpenSSL 靠「标准版本优先」自然覆盖 MinGW。

## ② 差异收在几层

| 层 | 文件:行 | 内容 | 编译器判断 |
|---|---|---|---|
| L1 OS 检测 | `e_os2.h:43-85` | UEFI/Cygwin/`_WIN32`/`_WIN64` → `OPENSSL_SYS_*` | 只看 OS |
| L2 导出 | `e_os2.h:176-182` | `OPENSSL_OPT_WINDLL` → `__declspec(dllexport/dllimport)` | 由构建宏决定 |
| L3 基础类型 | `e_os2.h:187-200` | `ossl_ssize_t`：`_WIN64`→`__int64`/`_I64_MAX`，否则 `int`；非 Windows→`ssize_t` | 平台 |
| L4 旧 MSVC 兜底 | `e_os2.h:238-255` | `_MSC_VER<1600` 手写 `int8_t`..`uint64_t`（无 stdint.h） | 仅老 MSVC |
| L5 关键字/属性 | `e_os2.h:265-300` | `ossl_inline`/`ossl_noreturn`/`ossl_unused` | C 版本优先 |
| L6 配置头 | `configuration.h`、`opensslconf.h` | `OPENSSL_NO_*`、版本号 | **零编译器分支**（grep 验证） |

`configuration.h`/`opensslconf.h` 中 `MINGW|_MSC_VER|MSVC` 匹配数均为 0——配置层完全按
「功能开关」组织，不按编译器组织。

## ③ 对同一平台两编译器的策略

1. **OS 宏优先**：`_WIN32`→`OPENSSL_SYS_WIN32`→`OPENSSL_SYS_WINDOWS`（`e_os2.h:60-85`），
   MinGW 与 MSVC 共用同一 Windows 代码路径；`__CYGWIN__` 先判，避免被当成 `_WIN32`。
2. **标准版本优先于编译器品牌**：C99 有 `inline` 就不看编译器（`:267-269`）；
   C11 有 `_Noreturn` 就不看编译器（`:287-288`）。
3. **老 MSVC 才特判**：`_MSC_VER<1600` 手写 stdint（`:238-255`），master 已删除该段——
   说明「支持底线抬高后，编译器特判应当删除」。
4. **MSVC 的 C 模式用 `__inline`**：`#elif defined(_MSC_VER) → ossl_inline __inline`（`:272-278`）。
5. **导出宏交给构建**：`OPENSSL_OPT_WINDLL` 由构建系统定义，代码不判 `_MSC_VER`
   （`:92-99`、`:176-182`）。
6. **MinGW 不特判**：全文件没有 `__MINGW32__`；MinGW 走 `__GNUC__` 通用分支（`:271`、`:290`、`:297`）。

## ④ 注释里的坑（原文 + file:line）

**坑 1：MSVC 的 C 模式没有 `inline` 关键字**
> "Visual Studio: inline is available in C++ only, however __inline is available for C, see
> http://msdn.microsoft.com/en-us/library/z8y1yy88.aspx" — `e_os2.h:274-277`

坑：`ossl_inline` 在 C++ 下恒为 `inline`（`:282-283`），只有「C 且非 C99」才走
`__inline`。本项目是 C++，看似无关；但公开头若被 C 翻译单元包含，裸 `inline` 会在老 MSVC 上炸。

**坑 2：`ossl_noreturn` 在 MSVC 下是空的**
> `#elif defined(__GNUC__)` → `__attribute__((noreturn))`；`#else` → 空 — `e_os2.h:286-293`

坑：MSVC 分支**没有** `__declspec(noreturn)` 兜底（不像 curl 的 `CURL_NORETURN`，
`curl_setup.h:736-737`）。MSVC 下编译器不知道函数不返回，优化与「缺少 return」警告都会失真。

**坑 3：`ossl_unused` 只对 GCC 生效**
> "ossl_unused: portable unused attribute for use in public headers" — `e_os2.h:295-300`
> 实现是 `#if defined(__GNUC__)` → `__attribute__((unused))`，`#else` → 空。

坑：名为 portable，实际 MSVC 下是空宏；靠它压 `-Wunused` 的代码在 MSVC 上要另想办法
（`(void)x` 或 `/wd`）。

**坑 4：Cygwin 是「像 Windows 但不是 `_WIN32`」的第三平台**
> "For 32 bit environment, there seems to be the CygWin environment and then all the others that
> try to do the same thing Microsoft does..." — `e_os2.h:43-46`

坑：检测顺序必须先 `__CYGWIN__`（`:57-58`）再 `_WIN32`（`:60`）；curl 的
`setup-win32.h:70-72` 也强调「Cygwin 下 Winsock 头绝不能包含」。把 Cygwin 当 MinGW/MSVC 会错。

**坑 5：`__owur` 默认不生效**
> `#if defined(UNUSEDRESULT_DEBUG)` → `__attribute__((__warn_unused_result__))`，否则空
> — `e_os2.h:213-217`

坑：默认构建没有「忽略返回值」警告；MSVC 也没有对应 `_Check_return_`。安全相关 API 的
返回值检查不能依赖这个宏。

## ⑤ 本项目可借鉴（3 条）

1. **公开头只依赖 `_WIN32` + 标准版本宏，不按编译器品牌分叉**：本项目 `include/go2cpp/` 下的
   公共头应坚持「OS 宏 + `__cplusplus`/标准版本」；`__declspec(dllexport)` 收进构建宏
   （OpenSSL 的 `OPENSSL_OPT_WINDLL` 模式），静态链接时零改动。
2. **`noreturn`/`format` 必须有 MSVC 兜底**：不要学 `ossl_noreturn` 的「MSVC 留空」；C++ 项目
   直接用标准属性 `[[noreturn]]`、`[[nodiscard]]`（MSVC 2015+/GCC 都支持），比
   `__attribute__`/`__declspec` 双写更稳。
3. **`ssize_t` 类平台类型集中定义**：仿 `ossl_ssize_t` 的 `_WIN64` 分支（`e_os2.h:187-200`），
   把本项目 `net_types.hpp` 里的 `pid_t`/`ssize_t`/`socklen_t` 收敛到单个 `platform/types.hpp`，
   并保留「Windows 无 `ssize_t`」的显式注释。

## ⑥ 核验备注

- 系统 OpenSSL 3.0.13；master 已删除 `_MSC_VER<1600` 的 stdint 兜底（master `e_os2.h` 306 行中
  无该段），说明「老编译器支持下线后，特判要同步删除」。
- 本机 `/usr/include/openssl/opensslconf.h` 不存在，实际在
  `/usr/include/x86_64-linux-gnu/openssl/`；两文件均无 `MINGW|_MSC_VER|MSVC` 匹配。
- `e_os2.h` 行号以系统 3.0.13（307 行）为准；master 行号略前移（如 `ossl_inline` 在 master
  `:251-270`，系统 `:265-284`），引用时已按系统版本标注。
