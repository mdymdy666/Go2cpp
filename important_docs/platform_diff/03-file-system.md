# 03 · 文件系统与持久化

> **覆盖**：`open`/`read`/`write`/**`pread`**/`rename`/`unlink`/`fsync`/目录 fsync/文件锁/`stat`/`lstat`
> **判定标准**：见 [`00-method.md`](00-method.md)
> **本项目最痛的坑**：`pread/pwrite` 用 `_lseeki64 + _read` 模拟 → **非原子**，并发读串位

---

## 0. 一页结论

| 能力 | 结论 |
|---|---|
| `pread/pwrite` | **等价**：`ReadFile/WriteFile` + `OVERLAPPED.Offset`（**原子**）；`_lseeki64 + _read` **非原子**（禁用） |
| `rename` 覆盖 | **近似等价**：`MoveFileEx(REPLACE_EXISTING\|WRITE_THROUGH)`；**SQLite VFS 根本没有 xRename**，不能抄它 |
| 删除打开中的文件 | **两种方案**（libuv / SQLite 相反），本项目**分层**：Win10 用 `FileDispositionInformationEx(POSIX_SEMANTICS)`，Win7 用「关闭后删 + 重试」 |
| 目录 `fsync` | **不可能等价**（Windows 无 API）→ **显式拒绝 + 文档化**（不学 SQLite 的静默丢弃） |
| 文件锁 | **不可能等价**：Unix `fcntl` 是 **advisory**，Windows `LockFileEx` 是 **mandatory**（别人读会被拒） |

---

## 1. `open`：共享模式是**语义分歧的根源**

### 1.1 两个项目的**相反**做法

| 项目 | `dwShareMode` | 理由 | 源码 |
|---|---|---|---|
| **libuv** | `FILE_SHARE_READ \| FILE_SHARE_WRITE \| **FILE_SHARE_DELETE**` | 注释原文明言「为对齐 UNIX 语义（打开也能删）」 | `src/win/fs.c:fs__open` |
| **SQLite 3.8** | `FILE_SHARE_READ \| FILE_SHARE_WRITE`（**不含 DELETE**） | 靠「保留名字到 close + 删除重试 10 次/25 ms 递增」 | `src/os_win.c:4572`、`:1844-1863`、`:4742-4785` |

### 1.2 本项目该选哪个

**选 libuv 的**（`FILE_SHARE_DELETE`），因为：

1. 它**直接对齐语义**——打开的文件可以删，这正是 POSIX 的行为；
2. SQLite 的重试是**兼容旧 FS 的 hack**，它自己在 `os_win.c:2890-2894` 注释里写：
   > "do not copy this retry logic, it is a hack intended for Windows only"
3. 但**删除还得配 `FileDispositionInformationEx`**（见 §4），只开共享模式不够。

### 1.3 `O_*` 标志的映射（**不许静默置 0**）

| Linux 标志 | Windows 等价 | 说明 |
|---|---|---|
| `O_RDONLY`/`O_WRONLY`/`O_RDWR` | `GENERIC_READ`/`GENERIC_WRITE`/二者 | 直接映射 |
| `O_CREAT` | `CREATE_ALWAYS`（存在则截断）/ `OPEN_ALWAYS`（存在则保留） | **注意区分**：`O_CREAT` 语义是「不存在则创建，存在则**不截断**」→ `OPEN_ALWAYS` |
| `O_EXCL` | `CREATE_NEW` | 与 `O_CREAT` 组合 |
| `O_TRUNC` | `TRUNCATE_EXISTING` | |
| `O_APPEND` | **无直接等价** → 每次写前 `SetFilePointer(END)`（**非原子**）或 `FILE_APPEND_DATA` | `FILE_APPEND_DATA` 的写入**原子追加**（多进程安全） |
| `O_CLOEXEC` | `SECURITY_ATTRIBUTES.bInheritHandle = FALSE`（默认） | |
| `O_NONBLOCK` | **普通文件无意义**；管道/串口用 `SetNamedPipeHandleState` | **不要置 0 假装实现了** |
| `O_DIRECTORY` | `FILE_FLAG_BACKUP_SEMANTICS`（打开目录必须带） | 不带的 `CreateFile` 打不开目录 |
| `O_NOFOLLOW` | `FILE_FLAG_OPEN_REPARSE_POINT` | 不跟随符号链接/重解析点 |
| `O_SYNC` | `FILE_FLAG_WRITE_THROUGH` | 每次写都落盘（性能代价大） |
| `mode`（权限） | **Windows 无 POSIX 权限** → 忽略 + 用 ACL | **必须文档化**，不要假装生效 |

> **反模式**：把这些标志全定义成 `0`（本项目 `net_types.hpp:303-334` 当前就是这样）——
> 等于**静默忽略调用方的意图**，出问题时极难查。

