/**
 * @file futex.hpp
 * @brief Windows 上的 futex 等价原语：`WaitOnAddress` / `WakeByAddress*`。
 *
 * ## 为什么存在
 *
 * Linux 的 `FUTEX_WAIT_PRIVATE` / `FUTEX_WAKE_PRIVATE` 在本项目里是
 * 「按地址等待 / 按地址唤醒」的唯一原语：Channel 的 per-node 代际字、
 * `sync::Mutex` 的等待者节点、`ParkingCondition` 的节点字与广播字都用它。
 * 它不记录 owner、不持锁等待，因此 native 路径进内核时不会把「等待以外的
 * 状态」一起锁死。
 *
 * Windows 没有 futex。此前的回退是「进程级 `std::mutex` + `condition_variable`」，
 * 它与 futex **不等价**，且缺陷是致命的：
 *
 * 1. **所有权语义**：`std::mutex` 有 owner。一个 Fiber 持锁后 park 让出执行权，
 *    同一条 OS 线程上的另一个 Fiber 抢同一把锁会把整条线程阻塞，持锁者再也
 *    无法恢复——死锁。futex 没有所有权，只有「地址 + 期望值」。
 * 2. **广播语义**：所有等待字共用一对 mutex+cv，`notify_all` 会唤醒**所有**
 *    等待者（含无关地址），每次唤醒 O(等待者数)；futex 是 per-address 单播。
 * 3. **丢唤醒窗口**：`notify` 不需要持锁即可调用，可落在「等待者检查完 word」
 *    与「cv.wait 真正入队」之间；无超时的等待从此永久挂起。
 *
 * `WaitOnAddress` 与 futex 同构：
 * - **原子比较 + 入队**：`*Address != *CompareAddress` 时不入睡，立即返回
 *   FALSE（`ERROR_NOT_FOUND`），对应 `FUTEX_WAIT` 的 `EAGAIN` 快速路径；
 * - **按地址唤醒**：`WakeByAddressSingle` ↔ `FUTEX_WAKE(1)`；
 *   `WakeByAddressAll` ↔ `FUTEX_WAKE(INT_MAX)`；
 * - **不丢唤醒**：内核把「有人唤醒过」记在地址对应的 key 上，比较与入队
 *   之间到达的唤醒由内核记账兜底（与 futex 的「比较值兜底」等价）；
 * - **超时**：相对毫秒；`INFINITE` 表示不超时（对应 futex 的 `timeout=nullptr`）。
 *
 * ## 语义对齐表（调用方必须逐条知道）
 *
 * | 语义点 | Linux futex | 本头（Windows） |
 * |---|---|---|
 * | 快速路径（值已变） | `-1` + `errno=EAGAIN`，不进内核 | `kValueChanged`，**用户态比较**后立即返回（不进内核） |
 * | 被唤醒 | `0` | `kWoken` |
 * | 超时 | `-1` + `errno=ETIMEDOUT` | `kTimedOut`（`ERROR_TIMEOUT`） |
 * | 信号中断 | `-1` + `errno=EINTR` | **不存在**：Windows 没有可打断等待的系统信号；不会被 EINTR 打断，调用方不需要 EINTR 分支 |
 * | 唤醒数 | `FUTEX_WAKE` 返回实际唤醒数 | **没有返回值**（`WakeByAddress*` 是 VOID）；**不得依赖这个数字** |
 * | requeue | `FUTEX_REQUEUE` / `FUTEX_CMP_REQUEUE` | **无等价物**；本项目全仓无 requeue 语义（已 grep 确认） |
 * | 超时精度 | 纳秒（相对 `timespec`） | 毫秒，受系统定时器分辨率影响（默认 ~15.6ms）；见下文「定时器精度」 |
 *
 * **最容易写错的两条**：
 * 1. `WaitOnAddress` 返回 FALSE 时，「比较失败」与「超时」**返回值相同**，
 *    必须读 `GetLastError()` 区分（`ERROR_NOT_FOUND` vs `ERROR_TIMEOUT`）。
 *    futex 用 `errno` 区分是同一个道理；只判返回值会把「值已变」误当成
 *    「超时」（或反之），导致调用方多睡或少睡一轮。
 * 2. **返回值本身不可靠**：MSDN 说「比较失败返回 FALSE + `ERROR_NOT_FOUND`」，
 *    但本机实测（MinGW-w64 8.1 + Windows 10）比较失败时返回的是 **TRUE 且
 *    `GetLastError() == 0`**。因此本头在调用内核**之前先做一次用户态比较**
 *    （`FutexWaitWord` 的 step4），不把「值已变」的判定外包给 API 约定。
 *
 * ## 链接方式：动态解析，不静态导入
 *
 * 本头用 `GetProcAddress` 从 `KernelBase.dll`（Win8+；不存在时回退
 * `kernel32.dll`）取函数指针，不产生任何 import 引用，因此：
 * - **不需要**在 CMake 里加 `synchronization` 库（本任务的授权只覆盖源码，
 *   不能改 CMakeLists）；
 * - **不需要** `_WIN32_WINNT >= 0x0602`：MSVC 默认可能是 `0x0601`，此时
 *   `<synchapi.h>` 里的 `WaitOnAddress` 声明会被条件编译掉，静态调用直接
 *   编译失败；动态解析在语义上等价，只是把解析从加载期推到首次调用；
 * - 在 Windows 7 等没有该 API 的系统上 `FutexAvailable() == false`，调用方
 *   走各自的降级路径（**不允许退回 `std::mutex`**，见下）。
 *
 * 解析只发生一次（函数内 static，C++11 magic static，线程安全），之后是
 * 一次指针间接调用；相对一次内核等待可忽略。若将来愿意把最低系统要求
 * 抬到 Windows 8 并加链接库，可把本头换成静态调用，调用方 API 不变。
 *
 * ## 降级（Windows 7 / 极老 SDK）
 *
 * `FutexAvailable() == false` 时本头走 `FutexSpinWait()`：有界退避轮询
 * （前 64 次 `YieldProcessor` → `Sleep(0)` 让出时间片 → 连续 256 次无进展后
 * `Sleep(1)`）。它**没有内核等待队列**：唤醒延迟最多 1ms，等待期间持续占用
 * CPU。只保证「不会永久挂起」，不保证性能——这是**降级**而非替代，生命周期
 * 内可用「静态链接 + 抬 `_WIN32_WINNT`」替换掉。
 *
 * ## 定时器精度
 *
 * `WaitOnAddress` 的毫秒超时受系统定时器分辨率影响（默认 15.6ms）。首次
 * 解析成功时调用一次 `timeBeginPeriod(1)`（winmm，同为动态解析；失败忽略），
 * 把**进程**定时器分辨率提到 1ms——与 `docs/plans/cross-platform-plan.md`
 * 的要求一致。这是进程级设置，本头**不**调用 `timeEndPeriod`：与 Go runtime /
 * JVM 的做法一致，避免库生命周期内反复升降造成抖动。
 *
 * ## 用法
 *
 * ```cpp
 * #if defined(_WIN32)
 * #include "go2cpp/platform/futex.hpp"
 * #endif
 * ...
 * auto outcome = go2cpp::platform::FutexWaitWord(&seq, expected, deadline);
 * ```
 * 本头只在 `_WIN32` 下定义任何东西；Linux 侧继续用各 TU 内联的裸 `syscall`
 * （为了保住零开销快路径，**不在本头转发**）。
 */
