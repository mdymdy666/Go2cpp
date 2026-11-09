# Q04 · `/proc/<pid>/fd` 明细

> **状态**：已决策（见 `WindowsCantDo/`）｜ **关联**：`platform_diff/09-diagnostics.md` §2、`platform_diff_code/by-module/os.md:441`、`debug.md:761`、`13-equivalence-matrix.md` #50
> **一句话**：`/proc/<pid>/fd` 给的是「fd 号 → 目标」的**明细**；Windows 的公开 API 只能给**数量**（`GetProcessHandleCount`），要明细只能自己登记，或走未文档化的 `NtQuerySystemInformation`。

## 1. Linux 语义（精确定义）

- **接口**：`/proc/<pid>/fd/` 是目录，条目名即 fd 号；`readlink` 得目标串：`socket:[inode]`、`/path/to/file`、`pipe:[inode]`、`anon_inode:...`；`/proc/<pid>/fdinfo/<fd>` 另给 `pos`/`flags`。
- **可写成测试的边界**：
  1. 条目数 = 进程当前 fd 数（含 0/1/2）；`opendir("/proc/self/fd")` 自己会占一项，读取时多一个（本项目多处 `-1` 修正，如 `tests/bento/test_udp_transport.cpp:630`）；
  2. 读**别的进程**需要 `ptrace` 权限（同 uid 且 `PTRACE_MODE_READ`），否则 `EACCES`；
  3. fd 关闭后再 `readlink` → `ENOENT`；fd 号会被复用，所以 `socket:[inode]` 才能做身份校验（防 ABA）。
- **本项目的用法**：`mcp/src/tools/socket_registry.cpp:187/:321` 用 `snprintf("/proc/self/fd/%d")` + `readlink` 校验「这个 fd 现在确实指向那个 socket」，`:298` 用 `opendir` 全量扫描。

## 2. Windows 为什么没有（API 层证据）

- 句柄表由**内核对象管理器**维护，句柄值是进程私有索引。公开 API 各缺一半：
  - `GetProcessHandleCount`（kernel32，Windows XP+；`tests/rd_net/test_socket.cpp:300` 注释写 Vista+，落地前需统一）——**只给数量**，要 `PROCESS_QUERY_INFORMATION`；
  - `DuplicateHandle`（Windows 2000+）——必须**先知道**源句柄，不能枚举；
  - `CreateToolhelp32Snapshot`（Windows 2000+）——枚举模块/线程/堆，**没有句柄**；
  - `GetFinalPathNameByHandleW`（Vista+）——**已知句柄**才能取最终路径。
- 枚举**其他进程**的句柄表只有 `NtQuerySystemInformation(SystemHandleInformation / SystemExtendedHandleInformation)`（ntdll，**未文档化**，结构随版本变化）；拿到的还只是「句柄值 + 对象指针 + 类型索引」，要名字得再 `NtQueryObject`（同步对象上有死锁风险）。
- 结论：**「枚举」和「取名」两步在公开 API 层各缺一半**——没有 `dirfd` 那种「一个目录项就是一条明细」的模型。

## 3. 查过的工业实现（4 个，源码均在本机 `/tmp/refsrc/`）

| 项目 | 版本 | 它怎么做（文件:函数） | 为什么不能用于本项目 |
|---|---|---|---|
| **libuv** | 1.53.0 | `src/win/util.c:1199 uv_os_get_passwd`（与句柄无关）；`src/win/fs.c` 的 `uv_fs_scandir` 走 `FindFirstFileW` 只列**目录项**；`src/win/process.c:1049` 注释 + `:1085 PROC_THREAD_ATTRIBUTE_HANDLE_LIST` ——libuv 只知道**自己要传给子进程的那几个**句柄 | 它证明「要知道句柄就得**自己登记**」：连 libuv 也只维护「我打算继承的句柄」这一小份列表，没有系统级枚举 |
| **CPython** | 3.8.2 | `Modules/posixmodule.c:13349 os_scandir_impl`（`:13390 FindFirstFileW`）、`:3869 os_listdir_impl`；`os.listdir('/proc/self/fd')` 在 Windows 上直接 `FileNotFoundError` | 连「退化」都没有——路径不存在；CPython 不提供任何句柄枚举替代 |
| **SQLite** | 3.8.2 | `src/os_win.c:2392 winRead` / `:2466 winWrite`：每个 `sqlite3_file` 持有自己的 `HANDLE`，VFS 是**唯一**知道谁打开了什么的地方 | 同 libuv：只有打开者自己知道；SQLite 也不跨进程序举 |
| **OpenSSL** | 4.0.3 | `crypto/bio/bss_file.c:57 BIO_new_file`（`:71 openssl_fopen`）：每个 `BIO` 包一个 `FILE*`，无全局注册表 | 同上；且 `FILE*` 层的句柄映射在 UCRT 内部，不可反查 |

## 4. 尝试过的替代方案（以及为什么不够）

