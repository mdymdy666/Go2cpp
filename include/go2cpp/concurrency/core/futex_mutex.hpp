/**
 * @file futex_mutex.hpp
 * @brief 最小跨线程互斥门：原子 CAS 快路径 + Linux futex / Windows
 *        WaitOnAddress 阻塞慢路径。
 *
 * ## 模块定位
 *
 * 取代已删除的 `HybridGate`（X-35）。它只保护运行时内部的**极短唤醒门**
 * （`WaitNode::{Arm,Disarm,Wake,Reset}`、IO 唤醒节点、`ParkingCondition`
 * 的节点门），临界区只有几条赋值，绝不允许阻塞、执行用户回调或系统调用。
 *
 * ## 语义
 *
 * - **跨线程解锁**：不记录 owner，任何线程都可以 `unlock()`（Go 风格）。
 *   这是 `std::mutex` 做不到的，也是历史 HybridGate 存在的唯一理由。
 * - **不空转**：竞争时的自旋是**有界**的（见 Windows 路径的
 *   `kAdaptiveSpin`），预算耗尽一定入睡，不会因为持有者被换出而烧 CPU
 *   （X-35）；无竞争快路径只有一次 CAS。
 *
 * ## 状态机（Linux：两个位）
 *
 * 状态字只有两个位，其余值不合法：
 *
 * | 值 | `kLockedBit` | `kWaitersBit` | 含义 |
 * |----|--------------|---------------|------|
 * | 0  | 0 | 0 | 空闲，没有已知等待者 |
 * | 1  | 1 | 0 | 已加锁，没有已知等待者 |
 * | 2  | 0 | 1 | **空闲，但可能仍有线程睡在 futex 上** |
 * | 3  | 1 | 1 | 已加锁，且有线程已登记等待 |
 *
 * 关键不变量：**只要可能有线程睡在 futex 上，`kWaitersBit` 就必须保持置位，
 * 状态就永远不会是 0/1**。这样新来的 `lock()` 不可能用 `CAS(0 -> 1)`
 * 快路径绕过仍在睡眠的等待者 —— 否则它释放时看到 `previous==1` 不会
 * `FUTEX_WAKE`，睡眠者就永久丢失唤醒。
 *
 * ## 为什么 `unlock()` 必须走唤醒链（X-36，Linux 分支）
 *
 * 旧实现是 `exchange(0)` 后 `FUTEX_WAKE(1)` 一次即完。它依赖“被唤醒的等待者
 * 一定会接手锁并继续唤醒链”。这个依赖不成立：`FUTEX_WAKE` 只保证“唤醒了
 * 一个”，不保证被唤醒者还能执行。若该等待者已经退出（线程终止、被取消、
 * 或在 `FUTEX_WAIT` 返回后立即死亡），它不会接手锁，队列里剩下的等待者
 * 就永远等不到下一次 `FUTEX_WAKE` —— 锁空闲、`state==0`、却有人睡死。
 *
 * ## Windows 路径（WaitOnAddress）
 *
 * Windows 没有 futex，但 `WaitOnAddress` / `WakeByAddress*` 与它同构
 * （逐项对齐表见 `platform/futex.hpp`）。此前 Windows 走
 * `std::mutex + std::condition_variable` 回退：MinGW-w64 下这两个类型来自
 * winpthreads，每次加解锁都要经过 `pthread_mutex_*`；本门在 Channel 的
 * 等待队列锁、`ParkingCondition` 的队列锁上**每条消息**都要过一遍，
 * 而 winpthreads 在有竞争时会走内核信号量（实测：临界区 ≈100ns 的两线程
 * 争用 260ns/op，SRWLock 约 120ns/op）。
 *
 * 现在改为「锁位 CAS + 等待者计数 + 有界自适应自旋 + WaitOnAddress」：
 *
 * 1. 快路径：一次 `CAS(0 -> 1)`，无竞争不进内核；
 * 2. 竞争：先做 ≤`kAdaptiveSpin` 次 PAUSE 的有界退避（临界区只有几条
 *    赋值，持有者通常几十纳秒内释放），仍被持有才登记 `m_waiters` 入睡；
 * 3. 释放：一次 release store；只有 `m_waiters != 0` 才唤醒（`WakeByAddressAll`）；
 * 4. 用**广播**而非单播：`WakeByAddress*` 不返回实际唤醒数，也没有
 *    「唤醒对象已退出」的回执，无法照搬 Linux 的「唤醒一个 + 依赖接手者
 *    续链」策略。广播下每个睡眠者重试 CAS，只有一个能拿到锁、其余重新
 *    入睡，牺牲唤醒抖动换取「不依赖被唤醒者一定接手」这条强不变量。
 *
 * ## 其它平台回退
 *
 * 既没有 futex 也没有 WaitOnAddress 的平台仍用 `std::mutex +
 * std::condition_variable` 实现同样的“bool 状态 + 跨线程解锁”语义
 * （`std::mutex` 只保护状态，**不是**门的所有权）。
 */
