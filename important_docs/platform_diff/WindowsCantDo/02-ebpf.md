# 02 · eBPF / kprobe（内核态可编程探针）

> **决策**：**返回错误**（不做空接口）；所有探针入口在 Windows 返回 `ErrorCode::kPlatformUnsupported` + log。
> **关联**：[Q09](../../platform_diff_P0_questions/Q09-ebpf.md)、`../09-diagnostics.md` §13、`../13-equivalence-matrix.md`
## 1. 能力是什么（Linux 语义）

- 用户态 `bpf(BPF_PROG_LOAD)` 把**受限字节码**装进内核（校验器保证无环、有界、栈 ≤512 B），再挂到 hook：
  `kprobe/kretprobe`（任意内核函数，含未导出符号，靠 kallsyms）、`tracepoint`（预定义稳定点）、
  `tc`/`XDP`（网络路径）、`uprobe`（用户态函数）。
- 程序**在内核里执行**并读写 map（`HASH`/`ARRAY`/`LRU_HASH`/`RINGBUF`）；用户态用 `BPF_MAP_LOOKUP_ELEM` 读快照。
  **关键差别：聚合发生在内核**，用户态只读结果，高频路径上没有「事件拷贝到用户态」的成本。
- 可写测试的边界：加载非法程序 → 校验器拒绝（`EACCES`）而不是崩内核；`SEC("kprobe/vfs_read")` 挂上后
  每次 `read` 触发，map 计数单调增；`BPF_F_STRICT_ALIGNMENT` 之类不需要业务关心。
- 本项目用法：`bpf/` 下 6 个 `.bpf.c`（syscall/sched/futex/fileio/tcp/net_stats），共 **49 处 `SEC()`**。
## 2. 为什么 Windows 没有（API 层证据）

- **没有 eBPF VM，也没有「加载受限内核程序」的公开 API**。`NtLoadDriver` 只能加载**签名的完整内核驱动**
  （管理员 + 驱动签名 + 测试签名模式/证书），不是「校验器保证安全的小程序」；`eBPF for Windows` 是第三方驱动，不是 OS 组件。
- **ETW 是事件日志，不是探针**：provider 在编译期用 manifest 声明事件 ID，运行时 `EventRegister`/`EventWrite` 写事件；
  消费者用 `OpenTrace`/`ProcessTrace`（advapi32，Win2000+）按 **provider GUID + 事件 ID** 订阅**已注册**的内容。
  不能在任意内核函数上挂钩子，也不能在内核内做自定义聚合——事件必须拷到用户态再算。
- kprobe 无等价物：`Microsoft-Windows-Kernel-File`、`TCPIP` 覆盖的是**预定义**事件点，不是「任意函数」；
  per-connection RTT 只有采样事件，没有直方图；内核 logger 还需管理员 + `SeSystemProfilePrivilege`。
## 3. 工业库怎么做（版本 + `文件:函数`，均已 read 确认）

| 项目 | 版本 | 它怎么做 | 评价 |
|---|---|---|---|
| **libuv** | 1.53.0 | 不做内核探针。事件循环指标走 `include/uv.h:1406 uv_metrics_s`（`loop_count`/`events`/`events_waiting`）+ `uv_metrics_info()`（L1414）、`uv_metrics_idle_time()`（L1415）——**纯用户态计数** | 证明「库层观测 = 用户态计数器」，拿不到 syscall/futex 维度 |
| **curl** | 8.5.0 | 不做探针。能力缺失的表达方式是 `CURLE_NOT_BUILT_IN`：`lib/asyn-ares.c:Curl_set_dns_servers`（L832，L835）、`Curl_set_dns_interface`（L891，L907）、`Curl_set_dns_local_ip4`（L911，L936）、`Curl_set_dns_local_ip6`（L940，L965） | **正面例子**：能力不存在就返回专用错误码，而不是「返回空数据、让调用方以为没有事件」——正是 `kPlatformUnsupported` 的工业先例 |
| **CPython** | 3.8.2 | 无 eBPF（全树 grep `eBPF|bpf_probe|kprobe` 0 命中）；高精度计时走 `Python/pytime.c:_PyTime_GetPerfCounter`（L981，`QueryPerformanceCounter`） | 用户态计时是唯一可移植手段，给不出内核路径延迟 |
## 4. 本项目的处理（用户最终决策：**返回错误**——`kPlatformUnsupported` + log，**不做空接口**）

