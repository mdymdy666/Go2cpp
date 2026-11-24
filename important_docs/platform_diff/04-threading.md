# 04 · 线程与同步原语

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

> **覆盖**：`futex` / `pthread_mutex` / `pthread_cond` / `sem_t` / `pthread_rwlock` / `pthread_key` / `sched_setaffinity`
> **Windows 对应**：`WaitOnAddress`+`WakeByAddress*` / `SRWLOCK` / `CONDITION_VARIABLE` / `CreateSemaphore` / `SRWLOCK`（读写）/ `TlsAlloc` / `SetThreadAffinityMask`
> **判定标准**：见 [`00-method.md`](00-method.md)
> **本项目最痛的坑**：futex 被 `std::mutex` 替代 → Fiber 下死锁（本章 §1.4 有源码级论证）

---

## 0. 先决条件：本项目的 M:N 模型决定了原语的分层

Go2Cpp 是 **M:N 调度**（M 个 OS 线程上跑 N 个 Fiber）：

- 一个 Fiber 阻塞 **≠** 一个 OS 线程阻塞——Fiber park 时必须让出 M 去跑别的 Fiber；
- 因此**任何「阻塞整条 OS 线程」的原语都不能出现在 Fiber 层**。

| 层 | 允许的原语 | 禁止 |
|---|---|---|
| **Fiber 层**（用户态） | 原子 CAS、用户态 park/入队、无锁队列 | 任何 OS 阻塞调用（`mutex`/`condvar`/`semaphore`/`WaitOnAddress`/`Sleep`） |
| **M 层**（OS 线程） | `futex`/`WaitOnAddress`、`SRWLOCK`、`CONDITION_VARIABLE` | — |

**判据**：一个原语如果「持有它时 Fiber 会 park」，而它又能阻塞同线程其他 Fiber → **必须下移到 M 层**。

> 这一条是本章所有结论的根。SDL2 没有 Fiber，所以它可以把原语放在任意层；本项目不行。

---

## 1. futex（本项目最核心）

### 1.1 Linux 语义的精确定义

`futex(FUTEX_WAIT, uaddr, val, timeout, ...)`：

1. **原子地**比较 `*uaddr == val`；
2. 相等 → 睡眠，直到 `FUTEX_WAKE(uaddr)` 唤醒或超时；
3. 不等 → **立即返回 `EAGAIN`**（快速路径，不进内核）；
4. `timeout` 是**相对时间**（`struct timespec`，纳秒粒度）；
5. `FUTEX_WAKE(uaddr, n)` 唤醒最多 n 个等待者，**返回实际唤醒数**；
6. `PRIVATE` 变体不参与跨进程哈希表，纯进程内更快；
7. **无所有权**：任何线程可 wait/wake 任意地址，没有「持有者」概念。

### 1.2 Windows 等价：`WaitOnAddress` / `WakeByAddress*`（Win8+）

| Linux | Windows | 差异 |
|---|---|---|
| `FUTEX_WAIT(uaddr, val, timeout)` | `WaitOnAddress(uaddr, &val, size, timeout_ms)` | ① timeout 是 **DWORD 毫秒**（非纳秒）；② **返回值语义不同**（见下）；③ `size` 只能 1/2/4/8 |
| `FUTEX_WAKE(uaddr, 1)` | `WakeByAddressSingle(uaddr)` | **无返回值**（Linux 返回实际唤醒数） |
| `FUTEX_WAKE(uaddr, INT_MAX)` | `WakeByAddressAll(uaddr)` | 同上 |
| `FUTEX_WAIT_PRIVATE` | 无对应（`WaitOnAddress` 本身仅进程内） | — |

**返回值语义对照（最容易错的地方）**：

| 情况 | `futex` | `WaitOnAddress` |
|---|---|---|
| 值不等（快速路径） | `-1`, `errno=EAGAIN` | **返回 TRUE**（表示「没有睡，因为值已变」） |
| 被唤醒 | `0` | TRUE |
| 超时 | `-1`, `errno=ETIMEDOUT` | FALSE + `GetLastError()==ERROR_TIMEOUT` |
| 出错 | `-1`, 其他 errno | FALSE + 其他错误码 |

→ **不能只判 `== FALSE` 就当作超时**；必须结合 `GetLastError()` 与「值是否已变」区分
「被唤醒」「快速路径」「真超时」三种情况。

### 1.2.1 真机实测：`WaitOnAddress` 的返回行为与 MSDN 文档**不一致**

> 2026-11-09 在本机（Win10 + MinGW 8.1，原语级 probe）实测：

| 情况 | MSDN 文档 | **实测** |
|---|---|---|
| 比较失败（值已变，不进入等待） | 返回 `FALSE`，`GetLastError() == ERROR_NOT_FOUND` | **返回 `TRUE`，`GetLastError() == 0`** |

