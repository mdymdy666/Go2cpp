# 11 · 路径与编码

> **覆盖**：`char*`（UTF-8）vs `wchar_t*`（UTF-16）、`CreateFileA`/`CreateFileW`、分隔符、大小写、`MAX_PATH`/`\\?\`、保留名、非法字符、symlink/junction、`realpath`、环境块、`argv`
> **判定标准**：见 [00-method.md](00-method.md)
> **本项目最痛的坑**：`src/path/filepath.cpp:957` 的 `Abs` 用 ANSI `_getcwd`——中文路径在 Windows 上按系统代码页返回，再当 UTF-8 用就是乱码；同文件 `CleanWindows`（词法层）反而是全项目最完整的一段。

## 0. 一页结论

| 能力 | 判定 | 正确做法 | 最低版本 |
|---|---|---|---|
| 路径编码 | **近似等价** | 内部一律 UTF-8 `std::string`；**只在调 Win32 前** 转 UTF-16，用 `W` 版 API | Win2000 / XP |
| `CreateFileA` 系列 | **不等价（禁用）** | 受 `CP_ACP` 影响，中文 Windows 下非 ASCII 路径必错 | —— |
| 分隔符 | **近似等价** | Win32 API 同时接受 `/` 与 `\`；`cmd.exe`/`CreateProcess` 命令行只认 `\` | —— |
| 大小写 | **不可能等价** | Linux 区分、Windows 不区分；`rename` 只改大小写需两步 | —— |
| 长路径 | **近似等价** | `\\?\` 前缀（全 `\`、无 `.`/`..`、必须绝对路径） | Win2000+；Win10 1607+ 可免前缀 |
| 保留文件名 | **不可能等价** | 无对应概念 → **显式拒绝**（`CON`/`NUL`/`COM1`…即使带扩展名） | —— |
| 非法字符 | **不可能等价** | `< > : " / \| ? *` 与 `0x00-0x1F` → 拒绝或百分号编码 | —— |
| symlink / junction | **近似等价** | `FILE_ATTRIBUTE_REPARSE_POINT` + `FSCTL_GET_REPARSE_POINT` | Win2000（reparse）/ Vista（symlink） |
| `realpath` | **近似等价** | `GetFinalPathNameByHandleW` + 剥 `\\?\` 前缀 | Vista+ |
| 环境变量 | **近似等价** | `GetEnvironmentVariableW`；环境块 `\0` 分隔、`\0\0` 结尾；`PATH` 用 `;` | Win2000 |
| `argv` | **不等价** | `main(char**)` 是 ANSI → 用 `wmain` 或 `GetCommandLineW`+`CommandLineToArgvW` | Win2000（`CommandLineToArgvW`） |
| 本项目 `filepath.cpp` | **词法符合 / fs 层近似** | 见 §11 | —— |

## 1. 编码：只有 `W` 版是对的

### 1.1 两套 API

| 项 | Linux | Windows A 版 | Windows W 版 |
|---|---|---|---|
| 类型 | `char*`（UTF-8 约定） | `char*`（**系统代码页** `CP_ACP`） | `wchar_t*`（UTF-16LE，逻辑 UTF-16） |
| 举例 | `open("/tmp/中文", ...)` | `CreateFileA("C:\\中文", ...)` | `CreateFileW(L"C:\\中文", ...)` |
| 代码页依赖 | 无 | **有**：中文 Windows=936，日文=932，西欧=1252 | 无 |
| 结论 | —— | **禁用**（同一二进制在不同语言系统行为不同） | **唯一正确选择** |

`CP_ACP` 是**进程启动时的系统 ANSI 代码页**，不能用 `setlocale` 改变；`CreateFileA` 内部只是把 `CP_ACP` 转 UTF-16 再调 `W` 版——非 ASCII 字符在这一步就可能变成 `?`。

### 1.2 正确转换（可落地）

```cpp
// UTF-8 → UTF-16。Vista+ 用 MB_ERR_INVALID_CHARS 拒绝非法字节（XP 不支持该 flag）
bool ToWide(std::string_view s, std::wstring* out) {
  const int n = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                      s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return false;
  out->assign(static_cast<std::size_t>(n), L'\0');
  return ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                               static_cast<int>(s.size()), out->data(), n) == n;
}

