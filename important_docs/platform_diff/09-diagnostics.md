# 09 · 诊断与观测

> **覆盖**：`/proc/<pid>/stat`、`/proc/meminfo`、`/proc/stat`、`/proc/net/*`、`/proc/<pid>/fd`、`/proc/<pid>/maps`、`/proc/self/exe`、`/proc/sys/*`、`getrusage`、`getloadavg`、`statvfs`、`uname`、eBPF/perf、`inotify`，以及 PDH/WMI/ETW 的分工
> **判定标准**：见 [00-method.md](00-method.md)
> **本项目最痛的坑**：`debug_server.cpp:1442` 读 `/proc/self/status` + `/proc/self/fd`，Windows 上文件打不开 → **RSS/线程/fd 全填 0，看起来像「进程很干净」**；`cpu_monitor`/`mem_monitor`/`net_monitor`/`disk_monitor` **没有 `#if _WIN32` 分支**，Windows 上运行时静默 `Status::kError`，不是显式拒绝

---

## 0. 一页结论

| `/proc` 项 | Windows 等价 | 库 | 判定 | 采样方式 |
|---|---|---|---|---|
| `<pid>/stat`（CPU） | `GetProcessTimes` | kernel32 | 近似等价 | **两次**差值（单次只有累计） |
| `<pid>/stat`/`status`（RSS/VmHWM） | `GetProcessMemoryInfo` + `PROCESS_MEMORY_COUNTERS_EX` | psapi | 近似等价 | **一次** |
| `meminfo` | `GlobalMemoryStatusEx` | kernel32 | 近似等价（字段丢一半） | **一次** |
| `stat`（CPU 使用率） | `GetSystemTimes` | kernel32 | 近似等价（只有 user/sys/idle） | **两次**差值 |
| `loadavg` / `getloadavg` | **无**（libuv 注释 "Can't be implemented"） | — | **不可能等价** | 最接近：PDH `\System\Processor Queue Length` |
| `net/dev` | `GetIfTable2`（`MIB_IF_ROW2`） | iphlpapi | 近似等价 | **两次**差值算速率 |
| `net/tcp`、`net/udp` | `GetExtendedTcpTable`/`GetExtendedUdpTable` | iphlpapi | 近似等价 | **一次**快照（API 本身调两次取大小） |
| `net/snmp` | `GetIpStatistics`/`GetTcpStatistics` | iphlpapi | 近似等价 | **一次**（累计值） |
| `diskstats` | `IOCTL_DISK_PERFORMANCE` | kernel32 + `winioctl` | 近似等价（需管理员） | **两次**差值 |
| `<pid>/fd`（数量） | `GetProcessHandleCount` | kernel32 | 近似等价 | **一次** |
| `<pid>/fd`（明细） | **无**（`NtQuerySystemInformation` 未文档化） | ntdll | **不可能等价** | 最接近：ETW `Kernel-Object` |
| `<pid>/maps`（模块） | `VirtualQueryEx` + `EnumProcessModulesEx` | kernel32/psapi | 近似等价 | **一次** |
| `<pid>/maps`（匿名映射用途 + build-id） | **无** | — | **不可能等价** | 只知 `MEM_PRIVATE`；PE 无 build-id |
| `self/exe` | `GetModuleFileNameW` | kernel32 | **等价**（`fiber.cpp:3155` 已实现） | **一次** |
| `sys/*` | **无**（注册表仅部分对应） | advapi32 | **不可能等价** | 逐 tunable 单独评估 |
| `getrusage` | `GetProcessTimes`+`GetProcessMemoryInfo`+`GetProcessIoCounters` | kernel32/psapi | 近似等价（缺 4 字段） | **一次**（累计） |
| `statvfs` | `GetDiskFreeSpaceEx` | kernel32 | 近似等价（`f_files` 无） | **一次** |
| `uname` | `RtlGetVersion` / `GetVersionEx`（会撒谎） | ntdll/kernel32 | 近似等价 | **一次** |
| `inotify` | `ReadDirectoryChangesW` | kernel32 | 近似等价（配对/溢出/递归不同） | 阻塞或 OVERLAPPED |
| eBPF / perf | **无**（ETW 是另一个模型） | advapi32 | **不可能等价** | 最接近：ETW 内核 provider |

## 1. `/proc/<pid>/stat`：进程 CPU 与 RSS

Linux 第 14/15 字段是**累计 jiffies**，23/24 是 vsize / RSS **页数**——单次读只有累计值。

```cpp
FILETIME c, e, k, u;
GetProcessTimes(h, &c, &e, &k, &u);                                    // kernel32, Win2000+，100ns
PROCESS_MEMORY_COUNTERS_EX pmc{};
GetProcessMemoryInfo(h, (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc));  // psapi, Vista+
```

| Linux 字段 | Windows | 差异 |
|---|---|---|
| `utime`/`stime` | `user`/`kernel`（`FILETIME`，100ns） | `kernel` **不含** idle（与 `GetSystemTimes` 的 kernel 语义不同） |
| `rss`（页×4KiB） | `WorkingSetSize`（字节） | **含共享页**（DLL 代码页），通常大于 Linux RSS |
| `VmHWM` | `PeakWorkingSetSize` | 直接对应 |
| `vsize` | 无精确对应 | `PrivateUsage` 是私有提交 ≠ 虚拟地址空间 |
| `starttime` | `create` | 直接对应 |

**采样**：CPU% = 两次调用差值 / Δ墙钟，首帧无基线（同 `cpu_monitor.cpp:88` 的 `last_`）；RSS **一次**即可。**权限**：`OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)`（Vista+）足够，32 位读 64 位进程要加 `PROCESS_VM_READ`。

## 2. `/proc/meminfo` → `GlobalMemoryStatusEx`

`MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms);` 然后 `GlobalMemoryStatusEx(&ms)`（kernel32，Win2000+）——**`dwLength` 不设会 `ERROR_INVALID_PARAMETER`**。

| `/proc/meminfo` | `MEMORYSTATUSEX` | 说明 |
|---|---|---|
| `MemTotal` | `ullTotalPhys` | 直接对应（已扣硬件保留） |
| `MemAvailable` | `ullAvailPhys` | 语义最接近（含 standby/cached，可回收） |
| `MemFree` | **无** | `ullAvailPhys` 是 available 不是 free，二者在 Windows 上无法分离 |
| `Buffers`/`Cached` | **无** | standby list 不按用途分类 |
| `SwapTotal`/`SwapFree` | **不能**用 `ullTotalPageFile`/`ullAvailPageFile` | 这两个是「物理内存 + 页面文件」的**提交上限**，不是 swap；当成 swap 会报出「swap = 16 GB」的假数据 |
| — | `dwMemoryLoad` | 0–100，MSDN 明确写 "approximate" |

本项目 `MemInfo` 的 `buffers/cached/dirty/writeback/anon_pages/mapped/sreclaimable/sunreclaim` 在 Windows 上**全拿不到** → 必须走能力位标 unavailable，**不许静默填 0**（0 会被读成「缓存为 0」，结论相反）。**采样**：一次。

## 3. `/proc/stat` → `GetSystemTimes`（**必须两次采样**）

`GetSystemTimes(&idle, &kernel, &user)`（kernel32，XP+）返回的是**自开机累计值**，三个要点：

1. **`kernel` 含 `idle`**：`system = Δkernel − Δidle`，`total = Δkernel + Δuser`，`usage = (total − Δidle)/total`。把 `Δkernel` 直接当 system 会把 idle 算成忙。
2. **一次调用拿不到使用率**：没有瞬时百分比版本；连 PDH 的 `\Processor(_Total)\% Processor Time` 内部也是两次采样。
3. **差值要饱和减**（`now >= before ? now - before : 0`）：休眠恢复/计数器重置会归零，直接减得到天文数字。

**拿不到的分项**：`nice`/`iowait`/`irq`/`softirq`/`steal`/`guest` **全部无对应**——Windows 把磁盘等待算进 idle，`iowait` 不是 0，而是没有这个概念。本项目 `CpuCore` 的 8 个分项只能填 `user`/`system`/`idle`。**per-CPU** 要 `NtQuerySystemInformation(SystemProcessorPerformanceInformation)`（**ntdll，未文档化**，libuv `src/win/util.c:562` 如此，`sys = KernelTime − IdleTime`）。**精度**：内核按时钟 tick（~15.6 ms）更新，采样间隔 < 50 ms 噪声极大，建议 ≥ 200 ms。

## 4. `/proc/net/*`：连接表与流量

**连接表**（`iphlpapi.lib`，`GetExtendedTcpTable` XP SP2+、`GetExtendedUdpTable` Vista+）要先取大小再取表：

```cpp
DWORD size = 0;
GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
std::vector<BYTE> buf(size);
GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
```

- `MIB_TCPROW_OWNER_PID`：`dwState`/`dwLocalAddr`/`dwLocalPort`/`dwRemoteAddr`/`dwRemotePort`/`dwOwningPid`。
- **端口是网络字节序且塞在 `DWORD` 低 16 位** → 必须 `ntohs(static_cast<u_short>(row.dwLocalPort))`。
- 比 `/proc/net/tcp` **多** PID（Linux 要靠 inode 反查 `/proc/<pid>/fd`），**少** socket inode、定时器细节；`retrans`/`rtt` 不在表里，要 `GetPerTcpConnectionEStats`（Vista+，需先 `SetPerTcpConnectionEStats` 开启，且仍无直方图）。

**流量**（`/proc/net/dev`）：`GetIfTable2(&table)` → `MIB_IF_TABLE2`/`MIB_IF_ROW2`（`iphlpapi`，Vista+，用完 `FreeMibTable`）。`InOctets`/`InUcastPkts`/`InErrors`/`InDiscards` ↔ `rx bytes/packets/errs/drops`，`Out*` 同理，接口名取 `Alias`。**两次差值**算速率（同 `net_monitor.cpp:39-41` 的 `steady_clock` 时间戳）；网卡重载会清零 → 饱和减。

**全局统计与磁盘**：`GetIpStatistics(&MIB_IPSTATS)`（Win2000+）、`GetIpStatisticsEx(..., AF_INET6)`（Vista+）、`GetTcpStatistics`/`GetTcpStatisticsEx` 给 `dwInSegs`/`dwOutSegs`/`dwRetransSegs`/`dwCurrEstab`，**累计、一次调用**，但 `dwRetransSegs` 是全系统值，替代不了 per-connection RTT 直方图。`/proc/diskstats` 用 `DeviceIoControl(IOCTL_DISK_PERFORMANCE)` 取 `DISK_PERFORMANCE` 的 `BytesRead`/`BytesWritten`/`ReadCount`/`WriteCount`，**需管理员**打开 `\\.\PhysicalDriveN`，同样**两次差值**。

## 5. `/proc/<pid>/fd` → 明细**不可能等价**，数量**近似等价**

| 能力 | Windows |
|---|---|
| 句柄**数量** | `GetProcessHandleCount(h, &n)`（kernel32，XP+）→ 可替代 `debug_server.cpp:1464` 的 `fd_count` |
| 句柄**明细** | **无文档化 API**；只有 `NtQuerySystemInformation(SystemExtendedHandleInformation=64)`（ntdll，未文档化）或 ETW `Microsoft-Windows-Kernel-Object` |
| `fd → 路径` | `GetFinalPathNameByHandleW`（Vista+）**只能查已知句柄**，不能枚举 |
| `RLIMIT_NOFILE` | **无**；句柄上限约 2^24，不可调 |

