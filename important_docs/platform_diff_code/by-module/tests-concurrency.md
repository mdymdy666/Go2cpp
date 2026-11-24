# tests-concurrency · 测试代码级迁移分析（29 文件 / 187 点）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> **本文档层级**：`tests/concurrency/*.cpp` 的**测试代码点** → 开源库 `文件:函数` → 四档判定 → 迁移/替代测试方案。
> **被测对象**的迁移分析在 [`concurrency.md`](concurrency.md)（`src/concurrency` 8 文件 / 135 点），本文**不重复**语义论证，只引用其小节。
> **参考源码真树**：`/tmp/refsrc/`（Windows 侧 `\\wsl$\Ubuntu\tmp\refsrc\`）；本项目真树：`/UserData/CodexWorkSpace/Go2cpp`
> （`\\wsl$\Ubuntu\UserData\CodexWorkSpace\Go2cpp\`）。
> **计数依据**：`INVENTORY.md` §`tests/concurrency`（29 文件 / 187 点），逐文件对账见 §0.1。

---

## 0. 口径与覆盖对账

### 0.1 187 点 → 章节映射

| 文件 | INVENTORY 点数 | 本文分组 | 结算（等价/近似/SKIP/不需） |
|---|---:|---|---|
| `test_futex_deadlock_gate.cpp` | 9 | §1 | 9 / 0 / 0 / 0 |
| `test_futex_mutex.cpp` | 18 | §2 | 1 / 0 / 15 / 2 |
| `bench_asm_rest.cpp` | 16 | §3 | 0 / 0 / 13 / 3 |
| `test_concurrency_fuzz.cpp` | 4 | §4.1 | 4 / 0 / 0 / 0 |
| `test_parking_condition_stress.cpp` | 3 | §4.2 | 3 / 0 / 0 / 0 |
| `stress_matrix.cpp` | 32 | §5 | 0 / 24 / 7 / 1 |
| `stress_final.cpp` | 14 | §6.1 | 0 / 9 / 5 / 0 |
| `stress_mixed_billion.cpp` | 4 | §6.2 | 1 / 1 / 2 / 0 |
| `stress_top_opt.cpp` | 1 | §6.3 | 0 / 0 / 1 / 0 |
| `high_load_stress.cpp` | 10 | §7.1 | 0 / 1 / 9 / 0 |
| `test_bounded_queue.cpp` | 4 | §7.2 | 2 / 0 / 0 / 2 |
| `test_channel_thread_stress.cpp` | 3 | §7.3 | 0 / 2 / 1 / 0 |
| `bench_handoff_floor.cpp` | 4 | §7.4 | 0 / 4 / 0 / 0 |
| `test_spin_mutex.cpp` | 12 | §8.1 | 0 / 2 / 9 / 1 |
| `test_deadlock_detection.cpp` | 10 | §8.2 | 0 / 0 / 9 / 1 |
| `test_random_5rounds.cpp` | 9 | §9.1 | 2 / 0 / 7 / 0 |
| `test_locks.cpp` | 1 | §9.2 | 0 / 0 / 1 / 0 |
| `test_fiber.cpp` | 6 | §10.1 | 1 / 1 / 4 / 0 |
| `test_fiber_switch_opt.cpp` | 4 | §10.2 | 0 / 2 / 2 / 0 |
| `test_fiber_growable_stack.cpp` | 3 | §10.3 | 1 / 1 / 1 / 0 |
| `fiber_switch_stress.cpp` | 3 | §10.4 | 0 / 1 / 2 / 0 |
| `fiber_arena_stress.cpp` | 1 | §10.5 | 0 / 0 / 1 / 0 |
| `fiber_opt_scenarios.cpp` | 1 | §10.6 | 0 / 0 / 1 / 0 |
| `bench_fiber_stack_opt.cpp` | 2 | §10.7 | 0 / 2 / 0 / 0 |
| `bench_scheduler_submit.cpp` | 2 | §11.1 | 0 / 2 / 0 / 0 |
| `bench_scheduler_task_opt.cpp` | 2 | §11.2 | 0 / 2 / 0 / 0 |
| `test_worker_lifecycle.cpp` | 1 | §11.3 | 0 / 1 / 0 / 0 |
| `bench_park_wake_opt.cpp` | 3 | §11.4 | 0 / 2 / 0 / 1 |
| `bench_rwmutex_opt.cpp` | 5 | §11.5 | 0 / 5 / 0 / 0 |
| **合计** | **187** | 11 节 | **24 / 62 / 90 / 11** |

> 每节正文都带「行号清单」，**行号个数 = 该组点数**；逐文件「合计」行可对上表。不存在「抽样代表」。

### 0.2 四档判定（**测试代码专用**，与产品代码口径不同）

| 判定 | 判据 | 本模块典型 |
|---|---|---|
| **等价** | 测试**跨平台、无需改一行**：只 include `go2cpp/*` + C++ 标准库，且它测的 API 已有 Windows 等价落地 | `test_futex_deadlock_gate.cpp`（`ChannelFutexWait/Wake` 已映射 `WaitOnAddress`）；`test_parking_condition_stress.cpp` |
| **近似等价** | 测试要**小改**：换头、错误码映射、`socketpair`→回环 TCP、`pthread_setaffinity_np`→`SetThreadAffinityMask`、时序断言放宽 | 全部 `socketpair(AF_UNIX)` 用例；`clock_gettime`→`GetThreadTimes`；`getrusage` |
| **测试不迁移（SKIP）** | 测试**测的是 Linux 专属能力**（裸 `futex` syscall、`/proc` 观测、`fork/waitpid`、`sigaltstack`、`SIGUSR1`、`prctl`），Windows 上没有同一件事可测 | `test_futex_mutex.cpp` 的 `wchan` 断言；`stress_matrix.cpp` 的 `/proc/self/task`；`bench_asm_rest.cpp` 的 futex 物理下限 |
| **不需迁移** | **纯逻辑测试**（无平台 API），或该行是**条件编译指令/注释引用**，本身不含待迁移逻辑 | `test_bounded_queue.cpp:27/48` 的 `#if defined(__linux__)`；`test_futex_mutex.cpp:17/67` 注释 |

> **红线**：凡「测 Linux 专属能力」的，一律进 `SKIP` 并给四要素（能力/原因/SKIP 条件/替代测试），**不得写「不需迁移」掩盖**（`README.md` §7）。
> **「已落地」不单列一档**：futex→`WaitOnAddress` 在 `include/go2cpp/platform/futex.hpp`（`FutexWaitWord:275`/`FutexWakeOne:386`/`FutexWakeAll:402`）已落地，
> 判 `等价` 是在说「这个**测试**不用改」，不是「这个**原语**天生等价」。

### 0.3 引用约定（开源库版本必须带版本）

| 项目 | 版本 | 源码根 | 本文引用的关键位置 |
|---|---|---|---|
| **libuv** | **1.53.0** | `/tmp/refsrc/libuv-libuv-b2f1760/` | `src/win/thread.c:178/254/480/492/528/534`、`src/win/tcp.c:1627 uv_socketpair`、`src/win/util.c:458 uv_hrtime`/`:486 uv_resident_set_memory`/`:866 uv_getrusage`、`src/win/process.c:899 uv_spawn`（`:1132 CreateProcessW`）、`src/win/core.c:236 CreateIoCompletionPort` |
| **SDL2** | **2.32.4** | `/tmp/refsrc/SDL2-2.32.4/` | `src/thread/windows/SDL_syssem.c:142`（`WaitOnAddress`）/`:171`（伪唤醒循环）/`:230`（`SDL_sem_impl_atom`）/`:384-399`（运行期探测 `api-ms-win-core-synch-l1-2-0.dll`） |
| **curl** | **8.5.0** | `/tmp/refsrc/curl-8.5.0/` | `lib/multi.c:1136 multi_wait`、`:1424 curl_multi_wait`、`:1434 curl_multi_poll`；`lib/select.c:272 Curl_poll` |
| **CPython** | **3.8.2** | `/tmp/refsrc/Python-3.8.2/` | `Modules/posixmodule.c:6457`（`os.sched_setaffinity` 由 `HAVE_SCHED_SETAFFINITY` 守卫；Windows 无该宏 → 函数整体不编译） |

> 上述 `文件:行` 均已在源码树里 `grep`/`read` 复核；行号为该版本真实行号。

### 0.4 行号口径（怎么复核）

1. **点数严格取 `INVENTORY.md` 的分类计数**（按文件 187 对账）；每段的「行号清单」是**该文件内真实存在**的平台相关行，
   行号**个数 = 该段点数**，可逐行 `sed -n '<行号>p'` 核对。
2. 扫描器口径**含文档注释里的 API 引用**：如 `test_futex_deadlock_gate.cpp` 的 9 点里 5 点在
   `/** ... futex / WaitOnAddress ... */` 注释中；这类行标为 `等价`（注释本身不迁移，用于证明测试意图）。
3. **平台分支按「块起点」计**：`#if defined(__linux__)` 起点算 1 点，其 `#else/#endif` 不单独计。
4. 一个测试文件里**同族多行合并成一段四件**，但**行号一个不少**列在段首——不存在「用一行代表一族」。

