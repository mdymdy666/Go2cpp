# 06 · 进程模型

> **覆盖**：`fork` / `vfork` / `execve` / `execvp` / `waitpid` / `kill` / `setsid` / `setuid` / `setrlimit` / `getpid` / 进程组
> **判定标准**：见 [`00-method.md`](00-method.md)
> **本章唯一一处「不可能等价」**是 `fork`（全文档共 15 项，见 [`13-equivalence-matrix.md`](13-equivalence-matrix.md) §2）。按 §3.3 的模板给出严格论证与替代方案。

---

## 0. 一页结论

| 能力 | Windows 等价 | 判定 |
|---|---|---|
| `getpid` | `GetCurrentProcessId()` | **等价** |
| `execve`/`execvp` | `CreateProcessW` + 命令行转义 | **近似等价**（需处理引号/环境块/句柄继承） |
| `waitpid` | `WaitForSingleObject` + `GetExitCodeProcess` | **近似等价**（退出码是单个 DWORD，无「被信号杀死」；见 §2.2） |
| `kill(SIGTERM)` | `GenerateConsoleCtrlEvent(CTRL_BREAK)` + 超时 `TerminateProcess` | **近似等价**（需目标进程有控制台） |
| `kill(SIGKILL)` | `TerminateProcess` | **近似等价**（无清理机会） |
| 进程组 | **Job Object**（`CreateJobObject` + `AssignProcessToJobObject`） | **近似等价**（比 POSIX 进程组更强） |
| `setsid` | `DETACHED_PROCESS` / `CREATE_NEW_PROCESS_GROUP` | **近似等价**（无会话概念） |
| `setuid`/`setgid` | **无等价** | **不可能等价**（显式拒绝） |
| `setrlimit` | **无等价**（Job Object 有部分限制） | **不可能等价**（部分可由 Job Object 覆盖；显式拒绝） |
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

### 2.5 libuv 的 `win/process.c` 做法（逐行）

> **依据**：libuv 1.53 `src/win/process.c`（1488 行全文 `read` 核验）、`src/win/process-stdio.c:169/416`。行号均为该文件内行号。

**（1）命令行转义 `quote_cmd_arg`（`process.c:448`）** —— 比 §2.1 的三条规则更细，源码有 **4 个出口**：

| 输入 | 输出 | 依据 |
|---|---|---|
| 空串 | `""` | `:454` 空参数必须给一对引号，否则会被相邻参数吞掉 |
| 不含空格/制表符/双引号 | **原样**（不加引号） | `:461` `wcspbrk(source, L" \t\"")` 为 NULL |
| 含空白但**不含** `"` 与 `\` | 整体加一对引号 | `:468-477` |
| 含 `"` 或 `\` | 逐字符转义 + 整体加引号 | `:498-517` |

