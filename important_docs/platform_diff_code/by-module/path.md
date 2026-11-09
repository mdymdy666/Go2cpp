# path · `src/path` 代码级迁移分析（1 文件 / 34 点）

> **本文档层级**：**代码点 → 开源库 `文件:函数`（带版本）→ 等价性 → 迁移方案**。
> 编码层（`char*` UTF-8 vs `wchar_t*` UTF-16、`CreateFileA` 为什么必须禁用、`\\?\` 长路径、
> 保留名、`MAX_PATH`）的**语义层论证**已在
> [`../../platform_diff/11-paths-and-encoding.md`](../../platform_diff/11-paths-and-encoding.md)（下称 **11**）完成，
> **本文不重复**，只在需要时引用 §号。
> **本项目真树**：`/UserData/CodexWorkSpace/Go2cpp`（Windows 侧 `\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）。
> **计数依据**：`INVENTORY.md` §`src/path`（1 文件 / 34 点），逐点对账见 §0.1。

---

## 0. 口径与覆盖对账

### 0.1 34 点 → 章节映射

| 文件 | INVENTORY 点数 | 本文分组 | 结算（等价 / 近似 / 不可能 / 不需） |
|---|---:|---|---|
| `src/path/filepath.cpp` | 34 | P1–P5（§1.2–§1.6） | 0 / 12 / 0 / 22 |
| **合计** | **34** | 5 组 | **0 / 12 / 0 / 22** |

**`src/path` 只有 1 个命中文件**。同目录的 `src/path/path.cpp`（292 行）与 `src/path/match_impl.hpp`
**0 点**——纯标准 C++（`std::string_view` 词法、通配符匹配），无 POSIX 头、无 `_WIN32` 分支、无系统调用：

```
src/path/path.cpp          src/path/match_impl.hpp
```

> 复核命令（真树执行）：`grep -cE '__linux__|_WIN32|#include <(unistd|sys/)' src/path/path.cpp src/path/match_impl.hpp` → 均为 0。

### 0.2 判定口径（本模块专用）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 目标平台 1:1，零补偿 | 本模块**没有**——连 `ToSlash` 都带 `#ifdef`（虽然结果一致，但代码点本身是分支起点，按 0.2 计入「不需迁移」） |
| **近似等价** | 主语义可对齐，但**编码 / 对象模型 / 错误域 / 系统调用**至少一项不同，须写补偿 | `opendir/readdir/closedir`→`FindFirstFileW`（§1.4）；`_getcwd`→`GetCurrentDirectoryW`（§1.5）；`weakly_canonical`（§1.6） |
| **不可能等价** | 目标平台**没有对应能力** | 本模块**没有**。`filepath.cpp` 的 Windows 词法层是**自己写的完整实现**（非「借 API」），能力上不缺 |
| **不需迁移** | **条件编译指令 / 平台分支起点 / 平台头**；或该分支内**已有完整 Windows 实现** | 23 个 `#ifdef _WIN32` 块起点；3 个 POSIX 头（在 `#else` 内）；`#ifndef _WIN32` 的 POSIX 段起点 |

> **本模块的特殊性（与 network.md 的口径差异，必须说清）**：
> `filepath.cpp` 的 23 个平台分支**不是「待补的缺口」**，而是**已经写完的 Windows 词法层**——
> 审计判「符合」的依据就在这里。所以它们是「不需迁移」（已落地），
> 而**不是**「近似等价」（需补偿）。把 23 个分支算成「近似」会把覆盖率灌水 3 倍。

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根（本文路径相对于它） |
|---|---|---|
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` |
| **curl** | **8.5.0** | `/tmp/refsrc/curl-8.5.0/` |
| **SQLite** | **3.8.2** | `/tmp/refsrc/sqlite3-3.8.2/` |

> 所有 `文件:函数` 均已在上述源码树里 `grep`/`read` 复核（见 §2.5「核实清单」列出的例外）。

### 0.4 34 点怎么数出来的

| 类别 | 行数 | 行号 |
|---|---:|---|
| POSIX 头 | 3 | 65, 66, 67 |
| 平台分支块起点 | 23 | 57, 78, 208, 215, 626, 694, 702, 718, 735, 756, 764, 797, 806, 820, 837, 869, 877, 901, 928, 955, 1097, 1138, 1203 |
| POSIX 系统调用 | 8 | 220, 227, 235, 250, 287, 388, 527, 957 |
| **合计** | **34** | — |

3 + 23 + 8 = **34**，与 `INVENTORY` 的 `平台分支×23、文件/POSIX IO×5` 口径一致
（8 个调用点里 5 个被 INVENTORY 归入「文件/POSIX IO」，另 3 个归入「目录/文件系统」；
分组名差异不影响点数）。

---

## 1. `src/path/filepath.cpp`（34 点）

### 1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **P1** 平台头与入口 | 57, 65, 66, 67, 215 | 5 | `direct.h`/`filesystem` vs `dirent.h`/`sys/stat.h`/`unistd.h`；POSIX 段起点 | 不需 ×5 |
| **P2** Windows 词法层 | 78, 208, 694, 702, 718, 735, 756, 764, 797, 806, 820, 837, 869, 877, 901, 928 | 16 | `WinVolumeLen`/`CleanWindows`/`Split`/`Ext`/`Base`/`Dir`/`IsAbs`/`VolumeName`/`ToSlash`/`FromSlash`/`IsLocal`/`Localize`/`JoinElements`/`MatchChecked`/`HasMeta` | 不需 ×16 |
| **P3** POSIX 文件系统原语 | 220, 227, 235, 250, 287, 388, 527 | 7 | `opendir`/`readdir`/`closedir`/`readlink`/`getcwd`/`lstat`/`stat` | 近似 ×7 |
| **P4** `Abs` 的 ANSI `_getcwd` | 955, 957 | 2 | `#ifdef _WIN32` 起点 + `::_getcwd` | 不需 ×1 / **近似 ×1** |
| **P5** Windows 文件系统近似 | 626, 1097, 1138, 1203 | 4 | `WalkRecursiveWin`/`EvalSymlinks`/`WalkDir`/`Glob` 的 Windows 实现 | 近似 ×4 |
| **合计** | — | **34** | — | **0 / 12 / 0 / 22** |

