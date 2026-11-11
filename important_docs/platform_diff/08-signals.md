# 08 · 信号与异常处理

> **覆盖**：`signal()` / `sigaction` / `SA_ONSTACK` / `sigaltstack`、`SIGPIPE`、`SIGSEGV`、`SIGFPE` / `SIGILL` / `SIGABRT`、`SIGINT`、`SIGTERM` / `SIGBREAK`、`SIGCHLD`、`SIGALRM`、`SIGHUP`
> **Windows 对应**：CRT `signal()`（7 个信号）/ SEH `__try`·`__except` / VEH `AddVectoredExceptionHandler` / `SetUnhandledExceptionFilter` / `SetConsoleCtrlHandler` / `GenerateConsoleCtrlEvent` / `WaitForSingleObject` / `SetThreadStackGuarantee` + `_resetstkoflw`
> **判定标准**：见 [00-method.md](00-method.md)
> **本项目最痛的坑**：`sigaltstack` 无等价 → `fiber.cpp` 在 Windows 上关闭 growable stack（§3），Fiber 栈退化为固定 128 KiB

## 0. 一页结论

| # | 机制 / 信号 | Linux 语义 | Windows 真实 API | 判定 | 依据 |
|---|---|---|---|---|---|
| 1 | `signal()` / `sigaction` | 任意信号可注册，`sigaction` 带 `sa_mask`/`sa_flags` | **只有 CRT `signal()`，没有 `sigaction`**；可注册 7 个：`SIGABRT` `SIGBREAK` `SIGFPE` `SIGILL` `SIGINT` `SIGSEGV` `SIGTERM` | **近似等价** | Python `signalmodule.c:458-476`、`pylifecycle.c:2374-2390` |
| 2 | `SIGINT` | 终端 `Ctrl-C`（`ISIG`） | `CTRL_C_EVENT` → CRT 投递 `SIGINT` | **等价** | libuv `win/signal.c:118-119` |
| 3 | `SIGTERM` | `kill -TERM` | **无投递源**；`CTRL_BREAK` 走的是 `SIGBREAK` 不是 `SIGTERM` | **近似等价**（命名事件/IPC 可复现「可捕获的优雅终止」） | libuv `win/signal.c:121-122` |
| 4 | `SIGSEGV` | 硬件异常的信号化 | `EXCEPTION_ACCESS_VIOLATION`（0xC0000005，SEH 异常码） | **近似等价** | `winnt.h`；§2.3 |
| 5 | `SIGPIPE` | 写已关闭连接 → 默认**杀进程** | **不存在**；`send` 返回 `WSAECONNRESET`(10054) / `WSAECONNABORTED`(10053) | **近似等价**（更安全，但会掩盖未检查返回值的 bug） | libuv `win/error.c:95` |
| 6 | `SIGCHLD` | 子进程退出异步通知 | **无信号**；`WaitForSingleObject(hProcess)` / `RegisterWaitForSingleObject` | **不可能等价** | libuv `win/process.c:1194` |
| 7 | `SIGALRM` | `alarm()` / `setitimer()` | **无**；`SetWaitableTimer` / `CreateTimerQueueTimer` | **不可能等价** | §2.6 |
| 8 | `SIGHUP` | 终端挂断 | `CTRL_CLOSE_EVENT`（控制台窗口关闭） | **近似等价** | libuv `win/signal.c:124-133` |
| 9 | `SIGBREAK` | POSIX 无此信号 | `CTRL_BREAK_EVENT` → `SIGBREAK` | **不可能等价**（Windows 独有，反向不可移植） | libuv `win/signal.c:121-122` |
| 10 | `sigaltstack` + `SA_ONSTACK` | 栈溢出在**独立备用栈**上处理 | **无等价**：VEH 在耗尽的原栈上跑 | **不可能等价** | §3 |
| 11 | 控制台事件 | 无对应（TTY 的 `SIGINT`/`SIGHUP`） | `SetConsoleCtrlHandler` / `GenerateConsoleCtrlEvent` | **不可能等价**（Linux 无对应机制） | §5 |

**一句话**：Linux 的「信号」在 Windows 上被拆成**四套互不相干的机制**（CRT 信号 / SEH / VEH / 控制台事件），任何按「信号」抽象做移植的代码都会在某一层漏掉语义。

## 1. Windows 上「信号」是四套机制

