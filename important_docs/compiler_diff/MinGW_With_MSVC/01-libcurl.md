# 01 · libcurl：MinGW × MSVC 编译器差异处理

> 分析对象：系统头 `/usr/include/x86_64-linux-gnu/curl/curl.h`、`curl/system.h`（Debian 8.x）
> + 上游 `curl/curl` master（`8.23.1-DEV`，`lib/curl_setup.h` 1680 行，2026-11-18 抓取）
> + 历史 `include/curl/curlrules.h`（tag `curl-7_19_7`，250 行——即材料所称 `curl_rule_01.h`）
> 一句话结论：**一套能力宏 + 一个 setup 头**——业务代码零 `#ifdef`，MSVC 缺的 POSIX 符号在 setup 头统一补。

## ① 用什么宏区分 MSVC vs MinGW

| 宏 | 谁定义 | 在 libcurl 中的位置 | 用途 |
|---|---|---|---|
| `_MSC_VER` | MSVC | `lib/curl_setup.h:85`、`:89`、`:736`、`:1382` | MSVC 分支总开关 |
| `__MINGW32__` | MinGW / MinGW-w64（64 位也定义） | `curl_setup.h:32`、`:78`、`:302`、`:314`、`:1578` | MinGW 分支；版本看 `__MINGW64_VERSION_MAJOR` |
| `__GNUC__` | GCC / MinGW / clang | `curl_setup.h:310`、`:711`、`:721`、`:733` | GCC 系能力探测 |
| `__clang__` | clang（含 clang-cl） | `curl_setup.h:310`、`:711` | 单独区分，避免误走 GCC 分支 |
| `_WIN32` | MSVC **和** MinGW 都定义 | `curl_setup.h:97`、`setup-win32.h:60` | 平台层：Winsock/路径/`_lseeki64` |

关键：`_WIN32` **不能**用来区分两个编译器；`__MINGW32__` 与 `_MSC_VER` 互斥，才是编译器判据。

## ② 差异收在几层

| 层 | 文件:行 | 内容 | 编译器判断 |
|---|---|---|---|
| L1 公开 ABI | `curl/system.h:180-189` / `:350-360` | `curl_off_t`：MinGW `long long`+`PRId64`；MSVC `__int64`+`PRId64`(≥1800)/`"I64d"`(旧) | 分叉 |
| L2 构建配置 | `lib/curl_setup.h:139-141`、`lib/config-win32.h` | `_WIN32` 时 include `config-win32.h` | 平台 |
| L3 平台 setup | `lib/setup-win32.h:60-64`、`:70-84` | `USE_WINSOCK=2`、`windows.h`/`winsock2.h` 顺序 | 平台（Cygwin 例外） |
| L4 编译器能力 | `curl_setup.h:78-95`、`:298-321`、`:730-752`、`:1604-1624` | 版本门槛、printf 属性、noreturn、fallthrough、inline | 集中处 |
| L5 POSIX 兼容 | `curl_setup.h:1224-1243`、`:766-768` | `S_ISREG`/`S_ISDIR`/`STDIN_FILENO`；`sys/time.h` 仅 MinGW | MSVC 缺失项 |
| L6 编译期断言 | `include/curl/curlrules.h:133-184`（7.19.7） | `__curl_rule_01__`..`05` 负数组断言 | 两编译器都跑 |

L6 已从 8.x 移除：master 无 `curlrules.h`，系统 8.x 头里也搜不到 `__curl_rule`/`CURL_STATIC_ASSERT`。
ABI 保障改由 `curl/system.h` 的类型/格式串固定 + 现代 `static_assert`（升级时的迁移点）。

## ③ 对同一平台两编译器的策略

1. **平台先收敛**：`_WIN32` → `USE_WINSOCK=2`（`setup-win32.h:60-64`），MinGW/MSVC 同一网络栈；
   Cygwin 明确排除（`:70-72`「Cygwin 下 Winsock 头绝不能包含」）。
2. **MSVC 缺失的 POSIX 符号集中补**：`S_ISREG`/`S_ISDIR`（`curl_setup.h:1224-1232`）、
   `STDIN_FILENO` 三件套（`:1234-1243`）、`_setmode`（`:1255-1262`）。
3. **格式串按编译器切换并保持 GNU 校验**：MinGW 强制 `"lld"/"llu"`（`:298-307`），
   属性用 `gnu_printf` 而非 `__printf__`（`:314-318`）。
