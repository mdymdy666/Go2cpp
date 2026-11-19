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
 * 3. TLS 中转 `State().payload`：`JumpContext` 先写「我要给对方的」→ `SwitchToFiber`
 *    → 被切回后读「对方给我的」（对方已覆盖）。
 * 4. **fiber 入口返回后不能直接 `return`**——必须 `SwitchToFiber` 回主 fiber，
 *    否则线程直接退出。本实现让 `entry` 返回后切回「调度 fiber」（由上层保证
 *    `entry` 永不返回，这里只是防御）。
 *
 * ## 待验证
 * 本文件**无法在 Linux 上编译验证**（`windows.h`）——需 Windows 实机跑
 * `tests/concurrency/test_fiber.cpp` 确认。
 */
#if defined(_WIN32) && !defined(GO2CPP_FIBER_BACKEND_ASM)

#include "go2cpp/concurrency/detail/context_backend.hpp"

#include <atomic>   // NO-OP 诊断限流（只在失败路径计数）
#include <cstdio>   // std::fprintf（CreateFiber 失败诊断）
#include <new>      // std::nothrow（Windows 分支此前从未编译过，缺此头会报 nothrow 未声明）

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace go2cpp::detail {
namespace {

/// @brief 每线程的 fiber 切换状态。
///
/// 为什么不用 C++ `thread_local`：MinGW 的 `thread_local` 析构走
/// `__cxa_thread_atexit` → 线程退出时 `run_dtor_list()` 在 msvcrt!free 上
/// 触发 0xC0000374 堆损坏（gdb 实证：tls_callback → run_dtor_list → free）。
/// Win32 TLS（TlsAlloc/TlsGetValue）不参与 C++ 析构，与 fiber 切换兼容；
/// 状态对象故意泄漏（进程生命周期），与 Go 的 per-M 结构同构。
struct TlsState {
  Transfer payload{nullptr, nullptr};
  bool thread_is_fiber = false;
  void* thread_root_fiber = nullptr;
};

/// @brief 进程级 TLS 索引（TlsAlloc 一次，故意不 Free）。
DWORD TlsSlotIndex() noexcept {
  static const DWORD index = ::TlsAlloc();
  return index;
}

/// @brief 当前线程的 TlsState（懒分配；new 失败时退回进程级静态，避免空解引用）。
TlsState& State() noexcept {
  const DWORD index = TlsSlotIndex();
  if (index == TLS_OUT_OF_INDEXES) {
    static TlsState fallback;
    return fallback;
  }
  auto* state = static_cast<TlsState*>(::TlsGetValue(index));
  if (state == nullptr) {
    state = new (std::nothrow) TlsState();
    if (state == nullptr) {
      static TlsState fallback;
      return fallback;
    }
    ::TlsSetValue(index, state);
  }
  return *state;
}

/// @brief NO-OP 诊断的输出限流：失败路径不应刷屏。
std::atomic<int> g_noop_reports{0};

/// @brief 报告一次「SwitchToFiber 什么都没做」。
/// @param target [in] 传给 `SwitchToFiber` 的目标句柄（不得解引用）。
/// @param current [in] 切换前后都读到的当前线程 fiber 句柄。
void ReportSwitchNoOp(void* target, void* current) noexcept {
  const int seen = g_noop_reports.fetch_add(1, std::memory_order_relaxed);
  if (seen >= 8) {
    return;
  }
  std::fprintf(stderr,
               "[go2cpp] SwitchToFiber NO-OP target=%p current=%p "
               "tid=%lu last_error=%lu (context switch did not happen: "
               "target context is deleted or belongs to another "
               "thread)\n",
               target, current,
               static_cast<unsigned long>(::GetCurrentThreadId()),
               static_cast<unsigned long>(::GetLastError()));
}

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
    // 写进 thread_local `State().payload`——所以这里必须读 TLS。
    //
    // 早期实现读的是 `ec->initial`，导致上层 entry 收到全空的 Transfer，
    // 把 `transfer.data`（期望是 `Fiber*`）解引用成空指针：Windows 上凡是走
    // 协程路径的用例（约 40 个，含全部 `*_demo` / `*_full` 示例）一律 SEGFAULT。
    ec->entry(State().payload);
  }
  // 正常情况 entry 永不返回（上层用 SwitchToFiber 切走）；若返回了，
  // 说明上层逻辑异常——切回 State().payload.context（上一次的调用者）。
  if (State().payload.context != nullptr) {
    ::SwitchToFiber(State().payload.context);
  }
  // 无人可切：让线程结束（避免 UB）
  ::ExitThread(0);
}