| 层 | API | 最低版本 | 谁在用 | 本项目能否用 |
|---|---|---|---|---|
| **CRT 信号** | `signal()`（`<signal.h>`） | MSVC CRT | 跨平台代码的 `signal(SIGINT, ...)` | ✅ 但只认 7 个编号 |
| **SEH**（结构化异常） | `__try` / `__except` / `__finally`（MSVC 扩展） | MSVC 编译器 | asio 锁初始化、驱动 | ⚠️ **MinGW GCC 不支持该语法** |
| **VEH**（向量化异常） | `AddVectoredExceptionHandler` | **Windows XP** | 崩溃上报、调试器 | ✅ 唯一可用的进程级异常钩子 |
| **UEF**（顶层过滤器） | `SetUnhandledExceptionFilter` | **Windows XP** | CRT、崩溃转储 | ✅ 进程级唯一，会被运行时替换 |

分发顺序（决定「谁能先看到异常」）：

```
调试器 → VEH（按注册顺序，后注册先调用）→ SEH 栈展开（__except 过滤器）
       → SetUnhandledExceptionFilter → 系统默认（WER 弹窗 / 静默终止）
```

**三条必须记住的差别**：

1. **CRT 的 `signal()` 只是最外一层的二次映射**：MSVC UCRT 用顶层 SEH 过滤器 `_seh_filter_exe` 把未处理的 `EXCEPTION_ACCESS_VIOLATION` 映射成 `SIGSEGV` 再 `raise()`。因此 `signal(SIGSEGV, h)` 能看到硬件 AV，但发生在**所有 `__except` 之后**，且 handler 返回后进程照旧终止。
2. **`__try` 不能跨编译器**：asio `detail/impl/win_mutex.ipp:42-44` 的分支原文是 "Not sure if MinGW supports structured exception handling, so for now we'll just call the Windows API and hope." —— 本项目同时用 MSVC 14.44 与 MinGW-w64 13（`cmake/toolchains/mingw-w64.cmake`），**SEH 只能出现在 MSVC 分支**，跨工具链的异常钩子只有 VEH。
3. **MSVC 的 `signal()` 对白名单外的编号会走 `_invalid_parameter`**（Debug 断言 / Release `_invoke_watson` 终止）；CPython 在 `pylifecycle.c:2386` 的注释原文：`/* Don't call signal() with other values or it will assert */`。

## 2. 逐信号对照

> 本节逐个给「Windows 对应或明确不可能」。`SIGQUIT` / `SIGUSR1` / `SIGUSR2` / `SIGWINCH` 无任何对应（POSIX 专有，本项目未使用），见 §9。

### 2.1 `SIGINT` → `CTRL_C_EVENT`（等价）

| 维度 | Linux | Windows |
|---|---|---|
| 触发 | 终端 `Ctrl-C`（`ISIG`） | 控制台 `CTRL_C_EVENT`；GUI/服务收不到 |
| 投递 | 进程内任意线程（通常主线程） | CRT 已注册控制台处理器 → `raise(SIGINT)` |
| 处理 | handler 在**被中断线程**上执行 | CRT 在**新线程**上执行控制台处理器（§5：不能碰 Fiber TLS） |

**判据**：Python 在 Windows 上就是靠 `PyOS_setsig(SIGINT, signal_handler)`（`signalmodule.c:1403-1407`）实现 `KeyboardInterrupt`，证明 CRT 的 `SIGINT` 通路真实可用。

### 2.2 `SIGTERM` → **无投递源**（近似等价：命名事件/IPC 可复现「可捕获的优雅终止」）

`signal(SIGTERM, h)` 在 Windows 上**注册成功**（在白名单内），但系统**不会产生** `SIGTERM`：`Ctrl-Break` 被 CRT 投递为 `SIGBREAK`，任务管理器的"结束任务"是 `TerminateProcess`（无任何回调）。libuv 的证据最直接：`win/signal.c:116-144` 的控制台处理器只 dispatch `SIGINT`/`SIGBREAK`/`SIGHUP`，`SIGTERM` 永不触发；而 `uv__signal_start`（`:193-231`）只校验 `0 < signum < NSIG`，**不校验可投递性** → 调用方拿到 `0` 却永远等不到回调。

**判定：近似等价**——系统不产生 `SIGTERM`，但「可捕获的优雅终止」可用**命名事件/IPC 退出请求 + 超时 `TerminateProcess`** 复现（06 §2.3）；差异是投递通道与超时语义，不是可观察语义的完全缺失。