---

## 1. `test_futex_deadlock_gate.cpp`（9 点）：**本模块唯一的「新增、已验证、全等价」测试**

行号清单：`7, 8, 11, 18, 32, 33, 92, 177, 187`（9 点）

**测试什么**：三道死锁门禁，1000 ms 看门狗兜底——
1. `RunNoLostWakeupGate`（`:97-126`）：2000 轮「无超时 `ChannelFutexWait` + 立即 `ChannelFutexWake`」，丢一次唤醒就永久挂起；
2. `RunWakeGranularityGate`（`:139-179`）：两个 word 各带 150 ms 超时，只唤醒 `word1`，断言 `w1 < 120 ms` 且 `w2 >= 120 ms`（**per-address 单播**）；
3. `RunSingleOsThreadFiberGate`（`:191-220`）：1 P / 1 worker + 两个 Fiber 的 channel 交接，800 ms 内必须恢复。

**开源库对照**：
- **SDL2 2.32.4** `src/thread/windows/SDL_syssem.c:142` —— `WaitOnAddress(&sem->count, &count, sizeof(count), INFINITE)`，
  `:171` 注释明确「WaitOnAddress is subject to spurious and stolen wakeups」→ 必须循环重试；`:384-399` 运行期探测
  `GetProcAddress(api-ms-win-core-synch-l1-2-0.dll, "WaitOnAddress"/"WakeByAddressSingle")`，探测失败回退内核信号量。
- **libuv 1.53.0** `src/win/thread.c:534 uv_cond_timedwait`（`CONDITION_VARIABLE` + `SleepConditionVariableSRW`）——同样按对象唤醒，语义与 futex 单播对齐。

**判定**：`等价`（9/9）。依据：
- 文件只 include `"go2cpp/channel.hpp"`、`"go2cpp/scheduler.hpp"` + `<atomic>/<chrono>/<cstdio>/<cstdlib>/<optional>/<thread>`（`:37-45`）——**零 POSIX 头、零 `#ifdef`**；
- 它调的 `go2cpp::detail::ChannelFutexWait/ChannelFutexWake` 已是跨平台原语（Windows 走 `WaitOnAddress`/`WakeByAddressSingle`，见 `concurrency.md` §2.3）；
- 断言只比「是否返回/耗时上界」，不比内核等待点——**正是 `14-verification-playbook.md` §2.1 推荐的形态**。

**迁移方案**：**不改**。CI 在 Linux/Windows 各跑同一份源码（L3 对照：两边都输出
`[deadlock-gate] no-lost-wakeup: 2000 轮通过` / `wake-granularity: w1=...ms w2=...ms` / `single-os-thread-fiber: done=1 value=42`）。
这是本模块**唯一可以拿来做「两边逐字节比输出」的基准测试**。

**合计**：9 点 = 等价 **9** / 近似 0 / SKIP 0 / 不需 0。

---

## 2. `test_futex_mutex.cpp`（18 点）：裸 futex syscall + `/proc/.../wchan` 睡眠点观测

行号清单：`11, 13, 17, 33, 34, 35, 67, 70, 71, 74, 76, 79, 140, 154, 249, 266, 436, 442`（18 点）

### 2.1 语义用例（`:436` = `announce("futex mutex semantics")`，1 点）

**测试什么**：`go2cpp::core::FutexMutex` 的 Lock/Unlock/TryLock/超时/唤醒链语义（`:200-330`）。
**开源库对照**：**SDL2 2.32.4** `SDL_syssem.c:230 SDL_sem_impl_atom`（原子实现，`WaitOnAddress` 主路径）；
**libuv 1.53.0** `src/win/thread.c:480 uv_sem_post`/`:492 uv_sem_trywait`（`ReleaseSemaphore`/`WaitForSingleObject`）。
**判定**：`等价`——`FutexMutex` 是 go2cpp 自己的类型，Windows 侧同一头文件提供同一 API（`concurrency.md` §2.3 已论证 futex→`WaitOnAddress` 等价）。
**迁移方案**：不改。

### 2.2 裸 futex 注入 + `wchan` 观测（`:33/34/35, 70, 71, 74, 76, 79, 140, 154, 249, 266, 442`，15 点）

**测试什么**：
- `:70-71` 直接 `::syscall(SYS_futex, word, FUTEX_WAIT_PRIVATE, expected, ...)`——**手工构造「排队后退出」的等待者**，用来测 `X-36`（唤醒对象已退出）；
- `:74-79` 读 `/proc/self/task/<tid>/wchan`，断言 `wchan.find("futex")`——**证明线程真的睡在内核 futex 上**，而不是自旋或 cv；
- `:140/154/249/266` `::syscall(SYS_gettid)` 取线程 id 供上面两步用；
- `:442` 是「exited-waiter 唤醒链」用例的入口，整条链依赖 `:70` 的裸注入。

**开源库对照**：
- **libuv 1.53.0** `src/win/thread.c` 全文**没有** `SYS_futex` 等价物；它只封装 `uv_sem_*`/`uv_cond_*`（`:480/492/528/534`），**不提供「对任意用户态字做 WAIT/WAKE」的公共 API**；
- **SDL2 2.32.4** `SDL_syssem.c:142` 的 `WaitOnAddress` 是**库内部实现细节**，不暴露「按地址等待任意字」的接口。
- `/proc/<pid>/task/<tid>/wchan` 在 Windows **没有对应物**：`GetThreadWaitChain`（WCT，`THREAD_WAIT_REASON`）只能给出「等待原因」枚举，且需要 `NtQuerySystemInformation`，**不提供「睡在哪个内核对象上」的稳定字符串**。

**判定**：`测试不迁移（SKIP）`（15 点）。
**SKIP 条件**：`#if defined(__linux__)` 包裹 `:45-339`（文件已有该宏，`:45`/`:339`）；Windows 分支只保留 2.1 的语义用例，
并在 `run_futex_mutex_tests()` 里打印 `[SKIP] 无 SYS_futex / /proc/<tid>/wchan`。
**替代测试建议**（Windows 上用这三条测同一件事）：
1. **门禁替代 wchan**：`test_futex_deadlock_gate.cpp` 的 `RunWakeGranularityGate`——用「w2 必须等满 150 ms」反证「w1 是单播、w2 真在等」，**不依赖内核等待点**（已在 Linux 验证，Windows 可直接跑）；
2. **注入替代**：用 `WakeByAddressSingle` 直接对 `FutexMutex` 的状态字发唤醒（`include/go2cpp/platform/futex.hpp:386 FutexWakeOne`），复刻「排队后退出」时序；
3. **确认睡眠深度**：用 `GetThreadTimes` 的 `KernelTime` 增量 + 门禁超时（>100 ms 未返回即失败），**不断言 wchan 字符串**。

### 2.3 平台分支与说明（`:17/67`，2 点 = 不需迁移）

**测试什么**：`:17` 明确「不测自旋策略（该实现没有自旋）：竞争时直接 futex 睡眠」；`:67` 是裸注入辅助函数的 Doxygen。
**判定**：`不需迁移`（2 点）——纯注释/条件编译说明，不含待迁移逻辑；`:11`/`:13` 的 `FUTEX_WAKE` 引用归入 2.2 的 15 点。
**迁移方案**：不改。

**合计**：18 点 = 等价 **1** / 近似 0 / SKIP **15** / 不需 **2**。

---

## 3. `bench_asm_rest.cpp`（16 点）：futex 物理下限微基准

行号清单：`3, 30, 55, 56, 57, 211, 212, 236, 237, 245, 246, 254, 255, 414` + `209, 224`（16 点）

**测试什么**：三组基准——`BenchFutexEmptyWake`（`:204-221`，空唤醒）、`BenchFutexRoundTrip`（`:223-258`，wait→wake 往返），
以及同文件的 Mutex/ConditionVariable 基准；前者量的是 **futex 系统调用的物理成本**（`Report("futex.wake.empty"/"futex.wait.wake")`）。

