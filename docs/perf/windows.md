# Windows 平台性能基线

> **状态：⚠️ 未测（待测）。本文件 0 个实测数字，不含任何推测数值。**
>
> 当前开发/验证环境是 **Linux（WSL2）**，仓库内没有 Windows 真机、没有 `cl.exe`、
> 也没有可用的 Windows CI runner。因此本文件只写**测量方法**与**预期差异点**，
> 所有性能数字一律标「待测」，等真机跑完后补表格。
>
> **时效（2026-11-26 复核）**：本文无实测数字（全部待测），数据日期 / HEAD / 轮数均缺失；不适用复测；仅方法与预期差异参考，不得引用为性能结论。

---

## 1. 为什么必须单独一份

绝对数字**不能跨平台比较**。即使同一份源码、同一个编译器优化级别，Windows 与
Linux 在下面这些层面就不是同一台「机器」：

| 层面 | Linux（本仓库实测环境） | Windows（待测） | 影响 |
|---|---|---|---|
| IO 多路复用 | `epoll`（就绪通知，用户态自己 `read`/`write`） | IOCP（完成通知，缓冲区必须挂 `OVERLAPPED`） | 事件循环吞吐、每事件系统调用次数、零拷贝策略完全不同 |
| 文件 IO | `O_DIRECT`（缓冲区/偏移/长度对齐块设备） | `FILE_FLAG_NO_BUFFERING`（对齐卷扇区） | 顺序/随机吞吐量级接近，但**对齐失败的行为不同**（EINVAL vs ERROR_INVALID_PARAMETER） |
| 虚拟内存 | `mmap`（匿名页首次触碰才分配，overcommit） | `VirtualAlloc`（`MEM_RESERVE` + `MEM_COMMIT`，提交即计费） | 分配器/Arena 扩容的绝对延迟、提交失败时机不同 |
| 默认分配器 | glibc `malloc`（tcache / per-thread arena） | `HeapAlloc`（LFH，低碎片堆） | 小对象分配的 ns 级开销不同 |
| 线程/协程 | `clone` + 自研 fiber 汇编切换 | `CreateThread` + `SwitchToFiber`（或自研） | 创建/切换成本不同 |
| 定时器 | `timerfd` / `clock_nanosleep`（timer slack 默认 50 µs） | `CreateWaitableTimerEx`（高精度需 Win10 1803+ 标志） | 定时任务基准的对齐误差不同 |

所以本目录的口径是：

1. **同一平台内**比「改动前 vs 改动后」；
2. 有对照组的模块报**倍率**（相对同轮对照组），不报绝对吞吐；
3. Windows 数字只与 Windows 数字比，禁止拿 `linux.md` 的 ns 直接对比。

---

## 2. 测量协议（与 `README.md` 完全一致，不因平台放宽）

1. **单样本 100 ms – 1 s**：不够就**循环 N 次**，并在报告里写清 N 的推导；
2. **连续 5 轮**，**CV = std/mean < 5%** 才算稳定；**CV > 20% 说明基准不合格**，
   **必须改基准**（加数据量 / 加轮次 / 换测量点），**不允许靠重跑碰运气**；
3. **绑核** + **低负载门禁**（等价于 Linux `load1 < 1.0`）；
4. 有对照组的模块**优先报倍率**。

---

## 3. 构建：`cl.exe` 精确参数

Linux 侧基线是 `g++ -O2 -std=c++20 -DNDEBUG`（CMake `Release` 再叠加
`GO2CPP_OPT_FLAGS=-O2`）。Windows 侧必须用**语义等价**的一组参数，并在报告里
逐项记录，否则数字不可比。

```bat
:: 以 perf_uncovered 的 json 基准为例（在仓库根目录执行）
cl /nologo /O2 /DNDEBUG /std:c++20 /EHsc /utf-8 /permissive- /W4 ^
   /I include /I third_party /I tests\bench\perf_uncovered ^
   tests\bench\perf_uncovered\bench_json.cpp ^
   /Fe:build-perf\bench_json.exe ^
   /link /LIBPATH:build-perf go2cpp_json.lib go2cpp_error.lib
```

逐项说明（**必须写进报告**）：