---

## 2. `pread` / `pwrite`：**必须原子**

### 2.1 为什么 `_lseeki64 + _read` 是错的

```
线程 A: _lseeki64(fd, 100, SEEK_SET);   // 定位到 100
线程 B: _lseeki64(fd, 200, SEEK_SET);   // 抢走文件指针！
线程 A: _read(fd, buf, 10);             // 读的是 200 位置 → 串位
```

**`pread` 的原子性来自「offset 是参数，不改文件指针」**；`_lseeki64` 改的是**共享的文件指针**，
两个线程必然互相干扰。

### 2.2 正确做法

```cpp
bool Pread(int fd, void* buf, size_t n, uint64_t offset, size_t* got) {
    OVERLAPPED ov{};
    ov.Offset     = static_cast<DWORD>(offset & 0xFFFFFFFF);
    ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
    HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
    DWORD read = 0;
    if (!::ReadFile(h, buf, static_cast<DWORD>(n), &read, &ov)) {
        const DWORD err = ::GetLastError();
        if (err == ERROR_HANDLE_EOF) { *got = 0; return true; }
        return false;
    }
    *got = read;
    return true;
}
```

**要点**：
1. **`OVERLAPPED.Offset` 是 64 位的**（拆成 `Offset`/`OffsetHigh`）；
2. **即使句柄不是 `FILE_FLAG_OVERLAPPED` 打开**，`OVERLAPPED.Offset` 仍然生效（同步定位读）；
3. **原子性由内核保证**——多线程并发 `ReadFile` + 不同 offset **不会串位**；
4. 本项目已有正确样例：`src/app/resource.cpp:56-103`（`PreadCompat`/`PwriteCompat`）。

### 2.3 SQLite 的做法（**不要照抄**）

SQLite 在 Unix 上**默认用 `lseek + read`，不是 `pread`**（`os_unix.c:3115-3140`），
因为它**靠「一连接一串行」保证并发安全**，不需要 `pread` 的原子性。

> **前提不同**：本项目有**多线程并发读同一文件**的场景（WAL 回放、快照读取），
> 所以**必须用原子的 `OVERLAPPED.Offset`**，不能照抄 SQLite。

---

## 3. `rename`：覆盖式原子替换

### 3.1 差异

| 平台 | `rename(old, new)` 行为 |
|---|---|
| Linux | **原子覆盖**（`new` 存在则替换）；跨目录同 FS 也原子 |
| Windows | `MoveFile`/`rename` **目标存在则失败**（`ERROR_ALREADY_EXISTS`） |

### 3.2 正确做法

```cpp
bool AtomicReplace(const wchar_t* from, const wchar_t* to) {
    // MOVEFILE_WRITE_THROUGH：等到数据真的落盘才返回（持久性）
    if (::MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    const DWORD err = ::GetLastError();
    if (err == ERROR_NOT_SAME_DEVICE) {
        // 跨卷：MoveFileEx 不支持原子跨卷 → 必须显式报错，不能静默退回「拷贝+删」
        return false;
    }
    return false;
}
```

**三个要点**：
1. **`MOVEFILE_WRITE_THROUGH` 不能省**——否则返回成功但数据可能还在缓存（断电丢失）；
2. **跨卷必须显式报错**（`ERROR_NOT_SAME_DEVICE`），不能退回「拷贝 + 删除」（那不再是原子替换）；
3. **SQLite VFS 没有 `xRename`**（`sqlite.h.in:722-746`）——它靠**回避覆盖式 rename** 跨平台，
   所以本项目的 `coordinator_snapshot` **没有可抄的 SQLite 实现**，只能自己封。

### 3.3 本项目现状

`src/platform/atomic_file.cpp:50` 已用 `MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH`（**`WRITE_THROUGH` 已补**，2026-11-11 核对）；**同卷校验仍缺**——跨卷 rename 仍会退化为复制，是该文件未覆盖的部分。

---

## 4. 删除打开中的文件：三种方案

| 方案 | 最低版本 | 语义 | 适用 |
|---|---|---|---|
| **A. `FILE_SHARE_DELETE` + `DeleteFile`** | Win2000+ | 名字仍在，**关闭后才真正删除** | 基本够用（Linux 是「立即从命名空间移除」） |
| **B. `FileDispositionInformationEx` + `FILE_DISPOSITION_POSIX_SEMANTICS`** | **Win10 1709+** | **立刻从命名空间移除**（对齐 Linux） | 首选（Win10+） |
| **C. 关闭后删 + 重试** | 全版本 | 需要调用方配合（先 close 再 delete） | **Win7 唯一可行** |

### 4.1 本项目该用哪个：**分层**