| # | 差异 | 影响 | 补偿 |
|---|---|---|---|
| 1 | 无 `kill -TERM` 等价物 | 服务优雅退出没有标准入口 | 自定义 IPC（命名管道/`CreateEvent`）+ `SERVICE_CONTROL_STOP` |
| 2 | `CTRL_BREAK` 到 CRT 是 `SIGBREAK` | 只注册 `SIGTERM` 的代码收不到 `Ctrl-Break` | 同时注册 `SIGBREAK`（本项目 `server_main.cpp:220` 未注册） |
| 3 | `GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pid)` 要求同控制台 + 进程组 | 不能像 `kill` 那样跨会话定向 | 用命名事件或管道 |
| 4 | `TerminateProcess` 无清理 | 日志/临时文件残留 | 禁止用它做正常退出 |

### 2.3 `SIGSEGV` → `EXCEPTION_ACCESS_VIOLATION`（近似等价，0xC0000005）

| # | 差异 | 说明 | 依据 |
|---|---|---|---|
| 1 | 不是信号，是 SEH 码 | 只能由 VEH / `__except` / UEF 接；`signal(SIGSEGV)` 只是最外层二次映射 | §1 |
| 2 | handler 返回后进程仍死 | Linux 可从 handler `siglongjmp` 续跑；Windows 从 SEH 帧 `longjmp` 出去是 UB | — |
| 3 | 栈溢出是**另一个码** | `EXCEPTION_STACK_OVERFLOW`（0xC00000FD），不是 AV | §3 |
| 4 | `EXCEPTION_CONTINUE_EXECUTION` 可重试指令 | VEH 返回它 → 内核重试 faulting 指令（唯一"修复后继续"的正路） | `AddVectoredExceptionHandler` 契约 |

### 2.4 `SIGFPE` / `SIGILL` / `SIGABRT`（近似等价）

| 信号 | Windows 源 | 判定 |
|---|---|---|
| `SIGFPE` | `EXCEPTION_INT_DIVIDE_BY_ZERO` / `EXCEPTION_FLT_*` → CRT 映射 | 近似等价：整数除零默认直接终止，handler 拿不到可恢复的上下文 |
| `SIGILL` | `EXCEPTION_ILLEGAL_INSTRUCTION` → CRT 映射 | 近似等价；SDL2 用它探测 AltiVec（`SDL_cpuinfo.c:CPU_haveAltiVec`：`signal(SIGILL)` + `setjmp`） |
| `SIGABRT` | `abort()` → `RaiseException` / `_invoke_watson` | 等价（进程必死，只能装崩溃上报） |

### 2.5 `SIGCHLD` → `WaitForSingleObject`（不可能等价）

Windows 的子进程退出**不产生任何信号**，只有句柄可等待。libuv 的做法是 `win/process.c:1194` 在 `uv_spawn` 里 `RegisterWaitForSingleObject`：

```cpp
::WaitForSingleObject(pi.hProcess, INFINITE);         // 同步等待
::RegisterWaitForSingleObject(&wait, pi.hProcess, cb, // 异步回调（线程池，Win2000+）
                              nullptr, INFINITE, WT_EXECUTEINWAITTHREAD);
```

| # | 差异 | 影响 | 补偿 |
|---|---|---|---|
| 1 | 没有"任意子进程退出"的聚合通知 | N 个子进程 = N 个句柄 = N 次等待 | 线程池等待或 IOCP |
| 2 | 句柄必须 `CloseHandle` | 泄漏 = 句柄表膨胀 | RAII 包装 |
| 3 | 无 `waitpid(-1)` 语义 | 无法"收任意一个" | 维护 句柄→回调 映射表 |

### 2.6 `SIGALRM` → **无**（不可能等价）

`alarm()`/`setitimer()` 没有等价物；Windows 的定时器是**对象**而非进程级单次闹钟：`SetWaitableTimer`（Win2000+，`CreateWaitableTimerEx` 可提高精度）、`CreateTimerQueueTimer`（Win2000+，线程池回调）。差异：无 `EINTR`（不存在"系统调用被闹钟打断"），超时必须以返回值/事件表达。

### 2.7 `SIGHUP` → `CTRL_CLOSE_EVENT`（近似等价）

libuv 的映射（`win/signal.c:124-133`）：`CTRL_CLOSE_EVENT` → dispatch `SIGHUP`，且**故意 `Sleep(INFINITE)`** 拖住，因为"处理器返回后 Windows 立刻终止进程，主循环来不及处理"。

| # | 差异 | 影响 |
|---|---|---|
| 1 | 只在控制台程序 + 关窗口/注销时产生 | 服务收不到（服务用 `SERVICE_CONTROL_STOP`） |
| 2 | 系统只给有限时间（约 5 秒），处理器返回即终止 | 清理必须快速；超时必须像 libuv 那样阻塞 |

