# 10 · 构建与链接

> **覆盖**：`dlopen`/`dlsym`/`LD_PRELOAD`/`RTLD_*`、符号可见性与导出、`/utf-8`、CRT（`/MT` vs `/MD`、`ssize_t`）、警告与优化选项、静态库 vs DLL、`dumpbin /imports`
> **判定标准**：见 [00-method.md](00-method.md)
> **本项目最痛的坑**：① 缺 `/utf-8` → 中文注释按 GBK 解析，`fec_controller.hpp:129` 报「语法错误: return」并连锁崩到 `corecrt.h`，**595 条 `error C`**（`docs/plans/windows-autopilot.md:22`）；② `WINDOWS_EXPORT_ALL_SYMBOLS` **不导出数据符号** → `hash::IEEETable` 等三张 `extern const` 表 `LNK2001`。

## 0. 一页结论

| 能力 | 判定 | Windows 等价 / 结论 | 最低版本 |
|---|---|---|---|
| `dlopen` | **近似等价** | `LoadLibraryExW`（先 UTF-8→UTF-16）；搜索顺序与 `dlerror` 不同（§1） | Win2000 / XP |
| `dlsym` | **近似等价** | `GetProcAddress`（返回 `FARPROC`，需转函数指针；名字必须是导出名） | Win2000 |
| `dlerror` / `dlclose` | **近似等价** | `GetLastError`+`FormatMessageW` / `FreeLibrary` | Win2000 |
| 加载 `.so` | **不可能** | PE 加载器只认 PE/COFF；`.so` 改名后仍 `ERROR_BAD_EXE_FORMAT`(193) | —— |
| 库搜索顺序 | **近似等价** | 默认顺序不同；`LOAD_WITH_ALTERED_SEARCH_PATH` / `AddDllDirectory` 可收紧 | XP / Win8+（Win7 需 KB2533623） |
| `RTLD_NOW` | **等价** | PE 无懒绑定，导入表在加载期全部解析（`-Wl,-z,now` 无需对应物） | —— |
| `RTLD_NODELETE` | **等价** | `GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN)` | XP |
| `RTLD_NEXT` | **不可能** | 无「调用者模块」概念 | —— |
| `LD_PRELOAD` | **不可能等价**（架构级） | 无环境变量级拦截；只能 IAT/inline hook | —— |
| 符号默认导出 | **近似等价** | `WINDOWS_EXPORT_ALL_SYMBOLS`（**仅函数**）/ `__declspec(dllexport)` / `.def` | VS2015+ |
| 数据符号导出 | **不可能等价**（自动导出） | 必须 `dllexport` 或 `.def` 的 `DATA` | —— |
| `-Wall -Wextra -Wpedantic` | **等价** | `/W4 /permissive-` | VS2017 15.5（`/permissive-`） |
| `-O2` / `-Werror` | **等价** | `/O2` / `/WX` | 全版本 |
| `/utf-8` | **必须** | 源文件 UTF-8 无 BOM 时的唯一正确选项 | VS2015（19.0） |
| `ssize_t` | **近似等价** | `typedef SSIZE_T ssize_t`（`net_types.hpp:159`） | 全版本 |
| 静态 vs 动态库 | **工程选择（非语义判定）** | 本项目 MSVC 下 `BUILD_SHARED_LIBS=OFF` | —— |

## 1. `dlopen` / `dlsym`：能加载，但要换扩展名与搜索策略

**判定**：`dlopen`/`dlsym` = **近似等价**（搜索顺序、错误域与导出规则有差异，见 §1 表）；加载 `.so` = **不可能等价**（PE 格式限制）；搜索顺序 = **近似等价**。

```cpp
// Linux:  void* h = dlopen("libfoo.so", RTLD_NOW | RTLD_LOCAL);
HMODULE h = ::LoadLibraryExW(L"foo.dll", nullptr,
                             LOAD_WITH_ALTERED_SEARCH_PATH);   // XP+
if (h == nullptr) { DWORD e = ::GetLastError(); /* 126/127/193 */ }

// Linux:  void* p = dlsym(h, "foo_init");
auto p = reinterpret_cast<FooInitFn>(::GetProcAddress(h, "foo_init"));  // Win2000+
```