**因此**：**不要依赖 `WaitOnAddress` 的返回值来区分「快速路径」与「被唤醒」**。
正确做法是**先做用户态比较**：

```cpp
if (addr->load(relaxed) != expected) return /* 值已变，等价 futex 的 EAGAIN */;
// 只有确认值仍相等，才进入等待
::WaitOnAddress(addr, &expected, sizeof(expected), ms);
// 返回后不管 TRUE/FALSE，一律回到循环重读值
```

这条差异直接决定实现能否通过「快速路径 0 系统调用」的验收：若依赖返回值，
快速路径会被误判成「已被唤醒」，多走一轮循环。

> **方法论教训**：这是「四步法第 4 步（小 demo 验证）」价值的直接证据——
> MSDN 写错了，参考项目也未必覆盖这个分支，只有真机 probe 能发现。

### 1.3 三条铁律（SDL2 源码注释原文）

> `SDL2-2.32.4/src/thread/windows/SDL_syssem.c:170-173`：
> "WaitOnAddress is subject to **spurious and stolen wakeups** so we need to recalculate
> the effective timeout before every wait"

1. **唤醒 ≠ 条件成立**：被唤醒后必须重新读值并 CAS 重试（`while` 循环）；
2. **超时每次重算**：用 `deadline - now`，不能只算一次（虚假唤醒会吃掉预算）；
3. **期望值必须与等待前读到的值一致**：否则会丢失唤醒（唤醒可能发生在「读值」与
   `WaitOnAddress` 之间）。

### 1.4 为什么**不能**用 `std::mutex` / `SRWLOCK` / `CONDITION_VARIABLE` 替代

| # | 缺什么 | 说明 | 源码级依据 |
|---|---|---|---|
| 1 | **缺「按地址」** | `SRWLOCK`/`CONDITION_VARIABLE` 是**预创建对象**；futex 作用于任意 `int*`（Channel 的 seq/状态字）。对象化还要管生命周期 | `SDL2/src/thread/windows/SDL_sysmutex_c.h:64-70` |
| 2 | **缺「值守卫」** | `FUTEX_WAIT` 在**内核里**比较值；`SleepConditionVariableSRW` **无条件睡眠**，SDK 只能靠外部 mutex + 计数器握手模拟 | `SDL2/src/thread/windows/SDL_syscond_cv.c:161` |
| 3 | **缺「跨线程 park」** | `SleepConditionVariableSRW` 的契约是「同线程原子释放锁 → 睡 → **返回前重新持有**」。M:N 下 Fiber 在 A 线程 park、B 线程 unpark，「返回前重新持有」会锁到 B 线程上，owner 语义直接崩坏 | `SDL2/src/thread/windows/SDL_syscond_cv.c:171-174` |
| 4 | **缺「无 owner」** | `std::mutex`/`SRWLOCK`/`CRITICAL_SECTION` 都有线程所有者；**同线程两个 Fiber 拿到同一 thread id** → 第二个 Fiber 的 lock 被当成递归重入**直接放行** → **静默互斥失效**（比死锁更难查） | `SDL2/src/thread/windows/SDL_sysmutex.c:83-85,124`（用 `GetCurrentThreadId()` 判 owner） |
| 5 | **缺亚毫秒超时** | `WaitOnAddress` 是 `DWORD` 毫秒，精度还依赖 `timeBeginPeriod`；futex 是纳秒 `timespec` | `SDL2/src/thread/windows/SDL_syscond_cv.c:147` |
| 6 | **返回值陷阱** | 见 §1.2 对照表 | `SDL2/src/thread/windows/SDL_syssem.c:187`（只判 `== FALSE`） |

> **第 4 条是本项目最危险的一条**：不是性能问题，是**正确性静默失效**。
> 任何用 thread id 判所有者的 OS 原语，都不能直接给 Fiber 用。

### 1.5 正确实现（伪代码，可落地）

