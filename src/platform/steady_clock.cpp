/**
 * @file steady_clock.cpp
 * @brief 跨平台单调高精度时钟与睡眠实现。
 *
 * ## Windows 关键坑
 * `Sleep(1)` 实际睡 **15.6ms**（默认定时器分辨率）。本实现优先用
 * `CreateWaitableTimerExW` + `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`（Win10 1803+），
 * 失败才退化 `Sleep`。
 *
 * ## 版本与包含顺序（Windows 真机编译约束）
 * - `_WIN32_WINNT` 必须在**任何** Windows 头之前抬到 0x0A00：MinGW 默认按
 *   Win7（0x0601）裁剪声明，不抬版本 `CreateWaitableTimerExW` 根本不声明；
 * - `net_types.hpp`（`winsock2.h`）必须先于 `windows.h`，避免旧 `winsock.h`
 *   先被拉入导致的顺序冲突。
 */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include "go2cpp/platform/steady_clock.hpp"

#include <chrono>
#include <cstring>
#include <thread>

#include "go2cpp/platform/net_types.hpp"  // winsock2.h 必须先于 windows.h

#if defined(_WIN32)
#include <windows.h>

// 兜底常量：若窗口 SDK 头因 _WIN32_WINNT 取值未暴露该宏，用 SDK 同值补齐。
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#else
#include <cerrno>
#include <ctime>
#endif

namespace go2cpp::platform {

namespace {

#if defined(_WIN32)
/// `CreateWaitableTimerExW` 的函数指针类型（头文件未声明时也能用）。
using CreateWaitableTimerExWFn = HANDLE(WINAPI*)(LPSECURITY_ATTRIBUTES, LPCWSTR,
                                                 DWORD, DWORD);

/// @brief 从 kernel32 动态解析 `CreateWaitableTimerExW`，进程内只解析一次。
///
/// ## 定位
/// Win10 1803 之前的系统没有该导出；直接静态链接会导致两个后果：老系统上
/// 首次调用即失败，或导入表加载期报错。动态解析让同一份二进制在新旧系统
/// 上都能跑，新系统仍走 1 ms 内精度路径。
///
/// @return
/// - 非空：可创建高精度可等待定时器——调用方走精确定时器路径；
/// - nullptr：旧系统没有该导出——调用方**必须**退化到
///   `CreateWaitableTimerW`（「旧系统兜底」路径）。
CreateWaitableTimerExWFn ResolveCreateWaitableTimerExW() noexcept {
  static const auto fn = []() noexcept -> CreateWaitableTimerExWFn {
    const HMODULE kernel32 = ::GetModuleHandleW(L"kernel32.dll");
    if (kernel32 == nullptr) {
      return nullptr;
    }
    const FARPROC proc = ::GetProcAddress(kernel32, "CreateWaitableTimerExW");
    // 函数指针与 FARPROC 位宽一致；用 memcpy 中转，避免 -Wcast-function-type
    // 对「不兼容函数类型直接转换」的警告（这里的转换是刻意且安全的）。
    CreateWaitableTimerExWFn resolved = nullptr;
    static_assert(sizeof(resolved) == sizeof(proc),
                  "FARPROC 与 CreateWaitableTimerExWFn 位宽必须一致");
    std::memcpy(&resolved, &proc, sizeof(resolved));
    return resolved;
  }();
  return fn;
}

/// @brief 为**一次** `SleepNanos` 调用创建独占的高精度可等待定时器。
///
/// ## 定位
/// 定时器句柄**绝不能**在进程内/线程间共享：`SetWaitableTimer` 对同一句柄是
/// 「重置到期时间」语义，多个线程共用一个句柄时，后一次设置会推迟甚至吞掉
/// 前一次的到期，先到的等待者只能等到别人下一次到期（旧实现用进程级静态
/// 句柄，8 线程并发睡 1 ms 会退化成每秒约 1 次唤醒的串行排队）；更糟的是，
/// 若 `SetWaitableTimer` 失败而句柄从未被设置，`WaitForSingleObject(INFINITE)`
/// 会永久挂住整个线程。
///
/// @return
/// - 非空句柄：本次调用独占，调用方**必须**在结束前 `CloseHandle`；
/// - nullptr：创建失败——调用方**必须**退化到 `Sleep`，绝不能进入等待。
HANDLE CreateSleepTimer() noexcept {
  // step1: 优先高精度定时器（Win10 1803+）。CreateWaitableTimerExW 由运行期
  // 动态解析，老系统没有该导出时解析结果为 nullptr。
  if (const auto create_ex = ResolveCreateWaitableTimerExW();
      create_ex != nullptr) {
    const HANDLE high_resolution =
        create_ex(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                  TIMER_ALL_ACCESS);
    if (high_resolution != nullptr) {
      return high_resolution;
    }
  }
  // step2: 旧系统兜底（Win7 等无 CreateWaitableTimerExW 导出，或高精度创建
  // 被拒）：普通定时器没有高分辨率语义，精度回到系统定时器分辨率
  // （约 15.6 ms），但句柄独占性与失败语义和高精度路径完全一致。
  return ::CreateWaitableTimerW(nullptr, FALSE, nullptr);
}

/// @brief 定时器句柄的 RAII 守卫：析构即 `CloseHandle`，任何出口都不泄漏。
class ScopedSleepTimer {
 public:
  ScopedSleepTimer() noexcept : m_handle(CreateSleepTimer()) {}
  ~ScopedSleepTimer() {
    if (m_handle != nullptr) {
      ::CloseHandle(m_handle);
    }
  }
  ScopedSleepTimer(const ScopedSleepTimer&) = delete;
  ScopedSleepTimer& operator=(const ScopedSleepTimer&) = delete;

