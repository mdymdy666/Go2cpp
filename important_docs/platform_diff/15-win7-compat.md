# 15 · Win7 支持：版本策略与降级矩阵

> **用户要求**：支持 Win7。
> **本章回答**：哪些 API 在 Win7 上不存在、怎么降级、如何在**一个二进制里**同时支持 Win7/Win8/Win10。
> **判定标准**：见 [`00-method.md`](00-method.md)；本项目的等价规范见 `docs/correctness-standards.md` §六。

---

## 0. 三条结论（先看这个）

1. **不要靠「抬 `_WIN32_WINNT`」来用新 API**。抬到 0x0602 会让编译器允许 Win8 API，
   但在 Win7 上**加载即失败**（`STATUS_ENTRYPOINT_NOT_FOUND`），而且**编译期发现不了**。
2. **正确范式（CPython 3.8 的做法）**：`_WIN32_WINNT` **钉低**（Vista/Win7），
   对少数确实需要的「更高版本 API」**手工声明函数原型 + 运行时 `GetProcAddress`**。
   CPython 的 `Modules/posixmodule.c:12344-12346` 就是这么用 Win7 专属的
   `GetActiveProcessorCount` 的，注释原文："avoid pulling in all of the Win7 APIs in 3.8"。
3. **能编译期 `#if` 的只有「Win7 一定有」的 API**（Vista+ 的那批：`SRWLOCK`、
   `CONDITION_VARIABLE`、`WSAPoll`、`GetTickCount64`、`GetAdaptersAddresses`）；
   **Win8+/Win10+ 的一律运行时探测**。

---

## 1. 版本基准：本项目应该钉在哪

| 策略 | `_WIN32_WINNT` | 优点 | 缺点 |
|---|---|---|---|
| **A. 钉 Vista（0x0600）** | Vista | 能跑 Vista+（CPython 3.8 的选择） | 用不了 Win7+ 的 API（除非手工声明） |
| **B. 钉 Win7（0x0601）** | Win7 | 可直接用 `GetActiveProcessorCount` 等 Win7 API | 彻底放弃 Vista |
| **C. 钉 Win8（0x0602）** | Win8 | 可直接用 `WaitOnAddress` | **放弃 Win7**（与用户要求冲突） |
| **D. 钉 Win10（0x0A00）** | Win10 | 可直接用 `CreateWaitableTimerEx(HIGH_RESOLUTION)` | **放弃 Win7** |

**本项目选 B（钉 Win7 = 0x0601）**：用户明确要求 Win7，且 Win7 已经覆盖了绝大多数需要的 API；
Win8+/Win10+ 的三个关键能力（`WaitOnAddress`、`GetSystemTimePreciseAsFileTime`、
`CreateWaitableTimerEx(HIGH_RESOLUTION)`）全部**运行时探测 + 降级**。

> **反例（必须避免）**：`#define _WIN32_WINNT 0x0602` 然后直接调 `WaitOnAddress`——
> 编译通过、链接通过，Win7 上**启动即崩**。

---

## 2. Win7 缺失 API × 本项目能力矩阵

### 2.1 同步原语

| 能力 | 最低版本 | Win7 可用 | Win7 降级方案 | 差异 |
|---|---|---|---|---|
| `CRITICAL_SECTION` | WinNT 3.1 | ✅ | —— | 天然可递归、有 owner |
| `SRWLOCK` | **Vista** | ✅ | —— | 非递归，最快 |
| `CONDITION_VARIABLE` | **Vista** | ✅ | —— | 与 `SRWLOCK`/`CRITICAL_SECTION` 配对 |
| **`WaitOnAddress`/`WakeByAddress`** | **Win8** | ❌ | **① 自旋 + `Sleep(0)` 有界退避**（**本项目已实现**：`futex.hpp:342-372` 的 `FutexSpinWait`，64×`YieldProcessor` + 256×`Sleep(0)` + `Sleep(1)`）；**② `CONDITION_VARIABLE` 模拟**（CPython 3.8 的做法：`CRITICAL_SECTION` + `Semaphore`，备选） | 无「按地址原子比较」；唤醒粒度变粗；唤醒延迟最多 1 ms、等待期间有 CPU 占用；亚毫秒超时不可得 |
| `CreateEvent`/`CreateSemaphore` | WinNT 3.1 | ✅ | —— | 内核对象，重量级 |