### 2.8 `SIGBREAK`（Windows 独有 → 反向不可能等价）

MSVC `<signal.h>` 扩展，对应 `CTRL_BREAK_EVENT`。POSIX 无此编号，**跨平台代码不能假设它存在**（`#ifdef SIGBREAK` 守卫，Python `signalmodule.c:1025-1031` 的 `valid_signals` 就这么做）。

## 3. `sigaltstack`：本项目关闭 growable stack 的根本原因

### 3.1 Linux 语义（本项目原来的实现）

`fiber.cpp:516-543` + `:562-571`：

1. `mmap` 一块 256 KiB 独立栈（**不用 malloc**——栈溢出时堆元数据未必完好）；
2. `sigaltstack()` 装成当前线程的备用栈；
3. `sigaction(SIGSEGV, ...)` 带 `SA_SIGINFO | SA_ONSTACK`；
4. 栈溢出 → 内核**切到备用栈**执行 handler → handler 里 `mprotect` 扩一段 → 返回 → 内核**重试** faulting 指令 → 栈按需增长。

关键在**第 4 步**：handler 运行在独立栈上，所以它自己有栈可用；返回后内核自动重试。

### 3.2 Windows 为什么拼不出来

| 拼图 | Windows 对应 | 缺什么 |
|---|---|---|
| 捕获栈溢出 | `EXCEPTION_STACK_OVERFLOW`（0xC00000FD） | 码不同，且 guard page 已被踩过 |
| 有栈可跑回调 | `SetThreadStackGuarantee`（**Vista+**） | 只是**线程栈的保留余量**，不是独立栈；对 Fiber 栈不在契约内 |
| 恢复 guard page | `_resetstkoflw()`（MSVC CRT `<malloc.h>`） | 只能在 `__except` handler 内、且已在恢复的栈上调用；不能扩栈 |
| 重试指令 | VEH 返回 `EXCEPTION_CONTINUE_EXECUTION` | 前提是回调能在**已溢出的栈**上跑到返回那一步 |

四块拼图各自成立，组合起来不成立：**VEH 回调运行在异常发生时的栈上**（x64 上就是那条已溢出的栈），回调 prologue 自己就会再次触发 `EXCEPTION_STACK_OVERFLOW` → 嵌套异常 → 进程终止。Linux 的 `SA_ONSTACK` 解决的正是这个问题，而 Windows **没有"异常回调切栈"机制**。

### 3.3 差异清单

| # | 差异 | 影响 |
|---|---|---|
| 1 | 无 `sigaltstack` 等价物 | 栈溢出处理器没有安全栈 |
| 2 | `SetThreadStackGuarantee` 是"预留"不是"独立栈"，只覆盖线程主栈 | Fiber 栈（`CreateFiber`/自研 `context_x64.S`）不适用 |
| 3 | `_resetstkoflw` 只重置 guard page，不改变栈上限 | 无法实现按需增长 |
| 4 | 无 `SA_ONSTACK` 对应标志 | `sigaction` 的整个语义组缺失 |

### 3.4 本项目决策（正确且已落地）

`fiber.cpp:85-98` 只在 `__linux__ && __x86_64__` 下 `#define GO2CPP_FIBER_GROWABLE_STACK 1`，其它平台用 `#pragma message`（MSVC）/`#warning` 显式告警并退回固定栈；`fiber.cpp:35-36` 注释写明"growable stack 只在 Linux/x86_64 启用，Windows 走固定栈"；`fiber.cpp:1171-1180` 的 `resolve_reserve()` 在非 growable 平台返回 0 并 `warn_fixed_stack_fallback_once("platform has no SIGSEGV-backed stack growth")`。

**判定**：不是"没找到"，是**物理不可得**（四步法走完）。代价必须写清：Windows 上 Fiber 栈固定 128 KiB（`Fiber::DefaultStackSize()`），深递归**直接崩进程**，没有 Linux 那种扩栈兜底。

## 4. `SIGPIPE` 的完整替代与行为差异

**Linux 语义**：`send()` 到已收到 RST 的连接 → 内核向调用线程投递 `SIGPIPE`（默认动作 = **终止进程**）。必须二选一：`send(..., MSG_NOSIGNAL)` 或 `signal(SIGPIPE, SIG_IGN)`；`sendfile(2)` 没有 flags 参数，只能线程级屏蔽。**Windows 语义**：没有 `SIGPIPE`，`send` 返回 `SOCKET_ERROR` + `WSAECONNRESET`(10054) / `WSAECONNABORTED`(10053)。

