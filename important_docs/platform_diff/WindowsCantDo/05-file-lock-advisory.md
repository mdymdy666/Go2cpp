# 05 · 文件锁的 **advisory** 语义

> **决策**：**上层 File 模块 errorcode** —— 冲突时返回 `FileLocked`，上层统一按 error 处理；
> 开发者按平台知道自己面对的是 advisory（Linux）还是 mandatory（Windows）。
> **注意**：本项**不**返回 `kPlatformUnsupported`——「文件锁」能力存在，缺的只是 advisory 这一种语义。
> **关联**：[Q08](../../platform_diff_P0_questions/Q08-file-lock-advisory.md)、`../03-file-system.md` §6
## 1. 能力是什么（Linux 语义）

`fcntl(fd, F_SETLK, &fl)` 是 **advisory（建议性）**：内核只登记「谁声明了这段字节范围」，**不阻止任何 `read`/`write`**。
没调 fcntl 的进程照样读写，甚至能无视别人的锁。

- 粒度：`struct flock { l_type, l_whence, l_start, l_len }` 是**字节范围**，`l_len == 0` 表示到文件尾；
  三种请求：`F_SETLK` 非阻塞（冲突 `-1`，`errno = EACCES|EAGAIN`）、`F_SETLKW` 阻塞、`F_GETLK` 查询。
- 归属：锁属于 **(进程, inode)**，不是 fd。`close()` 任一指向该 inode 的 fd 会释放该进程在该 inode 上的**全部**锁
  （SQLite `os_unix.c:960` 标题就是「POSIX advisory locks are broken by design」）。
- 可写测试的边界：A 持锁后，B 裸 `read()` **成功**（这是 advisory 的判据）；B 走 fcntl 才返回 `EACCES`。
## 2. 为什么 Windows 没有（API 层证据）

`LockFileEx`（kernel32，**Windows XP+** / Server 2003+）是 **mandatory（强制）**：

- 被锁字节范围内，**其他进程或句柄**发起的 `ReadFile`/`WriteFile` 直接失败 `ERROR_LOCK_VIOLATION`（33）——
  既不是「读到旧值」，也不是「阻塞等待」。
- 没有「只登记、不阻止」的模式：`LOCKFILE_FAIL_IMMEDIATELY` 只控制冲突时是否立即返回，
  `LOCKFILE_EXCLUSIVE_LOCK` 只控制共享/独占，**都不改变强制本性**。
- `FILE_SHARE_*` 控制的是**能否同时打开**，不是区间；粒度不同。
- CRT `_locking(fd, LK_LOCK|LK_NBLCK, nbytes)`（msvcrt，Win2000+）同样强制，且只能从「当前位置」起算 N 字节，
  没有字节范围结构。结论：**advisory 在 Windows 上无法实现**，只能二选一：强制锁，或不用锁。
## 3. 工业库怎么做（版本 + `文件:函数`，均已 read 确认）

| 项目 | 版本 | 它怎么做 | 评价 |
|---|---|---|---|
| **SQLite** | 3.8.2 | `src/os.h:203` 原文「Locking in windows is manditory. For this reason, we cannot store actual data in the bytes used for locking.」；`src/os_win.c:winLockFile`（**L2193**）→ `osLockFileEx`（L2215），flags `SQLITE_LOCKFILE_FLAGS` = `LOCKFILE_FAIL_IMMEDIATELY\|LOCKFILE_EXCLUSIVE_LOCK`（L2751–2754）；`winGetReadLock`（L2769） | 靠「锁字节留空、永不放数据」（`PENDING_BYTE` 落 1GB 后，`os.h:215–226`）兼容两种语义——**文件格式级**妥协，本项目没有自有格式，学不来 |
| **libuv** | 1.53.0 | `include/uv.h` 里**没有** `uv_fs_flock`/`uv_fs_funlock`（grep 0 命中）；`uv_fs_*` 只有 open/read/write/fsync/rename/stat 等 | 两边语义无法统一，它选择**不封装**——「advisory 不可移植」的旁证 |
| **CPython** | 3.8.2 | `PC/config.c` 内置模块表（L109 附近）**没有 `fcntl`**，只有 `msvcrt`；Windows 锁只能走 `PC/msvcrtmodule.c:msvcrt_locking_impl`（**L114**）→ `_locking()` | 证明「POSIX `fcntl` 锁在 Windows 模块层就不存在」，可用的只有 CRT 强制锁 |
## 4. 本项目的处理（用户最终决策：**File 模块 errorcode `FileLocked`**）