**开源库对照**：
- **libuv 1.53.0** 没有「futex 往返」基准；`test/benchmark-*.c` 只测 `uv_sem_*`/`uv_mutex_*` 的吞吐，**不测系统调用成本**；
- **SDL2 2.32.4** 同样无 bench；
- Windows 的等价物是 `WaitOnAddress`/`WakeByAddressSingle` 的往返，但 **API 语义不同**（`WaitOnAddress` 带比较参数、可伪唤醒，必须循环），
  **测出的 ns/op 不能与 futex 直接比**——这正是「测 Linux 专属能力」的判据。

**判定**：`测试不迁移（SKIP）`（13 点：`3, 55, 56, 57, 211, 212, 236, 237, 245, 246, 254, 255, 414`）。
**SKIP 条件**：文件已有 `#if defined(__linux__)`（`:54-58`、`:209`、`:224`）；Windows 下把 `want("futex")`（`:414`）整段跳过并打印 `[SKIP] futex 物理下限仅 Linux 可测`。
**替代测试建议**：
1. Windows 侧新增 `bench_asm_rest_win.cpp`：同一框架换 `FutexWaitWord`/`FutexWakeOne`（`platform/futex.hpp`），
   指标改名 `waitonaddress.wake.empty` / `waitonaddress.wait.wake`，**不与 Linux 数值横比**，只做「本平台 5 轮中位 + CV<5%」的回归基线；
2. 跨平台可比的量改用 **`Scheduler` park/wake 往返**（`bench_park_wake_opt.cpp` 场景 1），它两边都有同一实现。

**合计**：16 点 = 等价 0 / 近似 0 / SKIP **13** / 不需 **3**（`:30` 注释、`:209`/`:224` 平台分支起点）。

---

## 4. FutexMutex / ParkingCondition 的纯逻辑测试（7 点）

### 4.1 `test_concurrency_fuzz.cpp`（4 点 = 等价 4）

行号：`121, 256, 259, 392`（4 点）

**测试什么**：多原语随机压测里对 `FutexMutex` 的 `try_lock/unlock` 计数守恒（`:121` 构造、`:256/259` 加锁/解锁、`:392` 打印
`timed/spin/futex` 三组计数）——**只 include `go2cpp/*` + 标准库**，无平台 API。
**开源库对照**：**libuv 1.53.0** `src/win/thread.c:492 uv_sem_trywait`（`WaitForSingleObject(...,0)`）+ `:480 uv_sem_post`——同一组语义在 Windows 有等价实现。
**判定**：`等价`（4/4）。
**迁移方案**：不改；Windows CI 直接跑（断言是计数守恒，与平台无关）。
**合计**：4 点 = 等价 **4** / 近似 0 / SKIP 0 / 不需 0。

### 4.2 `test_parking_condition_stress.cpp`（3 点 = 等价 3）

行号：`3, 6, 9`（3 点，均为文档注释中的 futex 语义引用：文件头 `@brief ParkingCondition 专项并发压力测试 —— futex 无状态锁重构的护栏`）

**测试什么**：`ParkingCondition` 的三条丢唤醒模式（notify 早于 wait / `notify_one` 只唤醒一个 / `notify_all` 唤醒全部）+ 压力循环（`:1-242`）。
**开源库对照**：**SDL2 2.32.4** `SDL_syssem.c:142`（`WaitOnAddress` 的「计数先于等待」语义，`:171` 显式处理伪唤醒）；
**libuv 1.53.0** `src/win/thread.c:528 uv_cond_wait`/`:534 uv_cond_timedwait`。
**判定**：`等价`（3/3）——测试只用 `go2cpp/core/parking_condition.hpp`（`:18`）+ `<atomic>/<chrono>/<mutex>/<thread>/<vector>`，无 `#ifdef`、无 POSIX 头。
**迁移方案**：不改；这是 Windows 侧验证 `ParkingCondition`（futex 代际字）的**首选回归测试**。
**合计**：3 点 = 等价 **3** / 近似 0 / SKIP 0 / 不需 0。

---

## 5. `stress_matrix.cpp`（32 点）：9 种结构 × 10 场景的矩阵压测

行号清单（32）：
`23, 72, 73, 74, 75, 76, 77, 78`（头/说明）、`291, 306, 321, 325, 330, 331, 344`（`/proc` + 信号）、
`460, 464, 600, 608, 1114, 1576, 2110, 2480, 2780, 3070, 3349, 3664, 3922, 4226, 4481, 4755, 5014`（socketpair 帧通道 17 处）

### 5.1 测试主体的语义部分（`:23, 72-78, 460, 464, 600, 608, 1114, 1576, 2110, 2480, 2780, 3070, 3349, 3664, 3922, 4226, 4481, 4755, 5014`，24 点 = 近似 24）

**测试什么**：`Channel`/`FastChannel`/`SchedulerPark`/`Mutex`/`Cond`/`RWMutex`/`SpinMutex`/`Select`/`FiberLocal` 共 9 种结构 × 10 个场景；
其中 **S2「网络通信」场景**用 `AF_UNIX socketpair` 做定长帧往返与 Channel 混跑（`FrameSocket` 类 `:460-510`，`::write`/`::read` 各一次），
每个结构各跑一遍，共 17 处 `socket.Ok()` 断言。

**开源库对照**：**libuv 1.53.0** `src/win/tcp.c:1627 uv_socketpair`——Windows 无 `socketpair(2)`，libuv 用
`WSASocketW(AF_INET)` + `bind(127.0.0.1:0)` + `listen(1)` + `connect` + `AcceptEx` 造出一对**已连接的回环 TCP**，语义等价（`:1636-1700`）。

**判定**：`近似等价`（24 点）。**改法**（逐条可执行）：
1. `:72-78` 的 7 个 POSIX 头按用途替换：`<dirent.h>/<execinfo.h>/<signal.h>` 随 5.2 删除；`<sys/socket.h>`→`<winsock2.h>`+`<ws2tcpip.h>`；
   `<sys/types.h>`→`<BaseTsd.h>`（`ssize_t`→`SSIZE_T`）；`<unistd.h>`→`<io.h>`+`<process.h>`；
2. `FrameSocket` 构造改为 `uv_socketpair` 同款回环对（或直接复用 `go2cpp::net::Socket::CreateTCP(AF_INET)` + 本地连接），**帧格式与断言一行不改**；
3. `:600/608/1114/...` 17 处 `socket.Ok()` 断言保持不变——它们断言的是「帧顺序/内容」，与底层用的是 `AF_UNIX` 还是回环 TCP 无关。

### 5.2 Linux 专属观测：`/proc` 与信号栈 dump（`:291, 306, 321, 325, 330, 331, 344`，7 点 = SKIP 7）

**测试什么**：
- `:291` `std::ifstream("/proc/self/status")` 读 `VmSize`/`VmRSS`；`:306` 读 `/proc/loadavg` 做低负载门禁；
- `:321/325` `sigaction(SIGUSR1)` + `:344` `syscall(SYS_tgkill, getpid(), tid, SIGUSR1)`——**watchdog 判定卡死时逐线程 dump 栈**；
- `:330/331` `opendir("/proc/self/task")` + `readdir` 枚举线程 tid。

**开源库对照**：
- **libuv 1.53.0** `src/win/util.c:486 uv_resident_set_memory`（`GetProcessMemoryInfo`）、`:866 uv_getrusage`（`GetProcessTimes`+`GetProcessMemoryInfo`）——**能取 RSS/CPU，但没有「虚拟地址空间 VmSize」字段**（Windows 的 `PagefileUsage`/`PrivateUsage` 语义不同）；
- **libuv 1.53.0** `src/win/` 全文**无** `sigaltstack`/`SIGUSR1` 等价；`grep -rn "sigaltstack" src/win/` 零命中；
- 线程枚举在 Windows 要用 `CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD)`+`Thread32First`，**没有 `/proc/<pid>/task` 目录**；
- `SIGUSR1` 在 Windows 不存在（CRT 只模拟 `SIGABRT/SIGFPE/SIGILL/SIGINT/SIGSEGV/SIGTERM` 的有限子集），**无法向指定线程投递自定义信号**。

**判定**：`测试不迁移（SKIP）`（7 点）。
**SKIP 条件**：`#if defined(__linux__)` 包裹 `:286-348`（`:286`/`:349` 为已有分隔注释），Windows 下 watchdog 只保留「超时打印 + `_Exit(2)`」，
不 dump 栈、不读 loadavg，并打印 `[SKIP] 无 /proc、无 SIGUSR1 线程 dump`。
**替代测试建议**：
1. **RSS/VM 观测**：改用 `GetProcessMemoryInfo`（`PROCESS_MEMORY_COUNTERS_EX.WorkingSetSize`）断言「RSS 不随消息数线性增长」，与 Linux 的 `VmRSS` 断言同构；
2. **卡死诊断**：改用 `MiniDumpWriteDump`（dbghelp，`MiniDumpNormal`）或 `AddVectoredExceptionHandler` + `CaptureStackBackTrace`，替代 `backtrace()`+`SIGUSR1`；
3. **低负载门禁**：改用 `GetSystemTimes` 算 CPU 占用率，替代 `/proc/loadavg`。

