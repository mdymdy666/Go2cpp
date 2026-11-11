# 08 · `/proc/<pid>/fd` 的**跨进程**句柄枚举

> **索引**：[README](README.md) §4 ｜ **对应问题**：[Q04](../../platform_diff_P0_questions/Q04-proc-fd.md)
> **本项只记「无解的那一半」**：自身句柄明细（`GetFinalPathNameByHandleW` + 进程内注册表）**有解**，
> 按「近似等价 + 补偿」留在模块文档（`os.md` §1.7、`debug.md` §1.5），不进本目录。

## 1. 能力是什么（Linux 语义，精确到可写测试）

- `/proc/<pid>/fd/` 是目录，条目名即 fd 号；`readlink` 得目标串：`socket:[inode]`、`/path/to/file`、
  `pipe:[inode]`、`anon_inode:...`；`fdinfo/<fd>` 另给 `pos`/`flags`。
- 可写成测试的边界：
  1. 同 uid 且有 `ptrace` 权限时，可读**别的进程**的 fd 表（否则 `EACCES`）；
  2. fd 关闭后 `readlink` → `ENOENT`；fd 号会复用，须用 `socket:[inode]` 做身份校验（防 ABA）；
  3. `opendir("/proc/self/fd")` 自身会占一项（读自己时多 1，本项目多处 `-1` 修正）；
  4. 条目数 = 进程当前 fd 数（含 0/1/2）。

## 2. 为什么 Windows 没有（API 层证据）

- 句柄表由**内核对象管理器**维护，句柄值是**进程私有索引**；公开 API 各缺一半：
  - `GetProcessHandleCount`（kernel32，XP+）：**只给数量**，且口径是「全部句柄」，不是 fd；
  - `DuplicateHandle`（2000+）：必须先知道源句柄，**不能枚举**；
  - `CreateToolhelp32Snapshot`（2000+）：枚举模块/线程/堆，**没有句柄**；
  - `GetFinalPathNameByHandleW`（Vista+）：**已知句柄**才能取最终路径。
- 枚举**其他进程**的句柄表只有 `NtQuerySystemInformation(SystemHandleInformation /
  SystemExtendedHandleInformation)`（ntdll，**未文档化**，结构随版本变化）；拿到的还只是
  「句柄值 + 对象指针 + 类型索引」，要名字得再 `NtQueryObject`（同步对象上有死锁风险）。
  按 [`00-method.md`](../00-method.md) §3 的四步法，未文档化 API **不能算等价**。

## 3. 工业库怎么做（≥2 个，带版本 + `文件:函数`）

| 项目 | 版本 | 它怎么做（文件:函数） | 为什么不能用于本项目 |
|---|---|---|---|
| **libuv** | 1.53.0 | `src/win/fs.c` 的 `uv_fs_scandir` 只列目录项；`src/win/process.c:1049/1085` 只维护「要传给子进程的句柄列表」 | 它证明「要知道句柄就得自己登记」：连 libuv 也只有自己那一小份列表 |
| **CPython** | 3.8.2 | `Modules/posixmodule.c:13349 os_scandir_impl`（`:13390 FindFirstFileW`）；Windows 上 `os.listdir('/proc/self/fd')` 直接 `FileNotFoundError` | 连降级都没有——路径不存在；CPython 不提供句柄枚举 |
| **SQLite** | 3.8.2 | `src/os_win.c:2392 winRead` / `:2466 winWrite`：每个 `sqlite3_file` 持有自己的 `HANDLE`，VFS 是唯一知道谁打开什么的地方 | 同 libuv：只有打开者自己知道，SQLite 也不跨进程序举 |
| **OpenSSL** | 4.0.3 | `crypto/bio/bss_file.c:57 BIO_new_file`（`:71 openssl_fopen`）：每个 `BIO` 包一个 `FILE*`，无全局注册表 | `FILE*` 的句柄映射在 UCRT 内部，不可反查 |

## 4. 本项目的处理（用户决策的落地口径）

- **自身明细**：`GetFinalPathNameByHandleW` + 进程内注册表（open/socket 时登记，带创建序号防 ABA）；
  能力上判「近似等价」，补偿两条：`open_fds` 改名/改语义为 `handle_count`；注册表覆盖不到第三方库打开的 fd（写进 API 文档）。
- **跨进程序举**：**返回 `kPlatformUnsupported` + log**，不静默；`NtQuerySystemInformation` 只进
  `--diagnose` 可选后端，不进产品依赖。

## 5. 上层怎么感知

- `kPlatformUnsupported`（`ErrorCode`，值 23），由 `PlatformAbilityError` 携带；能力名建议
  `proc_fd_cross_process`（代码落地时以构造函数实参为准）。
- `CountDirectoryEntries("/proc/self/fd")`（**函数尚未落地**，全树 0 命中）应在 Windows 走 `GetProcessHandleCount` 并标注口径差异；
  **跨进程请求返回错误，不填 0**。

## 6. 对用户的影响

诊断面板不能「列出别的进程打开了哪些文件/套接字」，泄漏排查从「看明细」退化为「看计数趋势」；
自身进程仍可列出句柄名字与类型。

## 7. 验证方式（怎么测「确实不支持」而不是「实现错了」）

1. 断言 `EnumerateForeignFds(pid)` 返回 `kPlatformUnsupported`（**函数尚未落地**，全树 0 命中），且 stderr 有
   `[go2cpp][platform-ability]` 前缀（`GO2CPP_PLATFORM_ABILITY_LOG_ONLY` 未设时）；
2. Linux 对照：同 uid 子进程能读到父进程 fd 明细（`readlink` 非空）——同一条用例两边跑，结果不同即判定成立；
3. 反向验证自身明细：注册表登记的 100 个句柄与 `GetProcessHandleCount` 的增量一致（允许 ±8 容差）。