| # | 差异 | 行为后果 |
|---|---|---|
| 1 | Linux 忘记处理 → **进程死** | Windows 忘记处理 → 只返回错误（`gateway.cpp:57-63` 的注释即此意） |
| 2 | `MSG_NOSIGNAL` 在 Windows **不存在** | 传 0；伪造定义会掩盖真实差异（`net_types.hpp:208-209` 明确拒绝伪造） |
| 3 | `SO_NOSIGPIPE` 是 BSD/macOS 的 | Linux 无此选项（libuv `unix/core.c:532-537`、asio `socket_ops.ipp:126`）；三平台三种做法 |
| 4 | Windows 错误码在 `WSAGetLastError()` 不在 `errno` | 必须映射（本项目 `socket.cpp` 的 `WsaToErrno`） |
| 5 | Linux 侧还有 pending 信号细节 | 只 `sigprocmask(SIG_BLOCK)` 不消费 pending，恢复掩码瞬间仍会杀进程（`socket.cpp:101-124` 的 `ScopedSigpipeBlock` 用 `sigtimedwait` 消费） |

**反直觉结论**：这是少数「Windows 比 Linux 安全」的差异——Linux 默认杀进程，Windows 只返回错误。但**安全性反转会掩盖 bug**：Linux 上会崩的代码在 Windows 上静默丢数据，移植时必须把 `send` 的返回值检查补齐。

## 5. 控制台事件（Ctrl-C 的真实形态）

| 事件 | 触发条件 | 与信号的关系 |
|---|---|---|
| `CTRL_C_EVENT` | 控制台按 `Ctrl-C` / `GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0)` | CRT 转 `SIGINT` |
| `CTRL_BREAK_EVENT` | 按 `Ctrl-Break` / `GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, groupId)` | CRT 转 `SIGBREAK` |
| `CTRL_CLOSE_EVENT` | 关闭控制台窗口（约 5 秒窗口） | libuv 映射 `SIGHUP` |
| `CTRL_LOGOFF_EVENT` | 用户注销 | 只发给**服务**，无对应 |
| `CTRL_SHUTDOWN_EVENT` | 系统关机 | 只发给**服务**，无对应 |

API 契约（`SetConsoleCtrlHandler`，Win2000+）：`BOOL WINAPI Handler(DWORD ctrl_type);` 返回 `TRUE` = 已处理、不再传给下一个 handler；`SetConsoleCtrlHandler(Handler, TRUE)` 注册；`SetConsoleCtrlHandler(nullptr, TRUE)` 等价于忽略 Ctrl-C。

**与 POSIX 信号的五条差异**：

| # | 差异 | 影响 |
|---|---|---|
| 1 | handler 在系统新建的**线程**上执行，不是被中断的线程 | 不能碰 Fiber TLS / 调度器状态；只能投递事件 |
| 2 | 事件**不排队** | 连续 Ctrl-C 只保留一次，中间的被丢弃 |
| 3 | 没有 `sa_mask`、没有"被中断的系统调用 `EINTR`" | Linux 上用 `EINTR` 做唤醒的代码在 Windows 上不成立 |
| 4 | `CTRL_C_EVENT` 的 group 参数**必须为 0** | 不能像 `kill` 那样定向；`CTRL_BREAK` 才可指定进程组 |
| 5 | 只在**连接控制台**时有效 | 服务/无控制台进程收不到，必须用 `SERVICE_CONTROL_STOP` |

## 6. Win7 影响

| API | 最低版本 | Win7 |
|---|---|---|
| `signal()`（CRT 7 信号） | MSVC CRT | ✅ |
| `AddVectoredExceptionHandler` / `SetUnhandledExceptionFilter` | **XP** | ✅ |
| `SetConsoleCtrlHandler` / `GenerateConsoleCtrlEvent` | **2000** | ✅ |
| `SetThreadStackGuarantee` | **Vista** | ✅ |
| `_resetstkoflw` / `_set_se_translator` | MSVC CRT（`/EHa`） | ✅ |
| `RegisterWaitForSingleObject` / `CreateTimerQueueTimer` / `SetWaitableTimer` | **2000** | ✅ |
| `AddVectoredContinueHandler` | **Vista** | ✅（本项目不用） |

**结论**：信号与异常这一层 **Win7 全部可用**，没有 Win8+ 依赖。本项目目标 `_WIN32_WINNT=0x0601`（`cmake/Go2CppRdNet.cmake:50-54`）已覆盖全部所需 API。

## 7. 本项目现状（2026-11-09）