/// @brief 懒初始化：把当前线程转成 fiber。
bool EnsureThreadIsFiber() noexcept {
  if (State().thread_is_fiber) {
    return true;
  }
  void* const fiber = ::ConvertThreadToFiber(nullptr);
  if (fiber == nullptr) {
    // 已转换过（ERROR_ALREADY_FIBER）也算成功。此时当前执行流可能已经
    // 是某个派生 fiber，能知道的只是「当前句柄」，把它当根 fiber 兜底。
    if (::GetLastError() == ERROR_ALREADY_FIBER) {
      State().thread_is_fiber = true;
      State().thread_root_fiber = ::GetCurrentFiber();
      return true;
    }
    return false;
  }
  State().thread_is_fiber = true;
  State().thread_root_fiber = fiber;
  return true;
}

}  // namespace

/**
 * @brief 把控制权交还本线程的根 fiber（调度循环）；仅在上下文失效时用。
 *
 * @return
 * - **不返回**：切换成功，根 fiber 会继续执行它自己的调度循环；
 * - false：根 fiber 不存在或已失效（线程尚未转换，或已 ExitThread）——
 *   调用方必须自行 fail-fast，**不要**在当前栈上继续执行。
 *
 * ## 定位
 * fiber 的 `entry` 结束、或 `suspend()` 要回调用者时，若 `JumpContext`
 * 报告「切换没有发生」，执行流就留在了 fiber 栈上：调用者收不到任何信号，
 * 继续执行只会破坏别的 Fiber 的栈。本函数是该场景唯一的**安全出口**。
 * 写错会怎样：回到一个正在执行别的代码的 fiber → 双栈交错 → 内存破坏。
 *
 * ## 并发/失败语义
 * - 调用约束：只能在当前线程自己的 fiber 上调用。
 * - 不变量：返回 false 时执行流没有任何变化，调用方必须 fail-fast。
 */
bool SwitchToThreadRoot() noexcept {
  void* const root = State().thread_root_fiber;
  if (root == nullptr || root == ::GetCurrentFiber()) {
    return false;
  }
  ::SetLastError(ERROR_SUCCESS);
  ::SwitchToFiber(root);
  // 根 fiber 若真的存在并接管，本函数不会返回。
  ReportSwitchNoOp(root, ::GetCurrentFiber());
  return false;
}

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
  //
  // 栈语义对齐 Go / Linux（大任务 4 副线 2）：`CreateFiber` 的 dwStackSize
  // 是**预留**尺寸，系统按访问自动提交（PAGE_GUARD + SEH 栈增长），因此直接
  // 传 8 MiB 预留即可获得「预留 8 MiB、按需提交」的语义，与 Linux 的
  // growable stack（8 MiB 预留 + SIGSEGV 提交）和 Go 的栈增长语义一致；
  // 而不是把栈固定死成 64 KiB/512 KiB。
  constexpr std::size_t kReserveFiberStackBytes = 8U * 1024U * 1024U;
  const std::size_t wanted =
      stack_size < kReserveFiberStackBytes ? kReserveFiberStackBytes : stack_size;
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
  void* const before = ::GetCurrentFiber();
  State().payload.context = before;
  State().payload.data = data;
  ::SetLastError(ERROR_SUCCESS);
  ::SwitchToFiber(target);
  // `SwitchToFiber` 没有返回值，失败也不设 `LastError`：目标句柄已删除
  // （`DeleteFiber`）或属于另一个线程时，它**什么都不做**。此处用两个
  // 独立信号确认切换确实发生过：
  //   1. 当前 fiber 是否变了（切到别的 fiber 又立刻切回也算「变过」）；
  //   2. TLS 载荷是否被对方覆盖（对方切换前一定会写它自己的句柄）。
  // 两者都没变，说明执行流从未离开本函数——绝不能假装成功返回载荷，否则
  // 调用方会以为已经挂起，继续在错误的栈上执行，最终 `std::terminate`。
  const void* const after = ::GetCurrentFiber();
  if (after == before && State().payload.context == before &&
      State().payload.data == data) {
    ReportSwitchNoOp(target, before);
    return {nullptr, nullptr};
  }
  // 被切回：State().payload 已被对方覆盖为「对方给我的」
  return State().payload;
}

}  // namespace go2cpp::detail

#endif  // defined(_WIN32) && !defined(GO2CPP_FIBER_BACKEND_ASM)