**逐字符规则**（`:502-513`，**从后往前**扫、写完后 `_wcsrev`）：遇到 `\` 且「刚写过的也是 `\`」（`quote_hit`）→ **补一个 `\`**；
遇到 `"` → 补 `\` 并置 `quote_hit = 1`；其他 → `quote_hit = 0`。源码自带 7 组样例（`:482-495`）可直接当验收用例：
`hello"world` → `"hello\"world"`、`hello\"world` → `"hello\\\"world"`、`hello world\` → `"hello world\\"`。
`make_program_args`（`:521`）先按「每字符都可能被转义」**预留 `2×len + 2N + 1`**（`:549`），再逐个转义，
参数间空格分隔（`:586`）；`UV_PROCESS_WINDOWS_VERBATIM_ARGUMENTS` 时整段原样拷贝（`:577-580`）。

**（2）环境块 `make_program_env`（`:648`）**：`required_vars`（`:50-62`）列出**必须补齐**的 11 个键
（`HOMEDRIVE/HOMEPATH/LOGONSERVER/PATH/SYSTEMDRIVE/SYSTEMROOT/TEMP/USERDOMAIN/USERNAME/USERPROFILE/WINDIR`）——
POSIX 的 `envp` 可以任意精简，**Windows 不行**：环境块缺 `SystemRoot` 时子进程里 `LoadLibrary` 找系统 DLL 会失败。
其余要点：`env_strncmp`（`:603`）做大小写不敏感去重、`qsort_wcscmp`（`:625`）排序（Windows 要求环境块有序）、
UTF-8→UTF-16 后拼 `\0` 分隔 + `\0\0` 结尾。

**（3）句柄继承 `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`（`:1048-1095`）**：

```c
startup.StartupInfo.cb = sizeof(startup);                     // 必须是 sizeof(STARTUPINFOEXW)
InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size);    // 先问大小，再分配、再初始化
UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                          handle_list, n * sizeof(HANDLE), NULL, NULL);
startup.lpAttributeList = attr_list;
CreateProcessW(..., TRUE /* bInheritHandles */, EXTENDED_STARTUPINFO_PRESENT | ..., &startup.StartupInfo, &info);
```

**关键**：`bInheritHandles = TRUE` **不等于**「继承所有可继承句柄」——带 `HANDLE_LIST` 后**只继承列表里那 n 个**。
libuv 注释（`:1048-1051`）写明动机：关掉「并发 `uv_spawn` 时 A 的 stdio 句柄泄漏进 B 的子进程」的竞态。
列表来自 `uv__stdio_create`（`process-stdio.c:169`）产出的 stdio buffer，只收非 `INVALID_HANDLE_VALUE` 的句柄（`:1066-1070`）。

> **纠正**：`uv__process_init_stdio` 在 libuv 里**不存在**（本章旧索引的笔误）。stdio 的函数是
> `process-stdio.c:169` `uv__stdio_create` 与 `:416` `uv__stdio_handle`，句柄经 `STARTUPINFO.cbReserved2/lpReserved2` 传给子进程 CRT。

**（4）Job Object：全局一个 + `KILL_ON_JOB_CLOSE`（`:69`、`:1149-1167`）**
`uv__init_global_job_handle`（`:69`，`uv_once` 只初始化一次）建**不可继承**的全局 job，限制位
`BREAKAWAY_OK | SILENT_BREAKAWAY_OK | DIE_ON_UNHANDLED_EXCEPTION | KILL_ON_JOB_CLOSE`（`:92-96`）。两个设计点值得抄：
- **`KILL_ON_JOB_CLOSE`**：父进程退出 → 句柄关闭 → 内核杀光 job 内所有进程（**防孤儿**，比 `PR_SET_PDEATHSIG` 更强）；
- **`SILENT_BREAKAWAY_OK`**：只影响**显式加入**的子进程，**子进程再 spawn 的孙进程不受限**——
  这样 Win8 之前（不支持嵌套 job）也不会剥夺子进程的 job 控制能力（`:77-83` 有完整解释）。

`uv_spawn:1149` 只对**非 `UV_PROCESS_DETACHED`** 的进程 assign；失败且错误为 `ERROR_ACCESS_DENIED` 时
**吞掉错误继续**（`:1152-1166`，注释：否则「在 job 控制下运行的程序将完全无法 spawn」）。

**（5）「优雅终止」：libuv 根本不做——`uv__kill` 一律 `TerminateProcess`（`:1241`）**

> **最容易误传的一条**：很多人以为 libuv 用 `GenerateConsoleCtrlEvent` 给子进程发 Ctrl-C——**它不发**。源码依据见下。

| `signum` | 行为 | 依据 |
|---|---|---|
| `SIGQUIT`/`SIGTERM`/`SIGKILL`/`SIGINT` | **无条件 `TerminateProcess(handle, 1)`** | `:1375-1386`，注释原文「Unconditionally terminate the process. On Windows, killed processes normally return 1.」 |
| `0` | **健康检查**：`GetExitCodeProcess != STILL_ACTIVE` → `UV_ESRCH`；再 `WaitForSingleObject(0)` 兜底 | `:1416-1436` |
| 其他 | `UV_ENOSYS` | `:1438-1440` |

- `SIGQUIT` 额外写 **minidump**（`:1253-1373`）：读 `HKLM\...\Windows Error Reporting\LocalDumps` 的 `DumpFolder`，
  用 `MiniDumpWithFullMemory` 写 `<name>.<pid>.dmp`，写失败则 `FILE_DISPOSITION_INFO{DeleteOnClose}` 删掉半成品；
- `TerminateProcess` 返回 `ERROR_ACCESS_DENIED` 时不能直接报错（进程可能已退出）：先 `GetExitCodeProcess` 判
  `!= STILL_ACTIVE`，再 `WaitForSingleObject(h, 0) == WAIT_OBJECT_0`，任一成立返回 `UV_ESRCH`（`:1391-1411`）；
- `uv_kill(pid, sig)`（`:1463`）用 `OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_INFORMATION | SYNCHRONIZE)`，
  `pid == 0` 取 `GetCurrentProcess()`；`uv_process_kill`（`:1445`）先查 `UV_HANDLE_ESRCH`。

> **对本项目的含义**：libuv 的选择是「**宁可硬杀，不做优雅**」——`GenerateConsoleCtrlEvent` 要求目标有控制台、且不能点名单个进程组。
> 本项目要「先礼后兵」**不能照抄**：按 §2.3 加「命名事件 / IPC 退出请求 + 超时 `TerminateProcess`」，把 libuv 这段当**超时之后的兜底**。

**（6）`uv_spawn` 的错误路径：单出口 + 「先杀再回头」（`:899`）**
两个标签收口：`done:` 做 `uv_translate_sys_error(err)`（`:1212-1213`）；`done_uv:` 释放全部临时缓冲
（`application/application_path/arguments/cwd/env/alloc_path`）+ `DeleteProcThreadAttributeList`（`:1223-1228`）
+ `uv__stdio_destroy`（`:1231-1235`）。三个易漏点：

1. **先挂起再 assign job**：`DETACHED_PROCESS` 分支额外加 `CREATE_SUSPENDED`（`:1129`），`AssignProcessToJobObject`
   成功后才 `ResumeThread`（`:1169-1175`）——否则子进程可能在入 job 前就跑飞；
2. **`ResumeThread` 失败要先 `TerminateProcess(info.hProcess, 1)` 再 `goto done`**（`:1170-1174`）——
   此时进程已创建但还挂着，不杀就是孤儿；
3. **`CreateProcessW` 成功后到 `RegisterWaitForSingleObject` 之间的失败走 `uv_fatal_error`**（`:1193-1199`），
   不返回错误码——注释 `:1177`「Spawn succeeded. Beyond this point, failure is reported asynchronously」：
   一旦创建成功，同步返回值必须是 0，否则调用方会去清理一个实际已存在的子进程。

---

## 2.6 完整代码骨架（可直接编译）

> **用途**：§2.1–§2.4 的语义已经定了，这里给出能直接抄进 `src/os/proc.cpp`（P0-2）的实现。
> **公共前置**：`#define WIN32_LEAN_AND_MEAN`、`#include <windows.h>`、`<vector>`、`<string>`；
> 链接 `kernel32.lib shell32.lib`（`CommandLineToArgvW` 在 shell32）。