**futex 在 Win7 上的可行方案**（按优先级）：

1. **`CONDITION_VARIABLE` 模拟**（CPython 3.8 `_PY_EMULATED_WIN_CV=1` 路径）：
   `CRITICAL_SECTION` 保护一个「代值（generation）」+ `SleepConditionVariableCS` 等待；
   唤醒时 `++generation` + `WakeConditionVariable`。
   - **语义**：可模拟「原子比较后等待」，但需要**多一次加锁**；
   - **代价**：比 `WaitOnAddress` 慢一个量级（两次内核进出）；
   - **是否等价**：**近似等价**（唤醒可能丢，必须循环重读值——这本来就是铁律）。
2. **自旋 + `Sleep(0)`/`SwitchToThread` 有界退避**：
   - **语义**：不是真等待，是轮询 → **CPU 占用高**，只在极短临界区可接受；
   - **是否等价**：**近似等价**（有延迟上界，但会烧 CPU）。

> **本项目的分层救了我们**：futex 只在 **M 层**使用（调度器判定本 M 无 Fiber 可跑才进），
> 所以 Win7 上退化为「`CRITICAL_SECTION` + `CONDITION_VARIABLE` 模拟」是可以接受的——
> 它阻塞的是 M（本来就该阻塞），不会像 Fiber 层那样死锁。

### 2.2 时间与定时

| 能力 | 最低版本 | Win7 可用 | Win7 降级方案 | 精度差异 |
|---|---|---|---|---|
| `GetSystemTimeAsFileTime` | WinNT 3.1 | ✅ | —— | **系统节拍**（典型 15.625 ms） |
| **`GetSystemTimePreciseAsFileTime`** | **Win8** | ❌ | **① 保留 `GetSystemTimeAsFileTime`（15.6 ms）；② QPC 校准法（见下）** | 亚微秒 → 15.6 ms |
| `QueryPerformanceCounter` | XP | ✅ | —— | QPF 常见 10 MHz（100 ns）或 3.579545 MHz（279 ns） |
| `GetTickCount64` | Vista | ✅ | —— | 毫秒、无 49.7 天回绕（`GetTickCount` 有） |
| **`CreateWaitableTimerEx(HIGH_RESOLUTION)`** | **Win10 1607** | ❌ | **① `CreateWaitableTimer`（普通精度）+ `timeBeginPeriod(1)`；② `Sleep()`** | 亚毫秒 → ~1 ms（依赖 `timeBeginPeriod`） |
| `timeBeginPeriod`/`timeEndPeriod` | Win2000+ | ✅ | —— | **全局副作用**：抬高全系统定时器频率、增加功耗，必须成对调用 |

**「QPC 校准法」**（在 Win7 上获得亚毫秒墙钟的常用手法）：
用 `GetSystemTimeAsFileTime` 的**整秒边界**校准 QPC 到墙钟的偏移，之后用 QPC 增量推算墙钟。
精度可达 ~100 ns，但**跨休眠/跨核可能漂移**，需要周期性重校准。

> **CPython 3.8 的选择值得注意**：它**根本不用** `GetSystemTimePreciseAsFileTime`
> （`pytime.c:661` 直接 `GetSystemTimeAsFileTime`），所以 `time.time()` 精度就是 15.6 ms。
> 这是「为了 Vista 兼容而放弃精度」的选择——**本项目不要学**，我们钉 Win7，可以做得更好。

### 2.3 IO 与网络