1. **接口尚未落地（2026-11-11 核对）**：`os::File` 上没有 `Lock`/`TryLock`，全树也没有 `LockFileEx` 调用。目标签名：Linux 走 `fcntl(F_SETLK/F_SETLKW)`；Windows 走 `LockFileEx`，
   **只锁文件尾的专用 lock byte**（不覆盖数据区），避免 mandatory 把数据字节锁死；
2. 冲突时返回 **`FileErrorCode::FileLocked`**——该枚举值**当前不存在**（grep `FileLocked` 0 命中），需先在 File 模块词表新增；由上层统一判 error——
   不在锁 API 里返回 `kPlatformUnsupported`（那会误导成「这个平台没有文件锁」）；
3. 能力位 `supports_advisory_lock() == false` 必须暴露，API 文档必须写：
   「Windows 上第三方工具（hexdump/备份软件）读被锁区间会 `ERROR_LOCK_VIOLATION`」；
4. 若未来需要「第三方也能读」的互斥，用**独立 API** `LeaseLock`（锁文件 + 原子 rename + TTL/PID 校验），
   不许混进 `FileLock`——一条 API 不能同时承诺两种语义；
5. 现状：`src/` 内**没有** `flock` 调用点（只有 `syscall_names.inc:77` 的名字表），本条决策成本低。
## 5. 上层怎么感知

- 错误码（待补）：`FileErrorCode::FileLocked`（File 模块词表，枚举值尚未新增），**不是** `kPlatformUnsupported`；
- 能力位：`supports_advisory_lock() == false`，供上层判断「要不要提示第三方工具会失败」；
- 日志：Windows 上首次持锁一条 `LOG_WARN`（不是每次，避免刷屏）：
  「mandatory lock in effect; third-party readers of the locked range will fail」；
- `GO2CPP_PLATFORM_ABILITY_LOG_ONLY=1`：log 后继续（仍按强制锁语义执行，**不降级成不加锁**）。
## 6. 对用户的影响

- **语义差异（不是缺失）**：自家进程间互斥在两边**等价**（都靠协作方主动加锁）；
  差异只暴露给**不合作的第三方**——Linux 上它们读得到（可能读到半写数据），Windows 上直接报错；
- 用户可见风险：第三方工具报「文件损坏/无法读取」时，真实原因可能是「锁区间被强制锁住」——
  必须写进 FAQ，否则会被当成数据损坏；
- 换模型路径：需要「协作互斥 + 第三方可读」时改用 `LeaseLock`（租约），这是**另一条 API**，不是本条的降级。
## 7. 验证方式（证明「确实不支持 advisory」，不是「锁实现错了」）

- **两进程 A 持锁、B `TryLock`**：均返回 `FileLocked`；若 B 成功，说明锁没生效（实现 bug），不是平台问题。
- **B 裸 `ReadFile` 被锁区间**：失败 `ERROR_LOCK_VIOLATION`(33)——**这是 mandatory 的判据**；
  若成功，说明我们锁错了位置或用了 advisory 模拟。
- **同一测试在 Linux，B 裸 `read()`**：**成功**——两平台结果相反，正是本条的核心证据。
- **锁字节位置**：读全文件内容与加锁前逐字节一致——证明锁 byte 不在数据区（否则强制锁破坏可读性）。
- **`close()` 语义**：Windows 关句柄即释放；Linux close 释放该 inode 全部锁——记录差异，防上层依赖 Linux 语义。
- **能力位**：`supports_advisory_lock()==false`——防「文档宣称 advisory、实现是 mandatory」。
