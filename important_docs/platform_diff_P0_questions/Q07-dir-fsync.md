# Q07 · 目录 `fsync`（rename 的目录项持久化）

> 索引见 [README](README.md)。`platform_diff/03-file-system.md` §5.2 已判「不可能等价」；
> 本文补齐工业实现证据，并把「怎么办」变成可选决策。

## Linux 语义（精确定义）

耐久写的标准序列是**两个独立持久化点**：

```c
fd = open(tmp, O_WRONLY | O_CREAT);
write(fd, buf, n); fsync(fd); close(fd);        // ① 文件数据 + inode
rename(tmp, final);                              // 目录项变更（在页缓存里）
dirfd = open(dir, O_RDONLY | O_DIRECTORY);
fsync(dirfd); close(dirfd);                      // ② 目录项落盘
```

- 只做 ① 不做 ②：断电后可能「文件内容在（final 的数据块已落盘）但名字不在（目录项还在缓存）」。
- 只做 ② 不做 ①：名字在但内容可能不全 —— 两个点各管各的。
- 边界：`fsync` 目录在 ext4/xfs/btrfs 支持；AIX 等**无法** fsync 目录（SQLite `os_unix.c:3568–3570` 注释明确提到这类系统并选择忽略该错误）；NFS 上可能退化为 no-op。

## Windows 为什么没有（API 层证据）

- `FlushFileBuffers`（kernel32，Win2000+）的对象是「有缓冲数据的句柄」：文件句柄 ✅、卷句柄（`\\.\C:`，**需管理员**，刷全卷）✅、**目录句柄 ❌**。用 `CreateFileW(dir, ..., FILE_FLAG_BACKUP_SEMANTICS)` 打开的目录句柄调用它返回 `FALSE`，`GetLastError()` 为 `ERROR_ACCESS_DENIED` 或 `ERROR_INVALID_HANDLE`（随打开方式与版本，**待实测**）。
- 没有第二个 API：`NtFlushBuffersFile` 同样只作用于文件/卷；`SetFileInformationByHandle` 没有「flush directory entry」类；`FSCTL_*` 里没有目录项刷盘控制码。
- NTFS 的 `$LogFile` 保证元数据**一致性**（不会留半写元数据），但**不保证**「rename 提交后立即持久」——日志提交与数据落盘是两条路径，掉电顺序不保证。
- `MoveFileEx(..., MOVEFILE_WRITE_THROUGH)`（Win2000+）：文档承诺「不返回直到移动被刷新到磁盘」，能缩小窗口；但它描述的是**移动操作**的完成，不等于「目录项独立 fsync」，也不覆盖 create/unlink 的目录项。

## 查过的工业实现（版本 + 文件:函数，均已 read 确认）

| 项目 | 版本 | 它怎么做 | 为什么不能用于本项目 |
|---|---|---|---|
| SQLite | 3.8.2 | Windows 侧 `src/os_win.c:winDelete`（L4721）参数写作 `int syncDir /* Not used on win32 */`（L4724），函数体 `UNUSED_PARAMETER(syncDir)`（L4732）——**静默丢弃**。同一份代码 Unix 侧 `src/os_unix.c:unixSync`（L3568–3583）在 `UNIXFILE_DIRSYNC` 置位时 `full_fsync(dirfd, 0, 0)`（L3578） | 静默丢弃正是本项目明令禁止的（`03-file-system.md:203`）；它「忽略 AIX 的目录 fsync 错误」也说明目录 fsync 本身不保证所有文件系统 |
| libuv | 1.53.0 | `src/win/fs.c:fs__fsync`（L2365）→ `fs__sync_impl`（L2350）只对 `uv__get_osfhandle(fd)` 调 `FlushFileBuffers`（L2356）；`fs__rename`（L2340）用 `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING)`，**没带** `MOVEFILE_WRITE_THROUGH` | libuv 不提供目录 fsync，也不承诺 rename 的持久性；`uv_fs_fsync` 对目录 fd 在 Windows 上会直接失败 |
| CPython | 3.8.2 | `Modules/posixmodule.c:195` `#define fsync _commit`；`os_fsync_impl`（L3201）→ `posix_fildes_fd(fd, fsync)`；`_commit` 是 CRT 的文件级刷盘 | `os.open(dir)` 在 Windows 上就打不开目录，所以「Python 层对目录 fsync」是**不可达路径**（报错而非静默）——与 SQLite 的静默丢弃形成对照 |

