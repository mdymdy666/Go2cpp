# debug · `src/debug` 代码级迁移分析（4 文件 / 50 点）

> **本文档层级**：**代码点 → 开源库 `文件:函数`（带版本）→ 等价性 → 迁移方案**。
> `/proc` 自省、Unix domain socket、`SO_*` 超时、`dup` 的**语义层论证**分别见
> [`../../platform_diff/09-diagnostics.md`](../../platform_diff/09-diagnostics.md)（下称 **09**）、
> [`../../platform_diff/02-socket.md`](../../platform_diff/02-socket.md)（下称 **02**）、
> [`../../platform_diff/01-io-model.md`](../../platform_diff/01-io-model.md)（下称 **01**）。
> **本项目真树**：`/UserData/CodexWorkSpace/Go2cpp`（Windows 侧 `\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）。
> **计数依据**：`INVENTORY.md` §`src/debug`（4 文件 / 50 点），逐文件对账见 §0.1。
> **本文档引用了 `P0_questions` 的决策**：Q04（`/proc/<pid>/fd` 明细）、Q05（`/proc/self/maps` + build-id）——决策原文见 [`../../platform_diff_P0_questions/README.md`](../../platform_diff_P0_questions/README.md)。

---

## 0. 口径与覆盖对账

### 0.1 50 点 → 章节映射

| 文件 | INVENTORY 点数 | 本文分组 | 结算（等价 / 近似 / 不可能 / 不需） |
|---|---:|---|---|
| `src/debug/debug_server.cpp` | 22 | D1–D5（§1.2–§1.6） | 0 / 7 / 4 / 11 |
| `src/debug/diagnostic_agent.cpp` | 16 | A1–A3（§2.2–§2.4） | 0 / 7 / 0 / 9 |
| `src/debug/debug_event_ring.cpp` | 6 | E1（§3.2） | 0 / 0 / 1 / 5 |
| `src/debug/debug_dump.cpp` | 6 | F1（§4.2） | 0 / 1 / 0 / 5 |
| **合计** | **50** | 4 文件 / 10 组 | **0 / 15 / 5 / 30** |

**`src/debug` 只有这 4 个 `.cpp`，全部命中**，没有 0 点文件。

> 复核：`ls src/debug/*.cpp` → 4 个；`INVENTORY` 的 4 行点数 22+16+6+6 = 50。

### 0.2 判定口径（本模块专用）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 目标平台 1:1，零补偿 | 本模块**没有**——连 `_getpid` 都算「不需迁移」（已条件化）而非「等价」 |
| **近似等价** | 主语义可对齐，但**对象模型 / 权限模型 / 类型宽度 / 版本门槛**至少一项不同 | `AF_UNIX`→Win10 1803+ 或 named pipe（§1.3）；`SO_RCVTIMEO` 的 `timeval`→`DWORD`（§1.6）；`accept4`→三步（§2.4） |
| **不可能等价** | 目标平台**没有对应能力**，只能换模型或显式禁用 | `SO_DOMAIN`（Winsock 无此选项）；`dup(socket)`（`_dup` 不适用于 `SOCKET`）；`/proc/self/status`、`/proc/self/fd`（**09 §1/§5**）；`<execinfo.h>` 的 `backtrace_symbols`（§3.2） |
| **不需迁移** | 条件编译指令 / 平台分支起点 / 平台头；或该点**已条件化且正确** | `debug_dump.cpp` 的 `_getpid`/`getpid` 二分支；`debug_server.cpp` 的 10 个 Linux 头 + 整文件平台门 |

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根（本文路径相对于它） |
|---|---|---|
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` |
| **boost** | **1.83** | `/tmp/refsrc/boost/`（头在 `libs/stacktrace/include/`） |
| **curl** | **8.5.0** | `/tmp/refsrc/curl-8.5.0/` |
| **SQLite** | **3.8.2** | `/tmp/refsrc/sqlite3-3.8.2/` |

### 0.4 50 点怎么数出来的

| 文件 | POSIX 头 | 平台分支 | 系统调用 | 合计 |
|---|---:|---:|---:|---:|
| `debug_server.cpp` | 10（45–54） | 1（14） | 11（82, 436, 457, 470, 479, 556, 560, 579, 684, 1445, 1465） | **22** |
| `diagnostic_agent.cpp` | 7（83–89） | 2（14, 91） | 7（224, 592, 604, 614, 787, 844, 941） | **16** |
| `debug_event_ring.cpp` | 1（34，`execinfo.h`） | 5（32, 1939, 2021, 2042, 2086） | 0 | **6** |
| `debug_dump.cpp` | 1（27） | 2（24, 35） | 3（36, 38, 836） | **6** |
| **合计** | **19** | **10** | **21** | **50** |

> 19+10+21 = **50**。每个文件的组内行号在 §1.1/§2.1/§3.1/§4.1 表里逐行列出。

---

## 1. `src/debug/debug_server.cpp`（22 点）

### 1.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **D1** 平台门与 Linux 头 | 14, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54 | 11 | `#if defined(_WIN32)` 空 TU 门 + `dirent`/`fcntl`/`netinet/in`/`poll`/`sys/{resource,socket,stat,time,un}`/`unistd` | 不需 ×11 |
| **D2** AF_UNIX 建链与权限 | 82, 436, 457, 470, 479 | 5 | `SO_DOMAIN` 判定 / `/tmp` 路径 / `socket(AF_UNIX)` / `bind` / `listen`（+478 `chmod`） | 不可能 ×1 / 近似 ×4 |
| **D3** 轮询/接受/复制 | 556, 560, 684 | 3 | `poll(100ms)` / `accept` / `dup(socket)` | 近似 ×2 / **不可能 ×1** |
| **D4** `/proc` 自省 ★ | 1445, 1465 | 2 | `ifstream("/proc/self/status")` / `opendir("/proc/self/fd")` | **不可能 ×2** |
| **D5** `SO_*TIMEO` | 579 | 1 | `setsockopt(SO_RCVTIMEO, timeval)` | 近似 ×1 |
| **合计** | — | **22** | — | **0 / 7 / 4 / 11** |

> 11+5+3+2+1 = **22**。

### 1.2 D1 平台门与 Linux 头（14, 45–54：11 点）

**原代码**

```cpp
 // :1-14 整文件平台门：Windows 上这个 TU 只剩一个 inline 变量
 // DebugServer 使用 Unix domain socket + /proc 内省。CMake 已在 Windows 排除本文件
 // （cmake/Go2CppModules.cmake 的 `if (NOT WIN32)`），这里补编译期空实现只是
 // 为了让逐文件语法扫描不再报 fatal error。
 #if defined(_WIN32)                                  // :14
 namespace go2cpp::debug::detail {
 inline constexpr bool kWin32Unsupported = true;      // :19
 }  // namespace
 #else
 #include <dirent.h>      // :45
 #include <fcntl.h>      // :46
 #include <netinet/in.h> // :47
 #include <poll.h>       // :48
 #include <sys/resource.h> // :49
 #include <sys/socket.h> // :50
 #include <sys/stat.h>   // :51
 #include <sys/time.h>   // :52
 #include <sys/un.h>     // :53
 #include <unistd.h>     // :54
```

**开源库等价实现**：**libuv 1.53.0** `src/win/fs.c:444 fs__open`（Windows 侧的同名 API 在
**另一个 TU** 实现，对应 Linux 的 `src/unix/fs.c`；`src/win/*.c` 正文零 `#ifdef`）；
**CPython 3.8.2** `Modules/posixmodule.c:3431`（`posix_getcwd`）用 `#ifdef MS_WINDOWS`
把同一个 API 的两套实现**放在同一函数体内**，而不是整文件二选一。

**等价性**：`不需迁移`，但**必须点明这个门的性质**：
- 这不是「待补的跨平台实现」，而是**设计性不支持**（注释 :5「CMake 已在 Windows 排除本文件」）。
  门的后果是：**Windows 上 `DebugServer` 类没有任何实现**，任何链接到它的代码会失败；
- 11 个点里 10 个头都在 `#else` 内（Windows 看不见），第 11 点是门本身；
- 这个门**与审计 §2.5 的 `/proc` 假数据问题是同一件事的两面**：
  门存在 → `/proc` 代码不上 Windows；**门一旦被去掉**（把 DebugServer 搬上 Windows）→
  §1.5 的 `/proc` 代码会静默返回 0。审计说的「假数据」就是后一种假设下的后果。

**迁移方案**：
1. **不改这 11 行**；
2. 但要把「Windows 无 DebugServer」从**隐式**变**显式**：在 `debug_server.hpp` 里
   `#if defined(_WIN32)` 提供 `class DebugServer { static bool Available() { return false; } ... }`
   的空壳，让调用方**编译期**就能判断，而不是链接期才发现；
3. 若真要支持 Windows，按 §1.5 的替代方案重写 `ProcessStats`，**不要**只去掉门。

### 1.3 D2 AF_UNIX 建链与权限（82, 436, 457, 470, 479：5 点）

**原代码**

```cpp
 // :82 用 SO_DOMAIN 判断 fd 是不是 socket（用于 Subscribe 时校验）
 if (::getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &domain, &length) != 0) { return -1; }

 // :436 默认 socket 路径
 std::string DebugServer::DefaultPath() {
     return "/tmp/go2cpp-" + std::to_string(::getpid()) + ".sock";
 }

 // :457/:470/:479 建链三件
 const int listen_fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
 (void)::unlink(socket_path.c_str());
 if (::bind(listen_fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) { ... }
 (void)::chmod(socket_path.c_str(), 0600);
 if (::listen(listen_fd, 16) != 0) { ... }
```

**开源库等价实现**：
- **`SO_DOMAIN`**：**libuv 1.53.0** `src/win/pipe.c:uv_pipe_bind`（Windows 用 **named pipe**，
  **没有 domain 概念**）；**CPython 3.8.2** `Modules/socketmodule.c` 的 `getsockname` 路径
  （Windows 上 `SO_DOMAIN` 不在 Winsock 选项表里）；
- **`/tmp` 路径**：**libuv 1.53.0** `src/win/util.c:1008 uv_os_tmpdir` → `GetTempPathW(0, NULL)`
  取长度、再取内容（两阶段，:1017/:1033）；
- **`AF_UNIX`**：**libuv 1.53.0** `src/win/pipe.c`（named pipe，全版本可用）；
  Win10 1803+ 才有原生 `AF_UNIX`（**02 §7**）；
- **`chmod(0600)`**：**libuv 1.53.0** `src/win/fs.c:2561 fs__chmod`（Windows 上只改
  `FILE_ATTRIBUTE_READONLY`，**表达不了「属主 600」**）。

**等价性**：
- `82`：`不可能等价`——Winsock **没有 `SO_DOMAIN`**。最接近是 `getsockname` 取
  `sockaddr_storage.ss_family`（对 `AF_UNIX` 有效，但拿不到「这个 fd 是不是 socket」的判定）；
  要判「是不是 socket」只能用 `GetFileType(handle) == FILE_TYPE_PIPE`（named pipe）
  或 `WSAEnumNetworkEvents` 的副作用——都不等价；
- `436`：`近似等价`——`GetTempPathW` 的返回值**不带尾部分隔符**（可能是 `C:\Users\x\AppData\Local\Temp\`），
  拼接时要自己补 `\`；且**多用户下同一路径可被抢占**（`/tmp` 的粘滞位在 Windows 上无对应）；
- `457/470/479`：`近似等价`，且有**两个版本门槛**：
  ① Win10 1803+ 才有 `AF_UNIX`，Win7 完全没有；
  ② 即使有，`sockaddr_un.sun_path` 的路径长度上限与 `\\?\` 语义不同；
- `478 chmod`（同段，未单独计点）：`近似等价`——`_chmod` 只改只读位，**「只有本用户可读写」
  必须用 ACL**（`SetNamedSecurityInfoW` + 只授 `OWNER_RIGHTS`）。

**迁移方案**：
1. `SO_DOMAIN` → Windows 分支删掉这段校验，改为「`Subscribe` 只接受本进程 `accept` 出来的
   `client_fd`」（把校验前移到来源，而不是事后探测）；
2. `/tmp` → `uv_os_tmpdir` 同款两阶段 `GetTempPathW`，拼 `go2cpp-<pid>.sock`；
   `pid` 用 `GetCurrentProcessId()`（**不要**用 `_getpid`——它返回的是 CRT 的伪 pid，
   在 Windows 上与系统 pid **不同**）；
3. `AF_UNIX` → **两条路**：
   - **优先**：Win10 1803+ 用原生 `AF_UNIX`（代码几乎不用改，只改 `sockaddr_un` 的填充与
     `SO_RCVTIMEO` 类型，见 §1.6）；
   - **兜底**：Win7 用 **named pipe**（libuv 同款），协议层要包一层「连接 = `CreateNamedPipeW`
     + `ConnectNamedPipe`」，**不是** socket API——这是**架构改动**，不是替换；
4. `chmod` → Windows 分支用 ACL（`SetNamedSecurityInfoW`），或**显式降级**：
   在 `status` 命令里报 `"socket_acl": "unrestricted"`，让调用方知道权限没设上。

### 1.4 D3 轮询/接受/复制（556, 560, 684：3 点）

**原代码**

```cpp
 // :556 100ms 轮询 accept（单线程、无 epoll）
 const int ready = ::poll(&descriptor, 1, 100);
 if (ready <= 0) { continue; }
 // :560
 const int client = ::accept(m_listen_fd, nullptr, nullptr);
 // :684 每个订阅者 dup 一份 client_fd（引用计数式生命周期）
 const int subscription_fd = ::dup(client_fd);
```

**开源库等价实现**：
- **`poll`**：**libuv 1.53.0** `src/win/poll.c:514 uv_poll_start`（`WSAPoll` 封装，
  但 libuv **主循环仍走 IOCP**；`WSAPoll` 的 Win7 bug 见 **01 §0**）；
- **`accept`**：**libuv 1.53.0** `src/win/tcp.c:uv__tcp_accept`（`AcceptEx`，完成模型）
  / `src/win/pipe.c:uv__pipe_accept`（`ConnectNamedPipe`）；
- **`dup(socket)`**：**CPython 3.8.2** `Python/fileutils.c:1787 _Py_dup`（`DuplicateHandle`，
  **只对 `HANDLE` 有效**）；Winsock 的正解是 **`WSADuplicateSocket`**（要目标进程 id）
  或 `DuplicateHandle` + `WSASocket(FROM_PROTOCOL_INFO)`。

**等价性**：
- `556`：`近似等价`——`WSAPoll` 存在于 Vista+，但 **Win7 上会在连接失败时不报 `POLLOUT`**
  （**01 §0**）；本项目这里是「等 accept 就绪」，不涉及连接失败，风险较低；
- `560`：`近似等价`——`accept` 在 Windows 上**必须**先 `WSAStartup`，且返回的 `SOCKET`
  是 64 位（**02 §1**），不能塞进 `int`；本项目 `client` 是 `int`（:560）→ **会截断**；
- `684`：`不可能等价`——`_dup` **不能复制 socket**（socket 不是 CRT fd，`_dup` 会失败或
  复制出一个不能用的 fd）。`WSADuplicateSocket` 的语义是「跨进程共享同一个 socket」，
  **不是**「同进程多一个引用」；同进程要「多一个句柄」只能 `DuplicateHandle`
  （`WSASocket` 重建），且 **`closesocket` 只关一个句柄**，引用计数要自己做。

**迁移方案**：
1. `poll` → Windows 分支保留 `WSAPoll`（`WSAPOLLFD` 直接赋 `SOCKET`，**不要** `static_cast<int>`），
   但补一条「`ready<=0` 时也检查 `WSAGetLastError()`」；
2. `accept` → `SOCKET client = ::accept(...)`，**全链路用 `SOCKET` 而不是 `int`**；
   本项目 `net_types.hpp` 已提供 `socket_t`，照 `src/network/socket.cpp` 的写法改；
3. `dup` → 改成「订阅者共享一个 `std::shared_ptr<SocketHandle>`」的引用计数
   （本项目 `net_types.hpp` 有 `UniqueFd`；Windows 侧要一个 `SharedSocket`），
   **不要**试图用 `_dup` 复制 socket。

### 1.5 D4 `/proc` 自省（1445, 1465：2 点）★ 本模块重点问题

**原代码**（`debug_server.cpp:1442-1479` 的 `ProcessStats`）

```cpp
/// 读 /proc/self 的 RSS/VSZ/线程/fd；失败字段留空（不编造）。
Json ProcessStats() {
    Json out = Json::object();
    std::ifstream status("/proc/self/status");              // :1445
    std::string line;
    const auto take_kb = [&out](const std::string& text, const char* prefix,
                                const char* field) {
        if (text.rfind(prefix, 0) != 0) { return; }
        ...
            out[field] = std::stoull(rest);                 // VmRSS/VmSize/VmHWM/Threads
        ...
    };
    while (std::getline(status, line)) {
        take_kb(line, "VmRSS:",  "vm_rss_kb");
        take_kb(line, "VmSize:", "vm_size_kb");
        take_kb(line, "VmHWM:",  "vm_hwm_kb");
        take_kb(line, "Threads:", "threads");
    }
    std::size_t fd_count = 0;
    if (DIR* dir = ::opendir("/proc/self/fd")) {             // :1465
        while (::readdir(dir) != nullptr) { ++fd_count; }
        ::closedir(dir);
        fd_count = fd_count >= 2 ? fd_count - 2 : 0;
    }
    out["fd_count"] = fd_count;                             // :1473 ← 无条件写
    rlimit limit{};
    if (::getrlimit(RLIMIT_NOFILE, &limit) == 0) {          // :1475
        out["fd_limit"] = static_cast<std::uint64_t>(limit.rlim_cur);
    }
    return out;
}
```

**开源库等价实现**：
- **libuv 1.53.0** `src/win/util.c:486 uv_resident_set_memory` → `GetProcessMemoryInfo(...).WorkingSetSize`
  （**VmRSS 的等价**）；
- **libuv 1.53.0** `src/win/util.c:866 uv_getrusage` → `ru_maxrss = mem_counters.PeakWorkingSetSize / 1024`
  （**VmHWM 的等价，单位也是 KB**）；同函数用 `GetProcessTimes` 填 `ru_utime/ru_stime`；
- **CPython 3.8.2** `Modules/posixmodule.c` 没有 `/proc` 的 Windows 替代（`os.times` 走
  `GetProcessTimes`），`resource` 模块在 Windows 上**不存在**（`Modules/resource.c` 只在 POSIX 编）。

**等价性**：`不可能等价`——Windows **没有 `/proc`**。逐字段给等价物与结论：

| `/proc` 字段 | Windows 等价 | 等价性 |
|---|---|---|
| `VmRSS` | `GetProcessMemoryInfo().WorkingSetSize / 1024` | **近似**（WorkingSet 含共享页，RSS 也含；数值口径接近但不保证逐字节相同） |
| `VmSize` | `PROCESS_MEMORY_COUNTERS_EX.PagefileUsage / 1024` | **近似**（VmSize = 虚拟地址空间，PagefileUsage = 已提交，**不同概念**） |
| `VmHWM` | `PeakWorkingSetSize / 1024` | **近似**（libuv 就是这么做的） |
| `Threads` | `CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD)` 计数 / `NtQueryInformationProcess` | **近似**（要遍历快照，且**不是原子读**） |
| `fd_count` | `GetProcessHandleCount()`（**句柄总数**，不是 fd） | **接近但语义不同**：Windows 的 socket 是句柄、文件是句柄、event 也是句柄 |
| `fd_limit` | **无**（`_setmaxstdio` 只管 CRT fd，默认 512） | **不可能等价** |
| 整个 `/proc/self/status` | **无** | **不可能等价** |

> **口径（整文件 vs 单字段）**：这里判**不可能**的对象是**整个文件的全字段**（fd 号 → 目标路径/类型/权限、
> `fd_limit` 等，Windows 无等价枚举）；若只判**单字段**（句柄数），`GetProcessHandleCount` 可判**近似**
> （`os.md` §1.7 即按单字段口径判近似）。两处口径不同，不矛盾。

> **已决策（见 [`Q04`](../../platform_diff_P0_questions/Q04-proc-fd.md)）**：**自身**句柄明细用 `GetFinalPathNameByHandleW`（Vista+）+ 进程内注册表；**跨进程**枚举**声明不支持**（公开 API 确实没有）。
> 代码落地要求：`fd_count` 改名为 `handle_count`（或标 `unavailable`）并写清「句柄 ≠ fd」；`opendir("/proc/self/fd")` 的失败路径**不得无条件写 0**（`:1473` 的假数据必须修）；`fd_limit` 标 `unavailable`；**不允许静默降级**。

**这个代码点最严重的地方不是「读不到」，而是「读不到时输出 0」**：
1. `std::ifstream status("/proc/self/status")` **没有检查 `is_open()`**——文件不存在时
   `getline` 循环**一次都不执行**，`out` 里没有 4 个字段（这部分符合注释「留空」）；
2. `out["fd_count"] = fd_count;`（:1473）**无条件写入**——`opendir` 失败时 `fd_count` 保持 0，
   于是 JSON 里出现 `"fd_count": 0`。**这是假数据**：调用方看到「0 个 fd」，
   会以为进程没开任何文件，而不是「这项采集不可用」。**注释「失败字段留空（不编造）」
   在这一行被自己违反了**；
3. `getrlimit`（:1475）在 Windows 上**不存在**——这行会让整个文件**编译失败**
   （这也是它被整文件排除的原因之一，见 §1.2）。

**迁移方案**（三档必须分开做，不能一刀切）：

```cpp
Json ProcessStats() {
    Json out = Json::object();
#if defined(_WIN32)
    // step1: 内存三件 —— 全部来自 PROCESS_MEMORY_COUNTERS，失败就整块不写
    PROCESS_MEMORY_COUNTERS_EX mc{};
    if (::GetProcessMemoryInfo(::GetCurrentProcess(),
                               reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mc),
                               sizeof(mc))) {
        out["vm_rss_kb"]  = static_cast<std::uint64_t>(mc.WorkingSetSize / 1024);
        out["vm_size_kb"] = static_cast<std::uint64_t>(mc.PagefileUsage / 1024);
        out["vm_hwm_kb"]  = static_cast<std::uint64_t>(mc.PeakWorkingSetSize / 1024);
    } else {
        out["memory_unavailable"] = true;          // 显式告知，不写 0
    }
    // step2: 线程数 —— 快照计数（非原子，注释里写明）
    DWORD threads = 0;
    if (HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        snap != INVALID_HANDLE_VALUE) {
        THREADENTRY32 te{sizeof(te)};
        const DWORD pid = ::GetCurrentProcessId();
        for (BOOL ok = ::Thread32First(snap, &te); ok; ok = ::Thread32Next(snap, &te)) {
            if (te.th32OwnerProcessID == pid) { ++threads; }
        }
        ::CloseHandle(snap);
        out["threads"] = static_cast<std::uint64_t>(threads);
    }
    // step3: 句柄数 —— 语义是「句柄」不是「fd」，字段名要改
    DWORD handles = 0;
    if (::GetProcessHandleCount(::GetCurrentProcess(), &handles)) {
        out["handle_count"] = static_cast<std::uint64_t>(handles);
    }
    // step4: fd_limit 无等价 —— 不写该字段（不是写 0）
#else
    ... 原逻辑，但把 out["fd_count"] 改成「只有 opendir 成功才写」
#endif
    return out;
}
```

**验收**：
1. Windows 上 `ProcessStats()` 的 JSON **必须**含 `vm_rss_kb`/`vm_hwm_kb`/`handle_count`，
   且**不含** `fd_count`（字段名冲突会误导）；
2. 用 `GetProcessMemoryInfo` 的值与任务管理器「工作集」比对，误差 < 5%；
3. 在 `/proc` 不可用的 Linux 容器里（`--pid=host` 缺失）验证：**字段缺失而非 0**。

### 1.6 D5 `SO_RCVTIMEO`（579：1 点）

**原代码**

```cpp
 // :576-584 用 timeval 设收发超时
 timeval timeout{};
 timeout.tv_sec = 0;
 timeout.tv_usec = kRequestFirstByteTimeoutMs * 1000;
 (void)::setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
 timeout.tv_sec = 5;
 timeout.tv_usec = 0;
 (void)::setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
```

**开源库等价实现**：**CPython 3.8.2** `Modules/socketmodule.c:2828 sock_settimeout`（Windows 上
`SO_RCVTIMEO` 的参数是 **`DWORD` 毫秒**，不是 `struct timeval`）；
**libuv 1.53.0** 完全**不用** `SO_RCVTIMEO`（所有 I/O 走 `OVERLAPPED` + 超时由 IOCP 的
`GetQueuedCompletionStatus(timeout)` 控制）——**这是工业库的共同选择**。

**等价性**：`近似等价`，但**当前写法在 Windows 上一定错**：
1. **类型**：Linux 收 `struct timeval`（16 字节），Windows 收 `DWORD`（4 字节，毫秒）。
   传 `sizeof(timeval)` 进去，Winsock 会把 `tv_sec` 的前 4 字节当毫秒用 → 0 或 5000，
   **`tv_usec` 完全被忽略** → 「首个字节 100ms」变成「0ms 或 5s」；
2. **作用域**：Windows 上 `SO_RCVTIMEO` **只对阻塞 socket 有效**；非阻塞 socket 上被忽略
   （本项目 `client_fd` 来自 `accept`，默认是阻塞的，所以还能用）；
3. **语义**：Windows 的超时是**整次 `recv` 的**，Linux 也是——这点一致。

**迁移方案**：

```cpp
#if defined(_WIN32)
    DWORD timeout_ms = static_cast<DWORD>(kRequestFirstByteTimeoutMs);
    (void)::setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO,
                       reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
    timeout_ms = 5000;
    (void)::setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO,
                       reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
#else
    ... 原 timeval 逻辑
#endif
```

**或者更彻底**：改用「非阻塞 + `poll`/`WSAPoll` 的 deadline」，与 `kRequestTotalTimeoutMs`
共用一套计时（本项目 :592 已经有 `read_start_ns`/`last_data_ns` 的手工计时，
`SO_RCVTIMEO` 其实是**冗余**的第二套机制）。删掉 `SO_RCVTIMEO` 能同时消掉这个平台差异。

### 1.7 本文件合计

**合计**：22 点 = **等价 0 / 近似 7 / 不可能 4 / 不需迁移 11**。

- 不可能 4：`82`（`SO_DOMAIN`）、`684`（`dup(socket)`）、`1445`/`1465`（`/proc`）；
- 近似 7：`436`（`/tmp`）、`457`/`470`/`479`（`AF_UNIX`）、`556`（`poll`）、`560`（`accept`）、
  `579`（`SO_RCVTIMEO`）；
- 不需 11：10 个 Linux 头 + 整文件平台门。

---

## 2. `src/debug/diagnostic_agent.cpp`（16 点）

### 2.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **A1** 头与平台门 | 14, 83, 84, 85, 86, 87, 88, 89, 91 | 9 | `#if defined(_WIN32)` 空 TU + 7 个 POSIX 头 + `#if !defined(__linux__) #error` | 不需 ×9 |
| **A2** `/proc/self/exe` 与建链 | 224, 592, 604, 614 | 4 | `readlink` / `socket(AF_UNIX)` / `bind` / `listen` | 近似 ×4 |
| **A3** 轮询/接受/路径 | 787, 844, 941 | 3 | `poll` / `accept4` / `/tmp` 路径 | 近似 ×3 |
| **合计** | — | **16** | — | **0 / 7 / 0 / 9** |

### 2.2 A1 头与平台门（14, 83–89, 91：9 点）

**原代码**

```cpp
 #if defined(_WIN32)                                  // :14（空 TU，与 debug_server 同构）
 #else
 #include <fcntl.h>       // :83
 #include <poll.h>        // :84
 #include <sys/socket.h>  // :85
 #include <sys/stat.h>    // :86
 #include <sys/types.h>   // :87
 #include <sys/un.h>      // :88
 #include <unistd.h>      // :89

 #if !defined(__linux__)                              // :91
 #error "go2cpp::debug::DiagnosticAgent 的 Unix socket / build-id 实现只支持 Linux"
 #endif
```

**开源库等价实现**：**CPython 3.8.2** `Modules/posixmodule.c:3528 os_getcwd_impl` 的
`#ifdef MS_WINDOWS` 分段（同一 API 两套实现同文件）；**libuv 1.53.0**
`src/win/fs.c:444 fs__open`（Windows 侧实现落在另一个 TU）。

**等价性**：`不需迁移`。这 9 行的**质量比 `debug_server.cpp` 高**：
- `#error`（:91-92）是**显式失败**——不是 Linux 就**编译期报错**，而不是「静默给个空实现」。
  对比 `debug_server.cpp` 的 `inline constexpr bool kWin32Unsupported`（:19）——后者是
  「编过但不可用」，前者是「编不过」。**两者都正确，但 `#error` 更难被误用**；
- 7 个头都在 `#else` 内，Windows 构建看不见。

**迁移方案**：不改。建议把 `debug_server.cpp` 的空 TU 门也改成 `#error`
（或在头文件里 `static_assert(false)`），与 `diagnostic_agent.cpp` 保持一致——
**「不支持」要显式，不要留一个能链接但什么都不做的空壳**。

### 2.3 A2 `/proc/self/exe` 与建链（224, 592, 604, 614：4 点）

**原代码**

```cpp
 // :224 ReadSymlink：读 /proc/self/exe 拿本进程可执行文件路径
 const ssize_t length = ::readlink(path, buffer, sizeof(buffer) - 1);

 // :592/:604/:614 与 debug_server 同构的 AF_UNIX 建链
 const int listen_fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
 if (::bind(listen_fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) { ... }
 (void)::chmod(m_path.c_str(), static_cast<mode_t>(m_mode));
 if (::listen(listen_fd, 32) != 0) { ... }
```

**开源库等价实现**：
- **`readlink("/proc/self/exe")`**：**libuv 1.53.0** `src/win/util.c` 的 `uv_exepath`
  （`GetModuleFileNameW` 两阶段）；**CPython 3.8.2** `Python/getpathp.c` 的
  `GetModuleFileNameW` 用法（`PC/getpathp.c:251 join` 之前的 exe 定位段）；
- **`AF_UNIX` 建链**：同 §1.3（libuv `src/win/pipe.c` / Win10 原生 `AF_UNIX`）。

**等价性**：`近似等价`，四点差异：
1. `/proc/self/exe` 是**内核特殊文件**，`readlink` 返回的是**当前可执行文件的真实路径**
   （即使被 rename/删除，也带 ` (deleted)` 后缀）；`GetModuleFileNameW` 返回**加载时的路径**，
   文件被移动后**不更新**——这是语义差异，不是实现差异；
2. `readlink` 返回的字节数**不含终止符**，`GetModuleFileNameW` 的返回值**含/不含**要看
   `nSize` 是否够（不够时返回 `nSize`，需两阶段）；
3. `AF_UNIX` 的版本门槛同 §1.3（Win10 1803+）；
4. `chmod(m_mode)` 同 §1.3 的 ACL 问题。

**迁移方案**：
1. `ReadSymlink` → Windows 分支实现 `GetModuleFileNameW` 两阶段，**返回 UTF-8**（`WideCharToMultiByte`）；
   `build-id` 的读取（`/proc/self/exe` 的 ELF note）在 Windows 上要改读 **PE 的 `IMAGE_DIRECTORY_ENTRY_DEBUG`**
   （CodeView/PDB 的 GUID+Age 就是 build-id 的等价物）——**这是功能级改动**，不是 API 替换；
2. 建链三件同 §1.3。

> **已决策（见 [`Q05`](../../platform_diff_P0_questions/Q05-proc-maps.md)）**：build-id 用 **PE CodeView 的 PDB GUID+Age** 替代（`IMAGE_DIRECTORY_ENTRY_DEBUG` 的 `RSDS` 记录）；模块/文件映射用 `EnumProcessModulesEx`（Vista+）+ `GetMappedFileNameW`（XP+），**匿名区只标 `MEM_PRIVATE`**。
> 代码落地要求：发布流程必须「随包带 PDB」；`build_id` 字段在 Windows 填 **GUID**（不是空串/0），没带 PDB 的发布形态返回 `nullopt` 并显式标注；**不允许静默降级**。

### 2.4 A3 轮询/接受/路径（787, 844, 941：3 点）

**原代码**

```cpp
 // :787 poll 多路（监听 fd + 若干客户端 fd）
 const int ready = ::poll(descriptors.data(), static_cast<nfds_t>(descriptors.size()), timeout_ms);

 // :844 accept4：一次系统调用同时设 CLOEXEC + NONBLOCK
 const int client = ::accept4(listen_fd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);

 // :941 默认 socket 路径
 return "/tmp/go2cpp-" + std::to_string(static_cast<int>(::getpid())) + "-doctor.sock";
```

**开源库等价实现**：
- **`poll`**：**libuv 1.53.0** `src/win/poll.c:514 uv_poll_start`（`WSAPoll`）；
- **`accept4`**：**CPython 3.8.2** `Modules/posixmodule.c` 的 `os_accept`（Windows 上
  **没有** `accept4`，只能 `accept` + `ioctlsocket(FIONBIO)` + `SetHandleInformation`）；
  **libuv 1.53.0** `src/win/pipe.c` 的 `ConnectNamedPipe` 路径用
  `SetFileCompletionNotificationModes(FILE_SKIP_SET_EVENT_ON_HANDLE)` 做「不可继承」；
- **`/tmp` 路径**：同 §1.3（`GetTempPathW` 两阶段）。

**等价性**：
- `787`：`近似等价`（同 §1.4 的 `poll`）；
- `844`：`近似等价`，**有竞态**：`accept4` 的原子性（fork/exec 之间 fd 不会被继承）
  在 Windows 上**无法用三步复刻**——`accept` 返回的 `SOCKET` 在
  `SetHandleInformation(HANDLE_FLAG_INHERIT, 0)` 之前有一个窗口可被 `CreateProcess`
  继承（`bInheritHandles=TRUE` 时）。补偿：**所有** `CreateProcess` 都传
  `bInheritHandles=FALSE`，或给 `STARTUPINFOEX` 加 `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`
  白名单（Win7+ 支持）；
- `941`：`近似等价`（同 §1.3 的 `/tmp`）。

**迁移方案**：
1. `accept4` → `SOCKET c = ::accept(...)` + `u_long nb = 1; ::ioctlsocket(c, FIONBIO, &nb)` +
   `::SetHandleInformation(reinterpret_cast<HANDLE>(c), HANDLE_FLAG_INHERIT, 0)`；
   **必须**在 `CreateProcess` 侧配 `bInheritHandles=FALSE`，否则竞态仍在；
2. `/tmp` → `GetTempPathW`。

**顺带一个核实结论**：`debug_event_ring.cpp:33` 有 `#include <dlfcn.h>`，但该文件**全文没有
任何 `dlsym`/`dlopen` 调用**（`grep -n 'dlsym\|dlopen' src/debug/debug_event_ring.cpp` → **0 命中**）
——**那是冗余 include**，迁移时直接删，不构成阻塞（见 §3.2）。

> 说明：`diagnostic_agent.cpp` 的 `chmod`（:613）与 `debug_server.cpp` 的 `chmod`（:478）
> 同族，未单独计点（点数已分配给 7 个头 + 2 个门 + 7 个调用）。

### 2.5 本文件合计

**合计**：16 点 = **等价 0 / 近似 7 / 不可能 0 / 不需迁移 9**。

- 近似 7：`224`（`/proc/self/exe`）、`592/604/614`（`AF_UNIX` 建链）、`787`（`poll`）、
  `844`（`accept4`）、`941`（`/tmp` 路径）；
- 不需 9：7 个 POSIX 头（`83–89`）+ `#if defined(_WIN32)` 门（`14`）+ `#error` 门（`91`）。

---

## 3. `src/debug/debug_event_ring.cpp`（6 点）

### 3.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **E1** backtrace 族 | 32, 34, 1939, 2021, 2042, 2086 | 6 | `#if defined(__linux__)` ×5 + `<execinfo.h>` | 不需 ×5 / **不可能 ×1** |
| **合计** | — | **6** | — | **0 / 0 / 1 / 5** |

### 3.2 E1 backtrace 族（32, 34, 1939, 2021, 2042, 2086：6 点）

**原代码**

```cpp
 #if defined(__linux__)                              // :32
 #include <dlfcn.h>                                 // :33（冗余，全文无 dlsym/dlopen）
 #include <execinfo.h>                              // :34
 #endif

 // :1939 CaptureStackSampleImpl 的实现门
 #if defined(__linux__)
     const int frames = ::backtrace(buffer, static_cast<int>(kMaxStackFrames));  // :1945

 // :2021 / :2042 / :2086 三个功能门（采样 / 资源事件 / 符号解析）
 #if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP && defined(__linux__)
```

**开源库等价实现**：**boost 1.83**（`libs/stacktrace/`）——这是**同一功能的跨平台工业实现**：
- **POSIX 侧**：`libs/stacktrace/include/boost/stacktrace/detail/collect_unwind.ipp:76 ::backtrace`
  （`const_cast<void**>(out_frames)`，`:25` 引入 `<execinfo.h>`）；
- **Windows 侧**：`libs/stacktrace/include/boost/stacktrace/detail/collect_msvc.ipp:22 RtlCaptureStackBackTrace`
  （**`RtlCaptureStackBackTrace`，不是 `backtrace`**）；
- **符号化**：`libs/stacktrace/src/windbg.cpp` 把 `frame_msvc.ipp` 编进来，
  后者用 **`dbgeng.h`**（`IDebugSymbols`，:23 `#include "dbgeng.h"`）解符号——
  **与 glibc 的 `backtrace_symbols` 完全是两套**（产物格式、依赖、权限都不同）。

**等价性**：
- `34`（`<execinfo.h>`）：`不可能等价`。Windows **没有 `execinfo.h`**，也没有
  `backtrace_symbols` 的对应物；`RtlCaptureStackBackTrace` 只给**栈帧地址**，
  符号化要 `DbgHelp`（`SymFromAddr`）或 `DbgEng`（`IDebugSymbols`），
  且需要 PDB 文件（Linux 是 `addr2line` + `-g` 的 DWARF）；
- `32/1939/2021/2042/2086`：`不需迁移`。这 5 个 `#if defined(__linux__)` 门是**正确做法**：
  功能不支持就**不参与编译**，而不是编出半残的采样器。**但它们也意味着：
  Windows 上 `EventRing` 的栈采样功能整体不存在**（不是「降级」，是「没有」）。
  这是本项目「Linux 专属调测能力」的边界。

**迁移方案**（三档）：
1. **不迁移（推荐）**：Windows 上不做栈采样，`DebugConfig::Enabled(kStacks)` 恒 `false`，
   `CaptureStackSample` 返回 `kInvalidStackSampleId`。保持现状的门即可；
2. **要迁移**：编译期引入 **boost 1.83** `boost::stacktrace::stacktrace`（header-only + 可选
   `windbg` 后端），把 `::backtrace` 换成 `boost::stacktrace::safe_dump_to`；
   **代价**：MSVC 下要链 `Dbgeng.lib`/`ole32.lib`（`frame_msvc.ipp:26` 的
   `#pragma comment(lib, "Dbgeng.lib")`），且**必须有 PDB**，否则只有地址没有函数名；
3. **符号格式兼容**：本项目现有 `StackFrameInfo{address, symbol, file, line}` 的
   `symbol` 字段在 Windows 上是 `module!function+offset`，**与 Linux 的 `func (file:line)` 不同**——
   下游解析代码（`ResolveStackSample`）要按平台分支，不能假定同一个格式。

### 3.3 本文件合计

**合计**：6 点 = **等价 0 / 近似 0 / 不可能 1 / 不需迁移 5**。

- 不可能 1：`34`（`<execinfo.h>`，Windows 无对应头，符号化模型不同）；
- 不需 5：`32`、`1939`、`2021`、`2042`、`2086`（5 个 `#if defined(__linux__)` 门，正确做法）。

---

## 4. `src/debug/debug_dump.cpp`（6 点）

### 4.1 本文件代码点汇总表

| 组 | 行号 | 点数 | 内容 | 判定 |
|---|---|---|---|---|
| **F1** pid 与 rename | 24, 27, 35, 36, 38, 836 | 6 | `#if defined(_WIN32)` ×2 + `<process.h>`/`<unistd.h>` + `_getpid`/`getpid` + `std::rename` | 不需 ×5 / **近似 ×1** |
| **合计** | — | **6** | — | **0 / 1 / 0 / 5** |

### 4.2 F1 pid 与 rename（24, 27, 35, 36, 38, 836：6 点）

**原代码**

```cpp
 #if defined(_WIN32)                                // :24
 #include <process.h>  // _getpid：Windows CRT 没有 unistd.h
 #else
 #include <unistd.h>                               // :27
 #endif

 long CurrentPid() noexcept {
 #if defined(_WIN32)                                // :35
     return static_cast<long>(::_getpid());         // :36
 #else
     return static_cast<long>(::getpid());          // :38
 #endif
 }

 // :836 原子写：先写 temporary，再 rename 覆盖
 if (std::rename(temporary.c_str(), path.c_str()) != 0) {
     // 9p / 某些网络文件系统不支持 rename；退化为直接覆盖
     std::FILE* file = std::fopen(path.c_str(), "wb");
     ...
 }
```

**开源库等价实现**：
- **`_getpid`/`getpid`**：**CPython 3.8.2** `Modules/posixmodule.c` 的 `os_getpid_impl`
  （Windows 走 `GetCurrentProcessId`）；**libuv 1.53.0** `uv_os_getpid`
  （`GetCurrentProcessId`）——**两者都不用 `_getpid`**；
- **`std::rename`**：**curl 8.5.0** `lib/rename.c:41 Curl_rename`（Windows 分支
  `MoveFileEx(tchar_old, tchar_new, MOVEFILE_REPLACE_EXISTING)`，失败重试 1000ms）；
  **libuv 1.53.0** `src/win/fs.c:2340 fs__rename`（`MoveFileExW(..., MOVEFILE_REPLACE_EXISTING)`）；
  **CPython 3.8.2** `Modules/posixmodule.c:4210 internal_rename`（`MoveFileExW`，
  `is_replace` 决定是否带 `MOVEFILE_REPLACE_EXISTING`）；
  **SQLite 3.8.2** 反证：`src/os_win.c` 的 `winIoMethod` **没有 `xRename`**。

**等价性**：
- `24/27/35/36/38`：`不需迁移`。这是**全项目最规范的一处**：`<process.h>` + `_getpid` 在
  `_WIN32` 内、`<unistd.h>` + `getpid` 在 `#else` 内，**两个分支都正确，零补偿**。
  唯一可改进：`_getpid` 返回的是 **CRT 的进程 id**（`GetCurrentProcessId` 的缓存），
  在 Windows 上与系统 pid **数值相同**（CRT 就是调它），所以这里**没有坑**；
- `836`：`近似等价`，且**当前写法在 Windows 上功能退化**。三点：
  1. **C 标准的 `rename` 不覆盖已存在目标**（C89 起），MSVC 的实现遵守这一点：目标存在时
     返回 `-1`/`EEXIST`。Linux 的 `rename` 是 POSIX 语义，**覆盖**——
     **同一行代码两平台行为相反**；
  2. 本项目把「rename 失败」当作**异常路径**（注释说「9p/某些网络文件系统不支持」），
     于是走了 `fopen(path, "wb")` 的**非原子覆盖**。在 Windows 上这条**退化路径是主路径**：
     只要 `path` 已存在（正常情况：覆盖上一次的 dump），**每次都失去原子性**；
  3. 失去原子性的后果很具体：`debug_dump` 写的是**崩溃现场转储**，进程可能在
     `fopen("wb")` 截断之后、`fwrite` 完成之前再次崩溃 → **留下一个 0 字节或半截的 dump**，
     把上一份好的 dump 也毁了。这正是「先写临时文件再 rename」要避免的。

**迁移方案**：

```cpp
#if defined(_WIN32)
    // 与 curl 8.5.0 Curl_rename 同款：MoveFileExW + 短重试
    std::wstring wtemp = Utf8ToWide(temporary), wpath = Utf8ToWide(path);
    BOOL ok = FALSE;
    for (int i = 0; i < 100; ++i) {                   // 最多 1s，理由同 curl：文件被占用
        ok = ::MoveFileExW(wtemp.c_str(), wpath.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (ok) { break; }
        ::Sleep(1);
    }
    if (!ok) { /* 走原有的「如实报错」路径，不要静默覆盖 */ }
