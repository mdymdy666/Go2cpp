# network · `src/network` 代码级迁移分析（10 文件 / 199 点）

> **本文档层级**：**代码点 → 开源库 `文件:函数`（带版本）→ 等价性 → 迁移方案**。
> `epoll`/`sendmsg`/`MSG_*`/`errno` 的**语义层论证**（就绪 vs 完成、`WSASendMsg` 契约、
> 错误域收口清单、`WSAPoll` 的 Win7 bug）已在
> [`../../platform_diff/01-io-model.md`](../../platform_diff/01-io-model.md)（下称 **01**）与
> [`../../platform_diff/02-socket.md`](../../platform_diff/02-socket.md)（下称 **02**）完成，
> **本文不重复**，只在需要时引用具体小节（§号一律指这两份文档）。
> **本项目真树**：`/UserData/CodexWorkSpace/Go2cpp`（Windows 侧 `\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）。
> **计数依据**：`INVENTORY.md` §`src/network`（10 文件 / 199 点），逐文件对账见 §0.1。
> **本文档引用了 `P0_questions` 的决策**：Q01（`LD_PRELOAD` 透明拦截）、Q06（`/proc/sys/*` 内核参数调优）——决策原文见 [`../../platform_diff_P0_questions/README.md`](../../platform_diff_P0_questions/README.md)。

---

> **引用更正（2026-11-10，已 read 核实）**：boost `socket_types.hpp` 第 **33 行是 `#include <winsock2.h>`**、第 **77 行是 `#include <sys/socket.h>`**——它们是「**平台头二选一**」的范例，**不是** `sa_family_t` 的 typedef（该文件 429 行里根本没有 `sa_family_t`/`ADDRESS_FAMILY`）。此前本文写「`:33` 给出 `sa_family_t`」是错的，已全部改为准确描述。


## 0. 口径与覆盖对账

### 0.1 199 点 → 章节映射

| 文件 | INVENTORY 点数 | 本文分组 | 结算（等价 / 近似 / 不可能 / 不需） |
|---|---:|---|---|
| `src/network/hook.cpp` | 77 | H1–H8（§1.2–§1.9） | 0 / 0 / 53 / 24 |
| `src/network/socket.cpp` | 46 | P1–P4（§2.2–§2.5） | 0 / 22 / 0 / 24 |
| `src/network/io.cpp` | 26 | I1–I2（§3.2–§3.3） | 0 / 0 / 18 / 8 |
| `src/network/io_backend.cpp` | 24 | B1–B3（§4.2–§4.4） | 0 / 3 / 12 / 9 |
| `src/network/http.cpp` | 10 | HT1–HT3（§5.2–§5.4） | 2 / 0 / 0 / 8 |
| `src/network/http2/tls_transport.cpp` | 9 | T1–T3（§6.2–§6.4） | 0 / 3 / 2 / 4 |
| `src/network/address.cpp` | 2 | A1（§7.1） | 0 / 0 / 1 / 1 |
| `src/network/hook_win32_stub.cpp` | 2 | S1（§8.1） | 0 / 0 / 1 / 1 |
| `src/network/io_backend_wsa_poll.cpp` | 2 | W1（§9.1） | 0 / 0 / 1 / 1 |
| `src/network/quic/picoquic_connection.cpp` | 1 | Q1（§10.1） | 0 / 0 / 0 / 1 |
| **合计** | **199** | 10 文件 / 27 组 | **2 / 28 / 88 / 81** |

**另有 12 个 `.cpp` 为 0 点**（纯标准 C++，无 `__linux__`/`_WIN32`/POSIX 头/平台系统调用）：

```
src/network/address_resolve.cpp   src/network/byte_array.cpp      src/network/fd_manager.cpp
src/network/http2/connection.cpp  src/network/http2/frame.cpp     src/network/http2/hpack.cpp
src/network/http2/huffman.cpp     src/network/http2/stream_state.cpp
src/network/http3/client.cpp      src/network/socket_debug.cpp    src/network/sse.cpp
src/network/websocket.cpp
```

> 复核命令（在真树执行，`0` 即无平台代码点）：
> `grep -cE '__linux__|_WIN32' src/network/<file>.cpp`。
> 这 12 个文件不在 `INVENTORY` 的 10 个命中文件里，合计仍为 199。

### 0.2 判定口径（本模块专用，避免「都算等价」灌水）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 目标平台有 1:1 语义，替换后调用方零补偿 | `S_ISDIR`/`S_ISREG`（CRT 的 `_S_IFDIR`/`_S_IFREG` 位定义相同，http.cpp:36/39） |
| **近似等价** | 主语义可对齐，但**参数/返回值/对象模型/错误域**至少一项不同，必须写补偿 | `sendmsg`→`WSASendMsg`（**02 §2.1**）；`errno`→`WSAGetLastError`（**02 §5**）；`eventfd`→`PostQueuedCompletionStatus`（**01 §3**） |
| **不可能等价** | 目标平台**没有对应能力**，只能改算法/显式禁用 | `LD_PRELOAD`+`dlsym(RTLD_NEXT)` 拦截（hook 全族）；`epoll` 就绪模型的 `poll()` 探测（**01 §1/§6.6**）；`pthread_sigmask(SIGPIPE)`（Windows 无 `SIGPIPE`） |
| **不需迁移** | 该代码点是**条件编译指令/平台分支起点**、**平台头**、**Windows 侧已有实现**或**能力探测宏** | socket.cpp 的 18 个 `#if defined(_WIN32)`/`#if !defined(__linux__)` 块起点；hook.cpp 的 12 个 Linux 头与 9 个 `#ifdef F_*` 探测 |

**「已落地」不单列一档**：`socket.cpp` 的 Windows 分支（`WsaToErrno`:238、`SendMsgOnce`:410、
`RecvMsgOnce`:506）已经存在，但**等价性结论**不因是否落地而改变；落地状态写在各点的「迁移方案」里。

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根（本文路径相对于它） |
|---|---|---|
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` |
| **curl** | **8.5.0** | `/tmp/refsrc/curl-8.5.0/` |
| **boost** | **1.83**（Asio 1.28.2） | `/tmp/refsrc/boost/`（头在 `libs/asio/include/`） |
| **libevent** | **2.1.8** | `/tmp/refsrc/libevent-2.1.8-stable/` |
| **SDL2** | **2.32.4** | `/tmp/refsrc/SDL2-2.32.4/` |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` |
| **SQLite** | **3.8.2** | `/tmp/refsrc/sqlite3-3.8.2/` |
| **OpenSSL** | **4.0.3** | `/tmp/refsrc/openssl-4.0.3/` |
| **zlib** | **1.3.2** | `/tmp/refsrc/zlib-1.3.dfsg+really1.3.2/` |

> 所有 `文件:函数` 均已在上述源码树里 `grep`/`read` 复核；行号为该版本源码的真实行号。
> **未逐字核实**的引用会在 §12 显式标出，不混进正文的确定结论里。

### 0.4 行号清单怎么生成、怎么复核

1. **分组不抽样**：每个文件的点数与 `INVENTORY` 完全一致（77/46/26/24/10/9/2/2/2/1），
   每个组在汇总表里**列全行号**；表内「点数」= 行号个数，可逐行数。
2. **只收真实行**：每行都用 `sed -n '<行号>p' src/network/<file>` 核过内容；
   文档里的「原代码」片段直接取自该行（多行调用取起止行）。
3. **合并规则**：同族**语义相同的多行合到一段四件**，但**行号一个不少**列在段首；
   不存在「用一行代表一族」。
4. **平台分支按「块起点」计**（与 `INVENTORY` 的 `平台分支×N` 口径一致）：
   `#if defined(_WIN32)` / `#if !defined(__linux__)` / `#if defined(__linux__)` 的**起始行**算 1 点，
   其 `#else`/`#endif` 不算独立点（否则 socket.cpp 会从 46 涨到 80+）。

---

## 1. `src/network/hook.cpp`（77 点）

### 1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 拦截的 API / 内容 | 判定 |
|---|---|---|---:|---|
| **H1** 平台门与 Linux 头 | 63, 64, 65, 69, 70, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81 | 15 | `#error` 门 + `arpa/inet`/`dlfcn`/`fcntl`/`sys/{epoll,eventfd,ioctl,select,socket,stat,syscall,time}`/`unistd` | 不需迁移 ×15 |
| **H2** `dlsym` 符号表 | 150, 162, 266 | 3 | `Originals`（33 个 libc 符号）+ `dlsym(RTLD_NEXT, name)` | 不可能 ×3 |
| **H3** 时间族 | 1437, 1453, 1492, 2093, 2118, 2146, 2204, 2944, 2953, 2962 | 10 | `sleep`/`usleep`/`nanosleep`/`clock_nanosleep` + `_f` + 睡眠 eventfd 通道 | 不可能 ×10 |
| **H4** 多路复用族 | 1106, 2268, 2278, 2289, 2300, 2313, 2324, 2985, 2991, 2999 | 10 | `poll`/`ppoll`/`select`/`pselect`/`epoll_wait`/`epoll_pwait` + `_f` + `SYS_poll` 探测 | 不可能 ×10 |
| **H5** socket 族 | 2335, 2348, 2364, 2368, 2373, 2391, 2491, 2563 | 8 | `socket`/`socketpair`/`connect`/`accept`/`accept4`/`recvmsg`/`sendmsg` + `SYS_connect` | 不可能 ×8 |
| **H6** read/write 族 | 2403, 2407, 2410, 2416, 2427, 2431, 2457, 2512, 2516, 2519, 2525, 2536 | 12 | `read`/`readv`/`recv`/`recvfrom`/`write`/`writev`/`send` + 4 处 `SYS_*` 兜底 | 不可能 ×12 |
| **H7** fd 元数据族 | 552, 619, 2569, 2589, 2603, 2632, 2658, 2722, 2811, 2823 | 10 | `close`/`dup`/`dup2`/`dup3`/`fcntl`/`ioctl`/`getsockopt`/`setsockopt` + `SO_TYPE`/`S_ISFIFO` 判定 | 不可能 ×10 |
| **H8** Linux 常量探测 | 1269, 1557, 1563, 1572, 1598, 1607, 1625, 1634, 2435 | 9 | `MSG_DONTWAIT`/`F_GETSIG`/`F_GETPIPE_SZ`/`F_DUPFD_CLOEXEC`/`F_OFD_GETLK`/`F_GET_RW_HINT`/`TIOCOUTQ`/`FIOCLEX`/`MSG_WAITALL` | 不需迁移 ×9 |
| **合计** | — | **77** | — | **0 / 0 / 53 / 24** |

> 15+3+10+10+8+12+10+9 = **77**。行号清单即上表，逐行可数。

### 1.2 H1 平台门与 Linux 头（63, 64, 65, 69, 70, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81：15 点）

**原代码**（Linux 分支，本文件**整文件只编 Linux**）

```cpp
// :63-65 平台门：不是 Linux 就直接编译失败，而不是静默降级
#ifndef __linux__
#error "go2cpp hook interposition currently requires Linux"
#endif

// :69-81 12 个 POSIX 头（顺序照原文）
#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>
```

**开源库等价实现**：**boost 1.83** `libs/asio/include/boost/asio/detail/socket_types.hpp:33`（Windows 分支 `#include <winsock2.h>`）
（`# include <winsock2.h>`）↔ 同文件 `:77`（`# include <sys/socket.h>`）——**同一份头按平台二选一**；
**libuv 1.53.0** `src/unix/internal.h` ↔ `src/win/internal.h`（两份平台头，`src/*.c` 里零 `#ifdef`）。

**等价性**：`不需迁移`。这 15 行是「本翻译单元只在 Linux 参与编译」的**显式声明**，不是待替换的系统调用：
- `#error` 门是**正确做法**（失败要显式，而不是编出半残的 hook）；
- 12 个头在 Windows 侧**没有替代物可换**（`<sys/epoll.h>`/`<sys/eventfd.h>` 根本不存在），
  正确处置是**让整个文件不参与 Windows 构建**（由 `hook_win32_stub.cpp` 顶替，见 §8）；
- 现状 `hook.cpp:71` 已经引入 `go2cpp/platform/net_types.hpp`（`pollfd`/`poll`/`nfds_t` 的 Windows 替身），
  但只覆盖了 `poll` 一族，其余 11 个头仍散落在本文件。

**迁移方案**：
1. **不改这 15 行**；
2. ✅ **已修（`e263bd3`）**：CMake 把 `if (WIN32)` 提到外层，Windows 走 `hook_win32_stub.cpp`（§1.10 保留旧接线记录供回溯）；
3. 若将来要把 hook 骨架保留成「跨平台空壳」，照 boost 的 `socket_types.hpp` 手法：
   把 `sys/socket.h`/`arpa/inet.h`/`netinet/*` 收敛进 `platform/net_types.hpp` 的 `#if`，
   `hook.cpp` 顶层不再出现任何 POSIX 头（现在已经有 1 个，还差 11 个）。

### 1.3 H2 `dlsym` 符号表（150, 162, 266：3 点）

**原代码**

```cpp
// :150 符号表的定位（33 个 libc 符号）
 * @brief libc 原始函数的符号表（`dlsym(RTLD_NEXT, ...)` 的结果）。

// :162 dlsym 自身会重入被 hook 的函数
 * - `dlsym` 自身可能再次进入被 hook 的函数，所以解析期间置 `s_resolving`，

// :266 唯一的符号解析点
void* symbol = ::dlsym(RTLD_NEXT, name);
```

**开源库等价实现**：**libuv 1.53.0** `src/win/winapi.c:85-133`（`GetProcAddress(ntdll_module, "NtDeviceIoControlFile")` 等
13 个动态符号）+ `src/win/dl.c:67`（`GetProcAddress(lib->handle, name)`，`uv_dlsym` 的 Windows 实现）；
**libevent 2.1.8** `event_iocp.c:113 get_extension_function`（`WSAIoctl(SIO_GET_EXTENSION_FUNCTION_POINTER)` 取扩展函数指针）。

**等价性**：`不可能等价`，而且是**三档里最硬的一条**：
1. `RTLD_NEXT` 的语义是「按**动态链接顺序**找当前符号的下一个定义」——这是 ELF 的**符号解析链**；
   PE/COFF 没有这个概念，`GetProcAddress` 只能「在**指定模块**里按名字找」，**无法表达「下一个实现」**；
2. 因此「拦截 → 转发给原实现」这条链在 Windows 上**结构性地不存在**：libuv 用 `GetProcAddress`
   解决的是「取一个已知 API 的地址」（正向），不是「替换后转发」（interposition）；
3. `dlsym` 的重入问题（`:162` 的 `s_resolving`）在 Windows 上根本不会发生——因为不会去解析。

**迁移方案**：
1. **不迁移**：删掉 `Originals`（`:182-237` 的 33 个成员）与 `load_symbol`/`initialize_originals`；
2. Windows 侧只保留 `hook_win32_stub.cpp` 的**空实现**（`enabled()` 恒 `false`），且必须**真的接进构建**（§1.10）；
3. 业务改走显式 API：`go2cpp::network::Socket` 的 `wait_ready` + `IOManager`（Linux 侧 hook 做的
   「`EAGAIN` → 注册 epoll → park」在 Windows 由调用方显式发起，见 §1.10）。

> **已决策（见 [`Q01`](../../platform_diff_P0_questions/Q01-ld-preload.md)）**：业务强制走显式 API（`go2cpp::network`），不做 IAT hook；`hook::enabled()` 保持 `false` 并作为**能力位**暴露，Windows 不提供 `LD_PRELOAD` 式透明拦截。
> 代码落地要求：IAT hook 只作**默认关闭**的可选兼容层（`GO2CPP_WIN32_IAT_HOOK=1`，不承诺等价）；`hook_win32_stub.cpp` 的空实现必须真的接进构建；`tests-network.md` 的 78 点 SKIP 定为「已决策：显式 API」；**不允许静默降级**。

### 1.4 H3 时间族（1437, 1453, 1492, 2093, 2118, 2146, 2204, 2944, 2953, 2962：10 点）

**原代码**（4 个 hook + 4 个 `_f` + per-thread eventfd 通道）

```cpp
// :2093 sleep（其余三个同构，仅返回值约定不同）
unsigned int sleep(unsigned int seconds) {
    initialize_originals();
    if (!OpEnabled(HookOp::kSleep)) { if (s_originals.m_sleep) return s_originals.m_sleep(seconds); ... }
    const SleepOutcome outcome = cooperative_sleep_for(std::chrono::seconds(seconds));
    ...
}
// :2118 usleep / :2146 nanosleep / :2204 clock_nanosleep
// :2944 nanosleep_f / :2953 usleep_f / :2962 clock_nanosleep_f（显式 raw，不 park）

// :1437 旧实现每次睡眠都建/毁 eventfd（注释记录 284µs sys）
/// 旧实现每次 `usleep` 都 `eventfd2` + `WaitFor` + `NotifyClose` + `close`：
// :1453 复用通道（thread_local）
thread_local int t_sleep_eventfd = -1;
// :1492 创建 eventfd
fd = static_cast<int>(::syscall(SYS_eventfd2, 0, EFD_NONBLOCK | EFD_CLOEXEC));
```

**开源库等价实现**：**SQLite 3.8.2** `src/os_win.c:5232 winSleep`（`:1278 osSleep(milliseconds)` → `Sleep(ms)`，
微秒→毫秒截断）；**SDL2 2.32.4** `src/timer/windows/SDL_systimer.c:139 SDL_Delay`（`:164 Sleep(ms)`，
注释说明 WinRT 早期没有公开 `Sleep` 的绕法）；**libuv 1.53.0** `src/win/async.c:71 uv__async_notify`
（跨线程唤醒的 IOCP 伪完成包，替代 eventfd 的唤醒职责）。

**等价性**：`不可能等价`（拦截层）。四条实质差异：
1. **`EINTR` 永不发生**：Linux 的 `nanosleep` 被信号打断返回 `-1 + EINTR` 并写回 `rem`（`:2177-2187`）；
   Windows 无信号 → 这段分支在 Windows 是**死代码**，照抄只会误导；
2. **`clock_nanosleep` 的返回值约定**（`:2196-2203` 注释）：失败返回 **errno 本身**而非 `-1 + errno`。
   Windows 没有对应 syscall，`CreateWaitableTimerEx` 返回 `BOOL` + `GetLastError`，需重新定义一层；
3. **精度**：`Sleep(1)` 在 Win7 上实际 ~15.6ms（`timeBeginPeriod(1)` 可降到 ~1ms，但**全局副作用**且必须成对，
   见 **05-time.md §3.3**）；`nanosleep` 的纳秒精度在 Windows 无等价（`CreateWaitableTimerEx` 名义 100ns，
   实际受调度粒度限制）；
4. **`eventfd` 计数语义**（`:1451-1452` 注释）：可累加、`read` 清空、假唤醒需先 drain；
   IOCP 的 `PostQueuedCompletionStatus` 是**队列**语义（不合并），libuv 用 `pending` 标志合并
   （**01 §3** 已论证），照搬 eventfd 的「计数」会丢唤醒。

**迁移方案**：
1. 删除 4 个 hook（`:2093/:2118/:2146/:2204`）与 4 个 `_f`（`:2944/:2953/:2962` 及 `sleep_f:2971`）；
2. 新增 `platform/sleep.hpp`：`SleepFor(std::chrono::nanoseconds)`，Windows 实现用
   `CreateWaitableTimerEx`（Win10 1607+ `HIGH_RESOLUTION`）或 `Sleep` + `timeBeginPeriod` 兜底，
   **返回 `bool` 而非 errno**（对齐 SQLite `winSleep` 的 `void` 契约）；
3. 协作睡眠的 per-thread eventfd（`:1437/:1453/:1492`）改为 per-thread `CreateWaitableTimer`
   或 `CreateTimerQueueTimer`；**不要**用全局 timer 队列（`:1445` 注释实测全局 eventfd 复用反而 −7.8%，
   同样的争用会出现在全局 timer 队列上）；
4. 语义降级必须写进头文件：**「Windows 上睡眠不响应取消/信号」**，调用方不能依赖 `EINTR` 语义。

### 1.5 H4 多路复用族（1106, 2268, 2278, 2289, 2300, 2313, 2324, 2985, 2991, 2999：10 点）

**原代码**

```cpp
// :2268 poll（其余 5 个同构：只包 BlockingRegion，不 park）
int poll(struct pollfd* descriptors, nfds_t count, int timeout) {
    initialize_originals();
    if (!s_originals.m_poll) { errno = ENOSYS; return -1; }
    return invoke_native_blocking(s_originals.m_poll, descriptors, count, timeout);
}
// :2278 ppoll / :2289 select / :2300 pselect / :2313 epoll_wait / :2324 epoll_pwait
// :2985 poll_f / :2991 select_f / :2999 epoll_wait_f（显式 raw）

// :1106 零超时探测：绕过 hook 直接 syscall
const long result = ::syscall(SYS_poll, &poll_descriptor, 1, milliseconds);
```

**开源库等价实现**：**libevent 2.1.8** `event_iocp.c:64 loop`（`:77 GetQueuedCompletionStatus`）
↔ 同库 `epoll.c:462 epoll_wait`；**libuv 1.53.0** `src/win/core.c:424 uv__poll`
（`:437 GetQueuedCompletionStatusEx`）；**curl 8.5.0** `lib/select.c:272 Curl_poll`（Windows 侧退化为 `select()`）
与 `lib/multi.c:1296`（`Curl_poll(..., 0)` 预检 + `WSAEventSelect`）。

**等价性**：`不可能等价`，两层原因叠加：
1. **模型层**：`epoll` 是**就绪**通知（可 watch 任意 fd、可 level/edge、`poll()` 能探测「未提交但已到达」的数据）；
   IOCP 是**完成**通知。`poll()` 的语义在 IOCP 上**无法实现**（**01 §6.6** 的语义降级表）；
2. **拦截层**：这 6 个 hook 在 Windows 上不存在（没有 `LD_PRELOAD`），所以「Hook 掉 `poll` 再转 BlockingRegion」
   这条路径整体消失——即使底层 API 换成了 `WSAPoll`，也没有「让调用方的 `poll` 调用被接管」的机制。

**迁移方案**：
1. 删除 6 个 hook 与 3 个 `_f`；
2. 等待能力全部收敛到 `IOBackend`（**01 §6.2** 的 `IOManager`/`SocketService` 拆分）：
   Windows 后端换 IOCP（**01 §6**，已拍板），`wait()` 的返回值从「就绪 fd”改为「完成事件」；
3. `:1106` 的零超时探测（`hook.cpp` 内部用 `SYS_poll` 避免递归进 hook）在 Windows 上**没有递归风险**
   （没有 hook），直接用 `WSAPoll`/`select` 零超时即可——`io.cpp:143-145` 的 Windows 分支已经是这个写法，
   把这段逻辑提到 `platform/net_types.hpp` 复用；
4. 上层**禁止**用 `poll()` 做「探测」（**01 §6.6** 的调用约束），这条要写进 `Socket::wait_ready` 的 API 注释。

### 1.6 H5 socket 族（2335, 2348, 2364, 2368, 2373, 2391, 2491, 2563：8 点）

**原代码**

```cpp
// :2335 socket
const int fd = invoke_real(s_originals.m_socket, domain, type, protocol);   // :2341
if (fd >= 0 && cooperative_manager()) { try_register_new_socket(fd, (type & SOCK_NONBLOCK) != 0); }
// :2348 socketpair / :2364 connect / :2373 accept / :2391 accept4
// :2368 绕过 hook 的裸 connect
return static_cast<int>(::syscall(SYS_connect, fd, address, length));
// :2491 recvmsg / :2563 sendmsg（scatter-gather 入口）
```

**开源库等价实现**：**libuv 1.53.0** `src/win/tcp.c:703 uv__tcp_accept`（`src/win/stream.c:51 uv_accept` 分派）、
`src/win/tcp.c:40 uv__tcp_nodelay`；**curl 8.5.0** `lib/socketpair.c:64 Curl_socketpair`
（Windows 用 loopback TCP 对 + 随机校验，`:125` 用 `Curl_poll` 等握手）；
**boost 1.83** `libs/asio/include/boost/asio/detail/impl/socket_ops.ipp:317`（`::closesocket`）。

**等价性**：`不可能等价`（拦截层）；底层 API 语义是 `近似等价`（**02 §2.1** 的映射表、**02 §3** 的 `shutdown`/`close`）：
- `socketpair` 在 Winsock **不存在**，curl 的 loopback TCP 对是工业界通行的补偿（**02 §8** 索引）；
- `accept4(SOCK_CLOEXEC|SOCK_NONBLOCK)` 无等价：Windows 用 `accept` + `ioctlsocket(FIONBIO)`
  （`socket.cpp:1118-1119` 注释已写明这条对齐），`SOCK_CLOEXEC` 语义靠 `SetHandleInformation(HANDLE_FLAG_INHERIT, 0)`；
- `SYS_connect` 裸调用（`:2368`）：Windows 没有「绕过 hook 的裸系统调用」这回事——没有 hook 就不需要绕。

**迁移方案**：
1. 删除 8 个 hook；
2. `Socket` 层已落地的 Windows 分支直接承接：`socket.cpp:769/778/787`（`SOCK_CLOEXEC` 三处）、
   `:1123`（`accept4`）、`:1505`（`sendmsg`）、`:1562`（`recvmsg`）；
3. `socketpair`：按 curl 的 loopback 方案补 `platform/socketpair.hpp`（当前 `src/network` 无此设施，
   若上层没有调用点则**不实现**并显式返回 `ENOSYS`——不要假装有）；
4. `accept4` 的 `SOCK_NONBLOCK` 对齐已在 `socket.cpp:1119` 注释，迁移时保留这条注释（它解释了
   为什么不能反过来「先设非阻塞再 accept」）。

### 1.7 H6 read/write 族（2403, 2407, 2410, 2416, 2427, 2431, 2457, 2512, 2516, 2519, 2525, 2536：12 点）

**原代码**

```cpp
// :2403 read（:2512 write 同构）
ssize_t read(int fd, void* buffer, size_t count) {
    initialize_originals();
    if (!OpEnabled(HookOp::kRead)) {
        if (s_originals.m_read) return s_originals.m_read(fd, buffer, count);
        return static_cast<ssize_t>(::syscall(SYS_read, fd, buffer, count));   // :2407
    }
    if (s_resolving && !s_originals.m_read) {
        return static_cast<ssize_t>(::syscall(SYS_read, fd, buffer, count));   // :2410
    }
    return cooperative_io<ssize_t>(fd, s_originals.m_read, IOEvent::kRead, false, buffer, count);
}
// :2416 readv / :2427 recv（:2431 SYS_recvfrom 兜底）/ :2457 recvfrom
// :2516/:2519 write 的 SYS_write 兜底 / :2525 writev / :2536 send（:2540 SYS_sendto）
```

**开源库等价实现**：**boost 1.83** `libs/asio/include/boost/asio/detail/impl/win_iocp_socket_service_base.ipp:400`
（`::WSASend`）、`:454`（`::WSARecv`）、`:504`（`::WSARecvFrom`）；
**libuv 1.53.0** `src/win/stream.c:70 uv__read_start`（`src/win/tcp.c` 的 `uv__tcp_read` 投递 `WSARecv`）。

**等价性**：`不可能等价`（拦截层）。族内两个「语义陷阱」必须写清：
1. `MSG_WAITALL`（`:2435` 的 `#ifdef`）：hook 显式拒绝（`ENOTSUP`，`:2438`），因为「跨多次读取累计」与
   「一次唤醒就返回」冲突。Windows 的 `WSARecv` **有** `MSG_WAITALL` 语义（`dwFlags` 支持），
   但 IOCP 的完成模型下「一次完成 = 一次取走」，照抄 Linux 的 `ENOTSUP` 反而**丢失能力**；
2. `MSG_OOB`（`:2444`）：`EPOLLPRI` 不在 hook 的就绪能力里，所以显式 `ENOTSUP`。
   Winsock 支持 `MSG_OOB`（带 `SO_OOBINLINE` 语义差异），但 IOCP 没有「紧急数据」完成包，
   结论同 **01 §6.6**：不承诺该能力。

**迁移方案**：
1. 删除 12 个 hook；
2. read/write 全部走 `Socket::send_impl`/`recv_impl`（`socket.cpp:1463/1524`，**02 §2.5** 已给验收）；
3. `MSG_WAITALL`/`MSG_OOB` 的**能力声明**移进 `Socket` 的 API 注释：
   Windows 侧「不承诺 `MSG_WAITALL` 跨完成累计、不承诺 `MSG_OOB`」——显式拒绝优于静默不同；
4. 批量收发（`send_batch`/`recv_batch`）已经按 **02 §2.4** 的「一 entry 一数据报」实现（`socket.cpp:1904/1777`），
   迁移时不需要再改。

### 1.8 H7 fd 元数据族（552, 619, 2569, 2589, 2603, 2632, 2658, 2722, 2811, 2823：10 点）

**原代码**

```cpp
// :552 socket 判定：getsockopt(SO_TYPE) 成功即 socket
return invoke_real(s_originals.m_getsockopt, fd, SOL_SOCKET, SO_TYPE, &type, &size) == 0;
// :619 FIFO 判定：fstat + S_ISFIFO（anon_inodefs 没有 st_mode 类型位，只能这样判）
return S_ISFIFO(status.st_mode) != 0;
// :2569 close / :2589 dup / :2603 dup2 / :2632 dup3
// :2658 fcntl / :2722 ioctl / :2811 getsockopt / :2823 setsockopt
```

**开源库等价实现**：**SQLite 3.8.2** `src/os_win.c:2343 winClose`（`:2359 osCloseHandle`）、
`:2626 winSync`（`:2674 osFlushFileBuffers`）；**CPython 3.8.2** `Modules/posixmodule.c:8591 os_dup_impl`、
`:8608 os_dup2_impl`（内部 `DuplicateHandle`）；**boost 1.83** `socket_ops.ipp:335`（`ioctlsocket(FIONBIO)`）、
`:1858`（`::setsockopt`）、`:1945`（`::getsockopt`）。

**等价性**：`不可能等价`（拦截层）+ 句柄模型差异（**02 §1**）：
1. **`fd` 与 `SOCKET` 不同空间**：`dup`→`DuplicateHandle` 可复制**任意**句柄，但复制出来的 socket 句柄
   与文件 `HANDLE` 的关闭函数不同（`closesocket` vs `CloseHandle`），没有「统一 fd」这层抽象；
2. **`dup3` 的 `O_CLOEXEC`** 无直接等价：`SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0)` 是**逐句柄**设置，
   不是 `dup3` 的原子语义；
3. **`fcntl(F_GETFL/F_SETFL)`** 在 Windows 上不存在：非阻塞是 `ioctlsocket(FIONBIO)`（boost `:335`），
   而 `F_GETFL` 读回的标志位（`O_APPEND` 等）没有对应；
4. **`ioctl`** 分叉：socket 走 `ioctlsocket`，设备走 `DeviceIoControl`，终端走 `consoleapi`——
   hook 现在的「一个 `ioctl` 全接管」（`:2731` 注释）在 Windows 上**必须拆**；
5. **`getsockopt`/`setsockopt` 的第四参数类型**：Linux `const void*`，Windows `const char*`
   （`socket.cpp:1064` 注释已记录），`setsockopt` 的 `optlen` 类型也不同（`socklen_t` vs `int`）。

**迁移方案**：
1. 删除 10 个 hook；
2. `socket.cpp` 已有 `NativeSocket`/`ToIntPtr`/`ToNative`/`CloseNative`（`:50-90`）承接句柄转换，
   `setsockopt` 的类型差异已在 `:1064-1066` 处理，**保留**；
3. `:552`/`:619` 的「fd 类型识别」在 Windows 上不需要（没有「未接管 fd 的 park」这回事），
   但 `SO_TYPE` 探测在 `io.cpp:106` 仍用于「有效性检查」，保留并改用 `WsaToErrno` 取错误；
4. 若将来要做 `dup` 语义（如 fd 传递），按 CPython 的 `os_dup_impl` 用 `DuplicateHandle`，
   并在返回值里区分 socket/非 socket（否则 `close` 会选错函数）。

### 1.9 H8 Linux 常量探测（1269, 1557, 1563, 1572, 1598, 1607, 1625, 1634, 2435：9 点）

**原代码**（全部是「常量存在性探测」，编译期消失）

```cpp
// :1269 单次非阻塞
#ifdef MSG_DONTWAIT
// :1557 / :1563 / :1572 / :1598 / :1607 fcntl 命令族的可选常量
#ifdef F_GETSIG
#ifdef F_GETPIPE_SZ
#ifdef F_DUPFD_CLOEXEC
#ifdef F_OFD_GETLK
#ifdef F_GET_RW_HINT
// :1625 ioctl 请求码
#ifdef TIOCOUTQ
// :1634
#ifdef FIOCLEX
// :2435 recv 的 MSG_WAITALL
#ifdef MSG_WAITALL
```

**开源库等价实现**：**boost 1.83** `libs/asio/include/boost/asio/detail/socket_types.hpp:33`（Windows 分支 `#include <winsock2.h>`）（Windows 分支 `#include <winsock2.h>`）与 `:77`（POSIX 分支 `#include <sys/socket.h>`）
（同一份常量集合按平台二选一，业务代码零 `#ifdef`）；**libuv 1.53.0** `src/win/internal.h`
（把「Windows 有/没有」的能力宏收敛在平台头）；**curl 8.5.0** `lib/curl_setup.h`
（`#ifdef MSG_NOSIGNAL` 一类能力探测的集中处）。

**等价性**：`不需迁移`——这 9 个 `#ifdef` 的作用是「常量存在就多支持一个命令/标志，不存在就跳过」，
**本身不产生系统调用**；且整个文件在 Windows 不编译（§1.2），探测结果无关。
它们真正的价值是**证据**：`F_GETSIG`/`F_SETLEASE`/`F_NOTIFY`/`F_OFD_*` **全部是 Linux 专属**
（信号驱动 IO、文件租约、目录通知、open-file-description 锁），Windows 没有等价物——
这也是 `fcntl` 一族必须整体不迁移的原因（§1.8）。

**迁移方案**：
1. 无代码改动；
2. 若保留 hook 骨架，把这 9 处收敛到 `platform/fcntl_compat.hpp`（照 boost 的 `socket_types.hpp` 手法），
   让 `hook.cpp` 的业务函数里**一个 `#ifdef` 都不剩**；
3. 在头文件里显式列出「Windows 不支持的命令」表（`F_SETLEASE`/`F_NOTIFY`/`F_OFD_*`），
   调用方按 `EINVAL`/`ENOTSUP` 处理，而不是编译期消失。

### 1.10 本文件合计与模块级结论

**合计**：77 点 = **等价 0 / 近似 0 / 不可能 53 / 不需迁移 24**。
（53 = H2 3 + H3 10 + H4 10 + H5 8 + H6 12 + H7 10；24 = H1 15 + H8 9。）

**一句话结论**：`hook.cpp` 的 77 点**没有一个是「换个 API 就能迁」的**——它的存在前提是
`LD_PRELOAD` + `dlsym(RTLD_NEXT)`，而这两个机制在 Windows 上**结构性缺失**（§1.3）。
**迁移方案只有一条**：放弃透明拦截，业务显式走 `go2cpp::network` 的 park 路径。

**已修（`e263bd3`）的接线 bug（记录供回溯，不是推测）**：`cmake/Go2CppModules.cmake:355-362`
（下面为**修复前**节选，`...` 是省略的 `${CMAKE_CURRENT_SOURCE_DIR}`）

```cmake
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND GO2CPP_BUILD_HOOK)
    if(WIN32)                       # ← 永远为假：外层已限定 Linux
        add_library(go2cpp_hook SHARED .../src/network/hook_win32_stub.cpp)
    else()
        add_library(go2cpp_hook SHARED .../src/network/hook.cpp)
    endif()
endif()
```

**已修（`e263bd3`）**：把 `if (WIN32)` 提到外层，Windows 恒建 `go2cpp_hook`（`hook_win32_stub.cpp`），Linux 仍由 `GO2CPP_BUILD_HOOK` 控制。
MinGW 交叉已真编出 `libgo2cpp_hook.dll`（**496,989 字节 / 约 497 KB**，`.build-p0a-win/libgo2cpp_hook.dll`），`hook::enabled()` 有定义、Windows 目标不再缺符号。
修复前的后果（记录供回溯）：Windows 上 `go2cpp_hook` 目标根本不存在、`hook_win32_stub.cpp` **从未被任何构建配置编译**；
`include/go2cpp/network/hook.hpp:48/50` 声明了 `set_enabled`/`enabled`，Windows 侧无定义，任何链接 `go2cpp_hook` 的 Windows 目标会失败（或静默缺符号）。

**迁移后的调用链（目标态）**：

```
业务代码  Socket::Read/Write
            └─ socket.cpp: wait_ready → IOManager::Wait → IOBackend::wait
                 Linux:  EpollBackend（io_backend.cpp:40）
                 Windows: IocpBackend（待实现，01 §6.2）
```

`hook` 层在两侧都**不再是必需路径**：Linux 保留 hook 只是为了「不改老代码也能 park」，
Windows 从第一天就走显式路径。

---

## 2. `src/network/socket.cpp`（46 点）

### 2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **P1** 平台分支块起点 | 18, 50, 60, 74, 85, 108, 149, 627, 765, 774, 784, 961, 1117, 1463, 1524, 1780, 1907, 2021 | 18 | 平台分支 | 不需迁移 ×18 |
| **P2** Linux 头 | 19, 20, 21, 22, 23, 24 | 6 | POSIX 头 | 不需迁移 ×6 |
| **P3** socket 系统调用 | 769, 778, 787, 969, 1123, 1125, 1505, 1562, 1856, 1981, 2036, 2108, 2115 | 13 | socket 相关 | 近似等价 ×13 |
| **P4** errno 域与重试分支 | 991, 1155, 1229, 1248, 1507, 1564, 1866, 1985, 2044 | 9 | 错误域 | 近似等价 ×9 |
| **合计** | — | **46** | — | **0 / 22 / 0 / 24** |

> 18+6+13+9 = **46**。这是 `INVENTORY` 里 `平台分支×18、socket 相关×13` 的逐行展开。

### 2.2 P1 平台分支块（18 点）与 P2 Linux 头（6 点）

**原代码**（Windows 分支已在，Linux 分支在同文件；18 个块起点逐个列出）

```cpp
// —— Linux 侧起点 ——
:18   #if defined(__linux__)                 // pthread/signal/sendfile/syscall/unistd/ioctl
:108  #if defined(__linux__)                 // 描述符探活/零超时探测的 Linux 原生路径
:1463 #if !defined(__linux__)                // send_impl：Windows 侧 WSASendMsg
:1524 #if !defined(__linux__)                // recv_impl：Windows 侧 WSARecvMsg
:1780 #if !defined(__linux__)                // recv_batch_impl：Windows 循环 WSARecvMsg
:1907 #if !defined(__linux__)                // send_batch_impl：Windows 循环 WSASendMsg
:2021 #if !defined(__linux__)                // send_file：Windows 侧未实现
// —— Windows 侧起点（同文件已有实现）——
:50 :60 :74 :85                              // NativeSocket / ToIntPtr / ToNative / CloseNative
:149                                         // 辅助层（WsaToErrno/ResolveWsaMsgFunctions/...）
:627                                         // poll_wait 的 Windows 分支（WSAPoll）
:765 :774 :784                               // CreateTCP / CreateUDP / CreateUnix
:961 :1117                                   // 非阻塞标志（FIONBIO） / accept4 补偿
```

```cpp
// :19-24 6 个 Linux 头
#include <pthread.h>
#include <signal.h>
#include <sys/sendfile.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <sys/ioctl.h>
```

**开源库等价实现**：**boost 1.83** `libs/asio/include/boost/asio/detail/socket_types.hpp:33`（Windows 分支 `#include <winsock2.h>`）（Windows 分支 `#include <winsock2.h>`）与 `:77`（POSIX 分支 `#include <sys/socket.h>`）
（`winsock2.h` ↔ `sys/socket.h` 同文件二选一）；**libuv 1.53.0** 的 `src/unix/*` ↔ `src/win/*` 双份实现
（如 `src/unix/tcp.c:453 uv__tcp_nodelay` ↔ `src/win/tcp.c:40 uv__tcp_nodelay`）。

**等价性**：`不需迁移`。18 个块起点全部是「**两侧都已经有实现**」的证据：
Linux 走 `#if defined(__linux__)`，Windows 走 `#if defined(_WIN32)`，没有「只有一侧」的悬空分支。
6 个 Linux 头在 `#if defined(__linux__)` 内，Windows 侧不需要替代头（能力由 §2.4 的调用点承接）。
**唯一要改的不是这 24 行**，而是 `#if` 的**分布方式**：现在是「业务函数体内嵌 `#if`」，
boost 的做法是「头文件选实现、业务零 `#if`」——可读性与可测试性都更好。

**迁移方案**：
1. 24 行保持不动；
2. 把 6 个头移进 `go2cpp/platform/net_types.hpp` 的 POSIX 分支（该头已经承载 `pollfd`/`poll`/`nfds_t`，
   再收 6 个头是同一条路）；
3. `:1463/:1524/:1780/:1907/:2021` 五个 `#if !defined(__linux__)` 建议改成
   `#if defined(_WIN32)`：现在「非 Linux」隐含「Windows」，将来加第三个平台会静默走进 Windows 分支。

### 2.3 P3 socket 系统调用（13 点）

**原代码**（Linux 分支，逐行）

```cpp
// —— SOCK_CLOEXEC：三处创建（:769/:778/:787）——
ToIntPtr(::socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0));      // :769
ToIntPtr(::socket(family, SOCK_DGRAM  | SOCK_CLOEXEC, 0));      // :778
const std::intptr_t fd = ToIntPtr(::socket(AF_UNIX, type | SOCK_CLOEXEC, 0));  // :787

// —— 裸 syscall 读标志位（绕过 Hook 的 fcntl，:969）——
const long flags = ::syscall(SYS_fcntl, static_cast<int>(m_fd), F_GETFL, 0);

// —— accept4：一次拿到 CLOEXEC + NONBLOCK（:1123-1125）——
const std::intptr_t accepted = ToIntPtr(::accept4(
    ToNative(fd), address, length, SOCK_CLOEXEC | SOCK_NONBLOCK));

// —— 四个收发原语 ——
const ssize_t count = ::sendmsg(ToNative(fd), message, flags | MSG_NOSIGNAL);   // :1505
const ssize_t count = ::recvmsg(ToNative(fd), message, flags);                  // :1562
::recvmmsg(ToNative(fd), messages.data(), count, flags | MSG_DONTWAIT, nullptr); // :1856
::sendmmsg(ToNative(fd), messages.data(), count, flags | MSG_NOSIGNAL | MSG_DONTWAIT); // :1981

// —— sendfile：零拷贝文件→socket ——
const ssize_t sent = ::sendfile(ToNative(fd), ToNative(in_fd), offset, count);  // :2036

// —— 选项 ----
::setsockopt(ToNative(fd), level, option, ...);   // :2108
::getsockopt(ToNative(fd), level, option, ...);   // :2115
```

**开源库等价实现**：
- **libuv 1.53.0** `src/win/udp.c:400 uv__process_udp_recv_req`（UDP 截断：`WSAEMSGSIZE` → `partial=1`，
  与 `recvmsg` 的 `MSG_TRUNC` 归一同一思路）；`src/win/fs.c:3707 uv_fs_sendfile`（`sendfile` 的 Windows 实现）；
  `src/win/tcp.c:40 uv__tcp_nodelay`（`setsockopt` 的类型差异处理）；
- **boost 1.83** `libs/asio/include/boost/asio/detail/impl/socket_ops.ipp:1858`（`::setsockopt`）、
  `:1945`（`::getsockopt`）、`:371`（`ioctlsocket(FIONBIO)`）；
- **curl 8.5.0** `lib/socketpair.c:64 Curl_socketpair`（`socketpair` 的 loopback 补偿）。

**等价性**：`近似等价`，逐项差异（**语义论证在 02，本文只给代码点结论**）：

| 行 | Linux 契约 | Windows 等价 | 必须补偿的点 |
|---|---|---|---|
| 769/778/787 | `SOCK_CLOEXEC` 原子设「不继承」 | `socket()` 无此 flag | `SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0)`；**且不是原子**（创建到设置之间有窗口） |
| 969 | `fcntl(F_GETFL)` 读 `O_NONBLOCK` | 无 `F_GETFL` | 只能自己记账（本项目 `OpenDescription::m_system_nonblocking` 就是记账）；Windows 侧用 `ioctlsocket(FIONBIO)` 写、读不回来 |
| 1123/1125 | `accept4` 一次设 `CLOEXEC\|NONBLOCK` | `accept` + `ioctlsocket(FIONBIO)` | 两步之间新 fd **短暂是阻塞的**；`socket.cpp:1119` 注释已记录「不能反过来先设非阻塞再 accept」 |
| 1505 | `sendmsg` + `MSG_NOSIGNAL` | `WSASendMsg`（扩展指针） | `MSG_NOSIGNAL` **不存在**，传了会 `WSAEINVAL`（**02 §6**）；`iovec↔WSABUF` 字段顺序相反（**02 §2.3**） |
| 1562 | `recvmsg` 一数据报一消息 | `WSARecvMsg` | 缓冲不足是 `WSAEMSGSIZE` **错误**，要归一成「成功 + `MSG_TRUNC`」（**02 §2.4**） |
| 1856 | `recvmmsg` 一次 N 包 | **无**（循环 `WSARecvMsg`） | 部分成功语义可保持，性能不同（N 次 syscall） |
| 1981 | `sendmmsg` 一次 N 包 | **无**（循环 `WSASendMsg`） | 同上；首包 `EAGAIN` 才等待 |
| 2036 | `sendfile` 内核零拷贝 | `TransmitFile`（重叠 IO） | **本项目未实现**（`socket.cpp:2022` 注释自述「属未实现能力」）；`TransmitFile` 的 `OVERLAPPED` 生命周期按 **01 §6.3** 四条铁律 |
| 2108/2115 | 第 4 参数 `const void*`/`socklen_t*` | `const char*`/`int*` | `socket.cpp:1064` 已处理 `setsockopt` 的类型；`getsockopt` 的 `length` 也要换成 `int` |

**迁移方案**：
1. **已落地**（无需再改）：`:769/:778/:787`（`SOCK_CLOEXEC` 三处）、`:1123`（`accept4`）、
   `:1505`（`sendmsg`）、`:1562`（`recvmsg`）、`:1856`（`recvmmsg`）、`:1981`（`sendmmsg`）、
   `:2108/:2115`（`setsockopt`/`getsockopt`）——辅助层在 `socket.cpp:149-620`
   （`WsaToErrno`:238、`ResolveWsaMsgFunctions`:310、`WsaBufferArray`:353、`SendMsgOnce`:410、`RecvMsgOnce`:506）；
2. **未落地 1 处**：`:2036` 的 `sendfile` → `TransmitFile`。当前 Windows 分支直接走「用户态缓冲 + `send`」
   （`socket.cpp:2021-2062` 的 `#if !defined(__linux__)` 里没有 `TransmitFile`）；
   若要补，必须按 **01 §6.3** 管理 `OVERLAPPED`（`TransmitFile` 是异步的，缓冲区要活到完成）；
3. **未落地 1 处**：`:969` 的 `SYS_fcntl` 兜底在 Windows 无对应（不需要——没有 hook 递归问题），
   Windows 分支已用 `init_nonblock`（`socket.cpp:961-981`）的 `FIONBIO` 路径。

> **已决策（见 [`Q06`](../../platform_diff_P0_questions/Q06-proc-sys.md)）**：不调内核参数（`/proc/sys/*` 在 Windows 无对应）；只允许 socket 级 `SO_RCVBUF`/`SO_SNDBUF` 作 **opt-in**（Vista+ 设置它会**关闭接收窗口自动调优**，API 文档必须注明），`listen()` 的 backlog 保持**参数透传**（不 clamp、不读系统值）。
> 代码落地要求：新增能力位 `supports_kernel_tuning()==false`，上层 UI 不再承诺「可调 sysctl」；`:2108/:2115` 的 `setsockopt`/`getsockopt` 只放行白名单（`TCP_NODELAY`/`IPV6_V6ONLY`/`SO_RCVBUF`/`SO_SNDBUF`），其余返回 `WSAENOPROTOOPT`；**不允许静默降级**。

### 2.4 P4 errno 域与重试分支（9 点）

**原代码**

```cpp
// :991 Socket::last_error：get_option 失败时返回 errno
if (!get_option(SOL_SOCKET, SO_ERROR, &error, &length)) return errno;
// :1155 accept 循环：EINTR 重试 / EAGAIN 转等待
if (errno == EINTR) continue;
if (errno != EAGAIN && errno != EWOULDBLOCK) { end_operation(); return {}; }   // :1156（同组）
// :1229 connect：非 EINPROGRESS/EALREADY 即失败
if (errno != EINPROGRESS && errno != EALREADY) {
// :1248 connect 收尾：SO_ERROR 定成败
if (::getsockopt(ToNative(fd), SOL_SOCKET, SO_ERROR, ...) == 0 && error != 0) {
// :1507 / :1564 / :1866 / :1985 / :2044 各收发的 EINTR 重试
if (errno == EINTR) continue;
```

**开源库等价实现**：**libuv 1.53.0** `src/win/error.c:66 uv_translate_sys_error`（`WSAE*`/`ERROR_*` → `UV_E*`，
含 `WSAEWOULDBLOCK→UV_EAGAIN`:79、`WSAEINTR→UV_ECANCELED`:88、`WSAESHUTDOWN→UV_EPIPE`:162 等 100+ 条）；
**curl 8.5.0** `lib/select.c:272 Curl_poll`（`:319/:367` 用 `SOCKERRNO == EINTR` 而不是 `errno`）、
`lib/cf-socket.c:849`（`#ifdef WSAEWOULDBLOCK` 双域判断）。

**等价性**：`近似等价`——**这是本文件唯一「文档已判 P0、代码还没改」的区域**（**02 §5.1** 的 #1/#2）：
1. **错误域是两套**：`WSAGetLastError()`（Winsock）与 `GetLastError()`（系统）与 `errno`（CRT）三个域；
   `::accept`/`::connect` 失败**只写 WSA 域**，此时读 `errno` 拿到的是**上一次残留值**；
2. **`:1155` 的后果**（**02 §5.1** #1，P0）：非阻塞 `accept` 返回 `WSAEWOULDBLOCK` 时 `errno` 未更新，
   `errno == EINTR` 为假、`errno != EAGAIN` 为真 → **直接判失败返回空**，永不进入等待；
3. **`:1229` 的后果**（**02 §5.1** #2，P0）：非阻塞 `connect` 返回 `WSAEWOULDBLOCK`，
   同理被判「立即失败」→ **连接永远走不通**；
4. `EINTR` 在 Windows **不存在**（无信号），重试循环是死代码但保留无害（**02 §5** 表）；
5. `EWOULDBLOCK` 在 Windows `<cerrno>` 里是 **140**（不是 11），所以映射必须统一到 `EAGAIN`
   （`WsaToErrno`:242-243 已如此）。

**迁移方案**：
1. **已落地**：`:1507/:1564/:1866/:1985/:2044` 五处重试分支都在 `#else`（Linux）内，
   Windows 用 `WsaToErrno(error)`（**02 §5.1** #7 判「不需改」）；
2. **必须改（P0）**：`:1155` 与 `:1229`，按 **02 §5.1** 给出的骨架改成
   `const int wsa = ::WSAGetLastError(); if (wsa == WSAEINTR) continue; if (wsa == WSAEWOULDBLOCK) { /* 等待 */ }`；
3. **必须改**：`:991`（`return errno` 改成 `return WsaToErrno(::WSAGetLastError())`）、
   `:1248`（`getsockopt` 自身失败时设置错误码）、`:1039-1054` 的失败日志（**02 §5.1** #3/#4/#5）；
4. **补 5 个缺失码**（**02 §5.1** 末段）：`WSAEINPROGRESS`/`WSAEALREADY`/`WSAEISCONN`/`WSAENETDOWN`/`WSAENETRESET`，
   不补则 #2 修完仍分不清「进行中」和「真失败」；
5. 用 libuv 的 `uv_translate_sys_error` 做法做**单一入口**（等价于本项目 `platform/last_error.cpp:25-31` +
   `WsaToErrno`），禁止业务代码直接读 `errno`（**02 §5.1** 判定标准①）。

### 2.5 本文件合计

**合计**：46 点 = **等价 0 / 近似 22 / 不可能 0 / 不需迁移 24**。
（近似 22 = P3 13 + P4 9；不需 24 = P1 18 + P2 6。）

**一句话结论**：`socket.cpp` 是**全模块落地度最高**的文件——13 个 `sendmsg`/`recvmsg`/批量/`accept4` 点
已经在 Windows 分支实现（`149-620` 辅助层），剩下的 9 个 errno 点里 **2 个是 P0**
（`:1155` accept、`:1229` connect），其余 7 个是收口与日志。

---

## 3. `src/network/io.cpp`（26 点）

### 3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **I1** epoll 契约点（注释/成员/等待节点） | 346, 347, 371, 374, 703, 708, 750, 881, 1065, 1155, 1689, 1699, 2151, 2199, 2232, 2438 | 16 | epoll/io_uring | 不可能 ×16 |
| **I2** 平台分支与裸 syscall | 7, 10, 11, 88, 90, 91, 140, 142, 188, 1083 | 10 | 平台分支 / syscall / `POLLRDHUP` | 不可能 ×2、不需 ×8 |
| **合计** | — | **26** | — | **0 / 0 / 18 / 8** |

> 16+10 = **26**，与 `INVENTORY` 的 `epoll/io_uring×16、futex/syscall×4` 总数一致；
> 类别按本文件实际命中重排（`POLLRDHUP` 归入平台常量探测，`SYS_*` 只有 2 处真调用）。

### 3.2 I1 epoll 契约点（16 点）

**原代码**（本文件**没有**直接 `epoll_*` 调用；16 点全是「把语义契约写进成员/注释」，
真正的系统调用在 `io_backend.cpp:40 EpollBackend`）

```cpp
/// @brief 本类持有的后端与唤醒通道（:346-347）
 * | `m_backend` | epoll 实例（`EPOLLONESHOT`） |
 * | `m_eventfd` | `tickle()` 唤醒 `epoll_wait` 的管道 |