## 尝试过的替代方案（以及为什么不够）

| 方案 | 能做到什么 | 缺什么 | 结论 |
|---|---|---|---|
| 打开目录句柄 + `FlushFileBuffers` | 能拿到目录 HANDLE（`FILE_FLAG_BACKUP_SEMANTICS`，Win2000+） | 调用必失败（见上） | 否 |
| `MoveFileEx(WRITE_THROUGH)` | 缩小「rename 已返回但元数据未落盘」的窗口 | 不保证目录项；不覆盖 create/unlink | **作为补偿**，不作保证 |
| 卷级 `FlushFileBuffers(\\.\C:)` | 能刷整个卷 | 需管理员；全卷 flush 代价大；仍不表达「这个目录项」 | 仅安装器/关机路径 |
| TxF（`CreateTransaction` + `MoveFileTransacted`） | 真正事务性 rename | Vista 引入、**Win8.1 起 deprecated**，微软不建议新代码使用 | 否 |
| `ReplaceFile` | 替换时保留属性/ACL | 不刷目录项；失败语义复杂（需回滚分支） | 否 |

## 产品影响

- `src/os/coordinator_snapshot.cpp:204` 现在是 `#if !_WIN32` 直接跳过 —— **静默降级**，调用方不知道 Windows 上「rename 后没有目录级持久性」。
- 崩溃恢复：断电后可能出现 `snapshot-<id>.tmp` 在而 `snapshot-<id>.json` 不在（或反之）；恢复逻辑必须按「孤儿 tmp + 缺失 manifest」两条路径处理，不能假设 rename 即持久。
- 用户可见：Windows 上「最后一次快照丢失」概率高于 Linux；备份/审计工具会看到半提交状态。
- Win7：`MoveFileEx(WRITE_THROUGH)` 可用（Win2000+），本条无需版本分层；`FileDispositionInformationEx`（Win10 1709+）属于删除路径，与本条无关。

## 需要决策的点

| 选项 | 代价 | 影响面 |
|---|---|---|
| ① **显式拒绝**（`ENOTSUP` + 能力位）+ `MoveFileEx(WRITE_THROUGH)` 缩小窗口 | 调用方必须处理 `ENOTSUP`；`atomic_file.cpp:43` 要补 `WRITE_THROUGH` 与同卷校验 | snapshot / atomic_file 两条持久化路径；其余不变 |
| ② **假装成功**（禁止） | 崩溃后静默不一致，测试发现不了 | 全部持久化路径，**不可接受**（README §3 明令禁止静默降级） |
| ③ `TxF` / `ReplaceFile` 完整事务 | TxF 已废弃（Win8.1+）、`ReplaceFile` 不刷目录项、实现与测试成本高 | 构建/部署链；Win7 上 TxF 虽在但已被标记 deprecated |

## 推荐

**①。** 理由：(a) `03-file-system.md:203` 已定「显式拒绝 + 文档化」，本条只是补齐决策依据；(b) SQLite 的 `UNUSED_PARAMETER(syncDir)` 正是反例 —— 它的用户永远不知道 Windows 上少了一次 fsync；(c) `MOVEFILE_WRITE_THROUGH`（Win2000+，Win7 ✅）能在**不撒谎**的前提下缩小窗口。

落地：`bool SyncDirectory(path, Error*)` 在 Windows 返回 `false` + `ENOTSUP`；`atomic_file.cpp` 的 `MoveFileEx` 加 `MOVEFILE_WRITE_THROUGH`；新增能力位 `supports_dir_fsync() == false`；把 `coordinator_snapshot.cpp:204` 的 `#if !_WIN32` 改成**调用 `SyncDirectory` 并处理 `ENOTSUP`**，不再靠预处理器静默跳过。

**用户最终决策（2026-11-10）**：**放弃**——Windows 侧目录 `fsync` 整个废弃（参考 SQLite 的「直接放弃」），但必须返回 `kPlatformUnsupported` + log error，**绝不静默**（不学 SQLite 的 `UNUSED_PARAMETER`）。详见 [`WindowsCantDo/01-dir-fsync.md`](../platform_diff/WindowsCantDo/01-dir-fsync.md)。（上文的 `ENOTSUP` 是决策前的候选形态，以本行的 `kPlatformUnsupported` 为准）