  /// @return 本对象独占的定时器句柄；nullptr 表示创建失败（调用方必须退化）。
  HANDLE get() const noexcept { return m_handle; }

 private:
  HANDLE m_handle;  ///< 本对象独占；nullptr = 创建失败。
};

/// winmm「提升/恢复定时器分辨率」入口的函数指针类型（签名相同，语义相反）。
using TimePeriodFn = UINT(WINAPI*)(UINT);

/// @brief winmm 的定时器分辨率入口表（惰性解析，进程内只解析一次）。
struct WinmmTimerPeriodApi {
  TimePeriodFn begin{nullptr};  ///< 提升入口（winmm）；nullptr = 不可用。
  TimePeriodFn end{nullptr};    ///< 恢复入口（winmm）；nullptr = 不可用。
};

/// @brief 解析 winmm 的「提升/恢复定时器分辨率」入口；失败返回空表。
///
/// ## 定位
/// 只被 `ScopedHighResTimer` 使用，调用点是 `SleepNanos` 的「高精度可等待
/// 定时器不可用 → 退化 `Sleep`」路径。动态解析（而不是链接 winmm）保持本模块
/// 零额外链接依赖；两个入口**必须同时存在**——只有 begin 没有 end 会造成
/// 无法恢复的进程级副作用。
///
/// ## 并发/失败语义
/// - 线程安全：C++11 magic static，只初始化一次，其它线程阻塞到初始化完成；
/// - `LoadLibraryW` 的引用计数**故意不释放**：模块句柄在进程生命周期内有效，
///   与「不新增链接依赖」的取舍一致，不构成临时对象泄漏；
/// - noexcept：只有 Win32 调用与 POD 赋值。
WinmmTimerPeriodApi ResolveWinmmTimerPeriodApi() noexcept {
  static const WinmmTimerPeriodApi api = []() noexcept -> WinmmTimerPeriodApi {
    WinmmTimerPeriodApi result;
    const HMODULE winmm = ::LoadLibraryW(L"winmm.dll");
    if (winmm == nullptr) {
      return result;
    }
    const FARPROC begin_proc = ::GetProcAddress(winmm, "timeBeginPeriod");
    const FARPROC end_proc = ::GetProcAddress(winmm, "timeEndPeriod");
    // 函数指针与 FARPROC 位宽一致；用 memcpy 中转避免 -Wcast-function-type。
    static_assert(sizeof(result.begin) == sizeof(FARPROC),
                  "TimePeriodFn 与 FARPROC 位宽必须一致");
    std::memcpy(&result.begin, &begin_proc, sizeof(result.begin));
    std::memcpy(&result.end, &end_proc, sizeof(result.end));
    if (result.begin == nullptr || result.end == nullptr) {
      // 只有一半导出可用时整体放弃：绝不能只升不降。
      return WinmmTimerPeriodApi{};
    }
    return result;
  }();
  return api;
}

/// @brief 进程定时器分辨率的 RAII 守卫：构造时提升到 1ms，析构时恢复
///        原分辨率；winmm 不可用时两边都是 no-op。
///
/// ## 定位
/// 只允许在「确实需要高精度、但已经无法用 `CreateWaitableTimerEx`
/// (HIGH_RESOLUTION)」的**局部作用域**持有。当前唯一调用点是 `SleepNanos`
/// 退化到 `Sleep` 的那条路径。绝不能进程启动时无条件持有：
/// 提升定时器分辨率是进程级设置，会把本进程所有线程（乃至同机其它进程）的
/// 等待精度一起抬高，功耗上升；不配对则副作用持续到进程退出——这正是本模块
/// 修掉的历史缺陷（`futex.hpp` 曾无条件提频且没有恢复）。
///
/// ## 并发/失败语义
/// - 线程安全：winmm 对 begin/end 做引用计数，多个实例可并存；
/// - 失败：winmm/导出缺失时构造与析构都是 no-op，`Sleep` 精度退回 ~15.6ms，
///   不影响正确性；
/// - noexcept：不抛异常；析构不检查返回值（已尽力，无法补救）。
class ScopedHighResTimer {
 public:
  ScopedHighResTimer() noexcept : m_active(Apply(/*raise=*/true)) {}
  ~ScopedHighResTimer() {
    if (m_active) {
      (void)Apply(/*raise=*/false);
    }
  }
  ScopedHighResTimer(const ScopedHighResTimer&) = delete;
  ScopedHighResTimer& operator=(const ScopedHighResTimer&) = delete;

