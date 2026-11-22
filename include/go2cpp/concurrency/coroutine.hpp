#pragma once

/**
 * @file coroutine.hpp
 * @brief 通用协作式协程运行时（有栈协程：POSIX ucontext / Windows Fiber）。
 *
 * @details 来源：`go2cpp::tunnel::detail::FiberRuntime`（tunnel 模块 T-04，
 *          提交 621f116）。本次**实现原样迁移**为
 *          `go2cpp::concurrency::CoroutineRuntime`，只改类名与命名空间；
 *          隧道侧保留 `detail::FiberRuntime` 兼容层，行为零变化。
 *
 * ## 设计
 *
 * - **平台抽象**：换栈原语只有两个——
 *   `MakeFiberContext()`（建初始上下文）与 `JumpContext` 包装（切换）。
 *   POSIX 走 `getcontext/makecontext/swapcontext`；Windows 走项目已有的
 *   `go2cpp::detail::MakeContext/JumpContext`（`src/concurrency/
 *   context_backend_win32.cpp`：`CreateFiber`/`SwitchToFiber` 原生后端；
 *   `context_backend_win32_asm.cpp` + `ctx_switch_win64.asm` 为
 *   `GO2CPP_FIBER_BACKEND=asm` 时的同一 ABI 实现）。
 * - **栈**：每个协程有独立栈（默认 32 KiB，可配置）。POSIX 由本类
 *   `malloc/free` 管理并缓存；Windows 由 `CreateFiber` 管理（预留在
 *   `context_backend_win32.cpp` 内统一抬高到 8 MiB、按访问提交），本类不接管。
 * - **K 条 worker（默认 4）**：每条 worker 自己 poll 分管的 fd 与唤醒 pipe，
 *   同时把到期的 `Sleep()` 放回 ready 队列。
 * - **唯一阻塞点**：`WaitFd()` / `Sleep()`；协程内**不得**调用会阻塞线程的
 *   接口（阻塞 read/write、SSL_read、condition_variable::wait），否则会卡住
 *   整条 worker。
 * - **TLS / Windows 回退由调用方处理**：TLS 连接不进入协程模式；Windows 侧
 *   与 POSIX 同构，不再退化为每任务一线程（本文件只提供运行时，是否启用由
 *   tunnel 的 `m_fiber_mode` 决定）。
 *
 * ## Windows 平台适配（与 POSIX 的差异）
 *
 * 1. **Windows 定时器粒度**：默认 15.6 ms，`poll`/`Sleep` 的 1–2 ms 超时会退化，
 *    worker 入口 `timeBeginPeriod(1)`、退出 `timeEndPeriod(1)` 配对（进程级
 *    引用计数）。
 * 2. **没有可 poll 的唤醒 pipe**：`WakeWorker()` 为空操作，Spawn 的可见延迟
 *    上界 = worker 的 poll 超时（2 ms）；fd 事件与定时等待仍是立即返回。
 * 3. **WSAPoll**：MinGW 的 `platform/net_types.hpp` 把 `poll` 降级为 `select`，
 *    而 `select` 的 `fd_set` 只有 64 个槽——1000 并发时每个 worker 的等待集合
 *    远超 64，会越界写。Windows 路径改为**动态解析 `WSAPoll`**（ws2_32.dll，
 *    Vista+ 必有），失败才退回 `select` 并按 60 个一批限量。
 * 4. **错误码域**：`WaitFd` 的普通线程回退把 Winsock 码经
 *    `platform::WsaToErrno` 归一为 errno（`WSAEWOULDBLOCK=10035` 与
 *    `EAGAIN=11` 是两套值）。
 * 5. **fiber 只能在运行它的线程创建**：`Spawn()` 在 Windows 上只入队
 *    `pending`，worker 线程用 `detail::MakeContext` 建 fiber（与试点
 *    `tunnel/win_fiber_runtime.hpp` 的结论一致）。
 * 6. **thread_local 只用 POD 指针**：MinGW 的 `thread_local` 析构
 *    （`__cxa_thread_atexit` → `run_dtor_list`）在 fiber 切换下会踩堆损坏；
 *    本文件的 `tl_worker/tl_fiber/tl_launch` 都是裸指针，不注册析构。
 *
 * ## 并发/失败语义
 *
 * - `Spawn()` 任意线程可调；返回 false 表示未启动或资源不足。
 * - 协程体内抛出的异常被就地吞掉（穿越 ucontext/Fiber 栈会 std::terminate）。
 * - `Stop()` 幂等：唤醒所有等待者、等协程退出（最多 5 s），join worker。
 * - 不变量：`Stop()` 返回后不再有协程运行；`Spawn()` 在停止后返回 false。
 *
 * @author go2cpp contributors
 * @date 2026-11-22
 * @copyright MIT License
 */

#include "go2cpp/platform/net_types.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#if defined(_WIN32)