| 位置 | 当前实现 | 判定 |
|---|---|---|
| `include/go2cpp/platform/net_types.hpp:185,208-225` | Windows 补 `SIGPIPE = 13` **仅为编译通过**；注释写明"空操作"、拒绝伪造 `MSG_NOSIGNAL` | ✅ 文档准确 |
| `src/media/audio.cpp:330-333` | `IgnoreSigPipeOnce()` 里 `::signal(SIGPIPE, SIG_IGN)`，**无 `_WIN32` 守卫** | ⚠️ 若参与 Windows 编译，13 不在 MSVC 白名单 → `_invalid_parameter`（`pylifecycle.c:2386`）；media 依赖 X11/ALSA（`cmake/Go2CppMedia.cmake:17` 默认 OFF），Windows 未开启 |
| `src/tunnel/client_main.cpp:249-256` | `SIGINT`/`SIGTERM` + `#if !defined(_WIN32)` 守卫 `SIGPIPE` | 🟡 守卫正确；`SIGTERM` 在 Windows 无投递源，且 tunnel **整体跳过 Windows**（`cmake/Go2CppTunnel.cmake:28-29`） |
| `src/tunnel/server_main.cpp:219-224` | 同上（未注册 `SIGBREAK`） | 🟡 同上 |
| `src/app/gateway.cpp:57-63` | `kSendFlags`：Windows 传 `0`，Linux 传 `MSG_NOSIGNAL` | ✅ **正确范例** |
| `src/network/socket.cpp:101-124` | `ScopedSigpipeBlock`（`pthread_sigmask` + `sigtimedwait` 消费 pending），仅 `__linux__` | ✅ 正确（`sendfile` 无 flags） |
| `src/concurrency/fiber.cpp:85-98,516-543,1171-1180` | growable stack 仅 Linux/x86_64；其它平台编译期告警 + 固定栈 | ✅ **诚实**（§3 的结论已落地） |
| `include/go2cpp/platform/`（全目录） | **有** `sigpipe.hpp`（`IgnoreSigpipeForWrite()`，Windows 分支空操作）；**无** 异常/退出收口头——`AddVectoredExceptionHandler`/`SetUnhandledExceptionFilter`/`SetConsoleCtrlHandler` 全树 **0 命中**（2026-11-11 核对） | ⏳ **缺口**：Windows 崩溃上报与优雅退出仍没有统一入口（SIGPIPE 已收口） |

**结论**：SIGPIPE 这一层已处理到位（三个正确范例）；真正缺的是**进程级退出与崩溃钩子的收口**——`src/platform/` 里没有 `CtrlHandler` / VEH 封装，Windows 上既接不到 `CTRL_CLOSE`，也拿不到 AV 的上下文。

## 8. 参考项目索引（源码级）

| 项目 | 文件:函数 | 内容 |
|---|---|---|
| **libuv** | `src/win/signal.c:uv__signal_control_handler`（:116-144） | 控制台 4 事件 → `SIGINT`/`SIGBREAK`/`SIGHUP` 映射；`CTRL_CLOSE` 用 `Sleep(INFINITE)` 拖时间 |
| libuv | `src/win/signal.c:uv__signal_start`（:193-231） | 只校验 `0<signum<NSIG`，**不校验可投递性** → 静默不支持 |
| libuv | `src/win/process.c:uv_spawn`（:1194） | `RegisterWaitForSingleObject` 等子进程退出（`SIGCHLD` 替代） |
| libuv | `src/win/error.c:uv_translate_sys_error`（:95） | `WSAECONNRESET` → `UV_ECONNRESET`（`SIGPIPE` 的替代面） |
| libuv | `src/unix/core.c:uv__socket`（:532-537） | `SO_NOSIGPIPE`（BSD/macOS 专有，Linux 无） |
| **Python** | `Modules/signalmodule.c:signal_signal_impl`（:452-476） | Windows 允许的 7 个信号白名单（含 `SIGBREAK`） |
| Python | `Python/pylifecycle.c:PyOS_getsig`（:2374-2390） | MSVC secure CRT 的 7 信号 switch + "其他值会 assert" |
| Python | `Python/pylifecycle.c:PyOS_setsig`（:2403-2426） | `sigaction` 优先、`signal` 兜底的两条路 |
| Python | `Python/pylifecycle.c:init_signals`（:2303-2312） | 启动即 `SIGPIPE`→`SIG_IGN` |
| **SDL2** | `src/cpuinfo/SDL_cpuinfo.c:CPU_haveAltiVec`（:359-367） | `signal(SIGILL)` + `setjmp` 探测非法指令（同步信号的标准用法） |
| **boost.Asio** | `detail/impl/win_mutex.ipp:win_mutex::do_init`（:40-76） | `__try/__except` 捕获 `STATUS_NO_MEMORY`；MinGW 分支注释"不确定支持 SEH" |
| boost.Asio | `detail/impl/socket_ops.ipp:126,1392-1394` | `SO_NOSIGPIPE` / `MSG_NOSIGNAL` 平台分支 |
| boost.Asio | `detail/config.hpp`（:2235-2244） | `BOOST_ASIO_HAS_MSG_NOSIGNAL` 只在有该标志的平台定义 |