#pragma once

#include <atomic>
#include <cstdint>

#if defined(__linux__)
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(_WIN32)
// 需要 `WaitOnAddress` / `WakeByAddress*`：复用 `platform/futex.hpp`（唯一的
// 平台能力探测点，含 Win7 有界退避降级），**不**在这里复制一份解析逻辑。
//
// 头文件卫生：`<windows.h>` 会定义 `Yield`（→ `SwitchToThread`）、`min`、
// `max` 等宏，直接撞上 `Scheduler::Yield` 与模板里的 `std::min/std::max`。
// 因此先固定 `WIN32_LEAN_AND_MEAN` + `NOMINMAX` 缩小宏面，包含后立刻把已知
// 会污染标识符的宏清掉。本头是 Channel/ParkingCondition 的公共依赖，
// 这一步不能省。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "go2cpp/platform/futex.hpp"
#ifdef Yield
#undef Yield
#endif
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif
#else
#include <condition_variable>
#include <mutex>
#endif

namespace go2cpp::core {

/**
 * @brief 不可递归、可跨线程解锁的最小互斥门。
 * @details 满足 BasicLockable（`lock` / `unlock` / `try_lock`），可直接与
 *          `std::lock_guard` / `std::unique_lock` 组合。析构时要求无人持有。
 */
class FutexMutex final {
public:
    /** @brief 创建未加锁的门。 */
    FutexMutex() noexcept = default;
    /** @brief 销毁门；调用方必须保证析构时无人持有、无人等待。 */
    ~FutexMutex() = default;

    FutexMutex(const FutexMutex&) = delete;
    FutexMutex& operator=(const FutexMutex&) = delete;
    FutexMutex(FutexMutex&&) = delete;
    FutexMutex& operator=(FutexMutex&&) = delete;