| 参数 | 作用 | 与 Linux 侧的对应/差异 |
|---|---|---|
| `/O2` | 最大化速度 | 对应 `-O2`；MSVC 的 `/O2` **隐含 `/Oi`**（intrinsic 展开）与 `/Ot`（偏向速度） |
| `/DNDEBUG` | 关断言 | 对应 `-DNDEBUG` |
| `/std:c++20` | 语言标准 | 对应 `-std=c++20`（perf_uncovered 的口径） |
| `/EHsc` | 异常模型 | 对应 Itanium ABI 异常；**析构/异常路径代码生成不同** |
| `/utf-8` | 源文件与执行字符集 | 避免中文注释/字符串在 GBK 代码页下被误解析 |
| `/permissive-` | 标准一致性 | 更严格的两阶段名字查找；**可能改变重载决议**，需确认与 Linux 构建一致 |
| `/GL` + `/LTCG` | 全程序优化（LTO） | 对应 `-flto`。**默认两侧都关闭**；打开时必须在报告中标注，否则不可比 |
| `/arch:AVX2` | 允许 AVX2 自动向量化 | 对应 `-march=haswell` 等。**默认都不加**（g++ 基线是 `x86-64` = SSE2），加了两侧必须同加 |
| `/MD` | 动态 CRT | 对应动态链接 libstdc++；静态 CRT（`/MT`）会改变分配器与启动成本 |

链接库按模块取（与 `tests/bench/perf_uncovered/README.md` 的 `-l` 列表一一对应）：

| 基准 | 需要链接 |
|---|---|
| `bench_json` | `go2cpp_json.lib`、`go2cpp_error.lib` |
| `bench_io` | `go2cpp_io`、`go2cpp_scheduler`、`go2cpp_fiber`、`go2cpp_context`、`go2cpp_sync`、`go2cpp_error` |
| `bench_relay` | `go2cpp_relay`、`go2cpp_error` |
| `bench_metrics` | `go2cpp_metrics`、`go2cpp_error` |
| `bench_config` | `go2cpp_config`、`go2cpp_log`、`go2cpp_io`、`go2cpp_scheduler`、`go2cpp_fiber`、`go2cpp_context`、`go2cpp_sync`、`go2cpp_error` |
| `bench_arena` | 直接编 `src\storage\arena.cpp`，不额外链接 |

`bench_arena` 在 Windows 上必须单独编 `src\storage\arena.cpp`（CMake 未把它注册
进 bench 列表），命令：

```bat
cl /nologo /O2 /DNDEBUG /std:c++20 /EHsc /utf-8 ^
   /I include /I third_party /I . ^
   tests\bench\perf_uncovered\bench_arena.cpp src\storage\arena.cpp ^
   /Fe:build-perf\bench_arena.exe
```

---

## 4. 计时：`QueryPerformanceCounter`

**不要**用 `GetTickCount`（分辨率 10–16 ms，单样本 100 ms 时误差可达 15%）。
用 QPC：

```cpp
#include <windows.h>

static double NowMs() {
    LARGE_INTEGER counter;
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);  // 进程内缓存一次即可
    QueryPerformanceCounter(&counter);
    return static_cast<double>(counter.QuadPart) * 1000.0 /
           static_cast<double>(frequency.QuadPart);
}
```

要点：

- QPC **单调递增**，不受系统时间调整/时区影响（`steady_clock` 在 MSVC 上就是 QPC
  的封装，两者等价；本项目基准用 `steady_clock`，Windows 侧**不需要改源码**）。
- QPC 频率由内核在启动时测定，规范要求分辨率 < 1 µs；实际机器上通常 100 ns 级。
  报告里要写 `QueryPerformanceFrequency` 的返回值。
- **虚拟化要注意**：Hyper-V / VBS / 部分虚拟机把 TSC 拦截后，QPC 由参考计数器
  提供，跨核一致性没问题，但**相邻两次读数的最小增量可能变大**。若单样本
  接近 100 ms 下界，先打印一次「空循环 1000 次 QPC 差值」确认分辨率。
- 计时窗口只包住被测循环，**不含**建连/预热/结果打印（与 Linux 侧口径一致）。

---

## 5. 绑核：`SetThreadAffinityMask`

```cpp
#include <windows.h>

// 选核前先记录：GetSystemInfo().dwNumberOfProcessors
DWORD_PTR want = static_cast<DWORD_PTR>(1) << core_id;
DWORD_PTR prev = SetThreadAffinityMask(GetCurrentThread(), want);
if (prev == 0) {
    // 失败：GetLastError() 记录到报告，不能静默继续
}
// 验证：连续采样 GetCurrentProcessorNumber()，必须恒等于 core_id
```

注意事项：

- **`SetThreadAffinityMask` 只覆盖当前线程**。基准如果自己起 worker 线程
  （`bench_io` 的 IOManager、`bench_config` 的日志线程），必须把同一个 mask
  下发给每个线程，或在创建线程后立刻设置；否则测到的是「主线程绑核、worker 乱跑」。
