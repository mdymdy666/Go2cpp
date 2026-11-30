# Windows 平台分支语义审计（唯一重做清单）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基准：`docs/plans/cross-platform-plan.md:109-204`（§1.3 的 48 类）+
> `docs/reports/cross-platform-syscall-audit.md`（TOP10）。
> 判定：**符合 / 违反 / 未实现**。日期 2026-11-09，审计时 HEAD `892950c`。
> 规范：`docs/correctness-standards.md` §六「跨平台语义等价（最高标准，强制）」。

## 0. 结论

| 判定 | 数量 |
|---|---:|
| 符合 | **13** |
| **违反** | **20** |
| 未实现 | **15** |
| 新增遗漏项（文档没分析过） | **4**（`sendmsg`/`recvmsg`/`sendmmsg`/`recvmmsg`） |

**事故根因**：既没按文档给的适配方向做（如 futex 文档写 `WaitOnAddress`，实现却用 `std::mutex`），
又把**文档从未分析过**的 `sendmsg` 族当成「无法实现」直接返回 `ENOSYS`。

## 1. 三个 P0（Windows 上功能直接不可用）

| # | 问题 | 证据 | 影响 |
|---|---|---|---|
| **P0-1** | `sendmsg`/`recvmsg` 返回 `ENOSYS`，而 **`Socket::send`/`recv` 都经 `sendv → send_impl`** | `src/network/socket.cpp:960-997` | **Windows 上 TCP 与 UDP 收发全部不可用**（不只是 UDP 批量） |
| **P0-2** | `os/*` 整层是空 TU（file/dir/pty/shm/mq）；**`os/proc.cpp` 的 Windows 实现写在 `#else`（Linux 分支）里，是死代码** | `src/os/file.cpp:12-18`、`dir.cpp:12-18`、`pty.cpp:12-18`、`shm.cpp:12`、`mq.cpp:12`；`proc.cpp:919` 起在死代码区 | Windows 上没有文件/目录/进程/PTY/共享内存/消息队列 |
| **P0-3** | `io_backend_wsa_poll` 只轮询**前 N 个** fd，其余永不唤醒；唤醒靠 10 ms 轮询 | `src/network/io_backend_wsa_poll.cpp:88-129` | 高并发下连接静默饿死（无报错） |

## 2. 违规清单（20 项，按严重度）

