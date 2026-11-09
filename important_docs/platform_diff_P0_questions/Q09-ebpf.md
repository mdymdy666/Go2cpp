# Q09 · eBPF / kprobe（内核态可编程探针）

> 索引见 [README](README.md)。`platform_diff/09-diagnostics.md` §13 已判「不可能」；
> 本文补工业实现证据，并把「Windows 上观测栈降级到什么程度」变成可选决策。

## Linux 语义（精确定义）

- 用户态 `bpf(BPF_PROG_LOAD)` 把**受限字节码**装进内核（校验器保证无环、有界、栈 ≤512B），再挂到 hook：
  `kprobe/kretprobe`（任意内核函数入口/返回，含未导出符号，靠 kallsyms）、`tracepoint`（预定义稳定点）、
  `tc`/`XDP`（网络路径）、`uprobe`（用户态函数）。
- 程序**在内核里执行**并读写 map（`HASH`/`ARRAY`/`LRU_HASH`/`RINGBUF`）；用户态用 `BPF_MAP_LOOKUP_ELEM` 读快照。
  关键差别：**聚合发生在内核**，用户态只读结果，高频路径上没有「事件拷贝到用户态」的成本。
- 本项目实际用法（`bpf/` 下 6 个 `.bpf.c` + `monitor_hist.h`，共 49 处 `SEC()`）：

  | 文件 | hook |
  |---|---|
  | `syscall_latency.bpf.c` | `tracepoint/raw_syscalls/sys_enter`、`sys_exit`，`ARRAY[512]` 统计 + 对数直方图 |
  | `sched_latency.bpf.c` | `tracepoint/sched/sched_wakeup`、`sched_switch` |
  | `futex_latency.bpf.c` | `tracepoint/syscalls/sys_enter_futex`、`sys_exit_futex` |
  | `fileio_monitor.bpf.c` | `kprobe/kretprobe`：`vfs_read`/`vfs_write`/`vfs_readv`/`vfs_writev`/`io_read`/`io_write` |
  | `tcp_monitor.bpf.c` | `tracepoint/tcp/tcp_retransmit_skb`、`tcp_probe` |
  | `net_stats.bpf.c` | 两个 `SEC("tc")` |

## Windows 为什么没有（API 层证据）

- **没有 eBPF VM，也没有「加载受限内核程序」的公开 API**。`NtLoadDriver` 只能加载**签名的完整内核驱动**（管理员 + 驱动签名 + 测试签名模式/证书），不是「校验器保证安全的小程序」；`eBPF for Windows` 是第三方驱动，不是 OS 组件。
- **ETW 是事件日志，不是探针**：provider 在编译期用 manifest 声明事件 ID，运行时 `EventRegister`/`EventWrite` 写事件；消费者用 `OpenTrace`/`ProcessTrace`（advapi32，Win2000+）按 **provider GUID + 事件 ID** 订阅**已注册**的内容。不能在任意内核函数上挂钩子，也不能在内核内做自定义聚合 —— 事件必须拷到用户态再算。
- kprobe 的等价物不存在：`Microsoft-Windows-Kernel-File`、`Kernel-Processor-Power`、`TCPIP` 覆盖的是**预定义**事件点，不是「任意函数」；per-connection RTT 只有 `TcpConnectionRundown` 与采样事件，没有直方图。
- 内核 logger 需要管理员 + `SeSystemProfilePrivilege`（`09-diagnostics.md:192` 已记）。

## 查过的工业实现（版本 + 文件:函数，均已 read 确认）

| 项目 | 版本 | 它怎么做 | 为什么不能用于本项目 |
|---|---|---|---|
| libuv | 1.53.0 | 不做内核探针；事件循环指标走 `include/uv.h:1406 uv_metrics_s`（`loop_count`/`events`/`events_waiting`）+ `uv_metrics_info()`（L1414）、`uv_metrics_idle_time()`（L1415）—— **纯用户态计数** | 证明「库层观测 = 用户态计数器」；但拿不到 syscall/futex 维度 |
| CPython | 3.8.2 | 无 eBPF（`grep -E "eBPF|bpf_probe|kprobe"` 全树 0 命中；含 `bpf` 字样的 6 个文件是 `bdb.py`/`random.py` 等无关命中）；高精度计时走 `Python/pytime.c:_PyTime_GetPerfCounter`（L981 `QueryPerformanceCounter`）与 `_PyTime_GetSystemClock`（L661 `GetSystemTimeAsFileTime`） | 用户态计时是唯一可移植手段，无法给出内核路径延迟 |
| curl | 8.5.0 | 无 eBPF；观测靠应用层回调：`lib/sendf.c:Curl_debug`（L655）+ `CURLOPT_DEBUGFUNCTION` | 回调只能在用户态埋点，看不到内核重传/调度 |
| libevent | 2.1.8-stable | 无 eBPF；`evutil.c:2404` 用 `evutil_gettimeofday` 做用户态计时 | 同上 |

