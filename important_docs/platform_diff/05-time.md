# 05 · 时间与定时

> **覆盖**：`clock_gettime`（`CLOCK_REALTIME`/`CLOCK_MONOTONIC`/`CLOCK_MONOTONIC_RAW`）/ `nanosleep` / `clock_nanosleep` / `timerfd` / `timespec`
> **判定标准**：见 [`00-method.md`](00-method.md)
> **本项目最痛的坑**：`steady_clock.cpp` 的高精度 timer 是**静态单例** → 并发 `SleepNanos` 互相取消、`WaitForSingleObject(INFINITE)` 可能**永久挂住**

---

## 0. 一页结论

| 能力 | Linux | Windows | 判定 |
|---|---|---|---|
| **墙钟（实时）** | `CLOCK_REALTIME` | `GetSystemTimePreciseAsFileTime`（**Win8+**）/ `GetSystemTimeAsFileTime`（15.6 ms） | **近似等价**（Win8+ 精确；Win7 需 QPC 校准法） |
| **单调时钟** | `CLOCK_MONOTONIC` | `GetTickCount64`（Vista+，**毫秒**）/ QPC（**更高精度**） | **近似等价**（QPC 跨核可能倒流；Windows uptime 含休眠，与 `CLOCK_MONOTONIC` 的「休眠停走」不一致） |
| **高精度计数** | `clock_gettime`（ns） | `QueryPerformanceCounter`（10 MHz → 100 ns 或 3.579545 MHz → 279 ns） | **近似等价**（QPC **跨核/跨 socket 可能不单调**，必须加单调性检查） |
| **睡眠** | `nanosleep`（ns 精度，`EINTR` 续睡） | `Sleep`（15.6 ms）/ **`CreateWaitableTimerEx(HIGH_RESOLUTION)`**（**Win10 1607+**，~0.5 ms） | **近似等价**（Win7 只能 ~1 ms） |
| `timerfd` | 可进 epoll | **无** | **不可能等价**（需独立线程） |

---

## 1. 三类时钟：**不要混用**

| 类 | 用途 | Linux | Windows | 陷阱 |
|---|---|---|---|---|
| **墙钟**（Wall） | 显示时间、日志时间戳 | `CLOCK_REALTIME` / `gettimeofday` | `GetSystemTime(Precise)AsFileTime` | **会被 NTP 调整、可回退**，绝不能用于测量时间差 |
| **单调时钟**（Monotonic） | 超时、间隔测量 | `CLOCK_MONOTONIC` | `GetTickCount64` 或 QPC | 休眠时**不一定停走**（`CLOCK_BOOTTIME` 才计休眠） |
| **高精度计数**（Performance） | 基准测试、细粒度计时 | `CLOCK_MONOTONIC`（ns） | QPC | QPC **跨核可能不一致**（见 §4） |

**铁律**：**测量时间差只能用单调时钟**。墙钟会被 NTP 调整，用它算 `deadline` 会出现「负超时」或「永远不到期」。

---

## 2. 墙钟：`GetSystemTimePreciseAsFileTime`（Win8+）

### 2.1 三个 API 的精度

| API | 最低版本 | 精度 | 说明 |
|---|---|---|---|
| `GetSystemTimeAsFileTime` | WinNT 3.1 | **系统节拍**（典型 15.625 ms） | 快，但精度低 |
| **`GetSystemTimePreciseAsFileTime`** | **Win8** | **< 1 µs** | 首选（Win8+） |
| `timeGetTime` | Win2000 | 毫秒（受 `timeBeginPeriod` 影响） | 旧 API，不推荐 |

### 2.2 运行时探测（**必须**）

```cpp
using PfnGetSystemTimePreciseAsFileTime = VOID (WINAPI*)(LPFILETIME);
static PfnGetSystemTimePreciseAsFileTime g_precise = [] {
    auto fn = reinterpret_cast<PfnGetSystemTimePreciseAsFileTime>(
        ::GetProcAddress(::GetModuleHandleW(L"KernelBase.dll"),
                         "GetSystemTimePreciseAsFileTime"));
    return fn;
}();

void WallClockNow(FILETIME* out) {
    if (g_precise) { g_precise(out); return; }
    ::GetSystemTimeAsFileTime(out);       // Win7：15.6 ms
}
```

### 2.3 Win7 上的「QPC 校准法」（要亚毫秒墙钟的唯一办法）

