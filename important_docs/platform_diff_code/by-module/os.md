# os · `src/os` 代码级迁移分析（22 文件 / 269 点）

> **本文档层级**：**代码点 → 开源库 `文件:函数` → 迁移方案**。
> `fork`/`execve`/`waitpid`/`kill` 的**语义层论证**已在
> [`../../platform_diff/06-process.md`](../../platform_diff/06-process.md) §1–§2 完成；
> `open`/`pread`/`pwrite`/`rename`/`fsync` 在
> [`../../platform_diff/03-file-system.md`](../../platform_diff/03-file-system.md) §1–§5；
> `/proc/*`、`statvfs`、`uname`、`inotify`、eBPF 在
> [`../../platform_diff/09-diagnostics.md`](../../platform_diff/09-diagnostics.md) §1–§13。
> **本文不重复这些论证**，只回答「这一行落到哪个开源库的哪个函数、怎么改」。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）；
> 本项目真树：`/UserData/CodexWorkSpace/Go2cpp`（`\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **计数依据**：`INVENTORY.md` §`src/os`（22 文件 / 269 点），逐文件对账见 §0.1。
> **本文档引用了 `P0_questions` 的决策**：Q03（`getloadavg`）、Q04（`/proc/<pid>/fd`）、Q05（`/proc/self/maps`）、Q06（`/proc/sys/*`）、Q09（eBPF）——决策原文见 [`../../platform_diff_P0_questions/README.md`](../../platform_diff_P0_questions/README.md)。

---

> **行号与结构基准（2026-11-10）**：本文件的 `:行号` 已按 HEAD 的 `grep -n src/os/proc.cpp` 全量重生成（63 个新值逐一核对相符）。
> **另注**：`proc.cpp:919–1113` 的 195 行死代码已在 `e263bd3` 搬到 `src/os/proc_win.cpp`，**不再存在于 proc.cpp**——文中若仍有「死代码存在」的表述，以本注为准（历史记录保留，供回溯）。


## 0. 口径与覆盖对账

### 0.1 269 点 → 章节映射

| 文件 | INVENTORY 点数 | 本文分组 | 结算（等价/近似/不可能/不需） |
|---|---:|---|---|
| `src/os/proc.cpp` | 87 | PF / SIG / SP / FD / WT / PR（§1.2–§1.7） | 1 / 57 / 11 / 18 |
| `src/os/file.cpp` | 30 | FH / FO / FR / FV（§2.2–§2.5） | 1 / 23 / 0 / 6 |
| `src/os/raw_io.cpp` | 22 | RH / RR（§3.2–§3.3） | 0 / 12 / 4 / 6 |
| `src/os/dir.cpp` | 17 | DH / DD / DM / DT（§4.2–§4.5） | 0 / 12 / 0 / 5 |
| `src/os/shm.cpp` | 14 | SH / SC / SO / SX（§5.2–§5.5） | 0 / 9 / 0 / 5 |
| `src/os/monitor/manager.cpp` | 13 | MH / MP（§6.2–§6.3） | 0 / 0 / 0 / 13 |
| `src/os/monitor/aggregator.cpp` | 12 | AH / AU / AM（§7.2–§7.4） | 0 / 3 / 0 / 9 |
| `src/os/mq.cpp` | 9 | MH2 / MO / MT（§8.2–§8.4） | 0 / 5 / 0 / 4 |
| `src/os/channel.cpp` | 9 | CH / CP / CR（§9.2–§9.4） | 0 / 3 / 2 / 4 |
| `src/os/io_capability.cpp` | 9 | IH / IF / IC（§10.2–§10.4） | 0 / 4 / 0 / 5 |
| `src/os/supervisor.cpp` | 7 | UH / UE（§11.2–§11.3） | 0 / 1 / 0 / 6 |
| `src/os/monitor/net_ebpf_monitor.cpp` | 7 | NH / NS（§12.2–§12.3） | 0 / 3 / 0 / 4 |
| `src/os/pty.cpp` | 6 | PT / PH（§13.2–§13.3） | 0 / 3 / 1 / 2 |
| `src/os/monitor/fileio_monitor.cpp` | 5 | FH2 / FP（§14.2–§14.3） | 0 / 1 / 2 / 2 |
| `src/os/raw_syscall.hpp` | 4 | RH2 / RX（§15.2–§15.3） | 0 / 0 / 1 / 3 |
| `src/os/raw_io.hpp` | 4 | RH3 / RT（§16.2–§16.3） | 0 / 2 / 0 / 2 |
| `src/os/pool.cpp` | 3 | PH2 / PK（§17.2–§17.3） | 0 / 1 / 0 / 2 |
| `src/os/monitor/futex_monitor.cpp` | 3 | FH3 / FM（§18.2–§18.3） | 0 / 0 / 0 / 3 |
| `src/os/monitor/monitor.cpp` | 3 | MJ（§19.2） | 0 / 0 / 0 / 3 |
| `src/os/monitor/tcp_monitor.cpp` | 3 | TH（§20.2） | 0 / 0 / 0 / 3 |
| `src/os/monitor/kernel_ebpf.cpp` | 1 | KH（§21.2） | 0 / 0 / 0 / 1 |
| `src/os/monitor/disk_monitor.cpp` | 1 | DH2（§22.2） | 0 / 0 / 0 / 1 |
| **合计** | **269** | 22 文件 / 44 组 | **2 / 139 / 21 / 107** |

> 每组正文都带「行号清单」，行号之和等于上表点数；可逐行对账，**不存在「抽样代表」**。
> 22 个文件之外的 `src/os/os.cpp`（34 行）、`config.cpp`（121 行）、
> `monitor/{cpu,mem,net,sched,syscall,interfaces,pusher}.cpp` 在 `INVENTORY` 中为 **0 点**：
> 它们只做转发/组装，不含平台 API（本文不为其编造代码点）。

### 0.2 判定口径（本模块专用）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 目标平台有 1:1 语义的 API，替换后调用方无需补偿 | `chdir`→`SetCurrentDirectoryW`；`lseek`→`SetFilePointerEx` |
| **近似等价** | 能对齐主语义，但**参数/返回值/对象模型/命名空间/超时基准**至少一项不同，必须写补偿 | `open`→`CreateFileW`（共享模式）；`opendir/readdir`→`FindFirstFileW/FindNextFileW`；`shm_open`→`CreateFileMappingW` |
| **不可能等价** | 目标平台**没有对应能力**，只能改写算法、降级或显式不移植 | `fork`（地址空间复制）；`setuid`（令牌模型）；`syscall(SYS_*)` 汇编入口；`/proc/sys/*` |
| **不需迁移** | 该代码点是**条件编译指令行本身**（`#if/#else/#endif`）、**POSIX 头 include**、**纯字符串/JSON 字段名**，或**标准库原语** | 22 个文件的 `#if defined(_WIN32)` 行；`#include <unistd.h>`；`body.Key("futex")` |

**三条本模块特有的计数约定**（避免与 `INVENTORY` 的旧扫描口径冲突）：

1. **头文件 include 计入「不需迁移」**：`#include <sys/wait.h>` 在 Windows 下不存在，
   但它不含系统调用，迁移动作是「删掉/条件化」，不是「找等价 API」。
2. **纯字段名/字符串计入「不需迁移」**：`monitor/manager.cpp:428` 的 `body.Key("futex")`
   是 JSON 键，`aggregator.cpp:116` 的 `std::make_unique<SyscallMonitor>()` 是监控器类名——
   `INVENTORY` 按词频命中把它们计成 `futex/syscall`，本文照数保留但如实判「不需迁移」。
3. **一行只算一个点**：同一行既有 `SYS_openat` 又有 `AT_FDCWD`/`O_CLOEXEC` 时只计一次
   （`INVENTORY` 的类别列可能出现多次词命中，点数仍按行）。

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根（本文引用路径相对于它） |
|---|---|---|
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` |
| **boost** | **1.83** | `/tmp/refsrc/boost/` |
| **SQLite** | **3.8.2** | `/tmp/refsrc/sqlite3-3.8.2/` |
| **libevent** | **2.1.8** | `/tmp/refsrc/libevent-2.1.8-stable/` |
| **SDL2** | **2.32.4** | `/tmp/refsrc/SDL2-2.32.4/` |
| **curl** | **8.5.0** | `/tmp/refsrc/curl-8.5.0/` |
| **OpenSSL** | **4.0.3** | `/tmp/refsrc/openssl-4.0.3/` |
| **zlib** | **1.3.2** | `/tmp/refsrc/zlib-1.3.dfsg+really1.3.2/` |

> 所有 `文件:函数` 均已在上述源码树里 `read`/`grep` 确认存在；行号为该版本源码的真实行号。
> 本模块**未使用** SDL2 / curl / OpenSSL / zlib —— 不是它们无能，而是 `src/os` 的
> 进程/文件/共享内存原语在这四个库里没有更贴切的实现（SDL2 的 `SDL_CreateProcess`
> 只是 `CreateProcessW` 的薄封装，不如 libuv 完整；curl/OpenSSL/zlib 与 OS 原语无关）。
> 这一点在 §23.4 再次说明，避免「为了凑库而硬引」。

### 0.4 结论先行：`proc.cpp` 的 Windows 实现是**死代码**（审计 P0-2）——**已修**（2026-11-11 核对：Windows 实现已移到 `src/os/proc_win.cpp` 并由 `cmake/Go2CppModules.cmake:322-327` 编入；本节保留原文供回溯）

**定位（精确到行）**：

| 区间 | 内容 | 编译状态 |
|---|---|---|
| `proc.cpp:15` | 现为 `#if !defined(_WIN32)`，**没有** Windows 空实现段（2026-11-11 核对） | Linux 走本 TU；Windows 只留非空替身（`proc.cpp:2451-2462`） |
| `proc.cpp:20` | `#else`（= 非 Windows） | Linux 走这里 |
| ~~`proc.cpp:919`–`1113`~~ | 该段**已不存在**（`CreateProcessW` 实现在 `src/os/proc_win.cpp`，394 行 / 11 处） | ——（原文所述死代码已修） |
| `proc.cpp:1115`–`1446` | Linux 版 `RealBackend::Spawn`（`#else` 到 `#endif // !defined(_WIN32)`） | 活代码 |
| `proc.cpp:2660` | `#endif // defined(_WIN32)` | 收尾 |

**为什么这是「死代码」而不只是「没启用」**：`919` 的 `#if defined(_WIN32)` 位于
`RealBackend::Spawn` 的**函数体内部**（`918` 行是 `... Spawn(...) {`），其第一行
`920` 就是 `namespace {`。**C++ 不允许在函数体内定义 namespace**——所以这段代码
一旦在 Windows 上被展开就会立刻语法错误。它不是「写好了没接线」，
而是「从未被任何编译器解析过的伪代码」。审计 P0-2 的严重性正在这里：
**看起来 Windows 已有 `CreateProcessW` 实现，实际一行都没编译过**。

**「移出」的具体做法（4 步，不改语义）**：

1. **拆文件**：新建 `src/os/proc_win.cpp`，把 `proc.cpp:920`–`1113`（`namespace {` 到
   `return out; }`）整体搬过去，去掉 `919`/`1115`/`1446` 三行条件指令，
   顶部补 `#include <windows.h>`、`#include <io.h>`、`#include <fcntl.h>`；
2. **收窄 Linux 文件**：`proc.cpp` 删除 `12`–`20` 的空实现，改为
   `#if !defined(_WIN32)` 包住 `22`–`2660`（`22` 起是文件注释，可留在条件外），
   并删掉多余的 `919`/`1115`/`1446`；
3. **CMake 分派**：Windows 只编 `proc_win.cpp`，Linux 只编 `proc.cpp`
   （与 `src/concurrency/context_backend_win32.cpp` 的现有做法一致）；
4. **验收**：`proc_win.cpp` 必须进 Windows CI 的 `-fsyntax-only` 门禁——
   当前 `proc.cpp:9` 自述的「`-fsyntax-only` 通过」是**假通过**，因为那段代码根本没被展开。

> §1.8 给出这段死代码的逐段解剖（它到底写了什么、缺什么、能不能直接用）。

---

## 1. `src/os/proc.cpp`（87 点）

### 1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **PF** 平台结构与头 | 15, 50, 51, 53, 54, 55, 57, 58, 59, 60, 61, 2460（旧 12/20/43/46/919/1115/1446 行号失效，以 `grep -n` 为准） | 18 | 平台分支 + POSIX 头 | 不需迁移 ×18 |
| **SIG** 信号常量表 | 168, 169, 176, 182, 183 | 5 | 进程/信号 | 近似 ×5 |
| **SP** spawn 原语 | 776, 779, 783, 787, 789, 794, 798, 804, 810, 815, 822, 825, 828, 832, 1113, 1117, 1119, 1190 | 18 | fork/exec/凭据/rlimit/调度 | 等价 ×1、近似 ×10、不可能 ×7 |
| **FD** 子进程 fd 域 | 713, 714, 726, 728, 743, 753, 759, 764, 769, 771, 816, 819, 1005, 1006 | 14 | dup2/dup3/fcntl/close_range/openat | 近似 ×13、不可能 ×1 |
| **WT** wait/kill/pidfd | 1275, 1276, 1280, 1287, 1289, 1311, 1321, 1323, 1352, 1369, 1379, 1438, 1776, 1789 | 14 | waitpid/pidfd/poll/kill | 近似 ×12、不可能 ×2 |
| **PR** procfs | 342, 350, 362, 370, 400, 402, 411, 510, 525, 530, 535, 542, 546, 548, 1960, 1962, 2364, 2368 | 18 | `/proc` 读取 + sigaction | 近似 ×17、不可能 ×1 |
| **合计** | — | **87** | — | 1 / 57 / 11 / 18 |

### 1.2 PF 平台结构与头（15, 50, 51, 53, 54, 55, 57, 58, 59, 60, 61, 2460：HEAD 12 点 / 审计口径 18 点）

> **行号重生成（2026-11-09，HEAD `36b9de2`）**：commit `e263bd3` 删除了 Windows 空 TU，
> 并把 §1.8 的 195 行死代码搬到 `src/os/proc_win.cpp`。旧行号 `12`/`20`/`43`/`46`/
> `919`/`1115`/`1446` 对应的结构在 HEAD 已**不存在**（Windows 分支移出；`2660` 收尾现为
> `2460`）。这些行号**失效，以 `grep -n src/os/proc.cpp` 为准**。
> 旧编号只保留在 §1.1 的 87 点对账口径里，阅读代码一律以本节 HEAD 行号为准。

**原代码**

```cpp
#if !defined(_WIN32)                                  // :15   ← 本 TU 只装 Linux 实现
...
#include <dirent.h>    // :50    #include <poll.h>    // :53
#include <fcntl.h>     // :51    #include <sched.h>   // :54
#include <signal.h>    // :55    #include <sys/resource.h>  // :57
#include <sys/stat.h>  // :58    #include <sys/syscall.h>   // :59
#include <sys/wait.h>  // :60    #include <unistd.h>        // :61
...
#endif  // !defined(_WIN32)                          // :2460
```

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:899 uv_spawn`
（Windows 进程实现的**唯一入口**，内部 `CreateProcessW`:1132）↔
**CPython 3.8.2** `Modules/posixmodule.c:6163 os_fork_impl`
（`#ifdef HAVE_FORK` 包住，Windows 根本没有这个函数体——**这就是「不可能」的源码证据**）。

**等价性**：`不需迁移`。HEAD 的 `proc.cpp` 只剩**2 条条件指令 + 10 个 POSIX 头**：
- 2 条 `#if/#endif`（15, 2460）把整个 TU 圈成 Linux 专属，本身不含系统调用；
- 10 个 POSIX 头（50, 51, 53, 54, 55, 57–61）在 Windows 无对应——不是「找不到等价头」，
  而是**这些头提供的符号全部由 Win32 API 接管**（`<sys/wait.h>`→`WaitForSingleObject`，
  `<sys/resource.h>`→Job Object，`<sched.h>`→`SetThreadAffinityMask`）；
- 旧审计的另外 6 点（`20` `#else`、`43`–`48` 死代码 `windows.h` 块、`46` `fcntl.h`、
  `919`/`1115`/`1446` 死代码边界）已随 `e263bd3` 移出本文件。

**迁移方案**：
1. ✅ 已按 §0.4 的 4 步拆出 `src/os/proc_win.cpp`（commit `e263bd3`）：本文件的 Windows 空 TU
   （旧 `12`–`20`）、死代码头块（旧 `43`–`48`）、死代码边界（旧 `919`/`1115`/`1446`）全部消失，
   HEAD 只剩 `15`/`2460` 两条条件指令；
2. 10 个 POSIX 头**不要**在 Windows 侧找替代头——`proc_win.cpp` 只需要
   `<windows.h>` + `<io.h>` + `<fcntl.h>`（CRT 的 `_O_*` 常量，见 `proc_win.cpp:45`/`:47`/`:48`）；
3. 验收：Linux `proc.cpp` 与 Windows `proc_win.cpp` 都能单独 `-fsyntax-only` 通过
   （`proc_win.cpp` 已由 `cmake/Go2CppModules.cmake:322-327` 的 `$<PLATFORM_ID:Windows>` 在 Windows 平台加入编译；原引用 `:285-290` 已漂移）。

### 1.3 SIG 信号常量表（168, 169, 176, 182, 183：5 点）

**原代码**

```cpp
case SIGHUP:  return "SIGHUP";      // :168
case SIGINT:  return "SIGINT";      // :169
case SIGKILL: return "SIGKILL";     // :176
case SIGTERM: return "SIGTERM";     // :182
case SIGCHLD: return "SIGCHLD";     // :183
```

（这是 `SignalName(int)` 的 `switch` 分支，供事件日志与 `Run` 的 `trigger_reason` 使用。）

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:1445 uv_process_kill`
（把 `signum` 映射成 `TerminateProcess` 或 `GenerateConsoleCtrlEvent`）↔
**CPython 3.8.2** `Modules/posixmodule.c:7302 os_kill_impl`
（`#ifndef MS_WINDOWS` 走 `kill()`；`#else` 只认 `CTRL_C_EVENT`/`CTRL_BREAK_EVENT`，
其余一律 `OpenProcess` + `TerminateProcess`）。

**等价性**：`近似等价`，逐个说明（这张表决定了 `Process::Kill` 在 Windows 能表达什么）：

| 信号 | Windows 等价 | 差异 |
|---|---|---|
| `SIGKILL` | `TerminateProcess(h, 1)` | 等价（不可捕获、立即终止）；但**退出码被强制为 1**，不是被终止者的真实退出码 |
| `SIGTERM` | `GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pgid)`（需 `CREATE_NEW_PROCESS_GROUP`）或 `TerminateProcess` | 近似：控制台进程才收得到 `CTRL_BREAK`；GUI/服务进程只能硬杀 |
| `SIGINT` | `GenerateConsoleCtrlEvent(CTRL_C_EVENT, pgid)` | 近似：同上，且要求目标与发送者共享控制台 |
| `SIGHUP` | **无** | 不可能：Windows 无「终端挂断」概念；最接近是 Job Object 的 `JOB_OBJECT_MSG_ABNORMAL_EXIT_PROCESS` 通知 |
| `SIGCHLD` | **无信号**，用 Job Object 完成端口 / `WaitForMultipleObjects` | 近似：语义从「异步信号」变为「同步等待/完成包」 |

**迁移方案**：
1. 保留 `SignalName()` 纯字符串函数（**跨平台**，不要条件编译）；
2. 新增 `platform/signal_map.hpp`：`LinuxSignalToWin32(int)` 返回
   `{action: Terminate|CtrlBreak|CtrlC|Unsupported, code}`，
   `SIGHUP`→`Unsupported` 并让 `Process::Kill` 返回 `kUnsupported`（**显式失败**，不静默降级）；
3. `SIGCHLD` 不映射——退出通知走 `Process::Wait`（`WaitForSingleObject`，见 WT 组）；
4. 单测：`SIGKILL` 后 `GetExitCodeProcess == 1`；`SIGTERM` 对无控制台子进程返回
   `kUnsupported` 而不是假装成功。

### 1.4 SP spawn 原语（776, 779, 783, 787, 789, 794, 798, 804, 810, 815, 822, 825, 828, 832, 1113, 1117, 1119, 1190：18 点）

**原代码**（子进程侧的属性设置 + `fork`/`execve` 主体）

```cpp
// 行号以 HEAD 的 grep -n src/os/proc.cpp 为准（2026-11-09 重生成；旧文档 +11 / +208 两段漂移）
if (plan.new_session && ::syscall(SYS_setsid) < 0) { ... }            // :776
if (plan.cwd != nullptr && ::syscall(SYS_chdir, plan.cwd) < 0) { ... } // :779
(void)::syscall(SYS_umask, static_cast<unsigned>(plan.umask_value));   // :783
limit.rlim_cur = static_cast<rlim_t>(plan.rlimits[index].soft);        // :787
if (::syscall(SYS_setrlimit, plan.rlimits[index].resource, &limit) < 0) { ... } // :789
::syscall(SYS_setpriority, PRIO_PROCESS, 0, plan.nice_value) < 0)      // :794
::syscall(SYS_sched_setaffinity, 0, sizeof(cpu_set_t), &plan.affinity) < 0) // :798
if (::syscall(SYS_sched_setscheduler, 0, plan.sched_policy, &parameter) < 0) // :804
const int fd = static_cast<int>(::syscall(
    SYS_openat, AT_FDCWD, "/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC, 0));  // :810
if (::syscall(SYS_write, fd, plan.oom_text, length) < 0) { ... }       // :815
::syscall(SYS_setgroups, plan.group_count, plan.groups) < 0)           // :822
if (plan.set_gid && ::syscall(SYS_setgid, plan.gid_value) < 0) { ... } // :825
if (plan.set_uid && ::syscall(SYS_setuid, plan.uid_value) < 0) { ... } // :828
(void)::syscall(SYS_execve, plan.exec_path, plan.argv, plan.envp);     // :832
const long open_max = ::sysconf(_SC_OPEN_MAX);                         // :1113
const pid_t pid = ::fork();                                            // :1117
return MakeErrnoError(SpawnErrnoCode(errno), errno, "fork");           // :1119
while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) { ... }       // :1190
```

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:899 uv_spawn`
（`:1097 CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT`、
`:1128 DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP`、`:1132 CreateProcessW`）↔
**boost 1.83** `libs/process/include/boost/process/v2/windows/default_launcher.hpp:204 default_launcher`
（`:303 ::CreateProcessW`，另有 `:237`/`:255` 两个 `operator()` 重载处理 `as_user`）↔
**CPython 3.8.2** `Modules/posixmodule.c:5198 os_execv_impl`、`:7416 os_setuid_impl`
（后者在 Windows 分支直接 `return NULL` + `OSError`——**「不可能」的源码证据**）。

**等价性**：`不可能等价`为主，逐点：

| 行 | 原语 | 等价性 | 补偿 |
|---|---|---|---|
| 1117/1119 | `fork` | **不可能**（API 级） | `CreateProcessW` 重新加载映像，无地址空间复制（06 §1.1–§1.4）。**口径**：API 级不可能；测试代码用 `CreateProcessW` 复刻「用法」判**近似**（`tests-misc.md` §3.1），**用法级近似 ≠ API 等价** |
| 832 | `execve` | 近似（**只能新建进程，不能替换自身**） | `CreateProcessW`；若语义要求「exec 后同 pid」，无解（06 §2.1） |
| 1113 | `sysconf(_SC_OPEN_MAX)` | 近似 | `GetProcessHandleCount` 观测；上限用 Job Object `ActiveProcessLimit` 而非 fd 数 |
| 1190 | `waitpid(...EINTR)` | 近似 | `WaitForSingleObject(INFINITE)`；EINTR 概念消失（无信号中断） |
| 822/825/828 | `setgroups`/`setgid`/`setuid` | **不可能** | 令牌模型：`CreateProcessAsUserW`/`LogonUserW` + `DuplicateTokenEx`（06 §2.4 只覆盖进程组，凭据需另做） |
| 787/789 | `setrlimit` | **不可能** | Job Object：`ProcessMemoryLimit`/`ActiveProcessLimit`/`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` |
| 776 | `setsid` | 近似 | `DETACHED_PROCESS` + `CREATE_NEW_PROCESS_GROUP`（libuv `:1128` 同款） |
| 779 | `chdir` | **等价** | `SetCurrentDirectoryW`（`CreateProcessW` 的 `lpCurrentDirectory` 可直接传，不必单独 chdir） |
| 783 | `umask` | 近似 | Windows 无 umask；等价物是 ACL（`SetNamedSecurityInfoW`），粒度不同 |
| 794 | `setpriority` | 近似 | `SetPriorityClass`（只有 6 档，不是 -20..19 连续值） |
| 798 | `sched_setaffinity` | 近似 | `SetProcessAffinityMask`（>64 核需 processor group） |
| 804 | `sched_setscheduler` | 近似 | `SetPriorityClass(REALTIME_PRIORITY_CLASS)`；`SCHED_OTHER/BATCH` 无 1:1 |
| 810/815 | `/proc/self/oom_score_adj` | 近似 | Job Object `JOB_OBJECT_LIMIT_PROCESS_MEMORY`（只能设上限，不能设「被 OOM 优先杀」的分数） |

**迁移方案**：
1. `fork`/`execve` 统一改 `CreateProcessW`（libuv `uv_spawn` 的 5 步：命令行构造 → 环境块 →
   三条标准流 → `STARTUPINFOEX` + `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` → `CreateProcessW`）；
2. **凭据类（822/825/828）在 Windows 侧显式返回 `kUnsupported`**，不要用
   `CreateProcessAsUserW` 假装等价——它要求调用方持 `SE_ASSIGNPRIMARYTOKEN`，
   普通服务进程拿不到（这条必须写进 API 契约）；
3. `rlimit` 改 Job Object：`Process` 创建时先 `CreateJobObjectW`，把子进程
   `AssignProcessToJobObject`，再 `SetInformationJobObject(JobObjectExtendedLimitInformation)`；
4. `nice`/`sched_*` 改 `SetPriorityClass` + `SetProcessAffinityMask`，
   `nice` 的 -20..19 映射到 6 档并在 `ProcessOptions` 文档里注明「精度损失」；
5. `umask`/`oom_score_adj`：Windows 侧保留字段但**不生效**，`Spawn` 返回
   `kUnsupported`（当前死代码 985 行就是这么写的——把它移出后立即生效）。

### 1.5 FD 子进程 fd 域（713, 714, 726, 728, 743, 753, 759, 764, 769, 771, 816, 819, 1005, 1006：14 点）

**原代码**（`fork` 之后、`execve` 之前，子进程只跑裸 syscall）

```cpp
(void)::syscall(SYS_write, error_fd, &saved, sizeof(saved));       // :713  失败回传
(void)::syscall(SYS_exit_group, 127);                              // :714
::syscall(SYS_fcntl, error_fd, F_DUPFD_CLOEXEC, 10L));             // :726  error fd 搬到 >=10
(void)::syscall(SYS_exit_group, 127);                              // :728
::syscall(SYS_fcntl, sources[index], F_DUPFD_CLOEXEC, 10L));       // :743  源 fd 搬家
::syscall(SYS_dup2, temporary[index], index) < 0) { ... }          // :753  落到 0/1/2
if (::syscall(SYS_dup3, error_fd, 3, O_CLOEXEC) < 0) { ... }       // :759
(void)::syscall(SYS_fcntl, 3, F_SETFD, FD_CLOEXEC);                // :764  降级：dup2 + fcntl
if (::syscall(SYS_close_range, 4u, ~0u, 0u) < 0) { ... }           // :769  批量关 fd
(void)::syscall(SYS_close, fd);                                    // :771 / :816 / :819
const int fd = static_cast<int>(::syscall(                         // :1005
    SYS_openat, AT_FDCWD, "/dev/null", flags | O_CLOEXEC, 0));     // :1006
```

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:1049`（注释）
+ `:1085 PROC_THREAD_ATTRIBUTE_HANDLE_LIST`（**只把列出的句柄继承给子进程**，
其余一律不继承——这是 `close_range` 的语义等价物）↔
**CPython 3.8.2** `Modules/posixmodule.c:8447 os_open_impl`（`_wopen` 的 `_O_NOINHERIT`）、
`:12498 os_set_blocking_impl`（`SetFileInformationByHandle`/`ioctlsocket`）。

**等价性**：`近似等价`为主：

1. **`F_DUPFD_CLOEXEC`/`dup2`/`dup3` 全部退化为「句柄可继承性」问题**：Windows 的
   `CreateProcessW(bInheritHandles=TRUE)` 会把**所有** `HANDLE_FLAG_INHERIT` 的句柄
   塞给子进程，没有「fd 编号」概念，也没有 `dup2` 的「就地覆盖 0/1/2」。
   必须用 `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` + `STARTUPINFOEX` 白名单（libuv `:1085`）。
2. **`close_range(4, ~0u)` 无对应**（769 判**不可能**）：Windows 没有「按编号范围关句柄」，
   只能靠句柄白名单从源头限制；`NtClose` 遍历句柄表既慢又危险。
3. **`/dev/null` → `NUL`**（1005/1006）：`CreateFileW(L"NUL", ...)`，语义等价；
   但 `O_CLOEXEC` 要换成 `SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0)`。
4. **`_O_NOINHERIT` 只影响 CRT fd，不影响 Win32 句柄**——两套继承标志必须同时设，
   漏一个就是「子进程意外持有父进程的管道写端，永远读不到 EOF」（这是 Windows 上
   最经典的 spawn 死锁）。

**迁移方案**：
1. 子进程 fd 重排（726/743/753/759/764）在 Windows 侧**整段删除**：改成
   「构造 `HANDLE` 数组 → `STARTUPINFOEX.lpAttributeList` 白名单 → `CreateProcessW`」；
2. `dup2` 的调用方（父进程侧 `Process::stdin_fd` 等）改为直接暴露 `HANDLE` 的包装，
   或保留 CRT fd 但用 `_open_osfhandle` + `_O_NOINHERIT` 双重设置；
3. `close_range`：不实现，`Spawn` 用白名单保证「不多传」；若调用方显式要
   `close_extra_fds`，Windows 侧返回 `kUnsupported` 并说明原因；
4. `/dev/null`：`CreateFileW(L"NUL", GENERIC_READ|GENERIC_WRITE, FILE_SHARE_READ|FILE_SHARE_WRITE, ...)`；
5. 验收：`CreateProcessW` 后子进程 `GetHandleInformation` 只能看到 3 个标准流 +
   白名单内的句柄（用 `NtQuerySystemInformation` 或 Process Explorer 核对）。

### 1.6 WT wait/kill/pidfd（1275, 1276, 1280, 1287, 1289, 1311, 1321, 1323, 1352, 1369, 1379, 1438, 1776, 1789：14 点）

**原代码**

```cpp
#ifdef SYS_pidfd_open                                            // :1275
    pidfd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0)); // :1276
    const pid_t result = ::waitpid(pid, &status, WNOHANG);       // :1280
    if (WIFEXITED(status)) { ... }                               // :1287
    exit.exit_code = WEXITSTATUS(status);                        // :1289
    return MakeErrnoError(code, errno, "waitpid");               // :1311
    struct pollfd descriptor {};                                 // :1321
    descriptor.events = POLLIN;                                  // :1323
    if (::kill(pid, signal) == 0) { ... }                        // :1352
Result<ProcessInfo> RealBackend::Query(pid_t pid) { ... }        // :1369
bool RealBackend::Alive(pid_t pid) { ... }                       // :1379
(void)backend->Kill(pid, SIGKILL);                               // :1438
auto killed = m_impl->KillImpl(SIGTERM);                         // :1776
auto killed = m_impl->backend->Kill(m_impl->pid, SIGKILL);       // :1789
```

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:1445 uv_process_kill`
（`TerminateProcess`；`SIGTERM` 先试 `GenerateConsoleCtrlEvent`）↔
**CPython 3.8.2** `Modules/posixmodule.c:7831 os_waitpid_impl`
（Windows 分支用 `_cwait`，并把状态 `<< 8` 伪装成 POSIX 的 `WIFEXITED` 布局）。

**等价性**：`近似等价`为主，两处**不可能**：

| 行 | 原语 | 判定 | 说明 |
|---|---|---|---|
| 1275/1276 | `pidfd_open` + `poll(pidfd)` | **不可能** | Windows 无 pidfd。等价物是 `RegisterWaitForSingleObject` 或 Job Object 完成端口；`WaitForSingleObject(hProcess, timeout)` 已覆盖「等进程退出」 |
| 1280/1287/1289 | `waitpid(WNOHANG)` + `WIFEXITED`/`WEXITSTATUS` | 近似 | `GetExitCodeProcess` + `STILL_ACTIVE`；没有「被信号杀 vs 正常退出」的区分（`TerminateProcess` 的退出码由调用方给） |
| 1311 | `waitpid` errno | 近似 | `GetLastError` → 自定义 `ProcErrorCode`，`ECHILD` 无对应 |
| 1321/1323 | `struct pollfd` + `POLLIN` | 近似 | `WaitForSingleObject(handle, ms)`；或者重叠 IO 的完成端口 |
| 1352 | `kill(pid, sig)` | 近似 | 见 §1.3 的信号映射表 |
| 1369 | `Query` 读 `/proc/<pid>/stat` | 近似 | `OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)` + `GetProcessTimes`；RSS 需 `GetProcessMemoryInfo` |
| 1379 | `Alive`（`kill(pid, 0)`） | 近似 | `WaitForSingleObject(h, 0) == WAIT_TIMEOUT`；注意 pid 复用 |
| 1438/1776/1789 | 宽限期后 `SIGKILL` | 近似 | `TerminateProcess(h, 1)`；`SIGTERM` 先 `CTRL_BREAK` 再宽限 |

**迁移方案**：
1. `WaitFor` 改为：`OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION)` →
   `WaitForSingleObject(handle, timeout_ms)` → `GetExitCodeProcess`；
   `pidfd` 那 3 行（1275/1276/1280 的 `poll`）**整体删除**；
2. 超时语义：`timeout=0` 表示「非阻塞轮询」→ `WaitForSingleObject(h, 0)`；
   `timeout=-1` 表示无限 → `INFINITE`（与 libuv 一致）；
3. `Kill` 先试 `GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pgid)`（要求
   `CREATE_NEW_PROCESS_GROUP`），失败再 `TerminateProcess`；
4. `Query` 不要读 `/proc`：`GetProcessTimes`（创建/退出时间、内核/用户态 CPU）+
   `GetProcessMemoryInfo`（RSS/峰值）+ `GetPriorityClass`；
5. 验收：`Process::Wait(0)` 在子进程已退出时返回退出码、未退出时返回 `kTimeout`；
   `Kill(SIGTERM)` 对控制台子进程能让它跑清理逻辑（不是立即死）。

### 1.7 PR procfs（342, 350, 362, 370, 400, 402, 411, 510, 525, 530, 535, 542, 546, 548, 1960, 1962, 2364, 2368：18 点）

**原代码**

```cpp
const long value = ::sysconf(_SC_PAGESIZE);                        // :342
const long value = ::sysconf(_SC_CLK_TCK);                         // :350
const int fd = static_cast<int>(::syscall(SYS_openat, AT_FDCWD, "/proc/stat", // :362
const ssize_t count = detail::RawRead(fd, buffer, sizeof(buffer)); // :370
bool ReadProcStat(pid_t pid, ProcessInfo* info) { ... }            // :400
std::snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);      // :402
const ssize_t count = detail::RawRead(fd, buffer, sizeof(buffer)); // :411
info->ppid = static_cast<pid_t>(ppid);                             // :510
info->started_at = std::chrono::system_clock::from_time_t(boot + seconds); // :525
DIR* directory = ::opendir(path.c_str());                          // :530
while (struct dirent* entry = ::readdir(directory)) { ... }        // :535
::closedir(directory);                                             // :542
std::size_t CountFdsOf(pid_t pid) { ... }                          // :546
std::snprintf(path, sizeof(path), "/proc/%d/fd", (int)pid);        // :548
std::snprintf(path, sizeof(path), "/proc/%d/oom_score_adj", ...);  // :1960
const int fd = static_cast<int>(::syscall(SYS_openat, AT_FDCWD, path, ...)); // :1962
return CountDirectoryEntries("/proc/self/fd");                     // :2364
struct sigaction action {};                                        // :2368
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:283 GlobalMemoryStatusEx`
（`uv_get_free_memory`/`uv_get_total_memory` 的实现）、`:529 uv_cpu_info`
（`GetSystemTimes` + `NtQuerySystemInformation`）↔
**CPython 3.8.2** `Modules/posixmodule.c:2612 os_stat_impl`（`GetFileAttributesExW`
读 `st_size`/`st_mtime`，不读 `/proc`）↔
**libevent 2.1.8** `event_iocp.c:106 CreateIoCompletionPort`（进程退出通知的异步化参考）。

**等价性**：`近似等价`为主，一处**不可能**：

| 行 | 原语 | 判定 | 补偿 |
|---|---|---|---|
| 342 `_SC_PAGESIZE` | 页大小 | 近似 | `GetSystemInfo().dwPageSize`（`sysconf` 也有，但需 `<unistd.h>`） |
| 350 `_SC_CLK_TCK` | 时钟滴答 | 近似 | Windows 无 CLK_TCK 概念；`GetProcessTimes` 直接给 100ns 单位 |
| 362/370 `/proc/stat` | 全局 CPU 时间 | 近似 | `GetSystemTimes`（idle/kernel/user），**必须两次采样**（09 §3） |
| 400/402/411 `/proc/<pid>/stat` | 进程 CPU/RSS/状态 | 近似 | `GetProcessTimes` + `GetProcessMemoryInfo` + `GetExitCodeProcess`（09 §1） |
| 510 ppid | 父进程 | 近似 | `NtQueryInformationProcess(ProcessBasicInformation)` 取 `InheritedFromUniqueProcessId`；无公开 API |
| 525 btime | 开机时间 | 近似 | `GetTickCount64` 反推；精度差（睡眠不进 tick） |
| 530/535/542 `/proc/<pid>/fd` 遍历 | fd 明细 | 近似（**数量**） | `GetProcessHandleCount` 只给数量；明细需 `NtQuerySystemInformation(SystemExtendedHandleInformation)`（09 §5） |
| 546/548 `CountFdsOf` | fd 计数 | 近似 | 同上 |
| 1960/1962 `oom_score_adj` | OOM 分数 | 近似 | Job Object `ProcessMemoryLimit`（只能设上限） |
| 2364 `/proc/self/fd` 计数 | 自身 fd 数 | 近似 | `GetProcessHandleCount(GetCurrentProcess(), &n)` |
| 2368 `sigaction(SIGPIPE)` | 忽略 SIGPIPE | **不可能** | Windows 无 SIGPIPE；写已关闭管道返回 `ERROR_BROKEN_PIPE` 而不是杀进程——**这段应直接删掉** |

> **口径（整文件 vs 单字段）**：本表对 `/proc/self/fd` 判**近似**，对象是**单字段**（句柄数）；
> 若要求**整文件全字段**（fd 号 → 目标路径/类型/权限），Windows 无等价枚举，应判**不可能**
> （`debug.md` §1.5 即按整文件口径判不可能）。两者口径不同，不矛盾。

> **已决策（见 [`Q04`](../../platform_diff_P0_questions/Q04-proc-fd.md)）**：**自身**句柄明细用 `GetFinalPathNameByHandleW`（Vista+）+ 进程内注册表（open/socket 时登记，带创建序号防 ABA）；**跨进程**句柄枚举**声明不支持**（`NtQuerySystemInformation` 未文档化，只进 `--diagnose` 可选后端）。
> 代码落地要求：`open_fds` 字段改名/改语义为 `handle_count`（或标 `unavailable`），API 文档写清「句柄 vs fd」口径差异；`CountFdsOf`/`CountDirectoryEntries("/proc/self/fd")` 在 Windows 给 `kUnsupported` + `reason`，**不填 0**；**不允许静默降级**。

**迁移方案**：
1. `os/procfs_win.cpp` 提供与 `ReadProcStat`/`CountFdsOf` 同签名的实现，
   内部改 `GetProcessTimes`/`GetProcessMemoryInfo`/`GetProcessHandleCount`；
2. `_SC_CLK_TCK` 的换算（`/proc/<pid>/stat` 的 utime/stime 单位）**整段作废**：
   `GetProcessTimes` 的 `FILETIME` 直接是 100ns，不需要 `sysconf`；
3. `IgnoreSigPipe()` 在 Windows 侧改为空函数（保留符号，避免调用点条件编译）；
4. `/proc/<pid>/fd` 的明细（09 §5 已论证不可能）不要尝试 `NtQuerySystemInformation`
   的未文档化结构——只保留「数量」，文档标注降级；
5. 验收：同一进程在 Linux/Windows 的 RSS 误差 < 5%（用固定分配量对比）。

> **判定：不可能等价（见 [`Q03`](../../platform_diff_P0_questions/Q03-loadavg.md)）**——Windows 无 load average（`uv_loadavg` 恒 0）；**已决策**：不追求 load average，`os/monitor` 的负载自适应输入改用 **CPU 使用率替代**（`GetSystemTimes` 差分，Windows 2000+，与 §1.7 的 `/proc/stat` 采集同源）。
> 代码落地要求（**当前未落地**：2026-11-11 核对全树无 `loadavg()`、无 `supports_loadavg`）：`loadavg()` 返回 `std::optional<std::array<double,3>>`，Windows 返回 `nullopt`、**绝不返回 0**（`uv_loadavg` 恒 0 是反例）；能力位 `supports_loadavg()==false`；负载曲线在 `nullopt` 时显示「不支持（Windows）」；**不允许静默降级**。

### 1.8 P0-2 死代码解剖（919–1113，195 行）——**已于 `e263bd3` 修复**

> 本节保留**解剖记录**（供回溯）：这 195 行曾位于 `RealBackend::Spawn` 函数体内、被 `#if _WIN32` 排除，**从未被编译**。`e263bd3` 已把它搬到 `src/os/proc_win.cpp`（394 行），并首次真机交叉编译（修了 6 类错误）。当前 HEAD **不存在** `proc.cpp:919–1113`。

**它写了什么**（逐段）：

| 行 | 内容 | 问题 |
|---|---|---|
| 919 | `#if defined(_WIN32)` | 嵌在 `Spawn` 函数体内（918 是函数头） |
| 920–967 | `namespace { int HandleToFd(...); std::wstring QuoteArg(...); std::wstring ToWide(...); }` | **函数体内定义 namespace，非法 C++** |
| 969–1112 | `Result<SpawnedProcess> RealBackend::Spawn(...)` 第二份定义 | 同一 TU 里 `Spawn` 有两个定义（Linux 版在 1115 之后）——若同时展开就是重定义 |
| 1035–1090 | `CreatePipe` × 3 + `CreateFileW(L"NUL")` | 逻辑正确，但没有 `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`，会泄漏句柄给子进程 |
| 1091–1102 | `STARTUPINFOW` + `CreateProcessW` | 没设 `CREATE_UNICODE_ENVIRONMENT` 之外的控制台标志；`si.hStdInput` 用 `child_in` 但没检查 `bInheritHandles` |
| 1103–1112 | 组装 `SpawnedProcess`，`out.pgid = out.pid`（**注释自认「Windows 无进程组」**） | `pgid` 语义是假的，`Kill(-pgid)` 的调用方会误杀 |

**结论**：这段**不能直接「移出去」就用**——它是一份**未完成的草稿**：
- 语法上：`namespace` 在函数体内，一旦展开即编译失败；
- 语义上：缺句柄白名单、缺 Job Object、缺 `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`；
- 结构上：与 Linux 版 `Spawn` 同签名，必须拆到独立 TU 才能避免重定义。

**移出后的必改项**（按 §0.4 的 4 步拆完后）：

1. `HandleToFd`/`QuoteArg`/`ToWide` 移到 `proc_win.cpp` 的**文件级**匿名 namespace（函数外）；
2. `CreatePipe` 造出的**子进程侧三个句柄**（`child_in`/`child_out`/`child_err`）在
   `CreateProcessW` 返回后**父进程必须立刻 `CloseHandle`**，否则管道永远不 EOF
   （当前 1113 行前只关了 `pi.hProcess`/`pi.hThread`）；
3. 补 `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`（照 libuv `src/win/process.c:1085`）；
4. `out.pgid = out.pid` 改成一个**显式的 Job Object id**，或保留 `pid` 但在头文件注释
   「Windows 下 pgid 无意义，`Kill(-pgid)` 会返回 `kUnsupported`」；
5. 补 `ProcessOptions` 里 `rlimits`/`uid`/`gid`/`nice` 的 `kUnsupported` 分支
   （死代码 981–993 已经写了，直接搬）。

> **这一节是本文档与 `06-process.md` 的唯一重叠区**：06 章讲「fork 为什么不可能」，
> 本节讲「这段死代码为什么不能算数、怎么拆」。两者不重复。

---

## 2. `src/os/file.cpp`（30 点）

### 2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **FH** 头与分支 | 12, 69, 70, 71, 72, 73 | 6 | 平台分支 + POSIX 头 | 不需迁移 ×6 |
| **FO** open/truncate/stat | 84, 89, 91, 175, 234, 280, 285, 358, 363, 370, 374 | 11 | `openat`/`ftruncate`/`fstat`/`fcntl` | 近似 ×11 |
| **FR** 读写与定位 | 382, 409, 419, 443, 470, 487, 532, 554, 573 | 9 | `read`/`write`/`pread`/`pwrite`/`lseek`/`fstat` | 等价 ×1、近似 ×8 |
| **FV** 向量 IO 与 sendfile | 607, 707, 732, 971 | 4 | `readv`/`writev`/`sendfile` | 近似 ×4 |
| **合计** | — | **30** | — | 1 / 23 / 0 / 6 |

### 2.2 FH 头与分支（12, 69, 70, 71, 72, 73：6 点）

**原代码**

```cpp
#if defined(_WIN32)          // :12  ← 空 TU
#else                        // :20（未计入，属结构行）
#include <fcntl.h>           // :69
#include <sys/stat.h>        // :70
#include <sys/syscall.h>     // :71
#include <sys/uio.h>         // :72
#include <unistd.h>          // :73
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`（Windows 文件 IO 的唯一入口，
`:612 CreateFileW`）↔ **CPython 3.8.2** `Modules/posixmodule.c:8447 os_open_impl`
（Windows 分支用 `_wopen`，CRT 层，**不碰 Win32 句柄**——这正说明两套 IO 栈不能混用）。

**等价性**：`不需迁移`。5 个 POSIX 头 + 1 条平台分支；`<sys/uio.h>` 的 `struct iovec`
在 Windows 无对应（`WSABUF` 只服务 socket），`<sys/syscall.h>` 的 `SYS_*` 编号更不存在。

**迁移方案**：`file_win.cpp` 只需 `<windows.h>` + `<io.h>` + `<fcntl.h>`（CRT 的 `_O_*`），
删掉 5 个 POSIX 头；`#if defined(_WIN32)` 按 §0.4 的拆文件方案处理。

### 2.3 FO open/truncate/stat（84, 89, 91, 175, 234, 280, 285, 358, 363, 370, 374：11 点）

**原代码**

```cpp
int RawOpen(const char* path, int flags, mode_t mode) noexcept {              // :84
    const long result = detail::Syscall4(SYS_openat, AT_FDCWD,                 // :89
        static_cast<long>(reinterpret_cast<intptr_t>(path)),
        flags | O_CLOEXEC | O_NONBLOCK, mode);                                 // :91
FileStatus File::Truncate(off_t size) noexcept { ... }                          // :175
FileStatus File::Open(const std::string& path, OpenFlag flags, mode_t mode, File* out) { // :234
    if (S_ISSOCK(info.st_mode)) { ... }                                        // :280
    if (!S_ISREG(info.st_mode)) { ... }                                        // :285
    if (S_ISSOCK(info.st_mode)) { ... }                                        // :358  （Create 里同款）
    if (!S_ISREG(info.st_mode)) { ... }                                        // :363
    const int fd_flags = ::fcntl(fd, F_GETFL);                                 // :370
    out->m_append = fd_flags >= 0 && (fd_flags & O_APPEND) != 0;               // :374
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`（`:612 CreateFileW`）↔
`src/win/fs.c:2375 fs__ftruncate`（`SetEndOfFile`）↔ `src/win/fs.c:2317 fs__fstat`
（`:2274 fs__fstat_handle` → `GetFileInformationByHandle`）↔
**CPython 3.8.2** `Modules/posixmodule.c:8447 os_open_impl`。

**等价性**：`近似等价`，四个必须补偿的差异：

1. **共享模式是语义分歧的根源**（03 §1.1）：Linux `open` 默认不排斥任何人；
   `CreateFileW` 的 `dwShareMode` 必须显式给 `FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE`，
   否则第二个打开者直接 `ERROR_SHARING_VIOLATION`。本项目是「多进程读同一配置/日志」的形态，
   **必须给全共享位**。
2. **`O_CLOEXEC` 不存在**：`CreateFileW` 的句柄默认不可继承（`SECURITY_ATTRIBUTES=nullptr`），
   所以 91 行的 `O_CLOEXEC` **不需要翻译**；但 `_open_osfhandle` 转 CRT fd 时要补 `_O_NOINHERIT`。
3. **`O_NONBLOCK` 无通用对应**：普通文件本来就「不会阻塞在 open」，94 行注释的理由
   （FIFO 会卡）在 Windows 对应「命名管道」——`CreateFileW` 对管道用 `PIPE_NOWAIT`
   或 `FILE_FLAG_OVERLAPPED`，**不能**给普通文件加 `FILE_FLAG_OVERLAPPED`（会改变
   所有后续 `ReadFile` 的完成语义）。所以 91 行改为「按 `FILE_TYPE_PIPE` 分支」。
4. **`S_ISSOCK`/`S_ISREG` 白名单**（280/285/358/363）：Windows 的 `st_mode` 是人造的，
   `_S_IFSOCK` 永不出现；应改 `GetFileType(h) == FILE_TYPE_DISK` + `FILE_ATTRIBUTE_DIRECTORY`
   （libuv `fs__stat_handle` 就是这么判的）。`O_APPEND`（370/374）在 Windows 不是
   「文件状态位」而是「打开时的访问权」：`CreateFileW` 传 `FILE_APPEND_DATA` 才是 append，
   **无法在打开后探测**——必须在 `Open` 时把 `m_append` 记下来，`fcntl(F_GETFL)` 整段删掉。

**迁移方案**：
1. `RawOpen` 改 `CreateFileW(pathw, access, FILE_SHARE_READ|WRITE|DELETE, sa,
   OPEN_EXISTING/OPEN_ALWAYS/CREATE_ALWAYS/TRUNCATE_EXISTING, attrs, nullptr)`；
2. `OpenFlag` → `dwDesiredAccess`/`dwCreationDisposition` 的映射表（03 §1.3 有完整表，
   本文不重复），**禁止静默把不支持的 `O_*` 置 0**；
3. `Truncate` 改 `SetFilePointerEx(h, size, ..., FILE_BEGIN)` + `SetEndOfFile(h)`；
4. `S_ISSOCK`/`S_ISREG` 改 `GetFileType` + `GetFileInformationByHandle().dwFileAttributes`；
5. `m_append` 改为 `Open` 时由 `OpenFlag` 决定，删掉 `fcntl(F_GETFL)`；
6. 验收：两个进程同时 `Open` 同一文件都成功；`Truncate(0)` 后 `Size()==0`；
   append 句柄上 `WriteAt` 必须返回 `EINVAL`（与 Linux 的 `pwrite` 保护一致）。

### 2.4 FR 读写与定位（382, 409, 419, 443, 470, 487, 532, 554, 573：9 点）

**原代码**

```cpp
ssize_t File::Read(void* buffer, std::size_t length) noexcept { ... }         // :382
ssize_t File::ReadAt(void* buffer, std::size_t length, off_t offset) noexcept { // :409
#ifdef SYS_pread64                                                             // :419
    const long result = detail::Syscall4(SYS_pread64, m_fd, ...);
ssize_t File::Write(const void* buffer, std::size_t length) noexcept { ... }  // :443
ssize_t File::WriteAt(const void* buffer, std::size_t length, off_t offset) noexcept { // :470
#ifdef SYS_pwrite64                                                            // :487
off_t File::Seek(off_t offset, int whence) noexcept { ... }                   // :532
bool File::Stat(struct ::stat* out) const noexcept { ... }                    // :554
off_t File::Size() const noexcept { ... }                                     // :573
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:849 fs__read`（`:906 ReadFile`）、
`:1059 fs__write`（`:1111 WriteFile`）——两者都用 `OVERLAPPED.Offset` 表达
「带偏移的一次读写」，**不移动文件指针**，这就是 `pread`/`pwrite` 的等价物（03 §2.2）↔
**CPython 3.8.2** `Modules/posixmodule.c` 的 `os_read`/`os_write`（CRT `_read`/`_write`，
不支持原子偏移——**反面教材**）。

**等价性**：

| 行 | 原语 | 判定 | 说明 |
|---|---|---|---|
| 382/443 | `read`/`write` | 近似 | `ReadFile`/`WriteFile`；`EINTR` 重试消失，但 `ERROR_OPERATION_ABORTED` 要重试 |
| 409/419/470/487 | `pread64`/`pwrite64` | 近似 | `ReadFile(h, buf, n, &done, &ov)` + `ov.Offset`；**必须用 OVERLAPPED，不能用 `SetFilePointerEx`+`ReadFile`**（两步之间别的线程会插进来，03 §2.1） |
| 532 | `lseek` | **等价** | `SetFilePointerEx(h, offset, &new_pos, whence)`；`SEEK_SET/CUR/END` 一一对应 |
| 554 | `fstat` | 近似 | `GetFileInformationByHandle`（`st_size`/`st_mtime`/`nFileIndex`）；`st_ino` 用 `nFileIndexHigh/Low` 合成 |
| 573 | `Size()` | 近似 | `GetFileSizeEx` 或复用 `Stat`；注意 `st_size==0` 的 procfs 语义在 Windows 不存在 |

**迁移方案**：
1. `File` 内部存 `HANDLE`（不是 CRT fd），`Read`/`Write` 用同步 `ReadFile`/`WriteFile`；
2. `ReadAt`/`WriteAt` 用 `OVERLAPPED{Offset=offset, OffsetHigh=offset>>32}`，
   **不改变** 文件指针（这正是 `pread` 的契约）；
3. `Seek` 改 `SetFilePointerEx`；`Tell` 用 `SetFilePointerEx(h, 0, &pos, FILE_CURRENT)`；
4. `EINTR` 循环整段删除；改为「`ERROR_OPERATION_ABORTED` 且未取消 → 重试」；
5. 验收：两个线程同时对同一句柄 `ReadAt(offset)` 不互相影响文件指针；
   `WriteAt` 在 append 句柄上返回 `EINVAL`（保留 487 行下方的保护逻辑）。

### 2.5 FV 向量 IO 与 sendfile（607, 707, 732, 971：4 点）

**原代码**

```cpp
std::size_t IovTotalBytes(const struct iovec* iov, int iovcnt) noexcept { ... } // :607
ssize_t File::Readv(const struct iovec* iov, int iovcnt) noexcept { ... }       // :707
ssize_t File::Writev(const struct iovec* iov, int iovcnt) noexcept { ... }      // :732
#ifdef SYS_sendfile                                                             // :971
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:2488 fs__sendfile`
（Windows 用 `TransmitFile`，只对 socket 目标有效）↔ `src/win/fs.c:849 fs__read`/`:1059 fs__write`
（libuv 的 `uv_fs_read/write` 在 Windows 上**逐段循环**，没有 scatter-gather）↔
**CPython 3.8.2** `Modules/posixmodule.c` 无 `readv/writev` 的 Windows 实现（`os.readv`
在 Windows 抛 `NotImplementedError`——源码里 `#ifdef HAVE_READV`）。

**等价性**：`近似等价`。`WSABUF` 的 scatter-gather 只对 socket 有效，
文件句柄没有「一次提交多个缓冲区」的 API：
- `ReadFileScatter` 要求「每段页对齐 + 句柄带 `FILE_FLAG_OVERLAPPED` + 段数 ≤ 32」，
  实际不可用于任意 `iovec`；
- 所以 `Readv`/`Writev` 在 Windows 上**只能逐段循环**（libuv 同款），
  代价是「部分读/部分写」的边界要在循环里自己维护（本项目 707/732 已经是这个逻辑，
  只需把底层调用换掉）。
- `sendfile` → `TransmitFile`：**只支持 socket 目标**，不支持「文件→文件」；
  文件→文件应改 `CopyFileEx` 或「读+写」循环。

**迁移方案**：
1. `IovTotalBytes`/`AdvanceIov`/`MergeAdjacentIov` 是**纯计算**，跨平台保留；
2. `Readv`/`Writev` 底层改「逐段 `ReadFile`/`WriteFile`」，保留现有的部分读写与
   `EINTR` 收敛逻辑（把 `EINTR` 换成 `ERROR_OPERATION_ABORTED`）；
3. `sendfile` 分支（971）在 Windows 侧改 `TransmitFile`（socket）或
   `CopyFileEx`（文件），并在 `CopyTo` 的文档里注明「Windows 无零拷贝文件→文件」；
4. 验收：`Writev` 3 段共 1MiB，在 4KiB 边界被打断时仍能续写（模拟部分写）。

---

## 3. `src/os/raw_io.cpp`（22 点）

### 3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **RH** 结构与头 | 12, 20, 33, 34, 35, 36 | 6 | 平台分支 + POSIX 头 | 不需迁移 ×6 |
| **RR** 裸 syscall 封装 | 40, 44, 48, 52, 56, 62, 66, 70, 74, 86, 97, 102, 114, 121, 132, 143 | 16 | `syscall(SYS_*)` 封装 16 个函数 | 近似 ×12、不可能 ×4 |
| **合计** | — | **22** | — | 0 / 12 / 4 / 6 |

### 3.2 RH 结构与头（12, 20, 33, 34, 35, 36：6 点）

**原代码**

```cpp
#if defined(_WIN32)          // :12  ← 空 TU
#else                        // :20
#include <fcntl.h>           // :33
#include <sys/socket.h>      // :34
#include <sys/syscall.h>     // :35
#include <unistd.h>          // :36
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:849 fs__read`（Windows 侧根本没有
「裸 syscall 层」这个概念——libuv 从 `src/win/*.c` 直接调 Win32）↔
**CPython 3.8.2** `Modules/posixmodule.c` 的 `_Py_BEGIN_SUPPRESS_IPH` 段
（连 CPython 都要在 Windows 上绕开「syscall」概念）。

**等价性**：`不需迁移`（头 + 分支）。`<sys/syscall.h>` 的 `SYS_read` 等编号在 Windows
不存在，`<sys/socket.h>` 的 `struct pollfd` 也不存在。

**迁移方案**：`raw_io_win.cpp` 只保留「与平台无关的封装签名」，实现直接落
`ReadFile`/`WriteFile`/`CloseHandle`/`WaitForSingleObject`；POSIX 头全部删掉。

### 3.3 RR 裸 syscall 封装（40, 44, 48, 52, 56, 62, 66, 70, 74, 86, 97, 102, 114, 121, 132, 143：16 点）

**原代码**（16 个函数，全部是 `::syscall(SYS_*)` 的薄封装）

```cpp
ssize_t RawRead(int fd, void* buffer, std::size_t count) noexcept {            // :40
    return static_cast<ssize_t>(::syscall(SYS_read, fd, buffer, count));       // :41
}
ssize_t RawWrite(...)   { return ::syscall(SYS_write, ...); }                  // :44
int RawClose(int fd)    { return ::syscall(SYS_close, fd); }                   // :48
int RawPoll(struct pollfd*, nfds_t, int) { return ::syscall(SYS_poll, ...); }  // :52
int RawPpoll(...)       { return ::syscall(SYS_ppoll, ...); }                  // :56
int RawFcntl(...)       { return ::syscall(SYS_fcntl, ...); }                  // :62
int RawDup(int fd)      { return ::syscall(SYS_dup, fd); }                     // :66
int RawDup2(...)        { return ::syscall(SYS_dup2, ...); }                   // :70
int RawDup3(...)        { return ::syscall(SYS_dup3, ...); }                   // :74
int RawPipe2(...)       { return ::syscall(SYS_pipe2, ...); }                  // :86
int RawSocketPair(...)  { return ::syscall(SYS_socketpair, ...); }             // :97
int RawCloseRange(...)  { return ::syscall(SYS_close_range, ...); }            // :102
int RawNanosleep(...)   { return ::syscall(SYS_nanosleep, ...); }              // :114
bool SetNonBlocking(int fd) { ... RawFcntl(fd, F_SETFL, ...); }                // :121
bool SetBlocking(int fd)    { ... RawFcntl(fd, F_SETFL, ...); }                // :132
bool SetCloseOnExec(int fd, bool) { ... RawFcntl(fd, F_SETFD, ...); }          // :143
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:849 fs__read`（`:906 ReadFile`）、
`:1059 fs__write`（`:1111 WriteFile`）、`src/win/core.c:464 GetQueuedCompletionStatusEx`、
`src/win/tcp.c:1627 uv_socketpair`（`WSAJoinLeaf`/loopback TCP 模拟）、
`src/win/pipe.c:141 uv_pipe_init`（`:596 CreateNamedPipeW`）↔
**CPython 3.8.2** `Modules/posixmodule.c:9367 os_pipe_impl`（`_pipe`）、
`:12498 os_set_blocking_impl`（`ioctlsocket(FIONBIO)` / `SetFileInformationByHandle`）。

**等价性**：**近似 12 / 不可能 4**，逐点：

| 行 | 封装 | 判定 | Windows 做法 |
|---|---|---|---|
| 40/44 | `RawRead`/`RawWrite` | 近似 | `ReadFile`/`WriteFile`；无 `EINTR` |
| 48 | `RawClose` | 近似 | `CloseHandle`；CRT fd 走 `_close` |
| 52/56 | `RawPoll`/`RawPpoll` | **不可能** | 无 `poll`；IOCP 完成模型或 `WaitForMultipleObjects`（≤64 个） |
| 62 | `RawFcntl` | 近似 | `SetFileInformationByHandle`/`_setmode`；`F_GETFL` 无对应 |
| 66/70 | `RawDup`/`RawDup2` | 近似 | `DuplicateHandle`（可指定目标进程，比 `dup2` 强） |
| 74 | `RawDup3` | **不可能** | 无 `dup3`；`DuplicateHandle` + 手动设 `HANDLE_FLAG_INHERIT` |
| 86 | `RawPipe2` | 近似 | `CreatePipe` + `SetHandleInformation` |
| 97 | `RawSocketPair` | 近似 | `uv_socketpair` 的 loopback TCP 方案（无 `AF_UNIX` 时） |
| 102 | `RawCloseRange` | **不可能** | 无「按编号关句柄」；靠白名单 |
| 114 | `RawNanosleep` | 近似 | `Sleep(ms)`（精度 15.6ms）或 `CreateWaitableTimerEx`（1ms） |
| 121/132 | `SetNonBlocking`/`SetBlocking` | 近似 | socket：`ioctlsocket(FIONBIO)`；管道：`PIPE_NOWAIT` |
| 143 | `SetCloseOnExec` | 近似 | `SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0)` |

**迁移方案**：
1. 这 16 个函数是**整个 os 模块的 syscall 底座**，迁移顺序必须是「先换底座，再换上层」：
   按上表逐函数实现 `raw_io_win.cpp`，保持签名不变（`int fd` 改为 `intptr_t handle` 太重，
   建议把 `fd` 定义为 `using NativeFd = intptr_t` 并对齐）；
2. `RawPoll`/`RawPpoll` 不要假装实现：Windows 侧删除，调用方（`channel.cpp`/`proc.cpp`
   的 `WaitFor`）改 `WaitForSingleObject`/IOCP；
3. `RawCloseRange`/`RawDup3` 显式 `return -1; errno = ENOSYS;`，让上层走降级路径；
4. `RawNanosleep` 用 `CreateWaitableTimerEx(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, ...)`
   实现 1ms 精度（`Sleep` 的 15.6ms 会破坏 `Run` 的超时语义）；
5. 验收：同一组单测（`tests/os/test_raw_io.cpp`）在 Windows 上只跳过 `poll`/`ppoll`/
   `close_range`/`dup3` 四组。

---

## 4. `src/os/dir.cpp`（17 点）

### 4.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **DH** 头与分支 | 12, 56, 57, 58, 59 | 5 | 平台分支 + POSIX 头 | 不需迁移 ×5 |
| **DD** 目录遍历 | 144, 154, 190, 327, 334 | 5 | `opendir`/`readdir`/`closedir` | 近似 ×5 |
| **DM** 元数据与删除 | 213, 252, 303, 316, 489 | 5 | `mkdir`/`lstat`/`unlink` | 近似 ×5 |
| **DT** 时间戳 | 448, 464 | 2 | `utimensat` | 近似 ×2 |
| **合计** | — | **17** | — | 0 / 12 / 0 / 5 |

### 4.2 DH 头与分支（12, 56, 57, 58, 59：5 点）

**原代码**

```cpp
#if defined(_WIN32)          // :12
#include <dirent.h>          // :56
#include <fcntl.h>           // :57
#include <sys/syscall.h>     // :58
#include <unistd.h>          // :59
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1425 fs__scandir`
（`:1665 FindFirstFileW`、`:1717 FindNextFileW`、`:1768 FindClose`）↔
**CPython 3.8.2** `Modules/posixmodule.c:13349 os_scandir_impl`
（Windows 分支用 `FindFirstFileW`，`DirEntry` 缓存属性避免二次 stat）。

**等价性**：`不需迁移`。`<dirent.h>` 在 Windows 不存在；`DIR*`/`struct dirent` 全部由
`HANDLE`（`FindFirstFileW` 的返回值）+ `WIN32_FIND_DATAW` 取代。

**迁移方案**：删 4 个头，`dir_win.cpp` 用 `<windows.h>`；`DIR*` 换成
`struct FindState { HANDLE h; WIN32_FIND_DATAW data; bool first; }`。

### 4.3 DD 目录遍历（144, 154, 190, 327, 334：5 点）

**原代码**

```cpp
DIR* dir = ::opendir(path.c_str());                                   // :144
struct ::dirent* entry = ::readdir(dir);                              // :154
::closedir(dir);                                                      // :190
DIR* dir = ::opendir(path.c_str());                                   // :327（RemoveAll 里的遍历）
struct ::dirent* entry = ::readdir(dir);                              // :334
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1425 fs__scandir`（`FindFirstFileW`/`FindNextFileW`）
↔ **CPython 3.8.2** `Modules/posixmodule.c:13349 os_scandir_impl`。

**等价性**：`近似等价`，三个必须补偿的差异：

1. **`d_type` 不存在**：`WIN32_FIND_DATAW.dwFileAttributes` 给的是
   `FILE_ATTRIBUTE_DIRECTORY`/`FILE_ATTRIBUTE_REPARSE_POINT`/普通文件，
   没有 `DT_LNK` vs `DT_REG` 的区分——符号链接要看 `dwReserved0 == IO_REPARSE_TAG_SYMLINK`
   （或 `GetFileAttributesExW` + `FILE_ATTRIBUTE_REPARSE_POINT`）。本项目 154 行下方
   对 `DT_UNKNOWN` 的处理（不自动 lstat）在 Windows 上**无意义**：属性总是有的。
2. **`.`/`..` 不由 API 返回**：`FindFirstFileW` 会返回 `.` 和 `..`（当 pattern 是 `dir\*` 时），
   必须像 159 行那样显式跳过——**不能假设「Windows 不返回它们」**。
3. **`errno` 语义**：`readdir` 的「读完 vs 出错」靠 `errno` 区分；Windows 靠
   `GetLastError() == ERROR_NO_MORE_FILES`，其它错误码要映射。

**迁移方案**：
1. `ReadDir` 改 `FindFirstFileW(pathw + L"\\*")` 循环 `FindNextFileW`；
2. `d_type` → `dwFileAttributes` 映射表：`FILE_ATTRIBUTE_DIRECTORY`→`is_dir`，
   `FILE_ATTRIBUTE_REPARSE_POINT`→`is_symlink`，其余→`is_regular`；
3. 跳过 `.`/`..` 的逻辑保留（Windows 也返回）；
4. `RemoveAll` 的递归遍历（327/334）改 `FindFirstFileW` + `RemoveDirectoryW`；
5. 验收：含符号链接、隐藏文件、长路径（>260，需 `\\?\` 前缀）的目录树遍历结果
   与 Linux 一致。

### 4.4 DM 元数据与删除（213, 252, 303, 316, 489：5 点）

**原代码**

```cpp
FileStatus MkdirAll(const std::string& path, mode_t mode, std::string* error) { // :213
    if (!S_ISDIR(info.st_mode)) { ... }                                        // :252
    if (::lstat(path.c_str(), &info) != 0) { ... }                             // :303
    if (::unlink(path.c_str()) != 0) { ... }                                   // :316
    : ::lstat(path.c_str(), out);                                              // :489
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1288 fs__mkdir`（`CreateDirectoryW`）、
`:1283 fs__unlink`（`DeleteFileW`）、`:2311 fs__lstat`（`fs__stat_impl` + `do_lstat`）、
`:1811 fs__stat_handle`（`GetFileInformationByHandle`）↔
**CPython 3.8.2** `Modules/posixmodule.c:2612 os_stat_impl`。

**等价性**：`近似等价`：

| 行 | 原语 | 差异 |
|---|---|---|
| 213 | `MkdirAll` | `CreateDirectoryW` 逐级创建；`mode` 无效（ACL 默认继承父目录），要 `SetNamedSecurityInfoW` 才能控权 |
| 252 | `S_ISDIR` | `GetFileAttributesW & FILE_ATTRIBUTE_DIRECTORY` |
| 303/489 | `lstat` | `GetFileAttributesExW` 不跟随 reparse point；`st_ino` 需 `GetFileInformationByHandle` |
| 316 | `unlink` | `DeleteFileW` **只删文件**；目录要 `RemoveDirectoryW`（Linux `unlink` 对目录返回 `EISDIR`，行为反而更严格） |

**迁移方案**：
1. `MkdirAll` 用 `CreateDirectoryW`，`ERROR_ALREADY_EXISTS` 视为成功（与 `EEXIST`+`S_ISDIR` 同义）；
2. `lstat`/`stat` 统一走 `GetFileAttributesExW`（快）+ `GetFileInformationByHandle`（要 `st_ino` 时）；
3. `unlink` 按 `FILE_ATTRIBUTE_DIRECTORY` 分派 `DeleteFileW`/`RemoveDirectoryW`；
4. 验收：`MkdirAll("a/b/c")` 三层都建成；对已存在目录再调不报错；删除只读文件
   先清 `FILE_ATTRIBUTE_READONLY`。

### 4.5 DT 时间戳（448, 464：2 点）

**原代码**

```cpp
FileStatus SetTimes(const std::string& path, const struct timespec& atime,   // :448
                    const struct timespec& mtime, std::string* error) {
    struct timespec times[2];                                                 // :457（未计入）
    ::syscall(SYS_utimensat, AT_FDCWD, path.c_str(), times, 0);              // :464
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:2742 fs__utime`
（`:2656 fs__utime_handle` → `SetFileTime`；另有 `FileBasicInfo` 路径 `:650`）↔
**CPython 3.8.2** `Modules/posixmodule.c` 的 `os_utime_impl`（Windows 用 `SetFileTime`）。

**等价性**：`近似等价`。`timespec`（秒+纳秒）→ `FILETIME`（1601 起、100ns）：
- 精度从 1ns 降到 100ns（实际 NTFS 是 100ns，FAT 是 2s）；
- `UTIME_NOW`/`UTIME_OMIT` 无对应：`SetFileTime` 传 `NULL` 表示「不改」，
  但传 `-1` 表示「现在」要自己算 `GetSystemTimeAsFileTime`；
- 目录也能设时间（`FILE_FLAG_BACKUP_SEMANTICS` 打开）。

**迁移方案**：
1. `SetTimes` 内部把 `timespec` → `FILETIME`（`*(10000000) + 116444736000000000`），
   再用 `CreateFileW(FILE_WRITE_ATTRIBUTES, FILE_FLAG_BACKUP_SEMANTICS)` + `SetFileTime`；
2. `UTIME_OMIT` → 传 `nullptr`；`UTIME_NOW` → `GetSystemTimeAsFileTime`；
3. 验收：设置 atime/mtime 后 `stat` 读回误差 ≤ 100ns（NTFS）。

---

## 5. `src/os/shm.cpp`（14 点）

### 5.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **SH** 头与分支 | 12, 33, 35, 36, 37 | 5 | 平台分支 + POSIX 头 | 不需迁移 ×5 |
| **SC** 创建与映射 | 116, 121, 128, 180 | 4 | `shm_open`/`ftruncate`/`mmap` | 近似 ×4 |
| **SO** 打开与映射 | 157, 179, 202 | 3 | `shm_open`/`mmap`/`shm_unlink` | 近似 ×3 |
| **SX** 扩缩与释放 | 218, 232 | 2 | `ftruncate`/`munmap` | 近似 ×2 |
| **合计** | — | **14** | — | 0 / 9 / 0 / 5 |

### 5.2 SH 头与分支（12, 33, 35, 36, 37：5 点）

**原代码**

```cpp
#if defined(_WIN32)      // :12
#include <fcntl.h>       // :33
#include <sys/mman.h>    // :35
#include <sys/stat.h>    // :36
#include <unistd.h>      // :37
```

**开源库等价实现**：**SQLite 3.8.2** `src/os_win.c:3706 winShmMap`
（`CreateFileMappingW`/`MapViewOfFile`，WAL 的共享内存就是用它）↔
**boost 1.83** `libs/interprocess/include/boost/interprocess/windows_shared_memory.hpp`
（RAII 封装，`CreateFileMappingW` 在 `libs/interprocess/include/boost/interprocess/detail/win32_api.hpp:815`）。

**等价性**：`不需迁移`（头 + 分支）。`<sys/mman.h>` 的 `PROT_*`/`MAP_*`
在 Windows 换成 `PAGE_*`/`FILE_MAP_*` 常量。

**迁移方案**：`shm_win.cpp` 用 `<windows.h>`；常量为 `PROT_READ|PROT_WRITE`→`PAGE_READWRITE`、
`MAP_SHARED`→`FILE_MAP_ALL_ACCESS`。四步骨架（与 §5.3 的 `ShmCreate` 同一套，先做名字规范化）：

```cpp
// step1: 名字规范化——POSIX 的 "/go2cpp_shm_xxx" 不能直接当内核对象名
std::wstring NormalizeShmName(const std::string& posix_name) {
    std::string s = posix_name;
    while (!s.empty() && s.front() == '/') s.erase(s.begin());   // 去掉前导 '/'
    if (s.empty()) return L"";                                    // 空名 -> 调用方报 EINVAL
    return L"Local\\" + Utf8ToWide(s);                            // Local\ = 仅本会话可见
}

// step2: 创建命名映射对象——大小一次给定，等价 shm_open + ftruncate 两步合一
HANDLE h = ::CreateFileMappingW(
    INVALID_HANDLE_VALUE,                 // pagefile 后备，等价 tmpfs 匿名对象
    /*lpAttributes=*/nullptr,             // POSIX 0600 要控权时改传带 DACL 的 SECURITY_ATTRIBUTES
    PAGE_READWRITE,                       // 等价 PROT_READ | PROT_WRITE
    0, static_cast<DWORD>(size),          // size 低 32 位；>4GiB 时高位放上一参数
    L"Local\\go2cpp_shm_worker_0");       // 必须是规范化名字；含 '/' 直接 ERROR_INVALID_NAME
