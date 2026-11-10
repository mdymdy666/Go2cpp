/**
 * @file context_backend_win32.cpp
 * @brief Windows 的栈切换后端——用 **原生 Fiber API**（`CreateFiber`/`SwitchToFiber`）。
 *
 * ## 为什么用 Fiber API 而不是移植汇编
 * Linux 的 `context_x64.S` 手工保存 callee-saved 寄存器 + 切 `rsp`；
 * Windows x64 的调用约定、TEB、SEH 链都与 SysV 不同，**手写汇编风险高**。
 * `CreateFiber`/`SwitchToFiber` 是 Windows 官方的用户态协程实现，
 * **语义完全对应**「保存/恢复执行上下文」，由内核/运行时保证正确性。
 *
 * ## 与 Linux 实现的契约差异（**重要**）
 * | 项 | Linux（context_x64.S） | Windows（Fiber API） |
 * |---|---|---|
 * | 栈 | **调用方提供**（`stack_bottom`/`stack_size`，FiberStack 管） | **`CreateFiber` 自己分配**（`stack_bottom` 参数被忽略） |
 * | 栈大小 | 调用方精确控制 | `CreateFiber` 按 `dwStackSize` 向上取整（默认保留页 + 提交页） |
 * | 栈 guard | FiberStack 管 | 系统管（`PAGE_GUARD`） |
 * | 上下文句柄 | 栈上保存区指针 | **Fiber 数据块指针**（`LPVOID`） |
 * | 首次入口 | 汇编布置（返回地址 + 参数） | `CreateFiber` 的 `lpStartAddress`（`void(*)(void*)`） |
 * | 传 data | `JumpContext(target, data)` 直接传 | **TLS 中转**（`SwitchToFiber` 无参数） |
 *
 * ## 关键实现细节
 * 1. **当前线程必须先 `ConvertThreadToFiber`**——否则 `SwitchToFiber` 失败；
 *    本文件在首次 `JumpContext` 时懒初始化（`thread_local` 标记）。
 * 2. `Transfer.context` 用 `GetCurrentFiber()`（与 `CreateFiber` 返回的句柄同类型）。
 * 3. TLS 中转 `g_payload`：`JumpContext` 先写「我要给对方的」→ `SwitchToFiber`
 *    → 被切回后读「对方给我的」（对方已覆盖）。
 * 4. **fiber 入口返回后不能直接 `return`**——必须 `SwitchToFiber` 回主 fiber，
 *    否则线程直接退出。本实现让 `entry` 返回后切回「调度 fiber」（由上层保证
 *    `entry` 永不返回，这里只是防御）。
 *
 * ## 待验证
 * 本文件**无法在 Linux 上编译验证**（`windows.h`）——需 Windows 实机跑
 * `tests/concurrency/test_fiber.cpp` 确认。
 */
#if defined(_WIN32)

#include "go2cpp/concurrency/detail/context_backend.hpp"

