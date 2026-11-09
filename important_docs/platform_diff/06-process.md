# 06 · 进程模型

> **覆盖**：`fork` / `vfork` / `execve` / `execvp` / `waitpid` / `kill` / `setsid` / `setuid` / `setrlimit` / `getpid` / 进程组
> **判定标准**：见 [`00-method.md`](00-method.md)
> **本章是全文档唯一一处「真正不可能等价」**——`fork`。按 §3.3 的模板给出严格论证与替代方案。

---

## 0. 一页结论

| 能力 | Windows 等价 | 判定 |
|---|---|---|
| `getpid` | `GetCurrentProcessId()` | **等价** |
| `execve`/`execvp` | `CreateProcessW` + 命令行转义 | **近似等价**（需处理引号/环境块/句柄继承） |
| `waitpid` | `WaitForSingleObject` + `GetExitCodeProcess` | **等价** |
| `kill(SIGTERM)` | `GenerateConsoleCtrlEvent(CTRL_BREAK)` + 超时 `TerminateProcess` | **近似等价**（需目标进程有控制台） |
| `kill(SIGKILL)` | `TerminateProcess` | **近似等价**（无清理机会） |
| 进程组 | **Job Object**（`CreateJobObject` + `AssignProcessToJobObject`） | **近似等价**（比 POSIX 进程组更强） |
| `setsid` | `DETACHED_PROCESS` / `CREATE_NEW_PROCESS_GROUP` | **近似等价**（无会话概念） |
| `setuid`/`setgid` | **无等价** | **显式拒绝** |
| `setrlimit` | **无等价**（Job Object 有部分限制） | **显式拒绝**（部分可近似） |
| **`fork`** | **无等价** | **不可能等价**（§3 严格论证） |

---

## 1. `fork` 的不可能性（本章核心）

### 1.1 Linux 语义的精确定义

`fork()` 之后：

| 维度 | 子进程继承/共享什么 |
|---|---|
| **地址空间** | **复制**（写时复制 COW）——子进程能看到父进程**所有**堆/栈/全局变量，包括**已打开的文件缓冲区、锁状态、随机数状态** |
| **文件描述符表** | **共享**（同一 `file description`，共享文件偏移） |
| **线程** | **只保留调用 fork 的那个线程**（其他线程消失，但它们的锁可能仍被持有 → 经典死锁陷阱） |
| **信号处理** | 继承处理函数，但**待处理信号被清空** |
| **内存映射** | 继承（`MAP_SHARED` 仍共享） |
| **进程组/会话** | 继承 |

**关键点**：`fork` 之后，子进程**继续执行 fork 返回后的下一行代码**——这是「同一个程序状态的另一个副本」。

### 1.2 Windows 为什么没有

| Windows 的设计 | 后果 |
|---|---|
| 进程创建 = `CreateProcess(app_name, cmdline, ...)` | **必须指定一个可执行文件**，从它的入口点开始执行 |
| 地址空间是进程私有 | **没有 API 能复制另一个进程的地址空间** |
| 句柄继承需显式（`SECURITY_ATTRIBUTES.bInheritHandle`） | 不继承也行，但要显式声明 |

**没有 `fork` 的根本原因**：Windows 的进程模型从一开始就是「创建新程序」，
而不是「复制当前程序」。**这不是缺失，是设计选择**。

### 1.3 最接近的替代（按可用性排序）

| 方案 | 原理 | 语义差距 | 可用性 |
|---|---|---|---|
| **A. `CreateProcess` + 状态序列化** | 重新启动自己（`GetModuleFileName`），用环境变量/命令行/临时文件传递状态 | 必须**显式序列化**所有要继承的状态；已打开的文件/锁/随机数状态**无法继承** | ✅ **推荐** |
| B. `RtlCloneUserProcess` | 未文档化的 NT API，能克隆进程 | 未文档化、行为随版本变、可能被杀软拦截 | ❌ **不推荐** |
| C. 用**线程 + Fiber** 模拟 | 同进程内多执行流 | **不是独立进程**——崩溃会带走全部、没有独立地址空间、`waitpid` 语义无处安放 | 只适用于「并行」不适用「隔离」 |
| D. `CreateProcess` + `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` | 显式继承**指定句柄**（`STARTUPINFOEX`） | 能继承句柄，但**不能继承地址空间** | ✅ 配合 A 使用 |