if (h == nullptr) return StatusFromLastError();   // ERROR_ALREADY_EXISTS 时转打开路径

// step3: 映射视图——等价 mmap(nullptr, size, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0)
void* p = ::MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, size);
if (p == nullptr) { ::CloseHandle(h); return StatusFromLastError(); }

// step4: 释放——UnmapViewOfFile 等价 munmap，CloseHandle 等价 close
::UnmapViewOfFile(p);
::CloseHandle(h);   // 最后一个句柄关闭时命名对象销毁（≈ shm_unlink 的最终效果）
```

**双进程验收**（必须两个进程；单进程自测会漏掉命名空间与名字规范化错误）：
1. 进程 A `ShmCreate("/go2cpp_shm_audit", 4096)` 写入 `0x5A` 后 `Sleep(2000)` 不退出；
2. 进程 B `ShmOpen("/go2cpp_shm_audit")` 读到 `0x5A` 且 `get_size() == 4096`；
3. 反例：名字不调 `NormalizeShmName`（仍带 `/`）→ A 侧 `ERROR_INVALID_NAME`(123)，
   B 拿不到对象——证明「去 `/` 加 `Local\`」这步不能省；
4. 反例：A 建在 `Local\`、B 用 `Global\` 打开 → `ERROR_FILE_NOT_FOUND`，
   证明两端命名空间前缀必须一致。

### 5.3 SC 创建与映射（116, 121, 128, 180：4 点）

**原代码**

```cpp
const int fd = ::shm_open(name.c_str(), O_CREAT | O_EXCL | O_RDWR, mode);   // :116
if (::ftruncate(fd, static_cast<off_t>(size)) != 0) { ... }                 // :121
void* mapped = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0); // :128
MAP_SHARED, fd, 0);                                                         // :180
```

**开源库等价实现**：**SQLite 3.8.2** `src/os_win.c:3706 winShmMap`
（`CreateFileMappingW(INVALID_HANDLE_VALUE, ..., PAGE_READWRITE, 0, sz, name)` +
`MapViewOfFile`）↔ **boost 1.83** `libs/interprocess/include/boost/interprocess/windows_shared_memory.hpp`
（`:76 create_only` / `:82 open_or_create` / `:87 open_only` 三种构造，正好对应
`O_CREAT|O_EXCL` / `O_CREAT` / 只读打开）。

**等价性**：`近似等价`，三个关键差异：

1. **`shm_open` + `ftruncate` 两步在 Windows 合成一步**：`CreateFileMappingW` 的
   `dwMaximumSizeHigh/Low` 就是大小，**不需要**先 `ftruncate`；121 行整段作废。
2. **命名空间不同**：POSIX 名字是 `/go2cpp_shm_xxx`（前导 `/`），Windows 内核对象名
   不能含 `/`，必须去掉前导斜杠并加 `Local\`（会话内）或 `Global\`（跨会话）前缀。
   **这是最容易踩的坑**：不改名会直接 `ERROR_INVALID_NAME`。
3. **`mode` 无效**：`CreateFileMappingW` 的安全描述符参数（`LPSECURITY_ATTRIBUTES`）
   才控权；POSIX 的 `0600` 要翻译成 DACL，否则默认继承创建者令牌。

**迁移方案**：
1. `ShmCreate` 改 `CreateFileMappingW(INVALID_HANDLE_VALUE, sa, PAGE_READWRITE,
   0, size, L"Local\\go2cpp_shm_...")`；
2. 名字规范化函数 `NormalizeShmName(const std::string&)`：去前导 `/`、加 `Local\` 前缀、
   UTF-8→UTF-16；
3. `mode` → `SECURITY_ATTRIBUTES`（默认 `nullptr` 即可，显式 `0600` 时构造 DACL）；
4. 验收：两个进程用同一名字映射同一块内存，互见写入；名字含 `/` 时给出明确错误。

### 5.4 SO 打开与映射（157, 179, 202：3 点）

**原代码**

```cpp
const int fd = ::shm_open(name.c_str(), writable ? O_RDWR : O_RDONLY, 0);   // :157
void* mapped = ::mmap(nullptr, size, writable ? (PROT_READ | PROT_WRITE) : PROT_READ, // :179
                     MAP_SHARED, fd, 0);                                    // :180
