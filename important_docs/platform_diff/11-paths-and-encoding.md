# 11 · 路径与编码

> **覆盖**：`char*`（UTF-8）vs `wchar_t*`（UTF-16）、`CreateFileA`/`CreateFileW`、分隔符、大小写、`MAX_PATH`/`\\?\`、保留名、非法字符、symlink/junction、`realpath`、环境块、`argv`
> **判定标准**：见 [00-method.md](00-method.md)
> **本项目最痛的坑（已修）**：`Abs` 曾用 ANSI `_getcwd`（中文路径按系统代码页返回，再当 UTF-8 用就是乱码）；2026-11-11 核对已改为 `GetCurrentDirectoryW` 两阶段（`src/path/filepath.cpp:1036-1052`），原 `_getcwd` 调用已不存在；而同文件的 `CleanWindows`（词法层）反而是全项目最完整的一段。

## 0. 一页结论

| 能力 | 判定 | 正确做法 | 最低版本 |
|---|---|---|---|
| 路径编码 | **近似等价** | 内部一律 UTF-8 `std::string`；**只在调 Win32 前**转 UTF-16，用 `W` 版 API | Win2000 / XP |
| `CreateFileA` 系列 | **不可能等价（禁用）** | 受 `CP_ACP` 影响，中文 Windows 下非 ASCII 路径必错 | —— |
| 分隔符 | **近似等价** | Win32 API 同时接受 `/` 与 `\`；`cmd.exe`/命令行只认 `\` | —— |
| 大小写 | **不可能等价** | Linux 区分、Windows 不区分；`rename` 只改大小写需两步 | —— |
| 长路径 | **近似等价** | `\\?\` 前缀（全 `\`、无 `.`/`..`、必须绝对路径） | Win2000+；Win10 1607+ 可免前缀 |
| 保留名 / 非法字符 | **不可能等价** | 显式拒绝：`CON`/`NUL`/`COM1`…（带扩展名也算）；`< > : " / \| ? *` 与 `0x00-0x1F` | —— |
| symlink / junction | **近似等价** | `FILE_ATTRIBUTE_REPARSE_POINT` + `FSCTL_GET_REPARSE_POINT` | Win2000 / Vista（symlink） |
| `realpath` | **近似等价** | `GetFinalPathNameByHandleW` + 剥 `\\?\` 前缀 | Vista+ |
| 环境变量 | **近似等价** | `GetEnvironmentVariableW`；环境块 `\0` 分隔、`\0\0` 结尾；`PATH` 用 `;` | Win2000 |
| `argv` | **不可能等价** | `main(char**)` 是 ANSI → `wmain` 或 `GetCommandLineW`+`CommandLineToArgvW` | Win2000 |

## 1. 编码：只有 `W` 版是对的

Linux 的路径是 `char*`，全系统约定 UTF-8；Windows 有**两套**：`CreateFileA` 收 `CP_ACP`（进程启动时的系统 ANSI 代码页，中文=936/日文=932/西欧=1252），`CreateFileW` 收 UTF-16LE。`A` 版内部只是把 `CP_ACP` 转 UTF-16 再调 `W` 版——非 ASCII 字符在这一步就可能变成 `?`，且**同一二进制在不同语言系统行为不同**。所以：**只用 `W` 版**。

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
                               static_cast<int>(w.size()), out->data(), n, nullptr, nullptr) == n;
}
```

**注意**：两阶段调用（先查长度再分配），返回长度**包含**终止符；本项目多处仍是 `CP_UTF8, 0`（`src/platform/atomic_file.cpp:22`、`src/os/proc.cpp:956`），非法 UTF-8 会被**静默替换**成 `U+FFFD`，建议统一加 flag。
另外，Windows 文件名可能含**孤立代理项**（历史遗留），严格 UTF-8 表示不了；libuv 用 **WTF-8**（`uv_wtf8_length_as_utf16`/`uv_wtf8_to_utf16`，`src/win/dl.c:35-40`、`src/win/fs.c:fs__capture_path:364`）。本项目可先用严格模式，但读目录/读链接遇到时必须**显式报错**，不能静默截断。

