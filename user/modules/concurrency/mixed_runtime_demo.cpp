#include "go2cpp/go.hpp"
#include "go2cpp/fiber_local.hpp"
#include "go2cpp/scheduler.hpp"
#include "go2cpp/sync.hpp"
#include "go2cpp/thread_policy.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>

namespace {

/**
 * @brief 为示例中的普通线程加入带超时的 join 看门狗。
 * @param thread 待等待的线程对象。
 * @param timeout 允许线程完成的最长时长。
 * @param label 超时日志中使用的线程说明。
 * @return 无；超时时终止示例进程，避免测试永久挂起。
 */
template <typename Rep, typename Period>
void join_with_watchdog(std::thread& thread,
                        std::chrono::duration<Rep, Period> timeout,
                        const char* label) {
    if (!thread.joinable()) {
        return;
    }
    struct State {
        std::mutex mutex;
        std::condition_variable condition;
        bool joined{false};
    };
    const auto state = std::make_shared<State>();
    std::thread watchdog([state, timeout, label] {
        std::unique_lock<std::mutex> lock(state->mutex);
        if (!state->condition.wait_for(lock, timeout,
                                      [&] { return state->joined; })) {
            std::fprintf(stderr, "example watchdog timed out: %s\n", label);
            std::fflush(stderr);
            std::abort();
        }
    });
    thread.join();
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->joined = true;
    }
    state->condition.notify_one();
    watchdog.join();
}

}  // 匿名命名空间

/**
 * @brief 演示普通线程、参与 GMP 的外部线程和 managed Fiber 混合运行。
 * @details 示例覆盖混合 Mutex、ConditionVariable、WaitGroup、FiberLocal、
 *          Hook 开关以及 BlockingRegion，并为每个跨线程等待设置看门狗。
 * @return 所有混合并发断言通过时返回 0。
 */