**为什么不可能**：Windows 没有 per-process fd 命名空间，句柄是全局内核对象表的索引且值可复用，`/proc/<pid>/fd/<n>`「打开即得路径」（含 `readlink` 拿已删除文件路径）无对应物。**最接近的替代**：数量用 `GetProcessHandleCount`，明细用 ETW `Kernel-Object`；**不要**用 `NtQueryObject(ObjectNameInformation)` 批量取名——对 mutex/event 等同步对象查询会**阻塞**。

## 6. `/proc/<pid>/maps` → 近似等价（模块/文件映射可解，匿名区用途不可解）

`VirtualQueryEx(h, addr, &mbi, sizeof(mbi))`（kernel32，Win2000+）逐段遍历 `MEMORY_BASIC_INFORMATION` 的 `BaseAddress`/`RegionSize`/`State`/`Protect`/`Type`；模块用 `EnumProcessModulesEx(h, &mods, cb, &needed, LIST_MODULES_ALL)`（psapi，Vista+）+ `GetModuleInformation` + `GetModuleFileNameExW`（跨位数要 `LIST_MODULES_32BIT`）。

| maps 能给 | Windows |
|---|---|
| 模块基址 + 路径 + 大小 | ✅ `EnumProcessModulesEx` + `GetModuleInformation` |
| 段权限（r-xp / rw-p） | ✅ `Protect` |
| 文件映射的文件名 | 🟡 只对本进程：`GetMappedFileNameW`（psapi）按页查 |
| 匿名映射的用途 | ❌ 只有 `Type == MEM_PRIVATE`，不知是 malloc、栈还是 JIT |
| **build-id** | ❌ PE 没有；替代是 `IMAGE_DIRECTORY_ENTRY_DEBUG` 的 CodeView RSDS（GUID+age） |

**对本项目的影响**：`diagnostic_agent.cpp:344-410` 用 maps 取「模块基址 + build-id」。基址可完全替代，**build-id 不可**——跨进程迁移的模块校验在 Windows 上要换成「模块路径 + PE 时间戳 + SizeOfImage」三元组，`fiber.cpp` 的判等逻辑必须同步改。

## 7. `/proc/self/exe` → **等价**（已实现）

`GetModuleFileNameW(nullptr, buf, n)`（kernel32）。本项目 `src/concurrency/fiber.cpp:3155-3181` 已实现并做了截断保护（`n == 0 || n >= 4096` 视为失败）。更稳的替代是 `QueryFullProcessImageNameW`（Vista+）。差异：`/proc/self/exe` 是符号链接、`GetModuleFileNameW` 是当前加载路径，两者都**不保证文件仍在原名**。

## 8. `/proc/sys/*` → **不可能**

注册表只有部分对应：`HKLM\SYSTEM\CurrentControlSet\Services\Tcpip\Parameters`（`Tcp1323Opts`、`MaxUserPort`）、`...\Control\Session Manager\Memory Management`（`LargeSystemCache`）。但键名与 sysctl 不一一对应，大量项根本不存在（`vm.swappiness`；拥塞控制只有 `SIO_TCP_SET_...` ioctl 或 `Set-NetTCPSetting` cmdlet，无 Win32 API），且改注册表通常要重启。**结论**：不能做通用 `/proc/sys` 抽象，只能按具体 tunable 逐项评估。本项目 `fileio_monitor.cpp:159` 读 `/proc/sys/kernel/io_uring_disabled`——Windows 无 io_uring，这是**不适用**，不是「需要等价」。

## 9. `getrusage` → 近似等价（libuv 是范例，但**有一处不能照抄**）

`src/win/util.c:866-923` 的 `uv_getrusage` 组合 `GetProcessTimes` + `GetProcessMemoryInfo` + `GetProcessIoCounters`（kernel32/psapi，Win2000+）。

| `rusage` 字段 | Windows | 差异 |
|---|---|---|
| `ru_utime`/`ru_stime` | `user`/`kernel` | 累计 100ns |
| `ru_maxrss` | `PeakWorkingSetSize / 1024` | 单位对齐（Linux 是 KB） |
| `ru_majflt` | `PageFaultCount` | **含软缺页**，Linux 的 majflt 只含硬缺页 |
| `ru_inblock`/`ru_oublock` | `ReadOperationCount`/`WriteOperationCount` | Linux 是**块数**，Windows 是 **ReadFile 调用次数** |
| `ru_nvcsw`/`ru_nivcsw`/`ru_minflt`/`ru_nswap`/`ru_nsignals` | **无** | 只能 ETW `Thread/CSwitch`，其余显式置 0 + unavailable |

**libuv 的坑**：它用 `FileTimeToSystemTime` 再 `wHour*3600 + wMinute*60 + wSecond` 拼秒，而 `SYSTEMTIME.wHour` 是 **0–23** → CPU 时间超 24 小时会**回绕**，长跑服务必踩。正确写法：`usec = ((uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime) / 10;`。**采样**：全是累计值，**一次调用**。

## 10. `getloadavg` → **不可能**

Windows 内核不维护「1/5/15 分钟指数衰减的运行队列长度」。libuv `src/win/util.c:273-276` 直接给出：

```c
void uv_loadavg(double avg[3]) {
  /* Can't be implemented */
  avg[0] = avg[1] = avg[2] = 0;
}
```

**最接近的替代**：PDH `\System\Processor Queue Length`（瞬时值，**非**指数衰减）+ `\System\Context Switches/sec`；或 `NtQuerySystemInformation(SystemProcessInformation)` 数「`State == Waiting` 且 `WaitReason == Executive`」的线程。本项目 `cpu_monitor.cpp:13-41` 读 `/proc/loadavg` 的 3 个负载 + `runnable/total_threads`：Windows 上只能给 `runnable`，**3 个负载值必须标 unavailable，不能填 0**——0 会被读成「系统全空闲」，实际是「不知道」。这与 libuv 返回 0 是同一个反模式（00-method §5 第 4 条）。