### 1.4 差异清单（逐条）

| # | 差异 | 影响 | 补偿 |
|---|---|---|---|
| 1 | **地址空间不复制** | 子进程看不到父进程的内存（全局变量、堆） | 必须**显式序列化**要传递的状态 |
| 2 | **从入口点重新开始** | 不能「接着 fork 下一行继续执行」 | 用「父进程/子进程」两条分支：`CreateProcess` 后父进程走 A 分支，子进程启动后检测参数走 B 分支 |
| 3 | **文件描述符需显式继承** | 默认不继承 | `STARTUPINFOEX` + `UpdateProcThreadAttribute(PROC_THREAD_ATTRIBUTE_HANDLE_LIST)` |
| 4 | **线程状态丢失** | 父进程的其他线程不会出现在子进程（与 Linux 一致） | 无差异 |
| 5 | **锁状态丢失** | Linux 上 fork 后子进程可能继承「已被持有的锁」→ 死锁；Windows 上锁根本不存在 → **反而更安全** | 无差异（Windows 更好） |
| 6 | **无法继承「未 flush 的缓冲区」** | `printf` 的缓冲区在 Linux 上会复制（导致重复输出）；Windows 上不存在 | 无差异（Windows 更好） |

### 1.5 调用方必须做的适配

```cpp
// Linux 风格（本项目不能这样写）
pid_t pid = fork();
if (pid == 0) {
    // 子进程：继承父进程全部内存
    DoChildWork(state);       // state 直接可用
    _exit(0);
}
// 父进程
waitpid(pid, &status, 0);

// Windows 等价（必须显式传状态）
std::string state_file = SerializeStateToTempFile(state);   // 1. 序列化
std::string cmd = SelfExePath() + " --child-worker --state=" + state_file;
ProcessHandle child = CreateProcessWithInheritedHandles(cmd, {stdout_pipe});  // 2. 带句柄
WaitForProcess(child);                                      // 3. waitpid 等价
UnlinkTempFile(state_file);                                 // 4. 清理
```

**关键**：Windows 版本**必须**有一个「子进程入口分支」——检测 `--child-worker` 参数后走不同逻辑，
而不是「接着 fork 下一行」。

---

## 2. `execve` / `waitpid` / `kill` 的等价实现

### 2.1 `execve` → `CreateProcessW`

| 项 | Linux | Windows |
|---|---|---|
| 路径 | `execve(path, argv, envp)` | `CreateProcessW(app_name, cmdline, ...)` |
| 参数 | `argv` 数组（**已是分开的**） | **单个命令行字符串**（需要转义！） |
| 环境 | `envp` 数组 | **环境块**（`\0` 分隔、`\0\0` 结尾的连续内存） |
| 搜索 PATH | `execvp` | `CreateProcess` 的 `lpApplicationName=nullptr` 会搜 PATH（**且有安全风险**） |

**命令行转义的坑**（微软官方规则，`CommandLineToArgvW` 的逆）：

```
参数里有空格或制表符 → 整个参数用双引号包起来
参数里有双引号       → 前面加反斜杠（\"）
参数以反斜杠结尾     → 反斜杠要加倍，再包双引号（"C:\path\\"）
```

**CPython 的做法**：`PC/launcher.c` 有完整的 `quote()` 实现（可参考）。

**建议**：本项目**不要自己写转义**——用 `CommandLineToArgvW` 做**往返测试**
（转义后再解析回来必须完全相同），并覆盖「空格/引号/反斜杠结尾/中文/emoji」五种输入。

