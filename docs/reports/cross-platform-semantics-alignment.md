# Windows / Linux 语义对齐（权威文档）

> **目的**：把「跨平台语义完全一致」从口号变成**可执行的对照表 + 验收方法**。
> **规范依据**：`docs/correctness-standards.md` §六「跨平台语义等价（最高标准，强制）」。
> **输入**：`docs/plans/cross-platform-plan.md` §1.3（51 处需适配）、
> `docs/reports/cross-platform-syscall-audit.md`（TOP10 风险）、
> `docs/reports/windows-semantics-audit.md`（48 项当前实现判定）。
> **源码依据**：libuv 1.53.0 / SQLite 3.8.2 / SDL2 2.32.4（`src/win` 与 `src/unix` 成对阅读）。
> **状态**：骨架（方法论 + 矩阵结构 + 验收规范已定；逐项内容由三个源码级调研填充）。

## 0. 一页摘要

| 问题 | 结论 |
|---|---|
| 什么叫「语义等价」 | 同一输入/操作序列，在任意平台产生**可观察结果完全一致**（返回值/时序/消息边界/生命周期/并发语义） |
| 最危险的三类偏差 | ① `ENOSYS` 占位（功能缺失冒充实现）② 用有所有权/整线程阻塞的原语替代无所有权原语（`std::mutex` 替 futex）③ 非原子模拟原子（`_lseeki64+_read` 替 `pread`） |
| 参考项目的共同手法 | 平台层收口「原语」、上层只写一份逻辑；**承认不了的差异必须显式文档化**，不许静默降级 |

## 1. 方法论：三个参考项目的抽象手法

> 本节由三份源码级调研填充，每条结论必须带 `文件:函数`。
> 选这三个项目的理由：它们恰好覆盖本项目的三条主线——
> **IO 事件**（libuv）、**文件与持久化**（SQLite VFS）、**并发原语**（SDL2）。

### 1.1 libuv：在「完成」模型上模拟「就绪」抽象
（待填：IOCP ↔ epoll 的抽象边界、`uv_poll_t` 的 Windows 实现与代价、`uv_async_t` 为何不能用 `CreateEvent`）

### 1.2 SQLite VFS：文件/锁/删除/同步的两套完整实现
（待填：`FILE_SHARE_DELETE`、打开中文件删除、目录 fsync 的弱化、`LockFileEx` vs `fcntl`、`xRead/xWrite` 的 offset 原子性）

### 1.3 SDL2：线程原语与时间的语义映射
（待填：`CONDITION_VARIABLE` vs `pthread_cond` 的虚假唤醒/原子释放锁/超时语义、`SRWLOCK` vs `CRITICAL_SECTION`、高精度睡眠的副作用）

### 1.4 归纳：四类抽象模式

| 模式 | 含义 | 例子 |
|---|---|---|
| **A. 原语收口** | 平台差异只出现在 `platform/` 一处，上层一份逻辑 | `WakeEvent`、`LastError`、`SteadyClock` |
| **B. 能力位** | 用 `supports_xxx()` 表达「本平台有没有这个能力」，调用方显式分支 | WebRTC `supports_one_shot()`、本项目 `IOBackend::supports_one_shot()` |
| **C. 显式拒绝** | 做不到就返回「不支持」错误，**绝不静默降级** | SDL2 对某些 joystick 能力、SQLite 对目录 fsync |
| **D. 文档化弱化** | 语义确实弱化但必须可用，写进文档并加基准/断言守护 | SQLite 的目录 fsync、本项目 Windows 的 growable stack 关闭 |

## 2. 语义差异矩阵（48 类 + 4 族遗漏项）

> 每一行必须填满 7 列，缺一列视为不合格。
> **判定只用**：`等价` / `必须重做` / `显式拒绝（文档化）`。