#else
    if (std::rename(temporary.c_str(), path.c_str()) != 0) { ... }
#endif
```

**验收**：Windows 上连续 dump 两次到同一路径，第二次必须**成功覆盖**且文件完整；
在 `path` 被另一个进程打开时，`MoveFileExW` 失败（`ERROR_ACCESS_DENIED`）→
必须**返回错误**而不是退化成 `fopen("wb")`（那会截断旧文件）。

### 4.3 本文件合计

**合计**：6 点 = **等价 0 / 近似 1 / 不可能 0 / 不需迁移 5**。

---

## 5. 模块总表

### 5.1 逐文件对账（点数 + 三档分解）

| # | 文件 | 点数 | 等价 | 近似 | 不可能 | 不需迁移 | 行号清单出处 |
|---|---|---:|---:|---:|---:|---:|---|
| 1 | `src/debug/debug_server.cpp` | 22 | 0 | 7 | 4 | 11 | §1.1 表 |
| 2 | `src/debug/diagnostic_agent.cpp` | 16 | 0 | 7 | 0 | 9 | §2.1 表 |
| 3 | `src/debug/debug_event_ring.cpp` | 6 | 0 | 0 | 1 | 5 | §3.1 表 |
| 4 | `src/debug/debug_dump.cpp` | 6 | 0 | 1 | 0 | 5 | §4.1 表 |
| **合计** | — | **50** | **0** | **15** | **5** | **30** | — |

**逐列求和校验**：0+15+5+30 = **50**；逐文件求和 = 22+16+6+6 = 50。

### 5.2 三档分布（合计 50）

| 判定 | 点数 | 占比 | 主要构成 |
|---|---:|---:|---|
| **等价** | **0** | 0% | — |
| **近似等价** | **15** | 30% | `AF_UNIX` 建链 6（`457/470/479` + `592/604/614`）、`poll` 2（`556`、`787`）、`accept`/`accept4` 2（`560`、`844`）、`SO_RCVTIMEO` 1（`579`）、`/tmp` 路径 2（`436`、`941`）、`/proc/self/exe` 1（`224`）、`rename` 1（`836`） |
| **不可能等价** | **5** | 10% | `SO_DOMAIN`（`82`）、`dup(socket)`（`684`）、`/proc/self/status`（`1445`）、`/proc/self/fd`（`1465`）、`<execinfo.h>`（`34`） |
| **不需迁移** | **30** | 60% | 18 个 POSIX 头（`debug_server` 10 + `diagnostic_agent` 7 + `debug_dump` 1）+ 10 个平台分支/门（2 个整文件门、1 个 `#error`、`debug_event_ring` 5 个门、`debug_dump` 2 个分支）+ 2 个已条件化的 `_getpid`/`getpid` |
| **合计** | **50** | 100% | — |

