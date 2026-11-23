/**
 * @file fiber.cpp
 * @brief Fiber 生命周期、栈管理与 FiberBin 池化。
 *
 * ## 这个文件实现什么
 *
 * - Fiber 的创建/启动/挂起/恢复/销毁；
 * - 独立栈的分配与 `FiberBin` 池化复用（避免反复 mmap/munmap）；
 * - `FiberLocal` 的底层存储（`ThreadValues()` 特意定义在本文件，保证全进程
 *   只有一份 TLS 映射 —— 函数局部 static 在每个 DSO 里会各有一份）；
 * - Fiber trampoline：Fiber 入口的包装层，负责在 Fiber 结束时清理局部存储。
 *
 * ## 与 coost 的取舍差异
 *
 * 本项目用**每 Fiber 独立栈 + 池化**；coost 用**每调度器共享栈**。
 * 独立栈切换更快（不用拷栈），代价是内存占用更大；池化把建栈开销摊掉。
 * 这两个方向没有对错，取决于"并发 Fiber 数量"与"切换频率"的比值。
 *
 * ## 换栈在哪
 *
 * 本文件只调用 `context_backend` 的两个原语，具体寄存器操作在
 * `context_x64.S`。阅读时可以把"换栈"当成一个原子动作，不必跟进汇编。
 */
#include "go2cpp/config/env.hpp"
#include "go2cpp/fiber.hpp"

#if defined(_WIN32)
// windows.h 默认把 min/max 定义成宏，会劫持 std::min/std::max 与
// std::numeric_limits<T>::max()：本文件的栈大小计算用了后者，展开后报
// error C2589（"::" 右边的非法标记）。必须在包含 windows.h 之前取消。
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#if defined(_WIN32)
// Windows 没有 mmap/mprotect/munmap。Fiber 栈只用到三种操作：整段保留
// （PROT_NONE）、提交/回退顶部窗口（RW <-> PROT_NONE）、整体释放。这里用
// VirtualAlloc/VirtualProtect/VirtualFree 提供最小的同名实现，只覆盖本文件
// 实际用到的参数形态；Linux 分支仍走真正的系统调用，行为零变化。
// 注意：growable stack（SIGSEGV 按需增长）只在 Linux/x86_64 启用，Windows
// 走固定栈，因此 `m_reserve == 0`，不会进入 arena 的按段提交逻辑。
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_PRIVATE 0
#define MAP_ANONYMOUS 0
#define MAP_NORESERVE 0
#define MAP_FAILED nullptr

inline void* mmap(void* /*hint*/, std::size_t length, int prot, int /*flags*/,
                  int /*fd*/, long long /*offset*/) noexcept {
    if (prot == PROT_NONE) {
        return ::VirtualAlloc(nullptr, length, MEM_RESERVE, PAGE_NOACCESS);
    }
    return ::VirtualAlloc(nullptr, length, MEM_COMMIT | MEM_RESERVE,
                          PAGE_READWRITE);
}

inline int mprotect(void* addr, std::size_t length, int prot) noexcept {
    DWORD old = 0;
    if (!::VirtualProtect(addr, length,
                          prot == PROT_NONE ? PAGE_NOACCESS : PAGE_READWRITE,
                          &old)) {
        return -1;
    }
    if (prot != PROT_NONE && old == PAGE_NOACCESS) {
        // VirtualProtect 只改保护属性，不会把 MEM_RESERVE 变成 MEM_COMMIT；
        // 首次从 PROT_NONE 转 RW 时必须显式提交物理页。
        return ::VirtualAlloc(addr, length, MEM_COMMIT, PAGE_READWRITE) ? 0 : -1;
    }
    return 0;
}

inline int munmap(void* addr, std::size_t /*length*/) noexcept {
    return ::VirtualFree(addr, 0, MEM_RELEASE) ? 0 : -1;
}
#endif  // _WIN32

#include "go2cpp/debug/debug_resources.hpp"
#include "go2cpp/error/error_fiber.hpp"
#include "go2cpp/error/error_scope.hpp"
#include "go2cpp/hash/fnv.hpp"

#include "go2cpp/concurrency/detail/worker_context.hpp"
#include "go2cpp/detail/context_backend.hpp"
#include "go2cpp/fiber_local.hpp"
#include "go2cpp/platform/compiler.hpp"  // GO2CPP_CC_MSVC_SYNTAX

// 上下文切换与栈分配全部由项目自研实现（context_x64.S + FiberStack），
// 只支持 Linux x86_64；CMake 在其它平台直接拒绝配置。
// 按需增长只在 Linux x86_64 上启用；其它平台保留固定栈语义。
#if defined(__linux__) && defined(__x86_64__)
#define GO2CPP_FIBER_GROWABLE_STACK 1
#include <ucontext.h>
#else
// 非 Linux/x86_64 没有 SIGSEGV 增长后端：Fiber 栈退化为固定容量。这里在
// 编译期显式告警，避免调用方误以为默认栈仍会按需增长。固定栈容量取
// Fiber::DefaultStackSize()（128 KiB，与调度器任务同源），可被
// SchedulerConfig::fiber_stack_size / Fiber 构造参数覆盖。
#if GO2CPP_CC_MSVC_SYNTAX
#pragma message("go2cpp: growable fiber stack requires Linux/x86_64; falling back to fixed-size stacks (default 128 KiB)")
#else
#warning "go2cpp: growable fiber stack requires Linux/x86_64; falling back to fixed-size stacks (default 128 KiB)"
#endif
#endif

#if !defined(_WIN32)
#include <sys/mman.h>  // mprotect/mmap：growable stack 后端（Linux only）
#include <unistd.h>
#endif
#if defined(__has_include)
#if __has_include(<valgrind/valgrind.h>)
#include <valgrind/valgrind.h>
#define GO2CPP_FIBER_HAVE_VALGRIND 1
#endif
#endif

#if defined(__GNUG__)
#include <cxxabi.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <unordered_map>
#include <cassert>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iterator>
#include <list>
#include <stdexcept>
#include <limits>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(GO2CPP_MIGRATION_API) && GO2CPP_MIGRATION_API
// 跨进程迁移实现复用 tools/migration 的 v3 快照格式与符号哈希。
#include "migration/format.hpp"
#include "migration/symbol_table.hpp"
#include <elf.h>
#include <link.h>
#include <climits>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#endif

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define GO2CPP_FIBER_ASAN 1
#endif
#if __has_feature(thread_sanitizer)
#define GO2CPP_FIBER_TSAN 1
#endif
#endif

#if defined(__SANITIZE_ADDRESS__) && !defined(GO2CPP_FIBER_ASAN)
#define GO2CPP_FIBER_ASAN 1
#endif
#if defined(__SANITIZE_THREAD__) && !defined(GO2CPP_FIBER_TSAN)
#define GO2CPP_FIBER_TSAN 1
#endif

#if defined(GO2CPP_FIBER_ASAN)
#include <sanitizer/common_interface_defs.h>
#endif
#if defined(GO2CPP_FIBER_TSAN)
#include <sanitizer/tsan_interface.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#define GO2CPP_FIBER_NOINLINE __attribute__((noinline))
#define GO2CPP_FIBER_ALWAYS_INLINE __attribute__((always_inline))
#define GO2CPP_FIBER_LIKELY(condition) __builtin_expect(!!(condition), 1)
// 上下文切换热函数不需要栈保护：探针在每个 resume/suspend 上多出
// canary 的 TLS 读、栈写与比较（实测约 5 条指令 + 一次 fs 段读），
// 而这些函数的局部变量不会成为字符串攻击面。
#define GO2CPP_FIBER_HOT __attribute__((no_stack_protector))
#define GO2CPP_FIBER_UNLIKELY(condition) __builtin_expect(!!(condition), 0)
#else
#define GO2CPP_FIBER_NOINLINE
#define GO2CPP_FIBER_ALWAYS_INLINE
#define GO2CPP_FIBER_LIKELY(condition) (condition)
#define GO2CPP_FIBER_HOT
#define GO2CPP_FIBER_UNLIKELY(condition) (condition)
#endif

// TLS 模型：共享库默认的 general-dynamic 模型会让每次 thread_local 访问
// 都调用 __tls_get_addr（实测每次约 5–8 ns）。一次 Fiber 切换往返要访问
// 「当前 Fiber / 当前可增长栈」等 TLS 变量 6–10 次，是本路径最大的固定
// 开销之一。本库由 DT_NEEDED 在进程启动时加载，initial-exec 是安全的；
// 若未来需要 dlopen 本库，必须回退 general-dynamic（与 channel.cpp 中
// Select 游标的取舍一致）。
// MinGW-w64 的 emutls 线程数据由 **libgcc_s 的 TLS 回调**在线程退出时释放，
// 而 C++ `thread_local` 的析构由 **exe CRT 的 tls_callback** 稍后执行
// （gdb 实证：__mingwthr_run_key_dtors 先于 run_dtor_list）。析构函数访问
// 自身 emutls 块时该块已被 free（内容为 0xFEEEFEEE），于是把垃圾指针当
// unique_ptr/Fiber 解引用，最终 0xC0000374（堆损坏）。
//
// 因此本文件不把**非平凡**对象直接放进 `thread_local`：栈缓存与 FiberBin
// 都改为「平凡 TLS 指针 + 惰性分配」（见下方 ThreadStackPool/ThreadFiberBin）。
// 指针类型没有析构，线程退出时不注册任何回调，也就不会触碰已释放的
// emutls 块。池对象本身故意留在进程生命周期内（与 context_backend_win32
// 的 TlsState 同一策略），代价是线程结束时不归还缓存的栈/Fiber。
// Linux/glibc 与 MSVC 的 TLS 析构顺序正确，本取舍只是 MinGW 兜底。
#if defined(__GNUC__)
#define GO2CPP_FIBER_TLS __attribute__((tls_model("initial-exec")))
#else
#define GO2CPP_FIBER_TLS
#endif

#if defined(__linux__) && defined(__x86_64__)
// 与 detail::JumpContext 完全相同的 ABI，这里直接调用汇编实现：
// 走 C++ 包装会多一层 PLT 间接跳转，一次切换往返有两次跳转，直接调用
// 每次省一条间接跳。平台判断与回退仍由 detail::JumpContext 负责。
extern "C" go2cpp::detail::Transfer go2cpp_context_jump(
    void* context, const void* data) noexcept;
#endif

namespace go2cpp {
namespace {

// 当前线程正在运行的 Fiber 栈。只有 growable 栈会写入非空值；SIGSEGV
// handler 据此判断故障地址是否落在某个可变长栈的未提交区。
struct FiberStack;
#if defined(GO2CPP_FIBER_GROWABLE_STACK)
GO2CPP_FIBER_TLS thread_local FiberStack* t_current_growable_stack = nullptr;
/// @brief 读取当前线程正在使用的可增长栈。
inline FiberStack* LoadGrowableStack() noexcept {
    return t_current_growable_stack;
}
/// @brief 写入当前线程正在使用的可增长栈。
inline void StoreGrowableStack(FiberStack* stack) noexcept {
    t_current_growable_stack = stack;
}
#else
// Windows/MinGW 固定栈：growable stack 只在 Linux/x86_64 启用。这里把
// TLS 变量与访问一起编译剔除——否则 `t_current_growable_stack` 会以
// emutls 形式留在 Windows 热路径里，每次切换多付一次
// `__emutls_get_address`。调用点保持单一写法，no-op 会被优化掉。
inline FiberStack* LoadGrowableStack() noexcept { return nullptr; }
inline void StoreGrowableStack(FiberStack*) noexcept {}
#endif

// 当前线程正在运行的 Fiber。
//
// MinGW 的 `thread_local` 走 emutls（每次访问 = 一次
// `__emutls_get_address` 调用），而 `Fiber::Current()` 与上下文切换点又
// 必须让所有线程看到一致的「当前 Fiber」。方案 B 批 1 在 Windows 上把
// 存储换成 Win32 TLS 槽：`TlsGetValue`/`TlsSetValue` 直接读 TEB 数组，
// 不再生成 `__emutls_v.*` 引用，语义仍是每 OS 线程一份。Linux 保持
// initial-exec `thread_local`（一条 fs 段访问，本就没有 emutls 开销）。
#if defined(_WIN32)
namespace {
std::atomic<DWORD> g_current_fiber_tls{TLS_OUT_OF_INDEXES};

/// @brief 返回当前 Fiber 的 Win32 TLS 槽索引（进程内一次分配）。
/// @note 用 CAS 而不是函数局部 static：后者每次访问都有 guard 分支。
DWORD CurrentFiberTlsIndex() noexcept {
    DWORD index = g_current_fiber_tls.load(std::memory_order_acquire);
    if (index == TLS_OUT_OF_INDEXES) {
        const DWORD allocated = ::TlsAlloc();
        DWORD expected = TLS_OUT_OF_INDEXES;
        if (!g_current_fiber_tls.compare_exchange_strong(
                expected, allocated, std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            if (allocated != TLS_OUT_OF_INDEXES) {
                ::TlsFree(allocated);
            }
            index = expected;
        } else {
            index = allocated;
        }
    }
    return index;
}
}  // namespace

/// @brief 读取本线程当前 Fiber（Win32 TLS，非 emutls）。
inline Fiber* LoadCurrentFiber() noexcept {
    const DWORD index = CurrentFiberTlsIndex();
    if (index == TLS_OUT_OF_INDEXES) {
        return nullptr;
    }
    return static_cast<Fiber*>(::TlsGetValue(index));
}

/// @brief 写入本线程当前 Fiber（Win32 TLS，非 emutls）。
inline void StoreCurrentFiber(Fiber* fiber) noexcept {
    const DWORD index = CurrentFiberTlsIndex();
    if (index != TLS_OUT_OF_INDEXES) {
        (void)::TlsSetValue(index, fiber);
    }
}
#else
GO2CPP_FIBER_TLS thread_local Fiber* s_current_fiber = nullptr;
inline Fiber* LoadCurrentFiber() noexcept { return s_current_fiber; }
inline void StoreCurrentFiber(Fiber* fiber) noexcept {
    s_current_fiber = fiber;
}
#endif

/// @brief 同时更新显式槽（worker 热路径）与线程可见的当前 Fiber。
/// @details 显式槽让热路径的读不再触碰 TLS；Store 保证
///          `Fiber::Current()`（公开 API、fiber_local、网络 hook 等）在
///          协程内始终正确。
inline void SetCurrentFiber(Fiber*& slot, Fiber* fiber) noexcept {
    slot = fiber;
    StoreCurrentFiber(fiber);
}
// 当前 OS 线程的 std::thread::id 哈希缓存（initial-exec，每线程算一次）。
// resume 热路径每次都要判断「是不是换了线程」；原实现每轮调用
// pthread_self + std::hash（libstdc++ 走 _Hash_bytes），实测约 40 条指令
// 加两次函数调用，是切换往返里第三大的固定开销。缓存后只剩一次 fs 段读。
// 0 表示尚未计算（哈希为 0 的概率可忽略，命中时只是多算一次，不影响语义）。
GO2CPP_FIBER_TLS thread_local std::size_t t_thread_hash = 0;
// 没有运行真实 Fiber 时，每个 OS 线程仍有一个不可 resume 的根上下文。
// 调度器在 worker 进入/离开 G 时更新这份元数据，Fiber 首次进入时继承它。
GO2CPP_FIBER_TLS thread_local FiberExecutionBinding s_main_execution{};

// resume_locked 可能沿父链循环多次，任意失败/取消返回都必须恢复进入
// resume 前的直接调用者，避免 TLS 残留成已完成或错误的 Fiber。
struct FiberTlsRestore final {
    explicit FiberTlsRestore(Fiber* previous) noexcept : m_previous(previous) {}
    ~FiberTlsRestore() noexcept { StoreCurrentFiber(m_previous); }

    FiberTlsRestore(const FiberTlsRestore&) = delete;
    FiberTlsRestore& operator=(const FiberTlsRestore&) = delete;

    Fiber* m_previous;
};

// resume_locked 可能沿父链循环多次，每次 jump 前把 TLS 指向目标栈，返回
// 后必须恢复到进入 resume 时的栈；否则 handler 会拿着已释放/错误的栈边界
// 判断故障。析构函数保证所有 return 路径都恢复。
struct GrowableStackTlsRestore final {
    explicit GrowableStackTlsRestore(FiberStack* previous) noexcept
        : m_previous(previous) {}
    ~GrowableStackTlsRestore() noexcept {
        StoreGrowableStack(m_previous);
    }

    GrowableStackTlsRestore(const GrowableStackTlsRestore&) = delete;
    GrowableStackTlsRestore& operator=(const GrowableStackTlsRestore&) = delete;

    FiberStack* m_previous;
};

/// @brief 计算当前线程哈希并写入 TLS 缓存（每线程一次）。
std::size_t InitThreadHash() noexcept {
    const std::size_t hash =
        std::hash<std::thread::id>{}(std::this_thread::get_id());
    t_thread_hash = hash;
    return hash;
}

/// @brief 直连上下文后端的跳转原语（非 Linux/x86-64 回退到公共包装）。
inline detail::Transfer JumpContextFast(detail::Context target,
                                        const void* data, Fiber* from,
                                        Fiber* to) noexcept {
    // 方案 B 批 1：切换点显式携带 from/to。`to == nullptr` 表示「跳回
    // 调用者、当前 Fiber 由调用者的切换收尾点恢复」（挂起/结束路径），
    // 此时不在这里写 TLS，避免热路径多一次存储。
    (void)from;
    if (to != nullptr) {
        StoreCurrentFiber(to);
    }
#if defined(__linux__) && defined(__x86_64__)
    return go2cpp_context_jump(target, data);
#else
    return detail::JumpContext(target, data);
#endif
}

/// @brief 归还一个上下文后端句柄。
/// @details Windows 的 `CreateFiber` 每次都会分配一份独立栈与内核对象，
/// 必须用 `DeleteFiber` 归还。`include/**` 不归本域（不能新增 `DestroyContext`
/// API），所以在 fiber.cpp 内本地化这段平台适配。
/// @param context [in] 由 `MakeContext` 返回的句柄；可为 nullptr（无操作）。
/// @note 目标 fiber **不得正在运行**：MSDN 明确「删除正在运行的 fiber 会让
///       运行它的线程异常终止（栈已释放）」。除此之外 DeleteFiber 并不要求
///       在创建线程上调用——跨线程删除已完成/已挂起的 fiber 是允许的。
///       上层保证回收发生在 fiber 进入终态且无人 resume 之后。
inline void ReleaseFiberContext(detail::Context context) noexcept {
// native 后端用 CreateFiber 分配了独立栈，必须 DeleteFiber；asm 后端的
// 上下文就是 FiberStack 上的帧，栈由 FiberStack 负责，没有可释放的句柄。
#if defined(_WIN32) && !defined(GO2CPP_FIBER_BACKEND_ASM)
  if (context != nullptr) {
    ::DeleteFiber(context);
  }
#else
  (void)context;
#endif
}

std::atomic<std::uint64_t> s_next_fiber_id{1};

// 析构等待 resume 权超时的累计次数（FIBER-02 诊断 API 的数据源）。
// 正常路径第一次 CAS 就成功，不会触碰该计数。
std::atomic<std::uint64_t> s_destroy_claim_timeouts{0};

// 受保护栈的映射/解除映射成本远高于一次 Fiber 上下文切换。栈不能在
// Fiber 仍可恢复时复用，因此只在 Fiber 完成、且其上下文已经失效后
// 放回缓存。先使用当前 M 的 TLS 缓存，跨 M 销毁时再进入有界全局缓存。
struct CachedStack {
    std::size_t usable{0};
    // 0 表示固定栈布局（usable + 1 页 guard）；非 0 表示预留虚拟地址大小。
    // 缓存键是 (usable, reserve)：两种布局的提交方式不同，不能混用。
    std::size_t reserve{0};
    void* mapping{nullptr};
    std::size_t mapping_size{0};
};

/**
 * @brief 受保护栈的缓存（TLS 一份 + 进程级一份兜底）。
 *
 * ## 定位
 *
 * `FiberStack` 的工厂与回收站。每次 `go()` 都要 mmap 一段带 guard page 的栈
 * （`mprotect` 的成本远高于一次上下文切换 —— 实测去掉两次冗余调用后
 * `go()` 17.6µs → 14.5µs），所以 Fiber 结束后把映射放回缓存，下一次直接复用。
 *
 * ## 两层缓存
 *
 * | 缓存 | 位置 | 无锁？ | 用途 |
 * |---|---|---|---|
 * | `s_thread_stack_pool` | thread_local | 是 | 同 M 上的 Fiber 复用（绝大多数） |
 * | `s_stack_pool` | 全局 + `s_stack_pool_mutex` | 否 | 跨 M 销毁时的兜底，有界 |
 *
 * ## 为什么必须等上下文失效
 *
 * 栈在 Fiber **仍可恢复时绝不能复用** —— 会把旧栈帧的数据暴露给新 Fiber。
 * 只有「Fiber 已完成、`reset_for_scheduler` 已清空 m_context/m_stack」的栈
 * 才进缓存。
 *
 * ## 析构
 *
 * 把缓存里所有映射 `munmap`，不泄漏。
 */
struct StackCache {
    ~StackCache() noexcept {
        for (auto& entry : entries) {
            if (entry.mapping != nullptr) {
                ::munmap(entry.mapping, entry.mapping_size);
            }
        }
    }