| # | 能力 | Linux 语义 | Windows 语义 | 差异 | 等价方案（Windows 真实 API） | 参考依据（项目 文件:函数） | 本项目现状 | 判定 |
|---|---|---|---|---|---|---|---|---|
| 1 | epoll / IOCP | 就绪通知，兴趣位 | 完成通知，需自带 OVERLAPPED | 根本模型不同 | `WSAPoll` 保 reactor（短期）；completion 后端（长期） | （libuv 待填） | `io_backend_wsa_poll.cpp` 只轮询前 N 个 fd | **必须重做** |
| 2 | eventfd | 内核计数器，可被 poll | 无；`CreateEvent` 不可被 `WSAPoll` 等 | 不可等待 | loopback `WSASocket` 对 | （libuv 待填） | `wake_event.cpp` 用 `CreateEventW` | **必须重做** |
| 3 | futex | 原子比较后等待，无所有权 | `WaitOnAddress` | 无 PRIVATE/REQUEUE，超时受 15.6ms 影响 | `WaitOnAddress`/`WakeByAddress*` | （SDL2 待填） | `channel.cpp` 用 `std::mutex` | **必须重做** |
| 4 | sendmsg/recvmsg | scatter-gather + 消息边界 | `WSASendMsg`/`WSARecvMsg` | 需 `WSAIoctl` 取指针；`iovec`↔`WSABUF` 布局相反 | `WSASendMsg`/`WSARecvMsg` | （libuv 待填） | **ENOSYS（TCP/UDP 全不可用）** | **必须重做** |
| 5 | sendmmsg/recvmmsg | 一次 N 个数据报，部分成功 | 无直接对应 | 需循环 | 循环 `WSASendMsg`/`WSARecvMsg` | （libuv 待填） | ENOSYS | **必须重做** |
| 6 | pread/pwrite | 带 offset 的原子读写 | `ReadFile`+`OVERLAPPED.Offset` | `_lseeki64+_read` 非原子 | `ReadFile`/`WriteFile`+OVERLAPPED | （SQLite 待填） | `net_types.hpp` 非原子实现 | **必须重做** |
| 7 | rename 原子替换 | 覆盖目标、原子 | 目标存在即失败 | 持久性需 `WRITE_THROUGH` | `MoveFileEx(REPLACE_EXISTING\|WRITE_THROUGH)` | （SQLite 待填） | `atomic_file.cpp` 缺 WRITE_THROUGH | **必须重做** |
| 8 | unlink 打开中文件 | 立即成功（名字消失） | 默认失败 | 需 `FILE_SHARE_DELETE` | `CreateFileW(..., FILE_SHARE_DELETE, ...)` | （SQLite 待填） | 无 Windows 打开实现 | **必须重做** |
| 9 | 目录 fsync | `fsync(dirfd)` 保证 rename 落盘 | 无 API | 持久性弱化 | 跳过 + 文档化 + 用 `WRITE_THROUGH` 补偿 | （SQLite 待填） | 已 `#if !_WIN32` 跳过 | 显式拒绝（文档化） |
| 10 | shutdown | `SHUT_RD/WR/RDWR` | `SD_RECEIVE/SEND/BOTH`（值相同、名不同） | 名不同 | `net_types.hpp` 补映射 | — | `socket.cpp` 直接转发 | **必须重做** |
| 11 | errno vs WSA | 线程局部 errno | 两套错误域（WSA/GetLastError） | EINTR 不存在 | `platform::LastSocketErrorCode()` + 映射表 | — | `socket.cpp` 仍读 errno | **必须重做** |
| 12 | SO_REUSEADDR | 只复用 TIME_WAIT | 允许抢占已监听端口 | **语义相反** | `SO_EXCLUSIVEADDRUSE` | — | 已实现，但 8 处直调 + 签名截断 | **必须重做** |
| 13 | mmap/mprotect | PROT_NONE 保留地址 | `VirtualAlloc(MEM_RESERVE)` | 提交/保留两段式 | `VirtualAlloc`/`VirtualProtect` | — | 已实现（`fiber.cpp`） | 等价 |
| 14 | nanosleep 精度 | 高精度 | `Sleep` 15.6ms | 精度退化 | `CreateWaitableTimerEx(HIGH_RESOLUTION)` | — | 静态单例 timer（并发会互相取消） | **必须重做** |
| 15 | inotify | 事件驱动 | `ReadDirectoryChangesW` | 语义不同 | 轮询回退 / `ReadDirectoryChangesW` | — | 无条件 include `sys/inotify.h` | **必须重做** |
| … | （其余 33 类见 `windows-semantics-audit.md` 的 48 项表，逐项迁入本表） | | | | | | | |

## 3. 必须承认「不等价」的能力（文档化降级）

> 用户要求「语义完全一致」；对**物理上不可能等价**的能力，唯一正确的做法是：
> **显式声明不支持 + 调用方拿到明确错误 + 文档写清**，绝不静默降级。