### 2.6.1 `CreateProcessW` + 句柄继承（`STARTUPINFOEX` + `HANDLE_LIST`）

最低版本：`STARTUPINFOEX` + `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` = **Vista+（Win7 可用）**；`CreateProcessW` = WinNT 3.1。

```cpp
struct SpawnedProcess {
    HANDLE process = nullptr;   // 调用方必须 CloseHandle
    DWORD pid = 0;
};

// handles: 要继承的句柄（调用方已把它们创建为可继承，或在下面临时置位）。
// cmdline: **按值传**——CreateProcessW 会原地改写缓冲区，不能传 const wchar_t*。
bool SpawnWithHandles(std::wstring cmdline, const std::vector<HANDLE>& handles,
                      SpawnedProcess& out) {
    SIZE_T attr_size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);      // 阶段 1：问大小
    std::vector<BYTE> attr_buf(attr_size);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
    if (!::InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size)) return false;

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);          // 必须是 sizeof(STARTUPINFOEXW)，不是 sizeof(STARTUPINFO)
    si.lpAttributeList = attrs;
    bool ok = ::UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                          const_cast<HANDLE*>(handles.data()),
                                          handles.size() * sizeof(HANDLE),
                                          nullptr, nullptr) != FALSE;
    PROCESS_INFORMATION pi{};
    if (ok) {
        // bInheritHandles=TRUE **不等于**「继承所有可继承句柄」：给了列表就只继承列表里的
        ok = ::CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                              EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                              &si.StartupInfo, &pi) != FALSE;
    }
    ::DeleteProcThreadAttributeList(attrs);  // 成功失败都要删，否则泄漏
    if (!ok) return false;
    out.process = pi.hProcess;
    out.pid = pi.dwProcessId;
    ::CloseHandle(pi.hThread);               // 线程句柄用不到，立即关
    return true;
}
```