#include <cstdio>   // std::fprintf（CreateFiber 失败诊断）
#include <new>      // std::nothrow（Windows 分支此前从未编译过，缺此头会报 nothrow 未声明）

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace go2cpp::detail {
namespace {

/// @brief 每个线程的「当前切换载荷」：JumpContext 前写「给对方」，切回后读「对方给的」。
thread_local Transfer g_payload{nullptr, nullptr};

/// @brief 当前线程是否已 ConvertThreadToFiber（每线程只能转一次）。
thread_local bool g_thread_is_fiber = false;

/// @brief 创建上下文时打包给 trampoline 的参数。
struct EntryContext {
  Entry entry;
  // 保留字段仅为结构稳定；**不要**用它给 entry 传初始 Transfer——
  // 创建时还不知道第一个 resume 者是谁，见 FiberTrampoline 的注释。
  Transfer initial;
};

/// @brief `CreateFiber` 的入口 trampoline：转成 `Entry(Transfer)`。
void CALLBACK FiberTrampoline(void* param) {
  auto* ec = static_cast<EntryContext*>(param);
  if (ec != nullptr && ec->entry != nullptr) {
    // 第一次进入时，`EntryContext::initial` 必然是空的：`MakeContext` 执行时还
    // 不知道谁会第一个 resume 这个上下文，只能填 {nullptr, nullptr}。
    // 真正的「调用者句柄 + data」由 `JumpContext` 在 `SwitchToFiber` **之前**
    // 写进 thread_local `g_payload`——所以这里必须读 TLS。
    //
    // 早期实现读的是 `ec->initial`，导致上层 entry 收到全空的 Transfer，
    // 把 `transfer.data`（期望是 `Fiber*`）解引用成空指针：Windows 上凡是走
    // 协程路径的用例（约 40 个，含全部 `*_demo` / `*_full` 示例）一律 SEGFAULT。
    ec->entry(g_payload);
  }
  // 正常情况 entry 永不返回（上层用 SwitchToFiber 切走）；若返回了，
  // 说明上层逻辑异常——切回 g_payload.context（上一次的调用者）。
  if (g_payload.context != nullptr) {
    ::SwitchToFiber(g_payload.context);
  }
  // 无人可切：让线程结束（避免 UB）
  ::ExitThread(0);
}

/// @brief 懒初始化：把当前线程转成 fiber。
bool EnsureThreadIsFiber() noexcept {
  if (g_thread_is_fiber) {
    return true;
  }
  if (::ConvertThreadToFiber(nullptr) == nullptr) {
    // 已转换过（ERROR_ALREADY_FIBER）也算成功
    if (::GetLastError() == ERROR_ALREADY_FIBER) {
      g_thread_is_fiber = true;
      return true;
    }
    return false;
  }
  g_thread_is_fiber = true;
  return true;
}

}  // namespace

Context MakeContext(void* /*stack_bottom*/, std::size_t stack_size,
                    Entry entry) noexcept {
  if (entry == nullptr) {
    return nullptr;
  }
  auto* ec = new (std::nothrow) EntryContext{entry, {nullptr, nullptr}};
  if (ec == nullptr) {
    return nullptr;
  }
  // `CreateFiber` 自己分配栈（`stack_bottom` 被忽略）；传多少就是多少，
  // **不会像 Linux 的 growable stack 那样按需提交**。
  //
  // 上层 `normalize_stack_size` 允许小到 1 页（4 KiB）：调度器历史默认
  // `fiber_stack_size = 2048` 归一化后正是 4 KiB。在 Linux 上这没问题——
  // SIGSEGV handler 会把未提交区按需补上；在 Windows 上 4 KiB 连一个带
  // `/GS` cookie 的中等栈帧都放不下，`_chkstk` 直接 `__fastfail`，表现为
  // `Exit code 0xc0000409`（STATUS_STACK_BUFFER_OVERRUN）。首轮 ctest 里
  // 16 个并发用例正是这样挂的。
  //
  // 因此设一个下限。这是**有意的平台适配**，代价是「显式要求极小栈以尽早
  // 触发栈耗尽」的场景在 Windows 上不会那么早触发（见 WindowsCantDo/）。
  // 判别实验：1 MiB。默认 128 KiB 在多 Fiber 并发场景下崩溃（0xC0000005，
  // IP == 访问地址），需要区分「栈帧太深」与「内存破坏」。
  constexpr std::size_t kMinFiberStackBytes = 64U * 1024U;
  const std::size_t wanted =
      stack_size < kMinFiberStackBytes ? kMinFiberStackBytes : stack_size;
  const SIZE_T size = static_cast<SIZE_T>(wanted);
  void* fiber = ::CreateFiber(size, &FiberTrampoline, ec);
  if (fiber == nullptr) {
    // 静默返回 nullptr 的代价极高：上层 `Fiber::Impl` 会把它存成 m_context，
    // 之后 `JumpContext(nullptr, ...)` 直接返回空 Transfer，表现为「跑几秒后
    // 莫名的 __fastfail / 访问违例」，从症状完全看不出是创建失败。
    // CreateFiber 失败几乎只有两种原因：内存不足（fiber 数 × 栈大小）或 size 非法。
    std::fprintf(stderr,
                 "[go2cpp] CreateFiber(size=%zu) failed: GetLastError=%lu\n",
                 static_cast<std::size_t>(size),
                 static_cast<unsigned long>(::GetLastError()));
    delete ec;
    return nullptr;
  }
  return fiber;
}

Transfer JumpContext(Context target, const void* data) noexcept {
  if (target == nullptr || !EnsureThreadIsFiber()) {
    return {nullptr, nullptr};
  }
  // 把「我要给对方的」放进 TLS：对方被切回来时会读到（并覆盖）。
  g_payload.context = ::GetCurrentFiber();
  g_payload.data = data;
  ::SwitchToFiber(target);
  // 被切回：g_payload 已被对方覆盖为「对方给我的」
  return g_payload;
}

}  // namespace go2cpp::detail

#endif  // defined(_WIN32)