#include "go2cpp/concurrency/detail/context_backend.hpp"
#include "go2cpp/platform/last_error.hpp"
#include "go2cpp/platform/socket_compat.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <timeapi.h>

#else

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <ucontext.h>
#include <unistd.h>

#endif

namespace go2cpp {
namespace concurrency {

#if defined(_WIN32)

/// @brief Windows 侧的平台私有实现（不属于公开 API）。
namespace coroutine_detail {

/// @brief `WSAPoll` 的函数指针类型（动态解析，避免 MinGW 的 select 回退）。
/// @details 参数用系统 `WSAPOLLFD`（net_types.hpp 已 `using pollfd = WSAPOLLFD`），
///          布局与 `WSAPoll` 的契约一致；`WSAAPI` 在 x64 上就是默认约定。
using WsaPollFn = int(WSAAPI*)(WSAPOLLFD*, ULONG, INT);

/// @brief 解析 `ws2_32.dll` 的 `WSAPoll`（进程内一次）。
/// @return 函数指针；解析失败返回 nullptr（调用方退回 `select` 分批）。
inline WsaPollFn WsaPollProc() noexcept {
    static const WsaPollFn proc = []() -> WsaPollFn {
        HMODULE module = ::GetModuleHandleW(L"ws2_32.dll");
        if (module == nullptr) {
            module = ::LoadLibraryW(L"ws2_32.dll");
        }
        if (module == nullptr) {
            return nullptr;
        }
        // 经 void* + memcpy 转换：MinGW 的 -Wcast-function-type 不接受
        // FARPROC→WsaPollFn 的 direct reinterpret_cast（Win32 上两者 ABI
        // 同宽，memcpy 是标准的「按位取函数指针」写法）。
        void* raw = reinterpret_cast<void*>(::GetProcAddress(module, "WSAPoll"));
        WsaPollFn fn = nullptr;
        static_assert(sizeof(fn) == sizeof(raw), "FARPROC size mismatch");
        std::memcpy(&fn, &raw, sizeof(fn));
        return fn;
    }();
    return proc;
}

/// @brief Windows 的 poll 入口（一个 fd 批次）。
/// @param fds [in,out] `WSAPOLLFD` 数组；`revents` 由内核写回。
/// @param count [in] 数组长度。
/// @param timeout_ms [in] 超时毫秒（>=0；负数按无限处理）。
/// @return >0 就绪个数；0 超时；-1 失败（错误码在 `WSAGetLastError()`）。
///
/// ## 为什么不用 `net_types.hpp` 的 `::poll`
/// MinGW 上它被降级为 `select` + `fd_set`（`FD_SETSIZE = 64`）：1000 并发时
/// 单个 worker 的等待集合可达 250 个 socket，`FD_SET` 会越过数组写坏栈。
/// 这里优先走 `WSAPoll`（无 64 上限）；只有解析失败才退回 select，并把批次
/// 限制在 60 个以内（留出余量），剩余 fd 由下一轮 0 超时补查。
inline int PollWindows(WSAPOLLFD* fds, std::size_t count, int timeout_ms) noexcept {
    if (fds == nullptr || count == 0) {
        const int wait = timeout_ms > 0 ? timeout_ms : 0;
        if (wait > 0) {
            ::Sleep(static_cast<DWORD>(wait));
        }
        return 0;
    }
    if (WsaPollFn proc = WsaPollProc()) {
        return proc(fds, static_cast<ULONG>(count),
                    timeout_ms < 0 ? -1 : timeout_ms);
    }
    // 回退：select 实现（单批 <= 60，避免 fd_set 溢出）。
    const std::size_t batch = std::min<std::size_t>(count, 60U);
    return static_cast<int>(::poll(fds, static_cast<nfds_t>(batch),
                                   timeout_ms));
}

}  // namespace coroutine_detail

#endif  // _WIN32

/**
 * @brief 协作式协程运行时（POSIX ucontext / Windows Fiber 双后端）。
 *
 * ## 定位
 * 通用协程执行器：每条连接 / 任务在 `Spawn()` 投递的协程里跑线性代码，
 * 阻塞的 fd 等待改写为 `WaitFd()`（隧道等模块按需复用）。
 *
 * ## 并发/失败语义
 * - `Spawn()` 任意线程可调；协程固定在一个 worker 上，不迁移。
 * - 协程体内抛出的异常被就地吞掉（穿越 ucontext/Fiber 栈会 std::terminate）。
 * - `Stop()` 幂等：唤醒所有等待者、等协程退出（最多 5 s），join worker。
 * - 不变量：`Stop()` 返回后不再有协程运行；`Spawn()` 在停止后返回 false。
 */
class CoroutineRuntime {
public:
    CoroutineRuntime() = default;
    ~CoroutineRuntime() { Stop(); }

