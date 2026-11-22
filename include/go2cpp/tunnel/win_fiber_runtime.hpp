#pragma once

/**
 * @file win_fiber_runtime.hpp
 * @brief Windows Fiber API 版隧道协程运行时（**试点用，不接入默认构建**）。
 *
 * @details 背景：POSIX 侧 `go2cpp::concurrency::CoroutineRuntime` 用
 *          `ucontext` + 手动 malloc 栈；Windows 没有 `<ucontext.h>`（MSVC
 *          完全没有，本机 MinGW-w64 13.2 发行版也没有），`server.hpp` 的
 *          `#if !defined(_WIN32)` 因此把协程整体排除，每连接回退一条线程
 *          （实测 1000 并发 6032 线程）。
 *
 *          本类用 Windows 原生 Fiber API（`CreateFiberEx` / `SwitchToFiber` /
 *          `DeleteFiber`）实现与 `CoroutineRuntime` 同构的接口，可整体替换
 *          `detail::FiberRuntime`，**不改调用点**：
 *          `Start/Stop/Spawn/InFiber/WaitFd/Sleep/started`。
 *
 * ## 与 POSIX 版的关键差异
 *
 * | 维度 | POSIX ucontext | 本实现（Windows Fiber） |
 * |---|---|---|
 * | 上下文 | `getcontext/makecontext/swapcontext` | `CreateFiberEx/SwitchToFiber/DeleteFiber` |
 * | 栈 | `malloc(32 KiB)` 手动管理 + 空闲栈缓存 | 系统托管（`dwStackCommitSize` 提交 / `dwStackReserveSize` 保留） |
 * | Spawn 时机 | 任意线程建上下文，worker 只切换 | **fiber 只能在运行它的线程创建**，Spawn 只入队，worker 线程 `CreateFiberEx` |
 * | 唤醒 | `pipe()` + `poll` 立即唤醒 | **无**（`CreateEvent` 不能进 `WSAPoll`），靠 2 ms poll 超时；Spawn 延迟上界 = 2 ms |
 * | 线程定位 | `thread_local` worker/fiber | 同左（fiber 不迁移、切换不换线程，`thread_local` 语义仍成立；**不能**用 `GetFiberData`，因为 MinGW 未声明，且调度器统一设置更可靠） |
 * | 退出 | `uc_link=null` + 显式 `swapcontext` 回调度器 | 入口函数末尾 `SwitchToFiber(sched)`；不能 return |
 * | 定时 | `poll` 毫秒级 | **默认 15.6 ms 粒度**：`poll`/`Sleep` 的 1–2 ms 超时会退化，worker 入口用 `timeBeginPeriod(1)` 提到 1 ms |
 *
 * ## 不变量 / 边界
 * - 协程固定绑定 worker，不迁移；`InFiber()` 仅在该 worker 的协程栈上为 true。
 * - `WaitFd`/`Sleep` 是唯一让出点；协程体内不得调用阻塞接口。
 * - `Stop()` 幂等；等待协程退出上限 5 s，再 join。
 * - 本类**只在 `_WIN32` 下有用**；非 Windows 编译为空（不提供类）。
 * - **未合并**：仅用于 `docs/reports/t3/tunnel-windows-coroutine.md` 的试点验证。
 *
 * @author go2cpp contributors
 * @date 2026-11-22
 * @copyright MIT License
 */

#if defined(_WIN32)