| 项 | Linux | Windows | 差异 |
|---|---|---|---|
| 关闭 / 错误 | `dlclose` / `dlerror()` 字符串 | `FreeLibrary` / `GetLastError()` 数值 | 都是引用计数；错误需 `FormatMessageW` 组串（libuv `dl.c:uv__dlerror`） |
| 取符号 | `dlsym(h, name)` | `GetProcAddress(h, name)` | 名字必须是导出名（C++ 需 `extern "C"` 或 `.def` 别名） |
| 错误码 | `dlerror` 文本 | `ERROR_MOD_NOT_FOUND`(126) / `ERROR_PROC_NOT_FOUND`(127) / `ERROR_BAD_EXE_FORMAT`(193) | 不同域，不能直接比较 |

**`.so` 不能加载**：`LoadLibraryW(L"libfoo.so")` 会按字面去找并解析头部，ELF 的 `\x7fELF` 直接被 PE 加载器拒绝 → 193。根因是**格式**不是扩展名；`LoadLibraryW(L"foo")` 会自动补 `.dll`，`L"foo.so"` 不会补。移植必须**重新产出 DLL**，不能改名。

**搜索顺序不同**：`LoadLibraryEx(name,NULL,0)`（SafeDllSearchMode 默认开）＝已加载模块 → 应用目录 → 系统目录 → 16 位目录 → Windows 目录 → **当前目录** → `PATH`；
`dlopen` ＝ `DT_RPATH` → `LD_LIBRARY_PATH` → `DT_RUNPATH` → `ld.so.cache` → `/lib`、`/usr/lib`。
`LD_LIBRARY_PATH` 那套「指定目录优先」在 Windows 默认**不存在**，`PATH` 上同名 DLL 可能抢先加载（DLL 劫持）。做法：插件用 `LOAD_WITH_ALTERED_SEARCH_PATH`（从被加载 DLL 自己的目录找，libuv `src/win/dl.c:42`）；系统 DLL 用 `LOAD_LIBRARY_SEARCH_SYSTEM32`（Win8+；Win7 需 KB2533623，curl 用 `GetProcAddress(kernel32,"AddDllDirectory")` 探测，`lib/system_win32.c:206`）；绝不依赖当前目录。

**两个细节**：`FARPROC` → 函数指针在 Windows 实践上经 `uintptr_t`（libuv `dl.c:67`）；`LoadLibrary` 在 `DllMain` 里调用会死锁（加载器锁），DllMain 内禁止加载/等待。

## 2. `LD_PRELOAD` 透明拦截：**架构级不可能**

**Linux 语义**：`LD_PRELOAD` 让动态链接器在解析**任何**模块的未定义符号时优先绑定预载库；配合 `dlsym(RTLD_NEXT)` 取回原函数。前提是**所有调用都经过 PLT 动态符号解析**，且加载器允许替换全局符号。

**Windows 为什么没有**：PE 导入表在**加载期**被解析成 IAT 中的绝对地址，**没有运行期符号解析器**可插入；没有按进程设置符号搜索顺序的机制（`AppInit_DLLs` 已废弃且只对 user32 加载的进程生效）；没有「调用者的模块」概念。

| 手段 | 能拦什么 | 拦不住什么 |
|---|---|---|
| IAT hook（改导入表项） | 目标模块**静态导入**的函数 | 运行期 `GetProcAddress` 取得的指针；已内联的调用 |
| inline hook（改函数头 5 字节） | 任何通过该入口的调用 | 直接 syscall（绕过 `ntdll`）；带校验的保护 |
| Detours / MinHook | 上述两者的工程化封装 | 同上；需每进程注入，稳定性与杀软兼容性差 |

**关键结论**：即使做了 hook，**`GetProcAddress` 动态解析路径仍然绕过**——而本项目自己的加载器（§1）正是走 `GetProcAddress`。所以「透明拦截」在 Windows 上**不可能与 `LD_PRELOAD` 等价**，不是「难做」。

**本项目现状**：