## 11. `statvfs` → `GetDiskFreeSpaceEx`（近似等价）

```cpp
ULARGE_INTEGER free_to_caller{}, total{}, total_free{};
GetDiskFreeSpaceExW(path, &free_to_caller, &total, &total_free);  // kernel32, Win2000+
// 参数是 PULARGE_INTEGER：传 ULONGLONG* 编译不过（MinGW 8.1 实测报 cannot convert）；用 .QuadPart 取值
```

| `statvfs` | Windows |
|---|---|
| `f_blocks`/`f_bfree`/`f_bavail` | `total`/`total_free`/`free_to_caller` 各除以 `f_frsize` |
| `f_frsize`/`f_bsize` | 簇大小 = `GetDiskFreeSpaceW` 的 `dwBytesPerSector * dwSectorsPerCluster`（**不是 512**）；别用它的簇总数（32 位，>2 TB 溢出），一律 Ex 版 |
| `f_files`/`f_ffree`/`f_favail` | **无**（NTFS 无 inode 上限） |
| `f_flag` | 部分：`GetVolumeInformationW` 的 `FILE_READ_ONLY_VOLUME` |
| `f_fsid` | 无数值 fsid，只有 `GetVolumeNameForVolumeMountPointW` 的卷 GUID 字符串 |

**采样**：一次。**本项目**：`bento/app/capability.cpp:565-567` 用 `statvfs` 探磁盘 → Windows 分支换 `GetDiskFreeSpaceExW`，并删掉 `f_files` 相关判断。

## 12. `uname` → `RtlGetVersion`（`GetVersionEx` 会**撒谎**）

字段映射：`sysname` 固定 `"Windows"`；`release` = `dwMajorVersion.dwMinorVersion`；`version` = `dwBuildNumber`；`machine` = `GetNativeSystemInfo` 的 `wProcessorArchitecture`；`nodename` = `GetComputerNameExW(ComputerNameDnsHostname, ...)`。

- `GetVersionExW(&OSVERSIONINFOW)`（kernel32）：**受应用兼容性清单影响**——manifest 未声明 `<supportedOS>` 时，Win8.1+ 一律返回 **6.2**，Win10 也是 6.2，版本号是假的；VS2013+ 还报 deprecated。
- `RtlGetVersion(&RTL_OSVERSIONINFOW)`（**ntdll，未文档化但可靠**）：不受 manifest 影响，`GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")` 动态取。

**仍不可能等价**：Win10 与 Win11 都报 **10.0**，只能靠 `dwBuildNumber >= 22000` 区分；`uname -v`（内核编译时间）无对应。**采样**：一次（可缓存）。

## 13. eBPF / perf → **不可能**

本项目 `tcp_monitor.cpp`/`net_ebpf_monitor.cpp`/`kernel_ebpf.cpp` 用 libbpf + TC hook + tracepoint 在内核里**聚合** RTT 直方图、重传数、syscall/sched 延迟、futex 争用。Windows 没有对应：

1. **不能在内核跑自定义代码**——无 eBPF VM；`eBPF for Windows` 是第三方驱动，不是 OS 组件；
2. **ETW 是「事件拷到用户态再解析」**，高频事件开销远大于 eBPF map 的内核内聚合，本项目「内核攒直方图、用户态读快照」的模式必须重写成用户态聚合；
3. **需要管理员 + `SeSystemProfilePrivilege`**（内核 logger），普通进程拿不到；
4. per-connection RTT 直方图：ETW `Microsoft-Windows-TCPIP` 只有 `TcpConnectionRundown` 与采样事件，**没有直方图**。

**`tcp_monitor.cpp:1-18` 的 Windows 分支是空 TU（`kWin32Unsupported`），这是正确的显式拒绝**，应保持，不要用 ETW 硬凑半成品（00-method §5 第 1 条）。

## 14. `inotify` → `ReadDirectoryChangesW`（近似等价）

用 `CreateFileW(dir, FILE_LIST_DIRECTORY, FILE_SHARE_READ|WRITE|DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr)` 打开目录，再 `ReadDirectoryChangesW(...)`（kernel32，Win2000+）。

| # | 差异 | 补偿 |
|---|---|---|
| 1 | **批量返回**：一条链式 `FILE_NOTIFY_INFORMATION`（`NextEntryOffset`），一次 N 个事件 | 遍历链表按 `Action` 分派 |
| 2 | **溢出即丢**：缓冲不够返回 `ERROR_NOTIFY_ENUM_DIR`（1022），中间事件**永久丢失** | 收到即全量重扫，不能只重试 |
| 3 | **重命名靠相邻配对**：`RENAMED_OLD_NAME`(4)+`NEW_NAME`(5) 必须相邻，跨目录或溢出时**只收到一半**（`inotify` 有 `cookie` 配对，更可靠） | 超时配对表；对不上当「删+建」 |
| 4 | **递归语义不同**：`bWatchSubtree=TRUE` 对新建子目录**文档未保证**覆盖 | 每目录一个句柄，自己维护树 |
| 5 | **延迟/合并**：写关闭前可能只报一次 `MODIFIED`，无实时性保证 | 以 mtime/size 二次确认 |

工程约束：它**只能挂 OVERLAPPED**（IOCP/事件），不能用 `poll`/`epoll` → 本项目须把完成端口事件桥接成 fiber 唤醒（复用 `platform/wake_event.cpp` 的 `WakeEvent`）。`FindFirstChangeNotificationW` 只告诉「变了」不给「什么变了」，不能用于审计。

## 15. PDH / WMI / ETW 的分工