    /** @brief 加锁；竞争时先有界自旋，仍未获得则睡眠。 */
    void lock() noexcept {
#if defined(__linux__)
        std::uint32_t expected = kUnlocked;
        if (m_state.compare_exchange_strong(expected, kLockedBit,
                                            std::memory_order_acquire,
                                            std::memory_order_relaxed)) {
            return;
        }
        // 慢路径：把自己登记为“有等待者”，同时原子地检查是否刚好空闲。
        // exchange 返回的旧值若锁位为 0（0 或 2），本次直接接管；
        // 否则睡到状态变成“已加锁且有等待者”（值为 3）。
        for (;;) {
            const std::uint32_t previous = m_state.exchange(
                kLockedBit | kWaitersBit, std::memory_order_acquire);
            if ((previous & kLockedBit) == 0U) {
                return;
            }
            WaitFutex(kLockedBit | kWaitersBit);
        }
#elif defined(_WIN32)
        // 快路径：无竞争时只有一次 CAS，不进内核（与 Linux 分支同构）。
        std::uint32_t expected = kUnlocked;
        if (m_state.compare_exchange_strong(expected, kLockedBit,
                                            std::memory_order_acquire,
                                            std::memory_order_relaxed)) {
            return;
        }
        // 慢路径：**先**登记等待者，再重试；顺序不能反 —— `unlock()` 只有
        // 先看到计数才会发唤醒。
        m_waiters.fetch_add(1, std::memory_order_seq_cst);
        for (;;) {
            expected = kUnlocked;
            if (m_state.compare_exchange_strong(expected, kLockedBit,
                                                std::memory_order_acquire,
                                                std::memory_order_relaxed)) {
                m_waiters.fetch_sub(1, std::memory_order_seq_cst);
                return;
            }
            // 有界自适应自旋：本门临界区只有几条赋值，持有者通常几十纳秒
            // 内释放；自旋命中就不必进内核。预算耗尽一定转入阻塞等待，
            // 因此不存在“持有者被换出后无限烧 CPU”的活锁。
            for (int spin = 0; spin < kAdaptiveSpin; ++spin) {
                if (m_state.load(std::memory_order_acquire) == kUnlocked) {
                    break;
                }
                YieldProcessor();
            }
            // 只有确认「仍被持有」才入睡：`FutexWaitWord` 内部先做一次用户态
            // 比较，把「检查后、入睡前」被解锁的窗口变成 `kValueChanged`，
            // 因此不会丢唤醒。唤醒/虚假返回一律回到 CAS 重试 ——
            // WaitOnAddress 的唤醒不携带所有权，能否进临界区只由 CAS 决定。
            if (m_state.load(std::memory_order_acquire) == kLockedBit) {
                (void)platform::FutexWaitWord(&m_state, kLockedBit,
                                              std::nullopt);
            }
        }
#else
        std::unique_lock<std::mutex> lock(m_fallback_mutex);
        m_fallback_cv.wait(lock, [this] { return !m_fallback_locked; });
        m_fallback_locked = true;
#endif
    }

    /** @brief 释放门并唤醒等待者；可以由任意线程调用。 */
    void unlock() noexcept {
#if defined(__linux__)
        // 一次原子操作清锁位、保留等待者位。无竞争时这就是全部开销，
        // 与旧实现的 exchange(0) 同样是单次 RMW。
        const std::uint32_t previous =
            m_state.fetch_and(~kLockedBit, std::memory_order_release);
        if ((previous & kWaitersBit) == 0U) {
            // 没有已知等待者：不必进内核。previous 为 0 是重复解锁，
            // 保持静默（跨线程所有权语义不记录 owner，无法可靠报告）。
            return;
        }
        // 有等待者：必须把唤醒链推进到“有人接手”或“队列确实为空”。
        for (int attempt = 0; attempt < kMaxWakeAttempts; ++attempt) {
            if (WakeFutex() == 0) {
                // 队列已空：安全地清掉等待者位。用 CAS(2 -> 0) 而不是
                // 无条件 store：期间可能已有新线程 exchange(3) 接管锁
                // （状态变成 3），清成 0 会抹掉它的持锁标记。
                std::uint32_t expected = kWaitersBit;
                m_state.compare_exchange_strong(expected, kUnlocked,
                                                std::memory_order_release,
                                                std::memory_order_relaxed);
                return;
            }
            if ((m_state.load(std::memory_order_acquire) & kLockedBit) != 0U) {
                // 有人已经接手；它的 unlock() 会继续推进唤醒链。
                return;
            }
            // 唤醒成功但无人接手：被唤醒的等待者已经退出（不再执行），
            // 继续唤醒队列里的下一个。
        }
        // 有界退出：保留等待者位。下一个 lock() 走慢路径，
        // 拿到锁后释放时会继续推进这条链，不会永久睡死。
#elif defined(_WIN32)
        // 一次 release store 清锁；无等待者时这就是全部开销。
        m_state.store(kUnlocked, std::memory_order_release);
        if (m_waiters.load(std::memory_order_seq_cst) == 0) {
            return;
        }
        // 广播而不是单播：`WakeByAddress*` 不返回实际唤醒数，也没有
        // 「唤醒对象已退出」的回执，无法照搬 Linux 的链式唤醒。广播下每个
        // 睡眠者重试 CAS，只有一个能拿到锁，其余重新入睡；既不丢唤醒，
        // 也不依赖「被唤醒者一定接手并续链」。
        platform::FutexWakeAll(&m_state);
#else
        std::lock_guard<std::mutex> lock(m_fallback_mutex);
        m_fallback_locked = false;
        m_fallback_cv.notify_one();
#endif
    }