if (::shm_unlink(name.c_str()) != 0) { ... }                                // :202
```

**开源库等价实现**：**SQLite 3.8.2** `src/os_win.c:3706 winShmMap`
（`OpenFileMappingW` 打开已存在对象）↔ **boost 1.83**
`libs/interprocess/include/boost/interprocess/windows_shared_memory.hpp:87 open_only` 构造。

**等价性**：`近似等价`：
- `shm_open(O_RDWR)` → `OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name)`；
- `mmap(PROT_READ)` → `MapViewOfFile(FILE_MAP_READ, ...)`；
- **`shm_unlink` 无对应**（202 行是最大的语义差）：POSIX 的 `shm_unlink` 是
  「摘掉名字，已有映射继续有效，最后一个关闭者释放」；Windows 的命名对象
  **生命周期 = 最后一个句柄关闭**，没有「先摘名、后释放」的中间态。
  最接近的是 `FILE_FLAG_DELETE_ON_CLOSE`（但它是「最后一个句柄关闭时删除文件」，
  且要求 `DELETE` 访问权）。

**迁移方案**：
1. `ShmOpen` 改 `OpenFileMappingW`；
2. `shm_unlink` 在 Windows 侧改为「记一个 `pending_delete` 标志 + 最后一个
   `SharedMemory` 析构时 `CloseHandle`」，**不要**假装能立即摘名；
3. 文档标注：Windows 下 `shm_unlink` 后新打开者仍可能拿到对象（取决于句柄计数），
   调用方必须用「名字 + 版本号」避免半旧数据；
4. 验收：`unlink` 后旧映射仍可读写；所有句柄关闭后对象消失（用
   `OpenFileMappingW` 验证 `ERROR_FILE_NOT_FOUND`）。

> **已决策（见 [`Q05`](../../platform_diff_P0_questions/Q05-proc-maps.md)）**：内存映射的**区间归属**（`/proc/self/maps` 语义）只用 `EnumProcessModulesEx`（Vista+）+ `GetMappedFileNameW`（XP+）覆盖**模块与文件映射**；`MEM_PRIVATE` 匿名区**只标 `MEM_PRIVATE`**，不猜「堆/栈/JIT」用途。
> 代码落地要求：`VirtualQueryEx` 过滤条件用 `State != MEM_FREE`（只收 `MEM_COMMIT` 会漏 arena 的 `PROT_NONE` 预留）；能力位 `supports_maps_attribution()` 对匿名区返回 false；**不允许静默降级**。

### 5.5 SX 扩缩与释放（218, 232：2 点）

**原代码**

```cpp
if (::ftruncate(m_fd, static_cast<off_t>(new_size)) != 0) { ... }   // :218
(void)::munmap(m_data, m_size);                                     // :232
```

**开源库等价实现**：**SQLite 3.8.2** `src/os_win.c:3706 winShmMap`
（`winShmUnmap` 释放视图；扩容走「重新 `CreateFileMappingW`」）↔
**boost 1.83** `libs/interprocess/include/boost/interprocess/windows_shared_memory.hpp:144 get_size`
（**boost 也没有 `truncate`**：大小在构造时由 `size` 固定，类只提供 `get_size()`——
这正说明「Windows 共享内存不能原地扩」是平台约束，不是某个库的遗漏）。

**等价性**：`近似等价`：
- `ftruncate` 扩容：`CreateFileMappingW` 一旦创建，**大小不可变**；必须
  `UnmapViewOfFile` → `CloseHandle` → 重新 `CreateFileMappingW`（更大）→ 重新 `MapViewOfFile`。
  这会让**已有映射的其它进程看到旧大小**——所以本项目的 `Resize` 契约要改成
  「只允许在无其它映射者时扩容」。
- `munmap` → `UnmapViewOfFile(m_data)`，一对一等价。

**迁移方案**：
1. `Resize`：Windows 侧先 `UnmapViewOfFile` + `CloseHandle`，再以新大小重建；
   若 `size` 变小则截断内容（与 `ftruncate` 同义）；
2. `~SharedMemory` 调 `UnmapViewOfFile`（232 行），句柄另关；
3. 验收：单进程 `Resize(1MiB → 2MiB)` 后旧数据保留；有第二个映射者时
   `Resize` 返回 `kUnsupported`。

---

## 6. `src/os/monitor/manager.cpp`（13 点）

### 6.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **MH** 头与分支 | 12, 24, 25, 607 | 4 | 平台分支 + POSIX 头 | 不需迁移 ×4 |
| **MP** 采集字段与 JSON | 202, 382, 428, 430, 431, 432, 433, 434, 435 | 9 | `futex`/`syscall` 字段名 | 不需迁移 ×9 |
| **合计** | — | **13** | — | 0 / 0 / 0 / 13 |

### 6.2 MH 头与分支（12, 24, 25, 607：4 点）

**原代码**

```cpp
#if defined(_WIN32)          // :12
#include <netinet/in.h>      // :24
#include <sys/socket.h>      // :25
...
#endif  // defined(_WIN32)   // :607
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:1400 uv_os_gethostname`
（`GetComputerNameExW`）+ `src/win/tcp.c`（socket 层）——Windows 的 socket 头是
`<winsock2.h>`/`<ws2tcpip.h>`，`<netinet/in.h>`/`<sys/socket.h>` 不存在。

**等价性**：`不需迁移`——这 4 点是条件编译指令与头文件，管理器本身只做
「拉取快照 → 序列化 JSON」，没有 socket 系统调用（`<netinet/in.h>` 只是
`in_addr` 的间接依赖，实际用的是 `go2cpp::network` 的封装）。

**迁移方案**：`monitor/manager.cpp` **可以完全平台中立**：删掉两个 POSIX 头，
把 `#if defined(_WIN32)` 整段去掉（它只是空 TU 保护）；`<netinet/in.h>` 唯一
需要的 `in_addr` 已由 `go2cpp/network/address.hpp` 抽象。