| 项 | 事实 |
|---|---|
| Linux 实现 | `src/network/hook.cpp`（约 2979 行，`dlsym(RTLD_NEXT)` 拦截 `read`/`write`/`recv`/`send` 等） |
| Windows stub | `src/network/hook_win32_stub.cpp`（57 行，`#if !defined(__linux__)`；`enabled()` 恒 `false`，全部 op 返回 false） |
| 构建开关 | `CMakeLists.txt:50` MSVC 下 `GO2CPP_BUILD_HOOK=OFF`（`:47-49` 是注释）；`cmake/Go2CppModules.cmake:23` 有「hook 必须 SHARED」的 `FATAL_ERROR` 守卫 |
| **已修（P0-1）** | 旧实现（`cmake/Go2CppModules.cmake:355` 时代）：外层 Linux 条件 + 内层不可达 `if(WIN32)`；现在 `cmake/Go2CppModules.cmake:369-401` 把 Windows 分支提到外层，**Windows 恒建 stub 目标**（`enabled()` 恒 false） |
| 同类牺牲品 | relay 墙钟垫片 `go2cpp_relay_fake_clock`（`LD_PRELOAD` 注入）：`cmake/Go2CppRelayHubLease.cmake:87-98` 只在 `NOT MSVC` 下构建，`relay_lease_clockjump` 用例 Windows 上**不注册** |

**判定**：`LD_PRELOAD` = **不可能等价**；`hook` 模块 = **显式拒绝（模式 C）**——`enabled()==false` 是能力位，不是 `ENOSYS` 占位。
**调用方适配**：Windows 上必须用显式异步 API（`AsyncRead`/`AsyncWrite`），不能依赖「同步调用自动 fiber 化」。

## 3. 符号可见性：GCC 全导出 vs MSVC 白名单

| 项 | Linux（GCC/Clang） | Windows（MSVC） |
|---|---|---|
| 默认 | 所有非 `static` 符号进 `.dynsym`（`-fvisibility=default`） | **默认不导出**，DLL 外不可见 |
| 导出方式 | 默认即可；`visibility("hidden")` 反选 | `__declspec(dllexport)` / `.def` 的 `EXPORTS` / `/EXPORT:name` |
| 数据符号 | 同样默认导出 | **必须显式**（见下） |
| 名字修饰 | Itanium ABI | MSVC 修饰（`?foo@@YAXXZ`）；`extern "C"` 才稳定 |

`CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS=ON`（本项目 `CMakeLists.txt:36`）会扫描目标文件，为**所有全局函数**生成 `.def` 并传给链接器；**它不导出数据符号**（CMake 文档：「Global data symbols must be explicitly exported」）。
本项目 `include/go2cpp/hash/crc32.hpp:184` 的 `extern const Table IEEETable;`（定义在 `src/hash/crc32.cpp:45-47`，共 `IEEETable`/`CastagnoliTable`/`KoopmanTable` 三张）因此全部缺失 → `LNK2001`（`windows-autopilot.md:25` 的 M4）。

**判定**：函数导出 = **近似等价**（`WINDOWS_EXPORT_ALL_SYMBOLS` 兜底）；数据符号导出 = **不可能等价**（自动导出这条路走不通）——除非改 `inline` 变量（C++17）或手写 `.def` 的 `DATA`。

四条出路（按推荐度）：
1. **C++17 `inline` 变量**（最优）：`inline const Table IEEETable = MakeTable(IEEE);` 放头文件，链接器合并同一实体，DLL 边界不再需要导出数据（前提：`MakeTable` 可在动态初始化期调用，当前实现即如此）。
2. **静态库**（本项目选择，见 §7）：没有导入/导出边界。
3. **`.def` 手写**：`EXPORTS IEEETable DATA`——精确但要人工维护，且符号名受修饰影响。
4. **`dllexport` 宏体系**：`GO2CPP_API` = `__declspec(dllexport)`/`dllimport` + `__attribute__((visibility("default")))`；一次投入大，跨平台最干净。

> 反模式：靠 `WINDOWS_EXPORT_ALL_SYMBOLS` 导出全部函数——内部辅助函数也暴露，名字修饰不稳定，`GetProcAddress` 仍需 `extern "C"`。

## 4. `/utf-8`：**必须加**，且加一次管全部 TU