## 尝试过的替代方案（以及为什么不够）

| 方案 | 能做到什么 | 缺什么 | 结论 |
|---|---|---|---|
| ETW 订阅（`Kernel-File`/`TCPIP`/`Kernel-Processor-Power`） | 调度、文件 IO、TCP 重传的因果链 | 只有预定义 provider；事件全量拷到用户态，开销远大于内核内聚合；需管理员；无直方图 | **部分覆盖** |
| 用户态采样（`QueryThreadCycleTime`，Vista+ / `QueryProcessCycleTime` + 采样栈） | 不需管理员；给出线程 CPU 时间与热点栈 | 采不到 syscall 入口/出口、futex 等待、内核内重传；采样有偏差 | 补充，不能替代 |
| PDH 计数器 | 每秒级数值（CPU/内存/网络速率） | 无因果链、无直方图、无 per-syscall 维度 | 只做大盘 |

## 产品影响

- `src/os/monitor/` 下 6 个 monitor（syscall/sched/futex/fileio/tcp/net）在 Windows 上全部不可用，现有降级是**两种混用**：
  `tcp_monitor.cpp:17`、`aggregator.cpp:17`、`manager.cpp:17` 是 `kWin32Unsupported` 空 TU；
  `net_ebpf_monitor.cpp:440` 则在 `GO2CPP_HAVE_EBPF` 未定义时返回「go2cpp built without libbpf/clang BPF support」。
- 用户可见：Windows 上诊断面板缺「syscall 延迟直方图 / futex 争用 / TCP 重传 / 文件 IO 延迟」四类；`DebugTooling` 对应视图为空。
- 这不是「少几个数字」，而是**没有内核内聚合**：同样指标在用户态重算，开销与精度都不同（高频 syscall 事件量可达 10 万/秒，全部拷到用户态会拖慢被测进程）。

## 需要决策的点

| 选项 | 代价 | 影响面 |
|---|---|---|
| ① **ETW 订阅 + 承认能力缺口** | 需管理员 + `SeSystemProfilePrivilege`；高频事件用户态聚合成本高；只有预定义 provider | 6 个 monitor 中 tcp/fileio 可部分替代；syscall/futex/sched **不可** |
| ② **用户态采样**（`QueryThreadCycleTime` + 采样栈） | 精度低、采不到内核路径、需符号化与栈展开 | 能提供「线程 CPU 热点」，不能提供 syscall 延迟直方图 |
| ③ **不做**（保持空 TU + 能力位） | Windows 无对应观测 | 最小、最诚实，与现有代码一致 |

## 推荐

**③ 为默认（保留显式拒绝）+ ① 做成 opt-in 插件，② 只用于 `DebugTooling` 的 CPU 热点。**

理由：(a) `09-diagnostics.md:195` 已定「不要用 ETW 硬凑半成品」；(b) ETW 只有预定义 provider、需管理员、高频事件必须全量拷到用户态，无法等价替代「内核攒直方图、用户态读快照」；(c) 三种降级混用是当前的真实问题 —— 同一块面板有的返回空、有的返回错误字符串，UI 无法区分「不支持」与「没数据」。

落地：(1) 统一能力位 `supports_kernel_probe() == false`，UI 显示「该平台无内核探针」而不是空白面板；(2) ETW 版只做 `tcp_retransmit` / `fileio` 两个只读视图，标注「采样式、非直方图」，不冒充 `tcp_monitor`；(3) `QueryThreadCycleTime`（Vista+，Win7 ✅）作为 CPU 采样补充，与 eBPF 指标**分开 API**，避免调用方误以为拿到了内核延迟。

**用户最终决策（2026-11-10）**：**返回错误**（`kPlatformUnsupported` + log，**不做空接口**）——所有探针入口返回 `kPlatformUnsupported`（不许返回空数据），能力位 `supports_kernel_probe() == false`；ETW 只作 opt-in 插件、不冒充。详见 [`WindowsCantDo/02-ebpf.md`](../platform_diff/WindowsCantDo/02-ebpf.md)。