    std::vector<CachedStack> entries;
};

std::mutex s_stack_pool_mutex;
StackCache s_stack_pool;

// 每线程栈缓存：只暴露平凡指针（无析构），对象惰性创建并故意不释放。
// 原因见文件顶部「MinGW emutls 析构顺序」注释：非平凡 thread_local 的
// 析构函数在线程退出时运行于已释放的 emutls 块上。
GO2CPP_FIBER_TLS thread_local StackCache* t_thread_stack_pool = nullptr;

/// @brief 返回当前线程的栈缓存（首次调用惰性创建）。
/// @return 线程级缓存引用；OOM 时退回进程级静态兜底，绝不返回悬空引用。
/// @note 线程退出时不析构（泄漏），避免 MinGW emutls 释放顺序导致的 UAF。
StackCache& ThreadStackPool() noexcept {
    if (t_thread_stack_pool == nullptr) {
        try {
            t_thread_stack_pool = new StackCache();
        } catch (...) {
            t_thread_stack_pool = nullptr;
        }
    }
    static StackCache fallback;
    return t_thread_stack_pool != nullptr ? *t_thread_stack_pool : fallback;
}

// 仅由 Scheduler 内部使用的 FiberBin。一个 M 只访问自己的 TLS 池，
// 因而不会把仍可能被其他 M resume 的 Fiber 放进共享容器。完成 Fiber
// 的上下文已经失效，放回这里的对象只会在下一次 AcquireForScheduler
// 时重新绑定任务；普通用户创建的 Fiber 不经过此路径。
struct FiberBin {
    // P9：定长槽位替代 std::vector。FiberBin 在每条任务的回收/复用路径上
    // 都要访问一次，vector 的 size()/push_back 边界检查与 TLS 容器的
    // 构造/析构都是纯开销；容量本来就是「缓存优化」语义，超限时不缓存
    // （unique_ptr 正常析构，栈仍回收到栈缓存），正确性不变。
    static constexpr std::size_t kSlots = 128;
    std::array<std::unique_ptr<Fiber>, kSlots> entries{};
    std::size_t count{0};
};

// 每个 M 一个槽（M 与 P 一对一绑定，等价 per-P 槽）。Fiber 的公开接口
// （fiber.hpp）不在本次改动范围内，而 TLS 槽与「把槽挂在 Processor 上」
// 是同一份数据、同一条访问路径，且天然没有跨 M 竞争。
// 每线程 FiberBin：与栈缓存同样的理由改用「平凡指针 + 惰性创建」。
GO2CPP_FIBER_TLS thread_local FiberBin* t_thread_fiber_bin = nullptr;

/// @brief 返回当前 M 的 FiberBin（首次调用惰性创建，线程退出不析构）。
/// @return 线程级 FiberBin 引用；OOM 时退回进程级静态兜底。
FiberBin& ThreadFiberBin() noexcept {
    if (t_thread_fiber_bin == nullptr) {
        try {
            t_thread_fiber_bin = new FiberBin();
        } catch (...) {
            t_thread_fiber_bin = nullptr;
        }
    }
    static FiberBin fallback;
    return t_thread_fiber_bin != nullptr ? *t_thread_fiber_bin : fallback;
}
constexpr std::size_t kDefaultFiberBinCapacity = 32U;
// 防止误配把每个 M 变成无界对象保留池。FiberBin 只应缓存短期突发，
// 更大的容量不会带来线性收益，且会长期占用 Fiber/闭包对象内存。
constexpr std::size_t kMaxFiberBinCapacity = 4096U;

FiberContextFrame main_context_frame(
    const FiberExecutionBinding& binding) noexcept {
    FiberContextFrame frame;
    frame.main_fiber = true;
    frame.alive = true;
    frame.active = true;
    frame.depth = 0;
    frame.state = FiberState::Running;
    frame.last_thread = std::this_thread::get_id();
    frame.execution = binding;
    return frame;
}

// errno 是每线程 TLS；`errno` 宏展开为 `(*__errno_location())`。
//
// 旧实现每次访问都调用一次 noinline 的 load/store：noinline 是为了阻止
// 编译器把 `__errno_location()` 的结果跨上下文切换缓存到寄存器（Fiber
// 迁移到别的线程后会写错线程的 errno）。但一次切换往返要访问 errno 3 次，
// 每次 3–4ns 的调用开销很可观。
//
// 改为「每线程缓存一次地址」：TLS 指针在**当前线程**上永远指向当前线程的
// errno 槽，Fiber 迁移后读到的自然是新线程的 TLS 缓存，语义与每次重新调用
// __errno_location 完全一致；此后每次访问只需一次 TLS 指针读 + 解引用。
GO2CPP_FIBER_TLS thread_local int* t_errno_slot = nullptr;

inline int* errno_slot() noexcept {
    int* slot = t_errno_slot;
    if (slot == nullptr) {
        slot = &errno;
        t_errno_slot = slot;
    }
    return slot;
}

inline int load_errno() noexcept { return *errno_slot(); }

inline int swap_errno(int value) noexcept {
    int* const slot = errno_slot();
    const int previous = *slot;
    *slot = value;
    return previous;
}

inline void store_errno(int value) noexcept { *errno_slot() = value; }

// 查询系统页大小。两个细节：
// 1. `sysconf` 失败时可能**覆盖 errno**，所以进入前保存、返回前恢复，
//    否则会把无关的 errno 泄漏给调用方；
// 2. 结果要检查能否放进 `size_t`（32 位平台上 long 可能更宽）。
std::size_t query_native_page_size() {
#if defined(_WIN32)
    // Windows 没有 sysconf(_SC_PAGESIZE)：GetSystemInfo 给出同一语义的页大小
    // （栈映射按 dwPageSize 对齐；dwAllocationGranularity 是保留粒度，不用于此）。
    SYSTEM_INFO info{};
    ::GetSystemInfo(&info);
    return static_cast<std::size_t>(info.dwPageSize);
#else
    const int saved_errno = errno;
    const long raw_page_size = ::sysconf(_SC_PAGESIZE);
    if (raw_page_size <= 0) {
        const int error = errno == 0 ? EINVAL : errno;
        errno = saved_errno;
        throw std::system_error(error, std::generic_category(),
                                 "query fiber page size");
    }
    errno = saved_errno;
    const auto page_size = static_cast<unsigned long long>(raw_page_size);
    if (page_size > std::numeric_limits<std::size_t>::max()) {
        throw std::length_error("fiber page size is not representable");
    }
    return static_cast<std::size_t>(page_size);
#endif
}

#if !defined(GO2CPP_FIBER_GROWABLE_STACK)
// growable stack 只在 Linux/x86_64 启用；其它平台（含 Windows 固定栈）没有
// 对应的线程支持安装逻辑。这里给一个恒 false 的桩，让共用调用点保持单一写法
// （m_stack_hot 在非 growable 下恒为 nullptr，短路不会真正调用）。
inline bool ensure_growable_thread_support() noexcept { return false; }
#endif

/// @brief 进程页大小（生命周期内不变，缓存一次）。
/// @details 每次 Fiber 构造都要用页大小做对齐；sysconf 虽被 glibc 缓存，
///          仍是一次函数调用。函数局部 static 由编译器保证线程安全。
std::size_t native_page_size() {
    static const std::size_t cached = query_native_page_size();
    return cached;
}

#if defined(GO2CPP_FIBER_GROWABLE_STACK)
// 一次 fault 至少提交 64KiB（16 页），避免深递归时每页一次信号。
constexpr std::size_t kGrowableStackGrowthGranularity = 64U * 1024U;
// 故障地址与 rsp 的最大允许距离。函数序言会先 sub rsp 再写局部变量，
// 因此 rsp 可能已经越过 committed；大帧（大数组/内置 alloca）也可能让
// 两者相距数十 KiB。超过窗口按野指针/超大帧处理，直接 fatal。
constexpr std::size_t kGrowableStackFaultWindow = 256U * 1024U;
constexpr std::size_t kGrowableStackAltStackSize = 256U * 1024U;

// handler 内不允许拿锁/分配；这里依赖 x86_64 上指针与 64 位计数器的
// 无锁原子实现（C++17 保证 is_always_lock_free 可用于编译期断言）。
static_assert(std::atomic<std::uintptr_t>::is_always_lock_free,
              "growable stack handler requires lock-free pointer atomics");
static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
              "growable stack growth counter must be lock-free");

std::atomic<std::uint64_t> s_growable_stack_growth_count{0};
std::atomic<int> s_growable_handler_state{0};  // 0 未安装 1 已安装 2 失败
std::mutex s_growable_handler_mutex;
GO2CPP_FIBER_TLS thread_local bool t_growable_altstack_ready = false;
GO2CPP_FIBER_TLS thread_local bool t_growable_altstack_attempted = false;
GO2CPP_FIBER_TLS thread_local volatile sig_atomic_t t_growable_in_handler = 0;
// 每线程一次性结果缓存：0=未检查，1=可用，2=不可用。resume 热路径只需
// 一次 TLS 字节读，不必每轮都调 ensure_growable_thread_altstack()（两次
// TLS 读）与 install_growable_stack_handler()（一次 acquire 原子读）。
GO2CPP_FIBER_TLS thread_local std::uint8_t t_growable_support_state = 0;

[[noreturn]] void growable_stack_fatal(int sig) noexcept {
    // 恢复内核默认动作、解除屏蔽后重新投递，保留 core dump 语义。
    // sigaction/sigprocmask/raise/_exit 都是 async-signal-safe 的。
    struct sigaction action {};
    action.sa_handler = SIG_DFL;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    (void)::sigaction(sig, &action, nullptr);
    sigset_t empty;
    sigemptyset(&empty);
    (void)::sigprocmask(SIG_SETMASK, &empty, nullptr);
    (void)::raise(sig);
    ::_exit(128 + sig);
}

// 定义在 FiberStack 之后：handler 需要完整的栈边界访问器。
void growable_stack_segv_handler(int sig, siginfo_t* info,
                                 void* raw_context) noexcept;

bool growable_stack_env_enabled() noexcept {
    // 环境变量在进程启动后视为常量：每个任务的 initialize_context() 都会
    // 重新解析一次 reserve（见 resolve_reserve），glibc getenv() 需要遍历
    // environ 并对每个名字做 strncmp。callgrind 在 4P/4M 空任务 churn 上
    // 测得 getenv + __strncmp_avx2 合计约 8.7% 指令，全部来自这条每任务
    // 路径。缓存一次结果，语义与 Go runtime「启动期读取环境变量」一致；
    // 运行期再 setenv 不会改变已经创建过的 Fiber 行为（本来也不保证）。
    static const bool enabled = [] {
        try {
            const auto value = go2cpp::config::GetEnv("GO2CPP_GROWABLE_STACK");
            if (!value.has_value() || value->empty()) {
                return true;
            }
            return (*value)[0] != '0' && *value != "false" &&
                   *value != "off";
        } catch (...) {
            // 分配失败按未设置处理：默认启用可增长栈。
            return true;
        }
    }();
    return enabled;
}

bool ensure_growable_thread_altstack() noexcept {
    if (t_growable_altstack_ready) {
        return true;
    }
    if (t_growable_altstack_attempted) {
        return false;
    }
    t_growable_altstack_attempted = true;
    // 必须用 mmap 而不是 malloc：栈溢出时堆元数据可能已被踩坏，备用栈
    // 必须是独立的匿名映射。线程退出时不主动 munmap，避免信号处理期间
    // 释放正在使用的备用栈；进程退出统一回收。
    void* memory = ::mmap(nullptr, kGrowableStackAltStackSize,
                          PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) {
        return false;
    }
    stack_t alt{};
    alt.ss_sp = memory;
    alt.ss_size = kGrowableStackAltStackSize;
    alt.ss_flags = 0;
    if (::sigaltstack(&alt, nullptr) != 0) {
        ::munmap(memory, kGrowableStackAltStackSize);
        return false;
    }
    t_growable_altstack_ready = true;
    return true;
}

bool install_growable_stack_handler() noexcept {
    int state = s_growable_handler_state.load(std::memory_order_acquire);
    if (state == 1) {
        return true;
    }
    if (state == 2) {
        return false;
    }
    try {
        std::lock_guard<std::mutex> lock(s_growable_handler_mutex);
        state = s_growable_handler_state.load(std::memory_order_relaxed);
        if (state == 1) {
            return true;
        }
        if (state == 2) {
            return false;
        }
        struct sigaction action {};
        action.sa_sigaction = &growable_stack_segv_handler;
        sigemptyset(&action.sa_mask);
        // 不加 SA_NODEFER：handler 执行期间屏蔽 SIGSEGV，配合 TLS 重入标志
        // 把「handler 内再次 fault」变成明确的 fatal，而不是无限递归。
        action.sa_flags = SA_SIGINFO | SA_ONSTACK;
        if (::sigaction(SIGSEGV, &action, nullptr) != 0) {
            s_growable_handler_state.store(2, std::memory_order_release);
            return false;
        }
        s_growable_handler_state.store(1, std::memory_order_release);
        return true;
    } catch (...) {
        s_growable_handler_state.store(2, std::memory_order_release);
        return false;
    }
}

bool ensure_growable_thread_support() noexcept {
    // 每线程结果只算一次：失败也要缓存，避免每一轮 resume 都重试
    // mmap/sigaction（两者都比一次切换贵几个数量级）。
    const std::uint8_t cached = t_growable_support_state;
    if (cached != 0) {
        return cached == 1;
    }
    // 先装备用栈，再装进程级 handler：handler 一装好，任何线程上的
    // SIGSEGV 都会进入它，因此当前线程必须已经能安全接收信号。
    const bool supported = ensure_growable_thread_altstack() &&
                           install_growable_stack_handler();
    t_growable_support_state = supported ? 1 : 2;
    return supported;
}
#endif

std::size_t checked_stack_mapping_size(std::size_t usable_size,
                                       std::size_t page_size) {
    if (page_size == 0 || usable_size >
                             std::numeric_limits<std::size_t>::max() -
                                 page_size) {
        throw std::length_error("fiber stack mapping size overflow");
    }
    return usable_size + page_size;
}

// 把栈大小向上对齐到页边界。`mmap`/`mprotect` 要求页对齐，
// 不对齐会让 guard page 落不到正确位置。
// 加法前检查溢出 —— 接近 `SIZE_MAX` 的请求直接抛 length_error 而不是回绕成小值。
std::size_t align_stack_size(std::size_t requested, std::size_t page_size) {
    const auto remainder = requested % page_size;
    if (remainder == 0) {
        return requested;
    }
    const auto padding = page_size - remainder;
    if (requested > std::numeric_limits<std::size_t>::max() - padding) {
        throw std::length_error("fiber stack size alignment overflow");
    }
    return requested + padding;
}

// 归一化初始提交量：0 用 Fiber::DefaultStackSize()（直接构造 Fiber 与
// 调度器任务共用的唯一默认值 128KiB）；页对齐；下限 1 页。归一化规则：
//   initial_usable = max(page_align_up(requested), 1 * page)
// 显式的小请求（如 2048）仍会被提升到 1 页，这是页粒度决定的，不是默认值。
// 固定栈回退仍需要额外的 guard page，所以上限检查保留 checked_mapping_size。
std::size_t normalize_stack_size(std::size_t requested) {
    if (requested == 0) {
        requested = Fiber::DefaultStackSize();
    }
    const auto page_size = native_page_size();
    const auto maximum_usable =
        std::numeric_limits<std::size_t>::max() - page_size;
    const auto at_least_minimum = std::max(requested, page_size);
    if (at_least_minimum > maximum_usable) {
        throw std::length_error("fiber stack size is too large");
    }
    const auto aligned = align_stack_size(at_least_minimum, page_size);
    if (aligned > maximum_usable) {
        throw std::length_error("fiber aligned stack size is too large");
    }
    // 提前检查固定栈回退的 guard page 加法，确保尚未 resume 的 Fiber
    // 也不会保存一个随后会回绕的映射尺寸。
    (void)checked_stack_mapping_size(aligned, page_size);
    return aligned;
}

// 固定栈退化告警。
//
// 可增长栈是默认安全网：一旦平台、sanitizer 或信号处理器的安装条件不满足，
// 栈就没有「按需增长」这条后路。此时必须让使用者看见退化事实，而不是静默
// 把每个任务压进小固定栈（历史缺陷：调度器默认 2048 → 固定 4KiB，大栈帧
// 直接踩 guard）。每个进程只打印一次，避免高任务 churn 刷屏。
void warn_fixed_stack_fallback_once(const char* reason) noexcept {
    static std::once_flag once;
    std::call_once(once, [reason] {
        std::fprintf(stderr,
                     "[go2cpp] warning: growable fiber stack unavailable (%s); "
                     "using fixed stacks of default %zu KiB. Increase "
                     "SchedulerConfig::fiber_stack_size or the Fiber "
                     "stack_size argument if deep stacks are expected.\n",
                     reason, Fiber::DefaultStackSize() / 1024U);
    });
}

#if defined(GO2CPP_FIBER_GROWABLE_STACK)
// 归一化预留区：0 → 默认 8MiB；页对齐；至少覆盖初始提交量。
// 只有 reserve > usable 时才可能启用增长；具体退化在 FiberStack 构造中。
std::size_t normalize_stack_reserve_size(std::size_t requested,
                                          std::size_t usable,
                                          std::size_t page_size) {
    if (requested == 0) {
        requested = Fiber::DefaultStackReserveSize();
    }
    if (requested < usable) {
        requested = usable;
    }
    return align_stack_size(requested, page_size);
}
#endif

// ---------------------------------------------------------------------------
// 栈槽 arena：把 N 个 reserve 等大的槽放进一次 mmap
// ---------------------------------------------------------------------------
//
// ## 为什么需要（实测，WSL2 / 2026-10-30，20k 次取平均）
//
// | 系统调用 | 成本 |
// |---|---:|
// | `mmap(8 MiB, PROT_NONE)` | ~1.1 µs |
// | `mprotect(4 KiB)` | ~1.9–7 µs |
// | `munmap(8 MiB)` | ~2.7–8 µs |
//
// 逐栈方案下每个新 Fiber 都要一次 mmap + 一次 mprotect；100k 并发全部
// 结束时，超过缓存容量（TLS 32 + 全局 512）的 99k 个栈逐个 munmap，是
// 批量完成 11.6 µs/fiber 的主要构成之一。arena 把这些成本按槽数摊开：
//
// - 创建：优先复用已提交过初始窗口的空闲槽（**零系统调用**）；新槽只做
//   一次 mprotect 提交顶部窗口；
// - 销毁：槽回到空闲表，不 munmap；整个 arena 空了才 munmap 一次。
//
// ## 语义不变
//
// 槽内布局与逐栈方案完全相同：`[base, top)` 是 reserve，顶部
// `initial_usable` 已提交 RW，其余 PROT_NONE；SIGSEGV handler 仍按
// committed 边界向下增长。arena 只改变「这段 reserve 从哪来」，所以
// `FiberStack` 的 base/top/committed 访问器与增长逻辑完全不用感知 arena。
//
// ## 保留预算
//
// 全部槽都空闲的 arena 最多保留约 `kStackArenaRetainedSlots` 个槽的映射，
// 保证单 Fiber 反复创建/销毁（churn）零系统调用；超出的整体 munmap，
// 避免峰值 100k 并发退出后长期占住 819 GiB 虚拟地址。
//
// ## 大小类
//
// 槽跨度必须等于 reserve（调用方已页对齐）；同一个 reserve 下不同
// initial_usable（默认 128KiB vs 调度器 4KiB）也各占一类，因为槽里已提交
// 的窗口必须与新 Fiber 期望的窗口完全一致。超过 `kStackArenaMaxClasses`
// 个类时退回逐栈 mmap，行为与旧实现一致。
constexpr std::size_t kStackArenaMaxClasses = 8;
constexpr std::size_t kStackArenaInitialSlots = 8;
constexpr std::size_t kStackArenaMaxSlots = 64;
constexpr std::size_t kStackArenaRetainedSlots = 64;

#if defined(GO2CPP_FIBER_GROWABLE_STACK)
// 栈增长步长：首轮 64KiB，逐次翻倍到 1MiB，把深栈的 mprotect 次数从
// O(reserve/64KiB) 降到 O(log2(reserve/64KiB))。已提交页只有真正写到
// 才会分配物理页，多提交 VA 不增加 RSS；代价是未提交区的 guard 检测
// 粒度从 64KiB 放宽到最多 1MiB（仍在 256KiB 的 fault 窗口判定之内）。
constexpr std::uintptr_t kStackGrowthChunkMax = 1U * 1024U * 1024U;
#endif

struct StackArena {
    char* base{nullptr};
    std::size_t slot_size{0};
    std::size_t mapping_size{0};
    std::size_t slot_count{0};
    std::size_t class_index{0};
    /// @brief 已提交过初始窗口、可直接复用的空闲槽（后进先出）。
    std::vector<void*> free_slots;
    /// @brief 尚未使用过的槽游标；这些槽的顶部窗口仍是 PROT_NONE。
    std::size_t next_slot{0};
    /// @brief 当前是否所有槽都在空闲表里（可能已被登记到 fully_free 链）。
    bool fully_free{false};
    /// @brief 是否已在 fully_free 链中占位；防止同一 arena 反复入链。
    bool queued_fully_free{false};
};

struct StackArenaClass {
    std::size_t slot_size{0};
    /// @brief 初始提交窗口。必须与 slot_size 一起做键：同一个 reserve 下
    ///        usable 不同（默认 128KiB vs 调度器 4KiB）的槽不能串用，否则
    ///        新 Fiber 的 committed 会与槽里实际 RW 的窗口不一致。
    std::size_t usable{0};
    /// @brief 下一个新 arena 的槽数：8 → 16 → 32 → 64，按需翻倍。
    std::size_t next_arena_slots{kStackArenaInitialSlots};
    std::vector<std::unique_ptr<StackArena>> arenas;
    /// @brief 有空闲槽可复用的 arena（可能多个）。
    std::deque<StackArena*> with_free;
    /// @brief 还有未使用槽的 arena；同一时刻至多一个。
    StackArena* bump_arena{nullptr};
    /// @brief 曾经变空的 arena（惰性清理：取用后可能已不再全空）。
    std::deque<StackArena*> fully_free;
};

struct StackArenaRegistry {
    std::mutex mutex;
    std::array<StackArenaClass, kStackArenaMaxClasses> classes{};
    std::size_t class_count{0};
    std::size_t total_free_slots{0};
};

/// @brief 进程级 arena 注册表。
/// @note 故意用 `new` 且不注册析构：Fiber 可能在任意静态析构阶段销毁，
///       注册表必须活到进程结束。泄漏的只是空表与已映射 arena，由内核在
///       进程退出时回收（与 fiber_local 的注册表同一取舍）。
StackArenaRegistry& StackArenaRegistryRef() noexcept {
    static StackArenaRegistry* registry = new StackArenaRegistry();
    return *registry;
}

/// @brief 创建 arena 并把第一个槽交给调用方。
/// @param committed 输出 false：新槽顶部窗口仍是 PROT_NONE，由调用方提交。
/// @return 槽地址；mmap 失败返回 nullptr（调用方退回逐栈 mmap）。
/// @note 调用方必须已持有 registry.mutex。
void* StackArenaCreateLocked(StackArenaClass& arena_class,
                             std::size_t class_index,
                             bool* committed) noexcept {
    std::size_t slots = arena_class.next_arena_slots;
    if (slots == 0) {
        slots = kStackArenaInitialSlots;
    }
    const std::size_t slot_size = arena_class.slot_size;
    void* mapping = MAP_FAILED;
    while (slots > 0) {
        mapping = ::mmap(nullptr, slots * slot_size, PROT_NONE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (mapping != MAP_FAILED) {
            break;
        }
        if (slots == 1) {
            return nullptr;
        }
        slots /= 2;
    }
    if (mapping == MAP_FAILED) {
        return nullptr;
    }
    std::unique_ptr<StackArena> arena(new (std::nothrow) StackArena());
    if (!arena) {
        ::munmap(mapping, slots * slot_size);
        return nullptr;
    }
    try {
        arena->free_slots.reserve(slots);
    } catch (...) {
        ::munmap(mapping, slots * slot_size);
        return nullptr;
    }
    arena->base = static_cast<char*>(mapping);
    arena->slot_size = slot_size;
    arena->mapping_size = slots * slot_size;
    arena->slot_count = slots;
    arena->class_index = class_index;
    arena->next_slot = 1;
    StackArena* const raw = arena.get();
    try {
        arena_class.arenas.push_back(std::move(arena));
    } catch (...) {
        ::munmap(mapping, slots * slot_size);
        return nullptr;
    }
    arena_class.bump_arena = raw;
    if (arena_class.next_arena_slots < kStackArenaMaxSlots) {
        arena_class.next_arena_slots *= 2;
    }
    *committed = false;
    return raw->base;
}

/// @brief 取一个 reserve 恰为 `slot_size` 的槽。
/// @param out_arena 输出槽所属 arena（释放时原样返回）。
/// @param out_committed 输出该槽顶部窗口是否已提交（true 时无需 mprotect）。
/// @return 槽地址；返回 nullptr 表示大小类已满或 mmap 失败，调用方应退回
///         逐栈 mmap。
void* StackArenaAcquire(std::size_t slot_size, std::size_t usable,
                        StackArena** out_arena, bool* out_committed) {
    *out_arena = nullptr;
    *out_committed = false;
    StackArenaRegistry& registry = StackArenaRegistryRef();
    std::lock_guard<std::mutex> lock(registry.mutex);
    StackArenaClass* arena_class = nullptr;
    for (std::size_t index = 0; index < registry.class_count; ++index) {
        if (registry.classes[index].slot_size == slot_size &&
            registry.classes[index].usable == usable) {
            arena_class = &registry.classes[index];
            break;
        }
    }
    if (arena_class == nullptr) {
        if (registry.class_count >= kStackArenaMaxClasses) {
            return nullptr;
        }
        arena_class = &registry.classes[registry.class_count];
        arena_class->slot_size = slot_size;
        arena_class->usable = usable;
        arena_class->next_arena_slots = kStackArenaInitialSlots;
        ++registry.class_count;
    }
    if (!arena_class->with_free.empty()) {
        StackArena* const arena = arena_class->with_free.front();
        arena_class->with_free.pop_front();
        void* const slot = arena->free_slots.back();
        arena->free_slots.pop_back();
        arena->fully_free = false;
        if (!arena->free_slots.empty()) {
            arena_class->with_free.push_back(arena);
        }
        --registry.total_free_slots;
        *out_arena = arena;
        *out_committed = true;
        return slot;
    }
    if (arena_class->bump_arena != nullptr &&
        arena_class->bump_arena->next_slot <
            arena_class->bump_arena->slot_count) {
        StackArena* const arena = arena_class->bump_arena;
        void* const slot = arena->base + arena->next_slot * arena->slot_size;
        ++arena->next_slot;
        *out_arena = arena;
        return slot;
    }
    const std::size_t class_index =
        static_cast<std::size_t>(arena_class - registry.classes.data());
    void* const slot = StackArenaCreateLocked(*arena_class, class_index,
                                              out_committed);
    if (slot != nullptr) {
        *out_arena = arena_class->bump_arena;
    }
    return slot;
}

/// @brief 把处于「初始提交」状态的槽放回 arena 空闲表。
/// @note slot 的顶部窗口必须是 RW、committed 必须已复位（调用方负责）。
///       失败（OOM 导致的登记失败）时宁可漏掉一个槽，也不能让异常穿过
///       `noexcept` 的析构路径。
void StackArenaRelease(StackArena* arena, void* slot) noexcept {
    if (arena == nullptr || slot == nullptr) {
        return;
    }
    try {
        // 先判断是否需要整体回收，但把 munmap 放到锁外：一次 512MiB arena
        // 的 munmap 实测可达百余 µs，持锁会把其它线程的建栈一起卡住。
        std::vector<std::unique_ptr<StackArena>> retired;
        {
            StackArenaRegistry& registry = StackArenaRegistryRef();
            std::lock_guard<std::mutex> lock(registry.mutex);
            StackArenaClass& arena_class = registry.classes[arena->class_index];
            // capacity 在创建时已 reserve(slot_count)，这里不会分配。
            arena->free_slots.push_back(slot);
            ++registry.total_free_slots;
            if (arena->free_slots.size() == 1) {
                arena_class.with_free.push_back(arena);
            }
            if (arena->free_slots.size() == arena->slot_count) {
                // 记住「曾经全空」：即便此刻总空闲量还没超预算，后续别的
                // 线程释放槽把总量推高时也能回收它们，残余量因此收敛到
                // kStackArenaRetainedSlots 附近，而不是随线程数累积。
                arena->fully_free = true;
                if (!arena->queued_fully_free) {
                    arena->queued_fully_free = true;
                    arena_class.fully_free.push_back(arena);
                }
            }
            // 超出保留预算时从 fully_free 链按需回收。取用后已不再全空的
            // arena 是惰性残留项，直接跳过（标志位为 false）。
            while (registry.total_free_slots > kStackArenaRetainedSlots &&
                   !arena_class.fully_free.empty()) {
                StackArena* candidate = arena_class.fully_free.front();
                arena_class.fully_free.pop_front();
                if (candidate == nullptr) {
                    continue;
                }
                candidate->queued_fully_free = false;
                if (!candidate->fully_free ||
                    candidate->free_slots.size() != candidate->slot_count) {
                    continue;
                }
                // 整个 arena 已空且超出保留预算：从所有索引摘除并把所有权
                // 移出临界区。此刻所有槽都在空闲表里，没有其它线程能再引用。
                if (arena_class.bump_arena == candidate) {
                    arena_class.bump_arena = nullptr;
                }
                for (auto it = arena_class.with_free.begin();
                     it != arena_class.with_free.end(); ++it) {
                    if (*it == candidate) {
                        arena_class.with_free.erase(it);
                        break;
                    }
                }
                registry.total_free_slots -= candidate->slot_count;
                candidate->fully_free = false;
                for (auto it = arena_class.arenas.begin();
                     it != arena_class.arenas.end(); ++it) {
                    if (it->get() == candidate) {
                        retired.push_back(std::move(*it));
                        arena_class.arenas.erase(it);
                        break;
                    }
                }
            }
        }
        for (auto& arena_ptr : retired) {
            ::munmap(arena_ptr->base, arena_ptr->mapping_size);
        }
    } catch (...) {
    }
}

/**
 * @brief 一个 Fiber 的独立栈：大预留 + 顶部初始提交 + 可选按需增长。
 *
 * ## 两种布局
 *
 * - growable（Linux/x86_64 + 原生上下文 + 环境变量允许）：
 *     base = mmap(reserve, PROT_NONE, MAP_NORESERVE)
 *     top  = base + reserve
 *     committed = top - initial_usable
 *     mprotect(committed, initial_usable, RW)
 *   未提交区 [base, committed) 天然是 guard；栈地址（top/base）不变，
 *   增长只是 committed 向下移动，因此栈上的局部变量指针始终有效。
 * - 固定栈（关闭增长/reserve 不足/非原生后端）：
 *   保留旧布局，usable + 1 页 PROT_NONE guard，避免退化路径改变语义。
 *
 * ## 增长
 *
 * SIGSEGV handler 在故障地址落在 [base, committed)、rsp 落在预留区且两者
 * 距离不超过 256KiB 时，从 64KiB 起步、逐次翻倍（上限 1MiB）向下 mprotect，
 * 然后直接 return。handler 只调用 async-signal-safe 函数，事件计数用原子
 * 变量，不打印日志。
 *
 * ## 池化
 *
 * growable 栈由进程级 arena 按 (reserve, initial_usable) 分档复用；固定栈
 * 仍走 (initial_usable, 0) 的 TLS + 全局两级缓存。复用任何栈前都必须把
 * 增长过的区间重新 mprotect(PROT_NONE) 并把 committed 重置回
 * top - initial_usable —— 只重置指针会让后续溢出静默写坏已提交内存。
 *
 * ## 生命周期
 *
 * 构造时映射；析构时交给 `StackCache` 而不是直接 munmap（除非缓存满）。
 * Valgrind 构建会注册/注销栈边界，普通构建被客户端宏消除、不影响热路径。
 */
struct FiberStack {
    explicit FiberStack(std::size_t usable, std::size_t requested_reserve,
                        bool requested_growable)
        : m_initial_usable(usable),
          m_page_size(native_page_size()),
          m_reserve(resolve_reserve(m_initial_usable, requested_reserve,
                                    requested_growable, m_page_size)),
          m_mapping_size(m_reserve != 0
                             ? m_reserve
                             : checked_stack_mapping_size(m_initial_usable,
                                                          m_page_size)),
          m_mapping(nullptr) {
        acquire_mapping();
        const auto base = reinterpret_cast<std::uintptr_t>(m_mapping);
        m_committed.store(
            m_reserve != 0 ? base + m_mapping_size - m_initial_usable
                           : base + m_page_size,
            std::memory_order_relaxed);
#if defined(GO2CPP_FIBER_HAVE_VALGRIND)
        // 自定义 context 汇编不会自动告诉 Memcheck 新栈边界。注册只在
        // Memcheck 运行时生效，普通构建会被 Valgrind 客户端宏消除。
        m_valgrind_stack_id = VALGRIND_STACK_REGISTER(bottom(), stack_pointer());
#endif
    }

    ~FiberStack() noexcept {
#if defined(GO2CPP_FIBER_HAVE_VALGRIND)
        if (m_valgrind_stack_id != 0U) {
            VALGRIND_STACK_DEREGISTER(m_valgrind_stack_id);
            m_valgrind_stack_id = 0U;
        }
#endif
        if (m_mapping != nullptr) {
            release_to_cache();
        }
    }

    FiberStack(const FiberStack&) = delete;
    FiberStack& operator=(const FiberStack&) = delete;

    bool growable() const noexcept { return m_reserve != 0; }

    /// @brief 按当前环境解析出的 reserve（供 FiberBin 复用判定）。
    static std::size_t expected_reserve(std::size_t usable,
                                        std::size_t requested_reserve,
                                        bool requested_growable) {
        return resolve_reserve(usable, requested_reserve, requested_growable,
                               native_page_size());
    }

#if defined(GO2CPP_FIBER_GROWABLE_STACK)
    /// @brief 下一次增长要提交的字节数（SIGSEGV handler 读取）。
    std::uintptr_t growth_chunk() const noexcept {
        return m_growth_chunk.load(std::memory_order_relaxed);
    }
    /// @brief 增长成功后步长翻倍，封顶 kStackGrowthChunkMax。
    void growth_chunk_double() noexcept {
        const auto current = m_growth_chunk.load(std::memory_order_relaxed);
        m_growth_chunk.store(current >= kStackGrowthChunkMax / 2
                                 ? kStackGrowthChunkMax
                                 : current * 2,
                             std::memory_order_relaxed);
    }
    /// @brief 复位为 64KiB（新 Fiber 或栈复用时）。
    void growth_chunk_reset() noexcept {
        m_growth_chunk.store(kGrowableStackGrowthGranularity,
                             std::memory_order_relaxed);
    }
#endif

    /// @brief 供 FiberBin 跨任务复用同一栈：把增长区退回 PROT_NONE，
    ///        上下文由调用方用 MakeContext 重建。
    /// @return false 表示栈状态不可复用，调用方应丢弃重取。
    bool prepare_reuse() noexcept { return reset_growth(); }

    // 诊断用：实际生效的预留大小与映射大小。构造参数 reserve 为 0 时
    // 也会解析出默认预留（8MiB）或固定栈映射，因此快照必须报告这里的
    // 实际值，而不是构造参数。
    std::size_t reserve_size() const noexcept { return m_reserve; }
    std::size_t mapping_size() const noexcept { return m_mapping_size; }

    // 当前已提交区的大小。growable 栈增长后 bottom() 会下移，MakeContext
    // 在首次 resume 前调用，因此这里返回的就是初始提交量；复用前池化路径
    // 已把 committed 重置回初始位置。
    std::size_t usable_size() const noexcept {
        const auto top = reinterpret_cast<std::uintptr_t>(stack_pointer());
        return top - reinterpret_cast<std::uintptr_t>(bottom());
    }

    // 当前已提交区的底部。MakeContext 用它作为新上下文的 rsp 起点；
    // 增长只改变 committed，不改变 top，所以栈上的地址/指针始终有效。
    const void* bottom() const noexcept {
        if (m_reserve != 0) {
            return reinterpret_cast<const void*>(
                m_committed.load(std::memory_order_relaxed));
        }
        return static_cast<const char*>(m_mapping) + m_page_size;
    }

    void* stack_pointer() const noexcept {
        return static_cast<char*>(m_mapping) + m_mapping_size;
    }

    // ---- SIGSEGV handler 访问器（async-signal-safe）----------------------
    char* growth_base() const noexcept { return static_cast<char*>(m_mapping); }
    char* growth_top() const noexcept {
        return static_cast<char*>(m_mapping) + m_mapping_size;
    }
    std::uintptr_t growth_committed() const noexcept {
        return m_committed.load(std::memory_order_relaxed);
    }
    void growth_commit(std::uintptr_t value) noexcept {
        m_committed.store(value, std::memory_order_relaxed);
    }
    std::size_t growth_page_size() const noexcept { return m_page_size; }

private:
    // 决定是否真正启用增长。返回 0 表示固定栈布局：
    //   - 调用方关闭 growable；
    //   - GO2CPP_GROWABLE_STACK=0；
    //   - 备用栈/handler 安装失败；
    //   - reserve 不足以再提交一个 64KiB 增长块。
    static std::size_t resolve_reserve(std::size_t usable,
                                       std::size_t requested_reserve,
                                       bool requested_growable,
                                       std::size_t page) {
#if defined(GO2CPP_FIBER_ASAN) || defined(GO2CPP_FIBER_TSAN)
        // ASAN/TSAN 自己管理栈切换与栈边界；按设计文档回退固定栈，
        // 避免 sanitizer 把增长后的页误判为越界/泄漏。
        (void)usable;
        (void)requested_reserve;
        (void)page;
        if (requested_growable) {
            warn_fixed_stack_fallback_once(
                "sanitizer build manages stack bounds itself");
        }
        return 0;
#elif defined(GO2CPP_FIBER_GROWABLE_STACK)
        if (!requested_growable || !growable_stack_env_enabled()) {
            return 0;
        }
        const auto reserve =
            normalize_stack_reserve_size(requested_reserve, usable, page);
        // reserve == initial_usable（或只多出不足一个增长块）按固定栈处理。
        // 固定栈路径不安装 SIGSEGV handler，也不分配 sigaltstack。
        if (reserve <= usable ||
            reserve - usable < kGrowableStackGrowthGranularity) {
            return 0;
        }
        if (!ensure_growable_thread_support()) {
            // 没有处理器/备用栈时继续按增长方式使用会在 PROT_NONE 页上
            // 直接崩，因此这里退回固定栈，并把原因告诉使用者一次。
            warn_fixed_stack_fallback_once(
                "SIGSEGV handler or sigaltstack installation failed");
            return 0;
        }
        return reserve;
#else
        (void)usable;
        (void)requested_reserve;
        (void)page;
        if (requested_growable) {
            warn_fixed_stack_fallback_once(
                "platform has no SIGSEGV-backed stack growth");
        }
        return 0;
#endif
    }

    /// @brief 取一段处于「初始提交」状态的映射。
    /// @details growable 走 arena：优先复用已提交顶部窗口的空闲槽（零系统
    ///          调用），新槽只做一次 mprotect。固定栈和 arena 退化路径走旧的
    ///          逐栈缓存，行为与旧实现完全一致。
    void acquire_mapping() {
        if (m_reserve != 0) {
            bool committed = false;
            m_mapping = StackArenaAcquire(m_reserve, m_initial_usable,
                                          &m_arena, &committed);
            if (m_mapping != nullptr) {
                if (committed) {
                    // 复用的槽：顶部窗口仍是 RW、committed 已复位，零系统调用。
                    return;
                }
                if (::mprotect(static_cast<char*>(m_mapping) + m_reserve -
                                   m_initial_usable,
                               m_initial_usable, PROT_READ | PROT_WRITE) != 0) {
                    const int error = errno;
                    // 新槽还没有登记进空闲表；失败时只能漏掉这个槽——
                    // 绝不能单独 munmap：它只是 arena 映射中的一段。
                    m_mapping = nullptr;
                    m_arena = nullptr;
                    throw std::system_error(error, std::generic_category(),
                                            "mprotect fiber initial stack");
                }
                return;
            }
            // 大小类已满（>kStackArenaMaxClasses 种 reserve）或 arena 创建
            // 失败：退回逐栈 mmap，行为与旧实现一致。
        }
        m_mapping = acquire_stack_mapping_from_cache(
            m_initial_usable, m_reserve, m_page_size, m_mapping_size);
    }

    // 从池中取一段已经处于「初始提交」状态的映射；没有命中则新建。
    // 池化键是 (initial_usable, reserve)，固定栈的 reserve 恒为 0。
    // growable 的常规路径由 arena 承担，这里只服务固定栈与 arena 退化。
    static void* acquire_stack_mapping_from_cache(std::size_t usable,
                                                  std::size_t reserve,
                                                  std::size_t page,
                                                  std::size_t mapping_size) {
        StackCache& cache = ThreadStackPool();
        for (auto it = cache.entries.rbegin();
             it != cache.entries.rend(); ++it) {
            if (it->usable == usable && it->reserve == reserve &&
                it->mapping != nullptr) {
                void* mapping = it->mapping;
                cache.entries.erase(std::next(it).base());
                // 池里的 growable 栈在 release_to_cache() 时已经把增长过的
                // 区间重新 mprotect(PROT_NONE)，committed 也重置回
                // top - initial_usable；这里不需要再次改动页保护。
                return mapping;
            }
        }
        {
            std::lock_guard<std::mutex> lock(s_stack_pool_mutex);
            for (auto it = s_stack_pool.entries.rbegin();
                 it != s_stack_pool.entries.rend(); ++it) {
                if (it->usable == usable && it->reserve == reserve &&
                    it->mapping != nullptr) {
                    void* mapping = it->mapping;
                    s_stack_pool.entries.erase(std::next(it).base());
                    return mapping;
                }
            }
        }

        void* mapping = nullptr;
        if (reserve != 0) {
            // 整段预留 PROT_NONE + MAP_NORESERVE；只把顶部初始可用量
            // 改成 RW。未提交区天然就是 guard page，无需再移动 guard。
            mapping = ::mmap(nullptr, reserve, PROT_NONE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                             -1, 0);
            if (mapping == MAP_FAILED) {
                throw std::bad_alloc();
            }
            if (::mprotect(static_cast<char*>(mapping) + reserve - usable,
                           usable, PROT_READ | PROT_WRITE) != 0) {
                const int error = errno;
                ::munmap(mapping, reserve);
                throw std::system_error(error, std::generic_category(),
                                        "mprotect fiber initial stack");
            }
        } else {
            // 固定栈：保留旧行为，映射末尾额外一页 PROT_NONE guard。
            mapping = ::mmap(nullptr, mapping_size, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mapping == MAP_FAILED) {
                throw std::bad_alloc();
            }
            if (::mprotect(mapping, page, PROT_NONE) != 0) {
                const int error = errno;
                ::munmap(mapping, mapping_size);
                throw std::system_error(error, std::generic_category(),
                                        "mprotect fiber guard page");
            }
        }
        return mapping;
    }

    // 回收前把 growable 栈的增长区重新设为 PROT_NONE，并重置 committed。
    // 这是保证「复用后的 Fiber 仍从初始窗口开始」且未提交区继续充当 guard
    // 的必要步骤；只重置指针而保留 RW 会让后续溢出静默写坏内存。
    // @return false 表示 mprotect 失败，这段映射不能再复用（调用方丢弃）。
    bool reset_growth() noexcept {
#if defined(GO2CPP_FIBER_GROWABLE_STACK)
        growth_chunk_reset();
#endif
        if (m_reserve == 0) {
            return true;
        }
        const auto top = reinterpret_cast<std::uintptr_t>(stack_pointer());
        const auto initial = top - m_initial_usable;
        const auto committed = m_committed.load(std::memory_order_relaxed);
        if (committed >= initial) {
            return true;
        }
        if (::mprotect(reinterpret_cast<void*>(committed), initial - committed,
                       PROT_NONE) != 0) {
            return false;
        }
        m_committed.store(initial, std::memory_order_relaxed);
        return true;
    }

    // 回收策略：
    // - arena 槽：复位增长区后直接回空闲表（不 munmap）；复位失败时宁可
    //   漏掉一个槽，也绝不能单独 munmap arena 内部的一段；
    // - 固定栈 / arena 退化：沿用原有的 TLS + 全局两级缓存，满则 munmap。
    void release_to_cache() noexcept {
        const bool reset_ok = reset_growth();
        if (m_arena != nullptr) {
            StackArena* const arena = m_arena;
            m_arena = nullptr;
            void* const slot = m_mapping;
            m_mapping = nullptr;
            if (reset_ok) {
                StackArenaRelease(arena, slot);
            }
            return;
        }
        if (reset_ok) {
            try {
                StackCache& cache = ThreadStackPool();
                if (cache.entries.size() < 32U) {
                    cache.entries.push_back(
                        CachedStack{m_initial_usable, m_reserve, m_mapping,
                                    m_mapping_size});
                    m_mapping = nullptr;
                    return;
                }
                std::lock_guard<std::mutex> lock(s_stack_pool_mutex);
                if (s_stack_pool.entries.size() < 512U) {
                    s_stack_pool.entries.push_back(
                        CachedStack{m_initial_usable, m_reserve, m_mapping,
                                    m_mapping_size});
                    m_mapping = nullptr;
                    return;
                }
            } catch (...) {
            }
        }
        if (m_mapping != nullptr) {
            ::munmap(m_mapping, m_mapping_size);
            m_mapping = nullptr;
        }
    }

    std::size_t m_initial_usable;
    std::size_t m_page_size;
    std::size_t m_reserve;
    std::size_t m_mapping_size;
    void* m_mapping;
    /// @brief 非空表示这段映射来自 arena；析构时归还空闲表而不是 munmap。
    StackArena* m_arena{nullptr};
    std::atomic<std::uintptr_t> m_committed{0};
#if defined(GO2CPP_FIBER_GROWABLE_STACK)
    /// @brief 下一次增长的提交步长（64KiB 起，逐次翻倍到 1MiB）。
    std::atomic<std::uintptr_t> m_growth_chunk{kGrowableStackGrowthGranularity};
#endif
#if defined(GO2CPP_FIBER_HAVE_VALGRIND)
    unsigned m_valgrind_stack_id{0U};
#endif
};

#if defined(GO2CPP_FIBER_GROWABLE_STACK)
void growable_stack_segv_handler(int sig, siginfo_t* info,
                                 void* raw_context) noexcept {
    // handler 内部再次 fault（mprotect 失败、栈边界判断错误、备用栈也
    // 不可用）时不能递归，直接交给默认动作产生 core。
    if (t_growable_in_handler != 0) {
        growable_stack_fatal(sig);
    }
    t_growable_in_handler = 1;
    const int saved_errno = errno;

    FiberStack* stack = t_current_growable_stack;
    if (sig != SIGSEGV || stack == nullptr || info == nullptr ||
        raw_context == nullptr || !stack->growable()) {
        growable_stack_fatal(sig);
    }

    const auto* context = static_cast<const ucontext_t*>(raw_context);
    // 取指故障（x86 error code bit 4）不是栈增长；野指针跳到未映射区时
    // 也走这里，直接恢复默认动作。
    if ((context->uc_mcontext.gregs[REG_ERR] & 0x10) != 0) {
        growable_stack_fatal(sig);
    }
    const char* fault = static_cast<const char*>(info->si_addr);
    const char* rsp = reinterpret_cast<const char*>(
        context->uc_mcontext.gregs[REG_RSP]);
    const auto committed = stack->growth_committed();
    const auto base_value =
        reinterpret_cast<std::uintptr_t>(stack->growth_base());
    const auto top_value =
        reinterpret_cast<std::uintptr_t>(stack->growth_top());
    const auto fault_value = reinterpret_cast<std::uintptr_t>(fault);
    const auto rsp_value = reinterpret_cast<std::uintptr_t>(rsp);

    // 故障必须落在未提交区 [base, committed)。已提交区内的 fault 不是
    // 栈增长（可能是破坏性写入命中了仍可写的页），交回默认动作。
    if (fault == nullptr || fault_value < base_value ||
        fault_value >= committed) {
        growable_stack_fatal(sig);
    }
    // rsp 必须在预留区内，但不能要求 rsp >= committed：函数序言会先
    // sub rsp 再写局部变量，实测 rsp 可以比 committed 低几十字节
    // （probe: fault=committed-8, rsp=committed-0x50）。只要求它和故障
    // 地址处于同一个 256KiB 窗口内。
    if (rsp_value < base_value || rsp_value >= top_value) {
        growable_stack_fatal(sig);
    }
    const auto distance = fault_value >= rsp_value
                              ? fault_value - rsp_value
                              : rsp_value - fault_value;
    if (distance > kGrowableStackFaultWindow) {
        growable_stack_fatal(sig);
    }
    // 预留区底部不足一个增长粒度时无法再提交；committed 向下移动，
    // committed - base 递减到 0 就是“到达上限”的唯一判定点。
    if (committed - base_value < kGrowableStackGrowthGranularity) {
        growable_stack_fatal(sig);
    }
    const auto page = static_cast<std::uintptr_t>(stack->growth_page_size());
    // 从 min(fault, rsp) 向下提交：大帧的局部变量可能位于 rsp 上方，
    // 只按 fault 提交会漏掉 rsp 以下的帧；按两者较小值提交才能让重试
    // 指令一次成功（前提是二者距离在窗口内）。
    auto new_low = fault_value < rsp_value ? fault_value : rsp_value;
    new_low &= ~(page - 1U);
    // 几何增长：每次至少提交当前步长（64KiB 起，逐次翻倍到 1MiB）。
    // 深递归 8MiB 栈的 mprotect 次数因此从 ~130 次降到 ~10 次。多提交的
    // VA 只有真正写到才分配物理页（RSS 不变），代价是未提交区的 guard
    // 检测粒度从 64KiB 放宽到最多 1MiB；rsp/fault 窗口判定仍保持不变。
    const auto chunk = static_cast<std::uintptr_t>(stack->growth_chunk());
    new_low = new_low > chunk ? new_low - chunk : base_value;
    if (new_low < base_value) {
        new_low = base_value;
    }
    if (new_low >= committed) {
        growable_stack_fatal(sig);
    }
    if (::mprotect(reinterpret_cast<void*>(new_low), committed - new_low,
                   PROT_READ | PROT_WRITE) != 0) {
        // mprotect 失败（ENOMEM 等）不能重试，否则会无限 SIGSEGV。
        growable_stack_fatal(sig);
    }
    stack->growth_commit(new_low);
    stack->growth_chunk_double();
    s_growable_stack_growth_count.fetch_add(1, std::memory_order_relaxed);
    t_growable_in_handler = 0;
    // mprotect 成功时一般不动 errno，但实现允许；恢复被中断代码的值，
    // 避免一次栈增长污染用户可见的 errno。
    errno = saved_errno;
    // 直接 return：内核重新执行触发 fault 的指令，此时页已可写。
    // 不 longjmp、不换上下文，栈地址与所有局部变量指针保持有效。
}
#endif

// 父链只保存这份独立元数据，不保存父 Fiber 栈或 owner 的所有权。子 Fiber
// 持有父记录，因此父对象结束后仍可生成一致的墓碑帧、传播取消状态；
// 真正的上下文恢复仍要求父 Fiber 对象存活。错误生命周期会进入 Failed
// 放弃路径，不能把已经失效的父栈当作可恢复上下文。
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
/// 删除某个 Fiber 的调试元数据（定义见 FiberMetaMap 之后）。
void EraseFiberDebugMeta(std::uint64_t fiber_id) noexcept;
#endif

struct FiberRecord {
    explicit FiberRecord(std::uint64_t fiber_id) : id(fiber_id) {}
    ~FiberRecord() {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
        // record 是 Fiber 调试元数据的最后归属：最后一个 shared_ptr 释放
        // 时同步删除 FiberMetaMap 条目，避免每个 fiber id 永久滞留。
        EraseFiberDebugMeta(id);
#endif
    }

    // 原地复用：reset_for_scheduler() 更新 id 而不是替换 record 对象，
    // 因此这里不能是 const；所有并发读点都在 mutex 内（或持有 resume 权）。
    std::uint64_t id;
    std::shared_ptr<FiberRecord> parent;
    std::atomic<bool> alive{true};
    std::atomic<FiberState> state{FiberState::Ready};
    std::atomic<SuspendReason> reason{SuspendReason::None};
    std::atomic<bool> cancellation_requested{false};
    mutable std::mutex mutex;
    std::uint64_t active_parent_id{0};
    std::size_t depth{0};
    std::thread::id last_thread{};
    FiberExecutionBinding execution{};
    /// M 亲和：最近一次运行所在的 M/P 与 LockToCurrentM 绑定（0=未绑定）。
    /// 写侧只有持有 resume 权的执行流，读侧可能是调度器/诊断线程，因此用
    /// 原子保存；统计计数只增不减，重置只在 reset_for_scheduler() 时发生。
    std::atomic<std::uint64_t> affinity_machine{0};
    std::atomic<std::uint64_t> affinity_processor{0};
    std::atomic<std::uint64_t> locked_machine{0};
    std::atomic<std::uint64_t> affinity_hits{0};
    std::atomic<std::uint64_t> affinity_migrations{0};
    /// 以下仅为调试元数据（GO2CPP_DEBUG_DUMP=ON 时填充）：
    /// 任务实际函数名（typeid demangle / GO2CPP_FIBER_NAME）与栈地址范围。
    std::string function_name;
    std::uintptr_t stack_low{0};
    std::uintptr_t stack_high{0};
    bool stack_known{false};
    /// 构造/reset 时发布的栈请求参数。debug_stack 在 record->mutex 内
    /// 读取它们，避免并发读 Impl 的非原子字段（FIBER-01）。
    std::size_t requested_stack_bytes{0};
    std::size_t reserve_stack_bytes{0};

    /// @brief 无锁整块重置（P9）：把 record 恢复成新建时的初始态。
    /// @details 调用前提：本 Fiber 是 record 的唯一持有者
    ///          （`use_count()==1`，由 RecycleForScheduler 验证）。没有并发
    ///          观察者，因此不需要 `mutex`；旧实现在这里每次复用都加/解锁
    ///          一把 pthread mutex。原子字段用 release 发布，与
    ///          initialize_context()/resume 的 acquire 顺序保持一致。
    void ResetForReuse(std::uint64_t next_id, std::size_t stack_bytes,
                       std::size_t reserve_bytes) noexcept {
        // 非原子字段：一次调用内整块重置，全部是线程本地写，没有可见性
        // 要求（真正发布发生在后续 resume 的 release 序里）。
        id = next_id;
        parent.reset();
        active_parent_id = 0;
        depth = 0;
        last_thread = {};
        execution = {};
        stack_low = 0;
        stack_high = 0;
        stack_known = false;
        requested_stack_bytes = stack_bytes;
        reserve_stack_bytes = reserve_bytes;
        // 原子字段：唯一持有者前提下 relaxed 已足够；这里统一用 release，
        // x86 上不多花一条指令，语义更保守。
        alive.store(true, std::memory_order_release);
        state.store(FiberState::Ready, std::memory_order_release);
        reason.store(SuspendReason::None, std::memory_order_release);
        cancellation_requested.store(false, std::memory_order_release);
        // 复用 Fiber 即换了一个逻辑 G：亲和状态必须清零，否则新 G 会
        // 继承上一个任务「最近 M」甚至 LockToCurrentM 绑定。
        affinity_machine.store(0, std::memory_order_relaxed);
        affinity_processor.store(0, std::memory_order_relaxed);
        locked_machine.store(0, std::memory_order_relaxed);
        affinity_hits.store(0, std::memory_order_relaxed);
        affinity_migrations.store(0, std::memory_order_relaxed);
    }
};

/// 任务函数名：优先 GO2CPP_FIBER_NAME 的显式名字，其次 typeid 的
/// target_type 名（std::function 的 target_type 才能拿到真实 lambda/函数
/// 指针类型；直接 typeid(Function) 只会得到 std::function<void()>）。
[[maybe_unused]] std::string DescribeFiberFunction(const Fiber::Function& function) {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    const char* explicit_name = go2cpp::debug::TakeNextFiberName();
    if (explicit_name != nullptr && *explicit_name != '\0') {
        return explicit_name;
    }
    const std::type_info& type = function.target_type();
    const char* raw = type.name();
    if (raw == nullptr) {
        return "<unknown>";
    }
#if defined(__GNUG__)
    int status = 0;
    char* demangled = abi::__cxa_demangle(raw, nullptr, nullptr, &status);
    if (status == 0 && demangled != nullptr) {
        std::string name(demangled);
        std::free(demangled);
        return name;
    }
    std::free(demangled);
#endif
    return raw;
#else
    (void)function;
    return {};
#endif
}

#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
/// Fiber 调试元数据发布表：父链样本需要父 Fiber 的函数名与栈范围，
/// 而 free function 无法访问 Fiber 的私有 Impl；`context_snapshot()`
/// 遍历父链时顺带发布，供 CaptureFiberChain 查询。
struct FiberDebugMeta {
    std::string function;
    std::uintptr_t stack_low{0};
    std::uintptr_t stack_high{0};
    bool stack_known{false};
};

/// 元数据表容量上限。正常路径由 `~FiberRecord()` / `reset_for_scheduler()`
/// 即时删除；上限只是兜底，防止任何遗漏路径让表随历史 fiber 数增长。
constexpr std::size_t kMaxFiberMetaEntries = 4096;
/// 触顶时一次淘汰的最旧条目数（批量删除，避免每个新 fiber 都淘汰一次）。
constexpr std::size_t kFiberMetaEvictBatch = 512;

/// 元数据表：entries 是查询表；order/order_pos 维护插入顺序，容量兜底时
/// 按「最旧优先」批量淘汰。三者由 FiberMetaMutex 共同保护。
struct FiberMetaTable {
    std::unordered_map<std::uint64_t, FiberDebugMeta> entries;
    std::list<std::uint64_t> order;
    std::unordered_map<std::uint64_t, std::list<std::uint64_t>::iterator>
        order_pos;
};

std::mutex& FiberMetaMutex() {
    static std::mutex* mutex = new std::mutex();
    return *mutex;
}

FiberMetaTable& FiberMetaTableRef() {
    static auto* table = new FiberMetaTable();
    return *table;
}

std::unordered_map<std::uint64_t, FiberDebugMeta>& FiberMetaMap() {
    return FiberMetaTableRef().entries;
}

/// 删除某个 fiber id 的元数据（O(1)）；重复调用安全。
void EraseFiberDebugMeta(std::uint64_t fiber_id) noexcept {
    if (fiber_id == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(FiberMetaMutex());
    FiberMetaTable& table = FiberMetaTableRef();
    const auto found = table.entries.find(fiber_id);
    if (found == table.entries.end()) {
        return;
    }
    const auto position = table.order_pos.find(fiber_id);
    if (position != table.order_pos.end()) {
        table.order.erase(position->second);
        table.order_pos.erase(position);
    }
    table.entries.erase(found);
}

/// 读取 record 元数据并发布（record 由父链共享，墓碑也可读）。
void PublishFiberDebugMeta(FiberRecord& record) {
    FiberDebugMeta meta;
    std::uint64_t fiber_id = 0;
    {
        std::lock_guard<std::mutex> lock(record.mutex);
        // id 会被 reset_for_scheduler() 原地更新，必须在同一把锁内取快照。
        fiber_id = record.id;
        meta.function = record.function_name;
        meta.stack_low = record.stack_low;
        meta.stack_high = record.stack_high;
        meta.stack_known = record.stack_known;
    }
    std::lock_guard<std::mutex> lock(FiberMetaMutex());
    FiberMetaTable& table = FiberMetaTableRef();
    const auto found = table.entries.find(fiber_id);
    if (found != table.entries.end()) {
        found->second = std::move(meta);
        return;
    }
    if (table.entries.size() >= kMaxFiberMetaEntries) {
        // 兜底淘汰：按插入顺序删除最旧的一批。只清理元数据，不影响
        // FiberRecord / 链样本本身（诊断采样本来就是 best-effort）。
        for (std::size_t index = 0;
             index < kFiberMetaEvictBatch && !table.order.empty(); ++index) {
            const std::uint64_t victim = table.order.front();
            table.order.pop_front();
            table.order_pos.erase(victim);
            table.entries.erase(victim);
        }
    }
    const auto inserted = table.entries.emplace(fiber_id, std::move(meta));
    if (!inserted.second) {
        return;
    }
    table.order.push_back(fiber_id);
    try {
        table.order_pos.emplace(fiber_id, std::prev(table.order.end()));
    } catch (...) {
        // 位置索引只是兜底淘汰的优化；失败时该条目仍由 ~FiberRecord
        // 删除，不会永久驻留。
    }
}
#endif  // GO2CPP_DEBUG_DUMP

}  // namespace

#if defined(_WIN32)
namespace detail {
/// Windows 后端的线程级兜底切换点（定义在 context_backend_win32.cpp）。
/// 成功时不会返回；返回 false 表示线程根 fiber 不可用。
bool SwitchToThreadRoot() noexcept;
}  // namespace detail
#endif

// Impl 只在 fiber.cpp 内使用；保留默认可见性（GCC 对类内定义的成员函数
// 仍生成 weak 符号，pragma visibility 在这里不改变绑定方式，见 2026-10 实测）。
struct Fiber::Impl {
    // ------------------------------------------------------------------
    // 打包的切换状态字
    // ------------------------------------------------------------------
    // 一次 resume↔suspend 往返原本要读 4 次、写 3 次「状态」：状态本身在
    // shared_ptr 指向的 FiberRecord 里（两次依赖加载），调度器传播位与
    // resume 占用位又各是一个独立原子。这里把「状态(3b) + claim(1b) +
    // 传播(1b)」打包进一个 32 位字，放在 Impl 的 64B 热行里：一次加载即可
    // 同时判定三件事，写侧也从一个 store 覆盖三种信息。
    static constexpr std::uint32_t kStateMask = 0x7U;
    static constexpr std::uint32_t kClaimBit = 0x8U;
    static constexpr std::uint32_t kPropagateBit = 0x10U;

    static constexpr std::uint32_t StateBits(FiberState state) noexcept {
        return static_cast<std::uint32_t>(state);
    }
    static constexpr FiberState StateOf(std::uint32_t word) noexcept {
        return static_cast<FiberState>(word & kStateMask);
    }

    explicit Impl(Fiber* owner, Function function, std::size_t stack_size,
                  std::size_t stack_reserve_size, bool stack_growable)
        : m_owner(owner),
          m_id(s_next_fiber_id.fetch_add(1, std::memory_order_relaxed)),
          m_record(std::make_shared<FiberRecord>(m_id)),
          m_function(std::move(function)),
          m_stack_size(normalize_stack_size(stack_size)),
          m_stack_reserve_size(stack_reserve_size),
          m_stack_growable(stack_growable) {
        // 构造期还没有并发观察者；直接发布栈请求参数。debug_stack 以后
        // 只从 record 读这两个值，不再碰 Impl 的非原子字段（FIBER-01）。
        m_record->requested_stack_bytes = m_stack_size;
        m_record->reserve_stack_bytes = m_stack_reserve_size;
#if defined(GO2CPP_FIBER_TSAN)
        m_tsan_fiber = __tsan_create_fiber(0);
#endif
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
        m_record->function_name = DescribeFiberFunction(m_function);
#endif
    }

    void reset_for_scheduler(Function function, std::size_t stack_size,
                             std::size_t stack_reserve_size,
                             bool stack_growable) {
        // 只有 entry 已经返回 caller、resume_locked 已清空 m_context 后
        // 才能重绑定。Scheduler 只在 terminal Fiber 上调用该方法；若后端
        // 约束被破坏，宁可抛出也不能复用活动栈。
        const auto state = m_record->state.load(std::memory_order_acquire);
        // 栈可以在终态后保留（调度器路径的 FiberBin 复用）：只要上下文已经
        // 释放且没有并发 resume，栈就是一段「初始提交状态」的普通映射，
        // initialize_context() 会复位增长区并就地重建上下文。
        if ((state != FiberState::Completed && state != FiberState::Failed) ||
            m_context != nullptr ||
            (m_switch.load(std::memory_order_acquire) & kClaimBit) != 0) {
            throw std::logic_error("cannot rebind an active Fiber");
        }

        const auto normalized_stack_size = normalize_stack_size(stack_size);
        const auto next_id =
            s_next_fiber_id.fetch_add(1, std::memory_order_relaxed);

#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
        // 旧 fiber id 不再对应任何可观测执行流；立即删除，而不是等
        // Fiber 对象析构或 bin 淘汰（每个任务复用 Fiber 时会走这里）。
        EraseFiberDebugMeta(m_record->id);
#endif
        m_function = std::move(function);
        m_id = next_id;
        // 原地重置同一个 FiberRecord（FIBER-03）：不再替换 shared_ptr。
        // 所有外部观察者持有的 record 指针因此始终有效，读 m_record
        // 与重置之间不存在指针竞争。
        //
        // **无锁整块重置**（P9）：调用方（RecycleForScheduler）已验证
        // `m_record.use_count() == 1`，本 Fiber 是 record 的唯一持有者，
        // 不存在并发观察者，因此 `record->mutex` 不再需要。旧实现每次
        // 复用都要加/解锁一把 pthread mutex，callgrind 上占整条复用路径
        // 约 12% 指令。前提被破坏时 debug 构建的 assert 立刻暴露。
        assert(m_record.use_count() == 1);
        m_record->ResetForReuse(next_id, normalized_stack_size,
                                stack_reserve_size);
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
        m_record->function_name = DescribeFiberFunction(m_function);
#endif
        m_stack_size = normalized_stack_size;
        m_stack_reserve_size = stack_reserve_size;
        m_stack_growable = stack_growable;
        m_stack_growable_active = false;
        m_stack_hot = nullptr;
        m_caller = nullptr;
        m_scheduler_parent_bound = false;
        m_last_resume_thread_hash.store(0, std::memory_order_relaxed);
        m_parent.store(nullptr, std::memory_order_relaxed);
        m_parent_bound.store(false, std::memory_order_relaxed);
        m_switch.store(StateBits(FiberState::Ready),
                       std::memory_order_release);
        m_saved_errno = 0;
        // P9：绝大多数复用的 Fiber 从未失败（m_failure 为空）。空指针
        // 不需要加锁清理；非空时也只有本线程能观察（bin 独占 + 唯一
        // record 持有者），同样无需取 m_failure_mutex。第二把 pthread
        // mutex 因此从每任务复用路径上消失。
        if (m_failure) {
            m_failure = {};
        }
#if defined(GO2CPP_MIGRATION_API) && GO2CPP_MIGRATION_API
        m_migration_enabled.store(false, std::memory_order_relaxed);
        m_migration_wait_active.store(false, std::memory_order_relaxed);
        m_migration_channel = nullptr;
        m_migration_node = nullptr;
        m_migration_pending_slot = nullptr;
        m_migration_kind = 0;
#endif
#if defined(GO2CPP_FIBER_TSAN)
        if (m_tsan_fiber != nullptr) {
            __tsan_destroy_fiber(m_tsan_fiber);
        }
        m_tsan_fiber = __tsan_create_fiber(0);
        m_tsan_caller = nullptr;
#endif
#if defined(GO2CPP_FIBER_ASAN)
        m_asan_fake_stack = nullptr;
        m_asan_caller_bottom = nullptr;
        m_asan_caller_size = 0;
#endif
    }

    /// @brief 目标上下文不可达时的收尾：发布 Failed 并放弃句柄。
    /// @details `JumpContext` 在 Windows 上没有返回值、失败也不设
    /// `LastError`，失败时后端返回 `Transfer{nullptr,nullptr}` 表示
    /// 「切换没有发生」。此时调用方仍留在自己的栈上，**绝不能**把它
    /// 当成挂起：必须发布 Failed 让恢复侧走失败收尾，否则会在错误的栈上
    /// 继续执行（Windows 上表现为 std::terminate / 0xC0000409）。
    /// @param message [in] 写入 m_failure 的诊断文本；nullptr 表示不写。
    GO2CPP_FIBER_NOINLINE void mark_context_switch_aborted(
        const char* message) noexcept {
      if (message != nullptr) {
        try {
          std::lock_guard<std::mutex> lock(m_failure_mutex);
          if (!m_failure) {
            m_failure =
                std::make_exception_ptr(std::runtime_error(message));
          }
        } catch (...) {
          // 诊断对象分配失败时仍必须完成状态隔离。
        }
      }
      m_function = {};
      // 句柄既不能再切进去（切换已失败），也不能 DeleteFiber：它可能
      // 属于另一个线程（fiber 不能跨线程切换），删除会破坏那个线程。
      // 置空并泄漏这一个句柄，安全优先。
      m_context = nullptr;
      m_stack_hot = nullptr;
      m_stack_growable_active = false;
      m_record->reason.store(SuspendReason::None,
                             std::memory_order_release);
      m_record->state.store(FiberState::Failed,
                            std::memory_order_release);
      m_switch.store(StateBits(FiberState::Failed),
                     std::memory_order_release);
    }

    GO2CPP_FIBER_NOINLINE void abandon_suspended(const char* message) noexcept {
        // 挂起的上下文没有正在执行的指令，释放其栈是安全的；但栈上
        // 的 C++ 局部变量无法再展开。因此只能显式标记 Failed，并清理
        // FiberLocal 值，不能伪造 Completed。这个路径只允许在已经取得
        // m_resume_claim 后执行，避免与另一个 resume 并发访问上下文。
        try {
            const auto error = std::make_exception_ptr(std::runtime_error(message));
            std::lock_guard<std::mutex> lock(m_failure_mutex);
            if (!m_failure) {
                m_failure = error;
            }
        } catch (...) {
            // 诊断对象分配失败时仍必须完成上下文隔离。
        }
        m_function = {};
        m_caller = nullptr;
        ReleaseFiberContext(m_context);
        m_context = nullptr;
#if defined(GO2CPP_MIGRATION_API) && GO2CPP_MIGRATION_API
        m_migration_wait_active.store(false, std::memory_order_release);
        m_migration_channel = nullptr;
        m_migration_node = nullptr;
        m_migration_pending_slot = nullptr;
        m_migration_kind = 0;
#endif
        m_record->reason.store(SuspendReason::None, std::memory_order_release);
        m_record->state.store(FiberState::Failed, std::memory_order_release);
        // 放弃挂起上下文即放弃 resume 权：清掉 claim 位，析构方才能收尾。
        m_switch.store(StateBits(FiberState::Failed),
                       std::memory_order_release);
        fiber_local::detail::Cleanup(m_owner);
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
        // 放弃路径不会复用该 record；清掉元数据避免长期滞留。
        EraseFiberDebugMeta(m_record->id);
#endif
    }

    // 析构等待 resume 权的预算。正常路径第一次 CAS 就成功（另一个线程
    // 只在 resume() 期间短暂持有 claim），因此热路径零额外开销；只有
    // 「另一个线程仍在 resume 时析构」这种契约违例才会进入退避循环。
    static constexpr std::size_t kDestroyClaimSpins = 64;
    static constexpr std::chrono::microseconds kDestroyClaimBackoffMin{20};
    static constexpr std::chrono::microseconds kDestroyClaimBackoffMax{2000};
    static constexpr std::chrono::microseconds kDestroyClaimBudget{200000};

    /// 有界取得 resume 权（FIBER-02）。成功返回 true 且状态字 claim 位
    /// 已置 1；超时返回 false 且不修改任何字段。
    /// @note 先做固定次数的 yield（覆盖「resume 正在收尾」的常见窗口），
    ///       再用指数退避 sleep，总预算 kDestroyClaimBudget，避免烧核。
    bool try_claim_for_destroy() noexcept {
        std::uint32_t observed = m_switch.load(std::memory_order_acquire);
        if ((observed & kClaimBit) == 0) {
            if (m_switch.compare_exchange_strong(
                    observed, observed | kClaimBit, std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                return true;
            }
        }
        const auto deadline =
            std::chrono::steady_clock::now() + kDestroyClaimBudget;
        auto backoff = kDestroyClaimBackoffMin;
        for (std::size_t spin = 0;; ++spin) {
            if (spin < kDestroyClaimSpins) {
                std::this_thread::yield();
            } else {
                std::this_thread::sleep_for(backoff);
                backoff = std::min(backoff * 2, kDestroyClaimBackoffMax);
            }
            observed = m_switch.load(std::memory_order_acquire);
            if ((observed & kClaimBit) == 0 &&
                m_switch.compare_exchange_weak(
                    observed, observed | kClaimBit,
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                return true;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return false;
            }
        }
    }

    /// 超时灾难路径：另一个线程仍持有 resume 权，绝不能销毁 Impl。
    /// 只写原子墓碑；Running 时主体仍在执行（闭包与栈都在使用中），
    /// 不做任何上下文清理，等它自然结束。非 Running 时尽力放弃上下文。
    void on_destroy_timeout() noexcept {
        m_record->alive.store(false, std::memory_order_release);
        m_record->cancellation_requested.store(true,
                                               std::memory_order_release);
        if (m_record->state.load(std::memory_order_acquire) ==
            FiberState::Running) {
            return;
        }
        abandon_suspended(
            "Fiber destroyed while another thread held the resume claim");
    }

    /// 把 Impl 移入进程级隔离区：进程退出前不析构，避免仍持有 resume 权
    /// 的线程随后访问已释放对象。只在超时灾难路径调用，不进入热路径。
    static void quarantine(std::unique_ptr<Impl> impl) noexcept {
        try {
            std::lock_guard<std::mutex> lock(QuarantineMutex());
            QuarantineList().push_back(std::move(impl));
        } catch (...) {
            // 隔离区分配失败时只能泄漏；析构路径不允许抛异常。
            (void)impl.release();
        }
    }

    static std::mutex& QuarantineMutex() noexcept {
        static std::mutex* mutex = new std::mutex();
        return *mutex;
    }

    static std::vector<std::unique_ptr<Impl>>& QuarantineList() {
        static auto* list = new std::vector<std::unique_ptr<Impl>>();
        return *list;
    }

    ~Impl() noexcept {
        // 析构只允许在 ~Fiber 已经（有界地）取得 resume 权后进入。
        // 若此时没有 claim，说明另一个线程正在 resume 并使用上下文，
        // 继续析构就是 UAF；fail-fast 比静默破坏更安全。
        if ((m_switch.load(std::memory_order_acquire) & kClaimBit) == 0) {
            std::terminate();
        }

        // 不能在 Fiber 自身栈上销毁自身；此约束保留为明确的 API 前置条件，
        // 否则没有任何安全位置可以释放当前正在使用的栈。
        if (LoadCurrentFiber() == m_owner) {
            std::terminate();
        }

        // claim 已由 ~Fiber 有界取得（FIBER-02），可以直接观察终态。
        // entry() 会先发布 Completed/Failed，后由 resume() 释放 claim；
        // 若只检查 state，析构可能在这个窗口释放上下文/保护栈，导致
        // resume_locked() 继续访问已释放对象。

        // 先发布墓碑，再请求协作式收尾。父链记录不会悬空；析构线程
        // 只有在能够回到原父 Fiber 的情况下才允许恢复挂起栈。
        m_record->alive.store(false, std::memory_order_release);
        m_record->cancellation_requested.store(true,
                                                std::memory_order_release);

        // Ready Fiber 尚未进入用户栈，没有需要展开的局部变量；可以在
        // 任意调用方安全跳过主体。
        if (m_record->state.load(std::memory_order_acquire) ==
            FiberState::Ready) {
            m_function = {};
            m_record->reason.store(SuspendReason::None,
                                   std::memory_order_release);
            m_record->state.store(FiberState::Completed,
                                  std::memory_order_release);
            m_switch.store((m_switch.load(std::memory_order_relaxed) &
                            kClaimBit) |
                               StateBits(FiberState::Completed),
                           std::memory_order_release);
        }

        while (true) {
            const FiberState state =
                m_record->state.load(std::memory_order_acquire);
            if (state == FiberState::Completed || state == FiberState::Failed) {
                break;
            }
            if (state == FiberState::Running) {
                // 取得 claim 后不应再观察到 Running；该分支只保护未来
                // 后端扩展，不能释放仍在执行的栈。
                std::terminate();
            }
            if (state != FiberState::Suspended) {
                abandon_suspended("Fiber destroyed in an invalid state");
                break;
            }

            // 析构方已经持有 claim，收尾时不能让 resume_locked 释放它。
            Fiber* current_fiber = LoadCurrentFiber();
            const bool resumed =
                resume_locked(true, false, false, current_fiber);
            if (!resumed) {
                // 当前析构调用方不是固定父 Fiber，无法安全跳转到挂起栈。
                // 记录失败并释放上下文，而不是让进程被 terminate。
                abandon_suspended("Fiber parent is not resumable during destruction");
                break;
            }
        }

        const auto final_state = m_record->state.load(std::memory_order_acquire);
        if (final_state == FiberState::Ready ||
            final_state == FiberState::Suspended ||
            final_state == FiberState::Running) {
            // 取得独占 claim 后理论上不可达；保守地 fail-fast，避免 UAF。
            std::terminate();
        }
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
        // 提前清理调试元数据；若仍有父链样本持有该 record，下一次
        // context_snapshot() 会按需重新发布。
        EraseFiberDebugMeta(m_record->id);
#endif
#if defined(GO2CPP_FIBER_TSAN)
        __tsan_destroy_fiber(m_tsan_fiber);
#endif
        // claim 位故意保持为 1，Impl 即将释放，任何后续 resume 都违反
        // owner 生命周期契约；在本析构期间不会再有并发上下文访问。
    }

    static void entry(
        detail::Transfer transfer
    ) noexcept {
        auto* const self = static_cast<Impl*>(const_cast<void*>(transfer.data));
        self->finish_switch_to_fiber();
        self->m_caller = transfer.context;
        store_errno(self->m_saved_errno);

        FiberState terminal_state = FiberState::Completed;
        try {
            if (!self->m_record->cancellation_requested.load(std::memory_order_acquire) &&
                self->m_function) {
                self->m_function();
            }
        } catch (...) {
            // 这里只隔离用户代码意外抛出的异常。Fiber 挂起、取消和清理流程
            // 从不使用异常。
            std::lock_guard<std::mutex> lock(self->m_failure_mutex);
            self->m_failure = std::current_exception();
            terminal_state = FiberState::Failed;
        }
        self->m_function = {};
        // 错误收集器存放在 FiberLocal 里，会随 Cleanup 一起销毁；必须在清理
        // 之前抽干，否则本 G 收集的错误不再有机会上报。
        error::detail::DrainErrorScopeOnFiberExit();
        // Fiber-local 值属于逻辑 G，而不是 worker M。主体栈展开后、把控制权
        // 交回调用者前，执行这些值的析构函数。
        fiber_local::detail::Cleanup(self->m_owner);
        self->m_record->reason.store(SuspendReason::None, std::memory_order_release);
        self->m_record->state.store(terminal_state, std::memory_order_release);
        self->m_switch.store(
            (self->m_switch.load(std::memory_order_relaxed) & kClaimBit) |
                StateBits(terminal_state),
            std::memory_order_release);
        self->m_saved_errno = load_errno();

#if defined(GO2CPP_FIBER_ASAN)
        // 已完成的执行栈不会再次恢复；在调用者释放受保护分配前先丢弃 fake
        // stack。
        __sanitizer_start_switch_fiber(nullptr, self->m_asan_caller_bottom,
                                      self->m_asan_caller_size);
#endif
#if defined(GO2CPP_FIBER_TSAN)
        __tsan_switch_to_fiber(self->m_tsan_caller, 0);
#endif
        // 栈即将交还给调用者；在真正跳转前清掉，避免窗口期内 handler
        // 把调用者栈上的 fault 误判成这个已完成的 Fiber 栈。
        StoreGrowableStack(nullptr);
        JumpContextFast(self->m_caller, self, self->m_owner, nullptr);
        // 只有切换失败才会走到这里：m_caller 指向的上下文已失效（父
        // fiber 已完成/线程已退出），`SwitchToFiber` 什么都没做。此时
        // 本 fiber 的栈仍在脚下，不能 delete 自己；把控制权交还线程的
        // 根 fiber（调度循环），由它在 resume 返回处完成收尾。
#if defined(_WIN32)
        (void)detail::SwitchToThreadRoot();
#endif
        std::terminate();
    }

    /**
     * @brief 把已挂起的 Fiber 恢复执行，直到它再次挂起或运行结束。
     *
     * @return
     * - true：本次完整执行了一段，Fiber 已再次挂起或进入终态——调用方**必须**重新读取 `state()` 再决定后续；
     * - false：状态不允许（Running/终态/并发 resume）——调用方**不要**重试，这是 owner 生命周期契约被违反的信号。
     *
     * ## 定位
     * Fiber 执行流的**唯一恢复点**（用户 `Fiber::resume()` 与调度器 `resume_from_scheduler()` 共用这套热/慢路径）。
     * 写错会怎样：两个线程同时切进同一栈 → 栈与 errno 数据损坏；漏绑父级 → 取消链断裂，取消请求传不到子 Fiber。
     *
     * ## 步骤
     * step1. 一次 acquire load 读状态字。
     * step2. 检查可增长栈所需的 TLS 前提。
     * step3. 快路径：Suspended + 无 claim + 父级匹配则直接切换。
     * step4. 否则走慢路径，做并发检测与父级绑定。
     * step5. 契约：并发 resume 直接失败，不排队。
     *
     * ## 并发/失败语义
     * - 调用约束：同一 Fiber 的调用必须串行；只能在 owner 存活期内调用。
     * - 原子性：状态与 claim 位打包在 `m_switch` 一个字里，用 acquire/release 发布。
     * - 失败语义：noexcept；失败时不做任何状态修改，Fiber 保持原状。
     * - 不变量：返回 true 时当前线程一定从该 Fiber 的上下文中切回，且 errno 已按线程恢复。
     */
    GO2CPP_FIBER_HOT bool resume() noexcept {
        // step1: 一次 acquire load 取 `kStateMask|kClaimBit` 打包字，未竞争时不再付 lock cmpxchg。
        // step2: 可增长栈要求当前线程已装备用信号栈（TLS 缓存，每线程只安装一次），不满足就不进快路径。
        // step3: 状态为 Suspended、无并发 claim、父级就是当前 Fiber 时走 resume_fast，跳过 claim CAS 与两次 acquire load。
        // step4: 条件不满足交给 resume_slow：负责并发检测（Running 可见即失败）、父级绑定与状态发布。
        // step5: 同一 Fiber 的 resume 必须串行，本函数不排队第二个 resume，而是直接拒绝。
        // 热路径（顺序 resume 的稳态）：已挂起、没有并发 resume 在飞、
        // 调用者就是首次绑定的父级。三个条件都只要普通 load。
        //
        // 原实现每轮先做一次 lock cmpxchg 抢 claim（未竞争也要约 4~5ns），
        // 再在 bind_caller 里做两次 acquire load。这里把并发检测交给状态
        // 发布本身：Running 一旦可见，第二个 resume 就会在状态检查处返回
        // false（契约要求同一 Fiber 的 resume 串行，见 Fiber 类注释）。
        // 销毁路径（FIBER-02）仍然使用 claim 位 + 有界等待。
        Fiber* current_fiber = LoadCurrentFiber();
        const std::uint32_t word = m_switch.load(std::memory_order_acquire);
        // 可增长栈要求当前线程已装备用信号栈；状态缓存在 TLS，未命中时
        // 交给通用路径安装（每线程只发生一次）。
#if defined(GO2CPP_FIBER_GROWABLE_STACK)
        const bool growable_ready =
            !m_stack_growable_active || t_growable_support_state == 1;
#else
        const bool growable_ready = true;
#endif
        if (GO2CPP_FIBER_LIKELY(
                (word & (kStateMask | kClaimBit)) ==
                    StateBits(FiberState::Suspended) &&
                growable_ready)) {
            Fiber* const caller = current_fiber;
            // 不再单独读 m_parent_bound：任何非 Ready 的 Fiber 都已在首次
            // resume 时绑定过父级（m_parent 固定），这里比较父指针即可。
            if (GO2CPP_FIBER_LIKELY(
                    caller != m_owner &&
                    m_parent.load(std::memory_order_relaxed) == caller)) {
                return resume_fast(word | kClaimBit, caller, false,
                                  current_fiber);
            }
        }
        return resume_slow(true, false, true, current_fiber);
    }

    GO2CPP_FIBER_HOT bool resume_from_scheduler_impl(
        Fiber*& current_fiber) noexcept {
        // 调度器已经通过 Task 的 execution claim 串行化恢复，并在迁移到
        // 新 M 时显式发布执行绑定；热路径不再抢 claim，也不重复更新
        // FiberRecord 的 last_thread 元数据。首次进入仍校验父级。
        if (!m_scheduler_parent_bound) {
            if (!bind_caller(current_fiber)) {
                return false;
            }
            m_scheduler_parent_bound = true;
#if defined(_WIN32) && !defined(GO2CPP_FIBER_BACKEND_ASM)
            // native 后端（CreateFiber）的上下文块只能在创建它的线程上
            // SwitchToFiber：跨线程时或静默 NO-OP、或切进别人的栈
            // （0xC0000005）。但调度器的 GMP 语义允许 G 迁移，两者冲突的
            // 结果是「G 被别的 M 取到 -> 这里判 Failed」，一个只做 yield 的
            // 任务会在 >=2 个 M 下随机失败。
            //
            // 修法：首次受管恢复时把 G 钉到当前 M。此后调度器的
            // locked_elsewhere()/redirect_locked() 只会把该 G 投回这个 M 的
            // 定向槽，跨线程恢复从「运行时随机失败」变成「不会被尝试」，
            // 而 pinned_redirects 指标让这一平台约束可观测。
            // asm 后端不进入此分支：它只保存/恢复寄存器，天生支持迁移。
            if (s_main_execution.machine_id != 0) {
                m_record->locked_machine.store(s_main_execution.machine_id,
                                               std::memory_order_release);
            }
#endif
        }
        // 调度器已串行化同一个 G：已挂起且本线程可增长栈就绪时走热路径，
        // 不再重新校验父级，也不付通用路径的循环与额外状态读。
        const std::uint32_t word = m_switch.load(std::memory_order_acquire);
#if defined(GO2CPP_FIBER_GROWABLE_STACK)
        const bool growable_ready =
            !m_stack_growable_active || t_growable_support_state == 1;
#else
        const bool growable_ready = true;
#endif
        if (GO2CPP_FIBER_LIKELY(
                (word & (kStateMask | kClaimBit)) ==
                    StateBits(FiberState::Suspended) &&
                growable_ready)) {
            return resume_fast(word | kClaimBit, current_fiber, true,
                              current_fiber);
        }
        return resume_locked(false, true, true, current_fiber);
    }

    /// @brief 普通线程/测试入口：调用者取自线程 TLS。
    GO2CPP_FIBER_HOT bool resume_from_scheduler() noexcept {
        Fiber* current_fiber = LoadCurrentFiber();
        return resume_from_scheduler_impl(current_fiber);
    }

    /// @brief 调度器 worker 热路径入口：调用者取自
    ///        WorkerContext.current，不再读 TLS。
    GO2CPP_FIBER_HOT bool resume_from_scheduler(
        WorkerContext& worker) noexcept {
        Fiber*& current_fiber = worker.current;
        return resume_from_scheduler_impl(current_fiber);
    }

    // 首次进入时固定直接父 Fiber；之后只能由同一个父级恢复。
    // 父链的可观测信息放在共享记录中，真正恢复仍验证父对象存活。
    // 先复制父记录，再写入本 Fiber，避免同时锁两个 Fiber 的记录而形成
    // 反向锁序；这样错误的并发 resume 会返回失败而不是制造死锁。
    bool bind_caller(Fiber* caller) noexcept {
        if (caller == m_owner) {
            return false;
        }

        // 快速路径（同一父级的后续 resume）：父链在首次绑定时固定，之后
        // 不再变化，因此不必每次 resume 都重复「两次 mutex + shared_ptr
        // 原子引用计数 + 父记录拷贝」。用户态 `Fiber::resume()` 的每一次
        // 恢复都会走到这里，这是它与调度器热路径之间最大的差距。
        //
        // 可见性：写侧在 resume claim 与 m_metadata_mutex 保护下完成，
        // 并以 release 发布 m_parent_bound；这里用 acquire 读 bound，
        // 保证读到 true 时 m_parent 已是最终值。
        if (m_parent_bound.load(std::memory_order_acquire)) {
            return m_parent.load(std::memory_order_relaxed) == caller;
        }


        std::shared_ptr<FiberRecord> parent_record;
        {
            std::lock_guard<std::mutex> lock(m_metadata_mutex);
            if (!m_parent_bound.load(std::memory_order_relaxed)) {
                m_parent.store(caller, std::memory_order_relaxed);
                m_parent_bound.store(true, std::memory_order_release);
            } else if (m_parent.load(std::memory_order_relaxed) != caller) {
                return false;
            }
            parent_record = caller == nullptr ? nullptr : caller->m_impl->m_record;
        }

        std::size_t depth = 1U;
        std::uint64_t parent_id = 0;
        FiberExecutionBinding execution{};
        if (parent_record != nullptr) {
            std::lock_guard<std::mutex> parent_lock(parent_record->mutex);
            if (!parent_record->alive.load(std::memory_order_acquire)) {
                return false;
            }
            depth = parent_record->depth + 1U;
            parent_id = parent_record->id;
            execution = parent_record->execution;
        } else {
            std::lock_guard<std::mutex> record_lock(m_record->mutex);
            execution = m_record->execution;
            if (!execution.managed) {
                execution = s_main_execution;
            }
        }

        std::lock_guard<std::mutex> lock(m_metadata_mutex);
        if (m_parent.load(std::memory_order_relaxed) != caller) {
            return false;
        }
        std::lock_guard<std::mutex> record_lock(m_record->mutex);
        m_record->parent = std::move(parent_record);
        m_record->depth = depth;
        m_record->active_parent_id = parent_id;
        m_record->execution = execution;
        m_record->last_thread = std::this_thread::get_id();
        return true;
    }

    /// @brief 热路径切换：调用方已确认「Suspended + 无 claim + 父级匹配」。
    /// @details 只做一次栈切换与必要的 TLS/errno 收尾；调度器 park 的父链
    ///          传播在冷路径里处理（普通 Suspend 的传播位恒为 0）。
    GO2CPP_FIBER_HOT GO2CPP_FIBER_ALWAYS_INLINE bool resume_fast(
        std::uint32_t word, Fiber* const original_caller, bool scheduler_fast,
        Fiber*& current_fiber) noexcept {
        FiberStack* const previous_growable = LoadGrowableStack();
        for (;;) {
            const std::uint32_t after = switch_to_fiber(
                word, original_caller, previous_growable, !scheduler_fast,
                current_fiber);
            if (GO2CPP_FIBER_LIKELY((after & kPropagateBit) == 0)) {
                m_switch.store(after & ~kClaimBit, std::memory_order_release);
                return true;
            }
            // 调度器级挂起：沿直接父链传播（只有嵌套 Fiber 才进入）。
            Fiber* const parent = m_parent.load(std::memory_order_acquire);
            if (parent == nullptr) {
                m_switch.store(after & ~kClaimBit, std::memory_order_release);
                return true;
            }
            if (!suspend_parent(parent, original_caller, current_fiber)) {
                return false;
            }
            word = m_switch.load(std::memory_order_acquire);
            SetCurrentFiber(current_fiber, m_owner);
        }
    }

    /// @brief 通用恢复路径：首次进入、需要绑定父级，或状态不满足热路径。
    /// @param release_claim 析构方（已持 claim）调用时传 false，收尾不释放。
    bool resume_slow(bool validate_caller, bool scheduler_fast,
                     bool release_claim, Fiber*& current_fiber) noexcept {
        if (validate_caller && !bind_caller(current_fiber)) {
            return false;
        }
        Fiber* const original_caller = current_fiber;
        FiberStack* const previous_growable = LoadGrowableStack();
        // claim 位只在第一轮检查：进入后由本帧持有，父链传播的后续轮次
        // 会带着它重新切入，不能把它当成「另一个 resume 正在收尾」。
        bool first_round = true;
        for (;;) {
            const std::uint32_t word =
                m_switch.load(std::memory_order_acquire);
            const FiberState current = StateOf(word);
            if ((current != FiberState::Ready &&
                 current != FiberState::Suspended) ||
                (release_claim && first_round &&
                 (word & kClaimBit) != 0)) {
                // Running（并发 resume）/ 终态 / 另一个 resume 正在收尾。
                SetCurrentFiber(current_fiber, original_caller);
                StoreGrowableStack(previous_growable);
                return false;
            }
            first_round = false;
            if (current == FiberState::Ready && m_context == nullptr &&
                !initialize_context()) {
                SetCurrentFiber(current_fiber, original_caller);
                StoreGrowableStack(previous_growable);
                return false;
            }
            if (m_context == nullptr) {
                SetCurrentFiber(current_fiber, original_caller);
                StoreGrowableStack(previous_growable);
                return false;
            }
            if (m_stack_hot != nullptr && !ensure_growable_thread_support()) {
                m_record->state.store(FiberState::Failed,
                                      std::memory_order_release);
                m_switch.store(StateBits(FiberState::Failed),
                               std::memory_order_release);
                SetCurrentFiber(current_fiber, original_caller);
                StoreGrowableStack(previous_growable);
                return false;
            }
            const std::uint32_t after = switch_to_fiber(
                word | kClaimBit, original_caller, previous_growable,
                !scheduler_fast, current_fiber);
            if ((after & kPropagateBit) == 0) {
                if (release_claim) {
                    m_switch.store(after & ~kClaimBit,
                                   std::memory_order_release);
                }
                return true;
            }
            Fiber* const parent = m_parent.load(std::memory_order_acquire);
            if (parent == nullptr) {
                if (release_claim) {
                    m_switch.store(after & ~kClaimBit,
                                   std::memory_order_release);
                }
                return true;
            }
            if (!suspend_parent(parent, original_caller, current_fiber)) {
                return false;
            }
            SetCurrentFiber(current_fiber, m_owner);
        }
    }

    /**
     * @brief 切换到本 Fiber 执行，直到它挂起/结束再返回调用者（唯一栈切换点）。
     *
     * @param validate_caller 是否校验「调用者确实是本 Fiber 的父级」。
     * @param scheduler_fast 调度器热路径：完成时不立即归还受保护栈。
     * @param release_claim 收尾是否释放 claim 位（析构方传 false）。
     */
    bool resume_locked(bool validate_caller, bool scheduler_fast,
                       bool release_claim, Fiber*& current_fiber) noexcept {
        return resume_slow(validate_caller, scheduler_fast, release_claim,
                           current_fiber);
    }

    /// @brief 调度器挂起沿直接父链传播：把父 Fiber 也挂起（跳到祖父）。
    /// @return true 表示父级已恢复，调用方应重新切入本 Fiber 继续执行；
    ///         false 表示父级不可恢复（本 Fiber 已被标记 Failed）。
    GO2CPP_FIBER_NOINLINE bool suspend_parent(
        Fiber* parent, Fiber* const original_caller,
        Fiber*& current_fiber) noexcept {
        const SuspendReason reason =
            m_record->reason.load(std::memory_order_acquire);
        const auto parent_record = m_record->parent;
        if (parent_record != nullptr &&
            parent_record->alive.load(std::memory_order_acquire) &&
            parent->m_impl->suspend(reason, true)) {
            return true;
        }
        abandon_suspended("nested Fiber parent is not resumable");
        SetCurrentFiber(current_fiber, original_caller);
        return false;
    }

    /// @brief 发布 Running 并完成一次「切进本 Fiber」的往返。
    /// @return 切回后的状态字（含本 Fiber 在挂起/结束时写入的传播位）。
    /// @details 所有热字段都在同一个 64B 行内：状态字、owner、两个上下文、
    ///          父级、errno、栈指针。跳转后只读一次状态字，原来这里要读
    ///          三次（next / returned_state / after_jump）。
    GO2CPP_FIBER_HOT GO2CPP_FIBER_ALWAYS_INLINE std::uint32_t switch_to_fiber(
        std::uint32_t word, Fiber* const original_caller,
        FiberStack* const previous_growable, bool release_stack,
        Fiber*& current_fiber) noexcept {
        m_switch.store((word & kClaimBit) | StateBits(FiberState::Running),
                       std::memory_order_relaxed);
        m_record->state.store(FiberState::Running,
                              std::memory_order_release);

        // M 亲和：只有调度器 worker（machine != 0）才记录；普通线程的
        // 直接 resume 不付这条 TLS 读以外的代价。
        const std::uint64_t resume_machine = s_main_execution.machine_id;
        if (GO2CPP_FIBER_UNLIKELY(resume_machine != 0)) {
            record_affinity(resume_machine);
        }
        const int caller_errno = swap_errno(m_saved_errno);
        // 显式槽先指向目标 Fiber；线程可见的 Current() 由
        // JumpContextFast 在真正跳转前发布（to != nullptr 时）。
        current_fiber = m_owner;
        // 线程记录：TLS 缓存哈希，只有真的换了线程才加锁写记录。
        std::size_t thread_hash = t_thread_hash;
        if (GO2CPP_FIBER_UNLIKELY(thread_hash == 0)) {
            thread_hash = InitThreadHash();
        }
        if (GO2CPP_FIBER_UNLIKELY(
                thread_hash != m_last_resume_thread_hash.load(
                                   std::memory_order_relaxed))) {
#if defined(_WIN32) && !defined(GO2CPP_FIBER_BACKEND_ASM)
            // Windows：fiber 的上下文只能在创建它的线程上切换。
            // 跨线程恢复必须在这里拒绝——切进去会踩另一线程的栈
            // （实测 0xC0000005），或者被系统静默忽略（NO-OP）后让
            // 调用方在错误的栈上继续执行。
            if (m_context_thread_hash != 0 &&
                thread_hash != m_context_thread_hash) {
                mark_context_switch_aborted(
                    "fiber context cannot be resumed on another thread");
                SetCurrentFiber(current_fiber, original_caller);
                StoreGrowableStack(previous_growable);
                store_errno(caller_errno);
                return StateBits(FiberState::Failed);
            }
#endif
            update_last_thread(thread_hash);
        }
        StoreGrowableStack(m_stack_hot);

        detail::Transfer transfer{};
#if defined(GO2CPP_FIBER_ASAN)
        void* caller_fake_stack = nullptr;
        __sanitizer_start_switch_fiber(&caller_fake_stack, m_stack->bottom(),
                                      m_stack->usable_size());
#endif
#if defined(GO2CPP_FIBER_TSAN)
        m_tsan_caller = __tsan_get_current_fiber();
        __tsan_switch_to_fiber(m_tsan_fiber, 0);
#endif
        transfer = JumpContextFast(m_context, this, original_caller,
                                   m_owner);
        // 切回调用者后立即恢复栈边界；随后 m_stack 可能被释放。
        StoreGrowableStack(previous_growable);

        if (GO2CPP_FIBER_UNLIKELY(transfer.context == nullptr &&
                                  transfer.data == nullptr)) {
          // 后端明确表示「切换没有发生」。仍然把自己当成挂起就是灾难：
          // 恢复侧收不到任何信号，本线程会在错误的栈上继续执行。
          mark_context_switch_aborted(
              "fiber context switch did not happen");
          SetCurrentFiber(current_fiber, original_caller);
          store_errno(caller_errno);
          return StateBits(FiberState::Failed);
        }

        const std::uint32_t after = m_switch.load(std::memory_order_acquire);
        const FiberState state = StateOf(after);
#if defined(GO2CPP_FIBER_ASAN)
        __sanitizer_finish_switch_fiber(caller_fake_stack, nullptr, nullptr);
#endif
        if (state == FiberState::Completed || state == FiberState::Failed) {
            // entry() 已经展开全部用户栈帧，上下文不再可恢复。
            // 必须先归还后端句柄：Windows 的 CreateFiber 分配了独立栈，
            // 直接置空会泄漏（实测 go2cpp_tests 泄漏到 CreateFiber 报
            // ERROR_NO_SYSTEM_RESOURCES=1455，之后全部协程路径失效）。
            ReleaseFiberContext(m_context);
            m_context = nullptr;
            m_stack_hot = nullptr;
            m_stack_growable_active = false;
            if (release_stack) {
                // 立即把受保护栈放回缓存，避免突发负载每个 Fiber 重新映射。
                m_stack.reset();
            }
        } else {
            m_context = transfer.context;
        }
        SetCurrentFiber(current_fiber, state == FiberState::Running
                                            ? m_owner
                                            : original_caller);
        store_errno(caller_errno);
        return after;
    }

    /// @brief 记录本次 resume 的 M/P 落点（受管路径专用）。
    /// @details 单写者：只有当前执行线程会写这些计数，读侧是诊断快照；
    ///          原来用 exchange/fetch_add（两条 lock 前缀，实测每次约
    ///          4ns），改成普通 load/store 后语义不变。
    GO2CPP_FIBER_NOINLINE void record_affinity(std::uint64_t machine) noexcept {
        const std::uint64_t previous =
            m_record->affinity_machine.load(std::memory_order_relaxed);
        if (previous == machine) {
            m_record->affinity_hits.store(
                m_record->affinity_hits.load(std::memory_order_relaxed) + 1U,
                std::memory_order_relaxed);
        } else {
            m_record->affinity_machine.store(machine,
                                             std::memory_order_relaxed);
            if (previous != 0) {
                m_record->affinity_migrations.store(
                    m_record->affinity_migrations.load(
                        std::memory_order_relaxed) +
                        1U,
                    std::memory_order_relaxed);
            } else {
                m_record->affinity_hits.store(
                    m_record->affinity_hits.load(std::memory_order_relaxed) +
                        1U,
                    std::memory_order_relaxed);
            }
        }
        m_record->affinity_processor.store(s_main_execution.processor_id,
                                          std::memory_order_relaxed);
    }

    /// @brief 跨线程恢复时刷新 FiberRecord::last_thread（冷路径）。
    GO2CPP_FIBER_NOINLINE void update_last_thread(std::size_t thread_hash) noexcept {
        std::lock_guard<std::mutex> lock(m_metadata_mutex);
        m_record->last_thread = std::this_thread::get_id();
        m_last_resume_thread_hash.store(thread_hash,
                                        std::memory_order_relaxed);
    }

    GO2CPP_FIBER_HOT GO2CPP_FIBER_ALWAYS_INLINE bool suspend(
        SuspendReason reason, bool propagate) noexcept {
        if (reason == SuspendReason::None) {
            return false;
        }
        const std::uint32_t word = m_switch.load(std::memory_order_acquire);
        if (StateOf(word) != FiberState::Running) {
            return false;
        }
        m_saved_errno = load_errno();
        // 一个 store 同时发布「挂起状态 + 保留 claim + 传播位」。恢复侧的
        // switch_to_fiber 会把它改回 Running 并清掉传播位，因此这里不需要
        // 再单独写 reason/propagate/state 三个原子。
        m_switch.store((word & kClaimBit) |
                           StateBits(FiberState::Suspended) |
                           (propagate ? kPropagateBit : 0U),
                       std::memory_order_release);
        FiberRecord* const record = m_record.get();
        record->reason.store(reason, std::memory_order_release);
        record->state.store(FiberState::Suspended,
                            std::memory_order_release);

#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
        // park 是死锁分析的关键锚点：全量捕获线程栈与 Fiber 父链。
        // 事件只写入事件环，不改变挂起/恢复语义；任何异常都被吞掉，
        // 不能让诊断代码破坏 noexcept 的上下文切换。
        try {
            const std::uint64_t actor =
                m_debug_gid.load(std::memory_order_relaxed);
            go2cpp::debug::ResourceEventRecord event;
            event.code = go2cpp::debug::SchedEventCode::kParkCaptured;
            event.actor_gid = actor;
            event.arg2 = static_cast<std::uint64_t>(reason);
            event.result = go2cpp::debug::ResourceResult::kBlocked;
            event.chain_id = go2cpp::debug::CaptureFiberChainForResource(actor, true);
            go2cpp::debug::RecordResourceEvent(event);
        } catch (...) {
        }
#endif

#if defined(GO2CPP_FIBER_ASAN)
        __sanitizer_start_switch_fiber(&m_asan_fake_stack, m_asan_caller_bottom,
                                      m_asan_caller_size);
#endif
#if defined(GO2CPP_FIBER_TSAN)
        __tsan_switch_to_fiber(m_tsan_caller, 0);
#endif
        // 挂起后执行流回到调用者的 resume 收尾；在跳转前清 TLS，避免
        // 调用者栈上的 fault 被误判为本 Fiber 的栈增长。
        StoreGrowableStack(nullptr);
        const detail::Transfer transfer =
            JumpContextFast(m_caller, this, m_owner, nullptr);
        if (GO2CPP_FIBER_UNLIKELY(transfer.context == nullptr &&
                                  transfer.data == nullptr)) {
          // 没能切回调用者：把本次挂起撤回为 Failed，并把控制权交还
          // 线程根 fiber；绝不能假装挂起成功继续执行。
          mark_context_switch_aborted(
              "fiber suspend could not reach caller");
#if defined(_WIN32)
          (void)detail::SwitchToThreadRoot();
#endif
          std::terminate();
        }
        finish_switch_to_fiber();
        m_caller = transfer.context;
        return true;
    }


    GO2CPP_FIBER_HOT void finish_switch_to_fiber() noexcept {
        // 迁移到新 M 后，resume_locked 在跳转前已设置过；这里再设置一次，
        // 覆盖 entry() 首次进入和 suspend() 返回后的两条路径。
        StoreGrowableStack(m_stack_hot);
#if defined(GO2CPP_FIBER_ASAN)
        // 迁移后这些输出描述的是当前恢复 Fiber 的新 OS 线程，而不是上次
        // 挂起该 Fiber 的线程。
        __sanitizer_finish_switch_fiber(m_asan_fake_stack, &m_asan_caller_bottom,
                                       &m_asan_caller_size);
#endif
    }

    GO2CPP_FIBER_NOINLINE bool initialize_context() noexcept {
        try {
            // FiberBin 复用时栈保留在 Fiber 上：布局一致就复位增长区后直接
            // 重建上下文；不一致才丢弃重取。调度器默认参数固定，正常路径
            // 总是命中，一次任务切换因此不再触碰任何系统调用。
            if (m_stack != nullptr) {
                const std::size_t expected = FiberStack::expected_reserve(
                    m_stack_size, m_stack_reserve_size, m_stack_growable);
                if (m_stack->usable_size() != m_stack_size ||
                    m_stack->reserve_size() != expected ||
                    !m_stack->prepare_reuse()) {
                    m_stack.reset();
                }
            }
            if (m_stack == nullptr) {
                m_stack = std::make_unique<FiberStack>(
                    m_stack_size, m_stack_reserve_size, m_stack_growable);
            }
            m_context = detail::MakeContext(const_cast<void*>(m_stack->bottom()),
                                            m_stack->usable_size(), &Impl::entry);
            if (m_context == nullptr) {
                // 后端在栈容量不足（放不下初始帧 + 16 字节对齐余量）时
                // 返回空句柄（契约见 detail/context_backend.hpp "创建失败
                // 返回空句柄"）。继续带 nullptr 上下文 resume 会以 rsp=0
                // 崩溃，因此必须在这里变成 Failed（外层 catch 记录失败）。
                throw std::logic_error(
                    "Fiber context creation failed: stack too small");
            }
#if defined(_WIN32)
            // 记录「这个上下文属于哪个线程」：Windows 只能在创建线程上
            // 恢复它（见 m_context_thread_hash 的注释）。
            m_context_thread_hash = InitThreadHash();
#endif
            // 固化一次「实际是否按需增长」；resume/suspend 热路径不再解引用
            // unique_ptr 调用 growable()。
            m_stack_growable_active = m_stack->growable();
            // 热路径直接用这个指针写 TLS，不再解引用 unique_ptr。
            m_stack_hot =
                m_stack_growable_active ? m_stack.get() : nullptr;
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
            {
                std::lock_guard<std::mutex> lock(m_record->mutex);
                m_record->stack_low = reinterpret_cast<std::uintptr_t>(
                    m_stack->growth_base());
                m_record->stack_high = reinterpret_cast<std::uintptr_t>(
                    m_stack->growth_top());
                m_record->stack_known = true;
            }
#endif
            return true;
        } catch (...) {
            std::lock_guard<std::mutex> lock(m_failure_mutex);
            m_failure = std::current_exception();
            m_record->state.store(FiberState::Failed, std::memory_order_release);
            m_switch.store((m_switch.load(std::memory_order_relaxed) &
                            kClaimBit) |
                               StateBits(FiberState::Failed),
                           std::memory_order_release);
            return false;
        }
    }

    // ------------------------------------------------------------------
    // 切换热字段：一次 resume↔suspend 往返只触碰这一行（64B 对齐）。
    // 重排前 owner/状态/上下文/父级/errno 分散在约 220 字节内，一次往返
    // 要访问 3~4 个缓存行；现在整条热路径只有 1 行（record 指针另起一行）。
    // ------------------------------------------------------------------
    /// @brief 打包状态字（状态 + claim + 传播位），见上面的常量。
    alignas(64) std::atomic<std::uint32_t> m_switch{
        StateBits(FiberState::Ready)};
    /// @brief 反向指针（Impl 属于 Fiber）；trampoline 靠它从栈入口找回句柄。
    Fiber* m_owner;
    /// @brief 当前 Fiber 的上下文；首次 resume 前为 nullptr，结束后清空。
    detail::Context m_context{nullptr};
    /// @brief 切换前的调用方上下文；Suspend 时切回它。
    detail::Context m_caller{nullptr};
    /// @brief 创建当前上下文的线程哈希（仅 Windows 使用）。
    /// @details Windows 的 fiber 数据块与创建它的线程绑定，跨线程
    /// `SwitchToFiber` 是未定义行为（实测：静默 NO-OP，或切进另一线程的
    /// 栈后 0xC0000005）。resume 前用它校验线程归属。
    std::size_t m_context_thread_hash{0};
    /// @brief 嵌套 Fiber 的父指针（手工父子链）；顶层为 nullptr。
    /// @details 只在首次 resume 时由 `bind_caller` 写入，热路径用 relaxed
    ///          读它跳过重复的加锁父链刷新。
    std::atomic<Fiber*> m_parent{nullptr};
    /// @brief 进入 Fiber 时保存的 errno；切回调用方时恢复，避免污染对方。
    int m_saved_errno{0};
    /// @brief 本次栈实际是否按需增长（initialize_context 时从 FiberStack 固化）。
    bool m_stack_growable_active{false};
    /// @brief Scheduler 父链是否已绑定；绑定后不允许跨父级恢复。
    bool m_scheduler_parent_bound{false};
    /// @brief 父链是否已绑定；未绑定时的挂起会被标记 Failed（防跳错栈）。
    std::atomic<bool> m_parent_bound{false};
    /// @brief 上次 resume 所在线程的哈希；用于检测跨线程恢复（诊断与断言）。
    std::atomic<std::size_t> m_last_resume_thread_hash{0};
    /// @brief 可增长栈的原始指针（热路径直接写 TLS，避免解引用 unique_ptr）。
    FiberStack* m_stack_hot{nullptr};

    /// @brief 全局单调 Fiber Id；供 FiberRecord 与诊断使用，reset 时换成新 Id。
    std::uint64_t m_id;
    /// @brief 与外部观察者共享的元数据（状态/父链/时间戳）；快照跨线程读它。
    std::shared_ptr<FiberRecord> m_record;
    /// @brief 最近一次执行绑定的 G 编号（仅调试事件用；无锁快照）。
    std::atomic<std::uint64_t> m_debug_gid{0};
    /// @brief Fiber 主体；`reset_for_scheduler` 会替换成新提交的可调用对象。
    Function m_function;
    /// @brief 规范化后的初始提交量（页对齐，见 normalize_stack_size）。
    std::size_t m_stack_size;
    /// @brief 预留虚拟地址大小；0 表示使用 Fiber::DefaultStackReserveSize()。
    std::size_t m_stack_reserve_size{0};
    /// @brief 是否请求按需增长；实际是否增长还受环境变量/后端能力约束。
    bool m_stack_growable{true};
    /// @brief 独立栈（FiberStack 内部走池化）；Fiber 结束后由 resume_locked 清空，
    ///        非空表示仍在活动 —— reset_for_scheduler 会据此拒绝重绑定。
    std::unique_ptr<FiberStack> m_stack;
    /// @brief 保护元数据拷贝（快照/父链读写）；与 m_failure_mutex 分开，避免锁嵌套。
    mutable std::mutex m_metadata_mutex;
    /// @brief 保护 m_failure；initialize_context/entry 捕获异常时写入。
    mutable std::mutex m_failure_mutex;
    /// @brief Fiber 内抛出的异常；由 resume 重新抛给调用方。
    std::exception_ptr m_failure;
#if defined(GO2CPP_FIBER_ASAN)
    void* m_asan_fake_stack{nullptr};
    const void* m_asan_caller_bottom{nullptr};
    std::size_t m_asan_caller_size{0};
#endif
#if defined(GO2CPP_FIBER_TSAN)
    void* m_tsan_fiber{nullptr};
    void* m_tsan_caller{nullptr};
#endif
#if defined(GO2CPP_MIGRATION_API) && GO2CPP_MIGRATION_API
    /// @brief 是否显式开启迁移等待路径（Channel 阻塞收发据此分流）。
    std::atomic<bool> m_migration_enabled{false};
    /// @brief 当前是否登记了一次可迁移的通道等待。
    std::atomic<bool> m_migration_wait_active{false};
    /// @brief 等待中的通道（非拥有指针，仅在挂起期间有效）。
    ChannelMigrationBase* m_migration_channel{nullptr};
    /// @brief 等待节点地址（PendingRecv*，仅用于导出校验）。
    void* m_migration_node{nullptr};
    /// @brief 等待方栈上的 shared_ptr 槽地址（导出为栈内偏移）。
    const void* m_migration_pending_slot{nullptr};
    /// @brief 等待方向：1=recv 2=send。
    std::uint32_t m_migration_kind{0};
#endif
};

Fiber::Fiber(Function function, std::size_t stack_size,
             std::size_t stack_reserve_size, bool stack_growable)
    : m_impl(std::make_unique<Impl>(this, std::move(function), stack_size,
                                   stack_reserve_size, stack_growable)) {}

/**
 * @brief 为调度器取一个可复用的 Fiber（本线程池优先，池空则新建）。
 *
 * @param function [in] 新 Fiber 的主体——所有权移交给本函数（move）；空可调用对象执行时被跳过。
 * @param stack_size [in] 栈大小（字节）——0 表示沿用默认；超出平台限制由 Impl 抛异常。
 * @param bin_capacity [in] 每线程池容量（个数）——0 表示默认 32；上限 4096，超过按上限钳制。
 * @param stack_reserve_size [in] 可增长栈保留区大小（字节）——0 表示平台默认。
 * @param stack_growable [in] 是否启用可增长栈——true 时首次 resume 需装备用信号栈。
 *
 * @return 非空 unique_ptr——调用方拥有所有权，用完后必须交回 `RecycleForScheduler` 或让其析构；**不要**直接 delete。
 *
 * ## 定位
 * 调度器创建 Fiber 的**唯一分配点**，也是「复用失败不污染池」的守门人。写错会怎样：重绑定失败的对象被放回池 →
 * 下一个 G 继承脏状态（父记录/栈标记）；容量无界 → 池只增不减。
 *
 * ## 步骤
 * step1. 容量钳制（默认值、上限、槽数三重限制）。
 * step2. 池非空则 LIFO 取栈顶对象。
 * step3. 重绑定闭包与栈参数，失败即丢弃该对象。
 * step4. 池空时新建。
 *
 * ## 并发/失败语义
 * - 调用约束：只能在目标线程上调用（池是 thread_local）。
 * - 原子性：无跨线程共享状态，不需要锁。
 * - 失败语义：重绑定异常被吞掉并回退到新建；新建失败时异常向调用方传播。
 * - 不变量：返回的对象一定已完成重置，可直接 resume。
 */
std::unique_ptr<Fiber> Fiber::AcquireForScheduler(
    Function function, std::size_t stack_size, std::size_t bin_capacity,
    std::size_t stack_reserve_size, bool stack_growable) {
    // step1: bin_capacity=0 取默认 32，上限 kMaxFiberBinCapacity，再受定长槽 FiberBin::kSlots 限制。
    // step2: 本线程 FiberBin 非空时弹栈顶（LIFO 复用最近释放的栈，保留缓存热度与已映射页）。
    // step3: reset_for_scheduler 重置闭包、栈尺寸与可增长标志；抛出时丢弃该对象走新构造，绝不把状态不明的 Fiber 放回池。
    // step4: 池空时 make_unique 新建（首次运行才真正建栈）。
    const auto capacity = std::min(
        kMaxFiberBinCapacity,
        bin_capacity == 0 ? kDefaultFiberBinCapacity : bin_capacity);
    const std::size_t slots = std::min(capacity, FiberBin::kSlots);
    FiberBin& bin = ThreadFiberBin();
    if (slots != 0 && bin.count != 0) {
        auto fiber =
            std::move(bin.entries[--bin.count]);
        try {
            fiber->m_impl->reset_for_scheduler(
                std::move(function), stack_size, stack_reserve_size,
                stack_growable);
            return fiber;
        } catch (...) {
            // 重绑定失败时销毁该对象并走普通构造路径。失败不会把
            // 一个状态不明的 Fiber 再次放回池中。
        }
    }
    return std::make_unique<Fiber>(std::move(function), stack_size,
                                   stack_reserve_size, stack_growable);
}

/**
 * @brief 回收一个已结束的 Fiber：能缓存就入本线程池，否则析构。
 *
 * @param fiber [in] 待回收对象——所有权移交给本函数；nullptr 直接返回。
 * @param bin_capacity [in] 池容量（个数）——0 表示默认 32；上限 4096。
 *
 * @return 无返回值（void，noexcept）——调用方交出所有权后**不得**再访问该指针。
 *
 * ## 定位
 * Fiber 回收的**唯一入口**，决定对象留在池里还是析构。写错会怎样：嵌套子 Fiber 仍持有 parent 记录时复用，
 * 下一个 G 会看到上一个 G 的取消链与栈元数据（跨任务污染 + 取消误触发）。
 *
 * ## 步骤
 * step1. 空指针返回。
 * step2. 容量钳制。
 * step3. 准入判定（终态 / 非当前执行 / 记录独占）。
 * step4. 槽未满则移动入池。
 * step5. 槽满则析构，栈仍由栈缓存回收。
 *
 * ## 并发/失败语义
 * - 调用约束：只能在 Fiber 所属线程上调用（池是 thread_local）。
 * - 原子性：状态与引用计数读取是 acquire load；入池本身无锁（单线程）。
 * - 失败语义：noexcept；任何不满足准入的情况都只是「不缓存」，不影响正确性。
 * - 不变量：被缓存的 Fiber 一定是 Completed/Failed 且无外部引用。
 */
void Fiber::RecycleForScheduler(std::unique_ptr<Fiber> fiber,
                                std::size_t bin_capacity) noexcept {
    // step1: 空指针直接返回（noexcept，不做任何清理假设）。
    // step2: 容量钳制规则与 AcquireForScheduler 一致，capacity==0 表示关闭缓存。
    // step3: 只有 Completed/Failed、不是当前正在执行的 Fiber、且 m_record 引用计数为 1 才可回收；嵌套子 Fiber 仍持有 parent 时复用会污染下一项任务。
    // step4: 在定长槽内联存放，count 未满就把 unique_ptr 移入槽位，全程零堆分配。
    // step5: 槽满时 unique_ptr 析构该 Fiber，栈仍由 FiberStack 的栈缓存回收。
    if (!fiber) {
        return;
    }
    const auto capacity = std::min(
        kMaxFiberBinCapacity,
        bin_capacity == 0 ? kDefaultFiberBinCapacity : bin_capacity);
    const auto state = fiber->state();
    if (capacity == 0 ||
        (state != FiberState::Completed && state != FiberState::Failed) ||
        LoadCurrentFiber() == fiber.get() ||
        // 嵌套 Fiber 的子记录会持有 parent shared_ptr。只要仍有外部
        // 持有者，就不能把这个 Fiber 的父记录替换成下一项任务，避免
        // 子 Fiber 之后恢复时观察到被复用的父对象。
        !fiber->m_impl || fiber->m_impl->m_record.use_count() != 1) {
        return;
    }
    {
        // P9：定长槽内联存放，不做堆分配，也不再有 vector 扩容路径。
        FiberBin& bin = ThreadFiberBin();
        const std::size_t slots = std::min(capacity, FiberBin::kSlots);
        if (bin.count < slots) {
            bin.entries[bin.count++] =
                std::move(fiber);
        }
        // 槽位已满：unique_ptr 析构该 Fiber（FiberStack 仍回收到栈缓存）。
    }
}

Fiber::~Fiber() {
    if (!m_impl) {
        return;
    }
    // 不能在 Fiber 自身栈上销毁自身；此约束保留为明确的 API 前置条件。
    if (LoadCurrentFiber() == m_impl->m_owner) {
        std::terminate();
    }
    if (m_impl->try_claim_for_destroy()) {
        // 已独占 resume 权：~Impl 直接收尾，不再等待。
        // 注意不能先 m_impl.reset()：~Impl 可能恢复挂起的 Fiber 执行流，
        // 它在自己的栈上通过 Current()->m_impl 回读本对象（例如
        // CancellationRequested）。析构期间 m_impl 必须仍指向有效 Impl，
        // 因此先 delete、再 release 避免 unique_ptr 二次删除。
        Impl* const impl = m_impl.get();
        delete impl;
        (void)m_impl.release();
        return;
    }
    // 另一个线程在整个预算内都没有释放 resume 权（违反「owner 必须长于
    // 所有 resume()」契约）。继续自旋会烧满一个核，继续析构会让那个线程
    // 随后访问已释放内存。这里放弃所有权：写原子墓碑、把 Impl 移入
    // 进程级隔离区，并递增 DestroyTimeoutCount()（FIBER-02）。
    s_destroy_claim_timeouts.fetch_add(1, std::memory_order_relaxed);
    m_impl->on_destroy_timeout();
    Impl::quarantine(std::move(m_impl));
}

GO2CPP_FIBER_HOT bool Fiber::resume() noexcept { return m_impl->resume(); }

GO2CPP_FIBER_HOT bool Fiber::resume_from_scheduler() noexcept {
    return m_impl->resume_from_scheduler();
}

GO2CPP_FIBER_HOT bool Fiber::resume_from_scheduler(
    WorkerContext& worker) noexcept {
    return m_impl->resume_from_scheduler(worker);
}

FiberResumeResult Fiber::resume_result() noexcept {
    FiberResumeResult result;
    result.accepted = resume();
    result.state = state();
    result.failure = failure();
    try {
        result.context_snapshot = context_snapshot();
    } catch (...) {
        // 快照只是诊断信息，不能因为 OOM 让 noexcept API terminate；
        // state/failure 仍然有效，调用方可稍后再次请求快照。
        result.context_snapshot.clear();
    }
    return result;
}

GO2CPP_FIBER_HOT bool Fiber::Suspend(SuspendReason reason) noexcept {
    // 直接读当前 Fiber：Current() 是 noinline 的导出符号，调用要经 PLT；
    // 挂起热路径上这次多出来的调用没有语义收益（Linux initial-exec 下
    // 就是一条 fs 段读，Windows 下是一次 TlsGetValue）。
    Fiber* const current = LoadCurrentFiber();
    return current != nullptr && current->m_impl->suspend(reason, false);
}

GO2CPP_FIBER_HOT bool Fiber::SuspendForScheduler(
    Fiber* current, SuspendReason reason) noexcept {
    // 方案 B 批 1 新入口：调度器从 Task::m_fiber_ptr 取到正在挂起的 Fiber，
    // 热路径不再读 TLS。
    return current != nullptr && current->m_impl->suspend(reason, true);
}

GO2CPP_FIBER_HOT bool Fiber::SuspendForScheduler(SuspendReason reason) noexcept {
    Fiber* const current = LoadCurrentFiber();
    return current != nullptr && current->m_impl->suspend(reason, true);
}


GO2CPP_FIBER_NOINLINE Fiber* Fiber::Current() noexcept {
    return LoadCurrentFiber();
}

bool Fiber::CancellationRequested() noexcept {
    Fiber* current = Current();
    if (current == nullptr) {
        return false;
    }
    std::shared_ptr<FiberRecord> record = current->m_impl->m_record;
    while (record != nullptr) {
        if (record->cancellation_requested.load(std::memory_order_acquire)) {
            return true;
        }
        std::lock_guard<std::mutex> lock(record->mutex);
        record = record->parent;
    }
    return false;
}

FiberContextFrame Fiber::CurrentContext() {
    if (Fiber* const current = Current()) {
        return current->debug_info();
    }
    return main_context_frame(s_main_execution);
}

FiberContextSnapshot Fiber::CurrentContextSnapshot() {
    if (Fiber* const current = Current()) {
        return current->context_snapshot();
    }
    return {main_context_frame(s_main_execution)};
}

void Fiber::BindCurrentExecution(FiberExecutionBinding binding) noexcept {
    s_main_execution = binding;
}

void Fiber::RequestCancellation() noexcept {
    if (m_impl) {
        m_impl->m_record->cancellation_requested.store(true, std::memory_order_release);
    }
}

FiberState Fiber::state() const noexcept {
    return m_impl->m_record->state.load(std::memory_order_acquire);
}

SuspendReason Fiber::suspend_reason() const noexcept {
    return m_impl->m_record->reason.load(std::memory_order_acquire);
}

std::exception_ptr Fiber::failure() const {
    std::lock_guard<std::mutex> lock(m_impl->m_failure_mutex);
    return m_impl->m_failure;
}

std::size_t Fiber::stack_size() const noexcept { return m_impl->m_stack_size; }

// ---------------------------------------------------------------------------
// M 亲和 / LockToCurrentM（等价 Go runnext 的投递提示与 LockOSThread）
// ---------------------------------------------------------------------------

std::uint64_t Fiber::preferred_machine() const noexcept {
    return m_impl->m_record->affinity_machine.load(std::memory_order_acquire);
}

std::uint64_t Fiber::preferred_processor() const noexcept {
    return m_impl->m_record->affinity_processor.load(std::memory_order_acquire);
}

std::uint64_t Fiber::locked_machine() const noexcept {
    return m_impl->m_record->locked_machine.load(std::memory_order_acquire);
}

std::uint64_t Fiber::affinity_hits() const noexcept {
    return m_impl->m_record->affinity_hits.load(std::memory_order_relaxed);
}

std::uint64_t Fiber::affinity_migrations() const noexcept {
    return m_impl->m_record->affinity_migrations.load(
        std::memory_order_relaxed);
}

bool Fiber::lock_to_machine(std::uint64_t machine_id) noexcept {
    if (!m_impl) {
        return false;
    }
    // 0 表示解除绑定；调度器在发现绑定 M 已死亡时用 0 复位。
    m_impl->m_record->locked_machine.store(machine_id,
                                           std::memory_order_release);
    return true;
}

std::uint64_t Fiber::LockToCurrentM() noexcept {
    Fiber* const current = LoadCurrentFiber();
    if (current == nullptr) {
        // main_fiber 没有可绑定的 G：它的执行流由调用方直接持有。
        return 0;
    }
    const std::uint64_t machine = s_main_execution.machine_id;
    if (machine == 0) {
        // 非受管线程：没有 M 可绑定。
        return 0;
    }
    current->m_impl->m_record->locked_machine.store(machine,
                                                    std::memory_order_release);
    return machine;
}

bool Fiber::UnlockFromM() noexcept {
    Fiber* const current = LoadCurrentFiber();
    if (current == nullptr) {
        return false;
    }
    return current->m_impl->m_record->locked_machine.exchange(
               0, std::memory_order_acq_rel) != 0;
}

std::uint64_t Fiber::CurrentLockedMachine() noexcept {
    Fiber* const current = LoadCurrentFiber();
    if (current == nullptr) {
        return 0;
    }
    return current->m_impl->m_record->locked_machine.load(
        std::memory_order_acquire);
}

std::uint64_t Fiber::id() const noexcept { return m_impl->m_id; }

std::uint64_t Fiber::DestroyTimeoutCount() noexcept {
    return s_destroy_claim_timeouts.load(std::memory_order_relaxed);
}

FiberContextFrame Fiber::debug_info() const {
    FiberContextFrame frame;
    const auto record = m_impl->m_record;
    std::lock_guard<std::mutex> lock(record->mutex);
    frame.id = record->id;
    frame.parent_id = record->parent == nullptr ? 0 : record->parent->id;
    frame.active_parent_id = record->active_parent_id;
    frame.depth = record->depth;
    frame.alive = record->alive.load(std::memory_order_acquire);
    frame.active = Current() == this;
    frame.cancellation_requested =
        record->cancellation_requested.load(std::memory_order_acquire);
    frame.state = record->state.load(std::memory_order_acquire);
    frame.suspend_reason = record->reason.load(std::memory_order_acquire);
    frame.last_thread = record->last_thread;
    frame.execution = record->execution;
    return frame;
}

FiberContextSnapshot Fiber::context_snapshot() const {
    FiberContextSnapshot result;
    std::shared_ptr<FiberRecord> cursor = m_impl->m_record;
    FiberExecutionBinding root_binding{};
    // record 不再被替换（FIBER-03），指针比较即可识别「本 Fiber 的记录」，
    // 无需在锁外读会被 reset 更新的 id。
    const FiberRecord* const self_record = m_impl->m_record.get();
    while (cursor != nullptr) {
        FiberContextFrame frame;
        std::shared_ptr<FiberRecord> parent;
        {
            std::lock_guard<std::mutex> lock(cursor->mutex);
            frame.id = cursor->id;
            frame.parent_id = cursor->parent == nullptr ? 0 : cursor->parent->id;
            frame.active_parent_id = cursor->active_parent_id;
            frame.depth = cursor->depth;
            frame.alive = cursor->alive.load(std::memory_order_acquire);
            frame.active = cursor.get() == self_record && Current() == this;
            frame.cancellation_requested =
                cursor->cancellation_requested.load(std::memory_order_acquire);
            frame.state = cursor->state.load(std::memory_order_acquire);
            frame.suspend_reason = cursor->reason.load(std::memory_order_acquire);
            frame.last_thread = cursor->last_thread;
            frame.execution = cursor->execution;
            if (cursor->parent == nullptr) {
                root_binding = cursor->execution;
            }
            parent = cursor->parent;
        }
        result.push_back(std::move(frame));
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
        PublishFiberDebugMeta(*cursor);
#endif
        cursor = std::move(parent);
    }
    std::reverse(result.begin(), result.end());
    // 这是从 main_fiber 进入目标 Fiber 后的调用链快照；main_fiber
    // 只是根帧，不应与链中当前/目标 Fiber 同时标记 active。没有
    // Fiber 时 CurrentContextSnapshot() 仍单独返回 active 的 main_fiber。
    auto main_frame = main_context_frame(root_binding);
    main_frame.active = false;
    result.insert(result.begin(), std::move(main_frame));
    return result;
}

FiberExecutionBinding Fiber::execution_binding() const noexcept {
    std::lock_guard<std::mutex> lock(m_impl->m_record->mutex);
    return m_impl->m_record->execution;
}

void Fiber::bind_execution(FiberExecutionBinding binding) noexcept {
    std::lock_guard<std::mutex> lock(m_impl->m_record->mutex);
    m_impl->m_record->execution = binding;
    m_impl->m_record->last_thread = std::this_thread::get_id();
    m_impl->m_debug_gid.store(binding.task_id, std::memory_order_relaxed);
}

FiberStackDebugSnapshot Fiber::debug_stack() const {
    FiberStackDebugSnapshot snapshot;
    const auto record = m_impl->m_record;
    {
        std::lock_guard<std::mutex> lock(record->mutex);
        snapshot.id = record->id;
        snapshot.state = record->state.load(std::memory_order_acquire);
        snapshot.suspend_reason = record->reason.load(std::memory_order_acquire);
        snapshot.parent_id = record->parent == nullptr ? 0 : record->parent->id;
        snapshot.active_parent_id = record->active_parent_id;
        snapshot.nesting_depth = record->depth;
        // 栈请求参数在 record 里复制过，锁内读取不需要碰 Impl。
        snapshot.requested_bytes = record->requested_stack_bytes;
        snapshot.reserve_bytes = record->reserve_stack_bytes;
    }
    // 只有执行本 Fiber 的线程能保证栈在其脚下存活：完成路径（resume_locked）
    // 会在切回调用者后 reset m_stack，另一个线程先取裸指针再解引用就是
    // use-after-free（FIBER-01）。因此非当前 Fiber 一律不读栈字段。
    if (Current() != this) {
        return snapshot;
    }
    FiberStack* stack = m_impl->m_stack.get();
    if (stack != nullptr) {
        snapshot.has_stack = true;
        snapshot.growable = stack->growable();
        snapshot.reserve_bytes = stack->reserve_size();
        snapshot.usable_bytes = stack->usable_size();
        snapshot.mapping_base =
            reinterpret_cast<std::uintptr_t>(stack->growth_base());
        snapshot.mapping_top =
            reinterpret_cast<std::uintptr_t>(stack->growth_top());
        snapshot.committed_begin = stack->growth_committed();
        if (LoadCurrentFiber() == this) {
            // 当前线程正在执行的 Fiber 才能读到有意义的栈帧地址；
            // 其它 Fiber 返回 0，不伪造 sp。
            snapshot.current_sp =
                reinterpret_cast<std::uintptr_t>(&snapshot);
        }
    }
    return snapshot;
}

std::size_t Fiber::nesting_depth() const noexcept {
    std::lock_guard<std::mutex> lock(m_impl->m_record->mutex);
    return m_impl->m_record->depth;
}

#if defined(GO2CPP_MIGRATION_API) && GO2CPP_MIGRATION_API
// ===========================================================================
// 跨进程迁移：Fiber 导出 / 导入
//
// 设计要点（与 docs/fiber-migration.md §11 对应）：
//   1. 复用 tools/migration 的 G2CMIG03（v3）快照格式、CRC 与 HMAC-SHA256；
//   2. 栈内指针分三类重定位：栈内偏移 / 代码地址（模块 + 模块内偏移）/
//      已登记堆对象（Fiber、Impl、FiberRecord、Channel、等待节点与控制块）；
//   3. 任何未登记的堆/映射指针都在导出时拒绝（安全边界，不猜测）；
//   4. 代码地址不用裸地址也不用符号表名，而是「模块真实路径 + 模块内偏移
//      + 模块 build-id」。同 build-id 是恢复的前置条件，跨版本明确拒绝。
//
// 恢复点位于 `Impl::suspend()` 内 `JumpContext` 返回处：导入时把保存区
// 放到新栈的同一相对位置，7 个 callee-saved 寄存器与返回地址都按上述
// 规则重写；随后 `resume()` 直接跳回该点，`suspend()` 的收尾代码会把
// `m_caller` 刷新成本进程的调用者上下文。
// ===========================================================================
namespace {

/// 导出时登记的可重定位对象类别。
enum class MigrationObjectKind : std::uint32_t {
    kFiber = 1,
    kImpl = 2,
    kRecord = 3,
    kChannel = 4,
    kWaitNode = 5,
    kWaitControl = 6,
    kStaleCaller = 7,
    kWaitSlot = 8,
};

constexpr char kMigrationHandleFiber[] = "go2cpp::Fiber";
constexpr char kMigrationHandleImpl[] = "go2cpp::Fiber::Impl";
constexpr char kMigrationHandleRecord[] = "go2cpp::FiberRecord";
constexpr char kMigrationHandleChannel[] = "go2cpp::Channel";
constexpr char kMigrationHandleWaitNode[] = "go2cpp::ChannelWaitNode";
constexpr char kMigrationHandleWaitControl[] = "go2cpp::ChannelWaitControl";
constexpr char kMigrationHandleStaleCaller[] = "go2cpp::StaleCaller";
constexpr char kMigrationHandleWaitSlot[] = "go2cpp::ChannelWaitSlot";
constexpr char kMigrationHandleCleared[] = "go2cpp::ClearedHeapSlot";
constexpr char kMigrationModulePrefix[] = "module:";

/// 一个已加载模块的可执行段与 build-id。
struct MigrationModuleSpan {
    std::string key;          ///< `module:<realpath>`，跨进程稳定键
    std::string path;         ///< 模块文件路径（读取 build-id 用）
    std::uintptr_t base{0};   ///< 模块加载基址（ASLR 后的 dlpi_addr）
    /// 所有 PT_LOAD 段的 [begin, end)。代码与数据都按「模块 + 偏移」重定位：
    /// 栈上出现 libc 的 `stdout`/locale 等数据段指针时，同 build-id 的新进程
    /// 里同一偏移仍然指向同一个对象，不需要拒绝导出。
    std::vector<std::pair<std::uintptr_t, std::uintptr_t>> load_ranges;
};

/// 导出时登记的一个堆对象（用于栈槽匹配与句柄生成）。
struct MigrationObjectSpan {
    std::uint32_t handle_id{0};
    MigrationObjectKind kind{MigrationObjectKind::kFiber};
    std::uint64_t start{0};
    std::uint64_t size{0};
};

std::string MigrationReadSelfExecutablePath() {
#if defined(_WIN32)
    // Windows：/proc 不存在，用 GetModuleFileNameW（等价于 /proc/self/exe）。
    wchar_t wbuf[4096];
    const DWORD n = ::GetModuleFileNameW(nullptr, wbuf, 4096);
    if (n == 0 || n >= 4096) {
        return {};
    }
    const int need = ::WideCharToMultiByte(CP_UTF8, 0, wbuf, static_cast<int>(n),
                                           nullptr, 0, nullptr, nullptr);
    if (need <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(need), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, wbuf, static_cast<int>(n), out.data(), need,
                          nullptr, nullptr);
    return out;
#else
    char buffer[4096];
    const ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (length <= 0) {
        return {};
    }
    buffer[length] = '\0';
    return std::string(buffer, static_cast<std::size_t>(length));
#endif
}

std::string MigrationNormalizeModulePath(const std::string& path) {
    if (path.empty()) {
        return {};
    }
    char resolved[PATH_MAX];
    if (::realpath(path.c_str(), resolved) != nullptr) {
        return std::string(resolved);
    }
    return path;
}

int MigrationCollectModule(struct dl_phdr_info* info, std::size_t, void* data) {
    auto* spans = static_cast<std::vector<MigrationModuleSpan>*>(data);
    if (info == nullptr || spans == nullptr) {
        return 0;
    }
    std::string path =
        info->dlpi_name != nullptr ? std::string(info->dlpi_name) : std::string();
    if (path.empty()) {
        path = MigrationReadSelfExecutablePath();
    }
    path = MigrationNormalizeModulePath(path);
    if (path.empty()) {
        return 0;
    }
    MigrationModuleSpan span;
    span.key = std::string(kMigrationModulePrefix) + path;
    span.path = path;
    span.base = static_cast<std::uintptr_t>(info->dlpi_addr);
    bool has_load = false;
    for (int index = 0; index < info->dlpi_phnum; ++index) {
        const Elf64_Phdr& header = info->dlpi_phdr[index];
        if (header.p_type != PT_LOAD || header.p_memsz == 0) {
            continue;
        }
        const auto begin = span.base + static_cast<std::uintptr_t>(header.p_vaddr);
        const auto end = begin + static_cast<std::uintptr_t>(header.p_memsz);
        span.load_ranges.emplace_back(begin, end);
        has_load = true;
    }
    if (has_load) {
        spans->push_back(std::move(span));
    }
    return 0;
}

std::vector<MigrationModuleSpan> MigrationEnumerateModules() {
    std::vector<MigrationModuleSpan> spans;
    ::dl_iterate_phdr(&MigrationCollectModule, &spans);
    return spans;
}

const MigrationModuleSpan* MigrationFindModuleForAddress(
    const std::vector<MigrationModuleSpan>& modules, std::uint64_t address) {
    for (const auto& module : modules) {
        for (const auto& range : module.load_ranges) {
            if (address >= range.first && address < range.second) {
                return &module;
            }
        }
    }
    return nullptr;
}

std::uint64_t MigrationFnv1a(const std::uint8_t* data, std::size_t size) {
    return go2cpp::hash::Fnv1a64(data, size);
}

/// 读取 ELF 文件的 GNU build-id 并哈希成 u64；失败返回 false。
bool MigrationReadBuildIdHash(const std::string& path, std::uint64_t* hash) {
    if (hash == nullptr) {
        return false;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    Elf64_Ehdr header{};
    file.read(reinterpret_cast<char*>(&header), sizeof(header));
    if (!file || std::memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 ||
        header.e_ident[EI_CLASS] != ELFCLASS64 ||
        header.e_phentsize != sizeof(Elf64_Phdr) || header.e_phoff == 0) {
        return false;
    }
    for (std::uint16_t index = 0; index < header.e_phnum; ++index) {
        Elf64_Phdr program{};
        file.seekg(static_cast<std::streamoff>(
            header.e_phoff + static_cast<std::uint64_t>(index) * sizeof(Elf64_Phdr)));
        file.read(reinterpret_cast<char*>(&program), sizeof(program));
        if (!file || program.p_type != PT_NOTE || program.p_filesz == 0) {
            continue;
        }
        std::vector<char> notes(static_cast<std::size_t>(program.p_filesz));
        file.seekg(static_cast<std::streamoff>(program.p_offset));
        file.read(notes.data(), static_cast<std::streamsize>(notes.size()));
        if (!file) {
            continue;
        }
        std::size_t offset = 0;
        while (offset + sizeof(Elf64_Nhdr) <= notes.size()) {
            Elf64_Nhdr note{};
            std::memcpy(&note, notes.data() + offset, sizeof(note));
            offset += sizeof(note);
            const std::size_t name_size = (note.n_namesz + 3U) & ~static_cast<std::size_t>(3U);
            const std::size_t desc_size = (note.n_descsz + 3U) & ~static_cast<std::size_t>(3U);
            if (offset + name_size + desc_size > notes.size()) {
                break;
            }
            const char* name = notes.data() + offset;
            const auto* desc = reinterpret_cast<const std::uint8_t*>(
                notes.data() + offset + name_size);
            if (note.n_type == NT_GNU_BUILD_ID && note.n_namesz == 4 &&
                std::memcmp(name, "GNU", 4) == 0) {
                *hash = MigrationFnv1a(desc, note.n_descsz);
                return true;
            }
            offset += name_size + desc_size;
        }
    }
    return false;
}

bool MigrationReadMappedRanges(
    std::vector<std::pair<std::uint64_t, std::uint64_t>>* ranges) {
#if defined(_WIN32)
    // Windows：/proc/self/maps 不存在，用 VirtualQuery 枚举提交区。
    // 契约差异：Linux 能拿到「映射文件路径」，Windows 只能拿到基址/大小/保护属性。
    if (ranges == nullptr) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    std::uintptr_t addr = 0;
    while (::VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) != 0) {
        // 过滤条件是 `State != MEM_FREE`，**不是** `State == MEM_COMMIT`：
        // arena 的典型用法是先 `MEM_RESERVE` 一大块、再按需 `MEM_COMMIT`。
        // 预留但未提交的那段地址**仍然属于合法可寻址范围**（指针指向它是正常的，
        // 只是解引用会 AV）。若只收 MEM_COMMIT，这段地址就不在 ranges 里，
        // 后续的「野指针判定」会把指向预留区的合法指针误判为野指针。
        if (mbi.State != MEM_FREE && mbi.RegionSize > 0) {
            ranges->emplace_back(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mbi.BaseAddress)),
                                 static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize));
        }
        const std::uintptr_t next = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (next <= addr) {
            break;  // 防止溢出死循环
        }
        addr = next;
    }
    return !ranges->empty();
#else
    std::ifstream maps("/proc/self/maps");
    if (!maps || ranges == nullptr) {
        return false;
    }
    std::string line;
    while (std::getline(maps, line)) {
        unsigned long long begin = 0;
        unsigned long long end = 0;
        if (std::sscanf(line.c_str(), "%llx-%llx", &begin, &end) == 2 && end > begin) {
            ranges->emplace_back(begin, end);
        }
    }
    return true;

#endif  // !defined(_WIN32)
}

bool MigrationInMappedRanges(
    const std::vector<std::pair<std::uint64_t, std::uint64_t>>& ranges,
    std::uint64_t value) {
    for (const auto& range : ranges) {
        if (value >= range.first && value < range.second) {
            return true;
        }
    }
    return false;
}

std::string MigrationHexU64(std::uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%016llx",
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

bool MigrationParseHexU64(const std::string& text, std::uint64_t* value) {
    if (text.empty() || value == nullptr) {
        return false;
    }
    std::uint64_t result = 0;
    for (char character : text) {
        std::uint32_t digit = 0;
        if (character >= '0' && character <= '9') {
            digit = static_cast<std::uint32_t>(character - '0');
        } else if (character >= 'a' && character <= 'f') {
            digit = static_cast<std::uint32_t>(character - 'a') + 10U;
        } else if (character >= 'A' && character <= 'F') {
            digit = static_cast<std::uint32_t>(character - 'A') + 10U;
        } else {
            return false;
        }
        result = (result << 4U) | digit;
    }
    *value = result;
    return true;
}

std::vector<std::uint8_t> MigrationEncodeU64(std::uint64_t value) {
    std::vector<std::uint8_t> payload(sizeof(value));
    std::memcpy(payload.data(), &value, sizeof(value));
    return payload;
}

std::uint64_t MigrationDecodeU64(const std::uint8_t* data, std::size_t size,
                                 std::size_t offset) {
    if (data == nullptr || offset + sizeof(std::uint64_t) > size) {
        return 0;
    }
    std::uint64_t value = 0;
    std::memcpy(&value, data + offset, sizeof(value));
    return value;
}

const char* MigrationHandleType(MigrationObjectKind kind) {
    switch (kind) {
    case MigrationObjectKind::kFiber:
        return kMigrationHandleFiber;
    case MigrationObjectKind::kImpl:
        return kMigrationHandleImpl;
    case MigrationObjectKind::kRecord:
        return kMigrationHandleRecord;
    case MigrationObjectKind::kChannel:
        return kMigrationHandleChannel;
    case MigrationObjectKind::kWaitNode:
        return kMigrationHandleWaitNode;
    case MigrationObjectKind::kWaitControl:
        return kMigrationHandleWaitControl;
    case MigrationObjectKind::kStaleCaller:
        return kMigrationHandleStaleCaller;
    case MigrationObjectKind::kWaitSlot:
        return kMigrationHandleWaitSlot;
    }
    return "go2cpp::Unknown";
}

std::size_t MigrationRoundUpStackSize(std::size_t size) {
    const long page = ::sysconf(_SC_PAGESIZE);
    const auto page_size = page > 0 ? static_cast<std::size_t>(page) : 4096U;
    const std::size_t aligned = (size + page_size - 1U) & ~(page_size - 1U);
    return aligned == 0 ? page_size : aligned;
}

}  // namespace

bool Fiber::EnableMigration() noexcept {
    if (!m_impl) {
        return false;
    }
    m_impl->m_migration_enabled.store(true, std::memory_order_release);
    return true;
}

bool Fiber::migration_enabled() const noexcept {
    return m_impl && m_impl->m_migration_enabled.load(std::memory_order_acquire);
}

bool Fiber::BeginMigrationWait(ChannelMigrationBase* channel, void* node,
                               const void* pending_slot,
                               std::uint32_t kind) noexcept {
    if (!m_impl || channel == nullptr || node == nullptr) {
        return false;
    }
    m_impl->m_migration_channel = channel;
    m_impl->m_migration_node = node;
    m_impl->m_migration_pending_slot = pending_slot;
    m_impl->m_migration_kind = kind;
    m_impl->m_migration_wait_active.store(true, std::memory_order_release);
    return true;
}

void Fiber::EndMigrationWait() noexcept {
    if (!m_impl) {
        return;
    }
    m_impl->m_migration_wait_active.store(false, std::memory_order_release);
    m_impl->m_migration_channel = nullptr;
    m_impl->m_migration_node = nullptr;
    m_impl->m_migration_pending_slot = nullptr;
    m_impl->m_migration_kind = 0;
}

bool Fiber::ExportMigrationImage(const std::string& path,
                                 const FiberMigrationOptions& options,
                                 std::string* error) const {
    const auto fail = [error](const std::string& message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (!m_impl) {
        return fail("Fiber 对象无效");
    }
    if (!m_impl->m_migration_enabled.load(std::memory_order_acquire)) {
        return fail("Fiber 未开启迁移路径：请先在 Fiber 内调用 EnableMigration()");
    }
    if (!m_impl->m_migration_wait_active.load(std::memory_order_acquire)) {
        return fail("Fiber 当前不在可迁移的通道等待中（只支持等待 channel 的挂起状态）");
    }
    if (m_impl->m_migration_kind != 1U) {
        return fail("当前只支持接收等待（<-ch）的迁移，发送等待明确拒绝");
    }
    if (m_impl->m_record->state.load(std::memory_order_acquire) !=
        FiberState::Suspended) {
        return fail("Fiber 不是挂起状态，不能导出迁移镜像");
    }
    ChannelMigrationBase* const channel = m_impl->m_migration_channel;
    FiberStack* const stack = m_impl->m_stack.get();
    const auto context_address =
        reinterpret_cast<std::uint64_t>(m_impl->m_context);
    if (channel == nullptr || stack == nullptr || context_address == 0) {
        return fail("Fiber 缺少迁移所需的通道、栈或上下文");
    }
    const auto bottom = reinterpret_cast<std::uint64_t>(stack->bottom());
    const auto top = reinterpret_cast<std::uint64_t>(stack->stack_pointer());
    const auto usable = top - bottom;
    if (context_address < bottom || context_address + 8U * 7U > top) {
        return fail("上下文保存区不在 Fiber 栈内（Fiber 可能已经结束）");
    }

    ChannelWaitState wait;
    std::string wait_error;
    if (!channel->ExportWaitState(&wait, &wait_error)) {
        return fail("通道等待状态导出失败：" + wait_error);
    }
    wait.pending_slot =
        reinterpret_cast<std::uint64_t>(m_impl->m_migration_pending_slot);
    if (wait.node_address == 0 ||
        wait.node_address !=
            reinterpret_cast<std::uint64_t>(m_impl->m_migration_node)) {
        return fail("通道等待节点与 Fiber 迁移登记不一致");
    }
    if (wait.pending_slot == 0 ||
        wait.pending_slot < bottom ||
        wait.pending_slot + 2U * sizeof(std::uint64_t) > top) {
        return fail("等待方栈上的 shared_ptr 槽不在 Fiber 栈内");
    }

    std::vector<migration::HandleRecord> handles;
    const auto add_handle = [&handles](const char* type, std::uint64_t old_address,
                                       std::uint64_t object_size,
                                       std::vector<std::uint8_t> payload) {
        migration::HandleRecord record{};
        record.id = static_cast<std::uint32_t>(handles.size()) + 1U;
        record.old_address = old_address;
        record.object_size = object_size;
        record.type = type;
        record.payload = std::move(payload);
        handles.push_back(std::move(record));
        return handles.back().id;
    };

    std::vector<MigrationObjectSpan> objects;
    const auto add_object = [&handles, &objects, &add_handle](
                                MigrationObjectKind kind, std::uint64_t start,
                                std::uint64_t size,
                                std::vector<std::uint8_t> payload) {
        MigrationObjectSpan span;
        span.kind = kind;
        span.start = start;
        span.size = size;
        span.handle_id =
            add_handle(MigrationHandleType(kind), start, size, std::move(payload));
        objects.push_back(span);
    };

    add_object(MigrationObjectKind::kFiber, reinterpret_cast<std::uint64_t>(this),
               sizeof(Fiber), {});
    add_object(MigrationObjectKind::kImpl,
               reinterpret_cast<std::uint64_t>(m_impl.get()), sizeof(Impl), {});
    add_object(MigrationObjectKind::kRecord,
               reinterpret_cast<std::uint64_t>(m_impl->m_record.get()),
               sizeof(FiberRecord), {});
    {
        std::vector<std::uint8_t> payload(3U * sizeof(std::uint64_t));
        const std::uint64_t object_size = channel->MigrationObjectSize();
        const std::uint64_t node_size = channel->MigrationNodeSize();
        const std::uint64_t value_bytes = wait.value_bytes;
        std::memcpy(payload.data(), &object_size, sizeof(object_size));
        std::memcpy(payload.data() + sizeof(std::uint64_t), &node_size,
                    sizeof(node_size));
        std::memcpy(payload.data() + 2U * sizeof(std::uint64_t), &value_bytes,
                    sizeof(value_bytes));
        // 用 Channel<T> 本体的地址（快照里的栈槽保存的是 Channel<T>*），
        // 不能用 ChannelMigrationBase* 子对象地址。
        add_object(MigrationObjectKind::kChannel, wait.channel_address,
                   object_size, std::move(payload));
    }
    add_object(MigrationObjectKind::kWaitNode, wait.node_address,
               channel->MigrationNodeSize(), {});
    add_object(MigrationObjectKind::kWaitControl, wait.control_block, 64U, {});
    if (m_impl->m_caller != nullptr) {
        add_object(MigrationObjectKind::kStaleCaller,
                   reinterpret_cast<std::uint64_t>(m_impl->m_caller), 8U, {});
    }
    add_object(MigrationObjectKind::kWaitSlot, wait.pending_slot,
               sizeof(void*), MigrationEncodeU64(wait.pending_slot - context_address));

    const auto modules = MigrationEnumerateModules();
    std::vector<migration::SymbolRecord> symbols;
    std::map<std::string, std::uint32_t> module_ids;
    const auto intern_module = [&modules, &symbols, &module_ids](
                                   const MigrationModuleSpan& module) {
        const auto found = module_ids.find(module.key);
        if (found != module_ids.end()) {
            return found->second;
        }
        std::uint64_t build_id = 0;
        if (!MigrationReadBuildIdHash(module.path, &build_id)) {
            build_id = 0;
        }
        migration::SymbolRecord record{};
        record.id = static_cast<std::uint32_t>(symbols.size()) + 1U;
        record.kind = migration::kSymbolData;
        record.size = 0;
        record.name = module.key;
        record.display = MigrationHexU64(build_id);
        symbols.push_back(record);
        module_ids[module.key] = record.id;
        return record.id;
    };

    std::vector<std::pair<std::uint64_t, std::uint64_t>> mapped_ranges;
    if (!MigrationReadMappedRanges(&mapped_ranges)) {
        return fail("无法读取 /proc/self/maps，指针审计不可用");
    }

    std::vector<migration::Relocation> relocations;
    migration::PointerAudit audit{};
    for (std::uint64_t slot = context_address; slot + 8U <= top; slot += 8U) {
        std::uint64_t value = 0;
        std::memcpy(&value, reinterpret_cast<const void*>(slot), sizeof(value));
        ++audit.slots;
        if (value == 0) {
            continue;
        }
        migration::Relocation relocation{};
        relocation.slot_offset = slot - context_address;
        if (value >= bottom && value < top) {
            relocation.kind = migration::kRelocStack;
            relocation.addend = static_cast<std::int64_t>(value - context_address);
            ++audit.stack_ptrs;
            relocations.push_back(relocation);
            continue;
        }
        const MigrationObjectSpan* matched = nullptr;
        for (const auto& object : objects) {
            if (value >= object.start && value < object.start + object.size) {
                matched = &object;
                break;
            }
        }
        if (matched != nullptr) {
            relocation.kind = migration::kRelocHandle;
            relocation.target_id = matched->handle_id;
            relocation.addend =
                static_cast<std::int64_t>(value - matched->start);
            ++audit.handle_ptrs;
            relocations.push_back(relocation);
            continue;
        }
        const MigrationModuleSpan* const module =
            MigrationFindModuleForAddress(modules, value);
        if (module != nullptr) {
            relocation.kind = migration::kRelocSymbol;
            relocation.target_id = intern_module(*module);
            relocation.addend =
                static_cast<std::int64_t>(value - module->base);
            ++audit.symbol_ptrs;
            ++audit.code_ptrs;
            relocations.push_back(relocation);
            continue;
        }
        if (MigrationInMappedRanges(mapped_ranges, value)) {
            ++audit.heap_ptrs;
            if (options.allow_dead_heap_slots) {
                // 受控模式：登记为「清零槽」。恢复后该槽为 0；代码若真的
                // 使用它会在解引用处立即崩溃，而不是访问旧进程的地址。
                const std::uint32_t handle_id = add_handle(
                    kMigrationHandleCleared, value, sizeof(std::uint64_t),
                    MigrationEncodeU64(value));
                relocation.kind = migration::kRelocHandle;
                relocation.target_id = handle_id;
                relocation.addend = 0;
                relocations.push_back(relocation);
                continue;
            }
            std::ostringstream message;
            message << "栈上存在未登记的堆/映射指针 0x" << std::hex << value
                    << std::dec << "（槽位相对上下文 +0x" << std::hex
                    << (slot - context_address) << std::dec
                    << "）：拒绝导出，避免恢复侧执行悬空指针。"
                       "若该槽确认是容器内部的死值，可在导出选项里显式打开 "
                       "allow_dead_heap_slots（恢复后该槽为 0）。";
            return fail(message.str());
        }
        ++audit.other_ptrs;
    }

    migration::Snapshot snapshot;
    snapshot.fiber_id = m_impl->m_id;
    snapshot.stack_base_va = bottom;
    snapshot.stack_va = top;
    snapshot.context_va = context_address;
    snapshot.stack_size = usable;
    snapshot.stack_bytes = top - context_address;
    snapshot.stack.resize(static_cast<std::size_t>(snapshot.stack_bytes));
    std::memcpy(snapshot.stack.data(),
                reinterpret_cast<const void*>(context_address),
                snapshot.stack.size());
    std::uint64_t registers[7] = {0, 0, 0, 0, 0, 0, 0};
    std::memcpy(registers, reinterpret_cast<const void*>(context_address),
                sizeof(registers));
    snapshot.registers.r12 = registers[0];
    snapshot.registers.r13 = registers[1];
    snapshot.registers.r14 = registers[2];
    snapshot.registers.r15 = registers[3];
    snapshot.registers.rbx = registers[4];
    snapshot.registers.rbp = registers[5];
    snapshot.registers.rip = registers[6];

    snapshot.channel.va = wait.channel_address;
    snapshot.channel.capacity = 0;
    snapshot.channel.count = 0;
    snapshot.channel.closed = 0;
    snapshot.channel.head_offset = 0;
    snapshot.channel.tail_offset = 0;
    snapshot.channel_va = wait.channel_address;
    snapshot.waiter_va = wait.node_address;
    snapshot.wait_kind = migration::kWaitChannelRecv;

    snapshot.fiber.ctx = context_address;
    snapshot.fiber.caller = reinterpret_cast<std::uint64_t>(m_impl->m_caller);
    snapshot.fiber.stack_base = bottom;
    snapshot.fiber.stack_size = usable;
    snapshot.fiber.top = top;
    snapshot.fiber.fiber_id = m_impl->m_id;
    snapshot.fiber.state = 2;  // Parked：ReadSnapshotFile 强制要求
    snapshot.fiber.fn = 0;
    snapshot.fiber.channel = wait.channel_address;
    snapshot.fiber.waiter = wait.node_address;
    snapshot.fiber.ctx_offset = context_address - bottom;
    snapshot.fiber.waiter_offset = 0;
    snapshot.fiber.safepoint_id = 0;
    snapshot.fiber.fn_symbol_id = 0;
    snapshot.fiber.channel_symbol_id = 0;

    snapshot.audit = audit;
    snapshot.relocations = std::move(relocations);
    snapshot.handles = std::move(handles);
    snapshot.symbols = std::move(symbols);
    snapshot.symbol_epoch = migration::kSymbolEpoch;
    snapshot.build_id_hash = migration::SelfBuildIdHash();
    snapshot.safepoint_slots.clear();
    snapshot.frames.clear();
    {
        std::vector<std::string> names;
        names.reserve(snapshot.symbols.size());
        for (const auto& symbol : snapshot.symbols) {
            names.push_back(symbol.name);
        }
        snapshot.symbol_hash = migration::SymbolTable::HashNames(names);
    }
    {
        std::vector<std::string> manifest;
        manifest.reserve(modules.size());
        for (const auto& module : modules) {
            manifest.push_back(module.key);
        }
        snapshot.symbol_manifest = manifest;
        snapshot.symbol_table_hash =
            migration::SymbolTable::HashNames(manifest);
    }
    snapshot.flags = migration::kFlagCrossProcessReady |
                     migration::kFlagSymbolized;
    if (audit.code_ptrs != 0) {
        snapshot.flags |= migration::kFlagHasCodePointers;
    }
    if (audit.stack_ptrs != 0) {
        snapshot.flags |= migration::kFlagHasStackPointers;
    }
    if (!snapshot.handles.empty()) {
        snapshot.flags |= migration::kFlagHasHandles;
    }
    {
        std::ostringstream summary;
        summary << "go2cpp Fiber 迁移镜像 v3：fiber#" << m_impl->m_id
                << "，栈 " << snapshot.stack_bytes << " 字节，"
                << snapshot.symbols.size() << " 个模块、"
                << snapshot.relocations.size() << " 条重定位、"
                << snapshot.handles.size() << " 个句柄；指针审计 stack="
                << audit.stack_ptrs << " symbol=" << audit.symbol_ptrs
                << " code=" << audit.code_ptrs << " heap=" << audit.heap_ptrs
                << " handle=" << audit.handle_ptrs
                << " other=" << audit.other_ptrs;
        snapshot.summary = summary.str();
    }

    std::string write_error;
    if (!migration::WriteSnapshotFile(path, snapshot, &write_error)) {
        return fail("写入迁移镜像失败：" + write_error);
    }
    return true;
}

std::unique_ptr<Fiber> Fiber::ImportMigrationImage(
    const std::string& path, const FiberMigrationOptions& options,
    std::string* error) {
    const auto fail = [error](const std::string& message) {
        if (error != nullptr) {
            *error = message;
        }
        return std::unique_ptr<Fiber>();
    };

    migration::Snapshot snapshot;
    std::string read_error;
    if (!migration::ReadSnapshotFile(path, &snapshot, &read_error)) {
        return fail("读取迁移镜像失败：" + read_error);
    }
    (void)options.verify_signature;
    if (options.verify_build_id) {
        // 读取层已经做过一次；这里再显式检查一次，保证错误信息明确指向
        // 「可执行文件不同」而不是后续的模块表缺失。
        const std::uint64_t self_build = migration::SelfBuildIdHash();
        if (snapshot.build_id_hash != 0 && self_build != 0 &&
            snapshot.build_id_hash != self_build) {
            return fail("快照的可执行文件 build-id 与当前进程不匹配"
                        "（代码布局不同，拒绝恢复）");
        }
    }
    if (snapshot.wait_kind != migration::kWaitNone &&
        snapshot.wait_kind != migration::kWaitChannelRecv) {
        return fail("当前只支持接收等待（<-ch）的迁移镜像");
    }
    if (snapshot.stack_bytes == 0 || snapshot.stack.empty()) {
        return fail("迁移镜像没有 Fiber 栈内容");
    }
    if (snapshot.stack_bytes > snapshot.stack_size) {
        return fail("迁移镜像的栈使用量超过栈大小");
    }
    if (snapshot.wait_kind != migration::kWaitNone && options.channel == nullptr) {
        return fail("迁移镜像包含通道等待状态，导入选项必须提供 channel");
    }

    const auto modules = MigrationEnumerateModules();
    std::map<std::string, const MigrationModuleSpan*> module_by_key;
    for (const auto& module : modules) {
        module_by_key[module.key] = &module;
    }
    std::map<std::uint32_t, std::uint64_t> module_bases;
    for (const auto& symbol : snapshot.symbols) {
        if (symbol.name.rfind(kMigrationModulePrefix, 0) != 0) {
            continue;
        }
        const auto found = module_by_key.find(symbol.name);
        if (found == module_by_key.end()) {
            return fail("迁移镜像引用的模块未加载：" + symbol.name);
        }
        if (!symbol.display.empty()) {
            std::uint64_t expected = 0;
            std::uint64_t actual = 0;
            if (!MigrationParseHexU64(symbol.display, &expected)) {
                return fail("迁移镜像的模块 build-id 字段损坏：" + symbol.name);
            }
            if (expected != 0) {
                if (!MigrationReadBuildIdHash(found->second->path, &actual) ||
                    actual != expected) {
                    return fail("模块 build-id 不匹配（版本漂移，拒绝恢复）：" +
                                symbol.name);
                }
            }
        }
        module_bases[symbol.id] = found->second->base;
    }

    const std::size_t usable = MigrationRoundUpStackSize(
        std::max<std::size_t>(Fiber::DefaultStackSize(),
                              static_cast<std::size_t>(snapshot.stack_bytes)));
    auto stack = std::make_unique<FiberStack>(usable, 0U, false);
    const auto new_top = reinterpret_cast<std::uint64_t>(stack->stack_pointer());
    const auto new_bottom = reinterpret_cast<std::uint64_t>(stack->bottom());
    if (new_top - new_bottom < snapshot.stack_bytes) {
        return fail("新栈容量不足");
    }
    const std::uint64_t new_context = new_top - snapshot.stack_bytes;
    std::memcpy(reinterpret_cast<void*>(new_context), snapshot.stack.data(),
                snapshot.stack.size());

    auto fiber = std::unique_ptr<Fiber>(new Fiber(Function{}));
    Impl* const impl = fiber->m_impl.get();

    std::map<std::uint32_t, std::uint64_t> handle_addresses;
    std::uint64_t pending_slot = 0;
    const migration::HandleRecord* node_handle = nullptr;
    const migration::HandleRecord* control_handle = nullptr;
    std::uint64_t channel_value_bytes = 0;
    for (const auto& handle : snapshot.handles) {
        if (handle.type == kMigrationHandleFiber) {
            handle_addresses[handle.id] =
                reinterpret_cast<std::uint64_t>(fiber.get());
        } else if (handle.type == kMigrationHandleImpl) {
            handle_addresses[handle.id] = reinterpret_cast<std::uint64_t>(impl);
        } else if (handle.type == kMigrationHandleRecord) {
            handle_addresses[handle.id] =
                reinterpret_cast<std::uint64_t>(impl->m_record.get());
        } else if (handle.type == kMigrationHandleChannel) {
            if (options.channel == nullptr) {
                return fail("迁移镜像包含通道等待状态，导入选项必须提供 channel");
            }
            if (handle.payload.size() < 3U * sizeof(std::uint64_t)) {
                return fail("通道句柄内容损坏");
            }
            const std::uint64_t expected_size =
                MigrationDecodeU64(handle.payload.data(), handle.payload.size(), 0);
            if (expected_size != options.channel->MigrationObjectSize()) {
                return fail("通道对象大小不匹配（等待值类型或通道实现不同）");
            }
            channel_value_bytes = MigrationDecodeU64(
                handle.payload.data(), handle.payload.size(), 2U * sizeof(std::uint64_t));
            handle_addresses[handle.id] =
                options.channel->MigrationObjectAddress();
        } else if (handle.type == kMigrationHandleStaleCaller ||
                   handle.type == kMigrationHandleCleared) {
            handle_addresses[handle.id] = 0;
        } else if (handle.type == kMigrationHandleWaitSlot) {
            if (handle.payload.size() < sizeof(std::uint64_t)) {
                return fail("等待槽句柄内容损坏");
            }
            const std::uint64_t offset =
                MigrationDecodeU64(handle.payload.data(), handle.payload.size(), 0);
            if (offset + 2U * sizeof(std::uint64_t) > snapshot.stack_bytes) {
                return fail("等待槽偏移超出栈范围");
            }
            pending_slot = new_context + offset;
        } else if (handle.type == kMigrationHandleWaitNode) {
            node_handle = &handle;
        } else if (handle.type == kMigrationHandleWaitControl) {
            control_handle = &handle;
        } else {
            return fail("未知的迁移句柄类型：" + handle.type);
        }
    }

    if (snapshot.wait_kind != migration::kWaitNone) {
        if (node_handle == nullptr || control_handle == nullptr) {
            return fail("迁移镜像缺少等待节点/控制块句柄");
        }
        if (options.channel == nullptr) {
            return fail("迁移镜像包含通道等待状态，导入选项必须提供 channel");
        }
        ChannelWaitState state;
        state.kind = 1;
        state.channel_address = snapshot.channel_va;
        state.node_address = node_handle->old_address;
        state.control_block = control_handle->old_address;
        state.pending_slot = pending_slot;
        state.value_bytes = channel_value_bytes;
        ChannelWaitState adopted;
        std::string adopt_error;
        if (!options.channel->AdoptWaitState(state, &adopted, &adopt_error)) {
            return fail("把等待者挂回通道失败：" + adopt_error);
        }
        handle_addresses[node_handle->id] = adopted.node_address;
        handle_addresses[control_handle->id] = adopted.control_block;
        options.channel->ReleaseMigrationHold();
    }

    for (const auto& relocation : snapshot.relocations) {
        if (relocation.slot_offset + sizeof(std::uint64_t) > snapshot.stack_bytes) {
            return fail("重定位槽偏移超出栈范围");
        }
        std::uint64_t value = 0;
        if (relocation.kind == migration::kRelocStack) {
            value = new_context + static_cast<std::uint64_t>(relocation.addend);
        } else if (relocation.kind == migration::kRelocSymbol) {
            const auto found = module_bases.find(relocation.target_id);
            if (found == module_bases.end()) {
                return fail("重定位引用了未解析的模块 id " +
                            std::to_string(relocation.target_id));
            }
            value = found->second + static_cast<std::uint64_t>(relocation.addend);
        } else if (relocation.kind == migration::kRelocHandle) {
            const auto found = handle_addresses.find(relocation.target_id);
            if (found == handle_addresses.end()) {
                return fail("重定位引用了未重建的句柄 id " +
                            std::to_string(relocation.target_id));
            }
            if (relocation.addend < 0) {
                return fail("句柄重定位的偏移为负");
            }
            value = found->second + static_cast<std::uint64_t>(relocation.addend);
        } else {
            return fail("未知的重定位类型 " + std::to_string(relocation.kind));
        }
        std::memcpy(reinterpret_cast<void*>(new_context + relocation.slot_offset),
                    &value, sizeof(value));
    }

    impl->m_stack = std::move(stack);
    // 迁移导入的栈同样需要固化实际增长属性；否则 resume 热路径会认为
    // 这不是可增长栈，SIGSEGV 处理器拿不到正确的栈边界。
    impl->m_stack_growable_active = impl->m_stack->growable();
    impl->m_stack_size = usable;
    impl->m_context = reinterpret_cast<void*>(static_cast<std::uintptr_t>(new_context));
    impl->m_caller = nullptr;
    impl->m_migration_enabled.store(true, std::memory_order_release);
    impl->m_migration_wait_active.store(false, std::memory_order_release);
    impl->m_migration_channel = nullptr;
    impl->m_migration_node = nullptr;
    impl->m_migration_pending_slot = nullptr;
    impl->m_migration_kind = 0;
    impl->m_record->state.store(FiberState::Suspended, std::memory_order_release);
    impl->m_switch.store(StateBits(FiberState::Suspended),
                         std::memory_order_release);
    impl->m_record->reason.store(SuspendReason::Park, std::memory_order_release);
    impl->m_record->alive.store(true, std::memory_order_release);
    return fiber;
}

#endif  // GO2CPP_MIGRATION_API

// ===========================================================================
// Fiber 链样本（debug）：父链节点 = gid / 状态 / 任务函数 / 栈范围
//
// 放在 fiber.cpp 的原因：只有这里能读到 FiberRecord 的内部元数据；样本表
// 也随 go2cpp_fiber 一起导出，debug_dump 视图通过 LookupFiberChain 读取。
// ===========================================================================
namespace debug {
namespace {

constexpr std::uint32_t kDefaultChainEvery = 8;

struct ChainTable {
    std::mutex mutex;
    std::vector<FiberChainSample> samples; ///< index = id - 1
    std::unordered_map<std::uint64_t, FiberChainId> by_hash;
    std::atomic<std::uint64_t> dropped{0};
};

[[maybe_unused]] ChainTable& ChainSamples() {
    static ChainTable* table = new ChainTable();
    return *table;
}

[[maybe_unused]] std::uint64_t HashChain(const FiberChainSample& sample) noexcept {
    std::uint64_t hash = 1469598103934665603ULL;
    const auto mix = [&hash](std::uint64_t value) {
        for (int byte = 0; byte < 8; ++byte) {
            hash ^= (value >> (byte * 8)) & 0xFFU;
            hash *= 1099511628211ULL;
        }
    };
    for (const auto& node : sample.nodes) {
        mix(node.fiber_id);
        mix(node.gid);
        mix(node.state);
        mix(node.depth);
        mix(node.stack_low);
        mix(node.stack_high);
        for (const char ch : node.function) {
            hash ^= static_cast<unsigned char>(ch);
            hash *= 1099511628211ULL;
        }
    }
    return hash;
}

[[maybe_unused]] std::uint64_t SteadyNs() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

[[maybe_unused]] std::uint32_t ThreadHash() noexcept {
    return static_cast<std::uint32_t>(
        std::hash<std::thread::id>{}(std::this_thread::get_id()));
}

}  // namespace

const char* FiberStateNameForDebug(std::uint8_t state) noexcept {
    switch (static_cast<FiberState>(state)) {
        case FiberState::Ready: return "Ready";
        case FiberState::Running: return "Running";
        case FiberState::Suspended: return "Suspended";
        case FiberState::Completed: return "Completed";
        case FiberState::Failed: return "Failed";
    }
    return "kUnknown";
}

namespace {

/// 采样周期按 2^shift 放大（v7：链捕获也受全局采样位移约束）。
[[maybe_unused]] std::uint32_t ScaleChainEvery(std::uint32_t every,
                              std::uint32_t shift) noexcept {
    if (every <= 1U) {
        every = 1U;
    }
    if (shift == 0U) {
        return every;
    }
    const std::uint32_t cap = 0xFFFFFFFFU >> shift;
    return every > cap ? 0xFFFFFFFFU : (every << shift);
}

/// 链捕获核心（采样判定已在入口完成）。
[[maybe_unused]] FiberChainId CaptureFiberChainCore(std::uint64_t gid) noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    try {
        Fiber* const current = Fiber::Current();
        FiberContextSnapshot frames = current != nullptr
                                          ? current->context_snapshot()
                                          : Fiber::CurrentContextSnapshot();
        if (frames.size() > kMaxFiberChainNodes) {
            frames.erase(frames.begin(),
                         frames.end() - static_cast<std::ptrdiff_t>(
                                            kMaxFiberChainNodes));
        }
        FiberChainSample sample;
        sample.gid = gid;
        sample.thread_id = ThreadHash();
        sample.ts_ns = SteadyNs();
        sample.nodes.reserve(frames.size());
        for (const auto& frame : frames) {
            FiberChainNode node;
            node.fiber_id = frame.id;
            node.gid = frame.execution.task_id != 0
                           ? frame.execution.task_id
                           : (frame.main_fiber ? 0U : gid);
            node.state = static_cast<std::uint8_t>(frame.state);
            node.suspend_reason =
                static_cast<std::uint8_t>(frame.suspend_reason);
            node.depth = static_cast<std::uint32_t>(frame.depth);
            node.alive = frame.alive;
            node.main_fiber = frame.main_fiber;
            if (frame.main_fiber) {
                node.function = "<main>";
            } else {
                std::lock_guard<std::mutex> lock(FiberMetaMutex());
                const auto it = FiberMetaMap().find(frame.id);
                if (it != FiberMetaMap().end()) {
                    node.function = it->second.function;
                    node.stack_low = it->second.stack_low;
                    node.stack_high = it->second.stack_high;
                    node.stack_known = it->second.stack_known;
                }
            }
            sample.nodes.push_back(std::move(node));
        }
        const std::uint64_t hash = HashChain(sample);
        ChainTable& table = ChainSamples();
        std::lock_guard<std::mutex> lock(table.mutex);
        const auto found = table.by_hash.find(hash);
        if (found != table.by_hash.end()) {
            FiberChainSample& existing = table.samples[found->second - 1U];
            if (existing.nodes.size() == sample.nodes.size()) {
                bool same = true;
                for (std::size_t i = 0; i < sample.nodes.size(); ++i) {
                    if (existing.nodes[i].fiber_id != sample.nodes[i].fiber_id ||
                        existing.nodes[i].function != sample.nodes[i].function) {
                        same = false;
                        break;
                    }
                }
                if (same) {
                    ++existing.refs;
                    return existing.id;
                }
            }
        }
        if (table.samples.size() >= kMaxFiberChains) {
            table.dropped.fetch_add(1, std::memory_order_relaxed);
            return 0;
        }
        sample.id = static_cast<FiberChainId>(table.samples.size() + 1U);
        sample.refs = 1;
        table.samples.push_back(std::move(sample));
        table.by_hash[hash] = table.samples.back().id;
        return table.samples.back().id;
    } catch (...) {
        return 0;
    }
#else
    (void)gid;
    return 0;
#endif
}

}  // namespace

FiberChainId CaptureFiberChain(std::uint64_t gid, bool critical) noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    static thread_local std::uint32_t counter = 0;
    ++counter;
    std::uint32_t every = FiberChainSampleEvery();
    if (!critical) {
        every = ScaleChainEvery(every, DebugConfig::SampleShift());
        if (every > 1U && (counter % every) != 0U) {
            return 0;
        }
    }
    return CaptureFiberChainCore(gid);
#else
    (void)gid;
    (void)critical;
    return 0;
#endif
}

FiberChainId CaptureFiberChainForResource(std::uint64_t gid,
                                          bool critical) noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    // v7：资源事件走独立周期，critical（park/阻塞/唤醒）同样受约束。
    // 与 CaptureStackSampleForResource 配对，共同把 FULL 下的捕获成本
    // 从「每条事件」降到「每 16 条事件」再乘采样位移。
    (void)critical;
    static thread_local std::uint32_t counter = 0;
    ++counter;
    const std::uint32_t every = ScaleChainEvery(
        ResourceChainSampleEvery(), DebugConfig::SampleShift());
    if (every > 1U && (counter % every) != 1U) {
        return 0;
    }
    return CaptureFiberChainCore(gid);
#else
    (void)gid;
    (void)critical;
    return 0;
#endif
}

bool LookupFiberChain(FiberChainId id, FiberChainSample* out) {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    if (out == nullptr || id == 0) {
        return false;
    }
    ChainTable& table = ChainSamples();
    std::lock_guard<std::mutex> lock(table.mutex);
    if (id > table.samples.size()) {
        return false;
    }
    *out = table.samples[id - 1U];
    return true;
#else
    (void)id;
    (void)out;
    return false;
#endif
}

std::size_t FiberChainCount() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    ChainTable& table = ChainSamples();
    std::lock_guard<std::mutex> lock(table.mutex);
    return table.samples.size();
#else
    return 0;
#endif
}

std::uint64_t FiberChainDropped() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    return ChainSamples().dropped.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

void ResetFiberChains() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    ChainTable& table = ChainSamples();
    std::lock_guard<std::mutex> lock(table.mutex);
    table.samples.clear();
    table.by_hash.clear();
    table.dropped.store(0, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> meta_lock(FiberMetaMutex());
        FiberMetaTable& table = FiberMetaTableRef();
        table.entries.clear();
        table.order.clear();
        table.order_pos.clear();
    }
#endif
}