| 项 | 事实 |
|---|---|
| MSVC 默认 | 源文件按**系统 ANSI 代码页**解析（中文 Windows = CP936/GBK）；无 BOM 的 UTF-8 被误读 |
| 本项目实测 | `fec_controller.hpp:129` 报「语法错误: return」，连锁崩到 `corecrt.h`，**595 条 `error C`**；加 `/utf-8` 后归零（`windows-autopilot.md:22`） |
| 选项语义 | `/utf-8` = `/source-charset:utf-8` **+** `/execution-charset:utf-8` |
| 为什么必须两半 | 后者让窄字符串字面量变成 UTF-8，与 Linux 一致；只设 source 会让 `"中文"` 变成 GBK 字节 |
| 生效范围 | 必须对**所有** TU 生效（本项目用 `add_compile_options`，`CMakeLists.txt:25-29`） |
| 替代方案 | UTF-8 **BOM**（VS 能识别）——但会进 `#include` 与 diff，第三方库未必接受；不推荐 |

**陷阱**：`/utf-8` 只影响「怎么读源文件」，不修复**已经是 GBK** 的文件；也不能替代 `/D_UNICODE`（后者是 Win32 API 的 A/W 选择，见 11 章）。

## 5. CRT 差异：`/MT` vs `/MD`、`_s` 函数、缺失的 POSIX 类型

| 项 | Linux（glibc） | MSVC | 本项目处理 |
|---|---|---|---|
| 运行时 | 动态 `libc.so`（唯一一份） | `/MD`（UCRT DLL）或 `/MT`（静态 libcmt） | 计划 `/MT`（`portability-plan.md:433`），**CMake 尚未设 `MSVC_RUNTIME_LIBRARY`，当前实际 `/MD`**——待落地 |
| 跨模块边界 | 堆/`FILE*` 全局共享 | `/MT` 下每模块**各一份** CRT 状态，跨 DLL 释放会崩 | 全静态库（§7），无跨 DLL 边界，`/MT` 可行 |
| 不安全函数 | 无告警 | `C4996`（`strcpy`/`fopen`/`getenv`/`localtime`） | `_CRT_SECURE_NO_WARNINGS`（`CMakeLists.txt:29`）；CPython 用 `_CRT_SECURE_NO_DEPRECATE`（`PC/pyconfig.h:44-45`） |
| `ssize_t` | `<sys/types.h>` 提供 | **不存在** | `typedef SSIZE_T ssize_t`（`net_types.hpp:159-162`）；M3 阶段 72 条 `error C` 靠它清零 |
| `mode_t` / `pid_t` | 提供 | 不存在 | `typedef unsigned short mode_t`（`net_types.hpp:168-171`）；`pid_t` 见 CPython `PC/pyconfig.h:190` |
| 安全函数 | 无 | `strcpy_s`/`wcscpy_s`/`_wfopen_s`/`localtime_s` | **不要**进公共头；需要时 `#ifdef _WIN32` 局部别名 |

`/MT` 与 `/MD` 的硬规则：**同一进程内所有模块必须一致**，否则两套 `errno`、两套堆、两套 `FILE` 表——症状是「`free` 崩在另一个模块」「`errno` 读不到」。

## 6. 编译选项：逐项映射

| GCC/Clang | MSVC | 备注 |
|---|---|---|
| `-Wall -Wextra -Wpedantic` | `/W4 /permissive-` | **`-Wextra` 直接传给 cl 会报 `D8021: 无效的数值参数"/Wextra"`**（本项目 M2：每个 vcxproj 一条） |
| `-O2` / `-O3` | `/O2` | `/Ox` 不等于 `-O3`；`/O2` 已含 `/Oi`/`/Ot`/`/Oy` |
| `-Werror` | `/WX` | 本项目 MSVC **暂不设**（`CMakeLists.txt:55` 置空）：`/W4` 会暴露大量既有警告，先保证能编过 |
| `-g` | `/Zi` + `/DEBUG` | `RelWithDebInfo` 用 `/Zi` |
| `-std=c++17` | `/std:c++17` | 本项目 `cmake/Go2CppOptions.cmake:117-119`（`CMAKE_CXX_STANDARD 17`，CMake 自动翻译） |
| `-fPIC` / `-pthread` | **无对应** | PE 无「位置无关」开关；Windows 无线程库链接项 |
| `-fvisibility=hidden` | **无 per-TU 等价** | MSVC 默认就隐藏，方向相反 |
| `-Wl,-z,now` | **不需要** | PE 无懒绑定，导入表加载期解析（本项目 `CMakeLists.txt:83-85` 只在 UNIX 加） |
| `-fsanitize=address` | `/fsanitize=address`（VS2019+） | 需 `/MD`，与 `/MT` 冲突 |
| `-m64` | `-A x64`（CMake generator） | |

