# storage · `src/storage` 代码级迁移分析（4 文件 / 29 点）

> **本文档层级**：**代码点 → 开源库 `文件:函数` → 迁移方案**。
> `rename`/`fsync`/`pread` 的**语义层论证**已在
> [`../../platform_diff/03-file-system.md`](../../platform_diff/03-file-system.md) §1–§5 完成；
> `pread`/`pwrite` 与 IOCP 的关系在
> [`../../platform_diff/01-io-model.md`](../../platform_diff/01-io-model.md) §3–§5；
> `mmap`/`msync` 在 [`../../platform_diff/07-memory.md`](../../platform_diff/07-memory.md) §1–§4。
> **本文不重复这些论证**，只回答「这一行落到哪个开源库的哪个函数、怎么改、收到哪里」。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）；
> 本项目真树：`/UserData/CodexWorkSpace/Go2cpp`（`\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **计数依据**：`INVENTORY.md` §`src/storage`（4 文件 / 29 点）。
> **本文档引用了 `P0_questions` 的决策**：Q07（目录 `fsync`）、Q08（文件锁 advisory 语义）——决策原文见 [`../../platform_diff_P0_questions/README.md`](../../platform_diff_P0_questions/README.md)。

---

## 0. 口径与覆盖对账

### 0.1 为什么只有 4 个文件有代码点（实测，不是漏扫）

`src/storage/` 下有 **11 个 `.cpp`**，`INVENTORY.md` 只给 4 个分配了代码点
（`kv.cpp` 10、`seglog.cpp` 8、`sstable.cpp` 8、`wal.cpp` 3 = 29）。
其余 7 个（`db.cpp`、`orm.cpp`、`leveldb_kv.cpp`、`memcache.cpp`、`queue.cpp`、
`watch.cpp`、`arena.cpp`、`memtable.cpp`）在 `INVENTORY.md` 里是 0 点。

**逐个 grep 核实过**（命令见 §6.4 核实清单 1）：

```
grep -n "rename\|fsync\|fdatasync\|pread\|pwrite\|::open\|::close\|unlink\|mkdir\|
flock\|statfs\|statvfs\|mmap\|munmap\|fcntl\|ftruncate\|lseek\|opendir\|readdir\|
truncate\|sys/stat\|sys/file\|dirent\|unistd" src/storage/{db,orm,leveldb_kv,memcache,
queue,watch,arena,memtable}.cpp
→ （无输出）
```

也就是说：**storage 的持久化原语全部集中在 `kv.cpp`/`seglog.cpp`/`sstable.cpp`/
`wal.cpp` 四个文件**，其余 7 个文件要么是纯内存结构（`arena`/`memtable`/
`memcache`），要么复用 `KV` 的接口（`db`/`orm`/`leveldb_kv` 的落盘最终都走
`WalWriter`/`SSTableBuilder`）。

> **对任务提示的更正**：任务提示猜测「`db.cpp`/`orm.cpp`/`leveldb_kv.cpp` 可能有
> `flock`/`statfs`」——**实测没有**。这三个文件是 `KV` 的上层封装，不含任何
> POSIX 文件系统调用。本文按 29 点对账，不为它们编造代码点。

### 0.2 判定口径（沿用 `os.md` / `include.md`）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 目标平台有 **1:1 语义**的 API，替换后调用方无需补偿 | （本模块 0 点——文件系统原语没有一个是 1:1 的） |
| **近似等价（须论证）** | 能对齐主语义，但**原子性/持久性/句柄共享/长度返回**至少一项不同，必须写补偿 | `rename`→`MoveFileExW`；`fsync`→`FlushFileBuffers`；`pread`→`ReadFile+OVERLAPPED`；`opendir`→`FindFirstFileW`；`mmap`→`CreateFileMapping` |
| **不可能等价（须论证）** | 目标平台**没有对应能力**，只能改写算法、降级或显式不移植 | `unlink` 一个仍被 `mmap` 的文件（POSIX 允许，Windows 拒绝） |
| **不需迁移（已收口）** | 纯 `#include` / 平台门，且平台差异已由某个收口点处理 | `#include <fcntl.h>` 等 14 个 POSIX 头 |

**本模块的计数约定**：

1. **POSIX 头按行计点**（与 `include.md` §1.1.2 NT1 同口径）：`#include <fcntl.h>`
   与 `#include <unistd.h>` 各算 1 点，不合并。
2. **同一行承载多个语义时按主语义计一次**（`include.md` §0.2 约定 1）：
   `wal.cpp:293-297` 的 `#if defined(__linux__)` 分支同时是「`fdatasync` 不可用」
   与「`fsync` 兜底」两个语义，计入 1 点。
3. **`rename`/`fsync` 这类「持久化唯一提交点」的判定从严**：只要与 POSIX 的
   原子性/顺序保证有任何偏差，就不许判「等价」——本模块因此**没有等价点**。

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根（本文引用路径相对于它） |
|---|---|---|
| **SQLite** | **3.8.2** | `/tmp/refsrc/sqlite3-3.8.2/` |
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` |
| **boost** | **1.83**（Asio 1.28.2） | `/tmp/refsrc/boost/` |

> 所有 `文件:函数` 均已在上述源码树里 `read`/`grep` 确认存在；行号为该版本源码的真实行号。
> 本模块**未使用** curl/SDL2/OpenSSL——storage 不涉及网络、音视频、加密原语。

### 0.4 结论先行：29 点里真正要写代码的只有 5 处

| 类别 | 位置 | 点数 | 现状 |
|---|---|---:|---|
| **POSIX 头（不需迁移）** | `kv.cpp:36-39`、`seglog.cpp:14-17`、`sstable.cpp:8-11`、`wal.cpp:9-10` | 14 | 全部由 `platform/net_types.hpp` + `src/os/file.cpp` 收口；要改成包含收口头 |
| **目录枚举** | `kv.cpp:515/523/537`、`seglog.cpp:318/323/331` | 6 | `opendir/readdir/closedir` → `FindFirstFileW` |
| **文件删除** | `kv.cpp:623/1083/1199` | 3 | `unlink` → `DeleteFileW`；`:1199` 在 mmap 仍活着时删 → **Windows 不可能等价** |
| **`rename`/`fsync`** | `sstable.cpp:297/306`、`wal.cpp:293-297` | 3 | `sstable.cpp:297` 被 `#if defined(__linux__)` 包住，**非 Linux 静默不刷盘**（§6.3 S1） |
| **`mmap`** | `sstable.cpp:341/319` | 2 | `CreateFileMapping` + `MapViewOfFile` |
| **`truncate`** | `seglog.cpp:351` | 1 | `SetEndOfFile` / `_chsize_s` |

**本文最重要的结论**：storage 的 29 个代码点里，**14 点只是 include**，
**14 点近似等价**，**1 点不可能等价**（`kv.cpp:1199` 的「mmap 后 unlink」）。
但真正的风险不在这些单点上，而在**三条组合语义**：

1. **`sstable.cpp:296-300` 的 `#if defined(__linux__)` 让 SST 在非 Linux 上
   「写完不 fsync 就 rename」**——这违反本文件 `:872` 注释自己的承诺
   （「builder 内部 fdatasync + rename」），掉电会丢整张表；
2. **`kv.cpp:1196-1199` 注释明确依赖「已 mmap 的读者仍持有 inode」**——
   Windows 的 `DeleteFileW` 对已映射文件返回共享冲突，合并后旧段删不掉，
   目录会无限增长（本项目注释里实测过 2.6 万个 `.sst`）；
