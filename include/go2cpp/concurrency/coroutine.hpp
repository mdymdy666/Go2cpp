#pragma once

/**
 * @file coroutine.hpp
 * @brief 通用协作式协程运行时（有栈协程：ucontext + 每 worker poll）。
 *
 * @details 来源：`go2cpp::tunnel::detail::FiberRuntime`（tunnel 模块 T-04，
 *          提交 621f116）。本次**实现原样迁移**为
 *          `go2cpp::concurrency::CoroutineRuntime`，只改类名与命名空间；
 *          隧道侧保留 `detail::FiberRuntime` 兼容层，行为零变化。
 *
 * ## 设计
 *
 * - **ucontext 栈切换**：每个协程有独立栈（默认 32 KiB，可配置），在
 *   `swapcontext` 上与调度器栈之间切换；协程固定绑定一个 worker，不迁移。
 * - **K 条 worker（默认 4）**：每条 worker 自己 poll 分管的 fd 与唤醒 pipe，
 *   同时把到期的 `Sleep()` 放回 ready 队列。
 * - **唯一阻塞点**：`WaitFd()` / `Sleep()`；协程内**不得**调用会阻塞线程的
 *   接口（阻塞 read/write、SSL_read、condition_variable::wait），否则会卡住
 *   整条 worker。
 * - **TLS / Windows 回退由调用方处理**：本头只提供 POSIX 实现；TLS 连接不
 *   进入协程模式，Windows 侧保持调用方自己的线程回退（原 tunnel 回退依赖
 *   `TcpConn::PollFd`，不属于 concurrency 层）。
 *
 * ## 并发/失败语义
 *
 * - `Spawn()` 任意线程可调；返回 false 表示未启动或资源不足。
 * - 协程体内抛出的异常被就地吞掉（穿越 ucontext 会 std::terminate）。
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
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <ucontext.h>
#include <unistd.h>
#endif

namespace go2cpp {
namespace concurrency {

#if !defined(_WIN32)

/**
 * @brief 协作式协程运行时（POSIX：ucontext 栈切换）。
 *
 * ## 定位
 * 通用协程执行器：每条连接 / 任务在 `Spawn()` 投递的协程里跑线性代码，
 * 阻塞的 fd 等待改写为 `WaitFd()`（隧道等模块按需复用）。
 *
 * ## 并发/失败语义
 * - `Spawn()` 任意线程可调；协程固定在一个 worker 上，不迁移。
 * - 协程体内抛出的异常被就地吞掉（穿越 ucontext 会 std::terminate）。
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
    /// @param stack_bytes 每个协程栈大小（默认 32 KiB）。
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
     * @brief 等待 fd 就绪（协程上让出 CPU；普通线程退化为 poll）。
     * @return 0 就绪；ETIMEDOUT 超时；ECANCELED 运行时已停止；其它 errno。
     */
    static int WaitFd(SocketHandle fd, short events, int timeout_ms);

    /// @brief 定时等待（协程上让出；普通线程 sleep_for）。
    static void Sleep(int ms);

private:
    /// 一个协程：独立栈 + 保存的寄存器上下文。
    struct Fiber {
        ucontext_t ctx{};
        char* stack = nullptr;
        std::size_t stack_size = 0;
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
        int fd = -1;
        short events = 0;
        std::int64_t deadline_ms = -1;  ///< -1 表示无限等待。
    };

    struct Worker {
        std::thread thread;
        ucontext_t sched{};
        std::deque<Fiber*> ready;
        /// key = (fd << 8) | events，同一 fd 的读/写方向各占一格。
        std::map<std::uint64_t, Waiter> waiters;
        std::vector<Fiber*> sleepers;
        std::vector<char*> free_stacks;
        std::mutex mutex;
        int wake_read = -1;
        int wake_write = -1;
        bool stop = false;
    };

    static void FiberEntry();
    static void WorkerLoop(CoroutineRuntime* runtime, Worker* worker);
    static std::int64_t NowMs();
    static void WakeWorker(Worker* worker);
    void RecycleFiber(Worker* worker, Fiber* fiber);

    std::vector<std::unique_ptr<Worker>> m_workers;
    std::atomic<bool> m_started{false};
    std::atomic<std::size_t> m_next{0};
    std::atomic<std::size_t> m_active{0};
    std::size_t m_stack_bytes = 32U * 1024U;
    std::mutex m_idle_mutex;
    std::condition_variable m_idle_cv;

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
    if (worker == nullptr || worker->wake_write < 0) {
        return;
    }
    const char token = 'w';
    // 写阻塞时说明唤醒事件已经排队（pipe 满），无需再写。
    const ssize_t ignored = ::write(worker->wake_write, &token, 1);
    (void)ignored;
}