**`/permissive-`**：开启两阶段名字查找等标准一致性（VS2017 15.5+）。开启后旧代码常见失败是「ADL 找不到」和「缺 `typename`」，属**真 bug**，应修代码而不是关开关。

## 7. 静态库 vs DLL：本项目为什么选静态

| 维度 | 动态库（Linux 默认） | 静态库（MSVC 本项目） |
|---|---|---|
| 符号体系 | 默认全导出，无需宏 | 需 `dllexport`/`.def`，否则依赖 `WINDOWS_EXPORT_ALL_SYMBOLS`（漏数据符号） |
| 数据符号 | 自然导出 | 必须 `DATA` 导出或改 `inline` 变量（§3） |
| 部署 / 体积 | 随包发 `.so` + RPATH；小 | 单 exe 无运行时依赖；大（每个 exe 一份） |
| 跨边界对象 | 共享同一 CRT | 无边界，无 CRT 混用风险 |

**判定**：这是**工程选择**，不是语义等价判定——静态库消除导入/导出边界，代价是体积与「无法热插拔」。本项目决策（`CMakeLists.txt:37-43`）：

```cmake
set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)   # 自动导出函数
set(BUILD_SHARED_LIBS OFF)                 # MSVC 下静态库，绕开导入/导出边界
```

两条硬约束：
1. **必须只在 MSVC 分支**——无条件设置会改变 Linux 的 `.so` 形态（`windows-autopilot.md:25` 明确警告）；
2. **显式 `SHARED` 的目标不受 `BUILD_SHARED_LIBS` 影响**（`add_library(x SHARED ...)` 优先），所以 `go2cpp_hook`、`go2cpp_relay_fake_clock` 仍按原样构建——它们本就是 Linux-only。

若将来必须做 DLL 插件：接口用 `extern "C"` + 不透明句柄 + 显式 `Create/Destroy`，**不要**跨边界传 `std::string`/`std::vector`/异常（编译器版本与 CRT 都耦合）。

## 8. `dumpbin`：没有 Win7 机器时**唯一**能发现「静态导入了新 API」的手段

静态导入的失败发生在 `LdrpInitializeProcess`（加载器解析导入表）阶段：缺符号 → `STATUS_ENTRYPOINT_NOT_FOUND`（0xC0000139），**你的代码一行都没跑**，try/catch、日志、运行时探测全部无效。

```bat
dumpbin /imports Release\go2cpp_platform.dll | findstr /i "WaitOnAddress GetSystemTimePrecise CreateWaitableTimerEx PathCch GetFinalPathNameByHandle"
dumpbin /exports Release\go2cpp_hash.dll | findstr /i "IEEETable Castagnoli Koopman"
dumpbin /dependents Release\go2cpp_platform.dll
dumpbin /headers Release\go2cpp.exe | findstr /i "subsystem version"
```

| 检查 | 能发现 | 不能发现 |
|---|---|---|
| `/imports` | 静态导入了 Win8+/Win10+ API | 通过 `GetProcAddress` 动态取的（CPython/curl 正是这样规避） |
| `/exports` | 数据符号漏导出（`LNK2001` 根因）、名字修饰不符 | 导出过多导致的符号冲突 |
| `/dependents` | 依赖高版本系统 DLL（如 `api-ms-win-core-path-l1-1-0.dll`） | 依赖同目录的第三方 DLL |
| `/headers` | PE 头声明的最低 OS 版本与目标不符 | 实际调用的 API 版本 |

命令细节与 CI 接入见 [`14-verification-playbook.md`](14-verification-playbook.md) §1.1；本章只解释「为什么它是唯一手段」。`dumpbin` 只能看**静态**导入，动态 `GetProcAddress` 路径必须靠代码审查 + [`15-win7-compat.md`](15-win7-compat.md) 的「钉低 `_WIN32_WINNT`」策略保证。

## 9. 本章相关 API 的最低版本