4. **最低版本 fail-fast**：mingw-w64 <3.0 直接 `#error`（`:78-81`）；VS <2010 直接 `#error`（`:85-87`）。
5. **能力宏化，业务代码零裸属性**：`CURL_PRINTF`、`CURL_NORETURN`（`:730-741`）、
   `FALLTHROUGH()`（`:743-752`）、`CURL_INLINE`（`:1604-1624`）、`WARN_UNUSED_RESULT`（`:721-728`）。
6. **同一平台输出同一 ABI**：`curl_off_t` 宽度用断言锁死（7.19.7 `curlrules.h:142-184`），
   类型名与格式串在 `system.h` 分叉，但宽度必须相同。

## ④ 注释里的坑（原文 + file:line）

**坑 1：MinGW 的 printf 是 GNU 语义，MSVC 是 `%I64d`**
> "curl uses its own printf() function internally. It understands the GNU format. Use this format,
> so that it matches the GNU format attribute we use with the MinGW compiler, allowing it to verify
> them at compile-time." — `lib/curl_setup.h:298-301`

坑：把 MSVC 的 `%I64d` 带到 MinGW，`gnu_printf` 编译期检查会报格式错；运行时 `curl_mprintf` 也不认。

**坑 2：`__GNUC__` 存在 ≠ 具备某能力**
> "GCC <4.6 does not support '#pragma GCC diagnostic push' and does not support 'pragma GCC
> diagnostic' inside functions. Use CURL_HAVE_DIAG to guard the above in the curl codebase,
> instead of defined(__GNUC__) || defined(__clang__)." — `lib/curl_setup.h:706-710`

坑：能力判断必须带版本门槛（`:711-714`）；直接 `#ifdef __GNUC__` 会在老 GCC 上炸。

**坑 3：分支顺序是契约**
> "KEEP MSVC THE PENULTIMATE ENTRY" — `curl/system.h:346-348`；
> "KEEP GENERIC GCC THE LAST ENTRY" — `curl/system.h:373-375`

坑：`__MINGW32__` 必须排在 `_MSC_VER` 与 generic GCC 之前（`:180` vs `:350`）；
新编译器插错位置会被 generic GCC 兜底截胡，静默走错分支。

**坑 4：MinGW 的 `basename()` 对非 ASCII 返回错误**
> "Certain Windows implementations are not aligned with what curl expects, so always use the local
> one on this platform. E.g. the mingw-w64 implementation can return wrong results for non-ASCII
> inputs." — `lib/curl_setup.h:1569-1574`

坑：即使 configure 检测到 `HAVE_BASENAME` 也要在 `_WIN32` 下 `#undef`，强制用 curl 自己的实现；
「有该函数」不等于「语义正确」。

**坑 5：负数组断言的报错文案随编译器变**
> "Some of the following compile time checks are based on the fact that the dimension of a constant
> array can not be a negative one. ... The error description wording is compiler dependent"
> — `include/curl/curlrules.h:53-60`（7.19.7）

坑：同一个 ABI 错误，MSVC 报 `negative subscript`/`array size negative`，MinGW 报
`size of array '__curl_rule_01__' is negative`；排障时不能按固定文案 grep。

## ⑤ 本项目可借鉴（3 条）

1. **能力宏集中定义，业务零裸属性**：建 `include/go2cpp/platform/compiler_attrs.hpp`，提供
   `GO2CPP_PRINTF`/`GO2CPP_NORETURN`/`GO2CPP_FALLTHROUGH`/`GO2CPP_INLINE`，替换本项目
   `net_types.hpp` 等处散落的 `__attribute__`/`__declspec`。
2. **格式串统一 `PRId64`**：本项目日志/格式化代码禁用 `%I64d`；用 `<cinttypes>` 的 `PRId64`
   （MinGW 与 MSVC≥2015 都支持），并在 CI 开 `-Wformat`/`/W4` 让两编译器都校验。
3. **最低版本 fail-fast**：在 `compiler.hpp` 用 `#error` 卡住「MinGW-w64 < 3.0 / MSVC < 2015」，
   避免能编过但 ABI 不兼容的静默错误（curl 的 `#error` 是正面样本）。

## ⑥ 核验备注

- 材料所称 `curl_rule_01.h` 实际文件名是 `include/curl/curlrules.h`，`__curl_rule_01__` 是其内部
  的负数组断言（`curlrules.h:142-144`）；`lib/curl_rule_01.h` 在 7.19.7/7.88/master 均 404。
- `curl_setup.h` 行号基于 master `8.23.1-DEV`（`curlver.h:35`）；系统头是 Debian 打包的 8.x，
  两者在 `CURL_DEPRECATED` 等处细节略有差异，引用时已注明文件。
