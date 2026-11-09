# Q08 · 文件锁的 **advisory** 语义

> 索引见 [README](README.md)。`platform_diff/03-file-system.md` §6 已指出「advisory vs mandatory」；
> 本文补齐工业实现证据，并给出「要不要在 Windows 上装成 advisory」的决策。

## Linux 语义（精确定义）

`fcntl(fd, F_SETLK, &fl)` 是 **advisory（建议性）**：内核只登记「谁声明了这段字节范围」，
**不阻止任何 `read`/`write`**。没有调用 fcntl 的进程照样读写，甚至能无视别人的锁。

- 粒度：`struct flock { l_type, l_whence, l_start, l_len }` 是**字节范围**；`l_len == 0` 表示到文件尾。
- 三种请求：`F_SETLK` 非阻塞（冲突返回 `-1`，`errno = EACCES|EAGAIN`）、`F_SETLKW` 阻塞、`F_GETLK` 查询「谁会挡住我」。
- 归属：锁属于 **(进程, inode)**，不是 fd。`close()` 任一指向该 inode 的 fd 会释放该进程在该 inode 上的**全部**锁 —— SQLite 的 `os_unix.c:960` 标题就是「POSIX advisory locks are broken by design」，`os_unix.c:1013` 又补了这条 close 释放全部锁的问题。
- `flock()` 是另一套（BSD，按打开文件描述），与 `fcntl` 锁互不作用。

## Windows 为什么没有（API 层证据）

`LockFileEx`（kernel32，**Windows XP+** / Server 2003+）是 **mandatory（强制）**：

- 被锁字节范围内，**其他进程或句柄**发起的 `ReadFile`/`WriteFile` 直接失败 `ERROR_LOCK_VIOLATION`（33）—— 既不是「读到旧值」，也不是「阻塞等待」。
- 没有「只登记、不阻止」的模式：`LOCKFILE_FAIL_IMMEDIATELY` 只控制冲突时是否立即返回，`LOCKFILE_EXCLUSIVE_LOCK` 只控制共享/独占，都不改变强制本性。
- `FILE_SHARE_*` 控制的是**能否同时打开**，不是区间；粒度不同。
- CRT `_locking(fd, LK_LOCK|LK_NBLCK, nbytes)`（`msvcrt`，Win2000+）同样强制，且只能从「当前位置」起算 N 字节，没有字节范围结构。
- 结论：**advisory 语义在 Windows 上无法实现**，只能二选一：强制锁，或不用锁。

## 查过的工业实现（版本 + 文件:函数，均已 read 确认）

| 项目 | 版本 | 它怎么做 | 为什么不能用于本项目 |
|---|---|---|---|
| SQLite | 3.8.2 | `src/os.h:203` 原文「Locking in windows is manditory. For this reason, we cannot store actual data in the bytes used for locking.」；Windows 侧 `src/os_win.c:winGetReadLock`（L2769）→ `winLockFile`（定义 L2193，内部 L2214 调 `osLockFileEx` → `LockFileEx`），flags 为 `LOCKFILE_FAIL_IMMEDIATELY\|LOCKFILE_EXCLUSIVE_LOCK`（L2751–2754）；WAL 索引锁 `winShmSystemLock`（L3320）同样走 `LockFileEx`（L3341） | 它靠「锁字节专门留空、永不放数据」兼容两种语义（`PENDING_BYTE` 落在 1GB 后，见 `os.h:215–226`）——这是**文件格式级**妥协；本项目没有自有文件格式，学不来 |
| libuv | 1.53.0 | `include/uv.h` 里**没有** `uv_fs_flock`/`uv_fs_funlock`（grep 无匹配）；`uv_fs_*` 只有 open/read/write/fsync/rename/stat 等 | libuv 干脆不提供跨平台文件锁 —— 两边语义无法统一，它选择不封装 |
| CPython | 3.8.2 | `PC/config.c` 的内置模块表（L109）**没有 `fcntl`**，只有 `msvcrt`；Windows 上的锁只能走 `PC/msvcrtmodule.c:msvcrt_locking_impl`（L114–125）→ `_locking()`，常量 `LK_LOCK`/`LK_NBLCK`（L586–587） | 证明「POSIX `fcntl` 锁在 Windows 模块层就不存在」，可用的只有 CRT 强制锁 |