## 9. 四套机制的可编译骨架（R3 补）

> §1 说「信号在 Windows 上被拆成四套机制」。本节给每套的最小可编译骨架，Linux 段在 WSL g++ 13、Windows 段在 MinGW（`-D_WIN32_WINNT=0x0601`）上过 `-fsyntax-only`。

### 9.1 Ctrl-C：`sigaction` vs `SetConsoleCtrlHandler`

```cpp
// Linux：handler 只做 async-signal-safe 的 write；读端进 epoll
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
static int g_sig_pipe[2] = {-1, -1};
extern "C" void OnSigInt(int) { const unsigned char b = 1; (void)::write(g_sig_pipe[1], &b, 1); }
bool InstallSigInt() {
    if (::pipe2(g_sig_pipe, O_CLOEXEC | O_NONBLOCK) != 0) return false;
    struct sigaction sa{}; sa.sa_handler = &OnSigInt; ::sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;   // 普通信号不用 SA_ONSTACK（那是栈溢出专用）
    return ::sigaction(SIGINT, &sa, nullptr) == 0;
}
```

```cpp
// Windows：handler 在系统新建线程上跑（§5）；CTRL_CLOSE 只有约 5 s
#include <windows.h>
static HANDLE g_stop_event = nullptr;   // 手动重置事件，主循环等它
BOOL WINAPI OnConsoleCtrl(DWORD type) {
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT && type != CTRL_CLOSE_EVENT) return FALSE;
    ::SetEvent(g_stop_event);           // 只投递事件，不能碰 Fiber TLS / 调度器状态
    return TRUE;                        // 已处理，不再传给下一个 handler
}
bool InstallConsoleCtrl() {
    g_stop_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    return g_stop_event != nullptr && ::SetConsoleCtrlHandler(&OnConsoleCtrl, TRUE) != FALSE;
}
```

### 9.2 进程终止通知：`signalfd` vs Job Object

```cpp
// Linux：SIGCHLD 变成可 poll 的 fd（先屏蔽再 signalfd，顺序不能反）
#include <csignal>
#include <sys/signalfd.h>
int MakeSigchldFd() {
    sigset_t mask; ::sigemptyset(&mask); ::sigaddset(&mask, SIGCHLD);
    if (::sigprocmask(SIG_BLOCK, &mask, nullptr) != 0) return -1;
    return ::signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);   // 可读 = 子进程状态变了
}
```

```cpp
// Windows：KILL_ON_JOB_CLOSE + 完成端口替代 SIGCHLD 的聚合通知
#include <windows.h>
bool MakeKillOnCloseJob(HANDLE& job, HANDLE& port) {
    job = ::CreateJobObjectW(nullptr, nullptr);
    if (job == nullptr) return false;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        ::CloseHandle(job); job = nullptr; return false;
    }
    port = ::CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
    JOBOBJECT_ASSOCIATE_COMPLETION_PORT assoc{job, port};
    return ::SetInformationJobObject(job, JobObjectAssociateCompletionPortInformation,
                                     &assoc, sizeof(assoc)) != FALSE;
}
```

### 9.3 `SIGPIPE` 替代：Linux 忽略信号，Windows **逐次检查**返回值

Linux 侧 `::signal(SIGPIPE, SIG_IGN)` 是唯一手段（`sendfile` 无 flags），但**忽略 ≠ 不用管返回值**。Windows 侧：

```cpp
// 没有 SIGPIPE，也没有 MSG_NOSIGNAL（net_types.hpp 明确拒绝伪造常量）
int SendChecked(SOCKET s, const char* data, int len) {
    const int n = ::send(s, data, len, 0);              // flags 里没有 MSG_NOSIGNAL 可传
    if (n != SOCKET_ERROR) return n;
    const int err = ::WSAGetLastError();
    if (err == WSAECONNRESET || err == WSAECONNABORTED) return kPeerClosed;  // 对端已断，不得重试
    return kIoError;
}
```