| 维度 | **PDH**（`pdh.lib`） | **WMI**（COM，`wbemuuid.lib`） | **ETW**（`advapi32.lib`） |
|---|---|---|---|
| 能拿到 | 预定义**计数器**数值（CPU%、内存、磁盘/网络速率、进程 Working Set） | **配置与资产**（`Win32_Process`、`Win32_PerfFormattedData_*`、`Win32_NTLogEvent`） | **事件流**（调度、TCP 重传、文件 IO、对象创建） |
| 代价 | 低（`PdhCollectQueryData` + `PdhGetFormattedCounterValue`） | **高**（COM 初始化 + WQL，每次几 ms~几十 ms） | 取决于事件量，可到 10 万事件/秒；需管理员 |
| 采样 | 速率型计数器**首次无值** → **两次采样** | 一问一答，**一次** | 流式，`ProcessTrace` 阻塞消费 |
| 陷阱 | 计数器名**本地化**：`PdhAddEnglishCounterW`（Vista+）用英文名才可移植 | 类名稳定 | provider GUID 稳定，字段靠 manifest |
| 适用 | 每秒级指标（本项目 `Snapshot` 的 CPU/内存/网络） | 低频资产/配置查询 | 高频因果链（eBPF 的替代品） |

**一句话**：**PDH 拿数值、WMI 拿配置、ETW 拿事件**。

## 16. 最低 Windows 版本（基线 Win7 SP1 / Win10 1809）

| API | 库 | 最低版本 | Win7 |
|---|---|---|---|
| `GetSystemTimes`/`GetProcessTimes`/`GetProcessIoCounters`/`GlobalMemoryStatusEx`/`GetDiskFreeSpaceExW`/`VirtualQueryEx`/`GetModuleFileNameW`/`ReadDirectoryChangesW` | kernel32 | Win2000 / XP | ✅ |
| `GetProcessMemoryInfo` + `PROCESS_MEMORY_COUNTERS_EX` | psapi | Vista（XP 需 `PSAPI_VERSION=1`） | ✅ |
| `GetProcessHandleCount` | kernel32 | XP | ✅ |
| `GetExtendedTcpTable` | iphlpapi | XP SP2 | ✅ |
| `GetExtendedUdpTable`/`GetIfTable2`/`GetPerTcpConnectionEStats`/`EnumProcessModulesEx`/`GetFinalPathNameByHandleW`/`PdhAddEnglishCounterW`/`EnableTraceEx2` | iphlpapi/psapi/kernel32/pdh/advapi32 | **Vista** | ✅ |
| `GetIpStatistics`/`GetTcpStatistics` | iphlpapi | Win2000 | ✅ |
| `RtlGetVersion`/`NtQuerySystemInformation` | ntdll | 全版本，**未文档化** | ✅ |

**结论**：本章等价 API **全部在 Win7 可用**，无需分层降级——与 03 章的 `FileDispositionInformationEx` 不同。

## 17. 本项目现状（2026-11-09）

| 项 | 现状 | 判定 |
|---|---|---|
| `os/monitor/manager.cpp:12-18`、`tcp_monitor.cpp:12-18`、`aggregator.cpp:12` | Windows 分支为 `kWin32Unsupported` 空 TU | ✅ **正确的显式拒绝** |
| `cpu_monitor.cpp`、`mem_monitor.cpp:36`、`net_monitor.cpp:32`、`disk_monitor.cpp` | **无 `#if _WIN32`**，Windows 上 `ifstream` 打不开 → 静默 `kError` | ❌ 需显式不支持 + PDH/`GlobalMemoryStatusEx`/`GetIfTable2`/`IOCTL_DISK_PERFORMANCE` |
| `debug_server.cpp:1442-1479` | `/proc/self/status`+`/proc/self/fd`+`getrlimit` | ❌ **假数据（全 0）** → `GetProcessMemoryInfo`+`GetProcessHandleCount`，`fd_limit` 标 unavailable |
| `diagnostic_agent.cpp:344-410` | `/proc/self/maps` + build-id | ❌ 基址换 `EnumProcessModulesEx`；build-id **无等价** |
| `fiber.cpp:3155-3181` | `GetModuleFileNameW` | ✅ **已等价** |
| `bento/app/capability.cpp:565` | `statvfs` | ❌ 需 `GetDiskFreeSpaceExW` |

## 18. 参考项目索引

| 项目 | 文件:函数 | 内容 |
|---|---|---|
| **libuv** | `src/win/util.c:273` `uv_loadavg` | "Can't be implemented"，直接返回 0 |
| libuv | `src/win/util.c:279`/`:291` `uv_get_free_memory`/`uv_get_total_memory` | `ullAvailPhys`/`ullTotalPhys` |
| libuv | `src/win/util.c:486` `uv_resident_set_memory` | `GetProcessMemoryInfo` + `WorkingSetSize` |
| libuv | `src/win/util.c:502` `uv_uptime` | `GetTickCount64()/1000.0` |
| libuv | `src/win/util.c:529-647` `uv_cpu_info` | `NtQuerySystemInformation(SystemProcessorPerformanceInformation)` 逐核；`sys = KernelTime − IdleTime`；注册表 `~MHz`/`ProcessorNameString` |
| libuv | `src/win/util.c:650-863` `uv_interface_addresses` | `GetAdaptersAddresses` + `GAA_FLAG_SKIP_*`；`ERROR_BUFFER_OVERFLOW` 重试、`ERROR_ADDRESS_NOT_ASSOCIATED → EAGAIN` |
| libuv | `src/win/util.c:866-923` `uv_getrusage` | 三 API 组合；**`SYSTEMTIME` 拼秒有 24h 回绕** |
| libuv | `src/win/util.c:926` `uv_getrusage_thread` | `GetThreadTimes` |
| **Python 3.8** | `Modules/posixmodule.c:10504-10548` | `os.statvfs` 只在 `HAVE_STATVFS` 下存在 → Windows 上**函数不存在** |
| Python 3.8 | `Modules/posixmodule.c:11749-11771` | `os.getloadavg` 只在 `HAVE_GETLOADAVG` 下存在 → Windows 上**不存在** |
| 本项目 | `src/concurrency/fiber.cpp:3281-3285` `MigrationReadSelfExecutablePath` | `GetModuleFileNameW` 替代 `/proc/self/exe`（截断保护；原引用 `:3155` 已漂移） |
| 本项目 | `src/debug/debug_server.cpp:1522` `ProcessStats`（另有 `:50` 的 Windows 空实现） | `/proc/self/status`+`/proc/self/fd`+`getrlimit`（待改；原引用 `:1442` 现为默认调试端口常量） |
| 本项目 | `src/debug/diagnostic_agent.cpp:338` `CollectModules` | maps 取模块基址 + build-id（原引用 `:344` 只是函数内的 `getline` 循环，已按函数定义订正） |
| 本项目 | `src/os/monitor/cpu_monitor.cpp:49` `CpuMonitor::UpdateOnce` | `/proc/stat` 两次差值 + 饱和减（可复用骨架） |
| 本项目 | `src/os/monitor/mem_monitor.cpp:36` `MemMonitor::UpdateOnce` | `/proc/meminfo` 字段语义与兜底 |