```cpp
// 只允许在 M 层调用（调度器判定本 M 已无 Fiber 可跑时才进来）
bool FutexWait(std::atomic<std::uint32_t>* addr, std::uint32_t expected,
               std::chrono::nanoseconds timeout) {
#if defined(__linux__)
    struct timespec ts = ToRelativeTimespec(timeout);
    const long rc = ::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(addr),
                              FUTEX_WAIT_PRIVATE, expected, &ts, nullptr, 0);
    return rc == 0;                       // 0 = 被唤醒；-1 + errno 区分 EAGAIN/ETIMEDOUT
#elif defined(_WIN32)
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        // step1: 快速路径——值已变则不必等待（对齐 futex 的 EAGAIN）
        if (addr->load(std::memory_order_relaxed) != expected) return false;

        // step2: 超时每次重算（虚假唤醒会消耗预算）
        const auto left = deadline - std::chrono::steady_clock::now();
        if (left <= std::chrono::nanoseconds::zero()) return false;
        const DWORD ms = ToMillisecondsCeil(left);   // 向上取整，避免 1ns→0ms

        // step3: 原子比较后等待；expected 必须是「等待前读到的值」
        if (!::WaitOnAddress(addr, &expected, sizeof(expected), ms)) {
            const DWORD err = ::GetLastError();
            if (err == ERROR_TIMEOUT) return false;
            // 其他错误必须记录并上报，不许静默
            return false;
        }
        // step4: 返回 TRUE 不代表条件成立（可能虚假/偷唤醒）——回到循环重读
    }
#else
#error "不支持的平台"
#endif
}

void FutexWake(std::atomic<std::uint32_t>* addr, int count) {
#if defined(__linux__)
    (void)::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(addr),
                    FUTEX_WAKE_PRIVATE, count, nullptr, nullptr, 0);
#elif defined(_WIN32)
    if (count == 1) ::WakeByAddressSingle(addr);
    else            ::WakeByAddressAll(addr);
#endif
}
```

**四个必须遵守的细节**：

1. `expected` 传**进入等待前读到的值**（不是常量）；
2. 循环里**重新读值**（否则丢失唤醒）；
3. 超时**每次重算**；
4. 毫秒转换**向上取整**（否则 1 ns 超时变成 0 ms = 不等待）。

### 1.6 Fallback（Win7 兼容）

`WaitOnAddress` 是 **Win8+**。SDL2 用
`GetModuleHandle("api-ms-win-core-synch-l1-2-0.dll")` 探测（`SDL_syssem.c:392-401`），
失败退回内核 semaphore。

本项目**已有降级**：`WaitOnAddress` 动态解析失败（Win7 无导出，见 `futex.hpp:185-222`）时走 `futex.hpp:342-372` 的 `FutexSpinWait`
（64×`YieldProcessor` + 256×`Sleep(0)` + `Sleep(1)`）。**Win7 可用**，代价是唤醒延迟最多 1 ms、等待期间 CPU 有占用；不需要编译期报错，也不静默退回 `std::mutex`。

### 1.6.1 Win7 降级实现：用 `CONDITION_VARIABLE` 模拟 futex（可直接编译）

`WaitOnAddress` 是 **Win8+**。Win7 上 `futex.hpp:301-304` 目前退到 `FutexSpinWait`（有界退避轮询），
代价是唤醒延迟最多 1 ms、等待期间仍占 CPU。**第二条降级路线**：用一个 `CRITICAL_SECTION` + 一个
`CONDITION_VARIABLE` + 一个代值 `generation` 模拟 futex——能真正睡下去，代价是惊群（见下）。

最低版本：`InitializeCriticalSection`/`EnterCriticalSection`/`LeaveCriticalSection` Win2000+；
`CONDITION_VARIABLE` 全家 + `SleepConditionVariableCS`/`WakeAllConditionVariable` **Vista+（Win7 可用）**；
`GetTickCount64` **Vista+**。

```cpp
// 一个等待域 = 一把 CS + 一个 CV + 一个代值。等待域可以是「全进程一个」（最省内存、最易惊群），
// 也可以「每个 Channel/ParkingCondition 一个」（减少无关唤醒）；**不要**给每个 futex 地址建一个。
class CvFutex {
public:
    CvFutex() { ::InitializeCriticalSection(&cs_); }
    ~CvFutex() { ::DeleteCriticalSection(&cs_); }
    CvFutex(const CvFutex&) = delete;
    CvFutex& operator=(const CvFutex&) = delete;

    // true = 值可能已变/被唤醒（**必须**重检谓词）；false = 超时。
    bool Wait(std::atomic<std::uint32_t>* addr, std::uint32_t expected, DWORD timeout_ms) {
        ::EnterCriticalSection(&cs_);
        if (addr->load(std::memory_order_relaxed) != expected) {   // 快速路径：不进内核
            ::LeaveCriticalSection(&cs_);
            return true;                                           // 等价 futex 的 EAGAIN
        }
        const ULONGLONG generation = generation_;                  // 入队前记录代值
        const ULONGLONG deadline = timeout_ms == INFINITE ? 0 : ::GetTickCount64() + timeout_ms;
        BOOL ok = TRUE;
        while (generation_ == generation && addr->load(std::memory_order_relaxed) == expected) {
            DWORD left = INFINITE;
            if (timeout_ms != INFINITE) {
                const ULONGLONG now = ::GetTickCount64();
                if (now >= deadline) { ok = FALSE; break; }        // 预算耗尽
                left = static_cast<DWORD>(deadline - now);         // 每次重算：虚假唤醒吃预算
            }
            // 原子「释放 CS → 睡 → 重新持有」由 API 保证；FALSE 只表示没等到代值变化
            if (!::SleepConditionVariableCS(&cv_, &cs_, left)) { ok = FALSE; break; }
        }
        ::LeaveCriticalSection(&cs_);
        return ok != FALSE;
    }

    // 共享等待域**只能广播**：单 CV 不区分地址，单播会唤醒错的等待者 → 丢唤醒。
    void Wake(int count) {
        (void)count;                                               // n 在这里没有意义，见下表
        ::EnterCriticalSection(&cs_);
        ++generation_;                                             // 代值自增 = 「有人该醒了」
        ::WakeAllConditionVariable(&cv_);
        ::LeaveCriticalSection(&cs_);
    }
private:
    CRITICAL_SECTION cs_{};
    CONDITION_VARIABLE cv_ = CONDITION_VARIABLE_INIT;
    ULONGLONG generation_ = 0;
};
```