### 6.3 MP 采集字段与 JSON（202, 382, 428, 430, 431, 432, 433, 434, 435：9 点）

**原代码**

```cpp
summary.futex = snapshot.futex;              // :202
body.Key("syscall");                          // :382
body.Key("futex");                            // :428
Put(body, "active", summary.futex.active);    // :430
Put(body, "wait_count", summary.futex.wait_count);      // :431
Put(body, "wake_count", summary.futex.wake_count);      // :432
Put(body, "wait_wake_ratio", summary.futex.wait_wake_ratio); // :433
Put(body, "wait_p50_us", summary.futex.wait_p50_us);    // :434
Put(body, "wait_p99_us", summary.futex.wait_p99_us);    // :435
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:529 uv_cpu_info`（CPU 维度）、
`:866 uv_getrusage`（进程维度）、`:283 GlobalMemoryStatusEx`（内存维度）——
但它们产出的是**数值**，不是 JSON 键名；这 9 行的「futex/syscall」是
**监控维度名**，与平台无关。

**等价性**：`不需迁移`。这 9 点是 `INVENTORY` 按词频把 `futex`/`syscall` 命中的
**JSON 字段名与结构体成员**：它们在 Windows 上照样输出「futex 监控不可用」的
JSON（`active=false` + `reason`），字段名不需要改名——改了反而破坏 Grafana 面板兼容。