3. **`rename` 之后没有目录 `fsync`**（Linux 上也没有）——`rename` 的持久性
   在崩溃窗口内不成立，这是跨平台缺陷，Windows 上更明显（无目录 fd）。

---

## 1. `src/storage/kv.cpp`（10 点）

### 1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **K1** POSIX 头 | 36, 37, 38, 39 | 4 | 头文件 | 不需迁移 ×4 |
| **K2** 目录枚举 | 515, 523, 537 | 3 | `opendir`/`readdir`/`closedir` | 近似 ×3 |
| **K3** 文件删除 | 623, 1083, 1199 | 3 | `unlink` | 近似 ×2、不可能 ×1 |
| **合计** | — | **10** | — | **0 / 5 / 1 / 4** |

### 1.2 K1 POSIX 头（36–39：4 点）

**原代码**

```cpp
#include <dirent.h>      // :36  目录遍历（K2）
#include <fcntl.h>       // :37  O_CLOEXEC/O_RDONLY 等打开标志（经头文件间接使用）
#include <sys/stat.h>    // :38  struct stat（本文件未直接用，供 seglog/sstable 传递）
#include <unistd.h>      // :39  unlink/close/pread 的声明
```

**开源库等价实现**：**libuv 1.53.0** `include/uv/win.h`
（Windows 侧统一含 `winsock2.h`/`windows.h`，文件系统 API 在 `src/win/fs.c`）↔
**CPython 3.8.2** `Modules/posixmodule.c` 顶部 `#ifdef MS_WINDOWS`
（`#include <io.h>`/`<direct.h>` 的收口）↔ **SQLite 3.8.2** `src/os_win.c:1-120`
（`windows.h` + `winbase.h` 的收口，且自己实现 `osOpen`/`osDelete` 薄封装）。

**等价性**：`不需迁移（已收口）`。这 4 行是**收口动作本身**：

| 行 | 头 | 在 Windows 侧的接管者 |
|---|---|---|
| 36 | `<dirent.h>` | `FindFirstFileW`/`FindNextFileW`/`FindClose`（`windows.h`）——**本文件不需要 `dirent` 类型**，K2 的 `DIR*`/`struct dirent*` 必须整体改写 |
| 37 | `<fcntl.h>` | `_O_RDONLY`/`_O_WRONLY`/`_O_CREAT`（`<io.h>`）；`O_CLOEXEC` **不存在**，用 `_O_NOINHERIT`（`include.md` §1.1.5 NT4 已论证） |
| 38 | `<sys/stat.h>` | `_stat64`/`GetFileAttributesExW`；`struct stat` 需换成 `_stat64` 或 `WIN32_FILE_ATTRIBUTE_DATA` |
| 39 | `<unistd.h>` | `_unlink`/`_close`/`_read`（`<io.h>`）；`unlink` 见 K3 |

**迁移方案**：**删除这 4 行**，改一行：

```cpp
#include "go2cpp/platform/net_types.hpp"   // 或更窄的 "go2cpp/os/file.hpp"
```

并在 `src/os/file.cpp` 里补齐 `os::Remove(path)`/`os::ListDir(path)` 两个薄封装，
让 `kv.cpp`/`seglog.cpp` 只调 `os::` 命名空间（**不要**在 storage 层出现
`FindFirstFileW`）。验收：`grep -rn "dirent.h\|unistd.h" src/storage/` 为空。

### 1.3 K2 目录枚举（515, 523, 537：3 点）

**原代码**

```cpp
DIR* dir = ::opendir(dir_.c_str());                       // :515
if (dir == nullptr) { SetError("opendir failed"); return false; }
struct dirent* ent;
while ((ent = ::readdir(dir)) != nullptr) {                // :523
  const std::string name(ent->d_name);
  if (name == "." || name == "..") { continue; }
  ...
}
::closedir(dir);                                           // :537
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:3472 uv_fs_scandir`
的 Windows 实现（`fs__scandir`，内部 `FindFirstFileW`/`FindNextFileW`，把
`WIN32_FIND_DATAW` 转成 `uv_dirent_t`，**不返回 `.`/`..`**）↔
**CPython 3.8.2** `Modules/posixmodule.c` 的 `os_scandir_impl`
（Windows 分支 `FindFirstFileW`，用 `_Py_fstat` 补 `stat`）↔
**SQLite 3.8.2** `src/os_win.c` 的 `winFullPathname`/`winOpen`（不枚举目录，
但目录句柄用 `FILE_FLAG_BACKUP_SEMANTICS` 打开的方式可参考）。

**等价性**：`近似等价`，逐点：

| 行 | 原语 | 差异 | 补偿 |
|---|---|---|---|
| 515 | `opendir` | Windows 无目录流句柄；`FindFirstFileW(dir + "\\*")` 一次返回首个匹配，失败即 `INVALID_HANDLE_VALUE` | 失败语义要区分「目录不存在」（`ERROR_PATH_NOT_FOUND`）与「空目录」（`ERROR_FILE_NOT_FOUND`）——后者不是错误 |
| 523 | `readdir` | **不返回 `.`/`..`**（本项目已手写跳过，跳过后行为一致）；**返回顺序由文件系统决定**（NTFS 近似字典序，但无保证） | 本项目 `:539` 已 `std::sort`，顺序差异被消除；`d_name` 是 UTF-16 转来的，必须走 `WideCharToMultiByte(CP_UTF8)` |
| 537 | `closedir` | `FindClose` | 一一对应 |

**迁移方案**：

```cpp
// 新增 src/os/file.cpp：os::ListDir(dir, &entries) -> bool
HANDLE h = ::FindFirstFileW((Utf8ToWide(dir) + L"\\*").c_str(), &fd);
if (h == INVALID_HANDLE_VALUE) {
  return ::GetLastError() == ERROR_FILE_NOT_FOUND;   // 空目录 = 成功
}
do {
  if (fd.cFileName[0] == L'.' &&
      (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) {
    continue;                                        // 与 POSIX 的 . / .. 对齐
  }
  entries->push_back(WideToUtf8(fd.cFileName));
} while (::FindNextFileW(h, &fd));
::FindClose(h);
```

调用点（`kv.cpp:515`、`seglog.cpp:318`）改成 `os::ListDir(dir_, &names)`，
`std::sort(names.begin(), names.end())` 保留。**必须保留排序**——`Recover()`
依赖文件名里的递增序号（`:539-540`），顺序错会重放旧 WAL。

### 1.4 K3 文件删除（623, 1083, 1199：3 点）

**原代码**