inline void CoroutineRuntime::FiberEntry() {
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
        getcontext(&fiber->ctx);
        fiber->ctx.uc_stack.ss_sp = stack;
        fiber->ctx.uc_stack.ss_size = m_stack_bytes;
        fiber->ctx.uc_link = nullptr;
        makecontext(&fiber->ctx,
                    reinterpret_cast<void (*)()>(&CoroutineRuntime::FiberEntry), 0);
        worker->ready.push_back(fiber);
        m_active.fetch_add(1, std::memory_order_acq_rel);
    }
    WakeWorker(worker);
    return true;
}

inline void CoroutineRuntime::RecycleFiber(Worker* worker, Fiber* fiber) {
    if (fiber == nullptr) {
        return;
    }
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
    if (m_active.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::lock_guard<std::mutex> lock(m_idle_mutex);
        m_idle_cv.notify_all();
    }
}

inline int CoroutineRuntime::WaitFd(SocketHandle fd, short events, int timeout_ms) {
    Worker* worker = tl_worker;
    Fiber* fiber = tl_fiber;
    if (worker == nullptr || fiber == nullptr) {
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
    }
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        if (worker->stop) {
            return ECANCELED;
        }
        Waiter waiter;
        waiter.fiber = fiber;
        waiter.fd = static_cast<int>(ToNative(fd));
        waiter.events = events;
        waiter.deadline_ms =
            timeout_ms < 0 ? -1 : NowMs() + std::max(0, timeout_ms);
        const std::uint64_t key =
            (static_cast<std::uint64_t>(
                 static_cast<std::uint32_t>(waiter.fd)) << 8U) |
            static_cast<std::uint64_t>(static_cast<unsigned short>(events));
        worker->waiters[key] = waiter;
    }
    swapcontext(&fiber->ctx, &worker->sched);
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
    swapcontext(&fiber->ctx, &worker->sched);
}

inline void CoroutineRuntime::WorkerLoop(CoroutineRuntime* runtime, Worker* worker) {
    tl_worker = worker;
    std::vector<::pollfd> poll_fds;
    std::vector<std::uint64_t> poll_keys;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(worker->mutex);
            if (worker->stop) {
                break;
            }
        }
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
            swapcontext(&worker->sched, &fiber->ctx);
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
        poll_keys.clear();
        ::pollfd wake_entry{};
        wake_entry.fd = worker->wake_read;
        wake_entry.events = POLLIN;
        poll_fds.push_back(wake_entry);
        // 上限 2 ms：空闲 worker 的 poll 超时。20 ms 曾让「请求已就绪但唤醒
        // 依赖下一轮 poll」的路径表现为固定 20 ms 延迟（测试 9 的隧道 p50
        // 22.8 ms）；fd 事件与唤醒 pipe 仍是立即返回，空闲成本只是每 worker
        // 500 次/s 的空 poll，可忽略。
        int timeout = 2;
        {
            const std::int64_t now = NowMs();
            std::lock_guard<std::mutex> lock(worker->mutex);
            for (const auto& item : worker->waiters) {
                ::pollfd entry{};
                entry.fd = item.second.fd;
                entry.events = item.second.events;
                poll_fds.push_back(entry);
                poll_keys.push_back(item.first);
                if (item.second.deadline_ms >= 0) {
                    timeout = static_cast<int>(std::min<std::int64_t>(
                        timeout,
                        std::max<std::int64_t>(0,
                                               item.second.deadline_ms - now)));
                }
            }
            for (const Fiber* sleeper : worker->sleepers) {
                timeout = static_cast<int>(std::min<std::int64_t>(
                    timeout,
                    std::max<std::int64_t>(0, sleeper->wake_at_ms - now)));
            }
        }
        const int ready =
            ::poll(poll_fds.data(), poll_fds.size(), std::max(1, timeout));
        if (ready > 0) {
            if ((poll_fds[0].revents & POLLIN) != 0) {
                char sink[64];
                while (::read(worker->wake_read, sink, sizeof(sink)) > 0) {
                }
            }
            std::lock_guard<std::mutex> lock(worker->mutex);
            for (std::size_t index = 0; index < poll_keys.size(); ++index) {
                if (poll_fds[index + 1].revents == 0) {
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
        // 超时等待者**每轮**都要处理：poll 返回 0（纯超时）时若跳过这一段，
        // 过期等待者永远不会被唤醒——协程永久挂起，栈与连接一起泄漏（实测
        // 6 轮压测 RSS 阶梯上涨、第 5 轮起 503）。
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
    // step4: 退出前取消所有等待者并跑完，保证协程体收尾（shared_ptr 释放）。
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
            swapcontext(&worker->sched, &fiber->ctx);
            tl_fiber = nullptr;
            tl_launch = nullptr;
            if (fiber->finished) {
                runtime->RecycleFiber(worker, fiber);
            }
        }
    }
    tl_worker = nullptr;
}

#endif  // !defined(_WIN32)

}  // namespace concurrency
}  // namespace go2cpp