### 2.2 `waitpid` → `WaitForSingleObject` + `GetExitCodeProcess`

```cpp
int WaitProcess(HANDLE proc, int timeout_ms) {
    const DWORD rc = ::WaitForSingleObject(proc, timeout_ms == 0 ? INFINITE : timeout_ms);
    if (rc == WAIT_TIMEOUT) return -1;             // 超时
    if (rc != WAIT_OBJECT_0) return -1;            // 出错
    DWORD code = 0;
    if (!::GetExitCodeProcess(proc, &code)) return -1;
    return static_cast<int>(code);
}
```

**差异**：
- Linux 的 `status` 是**编码的**（`WIFEXITED`/`WEXITSTATUS`/`WIFSIGNALED`）；
- Windows 的退出码是**一个 DWORD**——没有「被信号杀死」的概念（`TerminateProcess` 的退出码由调用方指定）；
- **判定「正常退出 vs 崩溃」**：Windows 上只能靠约定（如 `0` = 成功、非 `0` = 失败），或读 `EXCEPTION_*` 事件（需要调试器 API）。

### 2.3 `kill(SIGTERM)` → `GenerateConsoleCtrlEvent` + `TerminateProcess`

| 信号 | Linux | Windows |
|---|---|---|
| `SIGTERM`（优雅终止） | 默认终止，可捕获 | **无直接等价** → `GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pid)`（**要求目标进程有自己的控制台**） |
| `SIGKILL`（强制终止） | 不可捕获 | `TerminateProcess(h, code)` |
| `SIGINT`（Ctrl-C） | 可捕获 | `GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0)`（发给**整个控制台进程组**） |

**`GenerateConsoleCtrlEvent` 的三个限制**：
1. 只能发给**同一控制台**的进程（不同控制台需要 `AttachConsole`）；
2. `CTRL_C_EVENT` 的 `dwProcessGroupId` 必须是 `0`（发给所有）；
3. 目标进程必须**有控制台**——GUI 程序、`DETACHED_PROCESS` 启动的进程都收不到。

**可行的「优雅终止」方案**：
- **命名事件**：父进程创建 `CreateEvent(name)`，子进程 `WaitForSingleObject` 等待 → 父进程 `SetEvent` 通知退出；
- 或 **IPC 消息**（管道/socket）发退出请求；
- 超时后才 `TerminateProcess`（**给子进程清理机会**）。

### 2.4 进程组 → **Job Object**（比 POSIX 更强）

| 能力 | POSIX 进程组 | Windows Job Object |
|---|---|---|
| 分组 | `setpgid` | `CreateJobObject` + `AssignProcessToJobObject` |
| 限制资源 | `setrlimit`（按进程） | `JOBOBJECT_EXTENDED_LIMIT_INFORMATION`（**按 Job**：内存/CPU/进程数） |
| **杀整个组** | `kill(-pgid, SIGKILL)` | `TerminateJobObject`（**子进程的全部后代**） |
| 自动清理 | 无 | **`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`**（句柄关闭时自动杀光，**防僵尸**） |

**Job Object 是本项目该用的**：它比 POSIX 进程组强（能限制资源、能自动清理），
而且**Win7 完全可用**（Vista+）。

---

## 3. 「不可能等价」的严格论证（§3.3 模板）

### `fork`

**Linux 语义的精确定义**：
> `fork()` 创建的子进程是父进程的**完整副本**：地址空间写时复制（子进程可读写父进程的所有变量）、
> 文件描述符表共享、从 `fork()` 返回处继续执行。

**Windows 为什么没有**：
> Windows 的进程创建 API 是 `CreateProcess(app_name, cmdline, ...)`——**必须指定一个可执行映像**，
> 新进程从该映像的入口点开始执行。**没有任何 Win32/NT 公开 API 能复制调用者的地址空间。**

**最接近的替代**：
> `CreateProcess(自身 exe)` + **显式状态序列化**（环境变量/命令行/临时文件）+ **显式句柄继承**
> （`STARTUPINFOEX` + `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`）。