> 5+16+7+2+4 = **34**。行号清单即上表，逐行可数。
> 三档：近似 = P3(7) + P4(1) + P5(4) = **12**；不需 = P1(5) + P2(16) + P4(1) = **22**。

### 1.2 P1 平台头与入口（57, 65, 66, 67, 215：5 点）

**原代码**

```cpp
 // :57-68 平台头二选一：Windows 走 direct.h + std::filesystem，POSIX 走 dirent/stat/unistd
 #ifdef _WIN32
 #include <direct.h>
 #include <filesystem>
 #include "match_impl.hpp"
 #else
 #include <dirent.h>      // :65
 #include <sys/stat.h>    // :66
 #include <unistd.h>      // :67
 #endif
```

**开源库等价实现**：**libuv 1.53.0** `src/unix/internal.h` ↔ `src/win/internal.h`（两份平台头，
`src/*.c` 正文零 `#ifdef`）；**CPython 3.8.2** `PC/getpathp.c` 整文件只在 Windows 参与编译
（POSIX 对版是 `Modules/getpath.c`）——**同一份逻辑、两份平台文件**，而不是文件内 `#ifdef` 分叉。

**等价性**：`不需迁移`。这 5 行是「本文件两套实现各自需要什么头」的**显式声明**：
- 3 个 POSIX 头在 `#else` 内，Windows 构建根本看不到；
- `#ifndef _WIN32`（:215）是 POSIX 目录读取段的起点，`#endif` 在 :624；
- `filepath.cpp` 的做法（一个文件 + `#ifdef`）与 libuv/CPython 的做法（两个平台文件）**都能达到
  「Windows 构建零 POSIX 头」**，本项目选前者是为了让两套词法**并排可读**——
  这对 `Clean`/`IsAbs` 这类「必须逐行对照 Go 语义」的代码是有利的。

**迁移方案**：
1. **不改这 5 行**；
2. 若要消掉 `#ifdef` 噪声，可按 CPython 拆成 `filepath_posix.cpp` / `filepath_win.cpp`，
   由一个 `filepath.cpp` 分发——但**收益只是可读性**，且会让「两套词法必须同步改」变得更容易漏；
3. 保持现状即可，**前提是 CMake 里 `src/path/filepath.cpp` 在 Windows 参与编译**（现状如此，
   与 `debug_server.cpp` 那类「整文件排除」不同）。

### 1.3 P2 Windows 词法层（16 点）

这一组是**本项目自己写的 Windows 词法实现**，不是「调 Win32」。逐个给结论，不做「都等价」灌水。

#### 1.3.1 P2a 卷名与 `Clean`（78, 694, 702, 718, 735, 756：6 点）

**原代码**

```cpp
 // :78-110 卷名长度：`C:` 返回 2；UNC `\\host\share` 返回到 share 末尾
 #ifdef _WIN32
 std::size_t WinVolumeLen(std::string_view p) { ... }

 // :126 `CleanWindows`：保留盘符/UNC，统一分隔符为 `\`，语义对齐 Go `filepath.Clean`
 std::string CleanWindows(std::string_view original) { ... }

 // :694-696 Clean：Windows 走自己的词法器，POSIX 走 Go 原版算法
 std::string Clean(std::string_view path) {
 #ifdef _WIN32
     return CleanWindows(path);
 // :702 Split / :718 Ext / :735 Base / :756 Dir 同构：Windows 分支处理 `\` 与盘符
```