    CoroutineRuntime(const CoroutineRuntime&) = delete;
    CoroutineRuntime& operator=(const CoroutineRuntime&) = delete;

    /// @brief 启动 worker 线程。
    /// @param workers worker 数（建议 2–8；每 worker 一条 OS 线程）。
    /// @param stack_bytes 每个协程栈大小（默认 32 KiB）。Windows 上由
    ///        `CreateFiber` 托管，`context_backend_win32.cpp` 会统一抬高预留。
    /// @return 成功 true；已启动或线程创建失败 false。
    bool Start(int workers = 4, std::size_t stack_bytes = 32U * 1024U);

    /// @brief 停止并回收（幂等）。
    void Stop();

    /// @brief 是否已启动。
    bool started() const noexcept {
        return m_started.load(std::memory_order_acquire);
    }

    /// @brief 投递一个协程。
    /// @return true 已入队；false 未启动或资源不足（调用方按失败处理）。
    bool Spawn(std::function<void()> fn);

    /// @brief 当前线程是否跑在协程上（决定 IO 走协程等待还是阻塞调用）。
    static bool InFiber() noexcept { return tl_fiber != nullptr; }

    /**
     * @brief 等待 fd 就绪（协程上让出 CPU；普通线程退化为一次 poll）。
     * @return 0 就绪；ETIMEDOUT 超时；ECANCELED 运行时已停止；其它 errno。
     */
    static int WaitFd(SocketHandle fd, short events, int timeout_ms);

    /// @brief 定时等待（协程上让出；普通线程 sleep_for）。
    static void Sleep(int ms);

private:
    /// 一个协程：独立栈 + 保存的执行上下文 + 等待结果。
    struct Fiber {
#if defined(_WIN32)
        /// `detail::MakeContext` 返回的 `CreateFiber` 句柄；nullptr = 创建失败。
        detail::Context ctx = nullptr;
#else
        ucontext_t ctx{};
        char* stack = nullptr;
        std::size_t stack_size = 0;
#endif
        std::function<void()> fn;
        CoroutineRuntime* runtime = nullptr;
        bool finished = false;
        /// WaitFd/Sleep 的唤醒结果（0 / ETIMEDOUT / ECANCELED）。
        int wait_result = 0;
        /// Sleep 到期时刻（毫秒）；-1 表示不在定时队列。
        std::int64_t wake_at_ms = -1;
    };

    struct Waiter {
        Fiber* fiber = nullptr;
        SocketHandle fd = kInvalidSocket;
        short events = 0;
        std::int64_t deadline_ms = -1;  ///< -1 表示无限等待。
    };

    struct Worker {
        std::thread thread;
#if defined(_WIN32)
        /// 调度器 fiber（`ConvertThreadToFiberEx` 把 worker 线程自己转成 fiber）。
        detail::Context sched = nullptr;
        /// 待建 fiber 的任务：fiber 只能在运行它的线程创建（Spawn 只入队）。
        std::deque<std::function<void()>> pending;
        /// Start() 需要把 `ConvertThreadToFiberEx` 失败暴露在返回值上。
        std::atomic<bool> init_done{false};
        std::atomic<bool> init_ok{false};
#else
        ucontext_t sched{};
        std::vector<char*> free_stacks;
        int wake_read = -1;
        int wake_write = -1;
#endif
        std::deque<Fiber*> ready;
        /// 等待队列：fd → 该 fd 上的等待者列表（每个 Waiter 一个节点）。
        ///
        /// @details 模型对齐权威实现：**libuv `uv__io_t`**（每个 fd 一个
        /// watcher，poll 集合按 fd 去重）+ **Go runtime `sudog`**（每次等待
        /// 一个独立节点，醒来只摘自己）。旧实现 `key=(fd<<16)|events` 的单
        /// 槽 map 会让「读协程等 POLLIN + TLS 写协程因 WANT_READ 也等
        /// POLLIN」的后注册者覆盖先注册者 → 丢唤醒、协程永久挂起（P0）。
        std::map<SocketHandle, std::vector<Waiter>> waiters;
        std::vector<Fiber*> sleepers;
        std::mutex mutex;
        bool stop = false;
    };

    /// @brief POSIX 协程入口（无参数：`makecontext` 的入口签名）。
    static void FiberEntryPosix();
#if defined(_WIN32)
    /// @brief Windows 协程入口（`detail::Entry` 签名）。
    static void FiberEntryWin32(detail::Transfer transfer) noexcept;
#endif
    static void WorkerLoop(CoroutineRuntime* runtime, Worker* worker);
    static std::int64_t NowMs();
    static void WakeWorker(Worker* worker);
    /// @brief 建一个协程上下文（POSIX：makecontext；Windows：CreateFiber）。
    bool MakeFiberContext(Worker* /*worker*/, Fiber* fiber);
    void RecycleFiber(Worker* worker, Fiber* fiber);