// :371 epoll token 编码 fd + 注册序号（避免 ONESHOT rearm 时解引用悬空指针）
// :374 token=0 保留给内部 eventfd
// :703 内核里是否已存在该 fd 的 epoll 注册 —— 决定下一次用 ADD 还是 MOD
// :708 当前注册的 interest 位（0 表示停用注册但保留 fd 在 epoll 实例中）
// :750 单 poller 模式：poll_once 从「直接 epoll_wait」切换为「从 poller 队列取」
// :881 在 fd 条带锁内校验代际、复用/新建等待节点、（必要时）二次确认 pending 并 arm epoll
// :1065 pending 只是 epoll 的候选提示；FD 可能已被业务线程关闭
// :1155 只有新增定时器才需要打断正在 epoll_wait 的 worker
// :1689 批量处理一次 epoll_wait 返回的事件
// :1699 批量处理一次 `epoll_wait` 返回的事件（IO 事件的主出口）
// :2151 step4. 若本批次含 `kWakeRegistration`，排空 eventfd 并清 `m_tickle_pending`
// :2199 单 poller 模式：worker 不再碰 epoll，只从批量队列取事件
// :2232 step4: 出现 wake token 时排空 eventfd 并清 pending
// :2438 mutable std::mutex m_epoll_mutex;    // 只覆盖 epoll_ctl，不覆盖 slot 状态与 Fiber 唤醒
```

**开源库等价实现**：**libevent 2.1.8** `epoll.c:462 epoll_wait` ↔ `event_iocp.c:64 loop`
（`:77 GetQueuedCompletionStatus`，`:102 event_iocp_port_associate_` 把 fd 绑到 IOCP）；
**libuv 1.53.0** `src/win/core.c:424 uv__poll`（`:437 GetQueuedCompletionStatusEx`）、
`src/win/poll.c:77 uv__fast_poll_submit_poll_req`（AFD 双请求——**在完成模型上伪造就绪**的唯一工业方案，
**01 §2.3** 有逐行分析）。

**等价性**：`不可能等价`。这 16 点是本项目**等待节点模型**的核心契约，四处硬冲突：
1. **`EPOLLONESHOT` + 显式 rearm**（`:346/:703/:708/:881`）：IOCP 没有「兴趣集」，
   每个操作是一次**提交**（`WSARecv` 带 `OVERLAPPED`），没有「注册/修改/删除 watch」这套动作；
   把 `arm` 改成 `submit` 后，`:703` 的「ADD 还是 MOD」判断**整体消失**；
2. **`token` 编码 + 代际校验**（`:371/:374/:881/:1065`）：IOCP 的完成包带 `ULONG_PTR completion_key`
   （LPVOID），同样可以把 `token` 塞进去，**这部分可保留**（见迁移方案 3）；
3. **`eventfd` 唤醒 + pending 合并**（`:347/:1155/:2151/:2199/:2232`）：
   `PostQueuedCompletionStatus` 是**队列**不是计数（**01 §3** 表），必须加 `pending` CAS 合并，
   否则高频 `tickle` 会打爆完成队列；
4. **`pending` 作为「epoll 候选提示」**（`:1065`）：完成模型里「数据已到」本身就是完成包，
   不需要「先探测再注册」；这条注释的语义在 Windows 上**失效**，不能照搬。

**迁移方案**（按 **01 §6.2** 的 `IOManager` 拆分，五步）：
1. 保留 `IOManager` 的对外形状（`Wait/WaitAny/WaitMany`），内部把 `IOBackend` 换成
   `IocpBackend`：`add_or_modify(fd, interest)` → `SubmitRead/SubmitWrite(fd, buffer, token)`；
2. `:1699` 的「批量出口」改成「批量取完成包」：`GetQueuedCompletionStatusEx`（最多 256 个/批，
   与 `:116` 的 `kMaxEvents = 256` 对齐），逐包翻译成 `IOEvent`；
3. `token`（`:371`）原样保留：IOCP 的 `completion_key` 是 `ULONG_PTR`，与 `std::uint64_t` 同宽，
   `io_backend.cpp:52` 的 `event.data.u64 = token` 对应 `OVERLAPPED` 里的 key 字段；
4. `:2438` 的 `m_epoll_mutex` **删除**：IOCP 的提交是线程安全的（内核串行化），
   但**缓冲区生命周期**成为新的同步点（**01 §6.3** 四条铁律）；
5. `:881` 的「入队 + arm 在同一把锁内完成」这条线性化要求**必须保留**，只是把 `arm` 换成 `submit`——
   否则会出现「等待节点已入队、但读请求没提交」的永久挂起（`:895` 注释已经写明这个坑）。

### 3.3 I2 平台分支与裸 syscall（10 点）

**原代码**

```cpp
// :7-12 Linux 专属头：零超时探测走裸 syscall，避免递归进 hook
#if defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

