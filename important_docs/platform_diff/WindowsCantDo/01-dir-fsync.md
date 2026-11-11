# 01 · 目录 `fsync`（rename 的目录项持久化）

> **决策**：**放弃**——Windows 侧目录 `fsync` 整个能力**废弃**（不模拟、不假装），但必须返回
> `ErrorCode::kPlatformUnsupported` + log error。参考 SQLite 的「直接放弃」，**不学它的静默**。
> **关联**：[Q07](../../platform_diff_P0_questions/Q07-dir-fsync.md)、`../03-file-system.md` §5.2、`../15-win7-compat.md`
## 1. 能力是什么（Linux 语义）

耐久写是**两个独立持久化点**，缺任一个都不算「落盘」：

```c
fd = open(tmp, O_WRONLY | O_CREAT);
write(fd, buf, n); fsync(fd); close(fd);   // ① 文件数据 + inode 落盘
rename(tmp, final);                         // ② 目录项变更（此刻只在页缓存）
dirfd = open(dir, O_RDONLY | O_DIRECTORY);
fsync(dirfd); close(dirfd);                 // ③ 目录项落盘
```

只做 ①③ 不做 ②：断电后「内容在、名字不在」——`final` 不存在、`tmp` 残留。
可写测试的边界：ext4/xfs/btrfs 上 `fsync(dirfd)` 返回 0；AIX 等系统**无法** fsync 目录
（SQLite `os_unix.c:3568` 注释明确提到并选择忽略错误）；NFS 上可能退化为 no-op。
## 2. 为什么 Windows 没有（API 层证据）

- `FlushFileBuffers`（kernel32，Win2000+）的对象是「有缓冲数据的句柄」：文件 ✅、卷（`\\.\C:`，需管理员）✅、
  **目录 ❌**。用 `CreateFileW(dir, ..., FILE_FLAG_BACKUP_SEMANTICS)` 打开的目录句柄调用它返回 `FALSE`，
  `GetLastError()` 为 `ERROR_ACCESS_DENIED` 或 `ERROR_INVALID_HANDLE`（随打开方式/版本，**待实测**，见 §7）。
- 没有第二个 API：`NtFlushBuffersFile` 同样只作用于文件/卷；`SetFileInformationByHandle` 无「flush directory entry」类；
  `FSCTL_*` 里没有目录项刷盘控制码。
- NTFS 的 `$LogFile` 只保证元数据**一致性**，**不保证**「rename 返回即持久」（日志提交与数据落盘是两条路径）；
  `MoveFileEx(..., MOVEFILE_WRITE_THROUGH)`（Win2000+）只描述**移动操作**完成，不覆盖 create/unlink 的目录项。
## 3. 工业库怎么做（版本 + `文件:函数`，均已 read 确认）

| 项目 | 版本 | 它怎么做 | 评价 |
|---|---|---|---|
| **SQLite** | 3.8.2 | Windows 侧 `src/os_win.c:winDelete` 参数写作 `int syncDir /* Not used on win32 */`（L4724），函数体 `UNUSED_PARAMETER(syncDir)`（**L4732**）——**静默丢弃**；Unix 侧 `src/os_unix.c:unixSync` 在 `UNIXFILE_DIRSYNC` 置位时 `full_fsync(dirfd, 0, 0)`（**L3578**） | **不学**：放弃本身合理（目录 fsync 连 AIX 都不保证），静默不可接受 |
| **libuv** | 1.53.0 | `src/win/fs.c:fs__fsync`（L2365）→ `fs__sync_impl`（L2350）只对 `uv__get_osfhandle(fd)` 调 `FlushFileBuffers`（**L2356**）；`fs__rename`（L2340）用 `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING)`（L2341），**不带** `WRITE_THROUGH` | 与 SQLite 同向：不提供目录 fsync，也不承诺 rename 持久性 |
| **CPython** | 3.8.2 | `Modules/posixmodule.c:195` `#define fsync _commit`；`_commit`（CRT）是文件级刷盘，`os.open(dir)` 在 Windows 上就打不开目录 | **正面例子**：不可达路径让调用失败，而非静默成功 |
## 4. 本项目的处理（用户最终决策：**放弃**）

