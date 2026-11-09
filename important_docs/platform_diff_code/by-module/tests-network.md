# tests-network · 测试代码级迁移分析（20 文件 / 204 点）

> **本文档层级**：`tests/network/*.cpp` 的**测试代码点** → 开源库 `文件:函数` → 四档判定 → 迁移/替代测试方案。
> **被测对象**的迁移分析在 [`network.md`](network.md)（`src/network` 22 文件 / 199 点），本文**不重复**语义论证，只引用其小节
> （尤其 `network.md` §1.2 **H1 平台门**与 §1.10 的「hook 全族无法在 Windows 编译」结论）。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）；本项目真树：`/UserData/CodexWorkSpace/Go2cpp`
> （`\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **计数依据**：`INVENTORY.md` §`tests/network`（20 文件 / 204 点），逐文件对账见 §0.1。

---

## 0. 口径与覆盖对账

### 0.1 204 点 → 章节映射

| 文件 | INVENTORY 点数 | 本文分组 | 结算（等价/近似/SKIP/不需） |
|---|---:|---|---|
| `test_hook_sleep.cpp` | 34 | §1 | 0 / 0 / 34 / 0 |
| `test_io.cpp` | 26 | §2 | 0 / 26 / 0 / 0 |
| `test_network.cpp` | 22 | §3 | 8 / 12 / 2 / 0 |
| `test_hook_p0.cpp` | 16 | §4.1 | 0 / 6 / 10 / 0 |
| `test_hook.cpp` | 16 | §4.2 | 0 / 2 / 14 / 0 |
| `test_hook_correctness.cpp` | 13 | §4.3 | 0 / 2 / 11 / 0 |
| `test_hook_raw.cpp` | 7 | §4.4 | 0 / 2 / 5 / 0 |
| `test_hook_fifo.cpp` | 2 | §4.5 | 0 / 0 / 2 / 0 |
| `test_hook_behavior.cpp` | 2 | §4.6 | 0 / 0 / 2 / 0 |
| `bench_tls.cpp` | 11 | §5 | 0 / 11 / 0 / 0 |
| `test_net_batch.cpp` | 11 | §6 | 0 / 5 / 6 / 0 |
| `test_http2_boundary.cpp` | 9 | §7.1 | 0 / 7 / 2 / 0 |
| `test_http2_state_matrix.cpp` | 5 | §7.2 | 0 / 5 / 0 / 0 |
| `test_http2_stress.cpp` | 3 | §7.3 | 0 / 0 / 3 / 0 |
| `test_fiber_transport.cpp` | 6 | §7.4 | 0 / 6 / 0 / 0 |
| `test_io_audit.cpp` | 7 | §8 | 0 / 5 / 2 / 0 |
| `test_sse.cpp` | 6 | §9 | 0 / 6 / 0 / 0 |
| `bench_net_batch.cpp` | 5 | §10 | 0 / 5 / 0 / 0 |
| `net_perf_server.cpp` | 2 | §11.1 | 0 / 2 / 0 / 0 |
| `test_http_e2e.cpp` | 1 | §11.2 | 0 / 1 / 0 / 0 |
| **合计** | **204** | 11 节 | **8 / 103 / 93 / 0** |

> 每节正文都带「行号清单」，**行号个数 = 该组点数**；逐文件「合计」行可对上表。

### 0.2 四档判定（**测试代码专用**，与产品代码口径不同）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 测试**跨平台、无需改一行**：只 include `go2cpp/*` + C++ 标准库，且它测的 API 已有 Windows 等价落地 | `test_network.cpp` 的 HTTP/WebSocket 解析用例；`test_io.cpp` 的 `IOManager` 语义用例（**注意**：后者因造 fd 用了 `::syscall`，整文件按 `近似` 计，见 §2） |
| **近似等价** | 测试要**小改**：换头、错误码映射（`EAGAIN`↔`WSAEWOULDBLOCK`）、`socketpair`→libuv `uv_socketpair` 回环、`SO_RCVTIMEO` 返回码差异、`AF_UNIX` 路径语义 | 全部 `socketpair(AF_UNIX)` 用例；`test_io.cpp` 的 21 处 `::syscall`；`bench_tls.cpp` 的 `poll`/`sched_getaffinity` |
| **测试不迁移（SKIP）** | 测试**测的是 Linux 专属能力**（`LD_PRELOAD` hook 拦截、`/proc/self/fd`、`memfd_create`+`sendfile`、`SIGPIPE`、`fork+waitpid`、`AF_UNIX` 抽象命名空间） | `test_hook_sleep.cpp` **整个文件**（34 点）；`test_hook*.cpp` 全族；`test_http2_stress.cpp` 的 `/proc` |
| **不需迁移** | **纯逻辑测试**（无平台 API），或该行是条件编译指令/注释 | 本模块 **0 点**——每个被扫描到的点都真实引用平台 API；纯逻辑部分（如 HPACK 编解码）未被扫描器计入 204 |

> **已决策（见 `Q01`）**：hook 族整族 SKIP 是**定案**——`LD_PRELOAD` 是 `ld.so` 的符号插入，PE 的 IAT 绑定没有这一层；替代是业务显式走 `go2cpp::network`。

> **红线**：凡「测 Linux 专属能力」的，一律进 `SKIP` 并给四要素，**不得写「不需迁移」掩盖**（`README.md` §7）。
> **本模块的 SKIP 全部集中在 hook 族与 `/proc`/`fork` 类**，判定依据是 `network.md` §1.2 **H1**：`hook.cpp` 整文件 `#ifndef __linux__ #error`，
> Windows 侧只有 `hook_win32_stub.cpp`（2 点的空实现）——**hook 测试在 Windows 上不是「结果不同」，而是「前提不存在」**。

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根 | 本文引用的关键位置 |
|---|---|---|---|
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` | `src/win/tcp.c:1627 uv_socketpair`、`src/win/udp.c:127`（`func_wsarecvfrom = WSARecvFrom`）/`:467 WSARecvFrom`、`src/win/core.c:236 CreateIoCompletionPort`/`:464 GetQueuedCompletionStatusEx`、`src/win/util.c:486 uv_resident_set_memory`、`src/win/thread.c:178 uv_thread_setaffinity`、`src/win/process.c:899 uv_spawn` |
| **curl** | **8.5.0** | `/tmp/refsrc/curl-8.5.0/` | `lib/multi.c:1136 multi_wait`、`:1424 curl_multi_wait`、`:1434 curl_multi_poll`、`lib/select.c:272 Curl_poll` |
| **SDL2** | **2.32.4** | `/tmp/refsrc/SDL2-2.32.4/` | `src/thread/windows/SDL_syssem.c:142`（`WaitOnAddress`，hook 替代方案的等待原语） |
| **OpenSSL** | **4.0.3** | `/tmp/refsrc/openssl-4.0.3/` | `ssl/ssl_lib.c`（`bench_tls.cpp` 的 TLS 本体；Windows 侧同一 API） |

> 所有 `文件:行` 均已在源码树里 `grep`/`read` 复核；行号为该版本真实行号。

### 0.4 行号口径（怎么复核）

1. **点数严格取 `INVENTORY.md` 的分类计数**（按文件 204 对账）；每段「行号清单」是**该文件内真实存在**的平台相关行，
   行号**个数 = 该段点数**，可逐行 `sed -n '<行号>p'` 核对。
2. 扫描器口径**含注释里的 API 引用**；本模块 204 点绝大多数是**真实调用行**（`::syscall`、`socketpair`、`setsockopt`、`nanosleep`），
   注释行仅出现在 `test_hook_behavior.cpp:45` 一处。
3. **平台分支按「块起点」计**；同一行上的多次调用（如 `SYS_write` 出现 2 次）只计 1 点。
4. 同族多行合并成一段四件，但**行号一个不少**列在段首。

### 0.5 边界说明：两个**不属于 204 点**的文件（重要）

| 文件 | 为什么不在 204 点里 | 本文给出的结论 |
|---|---|---|
| `tests/net/test_simulated_network.cpp`（499 行） | 它在 **`tests/net/`** 目录（不是 `tests/network/`），且 `INVENTORY.md` **整个 `tests/net` 目录都未收录**（`grep 'tests/net' INVENTORY.md` 只命中 `tests/network`） | **`等价`**：纯用户态模拟器测试，只 include `go2cpp/net/simulated_network.hpp` + `<chrono>/<cmath>/<cstdint>/<cstdio>/<cstring>/<limits>/<memory>/<thread>/<vector>`，**零 POSIX 头、零 `#ifdef`**。它测丢包率/延迟 p50/带宽/确定性（同种子逐包一致）/乱序，全部是数值断言，Windows 可直接跑。**建议**：单独补一个 `tests/net` 模块的 INVENTORY 行（父任务未覆盖该目录） |
| `tests/network/http_loadgen.go`（8.5 KB） | **Go 文件**，不是 C/C++ 代码点；且任务声明「别人的文件，不要碰」 | 不分析、不修改、不计点。它作为压测客户端与 C++ 测试无代码耦合 |

---

## 1. `test_hook_sleep.cpp`（34 点）：**整个文件 `测试不迁移（SKIP）`**

行号清单（34）：
`109, 112, 115, 116, 121, 122`（场景 1）、`129, 132, 133, 134, 138, 139`（场景 2）、`146, 149, 152, 153, 157, 158`（场景 3）、
`165, 177`（场景 4）、`193, 196, 199, 206, 207, 211, 212`（场景 5）、`219, 223, 238, 242`（场景 6）、`253, 257, 261`（场景 7）

**测试什么**（7 个场景，全部围绕「`nanosleep`/`usleep`/`clock_nanosleep` 被 hook 后是否让出 worker」）：

| 场景 | 行号 | 断言 |
|---|---|---|
| 1. Fiber 里 `nanosleep(100ms)` | `:109-122` | 心跳 Fiber 的计数增量 > 8（**说明 worker 空出来了**）+ 实际耗时 ≥ 90 ms |
| 2. Fiber 里 `usleep(100000)` | `:129-139` | 同上 |
| 3. Fiber 里 `clock_nanosleep(CLOCK_MONOTONIC, 相对 100ms)` | `:146-158` | 同上；`:151` 注释强调「成功返回 0，失败返回 **errno 本身**」 |
| 4. `TIMER_ABSTIME` 且目标已过 | `:165-177` | **立即返回 0**（不 park、不睡） |
| 5. `TIMER_ABSTIME` 且目标在未来 | `:190-212` | park 到点（`:199` 先 `clock_gettime` 取绝对时刻） |
| 6. 普通线程里 `nanosleep` / `nanosleep_f` / `usleep_f` | `:216-242` | 真阻塞（对照组：证明 `*_f` 与 hook 版在非 Fiber 下都能用） |
| 7. 关闭 `HookOp::kNanosleep` 后 | `:250-261` | 仍能睡（`SetOpEnabled` 的非致命项语义） |

**开源库对照**：
- **libuv 1.53.0**：**不提供**「透明拦截 `nanosleep`」的机制。它要求调用方改用 `uv_sleep(ms)`（`src/win/thread.c` 的 `Sleep`）或 `uv_timer_t`；
  事件循环用 IOCP（`src/win/core.c:236 CreateIoCompletionPort`），**从不改写进程内 libc 符号**。
- **curl 8.5.0**：同样不拦截；`lib/multi.c:1434 curl_multi_poll` 是**显式**等待入口，调用方必须把 fd 交进来。
- 机制层的否定证据：Windows 的 DLL 导入是**IAT 绑定到具体模块的导出**，没有 `LD_PRELOAD` 的「先加载者覆盖同名符号」语义，
  也**没有 `dlsym(RTLD_NEXT, name)`**（取「下一个同名符号」）——这正是不等价的**架构级**原因（`network.md` §1.2 H1 与 §1.3 H2）。

**判定**：`测试不迁移（SKIP）`（34/34）。
**SKIP 条件**：**`#if !defined(_WIN32)` 包裹整个文件**（不是运行期探测——因为文件一开头 `#include <unistd.h>`、`:115` 直接调 `::nanosleep`，

> **已决策（见 `Q01`）**：`test_hook_sleep` 的替代断言是「`io::SleepFor(100ms)` 期间心跳计数仍增长」，测同一契约（不阻塞调度器），不是同一机制。
在 Windows 上连编译都过不去）；Windows 侧 `main()` 打印 `[SKIP] 无 LD_PRELOAD：sleep 拦截测试不适用` 并 `return 0`。
（若坚持要「运行期探测」：`GetModuleHandleW(L"go2cpp_hook.dll") == nullptr` 即打印 SKIP——但**编译期门更诚实**，避免出现「二进制里带着一个永假的测试」。）
**替代测试建议**（Windows 上测「同一件事」= **sleep 让出 M，而不是阻塞 worker**）：
1. **显式 API 版**：把 `MeasureHeartbeatDelta` 的心跳断言保留，把 `::nanosleep(&req, &rem)` 换成
   `go2cpp::io::SleepFor(100ms)`（Windows 走 `CreateWaitableTimerEx(HIGH_RESOLUTION)` + `SleepEx` 的 park 路径）；
   断言仍是「心跳计数增量 > 8」——**测的是 park 语义，不是拦截机制**；
2. **Scheduler 计数版（推荐）**：不起心跳 Fiber，直接断言「`SleepFor(100ms)` 期间 `Scheduler::IdleWorkerCount()` 增加 1」，
   用**调度器内部计数**替代「hook 是否生效」这个不可观测前提；
3. **`*_f` 对照**：`nanosleep_f`/`usleep_f` 的显式阻塞版在 Windows 用 `SleepEx(ms, FALSE)`，保留「普通线程真阻塞」的负对照。

**合计**：34 点 = 等价 0 / 近似 0 / SKIP **34** / 不需 0。

---

## 2. `test_io.cpp`（26 点）：`IOManager` 语义 + 取消竞态

行号清单（26）：
`6(<sys/socket.h>) 7(<sys/syscall.h>) 8(<unistd.h>)`、`47/48(socketpair + SOCK_NONBLOCK|SOCK_CLOEXEC)`、
`75, 130, 138, 150, 357, 422, 467, 472, 514, 525, 557, 570, 589, 668, 713, 721, 731, 732, 797, 798, 814`（21 处 `::syscall(SYS_*)`）

**测试什么**：13 个用例（`run_io_tests()` `:958`）——单 P 就绪/超时/取消/关闭（`:112`）、`shutdown` 唤醒无限等待（`:298`）、
嵌套 Fiber IO 传播（`:326`）、就绪-超时竞态（`:370`）、顺序与伪唤醒（`:461`）、同 fd 多等待者电平触发（`:492`）、
双兴趣收缩（`:541`）、立即就绪探测（`:583`）、代际复用与跨 manager 关闭（`:627`）、`WaitAny`/`WaitMany`（`:692`）、
`WaitMany` 立即就绪竞态（`:786`）、`WaitAny` 取消与关闭（`:832`）、后端工厂（`:898`）。
造 fd 与触发就绪全靠 `socketpair(AF_UNIX, SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC)`（`:47-48`）+ `::syscall(SYS_read/SYS_write/SYS_close/SYS_dup2)`。

**开源库对照**：
- **libuv 1.53.0** `src/win/core.c:236 CreateIoCompletionPort` + `:464 GetQueuedCompletionStatusEx` —— Windows 侧「等待多路就绪」的唯一可扩展机制是 IOCP；
  `uv__io_t` 在 Windows 是**每 fd 一个 `AFD`/`OVERLAPPED` 登记**（`src/win/io.c` 的 `uv__io_start/uv__io_stop`），与 epoll 的「注册兴趣、一次 `epoll_wait` 取多个事件」**对象模型不同**；
- **curl 8.5.0** `lib/select.c:272 Curl_poll`（`:317 r = poll(...)`）——用 `poll` 抽象抹平差异，**这正是 `IOManager` 该走的路**：测试只依赖 `WaitFor/WaitAny/WaitMany` 接口，不依赖 epoll 的 `EPOLLET/ONESHOT` 细节。

**判定**：`近似等价`（26/26）。理由：**测试逻辑（等待结果枚举、取消、关闭唤醒、代际保护）跨平台可复用**；需改的只有「造 fd」的 21 处裸 syscall 与 3 个头 + 2 处 socketpair 标志：
1. `:6` `<sys/socket.h>`→`<winsock2.h>`+`<ws2tcpip.h>`；`:7` `<sys/syscall.h>` 删除（`SYS_*` 全部改写）；`:8` `<unistd.h>`→`<io.h>`；
2. `:47/48` `socketpair(AF_UNIX, SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC)` → `uv_socketpair` 同款回环 TCP（libuv 1.53.0 `src/win/tcp.c:1627`），
   `SOCK_NONBLOCK`→`ioctlsocket(FIONBIO)`，`SOCK_CLOEXEC`→`SetHandleInformation(HANDLE_FLAG_INHERIT, 0)`；
3. `::syscall(SYS_write/read, fd, ...)` → `send/recv`（或 `WSASend/WSARecv`）；`SYS_close`→`closesocket`；`SYS_dup2`→`WSADuplicateSocket`（**语义不同，见下**）；
4. **错误码映射**：`EAGAIN`→`WSAEWOULDBLOCK`、`EBADF`→`WSAENOTSOCK`、`EINTR`→`WSAEINTR`（`IOWaitStatus` 已在 `src/network/io.cpp` 做过映射，测试侧只需改「注入 errno」的地方）。

**注意 `SYS_dup2`（`:668`）**：`WSADuplicateSocket` 复制的是「socket 句柄」，不是「fd 编号」，且新句柄不占用同一数值——该用例的「同一底层 socket 换 fd 后旧注册失效」断言**需要重写**（见 §12.5 核实清单 2）。

**合计**：26 点 = 等价 0 / 近似 **26** / SKIP 0 / 不需 0。

---

## 3. `test_network.cpp`（22 点）：地址/socket/HTTP/WebSocket 语义

行号清单（22）：
`93, 102`（SKIP 2）；`277, 733, 734, 735, 889, 912, 967, 1003, 1004, 1005, 1006, 1007`（近似 12）；
`282, 1010, 1083, 1084, 1085, 1095, 1096, 1097`（等价 8）

### 3.1 `AF_UNIX` 地址边界（`:93, 102`，2 点 = SKIP 2）

**测试什么**：`:93` 构造 `sockaddr_un`，`sun_path[0]='x'`、长度 = `offsetof(sockaddr_un, sun_path) + 1`（**短路径 1 字节**）——
`Address::Create` 必须接受，长度减 1 必须拒绝；`:102` 构造「带填充」的 `sun_path`（`:104 sun_path[2]='y'`），
`UnixAddress` 必须拒绝非法填充；`:111` 再把同一结构体的 `sun_family` 改成 `AF_INET`，必须拒绝。

**开源库对照**：**libuv 1.53.0** 的 `uv_pipe_t` 在 Windows 用**命名管道**（`\\.\pipe\...`），`uv_pipe_bind` 收的是**字符串**，不是 `sockaddr_un`；
Windows 10 1803+ 虽然有 `AF_UNIX`（`<afunix.h>`），但 `sun_path` 只支持**文件系统路径**，**抽象命名空间（首字节 `\0`）不支持**，`offsetof` 布局也不保证与 Linux 一致。

**判定**：`测试不迁移（SKIP）`（2 点）。
**SKIP 条件**：`#if defined(AF_UNIX)` **不够**（Windows SDK 也定义 `AF_UNIX`）——必须 `#if defined(__linux__)` 包住 `:88-115`；
Windows 打印 `[SKIP] sockaddr_un 短路径/抽象命名空间语义仅 Linux`。
**替代测试建议**：Windows 侧改用**命名管道路径**测同一「长度/填充校验」逻辑：`UnixAddress` 的 Windows 实现收
`std::wstring`（`\\.\pipe\name`），断言「超长路径拒绝、内嵌 NUL 拒绝、非法前缀拒绝」——**保留 3 条负向断言，换掉 `offsetof` 那两条**。

### 3.2 `socketpair` 与 `SOL_SOCKET` 选项（`:277, 733-735, 889, 912, 967, 1003-1007`，12 点 = 近似 12）

**测试什么**：`:277` 关闭后 `FromFd` 失败；`:733-735` 用 socketpair 造一对已连接流做 `SendAll` 短写/慢读（`:967` 起）；
`:889`/`:912` `set_option(SOL_SOCKET, SO_RCVBUF/SO_SNDBUF, 64KB)` 控制背压；`:1003-1007` 用 `SO_SNDBUF` 制造「发送侧跨多轮等待」。

**开源库对照**：**libuv 1.53.0** `src/win/tcp.c:1627 uv_socketpair`（回环 TCP + `AcceptEx`）；
`SO_RCVBUF`/`SO_SNDBUF` 在 Winsock 同名存在，但 **`setsockopt` 的语义差异**：Windows 的 `SO_SNDBUF` 是**提示值**（内核可加倍），实际容量要靠 `getsockopt` 回读。

**判定**：`近似等价`（12 点）。**改法**：socketpair→`uv_socketpair`；`SOL_SOCKET` 选项保留，但断言从「等于配置值」改为「≥ 配置值」；
错误码 `EAGAIN`→`WSAEWOULDBLOCK`；`:282` 的「对已关闭 fd 调 `FromFd` 必须失败」在 Windows 用 `INVALID_SOCKET` 判定。

### 3.3 纯语义用例（`:282, 1010, 1083-1085, 1095-1097`，8 点 = 等价 8）

**测试什么**：`:282` `Socket::FromFd` 的无效句柄拒绝；`:1010` 发送侧「总超时」生效；`:1083-1097` 受管 Fiber 走 `IOManager::wait_for`
时「另一线程 `send` 能唤醒它」——断言的是 `Socket`/`IOManager` 的跨平台契约。
**开源库对照**：**libuv 1.53.0** `src/win/core.c:464 GetQueuedCompletionStatusEx`（Fiber 等待由完成端口唤醒）；
**curl 8.5.0** `lib/multi.c:1136 multi_wait`（同一「等 fd 就绪再继续」的模型）。
**判定**：`等价`（8/8）——这些断言不依赖 `AF_UNIX`，Windows 后端（`io_backend_wsa_poll.cpp`）提供同一 `IOManager` 接口。
**迁移方案**：不改（前提是 §3.2 的 socketpair 已换成回环对）。

**合计**：22 点 = 等价 **8** / 近似 **12** / SKIP **2** / 不需 0。

---

## 4. hook 全族（56 点）：**本模块 SKIP 的主体**


> **已决策（见 `Q01`）**：这 6 个文件的共同根因按定案处理——**不实现 Windows hook 层**，整族 `#if !defined(_WIN32)`；不要逐个文件造 IAT hook 兼容层。
> **共同前提**：这 6 个文件测的都是 `LD_PRELOAD` 拦截后的行为。Windows **没有** `LD_PRELOAD`、**没有** `dlsym(RTLD_NEXT)`、
> Windows 的 DLL 符号不能靠「同名导出」覆盖（见 `network.md` §1.2 H1、§1.3 H2）。因此**凡以 hook 生效为前提的断言，一律 SKIP**；
> 只有「不依赖拦截、只依赖 socket/pipe 语义」的点才判近似。

### 4.1 `test_hook_p0.cpp`（16 点 = 近似 6 / SKIP 10）

行号：`209, 212, 222, 234, 236, 238`（近似 6）；`31(<sys/ioctl.h>) 70(socketpair) 94, 97, 99, 144, 163, 165, 167, 169`（SKIP 10）

**测试什么**：4 个 P0 场景——
1. `SO_RCVTIMEO` 超时 → `EAGAIN`（`:94-121`，`:97` `setsockopt`、`:99` 断言）；
2. `SO_SNDTIMEO` 超时 → `EAGAIN`（`:163-193`，`:144` 先用 `SYS_sendto(MSG_DONTWAIT)` 填满发送缓冲、`:165` `FillSendBuffer`、`:167` `setsockopt`）；
3. 白名单外 `ioctl` 透传（`:209-238`：`SIOCGIFINDEX` 必须成功、未知命令必须返回内核错误**而不是伪造 `ENOTSUP`**）；
4. `EINTR` 重试预算（`:234-238`）。

**开源库对照**：**libuv 1.53.0** `src/win/udp.c:127`（`func_wsarecvfrom`）/`:467 WSARecvFrom`——Windows 侧 `SO_RCVTIMEO` 到期返回 **`WSAETIMEDOUT`**，
**不是 `EAGAIN`**（这是 POSIX `socket(7)` 的契约，Winsock 明确不同）；`ioctl` 在 Winsock 是 `ioctlsocket`，只支持 `FIONBIO/FIONREAD` 等少数命令，
`SIOCGIFINDEX` 无对应（要用 `GetAdaptersAddresses`）。

**判定**：
- `测试不迁移（SKIP）`（10 点）：`SO_RCVTIMEO`/`SO_SNDTIMEO` 的 **`EAGAIN` 契约**与 `ioctl` 透传是 **hook 层**的行为（hook 把超时改写成 `EAGAIN` 并让出 Fiber），Windows 无 hook 层，测不到；
- `近似等价`（6 点）：`:209/212` 的 `SIOCGIFINDEX` 改写为 `GetAdaptersAddresses` 取接口索引；`:222/234/236/238` 的「未知命令返回内核错误、不得伪造 `ENOTSUP`」在 Windows 用 `ioctlsocket(FIONREAD, 未知命令)` 复刻（错误码 `WSAEINVAL`/`WSAENOTSOCK`）。

**SKIP 条件**：`:85-200` 两个超时场景 `#if defined(__linux__)`；Windows 打印 `[SKIP] SO_RCVTIMEO 的 EAGAIN 契约依赖 hook 层`。
**替代测试建议**：改测 **`go2cpp::io::Read` 的超时结果**：Windows 下 `Read(fd, buf, n, 30ms)` 返回 `IOWaitStatus::kTimeout`（库内已把 `WSAETIMEDOUT` 归一化），
断言「耗时 ≥ 30 ms 且状态为 Timeout」——**测的是库的归一化契约，不是 hook 的 errno 改写**。

**合计**：16 点 = 等价 0 / 近似 **6** / SKIP **10** / 不需 0。

### 4.2 `test_hook.cpp`（16 点 = 近似 2 / SKIP 14）

行号：`546, 821`（近似 2——`::pipe()` 场景）；`6(<sys/eventfd.h>) 7(<sys/ioctl.h>) 73(socketpair) 129(::usleep) 151/248(setsockopt SO_RCVTIMEO) 262/320/323/326(mmap PROT_NONE + EFAULT) 379/387(epoll 重注册 + SYS_read) 450(eventfd) 509(nanosleep 300ms)`（SKIP 14）

**测试什么**：hook 的行为细节——`SO_RCVTIMEO` 到期返回 `EAGAIN`（`:151-260`）；**非法指针 `mmap(PROT_NONE)` 后传给 `read` 必须返回 `EFAULT` 而不是崩溃**（`:320-330`）；
`epoll` 重注册后旧注册失效（`:374-390`）；`eventfd`（hook 明确不接管的 fd）走 `BlockingRegion`（`:443-460`）；
`nanosleep(300ms)` 触发 `long_syscall` 阈值（`:504-510`）；`:546/821` 是 `pipe` 在 hook 下的行为。

**开源库对照**：**libuv 1.53.0** `src/win/core.c:236`（IOCP）——Windows 侧没有 `epoll_ctl` 可重注册；`mmap(PROT_NONE)`+`EFAULT` 在 Windows 对应
`VirtualAlloc(PAGE_NOACCESS)` + 结构化异常（`EXCEPTION_ACCESS_VIOLATION`，**不是 errno**）；`eventfd` 无对应（libuv 用 `uv_async_t`）。

**判定**：`近似等价`（2 点：`:546/821` 的 pipe 场景改用 `CreatePipe` 后可保留「未接管 fd 不被 hook」的断言）；
`测试不迁移（SKIP）`（14 点）。
**SKIP 条件**：整个文件 `#if defined(__linux__)`（它 `#include <sys/eventfd.h>`/`<sys/mman.h>`/`<poll.h>` 等 9 个头，Windows 编不过）。
**替代测试建议**：
1. **`EFAULT` 契约** → 改用 `VirtualAlloc(PAGE_NOACCESS)` + `__try/__except`，断言 `EXCEPTION_ACCESS_VIOLATION`——**语义从 errno 变 SEH，但「不能静默成功/崩溃」的契约保留**；
2. **「未接管 fd 不被 hook」** → 改测 `go2cpp::io::IsManaged(fd)` 返回 false 时 `Read` 走同步路径（用 `CreateEvent` 做「不可等待」的 fd 替身）；
3. **`nanosleep` 触发 `long_syscall`** → 在 Windows 用 `SleepEx(300)`（**不可 alert**）触发 sysmon 标记（`test_worker_lifecycle.cpp` 场景 2 已是这个形态）。

**合计**：16 点 = 等价 0 / 近似 **2** / SKIP **14** / 不需 0。

### 4.3 `test_hook_correctness.cpp`（13 点 = 近似 2 / SKIP 11）

行号：`48(<sys/socket.h>) 49(<unistd.h>)`（近似 2）；`80, 93, 271, 304, 308, 365, 453, 494, 532, 566, 603`（SKIP 11）

**测试什么**：5 组「hook 与 `*_f` 对照」——非 socket fd 零影响（`:147-250`）、socket fd 正确 park（`:253-338`）、
`os::File` 与 hook 共存（`:341-432`）、`*_f`/hook 混用一致（`:435-511`）、压力竞态（`:514-630`）。
`:93` 的 `Pair::Open()` 是 socketpair 封装，每个场景各建一对（`:271/304/365/453/494/532/566/603`）。

**开源库对照**：**libuv 1.53.0** `src/win/tcp.c:1627 uv_socketpair`（socketpair 替身）；**没有**「hook 版 vs raw 版」的对照概念——
libuv 的 `uv_read_start`（异步）与 `uv_fs_read`（同步线程池）是**两条显式 API**，不存在「同一 `read` 被透明改写」的分叉。

**判定**：`近似等价`（2 点：头替换）；`测试不迁移（SKIP）`（11 点）——「hook 版」这个被测对象在 Windows 不存在，
「零影响/正确 park」的对照失去意义。
**SKIP 条件**：整文件 `#if defined(__linux__)`；Windows 打印 `[SKIP] 无 hook 层，无 hook/*_f 对照`。
**替代测试建议**：把对照改成 **`io::Read`（协作）vs `::recv`（同步）** 两条**显式** API 的对照：
断言「前者让出 worker（心跳继续），后者阻塞 worker（心跳停）」——`test_hook_raw.cpp` 的场景 3 已经是这个形态（见 §4.4）。

**合计**：13 点 = 等价 0 / 近似 **2** / SKIP **11** / 不需 0。

### 4.4 `test_hook_raw.cpp`（7 点 = 近似 2 / SKIP 5）

行号：`61, 88`（近似 2：场景 1「基本往返 + 不递归」、场景 2「普通线程里也能用」）；`26(<sys/socket.h>) 27(<sys/time.h>) 45(socketpair) 53(setsockopt SO_RCVTIMEO) 124(场景 3)`（SKIP 5）

**测试什么**：`read_f`（raw 版，**不** park）的语义——场景 3 断言「Fiber 里 `read_f` 真的阻塞 worker（心跳停）」，场景 4 断言「`read_f` 的 errno 与 libc 一致」。
**开源库对照**：**libuv 1.53.0** 的对应物是 `uv_fs_read`/同步 `recv`（阻塞线程）；**curl 8.5.0** `lib/multi.c` 的 `multi_wait` 也是「阻塞线程」的显式等待。
**判定**：`近似等价`（2 点：`:61/88` 的「普通线程里能用」换成 Windows 同步 `recv` 后可保留）；`SKIP`（5 点：「raw 版 vs hook 版」的对照前提不存在）。
**SKIP 条件**：整文件 `#if defined(__linux__)`。
**替代测试建议**：Windows 侧只保留「同步 `recv` 阻塞 worker」的负对照（用调度器 worker 空闲计数断言），删掉「与 hook 版对照」的部分。

**合计**：7 点 = 等价 0 / 近似 **2** / SKIP **5** / 不需 0。

### 4.5 `test_hook_fifo.cpp`（2 点 = SKIP 2）

行号：`72, 73`（`::pipe(fds)` 与失败断言）
**测试什么**：FIFO 上 `::read`（hook 版）必须 park（`:126-144`）、`read_f` 必须真阻塞（`:145-157`）、缓冲区满时 `write` 也 park（`:158-172`）。
**开源库对照**：**libuv 1.53.0** `src/win/pipe.c`（命名管道 + `OVERLAPPED`）——Windows **无匿名 FIFO**，`pipe(2)` 的「半双工、无名字、可 `poll`」语义没有同名等价。
**判定**：`测试不迁移（SKIP）`（2/2）。
**SKIP 条件**：整文件 `#if defined(__linux__)`（`:39 <fcntl.h>`、`:40 <unistd.h>`、`:72 ::pipe`）。
**替代测试建议**：用 `CreatePipe` + `ReadFile` 重叠 IO 复刻「读阻塞→park」的断言；`read_f` 对照改成「同步 `ReadFile` 阻塞 worker」。

**合计**：2 点 = 等价 0 / 近似 0 / SKIP **2** / 不需 0。

### 4.6 `test_hook_behavior.cpp`（2 点 = SKIP 2）

行号：`45`（注释：**本文件没有注册进 ctest，因为当前会失败**——它证明了「没有 `IOManager` 绑定时 hook 开关看起来完全无效」这个真实陷阱）、
`84`（`<unistd.h>`）
**测试什么**：hook 开关的三种语义（开/关/幂等）+ 心跳差值证明开关真的改变行为（`:154-174`）。
**开源库对照**：**libuv 1.53.0** / **curl 8.5.0** 均不提供「运行期开关拦截」的概念（它们是库，不是 hook 层）。
**判定**：`测试不迁移（SKIP）`（2/2）。
**SKIP 条件**：整文件 `#if defined(__linux__)`；Windows 打印 `[SKIP] 无 hook 开关`。
**替代测试建议**：Windows 侧改为「`io::Read` 与同步 `recv` 的行为差」开关——用 `SchedulerConfig::enable_cooperative_io`（若存在）或直接删测。
**备注**：该文件**当前在 Linux 上就是失败的、且未进 ctest**——迁移时**不要把它当成必须通过的验收**（如实记录，不掩盖）。

**合计**：2 点 = 等价 0 / 近似 0 / SKIP **2** / 不需 0。

---

## 5. `bench_tls.cpp`（11 点 = 近似 11）

行号：`38(<arpa/inet.h>) 39(<fcntl.h>) 40(<netinet/in.h>) 41(<poll.h>) 42(<sched.h>) 43(<sys/socket.h>)`、
`151(socket(AF_INET)) 157(setsockopt SO_REUSEADDR) 284(socket) 307(getsockopt SO_ERROR) 665(sched_getaffinity)`

**测试什么**：TLS 握手/吞吐基准——自签证书起本地 TLS 服务端（`:87-256`）、裸 OpenSSL 客户端（`:257-390`）、
三组场景（`:391` 起：握手延迟、吞吐、连接复用）；用 `poll` 等监听 fd 可读，用 `sched_getaffinity` 把客户端绑核。

**开源库对照**：
- **OpenSSL 4.0.3** `ssl/ssl_lib.c`（TLS 本体，Windows 同一 API）——**这部分测试可原样跨平台**；
- **libuv 1.53.0** `src/win/core.c:236 CreateIoCompletionPort`（`poll`→IOCP/`WSAPoll`）、`src/win/thread.c:178 uv_thread_setaffinity`（`sched_getaffinity`）；
- **curl 8.5.0** `lib/multi.c:1434 curl_multi_poll`（同一「等 fd 就绪」的显式封装）。

**判定**：`近似等价`（11/11）。**改法**：
1. `:38-43` 头 → `<winsock2.h>`/`<ws2tcpip.h>`/`<windows.h>`；
2. `:151/284` `::socket(AF_INET, SOCK_STREAM|SOCK_CLOEXEC, 0)` → `WSASocketW`（`WSA_FLAG_OVERLAPPED`）；
3. `:157` `SO_REUSEADDR` 保留，但 Windows 上要**同时** `SO_EXCLUSIVEADDRUSE` 才等价于 Linux 的「TIME_WAIT 可复用但不被劫持」；
4. `:307` `getsockopt(SO_ERROR)` 返回 `WSAE*`，断言侧统一映射；
5. `:665` `sched_getaffinity` → `SetThreadAffinityMask`。
**断言不变**（握手 ms、吞吐 MiB/s 的上下界）。

**合计**：11 点 = 等价 0 / 近似 **11** / SKIP 0 / 不需 0。

---

## 6. `test_net_batch.cpp`（11 点 = 近似 5 / SKIP 6）

行号：`14(<arpa/inet.h>) 16(<fcntl.h>) 435, 459, 723`（近似 5）；`15(<dirent.h>) 17(<signal.h>) 262, 265(/proc/self/fd) 491, 526(sendfile)`（SKIP 6）

**测试什么**：UDP 批量收发（连接/非连接、部分完成、超时、跨线程取消、错误路径）+ **`sendfile` 零拷贝**（`:431-560`）+ 5 个真实场景（`:646-800`）；
`:262/265` 用 `opendir("/proc/self/fd")` 枚举 fd 做**泄漏检测**；`:806` `signal(SIGPIPE, SIG_IGN)` 兜底。
**开源库对照**：
- **libuv 1.53.0** `src/win/udp.c:127/467`（`WSARecvFrom`）——批量收包在 Windows 用 `WSARecvMsg`/多次 `WSARecvFrom`，**没有 `recvmmsg`**；
- `sendfile` 在 Windows 是 `TransmitFile`/`CopyFile`，但 **`memfd_create`（`:435` 附近用于造内存文件）没有等价**；
- `/proc/self/fd` 枚举 → `GetProcessHandleCount`（只有计数）或 `NtQuerySystemInformation`（要提权）；
- `SIGPIPE` 在 Windows **不存在**（Winsock 用 `WSAECONNRESET`/`WSAENOTCONN`，`send` 不会杀进程）——所以 `:806` 是 Linux 专用兜底。

> **已决策（见 `Q04`）**：泄漏检测改「句柄计数差值 ≤ 8」；`NtQuerySystemInformation` 只进排障工具，不进测试默认路径（未文档化，不能当契约）。

**判定**：`近似等价`（5 点：`:14/16` 头、`:435/459` 的 `sendfile` 慢读/EOF 断言可改用 `TransmitFile`、`:723` 场景入口）；
`测试不迁移（SKIP）`（6 点：`/proc/self/fd` 泄漏检测 2 点、`SIGPIPE` 2 点、`memfd_create`+`sendfile` 的对端关闭/EPIPE 语义 2 点）。
**SKIP 条件**：`:258-300`（fd 泄漏检测）与 `:800-810`（SIGPIPE）`#if defined(__linux__)`；sendfile 用例 `#if !defined(_WIN32)`。
**替代测试建议**：fd 泄漏 → 用 `GetProcessHandleCount()` 前后差值断言（**只能断「不增长」**，不能枚举）；
`SIGPIPE` → **不需要替代**（Windows 本来就不会因写已关闭 socket 被杀，这条反而是「Windows 更安全」的证据，测试可删）；
`sendfile` → `TransmitFile`（重叠 IO 版），断言「接收端字节完全一致 + 发送端无用户态拷贝」。

**合计**：11 点 = 等价 0 / 近似 **5** / SKIP **6** / 不需 0。

---

## 7. HTTP/2 族（23 点）

### 7.1 `test_http2_boundary.cpp`（9 点 = 近似 7 / SKIP 2）

行号：`39(<sys/wait.h>) 40(<unistd.h>) 98(fork) 111(waitpid WNOHANG) 116(kill SIGKILL) 117(waitpid) 121(usleep) 123(WIFSIGNALED) 125(WTERMSIG)`
**测试什么**：畸形帧（`:146`）、HPACK 攻击（`:263`）、CONTINUATION 攻击（`:340`）、流控攻击（`:397`）、随机变异 fuzz（`:478`）——
**每个用例在 `fork` 子进程里跑，父进程超时 `SIGKILL`**，断言「子进程没有崩、没有 OOM」。
**开源库对照**：**libuv 1.53.0** `src/win/process.c:899 uv_spawn`（`:1132 CreateProcessW`）——子进程隔离能力等价，
**但没有 `WIFSIGNALED`/`WTERMSIG`**；HTTP/2 解析本身在 Windows 侧同一实现（`src/network/http2/*`），**不受平台影响**。
**判定**：`近似等价`（7 点：`:39/40` 头、`:98/111/116/117/121` 换成 `CreateProcessW`+`WaitForSingleObject`+`TerminateProcess`）；
`测试不迁移（SKIP）`（2 点：`:123/125` 的「被哪个信号杀」判定）。
**SKIP 条件**：`:121-127` 的状态判定 `#if defined(__linux__)`；Windows 改用 `GetExitCodeProcess`（`STILL_ACTIVE`/`0`/`0xC0000409`）。
**替代测试建议**：`CreateProcessW` 自身 exe + `WaitForSingleObject(handle, 5s)`；超时 `TerminateProcess`；
断言「退出码 == 0（正常拒绝畸形帧）或 == 预期错误码（显式 abort）」。**测的是「畸形输入不崩」，这一点完全可跨平台**。

**合计**：9 点 = 等价 0 / 近似 **7** / SKIP **2** / 不需 0。

### 7.2 `test_http2_state_matrix.cpp`（5 点 = 近似 5）

行号：`517, 518, 523, 524`（socketpair 造连接）、`571`（另一个 socketpair 造 dead pair）
**测试什么**：HTTP/2 流状态机矩阵（idle/reserved/open/half-closed/closed × 收发事件，`:171-230`）、随机事件序列（`:329`）、
双线程并发驱动（`:357`）、连接级事件（`:407-500`）、writer 写已关闭 fd（`:568`，注释「不会触发 `SIGPIPE`」）。
**开源库对照**：**libuv 1.53.0** `src/win/tcp.c:1627 uv_socketpair`（连接替身）；`:756` 的 `signal(SIGPIPE, SIG_IGN)` 在 Windows 不需要（无 `SIGPIPE`）。
**判定**：`近似等价`（5/5）：socketpair→回环对；`SIGPIPE` 兜底在 Windows 直接删（`#if !defined(_WIN32)`）。
**合计**：5 点 = 等价 0 / 近似 **5** / SKIP 0 / 不需 0。

### 7.3 `test_http2_stress.cpp`（3 点 = SKIP 3）

行号：`28`、`68`（`/proc/self/status` 的 `VmRSS`）、`83`（`/proc/loadavg` 的 1 分钟负载）
**测试什么**：pipeline 吞吐、串行延迟 p50/p90/p99、大 body 流控、连接复用（HPACK 动态表）、HPACK 压力、CONTINUATION 压力（`:196-630`）；
**每次压测前后读 `/proc` 记录 RSS 与负载**，用于判断「内存放大」与「机器是否空闲」。

> **已决策（见 `Q03`）**：`test_http2_stress` 的 `ReadLoad1` 在 Windows 上删掉（`getloadavg` 不可能等价），负载门禁改用 `GetSystemTimes` 的 CPU 利用率。
**开源库对照**：**libuv 1.53.0** `src/win/util.c:486 uv_resident_set_memory`（`GetProcessMemoryInfo`）——RSS 可替代；**loadavg 无等价**（见 `tests-concurrency.md` §12.5）。
**判定**：`测试不迁移（SKIP）`（3/3）。
**SKIP 条件**：`#if defined(__linux__)` 包住 `ReadVmRss()`/`ReadLoad1()`；Windows 用 `GetProcessMemoryInfo` 取 RSS，负载改用 `GetSystemTimes` 自算 CPU 占用并**重新标定门禁阈值**。
**替代测试建议**：RSS → `PROCESS_MEMORY_COUNTERS_EX.WorkingSetSize`（与 VmRSS 近似同量）；负载 → `GetSystemTimes` 的 idle/total 比值。

**合计**：3 点 = 等价 0 / 近似 0 / SKIP **3** / 不需 0。

### 7.4 `test_fiber_transport.cpp`（6 点 = 近似 6）

行号：`11`、`28(<sys/socket.h>) 29(<unistd.h>) 53(socketpair) 67(场景 1 往返) 114(场景 2 HTTP/2 闭环)`
**测试什么**：`FiberTransport` 的读写往返（`:62-108`）+ socketpair 上的完整 HTTP/2 请求/响应闭环（`:109-230`）。
**开源库对照**：**libuv 1.53.0** `src/win/tcp.c:1627 uv_socketpair`。
**判定**：`近似等价`（6/6）：换头 + socketpair→回环对；**HTTP/2 帧断言一行不改**。
**合计**：6 点 = 等价 0 / 近似 **6** / SKIP 0 / 不需 0。

---

## 8. `test_io_audit.cpp`（7 点 = 近似 5 / SKIP 2）

行号：`21(<sys/socket.h>) 22(<sys/syscall.h>) 23(<unistd.h>) 55, 56(socketpair + SOCK_NONBLOCK|SOCK_CLOEXEC)`（近似 5）；
`62(::syscall(SYS_close)) 288(::syscall(SYS_write))`（SKIP 2）

**测试什么**：IO 审计——检查 `IOManager` 的注册/注销/代际计数是否与实际 fd 生命周期一致（`:55-62` 造对、`:288` 触发一次写）。
**开源库对照**：**libuv 1.53.0** `src/win/tcp.c:1627 uv_socketpair`；`SYS_close`→`closesocket`。
**判定**：`近似等价`（5 点）；`SKIP`（2 点）——裸 `SYS_close`/`SYS_write` 在 Windows 无 `syscall(2)`；**但这两点其实可机械替换为 `closesocket`/`send`**（见 §12.5 核实清单 3：保守标 SKIP）。
**SKIP 条件**：两处 `::syscall` 用 `#if defined(__linux__)`，Windows 分支写 `closesocket(fd)`/`send(fd, ...)`。
**替代测试建议**：审计断言（注册数、代际号）与平台无关，**改完 syscall 即可原样跑**——这是最容易在 Windows 上恢复的一个文件。
**合计**：7 点 = 等价 0 / 近似 **5** / SKIP **2** / 不需 0。

---

## 9. `test_sse.cpp`（6 点 = 近似 6）

行号：`152, 153, 154, 188, 189, 190`（两组 `socketpair` + `Socket::FromFd`）
**测试什么**：SSE（Server-Sent Events）解析——事件切分、`data:`/`event:`/`id:` 字段、`retry:`、多行 data 拼接、心跳注释行（`:1-318`）。
**开源库对照**：**libuv 1.53.0** `src/win/tcp.c:1627 uv_socketpair`（连接替身）；SSE 解析本身是纯文本协议，**无平台依赖**。
**判定**：`近似等价`（6/6）：socketpair→回环对，断言不变。
**合计**：6 点 = 等价 0 / 近似 **6** / SKIP 0 / 不需 0。

---

## 10. `bench_net_batch.cpp`（5 点 = 近似 5）

行号：`84, 90(SO_RCVBUF/SO_SNDBUF)`、`248, 249(同左)`、`478(场景入口)`
**测试什么**：UDP 批量 vs 逐条 `sendto` 的吞吐/系统调用数对比（`:315` 起）、TCP `writev` 批量（`:336`）。
**开源库对照**：**libuv 1.53.0** `src/win/udp.c:467 WSARecvFrom`（批量收在 Windows 用 `WSARecvMsg`）。
**判定**：`近似等价`（5/5）：`SO_RCVBUF/SO_SNDBUF` 断言从「等于」改「≥」；`writev`→`WSASend`（多 `WSABUF`，**语义正好对应**）。
**合计**：5 点 = 等价 0 / 近似 **5** / SKIP 0 / 不需 0。

---

## 11. 服务端 / 端到端（3 点）

### 11.1 `net_perf_server.cpp`（2 点 = 近似 2）

行号：`69(void HandleSignal(int))`、`118(set_option(SOL_SOCKET, SO_REUSEADDR))`
**测试什么**：HTTP/WS/MQTT/CoAP 四个 perf server 的启动与优雅退出（`:63` `SIGTERM/SIGINT` 置位）。
**开源库对照**：**libuv 1.53.0** `src/win/thread.c`（无信号）；Windows 控制台用 `SetConsoleCtrlHandler` 替代 `SIGTERM/SIGINT`。
**判定**：`近似等价`（2/2）：`HandleSignal` → `BOOL WINAPI CtrlHandler(DWORD)`；`SO_REUSEADDR` 语义见 §5 第 3 条。
**合计**：2 点 = 等价 0 / 近似 **2** / SKIP 0 / 不需 0。

### 11.2 `test_http_e2e.cpp`（1 点 = 近似 1）

行号：`31(<unistd.h>)`
**测试什么**：`Router`/`StaticFiles`/`http::Server`/`bento::HttpServer` 的端到端（`:165-660`），含 Range/304/目录穿越/pipelining/SSE/并发 8×50。
**开源库对照**：**curl 8.5.0** `lib/multi.c:1434 curl_multi_poll`（客户端等待模型）；服务端本体无平台依赖。
**判定**：`近似等价`（1/1）：只需删 `<unistd.h>`（改用 `<io.h>`/`<process.h>`），其余断言不动。
**合计**：1 点 = 等价 0 / 近似 **1** / SKIP 0 / 不需 0。

---

## 12. 模块总表

### 12.1 逐文件对账（点数 + 四档分解）

| 文件 | 点数 | 等价 | 近似 | SKIP | 不需 | 章节 |
|---|---:|---:|---:|---:|---:|---|
| `test_hook_sleep.cpp` | 34 | 0 | 0 | 34 | 0 | §1 |
| `test_io.cpp` | 26 | 0 | 26 | 0 | 0 | §2 |
| `test_network.cpp` | 22 | 8 | 12 | 2 | 0 | §3 |
| `test_hook_p0.cpp` | 16 | 0 | 6 | 10 | 0 | §4.1 |
| `test_hook.cpp` | 16 | 0 | 2 | 14 | 0 | §4.2 |
| `test_hook_correctness.cpp` | 13 | 0 | 2 | 11 | 0 | §4.3 |
| `test_hook_raw.cpp` | 7 | 0 | 2 | 5 | 0 | §4.4 |
| `test_hook_fifo.cpp` | 2 | 0 | 0 | 2 | 0 | §4.5 |
| `test_hook_behavior.cpp` | 2 | 0 | 0 | 2 | 0 | §4.6 |
| `bench_tls.cpp` | 11 | 0 | 11 | 0 | 0 | §5 |
| `test_net_batch.cpp` | 11 | 0 | 5 | 6 | 0 | §6 |
| `test_http2_boundary.cpp` | 9 | 0 | 7 | 2 | 0 | §7.1 |
| `test_http2_state_matrix.cpp` | 5 | 0 | 5 | 0 | 0 | §7.2 |
| `test_http2_stress.cpp` | 3 | 0 | 0 | 3 | 0 | §7.3 |
| `test_fiber_transport.cpp` | 6 | 0 | 6 | 0 | 0 | §7.4 |
| `test_io_audit.cpp` | 7 | 0 | 5 | 2 | 0 | §8 |
| `test_sse.cpp` | 6 | 0 | 6 | 0 | 0 | §9 |
| `bench_net_batch.cpp` | 5 | 0 | 5 | 0 | 0 | §10 |
| `net_perf_server.cpp` | 2 | 0 | 2 | 0 | 0 | §11.1 |
| `test_http_e2e.cpp` | 1 | 0 | 1 | 0 | 0 | §11.2 |
| **合计** | **204** | **8** | **103** | **93** | **0** | 11 节 |

**对账**：8 + 103 + 93 + 0 = **204**；20 个文件逐行相加 = 204（与 `INVENTORY.md` §`tests/network` 一致）。

### 12.2 四档分布

| 判定 | 点数 | 占比 | 说明 |
|---|---:|---:|---|
| `等价` | 8 | 3.9% | `test_network.cpp` 的 8 个纯语义用例（`Socket`/`IOManager` 契约，不依赖 `AF_UNIX`） |
| `近似等价` | 103 | 50.5% | 主要是 `socketpair`→libuv `uv_socketpair`（约 60 点）、`::syscall(SYS_*)`→Winsock（21 点）、`poll`/`sched_getaffinity`/`getrusage`→Win32（约 20 点） |
| `测试不迁移（SKIP）` | 93 | 45.6% | 6 类能力：**`LD_PRELOAD` hook**（78 点 = sleep 34 + hook 族 44）、**`/proc` 观测**（5 点：§6 的 2 点 + §7.3 的 3 点）、**`fork/waitpid` 信号状态**（2 点）、**`SIGPIPE`/`memfd`/`sendfile`**（4 点）、**`AF_UNIX` 抽象命名空间**（2 点）、**裸 `syscall(2)`**（2 点） |
| `不需迁移` | 0 | 0% | 本模块被扫描到的点**全部真实引用平台 API**；纯逻辑部分（HPACK/Huffman/帧编解码）没有平台点，故未计入 204 |

### 12.3 SKIP 清单（每项四要素已给，索引到节）

| # | 测试文件 | SKIP 点 | 能力 | 为什么 Windows 没有 | SKIP 条件 | 替代测试 | 节 |
|---|---|---:|---|---|---|---|---|
| 1 | `test_hook_sleep.cpp` | 34 | `LD_PRELOAD` 拦截 `nanosleep`/`usleep`/`clock_nanosleep`，把阻塞 sleep 变 fiber park | Windows 无 `LD_PRELOAD`；DLL 导入按 IAT 绑定，同名导出不能覆盖；无 `dlsym(RTLD_NEXT)` | **整文件** `#if !defined(_WIN32)`（编译期，不是运行期探测） | `io::SleepFor(100ms)` + 「心跳计数增量 > 8」；或 `Scheduler::IdleWorkerCount()` | §1 |
| 2 | `test_hook_p0.cpp` | 10 | hook 把 `SO_RCVTIMEO/SO_SNDTIMEO` 超时改写成 `EAGAIN` 并 park | Winsock 超时返回 `WSAETIMEDOUT`；无 hook 层改写 | `:85-200` `#if defined(__linux__)` | 改测 `io::Read(..., 30ms)` 返回 `IOWaitStatus::kTimeout`（库内已归一化） | §4.1 |
| 3 | `test_hook.cpp` | 14 | hook 下 `EPOLL` 重注册 / `mmap(PROT_NONE)`+`EFAULT` / `eventfd` / `nanosleep` 触发 `long_syscall` | 无 epoll；无 errno `EFAULT`（是 SEH）；无 eventfd；无 hook | 整文件 `#if defined(__linux__)`（9 个 POSIX 头） | `VirtualAlloc(PAGE_NOACCESS)`+`__try/__except`；`SleepEx(300)` 触发 sysmon | §4.2 |
| 4 | `test_hook_correctness.cpp` | 11 | 「hook 版 vs `*_f` raw 版」的对照 | 无 hook 层，对照前提不存在 | 整文件 `#if defined(__linux__)` | 改对照为「`io::Read`（协作）vs `::recv`（同步）」 | §4.3 |
| 5 | `test_hook_raw.cpp` | 5 | `read_f` 与 hook 版 ra w的 errno/心跳对照 | 同上 | 整文件 `#if defined(__linux__)` | 只保留「同步 `recv` 阻塞 worker」的负对照 | §4.4 |
| 6 | `test_hook_fifo.cpp` | 2 | FIFO（匿名 pipe）上 hook 读 park / `read_f` 真阻塞 | Windows 无匿名 FIFO；无 hook | 整文件 `#if defined(__linux__)` | `CreatePipe`+重叠 `ReadFile`；同步 `ReadFile` 负对照 | §4.5 |
| 7 | `test_hook_behavior.cpp` | 2 | hook 运行期开关（`SetOpEnabled`）改变行为 | 无 hook 层 | 整文件 `#if defined(__linux__)` | 删测或改测 `SchedulerConfig` 的协作 IO 开关；**该文件在 Linux 上本来就失败、未进 ctest** | §4.6 |
| 8 | `test_net_batch.cpp` | 6 | `/proc/self/fd` 泄漏检测；`SIGPIPE`；`memfd_create`+`sendfile` 的 EPIPE 语义 | 无 `/proc`；无 `SIGPIPE`；无 `memfd_create` | 对应用例 `#if defined(__linux__)` | `GetProcessHandleCount` 差值；`SIGPIPE` 无需替代（Windows 不杀进程）；`TransmitFile` | §6 |
| 9 | `test_http2_boundary.cpp` | 2 | `WIFSIGNALED`/`WTERMSIG` 判定「子进程被哪个信号杀」 | Windows 子进程只有退出码，无信号 | `:121-127` `#if defined(__linux__)` | `GetExitCodeProcess`（0 / `0xC0000409` / `STILL_ACTIVE`） | §7.1 |
| 10 | `test_http2_stress.cpp` | 3 | `/proc/self/status` 的 VmRSS、`/proc/loadavg` | 无 `/proc`；无 loadavg 派生量 | `#if defined(__linux__)` 包住 `ReadVmRss/ReadLoad1` | `GetProcessMemoryInfo`；`GetSystemTimes` 自算 CPU 占用（阈值重标定） | §7.3 |
| 11 | `test_io_audit.cpp` | 2 | 裸 `SYS_close`/`SYS_write` | 无 `syscall(2)` | 两处 `#if defined(__linux__)` | `closesocket`/`send`（**最易恢复的一组**） | §8 |
| 12 | `test_network.cpp` | 2 | `sockaddr_un` 短路径/填充语义 | Windows `afunix.h` 只支持文件系统路径，无抽象命名空间，`offsetof` 布局不保证 | `:88-115` `#if defined(__linux__)` | 命名管道路径的长度/填充/前缀校验（负数断言保留 3 条） | §3.1 |

> **已决策（见 `Q04`）**：`test_net_batch` 的 `/proc/self/fd` 泄漏检测在 Windows 上改 `GetProcessHandleCount` 差值；要「哪个 fd 泄漏」的断言直接删（明细不可能）。

> **合计 SKIP**：34+10+14+11+5+2+2+6+2+3+2+2 = **93** ✓
> **注意**：`test_hook*.cpp` 全族（§4，56 点）的共同根因是**同一个架构级差异**（无 `LD_PRELOAD`），不是 6 个独立问题；代码阶段应**一次性**决定 hook 层的 Windows 策略。

### 12.4 替代测试建议汇总（Windows 侧该建什么）

| 替代物 | 覆盖的 SKIP 点 | 开源库依据 |
|---|---:|---|
| `io::SleepFor` + 心跳计数（显式 park 测试） | 34（sleep 族） | **SDL2 2.32.4** `SDL_syssem.c:142`（`WaitOnAddress` 等待原语） |
| `io::Read` 超时 → `IOWaitStatus::kTimeout` | 10 + 11（超时/对照族） | **libuv 1.53.0** `src/win/udp.c:467` |
| `VirtualAlloc(PAGE_NOACCESS)` + SEH | 14（`EFAULT`/`eventfd` 族） | Windows SEH（libuv 不用） |
| `GetProcessMemoryInfo` / `GetSystemTimes` | 11（`/proc` 族） | **libuv 1.53.0** `src/win/util.c:486` |
| `CreateProcessW` + `GetExitCodeProcess` | 2 + 7（子进程族） | **libuv 1.53.0** `src/win/process.c:899/1132` |
| `closesocket`/`send` 机械替换 | 2（io_audit） | — |
| 命名管道路径校验 | 2（`AF_UNIX` 族） | **libuv 1.53.0** `src/win/pipe.c` |

### 12.5 核实结论（2026-11-10 逐项复核）

1. ✅ **已核实（2026-11-10）**：`test_hook_sleep.cpp` 的「整文件编译期 SKIP」可拆分性 → `:214-232` 的场景 6（`ScenarioPlainThread`）确实只用 `::nanosleep` + `nanosleep_f`，**不依赖 hook**；`:216-261` 的场景 6/7 可拆到 Windows 跑，原文「代码阶段可拆 24 SKIP + 10 近似」的判断成立。
2. ⚠️ **不可验证（无 Windows 运行时）**：`WSADuplicateSocket` 能否复刻 `SYS_dup2` 的「同一 socket 换 fd 号」语义 → 已确认用例在 `tests/network/test_io.cpp:668` 用 `::syscall(SYS_dup2, replacement[0], target)` 并断言旧 token 失效（`:660-680`）；`WSADuplicateSocket` 返回新句柄、数值不同，断言**必须重写**，但实测需 Winsock。
3. ✅ **已核实（2026-11-10）**：`test_io_audit.cpp` 的 2 点是否真该 SKIP → 两处确为裸 syscall：`:62` `(void)::syscall(SYS_close, fd)`、`:288` `::syscall(SYS_write, fds[1], "g", 1)`；机械替换为 `closesocket`/`send` 可行，原文「标 SKIP 偏保守」成立。
4. ✅ **已核实（2026-11-10）**：`test_network.cpp:93` 的 `offsetof(sockaddr_un, sun_path)` 布局 → MinGW 13 `afunix.h:12-15` 为 `typedef struct sockaddr_un { ADDRESS_FAMILY sun_family; char sun_path[UNIX_PATH_MAX]; } SOCKADDR_UN;` —— 与 Linux `{sa_family_t sun_family; char sun_path[108];}` **成员顺序与类型一致**，`offsetof(sun_path)` 在两平台相同（`AF_UNIX` 的 family 均为 2 字节）。运行期仍受 Win10 1803 门槛限制。
5. ✅ **已核实（2026-11-10）**：`test_hook_behavior.cpp` 在 Linux 上当前失败 → 文件内自述确认（`:48` 附近「本文件**没有注册进 ctest**」），与原文一致；它不能当验收基线。
6. ✅ **已核实（2026-11-10）**：`tests/net` 模块未纳入 INVENTORY → `INVENTORY.md:34` 只有 `tests/network`（20 文件 / 204 点），全文 `grep 'tests/net'` 仅命中 `tests/network`，**无独立 `tests/net` 行**。原文成立，未越权修改。

## 13. 与 `network.md` 的分工（避免重复）

| 文档 | 回答什么 |
|---|---|
| [`network.md`](network.md) | `src/network` 的 **199 个产品代码点**：`sendmsg`→`WSASendMsg`、`epoll`→IOCP、`hook.cpp` 的 15 行平台门（§1.2 **H1**）等 |
| **本文** | `tests/network` 的 **204 个测试代码点**：**这个测试在 Windows 上还测不测、怎么测**；不复述 `WSASendMsg` 的 iovec 合并差异（见 `platform_diff/02-socket.md`） |

---

## 14. 验收自检

| 项 | 结果 |
|---|---|
| 204 点全部出现 | ✅ 20 文件 × 逐段行号，行号个数 = 段点数；§12.1 逐文件对账 8+103+93+0 = 204 |
| 每个 SKIP 四要素齐全 | ✅ §12.3 共 12 条，每条含「能力/原因/SKIP 条件/替代测试」，正文对应节有展开 |
| 没有把 Linux 专属写成「不需迁移」 | ✅ `LD_PRELOAD`、`/proc`、`fork/waitpid`、`SIGPIPE`、`AF_UNIX` 抽象命名空间全部进 SKIP；本模块 `不需迁移` = 0 |
| `test_hook_sleep.cpp` 全 SKIP | ✅ 34/34，且给了「编译期门 vs 运行期探测」的选择理由 |
| `test_simulated_network.cpp` 判等价 | ✅ §0.5（说明它属 `tests/net/`、不在 204 点内，避免与 INVENTORY 对账冲突） |
| `http_loadgen.go` 不触碰 | ✅ §0.5 明确「别人的文件、Go 非 C++ 代码点」 |
| 开源库带版本 | ✅ libuv **1.53.0** / curl **8.5.0** / SDL2 **2.32.4** / OpenSSL **4.0.3** |
| 核实清单如实列出 | ✅ §12.5 共 6 条 |