**差异清单**：见 §1.4 的六条。

**调用方必须做的适配**：
> 必须有「子进程入口分支」（检测 `--child-worker` 之类的参数），不能依赖「接着 fork 下一行执行」；
> 所有要传递的状态必须**显式序列化**。

**验证这种「不可能」的方法**：
> 写一个测试：在 `fork` 的等价实现里，尝试在子进程读取父进程的**全局变量**——
> Linux 上成功、Windows 上必须失败（或读到默认值）。这证明「地址空间不共享」是设计边界，不是 bug。

---

## 4. Win7 影响

| 能力 | 最低版本 | Win7 |
|---|---|---|
| `CreateProcess` | WinNT 3.1 | ✅ |
| `STARTUPINFOEX` + `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` | **Vista** | ✅ |
| `Job Object` | Win2000 | ✅ |
| `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` | **Vista** | ✅ |
| `GenerateConsoleCtrlEvent` | Win2000 | ✅ |
| `TerminateProcess` | WinNT 3.1 | ✅ |
| `GetExitCodeProcess` | WinNT 3.1 | ✅ |

**结论**：进程模型在 Win7 上**全部可用**（除了 `fork` 本身，那是设计差异不是版本问题）。

---

## 5. 本项目现状（2026-11-09）

| 项 | 现状 | 判定 |
|---|---|---|
| `src/os/proc.cpp:12-18` | Windows 是**空 TU** | **未实现** |
| `src/os/proc.cpp:919` 起的 `CreateProcessW` 实现 | 写在 `#else`（Linux 分支）里 → **死代码** | **必须移出**（P0-2） |
| `QuoteArg`/cmdline 构造 | 同上，在死代码区 | **必须移出** |
| `os/pool.cpp:419` | 依赖 `fork` | 需改 `CreateProcess` |
| `media/audio.cpp:512` | 依赖 `fork` | 需改 |

> **这是 `windows-semantics-audit.md` 的 P0-2**：`os` 整层空 TU + `proc.cpp` 的实现是死代码。
> 文档层面已记录，代码层面待重做。

---

## 6. 参考项目索引

| 项目 | 文件:函数 | 内容 |
|---|---|---|
| **CPython 3.8** | `Modules/posixmodule.c` | `os.spawn*`/`os.exec*`/`os.waitpid` 的 Windows 实现 |
| CPython 3.8 | `PC/launcher.c` | **完整的命令行转义 `quote()` 实现**（可参考） |
| CPython 3.8 | `Modules/_winapi.c` | `CreateProcess` 的 CPython 封装（句柄继承） |
| **SQLite** | — | 无进程管理（不适用） |
| **libuv** | `src/win/process.c` | `uv_spawn`/`uv_process_kill` 的完整实现（含 Job Object） |
| libuv | `src/unix/process.c` | `fork`/`execvp` 侧对照 |

> **libuv 的 `win/process.c` 是最值得读的**：它完整处理了「命令行转义 + 句柄继承 +
> Job Object + 优雅终止 + 退出码」，而且 libuv 是**真正跨平台**的（`uv_spawn` 两边同签名）。

---

## 7. 本章状态

| 节 | 状态 |
|---|---|
| §0 结论 | ✅ |
| §1 `fork` 不可能性 | ✅ **完整**（语义定义/Windows 为什么没有/四种替代/六条差异/调用方适配/验证方法） |
| §2 `execve`/`waitpid`/`kill` | ✅（含命令行转义的三个规则、`GenerateConsoleCtrlEvent` 的三个限制） |
| §3 Job Object | ✅（比 POSIX 进程组更强的部分） |
| §4 Win7 | ✅（全部可用） |
| §5 本项目现状 | ✅（死代码 P0-2） |
| §6 索引 | ✅ |
| **待补** | libuv `win/process.c` 的逐行细节（未读） |