- **逻辑处理器 > 64** 时进程在多个 processor group 里，`SetThreadAffinityMask`
  只作用于当前 group；要用 `SetThreadGroupAffinity` 或 CPU Sets。
- **异构核（Intel 12 代+ P/E core、ARM64 big.LITTLE）必须用 CPU Sets**：
  `GetSystemCpuSetInformation` 读出每个逻辑核的 `EfficiencyClass`，再用
  `SetThreadSelectedCpuSets` 选中同 `EfficiencyClass` 的一个核。只按位掩码选，
  可能落到 E-core 上，与 Linux 侧（全大核）不可比。
- 选核策略与 Linux 一致：选**当前最空闲**的核，并记录选择依据
  （Linux 侧读 `/proc/stat` 两秒采样；Windows 侧读 PDH
  `\Processor(N)\% Processor Time` 两秒采样，或 `GetSystemTimes` 全局近似）。

---

## 6. `timeBeginPeriod` 的影响（必须显式决策并记录）

`timeBeginPeriod(1)`（`winmm.lib`）把**系统定时器分辨率**从默认的 ~15.6 ms 提到 1 ms。
它不是 QPC 的精度，而是**睡眠/等待的粒度**：

| 基准类型 | 是否调用 | 理由 |
|---|---|---|
| 纯吞吐（json / metrics / arena / relay / config） | **建议统一开启** | 内部若有无锁重试/短睡眠，1 ms 粒度会改变空转比例；两侧口径要一致 |
| 定时器类（`timer_task_benchmark`、`p0b_sleep_nanos`） | **必须开启** | 默认 15.6 ms 粒度会让 `Sleep(1)` 实际睡 15 ms，测出来的是调度器粒度，不是被测代码 |
| 文件/网络 IO | 按被测语义决定 | IO 完成等待通常不依赖系统 tick；但若基准用 `Sleep` 做 pacing，必须开启 |

执行顺序：`timeBeginPeriod(1)` → 预热 → 计时轮 → `timeEndPeriod(1)`。
报告里要写「是否开启、开启位置」，并且**同一平台的前后对比必须保持同一设置**。

> 已知副作用：1 ms 全局分辨率会让系统 tick 变密，空闲功耗和中断开销上升；
> 对单线程纯计算基准的影响通常在噪声量级，但**不能假设为零**，所以必须记录。
> Linux 侧对应物是 `prctl(PR_SET_TIMERSLACK, 1)`（默认 slack 50 µs），
> 目前 Linux 基线**没有**改 slack，保持默认。

---

## 7. 低负载门禁（等价于 `load1 < 1.0`）

Windows 没有 `loadavg`。用**系统 CPU 利用率**近似，阈值取 10%：

```cpp
// 两次 GetSystemTimes 采样，间隔 2 s，算 idle 增量占比
FILETIME idle1, kernel1, user1, idle2, kernel2, user2;
GetSystemTimes(&idle1, &kernel1, &user1);
Sleep(2000);
GetSystemTimes(&idle2, &kernel2, &user2);
// busy% = 1 - d_idle / (d_kernel + d_user)
```

- 门禁：**`busy% < 10%` 才开跑**；不满足就等，不许「先跑一遍看看」。
- 更严格的做法：按目标核读 PDH `\Processor(N)\% Processor Time`，要求该核 < 5%。
- 同时记录：`GetSystemInfo().dwNumberOfProcessors`、`GetLogicalProcessorInformationEx`
  的物理核/逻辑核拓扑、电源计划、是否有 VBS/Hyper-V 开启。

**无关进程**：文件 IO 基准必须先在「Windows 安全中心 → 病毒和威胁防护 → 排除项」
里把仓库目录与构建目录排除，否则 Defender 实时扫描会主导结果（这不是调参，
是让被测对象变成代码本身）。关闭 Windows Update 自动重启，电源计划设为「高性能」，
并在报告中写明这些前置条件。

---

## 8. 预期差异点（机制层面，全部为「待测」，不含数值）

以下每一条都是**架构差异**，不是实现细节；Windows 侧跑完后应逐条验证
「差异是否如预期方向出现」。**本节不写任何数字**——没有真机就没有数字。

### 8.1 IOCP vs epoll（`src/network/io.cpp` 后端、`bench_io`、`bench_net_batch`）