```cpp
// :623 恢复后删除已重放过的旧 WAL（此时 WalReader 已析构、fd 已关）
if (::unlink(path.c_str()) != 0 && errno != ENOENT) { ... }

// :1083 WAL 轮转：Close 成功后删旧 WAL（失败只告警）
if (!wal_path_.empty() && ::unlink(wal_path_.c_str()) != 0 && errno != ENOENT) {
  GO2CPP_LOG_WARN(...) << "cannot remove old wal: " << wal_path_ << " errno=" << errno;
}

// :1196-1199 合并后立即删旧 SST——注释明确依赖「mmap 的读者仍持有 inode」
// 旧文件可以立即 unlink：已经 mmap 的读者仍持有 inode，新读者从新快照
// 读不到它们。不删会让目录里的 .sst 随合并次数无限增长（实测 2.6 万）。
for (const auto& t : inputs) {
  ::unlink(t->path().c_str());
}
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1283 fs__unlink`
（`DeleteFileW`，`ERROR_FILE_NOT_FOUND` 视为 `UV_ENOENT`）↔
**SQLite 3.8.2** `src/os_win.c:4721 winDelete`（`DeleteFileW` + **10 次重试**：
`ERROR_ACCESS_DENIED` 时 `Sleep(100)` 再试，最多 1 秒——这是给「杀毒软件/
索引器短暂持有句柄」留的窗口）↔ **CPython 3.8.2** `Modules/posixmodule.c`
的 `os_unlink_impl`（Windows 用 `DeleteFileW`，`_wunlink` 只作回退）。

**等价性**：`近似等价` ×2、`不可能等价` ×1：

| 行 | 判定 | 论证 |
|---|---|---|
| 623 | 近似 | 删除的是**已关闭**的 WAL 文件；Windows `DeleteFileW` 语义一致。差异：错误码来自 `GetLastError()` 而非 `errno`，`ENOENT` 要换成 `ERROR_FILE_NOT_FOUND`/`ERROR_PATH_NOT_FOUND` |
| 1083 | 近似 | 同上；`wal_->Close()` 已确认 fd 关闭，无共享冲突 |
| **1199** | **不可能** | **POSIX 的 `unlink` 只是「摘掉目录项」**：已 `mmap` 的进程仍持有 inode，读到的页仍有效，直到最后一个映射解除才真正释放。**Windows 的 `DeleteFileW` 对「仍被映射的文件」返回 `ERROR_USER_MAPPED_FILE`（1224）/共享冲突（32）**——没有「摘目录项但保留 inode」这层抽象（NTFS 的 `FILE_FLAG_DELETE_ON_CLOSE` 是「最后一个句柄关闭时删」，不是「立即摘目录项」）。本项目的合并路径**必然**在映射还活着时删，所以这条在 Windows 上**必然失败**，目录会随合并次数无限增长 |

**迁移方案**：

1. `:623`/`:1083` 换成 `os::Remove(path, &err)`（内部 `DeleteFileW`），
   错误码映射 `ERROR_FILE_NOT_FOUND`/`ERROR_PATH_NOT_FOUND` → `kNotFound`；
2. **`:1199` 改成「延迟删除」**（这是 Windows 落地的前置条件）：

```cpp
// Snapshot 持有一份 retired_paths；EpochHandle 的 Reclaim() 在最后一个读者
// 退出后统一删除。POSIX 上这层是 no-op（可立即 unlink），Windows 上必须等。
snap->retired.push_back(t->path());
...
void KV::Impl::Reclaim() {              // 由 epoch_.Reclaim() 调用
  for (const auto& p : retired_) {
#if defined(_WIN32)
    if (t->mapped()) continue;          // SSTable 析构（UnmapViewOfFile）之后再删
#endif
    ::unlink(p.c_str());
  }
}
```

3. **SSTable 的析构顺序**必须是「先 `UnmapViewOfFile` → 再 `CloseHandle(map)` →
   `CloseHandle(file)` → 最后才允许 `DeleteFileW`」；当前 `kv.cpp:1199` 在快照发布后
   立刻删，`inputs` 里的 `SSTable` 对象还活着（`sstable.cpp:317` 的析构
   才会 `munmap`），顺序反了；
4. 若不改架构，退而求其次：`SSTable::Open` 用
   `CreateFileW(..., FILE_SHARE_DELETE, ...)` 打开，并在 `DeleteFileW` 失败时
   **重试 + 记账**（照抄 SQLite `winDelete` 的 10×100ms）——但即便这样，
   `DeleteFileW` 对**内存映射**仍会失败（`FILE_SHARE_DELETE` 只允许
   「删除挂起」，要等最后一个句柄关闭），所以**延迟删除是唯一正解**。

---

## 2. `src/storage/seglog.cpp`（8 点）

### 2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **S1** POSIX 头 | 14, 15, 16, 17 | 4 | 头文件 | 不需迁移 ×4 |
| **S2** 目录枚举 | 318, 323, 331 | 3 | `opendir`/`readdir`/`closedir` | 近似 ×3 |
| **S3** 截断 | 351 | 1 | `truncate` | 近似 ×1 |
| **合计** | — | **8** | — | **0 / 4 / 0 / 4** |

### 2.2 S1 POSIX 头（14–17：4 点）

**原代码**

```cpp
#include <dirent.h>      // :14  S2 的 opendir/readdir
#include <fcntl.h>       // :15  O_RDONLY|O_CLOEXEC（Scanner::Open :104）
#include <sys/stat.h>    // :16  fstat（:109/:207）、stat（:417）
#include <unistd.h>      // :17  pread（:150）、close（:130）、truncate（:351）、access（:591/:645/:717）
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:2251 fs__stat_impl`
（`GetFileAttributesExW` + `FILE_STANDARD_INFO`，给 `struct stat` 的
`st_size`/`st_mtime` 等价物）↔ **CPython 3.8.2** `Modules/posixmodule.c`
的 `os_stat_impl`/`os_fstat_impl`（Windows 分支 `_wstat64`）↔
**SQLite 3.8.2** `src/os_win.c` 的 `winFileSize`（`GetFileSizeEx`）。

**等价性**：`不需迁移（已收口）`。逐行：

| 行 | 头 | Windows 接管者 |
|---|---|---|
| 14 | `<dirent.h>` | S2 整体改写（同 K2） |
| 15 | `<fcntl.h>` | `_O_RDONLY`/`_O_NOINHERIT`（`<io.h>`）；`O_CLOEXEC` 在 Windows 分支由 `net_types.hpp:321` 映射成 `O_NOINHERIT` |
| 16 | `<sys/stat.h>` | `_stat64` / `GetFileAttributesExW`；`st_size` 是 `__int64`，本项目 `file_size_` 是 `uint64_t`，**不能**用 32 位 `_stat` |
| 17 | `<unistd.h>` | `_read`/`_close`/`_chsize_s`（`<io.h>`）；`pread`/`truncate`/`access` 见 S3 与 §5.2 |

**迁移方案**：删 4 行，改 `#include "go2cpp/os/file.hpp"`；`struct stat st` 的
两处（`:108`、`:207`）换成 `os::FileStat st`（内部 `_stat64`，字段
`size`/`mtime_ns`），`::fstat` → `os::File::Stat(&st)`。

### 2.3 S2 目录枚举（318, 323, 331：3 点）

**原代码**

```cpp
DIR* d = ::opendir(dir_.c_str());                        // :318
if (d == nullptr) { return Fail("opendir failed: " + dir_); }
struct dirent* ent;
while ((ent = ::readdir(d)) != nullptr) {                 // :323
  const std::string name(ent->d_name);
  std::uint32_t no = 0; std::string ext;
  if (ParseSegmentName(name, &no, &ext) && ext == "seg") { files.emplace_back(no, name); }
}
::closedir(d);                                           // :331
std::sort(files.begin(), files.end());
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:3472 uv_fs_scandir`（同 K2）↔
**CPython 3.8.2** `Modules/posixmodule.c` `os_scandir_impl`。