// UTF-16 → UTF-8。WC_ERR_INVALID_CHARS 拒绝孤立代理项（Vista+）
bool ToUtf8(std::wstring_view w, std::string* out) {
  const int n = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(),
                                      static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return false;
  out->assign(static_cast<std::size_t>(n), '\0');
  return ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(),
                               static_cast<int>(w.size()), out->data(), n,
                               nullptr, nullptr) == n;
}
```

**两点注意**：
- 两阶段调用（先查长度再加 `\0`），返回长度**包含**终止符；不要按 `strlen` 估算。
- 本项目多处仍是 `CP_UTF8, 0`（`src/platform/atomic_file.cpp:22`、`src/os/proc.cpp:956`）：非法 UTF-8 会被**静默替换**成 `U+FFFD` 而不报错——建议统一改成 `MB_ERR_INVALID_CHARS`。

### 1.3 WTF-8：文件名可能不是合法 UTF-16

Windows 允许文件名含**孤立代理项**（历史遗留），严格 UTF-8 无法表示。libuv 为此用 **WTF-8**（`uv_wtf8_length_as_utf16` / `uv_wtf8_to_utf16`，`src/win/dl.c:35-40`、`src/win/fs.c:fs__capture_path:364`）。
本项目可先用严格模式（拒绝非法），但**读目录/读链接**时会遇到这类名字：要么用 WTF-8，要么显式报错——**不能静默截断**。

### 1.4 本项目现状

| 位置 | 实现 | 判定 |
|---|---|---|
| `src/platform/atomic_file.cpp:20-29` | `ToWide` + `MoveFileExW` | ✅ 正确（缺 `MB_ERR_INVALID_CHARS`） |
| `src/os/proc.cpp:956`、`src/concurrency/fiber.cpp:3159` | `MultiByteToWideChar` / `GetModuleFileNameW`→UTF-8 | ✅ 基本正确 |
| `src/path/filepath.cpp:957` | `::_getcwd`（ANSI） | ❌ **必须换 `GetCurrentDirectoryW`** |
| `src/network/io.cpp:56`、`src/bento/net/channel.cpp:304` 等 | `std::getenv` | ❌ 非 ASCII 值乱码，需 `_wgetenv`（§9） |

## 2. 路径分隔符：`/` vs `\`

| 场景 | `/` 是否可用 | 说明 |
|---|---|---|
| Win32 文件 API（`CreateFileW`/`MoveFileW`/`GetFullPathNameW`） | ✅ 可用 | 内核之前的路径解析同时接受两种；curl 注释原文「both back slashes and forward slashes have been supported since the earlier days of DOS at an API level」（`lib/system_win32.c:196`） |
| `cmd.exe` / `CreateProcess` 命令行 | ❌ | `cmd` 把 `/` 当参数前缀（`/c`），路径必须 `\` |
| `\\?\` 长路径 | ❌ | 前缀下**只认 `\`**，`/` 会被当作文件名的一部分 |

**做法**：内部统一存 `/`（与 Linux 一致），**只在拼给外部程序或加 `\\?\` 前**一次性转成 `\`；不要在解析中途混用。
本项目 `CleanWindows`（`filepath.cpp:126-200`）已经统一输出 `\`，语义与 Go `filepath.Clean` 对齐。

## 3. 大小写：**不可能等价**

Linux 区分 `Foo`/`foo`；Windows（NTFS）**不区分但保留大小写**。后果：

| 操作 | Linux | Windows |
|---|---|---|
| `stat("FOO")` 当文件是 `foo` | `ENOENT` | 成功 |
| `rename("a.txt","A.txt")` | 成功 | **失败**（CRT `rename` 走 `MoveFileExW`，目标被判为已存在） |
| 路径比较 | 字节比较 | 必须 `CompareStringOrdinal(..., TRUE)` 或 `_wcsicmp` |

**正确做法（仅改大小写）**：两步 rename，经唯一临时名：

```cpp
::MoveFileExW(L"a.txt", L"a.txt.tmp", 0);                    // 先挪走
::MoveFileExW(L"a.txt.tmp", L"A.txt", MOVEFILE_REPLACE_EXISTING);  // 再改回来
```

本项目 `AtomicRename`（`src/platform/atomic_file.cpp:34-48`）已用 `MoveFileExW(REPLACE_EXISTING)`；对「仅大小写」仍建议走上面的两步，避免目标被判存在的实现差异。
**注意**：`filepath.cpp` 的 `Rel`（`:1006`）用 `base == target` 做字节比较——这与 Go `filepath.Rel` 一致，但**不等价于文件系统语义**（`C:\Foo` 与 `c:\foo` 是同一目录却会算出 `..`）。

## 4. 长路径：`MAX_PATH=260` 与 `\\?\`

| 项 | 规则 |
|---|---|
| 默认上限 | 260 字符（`MAX_PATH`，含盘符与 `\0` 余量）；超了 `CreateFileW` 返回 `ERROR_PATH_NOT_FOUND`(3) 或 `ERROR_FILENAME_EXCED_RANGE`(206) |
| 突破方式 | 加 `\\?\` 前缀（`\\?\C:\...`；UNC 用 `\\?\UNC\server\share\...`） |
| 前缀下**禁用** | `/`（只认 `\`）、`.`/`..`（**不解析**，必须提前规范化）、相对路径、尾随空格/点的自动裁剪 |
| Win10 1607+ | 应用 manifest 声明 `longPathAware` + 注册表 `LongPathsEnabled=1` 后，可免前缀 |
| 其余限制 | 单段名 ≤255；总长上限约 32767 |

```cpp
// 只对「已是绝对路径、且已全为 \」的输入加前缀；相对路径必须先 GetFullPathNameW
std::wstring ToLongPath(std::wstring p) {
  if (p.rfind(L"\\\\?\\", 0) == 0) return p;                       // 已有前缀
  for (wchar_t& c : p) if (c == L'/') c = L'\\';                    // 前缀下 / 无效
  if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\')
      return L"\\\\?\\UNC\\" + p.substr(2);                         // UNC
  if (p.size() >= 3 && p[1] == L':' && p[2] == L'\\')
      return L"\\\\?\\" + p;                                        // 盘符
  return p;                                                         // 相对路径不合法
}
```

**顺序很重要**：先用 `GetFullPathNameW` 把 `.`/`..` 干掉，再 `ToLongPath`——`\\?\` 下 `..` 不会回退，`C:\a\..\b` 会去找字面名为 `..` 的目录。
**本项目现状**：全仓 grep 无 `\\?\` 处理、无 `MAX_PATH` 常量、CMake 不生成 manifest → **长路径当前不可用**（属已知缺口，不是等价实现）。

## 5. 保留文件名：`CON`/`PRN`/`AUX`/`NUL`/`COM1-9`/`LPT1-9`

这些名字在 Win32 层被解析成**设备**，**即使带扩展名**：`NUL.txt`、`CON.tar.gz` 都等于设备本身。
`CreateFileW(L"C:\\tmp\\CON")` 不会失败——它打开控制台；写进去的内容消失。

| 判定 | 说明 |
|---|---|
| Windows 有等价概念吗 | **没有**（Linux 只有 `/` 与 `\0` 两个非法字节，无设备名占位） |
| 正确处理 | **显式拒绝**：创建/打开前对「去掉目录、去掉扩展名、去尾随空格点」的基名做名单比较 |
| 不要依赖 | `\\?\` 前缀**不能**可靠绕过保留名（设备名在对象管理器层解析） |

```cpp
bool IsReservedBase(std::wstring_view base) {   // base 不含目录
  while (!base.empty() && (base.back() == L' ' || base.back() == L'.')) base.remove_suffix(1);
  const auto dot = base.find(L'.');
  std::wstring stem(base.substr(0, dot));
  for (auto& c : stem) c = static_cast<wchar_t>(::towupper(c));
  if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL") return true;
  return stem.size() == 4 &&
         (stem.rfind(L"COM", 0) == 0 || stem.rfind(L"LPT", 0) == 0) &&
         stem[3] >= L'1' && stem[3] <= L'9';
}
```

## 6. 非法字符与「名字被静默改写」

| 项 | Linux | Windows |
|---|---|---|
| 非法字符 | `/` 与 `\0` | `< > : " / \| ? *` 与 `0x00-0x1F`；`\\?\` 下 `?`/`*` 仍不可作通配 |
| 尾随空格/点 | 合法 | **Win32 会静默去掉**（`"foo. "` → `"foo"`）；`\\?\` 下保留 |
| 保留的设备名 | 无 | 见 §5 |
| 最大段长 | 255 字节 | 255 字符 |

**做法**：写路径前做一次校验，把「非法字符 / 保留名 / 尾随空格点」三类一起拒绝（与 §5 同一个函数入口），返回明确错误码——**不要**替换成 `_`，那会造成两个不同输入映射到同一文件。
本项目当前**没有**这层校验（`os::File`/`config` 都直接透传路径），属待补项。

## 7. 符号链接 / junction

| 概念 | Linux | Windows |
|---|---|---|
| 链接类型 | symlink（任意路径） | symlink（Vista+，需 `SeCreateSymbolicLinkPrivilege`，或 Win10 1703+ 开发者模式 + `SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE`） |
| 目录挂载 | bind mount | **junction**（`IO_REPARSE_TAG_MOUNT_POINT`，`0xA0000003`，任意用户可建，只能指向本地目录） |
| 识别 | `lstat` 的 `S_ISLNK` | `GetFileAttributesW` 的 `FILE_ATTRIBUTE_REPARSE_POINT`；tag 要用 `FindFirstFileW` 的 `dwReserved0` 或 `FSCTL_GET_REPARSE_POINT` |
| 读目标 | `readlink` | `CreateFileW(FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS)` + `DeviceIoControl(FSCTL_GET_REPARSE_POINT)` |
| 相对目标 | `readlink` 原样返回 | `SYMLINK_FLAG_RELATIVE`（`0x1`）标记；`SubstituteName` 里可能是 `\??\C:\...`，要剥前缀 |

libuv 的分派是完整参考（`src/win/fs.c:fs__readlink_handle:186-346`）：`IO_REPARSE_TAG_SYMLINK` / `IO_REPARSE_TAG_LX_SYMLINK`（WSL 的 Linux 链接，原始字节） / `IO_REPARSE_TAG_MOUNT_POINT`（junction，剥 `\??\`） / `IO_REPARSE_TAG_APPEXECLINK`（商店应用），其余一律 `ERROR_SYMLINK_NOT_SUPPORTED`——**不认识的 tag 必须报错，不能当普通文件**。

`std::filesystem::symlink_status` 在 MSVC 上能识别 reparse point，但**拿不到原始 tag**，所以 junction 与 symlink 分不开；需要区分时必须走 `DeviceIoControl`。

## 8. `realpath` 与 `GetFullPathName`：两个完全不同的东西

| API | 做什么 | 做什么**不**做 | 最低版本 |
|---|---|---|---|
| `GetFullPathNameW` | 词法规范化：补当前目录、消 `.`/`..`、转绝对路径 | **不解析符号链接**、**不检查存在**、**不做大小写归一** | XP |
| `GetFinalPathNameByHandleW` | 真 `realpath`：解析全部 reparse point，返回最终路径 | 需要能打开句柄（存在性由 `CreateFileW` 决定）；返回带 `\\?\` 前缀 | Vista+ |
| `PathCchCanonicalizeEx` | 词法规范化（`api-ms-win-core-path-l1-1-0.dll`） | 同 `GetFullPathNameW` | Win8+（Win7 需回退 `PathCanonicalizeW`） |

```cpp
// realpath 的等价实现（Vista+）
bool RealPath(std::string_view utf8, std::string* out) {
  std::wstring w;
  if (!ToWide(utf8, &w)) return false;
  HANDLE h = ::CreateFileW(w.c_str(), 0,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);          // 目录必须带 BACKUP_SEMANTICS
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD n = ::GetFinalPathNameByHandleW(h, nullptr, 0, VOLUME_NAME_DOS);
  std::wstring buf(n, L'\0');
  n = ::GetFinalPathNameByHandleW(h, buf.data(), n, VOLUME_NAME_DOS);
  ::CloseHandle(h);
  buf.resize(n);
  if (buf.rfind(L"\\\\?\\UNC\\", 0) == 0) buf = L"\\\\" + buf.substr(8);   // \\?\UNC\s\s → \\s\s
  else if (buf.rfind(L"\\\\?\\", 0) == 0) buf.erase(0, 4);                 // \\?\C:\ → C:\
  return ToUtf8(buf, out);
}
```

CPython 的 `join`/`canonicalize`（`PC/getpathp.c:250-313`）演示了「Win8+ 用 `PathCch*`、Win7 回退 `Path*`」的运行时探测法：`LoadLibraryExW(L"api-ms-win-core-path-l1-1-0.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32)` + `GetProcAddress`，取不到就用老 API。

## 9. 环境变量与环境块

| 项 | Linux | Windows |
|---|---|---|
| 分隔符 | `:`（`PATH`） | `;`（`PATH`，且 `;` 不能出现在目录名里） |
| 单项长度 | 无硬限 | `SetEnvironmentVariableW` 上限 32767 |
| 读取 | `getenv`（字节） | `GetEnvironmentVariableW` / `_wgetenv`；`getenv` 是 **ANSI** |
| 环境块 | `environ`（`char**`，`NULL` 结尾） | `GetEnvironmentStringsW()`：`\0` 分隔、**`\0\0` 结尾** |
| 隐藏项 | 无 | `=C:=C:\dir` 这类以 `=` 开头的项（每盘符一个「当前目录」），**必须跳过** |

```cpp
// 环境块遍历：注意双 \0 结尾与 = 开头的隐藏项
std::vector<std::pair<std::string, std::string>> Environ() {
  std::vector<std::pair<std::string, std::string>> items;
  wchar_t* env = ::GetEnvironmentStringsW();
  if (env == nullptr) return items;
  for (const wchar_t* p = env; *p != L'\0'; p += std::wcslen(p) + 1) {
    std::wstring_view kv(p);
    if (kv.size() > 1 && kv[0] == L'=') continue;               // 跳过 =C:=...
    const auto eq = kv.find(L'=', 1);
    if (eq == std::wstring_view::npos) continue;
    std::string k, v;
    if (ToUtf8(kv.substr(0, eq), &k) && ToUtf8(kv.substr(eq + 1), &v))
      items.emplace_back(std::move(k), std::move(v));
  }
  ::FreeEnvironmentStringsW(env);                                // 必须释放
  return items;
}
```

libuv 同款逻辑在 `src/win/util.c:uv_os_environ:1214-1282`（含 `strchr(buf + 1, '=')` 跳过隐藏项）。
**本项目现状**：`std::getenv` 散落在 `src/network/io.cpp:56`、`src/bento/net/channel.cpp:304`、`src/tunnel/protocol.cpp:656` 等处——全部分支的判断值都是 ASCII，暂时安全；**一旦有非 ASCII 值就会变成 `?`**。若在 Windows 上解析 `PATH`，注意用 `;` 而不是 `:`。

## 10. `argv` 编码：`main(char**)` 拿到的**不是 UTF-8**

| 入口 | `argv` 编码 | 说明 |
|---|---|---|
| `main(int, char**)` | **系统代码页（CP_ACP）** | CRT 用 `GetCommandLineA` + ANSI 转换；中文 Windows 下是 GBK |
| `wmain(int, wchar_t**)` | UTF-16 | MSVC 支持；需要把入口点设为 `wmain`（CMake 默认链接器会按符号找 `main`，含 `wmain` 时需 `/ENTRY` 或直接可被 CRT 识别） |
| `GetCommandLineW` + `CommandLineToArgvW` | UTF-16 | 运行期取，最稳；`CommandLineToArgvW` 在 `shell32.lib`，结果用 `LocalFree` 释放 |
| `GetCommandLineA` | CP_ACP | **禁用** |

```cpp
int wmain(int argc, wchar_t** argv) {          // 首选：CPython launcher 就是这样（PC/launcher.c:1998）
  std::vector<std::string> args;
  for (int i = 0; i < argc; ++i) {
    std::string s;
    if (ToUtf8(argv[i], &s)) args.push_back(std::move(s));
  }
  return Run(args);
}

// 或者不改入口点：
int argc = 0;
LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);   // Win2000+
if (argv == nullptr) return 1;
/* ... 用完 ... */
::LocalFree(argv);
```

**注意**：`CommandLineToArgvW` 与 CRT 的拆分规则**不完全一致**（空参数 `""`、`argv[0]` 的引号处理），且两者都**不做通配符展开**（Windows 程序自己展开 `*`）。`argv[0]` 不可靠——用 `GetModuleFileNameW(NULL, ...)` 取真实 exe 路径（CPython `PC/getpathp.c:548` 正是如此）。

## 11. 本项目现状：`src/path/filepath.cpp`

| 层 | 实现 | 判定 |
|---|---|---|
| 词法 | `IsWinSep`(80)、`WinVolumeLen`(83)、`CleanWindows`(126)、`Split`(701)、`IsAbs`(763)、`VolumeName`、`Rel`(989) | ✅ **符合**：盘符/UNC/反斜杠、`..` 回溯、跨盘符 `Rel` 失败都与 Go 一致 |
| `Abs` | `_getcwd`（ANSI，`:957`）+ `Join` | ❌ 非 ASCII 路径乱码；且 `_getcwd` 受 `MAX_PATH` 限制 → 应改 `GetCurrentDirectoryW` + `ToUtf8` |
| `EvalSymlinks` | `std::filesystem::weakly_canonical`（`:1100-1102`） | 🟡 **近似**：MSVC 实现走 `GetFinalPathNameByHandleW`，但不保证解析全部 reparse point，且 `weakly_*` 不要求存在 |
| `Walk` | `directory_iterator` + `u8path`（`:638`） | 🟡 编码正确（`u8path` 按 UTF-8 解释），但未处理「目录读取中途权限错误」以外的 reparse point |
| `Glob` | `directory_iterator` + `MatchWithSeparator`（`:1203-1216`） | 🟡 与 `Walk` 同源 |
| 长路径 / 保留名 / 非法字符 | **无** | ❌ 未实现（§4/§5/§6） |

文件头自述「Windows 分支用 `std::filesystem` 近似实现，**未在真机验证**」（`:15`）——与词法层的完整度形成对比：**词法可信、fs 层待验证**。
另有一条实测坑（`docs/modules/portability-plan.md:434`）：`std::filesystem` 在受限令牌下 `create_directory` 报 `ACCESS_DENIED`，改用 `CreateDirectoryW` 可绕过——这不是编码问题，是 ACL/令牌问题，别误判成 `u8path` 的错。

## 12. 参考项目索引

| 项目 | 文件:函数 | 内容 |
|---|---|---|
| libuv | `src/win/fs.c:fs__capture_path`（349-423） | 一次分配同时放 UTF-16 路径 + UTF-8 副本；`uv_wtf8_length_as_utf16` 预检 |
| libuv | `src/win/util.c:uv__convert_utf8_to_utf16`（1076-1097） | 标准转换封装（WTF-8 版） |
| libuv | `src/win/fs.c:fs__readlink_handle`（186-346） | reparse tag 分派：SYMLINK / LX_SYMLINK / MOUNT_POINT / APPEXECLINK，其余报错 |
| libuv | `src/win/fs.c:fs__realpath_handle`（3026-3073） | `GetFinalPathNameByHandleW` + 剥 `\\?\`、`\\?\UNC\` |
| libuv | `src/win/fs.c:fs__create_junction`（2781-2890） | junction 的 `REPARSE_DATA_BUFFER` 构造与 `\??\` 前缀处理 |
| libuv | `src/win/util.c:uv_os_environ`（1214-1282） | 环境块遍历、跳过 `=` 开头的隐藏项 |
| libuv | `src/win/dl.c:uv_dlopen`（28-48） | 加载 DLL 前先转 UTF-16（`WCHAR filename_w[32768]`） |
| CPython | `PC/getpathp.c:join`（250-274） | `PathCchCombineEx` 动态取 + `PathCombineW` 回退（Win7 兼容范式） |
| CPython | `PC/getpathp.c:canonicalize`（283-313） | `PathCchCanonicalizeEx` / `PathCanonicalizeW` 回退 |
| CPython | `PC/getpathp.c:get_program_full_path`（540-592） | `GetModuleFileNameW(NULL, ...)` 取 exe 路径（argv[0] 不可靠） |
| CPython | `PC/launcher.c:1998` | `wmain(int, wchar_t**)` |
| curl | `lib/system_win32.c:196` | 注释明确「API 层同时接受 `\` 与 `/`，命令行不支持」 |
| 本项目 | `src/path/filepath.cpp:80-200`、`:701-812`、`:943-973` | Windows 词法（`CleanWindows`/`Split`/`IsAbs`/`Abs`） |
| 本项目 | `src/platform/atomic_file.cpp:20-48` | `ToWide` + `MoveFileExW` 的正确样板 |

## 13. 本章状态

| 节 | 状态 |
|---|---|
| §1 编码 A/W + 转换 | ✅ 含可落地 `ToWide`/`ToUtf8` + WTF-8 说明 |
| §2 分隔符 | ✅ |
| §3 大小写 | ✅ 含两步 rename |
| §4 长路径 | ✅ 含 `ToLongPath` + 「前缀下禁用」清单 |
| §5 保留名 | ✅ 含拒绝函数 |
| §6 非法字符 | ✅ 含尾随空格/点被静默改写 |
| §7 symlink/junction | ✅ 含 tag 数值与「未知 tag 必须报错」 |
| §8 realpath | ✅ 含 `GetFinalPathNameByHandleW` 实现与 `\\?\` 剥离 |
| §9 环境变量 | ✅ 含环境块遍历 / `;` / 隐藏项 |
| §10 `argv` | ✅ 含 `wmain` 与 `CommandLineToArgvW` 两种写法 |
| §11 本项目 | 🟡 词法「符合」已核实；fs 层（`Abs` 的 `_getcwd`、长路径、保留名）**待修** |
| 未核实 | Windows 真机上 `Walk`/`Glob` 对 junction 与长路径的行为（文件头自述未验证） |