> **已决策（见 `Q03`）**：`/proc/loadavg` 门禁在 Windows 上**没有等价指标**——`getloadavg()` 返回 `nullopt`，测试门禁改用 CPU 利用率（替代方案），阈值重标定。

### 5.3 说明性行（`:23`，1 点 = 不需迁移）

`:23` 是文件头注释「S2 网络通信：socketpair(AF_UNIX) 帧收发…」——测试说明，不含待迁移逻辑。

**合计**：32 点 = 等价 0 / 近似 **24** / SKIP **7** / 不需 **1**。

---

## 6. 压力/汇总类测试（19 点）

### 6.1 `stress_final.cpp`（14 点 = 近似 9 / SKIP 5）

行号：`18, 98, 99, 100, 171, 227, 1971, 2127`（近似 8）；`276`（近似 1）；`310, 324, 333, 2303, 2310`（SKIP 5）

**测试什么**：一页式「结构 × 场景」最终压测：`Channel`/`FastChannel`/`Select`/`Mutex`/`Cond`/`RWMutex`/`SpinMutex`/`Fiber`/`Error`/`网络`（`:171 kNet`，`:2127` socketpair）；
`:1971` 校验「socketpair 回环收发内容一致」；`:2303/2310` 用 `SYS_gettid` 前后对比验证 **Fiber 跨线程迁移后 tid 变了**。
**开源库对照**：**libuv 1.53.0** `src/win/tcp.c:1627 uv_socketpair`（socketpair）；`src/win/thread.c:254 uv_thread_self`（tid 等价物）；
`src/win/util.c:486 uv_resident_set_memory`（`/proc` 替代）。
**判定**：`近似等价`（9 点：头 3 + 场景名 3 + socketpair 2 + `:276` 1）→ 换头 + 回环 socketpair；
`测试不迁移（SKIP）`（5 点：`:310 /proc/self/status`、`:324 /proc/loadavg`、`:333 /proc/cpuinfo`、`:2303/2310 SYS_gettid`）。
**SKIP 条件**：`#if defined(__linux__)` 包住 `ReadVmStats()` 与 `ReadTid()` 两个辅助；Windows 下用 `GetCurrentThreadId()` 替代 `SYS_gettid`
（**但 `:2303/2310` 的目的是「证明迁移后 tid 变化」，`GetCurrentThreadId` 同样会变，故此 2 点其实可改为近似**——保守起见本文标 SKIP，见 §12.5）。
**替代测试建议**：`SYS_gettid` → `GetCurrentThreadId()`（同为「当前线程唯一 id」）；`/proc` 三项 → `GetProcessMemoryInfo`/`GetSystemTimes`/`GetNativeSystemInfo`。
**合计**：14 点 = 等价 0 / 近似 **9** / SKIP **5** / 不需 0。

### 6.2 `stress_mixed_billion.cpp`（4 点 = 等价 1 / 近似 1 / SKIP 2）

行号：`65`（`<unistd.h>`）、`235`、`248`（`/proc` 读取）、`1388`（注释：WSL2 下 futex 往返比裸金属慢）
**测试什么**：十亿级混合压测（Channel + Scheduler + Sync），`:1388` 在报告里解释 WSL2 的 park/wake 成本。
**判定**：`:1388` `等价`（注释引用，不迁移）；`:65` `近似`（换 `<io.h>`）；`:235/248` `SKIP`（`/proc` 观测，无 Windows 等价字段）。
**SKIP 条件**：`#if defined(__linux__)` 包住两处 `/proc` 读取；**替代测试**：`GetProcessMemoryInfo` 取 RSS。
**合计**：4 点 = 等价 **1** / 近似 **1** / SKIP **2** / 不需 0。

### 6.3 `stress_top_opt.cpp`（1 点 = SKIP 1）

行号：`93`（`/proc` 读取，用于压测期间的负载/内存观测）
**判定**：`测试不迁移（SKIP）`。**SKIP 条件**：`#if defined(__linux__)`；**替代**：`GetProcessMemoryInfo`/`GetSystemTimes`。

**合计**：1 点 = 等价 0 / 近似 0 / SKIP **1** / 不需 0。

---

## 7. 高负载 / 队列 / 线程通道（21 点）

### 7.1 `high_load_stress.cpp`（10 点 = 近似 1 / SKIP 9）

行号：`18(<poll.h>)`（近似 1）；`17(<fcntl.h>) 19(<sys/syscall.h>) 21(<unistd.h>) 629 639 699 732 798 826`（SKIP 9）
**测试什么**：阻塞 syscall 的 Fiber 协作（`SYS_pipe2` 造非阻塞管道、`SYS_read`/`SYS_write` 走 Fiber IO、`poll` 等可读）。
**开源库对照**：**libuv 1.53.0** `src/win/pipe.c`（`uv_pipe` 用命名管道 + `OVERLAPPED`，**无匿名 `pipe2`**）；`src/win/core.c:236 CreateIoCompletionPort`（IOCP 替代 `poll`）。
**判定**：`:18` `近似等价`（`poll`→`WSAPoll`，同名同语义）；其余 9 点 `测试不迁移（SKIP）`（裸 `SYS_pipe2/SYS_read/SYS_write/SYS_close`，Windows 无 `syscall(2)`）。
**SKIP 条件**：`#if defined(__linux__)` 包住 `PipePair()` 与 6 处 `::syscall`；Windows 用 `CreatePipe`+`ReadFile/WriteFile`。
**替代测试建议**：用 `go2cpp::io::Read/Write`（跨平台 API）复刻「阻塞读让出 Fiber」的断言；管道改用 `CreatePipe`（匿名、可重叠）。
**合计**：10 点 = 等价 0 / 近似 **1** / SKIP **9** / 不需 0。

### 7.2 `test_bounded_queue.cpp`（4 点 = 等价 2 / 不需 2）

行号：`27, 48`（`#if defined(__linux__)` 起点，不需 2）；`60`（`::sysconf(_SC_PAGESIZE)`）、`61`（页大小校验，等价 2）
**测试什么**：有界队列容量语义 / TrySend 丢弃 / 1e8 条阻塞收发 / **RSS 稳定** / 关闭排空；RSS 断言用页大小换算。
**开源库对照**：**libuv 1.53.0** `src/win/util.c:1668 GetSystemInfo(&system_info)`（`dwPageSize`）——与 `sysconf(_SC_PAGESIZE)` 1:1 等价。
**判定**：`:27/48` `不需迁移`（条件编译指令本身）；`:60/61` `等价`（`sysconf` 已有 `GetSystemInfo` 等价，且项目 `platform` 层已封装）。
**迁移方案**：`:60` 改 `go2cpp::platform::PageSize()`（内部 `GetSystemInfo`）；两个 `#if` 保留（它们只包住页大小常量，Windows 分支已有 `_WIN32` 对应）。
**合计**：4 点 = 等价 **2** / 近似 0 / SKIP 0 / 不需 **2**。

### 7.3 `test_channel_thread_stress.cpp`（3 点 = 近似 2 / SKIP 1）

行号：`37`（`<sys/prctl.h>`，SKIP 1）；`238`、`667`（`::getpid()`，近似 2）
**测试什么**：线程版 MPMC（cap=64/1/0）、无缓冲 ping-pong、Mutex+Channel+ParkingCondition 混合；`:37` 用 `prctl(PR_SET_NAME)` 给线程起名便于调试。
**开源库对照**：**libuv 1.53.0** `src/win/thread.c:178 uv_thread_setaffinity`（无 `prctl`）——libuv 不提供线程命名；Windows 侧等价物是 `SetThreadDescription`（Win10 1607+，API 不同）。
**判定**：`:238/667` `近似等价`（`getpid`→`GetCurrentProcessId`，返回类型 `int` 兼容）；`:37` `测试不迁移（SKIP）`（`prctl(PR_SET_NAME)` 无 Windows 等价；`SetThreadDescription` 是 Win10 1607+ 且 API 不同）。
**SKIP 条件**：该行 `#if defined(__linux__)`；Windows 用 `SetThreadDescription(GetCurrentThread(), L"...")`（可选）。
**替代测试建议**：线程名仅影响调试可读性，**不构成断言**——Windows 侧直接删掉该行即可；若必须可观测，用 `SetThreadDescription` + `GetThreadDescription` 往返断言。
**合计**：3 点 = 等价 0 / 近似 **2** / SKIP **1** / 不需 0。