**等价性**：`近似等价`，与 K2 完全同构（不返回 `.`/`..`、顺序无保证、UTF-16→UTF-8）。
**额外差异**：`ParseSegmentName`（`:70-84`）要求文件名是「6 位数字 + 扩展名」，
Windows 上 `FindFirstFileW` 可能返回 8.3 短名（`000001~1.SEG`）——**必须用
`FindFirstFileW` 的长名成员，禁止 `FindFirstFileA`/`WIN32_FIND_DATAA`**。

**迁移方案**：与 K2 共用 `os::ListDir`。`:332` 的 `std::sort` 保留（段号必须
单调递增，`:336-360` 的 `start_seq` 累加依赖这个顺序）。

### 2.4 S3 截断（351：1 点）

**原代码**

```cpp
// 最后一段若尾部有不完整记录（kill -9 的典型残留），截断到最后一个完整记录末尾
if (i + 1 == files.size() && last_valid < bytes) {
  if (::truncate(path.c_str(), static_cast<off_t>(last_valid)) != 0) {
    return Fail("truncate failed: " + f.second);
  }
  bytes = last_valid;
}
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:2375 fs__ftruncate`
（`NtSetInformationFile(FileEndOfFileInformation)`，注释里明确「目录返回
`ERROR_ACCESS_DENIED`」）↔ **SQLite 3.8.2** `src/os_win.c:2570 winTruncate`
（`SetFilePointerEx` + `SetEndOfFile`，**失败要 `winLogError`**）↔
**CPython 3.8.2** `Modules/posixmodule.c` `os_truncate_impl`（Windows 用
`_wchsize`/`SetEndOfFile`）。

**等价性**：`近似等价`。差异三条：

1. **`off_t` 宽度**：`truncate` 的第二个参数在 Linux 是 64 位（`_FILE_OFFSET_BITS=64`），
   MSVC 的 `off_t` 是 32 位 `long`——`static_cast<off_t>(last_valid)` 在
   >2GiB 的段上会**截断成负数**（`include.md` §8.3 核实清单 1 同源问题）。
   Windows 侧必须用 `_chsize_s(fd, __int64)` 或 `SetFilePointerEx`。
2. **必须先有写权限**：`truncate(path)` 在 Windows 上是「打开文件 + 设置 EOF」，
   若文件正被 `WalWriter` 以 `O_WRONLY|O_APPEND` 打开会共享冲突。本代码在
   `Open()` 早期调用（`:313` 之后、`:376 OpenWriteSegment` 之前），**顺序是对的**，
   但 Windows 上要确保前面 `Scanner` 的 fd 已关（`:347` 的 `ScanSegment` 内部
   `Scanner` 已析构）。
3. **原子性**：`truncate` 缩小文件在 NTFS 上是元数据操作，非原子；崩溃窗口内
   可能留下「长度已改、数据未清」的中间态。对「截断垃圾尾巴」这个用途无害。

**迁移方案**：

```cpp
// src/os/file.cpp
bool Truncate(const std::string& path, std::uint64_t size, int* out_err) {
  int fd = -1;
  if (_wsopen_s(&fd, Utf8ToWide(path).c_str(), _O_WRONLY | _O_BINARY, _SH_DENYNO,
                _S_IREAD | _S_IWRITE) != 0) { ... }
  const bool ok = _chsize_s(fd, static_cast<__int64>(size)) == 0;
  _close(fd);
  return ok;
}
```

调用点 `:351` 改成 `os::Truncate(path, last_valid, &err)`；`off_t` 强转
**必须删掉**（改用 `uint64_t` 参数）。

---

## 3. `src/storage/sstable.cpp`（8 点）

### 3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **T1** POSIX 头 | 8, 9, 10, 11 | 4 | 头文件 | 不需迁移 ×4 |
| **T2** fsync | 297 | 1 | `fdatasync`（仅 `__linux__`） | 近似 ×1 |
| **T3** rename | 306 | 1 | `rename` 原子替换 | 近似 ×1 |
| **T4** mmap/munmap | 319, 341 | 2 | `mmap`/`munmap` | 近似 ×2 |
| **合计** | — | **8** | — | **0 / 4 / 0 / 4** |

### 3.2 T1 POSIX 头（8–11：4 点）

**原代码**

```cpp
#include <fcntl.h>       // :8   O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC（:155/:330）
#include <sys/mman.h>    // :9   mmap/munmap（T4）
#include <sys/stat.h>    // :10  fstat（:335）
#include <unistd.h>      // :11  close/write/pread/unlink/rename 的声明
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`
（`CreateFileW` + `FILE_FLAG_BACKUP_SEMANTICS` 的处理）↔
**SQLite 3.8.2** `src/os_win.c:4430 winOpen`（`CreateFileW` 的
`dwShareMode = FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE` 三元组，
**这是本文件在 Windows 上能不能工作的一半**）↔
**CPython 3.8.2** `Modules/posixmodule.c` `os_open_impl`。

**等价性**：`不需迁移（已收口）`。关键映射：

| 行 | 头 | Windows 接管者 |
|---|---|---|
| 8 | `<fcntl.h>` | `_O_*`（`<io.h>`）；`O_CLOEXEC`→`_O_NOINHERIT` |
| 9 | `<sys/mman.h>` | `CreateFileMappingW`/`MapViewOfFile`（T4） |
| 10 | `<sys/stat.h>` | `_stat64`/`GetFileSizeEx` |
| 11 | `<unistd.h>` | `_read`/`_write`/`_close`/`_unlink`；`rename` 见 T3 |

**迁移方案**：删 4 行，改 `#include "go2cpp/os/file.hpp"`；**打开标志必须带
`FILE_SHARE_DELETE`**（见 T3/T4 的补偿），否则 `rename` 覆盖目标、`unlink`
旧文件都会失败。

### 3.3 T2 fsync（297：1 点）

**原代码**

```cpp
#if defined(__linux__)
  if (::fdatasync(fd_) != 0) {
    return false;
  }
#endif
  if (::close(fd_) != 0) { ... }
  fd_ = -1;
  if (::rename(tmp_path_.c_str(), path_.c_str()) != 0) { ... }
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:2365 fs__fsync` /
`:2370 fs__fdatasync`（两者共用 `:2350 fs__sync_impl` → `FlushFileBuffers`）↔
**SQLite 3.8.2** `src/os_win.c:2626 winSync`（`osFlushFileBuffers`
= `FlushFileBuffers`；`SQLITE_SYNC_FULL` 才额外刷元数据）↔
**CPython 3.8.2** `Modules/posixmodule.c` `os_fsync_impl`（Windows 走 `_commit`，
**这是反例**：`_commit` 只刷 CRT 缓冲，不保证 NTFS 日志落盘）。

**等价性**：`近似等价`，且**当前代码有一个必须先修的缺陷**：

| 维度 | POSIX `fdatasync` | Windows `FlushFileBuffers` |
|---|---|---|
| 数据落盘 | 保证（到设备缓存/介质） | 保证（到介质） |
| 元数据 | **不保证**（长度/时间戳可滞后） | **一并刷**（无 `fdatasync` 的细分） |
| 对象 | 文件 fd | 任意 `HANDLE`（含目录句柄，需 `FILE_FLAG_BACKUP_SEMANTICS`） |
| 失败语义 | `-1 + errno` | `FALSE + GetLastError()` |