> `HANDLE_LIST` 的动机（libuv `process.c:1048-1051`）：避免并发 spawn 时 A 的 stdio 句柄泄漏进 B 的子进程。
> **注意**：列表里的句柄必须已 `bInheritHandle=TRUE`，否则 `CreateProcessW` 直接失败，不会「悄悄继承」。

### 2.6.2 命令行转义（微软三条规则 + 往返测试）

最低版本：`CommandLineToArgvW` Win2000+；转义规则本身与版本无关。

**三条规则**（逆 `CommandLineToArgvW`）：

1. 参数**为空串** → 输出 `""`（否则会被相邻参数吞掉）；
2. 不含空格/制表符/双引号 → **原样**输出；
3. 否则整体加引号；引号内 `\` 只在**紧邻 `"`** 时有转义意义 → 连续 n 个 `\` 后跟 `"` 输出 `2n+1` 个 `\` + `"`；**结尾**的 n 个 `\` 输出 `2n` 个。

```cpp
// 与 CommandLineToArgvW 互逆；等价于 libuv process.c:448 quote_cmd_arg / CPython list2cmdline。
std::wstring QuoteArg(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    if (arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;   // 无空白无引号 → 原样
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') { ++backslashes; continue; }          // 先记账，看后面跟什么
        if (c == L'"') { out.append(backslashes * 2 + 1, L'\\'); }
        else           { out.append(backslashes, L'\\'); }     // 反斜杠不在引号前 → 原样
        out.push_back(c);
        backslashes = 0;
    }
    out.append(backslashes * 2, L'\\');                       // 结尾反斜杠加倍，否则转义掉收尾引号
    out.push_back(L'"');
    return out;
}
```

**往返测试**（转义 → `CommandLineToArgvW` → 必须逐码元相等）：

```cpp
bool RoundTrip(const std::vector<std::wstring>& args) {
    std::wstring cmd = L"app.exe";   // argv[0] 必须固定：它对引号/反斜杠的解析与其余参数不同
    for (const auto& a : args) { cmd.push_back(L' '); cmd += QuoteArg(a); }
    int argc = 0;
    LPWSTR* argv = ::CommandLineToArgvW(cmd.c_str(), &argc);
    if (argv == nullptr) return false;
    bool ok = static_cast<std::size_t>(argc) == args.size() + 1;
    for (int i = 1; ok && i < argc; ++i) ok = args[static_cast<std::size_t>(i - 1)] == argv[i];
    ::LocalFree(argv);                                        // 必须 LocalFree，不能 delete[]
    return ok;
}
```

> **实测发现（2026-11-09，MinGW 8.1 + Win10）**：把待测参数直接当 `argv[0]` 时，
> `say "hi"` 这一组**误判为失败**——`CommandLineToArgvW` 对 **argv[0] 有特殊解析规则**
> （MSDN：第一个参数被当作程序名，不按其余参数的引号规则处理）。**必须固定一个简单 `argv[0]`**，
> 从 `argv[1]` 开始比对；修正后 8/8 全过（含中文、emoji、结尾反斜杠、空串、单反斜杠）。