    /** @brief BasicLockable 兼容拼写。 */
    void Lock() noexcept { lock(); }
    /** @brief BasicLockable 兼容拼写。 */
    void Unlock() noexcept { unlock(); }

    /** @brief 非阻塞尝试加锁；仅当门完全空闲时成功。 */
    bool try_lock() noexcept {
#if defined(__linux__) || defined(_WIN32)
        std::uint32_t expected = kUnlocked;
        return m_state.compare_exchange_strong(expected, kLockedBit,
                                               std::memory_order_acquire,
                                               std::memory_order_relaxed);
#else
        std::lock_guard<std::mutex> lock(m_fallback_mutex);
        if (m_fallback_locked) {
            return false;
        }
        m_fallback_locked = true;
        return true;
#endif
    }

private:
#if defined(__linux__)
    static constexpr std::uint32_t kUnlocked = 0U;
    /// 锁位：置位表示“当前有持有者”。
    static constexpr std::uint32_t kLockedBit = 1U;
    /// 等待者位：置位表示“可能有线程睡在 futex 上”。
    static constexpr std::uint32_t kWaitersBit = 2U;

    /**
     * @brief 唤醒链的最大尝试次数。
     * @details 每轮对应一次 `FUTEX_WAKE` 系统调用。正常竞争只需 2 轮
     *          （唤醒一个 + 确认队列空）；上限只为“连续多个唤醒对象都已
     *          退出”的退化场景留余量，同时保证 `unlock()` 有界。
     */
    static constexpr int kMaxWakeAttempts = 64;

    /// 睡到状态不再是 `expected`。值已变时立即返回（EAGAIN），
    /// 由调用方重新 exchange，不能把 EAGAIN 当成错误。
    void WaitFutex(std::uint32_t expected) noexcept {
        (void)::syscall(SYS_futex,
                        reinterpret_cast<std::uint32_t*>(&m_state),
                        FUTEX_WAIT_PRIVATE, expected, nullptr, nullptr, 0);
    }

    /// 唤醒最多一个等待者。返回实际唤醒数：0 表示队列为空。
    int WakeFutex() noexcept {
        return static_cast<int>(
            ::syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&m_state),
                      FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0));
    }

    // 独占一条缓存行：这是唤醒门唯一的共享状态，避免与节点其他字段
    // 产生伪共享。值语义见文件头状态机说明。
    alignas(64) std::atomic<std::uint32_t> m_state{kUnlocked};
#elif defined(_WIN32)
    static constexpr std::uint32_t kUnlocked = 0U;
    /// 锁位：置位表示“当前有持有者”。
    static constexpr std::uint32_t kLockedBit = 1U;
    /// 慢路径的有界自适应自旋预算（单位：PAUSE）。
    /// 取 32：本机一次 PAUSE ≈ 13 ns，预算上限 ≈ 0.4 µs，足够覆盖
    /// 「持有者正在跑完几条赋值」的窗口，又不会在持有者被换出时烧 CPU。
    static constexpr int kAdaptiveSpin = 128;

    /// @brief 已登记、可能正睡在 `m_state` 上的等待者数量。
    /// @note 只在慢路径增删；`unlock()` 用它决定要不要 `WakeByAddressAll`。
    ///       计数为 0 时不进内核，等价于 Linux 分支的「无等待者直接返回」。
    std::atomic<std::uint32_t> m_waiters{0};

    /// 锁位字：`kUnlocked` / `kLockedBit`，是 `WaitOnAddress` 的比较地址。
    /// 独占一条缓存行，避免与 `m_waiters` 及节点字段伪共享。
    alignas(64) std::atomic<std::uint32_t> m_state{kUnlocked};
#else
    std::mutex m_fallback_mutex;
    std::condition_variable m_fallback_cv;
    bool m_fallback_locked{false};
#endif
};

}  // namespace go2cpp::core