| # | §1.3 项 | 当前实现 | 违反点 | 正确做法 |
|---|---|---|---|---|
| 1 | epoll | `io_backend_wsa_poll.cpp:88-129` | 只轮询前 N 个 fd；10 ms 空转 | 游标轮转窗口 + loopback socket 自唤醒 |
| 2 | eventfd | `wake_event.cpp:44-51` 用 `CreateEventW` | `WSAPoll` 等不了 `HANDLE` | reactor 用 loopback `WSASocket`；`CreateEvent` 只留给 completion 后端 |
| 3 | socket/close | `p2p/transport.cpp:78,106`、`bento/net/udp_batch.cpp:179,209` 仍 `int fd` + `::close` | 句柄宽度/关闭函数错 | 改 `SocketHandle`(uintptr_t) + `closesocket`（参照 `socket_compat.hpp:55-159`） |
| 4 | SO_REUSEADDR | `socket.cpp:1516` `static_cast<int>(fd)` 截断 64 位 SOCKET；另有 8 处直调 | 截断 + 未走封装 | `platform::SetReuseAddr` 签名改 `std::intptr_t`；8 处全部走封装 |
| 5 | SO_REUSEPORT | `bento/net/udp_batch.cpp:201` 无平台分支 | Windows 编译失败 | 加平台分支或直接拒绝多队列 |
| 6 | shutdown | `socket.cpp:806-810` 直接转发 `how`；`SHUT_*` 在 Windows SDK 无定义 | 编译失败/语义错 | `net_types.hpp` 补 `SHUT_RD=SD_RECEIVE`/`SHUT_WR=SD_SEND`/`SHUT_RDWR=SD_BOTH` |
| 7 | accept4 | `socket.cpp:614-623` 后按 `errno==EAGAIN/EINTR` 判定 | 错误域错（见 #9） | 用 `platform::LastSocketErrorCode()` |
| 8 | sendfile/splice | `socket.cpp:1365-1369` ENOSYS；`relay/splice_pipe.cpp` 无 Windows 分支 | 功能缺失 | `TransmitFile`（`Mswsock.h`）；relay 用户态拷贝并重测吞吐 |
| 9 | errno | `socket.cpp:652/978/1010/1189` 仍读 `errno` | WSA 错误域不会被读到 | `socket.cpp` 全改 `platform::LastSocketErrorCode()`；WSA→errno 表上移公共头 |
| 10 | futex | `channel.cpp:196-229` `std::mutex+CV`；`futex_mutex.hpp:117-161` 同；**全仓无 `WaitOnAddress`** | Fiber 下死锁（用户已指出） | `WaitOnAddress`/`WakeByAddressSingle/All`，保留 per-word 语义 |
| 11 | nanosleep | `steady_clock.cpp:102-141` 的 timer 是**静态单例** | 并发 `SleepNanos` 互相取消；`WaitForSingleObject(INFINITE)` 可永久挂住 | 每线程/每次调用建 timer，或 `Sleep` + `timeBeginPeriod(1)` |
| 12 | open 标志 | `net_types.hpp:303-334` 把 `O_NONBLOCK`/`O_DIRECTORY`/`O_NOFOLLOW`/`O_SYNC` 全定义 0 | 标志被静默吃掉 | `CreateFileW` + `FILE_FLAG_OPEN_REPARSE_POINT`/`BACKUP_SEMANTICS`；不得归零 |
| 13 | rename 原子替换 | `atomic_file.cpp:43` 只用 `REPLACE_EXISTING` | 缺 `MOVEFILE_WRITE_THROUGH`，无同卷校验 | 补 `WRITE_THROUGH`；跨卷退回「临时文件+拷贝」并报错 |
| 14 | dlopen/dlsym | `media/audio.cpp:602,610` 直接 `::dlopen/::dlsym` | Windows 编译失败 | `LoadLibraryW`+`GetProcAddress`，扩展名按平台 |
| 15 | inotify | `config/watch.hpp:135-136` **无条件** `#include <sys/inotify.h>` | Windows 编译失败（轮询逻辑 :1665 已存在但走不到） | include 与 inotify 实现加 `#if !_WIN32`，Windows 走轮询 |
| 16 | pread/pwrite | `net_types.hpp:347-389` `_lseeki64+_read/_write` | **非原子** | `ReadFile/WriteFile`+`OVERLAPPED.Offset`（项目内已有正确样例 `app/resource.cpp:56-103`） |
| 17 | sendmsg 族（新增） | `socket.cpp:960-997/1225-1229/1300-1304` ENOSYS | **P0-1** | `WSASendMsg`/`WSARecvMsg`；`sendmmsg`/`recvmmsg` 循环 + 部分成功语义 |
| 18 | mmap 的 `mprotect` | `fiber.cpp:31-90` | `VirtualProtect` 后补 `MEM_COMMIT` 的差异已在 `:54-66` 处理 | 符合（此处仅记录已核对） |
| 19 | SIGPIPE（audio） | `media/audio.cpp:332` 无守卫 | `signal(SIGPIPE)` 在 Windows 是空操作（net_types 已定义常量） | 补 `#if !defined(_WIN32)` 守卫 |
| 20 | 绑核 | `scheduler.cpp:5677-5687` 仅 `__linux__` | Windows 不绑核 | 文档标可选；如需用 `SetThreadGroupAffinity` |

## 2.5 09 章新增发现（2026-11-09，诊断与观测）

| 问题 | 位置 | 性质 |
|---|---|---|
| **`ProcessStats` 在 Windows 返回全 0 假数据**（读 `/proc/self/status`、`/proc/self/fd` 打不开 → RSS/线程/fd 全 0） | `src/debug/debug_server.cpp:1442` | **静默撒谎**，比报错更糟 |
| 四个 monitor **无 `#if _WIN32` 分支**，Windows 上运行时静默 `kError` | `src/os/monitor/{cpu,mem,net,disk}_monitor.cpp` | **不是显式拒绝**（违反 `correctness-standards.md` §六） |
| `getloadavg` 无等价（libuv 注释 "Can't be implemented"） | — | 已判「不可能」，须显式拒绝 |

> 处理方向：`ProcessStats` 要么返回明确错误、要么用 `GetProcessMemoryInfo`/`GetProcessHandleCount` 填**真实值**；
> 四个 monitor 用 `#if defined(_WIN32)` 显式返回 `kUnsupported`（**不要 `kError` 冒充**；`kError` 会被当成暂时失败重试）。

## 2.6 10 章发现（2026-11-09，构建与链接）

| 问题 | 位置 | 性质 |
|---|---|---|
| **`hook_win32_stub.cpp` 实际未接线**：`if (CMAKE_SYSTEM_NAME STREQUAL "Linux")` 内层再判 `if(WIN32)` **永远不可达** | `cmake/Go2CppModules.cmake:355` | **真 bug**（Windows 上 hook 模块根本没编进去，`enabled()` 恒 false 是巧合而非设计） |
| `filepath.cpp:957` 的 `Abs` 用 ANSI `_getcwd` | 非 UTF-8 路径会乱码 | 需改 `_wgetcwd` + 转换 |