| API / 选项 | 最低版本 | 备注 |
|---|---|---|
| `LoadLibraryW` / `FreeLibrary` / `GetProcAddress` | Win2000 | 全版本可用 |
| `LoadLibraryExW` + `LOAD_WITH_ALTERED_SEARCH_PATH` | XP | 推荐写法（libuv `dl.c:42`） |
| `GetModuleHandleExW(PIN)` | XP | `RTLD_NODELETE` 的等价 |
| `LOAD_LIBRARY_SEARCH_SYSTEM32` / `AddDllDirectory` | Win8+；Win7 需 **KB2533623** | 运行时 `GetProcAddress` 探测（curl `system_win32.c:206`） |
| `/utf-8` / `/permissive-` / `/fsanitize=address` | VS2015 / VS2017 15.5 / VS2019 16.9 | 均为工具链特性 |
| `__declspec(dllexport)` / `.def` / `_CRT_SECURE_NO_WARNINGS` | 全版本 | 编译器/链接器特性（宏） |

> 版本策略（`_WIN32_WINNT` 钉 0x0601、运行时探测）见 [`15-win7-compat.md`](15-win7-compat.md) §1–§2，本章不重复。

---

## 10. 跨平台构建的可执行配方（R3 补）

### 10.1 `_WIN32_WINNT`：MSVC 与 MinGW 都必须钉 `0x0601`

`_WIN32_WINNT` 是**编译期**宏，决定 `windows.h` 暴露哪些 API 声明（不钉时 MSVC 14.44 默认 `0x0A00`、MinGW-w64 13 默认 `0x0603`）。

```cmake
if(WIN32)   # 顶层 CMakeLists.txt，必须在 add_library/add_executable 之前
    add_compile_definitions(
        _WIN32_WINNT=0x0601    # Windows 7
        WINVER=0x0601          # 必须与 _WIN32_WINNT 一致
        NTDDI_VERSION=0x06010000)
endif()
```

**实测：钉低到底拦住了什么**（SDK 10.0.19041/26100 + MinGW-w64 13）：

| API | MSVC SDK 守卫 | MinGW 13 | 钉 `0x0601` 后 |
|---|---|---|---|
| `GetSystemTimePreciseAsFileTime` | `#if (_WIN32_WINNT >= _WIN32_WINNT_WIN8)` | **无** | MSVC 编译期不可见；MinGW 仍可见 |
| `WaitOnAddress` / `PathCchCombineEx` | **无守卫** | **无** | 两边都可见 → **钉低无效**，只能靠 §10.2 |

**结论：必要但不充分**——它只作用于带 `#if` 守卫的 API。`WaitOnAddress` 这类无守卫的照样编过、MSVC
链接也成功（`kernel32.lib` 有导入项），到 Win7 才 `STATUS_ENTRYPOINT_NOT_FOUND`；MinGW 声明一律可见，
但**链接期** `undefined reference`（实测导入库无该符号）——比运行期崩好，仍不是编译期。三件事必须一起做：
**钉 `0x0601` + `dumpbin /imports`（§10.2，唯一兜底）+ `GetProcAddress` 动态解析**。

### 10.2 `dumpbin /imports` 检查脚本：自动发现静态导入 Win8+ API

**判据**：导入表出现名单内任一符号 → **失败**（不是警告）。名单只列 Win8+ 独有的名字。

```bat
@echo off
REM tools\check_imports.bat —— CI 里跑，退出码非 0 即失败
set BIN=%~1
if "%BIN%"=="" (echo usage: check_imports.bat ^<exe^|dll^> & exit /b 2)
set OUT=%TEMP%\imports_%RANDOM%.txt
dumpbin /imports "%BIN%" > "%OUT%" 2>&1 || (echo dumpbin failed & exit /b 2)
set BAD=WaitOnAddress WakeByAddressSingle WakeByAddressAll GetSystemTimePreciseAsFileTime ^
CreateWaitableTimerExW GetOverlappedResultEx SetThreadDescription GetDpiForWindow ^
PathCchCombineEx GetFinalPathNameByHandleW
set FOUND=0
for %%S in (%BAD%) do (
    findstr /i /c:"%%S" "%OUT%" >nul && (echo [FAIL] static import: %%S & set FOUND=1)
)
if %FOUND%==1 exit /b 1
echo [OK] no Win8+ static imports
exit /b 0
```