思路：用 `GetSystemTimeAsFileTime` 的**整秒边界**校准 QPC 相对墙钟的偏移，之后用 QPC 增量推算墙钟。

```
1. 循环等到 GetSystemTimeAsFileTime 的 fractional 部分跨过 0（约 15.6 ms 粒度，等 1-2 个节拍）
2. 记录此刻的 QPC 值  ->  QPC 与墙钟的锚点
3. 墙钟 = 锚点墙钟 + (QPC_now - 锚点QPC) / QPF
4. 每 N 秒（或检测到漂移 > 阈值）重新校准
```

**代价与风险**：
- 精度可达 ~100 ns，但**跨休眠会漂**（睡眠期间 QPC 是否停走取决于硬件）；
- **NTP 调整会破坏锚点** → 必须周期性重校准；
- 实现复杂度**远高于**直接接受 15.6 ms。

**建议**：本项目**不要**自己实现 QPC 校准法，而是
- Win8+ 用 `GetSystemTimePreciseAsFileTime`；
- Win7 上**明确文档化「墙钟精度 15.6 ms」**（对齐 CPython 3.8 的选择）。

---

## 3. 睡眠：`CreateWaitableTimerEx(HIGH_RESOLUTION)`

### 3.1 精度阶梯

| 方法 | 最低版本 | 实测精度 | 说明 |
|---|---|---|---|
| `Sleep(ms)` | WinNT | **15.6 ms**（默认节拍） | 不加 `timeBeginPeriod` 时最差 |
| `Sleep(ms)` + `timeBeginPeriod(1)` | Win2000 | **~1 ms** | 全局副作用（§3.3） |
| **`CreateWaitableTimerEx(HIGH_RESOLUTION)`** | **Win10 1607** | **~0.5 ms** | 本项目实测：5 ms 请求 → avg 5.191 ms / max_late 0.478 ms |
| 忙等（`QueryPerformanceCounter` 自旋） | 全版本 | 纳秒级 | **烧 CPU**，只用于极短补偿 |

### 3.2 正确实现（**每次调用一个 timer**，不要单例）

```cpp
bool SleepNanos(std::chrono::nanoseconds ns) {
    if (ns <= 0ns) return true;
#if _WIN32
    // 每调用独立 timer —— 单例会让并发调用互相取消（本项目旧 bug，见 §7）
    HANDLE timer = CreateHighResolutionTimer();     // 见下
    if (!timer) { ::Sleep(ToMillisecondsCeil(ns)); return true; }
    LARGE_INTEGER due{};
    due.QuadPart = -static_cast<LONGLONG>(ns.count() / 100);   // 相对时间，100ns 单位
    if (!::SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        ::CloseHandle(timer);
        return false;
    }
    ::WaitForSingleObject(timer, INFINITE);
    ::CloseHandle(timer);
    return true;
#endif
}

HANDLE CreateHighResolutionTimer() {
    // Win10 1607+：高精度；失败回退普通 timer
    static const auto kCreate = reinterpret_cast<PfnCreateWaitableTimerExW>(
        ::GetProcAddress(::GetModuleHandleW(L"KernelBase.dll"), "CreateWaitableTimerExW"));
    if (kCreate) {
        HANDLE h = kCreate(nullptr, nullptr,
                           CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (h) return h;
    }
    return ::CreateWaitableTimerW(nullptr, FALSE, nullptr);
}
```

**四个要点**：
1. **相对时间用负的 `QuadPart`**（`SetWaitableTimer` 约定：负 = 相对，正 = 绝对 UTC）；
2. **单位是 100 ns**（不是纳秒）；
3. **`INFINITE` 只在「timer 保证会被 set 成功」时安全**——若 `SetWaitableTimer` 失败仍等，会**永久挂住**（本项目旧 bug 的来源）；
4. **每次调用建/销毁 timer**（或线程局部池）——**不要全局单例**。

### 3.3 `timeBeginPeriod` 的**全局副作用**（SDL2 的实证）

> SDL2 `src/timer/windows/SDL_systimer.c:84-85` 注释原文：
> "This affects lots of things on Windows besides the SDL timers, like audio callbacks, etc."

> SDL2 `include/SDL_hints.h:2146-2151` 原文：
> "The higher resolution the timer, the more frequently the CPU services timer interrupts…
> but **this takes up power and CPU time**. This hint is only used on Windows."
> 并引用《Windows Timer Resolution: Megawatts Wasted》。