## 尝试过的替代方案（以及为什么不够）

| 方案 | 能做到什么 | 缺什么 | 结论 |
|---|---|---|---|
| 用 `LockFileEx` 模拟 advisory | 协作进程间能互斥 | 第三方读被锁区间会 `ERROR_LOCK_VIOLATION`；与 Linux 行为不一致 | 只能「接受差异 + 文档化」 |
| 锁文件 + 原子 rename（`CreateFile(CREATE_NEW)` / `O_EXCL`） | 跨平台一致；不碰数据字节 | 不防第三方；陈旧锁需 TTL/pid 校验；rename 原子性依赖 `MoveFileEx` | 可行，但语义是**租约**而非字节锁 |
| 只做进程内锁（`std::mutex`/`SRWLOCK`） | 零系统依赖、无平台差异 | 多进程完全不安全 | 否 |

## 产品影响

- 本项目**没有独立的跨进程文件锁封装**：唯一相关代码是 `src/network/hook.cpp:1595–1615` 的 fcntl **参数分类**（判断 `F_SETLK`/`F_SETLKW` 的 arg 是指针还是整数），供 Linux 的 `LD_PRELOAD` hook 用（见 Q01）。Windows 上既没有 `fcntl` 也没有这层 hook，所以本条**决策成本低**。
- 若上层业务（`storage`/`app`）自行用 `flock` 做互斥，Windows 上必须换实现；当前 `src/` 内未发现 `flock` 调用点（只有 `syscall_names.inc:77` 的 syscall 名表）。
- 用户可见：Linux 上用 `flock` 保护的文件，第三方工具（`hexdump`、备份软件）读取**不受影响**；Windows 上用 `LockFileEx` 保护的文件，第三方读取会**直接报错**。这个差异必须写进 API 文档，否则会被当成「文件损坏」。

## 需要决策的点

| 选项 | 代价 | 影响面 |
|---|---|---|
| ① **两边都用强制锁**（Windows 语义）+ 文档写明「第三方读不到被锁区间」 | 平台行为差异；需 `supports_advisory_lock() == false` 能力位 + API 文档警示 | 所有用文件锁的路径（当前只有外部调用方） |
| ② **锁文件 + 原子 rename**（租约） | 多一个 `.lock` 文件；需 TTL/pid 校验与陈旧锁清理；`MoveFileEx` 语义要复核 | 跨进程互斥路径；跨平台一致，但不防第三方 |
| ③ **不用文件锁**（改用进程内锁） | 多进程不安全 | 全部持久化路径 |

## 推荐

**①。** 理由：advisory 在 Windows **无法实现**（`LockFileEx` 强制、`_locking` 也强制），而本项目的锁只用于**自家进程协作**，强制锁对协作方语义等价，差异只暴露给第三方工具。落地三步：

1. 封装 `FileLock`：Linux 用 `fcntl(F_SETLK)`，Windows 用 `LockFileEx`，两边锁同一段**独立 lock byte**（文件尾，不放数据，避免 mandatory 把数据字节锁死）；
2. API 文档 + `supports_advisory_lock()` 明确说明「Windows 上第三方工具读被锁区间会失败」；
3. 若未来需要「第三方也能读」的互斥，用 ② 作为**独立 API**（`LeaseLock`），不要混进 `FileLock` —— 一条 API 不能同时承诺两种语义。

**用户最终决策（2026-11-10）**：**上层 File 模块 errorcode `FileLocked`**——冲突时上层统一判 error，开发者按平台知道自己面对advisory（Linux）还是 mandatory（Windows）；不返回 `kPlatformUnsupported`（文件锁能力本身存在）。详见 [`WindowsCantDo/05-file-lock-advisory.md`](../platform_diff/WindowsCantDo/05-file-lock-advisory.md)。