| 能力 | 为什么不可能等价 | Windows 上的行为 | 调用方应如何感知 |
|---|---|---|---|
| LD_PRELOAD 透明 IO 拦截 | Windows 无进程级符号拦截 | hook 层恒 disabled | `hook::enabled()==false`，业务必须走 `go2cpp::network` 显式 API |
| growable fiber stack | 依赖 Linux `SIGSEGV`+`sigaltstack` | 固定栈 | 文档标注；`Fiber::StackGrowable()` 返回 false |
| `fork()` | Windows 无 fork 语义 | `CreateProcess` 全新进程 | `Process::Fork()` 返回不支持 |
| `/proc` 全域 | 无对应文件系统 | `SystemProbe` 用 Win32 指标，缺的返回不支持 | 指标 API 返回 `optional`/错误 |
| 目录 fsync | 无 API | 跳过 | 文档标注持久性弱化（`MoveFileEx(WRITE_THROUGH)` 补偿） |
| `pty`/`shm`/`mq` | 需 ConPTY/`CreateFileMapping`/命名管道 | 未实现 | 返回不支持 |

## 4. 本项目落地清单（按 P0 → P2）

> 与 `windows-semantics-audit.md` §5 的顺序一致；每项完成后在本表勾掉并回填 commit。

| 序 | 项 | 优先级 | 验收（必须给对照证据） | 状态 |
|---|---|---|---|---|
| 1 | `sendmsg`/`recvmsg`/`sendmmsg`/`recvmmsg` → `WSASendMsg`/`WSARecvMsg` | P0 | 同一 UDP 批量收发用例，Linux/Windows 收到相同条数与内容 | 进行中 |
| 2 | `os` 进程层死代码移出 + `file`/`dir` 最小实现 | P0 | Windows 上 `os::File` 读写与 Linux 逐字节一致 | 待做 |
| 3 | `io_backend_wsa_poll` 轮转窗口 + loopback 自唤醒 | P0 | 并发连接数 > 轮询容量时不饿死 | 待做 |
| 4 | futex → `WaitOnAddress` | P0 | 死锁门禁测试（单线程双 Fiber） | 进行中 |
| 5 | `pread/pwrite` 原子化；`O_*` 不归零；`SHUT_*`；errno 域 | P1 | 并发随机偏移读写无串位；错误码映射表 | 待做 |
| 6 | `SetReuseAddr` 签名 `intptr_t` + 8 处收口 | P1 | 64 位 SOCKET 不被截断 | 待做 |
| 7 | `atomic_file` 补 `MOVEFILE_WRITE_THROUGH` | P1 | 断电模拟（文档化） | 待做 |
| 8 | `config/watch.hpp` inotify 条件化；`media/audio.cpp` dlopen 条件化 | P1 | Windows 编译通过 + 轮询回退可用 | 待做 |
| 9 | `steady_clock` timer 单例 → 每调用 | P1 | 并发 `SleepNanos` 不互相取消 | 待做 |

## 5. 验收方法（对齐 `correctness-standards.md` §六）

1. **对照测试**：同一用例 Linux/Windows 跑出**相同结果**（不是「都能跑」）；
2. **语义映射表**：每个被替代 API 给「Linux 语义 → Windows 语义 → 差异为零的理由」；
3. **错误码映射表**：`errno` ↔ WSA/`GetLastError` 双向表；
4. **边界四类**：缓冲区不足 / 超时 / 部分成功 / 并发；
5. **审查记录**：commit 附「语义等价审查」结论（审查人 + 逐条依据）。

## 6. 附录：参考项目源码索引

| 项目 | 版本 | 源码路径（本地） | 关键成对文件 |
|---|---|---|---|
| libuv | 1.53.0 | `/tmp/refsrc/libuv-libuv-b2f1760/` | `src/unix/core.c` ↔ `src/win/core.c`；`src/unix/udp.c` ↔ `src/win/udp.c`；`src/unix/fs.c` ↔ `src/win/fs.c` |
| SQLite | 3.8.2 | `/tmp/refsrc/sqlite3-3.8.2/` | `src/os_unix.c` ↔ `src/os_win.c`（VFS 13 个 xMethod） |
| SDL2 | 2.32.4 | `/tmp/refsrc/SDL2-2.32.4/` | `src/thread/pthread/*` ↔ `src/thread/windows/*`；`src/timer/unix/*` ↔ `src/timer/windows/*` |