1. **接口尚未落地（2026-11-11 核对）**：全树 grep `SyncDirectory` **0 命中**（`src/`、`include/`、`tests/`），也没有 `supports_dir_fsync()`；当前 Windows 侧只有一处显式跳过——`src/distributed/coordinator_snapshot.cpp:217-225` 的 `#if !defined(_WIN32)`（文案在 `:170-176`），那是**文档化跳过**（调用方拿到成功，只覆盖文件内容）。落地口径不变：
   **直接** `LOG_ERROR` + 返回 `kPlatformUnsupported`（`PlatformAbilityError("dir_fsync")`）；
2. 「Windows 侧 fsync 也废弃」的口径：**目录级**持久化承诺整个取消，API 文档与 README 不再宣称「Windows 上 rename 后可持久」；
   **文件级** `FlushFileBuffers` 不受影响（那是另一个能力，Windows 有）；
3. `src/platform/atomic_file.cpp:47-50` 的 rename 路径**已**带 `MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH`（文件名是 `src/platform/`，不是 `src/os/`）——这是**缩小窗口的补偿**，
   不是「实现了目录 fsync」，注释必须写清；
4. `src/distributed/coordinator_snapshot.cpp:217-225` 的守卫**仍是** `#if !defined(_WIN32)`（未删、也未改调 `SyncDirectory()`）——这正是待办：
   预处理器静默跳过正是本目录要消灭的形态；能力位 `supports_dir_fsync() == false`。
## 5. 上层怎么感知

- 目标契约（接口尚未落地）：返回值 `ErrorCode::kPlatformUnsupported`（码值 23），异常形态 `PlatformAbilityError`，`Ability() == "dir_fsync"`；
- 日志：每次调用一条 `LOG_ERROR`，含 `platform=win32`、能力名、调用点（`atomic_file.cpp` / `coordinator_snapshot.cpp`）；
- `GO2CPP_PLATFORM_ABILITY_LOG_ONLY=1` 时仍 `LOG_ERROR`，但返回「可继续」的降级状态；
- 能力位：`supports_dir_fsync() == false`。
## 6. 对用户的影响

- **功能降级**（不是去掉）：原子写/快照在 Windows 上仍能工作，但**崩溃后可能丢最后一次 rename**——
  断电时 `snapshot-<id>.json` 可能在而内容不全，或 `snapshot-<id>.tmp` 在而 manifest 不在；
- 恢复逻辑必须显式处理「孤儿 tmp + 缺失 manifest」两条路径，**不能假设 rename 即持久**；
- 用户可见差异：Linux 上「最后一次快照一定在」，Windows 上「可能回退到上一次」——必须写进运维文档。
## 7. 验证方式（证明「确实不支持」，不是「实现错了」）

- **目录句柄 + `FlushFileBuffers`**：返回 `FALSE`，`GetLastError()` ∈ {`ERROR_ACCESS_DENIED`(5), `ERROR_INVALID_HANDLE`(6)}。
  若实测返回 `TRUE`，说明本文件的判定**错了**，必须回改（这是「能力存在」的证据，不是实现 bug）。
- **`SyncDirectory()`**（接口待补）：落地后 Windows 必须返回 `kPlatformUnsupported` 且**绝不返回 `kOk`**——防「实现成静默成功」（SQLite 式 bug 的检测点）。当前已知缺口：`coordinator_snapshot.cpp:217-225` 的跳过分支会返回成功，本断言现在会失败。
- **Linux 对照**：同一测试返回 `kOk`（ext4）——证明测试本身有效。
- **`LOG_ONLY=1`**：返回降级状态且日志含 `PLATFORM_UNSUPPORTED`/`dir_fsync`——证明开关生效且没有静默。
- **`MOVEFILE_WRITE_THROUGH`**：单测桩断言 `MoveFileExW` 参数含该标志——证明补偿做了，且没被误当目录 fsync。
- **断电注入**：不进 CI（不可靠、不可复现），只在人工演练记录——避免用「偶发丢失」当证据。