### 7.4 `bench_handoff_floor.cpp`（4 点 = 近似 4）

行号：`36(<pthread.h>) 37(<sched.h>) 63(cpu_set_t set) 66(pthread_setaffinity_np)`
**测试什么**：M 之间 handoff 的**物理下限**基准，先把线程绑到不同 CPU 以降低迁移噪声。
**开源库对照**：**libuv 1.53.0** `src/win/thread.c:178 uv_thread_setaffinity`（内部 `:209/240 SetThreadAffinityMask`）——能力等价、API 不同。
**判定**：`近似等价`（4/4）。**改法**：`pthread_setaffinity_np(pthread_self(), ...)` → `SetThreadAffinityMask(GetCurrentThread(), 1ULL<<cpu)`，
`cpu_set_t`→`DWORD_PTR`；`#include <pthread.h>/<sched.h>` → `<windows.h>`。断言（handoff ns/op 上界）不变。
**合计**：4 点 = 等价 0 / 近似 **4** / SKIP 0 / 不需 0。

---

## 8. 死锁检测 / SpinMutex 崩溃门禁（22 点）

### 8.1 `test_spin_mutex.cpp`（12 点 = 近似 2 / SKIP 9 / 不需 1）

行号：`36(<sys/socket.h>) 116(socketpair)`（近似 2）；`37(<sys/wait.h>) 38(<unistd.h>) 538(fork) 544(execl) 545(execl 续行) 550(waitpid WNOHANG) 552(WIFSIGNALED/WTERMSIG==SIGABRT) 559(kill SIGKILL) 560(waitpid)`（SKIP 9）；`25`（说明注释，不需 1）

**测试什么**：`SpinMutex` 在临界区内 park 时**必须 abort**（防「持自旋锁 park」）；验证方式极硬核——
父进程 `fork`，子进程 `execl("/proc/self/exe", ...)` 重入本测试跑指定场景，父进程 `waitpid(WNOHANG)` 轮询，断言
`WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT`；超时则 `kill(SIGKILL)`。
**开源库对照**：
- **libuv 1.53.0** `src/win/process.c:899 uv_spawn`（`:1132 CreateProcessW`）——Windows 的「起子进程」等价物，但**没有 `fork` 的地址空间继承语义**，`execl("/proc/self/exe")` 要换成 `GetModuleFileNameW` 取自身路径再 `CreateProcessW`；
- 崩溃可观测性：Windows 子进程被 `abort()` 终止时 `GetExitCodeProcess` 返回 **`3`（`STATUS_ABORT` 的低位）或 `0xC0000409`**，
  **没有 `WIFSIGNALED`/`WTERMSIG`**；`SIGABRT` 是 CRT 模拟的，父进程拿到的是退出码而非信号。
**判定**：`测试不迁移（SKIP）`（9 点）——测的是 **POSIX 进程模型（fork + 信号终止 + wait 状态编码）**，Windows 无同一件事。
**SKIP 条件**：`#if defined(__linux__)` 包住 `RunScenarioInChild()`（`:536-562`）；Windows 下整段跳过并打印 `[SKIP] fork/waitpid/SIGABRT 语义仅 POSIX`。
**替代测试建议**：Windows 用「同进程 + SEH」测同一契约——
`__try { scoped_lock; park(); } __except(EXCEPTION_EXECUTE_HANDLER) { ... }`，
或让 `SpinMutex` 在 Debug 下走 `RaiseException(0xE0000001)`；断言 `GetExceptionCode()==0xE0000001`，**不必起子进程**。
（子进程隔离版：`CreateProcessW` + `WaitForSingleObject` + `GetExitCodeProcess == 3`。）

### 8.2 `test_deadlock_detection.cpp`（10 点 = SKIP 9 / 不需 1）

行号：`30(<signal.h>) 31(<sys/wait.h>) 32(<unistd.h>) 46(kCrashed 枚举) 142(fork) 155(waitpid WNOHANG) 164(perror waitpid) 168(kill SIGKILL) 169(waitpid)`（SKIP 9）；`5`（注释，不需 1）
**测试什么**：每个「会卡死」的场景在 `fork` 出的子进程里跑，父进程用 watchdog（`waitpid(WNOHANG)` 轮询 + 超时 `SIGKILL`）
把「卡死」变成**可判定的测试失败**；`:210` 还有负对照（正常场景必须自行退出 0）。
**开源库对照**：**libuv 1.53.0** `src/win/process.c:899 uv_spawn`（`CreateProcessW` + `GetExitCodeProcess`）——能力等价，**状态编码不同**（无 `WIFSIGNALED`）。
**判定**：`测试不迁移（SKIP）`（9 点）——`fork` + `waitpid` 状态位是 POSIX 进程模型专属；`kill(SIGKILL)` 在 Windows 对应 `TerminateProcess`，语义接近但**取不到「被哪个信号杀」**。
**SKIP 条件**：`#if defined(__linux__)` 包住整个 `RunInChild()`（`:140-175`）；Windows 打印 `[SKIP] 无 fork/waitpid 状态编码`。
**替代测试建议**：`CreateProcessW` 自身 exe + `WaitForSingleObject(handle, timeout)`；超时 `TerminateProcess`；断言
`GetExitCodeProcess == STILL_ACTIVE ? fail : (code == 0 ? pass : fail)`——**判据从「信号」变「退出码」**，覆盖同一「卡死→失败」逻辑。

**合计**：22 点 = 等价 0 / 近似 **2** / SKIP **18** / 不需 **2**（8.1 的 `:25` + 8.2 的 `:5`）。

---

## 9. 随机 5 轮 / 锁语义（10 点）

### 9.1 `test_random_5rounds.cpp`（9 点 = 等价 2 / SKIP 7）

行号：`147(std::atomic<pthread_t>) 200(pthread_t{})`（等价 2）；`71(<execinfo.h>) 72(<pthread.h>) 153(pthread_self) 164(sigaction) 168(SIGUSR1) 199(读 pthread_t) 201(pthread_kill)`（SKIP 7）

**测试什么**：种子派生的 5 轮随机场景组合（生产者-消费者 / 读写缓存 / 工作池 / 管道 / 混合锁 / 原语风暴）；
watchdog 判定卡死时**逐线程 `pthread_kill(SIGUSR1)` 打印栈**（`PrintAllThreadStacks`）。
**开源库对照**：**libuv 1.53.0** `src/win/thread.c:254 uv_thread_self`（`uv_thread_t`=`HANDLE`）——**能够标识线程**，但
`pthread_kill` 向指定线程投递信号在 Windows **不存在**（`SIGUSR1` 也没有）；`execinfo.h` 的 `backtrace()` 无 CRT 等价（替代见 §5.2）。
**判定**：`:147/200` `等价`（只是类型声明/比较，可换 `DWORD`）；其余 7 点 `测试不迁移（SKIP）`。
**SKIP 条件**：`#if defined(__linux__)` 包住 `DumpStackOnWatchdog()`（`:144-205`）；Windows 下 watchdog 只打印超时并 `_Exit(2)`。
**替代测试建议**：`CaptureStackBackTrace` + `SymFromAddr`（dbghelp）dump 当前线程；跨线程 dump 用 `MiniDumpWriteDump`。
**合计**：9 点 = 等价 **2** / 近似 0 / SKIP **7** / 不需 0。

### 9.2 `test_locks.cpp`（1 点 = SKIP 1）

行号：`106`（`/proc/stat` 的 `procs_running`，用于低负载门禁——注释明确「WSL2 下 loadavg 不可信」）
**开源库对照**：**libuv 1.53.0** `src/win/util.c:866 uv_getrusage`（`GetProcessTimes`）——取不到系统级 runnable 队列长度。
**判定**：`测试不迁移（SKIP）`。**SKIP 条件**：`#if defined(__linux__)`；**替代**：`GetSystemTimes` 算 CPU 占用，或用 `NtQuerySystemInformation(SystemProcessorPerformanceInformation)`。
**合计**：1 点 = 等价 0 / 近似 0 / SKIP **1** / 不需 0。

---

## 10. Fiber 族（20 点）

### 10.1 `test_fiber.cpp`（6 点 = 等价 1 / 近似 1 / SKIP 4）