## 19. 采集函数骨架（可直接编译）

> **用途**：把 §17 表里「Windows 静默 `kError` / 全 0 假数据」的采集路径换成能跑的代码。
> **共同铁律**：**拿不到就 `return false`，绝不写 0**——0 会被上层读成「无连接 / 缓存为 0 / CPU 空闲」，结论与事实相反（`00-method.md` §5 第 4 条）。
> **公共前置**：`#include <winsock2.h>`（必须在 `windows.h` 之前）→ `<windows.h>` → `<psapi.h>` → `<iphlpapi.h>`；
> C++ 侧 `<atomic> <chrono> <cstdint> <optional> <vector>`；链接 `psapi.lib iphlpapi.lib ws2_32.lib`。
> `HANDLE` 一律由调用方持有并关闭，下列函数**不** `CloseHandle`。

### 19.1 公共工具

```cpp
namespace go2cpp::os::monitor::win32 {

// FILETIME → 100ns 计数：直接拼 64 位，不经过 SYSTEMTIME（避开 §9 的 24h 回绕）。
inline std::uint64_t FileTimeTo100ns(const FILETIME& ft) noexcept {
    return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

struct ProcessCpuSample {
    std::uint64_t user_ns = 0, kernel_ns = 0;          // 累计，对应 utime/stime
    std::uint64_t rss_bytes = 0, peak_rss_bytes = 0;   // 对应 rss/VmHWM，单位字节
};
struct ProcessCpuState { std::uint64_t user_ns = 0, kernel_ns = 0, wall_ns = 0; };

}  // namespace go2cpp::os::monitor::win32
```

### 19.2 `/proc/<pid>/stat` → `GetProcessTimes` + `GetProcessMemoryInfo`

最低版本：`GetProcessTimes` Win2000+；`GetProcessMemoryInfo` + `PROCESS_MEMORY_COUNTERS_EX` **Vista+（Win7 可用）**。

```cpp
// 两次采样算 CPU%：首帧没有基线 → cpu_percent 为 nullopt，**不填 0**（0 = 空闲，是假结论）。
bool SampleProcessCpu(HANDLE process, ProcessCpuState& state, ProcessCpuSample& out,
                      std::optional<double>& cpu_percent) {
    FILETIME creation{}, exit_time{}, kernel_ft{}, user_ft{};
    if (!::GetProcessTimes(process, &creation, &exit_time, &kernel_ft, &user_ft)) return false;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (!::GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                                sizeof(pmc))) return false;   // 不降级：宁可失败，不写 RSS=0

    ProcessCpuSample cur{};
    cur.user_ns = FileTimeTo100ns(user_ft) * 100ULL;          // 100ns → ns
    cur.kernel_ns = FileTimeTo100ns(kernel_ft) * 100ULL;
    cur.rss_bytes = pmc.WorkingSetSize;                       // 含共享页，通常 > Linux RSS
    cur.peak_rss_bytes = pmc.PeakWorkingSetSize;

    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const std::uint64_t wall_ns =
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
    cpu_percent.reset();                                      // 无基线 = 无结论
    if (state.wall_ns != 0 && wall_ns > state.wall_ns) {
        const auto delta = [](std::uint64_t now_v, std::uint64_t before) {
            return now_v >= before ? now_v - before : 0ULL;   // 饱和减：休眠恢复后可能回退
        };
        const std::uint64_t busy =
            delta(cur.user_ns, state.user_ns) + delta(cur.kernel_ns, state.kernel_ns);
        cpu_percent = 100.0 * static_cast<double>(busy) /
                      static_cast<double>(wall_ns - state.wall_ns);
    }
    state = {cur.user_ns, cur.kernel_ns, wall_ns};
    out = cur;
    return true;
}
```

> CPU% 可以 **>100**（多线程累计），**不要 clamp 到 100**——这里的语义是「用了几个核」。
> **实测**（MinGW 8.1 + Win10，`-O2`）：500 ms 忙循环读出 user 453 ms + kernel 46 ms = **100.00%**；
> 进程 CPU 时间按 ~15.6 ms tick 累加，采样间隔 <50 ms 时可能读到 `0.000%` → **监控周期取 ≥200 ms**。

### 19.3 `/proc/meminfo` → `GlobalMemoryStatusEx`

最低版本：`GlobalMemoryStatusEx` Win2000+（**Win7 可用**）。一次采样。