```cpp
bool Unlink(const wchar_t* path) {
    // 1) Win10 1709+：POSIX 语义删除（立即从命名空间移除）
    if (g_set_file_info_ex) {            // 运行时探测 NtSetInformationFile / SetFileInformationByHandle
        // FileDispositionInformationEx + FILE_DISPOSITION_POSIX_SEMANTICS
        if (ok) return true;
    }
    // 2) 全版本：DeleteFile（配 FILE_SHARE_DELETE 打开，关闭后真正删除）
    if (::DeleteFileW(path)) return true;
    // 3) Win7 兜底：删除重试（SQLite 的做法，10 次 / 25 ms 递增）
    for (int i = 0; i < 10; ++i) {
        ::Sleep(25 * (i + 1));
        if (::DeleteFileW(path)) return true;
    }
    return false;
}
```

### 4.2 临时文件：`FILE_FLAG_DELETE_ON_CLOSE`

| 平台 | 做法 | 源码 |
|---|---|---|
| Unix | `open` 后**立即 `unlink`**（文件无名但可读写） | `os_unix.c:5732-5738` |
| Windows | `CreateFile` 时带 **`FILE_FLAG_DELETE_ON_CLOSE`**（关闭即删） | `os_win.c:4574-4582` |

**语义等价**：都是「进程异常退出时内核自动清理」，但 Windows 上**文件名在关闭前仍可见**（Linux 立即消失）。

---

## 5. `fsync` 与目录 `fsync`

### 5.1 文件 `fsync`

| 平台 | API | 语义 |
|---|---|---|
| Linux | `fsync(fd)` | 数据 + 元数据落盘 |
| Windows | `FlushFileBuffers(h)` | 等价；`_commit(fd)` 是 CRT 包装 |

**判定：等价**。

### 5.2 目录 `fsync`：**不可能等价**

| 平台 | 能力 |
|---|---|
| Linux | `fsync(dirfd)` **保证 rename 的目录项落盘**（崩溃后不会「文件内容在但名字丢」） |
| Windows | **没有 API**（`FlushFileBuffers` 对目录句柄失败） |

**SQLite 的做法**：`UNUSED_PARAMETER(syncDir)`（`os_win.c:4732`）——**静默丢弃**。

**本项目必须做**：**显式拒绝 + 文档化**，不能学 SQLite 的静默：
- 提供 `bool SyncDirectory(path, Error*)`，Windows 上返回 `false` + `ENOTSUP`；
- 调用方（`coordinator_snapshot`）必须知道「Windows 上 rename 后没有目录级持久性保证」；
- 补偿手段：`MoveFileEx(WRITE_THROUGH)` 提高数据落盘概率，但**仍不保证目录项**。

> 这是 `docs/correctness-standards.md` §3「必须承认不可能等价」的典型条目。

---

## 6. 文件锁：**advisory vs mandatory**

| 平台 | API | 语义 |
|---|---|---|
| Linux | `fcntl(F_SETLK)` | **advisory**（建议性）——不加锁的进程照样能读写 |
| Windows | `LockFileEx` | **mandatory**（强制性）——**别人读写会直接失败**（`ERROR_LOCK_VIOLATION`） |

**这是最容易被忽略的不可能等价**：
- Linux 上「忘记加锁」的代码照样能跑；
- Windows 上会**突然失败**（在别人持锁期间）；
- 且 `LockFileEx` **锁定的是字节范围**，锁住的范围**不能被读**（SQLite 的注释 `os.h:203-216` 承认
  「锁字节不能存数据」）。

**本项目该做**：
- 若用文件锁做跨进程互斥 → 两边都用（advisory 在 Linux 也能防住自己的进程）；
- **文档必须写明**：Windows 上锁是 mandatory，未加锁的第三方工具**读不到**被锁区间。

---

## 7. `stat` / `lstat` / 符号链接

| 能力 | Linux | Windows | 差异 |
|---|---|---|---|
| `stat` | `struct stat` | `GetFileAttributesExW` / `GetFileInformationByHandleEx` | 字段差异大（`st_ino` 在 Windows 需要 `FILE_ID_INFO`） |
| `lstat` | 不跟随符号链接 | `FILE_FLAG_OPEN_REPARSE_POINT` + `GetFileAttributes` | 需显式打开 |
| `S_ISLNK` | 判 `st_mode` | `FILE_ATTRIBUTE_REPARSE_POINT` + `IO_REPARSE_TAG_SYMLINK` | 重解析点不只符号链接（还有 junction） |
| `chmod` | POSIX 权限 | **无等价**（只有只读位） | 必须文档化 |

**本项目现状**：`tests/os/test_os_dir.cpp` / `test_os_file.cpp` 在 Windows 下**打印 SKIP 并 return 0**
（缺 `symlink`/`readlink`/`ftruncate`/`d_type` 语义）——这是**诚实的做法**，已在文档记录。