**后果**：
- `timeBeginPeriod(1)` 会**抬高全系统定时器频率** → **所有进程**（不只本进程）的休眠功耗上升；
- SDL2 **在 `SDL_TicksInit` 里默认启用**（hint 默认 "1"），且**任何一次 `SDL_Delay` 都会触发**，
  直到 `SDL_TicksQuit` 才 `timeEndPeriod` → **进程存活期全局生效**。

**本项目该怎么做**：
- **不要默认启用** `timeBeginPeriod`；
- 只在「确实需要 < 15.6 ms 精度」时按需启用，并**成对调用** `timeEndPeriod`；
- Win10 1607+ 优先用 `CreateWaitableTimerEx(HIGH_RESOLUTION)`——它**不需要** `timeBeginPeriod`，
  也就没有全局副作用。

> **本项目现状与上述建议相反**：`futex.hpp:211-217` 在首次解析 `WaitOnAddress` 成功时调用 `timeBeginPeriod(1)`，全仓无 `timeEndPeriod`（`futex.hpp:84` 注释以「与 Go runtime/JVM 一致、避免反复升降抖动」为由**有意不配对**）。后果是定时器分辨率抬升持续到进程退出，属于**进程级全局副作用**——**判定：代码 bug 待修**：要么按引用计数成对 `timeEndPeriod`，要么把它明确成「进程级一次性初始化」并在文档与 API 上承认。

---

## 4. QPC 的坑：跨核、跨 socket、非单调

| 问题 | 现象 | 缓解 |
|---|---|---|
| **跨核不一致** | 线程在核 A 读到 T1，迁到核 B 读到 T2 < T1 → **时间倒流** | 用 `GetTickCount64` 兜底校验；或绑核 |
| **跨 socket（NUMA）** | 多路机器上不同 socket 的 TSC 不同步 | 同上；或只用于同进程短时测量 |
| **休眠** | QPC 是否停走取决于硬件（`QueryPerformanceFrequency` 不变，但计数可能跳） | 用 `GetTickCount64` 做单调兜底 |
| **频率** | QPF 常见 10 MHz（100 ns）或 3.579545 MHz（279 ns），**不是固定值** | 必须用 `QueryPerformanceFrequency` 换算，**不能假设 10 MHz** |

**SDL2 的注释**（`timer/windows/SDL_systimer.c:90-91`）只说
"QueryPerformanceCounter allegedly is always available and reliable as of WinXP"，
**没有讨论跨核/多 socket**——这不是 SDL2 的错，是微软文档层面的保证边界。

**本项目的做法**：
- 单调时钟用 `GetTickCount64`（毫秒，但**保证单调**）；
- 需要更高精度时用 QPC，但**加单调性检查**（若新值 < 旧值，回退到 `GetTickCount64`）。

---

## 5. `timerfd` 的等价物：**没有**

| 平台 | 定时器集成 |
|---|---|
| Linux | `timerfd_create` → 得到 fd → 可进 epoll | 
| Windows | **无**（IOCP/WSAPoll 都不能等 timer） | 

**两种替代**：
1. **独立线程 + `CreateWaitableTimer` + `PostQueuedCompletionStatus`**（Asio 的做法，`win_iocp_io_context.ipp:63-80`）——每个 `IOManager` 多一个线程；
2. **用 `wait()` 的超时参数**（`GetQueuedCompletionStatus(timeout)` / `WSAPoll(timeout)`）做粗粒度定时。

**代价**：Linux 上一个 `timerfd` 就解决的事，Windows 要一个线程。这是**架构成本**，必须写进文档。

---

## 6. `CLOCK_MONOTONIC_RAW` 与 `CLOCK_BOOTTIME`

| Linux 时钟 | 语义 | Windows 等价 | 判定 |
|---|---|---|---|
| `CLOCK_MONOTONIC` | 单调，**休眠时停走** | `GetTickCount64`（uptime，**含休眠**） | **近似等价**（Linux 休眠停走 / Windows uptime 含休眠） |
| `CLOCK_MONOTONIC_RAW` | 单调，**不受 NTP 频率调整** | 无直接等价 | **不可能等价**（QPC 可接近，但不是「raw」语义） |
| `CLOCK_BOOTTIME` | 单调，**含休眠** | `GetTickCount64` | **等价** |

