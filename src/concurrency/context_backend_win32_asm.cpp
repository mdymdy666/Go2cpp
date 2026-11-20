/**
 * @file context_backend_win32_asm.cpp
 * @brief Windows x64 的**汇编栈切换**后端——用 Go 1.4 `gogo`/`gosave` 的思路，
 *        而不是原生 Fiber API。
 *
 * ## 为什么需要第二个后端
 *
 * `context_backend_win32.cpp` 用 `CreateFiber`/`SwitchToFiber`。Windows 的
 * fiber 是**线程绑定**的：`SwitchToFiber` 对不可达目标静默 NO-OP——不返回
 * 错误、不设 `LastError`。实测三处必崩：
 * - 跨线程拒绝（`exception_ptr` 跨线程）→ `0xC0000374` 堆损坏；
 * - 跨 fiber 的 C++ 异常 → `0xC0000005`；
 * - 非创建线程首次 resume → `0xC0000005`。
 *
 * Go 1.4 的 `gogo`/`gosave` 只做 `MOVQ gobuf_sp, SP` + `JMP`，不依赖任何
 * 线程绑定状态，所以 G 能跨 M 迁移。本后端把同一思路移植到 Windows x64：
 * 保存/恢复非易失寄存器、切换 `rsp`、改写 TEB 的三个栈字段（SEH 需要）、
 * 并在切换路径上做软件 stackguard。
 *
 * ## 与 native 后端的契约差异（**只有栈的来源**）
 * | 项 | native（`CreateFiber`） | 本后端（asm） |
 * |---|---|---|
 * | 栈 | 系统分配，`stack_bottom` 被忽略 | **调用方提供**（与 Linux 同构） |
 * | 上下文句柄 | fiber 数据块 `LPVOID` | **栈上帧指针**（与 Linux 同构） |
 * | 传 data | TLS 中转 | 写进目标帧（跨线程安全） |
 * | 释放 | `DeleteFiber` | 无需释放（栈由 `FiberStack` 管） |
 * | 跨线程 resume | 静默 NO-OP | **支持**（这是本后端存在的理由） |
 *
 * ## TEB 改写为什么严格对称
 *
 * 三个值（`StackBase`/`StackLimit`/`DeallocationStack`）**随帧保存**，
 * 由 `ctx_switch_win64.asm` 在切出时读 `gs:` 写入自己的帧、在切入时从目标
 * 帧读出并写回 `gs:`。这条路径是切换的唯一通道，没有分支、没有 RAII、
 * 没有 TlsSlot 生命周期问题，所以任何路径（首次进入、resume、跨线程
 * resume、从任意深度的 C++ 帧切回）都必然恢复。
 *
 * ## 软件 stackguard
 *
 * Windows 对用户自管栈**从不**报 `STATUS_STACK_OVERFLOW`：VEH 不触发、
 * `PAGE_GUARD` 只给普通 AV。所以汇编在切入后校验
 * `new_sp >= stack_lo + 8KiB && new_sp < stack_hi`，越界走 `INT3`。
 * 这是切换点能看到的全部信息；更细的逐帧检查需要编译器插桩，不在本后端
 * 的职责内。
 *
 * ## 编译期开关
 *
 * 只有 `GO2CPP_FIBER_BACKEND=asm` 时 `GO2CPP_FIBER_BACKEND_ASM` 才被定义，
 * 本文件才参与编译；默认仍是 native 后端。
 */
#if defined(_WIN32) && defined(GO2CPP_FIBER_BACKEND_ASM)

#include "go2cpp/concurrency/detail/context_backend.hpp"
#include "go2cpp/platform/compiler.hpp"  // GO2CPP_INTRIN_HEADER

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include GO2CPP_INTRIN_HEADER

// TEB.StackBase / TEB.StackLimit 来自 winnt.h 的 NT_TIB（有文档）；
// TEB.DeallocationStack 是 x64 TEB 的 0x1478（未文档化，POC 在 Win10/11
// x64 上验证过）。汇编里按这三个偏移直接读写 gs:。
static_assert(sizeof(void*) == 8, "asm fiber backend only supports x64");