    std::vector<std::unique_ptr<Worker>> m_workers;
    std::atomic<bool> m_started{false};
    std::atomic<std::size_t> m_next{0};
    std::atomic<std::size_t> m_active{0};
    std::size_t m_stack_bytes = 32U * 1024U;
    std::mutex m_idle_mutex;
    std::condition_variable m_idle_cv;
#if defined(_WIN32)
    std::mutex m_init_mutex;
    std::condition_variable m_init_cv;
#endif

    inline static thread_local Worker* tl_worker = nullptr;
    inline static thread_local Fiber* tl_fiber = nullptr;
    inline static thread_local Fiber* tl_launch = nullptr;
};

/// @brief 协程栈上限（超过此数目的空闲栈立即 free，避免压测后 RSS 不回落）。
constexpr std::size_t kFiberStackCache = 32U;

inline std::int64_t CoroutineRuntime::NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

inline void CoroutineRuntime::WakeWorker(Worker* worker) {
#if defined(_WIN32)
    // Windows 没有可 poll 的唤醒句柄（CreateEvent 进不了 WSAPoll）；worker 的
    // 2 ms poll 超时就是唤醒上界，Spawn 的可见延迟 <= 2 ms。
    (void)worker;
#else
    if (worker == nullptr || worker->wake_write < 0) {
        return;
    }
    const char token = 'w';
    // 写阻塞时说明唤醒事件已经排队（pipe 满），无需再写。
    const ssize_t ignored = ::write(worker->wake_write, &token, 1);
    (void)ignored;
#endif
}

inline bool CoroutineRuntime::MakeFiberContext(Worker* /*worker*/, Fiber* fiber) {
    if (fiber == nullptr) {
        return false;
    }
#if defined(_WIN32)
    fiber->ctx = detail::MakeContext(nullptr, m_stack_bytes,
                                     &CoroutineRuntime::FiberEntryWin32);
    return fiber->ctx != nullptr;
#else
    getcontext(&fiber->ctx);
    fiber->ctx.uc_stack.ss_sp = fiber->stack;
    fiber->ctx.uc_stack.ss_size = fiber->stack_size;
    fiber->ctx.uc_link = nullptr;
    makecontext(&fiber->ctx,
                reinterpret_cast<void (*)()>(&CoroutineRuntime::FiberEntryPosix),
                0);
    return true;
#endif
}

#if defined(_WIN32)

inline void CoroutineRuntime::FiberEntryWin32(detail::Transfer transfer) noexcept {
    // 首次恢复时 `context_backend` 的 trampoline 把 TLS 载荷（调用者句柄 +
    // data）作为 Transfer 传进来；data 即调度器投递的 Fiber*。
    Fiber* fiber = static_cast<Fiber*>(const_cast<void*>(transfer.data));
    if (fiber != nullptr) {
        try {
            if (fiber->fn) {
                fiber->fn();
            }
        } catch (...) {
            // 协程体异常必须就地吞掉：异常跨 Fiber 栈会 std::terminate。
        }
        fiber->fn = nullptr;
        fiber->finished = true;
    }
    // 切回调度器；调度器收到 finished 后 DeleteFiber，本调用正常不返回。
    // 若切换被后端判定为 NO-OP（目标句柄失效），直接返回让 trampoline 的
    // 防御分支（SwitchToFiber(payload.context)）兜底，避免在本栈上死循环。
    Worker* worker = tl_worker;
    if (worker != nullptr && worker->sched != nullptr) {
        for (int attempt = 0; attempt < 2; ++attempt) {
            (void)detail::JumpContext(worker->sched, fiber);
        }
    }
}

#else

inline void CoroutineRuntime::FiberEntryPosix() {
    Fiber* fiber = tl_launch;
    tl_launch = nullptr;
    if (fiber != nullptr) {
        try {
            if (fiber->fn) {
                fiber->fn();
            }
        } catch (...) {
            // 协程体异常必须就地吞掉：异常跨 ucontext 栈会 std::terminate。
        }
        fiber->fn = nullptr;
        fiber->finished = true;
    }
    // 回到调度器栈（uc_link 不可靠：入口是 static 函数，统一显式切回）。
    swapcontext(&fiber->ctx, &tl_worker->sched);
}

#endif  // _WIN32

inline bool CoroutineRuntime::Start(int workers, std::size_t stack_bytes) {
    if (m_started.load(std::memory_order_acquire)) {
        return false;
    }
    const int count = std::max(1, workers);
    m_stack_bytes = std::max<std::size_t>(8U * 1024U, stack_bytes);
    m_workers.clear();
    m_workers.reserve(static_cast<std::size_t>(count));
    for (int index = 0; index < count; ++index) {
        std::unique_ptr<Worker> worker(new (std::nothrow) Worker());
        if (!worker) {
            return false;
        }
#if !defined(_WIN32)
        int fds[2] = {-1, -1};
        if (::pipe(fds) != 0) {
            return false;
        }
        // 唤醒 pipe 必须非阻塞：worker 不在 poll 时写端不能把 Stop() 卡住。
        for (int fd : fds) {
            const int flags = ::fcntl(fd, F_GETFL, 0);
            if (flags >= 0) {
                (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            }
        }
        worker->wake_read = fds[0];
        worker->wake_write = fds[1];
#endif
        m_workers.push_back(std::move(worker));
    }
    m_started.store(true, std::memory_order_release);
    for (const auto& worker : m_workers) {
        try {
            worker->thread = std::thread([this, raw = worker.get()] {
                WorkerLoop(this, raw);
            });
        } catch (...) {
            m_started.store(false, std::memory_order_release);
            for (const auto& started : m_workers) {
                if (started->thread.joinable()) {
                    started->thread.join();
                }
            }
            return false;
        }
    }
#if defined(_WIN32)
    // 等每个 worker 完成 ConvertThreadToFiberEx：初始化失败必须反映在 Start
    // 的返回值上，而不是拖到第一次切换才崩。
    {
        std::unique_lock<std::mutex> lock(m_init_mutex);
        m_init_cv.wait(lock, [this] {
            for (const auto& worker : m_workers) {
                if (!worker->init_done.load(std::memory_order_acquire)) {
                    return false;
                }
            }
            return true;
        });
    }
    for (const auto& worker : m_workers) {
        if (!worker->init_ok.load(std::memory_order_acquire)) {
            for (const auto& started : m_workers) {
                std::lock_guard<std::mutex> lock(started->mutex);
                started->stop = true;
            }
            for (const auto& started : m_workers) {
                if (started->thread.joinable()) {
                    started->thread.join();
                }
            }
            m_workers.clear();
            m_started.store(false, std::memory_order_release);
            return false;
        }
    }
#endif
    return true;
}

inline void CoroutineRuntime::Stop() {
    if (!m_started.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    for (const auto& worker : m_workers) {
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            worker->stop = true;
        }
        WakeWorker(worker.get());
    }
    // 等协程退出：正常路径毫秒级（等待者被唤醒后走向 EOF/取消分支）。
    {
        std::unique_lock<std::mutex> lock(m_idle_mutex);
        m_idle_cv.wait_for(lock, std::chrono::seconds(5),
                           [this] { return m_active.load() == 0; });
    }
    for (const auto& worker : m_workers) {
        if (worker->thread.joinable()) {
            worker->thread.join();
        }
#if !defined(_WIN32)
        for (char* stack : worker->free_stacks) {
            std::free(stack);
        }
        worker->free_stacks.clear();
        if (worker->wake_read >= 0) {
            ::close(worker->wake_read);
        }
        if (worker->wake_write >= 0) {
            ::close(worker->wake_write);
        }
        worker->wake_read = -1;
        worker->wake_write = -1;
#endif
    }
}

inline bool CoroutineRuntime::Spawn(std::function<void()> fn) {
    if (!m_started.load(std::memory_order_acquire) || m_workers.empty()) {
        return false;
    }
    Worker* worker =
        m_workers[m_next.fetch_add(1, std::memory_order_relaxed) %
                  m_workers.size()]
            .get();
#if defined(_WIN32)
    // fiber 只能在运行它的线程创建：Spawn 只入队，由 worker 建上下文。
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        if (worker->stop) {
            return false;
        }
        worker->pending.push_back(std::move(fn));
    }
    m_active.fetch_add(1, std::memory_order_acq_rel);
    return true;
#else
    Fiber* fiber = nullptr;
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        char* stack = nullptr;
        if (!worker->free_stacks.empty()) {
            stack = worker->free_stacks.back();
            worker->free_stacks.pop_back();
        } else {
            stack = static_cast<char*>(std::malloc(m_stack_bytes));
        }
        if (stack == nullptr) {
            return false;
        }
        fiber = new (std::nothrow) Fiber();
        if (fiber == nullptr) {
            std::free(stack);
            return false;
        }
        fiber->stack = stack;
        fiber->stack_size = m_stack_bytes;
        fiber->fn = std::move(fn);
        fiber->runtime = this;
        if (!MakeFiberContext(worker, fiber)) {
            std::free(stack);
            delete fiber;
            return false;
        }
        worker->ready.push_back(fiber);
        m_active.fetch_add(1, std::memory_order_acq_rel);
    }
    WakeWorker(worker);
    return true;
#endif
}

inline void CoroutineRuntime::RecycleFiber(Worker* worker, Fiber* fiber) {
#if defined(_WIN32)
    // Windows 的栈由 CreateFiber/DeleteFiber 管理，没有 free_stacks 缓存。
    (void)worker;
#endif
    if (fiber != nullptr) {
#if defined(_WIN32)
        // 只删除已挂起的 fiber（当前在调度器栈上）；DeleteFiber 会一并释放
        // CreateFiber 分配的栈。
        if (fiber->ctx != nullptr) {
            ::DeleteFiber(fiber->ctx);
            fiber->ctx = nullptr;
        }
        delete fiber;
#else
        char* stack = fiber->stack;
        fiber->stack = nullptr;
        delete fiber;
        if (worker != nullptr && stack != nullptr) {
            std::lock_guard<std::mutex> lock(worker->mutex);
            if (worker->free_stacks.size() < kFiberStackCache) {
                worker->free_stacks.push_back(stack);
            } else {
                std::free(stack);
            }
        } else if (stack != nullptr) {
            std::free(stack);
        }
#endif
    }
    if (m_active.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::lock_guard<std::mutex> lock(m_idle_mutex);
        m_idle_cv.notify_all();
    }
}

inline int CoroutineRuntime::WaitFd(SocketHandle fd, short events, int timeout_ms) {
    Worker* worker = tl_worker;
    Fiber* fiber = tl_fiber;
    if (worker == nullptr || fiber == nullptr) {
#if defined(_WIN32)
        // 普通线程：退化为一次阻塞等待（只支持 socket，与隧道数据面一致）。
        const int ready = platform::WaitSocket(fd, events, timeout_ms);
        if (ready == 0) {
            return ETIMEDOUT;
        }
        if (ready < 0) {
            const int error =
                platform::WsaToErrno(platform::LastSocketErrorCode());
            return error == EINTR ? 0 : error;
        }
        return 0;
#else
        // 普通线程：退化为一次阻塞 poll。
        ::pollfd entry{};
        entry.fd = static_cast<int>(ToNative(fd));
        entry.events = events;
        const int ready = ::poll(&entry, 1, timeout_ms);
        if (ready == 0) {
            return ETIMEDOUT;
        }
        if (ready < 0) {
            return errno == EINTR ? 0 : errno;
        }
        return 0;
#endif
    }
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        if (worker->stop) {
            return ECANCELED;
        }
        Waiter waiter;
        waiter.fiber = fiber;
        waiter.fd = fd;
        waiter.events = events;
        waiter.deadline_ms =
            timeout_ms < 0 ? -1 : NowMs() + std::max(0, timeout_ms);
        // 每个等待者一个节点（Go sudog），挂在对应 fd 的队列上（libuv
        // uv__io_t）；同一 fd 同一事件允许多个等待者，不再互相覆盖。
        worker->waiters[waiter.fd].push_back(waiter);
    }
#if defined(_WIN32)
    (void)detail::JumpContext(worker->sched, fiber);
#else
    swapcontext(&fiber->ctx, &worker->sched);
#endif
    return fiber->wait_result;
}