int main() {
    using namespace std::chrono_literals;

    // 这个示例按三个可以独立迁移的场景阅读：普通线程持锁后交给 Fiber，
    // 普通线程通知 Fiber 条件变量，以及 BlockingRegion 声明未 Hook 的阻塞。
    // 每个 LockFor/WaitFor 都检查返回值，失败时停止流程，避免新手把“等待失败”
    // 当成已经拿到锁继续访问共享数据。
    std::clog << "[mixed][场景1] 普通线程与 Fiber 交接同一个混合 Mutex\n";

    go2cpp::SchedulerConfig config;
    config.processor_count = 1;
    config.min_workers = 1;
    config.max_workers = 3;
    config.idle_worker_timeout = 40ms;
    config.allow_worker_oversubscription = true;

    // 默认契约是进程级唯一调度器：复用默认实例，不再自建 Scheduler。
    go2cpp::Scheduler& scheduler = go2cpp::default_scheduler(config);
    go2cpp::sync::Mutex mutex;
    go2cpp::sync::ConditionVariable condition;
    go2cpp::sync::Mutex condition_mutex;
    go2cpp::sync::WaitGroup group;
    go2cpp::FiberLocal<int> fiber_value;

    std::atomic<bool> ok{true};
    std::atomic<bool> stop{false};
    std::atomic<bool> native_locked{false};
    std::atomic<bool> fiber_waiting{false};
    std::atomic<bool> fiber_has_lock{false};
    std::atomic<bool> native_reacquired{false};
    std::atomic<bool> condition_waiting{false};
    std::atomic<bool> condition_ready{false};
    std::atomic<bool> blocking_entered{false};
    std::atomic<bool> external_policy_seen{false};
    std::atomic<std::size_t> peak_workers{0};

    const auto wait_flag = [](const std::atomic<bool>& flag,
                              std::chrono::milliseconds timeout) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!flag.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return flag.load(std::memory_order_acquire);
    };

    scheduler.Start();
    group.Add(3);

    // 普通线程先持有互斥锁，再等待 Fiber 获取并释放它；两个方向都使用同一条 FIFO 等待队列。
    std::thread native_owner([&] {
        go2cpp::ScopedThreadParticipation participation(
            scheduler, go2cpp::ThreadParticipationMode::kGmpEligible);
        go2cpp::ScopedThreadHookMode hook_mode(
            go2cpp::ThreadHookMode::kDisabled);
        const auto policy = go2cpp::CurrentThreadPolicy();
        external_policy_seen.store(
            policy.participates_in_gmp() && !policy.runtime_worker &&
                policy.hook == go2cpp::ThreadHookMode::kDisabled,
            std::memory_order_release);

        if (!mutex.LockFor(2s)) {
            ok.store(false, std::memory_order_release);
            return;
        }
        native_locked.store(true, std::memory_order_release);
        if (!wait_flag(fiber_waiting, 2s) || stop.load(std::memory_order_acquire)) {
            stop.store(true, std::memory_order_release);
            mutex.Unlock();
            return;
        }
        mutex.Unlock();

        if (!wait_flag(fiber_has_lock, 2s) || stop.load(std::memory_order_acquire)) {
            stop.store(true, std::memory_order_release);
            return;
        }
        if (!mutex.LockFor(2s)) {
            ok.store(false, std::memory_order_release);
            return;
        }
        native_reacquired.store(true, std::memory_order_release);
        mutex.Unlock();
    });

    if (!wait_flag(native_locked, 2s)) {
        stop.store(true, std::memory_order_release);
        join_with_watchdog(native_owner, 3s, "native owner");
        go2cpp::shutdown_default_scheduler();
        return 1;
    }

    // 第一个 Fiber 等待普通线程持有的锁，随后保持锁一段时间，让普通线程等待 Fiber 持有的锁。
    auto mutex_fiber = scheduler.Go([&] {
        fiber_waiting.store(true, std::memory_order_release);
        int& value = fiber_value.GetOrCreate(10);
        if (!mutex.LockFor(2s)) {
            ok.store(false, std::memory_order_release);
            stop.store(true, std::memory_order_release);
            group.Done();
            return;
        }
        fiber_has_lock.store(true, std::memory_order_release);
        value += 2;
        if (!scheduler.yield_current()) {
            ok.store(false, std::memory_order_release);
        }
        if (fiber_value.GetOrCreate() != 12) {
            ok.store(false, std::memory_order_release);
        }
        mutex.Unlock();
        group.Done();
    });

    // 普通线程的条件变量通知会唤醒正在调度器中等待的 Fiber。
    std::thread native_notifier([&] {
        std::clog << "[mixed][场景2] 普通线程通知 Fiber ConditionVariable\n";
        if (!wait_flag(condition_waiting, 2s) || stop.load(std::memory_order_acquire)) {
            stop.store(true, std::memory_order_release);
            return;
        }
        if (!condition_mutex.LockFor(2s)) {
            ok.store(false, std::memory_order_release);
            return;
        }
        condition_ready.store(true, std::memory_order_release);
        condition_mutex.Unlock();
        condition.NotifyAll();
    });

    auto condition_fiber = scheduler.Go([&] {
        if (!condition_mutex.LockFor(2s)) {
            ok.store(false, std::memory_order_release);
            stop.store(true, std::memory_order_release);
            group.Done();
            return;
        }
        condition_waiting.store(true, std::memory_order_release);
        const auto condition_deadline =
            std::chrono::steady_clock::now() + 3s;
        while (!condition_ready.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < condition_deadline) {
            if (!condition.WaitFor(condition_mutex, 2s)) {
                break;
            }
        }
        if (!condition_ready.load(std::memory_order_acquire)) {
            ok.store(false, std::memory_order_release);
            stop.store(true, std::memory_order_release);
            condition_mutex.Unlock();
            group.Done();
            return;
        }
        condition_mutex.Unlock();
        group.Done();
    });

    // 声明阻塞区后，当前 M 进入原生阻塞调用期间，替代 M 可以继续执行队列中的 G。
    auto blocking_fiber = scheduler.Go([&] {
        std::clog << "[mixed][场景3] Fiber 进入 BlockingRegion，允许替代 M 执行\n";
        go2cpp::BlockingRegion blocking;
        if (!blocking.active()) {
            ok.store(false, std::memory_order_release);
            stop.store(true, std::memory_order_release);
        }
        blocking_entered.store(true, std::memory_order_release);
        int& value = fiber_value.GetOrCreate(20);
        // 有限阻塞：本示例三个场景共享同一个 P（processor_count=1）。
        // 若这里一直轮询到主线程释放（约 2s），唯一 P 会被场景 3 长期
        // 占住，场景 1 的 Fiber 无法从 yield 恢复，native 的 2s LockFor
        // 必然超时——这是场景耦合，不是 Mutex 交接实现缺陷。120ms 足以
        // 越过 sysmon 的长期阻塞阈值并演示替代 M，又不会饿死其他场景。
        std::this_thread::sleep_for(120ms);
        value += 1;
        group.Done();
    });

    if (!wait_flag(blocking_entered, 2s)) {
        stop.store(true, std::memory_order_release);
        join_with_watchdog(native_owner, 3s, "native owner");
        join_with_watchdog(native_notifier, 3s, "native notifier");
        go2cpp::shutdown_default_scheduler();
        return 1;
    }

    const auto sample_deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < sample_deadline &&
           (!mutex_fiber->wait_for(1ms) || !condition_fiber->wait_for(1ms))) {
        peak_workers.store(
            std::max(peak_workers.load(std::memory_order_relaxed),
                     scheduler.WorkerCount()),
            std::memory_order_relaxed);
    }

    const bool all_done = group.WaitFor(3s);
    stop.store(true, std::memory_order_release);
    join_with_watchdog(native_owner, 3s, "native owner");
    join_with_watchdog(native_notifier, 3s, "native notifier");
    const bool joined = mutex_fiber->wait_for(2s) &&
                        condition_fiber->wait_for(2s) &&
                        blocking_fiber->wait_for(2s);
    peak_workers.store(
        std::max(peak_workers.load(std::memory_order_relaxed),
                 scheduler.WorkerCount()),
        std::memory_order_relaxed);
    go2cpp::shutdown_default_scheduler();

    // 错误场景说明：如果 LockFor/ConditionVariable 返回 false，说明 Context
    // 已取消、超时或 Scheduler 不可用；示例把它计入 ok=false 并停止，不会
    // 在未持锁时 Unlock，也不会让普通线程永久 join。
    std::clog << "[mixed][错误路径] all_done=" << all_done
              << " native_reacquired=" << native_reacquired.load()
              << " external_policy=" << external_policy_seen.load() << '\n';

    if (!native_reacquired.load(std::memory_order_acquire)) {
        std::cerr << "[mixed][FAIL] native 线程未在 2s 内重新获得 Fiber "
                     "释放的 Mutex（交接失败）\n";
    }
    std::cout << "mixed sync: native_reacquired="
              << native_reacquired.load() << " external_policy="
              << external_policy_seen.load() << " peak_workers="
              << peak_workers.load() << " all_done=" << all_done << '\n';
    return ok.load() && all_done && joined &&
           native_reacquired.load() && external_policy_seen.load()
               ? 0
               : 1;
}