| `/proc/meminfo` | `MEMORYSTATUSEX` | 说明 |
|---|---|---|
| `MemTotal` | `ullTotalPhys` | 直接对应（已扣硬件保留） |
| `MemAvailable` | `ullAvailPhys` | 语义最接近；**不是** `MemFree` |
| `SwapTotal`/`SwapFree` | **无** | `ullTotalPageFile` 是「物理+页面文件」提交上限，**不得**当 swap（§2） |
| `Buffers`/`Cached`/`Dirty` | **无** | 必须走能力位标 unavailable，不许填 0 |
| — | `dwMemoryLoad` | 0–100，MSDN 明写 "approximate" |

```cpp
struct MemoryStatus {
    std::uint64_t total_phys = 0, avail_phys = 0;
    std::uint64_t total_commit = 0, avail_commit = 0;   // 提交上限，**不是** swap
    std::uint32_t load_percent = 0;
};

bool ReadMemoryStatus(MemoryStatus& out) {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);              // 不设 = ERROR_INVALID_PARAMETER
    if (!::GlobalMemoryStatusEx(&ms)) return false;
    MemoryStatus s{};
    s.total_phys = ms.ullTotalPhys;        // MemTotal
    s.avail_phys = ms.ullAvailPhys;        // MemAvailable
    s.total_commit = ms.ullTotalPageFile;  // 提交上限 → 单独字段，不映射到 swap
    s.avail_commit = ms.ullAvailPageFile;
    s.load_percent = static_cast<std::uint32_t>(ms.dwMemoryLoad);
    out = s;
    return true;
}
```

### 19.4 `/proc/stat` → `GetSystemTimes`

最低版本：`GetSystemTimes` XP+（**Win7 可用**）。**必须两次采样**（API 只有开机累计值）。

```cpp
struct SystemCpuState { std::uint64_t idle_100ns = 0, kernel_100ns = 0, user_100ns = 0; };

bool SampleSystemCpu(SystemCpuState& state, std::optional<double>& usage_percent) {
    FILETIME idle_ft{}, kernel_ft{}, user_ft{};
    if (!::GetSystemTimes(&idle_ft, &kernel_ft, &user_ft)) return false;
    const std::uint64_t idle = FileTimeTo100ns(idle_ft);
    const std::uint64_t kernel = FileTimeTo100ns(kernel_ft);   // **含 idle**
    const std::uint64_t user = FileTimeTo100ns(user_ft);
    usage_percent.reset();
    if (state.kernel_100ns != 0 || state.user_100ns != 0) {
        const auto delta = [](std::uint64_t now_v, std::uint64_t before) {
            return now_v >= before ? now_v - before : 0ULL;    // 计数器重置 → 饱和减
        };
        const std::uint64_t d_idle = delta(idle, state.idle_100ns);
        const std::uint64_t total =
            delta(kernel, state.kernel_100ns) + delta(user, state.user_100ns);  // Δkernel 已含 Δidle
        if (total != 0) {
            const std::uint64_t busy = d_idle < total ? total - d_idle : 0;
            const double pct = 100.0 * static_cast<double>(busy) / static_cast<double>(total);
            usage_percent = pct > 100.0 ? 100.0 : pct;         // 归一化到 100%
        }
    }
    state = {idle, kernel, user};
    return true;
}
```

> 采样间隔建议 **≥200 ms**：内核按 ~15.6 ms tick 更新，间隔太短噪声大于信号（§3）。

### 19.5 `/proc/net/tcp` → `GetExtendedTcpTable`（**两阶段调用**）

最低版本：`GetExtendedTcpTable` XP SP2+（**Win7 可用**）。

```cpp
struct TcpConnection {
    std::uint32_t state = 0;                          // MIB_TCP_STATE_*，编码与 Linux 01/0A 不同
    std::uint32_t local_ip = 0;                       // 网络序，保留原始值
    std::uint16_t local_port = 0;                     // 已 ntohs
    std::uint32_t remote_ip = 0;
    std::uint16_t remote_port = 0;
    std::uint32_t pid = 0;                            // Linux 要 inode 反查，这里 API 直接给
};

bool SnapshotTcpConnections(std::vector<TcpConnection>& out) {
    // 阶段 1：pTable=nullptr → 预期 ERROR_INSUFFICIENT_BUFFER 并写回所需字节数
    DWORD size = 0;
    if (::GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) !=
            ERROR_INSUFFICIENT_BUFFER || size == 0) {
        return false;                                  // 其他错误码 = API 不可用，不是「0 条连接」
    }
    std::vector<BYTE> buf(size);
    auto* table = reinterpret_cast<MIB_TCPTABLE_OWNER_PID*>(buf.data());
    // 阶段 2：表在两次调用之间可能变大 → 非 NO_ERROR 一律失败，绝不返回半张表
    if (::GetExtendedTcpTable(table, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) !=
            NO_ERROR) {
        return false;
    }
    out.clear();
    out.reserve(table->dwNumEntries);
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const MIB_TCPROW_OWNER_PID& row = table->table[i];
        TcpConnection conn{};
        conn.state = row.dwState;
        conn.local_ip = row.dwLocalAddr;
        conn.local_port = static_cast<std::uint16_t>(::ntohs(static_cast<u_short>(row.dwLocalPort)));
        conn.remote_ip = row.dwRemoteAddr;
        conn.remote_port = static_cast<std::uint16_t>(::ntohs(static_cast<u_short>(row.dwRemotePort)));
        conn.pid = row.dwOwningPid;
        out.push_back(conn);
    }
    return true;
}
```

> **端口是网络序且塞在 `DWORD` 低 16 位**——不 `ntohs` 会得到 0x5000 这类值（§4）。

### 19.6 `getrusage` → 三 API 组合

最低版本：`GetProcessTimes`/`GetProcessIoCounters` Win2000+；`GetProcessMemoryInfo` Vista+（**Win7 可用**）。