**迁移方案**：**不改**。唯一建议：在 `manager.cpp` 的文档注释里写明
「`futex`/`syscall` 是**逻辑维度名**，不是 Linux 系统调用；Windows 上两者都走
`Status::kUnsupported` + `reason`」，避免后续读者误以为漏迁。

---

## 7. `src/os/monitor/aggregator.cpp`（12 点）

### 7.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **AH** 头与分支 | 12, 24, 25, 582 | 4 | 平台分支 + POSIX 头 | 不需迁移 ×4 |
| **AU** uname/hostname | 59, 68, 69 | 3 | `gethostname`/`uname`/`utsname` | 近似 ×3 |
| **AM** 监控器组装 | 116, 122, 165, 202, 260 | 5 | 监控器类名/字段 | 不需迁移 ×5 |
| **合计** | — | **12** | — | 0 / 3 / 0 / 9 |

### 7.2 AH 头与分支（12, 24, 25, 582：4 点）

**原代码**

```cpp
#if defined(_WIN32)          // :12
#include <sys/utsname.h>     // :24
#include <unistd.h>          // :25
#endif  // defined(_WIN32)   // :582
```

**开源库等价实现**：**CPython 3.8.2** `Modules/posixmodule.c:4586 os_uname_impl`
（Windows 分支用 `GetVersionExW`/`RtlGetVersion` 组装 `uname` 结构）↔
**libuv 1.53.0** `src/win/util.c:1400 uv_os_gethostname`。

**等价性**：`不需迁移`（头 + 分支）。

**迁移方案**：删两个头；`utsname` 的字段由 §7.3 的替代实现填充。

### 7.3 AU uname/hostname（59, 68, 69：3 点）

**原代码**

```cpp
if (::gethostname(buffer, sizeof(buffer) - 1) != 0) { ... }   // :59
struct utsname uts {};                                         // :68
if (::uname(&uts) == 0) { ... }                                // :69
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:1400 uv_os_gethostname`
（`GetComputerNameExW(ComputerNameDnsHostname, ...)`）↔
**CPython 3.8.2** `Modules/posixmodule.c:4586 os_uname_impl`
（Windows 分支：`sysname="Windows"`、`release` 用 `RtlGetVersion`、
`machine` 用 `GetNativeSystemInfo`）。

**等价性**：`近似等价`：
- `gethostname` → `GetComputerNameExW`（返回 UTF-16，要转 UTF-8；长度语义是字符数）；
- `uname` → `RtlGetVersion`（`GetVersionEx` 在 Win8.1+ 会**撒谎**，09 §12）+
  `GetNativeSystemInfo`（`wProcessorArchitecture` 判 x64/ARM64）；
- `utsname.nodename` 在 Windows 等价于 `gethostname`；`domainname` 无对应（`GetComputerNameExW`
  的 `ComputerNameDnsDomain` 可替代）。

**迁移方案**：
1. `Hostname()` 改 `GetComputerNameExW` + `WideCharToMultiByte`；
2. `Uname()` 用 `RtlGetVersion`（动态加载 `ntdll.dll`，避免 `<winternl.h>` 的版本差异）
   + `GetNativeSystemInfo`；
3. 验收：`uname -m` 在 x64 上返回 `x86_64`、ARM64 上返回 `aarch64`（与 Linux 命名对齐）。

### 7.4 AM 监控器组装（116, 122, 165, 203, 260：5 点）

**原代码**

```cpp
syscall = std::make_unique<SyscallMonitor>();     // :116
futex = std::make_unique<FutexMonitor>();         // :122
return futex ? futex->UpdateOnce(partial) : Status::kUnsupported; // :165
latest.futex = result.partial.futex;              // :203
if (syscall) {                                    // :260
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:529 uv_cpu_info` 等
（对应「监控器」这一层的数值来源）——但这 5 行是**纯 C++ 对象组装**，
`SyscallMonitor`/`FutexMonitor` 是类名，不是系统调用。

**等价性**：`不需迁移`（`INVENTORY` 词频命中的类名/成员名）。
Windows 上这两个监控器的实现（`futex_monitor.cpp`/`syscall_monitor.cpp`）走
`GO2CPP_HAVE_EBPF=0` 分支，返回 `kUnsupported` + `reason`——组装层不需要改。

**迁移方案**：不改；确认 `GO2CPP_HAVE_EBPF` 在 Windows 构建里恒为 0（CMake 里
`if(WIN32) set(GO2CPP_HAVE_EBPF 0)`），这样 `SyscallMonitor`/`FutexMonitor`
自动落到「不可用」分支，不会去 `dlopen`/`bpf()`。

---

## 8. `src/os/mq.cpp`（9 点）

### 8.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **MH2** 头与分支 | 12, 37, 39, 40 | 4 | 平台分支 + POSIX 头 | 不需迁移 ×4 |
| **MO** 打开与删除 | 185, 194, 251 | 3 | `mq_open`/`mq_unlink` | 近似 ×3 |
| **MT** 收发 | 313, 359 | 2 | `mq_send`/`mq_timedreceive` | 近似 ×2 |
| **合计** | — | **9** | — | 0 / 5 / 0 / 4 |

### 8.2 MH2 头与分支（12, 37, 39, 40：4 点）

**原代码**

```cpp
#if defined(_WIN32)      // :12
#include <fcntl.h>       // :37
#include <mqueue.h>      // :39
#include <unistd.h>      // :40
```

**开源库等价实现**：**boost 1.83** `libs/interprocess/include/boost/interprocess/ipc/message_queue.hpp`
（POSIX `mq_*` 的跨平台封装，Windows 后端用「文件映射 + 命名信号量」模拟）↔
**CPython 3.8.2** 无 `mq_*`（`Modules/posixmodule.c` 里没有 `mq_open`——
Windows 上 Python 的 `multiprocessing.Queue` 走管道，不走 POSIX mqueue）。

**等价性**：`不需迁移`（头 + 分支）。`<mqueue.h>` 在 Windows 不存在。

**迁移方案**：`mq_win.cpp` 用 `<windows.h>`；消息队列后端改 boost 的
`message_queue`（见 §8.3）。

### 8.3 MO 打开与删除（185, 194, 251：3 点）

**原代码**

```cpp
const int fd = ::mq_open(name.c_str(), O_CREAT | O_EXCL | O_RDWR, mode, &attributes); // :185
(void)::mq_unlink(name.c_str());                                                     // :194
if (::mq_unlink(name.c_str()) != 0) { ... }                                          // :251
```

**开源库等价实现**：**boost 1.83** `libs/interprocess/include/boost/interprocess/ipc/message_queue.hpp`
（`:86 message_queue_t(create_only_t, ...)` / `:97 open_or_create_t` / `:106 open_only_t`
三种构造，对应 `O_CREAT|O_EXCL` / `O_CREAT` / 只读打开；`:219 static bool remove(name)`
对应 `mq_unlink`）↔ **SQLite 3.8.2** `src/os_win.c:3706 winShmMap`（底层同样是
`CreateFileMappingW` + 命名信号量，可作实现参考）。

**等价性**：`近似等价`，三个差异：