#include "go2cpp/platform/last_error.hpp"
#include "go2cpp/platform/net_types.hpp"
#include "go2cpp/platform/socket_compat.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <timeapi.h>
#if defined(_MSC_VER)
#pragma comment(lib, "winmm.lib")
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace go2cpp {
namespace tunnel {
namespace detail {

/**
 * @brief Windows Fiber API 版协作式协程运行时（接口对齐 POSIX 版）。
 */
class FiberRuntime final {
public:
    FiberRuntime() = default;
    ~FiberRuntime() { Stop(); }

    FiberRuntime(const FiberRuntime&) = delete;
    FiberRuntime& operator=(const FiberRuntime&) = delete;

    /// @brief 启动 worker 线程（默认 4 条，与 POSIX 版一致）。
    /// @param workers worker 数；每 worker 一条 OS 线程。
    /// @param stack_bytes 每个协程栈的**提交**大小；保留大小取其 2 倍。
    bool Start(int workers = 4, std::size_t stack_bytes = 32U * 1024U);

    /// @brief 停止并回收（幂等）。
    void Stop();

    bool started() const noexcept {
        return m_started.load(std::memory_order_acquire);
    }

    /**
     * @brief 投递一个协程。
     *
     * @details fiber 必须在运行它的线程创建，因此这里只把任务压进目标
     *          worker 的 pending 队列并计数，由 worker 线程 `CreateFiberEx`。
     *          代价：从 Spawn 到开始执行的延迟上界 = worker 的 poll 超时
     *          （2 ms），不像 POSIX 版用唤醒 pipe 立即唤醒。
     * @return true 已入队；false 未启动 / 任务为空 / 资源不足。
     */
    bool Spawn(std::function<void()> fn);

    /// @brief 当前线程是否跑在协程上。
    static bool InFiber() noexcept { return tl_fiber != nullptr; }

    /**
     * @brief 等待 fd 就绪（协程上让出；普通线程退化为一次 `WaitSocket`）。
     * @return 0 就绪；`ETIMEDOUT` 超时；`ECANCELED` 运行时已停止；其它 errno。
     */
    static int WaitFd(SocketHandle fd, short events, int timeout_ms);

    /// @brief 定时等待（协程上让出；普通线程 `Sleep`）。
    static void Sleep(int ms);

private:
    /// 一条协程：fiber 句柄 + 任务 + 等待结果。
    struct Fiber {
        void* handle = nullptr;          ///< `CreateFiberEx` 返回的 fiber 句柄。
        std::function<void()> fn;        ///< 协程体（执行后置空）。
        bool finished = false;           ///< 协程体是否已跑完。
        int wait_result = 0;             ///< WaitFd 唤醒结果。
        std::int64_t wake_at_ms = -1;    ///< Sleep 到期时刻；-1 表示不在定时队列。
    };

    /// 一个 fd 等待者（读/写方向各占一格）。
    struct Waiter {
        Fiber* fiber = nullptr;
        SocketHandle fd = kInvalidSocket;
        short events = 0;
        std::int64_t deadline_ms = -1;  ///< -1 表示无限等待。
    };

    /// 一条 worker 线程：调度器 fiber + 三类队列。
    struct Worker {
        std::thread thread;
        void* sched = nullptr;  ///< `ConvertThreadToFiberEx` 得到的调度器 fiber。
        std::deque<Fiber*> ready;
        std::deque<std::function<void()>> pending;  ///< 待建 fiber 的任务。
        /// key = (fd, events)：同一 fd 的读/写方向各占一格。
        std::map<std::pair<SocketHandle, short>, Waiter> waiters;
        std::vector<Fiber*> sleepers;
        std::mutex mutex;
        bool stop = false;
        std::atomic<bool> init_done{false};
        std::atomic<bool> init_ok{false};
    };

    static VOID WINAPI FiberEntry(LPVOID param);
    static void WorkerLoop(FiberRuntime* runtime, Worker* worker);
    static std::int64_t NowMs();
    void RecycleFiber(Fiber* fiber);
    void CleanupWorker(Worker* worker);

    std::vector<std::unique_ptr<Worker>> m_workers;
    std::atomic<bool> m_started{false};
    std::atomic<std::size_t> m_next{0};
    std::atomic<std::size_t> m_active{0};
    std::size_t m_stack_bytes = 32U * 1024U;
    std::mutex m_idle_mutex;
    std::condition_variable m_idle_cv;
    std::mutex m_init_mutex;
    std::condition_variable m_init_cv;

    /// 当前线程的 worker / 当前运行的协程。
    ///
    /// @details 用 `thread_local` 而不是 `GetFiberData`/FlsAlloc：fiber 固定绑定
    ///          worker，切换不换线程；调度器在 `SwitchToFiber` 前后显式设置与
    ///          清空 `tl_fiber`，语义与 POSIX 版逐字一致。`GetFiberData` 在
    ///          MinGW 的 winbase.h 未声明，FlsAlloc 又增加每次等待的函数调用。
    inline static thread_local Worker* tl_worker = nullptr;
    inline static thread_local Fiber* tl_fiber = nullptr;
};

inline std::int64_t FiberRuntime::NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/// @brief 协程入口：跑任务体，然后**必须**显式切回调度器。
inline VOID WINAPI FiberRuntime::FiberEntry(LPVOID param) {
    Fiber* fiber = static_cast<Fiber*>(param);
    if (fiber != nullptr) {
        try {
            if (fiber->fn) {
                fiber->fn();
            }
        } catch (...) {
            // 协程体异常就地吞掉：跨 fiber 传播会 std::terminate。
        }
        fiber->fn = nullptr;
        fiber->finished = true;
    }
    // fiber 入口不能 return（return 等于线程退出）；统一切回调度器，
    // 由调度器 DeleteFiber。
    for (;;) {
        ::SwitchToFiber(tl_worker->sched);
    }
}

inline bool FiberRuntime::Start(int workers, std::size_t stack_bytes) {
    if (m_started.exchange(true, std::memory_order_acq_rel)) {
        return false;
    }
    const int count = std::max(1, workers);
    m_stack_bytes = std::max<std::size_t>(16U * 1024U, stack_bytes);
    m_workers.clear();
    m_workers.reserve(static_cast<std::size_t>(count));
    for (int index = 0; index < count; ++index) {
        std::unique_ptr<Worker> worker(new (std::nothrow) Worker());
        if (!worker) {
            m_started.store(false, std::memory_order_release);
            return false;
        }
        m_workers.push_back(std::move(worker));
    }
    for (const auto& worker : m_workers) {
        try {
            worker->thread = std::thread(
                [this, raw = worker.get()] { WorkerLoop(this, raw); });
        } catch (...) {
            m_started.store(false, std::memory_order_release);
            // 先通知已启动的 worker 退出，再 join：只 join 不置 stop 会死锁
            // （worker 在循环里等 stop 标志）。
            for (const auto& started : m_workers) {
                std::lock_guard<std::mutex> lock(started->mutex);
                started->stop = true;
            }
            for (const auto& started : m_workers) {
                if (started->thread.joinable()) {
                    started->thread.join();
                }
            }
            return false;
        }
    }
    // 等每个 worker 完成 ConvertThreadToFiberEx：把 fiber 初始化失败
    // 暴露在 Start 的返回值上，而不是拖到第一次切换才崩。
    bool all_ok = true;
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
            all_ok = false;
        }
    }
    if (!all_ok) {
        for (const auto& worker : m_workers) {
            {
                std::lock_guard<std::mutex> lock(worker->mutex);
                worker->stop = true;
            }
        }
        for (const auto& worker : m_workers) {
            if (worker->thread.joinable()) {
                worker->thread.join();
            }
        }
        m_workers.clear();
        m_started.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

inline void FiberRuntime::Stop() {
    if (!m_started.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    for (const auto& worker : m_workers) {
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            worker->stop = true;
        }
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
    }
    m_workers.clear();
}

inline void FiberRuntime::RecycleFiber(Fiber* fiber) {
    if (fiber == nullptr) {
        return;
    }
    delete fiber;
    if (m_active.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::lock_guard<std::mutex> lock(m_idle_mutex);
        m_idle_cv.notify_all();
    }
}

inline bool FiberRuntime::Spawn(std::function<void()> fn) {
    if (!m_started.load(std::memory_order_acquire) || !fn ||
        m_workers.empty()) {
        return false;
    }
    Worker* worker =
        m_workers[m_next.fetch_add(1, std::memory_order_relaxed) %
                  m_workers.size()]
            .get();
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        worker->pending.push_back(std::move(fn));
    }
    m_active.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

inline int FiberRuntime::WaitFd(SocketHandle fd, short events,
                                int timeout_ms) {
    Worker* worker = tl_worker;
    Fiber* fiber = tl_fiber;
    if (worker == nullptr || fiber == nullptr) {
        // 普通线程：退化为一次阻塞等待（与 POSIX 版的 poll 等价）。
        const int ready = platform::WaitSocket(fd, events, timeout_ms);
        if (ready == 0) {
            return ETIMEDOUT;
        }
        if (ready < 0) {
            return platform::WsaToErrno(platform::LastSocketErrorCode());
        }
        return 0;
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
        worker->waiters[std::make_pair(fd, events)] = waiter;
    }
    ::SwitchToFiber(worker->sched);
    return fiber->wait_result;
}

inline void FiberRuntime::Sleep(int ms) {
    Worker* worker = tl_worker;
    Fiber* fiber = tl_fiber;
    if (worker == nullptr || fiber == nullptr) {
        ::Sleep(static_cast<DWORD>(std::max(0, ms)));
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
    ::SwitchToFiber(worker->sched);
}

inline void FiberRuntime::WorkerLoop(FiberRuntime* runtime, Worker* worker) {
    tl_worker = worker;
    worker->sched = ::ConvertThreadToFiberEx(nullptr, 0);
    worker->init_ok.store(worker->sched != nullptr,
                          std::memory_order_release);
    worker->init_done.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(runtime->m_init_mutex);
    }
    runtime->m_init_cv.notify_all();
    if (worker->sched == nullptr) {
        return;  // Start() 会看到 init_ok=false 并回收。
    }
    // Windows 默认定时器粒度 15.6 ms：1–2 ms 的 poll 超时会退化为 15.6 ms，
    // MuxFiberStream 的 1 ms 轮询会被放大一个数量级（实测 100 并发从
    // 0.5 s 级掉到 32 s）。timeBeginPeriod 是进程级引用计数，worker 逐个
    // 调/退，CleanupWorker 里配对 timeEndPeriod。
    ::timeBeginPeriod(1);

    std::vector<::pollfd> poll_fds;
    std::vector<std::pair<SocketHandle, short>> poll_keys;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            if (worker->stop) {
                break;
            }
        }
        // step1: 把 Spawn 入队的任务建成 fiber（必须在 worker 线程创建）。
        {
            std::deque<std::function<void()>> pending;
            {
                std::lock_guard<std::mutex> lock(worker->mutex);
                pending.swap(worker->pending);
            }
            for (auto& task : pending) {
                Fiber* fiber = new (std::nothrow) Fiber();
                if (fiber == nullptr) {
                    runtime->RecycleFiber(nullptr);
                    continue;
                }
                fiber->fn = std::move(task);
                fiber->handle = ::CreateFiberEx(
                    runtime->m_stack_bytes, runtime->m_stack_bytes * 2U, 0,
                    &FiberRuntime::FiberEntry, fiber);
                if (fiber->handle == nullptr) {
                    // 资源不足：丢弃任务（连接由 Stop/租约回收），不把
                    // 阻塞语义带到调度器线程上。
                    fiber->fn = nullptr;
                    runtime->RecycleFiber(fiber);
                    continue;
                }
                std::lock_guard<std::mutex> lock(worker->mutex);
                worker->ready.push_back(fiber);
            }
        }
        // step2: 跑完本轮 ready（每个协程跑到下一次等待/结束）。
        std::deque<Fiber*> batch;
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            batch.swap(worker->ready);
        }
        for (Fiber* fiber : batch) {
            if (fiber == nullptr) {
                continue;
            }
            tl_fiber = fiber;
            ::SwitchToFiber(fiber->handle);
            tl_fiber = nullptr;
            if (fiber->finished) {
                ::DeleteFiber(fiber->handle);
                fiber->handle = nullptr;
                runtime->RecycleFiber(fiber);
            }
        }
        // step3: 定时等待到期。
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
        // step4: 组 poll 集合（Windows 下没有可 poll 的 wake 句柄，靠 2 ms
        // 超时兜底；fd 事件仍是立即返回）。
        poll_fds.clear();
        poll_keys.clear();
        int timeout = 2;
        {
            const std::int64_t now = NowMs();
            std::lock_guard<std::mutex> lock(worker->mutex);
            for (const auto& item : worker->waiters) {
                ::pollfd entry{};
                entry.fd = ToNative(item.second.fd);
                entry.events = item.second.events;
                poll_fds.push_back(entry);
                poll_keys.push_back(item.first);
                if (item.second.deadline_ms >= 0) {
                    timeout = static_cast<int>(std::min<std::int64_t>(
                        timeout, std::max<std::int64_t>(
                                     0, item.second.deadline_ms - now)));
                }
            }
            for (const Fiber* sleeper : worker->sleepers) {
                timeout = static_cast<int>(std::min<std::int64_t>(
                    timeout,
                    std::max<std::int64_t>(0, sleeper->wake_at_ms - now)));
            }
        }
        if (poll_fds.empty()) {
            // 空集合不能进 WSAPoll（NULL/0 返回 WSAEINVAL）；睡 min(timeout,2)。
            ::Sleep(static_cast<DWORD>(std::max(1, std::min(timeout, 2))));
        } else {
            const int ready = ::poll(poll_fds.data(),
                                     static_cast<::nfds_t>(poll_fds.size()),
                                     std::max(1, timeout));
            if (ready > 0) {
                std::lock_guard<std::mutex> lock(worker->mutex);
                for (std::size_t index = 0; index < poll_keys.size();
                     ++index) {
                    if (poll_fds[index].revents == 0) {
                        continue;
                    }
                    auto found = worker->waiters.find(poll_keys[index]);
                    if (found == worker->waiters.end()) {
                        continue;
                    }
                    found->second.fiber->wait_result = 0;
                    worker->ready.push_back(found->second.fiber);
                    worker->waiters.erase(found);
                }
            }
        }
        // step5: 超时等待者每轮都要处理（poll 返回 0 时若不处理，协程永久
        // 挂起、栈与连接一起泄漏——POSIX 版踩过同款坑）。
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            const std::int64_t now = NowMs();
            for (auto it = worker->waiters.begin();
                 it != worker->waiters.end();) {
                if (it->second.deadline_ms >= 0 &&
                    it->second.deadline_ms <= now) {
                    it->second.fiber->wait_result = ETIMEDOUT;
                    worker->ready.push_back(it->second.fiber);
                    it = worker->waiters.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
    runtime->CleanupWorker(worker);
    tl_worker = nullptr;
}

/// @brief worker 退出前取消所有等待者、跑完收尾、释放 fiber 与线程 fiber 标记。
inline void FiberRuntime::CleanupWorker(Worker* worker) {
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        for (auto& item : worker->waiters) {
            item.second.fiber->wait_result = ECANCELED;
            worker->ready.push_back(item.second.fiber);
        }
        worker->waiters.clear();
        for (Fiber* sleeper : worker->sleepers) {
            sleeper->wake_at_ms = -1;
            sleeper->wait_result = ECANCELED;
            worker->ready.push_back(sleeper);
        }
        worker->sleepers.clear();
        // pending 里的任务没建过 fiber：只回滚 active 计数，不执行——它们
        // 期望协程语义（WaitFd），在调度器线程上跑会把退出流程阻塞住。
        const std::size_t dropped = worker->pending.size();
        worker->pending.clear();
        if (dropped > 0) {
            const std::size_t before =
                m_active.fetch_sub(dropped, std::memory_order_acq_rel);
            if (before <= dropped) {
                std::lock_guard<std::mutex> idle_lock(m_idle_mutex);
                m_idle_cv.notify_all();
            }
        }
    }
    // 跑完 ready：让协程体走完 EOF/取消分支并释放 shared_ptr。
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
            tl_fiber = fiber;
            ::SwitchToFiber(fiber->handle);
            tl_fiber = nullptr;
            if (fiber->finished) {
                ::DeleteFiber(fiber->handle);
                fiber->handle = nullptr;
                RecycleFiber(fiber);
            }
        }
    }
    // 兜底：仍有未跑完的 fiber（协程体自己 return 了）也要删除。
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        for (Fiber* fiber : worker->ready) {
            if (fiber != nullptr) {
                if (fiber->handle != nullptr) {
                    ::DeleteFiber(fiber->handle);
                }
                RecycleFiber(fiber);
            }
        }
        worker->ready.clear();
    }
    ::ConvertFiberToThread();
    worker->sched = nullptr;
    ::timeEndPeriod(1);
}

}  // namespace detail
}  // namespace tunnel
}  // namespace go2cpp

#endif  // _WIN32