 private:
  /// @brief 调用 begin/end；true = 本次调用成功。
  /// @note `TIMERR_NOERROR == 0`，这里直接比 0，避免依赖 <mmsystem.h>。
  static bool Apply(bool raise) noexcept {
    const WinmmTimerPeriodApi api = ResolveWinmmTimerPeriodApi();
    if (api.begin == nullptr || api.end == nullptr) {
      return false;
    }
    const UINT period = 1;  // 1ms：与 Sleep 的毫秒参数同粒度，副作用最小
    const UINT rc = raise ? api.begin(period) : api.end(period);
    return rc == 0;
  }

  bool m_active;  ///< true = 构造时提升成功，析构必须配对恢复。
};
#endif

}  // namespace

std::int64_t SteadyNanos() noexcept {
  // 标准库保证 `steady_clock::is_steady == true`（单调、不受系统时间调整影响），
  // 于是 Windows 的 QueryPerformanceCounter 与 POSIX 的
  // clock_gettime(CLOCK_MONOTONIC) 合并成同一条实现，不再需要 `#if` 分支。
  //
  // 精度契约（实测，不是假设）：
  // - MSVC（VS2022）：`steady_clock::period == 1/10^7`，`now()` 直接返回
  //   QueryPerformanceCounter 计数；本机 QueryPerformanceFrequency 实测为
  //   10,000,000，换算出的纳秒值与旧 QPC 实现**逐位相同**（零精度损失）。
  // - libstdc++（MinGW）：名义 period 是 1/10^9，但 `now()` 底层是
  //   GetTickCount64（~15.6ms 分辨率）——这是 libstdc++ 的已知实现限制，不是
  //   本函数的缺陷：`SleepNanos` 的 deadline 本来就用 `steady_clock`，统一后
  //   两条路径不再混用「QPC 计数」与「GetTickCount64 计数」两个时钟源。
  const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
}

void SleepNanos(std::int64_t ns) noexcept {
  if (ns <= 0) {
    return;
  }
#if defined(_WIN32)
  // step1: 先算绝对截止点。之后所有等待都以它为准：Windows 的等待原语可能
  //        早醒（定时器提前 signal / 句柄异常），只看一次
  //        WaitForSingleObject 的返回值会让 SleepNanos 提前返回；Linux 侧靠
  //        nanosleep 的 EINTR 续睡，这里用「循环 + 剩余时间重算」达成同一
  //        保证：只有 now >= deadline 才是成功出口。
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::nanoseconds(ns);
  // step2: 本次调用独占一个定时器句柄。绝不能复用进程级单例：并发线程共享
  //        同一句柄时，后一次 SetWaitableTimer 会重置前一次的到期时间，先到
  //        的等待者只能等别人下一次到期（实测 8 线程各睡 1ms 会退化成串行
  //        排队）；句柄由 ScopedSleepTimer 在本函数返回时关闭。
  ScopedSleepTimer timer;
  const HANDLE handle = timer.get();
  if (handle != nullptr) {
    for (;;) {
      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) {
        return;  // 真正到点：成功出口
      }
      // step3: 按**剩余时间**重设定时器；单位 100ns，至少 1 个单位。传 0 会
      //        变成「绝对时刻 1601-01-01」而立即到期，退化成忙等。
      const auto remain_ns =
          std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now)
              .count();
      const std::int64_t due_100ns = remain_ns < 100 ? 1 : remain_ns / 100;
      LARGE_INTEGER due{};
      due.QuadPart = -due_100ns;  // 负值 = 相对时间
      if (!::SetWaitableTimer(handle, &due, 0, nullptr, nullptr, FALSE)) {
        break;  // 句柄从未置位，绝不能进入等待（INFINITE 会永久挂住）
      }
      // step4: 已成功置位，INFINITE 不会挂死。WAIT_OBJECT_0 之后**不直接
      //        返回**：可能是早醒，回到循环按剩余时间重设（每次都比上次更
      //        接近 deadline，必然收敛，不会忙等）。
      if (::WaitForSingleObject(handle, INFINITE) != WAIT_OBJECT_0) {
        break;  // WAIT_FAILED / WAIT_ABANDONED：句柄异常，走兜底
      }
    }
  }
  // step5: 定时器创建/设置/等待失败 → 用**剩余时间**退化 Sleep，并用 RAII
  //        临时把进程定时器分辨率提到 1ms（离开作用域立刻恢复原分辨率）。
  //        默认粒度 ~15.6ms，不临时提升就睡不准；绝不在启动时无条件提升
  //        （全局功耗副作用，且不配对会持续到进程退出）。
  {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      return;
    }
    // 向上取整：Sleep 保证至少睡满毫秒数，向下取整会提前返回。
    const auto remain_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now)
            .count();
    const std::int64_t sleep_ms = (remain_ns + 999999) / 1000000;
    ScopedHighResTimer high_resolution;
    // 标准库睡眠：MSVC 与 libstdc++ 在 Windows 上都落到 `Sleep(毫秒)`，
    // 与直接调 `::Sleep` 等价；替换后本文件不再出现裸 Win32 睡眠调用。
    std::this_thread::sleep_for(
        std::chrono::milliseconds(sleep_ms > 0 ? sleep_ms : 1));
  }
#else
  struct timespec req{};
  req.tv_sec = static_cast<time_t>(ns / 1000000000LL);
  req.tv_nsec = static_cast<long>(ns % 1000000000LL);
  struct timespec rem{};
  // 处理 EINTR：剩余时间写 rem，重试
  while (::nanosleep(&req, &rem) == -1 && errno == EINTR) {
    req = rem;
  }
#endif
}

}  // namespace go2cpp::platform