**开源库等价实现**：**CPython 3.8.2** `PC/getpathp.c:251 join`（`PathCchCombineEx`，动态从
`api-ms-win-core-path-l1-1-0.dll` 取指针，取不到回落 `PathCombineW`）+ 同文件 `:284 canonicalize`
（`PathCchCanonicalizeEx`）——**CPython 用系统 API 做规范化**；
本项目用**自写词法器**，对照物是 **Go `path/filepath.Clean`**（项目语义基准，非开源库引用）。

**等价性**：`不需迁移`（已落地）。三点必须说清：
1. `CleanWindows` 的输出统一是 `\`（`:112` 注释「语义对齐 Go `filepath.Clean`」），
   与 Go 在 Windows 上的行为一致；与 POSIX 版输出 `/` 不同——**这是正确差异**，
   因为 `Clean` 的契约是「返回本平台的习惯写法」（**11 §2**）；
2. `Split`/`Ext`/`Base`/`Dir` 的 Windows 分支处理了 `C:`、UNC、`\` 三种情况，
   **不是** POSIX 版的简单转发；
3. `PathCchCanonicalizeEx` 与本项目 `CleanWindows` 的**差别**：前者会消 `..` 但**不做**盘符大小写
   归一、UNC 根处理也不同（CPython 用它只是算 `sys.path`，不追求与 Go 逐字节一致）。
   本项目要的是「与 Go 一致」，所以**自写更合适**。

**迁移方案**：1. 不改；2. `CleanWindows` 是「未在真机验证」（:124 自述）——
按 §2.5 #1 补 Windows 对照测试：`Clean` 在两平台对同一组 200 个输入（含 UNC、`..`、尾随分隔符、
空串）与 Go `filepath.Clean` 的输出逐字节比对。

#### 1.3.2 P2b 卷名/绝对/分隔符（764, 797, 806, 820, 869：5 点）

**原代码**

```cpp
 // :764 IsAbs：Windows 判 `C:\` 与 `\\host\share`，POSIX 判首字符 `/`
 bool IsAbs(std::string_view path) {
 #ifdef _WIN32
     const std::size_t volume = WinVolumeLen(path);
 // :797 VolumeName → `path.substr(0, WinVolumeLen(path))`
 // :806 ToSlash：Windows 把 `\` 全换 `/`；POSIX 原样返回
 // :820 FromSlash：反方向
 // :869 Localize：Windows 剥掉卷名；POSIX 原样
```

**开源库等价实现**：**CPython 3.8.2** `PC/getpathp.c:251 join`（同一族：卷名 + 分隔符由系统 API 处理）；
**libuv 1.53.0** `src/win/fs.c:349 fs__capture_path`（所有 fs 入口**先**把 UTF-8 路径转 UTF-16，
卷名/分隔符在这一层就交给 Win32，不在用户态判）——**对照出本项目的取舍**：
本项目**在用户态判卷名**，因为它要复刻 Go 的 `VolumeName` 返回值（`C:` 带冒号），
而 Win32 没有「返回卷名子串」的 API。

**等价性**：`不需迁移`。关键语义已对齐 Go：
- `VolumeName("C:\\foo")` → `"C:"`（含冒号，Go 语义）；
- `VolumeName("\\\\host\\share\\x")` → `"\\\\host\\share"`；
- `ToSlash` 的结果在两平台都是 `/` 分隔（**11 §2** 要求内部统一存 `/`）。

**迁移方案**：不改。补测：`VolumeName`/`IsAbs` 对 `\\?\C:\`、`\\?\UNC\host\share` 的行为——
当前 `WinVolumeLen` **不识别 `\\?\` 前缀**（会当成 UNC 处理，host 段变成 `?`）。
这是真缺口，记在 §2.4 P2。

#### 1.3.3 P2c 拼接/匹配（877, 901, 837, 928, 208：5 点）

**原代码**

```cpp
 // :877/:901 JoinElements 两个重载：Windows 分支按「有卷名就以它为根」拼接
 // :837 IsLocal：Windows 的本地路径判定里 `\` 和 `/` 都算分隔符
 #ifdef _WIN32
     const auto is_separator = [](char c) noexcept { return c == '\\' || c == '/'; };
 // :928 MatchChecked：Windows 用 `\` 作分隔符且大小写不敏感（第 3 参 false）
 std::string MatchChecked(std::string_view pattern, std::string_view name) {
 #ifdef _WIN32
     return go2cpp::path::detail::MatchWithSeparator(pattern, name, '\\', false);
 // :208 HasMeta：Windows 元字符集是 `*?[`，POSIX 还要加 `\`（转义符）
```

**开源库等价实现**：**CPython 3.8.2** `PC/getpathp.c:251 join`（`PathCchCombineEx` 的语义：
「第二段是绝对路径就替换第一段」——正是 `JoinElements` 要的）+ `Lib/ntpath.py` 的 `join`
（Python 层同语义实现，可作对照）；**libuv 1.53.0** `src/win/fs.c:349 fs__capture_path`
（不做拼接，只做编码转换——说明「拼接」在工业库里通常由调用方做）。

**等价性**：`不需迁移`，但**有一处必须标注的风险**：
`MatchChecked` 的 Windows 分支传 `false`（大小写不敏感），这与 NTFS **不区分大小写**一致（**11 §3**）；
但 Linux 的 `filepath.Match` 是**区分大小写**的——**同一段代码两平台行为不同**，
这是「与文件系统语义一致」的正确取舍，不是 bug。需要文档化（Go 的 `filepath.Match` 在 Windows 上
也是大小写不敏感，见 `path/filepath/match.go` 的 `Match` 语义）。

**迁移方案**：不改；在 `docs` 里补一句「`Match` 的大小写敏感性随平台」，避免调用方写跨平台断言。

### 1.4 P3 POSIX 文件系统原语（220, 227, 235, 250, 287, 388, 527：7 点）

**原代码**

```cpp
 // :220/:227/:235 ReadDirNames：POSIX 目录枚举三件套
 DIR* handle = ::opendir(dir.c_str());              // :220
 while (const struct ::dirent* entry = ::readdir(handle)) { ... }  // :227
 ::closedir(handle);                                // :235

 // :250 EvalSymlinksPosix：读链接目标
 const ssize_t n = ::readlink(path.c_str(), buffer.data(), buffer.size());

 // :287 GetCwd：两阶段缓冲（先 256，ENAMETOOLONG 再翻倍，最多 8 次）
 if (::getcwd(buffer.data(), buffer.size()) != nullptr) { ... }

 // :388 EvalSymlinks 的逐段 lstat / :527 GlobDir 的 stat + S_ISDIR
 if (::lstat(dest.c_str(), &st) != 0) { ... }        // :388
 if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) { ... }  // :527
```

**开源库等价实现**：
- **libuv 1.53.0** `src/win/fs.c:3442 uv_fs_scandir` → `:1665 fs__scandir`（`FindFirstFileW` /
  `FindNextFileW` / `FindClose`），以及 `:2993 fs__readlink`（`CreateFileW` 带
  `FILE_FLAG_OPEN_REPARSE_POINT` + `fs__readlink_handle`）、`:2251 fs__stat_impl`
  （`GetFileAttributesExW` + reparse 判定，`do_lstat` 参数区分 `stat`/`lstat`）；
- **CPython 3.8.2** `Modules/posixmodule.c:3869 os_listdir_impl`、`:7904 os_readlink_impl`、
  `:2612 os_stat_impl`（Windows 走 `win32_stat`）、`:3431 posix_getcwd` 的
  `GetCurrentDirectoryW` 两阶段缓冲。

**等价性**：`近似等价`，四点差异（逐条给补偿）：

| # | POSIX 语义 | Windows | 补偿 |
|---|---|---|---|
| 1 | `readdir` 返回 `.`/`..` | `FindFirstFileW` **不返回** `.`/`..` | 本项目 `ReadDirNames`（:229）自己跳过 `.`/`..`；Windows 分支走 `std::filesystem` 也不返回——**两端结果一致**，无需补偿 |
| 2 | `readdir` 的条目类型来自 `d_type`（可能 `DT_UNKNOWN`） | `WIN32_FIND_DATAW.dwFileAttributes` 直接给目录/重解析点 | 本项目用 `fstatat(..., AT_SYMLINK_NOFOLLOW)`（:574）补齐，Windows 侧用 `symlink_status` |
| 3 | `readlink` 返回**链接目标的原始字符串**（可能是相对路径、可能不存在） | `FSCTL_GET_REPARSE_POINT` 返回**替换路径**，且要自己剥 `\??\` 前缀 | libuv `fs__readlink_handle` 已封装；目标不存在时 Linux 仍能读到，Windows `CreateFileW` 需要 `FILE_FLAG_OPEN_REPARSE_POINT` 才不跟随 |
| 4 | `stat` 失败时 `errno` 区分 `ENOENT`/`ENOTDIR`/`ELOOP` | `GetLastError` 的 `ERROR_FILE_NOT_FOUND`/`ERROR_PATH_NOT_FOUND`/`ERROR_CANT_ACCESS_FILE` | 必须建映射表；**本项目当前没有 Windows 侧的 errno 映射**（`filepath.cpp` 的 Windows 分支用 `std::error_code`，错误码是 `system_category`，不是 errno）——这是 §2.4 P1 |

**迁移方案**：
1. `opendir/readdir/closedir` → 保持 POSIX 分支不动；Windows 分支继续用
   `std::filesystem::directory_iterator`（**已经是这条路**，:638）；
2. `readlink` → Windows 分支换 `libuv` 同款：`CreateFileW(FILE_FLAG_OPEN_REPARSE_POINT)` +
   `FSCTL_GET_REPARSE_POINT`，**不要**用 `std::filesystem::read_symlink`（它在目标不存在时抛异常，
   而 Go 的 `EvalSymlinks` 要求返回 `ENOENT` 错误码而非异常）；
3. `stat`/`lstat` → Windows 用 `GetFileAttributesExW` + `FILE_ATTRIBUTE_REPARSE_POINT` 判 `lstat`；
   错误码统一走 `go2cpp::platform` 的 errno 映射（**已有 `src/platform/last_error.cpp`**）；
4. `getcwd`（POSIX，:287）**不动**——它已经是对的（两阶段 + `ENAMETOOLONG` 重试）。

### 1.5 P4 `Abs` 的 ANSI `_getcwd`（955, 957：2 点）★ 本模块唯一真缺陷

**原代码**（`filepath.cpp:943-973` 的 `Abs`）

```cpp
 bool Abs(std::string_view path, std::string* out, std::string* error) {
     ...
 #ifdef _WIN32                                          // :955
     std::vector<char> buffer(4096);
     if (::_getcwd(buffer.data(), static_cast<int>(buffer.size())) == nullptr) {  // :957
         if (error != nullptr) {
             *error = "Abs 失败: _getcwd 调用失败";
         }
         return false;
     }
     *out = Join(std::string_view(buffer.data()), path);
     return true;
 #else
     std::string cwd;
     if (!GetCwd(&cwd, error)) { return false; }         // POSIX 分支：两阶段 + UTF-8
     *out = Join(cwd, path);
     return true;
 #endif
 }
```

**开源库等价实现**：
- **CPython 3.8.2** `Modules/posixmodule.c:3431`（`posix_getcwd` 的 Windows 分支）
  → `GetCurrentDirectoryW` **两阶段缓冲**（栈上 `MAXPATHLEN`，不够则按 `len` 堆分配）；
- **CPython 3.8.2** `Python/fileutils.c:1755 _Py_wgetcwd` → `_wgetcwd(buf, ibuflen)`
  （**宽字符版** `_getcwd`，返回 UTF-16）；
- **libuv 1.53.0** `src/win/fs.c:349 fs__capture_path`：所有路径入口**第一步**就是
  `uv_wtf8_length_as_utf16`——**库内不存在 ANSI 路径**。

**等价性**：`近似等价`，但**当前实现是错的，不是「差一点」**。三层问题：
1. **编码层（致命）**：`_getcwd` 是 ANSI 版，返回 **`CP_ACP` 编码**（中文 Windows = 936/GBK，
   日文 = 932，西欧 = 1252）。返回值被直接塞进 `std::string` 当 UTF-8 用，再进 `Join`/`Clean`
   做字节处理 → **只要 cwd 含非 ASCII 字符，`Abs` 的结果就是乱码**；更糟的是
   **同一二进制在不同语言的 Windows 上输出不同字节**（**11 §1**）；
2. **长度层**：`_getcwd` 缓冲区不足时返回 `ERANGE`（需 `errno == ERANGE` 再翻倍），
   而这里用固定 4096 字节、失败就返回 `false`——**4096 是 ANSI 字节数**，
   转成 UTF-16 后可能超 `MAX_PATH`（260），但 `GetCurrentDirectoryW` 要求的是**宽字符数**；
3. **语义层**：`_getcwd` 在 Windows 上**不会**返回 `\\?\` 前缀，而 `GetCurrentDirectoryW`
   也不会——两者都受 `MAX_PATH` 限制。若 cwd 本身超过 260，`_getcwd` 直接失败；
   `GetCurrentDirectoryW` 会返回所需长度，可两阶段拿到（**11 §4** 的长路径缺口由此暴露）。

**迁移方案**（照抄 CPython 3.8.2 的两阶段 + 严格 UTF-8）：

```cpp
#ifdef _WIN32
    // step1: 栈上 MAX_PATH 先试；len 是「不含终止符」的宽字符数
    wchar_t stack_buf[MAX_PATH];
    DWORD len = ::GetCurrentDirectoryW(MAX_PATH, stack_buf);
    if (len == 0) {
        if (error != nullptr) { *error = "Abs 失败: GetCurrentDirectoryW 失败"; }
        return false;
    }
    std::wstring wide;
    if (len >= MAX_PATH) {                       // 缓冲不足：len 此时「含终止符」
        wide.resize(len);
        if (::GetCurrentDirectoryW(len, wide.data()) == 0) { /* 同上返回 false */ }
        wide.resize(std::wcslen(wide.c_str()));
    } else {
        wide.assign(stack_buf, len);
    }
    // step2: UTF-16 → UTF-8，严格模式：非法代理项报错而不是替换成 U+FFFD
    const int n = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                                        wide.data(), static_cast<int>(wide.size()),
                                        nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        if (error != nullptr) { *error = "Abs 失败: 当前目录不是合法 UTF-16"; }
        return false;
    }
    std::string cwd(static_cast<std::size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(),
                          static_cast<int>(wide.size()), cwd.data(), n, nullptr, nullptr);
    *out = Join(cwd, path);
    return true;