**怎么读这张表**：
- **5 个「不可能等价」点全部集中在「Linux 内核接口」**：`/proc`（2）、`SO_DOMAIN`（1）、
  `dup(socket)`（1）、`execinfo`（1）。它们的共同点是**不是「API 不同」而是「模型缺失」**；
- **15 个「近似」点里有 8 个是 `AF_UNIX`/`poll`/`accept` 的同一族**——如果按
  「Win10 1803+ 原生 AF_UNIX」这条路线走，这 8 个点可以**一次改完**；
- **30 个「不需迁移」不是「已支持」**：其中 2 个整文件门（`debug_server.cpp:14`、
  `diagnostic_agent.cpp:14`）意味着 **Windows 上整个模块不可用**。这是设计选择，
  但必须让调用方**编译期**知道（见 §1.2 的迁移方案）。

### 5.3 引用最多的开源库

| 排名 | 项目 | 版本 | 主要被引点 |
|---|---|---|---|
| 1 | **libuv** | **1.53.0** | `src/win/pipe.c`（AF_UNIX 替代）、`src/win/poll.c:514 uv_poll_start`、`src/win/util.c:486 uv_resident_set_memory`、`:866 uv_getrusage`、`:1008 uv_os_tmpdir`、`src/win/fs.c:2340 fs__rename`、`:2561 fs__chmod`、`src/win/tcp.c:uv__tcp_accept` |
| 2 | **CPython** | **3.8.2** | `Modules/posixmodule.c:4210 internal_rename`、`Modules/posixmodule.c:8512 os_close_impl`、`Python/fileutils.c:1787 _Py_dup`、`Modules/socketmodule.c:1072 setipaddr`、`Modules/resource.c`（Windows 不存在） |
| 3 | **boost** | **1.83** | `libs/stacktrace/include/boost/stacktrace/detail/collect_unwind.ipp:76`（`::backtrace`）↔ `collect_msvc.ipp:22`（`RtlCaptureStackBackTrace`）、`frame_msvc.ipp`（`dbgeng.h`） |
| 4 | **curl** | **8.5.0** | `lib/rename.c:41 Curl_rename`（`MoveFileEx` + 1000ms 重试） |
| 5 | **SQLite** | **3.8.2** | 反证：`winIoMethod` 无 `xRename`（Windows VFS 不支持 rename） |