**预期输出**：通过 `[OK] no Win8+ static imports` + 退出码 0；失败 `[FAIL] static import: WaitOnAddress` + 退出码 1。
**三条失败判据**：① 名单内符号出现 → 改成 `GetProcAddress` 动态解析（`futex.hpp:185-222`）；② `dumpbin /dependents`
出现 `api-ms-win-core-*` 的 Win8+ 转发 DLL；③ `dumpbin /headers` 的 `subsystem version` > `6.01`。

```bash
x86_64-w64-mingw32-objdump -p build-win/app.exe | grep -i "DLL Name" | sort -u   # 依赖的 DLL
x86_64-w64-mingw32-objdump -p build-win/app.exe | grep -iE "WaitOnAddress|GetSystemTimePrecise"  # 应为空
```

> 这条检查**只能看静态导入**：`GetProcAddress` 动态取的它看不见（CPython/curl 正是靠这个规避），必须与「钉低 `_WIN32_WINNT` + 代码审查」一起用。

### 10.3 `windows.h` 模板：`NOMINMAX` / `WIN32_LEAN_AND_MEAN` 与顺序陷阱

```cpp
// include/go2cpp/platform/win_headers.hpp —— 全项目唯一允许直接 include <windows.h> 的地方
#ifndef GO2CPP_PLATFORM_WIN_HEADERS_HPP_
#define GO2CPP_PLATFORM_WIN_HEADERS_HPP_
#if defined(_WIN32)
// ① 顺序：三个宏必须在 <windows.h> 之前，且在任何可能间接 include 它的头之前
#ifndef WIN32_LEAN_AND_MEAN   // 去掉 winsock1/crypt32/ole 等；本项目只用 winsock2
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX              // 不定义 → <windows.h> 定义 min/max 宏，与 std::min/std::max 冲突
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT          // 兜底：CMake 没传时也不许工具链默认值漏进来
#define _WIN32_WINNT 0x0601
#endif
#include <winsock2.h>         // 必须在 <windows.h> 之前，否则旧 winsock.h 先被拉入 → 重定义
#include <ws2tcpip.h>
#include <windows.h>
#endif  // _WIN32
#endif  // GO2CPP_PLATFORM_WIN_HEADERS_HPP_
```

| 陷阱 | 现象 | 规则 |
|---|---|---|
| `#define NOMINMAX` 写在 `#include <windows.h>` **之后** | 完全无效；`std::min(a,b)` 报「宏参数不足」 | 宏必须在 include 之前 |
| 先 `#include <windows.h>` 再 `#include <winsock2.h>` | `winsock.h` 已被拉入 → `redefinition of 'fd_set'` 等数百条 | `<winsock2.h>` 永远在前 |
| 公共头里 `#define WIN32_LEAN_AND_MEAN` 却不集中管理 | 下游 TU 拿不到 `CreateWindowEx` 等声明 | 用独立头集中管理，业务只 include 它 |

### 10.4 静态库 vs DLL：导出宏与 `GenerateExportHeader`

| 维度 | Linux `.so` | Windows `.dll` |
|---|---|---|
| 默认可见性 | **全导出**（`-fvisibility=default`） | **全隐藏**，除非 `__declspec(dllexport)` |
| 收窄手段 | `-fvisibility=hidden` + `__attribute__((visibility("default")))` | 只能逐个加 `dllexport`，无「批量隐藏」开关 |
| 数据符号 | 自然导出 | 必须显式 `dllexport` 或 `.def` 的 `DATA`（§3） |
| 导入侧 | 无需声明 | `__declspec(dllimport)` 才走优化导入 |

**最小可用写法**（CMake 生成，不手写宏）：

```cmake
include(GenerateExportHeader)
add_library(go2cpp_net SHARED src/net.cpp)
generate_export_header(go2cpp_net BASE_NAME GO2CPP_NET EXPORT_MACRO_NAME GO2CPP_NET_API
    EXPORT_FILE_NAME include/go2cpp/net/export.hpp)
```

生成的 `export.hpp` 在 Windows 上给出 `__declspec(dllexport/dllimport)`，在 Linux 上给出 `visibility("default")`；
业务头只需 `class GO2CPP_NET_API TcpSocket { ... };`，两边同一份代码。**本项目为什么不用**（§7）：MSVC 分支
选静态库 `BUILD_SHARED_LIBS=OFF`，没有导入/导出边界，它的价值为零；但它是「将来做 DLL 插件」时的正确
起点——比 `WINDOWS_EXPORT_ALL_SYMBOLS` 精确（后者漏数据符号，还把内部函数一起导出）。