| 维度 | epoll（Linux） | IOCP（Windows） | 预期影响 |
|---|---|---|---|
| 通知语义 | 就绪（可读/可写） | 完成（本次 IO 已完成、字节数已知） | IOCP 少一次「再 read 才知道 EOF」的往返；epoll 需要应用层处理部分读写 |
| 缓冲区归属 | 用户态缓冲区，read 时传入 | 必须挂在 `OVERLAPPED` 上，生命周期跨异步调用 | 零拷贝/批量策略不同：IOCP 不能随意复用栈上缓冲 |
| 批量取事件 | `epoll_wait` 一次返回数组 | `GetQueuedCompletionStatusEx` 一次取多个完成包 | 高并发下 IOCP 的批量出队更省系统调用 |
| 多线程分发 | 需自行控制惊群（`EPOLLEXCLUSIVE`） | 内核按并发度分发，天然多 worker | IOCP 的 MPMC 扩展性通常更好，但**每完成包一次内核转换** |
| 取消 | `epoll_ctl(DEL)` + 关闭 fd | `CancelIoEx`（异步、可能已在进行中） | 关闭路径的语义不同，影响连接抖动场景 |

`bench_io` 测的是 **IOManager 事件循环的提交→执行→完成**（空任务，不碰 fd），
所以它主要反映「调度器 + fiber 唤醒」的成本，IOCP/epoll 的差异**不会**直接体现在
这个基准里；要观察 IO 后端差异，应跑 `bench_net_batch`（批量 syscall）与
`go2cpp_io_epoll_fair_benchmark` 的 Windows 对应物（**待建**）。

### 8.2 `FILE_FLAG_NO_BUFFERING` vs `O_DIRECT`

| 维度 | `O_DIRECT`（Linux） | `FILE_FLAG_NO_BUFFERING`（Windows） |
|---|---|---|
| 对齐要求 | 缓冲区地址、偏移、长度按**块设备逻辑块大小**（常见 512/4096）对齐 | 三者按**卷扇区大小**（`GetDiskFreeSpace` 的 `dwBytesPerSector`，常见 512/4096）对齐 |
| 不对齐 | `EINVAL` | `ERROR_INVALID_PARAMETER` |
| 异步 | `io_uring` / `preadv2(RWF_NOWAIT)` / AIO | `FILE_FLAG_OVERLAPPED` + IOCP；Win11 起有 `IoRing` |
| 落盘 | `O_SYNC` / `fdatasync` | `FILE_FLAG_WRITE_THROUGH` / `FlushFileBuffers` |

仓库目前的文件 IO 基准是 `bench_io`（IOManager 事件循环，不碰真实文件），
**没有**覆盖真实文件读写吞吐。Windows 侧若要测 `O_DIRECT` 等价路径，需要
**新建**一个 `bench_fileio`（两侧同一份源码），否则只能比「带页缓存」的路径。
本目录**不把**未建的基准写进索引表。

### 8.3 `VirtualAlloc` vs `mmap`（`bench_arena`、`src/storage/arena.cpp`）

| 维度 | `mmap`（Linux） | `VirtualAlloc`（Windows） |
|---|---|---|
| 预留/提交 | 一次 `mmap` 预留虚拟地址，首次触碰才分配物理页（overcommit） | `MEM_RESERVE` 只留地址空间，`MEM_COMMIT` 立刻计入提交电荷 |
| 失败时机 | 触碰时可能 OOM（SIGSEGV/OOM killer） | `MEM_COMMIT` 就可能返回 `NULL`（可预期地失败） |
| 归还 | `munmap` 立即解除映射 | `MEM_RELEASE` 立即归还；`MEM_DECOMMIT` 保留地址 |
| 大页 | `MAP_HUGETLB` / THP（`madvise`） | `MEM_LARGE_PAGES`（需 `SeLockMemoryPrivilege`）/ `VirtualAlloc2` |
| 固定地址 | `MAP_FIXED` / `MAP_FIXED_NOREPLACE` | `VirtualAlloc2` + `MEM_RESERVE_PLACEHOLDER` |

`Arena` 自己按 64 KiB 块管理，块内分配**不经过**系统调用，所以两侧的
`arena_allocate64` 差异主要来自：
（1）块用尽时 `AllocateNewBlock` 走 `new`/`malloc`（LFH vs tcache）；
（2）首次触碰页的缺页成本（Linux 匿名页 vs Windows 提交页）；
（3）`Arena` 对象构造/析构（`munmap` vs `MEM_RELEASE`）在每轮开始/结束各一次。
**预期方向：待测**，不预设谁快。

### 8.4 其他（次要，但报告里要交代）

- **动态库**：Linux `-Wl,-z,now` + PLT；Windows DLL 导入表（IAT）在加载时解析，
  跨 DLL 调用多一层间接跳转。`bench_json` 里 `Scanner::Fail` 等跨库调用在两侧
  的 call 开销不同。