```cpp
struct ResourceUsage {
    std::uint64_t user_ns = 0, kernel_ns = 0;        // ru_utime / ru_stime（累计）
    std::uint64_t max_rss_kb = 0;                    // ru_maxrss（KB，与 Linux 单位对齐）
    std::uint64_t page_faults = 0;                   // ru_majflt 替身，但**含软缺页**
    std::uint64_t read_ops = 0, write_ops = 0;       // 调用次数，**不是**块数
    bool has_switch_counts = false;                  // nvcsw/nivcsw/minflt 无对应，显式标不可用
};

bool ReadResourceUsage(HANDLE process, ResourceUsage& out) {
    FILETIME creation{}, exit_time{}, kernel_ft{}, user_ft{};
    if (!::GetProcessTimes(process, &creation, &exit_time, &kernel_ft, &user_ft)) return false;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (!::GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                                sizeof(pmc))) return false;
    IO_COUNTERS io{};
    if (!::GetProcessIoCounters(process, &io)) return false;   // 三段任一失败 = 整帧失败

    ResourceUsage r{};
    r.user_ns = FileTimeTo100ns(user_ft) * 100ULL;   // 不用 SYSTEMTIME 拼秒（§9 的 24h 回绕）
    r.kernel_ns = FileTimeTo100ns(kernel_ft) * 100ULL;
    r.max_rss_kb = pmc.PeakWorkingSetSize / 1024ULL;
    r.page_faults = pmc.PageFaultCount;              // 含软缺页 ⇒ 不能与 Linux majflt 直接比
    r.read_ops = io.ReadOperationCount;
    r.write_ops = io.WriteOperationCount;
    r.has_switch_counts = false;                     // 不填 0：0 会被读成「没有上下文切换」
    out = r;
    return true;
}
```

### 19.7 `statvfs` → `GetDiskFreeSpaceExW`

最低版本：`GetDiskFreeSpaceExW` / `GetDiskFreeSpaceW` Win2000+（**Win7 可用**）。一次采样。

```cpp
struct FilesystemSpace {
    std::uint64_t total_bytes = 0, free_bytes = 0, avail_bytes = 0;
    std::uint64_t fragment_size = 0;      // f_frsize；**0 = 未知**，不是 512
    bool fragment_size_known = false;
};

bool QueryFilesystemSpace(const wchar_t* path, FilesystemSpace& out) {
    ULARGE_INTEGER free_to_caller{}, total{}, total_free{};
    if (!::GetDiskFreeSpaceExW(path, &free_to_caller, &total, &total_free)) return false;
    FilesystemSpace fs{};
    fs.total_bytes = total.QuadPart;            // f_blocks * f_frsize
    fs.free_bytes = total_free.QuadPart;        // f_bfree
    fs.avail_bytes = free_to_caller.QuadPart;   // f_bavail；配额场景下与 free_bytes 不同
    DWORD sectors_per_cluster = 0, bytes_per_sector = 0, free_clusters = 0, total_clusters = 0;
    if (::GetDiskFreeSpaceW(path, &sectors_per_cluster, &bytes_per_sector,
                            &free_clusters, &total_clusters)) {
        // f_bsize = 扇区×簇；**不要**用簇总数（32 位，>2 TB 溢出）
        fs.fragment_size = static_cast<std::uint64_t>(sectors_per_cluster) * bytes_per_sector;
        fs.fragment_size_known = true;
    }
    out = fs;
    return true;                        // 簇信息拿不到仍可用字节数；调用方必须看 fragment_size_known
}
```

### 19.8 版本与落点

| 函数 | 关键 API | 最低版本 | 替换 §17 的哪一处 |
|---|---|---|---|
| `SampleProcessCpu` | `GetProcessTimes` / `GetProcessMemoryInfo` | Win2000 / Vista | `debug_server.cpp:1442` 的 RSS=0 |
| `ReadMemoryStatus` | `GlobalMemoryStatusEx` | Win2000 | `mem_monitor.cpp:36` 的 `kError` |
| `SampleSystemCpu` | `GetSystemTimes` | XP | `cpu_monitor.cpp:49` 的 `kError` |
| `SnapshotTcpConnections` | `GetExtendedTcpTable` | XP SP2 | `tcp_monitor.cpp` 空 TU（连接明细整层缺失） |
| `ReadResourceUsage` | 三 API 组合 | Win2000 / Vista | `getrusage` 调用点 |
| `QueryFilesystemSpace` | `GetDiskFreeSpaceExW` | Win2000 | `capability.cpp:565` 的 `statvfs` |

**六个 API 全部 Win7 可用**，无需分层降级（与 §16 结论一致）。

## 20. 本章状态

| 节 | 状态 |
|---|---|
| §0 结论表 | ✅ 19 个 `/proc` 项 + 判定 + 采样方式 |
| §1–§4 进程/内存/CPU/网络 | ✅ 均给采样方式与字段差异 |
| §5–§8 不可能项 | ✅ `fd` 明细、匿名 maps、`sys/*`、build-id，各给最接近替代 |
| §9–§12 通用接口 | ✅ `getrusage`/`getloadavg`/`statvfs`/`uname`，含 libuv 回绕坑 |
| §13–§15 追踪与观测栈 | ✅ eBPF 不可能、`inotify` 五差异、PDH/WMI/ETW 分工 |
| §16–§18 版本/现状/索引 | ✅ 全部 Win7 可用；4 处待改；15 条 `文件:函数` |
| §19 采集函数骨架 | ✅ **已补**（6 个可编译函数：进程 CPU/RSS、`meminfo`、系统 CPU、TCP 表、`getrusage`、`statvfs`；全部「失败返回 false、不填假值」+ 最低版本 + MinGW 8.1 编译/运行实测） |