| 能力 | 最低版本 | Win7 可用 | 备注 |
|---|---|---|---|
| `WSAPoll` | **Vista** | ⚠️ **可用但有 bug** | 连接失败不报 `POLLOUT`/`POLLERR`；被删 socket 不通知 → **必须补 `getsockopt(SO_ERROR)`** |
| `select` | WinNT 3.1 | ✅ | `FD_SETSIZE` 默认 64，可 `#define` 抬高（CPython 抬到 512） |
| `WSASendMsg`/`WSARecvMsg` | Vista+（`WSAIoctl` 取） | ✅ | 运行时指针 |
| `WSASend`/`WSARecv`/`WSASendTo`/`WSARecvFrom` | WinNT 3.1 | ✅ | 降级路径 |
| `CreateIoCompletionPort`/`GetQueuedCompletionStatus` | WinNT 3.5 | ✅ | IOCP 在 Win7 可用 |
| `GetAdaptersAddresses` | Win2000+ | ✅ | 本地地址枚举 |
| `SO_EXCLUSIVEADDRUSE` | WinNT 4.0 | ✅ | 必须用（`SO_REUSEADDR` 语义反转） |
| **`AF_UNIX`** | **Win10 1803** | ❌ | Win7 无 Unix socket → 必须条件化；替代：loopback TCP 对或命名管道 |
| `TransmitFile` | WinNT 3.51 | ✅ | `sendfile` 的等价物 |

**Win7 上 `WSAPoll` 的已知 bug**（本项目的 `io_backend_wsa_poll.cpp` 直接受影响）：

| bug | 表现 | 规避 |
|---|---|---|
| 连接失败不报 `POLLOUT` | `connect` 失败后 `WSAPoll` 可能永远不返回 | `POLLOUT` 后**必须** `getsockopt(SO_ERROR)`（本项目已做） |
| 被删除的 socket 不通知 | `closesocket` 后 `WSAPoll` 不返回 `POLLNVAL` | 关闭前先从轮询集合移除；或用游标轮转（本项目 `io_backend_wsa_poll` 需改） |
| 只支持 socket | 不能等 `HANDLE`/管道/`eventfd` | reactor 的唤醒必须用 loopback socket（见 `01-io-model.md`） |

### 2.4 进程与文件

| 能力 | 最低版本 | Win7 可用 | 备注 |
|---|---|---|---|
| `CreateProcess` | WinNT 3.1 | ✅ | `fork` 的替代 |
| `ReadFile`/`WriteFile` + `OVERLAPPED.Offset` | WinNT 3.1 | ✅ | `pread`/`pwrite` 的等价 |
| `MoveFileEx(REPLACE_EXISTING\|WRITE_THROUGH)` | WinNT 3.1 | ✅ | `rename` 覆盖的等价 |
| `FlushFileBuffers` | WinNT 3.1 | ✅ | `fsync` 的等价 |
| `FileDispositionInformationEx`（POSIX 语义删除） | **Win10 1709** | ❌ | Win7 只能用 `DeleteFile`（打开中的文件删不掉）→ 需「关闭后删」+ 重试（SQLite 的做法） |
| `GetActiveProcessorCount` | **Win7** | ✅ | 若钉 Vista 则需手工声明（CPython 的做法） |

---

## 3. 运行时探测的标准写法

```cpp
// 只在需要时解析一次；失败返回 nullptr，调用方降级
template <typename Fn>
Fn ResolveKernel32(const char* name) {
    static const HMODULE kBase = ::GetModuleHandleW(L"KernelBase.dll");  // Win7 有
    if (!kBase) return nullptr;
    return reinterpret_cast<Fn>(::GetProcAddress(kBase, name));
}

using PfnWaitOnAddress = BOOL (WINAPI*)(volatile void*, PVOID, SIZE_T, DWORD);
static PfnWaitOnAddress g_wait_on_address = ResolveKernel32<PfnWaitOnAddress>("WaitOnAddress");
```

**四个必须探测的**（本项目）：

| 函数 | DLL | 失败时降级 |
|---|---|---|
| `WaitOnAddress` | `KernelBase.dll` | 本项目走 `FutexSpinWait` 有界退避（`futex.hpp:342-372`）；`CONDITION_VARIABLE` 模拟是备选 |
| `WakeByAddressSingle/All` | `KernelBase.dll` | 同上 |
| `GetSystemTimePreciseAsFileTime` | `KernelBase.dll` | QPC 校准法 或 `GetSystemTimeAsFileTime` |
| `CreateWaitableTimerExW` + `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` | `KernelBase.dll` | `CreateWaitableTimerW` + `timeBeginPeriod(1)` |

**探测的判定标准**：`GetProcAddress != nullptr` **且** 该 API 在文档中可用。
**不要**用 `GetVersionEx` 判版本（受兼容性清单影响，返回值可能被 lie）。

---