- **异常模型**：`/EHsc` 的零成本异常在「不抛」路径上与 Itanium ABI 等价，
  但 `~Json` 这类 `noexcept` 析构的代码生成可能不同 → `#44` 的析构基准
  必须在两侧分别测，**不能拿 Linux 的 +25% 当 Windows 结论**。
- **CPU 频率**：Windows 的「高性能」计划仍可能睿频/降频；Linux 侧 WSL2 由宿主
  调控，两侧都要记录是否锁频，并在同一窗口内做前后对比。

---

## 9. 待测清单

> 全部状态为「待测」。**跑完之前不要填任何数字，也不要把 Linux 的数字抄过来。**

| # | 模块 | 可执行（Windows） | 指标 | 状态 | 备注 |
|---|---|---|---|---|---|
| 1 | json | `bench_json.exe` | `json_deserialize` / `json_serialize` ns/op | **待测** | 与 `linux.md` 同源码、同口径 |
| 2 | io | `bench_io.exe` | `io_manager_task` ns/op | **待测** | 测调度/唤醒，不含真实 fd |
| 3 | relay | `bench_relay.exe` | `relay_hub_rw` ns/op | **待测** | Hub 注册/查找/注销 |
| 4 | metrics | `bench_metrics.exe` | `metrics_counter_inc` / `gauge_add` / `gauge_set` ns/op | **待测** | 无锁原子路径 |
| 5 | config | `bench_config.exe` | `config_parse_10k` / `config_get` ns/op | **待测** | INI 1e4 键 |
| 6 | arena | `bench_arena.exe` | `arena_allocate64` ns/op | **待测** | 需单编 `src\storage\arena.cpp` |
| 7 | 压缩/CRC | `go2cpp_bench_gzip_crc.exe` | 解压 MB/s、CRC GB/s | **待测** | `GO2CPP_BUILD_BENCHMARKS=ON` 才有 |
| 8 | bufio | `go2cpp_bufio_batch_bench.exe` | msg/s、p50/p99 | **待测** | **单样本窗口待改造**（见 `README.md` §7） |
| 9 | channel | `go2cpp_channel_vs_queue_benchmark.exe` | msg/s、往返 µs | **待测** | **单样本窗口待改造**（见 `README.md` §7） |
| 10 | 网络批量 | `bench_net_batch.exe` | syscall/msg、吞吐 | **待测** | 默认构建即产出（不注册 ctest） |
| 11 | 定时器 | `go2cpp_timer_task_benchmark.exe` | 定时精度/抖动 | **待测** | 必须 `timeBeginPeriod(1)` |
| 12 | 调试开销 | `go2cpp_debug_*_benchmark.exe` | 开关 debug 的倍率 | **待测** | 优先报倍率 |

---

## 10. 复现步骤（Windows 真机）

```bat
:: 0) 前置：高性能电源计划、Defender 排除仓库与构建目录、关闭自动更新重启
:: 1) 独立构建目录（不要复用 Linux 的 .build-perf）
cmake -S . -B .build-perf-win -G "Visual Studio 17 2022" -A x64 ^
      -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=OFF -DGO2CPP_BUILD_EXAMPLES=OFF
cmake --build .build-perf-win --config Release -j

:: 2) 编译 6 个独立基准（见 §3）
:: 3) 门禁：busy% < 10%
:: 4) 绑核：SetThreadAffinityMask（异构核用 CPU Sets）
:: 5) 每个基准 5 轮，逐轮记录原始值，算中位/std/CV
:: 6) CV >= 5% 的项先改基准（加数据量），不许重跑碰运气
```

验收：与 `linux.md` 相同的表结构（5 轮原始值 + 中位 + std + CV），并在每行注明
「可执行 + 参数 + 绑核 + 门禁值」。

---

## 11. 本文件的自我约束

- 本文件**没有任何性能数字**；所有「快/慢」都是机制层面的因果说明，不是测量结论。
- 文中出现的数字只有两类，均**不是**本机测量结果：
  1. **协议阈值**：`100 ms`、`1 s`、`5%`、`20%`、`10%`（门禁 busy%）；
  2. **Windows API 的公开语义/默认值**：系统 tick `~15.6 ms`、`GetTickCount`
     分辨率 `10–16 ms`、QPC 分辨率 `< 1 µs`、`timeBeginPeriod(1)` 的 `1 ms`、
     Linux timer slack 默认 `50 µs`、`Sleep(2000)` 的采样间隔。
- 一旦在 Windows 真机跑出数据，必须**新建/更新表格**并保留原始 5 轮数值，
  不允许只写中位数；**也不允许把 `linux.md` 的数字填进本文件**。
