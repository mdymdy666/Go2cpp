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
#endif

}  // namespace

std::int64_t SteadyNanos() noexcept {
#if defined(_WIN32)
  LARGE_INTEGER counter{};
  LARGE_INTEGER freq{};
  ::QueryPerformanceCounter(&counter);
  ::QueryPerformanceFrequency(&freq);
  if (freq.QuadPart == 0) {
    return 0;
  }
  // (counter * 1e9) / freq，避免溢出：先转 double 再取整（纳秒级足够）
  return static_cast<std::int64_t>(
      static_cast<double>(counter.QuadPart) * 1e9 /
      static_cast<double>(freq.QuadPart));
#else
  struct timespec ts{};
  ::clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::int64_t>(ts.tv_sec) * 1000000000LL +
         static_cast<std::int64_t>(ts.tv_nsec);
#endif
}

void SleepNanos(std::int64_t ns) noexcept {
  if (ns <= 0) {
    return;
  }
#if defined(_WIN32)
  // step1: 本次调用独占一个定时器句柄。绝不能复用进程级单例：并发线程共享
  // 同一句柄时，后一次 SetWaitableTimer 会重置前一次的到期时间，先到的等待
  // 者只能等别人下一次到期（实测 8 线程各睡 1ms 会退化成串行排队）；句柄由
  // ScopedSleepTimer 在本函数返回时关闭，不走进程级静态生命周期。
  ScopedSleepTimer timer;
  const HANDLE handle = timer.get();
  if (handle != nullptr) {
    LARGE_INTEGER due{};
    // 负值 = 相对时间，单位 100ns
    due.QuadPart = -(ns / 100);
    // step2: SetWaitableTimer 失败时绝不能继续 WaitForSingleObject(INFINITE)：
    // 句柄从未被置位，定时器永远不会 signal，等待会永久挂住调用线程。
    // 失败直接退化到 Sleep（精度差但保证返回）。
    if (::SetWaitableTimer(handle, &due, 0, nullptr, nullptr, FALSE)) {
      ::WaitForSingleObject(handle, INFINITE);
      return;
    }
  }
  // step3: 定时器创建失败或设置失败时退化 Sleep（精度 15.6ms，但绝不挂死）。
  ::Sleep(static_cast<DWORD>((ns + 999999) / 1000000));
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