> **SDL2 的 Unix 侧有非单调回退**：`clock_gettime` 失败时 `has_monotonic_time=FALSE` 转 `gettimeofday`
> （`src/timer/unix/SDL_systimer.c:72,122-126`）——这会让「单调」变成「墙钟」，**本项目不要学**，
> 宁可报错也不静默降级。

---

## 7. 本项目现状（2026-11-09）

| 项 | 现状 | 判定 |
|---|---|---|
| `platform/steady_clock.cpp:81-100` | QPC → ns（`double` 换算，~百 ns 误差） | ✅ 可用 |
| `platform/steady_clock.cpp:102-141` | 高精度 timer 路径存在（`GetProcAddress` 探测） | ✅ **功能可用**（实现缺陷见下一行） |
| **但 timer 是静态单例** | 并发 `SleepNanos` 时 `SetWaitableTimer` **互相取消**；`WaitForSingleObject(INFINITE)` 可**永久挂住** | **必须重做**（§3.2 的每调用一个 timer） |
| `_WIN32_WINNT` | `0x0A00`（Win10） | ⚠️ 需降到 `0x0601`（Win7，见 `15-win7-compat.md`） |
| Win7 墙钟精度 | 未文档化 | 需在文档写明「15.6 ms」 |
| `timeBeginPeriod` | **已使用**：`futex.hpp:211-217` 在 `WinFutexApi` 初始化时动态解析 `winmm!timeBeginPeriod` 并调用 `(1)`；全仓无 `timeEndPeriod`（`futex.hpp:84` 注释明说「本头不调用」） | ⚠️ **代码 bug 待修**：全局定时器频率抬升持续到进程退出，违反 §3.3「必须成对」 |

**实测数据**（本项目 `steady_clock` 探针，Win10）：
- 5 ms 请求 → `avg 5.191 ms`、`max_late 0.478 ms`（高精度路径）；
- 若退化到 `Sleep` → **~15.6 ms**。

---

## 8. 参考项目索引

| 项目 | 文件:函数 | 内容 |
|---|---|---|
| **CPython 3.8** | `Python/pytime.c:661` | **直接用 `GetSystemTimeAsFileTime`**（不用 Precise → 15.6 ms） |
| CPython 3.8 | `Python/pytime.c:680,798` | 精度 = `timeIncrement * 1e-7`（不硬编码 15.625） |
| CPython 3.8 | `Python/pytime.c:767-800` | `GetTickCount64` 服务 `monotonic`（毫秒、无回绕） |
| CPython 3.8 | `Python/pytime.c:937-1006` | QPC 服务 `perf_counter`（**不是 monotonic**） |
| CPython 3.8 | `Modules/timemodule.c:1859-1887` | `Sleep`/`WaitForSingleObjectEx`，**无** `CreateWaitableTimerEx`、**无** `timeBeginPeriod` |
| **SDL2** | `src/timer/windows/SDL_systimer.c:41-58` | `SDL_SetSystemTimerResolution`（`timeBeginPeriod`） |
| SDL2 | `src/timer/windows/SDL_systimer.c:84-85` | 自认「影响 Windows 上很多东西」 |
| SDL2 | `include/SDL_hints.h:2146-2151` | 「takes up power and CPU time」+ 引用《Megawatts Wasted》 |
| SDL2 | `include/SDL_timer.h:139-142` | `SDL_Delay` 只保证**下界** |
| SDL2 | `include/SDL_timer.h:43-49` | `SDL_GetTicks` 32 位 **~49 天回绕** |
| Asio | `detail/impl/win_iocp_io_context.ipp:63-80` | IOCP 的定时器 = 独立线程 + `CreateWaitableTimer` + PQS |

---

## 9. 本章状态

| 节 | 状态 |
|---|---|
| §0 结论 | ✅ |
| §1 三类时钟 | ✅（铁律：测量时间差只能用单调时钟） |
| §2 墙钟 | ✅（Win8+ Precise；Win7 的 QPC 校准法 + **建议不实现**） |
| §3 睡眠 | ✅（精度阶梯 + 每调用一个 timer + `timeBeginPeriod` 全局副作用的实证） |
| §4 QPC 的坑 | ✅（跨核/跨 socket/休眠/频率非固定） |
| §5 `timerfd` | ✅（无等价物 → 多一个线程的架构成本） |
| §6 `MONOTONIC_RAW`/`BOOTTIME` | ✅ |
| §7 本项目现状 | ✅（**静态单例 timer 是必须修的 bug**） |
| §8 索引 | ✅ |