1. **命名规则**：POSIX 队列名必须以 `/` 开头且不含其它 `/`；boost 在 Windows 上
   用 `Local\`/`Global\` 前缀 + 名字哈希，调用方**必须**统一走
   `MqName()` 规范化函数（同 §5.3 的 shm 命名）。
2. **`O_EXCL` 语义**：boost 的 `create_only` 在已存在时抛
   `interprocess_exception`；POSIX 返回 `EEXIST`——要把异常转成 `errno`。
3. **`mq_unlink` 无「摘名」中间态**：与 `shm_unlink` 同样的问题（§5.4），
   最后一个句柄关闭才真正释放；POSIX 允许「unlink 后旧句柄继续用」，
   Windows 上名字消失后**新打开者拿不到**，旧句柄仍可用——语义刚好相反，
   必须写进 API 契约。

**迁移方案**：
1. `MessageQueue` 内部换成 `boost::interprocess::message_queue`（或自己用
   `CreateFileMappingW` + `CreateSemaphoreW` 实现，避免引 boost 依赖）；
2. 名字规范化函数 `NormalizeMqName()`；
3. `Remove()` 语义改为「尽力删除 + 记录 pending」，并在文档标注与 POSIX 的差异；
4. 验收：跨进程 1000 条消息不丢、不乱序；`Remove` 后旧句柄仍能收完剩余消息。

### 8.4 MT 收发（313, 359：2 点）

**原代码**

```cpp
result = ::mq_send(m_fd, reinterpret_cast<const char*>(payload.data), ...);   // :313
const ssize_t count = ::mq_timedreceive(                                      // :359
    m_fd, ..., &priority, &deadline);