**代价（必须写进实现注释，不许省略）**：

1. **内核进出更多**：无竞争时 `EnterCriticalSection` 只是两条 interlocked（用户态），但**一旦有竞争就进内核**；
   `SleepConditionVariableCS` 本身必然一次内核等待。所以最坏情况比 `WaitOnAddress` **多 2 次内核进出**
   （一次 CS 争用 + 一次 CV 入睡），快路径也从「0 系统调用」退化为「2 条 interlocked」。
2. **唤醒粒度是整个 CV，不是按地址**：对 `addr1` 的 `Wake` 会惊起同一等待域里等 `addr2` 的线程 → **惊群**。
   因此 `Wake(addr, n)` 的 `n` 在共享等待域下**无意义**，只能 `WakeAllConditionVariable`；
   调用方**必须**在循环里重检谓词，把「白醒」当正常路径而不是异常。
3. **丢唤醒风险**：若强行用 `WakeConditionVariable`（单播），被唤醒的可能是无关地址的等待者，
   真正的目标仍睡着 → **丢唤醒**。只有在「一个等待地址独占一个 `CvFutex` 实例」时才允许单播。
4. **没有唤醒数**：`FUTEX_WAKE` 返回实际唤醒数，`WakeAllConditionVariable` 无返回值 →
   `futex_mutex.hpp:117-161` 依赖「唤醒数」的链路不能直接迁移（§1.8 已标「待单独重写」）。
5. **不能跨进程**：CV 是进程内对象；非 `PRIVATE` 的跨进程 futex 无对应。

| 维度 | `WaitOnAddress`（Win8+） | `CvFutex`（Win7 降级） |
|---|---|---|
| 值比较位置 | 内核原子比较（值守卫） | 临界区内用户态比较 |
| 快路径 | **0 系统调用** | 2 条 interlocked（无竞争不进内核） |
| 阻塞成本 | 1 次内核等待 | `SleepConditionVariableCS` + CS 争用，**最坏多 2 次内核进出** |
| 唤醒粒度 | **按 8 字节地址** | **整个 CV**（惊群） |
| 精确唤醒 n 个 | `WakeByAddressSingle` | 做不到；只能全唤醒 + 调用方重检 |
| 额外内存 | 0（内核哈希表） | CS ≈ 40 B + CV 8 B + 代值 8 B / 等待域 |
| 超时 | DWORD 毫秒 | DWORD 毫秒（相同） |
| 生命周期 | 无对象 | 有对象：CS 不可复制/移动，销毁前必须无人等待 |
| 公平性 | 无保证 | 无保证 |

**实测（2026-11-09，MinGW 8.1 + Win10，`-O2`）**：

| 场景 | 结果 |
|---|---|
| 值改动 + `Wake(1)` | 等待者 **53 ms** 内返回 `true`（含人为 50 ms 延迟） |
| 纯超时 100 ms、不 `Wake` | 返回 `false`，实测 **107 ms**（+7 ms = 定时器粒度） |
| 两个等待者等不同地址，只 `Wake(1)` 一次 | **两个都被唤醒**（`woken=2`）→ 惊群是实测事实，不是理论担忧 |

**互操作（本项目怎么接）**：

- `futex.hpp:301-304` 的降级分支：`FutexSpinWait(...)` → `CvFutex::Wait(...)`，实例放在
  `ParkingCondition` / `Channel` 成员里（**不要**用全局单例，否则所有 Channel 互相惊群）；
- **仍在用 `FutexSpinWait` 的场景**：等待窗口大概率 < 1 ms 的热路径（自旋命中率高）——轮询比
  「进 CS + 睡 CV」更快；长等待（无界 / 数十 ms 以上）一律走 CV 版；
- 两条降级路径都必须保留「`addr` 值守卫 + 循环重检」，这是 §1.3 三条铁律的第一条，与用哪个 API 无关。