**本项目现状**：

| 位置 | 实现 | 判定 |
|---|---|---|
| `src/platform/atomic_file.cpp:20-29`、`src/os/proc.cpp:956` | `ToWide` + `MoveFileExW` / `MultiByteToWideChar` | ✅ 基本正确（缺 `MB_ERR_INVALID_CHARS`） |
| `src/path/filepath.cpp:1036-1052` | `GetCurrentDirectoryW` 两阶段（先查长度再分配） | ✅ 已换（2026-11-11 核对：`_getcwd` 已不在文件中） |
| `src/network/io.cpp:56`、`src/bento/net/channel.cpp:304` | `std::getenv` | ❌ 非 ASCII 值乱码，需 `_wgetenv`（§9） |

## 2. 路径分隔符：`/` vs `\`

| 场景 | `/` 可用？ | 说明 |
|---|---|---|
| Win32 文件 API（`CreateFileW`/`MoveFileW`/`GetFullPathNameW`） | ✅ | curl 注释原文「both back slashes and forward slashes have been supported since the earlier days of DOS at an API level」（`lib/system_win32.c:196`） |
| `cmd.exe` / `CreateProcess` / `\\?\` 路径 | ❌ | `cmd` 把 `/` 当参数前缀；`\\?\` 前缀下**只认 `\`**，`/` 会被当成文件名字符 |

内部统一存 `/`（与 Linux 一致），**只在拼给外部程序或加 `\\?\` 前**一次性转 `\`；不要中途混用。本项目 `CleanWindows`（`filepath.cpp:126-200`）已统一输出 `\`，与 Go `filepath.Clean` 对齐。

## 3. 大小写：**不可能等价**

Linux 区分 `Foo`/`foo`；NTFS **不区分但保留大小写**。后果：`stat("FOO")` 在 Linux 上 `ENOENT`、Windows 上成功；路径比较必须用 `CompareStringOrdinal(..., TRUE)` 或 `_wcsicmp`；`rename("a.txt","A.txt")` 在 Windows 上**失败**（CRT 走 `MoveFileExW`，目标被判为已存在）。

**正确处理（仅改大小写）**：经唯一临时名两步 rename：

```cpp
::MoveFileExW(L"a.txt", L"a.txt.tmp", 0);
::MoveFileExW(L"a.txt.tmp", L"A.txt", MOVEFILE_REPLACE_EXISTING);
```

本项目 `AtomicRename`（`src/platform/atomic_file.cpp:34-48`）已用 `MoveFileExW(REPLACE_EXISTING)`，仅大小写场景仍建议走两步。另注意 `filepath.cpp` 的 `Rel`（按函数名定位；`:1006` 现为 `MatchChecked`，行号已漂移）用字节比较 `base == target`——与 Go `filepath.Rel` 一致，但**与文件系统语义不一致**（`C:\Foo` 与 `c:\foo` 是同一目录却会算出 `..`）。

## 4. 长路径：`MAX_PATH=260` 与 `\\?\`

| 项 | 规则 |
|---|---|
| 默认上限 | 260 字符（`MAX_PATH`）；超了 `CreateFileW` 返回 `ERROR_PATH_NOT_FOUND`(3) 或 `ERROR_FILENAME_EXCED_RANGE`(206)；单段名 ≤255，总长约 32767 |
| 突破方式 | `\\?\C:\...`；UNC 用 `\\?\UNC\server\share\...` |
| 前缀下**禁用** | `/`（只认 `\`）、`.`/`..`（**不解析**，必须提前规范化）、相对路径、尾随空格/点的自动裁剪 |
| Win10 1607+ | manifest 声明 `longPathAware` + 注册表 `LongPathsEnabled=1` 可免前缀 |

```cpp
// 只对「已是绝对路径且已全为 \」的输入加前缀；相对路径必须先 GetFullPathNameW
std::wstring ToLongPath(std::wstring p) {
  if (p.rfind(L"\\\\?\\", 0) == 0) return p;                    // 已有前缀
  for (wchar_t& c : p) if (c == L'/') c = L'\\';                 // 前缀下 / 无效
  if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\') return L"\\\\?\\UNC\\" + p.substr(2);  // UNC
  if (p.size() >= 3 && p[1] == L':' && p[2] == L'\\') return L"\\\\?\\" + p;                    // 盘符
  return p;                                                      // 相对路径不合法
}
```

**顺序很重要**：先用 `GetFullPathNameW` 消掉 `.`/`..`，再 `ToLongPath`——`\\?\` 下 `C:\a\..\b` 会把 `..` 当字面目录名。
**本项目现状**：全仓无 `\\?\` 处理、无 `MAX_PATH` 常量、CMake 不生成 manifest → **长路径当前不可用**（已知缺口，不是等价实现）。

## 5. 保留文件名：`CON`/`PRN`/`AUX`/`NUL`/`COM1-9`/`LPT1-9`

这些名字在 Win32 层被解析成**设备**，**即使带扩展名**：`NUL.txt`、`CON.tar.gz` 都等于设备本身。`CreateFileW(L"C:\\tmp\\CON")` 不会失败——它打开控制台，写进去的内容消失。Linux 只有 `/` 与 `\0` 两个非法字节，**没有对应概念**。正确处理：创建/打开前对「去掉目录、去掉扩展名、去尾随空格点」的基名做名单比较，命中即拒绝，**不要**依赖 `\\?\` 绕过（设备名在对象管理器层解析）。

```cpp
bool IsReservedBase(std::wstring_view base) {      // base 不含目录
  while (!base.empty() && (base.back() == L' ' || base.back() == L'.')) base.remove_suffix(1);
  std::wstring stem(base.substr(0, base.find(L'.')));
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
| 非法字符 / 尾随空格点 | `/` 与 `\0` 非法 | `< > : " / \| ? *` 与 `0x00-0x1F`；**Win32 静默去掉**尾随空格与点（`"foo. "` → `"foo"`），`\\?\` 下保留 |

写路径前把「非法字符 / 保留名 / 尾随空格点」三类一起校验并返回明确错误码——**不要**替换成 `_`，那会让两个不同输入映射到同一文件。本项目当前**没有**这层校验（`os::File`/`config` 直接透传路径；只有 `File::Open` 拦了内嵌 `\0`），见 §12（待实现）。

## 7. 符号链接 / junction

| 概念 | Linux | Windows |
|---|---|---|
| symlink | `lstat` 的 `S_ISLNK` / `readlink` | Vista+；`IO_REPARSE_TAG_SYMLINK`(0xA000000C)；创建需 `SeCreateSymbolicLinkPrivilege`，或 Win10 1703+ 开发者模式 + `SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE` |
| 目录挂载 | bind mount | **junction**：`IO_REPARSE_TAG_MOUNT_POINT`(0xA0000003)，任意用户可建，只能指本地目录 |
| 识别 / 读目标 | `lstat` / `readlink` | `FILE_ATTRIBUTE_REPARSE_POINT` 判类别、tag 用 `FindFirstFileW` 的 `dwReserved0`；读目标用 `CreateFileW(FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS)` + `DeviceIoControl(FSCTL_GET_REPARSE_POINT)`，`SYMLINK_FLAG_RELATIVE`(0x1) 判相对，`\??\C:\...` 要剥前缀 |

libuv 的分派是完整参考（`src/win/fs.c:fs__readlink_handle:186-346`）：`SYMLINK` / `LX_SYMLINK`（WSL 的 Linux 链接，原始字节）/ `MOUNT_POINT` / `APPEXECLINK`（商店应用），其余一律 `ERROR_SYMLINK_NOT_SUPPORTED`——**不认识的 tag 必须报错，不能当普通文件**；`std::filesystem::symlink_status` 在 MSVC 上能识别 reparse point，但**拿不到原始 tag**，junction 与 symlink 分不开，需要区分时必须走 `DeviceIoControl`。

## 8. `realpath` 与 `GetFullPathName`：两个完全不同的东西

| API | 做什么 | 做什么**不**做 | 最低版本 |
|---|---|---|---|
| `GetFullPathNameW` | 词法规范化：补当前目录、消 `.`/`..` | **不解析符号链接**、**不检查存在**、**不做大小写归一** | XP |
| `GetFinalPathNameByHandleW` | 真 `realpath`：解析全部 reparse point | 需能打开句柄；返回带 `\\?\` 前缀 | Vista+ |

```cpp
bool RealPath(std::string_view utf8, std::string* out) {          // Vista+
  std::wstring w;
  if (!ToWide(utf8, &w)) return false;
  HANDLE h = ::CreateFileW(w.c_str(), 0,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);        // 目录必须带 BACKUP_SEMANTICS
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD n = ::GetFinalPathNameByHandleW(h, nullptr, 0, VOLUME_NAME_DOS);
  std::wstring buf(n, L'\0');
  n = ::GetFinalPathNameByHandleW(h, buf.data(), n, VOLUME_NAME_DOS);
  ::CloseHandle(h);
  buf.resize(n);
  if (buf.rfind(L"\\\\?\\UNC\\", 0) == 0) buf = L"\\\\" + buf.substr(8);  // → \\s\s
  else if (buf.rfind(L"\\\\?\\", 0) == 0) buf.erase(0, 4);                // → C:\
  return ToUtf8(buf, out);
}
```

词法规范化还有一个 Win8+ 的 `PathCchCanonicalizeEx`（`api-ms-win-core-path-l1-1-0.dll`），Win7 上必须回退 `PathCanonicalizeW`——CPython 的 `join`/`canonicalize`（`PC/getpathp.c:250-313`）就是「`LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)` + `GetProcAddress`，取不到用老 API」的范式。

## 9. 环境变量与环境块

| 项 | Linux | Windows |
|---|---|---|
| 分隔符 | `:`（`PATH`） | `;`（且 `;` 不能出现在目录名里） |
| 读取 | `getenv`（字节） | `GetEnvironmentVariableW` / `_wgetenv`；`getenv` 是 **ANSI**；单项上限 32767 |
| 环境块 | `environ`（`char**`，`NULL` 结尾） | `GetEnvironmentStringsW()`：`\0` 分隔、**`\0\0` 结尾**；`=C:=C:\dir` 这类以 `=` 开头的隐藏项**必须跳过** |

```cpp
// 环境块遍历：双 \0 结尾 + 隐藏项；遍历完必须 FreeEnvironmentStringsW
std::vector<std::pair<std::string, std::string>> Environ() {
  std::vector<std::pair<std::string, std::string>> items;
  wchar_t* env = ::GetEnvironmentStringsW();
  if (env == nullptr) return items;
  for (const wchar_t* p = env; *p != L'\0'; p += std::wcslen(p) + 1) {
    std::wstring_view kv(p);
    if (kv.size() > 1 && kv[0] == L'=') continue;                 // 跳过 =C:=...
    const auto eq = kv.find(L'=', 1);
    std::string k, v;
    if (eq != std::wstring_view::npos &&
        ToUtf8(kv.substr(0, eq), &k) && ToUtf8(kv.substr(eq + 1), &v))
      items.emplace_back(std::move(k), std::move(v));
  }
  ::FreeEnvironmentStringsW(env);
  return items;
}
```

libuv 同款在 `src/win/util.c:uv_os_environ:1214-1282`（用 `strchr(buf + 1, '=')` 跳过隐藏项）。**本项目现状**：`std::getenv` 散落在 `src/network/io.cpp:56`、`src/bento/net/channel.cpp:304`、`src/tunnel/protocol.cpp:656`——判断值目前都是 ASCII，暂时安全；一旦有非 ASCII 值就会变 `?`。解析 `PATH` 时用 `;` 而非 `:`。

## 10. `argv` 编码：`main(char**)` 拿到的**不是 UTF-8**

| 入口 | `argv` 编码 | 说明 |
|---|---|---|
| `main(int, char**)` / `wmain(int, wchar_t**)` | **CP_ACP** / UTF-16 | CRT 用 `GetCommandLineA` + ANSI 转换；`wmain` 是首选（`PC/launcher.c:1998`） |
| `GetCommandLineW` + `CommandLineToArgvW` | UTF-16 | 运行期取；`CommandLineToArgvW` 在 `shell32.lib`，结果 `LocalFree`（`GetCommandLineA` 是 CP_ACP，**禁用**） |

```cpp
int wmain(int argc, wchar_t** argv) {          // 首选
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

**注意**：`CommandLineToArgvW` 与 CRT 的拆分规则**不完全一致**（空参数 `""`、`argv[0]` 的引号处理），且两者都**不做通配符展开**（Windows 程序自己展开 `*`）。`argv[0]` 不可靠——用 `GetModuleFileNameW(NULL, ...)` 取真实 exe 路径（CPython `PC/getpathp.c:548`）。

## 11. 本项目现状：`src/path/filepath.cpp`

| 层 | 实现 | 判定 |
|---|---|---|
| 词法 | `IsWinSep`(80)、`WinVolumeLen`(83)、`CleanWindows`(126)、`Split`(701)、`IsAbs`(763)、`VolumeName`、`Rel`(989) | ✅ **符合**：盘符/UNC/反斜杠、`..` 回溯、跨盘符 `Rel` 失败均与 Go 一致 |
| `Abs` | `_getcwd`（ANSI，`:957`）+ `Join` | ❌ 非 ASCII 乱码、受 `MAX_PATH` 限制 → 应改 `GetCurrentDirectoryW` + `ToUtf8` |
| `EvalSymlinks` | `std::filesystem::weakly_canonical`（`:1100-1102`） | 🟡 近似等价：MSVC 实现走 `GetFinalPathNameByHandleW`，但不保证解析全部 reparse point，`weakly_*` 也不要求存在 |
| `Walk` / `Glob` | `directory_iterator` + `u8path`（`:638`、`:1203-1216`） | 🟡 编码正确（`u8path` 按 UTF-8 解释），reparse point 未特判 |
| 长路径 / 保留名 / 非法字符 | **无** | ❌ 未实现（§4/§5/§6；校验层设计见 §12） |

文件头自述「Windows 分支用 `std::filesystem` 接近实现，**未在真机验证**」（`:15`）——词法可信、fs 层待验证。另有一条实测坑（`docs/modules/portability-plan.md:434`）：`std::filesystem` 在受限令牌下 `create_directory` 报 `ACCESS_DENIED`，改用 `CreateDirectoryW` 可绕过——这是 ACL/令牌问题，**别误判成 `u8path` 编码错**。

## 12. 路径校验层的设计（本项目待实现）

§6 的三类校验目前**没有实现**：`File::Open` 只拦了内嵌 `\0`（`src/os/file.cpp:250` 的 `ContainsNul`，防「静默截断到另一个路径」），非法字符 / 保留名 / 尾随空格点仍原样交给 `CreateFileW`——`C:\tmp\CON` 会打开控制台（写进去的内容消失）、`a:b` 要等内核报错、`"foo. "` 会**成功但落在 `foo`**。全仓 `grep ValidateWindowsPath` 0 命中，本节是可落地的设计，代码尚未落盘。

### 12.1 三类校验与「不许替换」原则

| 类别 | 判据 | 为什么必须拒绝而不是修正 |
|---|---|---|
| 非法字符 | 段内出现 `< > : " \| ? *` 或 `0x00-0x1F`（`/`、`\` 是分隔符，拆段后不会出现在段内） | 替换成 `_` 会让 `a:b` 与 `a_b` 落到**同一个文件**：两个不同输入静默合并，调用方永远不知道自己写错了 |
| 保留名 | 去目录、去扩展名、去尾随空格点后，主干大写 ∈ {`CON`,`PRN`,`AUX`,`NUL`} ∪ {`COM`,`LPT`}+`1..9`；**带扩展名也算**（`NUL.txt` 仍是设备） | Win32 在对象管理器层解析设备名，`CreateFileW` **不报错**：写进 `NUL` 的数据消失，打开 `CON` 读到的是控制台 |
| 尾随空格/点 | 段尾是 `' '` 或 `'.'` | Win32 **静默**去掉（`"foo. "` → `"foo"`）：调用方以为创建了 `foo. `，实际是 `foo`，下次按原名打不开 |

**统一原则**：校验失败返回**明确错误码**（`EINVAL` / `ENAMETOOLONG`），由调用方决定报错还是改名；**禁止**在校验层做字符替换或截断——那是把错误藏起来，违反 [`00-method.md`](00-method.md) §3 的「不可能等价必须显式拒绝」。

### 12.2 接口与实现

```cpp
// include/go2cpp/path/validate.hpp（新增；纯词法、无系统调用，可表驱动单测）
enum class PathError : std::uint8_t {
  kNone = 0,
  kEmpty,               // 空路径
  kIllegalCharacter,    // < > : " | ? * 或 0x00-0x1F（'/'、'\' 是分隔符）
  kReservedName,        // CON/PRN/AUX/NUL/COM1-9/LPT1-9（带扩展名也算）
  kTrailingSpaceOrDot,  // 段尾空格或点（Win32 会静默去掉）
  kComponentTooLong,    // 单段 > 255 个 UTF-16 码元
  kPathTooLong,         // 总长 > 32767
};

/// @brief 校验「将来要在 Windows 上打开/创建」的路径是否会被 Win32 层改写、
///        或解析成设备；**只做词法检查，不访问文件系统**。
/// @param path [in] 待校验路径；'/' 与 '\' 都按 Windows 语义拆段。
/// @param error [out] 失败原因；可为 nullptr；成功写 kNone，失败写具体码。
/// @return true=可原样交给 CreateFileW/CreateDirectoryW；
///         false=**必须**拒绝（EINVAL/ENAMETOOLONG），不要替换字符后重试。
bool ValidateWindowsPath(const std::filesystem::path& path, PathError* error);

bool IsIllegalCharacter(wchar_t c) {
  switch (c) {
    case L'<': case L'>': case L':': case L'"': case L'|':
    case L'?': case L'*': return true;
    default: return c < 0x20;          // 含内嵌 '\0'
  }
}

// 本函数在 _WIN32 下编译；非 Windows 的「预检版」先把 UTF-8 按 '\' 拆段再
// ToWide（§1），然后复用同一套 IsIllegalCharacter / IsReservedBase。
bool ValidateWindowsPath(const std::filesystem::path& path, PathError* error) {
  PathError local = PathError::kNone;
  PathError& err = error != nullptr ? *error : local;
  err = PathError::kNone;
  if (path.empty()) { err = PathError::kEmpty; return false; }
  if (path.native().size() > 32767U) { err = PathError::kPathTooLong; return false; }
  // relative_path() 已剥掉 root_name/root_directory：盘符的 ':'、UNC 的
  // \\server 不参与段校验（share 名由 \\?\UNC 层单独校验）。
  for (const std::filesystem::path& part : path.relative_path()) {
    const std::wstring name = part.native();
    if (name.empty() || name == L"." || name == L"..") continue;   // 相对成分
    if (name.size() > 255U) { err = PathError::kComponentTooLong; return false; }
    if (name.back() == L' ' || name.back() == L'.') {
      err = PathError::kTrailingSpaceOrDot;
      return false;
    }
    for (const wchar_t c : name) {
      if (IsIllegalCharacter(c)) { err = PathError::kIllegalCharacter; return false; }
    }
    if (IsReservedBase(name)) { err = PathError::kReservedName; return false; }
  }
  return true;
}
```

`IsReservedBase` 直接复用 §5 的实现（已含「去扩展名 + 去尾随空格点 + 大写」）；`0x00-0x1F` 用 `c < 0x20` 一次覆盖。**性能**：纯词法、O(路径长度)、无系统调用；与大小写冲突检测的目录扫描不是一个量级（见 [`13-equivalence-matrix.md`](13-equivalence-matrix.md) §6 第 5 项）。

### 12.3 在哪一层调用

| 调用点 | 位置 | 失败返回 |
|---|---|---|
| `os::File::Open` / `Create` | `src/os/file.cpp:234`（`ContainsNul` 之后、`RawOpen` 之前） | `kInvalidArgument` + `EINVAL` |
| `os::Dir::MkdirAll` | `include/go2cpp/os/dir.hpp:131`（逐段校验待创建部分） | `kInvalidArgument` + `EINVAL` |
| `AtomicRename` 目标名 | `src/platform/atomic_file.cpp:34`（临时名与目标名都校验） | `EINVAL`，不调 `MoveFileExW` |
| `config` 加载/写回 | 解析路径字段处 | 带**字段名 + 原值**的配置错误，fail fast |

**只做一次**：校验放最外层入口，内部函数不再重复（避免每层一次 `wstring` 拷贝）；但**读也要校验**——`CreateFileW(L"CON")` 不报错，打开成功后会读到控制台，`stat("NUL")` 同样返回成功。

## 13. 参考项目索引

| 项目 | 文件:函数 | 内容 |
|---|---|---|
| libuv | `src/win/fs.c:fs__capture_path`（349-423） | 一次分配同放 UTF-16 路径 + UTF-8 副本；`uv_wtf8_length_as_utf16` 预检 |
| libuv | `src/win/util.c:uv__convert_utf8_to_utf16`（1076-1097） | 标准转换封装（WTF-8 版） |
| libuv | `src/win/fs.c:fs__readlink_handle`（186-346） | reparse tag 分派：SYMLINK / LX_SYMLINK / MOUNT_POINT / APPEXECLINK，其余报错 |
| libuv | `src/win/fs.c:fs__realpath_handle`（3026-3073） | `GetFinalPathNameByHandleW` + 剥 `\\?\`、`\\?\UNC\` |
| libuv | `src/win/util.c:uv_os_environ`（1214-1282） | 环境块遍历、跳过 `=` 开头的隐藏项 |
| CPython | `PC/getpathp.c:join`（250-274） | `PathCchCombineEx` 动态取 + `PathCombineW` 回退（Win7 兼容范式；`canonicalize` 同法） |
| CPython | `PC/getpathp.c:get_program_full_path`（540-592） | `GetModuleFileNameW(NULL, ...)`（argv[0] 不可靠） |
| CPython | `PC/launcher.c:1998` | `wmain(int, wchar_t**)` |
| curl | `lib/system_win32.c:196` | 注释：API 层同时接受 `\` 与 `/`，命令行不支持 |
| 本项目 | `src/path/filepath.cpp:80-200`、`:701-812`、`:943-973`；`src/platform/atomic_file.cpp:20-48` | Windows 词法（`CleanWindows`/`Split`/`IsAbs`/`Abs`）；`ToWide` + `MoveFileExW` 正确样板 |

## 14. 本章状态

| 节 | 状态 |
|---|---|
| §1–§6 编码/分隔符/大小写/长路径/保留名/非法字符 | ✅ 含 `ToWide`/`ToUtf8`、WTF-8、两步 rename、`ToLongPath`、三类拒绝（设计见 §12） |
| §7–§8 symlink/realpath | ✅ 含 tag 数值、`GetFinalPathNameByHandleW` 与前缀剥离 |
| §9–§10 环境变量/`argv` | ✅ 含环境块遍历、`;`、`wmain`/`CommandLineToArgvW` |
| §11 本项目 | 🟡 词法「符合」已核实；fs 层（`_getcwd`、长路径、保留名）**待修** |
| §12 路径校验层 | 🟡 **设计完成、代码待实现**：`ValidateWindowsPath` 全仓 0 命中；§6 的三类拒绝仍靠调用方自觉 |
| 核实结论 | ⚠️ **不可验证（无 Windows 真机）**：`Walk`/`Glob` 对 junction 与长路径的行为 → 文件头自述「未在真机验证」属实，真实位置订正为 `src/path/filepath.cpp:15/135/639/1147`；交叉实测该文件 **2 处编译错误**（`:651`/`:1158` 的 `std::u8string`），Windows 分支当前编不过，运行期行为更无从验证 |