```

**开源库等价实现**：**boost 1.83** `libs/interprocess/include/boost/interprocess/ipc/message_queue.hpp`
的 `send`（`:159`，带 `priority` 形参）/ `receive`（`:182`）/ `timed_receive`（`:199`，
Windows 后端用 `CreateSemaphoreW` 计数 + 共享内存环形缓冲）↔
**CPython 3.8.2** 无对应（`multiprocessing.Queue` 用 pipe + 锁，语义不同）。

**等价性**：`近似等价`：
- `mq_send` 的**优先级**（`unsigned priority`）在 boost 的 Windows 后端**不支持**
  （boost 文档明确：Windows 上 priority 被忽略）——本项目的 `MqChannel` 若依赖
  优先级排序，必须改成「多队列」或「消息头带优先级 + 应用层排序」；
- `mq_timedreceive` 的 `timespec` 是**绝对时间**（`CLOCK_REALTIME`），
  boost 的 `timed_receive` 用 `boost::posix_time::ptime`（也是绝对），但 Windows
  后端实际是 `WaitForSingleObject(ms)` 的相对超时——**必须自己算剩余时间**，
  否则每次重试都会重置超时（这正是本项目 66/82 行 `CLOCK_REALTIME` 的用途）。

**迁移方案**：
1. `Send`/`Receive` 改 boost 的 `send`/`receive`/`timed_receive`；
2. 优先级：`MessageQueueOptions.priority` 在 Windows 侧返回 `kUnsupported`，
   或改用「每个优先级一条队列」；
3. 超时：把 359 行的 `AbsoluteFromNow(timeout)` 换成「`deadline - now` 的毫秒数」，
   循环里重算（`Remaining()` 已有，87–95 行）；
4. 验收：`Receive(timeout=100ms)` 在空队列上恰好在 100ms 返回 `kTimeout`（误差 < 20ms）。

---

## 9. `src/os/channel.cpp`（9 点）

### 9.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **CH** 头与分支 | 12, 38, 39, 40 | 4 | 平台分支 + POSIX 头 | 不需迁移 ×4 |
| **CP** 管道与套接字 | 753, 754, 833 | 3 | `pipe2`/`socketpair` | 近似 ×3 |
| **CR** poll/read | 571, 573 | 2 | `struct pollfd`/`POLLIN` | 不可能 ×2 |
| **合计** | — | **9** | — | 0 / 3 / 2 / 4 |

### 9.2 CH 头与分支（12, 38, 39, 40：4 点）

**原代码**

```cpp
#if defined(_WIN32)      // :12
#include <fcntl.h>       // :38
#include <sys/socket.h>  // :39
#include <unistd.h>      // :40
```

**开源库等价实现**：**libuv 1.53.0** `src/win/pipe.c:141 uv_pipe_init`
（`:596 CreateNamedPipeW`）+ `src/win/tcp.c:1627 uv_socketpair`。

**等价性**：`不需迁移`（头 + 分支）。

**迁移方案**：`channel_win.cpp` 用 `<windows.h>` + `<winsock2.h>`。

### 9.3 CP 管道与套接字（753, 754, 833：3 点）

**原代码**

```cpp
if (detail::RawPipe2(fds, close_on_exec ? O_CLOEXEC : 0) != 0) { ... }   // :753
return MakeErrnoError(ProcErrorCode::kIoFailed, errno, "pipe2");          // :754
return MakeErrnoError(ProcErrorCode::kIoFailed, errno, "socketpair");     // :833
```

**开源库等价实现**：**libuv 1.53.0** `src/win/pipe.c:141 uv_pipe_init`
（匿名管道用 `CreatePipe`，命名管道用 `CreateNamedPipeW`）↔
`src/win/tcp.c:1627 uv_socketpair`（**Windows 无 `AF_UNIX` 时用 loopback TCP 模拟**，
libuv 的实现是 `socket(AF_INET, SOCK_STREAM)` + `bind(127.0.0.1:0)` + `connect` +
`accept` 四步）↔ **CPython 3.8.2** `Modules/posixmodule.c:9367 os_pipe_impl`（`_pipe`）。

**等价性**：`近似等价`：
- `pipe2(O_CLOEXEC)` → `CreatePipe` + **两端都** `SetHandleInformation(HANDLE_FLAG_INHERIT, 0)`
  （754 行的 `errno` 在 Windows 要换 `GetLastError`）；
- `socketpair(AF_UNIX, SOCK_STREAM)` → libuv 的 loopback TCP 方案；
  差异：**没有 `AF_UNIX` 的路径语义**（没有「socket 文件」），且 fd 是
  `SOCKET` 不是 `HANDLE`（`ReadFile` 不能用，必须 `recv`/`send`）；
- `socketpair` 的 `SOCK_SEQPACKET` 无对应（loopback TCP 是字节流）。

**迁移方案**：
1. `RawPipe2`（§3.3 已列）改 `CreatePipe` + 两端清继承位；
2. `FdChannel` 的 `socketpair` 后端改用 libuv 的 loopback TCP 方案，
   或**改成命名管道**（单机 IPC 更贴切、无端口占用）；
3. 文档标注：Windows 下 `ChannelKind::kSocketPair` 是「模拟」，不是内核 `AF_UNIX`；
4. 验收：`socketpair` 两端互发 1MiB 不乱序；一端关闭后另一端 `Read` 返回 `kClosed`
   （不是永久阻塞）。

### 9.4 CR poll/read（571, 573：2 点）

**原代码**

```cpp
struct pollfd descriptor {};      // :571
descriptor.events = POLLIN;       // :573
```

**开源库等价实现**：**libuv 1.53.0** `src/win/core.c:464 GetQueuedCompletionStatusEx`
（IOCP 完成模型，**没有 pollfd**）↔ **libevent 2.1.8** `event_iocp.c:77 GetQueuedCompletionStatus`
（同样是完成模型）↔ **CPython 3.8.2** `Modules/selectmodule.c` 的 Windows 分支
（`select()` 只支持 socket，`poll()` 根本不存在）。

**等价性**：`不可能等价`。`poll`/`pollfd` 是「就绪通知」模型，Windows 的
IOCP 是「完成通知」模型；`WaitForMultipleObjects` 最多 64 个句柄且不支持
「任意 fd」。本项目的 `FdChannel::Pull` 用 `poll(POLLIN)` 等「可读」，
Windows 上必须改成「提交一次 `ReadFile` 重叠 IO，等完成包」——**这是模型转换，
不是 API 替换**（`network.md` 的 io_backend 分析会展开）。

**迁移方案**：
1. `FdChannel::Pull` 的 Windows 实现：把 fd 包成 `HANDLE`，用
   `ReadFile` + `OVERLAPPED` 提交，`GetOverlappedResult(..., TRUE)` 等完成；
2. `POLLOUT`（635/637 行，本文未计入）同理改「提交 `WriteFile` 等完成」；
3. 若坚持同步语义：`WaitForSingleObject(h, timeout_ms)` 只对**管道/控制台**有效，
   对 socket 要用 `select()`（仅 socket）；
4. 验收：`Pull(timeout=50ms)` 在无数据时 50ms 返回 `kTimeout`，有数据时立即返回。

---

## 10. `src/os/io_capability.cpp`（9 点）

### 10.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **IH** 头与分支 | 12, 34, 35, 36, 37 | 5 | 平台分支 + POSIX 头 | 不需迁移 ×5 |
| **IF** fstat 与类型 | 78, 83 | 2 | `fstat`/`S_IFMT` | 近似 ×2 |
| **IC** fcntl 标志 | 152, 165 | 2 | `fcntl(F_GETFL/F_SETFL)` | 近似 ×2 |
| **合计** | — | **9** | — | 0 / 4 / 0 / 5 |

### 10.2 IH 头与分支（12, 34, 35, 36, 37：5 点）

**原代码**

```cpp
#if defined(_WIN32)      // :12
#include <fcntl.h>       // :34
#include <sys/stat.h>    // :35
#include <sys/syscall.h> // :36
#include <unistd.h>      // :37
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1811 fs__stat_handle`
（`GetFileType` + `GetFileInformationByHandle` 判「文件/管道/字符设备」）↔
**CPython 3.8.2** `Modules/posixmodule.c:2612 os_stat_impl`。

**等价性**：`不需迁移`（头 + 分支）。

**迁移方案**：`io_capability_win.cpp` 用 `<windows.h>`。

### 10.3 IF fstat 与类型（78, 83：2 点）

**原代码**

```cpp
if (::fstat(fd, &info) != 0) { ... }                    // :78
const mode_t type = info.st_mode & S_IFMT;             // :83
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1811 fs__stat_handle`
（`GetFileType(handle)` 返回 `FILE_TYPE_DISK/PIPE/CHAR/UNKNOWN`，正好对应
`S_IFREG/S_IFIFO/S_IFCHR`）↔ **CPython 3.8.2** `Modules/posixmodule.c:2612 os_stat_impl`。

**等价性**：`近似等价`：`fstat` → `GetFileType` + `GetFileInformationByHandle`；
`S_IFMT` 的 4 类（REG/DIR/CHR/FIFO/SOCK）在 Windows 只有
`FILE_TYPE_DISK/PIPE/CHAR/UNKNOWN` 四档，**没有 `S_IFSOCK`**（socket 是 `SOCKET`
不是 `HANDLE`，`GetFileType` 对它无效）。本项目的 `kAnonReason`
（eventfd/timerfd/signalfd）在 Windows 上不存在——这三类对象本来就没有。

**迁移方案**：
1. `ClassifyFd` 改 `GetFileType`（`FILE_TYPE_DISK` 再看 `FILE_ATTRIBUTE_DIRECTORY`）；
2. `eventfd`/`timerfd`/`signalfd` 的 anon inode 分类**整段删除**（Windows 无此概念）；
3. 验收：普通文件→`kRegular`、管道→`kPipe`、控制台→`kCharDevice`、
   目录→`kDirectory`，socket 走单独分支（`SOCKET` 不是 fd）。

### 10.4 IC fcntl 标志（152, 165：2 点）

**原代码**

```cpp
const int flags = static_cast<int>(::syscall(SYS_fcntl, fd, F_GETFL, 0L));  // :152
if (::syscall(SYS_fcntl, fd, F_SETFL, static_cast<long>(next)) < 0) { ... } // :165
```

**开源库等价实现**：**CPython 3.8.2** `Modules/posixmodule.c:12498 os_set_blocking_impl`
（socket 用 `ioctlsocket(FIONBIO)`，管道用 `SetNamedPipeHandleState(PIPE_NOWAIT)`）↔
**libuv 1.53.0** `src/win/fs.c:444 fs__open`（`O_NONBLOCK` 在 Windows 无通用映射）。

**等价性**：`近似等价`：`F_GETFL/F_SETFL` 的 `O_NONBLOCK` 位在 Windows 是
**按对象类型分派**的：socket→`ioctlsocket(FIONBIO)`、管道→`PIPE_NOWAIT`、
文件→无意义（同步 IO 本来就不阻塞在 open 上）；`F_GETFL` 没有「读当前非阻塞位」
的 API，必须自己缓存（本项目 198 行 `m_was_blocking` 已经在做这件事）。

**迁移方案**：
1. `SetNonBlocking` 按 `GetFileType` 分派（socket/pipe/其它）；
2. `F_GETFL` 整段删除，改「打开时记录 + 成员变量」；
3. 验收：管道设非阻塞后 `Read` 无数据返回 `kWouldBlock`（不是阻塞）。

---

## 11. `src/os/supervisor.cpp`（7 点）

### 11.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **UH** 头与分支 | 12, 38, 40, 41, 42, 43 | 6 | 平台分支 + POSIX 头 | 不需迁移 ×6 |
| **UE** eventfd | 305 | 1 | `eventfd` | 近似 ×1 |
| **合计** | — | **7** | — | 0 / 1 / 0 / 6 |

### 11.2 UH 头与分支（12, 38, 40, 41, 42, 43：6 点）

**原代码**

```cpp
#if defined(_WIN32)          // :12
#include <fcntl.h>           // :38
#include <poll.h>            // :40
#include <signal.h>          // :41
#include <sys/eventfd.h>     // :42
#include <unistd.h>          // :43
```

**开源库等价实现**：**libevent 2.1.8** `event_iocp.c:106 CreateIoCompletionPort`
（Windows 的事件循环唤醒机制）+ **libuv 1.53.0** `src/win/async.c:71 uv__async_notify`
（`PostQueuedCompletionStatus` 把 IOCP 踢醒）。

**等价性**：`不需迁移`（头 + 分支）。`<sys/eventfd.h>` 在 Windows 不存在，
`<poll.h>` 的 `pollfd` 也不存在。

**迁移方案**：`supervisor_win.cpp` 用 `<windows.h>`。

### 11.3 UE eventfd（305：1 点）

**原代码**

```cpp
event_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);   // :305
```

（用途：`Supervisor` 的唤醒源——外部线程 `RequestStop` 时写 8 字节，
`WaitForEvents` 的 `poll` 立刻返回。）

**开源库等价实现**：**libuv 1.53.0** `src/win/async.c:71 uv__async_notify`
（`POST_COMPLETION_FOR_REQ` → `PostQueuedCompletionStatus`）↔
**libevent 2.1.8** `event_iocp.c:106 CreateIoCompletionPort`（关联 fd/socket，
用完成包代替「fd 可读」）。

**等价性**：`近似等价`：
- `eventfd` 是「一个可 poll 的计数器」，写 8 字节累加，读清零；
- Windows 的等价物是 **手动重置事件**（`CreateEventW(nullptr, FALSE, FALSE, nullptr)`）
  或 **IOCP 完成包**：事件对象只能 `WaitForSingleObject`，不能进 `poll` 集合；
  IOCP 完成包可以「排队」，与 `Supervisor::WaitForEvents` 的模型更贴。
- **计数语义丢失**：`eventfd` 的累加计数在事件对象上是「置位/复位」，
  连续两次 `RequestStop` 会合并成一次唤醒——对本项目安全（停止请求幂等），
  但要在注释里写明。

**迁移方案**：
1. `event_fd` 改 `HANDLE wake_event = CreateEventW(nullptr, FALSE, FALSE, nullptr)`；
2. `RequestStop` 改 `SetEvent(wake_event)`；
3. `WaitForEvents` 把 `poll` 换 `WaitForMultipleObjects`（事件 + 子进程句柄 + 管道句柄，
   上限 64；超过则分组或改 IOCP）；
4. 验收：`RequestStop` 后 `PollOnce` 在 10ms 内返回（不是等满 tick）。

---

## 12. `src/os/monitor/net_ebpf_monitor.cpp`（7 点）

### 12.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **NH** 头与分支 | 13, 16, 17, 19 | 4 | eBPF 分支 + POSIX 头 | 不需迁移 ×4 |
| **NS** `/sys/class/net` 遍历 | 47, 51, 57 | 3 | `opendir`/`readdir`/`closedir` | 近似 ×3 |
| **合计** | — | **7** | — | 0 / 3 / 0 / 4 |

### 12.2 NH 头与分支（13, 16, 17, 19：4 点）

**原代码**

```cpp
#if defined(GO2CPP_HAVE_EBPF)   // :13
#include <dirent.h>             // :16
#include <linux/if_link.h>      // :17
#include <unistd.h>             // :19
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:650 uv_interface_addresses`
（`:681 GetAdaptersAddresses`，Windows 的网卡枚举入口）↔
**CPython 3.8.2** `Modules/posixmodule.c` 无 `if_link`（eBPF 专属）。

**等价性**：`不需迁移`（头 + 分支）。`<linux/if_link.h>` 是 eBPF 程序用的
`struct ifla_*`，Windows 无对应；`GO2CPP_HAVE_EBPF` 在 Windows 恒 0。

**迁移方案**：整个 `net_ebpf_monitor.cpp` 在 Windows 构建里**不编译**（CMake 排除），
网卡维度改由 `monitor/net_monitor.cpp` 走 `GetAdaptersAddresses`。

### 12.3 NS `/sys/class/net` 遍历（47, 51, 57：3 点）

**原代码**

```cpp
DIR* dir = ::opendir("/sys/class/net");                  // :47
while (dirent* entry = ::readdir(dir)) { ... }           // :51
::closedir(dir);                                          // :57
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:650 uv_interface_addresses`
（`GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_PREFIX, ...)` 一次拿到
全部网卡名/MAC/IPv4/IPv6/MTU）↔ **CPython 3.8.2** `Modules/posixmodule.c` 无
`/sys/class/net` 等价（`psutil` 才封装了 `GetAdaptersAddresses`）。

**等价性**：`近似等价`：`/sys/class/net` 是「目录遍历 + 每项读属性」，
Windows 是「一次 API 调用返回数组」：
- 网卡名：`AdapterName`（GUID）vs `FriendlyName`（"以太网"）——**要哪个必须显式选**；
- 状态：`IfOperStatus`（`IfOperStatusUp`）对应 `/sys/class/net/<if>/operstate`；
- 流量计数：`GetIfEntry2`（`MIB_IF_ROW2`）对应 `/sys/class/net/<if>/statistics/*`；
- **没有 `/sys` 文件系统**，所以「按需读单个属性」变成「一次拉全量再筛」。

**迁移方案**：
1. `NetEbpfMonitor` 的网卡枚举在 Windows 侧改 `GetAdaptersAddresses` +
   `GetIfEntry2`；
2. eBPF 部分（连接跟踪/丢包）在 Windows 侧返回 `kUnsupported`（09 §13），
   不要用 ETW 假装等价；
3. 验收：网卡名列表与 `ipconfig` 一致；`operstate` 与「网线拔掉」同步。

> **已决策（见 [`Q09`](../../platform_diff_P0_questions/Q09-ebpf.md)）**：**保持拒绝**（eBPF/kprobe 在 Windows 无对应，不拿 ETW 硬凑等价）；统一能力位 `supports_kernel_probe()==false`，ETW 只作 **opt-in** 只读插件（`tcp_retransmit`/`fileio`，标注「采样式、非直方图」）。
> 代码落地要求：`syscall`/`futex`/`sched`/`net` 四个 monitor 在 Windows 一律返回 `Status::kUnsupported` + 可操作 `reason`（不是空字符串、不是空面板）；`QueryThreadCycleTime`（Vista+）只作 `DebugTooling` 的 CPU 采样，与 eBPF 指标**分开 API**；**不允许静默降级**。

---

## 13. `src/os/pty.cpp`（6 点）

### 13.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **PT** pty 原语 | 134, 138, 149, 182 | 4 | `posix_openpt`/`grantpt`/`unlockpt`/`ioctl` | 近似 ×3、不可能 ×1 |
| **PH** 头与分支 | 12, 39 | 2 | 平台分支 + `<termios.h>` | 不需迁移 ×2 |
| **合计** | — | **6** | — | 0 / 3 / 1 / 2 |

### 13.2 PT pty 原语（134, 138, 149, 182：4 点）

**原代码**

```cpp
const int master = ::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);          // :134
if (::grantpt(master) != 0 || ::unlockpt(master) != 0) { ... }            // :138
const int slave = ::open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);            // :149
if (::ioctl(m_master, TIOCSWINSZ, &size) != 0) { ... }                    // :182
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tty.c:205 uv_tty_init`
（`:172 CreateFileW(L"CONOUT$")`、`:190 CreateFileW(L"CONIN$")`）——**这是「控制台」，
不是「伪终端」**：libuv 1.53 **没有** PTY 实现（`uv_tty` 只包装当前进程的控制台
或命名管道）；Windows 的 PTY 是 **ConPTY**（Win10 1809+ 的 `CreatePseudoConsole`），
**libuv / CPython / boost 都没有封装它**。↔
**CPython 3.8.2** `Modules/posixmodule.c:6668 os_openpty_impl`
（整段在 `#if defined(HAVE_OPENPTY) || defined(HAVE__GETPTY) || defined(HAVE_DEV_PTMX)`
内，Windows 上这三个宏全未定义 → **函数根本不编译**，这是「不可能」的源码证据）。

**等价性**：`近似等价`（master/slave 对 + 窗口大小）+ `不可能等价`（`grantpt`）：

| 行 | 原语 | 判定 | Windows 对应 |
|---|---|---|---|
| 134 | `posix_openpt` | 近似 | `CreatePseudoConsole(COORD{cols,rows}, hInput, hOutput, 0, &hPC)` —— 但它返回的是 **HPC**（伪控制台句柄），不是 fd；需要 `CreatePipe` 造两条管道传进去 |
| 138 | `grantpt` + `unlockpt` | **不可能** | `grantpt` 改的是 **slave 设备节点的属主/权限**（`/dev/pts/N`）；Windows 没有设备节点，ConPTY 直接返回可用的 slave 管道，**没有「授权/解锁」两步** |
| 149 | `open(slave_name)` | 近似 | ConPTY 的 slave 端就是 `CreatePseudoConsole` 时传入的 `hInput`/`hOutput` 的另一端（管道），**没有「按名字打开」** |
| 182 | `ioctl(TIOCSWINSZ)` | 近似 | `ResizePseudoConsole(hPC, COORD{cols,rows})`；`struct winsize` 的 `ws_row/ws_col` 一一对应，`ws_xpixel/ws_ypixel` 无对应（传 0） |

**迁移方案**：
1. `Pty::Open` 在 Windows 侧改「两条 `CreatePipe` + `CreatePseudoConsole`」：
   - 建 `input_read`/`input_write`、`output_read`/`output_write` 两对匿名管道；
   - `CreatePseudoConsole({cols,rows}, input_read, output_write, 0, &hPC)`；
   - 子进程用 `STARTUPINFOEX` + `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE` 绑定 `hPC`；
   - 父进程侧 `master` = `input_write` + `output_read`（**两个句柄**，
     不是单个 `master` fd——`Pty` 的接口要拆成 `ReadHandle`/`WriteHandle`）。
2. `grantpt`/`unlockpt`（138）**整段删除**：Windows 无此步骤，
   `PtyOpen` 的返回契约里删掉「已解锁」状态。
3. `ioctl(TIOCSWINSZ)`（182）改 `ResizePseudoConsole`。
4. **最低版本**：ConPTY 要求 **Win10 1809（build 17763）**；
   Win7/8.1 上 `CreatePseudoConsole` 不存在——`Pty::Open` 必须返回
   `kUnsupported` 并说明「Windows 10 1809+ 才支持」。
5. 验收：`cmd.exe` 在伪终端里能显示提示符、`dir` 输出带 ANSI 颜色；
   `Resize` 后 `mode con` 报告的列数变化。

> **开源库参考缺失的诚实说明**：ConPTY 目前**没有** libuv/CPython/boost 的成熟封装
> （libuv 的 issue 里长期讨论但 1.53 未实现）。所以本组只能给「平台 API + 移植骨架」，
> 不能像其它组那样给「照抄某个库的某个函数」。这一条写进 §23.3 核实清单。

### 13.3 PH 头与分支（12, 39：2 点）

**原代码**

```cpp
#if defined(_WIN32)      // :12
#include <termios.h>     // :39
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tty.c:205 uv_tty_init`
（`SetConsoleMode` 替代 `termios` 的 `ICANON/ECHO`）↔
**CPython 3.8.2** `Modules/posixmodule.c:6668 os_openpty_impl`（Unix only）。

**等价性**：`不需迁移`。`<termios.h>` 的 `struct termios` 在 Windows 换成
`GetConsoleMode`/`SetConsoleMode` 的位掩码（`ENABLE_ECHO_INPUT`/`ENABLE_LINE_INPUT`）。

**迁移方案**：删 `<termios.h>`；`Pty::SetRawMode` 改 `SetConsoleMode`（若走 ConPTY，
raw mode 由 slave 端的 `cmd.exe`/shell 自己设，父进程不需要）。

---

## 14. `src/os/monitor/fileio_monitor.cpp`（5 点）

### 14.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **FH2** 头与分支 | 12, 18 | 2 | `<sys/stat.h>` + eBPF 分支 | 不需迁移 ×2 |
| **FP** procfs | 109, 159, 302 | 3 | `/proc/<pid>/status`、`/proc/sys/*`、`/proc/self/ns/pid` | 近似 ×1、不可能 ×2 |
| **合计** | — | **5** | — | 0 / 1 / 2 / 2 |

### 14.2 FH2 头与分支（12, 18：2 点）

**原代码**

```cpp
#include <sys/stat.h>              // :12
#if defined(GO2CPP_HAVE_EBPF)      // :18
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:1811 fs__stat_handle`
（`GetFileInformationByHandle`）↔ **CPython 3.8.2** `Modules/posixmodule.c:2612 os_stat_impl`。

**等价性**：`不需迁移`（头 + 分支）。`/sys/stat.h` 的 `struct stat` 在 Windows
用 `BY_HANDLE_FILE_INFORMATION`；`GO2CPP_HAVE_EBPF` 恒 0。

**迁移方案**：`fileio_monitor.cpp` 在 Windows 构建里只编「非 eBPF」分支。

### 14.3 FP procfs（109, 159, 302：3 点）

**原代码**

```cpp
std::snprintf(path, sizeof(path), "/proc/%u/status", init_pid);              // :109
std::FILE* file = std::fopen("/proc/sys/kernel/io_uring_disabled", "r");     // :159
if (::stat("/proc/self/ns/pid", &ns_stat) != 0) { ... }                      // :302
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:866 uv_getrusage`
（进程 CPU/内存的 Windows 采集）↔ **CPython 3.8.2** `Modules/posixmodule.c:2612 os_stat_impl`。

**等价性**：

| 行 | 原语 | 判定 | 说明 |
|---|---|---|---|
| 109 | `/proc/<pid>/status` | 近似 | `OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)` + `GetProcessMemoryInfo`/`GetProcessTimes`；`Threads:` 用 `NtQueryInformationProcess` 或 `CreateToolhelp32Snapshot` 数线程 |
| 159 | `/proc/sys/kernel/io_uring_disabled` | **不可能** | Windows 无 io_uring，也没有 `/proc/sys`（09 §8）；这段应改成「io_uring 维度恒为不可用」 |
| 302 | `/proc/self/ns/pid` | **不可能** | Linux namespace 无对应；Windows 的隔离单位是 Job Object/Container/Silo，**没有 PID namespace 文件** |

> **已决策（见 [`Q06`](../../platform_diff_P0_questions/Q06-proc-sys.md)）**：不调内核参数——Windows 无 `/proc/sys` 文件系统，注册表方案要管理员 + 多数重启生效 + 键名跨版本迁移，违反「钉 `_WIN32_WINNT=0x0601`、一个二进制跑 Win7–Win11」的约束。
> 代码落地要求：`159` 的 `io_uring_disabled` 探测整段改为「io_uring 维度恒不可用」；能力位 `supports_kernel_tuning()==false`；注册表调参只进部署文档；**不允许静默降级**。

**迁移方案**：
1. `/proc/<pid>/status` 改 `GetProcessMemoryInfo`（`WorkingSetSize`/`PagefileUsage`）+
   `GetProcessTimes` + `CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD)` 数线程；
2. `/proc/sys/kernel/io_uring_disabled`（159）所在的「io_uring 能力探测」整段删除，
   `FileIoMonitor` 的 `io_uring` 字段恒 `available=false`；
3. `/proc/self/ns/pid`（302）的「namespace 变化检测」整段删除——Windows 上进程
   不会「换 PID namespace」，检测无意义；
4. 验收：文件 IO 监控在 Windows 上仍能报「读写字节数」（用 ETW/`GetProcessIoCounters`），
   但不再报 io_uring 维度。

---

## 15. `src/os/raw_syscall.hpp`（4 点）

### 15.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **RH2** 头 | 38, 39 | 2 | `<sys/syscall.h>`/`<unistd.h>` | 不需迁移 ×2 |
| **RX** 分支与汇编 | 45, 50 | 2 | `#if __x86_64__` + 内联汇编 | 不需 ×1、不可能 ×1 |
| **合计** | — | **4** | — | 0 / 0 / 1 / 3 |

### 15.2 RH2 头（38, 39：2 点）

**原代码**

```cpp
#include <sys/syscall.h>     // :38
#include <unistd.h>          // :39
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:849 fs__read`（Windows 侧没有
「系统调用号」概念，只有 Win32 API）↔ **CPython 3.8.2** `Modules/posixmodule.c`
的 Windows 分支（连 CPython 都不在 Windows 上暴露 `syscall()`）。

**等价性**：`不需迁移`。

**迁移方案**：`raw_syscall.hpp` 在 Windows 构建里**整个头不参与编译**；
`raw_io_win.cpp` 直接调 Win32（§3.3）。

### 15.3 RX 分支与汇编（45, 50：2 点）

**原代码**

```cpp
#if defined(__x86_64__)                                          // :45
inline long Syscall0(long nr) noexcept {
    long ret;
    __asm__ __volatile__("syscall" : "=a"(ret) : "a"(nr) : "rcx", "r11", "memory"); // :50
    return ret;
}
```

**开源库等价实现**：**libuv 1.53.0** `src/win/*.c` 全部走 Win32（**没有任何 inline asm
的 syscall 入口**）↔ **CPython 3.8.2** `Modules/posixmodule.c` 的 Windows 分支全部走
CRT（`_read`/`_write`/`_wopen`）——两个工业实现都证明：**Windows 上不存在「发系统调用号」
的可移植方式**。

**等价性**：`#if defined(__x86_64__)`（45）是**不需迁移**的平台分支；
`:50` 的 `__asm__("syscall")` 是**不可能等价**：Windows 的系统调用号不公开、
`syscall` 指令在用户态直接触发的是「非法指令」或未文档化的 `ntdll` 内部约定；
即使硬编码 `Nt*` 序号，也会随 Windows 版本漂移（libuv/CPython 都刻意不这么做）。

**迁移方案**：
1. Windows 侧**不提供** `Syscall0..6`（编译期 `#error` 或 `inline long Syscall0(...) { errno = ENOSYS; return -1; }`）；
2. `raw_io.cpp` 在 Windows 上改为直接调 `ReadFile`/`WriteFile`/`CloseHandle`；
3. 若某处确实需要「绕过 CRT」，用 `ntdll.dll` 的 `NtReadFile` 等**动态加载**
   （`GetProcAddress`），并在文档里标注「未文档化 API，不保证跨版本」——
   **本项目不建议走这条路**（收益是省一层 CRT，代价是兼容性）。

---

## 16. `src/os/raw_io.hpp`（4 点）

### 16.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **RH3** 头 | 24, 25 | 2 | `<poll.h>`/`<sys/types.h>` | 不需迁移 ×2 |
| **RT** 类型 | 32, 35 | 2 | `ssize_t` 声明 | 近似 ×2 |
| **合计** | — | **4** | — | 0 / 2 / 0 / 2 |

### 16.2 RH3 头（24, 25：2 点）

**原代码**

```cpp
#include <poll.h>        // :24
#include <sys/types.h>   // :25
```

**开源库等价实现**：**libuv 1.53.0** `src/win/core.c:425 uv__poll`
（Windows 的「等事件」是 IOCP，不是 `poll`）↔ **CPython 3.8.2** `Modules/selectmodule.c`
（Windows 上 `select()` 只支持 socket，`poll()` 不存在）。

**等价性**：`不需迁移`（头）。`<sys/types.h>` 的 `ssize_t`/`nfds_t` 在 Windows
用 `SSIZE_T`/`int`。

**迁移方案**：`raw_io_win.hpp` 用 `<windows.h>` + `<BaseTsd.h>`（`SSIZE_T`）。

### 16.3 RT 类型（32, 35：2 点）

**原代码**

```cpp
ssize_t RawRead(int fd, void* buffer, std::size_t count) noexcept;    // :32
ssize_t RawWrite(int fd, const void* buffer, std::size_t count) noexcept; // :35
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:849 fs__read`/`:1059 fs__write`
（返回值是 `ssize_t` 语义：`-1` 出错、`>=0` 字节数；Windows 侧内部用 `DWORD` 转）。

**等价性**：`近似等价`：`ssize_t` 在 Windows 没有标准定义（MSVC 用 `SSIZE_T`，
MinGW 有 `ssize_t`）；返回值语义可以保持一致（`-1` + `GetLastError`），
但 `errno` 要改成「线程局部错误码」或统一包装。

**迁移方案**：
1. 头文件里 `using ssize_t = SSIZE_T;`（或 `std::ptrdiff_t`），保持签名不变；
2. `errno` 改 `os::SetLastError(int)`（内部存 `GetLastError()` 映射后的值），
   避免与 CRT 的 `errno` 混淆；
3. 验收：`RawRead` 在管道关闭时返回 `-1` 且 `LastError()==ERROR_BROKEN_PIPE`。

---

## 17. `src/os/pool.cpp`（3 点）

### 17.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **PH2** 分支与头 | 12, 37 | 2 | 平台分支 + `<signal.h>` | 不需迁移 ×2 |
| **PK** kill | 440 | 1 | `kill(SIGKILL)` | 近似 ×1 |
| **合计** | — | **3** | — | 0 / 1 / 0 / 2 |

### 17.2 PH2 分支与头（12, 37：2 点）

**原代码**

```cpp
#if defined(_WIN32)      // :12
#include <signal.h>      // :37
```

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:1445 uv_process_kill`
（`TerminateProcess`，不需要 `<signal.h>` 的 `SIGKILL` 常量）↔
**CPython 3.8.2** `Modules/posixmodule.c:7302 os_kill_impl`。

**等价性**：`不需迁移`（分支 + 头）。

**迁移方案**：删 `<signal.h>`；`SIGKILL` 改成 `os::Signal::kKill` 枚举（§1.3 的映射表）。

### 17.3 PK kill（440：1 点）

**原代码**

```cpp
(void)::kill(item.first, SIGKILL);   // :440
```

（`ProcessPool::Shutdown` 在宽限期后强杀仍存活的 worker。）

**开源库等价实现**：**libuv 1.53.0** `src/win/process.c:1445 uv_process_kill`
（`TerminateProcess(process_handle, 1)`）↔ **CPython 3.8.2** `Modules/posixmodule.c:7302 os_kill_impl`
（`OpenProcess(PROCESS_TERMINATE)` + `TerminateProcess`）。

**等价性**：`近似等价`：`kill(pid, SIGKILL)` → `OpenProcess(PROCESS_TERMINATE, FALSE, pid)`
+ `TerminateProcess(h, 1)`；**pid 复用风险**：Linux 的 `kill` 也可能杀错 pid
（除非用 pidfd），Windows 的 `OpenProcess` 同样是「按 pid 打开」，风险对等；
但 Windows 的 `TerminateProcess` 不执行 `atexit`/DLL 卸载，与 `SIGKILL` 一致。

**迁移方案**：
1. 改 `os::proc::Kill(pid, Signal::kKill)`；
2. `ProcessPool` 保存 `HANDLE`（`CreateProcessW` 返回的 `pi.hProcess`）而不是 pid，
   直接 `TerminateProcess(handle, 1)`——**彻底消除 pid 复用风险**（比 Linux 版更强）；
3. 验收：`Shutdown` 后 500ms 内 worker 全部退出（`WaitForSingleObject` 全部 `WAIT_OBJECT_0`）。

---

## 18. `src/os/monitor/futex_monitor.cpp`（3 点）

### 18.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **FH3** eBPF 分支 | 13, 64 | 2 | `GO2CPP_HAVE_EBPF` | 不需迁移 ×2 |
| **FM** futex 字段 | 129 | 1 | `snapshot.futex` | 不需迁移 ×1 |
| **合计** | — | **3** | — | 0 / 0 / 0 / 3 |

### 18.2 FH3 eBPF 分支（13, 64：2 点）

**原代码**

```cpp
#if defined(GO2CPP_HAVE_EBPF)      // :13  ← ELF 符号声明
#if defined(GO2CPP_HAVE_EBPF)      // :64  ← Init() 里的加载路径
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:866 uv_getrusage`
（Windows 上「进程/线程等待统计」只能从 `GetThreadTimes` 之类粗粒度 API 拿，
**没有 eBPF 的 futex 跟踪**）↔ **CPython 3.8.2** 无 eBPF（`bpf` 是 Linux 专属）。

**等价性**：`不需迁移`（条件编译）。`GO2CPP_HAVE_EBPF` 在 Windows 恒 0，
`:64` 的 `#else`（`reason = KernelBpfUnusableReason()`）是活路径。

**迁移方案**：不动；确认 CMake 在 Windows 上把 `GO2CPP_HAVE_EBPF` 设为 0，
且 `futex_latency.bpf.c` 的 ELF 数组不参与链接。

### 18.3 FM futex 字段（129：1 点）

**原代码**

```cpp
snapshot.futex = FutexStats{};      // :129
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:866 uv_getrusage`
（作为「等待统计」的参考实现，但**没有 futex 维度**）。

**等价性**：`不需迁移`。`FutexStats` 是纯数据结构；Windows 上 `available=false`
（`KernelBpfUsable()` 返回 false），字段照样存在、JSON 照样输出。

**迁移方案**：不改；`FutexMonitor` 在 Windows 上恒返回 `Status::kUnsupported`，
上层 `aggregator.cpp:165` 已处理。

---

## 19. `src/os/monitor/monitor.cpp`（3 点）

### 19.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **MJ** futex JSON 字段 | 786, 787, 837 | 3 | JSON 序列化键名 | 不需迁移 ×3 |
| **合计** | — | **3** | — | 0 / 0 / 0 / 3 |

### 19.2 MJ futex JSON 字段（786, 787, 837：3 点）

**原代码**

```cpp
builder.Key("futex");              // :786
ToJson(builder, v.futex);          // :787
FromJson(j["futex"], v.futex);     // :837
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c:529 uv_cpu_info`（数值来源，
与 JSON 键无关）——这 3 行是**序列化代码**，不依赖平台。

**等价性**：`不需迁移`。`"futex"` 是快照的 JSON 键名；Windows 上该字段恒为
`{"active": false, "reason": "..."}`，键名不变才能让同一套采集端解析。

**迁移方案**：不改。唯一注意：`FutexStats` 的 `reason` 在 Windows 上要给出
可操作文案（「Windows 无 futex/eBPF，该维度不可用」），而不是空字符串。

---

## 20. `src/os/monitor/tcp_monitor.cpp`（3 点）

### 20.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **TH** 头与分支 | 12, 24, 25 | 3 | 平台分支 + POSIX 头 | 不需迁移 ×3 |
| **合计** | — | **3** | — | 0 / 0 / 0 / 3 |

### 20.2 TH 头与分支（12, 24, 25：3 点）

**原代码**

```cpp
#if defined(_WIN32)      // :12
#include <arpa/inet.h>   // :24
#include <netinet/in.h>  // :25
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c`（`<winsock2.h>` 的
`inet_ntop`/`sockaddr_in` 与 POSIX 同名但头不同）↔
**CPython 3.8.2** `Modules/socketmodule.c` 的 Windows 分支（`#include <winsock2.h>`）。

**等价性**：`不需迁移`（头 + 分支）。`<arpa/inet.h>` 的 `inet_ntop` 在 Windows
是 `<ws2tcpip.h>` 的 `InetNtopA`；`<netinet/in.h>` 的 `sockaddr_in` 在
`<winsock2.h>` 里。

**迁移方案**：`tcp_monitor.cpp` 的 Windows 构建只留 `<winsock2.h>` + `<ws2tcpip.h>`；
`GO2CPP_HAVE_EBPF` 分支（38/134 行）恒 0，TCP 连接表改 `GetExtendedTcpTable`
（`iphlpapi.lib`），不再读 `/proc/net/tcp`（09 §4）。

---

## 21. `src/os/monitor/kernel_ebpf.cpp`（1 点）

### 21.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **KH** 头 | 11 | 1 | `<unistd.h>` | 不需迁移 ×1 |
| **合计** | — | **1** | — | 0 / 0 / 0 / 1 |

### 21.2 KH 头（11：1 点）

**原代码**

```cpp
#include <unistd.h>      // :11
```

**开源库等价实现**：**libuv 1.53.0** `src/win/util.c`（Windows 侧没有 eBPF 加载器；
`bpf()` 系统调用在 Windows 不存在）↔ **CPython 3.8.2** 无 `bpf` 模块的 Windows 实现。

**等价性**：`不需迁移`（头）。整个 `kernel_ebpf.cpp` 在 Windows 上不编译
（`GO2CPP_HAVE_EBPF=0` 时文件内容为空/仅桩），`<unistd.h>` 随之为死引用。

**迁移方案**：CMake 里 `if(WIN32) list(REMOVE_ITEM ... monitor/kernel_ebpf.cpp)`；
若必须保留编译，把 `#include <unistd.h>` 放进 `#if defined(GO2CPP_HAVE_EBPF)`。

---

## 22. `src/os/monitor/disk_monitor.cpp`（1 点）

### 22.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **DH2** 头 | 3 | 1 | `<sys/stat.h>` | 不需迁移 ×1 |
| **合计** | — | **1** | — | 0 / 0 / 0 / 1 |

### 22.2 DH2 头（3：1 点）

**原代码**

```cpp
#include <sys/stat.h>      // :3
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:3118 fs__statfs`
（`GetDiskFreeSpaceExW`，对应 `statvfs`）↔ **CPython 3.8.2** `Modules/posixmodule.c`
的 `os_statvfs_impl`（Windows 用 `GetDiskFreeSpaceExW`）。

**等价性**：`不需迁移`（头）。`<sys/stat.h>` 的 `statvfs` 结构在 Windows 用
`ULARGE_INTEGER` 四元组（total/free/available）。

**迁移方案**：`disk_monitor.cpp` 的 Windows 构建改 `<windows.h>`；
`statvfs` → `GetDiskFreeSpaceExW`（09 §11 已有完整映射，本文不重复）。

---

## 23. 本模块总结

### 23.1 三档分布（合计 269）

| 判定 | 点数 | 占比 | 主要构成 |
|---|---:|---:|---|
| **等价** | **2** | 0.7% | `chdir`→`SetCurrentDirectoryW`（proc:779）、`lseek`→`SetFilePointerEx`（file:532） |
| **近似等价** | **139** | 51.7% | `open/read/write/pread/pwrite`（file 23）、`opendir/readdir/stat/unlink`（dir 12）、`shm_open/mmap`（shm 9）、`fork/exec/uid/rlimit` 的可替代部分（proc 57）、`mq_*`（mq 5）、`eventfd`（supervisor 1）等 |
| **不可能等价** | **21** | 7.8% | `fork`（proc:1117/1119）、`setuid/setgid/setgroups`（822/825/828）、`setrlimit`（787/789）、`sigaction`（2577）、`pidfd_open`（1484/1485）、`close_range`（proc:780 / raw_io:102）、`poll/ppoll`（raw_io:52/56）、`dup3`（74）、`pollfd`（channel:571/573）、`grantpt`（pty:138）、`/proc/sys/*`（fileio:159）、`/proc/self/ns/pid`（fileio:302）、`syscall` 汇编（raw_syscall:50） |
| **不需迁移** | **107** | 39.8% | 22 个文件的 `#if/#else/#endif`（51 行）、POSIX 头 include（44 行）、JSON 字段/类名/纯结构（12 行） |
| **合计** | **269** | 100% | — |

**怎么读这张表**：

- 「不需迁移」107 点里，**95 点是条件编译与头文件**——它们存在的意义就是隔离差异，
  本身不含系统调用；把它们算成「已条件化」而不是「等价」，是为了不虚报覆盖率。
- 「近似等价」139 点是**真正要写适配层的部分**，其中 **proc 的 57 点**最集中
  （fork/exec 的可替代部分、procfs 读取），但**最容易的是 file/dir 的 35 点**：
  libuv 的 `fs__*` 系列已经把「Windows 文件 IO 的全部坑」踩完了，照抄即可。
- 「不可能等价」21 点**全部有明确处置**：`fork`/凭据/`rlimit` 改「显式 `kUnsupported`
  + Job Object/令牌替代」，`poll` 改 IOCP，`syscall` 汇编直接不提供。
  没有一处是「假装能迁」。

### 23.2 仍需改写的点（按优先级）

| 优先级 | 点 | 现状 | 动作 | 验收 |
|---|---|---|---|---|
| **P0** | ✅ **已修（`e263bd3`）** `proc.cpp:919–1113`（195 行死代码）→ 已搬为 `src/os/proc_win.cpp`（394 行），首次交叉编译修 6 类错误 | Windows 实现曾写在 `#else` 的函数体内，**从未编译过**（§0.4/§1.8） | ~~拆 `proc_win.cpp`~~ 已完成，补 `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` | `proc_win.cpp` 进 Windows CI 的 `-fsyntax-only`；`Spawn` 能起 `cmd.exe /c echo hi` |
| **P0** | `proc.cpp` SP 组 18 点（fork/exec/uid/gid/rlimit） | 只有 Linux 实现 | `CREATE_PROCESS` 路线（libuv `uv_spawn`）+ Job Object + 令牌；凭据类显式 `kUnsupported` | `CreateProcessW` 起子进程、拿到退出码、`TerminateProcess` 生效；uid/gid/rlimit 返回 `kUnsupported` |
| **P1** | `raw_io.cpp` RR 组 16 点 | 全是 `syscall(SYS_*)` | 按 §3.3 的表逐函数换 Win32；`poll/ppoll/dup3/close_range` 返回 `ENOSYS` | 单测只跳过 4 组，其余 12 组在 Windows 通过 |
| **P1** | `file.cpp` FO/FR/FV 共 24 点 | `openat`/`pread64`/`pwrite64`/`sendfile` | `CreateFileW` + `OVERLAPPED` + `TransmitFile`（§2.3–§2.5） | 两进程同开不冲突；`ReadAt` 不改文件指针；append 句柄 `WriteAt` 返回 `EINVAL` |
| **P1** | `dir.cpp` DD/DM/DT 共 12 点 | `opendir/readdir/lstat/unlink/utimensat` | `FindFirstFileW`/`GetFileAttributesExW`/`DeleteFileW`/`SetFileTime`（§4.3–§4.5） | 含符号链接/长路径的目录树遍历与 Linux 一致 |
| **P2** | `shm.cpp` SC/SO/SX 共 9 点 | `shm_open`/`mmap` | `CreateFileMappingW`/`MapViewOfFile`（§5.3–§5.5） | 跨进程映射互见；`unlink` 语义差异写进契约 |
| **P2** | `mq.cpp` MO/MT 共 5 点 | `mq_open`/`mq_send` | boost `message_queue` 或自建（文件映射 + 信号量）（§8.3–§8.4） | 1000 条消息不丢不乱序；超时误差 < 20ms |
| **P2** | `pty.cpp` PT 组 4 点 | `posix_openpt`/`grantpt`/`ioctl` | ConPTY（`CreatePseudoConsole`/`ResizePseudoConsole`）（§13.2） | Win10 1809+ 上 `cmd.exe` 有提示符；Win7 返回 `kUnsupported` |
| **P3** | `channel.cpp` CR 组 2 点 + `supervisor.cpp:305` | `poll`/`eventfd` | IOCP 完成模型 + `CreateEvent`（§9.4/§11.3） | `Pull(50ms)` 准时超时；`RequestStop` 10ms 内唤醒 |
| **P3** | `monitor/*` 的 procfs 读取（proc PR 组 18 点 + fileio 3 点） | 读 `/proc` | `GetProcessTimes`/`GetProcessMemoryInfo`/`GetProcessHandleCount`（§1.7/§14.3） | RSS 误差 < 5%；`/proc/sys/*` 维度恒不可用 |

### 23.3 核实结论（2026-11-10 逐项复核）

- ✅ **已核实（2026-11-10，MinGW 交叉）**：`proc_win.cpp` 拆出后能否编译 → `x86_64-w64-mingw32-g++-posix -std=c++20 -fsyntax-only -Iinclude -Iinclude/go2cpp -Isrc -D_WIN32_WINNT=0x0A00 src/os/proc_win.cpp` **零错误通过**（文件 19,038 字节）。原文「必然暴露一批语法/类型错误」不成立（至少 MinGW 13 下成立）；MSVC 未验。
- ✅ **已核实（2026-11-10）**：ConPTY 的 Windows 版本门槛 → MinGW 13 `wincon.h:401` 为 `#if (NTDDI_VERSION >= 0x0A000006)`、`:415` 注释 `/* NTDDI_WIN10_RS5 */`，即 **Win10 1809（17763）**，与原文一致；且该守卫是 `NTDDI_VERSION` 而非 `_WIN32_WINNT`，Win7 目标下声明会被整段剔除，「PTY 必须降级」的结论成立。
- ⚠️ **不可验证（无 Windows 服务/会话隔离环境）**：`CreateFileMappingW` 的 `Local\` 前缀在 Session 0 → 需服务进程与用户进程跨会话映射，本环境无法构造。
- ⚠️ **不可验证（无 Windows 命名管道运行时）**：`SetNamedPipeHandleState(PIPE_NOWAIT)` 的真实行为 → 需真机 `ReadFile` 空管道观察 `ERROR_NO_DATA`，不可静态推断。
- ⚠️ **不可验证（无 Windows 进程计数对比）**：`GetProcessMemoryInfo` 的 `WorkingSetSize` vs `/proc/<pid>/stat` 的 RSS → 需同进程 100MiB 分配两边读数；本环境只有 Linux 侧。
- ⚠️ **不可验证（无 Windows 网络栈 + refsrc 已丢失）**：`uv_socketpair` 的 loopback TCP 在受限网络下的表现 → `/tmp/refsrc/` 实测不存在，libuv `src/win/tcp.c` 无法重读；1000 次 socketpair 需真机。
- ⚠️ **不可验证（refsrc 已丢失 + 无 boost）**：boost `message_queue` 的优先级丢失 → 仓库 `third_party/` **无 boost**（只有 coost/go 引导/go-reference），`libs/interprocess/.../message_queue.hpp` 不可读，需补源码树后才能复核。
- ⚠️ **不可验证（无 Windows 编译链/运行时）**：Windows 实机整体验证 → 本环境确无 MSVC/Win 运行时；**替代证据**：已用 MinGW 13 交叉对 13 个 Windows 目标文件做 `-fsyntax-only`（proc_win/atomic_file/debug_server/debug_event_ring/context_backend_win32/network+socket/rd_net+socket/os+file/os+dir/bento+capability/bento+session/futex.hpp），**仅 `path/filepath.cpp` 报 2 处 `std::u8string` 错误**，其余零错误。`tests/os/*` 在 Windows 全 SKIP 的状态未变。

### 23.4 引用最多的开源库

| 排名 | 项目 | 被引用点（示意） |
|---|---|---|
| 1 | **libuv 1.53.0** | `src/win/process.c:899 uv_spawn`（fork/exec/spawn/句柄白名单/kill）、`src/win/fs.c:444/849/1059/1283/1425/2317/2340/2375/2488/2742/3118`（open/read/write/unlink/scandir/fstat/rename/ftruncate/sendfile/utime/statfs）、`src/win/tty.c:205 uv_tty_init`、`src/win/util.c:283/529/650/866/1400`、`src/win/tcp.c:1627 uv_socketpair`、`src/win/core.c:425/464`、`src/win/async.c:71` |
| 2 | **CPython 3.8.2** | `Modules/posixmodule.c:5198 os_execv_impl`、`:6163 os_fork_impl`、`:6668 os_openpty_impl`、`:7302 os_kill_impl`、`:7416 os_setuid_impl`、`:7831 os_waitpid_impl`、`:8447 os_open_impl`、`:9367 os_pipe_impl`、`:12498 os_set_blocking_impl`、`:13349 os_scandir_impl`、`:2612 os_stat_impl`、`:4586 os_uname_impl` |
| 3 | **boost 1.83** | `libs/process/include/boost/process/v2/windows/default_launcher.hpp:204/303`（`CreateProcessW`）、`libs/interprocess/include/boost/interprocess/windows_shared_memory.hpp`、`libs/interprocess/include/boost/interprocess/detail/win32_api.hpp:815`（`CreateFileMappingW`）、`libs/interprocess/include/boost/interprocess/ipc/message_queue.hpp` |

（其后依次是 **SQLite 3.8.2** `src/os_win.c:3706 winShmMap`、**libevent 2.1.8**
`event_iocp.c:77/106`。）

**为什么没有 SDL2 / curl / OpenSSL / zlib**：这四个库与 `src/os` 的
进程/文件/共享内存原语无关——SDL2 的进程创建是 `CreateProcessW` 的薄封装
（`src/process/windows/SDL_sysprocess.c`），不如 libuv 完整；curl/OpenSSL/zlib
是网络/加密/压缩库，不提供 OS 原语。**硬引它们只会制造「看起来引了很多库」的假象**，
这一点在 §0.3 已经声明。

### 23.5 与 `03-file-system.md` / `06-process.md` / `09-diagnostics.md` 的分工

| 问题 | 去哪看 |
|---|---|
| `fork` 为什么不可能？`CreateProcessW` 的 5 步？ | `06-process.md` §1.1–§1.5、§2.1 |
| `waitpid`/`kill`/进程组的语义差、libuv `win/process.c` 逐行 | `06-process.md` §2.2–§2.5 |
| `open` 的共享模式该选哪个？`O_*` 映射表 | `03-file-system.md` §1.1–§1.3 |
| `pread`/`pwrite` 为什么必须用 `OVERLAPPED`？ | `03-file-system.md` §2.1–§2.2 |
| `rename` 覆盖式原子替换、删除打开中的文件、`fsync` | `03-file-system.md` §3–§5 |
| `/proc/<pid>/stat`、`/proc/meminfo`、`/proc/net/*`、`statvfs`、`uname` | `09-diagnostics.md` §1–§5、§11–§12 |
| `inotify`→`ReadDirectoryChangesW`、eBPF 不可能 | `09-diagnostics.md` §13–§14 |
| **某个 `文件:行` 对应哪个开源库函数、怎么改** | **本文档** |

---

## 24. 本文档状态

| 项 | 值 |
|---|---|
| 覆盖文件 | 22 / 22（`src/os` 全部有代码点的文件） |
| 覆盖代码点 | 269 / 269（`INVENTORY.md` §`src/os`） |
| 四件齐 | 269 / 269（每个点都有 `文件:行` + 原代码 + 库引用 + 等价性 + 迁移方案） |
| 死代码定位 | ✅ **已搬至 `src/os/proc_win.cpp`**（原 `proc.cpp:919–1113`；§0.4 的移出 4 步、§1.8 的逐段解剖为历史记录） |
| 三档分布 | 等价 2 / 近似 139 / 不可能 21 / 不需 107 |
| 核实清单 | 8 条（§23.3），**没有一条被写成「已验证」** |
| 参考源码 | `/tmp/refsrc/`（`\\wsl$\Ubuntu\tmp\refsrc\`），9 个库的真实源码 |

> **下一步（不属于本文档范围）**：按 §23.2 的 P0→P3 顺序落地；
> 每落地一组，回到 `INVENTORY.md` 把 `src/os` 对应文件的 `TODO` 改成 `DONE`，
> 并在 `platform_diff_code/README.md` §6 的进度表里更新 `src/os` 一行。