**缺陷（§6.3 S1，P1）**：`:296` 的 `#if defined(__linux__)` 把 `fdatasync`
**整体**框住——在 Windows/macOS 上这段**完全不执行**，SST 写完直接
`close` + `rename`。这与本文件 `:872` 的注释自述「builder 内部 fdatasync +
rename」矛盾，且违反「rename 前必须先把数据刷到介质」的持久化规则：
掉电后 rename 可能已生效而数据页未落盘 → **SST 内容损坏且 CRC 校验失败 →
整个 KV 打不开**（`kv.cpp:545` 对损坏 SST 直接 `SetError` 返回）。

**迁移方案**：

```cpp
// 1) 去掉 #if defined(__linux__)，改成三平台分支：
#if defined(_WIN32)
  if (!::FlushFileBuffers(reinterpret_cast<HANDLE>(_get_osfhandle(fd_)))) return false;
#elif defined(__APPLE__)
  if (::fcntl(fd_, F_FULLFSYNC) != 0) return false;   // macOS 的 fsync 不落盘
#else
  if (::fdatasync(fd_) != 0) return false;
#endif

// 2) rename 之后再刷父目录（见 T3 迁移方案第 3 条）。
```

**关于 `_commit`（2026-11-11 裁决，推翻此前结论）**：

此前本条写「不要用 `_commit`，libuv 与 SQLite 都用 `FlushFileBuffers`」——
**这个论断不成立**，理由：

1. **libuv / SQLite 用原生 `HANDLE`**，所以它们直接调 `FlushFileBuffers`；
   本项目这条路径用的是 **CRT fd**（`::open` 得到的 `int`），`_commit` 就是
   CRT 为「把该 fd 的 OS 缓冲区落盘」提供的入口；
2. **MSDN 的 `_commit` 语义**：「forces the **operating-system buffer** associated
   with `fd` to be written to disk」——刷的是 **OS 缓冲区**，与 `FlushFileBuffers` 同层，
   **不是**「只刷 CRT 用户态缓冲区」；
3. 本项目 `sstable.cpp` 用 `::write(fd_, ...)`（CRT 无缓冲写），**根本不存在
   CRT 缓冲区**，所以「`_commit` 漏掉 CRT 缓冲」这个担心在这里无从谈起；
4. `sstable.cpp:329-330` 的代码注释本来就写对了：「`_commit` 内部即 `FlushFileBuffers`」。

**结论：代码用 `_commit` 是正确的**，`storage.md` 此前那条禁令作废。
真正无法做到的是「rename 之后刷**目录项**」——那是另一件事（见 `01-dir-fsync.md`），
与 `_commit` 无关。

### 3.4 T3 rename（306：1 点）

**原代码**

```cpp
  if (::rename(tmp_path_.c_str(), path_.c_str()) != 0) {
    return false;
  }
  finished_ = true;
  return true;
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:2340 fs__rename`
（`MoveFileExW(pathw, new_pathw, MOVEFILE_REPLACE_EXISTING)`，**失败即
`SET_REQ_WIN32_ERROR`，不重试**）↔ **SQLite 3.8.2** `src/os_win.c:4721 winDelete`
（删除的重试循环；SQLite 的 journal 提交**不用 `MoveFileEx`**，而是
`winOpen` 时带 `SQLITE_OPEN_DELETEONCLOSE` + 在 `winClose` 里删——
**这是「不依赖 rename 原子性」的设计**）↔ **CPython 3.8.2**
`Modules/posixmodule.c` `os_rename_impl`（Windows 用 `MoveFileExW`，
注释明确「`MoveFileExW` 不是原子的」）。

**等价性**：`近似等价`，**这是本模块最需要严格论证的一点**：

| 维度 | POSIX `rename(2)` | Windows `MoveFileExW(MOVEFILE_REPLACE_EXISTING)` |
|---|---|---|
| 原子性 | **保证**：读者要么看到旧文件，要么看到新文件，不存在「都没有」的窗口 | **不保证**（MSDN: "not guaranteed to be atomic"）：跨卷时退化为 copy+delete；同卷 NTFS 上实践近似原子，但**没有契约** |
| 目标已存在 | 直接替换 | 需要 `MOVEFILE_REPLACE_EXISTING`；目标被打开且未共享删除 → `ERROR_ACCESS_DENIED` |
| 目标被 mmap | 允许（旧 inode 由映射持有） | **失败**（同 K3 :1199 的根因） |
| 跨卷 | `EXDEV`，调用方必须自己处理 | 自动 copy+delete（**半完成态可见**，比 `EXDEV` 更危险） |
| 目录 fsync | 调用方负责（`fsync(dirfd)`） | **无目录 fd**；目录句柄的 `FlushFileBuffers` 在 NTFS 上无保证 |

**迁移方案**（三段，缺一不可）：

```cpp
// 1) 打开 tmp 文件时就允许后续 rename 覆盖：目标文件（旧 SST）必须
//    以 FILE_SHARE_DELETE 打开，否则 MoveFileExW 会失败。
//    → SSTable::Open 的 CreateFileW 加 FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE

// 2) rename 失败重试（照抄 SQLite winDelete 的退避；杀毒/索引器会短暂持句柄）
for (int i = 0; i < 10; ++i) {
  if (::MoveFileExW(tmp_w, final_w, MOVEFILE_REPLACE_EXISTING)) { ok = true; break; }
  if (::GetLastError() != ERROR_ACCESS_DENIED) break;
  ::Sleep(100);
}

// 3) rename 之后刷父目录：Windows 没有 dirfd，只能
//    CreateFileW(dir, FILE_LIST_DIRECTORY, FILE_SHARE_*, nullptr,
//                OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr)
//    + FlushFileBuffers(hDir)。NTFS 上该调用是否真正把目录项刷到日志
//    **未在真机验证**（§6.4 核实清单 3），失败必须降级为告警而不是崩溃。
```

> **注（与 Q07 对齐）**：上面注释里的「失败降级为告警」已被 §5.1 的**已决策（Q07）**取代——
> Windows 上 `SyncDirectory` 必须**显式返回 `ENOTSUP`**（不是告警）；代码块只保留「打开目录句柄」的写法参考。

**不要**为了「模拟原子 rename」去用 `ReplaceFileW`：它要求目标存在、
且会保留备份文件，语义与 `rename` 更远。

### 3.5 T4 mmap/munmap（319, 341：2 点）

**原代码**

```cpp
// :341 读路径：mmap 整个 SST（只读、私有）
void* m = ::mmap(nullptr, table->size_, PROT_READ, MAP_PRIVATE, table->fd_, 0);
if (m == MAP_FAILED) { return nullptr; }
table->data_ = static_cast<const char*>(m);
table->mapped_ = true;

// :319 析构：解除映射（此时才允许删文件）
if (mapped_ && data_ != nullptr) { ::munmap(const_cast<char*>(data_), size_); }
```

**开源库等价实现**：**SQLite 3.8.2** `src/os_win.c:3417 winOpenSharedMemory`
（`CreateFileMappingW` + `MapViewOfFile`，WAL 索引用的正是这套）↔
**libuv 1.53.0**（**没有** mmap 封装；`uv_fs_*` 不含 mmap，这也是本项目
不能直接「换 libuv」的原因）↔ **boost 1.83**
`libs/interprocess/include/boost/interprocess/windows_shared_memory.hpp`
（`CreateFileMappingW` 的 RAII 封装，可作为 `MappedFile` 类的参考）。

**等价性**：`近似等价`，逐点：