inline void CoroutineRuntime::Sleep(int ms) {
    Worker* worker = tl_worker;
    Fiber* fiber = tl_fiber;
    if (worker == nullptr || fiber == nullptr) {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::max(0, ms)));
        return;
    }
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        if (worker->stop) {
            return;
        }
        fiber->wake_at_ms = NowMs() + std::max(0, ms);
        worker->sleepers.push_back(fiber);
    }
#if defined(_WIN32)
    (void)detail::JumpContext(worker->sched, fiber);
#else
    swapcontext(&fiber->ctx, &worker->sched);
#endif
}

inline void CoroutineRuntime::WorkerLoop(CoroutineRuntime* runtime, Worker* worker) {
#if defined(_WIN32)
    tl_worker = worker;
    worker->sched =
        reinterpret_cast<detail::Context>(::ConvertThreadToFiberEx(nullptr, 0));
    worker->init_ok.store(worker->sched != nullptr, std::memory_order_release);
    worker->init_done.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(runtime->m_init_mutex);
    }
    runtime->m_init_cv.notify_all();
    if (worker->sched == nullptr) {
        tl_worker = nullptr;
        return;  // Start() 会看到 init_ok=false 并回收。
    }
    // Windows 默认定时器粒度 15.6 ms：1–2 ms 的 poll 超时会退化，MuxFiberStream
    // 的 1 ms 轮询会被放大一个数量级。timeBeginPeriod 是进程级引用计数，
    // 每个 worker 调/退配对。
    ::timeBeginPeriod(1);