## 4. 「一个二进制同时支持 Win7/Win8/Win10」的检查清单

- [ ] `_WIN32_WINNT` 钉 **0x0601**（Win7），CI 里用 Win7 目标验证链接；
- [ ] 所有 Win8+/Win10+ API **只经 `GetProcAddress` 调用**，代码里**不出现直接调用**；
- [ ] 每个探测点都有**降级路径**，且降级路径有测试（可在 Win10 上强制走降级分支验证）；
- [ ] 不在全局 `#define _WIN32_WINNT` 之后直接调 Win8 API；
- [ ] 用 `dumpbin /imports`（或 `objdump -p`）检查二进制**没有静态导入** Win8/Win10 的符号；
- [ ] 在 Win7 上实跑一遍冒烟测试（不能只靠「应该没问题」）。

> **最后一条最重要**：`dumpbin /imports` 是**唯一能在没有 Win7 机器时**发现问题的静态手段——
> 只要导入表里出现 `WaitOnAddress`，就说明有人在静态链接它，Win7 上必崩。

---

## 5. 本项目现状

| 能力 | 现状 | 需做什么 |
|---|---|---|
| `WaitOnAddress` | 已用**动态解析**（`platform/futex.hpp`，见 `04-threading.md`） | ✅ 已符合；**已有降级**：Win7 无导出时走 `futex.hpp:342-372` 的 `FutexSpinWait`（有界退避），可用但唤醒延迟最多 1 ms、等待期间有 CPU 占用 |
| `GetSystemTimePreciseAsFileTime` | `platform/steady_clock.cpp` 用 `GetProcAddress` 探测 | ✅ 已符合 |
| `CreateWaitableTimerEx(HIGH_RESOLUTION)` | 已探测 + 退化 `CreateWaitableTimerW` | ✅ 已符合 |
| `WSAPoll` 的 Win7 bug | 部分处理（`SO_ERROR` 已补；轮转窗口未做） | ⏳ `io_backend_wsa_poll` 需改 |
| `AF_UNIX` | 已 `#if` 条件化（R3b-1） | ✅ |
| `_WIN32_WINNT` | 当前 `0x0A00`（`steady_clock.cpp:16-18`） | ⚠️ **需改成 0x0601**（否则有人可能直接调 Win8 API） |

---

## 6. 参考项目索引

| 项目 | 文件 | 内容 |
|---|---|---|
| **CPython 3.8** | `PC/pyconfig.h:139` | `Py_WINVER 0x0600`（钉 Vista） |
| CPython 3.8 | `Modules/posixmodule.c:12344-12346` | **手工声明 + 静态调用 Win7 的 `GetActiveProcessorCount`**（"avoid pulling in all of the Win7 APIs"） |
| CPython 3.8 | `Include/internal/pycore_condvar.h:45-53` | `_PY_EMULATED_WIN_CV=1`：用 `CRITICAL_SECTION`+`Semaphore` 模拟 CV |
| CPython 3.8 | `Python/pytime.c:661` | 直接用 `GetSystemTimeAsFileTime`（**不用** Precise → 15.6 ms） |
| CPython 3.8 | `Modules/selectmodule.c:35-37` | `FD_SETSIZE` 抬到 512 |
| CPython 3.8 | `Objects/exceptions.c:839-842` | WSA 错误 `>=10000` **不转 errno**，直接暴露 |
| SDL2 | `src/timer/windows/SDL_systimer.c:41-58` | `timeBeginPeriod` 的全局副作用（自认「影响 Windows 上很多东西」） |
| libuv | `src/win/poll.c` | AFD 双请求（**不用 WSAPoll**，绕开其 bug） |

---

## 7. 本章状态

| 节 | 状态 |
|---|---|
| §0 三条结论 | ✅ |
| §1 版本基准 | ✅（选 B：钉 0x0601） |
| §2 能力矩阵 | ✅ 同步/时间/IO/文件 四类 |
| §3 运行时探测写法 | ✅ |
| §4 检查清单 | ✅（含 `dumpbin /imports` 这个无 Win7 机器时的唯一静态手段） |
| §5 本项目现状 | ✅（一处需改：`_WIN32_WINNT` 从 0x0A00 → 0x0601） |
| §6 索引 | ✅ |