| 行 | 原语 | 差异 | 补偿 |
|---|---|---|---|
| 341 | `mmap(PROT_READ, MAP_PRIVATE)` | Windows 用 `CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr)` + `MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0)`；**`PAGE_READONLY` 要求文件句柄至少有 `GENERIC_READ`** | 映射粒度是 64KB（分配粒度），文件尾不足一页的部分读出来是 0（POSIX 也是 0），但要保证**不越界访问**（`size_` 之后的页不可读） |
| 319 | `munmap` | `UnmapViewOfFile` + `CloseHandle(hMap)`；**两个句柄都要关** | 必须按「`UnmapViewOfFile` → `CloseHandle(map)` → `CloseHandle(file)`」顺序，否则 `DeleteFileW` 仍失败 |
| 组合 | 「mmap 后 unlink 仍可读」 | **Windows 无此语义** | 见 K3 :1199：延迟删除 + 析构顺序 |

**第二个差异（性能/正确性）**：`MAP_PRIVATE` 在 Windows 上对应
`FILE_MAP_COPY`（写时复制）或 `FILE_MAP_READ`（只读）。本项目只读，
用 `FILE_MAP_READ` 即可；**不要**用 `FILE_MAP_COPY`（会占交换空间）。

**迁移方案**：

```cpp
// src/os/mapped_file.hpp（新增，收敛 mmap 的三种用法）
class MappedFile {
 public:
  bool Open(const std::string& path, std::uint64_t* size, const char** data, int* err);
  ~MappedFile();                       // UnmapViewOfFile → CloseHandle(map) → CloseHandle(file)
  bool Unmap();                        // 允许提前解除（删除前必须调用）
 private:
  HANDLE file_ = INVALID_HANDLE_VALUE; // CreateFileW(..., FILE_SHARE_DELETE, ...)
  HANDLE map_  = nullptr;              // CreateFileMappingW(PAGE_READONLY)
  const char* view_ = nullptr;
};
```

`sstable.cpp:341` 改成 `MappedFile::Open`，`:319` 改成 `Unmap()`；
`fallback` 路径（`use_mmap == false`，`:348-358`）的 `pread` 循环也要
改成 `ReadFile` + `OVERLAPPED.Offset`（见 §5.2）。

---

## 4. `src/storage/wal.cpp`（3 点）

### 4.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **W1** POSIX 头 | 9, 10 | 2 | 头文件 | 不需迁移 ×2 |
| **W2** sync 平台分支 | 293–297 | 1 | `fdatasync`/`fsync` | 近似 ×1 |
| **合计** | — | **3** | — | **0 / 1 / 0 / 2** |

### 4.2 W1 POSIX 头（9–10：2 点）

**原代码**

```cpp
#include <fcntl.h>     // :9   O_WRONLY|O_CREAT|O_APPEND|O_CLOEXEC（:160）
#include <unistd.h>    // :10  write（:265）、read（:346）、close（:312/:334）
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`（`CreateFileW`
的 `FILE_APPEND_DATA` 映射）↔ **SQLite 3.8.2** `src/os_win.c:4430 winOpen`
（`FILE_FLAG_WRITE_THROUGH` 与 `SQLITE_OPEN_*` 的映射）↔
**CPython 3.8.2** `Modules/posixmodule.c` `os_open_impl`。

**等价性**：`不需迁移（已收口）`，但**有两个必须补偿的细节**：

| 行 | 头 | 细节 |
|---|---|---|
| 9 | `<fcntl.h>` | `O_APPEND` 在 Windows 上没有同名标志：`_O_APPEND` 只是 CRT 的「每次写前 seek 到末尾」，**多线程/多进程不安全**；正确做法是 `CreateFileW` 的 `dwDesiredAccess = FILE_APPEND_DATA`（内核保证原子追加）。`O_CLOEXEC` → `_O_NOINHERIT` + `SetHandleInformation` |
| 10 | `<unistd.h>` | `write`→`WriteFile`（返回值是 `DWORD`，`ssize_t` 要重映射）；`read`→`ReadFile`；`close`→`CloseHandle`/`_close`（**两套句柄不能混**） |

**迁移方案**：WAL 的写端与读端**统一走 `os::File`**（`src/os/file.cpp` 已有
`pread`/`pwrite` 的 Windows 实现），`wal.cpp` 不再直接 `::open`：

```cpp
os::File file;
if (!file.Open(path, os::kWriteOnly | os::kCreate | os::kAppend | os::kNoInherit)) { ... }
```

`WalWriter::FlushBuffer` 的 `::write` 循环（`:264-276`）改成
`file.Write(buf_.data() + off, buf_.size() - off, &n)`；**部分写语义必须保留**
（`:277-282` 的「先记账再丢弃」是 P1-2 的修复，不能在迁移时丢掉）。

### 4.3 W2 sync 平台分支（293–297：1 点）

**原代码**

```cpp
#if defined(__linux__)
  const int sync_rc = ::fdatasync(fd_);
#else
  const int sync_rc = ::fsync(fd_);
#endif
  if (sync_rc != 0) {
    // 同步失败 = WAL 记录可能未落盘，崩溃后数据丢失，必须可见。
    GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("storage")) << "WAL sync failed: errno=" << errno;
    return false;
  }
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:2365 fs__fsync` /
`:2370 fs__fdatasync`（都走 `FlushFileBuffers`）↔ **SQLite 3.8.2**
`src/os_win.c:2626 winSync`（`osFlushFileBuffers`；**WAL 模式**下 SQLite 用
`SQLITE_FCNTL_SYNC` 显式刷，见 `os_win.c` 的 `winFileControl:3074`）↔
**CPython 3.8.2** `Modules/posixmodule.c` `os_fsync_impl`（`_commit`，
**弱于** `FlushFileBuffers`）。

**等价性**：`近似等价`，逐条：

| 维度 | Linux `fdatasync` | Windows `FlushFileBuffers` | 影响 |
|---|---|---|---|
| 数据 | 刷 | 刷 | 一致 |
| 元数据（文件长度） | `fdatasync` **不保证** | 一并刷 | Windows 更强，不会因此丢数据 |
| 目录项 | 不涉及 | 不涉及 | 两边都需要额外 `fsync(dir)` |
| 失败返回值 | `-1 + errno` | `FALSE + GetLastError()` | 日志里的 `errno=` 必须改成双平台（`errno` 在 Windows 上无意义） |
| 阻塞时间 | 毫秒级（SSD） | **可能几十毫秒**（USB/网络盘） | 本项目 `Sync()` 在写锁外（group commit），可接受 |

**迁移方案**：

```cpp
#if defined(_WIN32)
  const bool ok = ::FlushFileBuffers(reinterpret_cast<HANDLE>(_get_osfhandle(fd_)));
  if (!ok) { GO2CPP_LOG_ERROR(...) << "WAL sync failed: " << ::GetLastError(); return false; }
#elif defined(__APPLE__)
  if (::fcntl(fd_, F_FULLFSYNC) != 0) { ... }
#else
  if (::fdatasync(fd_) != 0) { ... }
#endif
```

**不要**用 `FILE_FLAG_WRITE_THROUGH` 打开 WAL 来替代 `Sync()`：写穿会让
**每一次** `WriteFile` 都同步（`AddRecord` 的批量缓冲失效），吞吐会掉一个数量级。
`Sync()` 是唯一的同步点，这与 `kv.cpp:11-12` 的 group commit 设计一致。

---

## 5. 跨文件主题（storage 的三条组合语义）