#else
    tl_worker = worker;
#endif
    std::vector<pollfd> poll_fds;
    /// 与 poll_fds 的等待者段一一对应的原始句柄（POSIX 跳过 index 0 的唤醒
    /// pipe），唤醒时用它回查 `worker->waiters` 的 fd 队列。
    std::vector<SocketHandle> poll_handles;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            if (worker->stop) {
                break;
            }
        }
#if defined(_WIN32)
        // step0: 把 Spawn 入队的任务建成 fiber（fiber 必须在 worker 线程创建）。
        {
            std::deque<std::function<void()>> pending;
            {
                std::lock_guard<std::mutex> lock(worker->mutex);
                pending.swap(worker->pending);
            }
            for (auto& task : pending) {
                Fiber* fiber = new (std::nothrow) Fiber();
                if (fiber == nullptr) {
                    runtime->RecycleFiber(worker, nullptr);
                    continue;
                }
                fiber->fn = std::move(task);
                fiber->runtime = runtime;
                if (!runtime->MakeFiberContext(worker, fiber)) {
                    // 资源不足：丢弃任务（连接由 Stop/租约回收），不把阻塞
                    // 语义带到调度器线程上。
                    fiber->fn = nullptr;
                    delete fiber;
                    runtime->RecycleFiber(worker, nullptr);
                    continue;
                }
                std::lock_guard<std::mutex> lock(worker->mutex);
                worker->ready.push_back(fiber);
            }
        }