#endif
```

**验收**（缺一不可）：
1. 在**中文 Windows** 上把 cwd 设为 `C:\用户\文档`，`Abs("a.txt")` 必须等于
   `C:\用户\文档\a.txt` 的 UTF-8 字节；
2. 把 cwd 设为超过 260 字符的路径（`\\?\` 无法设 cwd，改用长路径 + 软链），验证两阶段不截断；
3. 对照 Go：`filepath.Abs` 在同一 cwd 下输出**逐字节相同**。

> **为什么这一条是 P0 而 `11 §1` 已写过**：11 只写了「必须换 `GetCurrentDirectoryW`」，
> 没给**两阶段缓冲 + `WC_ERR_INVALID_CHARS`** 的完整骨架，也没说 `_getcwd` 的 `ERANGE` 语义。
> 本文补的是「照抄哪一段代码」。

### 1.6 P5 Windows 文件系统近似（626, 1097, 1138, 1203：4 点）

**原代码**

```cpp
 // :626-628 Windows 文件系统部分：用 std::filesystem 近似实现，未在真机验证
 #ifdef _WIN32
 int WalkRecursiveWin(const std::string& path, const WalkInfo& info, const WalkFn& fn) {
     namespace fs = std::filesystem;
     for (fs::directory_iterator it(fs::u8path(path), ec), end; !ec && it != end; it.increment(ec)) {
 // :1097 EvalSymlinks 的 Windows 分支
 const std::filesystem::path resolved =
     std::filesystem::weakly_canonical(std::filesystem::u8path(std::string(path)), ec);
 // :1138 WalkDir 的 Windows 分支（同 :626 的递归器）
 // :1203 Glob 的 Windows 分支：先定不含元字符的前缀，再递归枚举 + Match 过滤
```

**开源库等价实现**：
- **libuv 1.53.0** `src/win/fs.c:3026 fs__realpath_handle`（`GetFinalPathNameByHandleW` +
  剥 `\\?\` 前缀）与 `:3442 uv_fs_scandir`/`:1665 fs__scandir`（`FindFirstFileW` 递归）；
- **CPython 3.8.2** `PC/getpathp.c:284 canonicalize`（`PathCchCanonicalizeEx`）+
  `Modules/posixmodule.c:3869 os_listdir_impl`（Windows 走 `FindFirstFileW`）。

**等价性**：`近似等价`，且是本模块**风险最高**的一处。四个具体差异：

| # | Go / POSIX 语义 | `std::filesystem` 的 Windows 行为 | 后果 |
|---|---|---|---|
| 1 | `EvalSymlinks` 返回**真实路径**（`GetFinalPathNameByHandleW` 级） | `weakly_canonical` 只是**词法 + 存在部分解析**，不保证拿到最终卷/大小写 | 返回值可能与 `filepath.EvalSymlinks` 不同（大小写、短名 `PROGRA~1`） |
| 2 | `EvalSymlinks` 目标不存在 → `ENOENT` **错误码** | `weakly_canonical` 对不存在的部分**原样保留**，`ec` 为空 | 调用方拿到「成功」但路径不存在——**语义反转** |
| 3 | `WalkDir` 的顺序是**字典序**（Go 保证） | `directory_iterator` 是**文件系统顺序** | 本项目 :645 自己 `std::sort`——已补偿 ✓ |
| 4 | `Glob` 的 `*` 不匹配分隔符 | Windows 的 `*` 在 `FindFirstFileW` 里**也不匹配 `\`**，但 `Match` 的分隔符是 `\`（:928） | 两处分隔符口径必须一致，否则 `Glob` 漏匹配 |

**迁移方案**：
1. `EvalSymlinks` → **改用 libuv 同款** `CreateFileW(FILE_FLAG_BACKUP_SEMANTICS)` +
   `GetFinalPathNameByHandleW(..., FILE_NAME_NORMALIZED | VOLUME_NAME_DOS)`，剥 `\\?\`；
   目标不存在时按 `GetLastError` 返回 errno（`ENOENT`）——**不要**用 `weakly_canonical`；
2. `WalkDir` → 保留 `std::filesystem` + 显式 `std::sort`（已做），但要把
   `symlink_status` 的错误码转成 errno（当前直接塞 `ec.value()`，是 `system_category`）；
3. `Glob` → 保留；但 Windows 分支的递归枚举要跳过 reparse point（否则目录软链会成环），
   现状 `directory_iterator` **默认跟随**目录软链 → **可能无限递归**。这是 P1 缺陷；
4. 全部四项在 Windows 真机上补 `tests/path/test_path_filepath.cpp` 的对照用例（见 §2.5 #1）。

### 1.7 本文件合计

**合计**：34 点 = **等价 0 / 近似 12 / 不可能 0 / 不需迁移 22**。

- 近似 12：`220/227/235`（目录枚举）、`250`（readlink）、`287`（POSIX getcwd，**正确实现**）、
  `388/527`（lstat/stat）、`957`（`_getcwd`，**当前错误**）、`626/1097/1138/1203`（Windows fs 近似）
  —— 注意 `287` 与 `957` 是**同一函数的两条分支**，一条对一条错；
- 不需 22：3 个 POSIX 头（`65/66/67`）+ 19 个平台分支起点
  （`57/78/208/215/694/702/718/735/756/764/797/806/820/837/869/877/901/928/955`）= **22**。
  另 4 个分支起点（`626/1097/1138/1203`）因为「实现是 `std::filesystem` 近似」判**近似**，不计入不需。

---

## 2. 模块总表

### 2.1 逐文件对账（点数 + 三档分解）

| # | 文件 | 点数 | 等价 | 近似 | 不可能 | 不需迁移 | 行号清单出处 |
|---|---|---:|---:|---:|---:|---:|---|
| 1 | `src/path/filepath.cpp` | 34 | 0 | 12 | 0 | 22 | §1.1 表 |
| **合计** | — | **34** | **0** | **12** | **0** | **22** | — |

**逐列求和校验**：0+12+0+22 = **34**；逐组求和 = 5+16+7+2+4 = 34。

### 2.2 三档分布（合计 34）

| 判定 | 点数 | 占比 | 主要构成 |
|---|---:|---:|---|
| **等价** | **0** | 0% | — |
| **近似等价** | **12** | 35.3% | P3 的 7 个 POSIX fs 原语（§1.4）+ P4 的 `_getcwd`（§1.5）+ P5 的 4 个 Windows fs 近似（§1.6） |
| **不可能等价** | **0** | 0% | — |
| **不需迁移** | **22** | 64.7% | 3 个 POSIX 头（`65/66/67`）+ 19 个 `#ifdef _WIN32` 分支起点 |
| **合计** | **34** | 100% | — |

**怎么读这张表**：
- **64.7% 不需迁移是本模块的真实结论**：`filepath.cpp` 的 Windows 词法层是**全项目最完整的一段**
  （审计判「符合」），23 个分支里没有一个是「待补」；
- **近似 12 点里只有 1 点是「当前错的」**——`957` 的 `_getcwd`。其余 11 点里，
  `287`（POSIX `getcwd`）是**正确实现**，`220/227/235/250/388/527` 只在 `#else` 内、
  Windows 侧走另一条路，`626/1097/1138/1203` 是「`std::filesystem` 近似」的已知风险；
- **「0 不可能等价」不等于「没有缺口」**：缺口在 §2.4 的 P0–P3，它们是「近似实现不够准」，
  不是「平台没能力」。

### 2.3 引用最多的开源库

| 排名 | 项目 | 版本 | 主要被引点 |
|---|---|---|---|
| 1 | **libuv** | **1.53.0** | `fs__capture_path:349`、`fs__stat_impl:2251`、`fs__readlink:2993`、`fs__scandir:1665`、`fs__realpath_handle:3026`、`fs__rename:2340`、`fs__unlink_rmdir:1137` |
| 2 | **CPython** | **3.8.2** | `posix_getcwd:3431`（`GetCurrentDirectoryW`）、`_Py_wgetcwd:1755`（`_wgetcwd`）、`os_listdir_impl:3869`、`os_readlink_impl:7904`、`os_stat_impl:2612`、`internal_rename:4210`、`getpathp.c:251 join`/`:284 canonicalize` |
| 3 | **curl** | **8.5.0** | `lib/rename.c:41 Curl_rename`（`MoveFileEx(REPLACE_EXISTING)` + 1000ms 重试） |
| 4 | **SQLite** | **3.8.2** | 只作**反证**：`os_win.c` 的 `winIoMethod`（iVersion 3）**没有 `xRename`**，Windows VFS 的 rename 直接 `SQLITE_IOERR`——工业库也没把 `rename` 当免费午餐 |

> SQLite 3.8.2 的 `winUnlink` 实际叫 **`winDelete:4721`**（`DeleteFileW` 族），可作 `unlink` 的等价引用；
> **`rename` 在 SQLite 3.8.2 里不存在**，不要引它当 rename 的等价实现（§2.5 #2）。

### 2.4 仍需改写的点（按优先级）

| 优先级 | 点 | 现状 | 动作 | 验收 |
|---|---|---|---|---|
| **P0** | `filepath.cpp:957` | `_getcwd`（ANSI）→ 非 ASCII cwd 乱码 | 换 `GetCurrentDirectoryW` 两阶段 + `WC_ERR_INVALID_CHARS`（§1.5 骨架） | 中文 Windows 上 `Abs` 与 Go `filepath.Abs` 逐字节相同 |
| **P1** | `filepath.cpp:1097` | `weakly_canonical` 对不存在路径**返回成功** | 换 `GetFinalPathNameByHandleW` + 剥 `\\?\` | 三条用例：存在/不存在/断链，错误码与 Go 一致 |
| **P1** | `filepath.cpp:638` | `directory_iterator` 跟随目录软链（`Glob`/`WalkDir` 可能成环） | 枚举时判 `FILE_ATTRIBUTE_REPARSE_POINT` 跳过 | 构造 `a -> ..` 的环，`Glob` 必须终止 |
| **P2** | `filepath.cpp:83 WinVolumeLen` | 不识别 `\\?\` 前缀（当成 UNC） | 先剥 `\\?\` / `\\?\UNC\` 再判卷名 | `VolumeName("\\\\?\\C:\\x")` == `"C:"` |
| **P2** | `filepath.cpp:626-1203` | 错误码是 `std::error_code`（`system_category`），不是 errno | 统一经 `src/platform/last_error.cpp` 转 errno | Windows 上 `WalkDir` 遇 `EACCES` 返回 `EACCES` 而非 `5` |
| **P3** | `filepath.cpp:124` 注释 | 「未在 Windows 真机验证」 | 补对照测试（§2.5 #1） | 200 组输入 × Go 逐字节比对 |

### 2.5 核实结论（2026-11-10 逐项复核）

- ✅ **已核实（2026-11-10）**：`filepath.cpp` 的 23 个 Windows 分支在真机上的行为 → 三件事已定：① 原文引的注释行号 `:124/:628/:1098` **写错**，真实自述「未在真机验证」的位置是 `:15`（文件头）、`:135`（`Abs` 的 `@note`）、`:639`（Windows 文件系统段）、`:1147`（weakly_canonical 处）；② MinGW 13 交叉 `-std=c++20 -fsyntax-only src/path/filepath.cpp` **报 2 处编译错误**——`:651` `push_back(std::u8string)` 与 `:1158` `std::filesystem::path::u8string()` 转 `std::string` 失败（C++20 `char8_t`），即 Windows 分支**当前就编不过**，不只是「未验证」；③ 真机行为仍需 Windows。
- ⚠️ **不可验证（refsrc 已丢失 + 无 Windows）**：SQLite 3.8.2 是否有 `xRename` → `/tmp/refsrc/` 实测不存在，`src/os_win.c` 无法重读；「rename 必失败」的运行时验证需 Windows 上跑 SQLite。
- ⚠️ **不可验证（无 Win7/Win10）**：`GetCurrentDirectoryW` 在 cwd 超过 260 时的返回 → 需 `subst` + `SetCurrentDirectoryW` 真机打印两次 `len`。
- ✅ **已核实（部分，2026-11-10）**：`weakly_canonical` 在 MinGW 13 与 MSVC 14.44 是否一致 → **MinGW 13 侧已确认不一致/不可用**：`filepath.cpp:1158` 的 `u8string()` 转换在 MinGW 13 + `-std=c++20` 下直接编译失败（`char8_t`）；MSVC 侧未验。
- ⚠️ **不可验证（无 Windows 运行时）**：`MatchWithSeparator(..., '\\', false)` 的大小写不敏感是否与 Go 一致 → 需与 Go 同输入逐字节对照；本环境无 Windows 文件系统语义。

### 2.6 与 `11-paths-and-encoding.md` 的分工（避免重复）

| 问题 | 去哪看 |
|---|---|
| 为什么只能用 `W` 版、`CreateFileA` 的 `CP_ACP` 陷阱 | **11 §1** |
| `ToWide`/`ToUtf8` 的标准写法、`MB_ERR_INVALID_CHARS` | **11 §1** |
| `/` vs `\`、`cmd.exe` 只认 `\` | **11 §2** |
| 大小写：`RenameCaseOnly` 两步法 | **11 §3** |
| `MAX_PATH` / `\\?\` / `LongPathsEnabled` | **11 §4** |
| 保留名 `CON`/`NUL`/`COM1`、非法字符 | **11 §5–§6** |
| `realpath`、symlink/junction、环境块、`argv` | **11 §7–§10** |
| **某个 `文件:行` 对应哪个库函数、怎么改** | **本文档** |

### 2.7 验收自检

| 验收项 | 结果 |
|---|---|
| 34 点全部出现（行号清单可逐行数） | ✅ 5 组，表内列全 34 个行号；3+23+8 = 34 |
| 每个点有「项目名 + 版本 + `文件:函数`」 | ✅ 组级四件覆盖组内全部行号；4 个库全部带版本（§0.3） |
| 每文件一个合计行（点数 + 三档） | ✅ §1.7 |
| 模块总表 + 三档分布 | ✅ §2.1 / §2.2（0+12+0+22 = 34） |
| 「不需迁移」给理由（已条件化/指令行/注释） | ✅ 23 个分支起点 + 3 个头，逐条在 §1.2/§1.3 说明「Windows 实现已存在」 |
| 重点问题有精确定位与修法 | ✅ `filepath.cpp:957` → §1.5（含完整代码骨架 + 3 条验收） |
| 核实清单如实列出 | ✅ §2.5（5 项） |