| 方案 | 能做到什么 | 缺什么 | 结论 |
|---|---|---|---|
| `GetProcessHandleCount` | 数量 | 无明细；口径是「全部句柄」不是 fd（文件/事件/注册表键都算） | 只够泄漏**计数**（`os/proc.hpp:799 open_fds` 就是这个口径） |
| `NtQuerySystemInformation` | 明细（句柄值/类型索引） | 未文档化、需提权、结构跨版本变、无名字 | 可作诊断工具，**不能进产品** |
| 进程内注册表（自己登记每次 open/socket） | 精确、可带业务标签、可防 ABA | 只覆盖本项目创建的 fd；第三方库打开的看不到 | **本项目已在用**（`socket_registry`） |
| ETW `Microsoft-Windows-Kernel-File` / `Kernel-Object` | 内核级 open/close 事件 | 需管理员、会话缓冲、schema 跨版本变、实时性差 | 只适合离线审计 |

## 5. 产品影响

- `src/os/proc.cpp:2364 CountDirectoryEntries("/proc/self/fd")` → Windows 只能换成 `GetProcessHandleCount`，**数量口径变了**（`os.md:441` 判「近似」，`debug.md §5.5` 把「句柄 vs fd 的数值关系」标为 **⚠️ 不可验证（无 Windows 计数对比）**——差値分布需真机，静态无法推断）。
- `src/debug/debug_server.cpp:1465 opendir("/proc/self/fd")` 的 `ProcessStats.open_fds`：Windows 上要么给句柄数（口径不同），要么标 `unavailable`——**不能填 0**（`09-diagnostics.md` 已点名这是「静默撒谎」）。
- **明细用途无法替代的部分**：`mcp/src/tools/socket_registry.cpp` 的 `readlink("/proc/self/fd/<fd>")` → `socket:[inode]` 身份校验。Windows 没有 inode，只能用「注册表里的 `SOCKET` 值 + 创建序号 + `getsockname/getpeername`」重做身份校验。
- **用户可见**：诊断面板不能「列出所有打开的文件/套接字」，只能给数量；泄漏排查从「看明细」退化为「看计数趋势」。

## 6. 需要决策的点（给选项，不要只问「怎么办」）

| 选项 | 代价 | 影响面 |
|---|---|---|
| **① 只支持自身**：`GetFinalPathNameByHandleW`（Vista+）+ 自建注册表（open/socket 时登记） | 需在所有 open/socket 路径埋点；第三方库是盲区 | 覆盖本项目 100% 的 fd，诊断能列名字；需新增「创建序号」防 ABA |
| **② ETW `Kernel-Object` 采集** | 需管理员、会话管理、事件 schema 解析 | 能跨进程，但只能离线/排障模式，不能进默认依赖 |
| **③ 声明不支持**（仅 `GetProcessHandleCount` 计数） | 无明细 | 最省；泄漏排查能力降一档，与 Linux 版差距显性化 |

## 7. 推荐

**选 ①，③ 作为兜底，② 只进 `--diagnose` 可选后端。**

理由：本项目所有 fd 都从 `go2cpp::network` / `os` 层创建，注册表能覆盖；`GetFinalPathNameByHandleW`（Vista+）对文件句柄能给最终路径，socket 用 `getsockname/getpeername` + 创建序号替代 `socket:[inode]` 的身份校验——**这是「有解」的那一半**，真正无解的是「枚举别人进程的句柄」（公开 API 确实没有）。

**落地要求**：`open_fds` 字段在 Windows 上必须改名/改语义为 `handle_count`（或标 `unavailable`），API 文档写清口径差异；`debug.md §5.5` 已把「句柄数 vs fd 数的差值分布」标为 **不可验证（无 Windows 计数对比）**——项目自述「`GetProcessHandleCount` 口径含非 socket 句柄、比 Linux fd 宽」（`tests/rd_net/test_socket.cpp:12-16`），**差值分布需真机**，不留模糊表述。

**用户最终决策（2026-11-10）**：**不可能等价（须论证）——「跨进程句柄枚举」这一部分**：Windows 公开 API 只给数量（`GetProcessHandleCount`），要给**别人**的 fd 明细只能走未文档化的 `NtQuerySystemInformation`，按 `00-method.md` §3 不算等价；该子项显式报 `kPlatformUnsupported` + log，不静默。
**能解的那一半**判**近似等价（须论证）**：自身明细用 `GetFinalPathNameByHandleW`（Vista+）+ 进程内注册表（open/socket 时登记，带创建序号防 ABA）；ETW 只进 `--diagnose`。补偿点两条：① `open_fds` 改名/改语义为 `handle_count`（句柄 vs fd 口径差异）；② 注册表覆盖不到第三方库打开的 fd，API 文档必须写明。
无解子项作为**能力缺口**记入 [`WindowsCantDo/08-proc-fd.md`](../platform_diff/WindowsCantDo/08-proc-fd.md)。