### 1.7 验证：必须有一个「能抓死锁」的测试

单靠单元测试断言「返回值正确」抓不到死锁，必须构造**会让错误实现挂死**的用例：

```
单 OS 线程 + 2 个 Fiber：
  Fiber A 在 Channel 上阻塞（走 futex 等待）
  Fiber B 发送消息唤醒 A
  断言：A 在 100ms 内恢复（超时 = 失败）
```

**为什么能抓死锁**：若用 `std::mutex` 实现，A 持有 mutex 后 park，B 抢同一 mutex
会**阻塞整条 OS 线程** → A 永远无法被调度 → 测试超时。这是唯一能区分「真 futex」与
「mutex 假装」的用例形态。

### 1.7.1 死锁门禁的实测数据（2026-11-09，Linux 6.x / 12 核）

| 断言 | 实测 |
|---|---|
| 无丢唤醒（2000 轮） | 197 ms 完成，0 丢失 |
| 惊群：w2 等满 150 ms | 未被误唤醒（per-address 单播生效） |
| 单线程双 Fiber | done=1、value=42（A 被 B 唤醒后正确恢复） |
| 总耗时 | 0.4 s < 1 s 门禁 |
| **旧实现对照** | 复刻 `std::mutex + condition_variable` 版本**第 4 轮即永久挂起**（丢唤醒） |

→ 门禁确实能抓到旧实现的 bug，不是「跑通就算过」的空测试。

### 1.8 现状（本项目，2026-11-09 更新）

| 位置 | 当前实现 | 判定 |
|---|---|---|
| `include/go2cpp/platform/futex.hpp`（新增） | `WaitOnAddress`/`WakeByAddress*`，**动态解析**（`GetProcAddress(KernelBase!...)`，因 MinGW 静态链接可编译但运行时报 `STATUS_ENTRYPOINT_NOT_FOUND`） | ✅ 已完成（`6ed6de3`） |
| `src/concurrency/channel.cpp:194-290` | 已换 `WaitOnAddress`（原 `std::mutex` 分支已删） | ✅ 已完成 |
| `src/concurrency/sync.cpp:697-762` | 已换（`WakeNativeLocked` 守卫扩为 `linux\|\|_WIN32` 共用同一代码体，Linux 逐字未变） | ✅ 已完成 |
| `src/concurrency/parking_condition.cpp:606-703` | 已换 | ✅ 已完成 |
| `include/go2cpp/concurrency/core/futex_mutex.hpp:117-161` | **仍是 `std::mutex` 回退**——它的唤醒链依赖 `FUTEX_WAKE` 的**返回值**（唤醒数），`WaitOnAddress` 无此返回值，不能直接替换 | ⏳ **待单独重写** |

**验收数据**：Linux `ctest -R 'channel|sync|scheduler|primitives|park|wake'` **21/21**；
死锁门禁见 §1.7.1（旧实现第 4 轮挂起，新实现 2000 轮无损）；
Windows 真机原语级 probe `failures=0`（fast-path 0 ms、timeout 29 ms、granularity 29/149 ms）。

---

## 2. mutex / condvar / semaphore / RWLock

### 2.1 语义差异总表

| 原语 | pthread（Linux） | Win32 | 差异 | 判定 |
|---|---|---|---|---|
| **mutex** | `pthread_mutex_t`，默认**非递归** | `SRWLOCK`（**非递归**）/ `CRITICAL_SECTION`（**天然可递归**、有 owner） | 递归性不同；`CRITICAL_SECTION` 有所有权 | **等价**（本项目要非递归 → 用 `SRWLOCK`） |
| **condvar** | `pthread_cond_t`，超时是**绝对** `CLOCK_REALTIME` | `CONDITION_VARIABLE` + `SleepConditionVariableSRW`，超时是**相对**毫秒 | 超时基准不同；原子释放/重获**两边都有** | **近似等价**（相对↔绝对要换算；虚假唤醒两边都不保证不出现） |
| **semaphore** | `sem_t`（可跨进程、无计数上限） | `CreateSemaphore`(内核对象、计数上限 32K) / `WaitOnAddress` 用户态版 | 内核对象重量级、有上限 | **等价**（进程内用 WaitOnAddress 版；跨进程用 `CreateSemaphore`） |
| **RWLock** | `pthread_rwlock_t` | `SRWLOCK`（`AcquireSRWLockShared/Exclusive`） | 语义接近；Windows **无写优先**保证 | **近似等价**（须接受写饥饿差异） |
| **TLS** | `pthread_key_t` + 析构函数 | `TlsAlloc`/`TlsSetValue`（**无析构回调**） | Windows 不自动调析构 | **近似等价**（需自行用 `FlsAlloc` 才有回调） |
| **thread id** | `pthread_t`（不透明） | `GetCurrentThreadId()`（**同线程所有 Fiber 相同**） | 在 Fiber 模型下不可用于判 owner | **不可用于 owner 判定**（见 §1.4 #4） |