> `hook` 未接线的影响：Windows 上「透明 IO 拦截」本就不可移植（`LD_PRELOAD` 架构级不可能），
> 但**代码路径应该是显式 stub**，而不是「条件写错导致根本没编」。修法：把内层 `if(WIN32)`
> 提到外层，或改成 `if (WIN32)` / `elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")`。

## 2.7 04/02 章发现（2026-11-09，线程配方 + 错误域）

### P0 代码 bug：`accept`/`connect` 读错错误域

| 位置 | 问题 | 后果 |
|---|---|---|
| `src/network/socket.cpp:1155-1156`（`Socket::accept`） | 判 `errno == EAGAIN/EWOULDBLOCK`，但 `::accept` 只写 `WSAGetLastError()` | **非阻塞 accept 永远不会进入「无连接可接受」分支** → 可能误判为致命错误 |
| `src/network/socket.cpp:1229`（`Socket::connect`） | 同上，判 `errno` | **非阻塞 connect 被判为立即失败**（Windows 返回 `WSAEWOULDBLOCK`，`errno` 未变） |

**另有三处同源**：`last_error.cpp:991`、`bind`/`listen` 日志 `:1039-1054`、`connect` 的 `SO_ERROR` 收尾 `:1248-1253`。

**根因**：`socket.cpp` 全文件读 `errno`，而 Winsock 的错误在 `WSAGetLastError()`。
**修法**：统一走 `platform::LastSocketErrorCode()`（把 WSA 码映射成 errno），映射表已在
`socket_compat.hpp:73-102` 有完整实现，需上移到公共头。

### 04 章两个精确的坑（写进文档）

| 坑 | 说明 |
|---|---|
| **`condvar` 的绝对→相对超时 clamp** | 必须 clamp 到 `0xFFFFFFFE`；否则传 `INFINITE`（`0xFFFFFFFF`）会**永不超时**（`SleepConditionVariableSRW` 把 `INFINITE` 当无限等待） |
| **`FlsAlloc` 的 fiber 维度** | `FlsAlloc` 有析构回调，但其「fiber」维度对**自研 Fiber** 为空（它跟的是 OS fiber），不能用 |

## 2.8 代码级分析纠正的误判（2026-11-09，bento/debug/path）

### 纠正：`udp_batch.cpp:201` 的 `SO_REUSEPORT` **不是**编译失败

| 项 | 内容 |
|---|---|
| 原判定（§2 违规 #7） | 「`udp_batch.cpp:201` 无平台分支，**Windows 编译失败**」 |
| **实际** | `:164` 的 `#if !defined(__linux__)` 是**整函数门**，已把 `:201` 剔除 → **不会编译失败** |
| 真实后果 | `Open`/`SendBatch`/`RecvBatch` 在非 Linux 上**全部 `return false`**（功能静默不可用） |
| 修法 | `reuse_port` 强制 `false` + 显式返回 `ENOTSUP`（**不假装成功**），而不是靠整函数门 |

> **教训**：审计时只看了「`:201` 缺少平台分支」，没看**外层已有整函数门** → 判定错了一级
> （从「编译失败」降级为「功能不可用」）。代码级分析逐个读上下文才纠正过来。

### 新增硬发现（比 udp_batch 严重）

| # | 问题 | 位置 | 性质 |
|---|---|---|---|
| 1 | **`src/bento` 整模块 Windows 编不过**：13 个文件**顶层无条件** POSIX 头 + `Go2CppBento.cmake` 无 `WIN32` 分支 | `src/bento/**` | 之前所有审计都以为「bento 已适配」——实际只有部分头改过 |
| 2 | `fetch.cpp:1562 CommitNoReplace` 在非 Linux 是**空实现**（恒 `false`、`status` 未设） | `src/bento/app/fetch.cpp:1562` | **静默失效**（调用方拿 false 但不知原因） |
| 3 | SQLite 3.8.2 **无 `xRename`**（之前已记），本次改用 **curl 8.5.0 `lib/rename.c:41`** 作参考 | — | 参考点修正 |

## 2.9 架构分层问题（2026-11-09，用户质疑触发）

### 发现：底座职责漏到应用层