### 5.4 仍需改写的点（按优先级）

| 优先级 | 点 | 现状 | 动作 | 验收 |
|---|---|---|---|---|
| **P0** | `debug_server.cpp:1473` | `/proc` 读失败时 `fd_count` **无条件写 0**（假数据） | 只在 `opendir` 成功时写；Windows 用 `GetProcessHandleCount` 并改字段名 | JSON 里字段缺失而非 0；§1.5 三条验收 |
| **P0** | `debug_server.cpp:579` | `SO_RCVTIMEO` 传 `timeval`，Windows 要 `DWORD` 毫秒 | 平台分支（§1.6）；或删掉改用 deadline | Windows 上「首字节 100ms」实测生效 |
| **P0** | `debug_dump.cpp:836` | `std::rename` 在 Windows 上**不覆盖** → 每次走非原子退化 | `MoveFileExW(REPLACE_EXISTING)` + 重试（curl 同款） | 连续两次 dump 到同一路径，第二次原子成功 |
| **P1** | `debug_server.cpp:684` | `dup(socket)` 在 Windows 上不可用 | 改 `shared_ptr` 引用计数；跨进程才用 `WSADuplicateSocket` | 10 个订阅者并发订阅/退订无泄漏（`GetProcessHandleCount` 稳定） |
| **P1** | `debug_server.cpp:560` | `accept` 结果存 `int`（`SOCKET` 是 64 位） | 全链路 `socket_t` | 32/64 位构建都无截断告警 |
| **P1** | `diagnostic_agent.cpp:844` | `accept4` 三步模拟有继承竞态 | `SetHandleInformation` + `CreateProcess(bInheritHandles=FALSE)` | 子进程不继承 socket（`handle.exe` 验证） |
| **P2** | `debug_server.cpp:436`、`diagnostic_agent.cpp:941` | `/tmp` 硬编码 | `GetTempPathW` 两阶段（`uv_os_tmpdir` 同款） | 路径存在且可写；多用户下不冲突 |
| **P2** | `debug_event_ring.cpp:34` | `execinfo.h` 不可迁移 | 保持门（推荐）或换 boost 1.83 stacktrace | 二选一，**不要**留半残实现 |