#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
namespace {
// 非平凡 thread_local 是 MinGW emutls 析构崩溃源（见文件顶部注释）。
thread_local std::string* t_next_fiber_name = nullptr;
}  // namespace
#endif

#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
namespace {
/// @brief 懒初始化「下一个 Fiber 名字」的平凡 TLS 指针（故意泄漏，见文件顶部注释）。
std::string& NextFiberNameSlot() noexcept {
    if (t_next_fiber_name == nullptr) {
        t_next_fiber_name = new (std::nothrow) std::string();
    }
    static std::string fallback;
    return t_next_fiber_name != nullptr ? *t_next_fiber_name : fallback;
}
}  // namespace
#endif

void SetNextFiberName(const char* name) noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    try {
        std::string& slot = NextFiberNameSlot();
        if (name != nullptr) {
            slot.assign(name);
        } else {
            slot.clear();
        }
    } catch (...) {
        // 名字只是调试信息，失败时静默清空，不影响调度。
        NextFiberNameSlot().clear();
    }
#else
    (void)name;
#endif
}

const char* TakeNextFiberName() noexcept {
#if defined(GO2CPP_DEBUG_DUMP) && GO2CPP_DEBUG_DUMP
    std::string& slot = NextFiberNameSlot();
    if (slot.empty()) {
        return nullptr;
    }
    static thread_local std::string* taken = nullptr;
    if (taken == nullptr) taken = new (std::nothrow) std::string();
    if (taken == nullptr) return nullptr;
    try {
        *taken = slot;
    } catch (...) {
        return nullptr;
    }
    slot.clear();
    return taken->c_str();
#else
    return nullptr;
#endif
}

}  // namespace debug


}  // namespace go2cpp