单点判定之外，storage 有**三条跨文件的组合语义**，它们在单文件里看不出来，
必须一起判：

### 5.1 提交顺序：fsync(file) → rename → fsync(dir)

`SSTableBuilder::Finish` 的完整序列（`sstable.cpp:293-310`）：

```
FlushOut() → fdatasync(fd) → close(fd) → rename(tmp, final)
```

**缺最后一步 `fsync(dir)`**（Linux 上也没有）。后果：崩溃后可能出现
「rename 未持久、final 不存在、tmp 存在」——下次启动 `Recover()` 只看
`.sst`/`.log` 扩展名（`kv.cpp:531-535`），**tmp 文件会被忽略并永久残留**。
Windows 上还要额外保证 `rename` 前目标文件以 `FILE_SHARE_DELETE` 打开。

**处置**：`SSTableBuilder::Finish` 末尾加 `os::SyncDir(parent)`。

> **已决策（见 [`Q07`](../../platform_diff_P0_questions/Q07-dir-fsync.md)）**：目录 `fsync` 在 Windows **显式 `ENOTSUP`**（`SyncDirectory` 返回 `false` + `ENOTSUP`），并用 `MoveFileEx(..., MOVEFILE_WRITE_THROUGH)`（Win2000+，Win7 ✅）缩小「rename 已返回但目录项未落盘」的窗口——**只作补偿，不作保证**。
> 代码落地要求：新增能力位 `supports_dir_fsync()==false`；`atomic_file.cpp` 的 `MoveFileEx` 加 `MOVEFILE_WRITE_THROUGH` 并做同卷校验；`coordinator_snapshot.cpp:204` 的 `#if !_WIN32` 改为**调用 `SyncDirectory` 并处理 `ENOTSUP`**（不再靠预处理器静默跳过）；**不允许静默降级**（SQLite `UNUSED_PARAMETER(syncDir)` 是反例）。

### 5.2 `pread` 的 Windows 等价（影响 seglog/sstable 两处）

`seglog.cpp:150` 与 `sstable.cpp:351` 都用 `pread(fd, buf, n, off)`。
Windows 对应是 `ReadFile(h, buf, n, &got, &overlapped)`，其中
`overlapped.Offset/OffsetHigh` 是**64 位偏移**，且**同一个 HANDLE 上的
并发 `ReadFile` 必须各自带独立的 `OVERLAPPED`**（`seglog` 的 `Scanner`
是单线程，无并发；`sstable` 的 `heap_buf_` 读也是单线程）。

**注意**：`ReadFile` 的 `nNumberOfBytesToRead` 是 `DWORD`（32 位上限），
`pread` 的 `size_t` 在 64 位下是 64 位——本项目单次读最大 64KB（`kBlockSize`），
不触发上限，但**契约上要写明 ≤4GiB-1**。

### 5.3 错误码：`errno` 在 Windows 上不成立

`wal.cpp:267/301`、`kv.cpp:623/1083`、`seglog.cpp:153` 都在读 `errno`
（`EINTR`/`ENOENT`）。Windows 的 `WriteFile`/`DeleteFileW` 失败只设
`GetLastError()`，**`errno` 不被更新**（CRT 的 `_write` 会设 `errno`，
但 `WriteFile` 不会）。迁移时必须把 `errno` 判断整体换成
`os::Error` 枚举（`kInterrupted`/`kNotFound`/`kNoSpace`），由
`src/os/file.cpp` 统一 `GetLastError() → os::Error` 映射。

### 5.4 文件锁：advisory 语义（跨模块决策）

**判定：不可能等价（须论证）**——`fcntl(F_SETLK)` 是 **advisory**（不加锁的进程照样读写），
`LockFileEx` 是 **mandatory**（别人读被锁区间直接 `ERROR_LOCK_VIOLATION`）。这是**语义相反**，
不是精度差异，三档里只能落「不可能等价」。storage 自身**没有**跨进程锁调用点
（§0 已实测：`kv/seglog/sstable/wal` 无 `flock`/`fcntl` 锁）；该判定约束的是上层业务与
`os/file` 的锁封装（见 `03-file-system.md` §6、[`Q08`](../../platform_diff_P0_questions/Q08-file-lock-advisory.md)）。
本条按 P0 问题的决策统一：

> **已决策（见 [`Q08`](../../platform_diff_P0_questions/Q08-file-lock-advisory.md)）**：**两边都用强制锁**（Linux `fcntl(F_SETLK)` / Windows `LockFileEx`，锁同一段**独立 lock byte**（文件尾，不放数据）），并**文档写明「第三方工具读不到被锁区间」**。
> 代码落地要求：封装 `FileLock`，能力位 `supports_advisory_lock()==false` 并在 API 文档警示；将来需要「第三方也能读」的互斥时**另开** `LeaseLock`（锁文件 + 原子 rename + TTL/pid 校验），不要混进 `FileLock`；**不允许静默降级**。

---

## 6. 模块总结

### 6.1 29 点 → 章节映射（逐文件对账）

| # | 文件 | INVENTORY 点数 | 本文节 | 结算（等价/近似/不可能/不需） |
|---:|---|---:|---|---|
| 1 | `src/storage/kv.cpp` | 10 | §1 | 0 / 5 / 1 / 4 |
| 2 | `src/storage/seglog.cpp` | 8 | §2 | 0 / 4 / 0 / 4 |
| 3 | `src/storage/sstable.cpp` | 8 | §3 | 0 / 4 / 0 / 4 |
| 4 | `src/storage/wal.cpp` | 3 | §4 | 0 / 1 / 0 / 2 |
| **合计** | **4 文件** | **29** | — | **0 / 14 / 1 / 14** |

> 逐列求和：等价 0、近似 14、不可能 1、不需 14，**0 + 14 + 1 + 14 = 29**；
> 每节的「合计」行与上表一致。行号之和：kv 4+3+3=10、seglog 4+3+1=8、
> sstable 4+1+1+2=8、wal 2+1=3。

### 6.2 三档分布（合计 29）

| 判定 | 点数 | 占比 | 主要构成 |
|---|---:|---:|---|
| **等价** | **0** | 0% | —（文件系统原语没有一个 1:1） |
| **近似等价** | **14** | 48.3% | 目录枚举 6、`unlink` 2、`rename` 1、`fsync` 2、`mmap` 2、`truncate` 1 |
| **不可能等价** | **1** | 3.4% | `kv.cpp:1199` 的「mmap 后立即 unlink」 |
| **不需迁移** | **14** | 48.3% | 14 个 POSIX 头（K1 4 + S1 4 + T1 4 + W1 2 = 14 行） |
| **合计** | **29** | 100% | — |

**怎么读这张表**：

- **0 个等价点不是扫描失败**，是文件系统语义的客观事实：`rename` 的原子性、
  `fsync` 的持久性、`mmap` 与删除的交互，Windows 都没有 1:1 对应。
  `include.md` 里 `os/file.hpp` 的 13 点也全是「近似」，口径一致。
- **唯一的不可能点**（`kv.cpp:1199`）恰好是**本项目自己写在注释里的设计前提**
  （`:1196-1198`），说明作者清楚这条依赖——但它只在 POSIX 上成立。
- **14 个不需迁移点就是 14 行 include**；它们本身不含系统调用，判「不需迁移」
  而不是「等价」，是为了不虚报覆盖率（同 `include.md` §8.2）。其中
  `kv.cpp:39` 与 `wal.cpp:10` 同为 `<unistd.h>`，按「每文件独立计点」各算 1 点。