### 5.5 核实结论（2026-11-10 逐项复核）

- ✅ **已核实（2026-11-10）**：`debug_server.cpp` 在 Windows 上「整文件不编译」的实际构建行为 → `cmake/Go2CppModules.cmake:461` 确为 `if (NOT WIN32)`（原文引用正确）；`debug_server.cpp:5-6` 注释自述同一事实。另加实测：MinGW 13 交叉 `-fsyntax-only src/debug/debug_server.cpp` **零错误**，说明 `#if defined(_WIN32)` 空实现分支语法正常（原文担心的「obj 是否存在」需 CMake 实跑，本环境无 MSVC 生成器）。
- ⚠️ **不可验证（无 Windows 运行时）**：`SO_RCVTIMEO` 传 `timeval` 时 Winsock 的实际行为 → 需 Win10 上 `recv` 观察 0ms/100ms；文档语义（`optval` 应为 `DWORD`）可查 MSDN，行为不可静态推断。
- ⚠️ **不可验证（无 Windows 运行时）**：`WSADuplicateSocket` 在同进程内的可用性 → 需真机 `WSASocket(FROM_PROTOCOL_INFO)` 读写同一 UDP socket。
- ⚠️ **不可验证（无 Win7）**：Win7 上是否真的没有 `AF_UNIX` → 只能确认 MinGW 13 头有 `afunix.h`（编译期有符号），Win7 运行时 `WSAEAFNOSUPPORT` 无法本环境复现。
- ⚠️ **不可验证（无 Windows 计数对比）**：`GetProcessHandleCount` 与 `/proc/self/fd` 的数值关系 → 已在 `tests/rd_net/test_socket.cpp:12-16` 确认项目自述「Windows 用 `GetProcessHandleCount`，口径含非 socket 句柄，比 Linux fd 宽」；差值分布需真机。
- ✅ **已核实（2026-11-10）**：`debug_dump.cpp:836` 的退化路径 → 该行为 `if (std::rename(temporary.c_str(), path.c_str()) != 0) {`，退化分支确实存在；MinGW 13 交叉 `-fsyntax-only src/debug/debug_dump.cpp` 未列入本轮（本轮测了 `debug_event_ring.cpp`，零错误）。原文「目标存在必失败」是 C 标准语义，**触发率**仍需 MSVC 实跑，属残余未测项。