| # | 输入（单个参数） | `QuoteArg` 输出 | 为什么必须测 |
|---|---|---|---|
| 1 | `C:\Program Files\app.exe` | `"C:\Program Files\app.exe"` | 空格 |
| 2 | `say "hi"` | `"say \"hi\""` | 内嵌双引号 |
| 3 | `C:\path\` | `"C:\path\\"` | 结尾反斜杠不能吃掉收尾引号 |
| 4 | `中文 参数` | `"中文 参数"` | UTF-16 逐码元 |
| 5 | `emoji 😀` | `"emoji 😀"` | 代理对不被拆 |
| 6 | 空串 | `""` | 解析回 **1 个空参数**，不是 0 个 |
| 7 | `\`（单个反斜杠） | `"\\"` | 最短的加倍用例 |

> **不要自己发明规则**：验收就靠这张表 + `RoundTrip`；`argc` 相等与逐项相等两条断言缺一不可。
> libuv `process.c:482-495` 自带 7 组等价样例（`hello"world` → `"hello\"world"` 等），可直接并进这张表。

### 2.6.3 Job Object（`KILL_ON_JOB_CLOSE`）

最低版本：`CreateJobObject`/`AssignProcessToJobObject` Win2000+；`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` **Vista+（Win7 可用）**。

```cpp
class Job {
public:
    ~Job() { if (handle_ != nullptr) ::CloseHandle(handle_); }   // 关闭句柄 = 杀光 job 内进程
    bool Create() {
        handle_ = ::CreateJobObjectW(nullptr, nullptr);          // 匿名 job
        if (handle_ == nullptr) return false;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        return ::SetInformationJobObject(handle_, JobObjectExtendedLimitInformation,
                                         &info, sizeof(info)) != FALSE;
    }
    // Win7 不支持嵌套 job：目标已在别的 job（VS 调试器/任务计划）里时会 ERROR_ACCESS_DENIED。
    // 按 libuv process.c:1152-1166：吞掉该错误继续跑，只记日志。
    bool Assign(HANDLE process) {
        return ::AssignProcessToJobObject(handle_, process) != FALSE ||
               ::GetLastError() == ERROR_ACCESS_DENIED;
    }
private:
    HANDLE handle_ = nullptr;
};
```

> **先挂起再 assign**：`CREATE_SUSPENDED` 创建 → `Assign` → `ResumeThread`；否则子进程可能在入 job 前就跑飞（libuv `process.c:1129`、`:1169-1175`）。

### 2.6.4 优雅终止（命名事件 + 超时 `TerminateProcess`）

最低版本：`CreateEventW`/`SetEvent`/`WaitForSingleObject` Win2000+（**Win7 可用**）。这正是 §2.5 里 libuv **没做**的那半截。

```cpp
// 顺序铁律：CreateEvent 必须在 CreateProcess **之前**，否则子进程 OpenEvent 可能扑空。
std::wstring StopEventName(DWORD pid) { return L"Local\\go2cpp.stop." + std::to_wstring(pid); }

// 父进程侧
class GracefulStop {
public:
    explicit GracefulStop(DWORD child_pid)
        : event_(::CreateEventW(nullptr, TRUE /*手动重置*/, FALSE,
                                StopEventName(child_pid).c_str())) {}
    ~GracefulStop() { if (event_ != nullptr) ::CloseHandle(event_); }
    // true = 子进程自己退了；false = 超时后已 TerminateProcess（退出码 1）
    bool RequestAndWait(HANDLE child, DWORD timeout_ms) {
        if (event_ == nullptr) return false;
        ::SetEvent(event_);                                   // 子进程醒来后自己清理
        if (::WaitForSingleObject(child, timeout_ms) == WAIT_OBJECT_0) return true;
        ::TerminateProcess(child, 1);                         // 兜底（同 libuv process.c:1375）
        ::WaitForSingleObject(child, INFINITE);               // 等内核回收，防 pid 复用竞态
        return false;
    }
private:
    HANDLE event_ = nullptr;
};