1. **接口保留、实现为空**：`KernelProbeStart/Stop/Read`（或现有 6 个 monitor 的统一入口）在 Windows 上
   `LOG_ERROR` 后返回 `kPlatformUnsupported`；**返回空 vector/空 map 是禁止的**——那等于告诉 UI「没有事件」；
2. **已落地（2026-11-11 核对）**：两种混用已统一——`src/os/monitor/tcp_monitor.cpp:12-56` 的 Windows 分支不再空 TU，每个入口构造 `PlatformAbilityError` 并把 `Message()` 写进 `reason()`（`:46-47` 有 `static_assert(!supports_kernel_probe())`）；`aggregator.cpp:17`/`manager.cpp:17` 只保留 `kWin32Unsupported` 常量作编译期开关；原引用的 `net_ebpf_monitor.cpp:440`「built without libbpf」串已不在该行（`:440` 现为 Stop() 的 detach 文案）。当时方案：
   与 `net_ebpf_monitor.cpp:440` 的「built without libbpf」错误串，改为**同一条**能力位 + 错误码路径；
3. 能力位 `supports_kernel_probe() == false`，UI 显示「该平台无内核探针」；
4. ETW 只作 **opt-in 插件**（默认不编、运行时开关），只做 `tcp_retransmit`/`fileio` 两个只读视图，明确标注
   「采样式、非直方图」，**不冒充** `tcp_monitor`；`QueryThreadCycleTime`（Vista+，Win7 ✅）只作 CPU 热点补充，走独立 API。
## 5. 上层怎么感知

- 返回值：`ErrorCode::kPlatformUnsupported`，`PlatformAbilityError("ebpf")`；
- 能力位：`supports_kernel_probe() == false`（UI 用这个，不是靠 errno 猜）；
- 日志：每次 probe 启动/读取尝试一条 `LOG_ERROR`（含 monitor 名、`platform=win32`）；
- `GO2CPP_PLATFORM_ABILITY_LOG_ONLY=1`：log 后返回空快照 + `available=false` 标记（**不是**空数据假装成功）。
## 6. 对用户的影响

- Windows 诊断面板缺四类：**syscall 延迟直方图 / futex 争用 / TCP 重传 / 文件 IO 延迟**；
  `DebugTooling` 对应视图必须显示「不支持（Windows）」而不是空白；
- 这不是「少几个数字」：同样指标在用户态重算，高频 syscall 事件量可达 10 万/秒，全部拷到用户态会拖慢被测进程——
  所以**不能用「用户态硬凑」冒充等价**；
- 排障路径改变：Windows 上只能靠 ETW 插件（需管理员）+ 用户态采样，精度与粒度都低于 Linux。
## 7. 验证方式（证明「确实不支持」，不是「实现错了」）

| 断言 | 期望 | 为什么能区分 |
|---|---|---|
| `supports_kernel_probe()` | `false`（两个平台分别断言） | 若 Windows 返回 true，是能力位写错，不是「功能没生效」 |
| 每个 probe 入口（6 个 monitor） | 均返回 `kPlatformUnsupported`，**类型不是空容器** | 防「返回空 = 没事件」的假成功；用类型/枚举断言，不用 size()==0 |
| 6 个入口的返回是否**一致** | 全部同一个码、同一条日志格式 | 这条专门抓现有「空 TU + 错误串」混用 |
| UI 层 | 拿到的是「不支持」枚举，不是 `available=false` 的空数据 | 区分「没数据」与「不支持」是 Q09 的核心诉求 |
| Linux 对照 | 探针挂上后计数单调增（不需要 root 的部分用 `tracepoint`） | 证明测试本身有效 |
| ETW 插件 | 默认构建产物中**不存在**（`dumpbin /imports` 无 `tdh.dll`/`advapi32` 新增依赖） | 证明它真是 opt-in，没偷偷进默认依赖 |