#endif
        // step1: 跑完本轮 ready（每个协程跑到下一次等待/结束）。
        std::deque<Fiber*> batch;
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            batch.swap(worker->ready);
        }
        for (Fiber* fiber : batch) {
            if (fiber == nullptr) {
                continue;
            }
            tl_launch = fiber;
            tl_fiber = fiber;
#if defined(_WIN32)
            (void)detail::JumpContext(fiber->ctx, fiber);
#else
            swapcontext(&worker->sched, &fiber->ctx);
#endif
            tl_fiber = nullptr;
            tl_launch = nullptr;
            if (fiber->finished) {
                runtime->RecycleFiber(worker, fiber);
            }
        }
        // step2: 定时等待到期。
        {
            const std::int64_t now = NowMs();
            std::lock_guard<std::mutex> lock(worker->mutex);
            for (auto it = worker->sleepers.begin();
                 it != worker->sleepers.end();) {
                if ((*it)->wake_at_ms <= now) {
                    (*it)->wake_at_ms = -1;
                    worker->ready.push_back(*it);
                    it = worker->sleepers.erase(it);
                } else {
                    ++it;
                }
            }
        }
        // step3: 组 poll 集合（唤醒 pipe + 所有 fd 等待者）。
        poll_fds.clear();
        poll_handles.clear();
#if !defined(_WIN32)
        ::pollfd wake_entry{};
        wake_entry.fd = worker->wake_read;
        wake_entry.events = POLLIN;
        poll_fds.push_back(wake_entry);
#endif
        // 上限 2 ms：空闲 worker 的 poll 超时。20 ms 曾让「请求已就绪但唤醒
        // 依赖下一轮 poll」的路径表现为固定 20 ms 延迟（测试 9 的隧道 p50
        // 22.8 ms）；fd 事件与唤醒 pipe 仍是立即返回，空闲成本只是每 worker
        // 500 次/s 的空 poll，可忽略。
        int timeout = 2;
        {
            const std::int64_t now = NowMs();
            std::lock_guard<std::mutex> lock(worker->mutex);
            // 每个 fd 一个 pollfd（libuv uv__io_t：events 取该 fd 上所有
            // 等待者的并集）；等待者节点仍各自独立（Go sudog），唤醒时再按
            // revents 逐个匹配。
            for (const auto& item : worker->waiters) {
                short events = 0;
                std::int64_t earliest = -1;
                for (const Waiter& waiter : item.second) {
                    events = static_cast<short>(events | waiter.events);
                    if (waiter.deadline_ms >= 0 &&
                        (earliest < 0 || waiter.deadline_ms < earliest)) {
                        earliest = waiter.deadline_ms;
                    }
                }
                pollfd entry{};
                entry.fd = static_cast<decltype(entry.fd)>(ToNative(item.first));
                entry.events = events;
                poll_fds.push_back(entry);
                poll_handles.push_back(item.first);
                if (earliest >= 0) {
                    timeout = static_cast<int>(std::min<std::int64_t>(
                        timeout,
                        std::max<std::int64_t>(0, earliest - now)));
                }
            }
            for (const Fiber* sleeper : worker->sleepers) {
                timeout = static_cast<int>(std::min<std::int64_t>(
                    timeout,
                    std::max<std::int64_t>(0, sleeper->wake_at_ms - now)));
            }
        }
#if defined(_WIN32)
        int ready = 0;
        if (poll_handles.empty()) {
            // Windows 没有可 poll 的唤醒句柄：空集合交给内部 Sleep。
            ready = coroutine_detail::PollWindows(nullptr, 0,
                                                  std::max(1, timeout));
        } else {
            ready = coroutine_detail::PollWindows(
                poll_fds.data(), poll_fds.size(), std::max(1, timeout));
        }
#else
        const int ready =
            ::poll(poll_fds.data(), poll_fds.size(), std::max(1, timeout));