// 子进程侧（入口处）
void ChildWaitForStop() {
    HANDLE stop = ::OpenEventW(SYNCHRONIZE, FALSE,
                               StopEventName(::GetCurrentProcessId()).c_str());
    if (stop == nullptr) return;                              // 父进程没建 → 不接受优雅停止
    if (::WaitForSingleObject(stop, 30'000) == WAIT_OBJECT_0) { /* 执行清理 */ }
    ::CloseHandle(stop);
}
```

> **三个必须写进注释的点**：① 事件名带 pid 防串台；② `Local\` 是会话命名空间，多会话/服务下不会被别的会话抢名；
> ③ 子进程 `OpenEvent` 失败**不是错误**——父进程可能压根没打算优雅停，此时退化为「等被杀」。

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
| `src/os/proc.cpp:2451-2462` | Windows 分支现在是**非空替身**：`DefaultProcessBackend()` 返回非空对象、所有操作返回 `kUnsupported`（`:2453-2457` 自述）；Linux 部分仍是活实现 | **已收口**：不再是「空 TU / 7 行占位」；仍不提供真进程创建 |
| ~~`src/os/proc.cpp:919` 起的 `CreateProcessW` 实现~~ | **✅ 已移出**：实现现在在 `src/os/proc_win.cpp`（394 行、11 处 `CreateProcessW`），由 `cmake/Go2CppModules.cmake:322-327` 的 `$<PLATFORM_ID:Windows>` 编入 `go2cpp_os`（**不是 `:299`**，那行是 http2 源文件）；`proc.cpp:12-14` 注释亦已更新 | **剩余工作是「接线」**：Windows 上 `DefaultProcessBackend()` 仍返回「全操作 kUnsupported」的替身（`proc.cpp:2453-2457`），`Process`/`Run` **有符号但不工作**——不是「缺符号」 |
| `QuoteArg`/cmdline 构造 | 同上，在死代码区 | **必须移出** |
| `os/pool.cpp:419` | 依赖 `fork` | 需改 `CreateProcess` |
| `media/audio.cpp:512` | 依赖 `fork` | 需改 |

> **P0-2 状态更新（2026-11-11）**：**「移出死代码」已完成**（见上表第二行）。**仍待完成的是「接线」**——`DefaultProcessBackend()` 及其 5 个纯虚函数（`Spawn`/`Wait`/`Kill`/`Query`/`Alive`）在 Windows 上仍是空的。
> 另：「`os` 整层空 TU」的说法也不准确——`proc.cpp` 是 2460 行的活 Linux 实现，空的是 `file.cpp`/`dir.cpp`/`shm.cpp`/`pty.cpp`/`mq.cpp` 这几个 TU。
> 文档层面已记录，代码层面待重做。

---

## 6. 参考项目索引

| 项目 | 文件:函数 | 内容 |
|---|---|---|
| **CPython 3.8** | `Modules/posixmodule.c` | `os.spawn*`/`os.exec*`/`os.waitpid` 的 Windows 实现 |
| CPython 3.8 | `PC/launcher.c` | **完整的命令行转义 `quote()` 实现**（可参考） |
| CPython 3.8 | `Modules/_winapi.c` | `CreateProcess` 的 CPython 封装（句柄继承） |
| **SQLite** | — | 无进程管理（不适用） |
| **libuv** | `src/win/process.c:899` `uv_spawn` / `:1445` `uv_process_kill` | 进程创建 + 句柄继承 + 全局 Job Object（§2.5 逐行） |
| libuv | `src/unix/process.c` | `fork`/`execvp` 侧对照 |

> **libuv 的 `win/process.c` 是最值得读的**：它完整处理了「命令行转义 + 句柄继承 +
> Job Object + 退出码」，而且 libuv 是**真正跨平台**的（`uv_spawn` 两边同签名）。
> **但它不做优雅终止**：`uv__kill` 对 `SIGTERM`/`SIGINT` 一律 `TerminateProcess`（§2.5），
> 「先礼后兵」那半截必须本项目自己补，**不能从 libuv 抄**。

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
| §2.5 libuv `win/process.c` | ✅ **已补**（§2.5：`quote_cmd_arg` 四层规则 / `HANDLE_LIST` 只继承 n 个句柄 / 全局 Job（`KILL_ON_JOB_CLOSE`）/ **libuv 不发 Ctrl-C**（一律 `TerminateProcess`）/ 单出口错误路径） |
| §2.6 完整代码骨架 | ✅ **已补**（`CreateProcessW`+`HANDLE_LIST` 句柄继承 / 命令行转义 + 7 组往返用例 / Job Object（`KILL_ON_JOB_CLOSE` + Win7 非嵌套降级）/ 命名事件优雅终止 + 超时兜底） |

> **2026-11-11 修正说明**：本页原称「`os/proc.cpp` 是空 TU / 死代码」，
> 经核实**不准确**：`proc.cpp` 是 2460 行的**活 Linux 实现**；Windows 分支才是 7 行占位。
> `CreateProcessW` 已移出到 `proc_win.cpp`（394 行，已编入构建），
> 但**接线（`DefaultProcessBackend`）仍未完成**。
>
> 同一错误结论还出现在：`13-equivalence-matrix.md` #28/#29/#30、
> `14-verification-playbook.md:475`、`AUDIT-LOG.md:65`、
> `platform_diff_code/by-module/os.md §23.2` —— **下一轮统一修正**。