#pragma once

#if defined(_WIN32)

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <optional>

// `<synchapi.h>` 只在 SDK 提供时包含：本头不依赖它的声明（全部走
// GetProcAddress），包含它只为让「静态可用」的构建能在编译期看到同一批
// 符号，便于将来切换成静态调用时立刻暴露差异。老 SDK 没有该头也不影响。
#if defined(__has_include)
#if __has_include(<synchapi.h>)
#include <synchapi.h>
#endif
#endif

namespace go2cpp::platform {

/** @brief `FutexWaitWord` 的结局；逐项对应 Linux futex 的返回码。 */
enum class FutexWaitOutcome : std::uint8_t {
  kWoken = 0,           ///< 被 `FutexWakeOne`/`FutexWakeAll` 唤醒（futex 返回 0）。
  kValueChanged = 1,    ///< 比较失败，值已不是 expected（futex `-1/EAGAIN`）。
  kTimedOut = 2,        ///< 超时（futex `-1/ETIMEDOUT`）。
  kUnavailable = 3,     ///< 本平台没有 WaitOnAddress；调用方应改用轮询语义。
  kInvalidArgument = 4  ///< 其它 Win32 错误（futex `-1/EINVAL`）；调用方保守返回。
};

namespace detail {

/// `WaitOnAddress` 的函数指针类型：**必须保留 `WINAPI`**（32 位下是
/// `__stdcall`，去掉会在调用时破坏栈；64 位下调用约定统一也不能省，保持签名一致）。
using WaitOnAddressFn = BOOL(WINAPI*)(volatile VOID*, PVOID, SIZE_T, DWORD);
using WakeByAddressFn = VOID(WINAPI*)(PVOID);
using TimeBeginPeriodFn = UINT(WINAPI*)(UINT);

/// @brief 从模块取函数指针。
/// @details `GetProcAddress` 返回 `FARPROC`（`long long (*)()`），直接
///          `reinterpret_cast` 到目标签名会触发 `-Wcast-function-type`
///          （GCC 8+ / `-Wextra`）。C++ 标准保证函数指针宽度与 `FARPROC`
///          相同，用 `memcpy` 做类型双关是零警告且无 UB 的写法。
/// @param module [in] 已加载模块句柄；不可为 nullptr。
/// @param name [in] 导出名（ASCII，NUL 结尾）；不可为 nullptr。
/// @return 找到时返回可调用指针；找不到返回 nullptr。
template <typename Function>
inline Function LoadProcedure(HMODULE module, const char* name) noexcept {
  static_assert(sizeof(Function) == sizeof(FARPROC),
                "函数指针宽度必须与 FARPROC 相同");
  Function function = nullptr;
  const FARPROC raw = ::GetProcAddress(module, name);
  std::memcpy(&function, &raw, sizeof(function));
  return function;
}

/// @brief 进程内唯一的 API 表（首次调用时解析一次）。
struct WinFutexApi {
  WaitOnAddressFn wait_on_address{nullptr};
  WakeByAddressFn wake_by_address_single{nullptr};
  WakeByAddressFn wake_by_address_all{nullptr};
  bool timer_resolution_raised{false};
};

/**
 * @brief 惰性解析 WaitOnAddress 系列，并顺带提升定时器分辨率。
 * @return 进程内唯一、只读的 API 表；`wait_on_address == nullptr` 表示不可用。
 *
 * ## 定位
 * 全流程唯一的「平台能力探测点」：所有等待/唤醒都从这里读函数指针。
 * 解析失败时**不是错误**，而是让调用方走降级；绝不能在这里回退到
 * `std::mutex`（那会把「不阻塞持有者」的语义彻底破坏）。
 *
 * ## 步骤
 * step1. 取 `KernelBase.dll`（Win8+ 的实际实现所在）；没有则退回 `kernel32.dll`。
 * step2. 解析三个入口；任意一个缺失都整体视为不可用（避免「能等不能醒」）。
 * step3. 解析 `winmm!timeBeginPeriod` 并把进程定时器分辨率提到 1ms；失败忽略。
 *
 * ## 并发/失败语义
 * - 线程安全：C++11 magic static 保证只初始化一次，其它线程阻塞到初始化完成；
 * - 不长持有任何资源：`LoadLibraryW(winmm)` 的引用计数**故意不释放**
 *   （进程级设置，与 Go runtime 一致），不构成临时对象泄漏；
 * - noexcept：内部不抛异常；lambda 只有 POD 赋值与 Win32 调用。
 */
inline WinFutexApi& WinFutexApiRef() noexcept {
  static WinFutexApi api = []() noexcept -> WinFutexApi {
    WinFutexApi result;
    // step1: 优先 KernelBase（Win8+ 上 WaitOnAddress 的真正实现），
    //        Win7 没有该模块时退回 kernel32（那里也没有这些导出，自然降级）。
    HMODULE module = ::GetModuleHandleW(L"KernelBase.dll");
    if (module == nullptr) {
      module = ::GetModuleHandleW(L"kernel32.dll");
    }
    if (module == nullptr) {
      return result;
    }
    // step2: 三个入口必须同时存在，否则整体不可用。
    result.wait_on_address =
        LoadProcedure<WaitOnAddressFn>(module, "WaitOnAddress");
    result.wake_by_address_single =
        LoadProcedure<WakeByAddressFn>(module, "WakeByAddressSingle");
    result.wake_by_address_all =
        LoadProcedure<WakeByAddressFn>(module, "WakeByAddressAll");
    if (result.wait_on_address == nullptr ||
        result.wake_by_address_single == nullptr ||
        result.wake_by_address_all == nullptr) {
      return WinFutexApi{};
    }
    // step3: 提升定时器分辨率（见文件头「定时器精度」）。动态解析 winmm
    //        避免链接依赖；失败只是精度退化到 15.6ms，不影响正确性。
    if (HMODULE winmm = ::LoadLibraryW(L"winmm.dll"); winmm != nullptr) {
      const auto time_begin_period =
          LoadProcedure<TimeBeginPeriodFn>(winmm, "timeBeginPeriod");
      if (time_begin_period != nullptr) {
        (void)time_begin_period(1);
        result.timer_resolution_raised = true;
      }
    }
    return result;
  }();
  return api;
}

/// @brief 降级等待：有界退避轮询（声明在前，`FutexWaitWord` 会调用它）。
inline FutexWaitOutcome FutexSpinWait(
    std::atomic<std::uint32_t>* word,
    std::uint32_t expected,
    const std::optional<std::chrono::steady_clock::time_point>& deadline) noexcept;

}  // namespace detail

/// @brief 本机是否真的能按地址等待（Windows 8+）。false 时等待走有界退避。
inline bool FutexAvailable() noexcept {
  return detail::WinFutexApiRef().wait_on_address != nullptr;
}

/**
 * @brief 在 `*word == expected` 时等待，直到被唤醒 / 值变化 / 超时。
 *
 * @param word [in] 等待字地址；必须 4 字节对齐且进程内稳定（项目里都是
 *        `WaitNode` 的成员，生命周期覆盖整次等待）。不可为 nullptr。
 * @param expected [in] 期望值；**原子比较**的右操作数。值不等时立即返回
 *        `kValueChanged` 而不入睡——这是 futex 的快速路径，热路径靠它避开内核。
 * @param deadline [in] 绝对超时点（steady_clock）；`nullopt` 表示无限等待
 *        （映射到 `INFINITE`）。已过期时直接返回 `kTimedOut`，与 Linux 分支
 *        「先判 deadline 再进内核」的顺序逐字一致。
 *
 * @return
 * - `kWoken`：被唤醒——调用方**必须**重检自己的谓词（可能是无关唤醒）；
 * - `kValueChanged`：值已变——调用方**必须**重读 word 后重试（不是错误）；
 * - `kTimedOut`：deadline 已到——调用方按业务语义处理，**不要**当成唤醒；
 * - `kInvalidArgument`：Win32 返回了预期外的错误（如未对齐）——调用方保守返回，
 *   不能继续空转。
 *
 * ## 定位
 * 等待侧唯一入口。写错会怎样：把「比较失败」当成超时会导致每轮多睡一次
 * （延迟放大到毫秒级）；把「超时」当成唤醒会导致调用方误以为收到数据。
 *
 * ## 步骤
 * step1. 有 deadline 时换算成毫秒；向上取整（取下整会提前超时），并夹紧到
 *        `INFINITE - 1` 以下——`0xFFFFFFFF` 是「无限」的哨兵值，不能当毫秒用。
 * step2. 已到期直接返回 `kTimedOut`（复刻 Linux 分支的判断顺序）。
 * step3. API 不可用 → 有界退避降级（`FutexSpinWait`）。
 * step4. 用户态比较一次：值已变 → `kValueChanged`（**不进内核**的快速路径）。
 *        这一步同时吸收「某些实现比较失败仍返回 TRUE」的平台差异。
 * step5. 内核原子比较 + 入睡；FALSE 时**读 GetLastError 区分**比较失败与超时。
 *
 * ## 并发/失败语义
 * - 调用约束：可在任意线程调用；**会在相等时阻塞当前线程**，因此 Fiber 上
 *   必须由调度器 park，不能直接调用本函数（项目里只有 `!managed` 的 native
 *   路径会走到这里）。
 * - 原子性：比较与入队由内核原子完成；比较之后的唤醒不会丢（内核 key 记账）。
 * - 不变量：返回 `kValueChanged` 时保证「比较那一刻」`*word != expected`。
 */
inline FutexWaitOutcome FutexWaitWord(
    std::atomic<std::uint32_t>* word,
    std::uint32_t expected,
    const std::optional<std::chrono::steady_clock::time_point>& deadline) noexcept {
  // step1: 毫秒超时（向上取整）。futex 用相对 timespec；这里用相对毫秒。
  DWORD timeout_ms = INFINITE;
  if (deadline.has_value()) {
    const auto now = std::chrono::steady_clock::now();
    // step2: 已过期：与 Linux 分支一致，在比较之前就报超时。
    if (*deadline <= now) {
      return FutexWaitOutcome::kTimedOut;
    }
    const auto remaining_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(*deadline - now)
            .count();
    std::uint64_t milliseconds =
        (static_cast<std::uint64_t>(remaining_ns) + 999999ULL) / 1000000ULL;
    if (milliseconds == 0) {
      milliseconds = 1;  // 不足 1ms 也要真的睡 1ms，不能传 0（0 = 只看一眼）
    }
    // 夹紧：0xFFFFFFFF 是 INFINITE，不能当毫秒数传（会变成无限等待）。
    timeout_ms = milliseconds >= 0xFFFFFFFEULL ? 0xFFFFFFFEUL
                                               : static_cast<DWORD>(milliseconds);
  }

  const detail::WinFutexApi& api = detail::WinFutexApiRef();
  // step3: 没有 WaitOnAddress（Win7 / 极老 SDK）：走有界退避，绝不退回 std::mutex。
  if (api.wait_on_address == nullptr) {
    return detail::FutexSpinWait(word, expected, deadline);
  }

  // step4: **先在用户态比较一次**，值已变就直接返回。两个原因：
  // 1. 这是 futex 的快速路径：值已变时**完全不进内核**（比依赖 API 的返回
  //    约定更彻底），Channel 热路径靠它把「交接已发生」的等待变成一次 load；
  // 2. **实测差异**（MinGW-w64 8.1 + Windows 10）：`WaitOnAddress` 在
  //    「比较失败」时返回的是 **TRUE 且 GetLastError() == 0**，与 MSDN
  //    文档（FALSE + `ERROR_NOT_FOUND`）不一致；只看返回值会把「值已变」
  //    误报成「被唤醒」。先自己比较一次即可消除这个平台差异带来的误判
  //    （剩余窗口是「比较之后、内核比较之前」值变，此时返回 kWoken 也安全：
  //    调用方必须重检谓词）。
  if (word->load(std::memory_order_acquire) != expected) {
    return FutexWaitOutcome::kValueChanged;
  }

  // step5: 比较与入队由内核原子完成；`compare` 是栈上的 by-value 副本，
  //        生命周期覆盖调用。
  std::uint32_t compare = expected;
  const BOOL woken = api.wait_on_address(
      reinterpret_cast<volatile VOID*>(word), static_cast<PVOID>(&compare),
      static_cast<SIZE_T>(sizeof(compare)), timeout_ms);
  if (woken != FALSE) {
    return FutexWaitOutcome::kWoken;
  }
  // 返回 FALSE 时**必须**看错误码：NOT_FOUND = 比较失败（EAGAIN），
  // TIMEOUT 才是超时。两者返回值相同，只判返回值会混淆。
  switch (::GetLastError()) {
    case ERROR_NOT_FOUND:
      return FutexWaitOutcome::kValueChanged;
    case ERROR_TIMEOUT:
      return FutexWaitOutcome::kTimedOut;
    default:
      return FutexWaitOutcome::kInvalidArgument;
  }
}

namespace detail {

/// @brief Windows 7 降级：有界退避轮询（没有内核等待队列）。
/// @details 前 64 次 `YieldProcessor` 覆盖「唤醒已在路上」的窄窗口；接着
///          256 次 `Sleep(0)` 让出时间片（独线程进程里会立刻返回，属于忙等，
///          但比立刻 `Sleep(1)` 的 15.6ms 延迟好）；此后 `Sleep(1)` 把 CPU
///          占用压到可接受范围。整体仍有界：deadline 到了就返回。
/// @note 这是**降级**：唤醒延迟最多 1ms、等待期间 CPU 仍有占用。生命期内可被
///       「静态链接 WaitOnAddress」替换；不允许用 `std::mutex` 替代——那会引入
///       所有权语义并破坏 Fiber 的让出语义。
inline FutexWaitOutcome FutexSpinWait(
    std::atomic<std::uint32_t>* word,
    std::uint32_t expected,
    const std::optional<std::chrono::steady_clock::time_point>& deadline) noexcept {
  int iterations = 0;
  for (;;) {
    if (word->load(std::memory_order_acquire) != expected) {
      return FutexWaitOutcome::kValueChanged;
    }
    if (deadline.has_value() &&
        std::chrono::steady_clock::now() >= *deadline) {
      return FutexWaitOutcome::kTimedOut;
    }
    if (iterations < 64) {
      YieldProcessor();
    } else if (iterations < 64 + 256) {
      ::Sleep(0);
    } else {
      ::Sleep(1);
    }
    ++iterations;
  }
}

}  // namespace detail

/**
 * @brief 唤醒一个在 `*word` 上等待的线程（对应 `FUTEX_WAKE_PRIVATE, 1`）。
 * @param word [in] 等待字地址；必须与等待侧完全一致。不可为 nullptr。
 *
 * @note **没有返回值**：`FUTEX_WAKE` 返回实际唤醒数，Windows 没有对应信息。
 *       项目里没有任何调用点依赖这个数字（已 grep 确认），因此这里返回 void
 *       而不是伪造一个「1」——伪造会让将来的调用方误以为能判断「有没有人醒着」。
 * @note 唤醒与等待存在竞态：唤醒可能先于等待者入队。futex 与 WaitOnAddress
 *       都靠「比较值 / 内核 key 记账」兜底，调用方仍必须用谓词重检。
 */
inline void FutexWakeOne(std::atomic<std::uint32_t>* word) noexcept {
  const detail::WinFutexApi& api = detail::WinFutexApiRef();
  if (api.wake_by_address_single == nullptr) {
    return;  // 降级模式：没有内核等待队列，等待方靠轮询看到值变化。
  }
  api.wake_by_address_single(reinterpret_cast<PVOID>(word));
}

/**
 * @brief 唤醒所有在 `*word` 上等待的线程（对应 `FUTEX_WAKE_PRIVATE, INT_MAX`）。
 * @param word [in] 等待字地址；必须与等待侧完全一致。不可为 nullptr。
 *
 * @note 只用于**广播字**（`ParkingCondition` 的 `m_broadcast.seq`）。per-node
 *       的唤醒字一律用 `FutexWakeOne`：广播会把无关等待者一起惊起来，
 *       多等待者场景退化成 O(N²)。
 */
inline void FutexWakeAll(std::atomic<std::uint32_t>* word) noexcept {
  const detail::WinFutexApi& api = detail::WinFutexApiRef();
  if (api.wake_by_address_all == nullptr) {
    return;
  }
  api.wake_by_address_all(reinterpret_cast<PVOID>(word));
}

}  // namespace go2cpp::platform

#endif  // defined(_WIN32)