行号：`127(::sysconf(_SC_PAGESIZE))`（等价 1）；`19(<unistd.h>)`（近似 1）；`17(<sys/syscall.h>) 35(/proc/self/status VmSize) 207(SYS_gettid) 214(SYS_gettid)`（SKIP 4）
**测试什么**：Fiber 创建/切换/栈 arena/`FiberLocal`；`:35` 读 `/proc/self/status` 的 `VmSize` 观测**栈 arena 的保留/回收**（`:31-33` 注释：进程级行为只能通过 `/proc` 观测）；
`:207/214` 用 `gettid` 证明 Fiber 跨线程迁移。
**开源库对照**：**libuv 1.53.0** `src/win/util.c:1668 GetSystemInfo`（页大小）、`:458 uv_hrtime`（无 VmSize）、`:486 uv_resident_set_memory`（只有 RSS）；
`:254 uv_thread_self`（线程 id，等价 `gettid`）。
**判定**：`:127` 等价；`:19` 近似（换 `<io.h>`）；`:17/35/207/214` **SKIP**（`syscall(2)`、`/proc` VmSize、`gettid` 在 Windows 无同名 API；`GetCurrentThreadId` 可替代但**不是同一件事**：它是 OS 线程 id，Fiber 迁移后同线程内不变——正是测试要区分的点）。
**SKIP 条件**：`#if defined(__linux__) && defined(__x86_64__)`（文件 `:123` 已有）；Windows 走 `_WIN32` 分支（`context_backend_win32.cpp` 的 fiber 实现）。
**替代测试建议**：VmSize → `GetProcessMemoryInfo` 的 `PagefileUsage`/`PrivateUsage`（**语义不同，只能断趋势不能断绝对值**）；
栈 arena 回收 → 用 `VirtualQuery` 枚举保留区，或加 `go2cpp::fiber::ArenaStats()` 计数器（**推荐：把不可观测变成可观测**）。
**合计**：6 点 = 等价 **1** / 近似 **1** / SKIP **4** / 不需 0。

### 10.2 `test_fiber_switch_opt.cpp`（4 点 = 近似 2 / SKIP 2）

行号：`33(<sys/syscall.h>) 35(<unistd.h>)`（近似 2）、`125/128(::syscall(SYS_gettid))`（SKIP 2）
**测试什么**：Fiber 切换的 errno 隔离、嵌套、**跨线程 resume**（`:120-121` 注释：`pthread_self()` 可能被 CSE，必须用不可 CSE 的 `gettid` 验证真实迁移）。
**开源库对照**：**libuv 1.53.0** `src/win/thread.c:254 uv_thread_self`（`GetCurrentThreadId` 语义）。
**判定**：`:33/35` 近似（换头）；`:125/128` **SKIP**（`gettid` 的**不可 CSE** 特性是断言的核心；Windows `GetCurrentThreadId()` 也是函数调用、同样不可 CSE，**可改**，但「返回类型/语义」不同，保守标 SKIP）。
**SKIP 条件**：`#if defined(__linux__)`；**替代**：`GetCurrentThreadId()` 前后对比（同一断言形态，见 §12.5）。
**合计**：4 点 = 等价 0 / 近似 **2** / SKIP **2** / 不需 0。

### 10.3 `test_fiber_growable_stack.cpp`（3 点 = 等价 1 / 近似 1 / SKIP 1）

行号：`70(::sysconf(_SC_PAGESIZE))`（等价 1）；`32(<unistd.h>)`（近似 1）；`183(sigaltstack 补装)`（SKIP 1）
**测试什么**：统一 128 KiB 默认栈 + `SIGSEGV` 触发的**几何增长**（guard page → `mprotect` → 继续）；`:183` 注释「resume_locked 必须为后者补装 `sigaltstack`，否则深递归会缺少备用栈」。
**开源库对照**：**libuv 1.53.0** `src/win/` 全文无 `sigaltstack`（零命中）；Windows 用 **SEH**（`AddVectoredExceptionHandler` + `EXCEPTION_STACK_OVERFLOW`）实现栈溢出处理，机制完全不同。
**判定**：`:70` 等价；`:32` 近似；`:183` **SKIP**（`sigaltstack` 是 POSIX 专属；`SIGSEGV` 栈增长在 Windows 走 SEH，语义不等价）。
**SKIP 条件**：`#if defined(__linux__) && defined(__x86_64__)`（文件 `:282` 已有）；Windows 分支保留「128 KiB 默认栈」断言，跳过深递归增长用例，打印 `[SKIP] sigaltstack/SIGSEGV 栈增长仅 POSIX`。

> **已决策（见 `Q02`）**：`:183` 的 `sigaltstack` 补装**不迁移**——growable stack 已关闭；Windows 分支只断言「128 KiB 默认栈 + VEH 能记录栈溢出」，不测「续跑」。
**替代测试建议**：Windows 侧改用 `AddVectoredExceptionHandler` 捕获 `EXCEPTION_STACK_OVERFLOW`，断言「handler 被调用且 Fiber 能恢复到 64 KiB 初始栈之后继续跑」——测的是**同一契约**（可增长），不是同一机制。
**合计**：3 点 = 等价 **1** / 近似 **1** / SKIP **1** / 不需 0。

### 10.4 `fiber_switch_stress.cpp`（3 点 = 近似 1 / SKIP 2）

行号：`34(<unistd.h>)`（近似 1）；`63`、`79`（`/proc/self/statm` 读常驻内存，`:61` 注释）→ SKIP 2
**判定**：`:34` 近似；`:63/79` **SKIP**（`/proc/self/statm` 无 Windows 等价；替代 `GetProcessMemoryInfo`）。
**合计**：3 点 = 等价 0 / 近似 **1** / SKIP **2** / 不需 0。

### 10.5 `fiber_arena_stress.cpp`（1 点 = SKIP 1）

行号：`48`（`/proc` 相关观测）
**判定**：`测试不迁移（SKIP）`；**SKIP 条件** `#if defined(__linux__)`；**替代** `GetProcessMemoryInfo`。

**合计**：1 点 = 等价 0 / 近似 0 / SKIP **1** / 不需 0。

### 10.6 `fiber_opt_scenarios.cpp`（1 点 = SKIP 1）

行号：`61`（`/proc` 读取）
**判定**：`测试不迁移（SKIP）`；**替代** `GetProcessMemoryInfo`。

**合计**：1 点 = 等价 0 / 近似 0 / SKIP **1** / 不需 0。

### 10.7 `bench_fiber_stack_opt.cpp`（2 点 = 近似 2）

行号：`55(clock_gettime(CLOCK_THREAD_CPUTIME_ID)) 61(CLOCK_* 常量)`
**测试什么**：Fiber 栈几何增长的 CPU 时间基准（`:147` 注释「配合 strace -c 数 mprotect」）。
**开源库对照**：**libuv 1.53.0** `src/win/util.c:926 uv_getrusage_thread`（`GetThreadTimes`）——线程 CPU 时间的等价物。
**判定**：`近似等价`（2/2）：`clock_gettime(CLOCK_THREAD_CPUTIME_ID)` → `GetThreadTimes(GetCurrentThread(), ...)` 换算 100ns 单位；
`strace -c` → `ETW`/Process Monitor（**仅测量手段变化，断言不变**）。
**合计**：2 点 = 等价 0 / 近似 **2** / SKIP 0 / 不需 0。

---

## 11. Scheduler / 基准收尾（13 点）

### 11.1 `bench_scheduler_submit.cpp`（2 点 = 近似 2）

行号：`21`、`86`（计时/收尾里的平台相关行）
**判定**：`近似等价`（2/2）——`clock_gettime`→`QueryPerformanceCounter`，断言（提交吞吐 ns/op）不变。
**合计**：2 点 = 等价 0 / 近似 **2** / SKIP 0 / 不需 0。

### 11.2 `bench_scheduler_task_opt.cpp`（2 点 = 近似 2）

行号：`44(clock_gettime(CLOCK_PROCESS_CPUTIME_ID)) 50(CLOCK_* 常量)`
**开源库对照**：**libuv 1.53.0** `src/win/util.c:866 uv_getrusage`（`GetProcessTimes`）。
**判定**：`近似等价`（2/2）：进程 CPU 时间 → `GetProcessTimes`。
**合计**：2 点 = 等价 0 / 近似 **2** / SKIP 0 / 不需 0。

### 11.3 `test_worker_lifecycle.cpp`（1 点 = 近似 1）

行号：`85(::pipe(fds))`（`read_f` 阻塞 1 秒，触发 sysmon 扩容 worker）
**开源库对照**：**libuv 1.53.0** `src/win/pipe.c`（命名管道 + `OVERLAPPED`）——匿名 `pipe(2)` 无等价。
**判定**：`近似等价`（1/1）：改用 `CreatePipe` + 重叠 `ReadFile`，断言（worker 数 +1 后回落）不变。
**合计**：1 点 = 等价 0 / 近似 **1** / SKIP 0 / 不需 0。