namespace go2cpp::detail {
namespace {

// ---------------------------------------------------------------------------
// 帧布局常量，必须与 ctx_switch_win64.asm 中的 EQU 完全一致。
// ---------------------------------------------------------------------------
constexpr std::size_t kFrameBytes = 384;   ///< new_sp 到 stack_top 的字节数
constexpr std::size_t kRetOffset = 336;    ///< RET 槽相对 new_sp 的偏移
constexpr std::size_t kEntryOffset = 64;   ///< ENTRY 槽（首次进入的入口）
/// @brief 创建期保留量，取 CTX_GUARD 的上限值。
/// @details 运行时实际 guard 由汇编按 min(CTX_GUARD, (hi-lo)/8) 收缩，
///          因此这里只需要保证「创建出来的栈放得下帧 + 上限 guard」。
constexpr std::size_t kGuardReserve = 8U * 1024U;

/// @brief 本后端能接受的最小栈：帧 + guard 余量 + 一次入口调用。
/// @details 32 KiB 配合自适应 guard（32/8 = 4 KiB）后仍保留 28 KiB 可用
///          深度；固定 8 KiB 的旧语义在这里会误杀 24 KiB 以上的合法栈。
constexpr std::size_t kMinStackBytes = 32U * 1024U;

extern "C" {
/// @brief 保存当前上下文并切到 `new_sp`；返回后 `*out` 已被填好。
/// @param save_sp [in] 接收切出后的帧指针；调用方无需持久化。
/// @param new_sp  [in] 目标帧指针（即目标的 `Context`）。
/// @param data    [in] 要交给目标的只读载荷。
/// @param out     [in] 接收 `Transfer` 的 16 字节存储；不可为 nullptr。
void go2cpp_ctx_jump(void** save_sp, void* new_sp, const void* data,
                     void* out) noexcept;

/// @brief 在 `[stack_lo, stack_hi)` 上构造一个尚未运行的帧。
/// @return 可直接交给 `go2cpp_ctx_jump` 的帧指针。
void* go2cpp_ctx_make(void* stack_top, void* entry, void* stack_lo,
                      void* stack_hi, void* dealloc) noexcept;

/// @brief 新帧第一次被切入时落到的入口（由汇编 `RET` 进入）。
/// @param frame  [in] `RET` 之前的 RSP，即 `new_sp + kRetOffset`。
/// @param data   [in] 第一个切出方交给本上下文的载荷。
/// @param caller [in] 第一个切出方的帧指针（即它的 `Context`）。
void go2cpp_ctx_entry(void* frame, const void* data, void* caller) noexcept;
}  // extern "C"

/// @brief 失败的创建/切换计数，仅在诊断输出里限流使用。
int g_asm_backend_reports = 0;

/// @brief 输出一条诊断（最多 8 条，避免故障时刷屏）。
void ReportOnce(const char* what, std::size_t a = 0, unsigned long b = 0) {
  if (g_asm_backend_reports >= 8) {
    return;
  }
  ++g_asm_backend_reports;
  std::fprintf(stderr, "[go2cpp] asm fiber backend: %s (arg0=%zu arg1=%lu)\n",
               what, a, b);
}


}  // namespace

/**
 * @brief 新上下文的汇编入口：把帧里的 `Entry` 取出来并调用它。
 *
 * @param frame  [in] `RET` 之前的 RSP（`new_sp + 336`），不可为 nullptr。
 * @param data   [in] 第一个切出方交给本上下文的载荷（不延长生命周期）。
 * @param caller [in] 第一个切出方的 `Context`（帧指针）。
 *
 * ## 定位
 * 每个 asm 上下文第一次被切入时唯一的落点。写错会怎样：`Entry` 取错偏移
 * → 跳到垃圾地址；`caller` 传错 → 上层 `Fiber::Impl::entry` 把
 * `transfer.context` 当成可切换目标，切回时跳到野指针。
 *
 * ## 并发/失败语义
 * - 调用约束：只能在刚被切入的 fiber 栈上执行，且该栈归属于调用线程。
 * - 不变量：`Entry` 必须不返回（上层的 entry 永不返回）；返回即 fail-fast。
 * - 失败语义：`Entry` 为空时 `std::terminate()`，不尝试恢复。
 */
extern "C" void go2cpp_ctx_entry(void* frame, const void* data,
                                 void* caller) noexcept {
  if (frame == nullptr) {
    std::terminate();
  }
  auto* const base = static_cast<std::byte*>(frame) - kRetOffset;
  Entry entry = nullptr;
  std::memcpy(&entry, base + kEntryOffset, sizeof(entry));
  if (entry == nullptr) {
    std::terminate();
  }
  entry(Transfer{caller, data});
  // 上层 entry 永不返回；真的返回了说明上层逻辑异常，继续执行只会踩到
  // 帧里的元数据。
  std::terminate();
}

/**
 * @brief 在调用方提供的栈上构造一个新的汇编上下文。
 *
 * @param stack_bottom [in] 栈的最低可写地址（不可为 nullptr；生命周期由
 *        `FiberStack` 保证长于本上下文）。
 * @param stack_size   [in] `stack_bottom` 起可用的字节数；小于 32 KiB 时
 *        拒绝创建（见 `kMinStackBytes`）。
 * @param entry        [in] 首次进入时调用的入口；不可为 nullptr。
 *
 * @return
 * - 非空：帧指针，可直接作为 `Context` 交给 `JumpContext`；
 * - nullptr：参数非法或栈太小——调用方**必须**把它当成创建失败处理，
 *   **不要**继续 `JumpContext`。
 *
 * ## 定位
 * 本后端唯一的上下文创建点。返回的指针同时是 `Context` 与「栈上帧」，
 * 与 Linux `context_x64.S` 的语义一致。
 *
 * ## 并发/失败语义
 * - 调用约束：任意线程；帧只被写入 `[stack_bottom, stack_bottom+size)`。
 * - 不变量：返回非空时，`stack_size >= kMinStackBytes` 且栈顶 16 字节对齐。
 * - 失败语义：不抛异常；失败返回 nullptr 并打印一条诊断。
 */

Context MakeContext(void* stack_bottom, std::size_t stack_size,
                    Entry entry) noexcept {
  if (stack_bottom == nullptr || entry == nullptr) {
    return nullptr;
  }
  // 上层 normalize 允许 1 页（调度器历史默认 2048 → 4 KiB）。native 后端
  // 靠 CreateFiber 偷偷放大到 64 KiB；自管栈没有这个余地，只能显式拒绝，
  // 让 Fiber 创建失败而不是在第一次切换时就溢出。
  if (stack_size < kMinStackBytes) {
    ReportOnce("stack too small for asm backend", stack_size);
    return nullptr;
  }
  auto top = reinterpret_cast<std::uintptr_t>(stack_bottom) + stack_size;
  top &= ~static_cast<std::uintptr_t>(15);
  const auto lo = reinterpret_cast<std::uintptr_t>(stack_bottom);
  if (top <= lo + kFrameBytes + kGuardReserve) {
    ReportOnce("stack range too small after alignment", stack_size);
    return nullptr;
  }
  // DeallocationStack：栈分配起点。FiberStack 在栈底留了一页不用的空间，
  // 传 stack_bottom 只是保守值——unwinder 主要用 StackBase/StackLimit。
  void* const dealloc = stack_bottom;
  return go2cpp_ctx_make(reinterpret_cast<void*>(top),
                         reinterpret_cast<void*>(entry), stack_bottom,
                         reinterpret_cast<void*>(top), dealloc);
}

/**
 * @brief 切到 `target`，返回对方交给我们的 `Transfer`。
 *
 * @param target [in] 由 `MakeContext` 返回的帧指针；可为 nullptr（无操作）。
 * @param data   [in] 交给目标的只读载荷；调用期间有效。
 *
 * @return
 * - `{对方 Context, 对方 data}`：切换确实发生并已切回；
 * - `{nullptr, nullptr}`：`target` 为空，切换没有发生——调用方**必须**
 *   按失败处理，**不要**假装已经挂起。
 *
 * ## 定位
 * Fiber 唯一的状态切换点。写错会怎样：假装切换成功 → 两层执行流继续在
 * 同一个栈上跑 → 内存破坏；TEB 没恢复 → 回到主栈后 SEH 崩。
 *
 * ## 并发/失败语义
 * - 调用约束：任意线程；`target` 可以是在**另一个线程**上创建并挂起的
 *   上下文（这是与 native 后端的本质差别）。
 * - 原子性：切换在汇编里是单条 `mov rsp` 加寄存器恢复，没有中间态。
 * - 不变量：返回时 TEB 三个栈字段已恢复为**本上下文**运行期的值。
 */
__declspec(noinline) Transfer JumpContext(Context target,
                                          const void* data) noexcept {
  if (target == nullptr) {
    return {nullptr, nullptr};
  }
  // slot 只是让汇编有地方写切出后的帧指针；恢复后不再需要它。
  void* slot = nullptr;
  Transfer out{};
  // /O2 陷阱：必须让编译器认为这次调用可能改写 out/slot，且不能把它们的
  // 访问重排到调用之后。volatile 限定 + 屏障。
  volatile Transfer* const pout = &out;
  *const_cast<Transfer*>(pout) = Transfer{};
  _ReadWriteBarrier();
  // volatile 指针只用于阻止优化器把 out 提升到寄存器（/O2 下会在切换前
  // 把地址算好并缓存值）；汇编回填后必须从内存读回，不能读缓存。
  go2cpp_ctx_jump(&slot, target, data,
                  const_cast<void*>(static_cast<const volatile void*>(pout)));
  _ReadWriteBarrier();
  (void)slot;
  Transfer result{};
  std::memcpy(&result,
              const_cast<void*>(static_cast<const volatile void*>(pout)),
              sizeof(result));
  return result;
}

/// @brief native 后端的线程根 fiber 兜底；asm 后端没有线程绑定句柄。
/// @return 恒 false——没有可回退的根 fiber，调用方必须自行 fail-fast。
bool SwitchToThreadRoot() noexcept { return false; }

}  // namespace go2cpp::detail

#endif  // defined(_WIN32) && defined(GO2CPP_FIBER_BACKEND_ASM)