---

## 11. 参考项目索引

| 项目 | 文件:函数 | 内容 |
|---|---|---|
| libuv | `src/win/dl.c:uv_dlopen`（28-48） | 先 WTF-8→UTF-16，再 `LoadLibraryExW(..., LOAD_WITH_ALTERED_SEARCH_PATH)` |
| libuv | `src/win/dl.c:uv_dlsym`（65-69） | `FARPROC` 经 `uintptr_t` 转 `void*` |
| libuv | `src/win/dl.c:uv__dlerror`（92-134） | `FormatMessageA` 组错误串，模拟 `dlerror` |
| curl | `lib/system_win32.c:Curl_load_library`（176-230） | 运行时探测 `LoadLibraryExW`、`AddDllDirectory`（KB2533623 判据）、系统目录回退 |
| curl | `lib/system_win32.c:Curl_win32_init`（96-118） | `GetProcAddress(iphlpapi,"if_nametoindex")` 动态取；`verify_windows_version` 判 Vista |
| CPython | `PC/pyconfig.h:44-45`、`:166-172`、`:190` | `_CRT_SECURE_NO_DEPRECATE`；`typedef __int64 ssize_t`；`typedef int pid_t` |
| CPython | `PC/pyconfig.h:139-159` | `_WIN32_WINNT` 钉 Vista（0x0600） |
| CPython | `PC/getpathp.c:join`（250-274） | 动态加载 `api-ms-win-core-path-l1-1-0.dll` 取 `PathCchCombineEx`，回退 `PathCombineW` |
| CPython | `PC/launcher.c:1998` | `wmain(int, wchar_t**)` 入口（argv 编码见 11 章 §10） |
| 本项目 | `CMakeLists.txt:24-60`、`:83-85` | MSVC 分支：`/utf-8`、`/W4 /permissive-`、静态库、hook OFF、`ws2_32`/`iphlpapi`；`-Wl,-z,now` 仅 UNIX |
| 本项目 | `cmake/Go2CppModules.cmake:369-401` | hook target：Windows 分支已提到外层（stub 恒建）；旧「Linux 条件 + 不可达 `if(WIN32)`」已修 |
| 本项目 | `include/go2cpp/hash/crc32.hpp:184`、`src/hash/crc32.cpp:45-47` | `extern const` 三张表（LNK2001 的根源） |
| 本项目 | `include/go2cpp/platform/net_types.hpp:159-171` | `ssize_t` / `mode_t` typedef 守卫 |

## 12. 本章状态

| 节 | 状态 |
|---|---|
| §1 `dlopen`/`dlsym` | ✅ 映射 + `.so` 不可加载 + 搜索顺序 + 错误码 |
| §2 `LD_PRELOAD` | ✅ **判「不可能等价」**（含 hook stub 与构建脚本不可达分支） |
| §3 符号可见性 | ✅ 含 `WINDOWS_EXPORT_ALL_SYMBOLS` 数据符号缺口与四条出路 |
| §4 `/utf-8` | ✅ 含 595 条 `error C` 实测记录 |
| §5 CRT | 🟡 差异已列；`/MT` 尚未在 CMake 落地（当前默认 `/MD`） |
| §6 编译选项 | ✅ 逐项映射（含 `D8021` 教训） |
| §7 静态/动态 | ✅ 决策与两条硬约束 |
| §8 `dumpbin` | ✅ 四类检查 + 「为什么是唯一手段」 |
| §10 构建配方 | ✅（`_WIN32_WINNT` **实测守卫表** + `dumpbin` 脚本 + `windows.h` 模板 + `GenerateExportHeader`；代码 6 段过 MinGW/g++ `-fsyntax-only`） |
| 核实结论 | ⚠️ **不可验证（无 MSVC/流水线）**：Windows 上 `/MT` 全量构建、`dumpbin` 脚本**未在 MSVC 实跑** → 本环境无 MSVC 与 Windows CI；替代证据：MinGW 13 交叉编译已覆盖 12 个 Windows 目标文件（零错误，仅 `path/filepath.cpp` 报 2 处 `u8string` 错误），但 `/MT` 运行时库与 `dumpbin` 只能用 MSVC 验证 |