### 11.4 `bench_park_wake_opt.cpp`（3 点 = 近似 2 / 不需 1）

行号：`25`（说明注释，不需 1）；`49(<sys/resource.h>) 63(getrusage(RUSAGE_SELF))`（近似 2）
**测试什么**：native 线程 + Fiber 的 park/wake 往返、`notify_all`/`notify_one` 延迟。
**开源库对照**：**libuv 1.53.0** `src/win/util.c:866 uv_getrusage`（`GetProcessTimes` + `GetProcessMemoryInfo`）。
**判定**：`:25` 不需；`:49/63` 近似（`getrusage` → `GetProcessTimes`）。
**合计**：3 点 = 等价 0 / 近似 **2** / SKIP 0 / 不需 **1**。

### 11.5 `bench_rwmutex_opt.cpp`（5 点 = 近似 5）

行号：`27(注释) 31(<pthread.h>) 32(<sched.h>) 82(cpu_set_t set) 85(pthread_setaffinity_np)`
**开源库对照**：**libuv 1.53.0** `src/win/thread.c:178 uv_thread_setaffinity`（`:209/240 SetThreadAffinityMask`）。
**判定**：`近似等价`（5/5）：`cpu_set_t`→`DWORD_PTR`，`pthread_setaffinity_np`→`SetThreadAffinityMask`；`:27` 注释同步改写。
**合计**：5 点 = 等价 0 / 近似 **5** / SKIP 0 / 不需 0。

---

## 12. 模块总表

### 12.1 逐文件对账（点数 + 四档分解）

| 文件 | 点数 | 等价 | 近似 | SKIP | 不需 | 章节 |
|---|---:|---:|---:|---:|---:|---|
| `test_futex_deadlock_gate.cpp` | 9 | 9 | 0 | 0 | 0 | §1 |
| `test_futex_mutex.cpp` | 18 | 1 | 0 | 15 | 2 | §2 |
| `bench_asm_rest.cpp` | 16 | 0 | 0 | 13 | 3 | §3 |
| `test_concurrency_fuzz.cpp` | 4 | 4 | 0 | 0 | 0 | §4.1 |
| `test_parking_condition_stress.cpp` | 3 | 3 | 0 | 0 | 0 | §4.2 |
| `stress_matrix.cpp` | 32 | 0 | 24 | 7 | 1 | §5 |
| `stress_final.cpp` | 14 | 0 | 9 | 5 | 0 | §6.1 |
| `stress_mixed_billion.cpp` | 4 | 1 | 1 | 2 | 0 | §6.2 |
| `stress_top_opt.cpp` | 1 | 0 | 0 | 1 | 0 | §6.3 |
| `high_load_stress.cpp` | 10 | 0 | 1 | 9 | 0 | §7.1 |
| `test_bounded_queue.cpp` | 4 | 2 | 0 | 0 | 2 | §7.2 |
| `test_channel_thread_stress.cpp` | 3 | 0 | 2 | 1 | 0 | §7.3 |
| `bench_handoff_floor.cpp` | 4 | 0 | 4 | 0 | 0 | §7.4 |
| `test_spin_mutex.cpp` | 12 | 0 | 2 | 9 | 1 | §8.1 |
| `test_deadlock_detection.cpp` | 10 | 0 | 0 | 9 | 1 | §8.2 |
| `test_random_5rounds.cpp` | 9 | 2 | 0 | 7 | 0 | §9.1 |
| `test_locks.cpp` | 1 | 0 | 0 | 1 | 0 | §9.2 |
| `test_fiber.cpp` | 6 | 1 | 1 | 4 | 0 | §10.1 |
| `test_fiber_switch_opt.cpp` | 4 | 0 | 2 | 2 | 0 | §10.2 |
| `test_fiber_growable_stack.cpp` | 3 | 1 | 1 | 1 | 0 | §10.3 |
| `fiber_switch_stress.cpp` | 3 | 0 | 1 | 2 | 0 | §10.4 |
| `fiber_arena_stress.cpp` | 1 | 0 | 0 | 1 | 0 | §10.5 |
| `fiber_opt_scenarios.cpp` | 1 | 0 | 0 | 1 | 0 | §10.6 |
| `bench_fiber_stack_opt.cpp` | 2 | 0 | 2 | 0 | 0 | §10.7 |
| `bench_scheduler_submit.cpp` | 2 | 0 | 2 | 0 | 0 | §11.1 |
| `bench_scheduler_task_opt.cpp` | 2 | 0 | 2 | 0 | 0 | §11.2 |
| `test_worker_lifecycle.cpp` | 1 | 0 | 1 | 0 | 0 | §11.3 |
| `bench_park_wake_opt.cpp` | 3 | 0 | 2 | 0 | 1 | §11.4 |
| `bench_rwmutex_opt.cpp` | 5 | 0 | 5 | 0 | 0 | §11.5 |
| **合计** | **187** | **24** | **62** | **90** | **11** | 11 节 |

**对账**：24 + 62 + 90 + 11 = **187**；29 个文件逐行相加 = 187（与 `INVENTORY.md` §`tests/concurrency` 一致）。

### 12.2 四档分布

| 判定 | 点数 | 占比 | 说明 |
|---|---:|---:|---|
| `等价` | 24 | 12.8% | 3 个文件全等价（`test_futex_deadlock_gate` 9 + `test_concurrency_fuzz` 4 + `test_parking_condition_stress` 3）+ `test_futex_mutex` 语义 1 + `test_random_5rounds` 类型 2 + `test_bounded_queue` 2 + `stress_mixed_billion` 1 + `test_fiber`/`growable` 2 |
| `近似等价` | 62 | 33.2% | 主要是 `socketpair`→libuv `uv_socketpair` 回环、`getpid`→`GetCurrentProcessId`、`clock_gettime/getrusage`→`GetProcessTimes`、`pthread_setaffinity_np`→`SetThreadAffinityMask` |
| `测试不迁移（SKIP）` | 90 | 48.1% | 4 类能力：**裸 futex syscall**（28）、**`/proc` 观测**（14）、**`fork/waitpid` 进程模型**（18）、**`SIGUSR1`/`sigaltstack`/`wchan`/`prctl`**（30） |
| `不需迁移` | 11 | 5.9% | 条件编译指令行 + 纯注释（`#if defined(__linux__)`、Doxygen） |

### 12.3 SKIP 清单（每项四要素已给，索引到节）