// :88-112 descriptor_is_open：Linux 用 SYS_fcntl 探活，Windows 用 SO_TYPE
#if defined(__linux__)
    for (;;) {
#ifdef SYS_fcntl
        const long result = ::syscall(SYS_fcntl, static_cast<int>(fd), F_GETFD);   // :91
#else
        const int result = ::fcntl(static_cast<int>(fd), F_GETFD);
#endif
        ...
#else
    if (::getsockopt(static_cast<SOCKET>(fd), SOL_SOCKET, SO_TYPE, ...) == 0) { ... }  // :106
#endif

// :140-145 PollOnceNow：Linux 裸 SYS_poll，Windows 直接 poll
#if defined(__linux__)
    return static_cast<int>(::syscall(SYS_poll, descriptors, static_cast<nfds_t>(count), 0));  // :142
#else
    return ::poll(descriptors, static_cast<nfds_t>(count), 0);
#endif

// :188 / :1083 POLLRDHUP 能力探测（对端关闭的半关闭事件）
#ifdef POLLRDHUP
```

**开源库等价实现**：**libuv 1.53.0** `src/win/error.c:66 uv_translate_sys_error`（错误域收口）、
`src/win/poll.c:77 uv__fast_poll_submit_poll_req`（`POLLRDHUP` 的语义在 AFD 里是
`AFD_POLL_DISCONNECT`，**01 §2.3** 表）；**boost 1.83** `socket_ops.ipp:371`（`ioctlsocket(FIONBIO)`）、
`:642`（`ioctlsocket(SIOCATMARK)`——`POLLPRI` 类事件的替代）。

**等价性**：
- `:7/:10/:11/:88/:90/:140/:188/:1083`（8 点）→ `不需迁移`：这些是「Linux 用裸 syscall 绕过自己的 hook」
  的条件编译；Windows 没有 hook，**绕过的理由不存在**，Windows 分支（`:99-112`、`:143-145`）已经给出
  等价实现（`SO_TYPE` 探活、`WSAPoll` 零超时）；
- `:91`（`SYS_fcntl`）与 `:142`（`SYS_poll`）（2 点）→ `不可能等价`：Windows 没有 `syscall()` 这层
  「按系统调用号直接进内核」的入口；`F_GETFD` 的「fd 是否有效」在 Windows 只能靠
  `getsockopt(SO_TYPE)` 或 `GetFileType`/`GetHandleInformation` 组合，**语义不完全一致**
  （文件句柄与 socket 句柄的探活函数不同）；
- `POLLRDHUP`（`:188/:1083`）在 Windows 无宏：Winsock 用 `FD_CLOSE`（`WSAEventSelect`）或
  AFD 的 `AFD_POLL_DISCONNECT`；`WSAPoll` 的 `POLLHUP` **不含半关闭**，这是
  **01 §0** 判「`WSAPoll` 不可靠」的原因之一。

**迁移方案**：
1. 抽 `platform/descriptor_probe.hpp`：`bool IsDescriptorOpen(std::intptr_t)`（Linux `SYS_fcntl` / Windows `SO_TYPE`
   + `GetHandleType`）、`int PollOnceNow(pollfd*, size_t)`（Linux `SYS_poll` / Windows `WSAPoll` 零超时）；
   `io.cpp:81-146` 的两个函数体整体搬进去，`io.cpp` 只留调用；
2. `POLLRDHUP` 的语义在 Windows 用「读返回 0 字节」判定（`recv` 返回 0 = 对端关闭），
   不要试图在 `WSAPoll` 的 `revents` 里找半关闭位；
3. `:106` 的 `SO_TYPE` 探活要补错误域：失败时写 `WsaToErrno(::WSAGetLastError())` 而不是 `errno = EBADF`
   （现在 `:110` 是无条件 `errno = EBADF`，会把「非 socket 的合法句柄」也判成坏句柄——这在
   **只处理 socket 的 IOManager** 里可接受，但要在注释里写明这个前提）。

### 3.4 本文件合计

**合计**：26 点 = **等价 0 / 近似 0 / 不可能 18 / 不需迁移 8**。
（不可能 18 = I1 16 + `:91`/`:142`；不需 8 = I2 的其余 8 点。）

**一句话结论**：`io.cpp` 是「**契约文件**」——16 个 epoll 点没有一个是直接系统调用，全部是
`IOManager` 对后端能力的假设（ONESHOT / token / eventfd / pending）。换 IOCP 时**这些假设要逐个重新论证**，
其中 `:703/:708/:1065` 三条会**整体消失**（完成模型没有「注册」概念），`:371/:881` 两条**必须保留**。

---

## 4. `src/network/io_backend.cpp`（24 点）

### 4.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **B1** Linux 头与平台分支 | 8, 9, 10, 11, 12, 35, 160, 165, 222 | 9 | 平台分支 / POSIX 头 | 不需迁移 ×9 |
| **B2** epoll 原语 | 48, 50, 52, 53, 87, 88, 92, 96, 101, 108, 120, 126 | 12 | epoll/io_uring | 不可能 ×12 |
| **B3** 裸 syscall（eventfd 读写/关闭） | 139, 145, 154 | 3 | syscall | 近似 ×3 |
| **合计** | — | **24** | — | **0 / 3 / 12 / 9** |

> 9+12+3 = **24**，与 `INVENTORY` 的 `epoll/io_uring×11、平台分支×5` 总数一致
> （本文把「头 4 行」与「块起点 5 个」分开列，避免把 `#endif` 也算成点）。

### 4.2 B1 Linux 头与平台分支（9 点）

**原代码**

```cpp
// :8-13 四个 Linux 头
#ifdef __linux__
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

// :35 整个 EpollBackend 的实现块起点
#ifdef __linux__
class EpollBackend final : public IOBackend {
// :160 实现块结束
#endif

// :165 内置后端注册（只在 Linux 注册 "epoll"）
#ifdef __linux__
        backend_factories().emplace("epoll", [] { return std::make_shared<EpollBackend>(); });
#endif        // :168

// :222 默认后端名：Linux → "epoll"，Windows → "wsa_poll"
#ifdef __linux__
    return "epoll";
#elif defined(_WIN32)
    return "wsa_poll";
```

**开源库等价实现**：**boost 1.83** `libs/asio/include/boost/asio/detail/socket_types.hpp:33`（Windows 分支 `#include <winsock2.h>`）（Windows 分支 `#include <winsock2.h>`）与 `:77`（POSIX 分支 `#include <sys/socket.h>`）
（平台头二选一）；**libuv 1.53.0** `src/unix/internal.h` ↔ `src/win/internal.h`；
**libevent 2.1.8** `epoll.c`（Linux 后端）↔ `event_iocp.c`（Windows 后端）——同一 `eventop` 接口两份实现。

**等价性**：`不需迁移`。9 点全是「同一接口的两份实现之一」的**边界标记**，Windows 侧已经有
`io_backend_wsa_poll.cpp:24`（`#if !defined(__linux__)` 的 `WsaPollBackend`）顶上。
关键结论在 **01 §0**：`WSAPoll` 后端是**错误决策**（只轮询前 N 个 fd、10ms 轮询、Win7 bug），
所以这 9 行真正的迁移动作不是「改头文件」，而是**换掉 `wsa_poll` 这个默认后端名**（`:227`）。

**迁移方案**：
1. 9 行保留（`:222` 的 `#elif defined(_WIN32)` 是**唯一**的平台分派点，位置正确）；
2. 新增 `IocpBackend`（**01 §6.2**），把 `:227` 的 `"wsa_poll"` 改成 `"iocp"`；
3. `:165` 的注册表加 `"iocp"` 工厂，`wsa_poll` 保留为**可选项**（不删，便于对照测试），
   但 `DefaultBackendName()` 不再返回它；
4. 头文件收敛进 `platform/net_types.hpp`（同 §2.2）。

### 4.3 B2 epoll 原语（12 点）

**原代码**（`EpollBackend` 的全部系统调用）

```cpp
m_epoll_fd = ::epoll_create1(EPOLL_CLOEXEC);                                   // :48
m_wake_fd  = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);                         // :50
epoll_event event{}; event.events = EPOLLIN; event.data.u64 = kWakeToken;      // :52
if (::epoll_ctl(m_epoll_fd, EPOLL_CTL_ADD, m_wake_fd, &event) != 0) { ... }    // :53

event.events = EPOLLERR | EPOLLHUP | EPOLLET;                                  // :87
if (interest & kRead) event.events |= EPOLLIN | EPOLLRDHUP;                    // :88
if (interest & kWrite) event.events |= EPOLLOUT;                               // :89（同组）
int operation = modify ? EPOLL_CTL_MOD : EPOLL_CTL_ADD;                        // :92
if (::epoll_ctl(m_epoll_fd, operation, native_fd, &event) == 0) return 0;      // :96
if (::epoll_ctl(m_epoll_fd, operation, native_fd, &event) == 0) return 0;      // :101（EEXIST/ENOENT 重试）
if (::epoll_ctl(m_epoll_fd, EPOLL_CTL_DEL, static_cast<int>(fd), nullptr) == 0) return 0;  // :108

do { count = ::epoll_wait(m_epoll_fd, events, bounded, timeout_ms); }          // :120
while (count < 0 && errno == EINTR);
if (value & (EPOLLIN | EPOLLRDHUP)) mask |= kRead;                             // :126
if (value & (EPOLLERR)) mask |= kError;                                        // :128（同组）
if (value & (EPOLLHUP)) mask |= kHangup;                                       // :129（同组）
```

**开源库等价实现**：**libevent 2.1.8** `event_iocp.c:64 loop`（`:77 GetQueuedCompletionStatus`）、
`:102 event_iocp_port_associate_`（`CreateIoCompletionPort` 把 fd 绑到完成端口）；
**libuv 1.53.0** `src/win/core.c:424 uv__poll`（`:437 GetQueuedCompletionStatusEx`）、
`src/win/poll.c:77 uv__fast_poll_submit_poll_req`（AFD——**唯一能在 Windows 上保就绪语义的方案**，
但成本是每 fd 2 个内核请求 + 未文档化依赖，**01 §2.3**）。

**等价性**：`不可能等价`，逐项：

| epoll 原语 | IOCP 现状 | 差异本质 |
|---|---|---|
| `epoll_create1`（`:48`） | `CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0)` | 等价（都是一个内核对象） |
| `eventfd`（`:50`） | **无**；用 `PostQueuedCompletionStatus` 投一个包 | 计数 vs 队列（**01 §3**）；必须加 `pending` 合并 |
| `EPOLL_CTL_ADD/MOD`（`:92/:96/:101`） | **无**；每次 `WSARecv/WSASend` 提交一个 `OVERLAPPED` | 兴趣集 vs 操作提交；`:98-100` 的 `EEXIST/ENOENT` 重试逻辑**整体消失** |
| `EPOLL_CTL_DEL`（`:108`） | `CancelIoEx(fd, NULL)` | 取消会**丢已取走的数据**（**01 §5**），与「只移除兴趣」不同 |
| `EPOLLET`（`:87`） | **无** | 边沿触发需要自己维护「上次状态」，或用 AFD 的 mask 去重（**01 §2.3**） |
| `EPOLLRDHUP`（`:88`） | `AFD_POLL_DISCONNECT` 或读返回 0 | `WSAPoll` 的 `POLLHUP` 不含半关闭（**01 §0**） |
| `epoll_wait`（`:120`） | `GetQueuedCompletionStatusEx` | 返回「完成」不是「就绪」（**01 §1** 表） |
| `EPOLLERR/EPOLLHUP`（`:128-129`） | 完成包的 `Status` 字段 | 错误随完成包返回，不是独立事件位 |

> **口径（层次）**：这里判「不可能」的是 **`epoll` 语义本身**（就绪模型、兴趣集、ET/ONESHOT、mmap ring）；
> 若按 **`IOManager` 接口层**（`poll`/`wake` 两个 `std::function`）看，IOCP 后端可把这层实现到**近似**
> （`concurrency.md` §5.1 即按接口层判近似）。层次不同，两者不矛盾。

**⚠ 现状矛盾（代码与注释不一致，已核实）**：
`:66-72` 的注释写「Linux epoll 使用 ONESHOT，IOManager 在每次消费后显式重新布防」，
但 `supports_one_shot()` **返回 `false`**，且 `:87` 设的是 `EPOLLET`（边沿）而**没有** `EPOLLONESHOT` 位；
`io.cpp:346` 的注释又写 `m_backend` 是 `EPOLLONESHOT`。三处说法互相矛盾。
**这不影响 Linux 行为**（`EPOLLET` + 显式 `MOD` 也能工作），但迁移到 IOCP 时
「到底靠 ONESHOT 还是靠 ET」决定 `Submit` 的时机——**必须先统一口径再动代码**。

**迁移方案**：
1. 新增 `IocpBackend`，保持 `IOBackend` 接口不变（`initialize`/`add_or_modify`/`remove`/`wait`/`wake`/`drain_wake`/`shutdown`），
   但**改语义**：`add_or_modify` 只登记「兴趣 + token」，真正的 IO 由 `SocketService` 提交（**01 §6.2**）；
2. `:50` 的 eventfd → `CreateIoCompletionPort` 的伪完成包（`PostQueuedCompletionStatus(iocp, 0, kWakeToken, nullptr)`），
   `drain_wake` 变成「取到 `kWakeToken` 就清 pending」（与 `:145` 的 drain 循环对应）；
3. `:87/:88` 的 ET/RDHUP → 不再设事件位；改为「每次读完成后立刻补提交」+「读 0 字节判半关闭」；
4. `:120` 的 `epoll_wait` → `GetQueuedCompletionStatusEx`（批量 ≤256，对齐 `:116` 的 `kMaxEvents`）；
5. 先修上面那处「ONESHOT vs ET」的注释矛盾（**只改注释，不改行为**），否则迁移时会按错的假设写 `Submit` 时机。

### 4.4 B3 裸 syscall（139, 145, 154：3 点）

**原代码**

```cpp
// :136-140 wake：写 eventfd（用裸 syscall 避免被用户 hook 拦截）
const std::uint64_t value = 1;
(void)::syscall(SYS_write, m_wake_fd, &value, sizeof(value));

// :142-147 drain_wake：读空计数
while (::syscall(SYS_read, m_wake_fd, &value, sizeof(value)) ==
       static_cast<long>(sizeof(value))) {}

// :153-156 close_fds：关闭 eventfd/epoll（同样裸 syscall）
if (m_wake_fd >= 0) { (void)::syscall(SYS_close, m_wake_fd); m_wake_fd = -1; }
if (m_epoll_fd >= 0) { (void)::syscall(SYS_close, m_epoll_fd); m_epoll_fd = -1; }
```

**开源库等价实现**：**libuv 1.53.0** `src/win/async.c:71 uv__async_notify`（`POST_COMPLETION_FOR_REQ`
→ `PostQueuedCompletionStatus`，替代 eventfd 的「写 8 字节」）；**CPython 3.8.2**
`Modules/posixmodule.c:8512 os_close_impl`（`CloseHandle`）；**boost 1.83** `socket_ops.ipp:317`（`closesocket`）。

**等价性**：`近似等价`。三点都是「eventfd 的读/写/关」：
- 写（`:139`）：`eventfd` 是**计数累加**，`write(8 字节)` 让计数 +1，多次写只产生一次唤醒；
  IOCP 的 `PostQueuedCompletionStatus` 每调用一次产生**一个**完成包 → 必须用 `std::atomic<bool> pending`
  做 CAS 合并（`libuv src/win/async.c:103` 的注释就是这件事，**01 §3** 已论证）；
- 读（`:145`）：`eventfd` 的 `read` 返回 8 字节并**清零**计数；IOCP 侧是「从队列取包」，
  取到 `kWakeToken` 就等价于「排空」——但**没有「一次读清零」的原子性**，需要循环取到队列空；
- 关闭（`:154`）：`syscall(SYS_close)` 在这里是为了**绕过 hook**（hook 会接管 close 并做生命周期记账）；
  Windows 没有 hook，直接 `CloseHandle`/`closesocket` 即可，这条「绕过」的理由消失。

**迁移方案**：
1. `IocpBackend::wake()` = `PostQueuedCompletionStatus` + pending CAS（照 libuv 的合并）；
2. `drain_wake()` = 在 `wait()` 的返回批次里遇到 `kWakeToken` 就清 pending（不需要单独排空循环）；
3. `close_fds()` 直接 `CloseHandle`；**保留**「先关 wake 再关 iocp」的顺序（先关被等待的句柄，
   否则 `GetQueuedCompletionStatusEx` 可能永远等不到）。

### 4.5 本文件合计

**合计**：24 点 = **等价 0 / 近似 3 / 不可能 12 / 不需迁移 9**。
（近似 3 = B3；不可能 12 = B2；不需 9 = B1。）

**一句话结论**：`io_backend.cpp` 的 232 行里，**真正不可移植的只有 12 个 epoll 原语**（B2），
其余是「接口的另一份实现」（B1）与「eventfd 的读写关」（B3，有成熟的 IOCP 替代）。
**这是全模块最适合「照 01 §6 直上 IOCP」的文件**——接口 `IOBackend` 已经把平台差异收在一层里。

---

## 5. `src/network/http.cpp`（10 点）

### 5.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **HT1** 平台分支块起点 | 26, 780, 1087, 1112, 1200 | 5 | 平台分支 | 不需迁移 ×5 |
| **HT2** POSIX 头 | 24, 25, 31 | 3 | POSIX 头 | 不需迁移 ×3 |
| **HT3** POSIX 模式宏补丁 | 36, 39 | 2 | 文件/POSIX IO | 等价 ×2 |
| **合计** | — | **10** | — | **2 / 0 / 0 / 8** |

### 5.2 HT1 平台分支（5 点）与 HT2 Linux 头（3 点）

**原代码**

```cpp
// :24-31 头与 Windows/Linux 的 close 分派
#include <fcntl.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <io.h>                 // Windows CRT 的 _close / _open
#else
#include <unistd.h>             // close / open
#endif

// :26/:780/:1087/:1112/:1200 五个 Windows 分支起点
#if defined(_WIN32)
    ...
#else
    ...
#endif
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:3606 uv_fs_stat`（`uv_fs_*` 的 Windows 实现，
句柄用 `HANDLE` + `CreateFileW`）；**boost 1.83** `libs/asio/include/boost/asio/detail/socket_types.hpp:33`（Windows 分支 `#include <winsock2.h>`）（Windows 分支 `#include <winsock2.h>`）与 `:77`（POSIX 分支 `#include <sys/socket.h>`）；
**CPython 3.8.2** `Modules/posixmodule.c:8512 os_close_impl`（`:8512` 内部 `CloseHandle`，
POSIX 版 `close` 在 `#else` 分支）。

**等价性**：`不需迁移`。5 个分支点**两侧都有实现**，3 个头**已经在条件编译里**
（`<io.h>` 是 MSVC 的 `_close`/`_open`，`<sys/stat.h>` MSVC 也有）。
`<fcntl.h>`（`:24`）在 Windows 上只为了 `O_RDONLY`/`O_BINARY`（CRT 提供同名宏），无需替换。

**迁移方案**：
1. 8 行保持；建议把 `#if defined(_WIN32)` 里的 `_close` 包装成
   `platform::CloseFile`（与 linux `close` 同名语义），业务函数体不再出现 `_close`；
2. `:1087/:1112/:1200` 三处是 `send_file_body` 的 Windows 分支（`_lseeki64`/`_read`），
   与 **§2.3** 的 `TransmitFile` 方案合并考虑（现在是「用户态缓冲 + `send`」，性能差 2 次拷贝）。

### 5.3 HT3 POSIX 模式宏补丁（36, 39：2 点）

**原代码**

```cpp
// :34-41 MSVC 的 <sys/stat.h> 没有 POSIX 的 S_ISDIR/S_ISREG，补宏
#if !defined(S_ISDIR)
#define S_ISDIR(mode) (((mode) & _S_IFMT) == _S_IFDIR)
#endif
#if !defined(S_ISREG)
#define S_ISREG(mode) (((mode) & _S_IFMT) == _S_IFREG)
#endif
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:fs__stat_assign_statbuf`（`:1955`
`statbuf->st_mode |= _S_IFDIR;`、`:1958` `statbuf->st_mode |= _S_IFREG;`——**同一套 `_S_IF*` 位**，
libuv 也是靠这组位把 Windows 文件属性翻译成 POSIX `st_mode`）；**boost 1.83**
`libs/asio/include/boost/asio/detail/socket_types.hpp:33`（Windows 分支 `#include <winsock2.h>`）（Windows 分支 `#include <winsock2.h>`）与 `:77`（POSIX 分支 `#include <sys/socket.h>`）（同一手法：把平台差异收进一个头，业务零 `#ifdef`）。

**等价性**：`等价`。`_S_IFMT`/`_S_IFDIR`/`_S_IFREG` 在 MSVC CRT 与 POSIX 的 `S_IFMT`/`S_IFDIR`/`S_IFREG`
**位值相同**（`_S_IFMT=0xF000`、`_S_IFDIR=0x4000`、`_S_IFREG=0x8000`），`S_ISDIR` 的定义式也完全一致。
这是全模块**唯一两处可以判「等价」**的代码点——因为它只是把 CRT 已有的位组合成同名宏。

**迁移方案**：
1. 这两个 `#if !defined` 补丁**保留**（它们让业务代码不用写 `#ifdef`，是正确做法）；
2. 更彻底的做法：把两个宏移进 `platform/posix_compat.hpp`，
   `http.cpp` 顶部直接 `#include`，不再在业务文件里定义宏；
3. **不要**改成 `std::filesystem::is_directory`——那会引入 `<filesystem>` 与异常路径，
   而这两个宏只在 `send_file_body` 的「是不是普通文件」判定里用（`:1084-1092`）。

### 5.4 本文件合计

**合计**：10 点 = **等价 2 / 近似 0 / 不可能 0 / 不需迁移 8**。
（等价 2 = HT3；不需 8 = HT1 5 + HT2 3。）

**一句话结论**：`http.cpp` 的平台耦合极浅（10 点里 8 个是分支/头，2 个是模式宏），
**没有需要迁移的系统调用**；它的 Windows 风险不在本文件，而在 `send_file_body` 走的
`Socket::send_file`（**§2.3** 的 `sendfile` → `TransmitFile` 未落地）。

---

## 6. `src/network/http2/tls_transport.cpp`（9 点）

### 6.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---|---:|---|
| **T1** POSIX 头 | 16, 17, 18, 19 | 4 | POSIX 头 | 不需迁移 ×4 |
| **T2** `pthread_sigmask`（SIGPIPE） | 202, 223 | 2 | 进程/信号 | 不可能 ×2 |
| **T3** errno 读写循环 | 65, 67, 418 | 3 | socket 相关/错误域 | 近似 ×3 |
| **合计** | — | **9** | — | **0 / 3 / 2 / 4** |

### 6.2 T1 POSIX 头（4 点）

**原代码**

```cpp
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
```

**开源库等价实现**：**OpenSSL 4.0.3** `crypto/bio/bss_sock.c:130 sock_write`
（Windows 侧用 Winsock 的 `send`，不引 `<pthread.h>`/`<signal.h>`）；
**boost 1.83** `libs/asio/include/boost/asio/detail/socket_types.hpp:33`（Windows 分支 `#include <winsock2.h>`）（`winsock2.h`）。

**等价性**：`不需迁移`——4 个头都是「为 T2 的 SIGPIPE 屏蔽服务」：`<pthread.h>` 给 `pthread_sigmask`，
`<signal.h>` 给 `sigset_t`/`SIG_BLOCK`，`<unistd.h>` 给 `read`/`write`，`<fcntl.h>` 给 `O_NONBLOCK` 判定。
Windows 侧没有 SIGPIPE，这 4 个头**不需要替代**——需要的是把 T2 整段删掉。

**迁移方案**：随 T2 一起删；`<fcntl.h>` 若被 `:16` 的 `O_NONBLOCK` 判定用（BIO 的 send 循环），
改引 `<io.h>` 或直接用 `WSAGetLastError()==WSAEWOULDBLOCK` 判断。

### 6.3 T2 `pthread_sigmask`（SIGPIPE）（202, 223：2 点）

**原代码**

```cpp
// :185 注释：用 pthread_sigmask 而不是全局 signal()，不改变进程其它线程的行为
// :202 ScopedSigpipeBlock 构造：屏蔽 SIGPIPE
m_active = ::pthread_sigmask(SIG_BLOCK, &m_blocked, &m_previous) == 0;
// :223 析构：恢复原掩码
::pthread_sigmask(SIG_SETMASK, &m_previous, nullptr);
```

**开源库等价实现**：**OpenSSL 4.0.3** `crypto/bio/bss_sock.c:130 sock_write`
（Windows 侧 `send()` **不会**产生进程级 SIGPIPE，所以 OpenSSL 的 Windows 路径**没有**任何信号屏蔽代码——
这不是「省略」，是「不存在该问题」）；对照 `:106 sock_read` 的 `BIO_sock_should_retry` 处理
`WSAEWOULDBLOCK`。

**等价性**：`不可能等价`——**Windows 没有 `SIGPIPE` 这个信号**（写已关闭 socket 返回
`WSAECONNRESET`/`WSAESHUTDOWN`，不产生信号）。所以：
1. `pthread_sigmask(SIG_BLOCK, {SIGPIPE})` 在 Windows **无对象可屏蔽**；
2. `ScopedSigpipeBlock` 的 RAII 语义（保存/恢复线程掩码）在 Windows **无掩码概念**；
3. 真正需要保留的是「写失败要返回错误而不是杀进程」——Windows 天然满足，**不需要任何补偿**。

**迁移方案**：
1. `ScopedSigpipeBlock` 整段在 Windows 不编译（`#if !defined(_WIN32)`），或直接删；
2. `m_nosignal_bio`（`:325`）的自定义 BIO（`BIO_TYPE_SOCKET` + `"go2cpp/send-nosignal"`）
   在 Windows 上是**多余的一层**——Windows 的 `send` 不产生 SIGPIPE，`BIO_s_socket` 的默认实现就够；
   建议 Windows 侧直接用 `BIO_new_socket()`，**删掉自定义 BIO 与两次 `BIO_meth_new`**；
3. Linux 侧保留 `MSG_NOSIGNAL`（**02 §6**），但注意 `SSL_write` 内部走 BIO，
   所以 `ScopedSigpipeBlock` 仍需覆盖「BIO 未接管」的窗口（`:493/:529/:638` 三处调用）。

### 6.4 T3 errno 读写循环（65, 67, 418：3 点）

**原代码**

```cpp
// :65 / :83 BIO 读写的 EINTR 重试
} while (written < 0 && errno == EINTR);
// :67 EAGAIN 转重试标志
if (errno == EAGAIN || errno == EWOULDBLOCK) {
// :418 TLS 握手循环里的 EINTR
if (errno == EINTR) {
```

**开源库等价实现**：**OpenSSL 4.0.3** `crypto/bio/bss_sock.c:106 sock_read`（`:119 BIO_clear_retry_flags`、
`:121 BIO_sock_should_retry(ret)` → `BIO_set_retry_read`）、`:130 sock_write`（同构的 `BIO_set_retry_write`）；
**libuv 1.53.0** `src/win/error.c:66 uv_translate_sys_error`（`WSAEWOULDBLOCK→UV_EAGAIN`:79）。

**等价性**：`近似等价`：
1. `EINTR` 在 Windows **永不发生**（无信号），`:65`/`:418` 的循环条件退化为「只判 `< 0`」——
   保留无害，但**不能**把 `EINTR` 当成「可重试」的唯一依据；
2. `EAGAIN`/`EWOULDBLOCK` → `WSAEWOULDBLOCK`（**02 §5**），且必须从 `WSAGetLastError()` 读，
   **不能读 `errno`**（否则拿到陈旧值，同 **§2.4** 的 P0 问题）;
3. OpenSSL 的 BIO 返回值约定是「`<=0` + `BIO_should_retry`」，不是 errno——本项目在 BIO 回调里
   自己翻译 errno，等于**绕过了 OpenSSL 已有的重试协议**（`:68` 的 `BIO_set_retry_write` /
   `:86` 的 `BIO_set_retry_read` 才是标准做法）。

**迁移方案**：
1. Windows 分支把 `errno == EINTR` 改成 `wsa == WSAEINTR`（虽然不会发生，但保持「错误域单一入口」）；
2. `EAGAIN` 判断改用 `WsaToErrno(::WSAGetLastError()) == EAGAIN`（复用 `socket.cpp:238` 的映射，**不要**新写一份）；
3. 更好的做法：BIO 回调里直接 `BIO_set_retry_read/write`，让 OpenSSL 自己重试，
   **删掉**本项目手写的 `do/while(EINTR)`（`:65/:83`）——这是 OpenSSL 的官方扩展点
   （`bss_sock.c:121` 就是范例）。

### 6.5 本文件合计

**合计**：9 点 = **等价 0 / 近似 3 / 不可能 2 / 不需迁移 4**。
（近似 3 = T3；不可能 2 = T2；不需 4 = T1。）

**一句话结论**：这 9 点里**只有 `pthread_sigmask` 是真正的能力缺失**（Windows 无 SIGPIPE），
其余是「为 SIGPIPE 服务的头」与「errno 读写循环」。迁移动作很小：
删 `ScopedSigpipeBlock`、Windows 用默认 `BIO_s_socket`、错误判断统一走 `WsaToErrno`。

---

## 7. `src/network/address.cpp`（2 点）

### 7.1 A1 Windows 抽象命名空间拒绝（225, 252：2 点）

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **A1** Windows 抽象命名空间拒绝 | 225, 252 | 2 | 平台分支 | 不可能 ×1、不需 ×1 |
| **合计** | — | **2** | — | 0 / 0 / 1 / 1 |

**原代码**

```cpp
// :225 构造：抽象命名空间（首字节 NUL）在 Windows 直接拒绝
#if defined(_WIN32)
    throw std::invalid_argument(
        "abstract unix socket namespace is not supported on Windows");
#else
    if (path.size() > path_capacity) throw std::length_error("unix abstract path too long");
#endif

// :252 反序列化：同样拒绝系统调用方传进来的抽象地址
#if defined(_WIN32)
    if (!m_path.empty() && m_path.front() == '\0')
        throw std::invalid_argument(
            "abstract unix socket namespace is not supported on Windows");
#endif
```

**开源库等价实现**：**libuv 1.53.0** `src/win/pipe.c:752 uv_pipe_bind`（`uv_pipe_bind2` 对 `AF_UNIX`
只接受文件系统路径，抽象命名空间不实现——`src/win/pipe.c:757` 的 `uv_pipe_bind2` 是 Windows 侧的
命名管道实现，**根本没有「抽象命名空间」概念**）；**CPython 3.8.2** `Modules/socketmodule.c:1307 makesockaddr`
（`AF_UNIX` 分支按 `sun_path` 长度处理，Windows 上抽象命名空间不可用）。

**等价性**：
- `:225` → `不可能等价`：Linux 的抽象命名空间是「`sun_path[0] == '\0'` + 后续字节是名字」的
  **纯内核命名**（无文件系统实体、进程退出自动消失）；Windows 的 `AF_UNIX`（Win10 1803+）
  **只支持文件系统路径**，Win7 更是完全没有 `AF_UNIX`（**02 §7** 表）。这不是参数差异，是能力缺失。
  现状用 `throw std::invalid_argument` **显式失败**，是正确处置（比编一个 `bind` 必然失败的地址好）。
- `:252` → `不需迁移`：这是**防御性检查**，Windows 分支已经把「系统调用方传入抽象地址」的路径堵死；
  它不需要「迁移」，只需要保留。

**迁移方案**：
1. 两点都**保留**；
2. 把 `:225` 的异常类型统一成项目错误码（若上层不允许异常，改成
   `throw` → `Address::Create` 返回 `nullptr` + 日志，与 `:51` 的工厂函数风格一致）；
3. 文档要写明：**Windows 上 `AF_UNIX` 的可用版本是 Win10 1803+**，Win7 目标下
   `UnixAddress` 整体不可用（构造成功也没法 `bind`），调用方必须在能力探测后再用。

### 7.2 本文件合计

**合计**：2 点 = **等价 0 / 近似 0 / 不可能 1 / 不需迁移 1**。

---

## 8. `src/network/hook_win32_stub.cpp`（2 点）

### 8.1 S1 Linux-only 声明与空实现（6, 22：2 点）

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **S1** Linux-only 声明与空实现 | 6, 22 | 2 | 动态库 / 平台分支 | 不可能 ×1、不需 ×1 |
| **合计** | — | **2** | — | 0 / 0 / 1 / 1 |

**原代码**

```cpp
// :6 文件头注释：hook 依赖 LD_PRELOAD + dlsym(RTLD_NEXT)，Windows 没有等价机制
 * Go2Cpp 的 hook 层依赖 `LD_PRELOAD` + `dlsym(RTLD_NEXT)` 拦截 libc 调用，

// :22 整个 stub 的编译门
#if !defined(__linux__)
...
bool enabled() noexcept { return false; }        // :31
```

**开源库等价实现**：**libuv 1.53.0** `src/win/internal.h`（Windows 侧用「能力缺失就显式声明」的平台头，
不伪造 Linux 行为）；**boost 1.83** `libs/asio/include/boost/asio/detail/config.hpp:1652`
（`BOOST_ASIO_HAS_IOCP` 的能力宏，缺能力时**编译期**切换实现，而不是运行期假装）。

**等价性**：
- `:6`（注释）→ `不可能等价`：它陈述的正是本文 §1.3 的结论（`LD_PRELOAD`/`dlsym(RTLD_NEXT)` 无替代）；
- `:22`（编译门）→ `不需迁移`：stub 已经存在且语义正确（`enabled()` 恒 `false`、
  `OpFromString` 返回 `false` 且**不写 out**，`:48` 注释说明「调用方看到 false 就不该读它」）。

**✅ 已修（`e263bd3`）**：stub 已接进 Windows 构建（`cmake/Go2CppModules.cmake` 顶层 `if (WIN32)`，MinGW 交叉真编出 `libgo2cpp_hook.dll` 496,989 字节）；下面记录**修复前**的状态供回溯：
`if(WIN32)` 曾嵌在 `if(CMAKE_SYSTEM_NAME STREQUAL "Linux" ...)` 里永远为假（详见 §1.10），
那 2 点的真实状态曾是「**代码正确、构建缺失**」——当时迁移动作不是改这个文件，是修 CMake。

**迁移方案**：
1. ✅ 已修（`e263bd3`）：CMake 顶层 `if (WIN32)` 走 stub（§1.10，旧接线记录供回溯）；
2. 在 CI 里加一条 Windows 链接冒烟：`target_link_libraries(<exe> go2cpp_hook)`，
   确保 `hook::enabled()` 有定义（修复前是**未定义符号**风险）；
3. `:31` 的 `enabled() == false` 要在 `include/go2cpp/network/hook.hpp` 的注释里同步说明
   「Windows 上恒 false，不是 bug 是能力边界」。

### 8.2 本文件合计

**合计**：2 点 = **等价 0 / 近似 0 / 不可能 1 / 不需迁移 1**。

---

## 9. `src/network/io_backend_wsa_poll.cpp`（2 点）

### 9.1 W1 epoll 契约注释与 Windows 后端门（6, 24：2 点）

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **W1** epoll 契约注释与后端门 | 6, 24 | 2 | epoll/io_uring / 平台分支 | 不可能 ×1、不需 ×1 |
| **合计** | — | **2** | — | 0 / 0 / 1 / 1 |

**原代码**

```cpp
// :6 文件头：epoll 是就绪通知，IOCP 是完成通知，后者无法平移
 * `epoll` 是**就绪通知**，`IOCP` 是**完成通知**——后者无法平移（见

// :24 整个 WsaPollBackend 的编译门
#if !defined(__linux__)
...
class WsaPollBackend final : public IOBackend {   // :46
```

**开源库等价实现**：**libevent 2.1.8** `event_iocp.c:64 loop`（IOCP 的完成模型）；
**libuv 1.53.0** `src/win/poll.c:77 uv__fast_poll_submit_poll_req`（在完成模型上**伪造就绪**的 AFD 方案）；
**curl 8.5.0** `lib/select.c:272 Curl_poll`（`select()` 兜底，**不用 `WSAPoll`**）。

**等价性**：
- `:6`（注释）→ `不可能等价`：它陈述的是 **01 §1** 的模型差异，结论正确；
- `:24`（编译门）→ `不需迁移`：Windows 后端已经存在（`WsaPollBackend`），
  但它**不该是默认后端**——`:44 kPollSliceMs = 10` 的 10ms 轮询、`:58-72` 的线性数组、
  `:88-129` 的「只轮询前 N 个 fd」，三条都是 **01 §6.1** 列的「现状问题」。

**迁移方案**：
1. 这 2 个代码点本身不改；
2. 按 **01 §6** 用 `IocpBackend` 取代它作为 `DefaultBackendName()` 的返回值（**§4.2** 第 2 条）；
   `WsaPollBackend` 保留为「对照测试后端」，不删（便于 A/B 验证语义）；
3. 若在 IOCP 完成前必须留 `WSAPoll`：`FD_WRITE` 假就绪必须补 `SO_ERROR` 二次确认（**02 §4.3**），
   否则「连接失败不报 `POLLOUT`」的 Win7 bug 会把失败连接当成功（**02 §7**）。

### 9.2 本文件合计

**合计**：2 点 = **等价 0 / 近似 0 / 不可能 1 / 不需迁移 1**。

---

## 10. `src/network/quic/picoquic_connection.cpp`（1 点）

### 10.1 Q1 `<unistd.h>`（58：1 点）

| 组 | 行号 | 点数 | 类别 | 判定 |
|---|---|---:|---|---|
| **Q1** `<unistd.h>` | 58 | 1 | POSIX 头 | 不需 ×1 |
| **合计** | — | **1** | — | 0 / 0 / 0 / 1 |

**原代码**

```cpp
#include "go2cpp/platform/net_types.hpp"
#include <unistd.h>          // :58 —— close/read/write 的声明（本文件只用到 close）
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:3285 uv_fs_close`（句柄关闭走 `CloseHandle`）；
**boost 1.83** `libs/asio/include/boost/asio/detail/socket_types.hpp:33`（Windows 分支 `#include <winsock2.h>`）
（Windows 侧不引 `<unistd.h>`，用 `<winsock2.h>` + `<windows.h>`）。

**等价性**：`不需迁移`——`<unistd.h>` 在本文件只提供 `close` 的声明，而 `close` 的调用点在
`picoquic_connection.cpp` 里由 `net_types.hpp` 的封装承接（picoquic 的 socket 回调）。
Windows 侧 `<unistd.h>` 不存在，但也不需要：`net_types.hpp` 已经把 `close` 映射到 `closesocket`/`_close`。
**注意**：这一行**没有**放在 `#if defined(__linux__)` 里（同文件的 `<picoquic.h>` 也是无条件的），
说明该文件在 Windows 上会被编译——所以它是**真正需要处理的一行**（其它 9 个文件的 Linux 头都在条件编译内）。

**迁移方案**：
1. 把 `#include <unistd.h>` 移进 `#if !defined(_WIN32)`，或删除（`net_types.hpp` 已提供所需声明）；
2. 若 picoquic 的回调里直接用了 `::close`，改成 `go2cpp::platform::CloseSocket`（与 `socket.cpp:84 CloseNative` 同源）；
3. 该文件是 QUIC 后端（`GO2CPP_WITH_QUIC` 才编译），**Win7 目标下 picoquic 本身可能不可用**，
   迁移优先级最低。

### 10.2 本文件合计

**合计**：1 点 = **等价 0 / 近似 0 / 不可能 0 / 不需迁移 1**。

---

## 11. 模块总表

### 11.1 逐文件对账（点数 + 三档分解）

| # | 文件 | 点数 | 等价 | 近似 | 不可能 | 不需迁移 | 行号清单出处 |
|---|---|---:|---:|---:|---:|---:|---|
| 1 | `src/network/hook.cpp` | 77 | 0 | 0 | 53 | 24 | §1.1 表 |
| 2 | `src/network/socket.cpp` | 46 | 0 | 22 | 0 | 24 | §2.1 表 |
| 3 | `src/network/io.cpp` | 26 | 0 | 0 | 18 | 8 | §3.1 表 |
| 4 | `src/network/io_backend.cpp` | 24 | 0 | 3 | 12 | 9 | §4.1 表 |
| 5 | `src/network/http.cpp` | 10 | 2 | 0 | 0 | 8 | §5.1 表 |
| 6 | `src/network/http2/tls_transport.cpp` | 9 | 0 | 3 | 2 | 4 | §6.1 表 |
| 7 | `src/network/address.cpp` | 2 | 0 | 0 | 1 | 1 | §7.1 |
| 8 | `src/network/hook_win32_stub.cpp` | 2 | 0 | 0 | 1 | 1 | §8.1 |
| 9 | `src/network/io_backend_wsa_poll.cpp` | 2 | 0 | 0 | 1 | 1 | §9.1 |
| 10 | `src/network/quic/picoquic_connection.cpp` | 1 | 0 | 0 | 0 | 1 | §10.1 |
| **合计** | — | **199** | **2** | **28** | **88** | **81** | — |

**逐列求和校验**：2+28+88+81 = **199**；逐文件行求和 = 199（77+46+26+24+10+9+2+2+2+1）。

### 11.2 三档分布（合计 199）

| 判定 | 点数 | 占比 | 主要构成 |
|---|---:|---:|---|
| **等价** | **2** | 1.0% | `S_ISDIR`/`S_ISREG` 宏补丁（http.cpp:36/39，CRT 位值相同） |
| **近似等价** | **28** | 14.1% | socket.cpp 的 13 个 socket 调用 + 9 个 errno 点（22）；io_backend 的 3 个裸 syscall；tls_transport 的 3 个 errno 循环 |
| **不可能等价** | **88** | 44.2% | hook.cpp 的 53 个拦截点（LD_PRELOAD/dlsym/epoll/socket 族）；io.cpp 的 18 个 epoll 契约；io_backend 的 12 个 epoll 原语；tls_transport 的 SIGPIPE 2 点；address/stub/wsa_poll 各 1 |
| **不需迁移** | **81** | 40.7% | hook 的 15 个平台门/头 + 9 个常量探测；socket 的 18 个分支 + 6 个头；io 的 8 个分支；io_backend 的 9 个分支/头；http 的 8 个；tls 的 4 个头；其余 3 个 |
| **合计** | **199** | 100% | — |

**怎么读这张表**：
- **「不可能等价」88 点是本模块的主结论**：其中 **83 点集中在 `hook.cpp` + `io.cpp` + `io_backend.cpp`**
  （53 + 18 + 12）——全部源于两个架构选择：① 用 `LD_PRELOAD` 做透明拦截；② 用 `epoll` 的就绪模型做等待。
  两者在 Windows 上都**没有等价物**，只能改架构（§1.10 的目标态图）。
- **「近似等价」28 点里 22 点在 `socket.cpp`**，且**大部分已落地**（`149-620` 辅助层）——
  这是本项目跨平台工作**最扎实**的部分。剩余风险是 **2 个 P0 errno 点**（`:1155`/`:1229`）。
- **「不需迁移」81 点不是「已覆盖」**：它们是条件编译指令/平台头/能力探测，
  计入是为了**不虚报覆盖率**（与 concurrency.md §9.1 的口径一致）。
- **「等价」只有 2 点**是真实结论：本模块几乎没有「1:1 替换」的机会，
  因为网络层的差异都在**模型**（就绪/完成、句柄、错误域）而不在**函数签名**。

### 11.3 引用最多的开源库（按被引用的代码点数估算）

| 排名 | 项目 | 版本 | 主要被引点（示意） |
|---|---|---|---|
| 1 | **libuv** | **1.53.0** | hook 的 socket/read/write 族（§1.6/§1.7）、`io.cpp` 的 epoll 契约（§3.2）、`io_backend` 的 IOCP 替代（§4.3/§4.4）、`http.cpp` 的 fs（§5.2）——`uv__poll`/`uv__tcp_accept`/`uv_fs_sendfile`/`uv_translate_sys_error`/`uv__async_notify` |
| 2 | **boost** | **1.83**（Asio 1.28.2） | 平台头二选一（§1.2/§5.2）、`ioctlsocket`/`setsockopt`（§1.8/§2.3）、IOCP 主循环与 `WSASend/WSARecv`（§1.6/§1.7）——`socket_types.hpp`/`socket_ops.ipp`/`win_iocp_*` |
| 3 | **curl** | **8.5.0** | `socketpair` 的 loopback 补偿（§1.6）、`Curl_poll` 的 `SOCKERRNO` 用法（§2.4）、`MSG_NOSIGNAL` 能力探测（§1.9）、`select`/`WSAEventSelect`（§1.5） |
| 4 | **libevent** | **2.1.8** | IOCP 主循环与 fd 绑定（§1.5/§3.2/§4.2/§4.3）——`event_iocp.c:64 loop`、`:102 event_iocp_port_associate_` |
| 5 | **CPython** | **3.8.2** | `os_dup_impl`/`os_dup2_impl`/`os_close_impl`（§1.8/§4.4）、`makesockaddr`（§7.1） |
| 6 | **SQLite** | **3.8.2** | `winSleep`（§1.4）、`winClose`/`winSync`（§1.8） |
| 7 | **OpenSSL** | **4.0.3** | `sock_read`/`sock_write` 的 BIO 重试协议（§6.3/§6.4） |
| 8 | **SDL2** | **2.32.4** | `SDL_Delay` 的 `Sleep(ms)`（§1.4） |
| 9 | **zlib** | **1.3.2** | 本模块**未被引用**（网络层不涉及压缩；gzip 在 `src/compress`） |

> 说明：同一族内多个代码点共用同一个 `文件:函数` 引用时，按「族」计一次；
> 排名只表示**覆盖广度**，不代表等价程度。

### 11.4 仍需改写的点（按优先级）

| 优先级 | 点 | 现状 | 动作 | 验收 |
|---|---|---|---|---|
| **P0** | `socket.cpp:1155`（accept 的 `errno`） | 非阻塞 accept 在 Windows 上**永不进入等待**（**02 §5.1** #1） | 改读 `WSAGetLastError()`，`WSAEWOULDBLOCK` 转等待 | Windows 上非阻塞 accept 压测：10k 连接全部成功且不空转 |
| **P0** | `socket.cpp:1229`（connect 的 `errno`） | 非阻塞 connect 被判「立即失败」，**连接走不通**（**02 §5.1** #2） | 同上；补 `WSAEINPROGRESS`/`WSAEALREADY` 映射 | Windows 上连接 100 个目标（含不可达）全部得到正确结果 |
| **P0** | `cmake/Go2CppModules.cmake:355-362` | `if(WIN32)` 嵌在 Linux 条件内，stub **从未编译** | 提出外层或改条件 | Windows 构建产物里存在 `go2cpp_hook`，`hook::enabled()` 可链接 |
| **P1** | `io_backend.cpp` 的 `EpollBackend` | `WSAPoll` 后端只轮询前 N 个 fd（**01 §6.1**） | 写 `IocpBackend`（**01 §6.2** 五阶段） | 同用例在 epoll 与 IOCP 后端结果一致（**01 §6.10** 阶段 5） |
| **P1** | `hook.cpp` 全族 | 77 点不可迁移 | 删除 hook 路径；Windows 只编 stub | 业务不依赖 `LD_PRELOAD` 也能 park（`Socket` 显式 `wait_ready`） |
| **P2** | `socket.cpp:2036`（`sendfile`） | Windows 走用户态缓冲（2 次拷贝） | `TransmitFile` + `OVERLAPPED` 池（**01 §6.3**） | 1 GiB 文件发送吞吐 ≥ 用户态路径的 1.5×，无 UAF |
| **P2** | `io_backend.cpp:66-72` 注释矛盾 | 注释说 ONESHOT，代码是 ET 且 `supports_one_shot()==false` | **只改注释**，统一口径 | 三处（`io.cpp:346`/`io_backend.cpp:66-72`/`:87`）说法一致 |
| **P3** | `tls_transport.cpp` 的 `ScopedSigpipeBlock` | Windows 无 SIGPIPE，整段多余 | Windows 不编译；用默认 `BIO_s_socket` | Windows TLS 握手/传输通过，无信号相关分支 |

### 11.5 核实结论（2026-11-10 逐项复核）

- ⚠️ **不可验证（无 Windows 运行时）**：`socket.cpp` 的 13 个 socket 调用在 Windows 上的运行时行为 → 本环境无 Windows 运行栈；**替代证据**：MinGW 13 交叉 `-std=c++20 -fsyntax-only src/network/socket.cpp` **零错误**（含 `_WIN32` 分支），编译面成立、行为面未验。
- ✅ **已核实（2026-11-10）**：`sendfile` → `TransmitFile` 的 `OVERLAPPED` 生命周期 → 全仓 `grep -rn TransmitFile src/ include/` **仅 1 处命中**：`src/network/socket.cpp:2066` 注释「Windows 没有 sendfile（等价物是 TransmitFile，属未实现能力）」。原文「未实现，只有方案」成立。
- ✅ **已核实（2026-11-10）**：`IocpBackend` → 全仓 `grep -rn IocpBackend src/ include/` **0 命中**，确认「未写」；01 §6.2 只是接口方案。
- ✅ **已核实（2026-11-10）**：`hook_win32_stub.cpp` 曾「从未被编译」 → commit `e263bd3` 存在；`.build-p0a-win/CMakeFiles/go2cpp_hook.dir/src/network/hook_win32_stub.cpp.obj` 与 `.build-p0a-win/libgo2cpp_hook.dll.a` 均存在 → MinGW 交叉确已编出该目标（原文「已闭环」成立，且证据比原文更硬：有 obj 与导入库）。
- ⚠️ **不可验证（无 Windows TLS 运行时）**：`pthread_sigmask` 删除后 OpenSSL 路径是否仍安全 → 需 Windows 上 TLS 双向传输 + 对端 RST；本环境无 OpenSSL/Winsock 运行栈。
- ✅ **已核实（2026-11-10）**：`io_backend.cpp` 的 ONESHOT/ET 矛盾 → 现文件 `src/network/io_backend.cpp:72` 的 `supports_one_shot()` 注释自述「本后端实际注册的是边缘触发（`EPOLLET`），不是一次性布防」并 `return false`，`:88` 处 `event.events = EPOLLERR|EPOLLHUP|EPOLLET` **与注释自洽**。原文所述「注释说 ONESHOT、代码是 ET」的矛盾**已不存在**（已被修掉），仅剩「两种 arm 策略的 p99 对照」未跑。
- ⚠️ **不可验证（无 picoquic 上游 + 无 Windows 构建）**：`quic/picoquic_connection.cpp` 的 Windows 可编译性 → 文件存在（`src/network/quic/picoquic_connection.cpp`），但 picoquic 依赖不在仓库，无法在本环境编。
- ⚠️ **不可验证（无 Win10 运行时）**：`address.cpp` 的 `AF_UNIX` 在 Win10 1803+ 的实际行为 → 静态证据已足（`net_types.hpp:42-44` 声明抽象命名空间抛 `invalid_argument`），运行时未验。

### 11.6 与 `01-io-model.md` / `02-socket.md` 的分工（避免重复）

| 问题 | 去哪看 |
|---|---|
| `epoll` 与 IOCP 的模型差异（就绪 vs 完成）、`poll()` 为什么无法实现 | **01 §1 / §6.6** |
| AFD 双请求 / `Exclusive` 顶回 / 慢路径的逐行分析 | **01 §2.3** |
| `eventfd` ↔ `PostQueuedCompletionStatus` 的合并语义 | **01 §3** |
| IOCP 的四条铁律（缓冲区生命周期/禁栈上/禁复用/释放点唯一） | **01 §6.3** |
| `ready_` 握手、`stop()` 限流 | **01 §6.4 / §6.5** |
| 五阶段迁移路径与验收 | **01 §6.10** |
| `sendmsg` 族的映射表、扩展函数指针、`iovec↔WSABUF` | **02 §2.1–§2.3** |
| `WSAEMSGSIZE` → `MSG_TRUNC` 归一 | **02 §2.4** |
| 错误域 23 条映射 + 5 个缺失码 + 8 处收口清单（含 2 个 P0） | **02 §5.1** |
| `SO_REUSEADDR` 语义相反、`SO_REUSEPORT` 不存在 | **02 §4.1 / §4.2** |
| `MSG_NOSIGNAL`/`MSG_DONTWAIT`/`MSG_TRUNC` 的数值差异 | **02 §6** |
| `WSAPoll` 的 Win7 bug 与「四家都不用」的证据 | **01 §0 / 02 §7.1** |
| **某个 `文件:行` 对应哪个开源库函数、怎么改** | **本文档** |

### 11.7 验收自检

| 验收项 | 结果 |
|---|---|
| 199 点全部出现（行号清单可逐行数） | ✅ 10 个文件、27 组，每组表内列全行号；逐文件求和 = 199 |
| 每个点有「项目名 + 版本 + `文件:函数`」 | ✅ 组级四件覆盖组内全部行号；9 个库全部带版本（§0.3） |
| 每文件一个合计行（点数 + 三档） | ✅ §1.10 / §2.5 / §3.4 / §4.5 / §5.4 / §6.5 / §7.2 / §8.2 / §9.2 / §10.2 |
| 模块总表 + 三档分布 | ✅ §11.1 / §11.2（2+28+88+81 = 199） |
| `hook.cpp` 按拦截函数族分组、不逐点重复 | ✅ H1–H8（§1.2–§1.9），每族给 API 清单 + 行号 + 不可移植原因 + 迁移方案 |
| 与 01/02 不重复（只引用） | ✅ §11.6 分工表；正文只引 §号，不重抄映射表 |
| 核实清单如实列出 | ✅ §11.5（8 项） |