### 5.6 与 `02-socket.md` / `09-diagnostics.md` / `01-io-model.md` 的分工（避免重复）

| 问题 | 去哪看 |
|---|---|
| `SOCKET` 是 64 位、`int fd` 截断 | **02 §1** |
| `SO_REUSEADDR` 语义相反、`SO_REUSEPORT` 不存在 | **02 §4.1 / §4.2** |
| `errno` vs `WSAGetLastError` 的 23 条映射 | **02 §5.1** |
| `/proc` 各文件的 Windows 替代能力表 | **09 §1–§8** |
| `WSAPoll` 的 Win7 bug、「四家都不用」 | **01 §0 / 02 §7.1** |
| IOCP 的四条铁律 | **01 §6.3** |
| **某个 `文件:行` 对应哪个库函数、怎么改** | **本文档** |

### 5.7 验收自检

| 验收项 | 结果 |
|---|---|
| 50 点全部出现（行号清单可逐行数） | ✅ 10 组，表内列全 50 个行号；19+10+21 = 50 |
| 每个点有「项目名 + 版本 + `文件:函数`」 | ✅ 组级四件覆盖组内全部行号；5 个库全部带版本（§0.3） |
| 每文件一个合计行（点数 + 三档） | ✅ §1.7 / §2.5 / §3.3 / §4.3 |
| 模块总表 + 三档分布 | ✅ §5.1 / §5.2（0+15+5+30 = 50） |
| 「不需迁移」给理由 | ✅ 19 个头/门、10 个分支，逐条在 §1.2/§2.2/§3.2/§4.2 说明 |
| 重点问题（`/proc` 假数据）有精确定位与修法 | ✅ `debug_server.cpp:1445/1465/1473` → §1.5（含完整骨架 + 3 条验收） |
| 核实清单如实列出 | ✅ §5.5（6 项） |