#endif
        if (ready > 0) {
#if !defined(_WIN32)
            if ((poll_fds[0].revents & POLLIN) != 0) {
                char sink[64];
                while (::read(worker->wake_read, sink, sizeof(sink)) > 0) {
                }
            }
#endif
            std::lock_guard<std::mutex> lock(worker->mutex);
            for (std::size_t index = 0; index < poll_handles.size(); ++index) {
#if defined(_WIN32)
                const short revents =
                    static_cast<short>(poll_fds[index].revents);
#else
                const short revents =
                    static_cast<short>(poll_fds[index + 1].revents);
#endif
                if (revents == 0) {
                    continue;
                }
                auto found = worker->waiters.find(poll_handles[index]);
                if (found == worker->waiters.end()) {
                    continue;
                }
                // 只摘「本次 revents 命中其请求事件」的节点（libuv 按 watcher
                // 兴趣回调、Asio 只完成对应操作）：同一 fd 另一方向就绪不能
                // 算唤醒等 POLLIN 的协程，否则会忙转。
                const short error_bits =
                    static_cast<short>(POLLERR | POLLHUP | POLLNVAL);
                std::vector<Waiter>& queue = found->second;
                for (auto it = queue.begin(); it != queue.end();) {
                    if ((revents & (it->events | error_bits)) == 0) {
                        ++it;
                        continue;
                    }
                    it->fiber->wait_result = 0;
                    worker->ready.push_back(it->fiber);
                    it = queue.erase(it);
                }
                if (queue.empty()) {
                    worker->waiters.erase(found);
                }
            }
        }
        // 超时等待者**每轮**都要处理：poll 返回 0（纯超时）时若跳过这一段，
        // 过期等待者永远不会被唤醒——协程永久挂起，栈与连接一起泄漏（实测
        // 6 轮压测 RSS 阶梯上涨、第 5 轮起 503）。
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            const std::int64_t now = NowMs();
            for (auto item = worker->waiters.begin();
                 item != worker->waiters.end();) {
                std::vector<Waiter>& queue = item->second;
                for (auto it = queue.begin(); it != queue.end();) {
                    if (it->deadline_ms >= 0 && it->deadline_ms <= now) {
                        it->fiber->wait_result = ETIMEDOUT;
                        worker->ready.push_back(it->fiber);
                        it = queue.erase(it);
                    } else {
                        ++it;
                    }
                }
                if (queue.empty()) {
                    item = worker->waiters.erase(item);
                } else {
                    ++item;
                }
            }
        }
    }
    // step4: 退出前取消所有等待者并跑完，保证协程体收尾（shared_ptr 释放）。
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        for (auto& item : worker->waiters) {
            for (Waiter& waiter : item.second) {
                waiter.fiber->wait_result = ECANCELED;
                worker->ready.push_back(waiter.fiber);
            }
        }
        worker->waiters.clear();
        for (Fiber* sleeper : worker->sleepers) {
            sleeper->wake_at_ms = -1;
            sleeper->wait_result = ECANCELED;
            worker->ready.push_back(sleeper);
        }
        worker->sleepers.clear();
    }
    for (;;) {
        std::deque<Fiber*> batch;
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            if (worker->ready.empty()) {
                break;
            }
            batch.swap(worker->ready);
        }
        for (Fiber* fiber : batch) {
            if (fiber == nullptr) {
                continue;
            }
            tl_launch = fiber;
            tl_fiber = fiber;
#if defined(_WIN32)
            (void)detail::JumpContext(fiber->ctx, fiber);
#else
            swapcontext(&worker->sched, &fiber->ctx);
#endif
            tl_fiber = nullptr;
            tl_launch = nullptr;
            if (fiber->finished) {
                runtime->RecycleFiber(worker, fiber);
            }
        }
    }
#if defined(_WIN32)
    // 仍挂在 ready 里的 fiber（协程体自己 return 的兜底）必须删除；pending
    // 里的任务没建过 fiber，只回滚 active 计数（它们期望协程语义，不能在
    // 调度器线程上跑）。
    std::deque<Fiber*> leftovers;
    std::size_t dropped = 0;
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        leftovers.swap(worker->ready);
        dropped = worker->pending.size();
        worker->pending.clear();
    }
    for (Fiber* fiber : leftovers) {
        if (fiber == nullptr) {
            continue;
        }
        if (fiber->ctx != nullptr) {
            ::DeleteFiber(fiber->ctx);
        }
        delete fiber;
        runtime->RecycleFiber(worker, nullptr);
    }
    for (std::size_t i = 0; i < dropped; ++i) {
        runtime->RecycleFiber(worker, nullptr);
    }
    ::ConvertFiberToThread();
    worker->sched = nullptr;
    ::timeEndPeriod(1);
#endif
    tl_worker = nullptr;
}

}  // namespace concurrency
}  // namespace go2cpp