### 2.2 关键判据与实现配方

| 场景 | 能否用 OS 原语 |
|---|---|
| Fiber 层需要「等待条件」 | **不能**——必须走 Fiber 的 park/wake（用户态） |
| Fiber 层需要「互斥」 | **不能**——同线程两 Fiber 会因 thread id 相同而静默失效 |
| M 层内部（调度器自身）需要锁 | **可以**（用 `SRWLOCK`，非递归、最快） |
| 跨进程同步 | **可以**（`CreateSemaphore`/`CreateMutex` + 命名对象） |

#### 2.2.1 mutex —— `SRWLOCK`（非递归）

```cpp
struct SrwMutex {
    SRWLOCK lock = SRWLOCK_INIT;                        // 进程内、不可命名
    void Lock()    noexcept { ::AcquireSRWLockExclusive(&lock); }
    void Unlock()  noexcept { ::ReleaseSRWLockExclusive(&lock); }
};
```

**语义差异**：① **非递归但不检测重入**——同线程重复 `Acquire` 会**自死锁**（pthread 默认属性也只是「未定义/可能死锁」，两边都不能依赖报错）；② **不可命名、不可跨进程**（pthread 可 `pthread_mutexattr_setpshared`）；③ **无超时接口**（`pthread_mutex_timedlock` 无对应，要超时只能按 §1.5 自建）。

**何时不能用**：Fiber 层（§1.4 #4：同线程两个 Fiber 的 `GetCurrentThreadId()` 相同 → 第二次加锁被当成重入放行 → **静默互斥失效**）。**递归的唯一出口**是 `CRITICAL_SECTION`（`InitializeCriticalSection`/`EnterCriticalSection`/`LeaveCriticalSection`/`DeleteCriticalSection`），它天然可递归、有 owner——**正因如此绝对禁止给 Fiber 用**，且 `Delete` 前必须无人持有。

#### 2.2.2 condvar —— `CONDITION_VARIABLE` + `SleepConditionVariableSRW`

```cpp
// 仅 M 层：绝对 deadline → 相对毫秒；返回 true 只表示「被唤醒」，不代表谓词成立
bool CondWaitUntil(CONDITION_VARIABLE* cv, SRWLOCK* lock,
                   std::chrono::steady_clock::time_point deadline) noexcept {
    const auto left = deadline - std::chrono::steady_clock::now();          // step1: 绝对→相对
    if (left <= std::chrono::nanoseconds::zero()) return false;             // 等价 ETIMEDOUT
    const auto ms = (left.count() + 999'999) / 1'000'000;                   // 向上取整（1ns≠0ms）
    const DWORD dw = static_cast<DWORD>(std::min<std::int64_t>(ms, 0xFFFFFFFELL));  // 不能传 INFINITE
    // step2: 原子「释放 SRW → 睡 → 返回前重新持有」由 API 保证（与 pthread 一致）
    return ::SleepConditionVariableSRW(cv, lock, dw, 0) != FALSE;           // FALSE + ERROR_TIMEOUT = 超时
}
```

**语义差异**：① **超时基准**——pthread 绝对 `CLOCK_REALTIME`（可 `pthread_condattr_setclock(CLOCK_MONOTONIC)`），Windows **只有相对毫秒**、无 clock 选择 → 每次重算 `deadline - now`；② 精度 ms 量级（受 `timeBeginPeriod` 影响）；③ 无销毁函数；④ **虚假唤醒两边都可能**，`while` 谓词循环是调用方义务（§1.3 铁律 1）。

**何时不能用**：Fiber 层（§1.4 #2 无条件睡、缺值守卫；#3 跨线程 park 把锁重持到 B 线程，owner 语义崩坏）。**不能**拿它当 futex 替代品。

#### 2.2.3 semaphore —— 用户态 `WaitOnAddress` 版 vs 内核 `CreateSemaphore`

两条路线：**A（进程内，推荐）** `InterlockedIncrement` + `WakeByAddressSingle` + `WaitOnAddress`——无内核对象、fast path 0 系统调用、上限是 `LONG`（需防溢出）；**B（命名/跨进程）** `CreateSemaphore` / `WaitForSingleObject` / `ReleaseSemaphore`——每次 wait 一次内核切换、上限 **32767**（超限 `ERROR_TOO_MANY_POSTS`）、可命名。