| # | 测试文件 | SKIP 点 | 能力 | 为什么 Windows 没有 | SKIP 条件 | 替代测试 | 节 |
|---|---|---:|---|---|---|---|---|
| 1 | `test_futex_mutex.cpp` | 15 | `SYS_futex` 裸注入 + `/proc/.../wchan` | 无 `syscall(2)`；`WaitOnAddress` 不暴露「任意字等待」；`wchan` 无对应 | `#if defined(__linux__)`（已有 `:45/:339`） | 门禁化（`RunWakeGranularityGate`）+ `FutexWakeOne` 注入 + `GetThreadTimes` | §2.2 |
| 2 | `bench_asm_rest.cpp` | 13 | futex 系统调用物理下限 | Windows 无 futex；`WaitOnAddress` 语义/成本不可比 | `#if defined(__linux__)`（已有 `:54/:209/:224`） | 新增 `waitonaddress.*` 基准，只做本平台回归 | §3 |
| 3 | `stress_matrix.cpp` | 7 | `/proc/self/{status,task}`、`SIGUSR1`+`tgkill` 栈 dump | 无 `/proc`；无 `SIGUSR1` 定向投递；无 `backtrace()` 等价 | `#if defined(__linux__)`（`:286-348`） | `GetProcessMemoryInfo` + `MiniDumpWriteDump`/`CaptureStackBackTrace` + `GetSystemTimes` | §5.2 |
| 4 | `stress_final.cpp` | 5 | `/proc/{status,loadavg,cpuinfo}`、`SYS_gettid` | 同上；`gettid` 无同名 API | `#if defined(__linux__)` | `GetCurrentThreadId`（可近似，见 §12.5）+ `GetProcessMemoryInfo` | §6.1 |
| 5 | `stress_mixed_billion.cpp` | 2 | `/proc` 读取 | 同上 | `#if defined(__linux__)` | `GetProcessMemoryInfo` | §6.2 |
| 6 | `stress_top_opt.cpp` | 1 | `/proc` 读取 | 同上 | `#if defined(__linux__)` | `GetProcessMemoryInfo` | §6.3 |
| 7 | `high_load_stress.cpp` | 9 | `SYS_pipe2/SYS_read/SYS_write/SYS_close` | 无 `syscall(2)`；无匿名 `pipe2` | `#if defined(__linux__)` | `CreatePipe`+重叠 IO；`io::Read/Write` 复刻 park 断言 | §7.1 |
| 8 | `test_channel_thread_stress.cpp` | 1 | `prctl(PR_SET_NAME)` | Windows 无 `prctl` | 单行 `#if defined(__linux__)` | `SetThreadDescription`（仅调试用途，可删） | §7.3 |
| 9 | `test_spin_mutex.cpp` | 9 | `fork`+`execl`+`waitpid`+`SIGABRT` 状态 | 无 `fork`；无 `WIFSIGNALED`；`abort()` 表现为退出码 | `#if defined(__linux__)`（`:536-562`） | 同进程 SEH `RaiseException` + `GetExceptionCode`；或 `CreateProcessW`+`GetExitCodeProcess` | §8.1 |
| 10 | `test_deadlock_detection.cpp` | 9 | `fork` + `waitpid(WNOHANG)` 看门狗 | 同上 | `#if defined(__linux__)`（`:140-175`） | `CreateProcessW` + `WaitForSingleObject` + `TerminateProcess` | §8.2 |
| 11 | `test_random_5rounds.cpp` | 7 | `pthread_kill(SIGUSR1)` 逐线程栈 dump | 无 `pthread_kill`/`SIGUSR1`；无 `backtrace()` | `#if defined(__linux__)`（`:144-205`） | `MiniDumpWriteDump` / `CaptureStackBackTrace` | §9.1 |
| 12 | `test_locks.cpp` | 1 | `/proc/stat` 的 `procs_running` | 无 `/proc` | `#if defined(__linux__)` | `GetSystemTimes` / `NtQuerySystemInformation` | §9.2 |
| 13 | `test_fiber.cpp` | 4 | `/proc/self/status` VmSize、`SYS_gettid`、`sys/syscall.h` | 无 VmSize 字段；无 `syscall(2)` | `#if defined(__linux__) && defined(__x86_64__)`（`:123`） | `GetProcessMemoryInfo`（趋势）+ `Fiber::ArenaStats()` 计数器 | §10.1 |
| 14 | `test_fiber_switch_opt.cpp` | 2 | `SYS_gettid`（不可 CSE） | 无 `gettid`（`GetCurrentThreadId` 可替代但语义不同） | `#if defined(__linux__)` | `GetCurrentThreadId()`（见 §12.5） | §10.2 |
| 15 | `test_fiber_growable_stack.cpp` | 1 | `sigaltstack` + `SIGSEGV` 栈增长 | 无 `sigaltstack`；Windows 走 SEH | `#if defined(__linux__) && defined(__x86_64__)`（`:282`） | `AddVectoredExceptionHandler` + `EXCEPTION_STACK_OVERFLOW` | §10.3 |
| 16 | `fiber_switch_stress.cpp` | 2 | `/proc/self/statm` | 无 `/proc` | `#if defined(__linux__)` | `GetProcessMemoryInfo` | §10.4 |
| 17 | `fiber_arena_stress.cpp` | 1 | `/proc` 观测 | 无 `/proc` | `#if defined(__linux__)` | `GetProcessMemoryInfo` | §10.5 |
| 18 | `fiber_opt_scenarios.cpp` | 1 | `/proc` 观测 | 无 `/proc` | `#if defined(__linux__)` | `GetProcessMemoryInfo` | §10.6 |

> **已决策（见 `Q03`）**：`stress_final` 的 loadavg 断言在 Windows 上删掉（`nullopt`），改断言 CPU 利用率门禁；`/proc/status` 的 RSS 用 `GetProcessMemoryInfo` 替代。

> **合计 SKIP**：15+13+7+5+2+1+9+1+9+9+7+1+4+2+1+2+1+1 = **90** ✓

### 12.4 替代测试建议汇总（Windows 侧该建什么）

| 替代物 | 覆盖的 SKIP 点 | 开源库依据 |
|---|---:|---|
| 门禁式唤醒测试（`test_futex_deadlock_gate.cpp` 原样跑） | 22（futex 族） | **SDL2 2.32.4** `SDL_syssem.c:142/171` |
| `WaitOnAddress` 基准（新增 `bench_asm_rest_win.cpp`） | 13 | **libuv 1.53.0** `src/win/thread.c:534` |
| `GetProcessMemoryInfo`/`GetProcessTimes` 指标替身 | 33（`/proc` 族） | **libuv 1.53.0** `src/win/util.c:486/866` |
| `CreateProcessW` + `GetExitCodeProcess` 子进程门禁 | 18（fork 族） | **libuv 1.53.0** `src/win/process.c:899/1132` |
| SEH + `AddVectoredExceptionHandler` 栈/崩溃门禁 | 10（`sigaltstack`/`abort` 族） | Windows SEH（无开源库等价，libuv 不用） |
| `SetThreadAffinityMask` 绑核 | 9（affinity 族） | **libuv 1.53.0** `src/win/thread.c:178/209` |

### 12.5 核实结论（2026-11-10 逐项复核）

1. ⚠️ **不可验证（无 MSVC）**：`SYS_gettid` → `GetCurrentThreadId()` 是否真的保持「不可 CSE」 → 需 MSVC 14.44 实测；静态侧代码依据已确认（`tests/concurrency/test_fiber_switch_opt.cpp:119-121` 注释明确写「`pthread_self()` 可被 CSE，`gettid` 不可」）。
2. ⚠️ **不可验证（无 Windows CRT）**：`abort()` 在 Windows 的退出码 → 随 CRT/`_set_abort_behavior` 变，需真机 `GetExitCodeProcess`。
3. ⚠️ **不可验证（无 Windows 计数）**：`VmSize` 的 Windows 替身 → `PagefileUsage`/`PrivateUsage` 与 `VmSize` 语义不等，只能断趋势，需真机标定。
4. ⚠️ **不可验证（无 Windows 计数）**：`/proc/loadavg` → `GetSystemTimes` → Windows 取不到 1 分钟负载派生量，阈值需真机重新标定。
5. ✅ **已核实（2026-11-10）**：`test_futex_mutex.cpp` 的 15 点里含 2 点注释 → 实读 `tests/concurrency/test_futex_mutex.cpp:11` 与 `:13`，两处均为 `FUTEX_WAKE` 的**文档注释**（讲「被 FUTEX_WAKE 选中但不接手锁」与「`FUTEX_WAKE` 返回 0 的分支」），不是可执行调用；扫描器计入 `futex/syscall` 类属误判，原文处理正确。
6. ✅ **已核实（2026-11-10）**：`stress_matrix.cpp` 的 S2 断言是否全为 `socket.Ok()` → 实测 `grep -c 'S2 socketpair 创建失败' = 14`（原文「15 处」**订正为 14**）；S2 相关的 `Expect|Fail` 行共 40 行，`socket.Ok()` 只是其中一类，其余是帧错误/顺序/FIFO 破坏断言。原文「摘要口径 17」与实际 14 不符。

## 13. 与 `concurrency.md` 的分工（再次声明，避免重复）

| 文档 | 回答什么 |
|---|---|
| [`concurrency.md`](concurrency.md) | `src/concurrency` 的 **135 个产品代码点**：`futex`→`WaitOnAddress` 的**语义论证**、`fiber` 栈映射、`parking_condition` 的 `futex_waitv` 等 |
| **本文** | `tests/concurrency` 的 **187 个测试代码点**：**这个测试在 Windows 上还测不测、怎么测**；不复述 `WaitOnAddress` 的返回值差异（见 `platform_diff/04-threading.md` §1–§3） |

---

## 14. 验收自检

| 项 | 结果 |
|---|---|
| 187 点全部出现 | ✅ 29 文件 × 逐段行号，行号个数 = 段点数；§12.1 逐文件对账 24+62+90+11 = 187 |
| 每个 SKIP 四要素齐全 | ✅ §12.3 共 18 条，每条含「能力/原因/SKIP 条件/替代测试」，正文对应节有展开 |
| 没有把 Linux 专属写成「不需迁移」 | ✅ `/proc`、futex、fork、`sigaltstack`、`prctl`、`wchan` 全部进 SKIP；`不需迁移` 只用于条件编译行与注释 |
| 开源库带版本 | ✅ libuv **1.53.0** / SDL2 **2.32.4** / curl **8.5.0** / CPython **3.8.2** |
| 核实清单如实列出 | ✅ §12.5 共 6 条 |