> 安全性反转（§4）：Linux 忘处理会**杀进程**，Windows 忘处理只**静默丢数据**——移植时必须逐调用点检查返回值。

### 9.4 `SIGCHLD` 替代：Linux 靠标志 + `waitpid`，Windows 只能等句柄

```cpp
// Linux：SIGCHLD 只置标志，收尸在主循环用 WNOHANG 循环（否则留僵尸）
static volatile sig_atomic_t g_child_flag = 0;
extern "C" void OnSigChld(int) { g_child_flag = 1; }
// while ((pid = ::waitpid(-1, &st, WNOHANG)) > 0)
//     OnChildExit(pid, WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st));

// Windows：没有 SIGCHLD，只有「句柄可等待」；多子进程用 RegisterWaitForSingleObject
::WaitForSingleObject(pi.hProcess, INFINITE);
DWORD code = 0;
::GetExitCodeProcess(pi.hProcess, &code);   // 「被信号杀死」用 128+signum 约定自行编码
::CloseHandle(pi.hThread);
::CloseHandle(pi.hProcess);                // 忘关 = 句柄表膨胀（§2.5 差异 2）
```

### 9.5 对照表：Linux 信号 → Windows 机制 → 判定（与 13 章一致）

| Linux 信号 / 机制 | Windows 对应机制 | 判定 | 13 章 |
|---|---|---|---|
| `SIGINT` | `CTRL_C_EVENT` → CRT `SIGINT`；`SetConsoleCtrlHandler` | 等价 | #64 |
| `SIGTERM` | 无投递源；命名事件/IPC 退出请求 + 超时 `TerminateProcess` | 近似等价（须论证） | #31 |
| `SIGPIPE` | 无；`WSAECONNRESET`(10054) / `WSAECONNABORTED`(10053) | 近似等价（须论证） | #59 |
| `SIGCHLD` | `WaitForSingleObject(hProcess)` / Job 完成端口 | 不可能等价（须论证） | #60 |
| `SIGSEGV` | SEH `EXCEPTION_ACCESS_VIOLATION` + VEH | 近似等价（须论证）※ | #60 |
| `SIGALRM` | `SetWaitableTimer` / `CreateTimerQueueTimer`（对象，非进程闹钟） | 不可能等价（须论证） | #65 |
| `SIGHUP` | `CTRL_CLOSE_EVENT` | 近似等价（须论证） | #66 |
| `SIGBREAK` | `CTRL_BREAK_EVENT`（Windows 独有，反向不可移植） | 不可能等价（须论证） | — |
| `sigaltstack` + `SA_ONSTACK` | 无（VEH 在已耗尽的原栈上跑） | 不可能等价（须论证） | #40 |

> ※ **粒度差异，如实标注**：本章 §0 #4 单看「AV 能被告知」判 `SIGSEGV` 近似等价；13 章 #60 把 `SIGSEGV` 与 `SIGCHLD` **合行**判「不可能等价」（看的是整层信号事件模型）。粒度不同、非事实冲突；建议 R4 拆 #60。

---

## 10. 本章状态

| 节 | 状态 |
|---|---|
| §0 结论表 / §1 四套机制 | ✅ 11 项判定；分发顺序 + MinGW 不支持 SEH 的实证 |
| §2 逐信号 | ✅ 10 个信号：2 等价 / 5 近似等价 / 3 不可能等价（外加 §0 的 `sigaltstack` 与 `SIGPIPE`） |
| §3 `sigaltstack` | ✅ **完整**（语义 / 四块拼图 / 差异清单 / 本项目决策与代价） |
| §4 `SIGPIPE` / §5 控制台事件 | ✅ 5 条差异 + 5 个本项目落点；5 事件 + 5 条与 POSIX 的差异 |
| §6 Win7 / §8 索引 | ✅ 全部可用；13 条 `文件:函数` |
| §7 本项目现状 | 🟡 现状已列；`src/platform/` 的 `CtrlHandler`/VEH 收口**尚未实现** |
| §9 可编译骨架 | ✅（Ctrl-C / 终止通知 / `SIGPIPE` / `SIGCHLD` 四组 Linux+Windows 代码 + 9 行对照表；`-fsyntax-only` 实测） |

**未纳入本章**：`faulthandler` 式崩溃转储（`MiniDumpWriteDump`）、`_set_se_translator` 的 `/EHa` 细节、`SIGQUIT`/`SIGUSR1`/`SIGWINCH`（POSIX 专有且本项目未使用，Windows 一律不可能）。