```cpp
// 路线 A：SDL2 SDL_syssem.c:130-202 同构；无内核对象，fast path 0 系统调用
// 成员：volatile LONG m_count;（构造时 = 信号量初值）
void Post() noexcept { ::InterlockedIncrement(&m_count); ::WakeByAddressSingle(&m_count); }
bool Wait(DWORD timeout_ms) noexcept {                    // INFINITE = 不限
    const ULONGLONG deadline = ::GetTickCount64() + (timeout_ms == INFINITE ? 0 : timeout_ms);
    for (;;) {
        LONG count = m_count;                              // 期望值 = 进入等待前读到的值
        while (count == 0) {
            DWORD left = INFINITE;
            if (timeout_ms != INFINITE) {
                const ULONGLONG now = ::GetTickCount64();
                if (now >= deadline) return false;
                left = static_cast<DWORD>(deadline - now);   // 每次重算：虚假唤醒吃预算
            }
            (void)::WaitOnAddress(&m_count, &count, sizeof(count), left);
            count = m_count;                               // 被唤醒 ≠ 有令牌
        }
        if (::InterlockedCompareExchange(&m_count, count - 1, count) == count) return true;
    }
}
```

**语义差异**：① `sem_t` 上限 `SEM_VALUE_MAX`（Linux 2^31−1），`CreateSemaphore` 只有 32767；② `sem_open` 命名 ↔ `CreateSemaphore` 命名对象（还有 `Global\` 会话隔离）；③ `sem_getvalue` 与 `m_count` 都只能当**瞬时 hint**；④ `WakeByAddressSingle` **不保证 FIFO**，可能惊群/饿死。
**何时不能用**：Fiber 层（阻塞整条 OS 线程）；需要「一次唤醒 N 个且严格公平」的调度语义。

#### 2.2.4 RWLock —— 同一把 `SRWLOCK` 的 shared/exclusive

```cpp
// 读多写少；shared 可按次数重入，exclusive 不可重入
struct SrwRwLock {
    SRWLOCK lock = SRWLOCK_INIT;
    void LockShared()     noexcept { ::AcquireSRWLockShared(&lock); }
    void UnlockShared()   noexcept { ::ReleaseSRWLockShared(&lock); }
    void LockExclusive()  noexcept { ::AcquireSRWLockExclusive(&lock); }
    void UnlockExclusive() noexcept { ::ReleaseSRWLockExclusive(&lock); }
};
```

**语义差异**：① **无写优先、无公平性**——SRW 不保证 FIFO/写优先；`pthread_rwlock_t` 在 glibc 默认 `PTHREAD_RWLOCK_PREFER_READER_NP` 同样**写饥饿**，两边都不能把「写者最终能进」当保证（要保证必须自己加「写者票据 + 到票后禁止新读者」闸门）；② **exclusive 不可递归**；③ 无 `pthread_rwlock_timedrdlock/timedwrlock` 对应；④ 无销毁函数。
**何时不能用**：Fiber 层；写路径延迟有 SLA 的场景——裸 SRW 的写饥饿会让写 p99 无界。

#### 2.2.5 TLS —— `TlsAlloc`（无回调）vs `FlsAlloc`（有回调）

| 项 | `TlsAlloc` 系 | `FlsAlloc` 系 |
|---|---|---|
| API | `TlsAlloc`/`TlsSetValue`/`TlsGetValue`/`TlsFree` | `FlsAlloc`/`FlsSetValue`/`FlsGetValue`/`FlsFree` |
| 析构回调 | **无**：`TlsFree` 只还索引，各线程已存值**不清理 → 泄漏** | **有**：`PFLS_CALLBACK_FUNCTION`，线程退出 / `FlsFree` / `DeleteFiber` 时调用 |

```cpp
// 仅 M 层：要「线程退出自动 delete」就只能用 FLS（TlsAlloc 无回调，TlsFree 不清理）
void NTAPI FlsDestroy(void* v) noexcept { delete static_cast<MyCtx*>(v); }
struct ThreadCtxSlot {
    DWORD index = ::FlsAlloc(&FlsDestroy);                    // 失败 = FLS_OUT_OF_INDEXES
    ~ThreadCtxSlot() noexcept { if (index != FLS_OUT_OF_INDEXES) (void)::FlsFree(index); }
    MyCtx* Get() const noexcept { return static_cast<MyCtx*>(::FlsGetValue(index)); }
    bool Set(MyCtx* v) noexcept { return ::FlsSetValue(index, v) != FALSE; }
};
```

**语义差异**：① `pthread_key` 的 destructor 是**必选语义**，Windows 要「有析构」必须选 FLS；② **FLS 的「fiber」维度对本项目是空的**——它随 Windows `SwitchToFiber`/`DeleteFiber` 切换，而本项目 Fiber 用户态自研、从不调用 `SwitchToFiber` → 实际等价 per-OS-thread；③ 同线程所有 Fiber 共享同一份值 → **不能做 per-Fiber 存储**（须用 `Fiber::id()` 索引的 map 或调度器切换时手动 swap）；④ 索引稀缺（TLS 保证 ≥64、实际约 1088，FLS 约 128），**不要按 Fiber 数量分配**。
**何时不能用**：需要 per-Fiber 状态，或「Fiber 销毁时自动释放」的资源（用户态 Fiber 没有 Windows 的 fiber 析构钩子）。**共用判据**：API 语义里只要出现「当前线程」（owner / destructor / 回调线程 / `GetCurrentThreadId`），就不能跨越 Fiber 边界。

---

## 3. 线程与 CPU 亲和

| 项 | Linux | Windows | 差异 | 判定 |
|---|---|---|---|---|
| 绑核 | `pthread_setaffinity_np` + `cpu_set_t`（任意核） | `SetThreadAffinityMask`（≤64 核）/ `SetThreadGroupAffinity`（>64 核需分组） | 掩码宽度 64 位；超过 64 逻辑核必须用 processor group | **近似等价**（本项目文档标「可选」，Windows 不做绑核也可接受，但必须显式记录） |
| 线程优先级 | `pthread_setschedparam`（绝对 `sched_priority`） | `SetThreadPriority`（相对进程优先级类的偏移） | 绝对 vs 相对，不可精确映射 | **近似等价**（不做，且文档标注） |
| 栈大小 | `pthread_attr_setstacksize`（已提交/映射） | `CreateThread` 的 `STACK_SIZE_PARAM_IS_A_RESERVATION`（**保留**大小） | 同参数语义不同 | **近似等价**（须显式说明是「保留」不是「提交」） |

---

## 4. 反模式清单（出现即不合格）

| # | 反模式 | 为什么错 | 正确做法 |
|---|---|---|---|
| 1 | 用 `std::mutex`/`SRWLOCK` 替 futex | 有所有权、阻塞整线程、同线程 Fiber 静默失效 | `WaitOnAddress` + 值守卫循环（§1.5） |
| 2 | 用 `GetCurrentThreadId()` 判 Fiber 的 owner | 同线程所有 Fiber 的 id 相同 → 静默互斥失效 | 用 Fiber id 或用户态 owner 字段 |
| 3 | `WaitOnAddress` 只判 `== FALSE` 当超时 | 快速路径也返回 TRUE，误判 | 结合 `GetLastError()` + 值是否变化 |
| 4 | 超时只算一次 | 虚假唤醒消耗预算 → 实际等待远超预期 | 每次循环重算 `deadline - now` |
| 5 | `expected` 传常量 | 丢失唤醒 | 传「等待前读到的值」 |
| 6 | 用 `CRITICAL_SECTION` 当非递归锁 | 它**天然可递归**，重复加锁不报错 → 隐藏逻辑错误 | 用 `SRWLOCK`（非递归） |

---

## 5. 参考项目索引（源码级）

| 项目 | 文件:函数 | 内容 |
|---|---|---|
| **SDL2** | `src/thread/windows/SDL_syssem.c:130-202` `SDL_SemWait_atom` | **futex 的 Windows 等价实现**（`WaitOnAddress` + `InterlockedCompareExchange` + 三条铁律） |
| SDL2 | `src/thread/windows/SDL_syscond_cv.c:150-174` | condvar 的原子释放/重获；相对超时 |
| SDL2 | `src/thread/windows/SDL_sysmutex.c:83-85,124` | 用 `GetCurrentThreadId()` 判 owner（Fiber 模型下的反证） |
| SDL2 | `src/thread/windows/SDL_sysmutex_c.h:64-70` | 「SRW Locks are not recursive, that has to be handled by SDL」 |
| libuv | `src/win/thread.c:uv_mutex_init` | `CRITICAL_SECTION` 天然可递归 vs pthread 非递归 |
| SQLite | `src/os_win.c:2751-2762` | `LockFileEx` 的 **mandatory** 锁语义 |

---

## 6. 本章状态

| 节 | 状态 |
|---|---|
| §0 分层 | ✅ 完整 |
| §1 futex | ✅ **完整**（语义/等价/铁律/6 条不可替代理由/实现伪代码/验证方法/现状） |
| §1.6.1 Win7 降级 | ✅ **已补**（`CvFutex`：CS + CV + 代值，完整 `Wait`/`Wake`；惊群与丢唤醒的代价、与 `WaitOnAddress` 的 9 维差异表、接入 `futex.hpp:301-304` 的改法） |
| §2 mutex 等 | ✅ **已补**（§2.2 实现配方，2.2.1–2.2.5：mutex/condvar/semaphore/RWLock/TLS） |
| §3 亲和 | 🟡 差异表已给 |
| §4 反模式 | ✅ 6 条 |
| §5 索引 | ✅ |