### 6.3 新发现的待重构项（建议补进 README §8）

| # | 问题 | 位置 | 类型 | 优先级 |
|---|---|---|---|---|
| **S1** | **SST 在非 Linux 上「写完不 fsync 就 rename」**：`#if defined(__linux__)` 把 `fdatasync` 整体框住，Windows/macOS 上静默跳过；与本文件 `:872` 注释自述矛盾 | `src/storage/sstable.cpp:296-300`（对照注释 `:872`） | 正确性 | **P1** |
| **S2** | **合并后立即 `unlink` 仍被 mmap 的 SST**：Windows 上 `DeleteFileW` 必然失败（共享冲突），旧段删不掉、目录无限增长；注释把 POSIX 语义当成了跨平台语义 | `src/storage/kv.cpp:1196-1199` | 正确性 | **P0**（Windows 阻塞） |
| **S3** | **`rename` 后没有目录 fsync**：崩溃窗口内 rename 可能不持久，`.tmp` 永久残留 | `src/storage/sstable.cpp:306-310` | 持久性 | **P1** |
| **S4** | **`off_t` 32 位截断**：`seglog.cpp:351` 把 `uint64_t` 强转 `off_t`，>2GiB 的段会截成负数 | `src/storage/seglog.cpp:351` | 正确性 | **P1** |
| **S5** | **`errno` 与 `GetLastError()` 混用**：storage 层 6 处读 `errno`，Windows 的 Win32 调用不更新 `errno` | `wal.cpp:267/301`、`kv.cpp:623/1083`、`seglog.cpp:153/351` | 正确性 | **P1** |
| **S6** | **`SSTableBuilder` 析构用 `unlink` 删 `.tmp`**：Windows 上若文件仍被映射（`Open` 失败前的半开状态）会失败，`.tmp` 泄漏 | `src/storage/sstable.cpp:145-152` | 资源 | **P2** |

> 六条都是「逐行读代码」发现的，Linux 上都能跑；S2 是 Windows 落地的硬阻塞，
> S1/S3 是掉电丢数据的真实窗口。

### 6.4 核实结论（2026-11-10 逐项复核）

- ✅ **已核实（2026-11-10）**：其余若干 storage 文件「0 个 POSIX 依赖」 → 实测 `src/storage` 有 **12 个 `.cpp`**；`grep -l 'unistd.h|sys/mman|dirent.h|fcntl.h'` 命中 4 个（`kv.cpp`/`seglog.cpp`/`sstable.cpp`/`wal.cpp`），其余 **8 个**无 POSIX 头。原文「其余 7 个」的数字**订正为 8**；「grep 模式可能漏间接调用」的保留意见仍然成立（未做 `cl /Zs`）。
- ⚠️ **不可验证（无掉电注入 + 无 Windows）**：`MoveFileExW(MOVEFILE_REPLACE_EXISTING)` 在同卷 NTFS 掉电下是否原子 → 需虚拟机断电循环；静态侧已确认 `src/platform/atomic_file.cpp:43` 的 `AtomicRename` 用 `MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH`（`:50`），设计意图与文档一致。
- ⚠️ **不可验证（无 Windows）**：目录句柄 `FlushFileBuffers` 是否成功 → 但项目已按「Windows 无目录 fsync」定案（`atomic_file.cpp:49` 注释直接引 `WindowsCantDo/01-dir-fsync.md`），该核实清单**已不影响实现**。
- ⚠️ **不可验证（无 Win10 运行时）**：`DeleteFileW` 对已 `MapViewOfFile` 文件返回的确切错误码 → 需最小 demo；`ERROR_USER_MAPPED_FILE(1224)` 与 `ERROR_SHARING_VIOLATION(32)` 都不可在本环境触发。
- ⚠️ **不可验证（无 macOS）**：`F_FULLFSYNC` 的成本 → 本模块只服务于 Windows，macOS 分支是「顺手写」，不影响判定。
- ⚠️ **不可验证（无开启 8.3 的 NTFS 卷）**：`FindFirstFileW` 是否返回 8.3 短名 → 需 `fsutil 8dot3name query` 的真机卷。

### 6.5 引用最多的开源库

| 排名 | 项目 | 被引用点（示意） |
|---|---|---|
| 1 | **libuv 1.53.0** | `src/win/fs.c:444 fs__open`、`:1283 fs__unlink`、`:2340 fs__rename`、`:2350 fs__sync_impl`、`:2365 fs__fsync`、`:2370 fs__fdatasync`、`:2375 fs__ftruncate`、`:2251 fs__stat_impl`、`:3118 fs__statfs`、`:3472 uv_fs_scandir` |
| 2 | **SQLite 3.8.2** | `src/os_win.c:2392 winRead`、`:2466 winWrite`、`:2570 winTruncate`、`:2626 winSync`、`:3074 winFileControl`、`:3417 winOpenSharedMemory`、`:4430 winOpen`、`:4721 winDelete` |
| 3 | **CPython 3.8.2** | `Modules/posixmodule.c` 的 `os_open_impl`/`os_unlink_impl`/`os_stat_impl`/`os_fstat_impl`/`os_truncate_impl`/`os_fsync_impl`/`os_rename_impl`/`os_scandir_impl` |

（其后是 **boost 1.83** `windows_shared_memory.hpp`——只用于 T4 的 RAII 参考，
不是必须依赖。）

### 6.6 与 `platform_diff/` 各章的分工（避免重复）

| 问题 | 去哪看 |
|---|---|
| `rename` 的原子性、`fsync` 的持久性等级、`O_DIRECT`/`O_SYNC` | **03-file-system.md** §1–§3 |
| `pread`/`pwrite` 与 IOCP、`io_uring` 的替代 | **01-io-model.md** §3–§5 |
| `mmap`/`msync`/`mprotect` 的两段式与陷阱 | **07-memory.md** §1–§4 |
| **某个 `文件:行` 对应哪个开源库函数、怎么改、收到哪里** | **本文档** |

### 6.7 本文档状态

| 项 | 值 |
|---|---|
| 覆盖文件 | 4 / 4（`INVENTORY.md` §`src/storage` 全部有代码点的文件） |
| 覆盖代码点 | 29 / 29；4 行对账表逐列求和 = 29 |
| 四件齐 | 29 / 29（每个点都有 `文件:行` + 原代码 + 库引用 + 等价性 + 迁移方案） |
| 「不需迁移」的收口位置 | 14 / 14（`platform/net_types.hpp` + `src/os/file.cpp` + 本文件即收口） |
| 三档分布 | 等价 0 / 近似 14 / 不可能 1 / 不需 14 |
| 新发现待重构项 | 6 条（§6.3） |
| 核实清单 | 6 条（§6.4），**没有一条被写成「已验证」** |
| 参考源码 | `/tmp/refsrc/`（`\\wsl$\Ubuntu\tmp\refsrc\`），4 个库的真实源码 |

> **下一步（不属于本文档范围）**：按 §6.3 的优先级落地——**P0 是 S2**
> （合并路径的延迟删除），否则 Windows 上 KV 越用目录越大；P1 是 S1/S3/S4/S5
> （fsync 分支、目录 fsync、`off_t`、错误码统一）。每落地一组，回到
> `INVENTORY.md` 把 `src/storage` 对应文件的 `TODO` 改成 `DONE`。