---

## 8. Win7 影响

| 能力 | 最低版本 | Win7 | 降级 |
|---|---|---|---|
| `FILE_SHARE_DELETE` | Win2000 | ✅ | —— |
| `FILE_FLAG_DELETE_ON_CLOSE` | Win2000 | ✅ | —— |
| `MoveFileEx(REPLACE_EXISTING\|WRITE_THROUGH)` | Win2000 | ✅ | —— |
| `ReadFile` + `OVERLAPPED.Offset` | WinNT | ✅ | —— |
| **`FileDispositionInformationEx`（POSIX 删除）** | **Win10 1709** | ❌ | **关闭后删 + 重试**（SQLite 方案） |
| `GetFileInformationByHandleEx` | Vista | ✅ | —— |
| `SetFileInformationByHandle` | Vista | ✅ | 但不支持 `FileDispositionInformationEx` 的新标志 |

---

## 9. 本项目现状（2026-11-09）

| 项 | 现状 | 判定 |
|---|---|---|
| `pread/pwrite` | `net_types.hpp:347-389` 用 `_lseeki64 + _read`（**非原子**） | **必须重做** |
| `app/resource.cpp:56-103` | 已有正确的 `PreadCompat`（`OVERLAPPED.Offset`） | ✅ 可作模板 |
| `atomic_file.cpp:43` | `MoveFileEx` 缺 `WRITE_THROUGH` + 无同卷校验 | **必须重做** |
| `O_*` 标志 | `net_types.hpp:303-334`：`O_CLOEXEC` 已映到 `O_NOINHERIT`，`O_NONBLOCK`/`O_DIRECTORY`/`O_NOFOLLOW`/`O_SYNC` **4 个定义为 0** | **必须重做**（4 个归零标志） |
| `os/file.cpp` | Windows 是**空 TU**（无实现） | **未实现**（P0-2） |
| `os/dir.cpp` | 同上 | **未实现** |
| 目录 fsync | `coordinator_snapshot.cpp:204` 已 `#if !_WIN32` 跳过 | 🟡 需改成**显式拒绝**（不静默） |

---

## 10. 参考项目索引

| 项目 | 文件:函数 | 内容 |
|---|---|---|
| **libuv** | `src/win/fs.c:fs__open` | `FILE_SHARE_READ\|WRITE\|DELETE`（为对齐 UNIX「打开也能删」） |
| libuv | `src/win/fs.c:fs__read/fs__write` | `ReadFile/WriteFile` + `OVERLAPPED.Offset`（显式 Offset，前 `SetFilePointerEx` 保存/恢复） |
| libuv | `src/win/fs.c:fs__unlink_rmdir` | `FileDispositionInformationEx` + `POSIX_SEMANTICS`，失败回退 delete-on-close |
| **SQLite** | `src/os_win.c:4572` | `dwShareMode` **不含 `FILE_SHARE_DELETE`** |
| SQLite | `src/os_win.c:1844-1863`、`:4742-4785` | 删除重试（10 次 / 25 ms 递增） |
| SQLite | `src/os_win.c:2890-2894` | 注释："do not copy this retry logic, it is a hack intended for Windows only" |
| SQLite | `src/os_win.c:4732` | `UNUSED_PARAMETER(syncDir)`——目录 fsync **静默丢弃** |
| SQLite | `src/os_win.c:2437-2440` | `ReadFile` + `OVERLAPPED.Offset` |
| SQLite | `src/os_win.c:2593-2607` | `Truncate` 遇 `ERROR_USER_MAPPED_FILE` 视为成功并缩小 mmapSize |
| SQLite | `src/os_win.c:2751-2762` | `LockFileEx` + `LOCKFILE_FAIL_IMMEDIATELY`（mandatory 锁） |
| SQLite | `sqlite.h.in:722-746` | **VFS 无 `xRename`**（靠回避覆盖式 rename 跨平台） |

---

## 11. 本章状态

| 节 | 状态 |
|---|---|
| §1 `open` 共享模式 | ✅（两个项目的相反做法 + 本项目选 libuv + `O_*` 完整映射表） |
| §2 `pread/pwrite` | ✅（为什么非原子 + 正确实现 + SQLite 的适用前提不同） |
| §3 `rename` | ✅（`WRITE_THROUGH` + 跨卷报错 + SQLite 无 xRename） |
| §4 删除打开中文件 | ✅（三种方案 + 分层 + 临时文件） |
| §5 fsync / 目录 fsync | ✅（目录 fsync **不可能等价** → 显式拒绝） |
| §6 文件锁 | ✅（advisory vs mandatory 的不可能等价） |
| §7 stat/lstat | ✅ |
| §8 Win7 | ✅ |
| §9 现状 | ✅ |
| §10 索引 | ✅ |
