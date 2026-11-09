# tests-os · 测试代码级迁移分析（13 文件 / 185 点）

> **本文档层级**：`tests/os/**` 的**测试代码点** → 开源库 `文件:函数` → 四档判定 → 迁移 / 替代测试方案。
> **被测对象**的迁移分析在 [`os.md`](os.md)（`src/os` 22 文件 / 269 点），本文**不重复**语义论证，只引用其小节。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）；本项目真树：`/UserData/CodexWorkSpace/Go2cpp`
> （`\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **计数依据**：`INVENTORY.md` §`tests/os`（13 文件 / 185 点），逐文件对账见 §0.1 与 §4.1。

---

## 0. 口径与覆盖对账

### 0.1 185 点 → 章节映射

| 文件 | INVENTORY 点数 | 本文分组 | 结算（等价/近似/SKIP/不需） |
|---|---:|---|---|
| `monitor/test_kernel_monitor.cpp` | 64 | §1.1 | 0 / 0 / 64 / 0 |
| `monitor/test_tcp_io_monitor.cpp` | 48 | §1.2 | 0 / 0 / 47 / 1 |
| `test_os_hook_conflict.cpp` | 19 | §2.1 | 0 / 0 / 19 / 0 |
| `test_os_file.cpp` | 17 | §2.2 | 0 / 0 / 17 / 0 |
| `monitor/test_monitor_ebpf.cpp` | 10 | §1.3 | 0 / 0 / 10 / 0 |
| `monitor/test_monitor_ebpf_nonroot.cpp` | 9 | §1.4 | 0 / 0 / 9 / 0 |
| `monitor/test_monitor_e2e.cpp` | 7 | §3.1 | 7 / 0 / 0 / 0 |
| `test_os_dir.cpp` | 4 | §2.3 | 0 / 0 / 4 / 0 |
| `monitor/test_monitor_interfaces.cpp` | 2 | §3.2 | 0 / 2 / 0 / 0 |
| `monitor/test_monitor_collectors.cpp` | 2 | §1.5 | 0 / 0 / 2 / 0 |
| `bench_vectored.cpp` | 1 | §3.3 | 0 / 1 / 0 / 0 |
| `monitor/test_monitor_stress.cpp` | 1 | §1.6 | 0 / 0 / 1 / 0 |
| `monitor/test_monitor_overhead.cpp` | 1 | §1.7 | 0 / 0 / 1 / 0 |
| **合计** | **185** | 3 节 | **7 / 3 / 174 / 1** |

> 每节正文都带「行号清单」，**行号个数 = 该段点数**；逐文件「合计」行可与上表对账。不存在「抽样代表」。

### 0.2 四档判定（**测试代码专用**，与产品代码口径不同）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 测试**跨平台、无需改一行**：只 include `go2cpp/*` + C++ 标准库，且它测的 API 已有 Windows 等价落地 | `test_monitor_e2e.cpp`（`Snapshot.futex` 只是数据字段名，不是系统调用） |
| **近似等价** | 测试要**小改**：换头、错误码映射、`unlink`→`DeleteFileW`、`writev`→`WriteFileGather`、时序断言放宽 | `test_monitor_interfaces.cpp`、`bench_vectored.cpp` |
| **测试不迁移（SKIP）** | 测试**测的是 Linux 专属能力**（eBPF/tracepoint、`/proc` 采集器、`epoll/eventfd/signalfd/timerfd`、`pread/pwrite` 的 POSIX 语义） | 本模块 10 个文件、174 点 |
| **不需迁移** | 该行是**条件编译指令/注释引用**，本身不含待迁移逻辑 | `test_tcp_io_monitor.cpp:42` 的 `#if defined(__x86_64__) \|\| defined(__i386__)` |

> **红线**：凡「测 Linux 专属能力」的，一律进 `SKIP` 并给四要素（能力 / 为什么 Windows 没有 / SKIP 条件 / 替代测试），**不得写「不需迁移」掩盖**（`README.md` §7）。
> **「已实现 SKIP」不单列一档**：`test_os_dir.cpp` / `test_os_file.cpp` 的 Windows 分支（`#if defined(_WIN32)` 打印 `[SKIP]` 并 `return 0`）已在 R3c（`2425e2d`）落地；
> 本文仍按 `SKIP` 计，因为**判定结论**不因是否已实现而改变，落地状态写在「迁移方案」里。

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根 | 本文引用的关键位置 |
|---|---|---|---|
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` | `src/win/tcp.c:769 uv__tcp_read_start`/`:1007 uv__tcp_try_write`/`:1595 uv__tcp_bind`/`:1627 uv_socketpair`；`src/win/udp.c:310 uv__udp_recv_start`/`:1088 uv__udp_send`/`:183 uv_udp_using_recvmmsg`；`src/win/fs.c:186 fs__readlink_handle`/`:1283 fs__unlink`/`:1288 fs__mkdir`/`:1773 fs__stat_path`；`src/win/util.c:97 uv_exepath`/`:486 uv_resident_set_memory`/`:866 uv_getrusage`/`:926 uv_getrusage_thread`；`src/win/process.c:899 uv_spawn`（`:1132 CreateProcessW`）；`src/win/thread.c:178 uv_thread_setaffinity` |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` | `Modules/posixmodule.c:2612 os_stat_impl`/`:2635 os_lstat_impl`/`:2914 os_chmod_impl`/`:3528 os_getcwd_impl`/`:4076 os_mkdir_impl`/`:4495 os_unlink_impl`/`:4842 os_utime_impl`/`:6855 os_getpid_impl`/`:7904 os_readlink_impl`/`:8099 os_symlink_impl`/`:8955 os_pread_impl`/`:9538 os_pwrite_impl`/`:9919 os_truncate_impl`/`:13349 os_scandir_impl`/`:12174 os_urandom_impl` |
| **curl** | **8.5.0** | `/tmp/refsrc/curl-8.5.0/` | `lib/multi.c:1136 multi_wait`/`:1424 curl_multi_wait`/`:1434 curl_multi_poll`/`:1296 Curl_poll`；`lib/select.c:272 Curl_poll`（Windows 走 `WSAPoll`） |
| **SQLite** | **3.8.2** | `/tmp/refsrc/sqlite3-3.8.2/` | `src/os_win.c:681 GetSystemInfo`（`dwPageSize`/`dwAllocationGranularity`）、`:3794` 映射对齐 |

> 上述 `文件:行` 均已在源码树里 `grep`/`read` 复核；行号为该版本真实行号。

### 0.4 行号口径（怎么复核）

1. **点数严格取 `INVENTORY.md` 的分类计数**（按文件 185 对账）；每段「行号清单」是**该文件内真实存在**的平台相关行，
   行号个数 = 该段点数，可逐行 `sed -n '<行号>p' <文件>` 核对。
2. 扫描器口径**含文档注释里的 API 引用**：如 `test_monitor_e2e.cpp` 的 7 点全部命中 `Snapshot.futex` 字段名
   （`futex` 关键词），不是系统调用；这类行标为 `等价`（字段名与平台无关，测试意图跨平台）。
3. **平台分支按「块起点」计**：`#if ...` 起点算 1 点，其 `#else/#endif` 不单独计。
4. 一个测试文件里**同族多行合并成一段四件**，但**行号一个不少**列在段首。

---

## 1. monitor eBPF / tracepoint 族（135 点）


> **已决策（见 `Q09`）**：eBPF/tracepoint 族**不构建、不测**——`available()==false` + `reason` 是契约，用「恒定不支持」断言，不用 `geteuid()` 做运行期探测。
> 本族是 `tests/os` 的 SKIP 主体：eBPF、tracepoint、`/proc` 采集器都是 Linux 内核能力，Windows 没有同一件事可测。
> **替代方向统一为 ETW**（`StartTraceW` + `EnableTraceEx2` + `Microsoft-Windows-Kernel-*` provider），
> 但 ETW **不提供**「用户态地址级 futex 等待直方图」，故替代测试只能覆盖**计数/区间**，不能覆盖**内核等待点字符串**。

### 1.1 `monitor/test_kernel_monitor.cpp`（64 点 = SKIP 64）

**行号清单（64）**：
`20,21,22,23,24,25`（POSIX 头 6：`fcntl.h`、`linux/futex.h`、`sys/prctl.h`、`sys/resource.h`、`sys/syscall.h`、`unistd.h`）；
`41,241,245,253,256,265,266,267,273,320,380,390,392,393,409,416,426,448,479,480,518,519,526,539,553,573,617,620,629,706,707,708,709,710,728,731,736,739,744,803,804,805,806,807,808,809,810,811,817,832,833,834,835,836,837,838,839,840`（futex/syscall 58）。

**测试什么**：三个 eBPF tracepoint 监控器的验收——
1. `SyscallMonitor`：真实负载后 `total>0`、top 非空、延迟直方图非零、`p50<=p99`；
2. `SchedMonitor`：`switches>0`、runqueue wait 样本非零、`p99>=p50`；
3. `FutexMonitor`：`FUTEX_WAIT/FUTEX_WAKE` 计数非零、wait/wake 比合理、按 `sys_exit` 返回值拆分 `EAGAIN/超时/错误`；
4. 幂等 `Stop`、并发 `UpdateOnce/Stop`、内核 BPF `run_time_ns` 占比 <5%、Snapshot JSON 往返。

**开源库对照**：
- **libuv 1.53.0** `src/win/` 全文**无** eBPF/tracepoint 等价物（`grep -rn "bpf\|tracepoint" src/win/` 零命中）；
  libuv 的观测能力止于 `src/win/util.c:486 uv_resident_set_memory`（`GetProcessMemoryInfo`）与 `:866 uv_getrusage`（`GetProcessTimes`）。
- **CPython 3.8.2** `Modules/posixmodule.c` 的 `os.sysconf`/`prctl` 只有 POSIX 实现；Windows 分支没有对应项。
- 唯一同构路线是 **ETW**（`StartTraceW`/`EnableTraceEx2`），但它是**内核 provider 事件流**，不暴露「futex 等待地址 + 等待时长」。

**判定**：`测试不迁移（SKIP）`（64 点）。

**四要素**：
1. **测什么能力**：eBPF tracepoint（`sys_enter/sys_exit`、`sched_switch`、`futex_wait/wake`）的内核侧采样，
   以及 `linux/futex.h` 的 `FUTEX_WAIT/FUTEX_WAKE` 语义、`prctl(PR_SET_NAME)` 线程命名。
2. **为什么 Windows 没有**：Windows 内核不提供 BPF 虚拟机与 tracepoint；观测面是 ETW/ETW-TI，事件模型（provider + opcode）
   与 tracepoint 的「函数参数 + 返回值」不同；且没有 `futex` 这个内核对象（`WaitOnAddress` 是用户态 API，
   内核侧是 `KEYED_EVENT`，不暴露等待地址）。
3. **SKIP 条件**：`#if defined(__linux__)`（文件顶部 6 个 linux 头已是硬门）；Windows 下整文件编译为
   `printf("[SKIP] test_kernel_monitor: eBPF tracepoint 仅 Linux 可测\n"); return 0;`。

> **已决策（见 `Q09`）**：`TcpMonitor` 的 eBPF 采集在 Windows 上走「无 eBPF」降级分支（空 TU + 错误串），测试只断言降级契约，不模拟内核探针。
   **不用** `geteuid()` 运行期探测——没有 eBPF 能力是**恒定**的，不是权限问题。
4. **替代测试建议**（Windows 侧新建 `test_kernel_monitor_win.cpp`）：
   - syscall 计数：ETW `Microsoft-Windows-Kernel-Process` + `Microsoft-Windows-Kernel-Audit-API-Calls`
     （`StartTraceW`/`EnableTraceEx2`，`EVENT_RECORD` 里按 `EventDescriptor.Id` 聚合）；
   - sched：`GetThreadTimes`（`KernelTime`/`UserTime`）+ `QueryThreadCycleTime` 采样，断言「>0 且 p99>=p50」，
     **不要求** runqueue wait 直方图；
   - futex：在 go2cpp 的 `FutexWaitWord`/`FutexWakeOne`（`include/go2cpp/platform/futex.hpp:275/386`）里加**计数器插桩**，
     断言 wait/wake 计数与比值——测的是**同一契约**（有等待、有唤醒、比例合理），机制不同；
   - 保留「`available()==false` 时 `reason` 非空 + `UpdateOnce==kUnsupported`」的降级契约（该契约跨平台，可原样迁）。

**合计**：64 点 = 等价 0 / 近似 0 / SKIP **64** / 不需 0。

### 1.2 `monitor/test_tcp_io_monitor.cpp`（48 点 = 不需 1 / SKIP 47）

**行号清单（48）**：
`25,28,29,30,31,32,33,34,35,36,37,38,39,40`（POSIX 头 14：`arpa/inet.h`、`netinet/in.h`、`poll.h`、`sched.h`、`sys/epoll.h`、`sys/resource.h`、`sys/socket.h`、`sys/uio.h`、`unistd.h` 等）；
`:42`（平台分支 1：`#if defined(__x86_64__) || defined(__i386__)` + `x86intrin.h` / `GO2CPP_TEST_HAS_RDTSC`）；
`241,251,252,282,284,304,317,334,389,390,1073,1088,1106,1172`（epoll 14）；
`243,316,343,1804`（futex/syscall 4：`SYS_gettid`/`SYS_futex` 探针）；
`475,480,482,483,485,487,492,507,514,531,540,542,544`（socket 13：回环 TCP 打桩）；
`1080,1274`（`/proc` 2：`/proc/self/...` 采样）。

**测试什么**：`TcpMonitor`（eBPF 采集 TCP 重传/连接事件）+ `FileIoMonitor`（`preadv`/`pwritev` 的 eBPF 采集）
的验收：重传计数、连接建立/关闭、文件读写字节、`preadv` 路径、RDTSC 计时、非 root 降级契约。

**开源库对照**：
- **libuv 1.53.0** `src/win/tcp.c:769 uv__tcp_read_start`/`:1007 uv__tcp_try_write`——只做**用户态收发**，
  不提供「内核重传计数」；Windows 的重传统计要用 `GetPerTcpConnectionEStats`（`TCP_ESTATS_DATA_RW_v0`，`iphlpapi`）。
- **libuv 1.53.0** `src/win/fs.c` 的 `fs__read`/`fs__write` 只有文件读写，不暴露 `preadv` 的 eBPF 观测。
- **curl 8.5.0** `lib/select.c:272 Curl_poll`（Windows `WSAPoll`）是 `poll` 的等价物，但 epoll 的**边沿触发/oneshot**
  语义在 `WSAPoll` 上不存在（`WSAPoll` 是水平触发、无 oneshot）。
- `:42` 的 RDTSC 分支：MSVC 有 `__rdtsc()`（`<intrin.h>`），**不是 Linux 专属**。

**判定**：`:42` `不需迁移`（1 点，编译器/架构分支，MSVC 原样支持）；其余 47 点 `测试不迁移（SKIP）`。

**四要素**（47 点）：
1. **测什么能力**：eBPF 采集 TCP 重传/连接事件 + `FileIoMonitor` 的 `preadv/pwritev` 事件 + `epoll` 的
   `EPOLLET/EPOLLONESHOT` 事件驱动 + `/proc` 采样。
2. **为什么 Windows 没有**：无 eBPF；无 `epoll`（IOCP 是完成模型，`WSAPoll` 无 ET/oneshot）；无 `preadv/pwritev`
   （`ReadFileScatter`/`WriteFileGather` 要求页对齐且语义不同）；重传只能靠 `GetPerTcpConnectionEStats` 近似。
3. **SKIP 条件**：`#if defined(__linux__)` 包住 `TestTcpLive/TestFileIoLive/RunFileIoWorkload/ReadFileWithPreadv/ReadTsc`
   等用例（文件顶部 14 个 POSIX 头已是硬门）；Windows 下保留 `CheckUnsupported`（降级契约）并打印
   `[SKIP] eBPF/epoll/preadv 仅 Linux 可测`。
4. **替代测试建议**：
   - 重传/连接事件：`GetPerTcpConnectionEStats`（`TCP_ESTATS_DATA_RW_v0.DataBytesOut/RetransSegs`）+ ETW
     `Microsoft-Windows-Kernel-Network`（`EventID 12/13` 连接建立/关闭）；
   - FileIo：在 go2cpp `os::File::Read/Write` 外层加**计数器**（不需要 eBPF），断言「字节数守恒 + 调用次数」；
   - 事件驱动：IOCP（`CreateIoCompletionPort` + `GetQueuedCompletionStatus`），断言「事件到达顺序/次数」，
     **不要求** ET/oneshot 语义；
   - `:42` 的 RDTSC 分支原样保留（`#if defined(_M_X64) || defined(_M_IX86)` + `<intrin.h>`）。

**合计**：48 点 = 等价 0 / 近似 0 / SKIP **47** / 不需 **1**。

### 1.3 `monitor/test_monitor_ebpf.cpp`（10 点 = SKIP 10）

**行号清单（10）**：`14,15,16,17,18,19,20`（POSIX 头 7：`arpa/inet.h`、`dirent.h`、`linux/if_ether.h`、`linux/if_packet.h`、`linux/bpf.h` 等）；
`:93`（`/proc` 1）；`230,234`（socket 2：`AF_PACKET` 原始帧发送）。

**测试什么**：eBPF 网络统计（XDP/tc 挂载、`bpf()` 系统调用、`AF_PACKET` 原始帧注入、hotplug 接口、并发扫描/采集）。

**开源库对照**：
- **libuv 1.53.0** `src/win/udp.c:183 uv_udp_using_recvmmsg` 在 Windows 恒返回 0（明确「不支持批量」）；
  `src/win/` 无 `AF_PACKET`、无 `bpf()`、无 tc/XDP。
- Windows 的包级统计是 `GetIpStatisticsEx`/`GetTcpStatisticsEx`/`GetIfTable2`（`iphlpapi`），**不是** eBPF map。

**判定**：`测试不迁移（SKIP）`（10 点）。
**四要素**：
1. **测什么能力**：eBPF 程序挂载到 XDP/tc、`bpf()` 系统调用、`AF_PACKET` 原始帧、`/sys/class/net` 接口热插拔。
2. **为什么 Windows 没有**：无 eBPF/tc/XDP；无 `AF_PACKET`（`SOCK_RAW` 需管理员且语义不同）；无 `/sys`。
3. **SKIP 条件**：`#if defined(__linux__)`（文件顶部 7 个 linux 头已是硬门）；Windows 下打印
   `[SKIP] eBPF/tc/XDP 仅 Linux 可测`，保留 `CheckUnsupported` 降级契约。

> **已决策（见 `Q09`）**：XDP/tc/`AF_PACKET` 全部不迁移；包级统计改 `GetIpStatisticsEx`/`GetTcpStatisticsEx`，与 eBPF map 不是同一件事。
4. **替代测试建议**：`GetIpStatisticsEx`/`GetTcpStatisticsEx` 断言「收发包/字节数 >0」；接口枚举用
   `GetAdaptersAddresses`（`iphlpapi`）；原始帧用 `SOCK_RAW` + `SIO_RCVALL`（需管理员），**只测单播计数**。

**合计**：10 点 = 等价 0 / 近似 0 / SKIP **10** / 不需 0。

### 1.4 `monitor/test_monitor_ebpf_nonroot.cpp`（9 点 = SKIP 9）

**行号清单（9）**：`:15`（POSIX 头 1：`unistd.h`，用于 `geteuid()`）；`24,107,113,124,126,137,138,153`（futex/syscall 8：
`futex_monitor.hpp` 引用与 `FutexMonitor` 实例化/降级断言）。

**测试什么**：**非 root 前置条件**下 eBPF 监控器的完整降级面——`available()==false`、`reason` 含权限原因、
`UpdateOnce==kUnsupported`、`Snapshot` 各字段 `active=false`；root 下返回 77 让 ctest 记 SKIP。

**开源库对照**：**libuv 1.53.0** `src/win/` 无 root/权限降级概念（Windows 用 UAC/令牌完整性级别，不是 euid）；
无 eBPF 可降级。

**判定**：`测试不迁移（SKIP）`（9 点）。
**四要素**：
1. **测什么能力**：以 `geteuid()!=0` 为前置的 eBPF 权限降级契约（Linux capabilities/euid 模型）。
2. **为什么 Windows 没有**：无 euid/root；无 eBPF；权限模型是令牌 + 管理员组，降级表现是 `ERROR_ACCESS_DENIED`，
   不是 `kUnsupported` 的固定 reason 串。
3. **SKIP 条件**：`#if defined(__linux__)`；Windows 下打印 `[SKIP] euid/eBPF 降级契约仅 Linux`。
4. **替代测试建议**：Windows 建 `test_monitor_etw_nonadmin.cpp`——以**非管理员令牌**启动 ETW 会话
   （`StartTraceW` 返回 `ERROR_ACCESS_DENIED`），断言监控器返回 `kUnsupported` + `reason` 非空；
   这是**同一契约**（无权限→优雅降级），机制从 euid 换成令牌。

**合计**：9 点 = 等价 0 / 近似 0 / SKIP **9** / 不需 0。

### 1.5 `monitor/test_monitor_collectors.cpp`（2 点 = SKIP 2）

**行号清单（2）**：`:10,11`（POSIX 头 2：`sys/stat.h`、`unistd.h`）。

**测试什么**：4 个 `/proc` 采集器（cpu/mem/disk/net）+ 聚合器 + JSON 的单元测试：每个采集器从真实 `/proc`
读到非零数据、相邻采样算占比/速率、Snapshot JSON 往返不丢字段。

**开源库对照**：**libuv 1.53.0** `src/win/util.c:486 uv_resident_set_memory`（`GetProcessMemoryInfo`）只给进程 RSS，
不给系统级 cpu/mem/disk/net 四件套；`src/win/` 无 `/proc` 读取。


> **已决策（见 `Q04`）**：`/proc` 采集器族里只有 fd 计数可近似（`GetProcessHandleCount`）；cpu/mem/disk/net 四件套走 `GetSystemTimes`/`GlobalMemoryStatusEx`/`GetDiskFreeSpaceEx`/`GetIfTable2`。
**判定**：`测试不迁移（SKIP）`（2 点——虽然只有 2 个平台头，但**整个测试的对象**是 `/proc` 采集器）。
**四要素**：
1. **测什么能力**：从 `/proc/stat`、`/proc/meminfo`、`/proc/diskstats`、`/proc/net/dev` 解析系统指标。
2. **为什么 Windows 没有**：无 `/proc` 伪文件系统；等价数据在 `GetSystemTimes`/`GlobalMemoryStatusEx`/
   `GetDiskFreeSpaceEx`/`GetIfTable2`，**字段与单位都不同**（如 meminfo 的 `MemAvailable` 无对应）。
3. **SKIP 条件**：`#if defined(__linux__)`；Windows 下打印 `[SKIP] /proc 采集器仅 Linux`。
4. **替代测试建议**：新建 `test_monitor_collectors_win.cpp`，用 Win32 采集器重建四条断言
   （非零、占比 0..100%、JSON 往返），**阈值按 Windows 重新标定**（`GetSystemTimes` 的 idle/kernel/user 是累计值，
   需两次差分）。

**合计**：2 点 = 等价 0 / 近似 0 / SKIP **2** / 不需 0。

### 1.6 `monitor/test_monitor_stress.cpp`（1 点 = SKIP 1）

**行号清单（1）**：`:9`（`sys/resource.h`，用于 `getrusage` 算采集进程 CPU 占比）。

**测试什么**：监控开销与稳定性压测——200 次完整采集的平均耗时、采样期间 CPU 占比 <5%、多线程并发采集、start/stop churn。

**判定**：`测试不迁移（SKIP）`（1 点）。
**四要素**：
1. **测什么能力**：`/proc` 采集器 + eBPF map 读取的**开销**（`getrusage` 量 CPU 占比）。
2. **为什么 Windows 没有**：被压测的对象（`/proc` 采集器/eBPF）不存在；`getrusage` 本身有等价物
   （`GetProcessTimes`），但**没有东西可压**。
3. **SKIP 条件**：`#if defined(__linux__)`；Windows 下打印 `[SKIP] /proc 采集器压测仅 Linux`。
4. **替代测试建议**：用 Win32 采集器（§1.5 替代物）重建同一压测；CPU 占比用 `GetProcessTimes` 差分，
   断言「1Hz 下 <5%」——**口径不变，被测实现换掉**。

**合计**：1 点 = 等价 0 / 近似 0 / SKIP **1** / 不需 0。

### 1.7 `monitor/test_monitor_overhead.cpp`（1 点 = SKIP 1）

**行号清单（1）**：`:18`（`sys/resource.h`）。

**测试什么**：1/5/20 Hz 三档采集频率下，单次 `CollectNow`（4 个 `/proc` 采集器 + eBPF 降级路径）
换算成 CPU 占比必须 <5%。

**判定**：`测试不迁移（SKIP）`（1 点）。
**四要素**：
1. **测什么能力**：`/proc` 采集器 + eBPF 降级路径的**单次采集成本**。
2. **为什么 Windows 没有**：同 §1.6——被测对象不存在。
3. **SKIP 条件**：`#if defined(__linux__)`；Windows 下打印 `[SKIP] 采集频率开销仅 Linux 口径`。
4. **替代测试建议**：Win32 采集器版本用 `QueryPerformanceCounter` 量单次成本，按 1/5/20Hz 换算占比；
   阈值重新标定（`GlobalMemoryStatusEx` 比读 `/proc/meminfo` 便宜一个量级）。

**合计**：1 点 = 等价 0 / 近似 0 / SKIP **1** / 不需 0。

---

## 2. os 文件 / 目录 / hook 族（40 点）

### 2.1 `test_os_hook_conflict.cpp`（19 点 = SKIP 19）

**行号清单（19）**：
`33,34,36,37,38,39,40,41,42`（POSIX 头 9：`fcntl.h`、`signal.h`、`sys/eventfd.h`、`sys/signalfd.h`、`sys/socket.h`、
`sys/stat.h`、`sys/syscall.h`、`sys/timerfd.h`、`unistd.h`）；
`78,144,146`（socket 3：`getsockopt(SO_TYPE)`、`socketpair`）；
`:83`（futex/syscall 1：`syscall(SYS_fstat, ...)`）；
`129,131,133,135,140,142`（epoll 6：`eventfd`/`signalfd`/`timerfd`/`epoll_create1`）。

**测试什么**：`os` 模块与 `hook` 模块的冲突红线——`fd` 类型谱系（普通文件/目录/FIFO/socketpair/eventfd/signalfd/timerfd/epoll）
在 `fstat` 的 `S_IFMT` 位、`getsockopt(SO_TYPE)`、`hook` 开关前后的行为一致性。

**开源库对照**：
- **libuv 1.53.0** `src/win/fs.c:1773 fs__stat_path`/`:1811 fs__stat_handle`——Windows 的 `stat` 是
  `GetFileInformationByHandle` 合成，**没有 `S_IFSOCK`**（socket 不是文件路径对象，是 `SOCKET` 句柄）。
- **CPython 3.8.2** `Modules/posixmodule.c:2612 os_stat_impl` 在 Windows 走 `_Py_wstat`，同样不产生 `S_IFSOCK`。
- Windows 无 `eventfd/signalfd/timerfd/epoll`（对应物是 `CreateEventW`/`CreateWaitableTimerW`/IOCP）。

**判定**：`测试不迁移（SKIP）`（19 点）。
**四要素**：
1. **测什么能力**：Linux 的 **fd 类型谱系**——`eventfd`/`signalfd`/`timerfd`/`epoll`/`socketpair`/FIFO 的
   `fstat` 类型位与 `getsockopt(SO_TYPE)` 判定，以及 `hook` 对 `open/read/write` 的拦截是否改变这些语义。
2. **为什么 Windows 没有**：`eventfd/signalfd/timerfd/epoll` 四个对象不存在；`fd` 不是小整数而是 `HANDLE`/`SOCKET`
   （两者类型不同）；`stat` 对管道/控制台返回的是 `_S_IFCHR`/`_S_IFIFO` 近似值，**没有可靠的 socket 位**。
3. **SKIP 条件**：`#if defined(__linux__)`；Windows 下打印 `[SKIP] eventfd/signalfd/timerfd/epoll 仅 Linux`。
4. **替代测试建议**：Windows 建 `test_os_hook_conflict_win.cpp`，把「fd 类型谱系」换成「HANDLE 类型谱系」：
   - 类型判定用 `GetFileType`（`FILE_TYPE_DISK/PIPE/CHAR/UNKNOWN`）+ `GetFileInformationByHandleEx(FileAttributeTagInfo)`；
   - socket 用 `getsockopt(SOL_SOCKET, SO_TYPE)`（Winsock 有，语义同）；
   - 同步对象用 `CreateEventW`/`CreateWaitableTimerW` 替代 eventfd/timerfd；
   - 断言从 `S_ISSOCK`/`S_ISFIFO` 改为「`GetFileType` 分类 + hook 前后不变」——**契约相同，判定函数不同**。

**合计**：19 点 = 等价 0 / 近似 0 / SKIP **19** / 不需 0。

### 2.2 `test_os_file.cpp`（17 点 = SKIP 17，**R3c 已实现**）

**行号清单（17）**：
`:1`（平台分支 1：`#if defined(_WIN32)`，Windows SKIP 入口）；
`50,51,52,55,56,58`（POSIX 头 6：`sys/time.h`、`sys/uio.h`、`fcntl.h`、`sys/stat.h`、`unistd.h` 等）；
`86,692,785,788,851,852,878`（目录/文件系统 7：`pread/pwrite`、`stat`、`access`）；
`:269`（socket 1：`socketpair(AF_UNIX)`，用于 `Adopt` 拒绝 socket fd）；
`578,582`（`/proc` 2：`access("/proc/self/status")` + `ReadFile` 限额）。

**测试什么**：`os::File` 的 10 个场景——小文件/大文件/空文件、错误路径、`Seek` 边界、**`Adopt` 拒绝 socket fd**、
并发 `pread/pwrite`、环境变量。

**开源库对照**：
- **libuv 1.53.0** `src/win/fs.c:1773 fs__stat_path`（`stat`）、`:186 fs__readlink_handle`；
  Windows 的 `pread/pwrite` 等价物是 `ReadFile`/`WriteFile` + `OVERLAPPED.Offset`（`uv_fs_read` 内部即如此）。
- **CPython 3.8.2** `Modules/posixmodule.c:8955 os_pread_impl`/`:9538 os_pwrite_impl` 在 Windows **不存在**
  （`os.pread` 在 Windows 上 `NotImplemented`）。

**判定**：`测试不迁移（SKIP）`（17 点）。
**已实现**：`:1-11` 已按 R3c 落地——`#if defined(_WIN32)` 时打印
`[SKIP] test_os_file: Windows 无 sys/time.h/S_ISSOCK/pread/pwrite 语义（os::File 边界不同）` 并 `return 0`；
`#else` 起才是真实测试（`:13`），`:1078` 收 `#endif`。

**四要素**：
1. **测什么能力**：`pread/pwrite` 的**原子偏移并发**、`S_ISSOCK` 拒绝 socket fd、`sys/time.h` 的 `utimes` 语义、
   `/proc/self/status` 的伪文件限额。
2. **为什么 Windows 没有**：无 `sys/time.h`（时间在 `FILETIME`/`SetFileTime`）；无 `S_ISSOCK`（socket 是 `SOCKET` 句柄，
   不是文件）；`pread/pwrite` 不是 CRT API（要用 `OVERLAPPED` 偏移）；`/proc` 不存在。
3. **SKIP 条件**：`#if defined(_WIN32)`（**已实现**，`:1`）；Windows 分支只打印 SKIP + `return 0`，
   ctest 能区分「未跑」与「设计上不支持」。
4. **替代测试建议**（Windows 侧新建 `test_os_file_win.cpp`）：
   - 并发随机偏移：`ReadFile`/`WriteFile` + `OVERLAPPED{Offset,OffsetHigh}`，8 线程 × 1 万次，逐字节比对；
   - 拒绝 socket/管道：`GetFileType(handle)` 判 `FILE_TYPE_PIPE`/`FILE_TYPE_CHAR`，`Adopt` 必须失败；
   - 时间戳：`GetFileTime`/`SetFileTime`（100ns 精度）替代 `utimes`，断言「秒级一致」；
   - 伪文件限额：用 `\\.\pipe\...` 或 `NUL` 代替 `/proc/self/status`，断言「大小 0 + 读 0 字节」。

**合计**：17 点 = 等价 0 / 近似 0 / SKIP **17** / 不需 0。

### 2.3 `test_os_dir.cpp`（4 点 = SKIP 4，**R3c 已实现**）

**行号清单（4）**：
`:1`（平台分支 1：`#if defined(_WIN32)`，Windows SKIP 入口）；
`:35,36`（POSIX 头 2：`sys/stat.h`、`unistd.h`）；
`:52`（进程/信号 1：`::getpid()`，测试根目录按 pid 隔离）。

**测试什么**：目录 / 符号链接 / 时间戳 / `Sync` / `Truncate` 的 9 个场景——`MkdirAll` + `ReadDir`（含 `d_type`）、
`MkdirAll` 边界、`RemoveAll`（含 symlink 只删链接）、`Symlink`/`Readlink`（含 >256 字节扩容重试、`EINVAL`）、
`SetTimes`（含跟随链接）、`File::Sync`/`Truncate`（含扩展区读 0）、1000 文件压测、随机树。

**开源库对照**：
- **libuv 1.53.0** `src/win/fs.c:1288 fs__mkdir`、`:1283 fs__unlink`、`:1773 fs__stat_path`（`lstat` 语义）、
  `:186 fs__readlink_handle`（`GetFinalPathNameByHandleW`）。
- **CPython 3.8.2** `Modules/posixmodule.c:4076 os_mkdir_impl`、`:4495 os_unlink_impl`、`:7904 os_readlink_impl`、
  `:8099 os_symlink_impl`、`:4842 os_utime_impl`、`:9919 os_truncate_impl`、`:13349 os_scandir_impl`。

**判定**：`测试不迁移（SKIP）`（4 点）。
**已实现**：`:1-11` 已按 R3c 落地——`#if defined(_WIN32)` 时打印
`[SKIP] test_os_dir: Windows 无 symlink/readlink/ftruncate/d_type 语义（Linux 专属）` 并 `return 0`；
`#else` 起才是真实测试（`:13`），`:584` 收 `#endif`。

**四要素**：
1. **测什么能力**：`readdir` 的 `d_type`、`readlink` 的截断/扩容、`lstat` 不跟随、`ftruncate` 扩展出的空洞读 0、
   symlink 的 `EEXIST`/`EINVAL`/悬空链接语义。
2. **为什么 Windows 没有**：`d_type` 不存在（`FindFirstFileW` 只给属性）；`readlink` 需 `CreateSymbolicLinkW`
   （管理员/开发者模式）；`lstat` 与 `stat` 的差异靠 `FILE_FLAG_OPEN_REPARSE_POINT` 模拟；`ftruncate` 扩展区
   在 NTFS 上读 0 但**不保证**稀疏语义一致。
3. **SKIP 条件**：`#if defined(_WIN32)`（**已实现**，`:1`）；Windows 分支打印 SKIP + `return 0`。
4. **替代测试建议**（Windows 侧新建 `test_os_dir_win.cpp`）：
   - `ReadDir` 类型：`FindFirstFileW`/`FindNextFileW` 的 `dwFileAttributes`（`FILE_ATTRIBUTE_DIRECTORY`/
     `FILE_ATTRIBUTE_REPARSE_POINT`）替代 `d_type`；
   - symlink：`CreateSymbolicLinkW` + `GetFinalPathNameByHandleW`（`FILE_NAME_NORMALIZED`），断言「链接与目标分离」；
   - 时间戳：`SetFileTime`/`GetFileTime`；
   - `Truncate`：`SetEndOfFile`，断言「扩展后读 0」——**同一契约，API 不同**。

**合计**：4 点 = 等价 0 / 近似 0 / SKIP **4** / 不需 0。

---

## 3. 跨平台可迁移族（10 点）

### 3.1 `monitor/test_monitor_e2e.cpp`（7 点 = 等价 7）

**行号清单（7）**：`81,82,83,84,151,152,153`（全部是 `Snapshot.futex.*` **字段赋值/读取**：
`first.futex.active = true`、`wait_count = 7`、`wake_count = 5`、`wait_wake_ratio = 1.4` 等）。

**测试什么**：worker → manager 端到端——`Aggregator` 采集 → `Pusher` HTTP POST → `Manager` 内存存储 → HTTP 查询；
覆盖「Manager 绑 0 端口」「Pusher 推送 JSON」「容量淘汰」「周期推送」。

**开源库对照**：**libuv 1.53.0** `src/win/tcp.c:769 uv__tcp_read_start`/`:1007 uv__tcp_try_write`（HTTP 走 TCP 收发）；
**curl 8.5.0** `lib/multi.c:1424 curl_multi_wait`（客户端等待）。该测试**不直接调** socket，走 `Manager`/`Pusher`
封装，故无需换 API。

**判定**：`等价`（7/7）——扫描器命中的 7 行全是 **`Snapshot` 数据字段名**（`futex` 是字段，不是 `SYS_futex`），
测试本身只 include `go2cpp/os/monitor/*` + 标准库，HTTP 服务端由 `Manager` 提供（跨平台封装）。
**迁移方案**：不改。Windows CI 直接跑；唯一注意：`manager_config.listen_address = "127.0.0.1"` 在 Windows 上
绑回环同样有效（`WSAStartup` 由 `Manager` 内部完成）。

**合计**：7 点 = 等价 **7** / 近似 0 / SKIP 0 / 不需 0。

### 3.2 `monitor/test_monitor_interfaces.cpp`（2 点 = 近似 2）

**行号清单（2）**：`:14`（`<unistd.h>`）；`:157`（`::unlink(path)`，清理临时 JSONL 文件）。

**测试什么**：`interfaces.hpp` 的接口化——`MemorySnapshotSink` 容量淘汰、`FileSnapshotSink` JSON Lines 落盘、
`MemorySnapshotStore` 的 `Recent(n)`/`Clear`、`Aggregator` 注入 sink、`Pusher` 作为 sink。

**开源库对照**：**libuv 1.53.0** `src/win/fs.c:1283 fs__unlink`（`DeleteFileW`）；
**CPython 3.8.2** `Modules/posixmodule.c:4495 os_unlink_impl`（Windows 走 `DeleteFileW`）。

**判定**：`近似等价`（2/2）。**改法**：
1. `:14` `<unistd.h>` 删除，改 `#include <io.h>`（`_unlink`）或直接用 `std::filesystem::remove`；
2. `:157` `::unlink(path)` → `std::filesystem::remove(path)`（跨平台，错误码用 `std::error_code`）；
3. 断言不变（JSONL 行数、淘汰顺序、`Recent(n)` 边界）。

**合计**：2 点 = 等价 0 / 近似 **2** / SKIP 0 / 不需 0。

### 3.3 `bench_vectored.cpp`（1 点 = 近似 1）

**行号清单（1）**：`:19`（`<sys/uio.h>`，`writev/readv` 基准）。

**测试什么**：批量 `writev/readv` 与逐条 `File::Write/Read` 的计时对比（1e6 条 × 8B，3 轮取中位数）。

**开源库对照**：**libuv 1.53.0** `src/win/fs.c` 的 `fs__read`/`fs__write` 用 `ReadFile`/`WriteFile`；
Windows 的 scatter/gather 是 `ReadFileScatter`/`WriteFileGather`（**要求页对齐、`OVERLAPPED` 偏移**），
**没有** `writev` 的直接等价。
**CPython 3.8.2** `Modules/posixmodule.c` 的 `os.writev` 在 Windows 上 `NotImplemented`。

**判定**：`近似等价`（1/1）。**改法**：基准改为「循环 `WriteFile`」vs「`WriteFileGather`（页对齐缓冲）」两档，
指标名从 `writev` 改为 `write_gather`；断言（批量不慢于逐条）保留。若 `WriteFileGather` 的对齐成本过高，
只保留循环版并注明「Windows 无 writev 等价」。

**合计**：1 点 = 等价 0 / 近似 **1** / SKIP 0 / 不需 0。

---

## 4. 模块总表

### 4.1 逐文件对账（点数 + 四档分解）

| 文件 | 点数 | 等价 | 近似 | SKIP | 不需 | 章节 |
|---|---:|---:|---:|---:|---:|---|
| `monitor/test_kernel_monitor.cpp` | 64 | 0 | 0 | 64 | 0 | §1.1 |
| `monitor/test_tcp_io_monitor.cpp` | 48 | 0 | 0 | 47 | 1 | §1.2 |
| `test_os_hook_conflict.cpp` | 19 | 0 | 0 | 19 | 0 | §2.1 |
| `test_os_file.cpp` | 17 | 0 | 0 | 17 | 0 | §2.2 |
| `monitor/test_monitor_ebpf.cpp` | 10 | 0 | 0 | 10 | 0 | §1.3 |
| `monitor/test_monitor_ebpf_nonroot.cpp` | 9 | 0 | 0 | 9 | 0 | §1.4 |
| `monitor/test_monitor_e2e.cpp` | 7 | 7 | 0 | 0 | 0 | §3.1 |
| `test_os_dir.cpp` | 4 | 0 | 0 | 4 | 0 | §2.3 |
| `monitor/test_monitor_interfaces.cpp` | 2 | 0 | 2 | 0 | 0 | §3.2 |
| `monitor/test_monitor_collectors.cpp` | 2 | 0 | 0 | 2 | 0 | §1.5 |
| `bench_vectored.cpp` | 1 | 0 | 1 | 0 | 0 | §3.3 |
| `monitor/test_monitor_stress.cpp` | 1 | 0 | 0 | 1 | 0 | §1.6 |
| `monitor/test_monitor_overhead.cpp` | 1 | 0 | 0 | 1 | 0 | §1.7 |
| **合计** | **185** | **7** | **3** | **174** | **1** | 3 节 |

**对账**：7 + 3 + 174 + 1 = **185**；13 个文件逐行相加 = 185（与 `INVENTORY.md` §`tests/os` 一致）。

### 4.2 四档分布

| 判定 | 点数 | 占比 | 说明 |
|---|---:|---:|---|
| `等价` | 7 | 3.8% | `test_monitor_e2e.cpp` 全部（`futex` 字段名假阳性，测试走跨平台封装） |
| `近似等价` | 3 | 1.6% | `test_monitor_interfaces.cpp` 2（`unlink`→`std::filesystem::remove`）+ `bench_vectored.cpp` 1（`writev`→`WriteFileGather`） |
| `测试不迁移（SKIP）` | 174 | 94.1% | 4 类能力：**eBPF/tracepoint**（64+10+9=83）、**eBPF+epoll+preadv**（47）、**Linux fd 类型谱系**（19）、**POSIX 文件/目录语义**（17+4=21）、**`/proc` 采集器**（2+1+1=4） |
| `不需迁移` | 1 | 0.5% | `test_tcp_io_monitor.cpp:42` 的 x86 RDTSC 分支（条件编译指令本身） |

### 4.3 SKIP 清单（每项四要素已给，索引到节）

| # | 测试文件 | SKIP 点 | 能力 | 为什么 Windows 没有 | SKIP 条件 | 替代测试 | 节 |
|---|---|---:|---|---|---|---|---|
| 1 | `test_kernel_monitor.cpp` | 64 | eBPF tracepoint（syscall/sched/futex） | 无 BPF/tracepoint；无内核 futex 观测 | `#if defined(__linux__)` | ETW + `GetThreadTimes` + `FutexWaitWord` 计数器插桩 | §1.1 |
| 2 | `test_tcp_io_monitor.cpp` | 47 | eBPF TCP 重传 + `preadv` + epoll | 无 eBPF/epoll/preadv | `#if defined(__linux__)` | `GetPerTcpConnectionEStats` + ETW + IOCP + 计数器 | §1.2 |
| 3 | `test_monitor_ebpf.cpp` | 10 | eBPF XDP/tc + `AF_PACKET` | 无 eBPF/tc/XDP | `#if defined(__linux__)` | `GetIpStatisticsEx`/`GetIfTable2` + `SOCK_RAW` | §1.3 |
| 4 | `test_monitor_ebpf_nonroot.cpp` | 9 | euid + eBPF 权限降级 | 无 root/euid；无 eBPF | `#if defined(__linux__)` | 非管理员 ETW 会话失败 → `kUnsupported` | §1.4 |
| 5 | `test_monitor_collectors.cpp` | 2 | `/proc` 四采集器 | 无 `/proc` | `#if defined(__linux__)` | `GetSystemTimes`/`GlobalMemoryStatusEx`/`GetIfTable2` | §1.5 |
| 6 | `test_monitor_stress.cpp` | 1 | `/proc` 采集压测 | 无 `/proc` | `#if defined(__linux__)` | Win32 采集器压测 + `GetProcessTimes` | §1.6 |
| 7 | `test_monitor_overhead.cpp` | 1 | `/proc` 采集频率开销 | 无 `/proc` | `#if defined(__linux__)` | 同 §1.6，`QueryPerformanceCounter` 计时 | §1.7 |
| 8 | `test_os_hook_conflict.cpp` | 19 | eventfd/signalfd/timerfd/epoll + `S_IFSOCK` | 四类对象不存在；fd 是 HANDLE | `#if defined(__linux__)` | `GetFileType` + `GetFileInformationByHandleEx` + `SO_TYPE` | §2.1 |
| 9 | `test_os_file.cpp` | 17 | `pread/pwrite` + `S_ISSOCK` + `sys/time.h` | 无 POSIX 偏移 API；socket 非文件 | `#if defined(_WIN32)`（**已实现**） | `OVERLAPPED.Offset` + `GetFileType` + `SetFileTime` | §2.2 |
| 10 | `test_os_dir.cpp` | 4 | `d_type`/`readlink`/`lstat`/`ftruncate` | 无 `d_type`；symlink 需权限 | `#if defined(_WIN32)`（**已实现**） | `FindFirstFileW` + `CreateSymbolicLinkW` + `SetEndOfFile` | §2.3 |

> **合计 SKIP**：64+47+10+9+2+1+1+19+17+4 = **174** ✓

### 4.4 替代测试建议汇总（Windows 侧该建什么）

| 替代物 | 覆盖的 SKIP 点 | 开源库依据 |
|---|---:|---|
| ETW 会话（`StartTraceW` + `EnableTraceEx2`） | 83（eBPF 族） | 无开源库直接等价；libuv 只用 `GetProcessMemoryInfo`/`GetProcessTimes`（`src/win/util.c:486/866`） |
| `GetPerTcpConnectionEStats` + IOCP | 47 | libuv `src/win/tcp.c:769/1007`（仅用户态收发） |
| `GetFileType`/`GetFileInformationByHandleEx` + `SO_TYPE` | 19 | CPython `Modules/posixmodule.c:2612 os_stat_impl`（无 `S_IFSOCK`） |
| `OVERLAPPED.Offset` + `GetFileType` + `SetFileTime` | 17 | libuv `src/win/fs.c:1773`；CPython `:8955/:9538`（Windows 无 pread/pwrite） |
| `FindFirstFileW` + `CreateSymbolicLinkW` + `SetEndOfFile` | 4 | libuv `src/win/fs.c:186/1288/1283`；CPython `:4076/:7904/:8099` |
| `GetSystemTimes`/`GlobalMemoryStatusEx`/`GetIfTable2` | 4（`/proc` 采集器族） | libuv `src/win/util.c:486`；SQLite `src/os_win.c:681` |
| `GetProcessTimes` + `QueryPerformanceCounter` | 2（开销压测） | libuv `src/win/util.c:866/926` |

**替代测试数量**：10 条（对应 10 个 SKIP 文件）；其中 6 条是「新建 Windows 文件」，4 条是「在现有文件加 `_WIN32` 分支」。
**共同原则**（`14-verification-playbook.md` §3）：替代测试比的是**契约**（计数 >0、占比 <5%、类型分类不变、截断读 0），
**不比内核等待点字符串**，也不与 Linux 数值横比。

### 4.5 核实结论（2026-11-10 逐项复核）

1. ⚠️ **不可验证（无 Windows ETW 运行时）**：ETW 能否覆盖 `test_kernel_monitor` 的「futex 等待直方图」 → `Microsoft-Windows-Kernel-*` 无「futex 地址 + 等待时长」字段，替代方案只能用 `WaitOnAddress` 计数器插桩；ETW 会话需真机。
2. ⚠️ **不可验证（无 Windows 栈）**：`GetPerTcpConnectionEStats` 的重传计数是否与 `TCP_INFO.tcpi_total_retrans` 同量纲 → 需显式启用 `TCP_ESTATS_DATA_RW_v0` 并实测；替代断言「>0 且随丢包率上升」是契约级的，已写进 §1。
3. ⚠️ **不可验证（无 Windows 文件栈）**：`test_os_file.cpp` 的并发 `pread/pwrite` 用 `OVERLAPPED` 是否严格等价 → `FILE_FLAG_OVERLAPPED` 要求句柄重叠打开；静态侧确认 `include/go2cpp/platform/net_types.hpp:386-414` 的 Windows `pread` 是 `_lseeki64+_read` 用户态模拟（**不原子**），`OVERLAPPED` 方案尚未落地。
4. ⚠️ **不可验证（无 Windows 内存/IO 栈）**：`WriteFileGather` 的页对齐要求 → 需 `File::WritevAll` 内部保证页对齐缓冲；未实测，退回循环 `WriteFile` 仍是兜底。
5. ⚠️ **不可验证（无 Windows HTTP 运行时）**：`test_monitor_e2e.cpp` 的 7 点是否真的与平台无关 → **路径订正**：文件在 `tests/os/monitor/test_monitor_e2e.cpp`（不是 `tests/os/test_monitor_e2e.cpp`）；「HTTP server 内部仍依赖 `src/os/net` socket」的判断属产品代码迁移范围，本轮未复跑 grep。

## 5. 验收自检

| 项 | 结果 |
|---|---|
| 185 点全部出现 | ✅ 13 文件 × 逐段行号，行号个数 = 段点数；§4.1 逐文件对账 7+3+174+1 = 185 |
| 每个 SKIP 四要素齐全 | ✅ §4.3 共 10 条，每条含「能力 / 为什么 Windows 没有 / SKIP 条件 / 替代测试」，正文对应节有展开 |
| 没有把 Linux 专属写成「不需迁移」 | ✅ eBPF、`/proc`、epoll/eventfd/signalfd/timerfd、`pread/pwrite`、`d_type`/`readlink` 全部进 SKIP；`不需迁移` 只用于 `:42` 的 x86 RDTSC 分支 |
| 开源库带版本 | ✅ libuv **1.53.0** / CPython **3.8.2** / curl **8.5.0** / SQLite **3.8.2** |
| 核实清单如实列出 | ✅ §4.5 共 5 条 |