| 位置 | 代码 | 本应在 |
|---|---|---|
| `src/bento/app/capability.cpp:348` | `::epoll_create1(EPOLL_CLOEXEC)` | `src/platform/capability_probe.cpp` |
| `:509` | `::getifaddrs(&addresses)` | 同上 |
| `:550` | `::statfs(tmp_path, &info)`（tmpfs 检测） | 同上 |
| `:36-37` | `#include <sys/statfs.h>`、`<sys/statvfs.h>` | 同上 |

**后果**：其他模块要用同样的探测时只能重复实现或不知道存在；Windows 适配时随 bento（最后适配层）
一起被推迟，底座能力缺位。

### 对照：`scheduler` 的分层是**正确的**

| 位置 | 做法 | 判定 |
|---|---|---|
| `concurrency/scheduler.cpp:2136-2139` | `IoIdlePoller{ std::function<int(int)> poll; std::function<void()> wake; }` | ✅ 只依赖注入的抽象 |
| `network/io.cpp:2517` | `m_scheduler.set_io_idle_poller(...)` 注入实现 | ✅ 实现方在 IOManager |

→ **换 epoll/IOCP 后端时 `scheduler` 零改动**。此前文档写「scheduler 的 IOCP 映射属跨模块未实测」
是**方向错误**——它不需要跨模块改。

> **教训**：「跨模块」有两种：靠抽象解耦（正确，不用改）与职责放错地方（需要搬）。
> 不能都笼统写成「跨模块，需一起改」。

## 3. 未实现清单（15 项，功能缺口而非语义错）

| # | 项 | 现状 |
|---|---|---|
| 1 | `os` 进程子层（fork/execve/waitpid/kill/getpid） | `proc.cpp` Windows 是空 TU；实现写在 `#else` 死代码区 |
| 2 | `os/file`（open/read/write） | 空 TU |
| 3 | `os/dir`（opendir/readdir） | 空 TU |
| 4 | `os/pty` | 空 TU（需 ConPTY） |
| 5 | `os/shm`、`os/mq` | 空 TU（需 `CreateFileMappingW`/命名管道） |
| 6 | `/proc` 采集（os::monitor） | Windows 空实现 + CMake 仅 INTERFACE |
| 7 | `/proc/self/maps` | `fiber.cpp:3229-3233` 仍 `dl_iterate_phdr` |
| 8 | LD_PRELOAD 的「fiber 化白名单」契约 | `hook_win32_stub.cpp` enabled 恒 false（方向对），但白名单未落地 |
| 9 | 绑核 | 仅 `__linux__` |
| 10 | umask/权限 | 无 Windows 说明 |
| 11 | 目录 fsync | 已 `#if !_WIN32` 跳过并文档化（符合项，列此供追踪） |
| 12 | eBPF | 不构建（符合） |
| 13 | timerfd/gettimeofday | 未使用（符合） |
| 14 | pidfd | 不实现（文档允许） |
| 15 | `SIGSEGV` growable 栈 | 已明确关闭并文档化（符合） |

## 4. 未核实（审计自述）

1. MinGW-13 的 `winsock2.h` 是否已暴露 `SHUT_*`（若暴露，#6 可降级）；
2. `http2/tls_transport.cpp:162-171` 的 `sigaction` 是否被 `#if !_WIN32` 包住；
3. `parking_condition.cpp` 的 `WaitNative` 全文；
4. 未在 MSVC/MinGW 下实际编译（「哪些真的编译不过」是按 include/符号推断）。

## 5. 重做顺序（按 P0 → P1）

| 序 | 项 | 对应 P0 |
|---|---|---|
| 1 | `sendmsg`/`recvmsg`/`sendmmsg`/`recvmmsg` → `WSASendMsg`/`WSARecvMsg` | **P0-1** |
| 2 | `os` 进程层死代码移出 + file/dir 最小实现 | **P0-2** |
| 3 | `io_backend_wsa_poll` 轮转窗口 + loopback 自唤醒 | **P0-3** |
| 4 | futex → `WaitOnAddress`（含 `futex_mutex.hpp`/`sync.cpp`/`parking_condition.cpp`） | 违规 #10 |
| 5 | `pread/pwrite` 原子化；`O_*` 不归零；`SHUT_*` 映射；errno 域 | 违规 #12/#16/#6/#9 |
| 6 | `SetReuseAddr` 签名 intptr_t + 8 处直调收口 | 违规 #4 |
| 7 | `atomic_file` 补 `MOVEFILE_WRITE_THROUGH` | 违规 #13 |
| 8 | `config/watch.hpp` inotify 条件化；`media/audio.cpp` dlopen 条件化 | 违规 #15/#14 |
| 9 | `steady_clock` timer 单例 → 每调用 | 违规 #11 |
