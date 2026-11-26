/**
 * @file lease.cpp
 * @brief Lease / Heartbeat 的实现：每对象一个后台线程，全部基于 steady_clock。
 *
 * ## 为什么用「线程 + 平台按地址 park」而不是中心定时器
 *
 * 这两个组件的典型用量是「每条连接一个 90s 租约 + 一个 30s 心跳」，数量在
 * 10^2~10^3 量级，创建线程的开销可以忽略；换来的是**没有共享定时轮**带来的
 * 额外锁竞争与「定时器线程被一个慢回调拖住全部租约」的风险。每个租约只
 * 关心自己的截止时间，等待走「按地址 park + 超时」，续约/停止用状态字与
 * 唤醒点判定，因此不会出现「醒来后误判超时」的经典丢唤醒问题。
 *
 * 数量上到 10^4 以上时应改成中心定时器（时间轮/最小堆 + 单线程批量触发），
 * 本实现的接口不变，只换内部调度即可。
 *
 * ## 为什么 Lease 不用 `std::mutex` + `condition_variable`
 *
 * 续约是热路径（每连接每次收包一次），而「没有等待者」是它的常态。
 * 旧实现每次 `Renew()` 都要锁一次、再判断 waiter 计数；MinGW 上这把
 * mutex 走 winpthreads 的内部锁，实测 renew 32.5ns vs MSVC 24.1ns（1.35×）。
 * 现在改为：
 *
 * 1. 状态字 `m_state` 同时承载「状态 + 续约序号」，`Renew()` 用一次 CAS
 *    发布续约；计时线程判到期也用同一个字做 CAS——两者的 CAS 落在同一个
 *    字上，天然互斥，不存在「判完到期又被续约」或反向的窗口；
 * 2. `Renew()` 只读等待者链表头：为空（无等待者）时直接返回，**零系统
 *    调用**；
 * 3. 有等待者时，只有新截止点早于等待者的唤醒点才发一次按地址唤醒
 *    （Linux `FUTEX_WAKE_PRIVATE`，Windows `WakeByAddressSingle`）；
 * 4. 等待端沿用 futex 语义（原子比较值 + 内核队列），唤醒早于入睡由
 *    「比较值」兜底，不会丢；等待节点是 `Lease` 的成员（侵入式链表，
 *    零分配，也没有每消息的注册/注销）。
 *
 * 这不是把 FutexMutex 搬回来：FutexMutex 是**把锁**换成 futex，锁的
 * 争用/唤醒仍压在每次续约上；这里续约路径根本不需要锁，futex 只用于
 * 计时线程的冷路径「睡/醒」。
 *
 * ## 为什么停止要「先摘状态、再唤醒、最后 join」
 *
 * 回调是用户代码，可能在回调里调用 `Stop()` 甚至删除对象：
 * - 若持锁去 join，回调里的 `Stop()` 会与 join 互相等待；
 * - 若在回调线程上 join 自己，会抛 `std::system_error` 或死锁。
 * 因此 `Stop()` 先在生命周期锁内把线程对象搬出来、用 CAS 置停止标志，
 * 再在锁外唤醒并 join；检测到「当前线程就是计时/心跳线程」时改为 detach，
 * 让回调返回后线程自然结束（此后该线程不再访问对象成员）。
 */
#include "go2cpp/relay/lease.hpp"

#include "go2cpp/concurrency/context.hpp"
#include "go2cpp/platform/futex.hpp"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdint>
#include <utility>

#if defined(_WIN32)
#include <windows.h>

#if defined(_MSC_VER)
#include <intrin.h>  // _umul128
#endif
#endif

#if defined(__linux__)
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <ctime>
#endif

namespace go2cpp::relay {

namespace {

// ---------------------------------------------------------------------------
// 单调时钟读数：平台最快路径
//
// 续约热路径每次都要读一次时钟（`deadline = now + timeout`），而两个工具链
// 的 `std::chrono::steady_clock::now()` 成本并不相同：实测（本机 5e7 次）
// MSVC 17.0ns、MinGW 23.6ns——MinGW 的 libstdc++ 走 mingw-w64 的
// `clock_gettime` 封装，比 MSVC 内联 QPC 多约 6ns。Renew 的其余部分
// （一次状态字 CAS + deadline store）只有 ~2ns，因此这 6ns 就是 MinGW/MSVC
// 1.35× 差距的主体。
//
// 对策：Windows 上直接读 QPC，并用「tick × 定点比例 >> 32」换算成纳秒
// （实测 17.7ns，比 `steady_clock::now()` 快 ~6ns，且两个工具链同一口径）。
// 换算比例只在首次调用时算一次（magic static），之后是一次 128 位乘法。
// 语义仍是单调时钟：MSVC 的 steady_clock 本身就基于 QPC，MinGW 的
// steady_clock 也是同一计数器换算而来，因此时间流逝速率与平台一致。
// ---------------------------------------------------------------------------
#if defined(_WIN32)

/// @brief 读一次 QPC 计数（Windows 的单调计数器，用户态读，不进内核）。
std::int64_t QpcTicks() noexcept {
    LARGE_INTEGER counter{};
    ::QueryPerformanceCounter(&counter);
    return counter.QuadPart;
}

/// @brief 纳秒定点比例：`nanos = (ticks * kQpcScale) >> 32`。
std::uint64_t QpcScale() noexcept {
    static const std::uint64_t scale = [] {
        LARGE_INTEGER frequency{};
        ::QueryPerformanceFrequency(&frequency);
        const std::uint64_t hertz =
            frequency.QuadPart > 0 ? static_cast<std::uint64_t>(frequency.QuadPart) : 1ULL;
        // 向上取整：取整偏小会让纳秒读数偏慢，租约因此略晚到期。
        return ((1000000000ULL << 32) / hertz) + 1ULL;
    }();
    return scale;
}

/// @brief QPC tick → 纳秒（128 位乘法，避免 `ticks * scale` 溢出）。
std::int64_t QpcTicksToNanos(std::uint64_t ticks) noexcept {
    const std::uint64_t scale = QpcScale();
#if defined(_MSC_VER)
    std::uint64_t high = 0;
    const std::uint64_t low = _umul128(ticks, scale, &high);
    return static_cast<std::int64_t>((high << 32) | (low >> 32));
#else
    const unsigned __int128 product = static_cast<unsigned __int128>(ticks) * scale;
    return static_cast<std::int64_t>(static_cast<std::uint64_t>(product >> 32));
#endif
}

/// @brief 单调时钟读数（Windows：QPC 换算成纳秒）。
Lease::Clock::time_point LeaseNow() noexcept {
    return Lease::Clock::time_point(
        Lease::Clock::duration(QpcTicksToNanos(static_cast<std::uint64_t>(QpcTicks()))));
}

#elif defined(__linux__)

/**
 * @brief 单调时钟读数（Linux：`clock_gettime(CLOCK_MONOTONIC)`）。
 *
 * 与 `std::chrono::steady_clock::now()` 同源（libstdc++ 也调用它），但省掉
 * 一层标准库封装；返回值与 steady_clock 一样是纳秒。
 */
Lease::Clock::time_point LeaseNow() noexcept {
    timespec now{};
    ::clock_gettime(CLOCK_MONOTONIC, &now);
    return Lease::Clock::time_point(Lease::Clock::duration(
        static_cast<std::int64_t>(now.tv_sec) * 1000000000LL +
        static_cast<std::int64_t>(now.tv_nsec)));
}

#else

/// @brief 其它平台：直接用标准库的单调时钟。
Lease::Clock::time_point LeaseNow() noexcept { return Lease::Clock::now(); }

#endif

// ---------------------------------------------------------------------------
// 平台等待原语：按地址 park / 唤醒
//
// Lease 的等待字是 `Lease::m_state`（4 字节原子字）。三个入口与 futex 的
// 一一对应：
//   PlatformWait      ↔ FUTEX_WAIT_PRIVATE / WaitOnAddress（带超时）
//   PlatformWakeOne   ↔ FUTEX_WAKE_PRIVATE, 1 / WakeByAddressSingle
//   PlatformWakeAll   ↔ FUTEX_WAKE_PRIVATE, INT_MAX / WakeByAddressAll
//
// 只有「计时线程 park」与「Renew/Stop 唤醒」这一冷路径才会进内核；续约热
// 路径（无等待者）不经过这里。
// ---------------------------------------------------------------------------
#if defined(_WIN32)

using WaitWord = std::atomic<std::uint32_t>;

/**
 * @brief 在 `*word == expected` 时等待到 `deadline`。
 *
 * 语义已由 `platform::FutexWaitWord` 对齐（用户态先比较、读 `GetLastError`
 * 区分比较失败与超时、Win7 降级有界退避）；这里只做类型收敛——调用方
 * 不关心结局，醒来后一律重读状态字。
 */
void PlatformWait(WaitWord *word, std::uint32_t expected,
                  const Lease::Clock::time_point &deadline) noexcept {
    (void)platform::FutexWaitWord(word, expected, deadline);
}

/// @brief 唤醒一个在该地址上等待的线程（futex `FUTEX_WAKE_PRIVATE, 1`）。
void PlatformWakeOne(WaitWord *word) noexcept { platform::FutexWakeOne(word); }

/// @brief 唤醒该地址上的全部等待者（futex `FUTEX_WAKE_PRIVATE, INT_MAX`）。
void PlatformWakeAll(WaitWord *word) noexcept { platform::FutexWakeAll(word); }

#elif defined(__linux__)

using WaitWord = std::atomic<std::uint32_t>;

/**
 * @brief 相对超时的 `FUTEX_WAIT_PRIVATE`。
 *
 * 超时从 `deadline - now` 现算（EINTR 重试时也重算），不依赖单次
 * timespec 的剩余量；`deadline` 已过就直接返回，不睡 0 超时的空转。
 * 返回值（0 / EAGAIN / ETIMEDOUT / EINTR）不区分：调用方醒来后一律重读
 * 状态字与截止点。
 */
void PlatformWait(WaitWord *word, std::uint32_t expected,
                  const Lease::Clock::time_point &deadline) noexcept {
    for (;;) {
        const Lease::Clock::time_point now = LeaseNow();
        if (now >= deadline) {
            return;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::nanoseconds>(
            deadline - now);
        timespec relative{};
        relative.tv_sec = static_cast<time_t>(remaining.count() / 1000000000LL);
        relative.tv_nsec = static_cast<long>(remaining.count() % 1000000000LL);
        const long rc =
            ::syscall(SYS_futex, reinterpret_cast<std::uint32_t *>(word),
                      FUTEX_WAIT_PRIVATE, expected, &relative, nullptr, 0);
        if (rc == -1 && errno == EINTR) {
            continue;  // 信号中断：重算剩余时间再睡
        }
        return;
    }
}

/// @brief 唤醒一个在该地址上等待的线程。
void PlatformWakeOne(WaitWord *word) noexcept {
    (void)::syscall(SYS_futex, reinterpret_cast<std::uint32_t *>(word),
                     FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
}

/// @brief 唤醒该地址上的全部等待者（当前实现只有一个）。
void PlatformWakeAll(WaitWord *word) noexcept {
    (void)::syscall(SYS_futex, reinterpret_cast<std::uint32_t *>(word),
                     FUTEX_WAKE_PRIVATE, INT_MAX, nullptr, nullptr, 0);
}

#else  // 其它平台：没有按地址等待的原语，退化为 1ms 粒度轮询

using WaitWord = std::atomic<std::uint32_t>;

/**
 * @brief 非 Linux/Windows 的降级等待。
 *
 * 只保证「能醒、不超过 deadline」，不保证性能：1ms 粒度轮询会让等待期间
 * 占用一点 CPU，但本项目只在 Linux/Windows 上做性能验收。语义仍是
 * 「值变了或到期就返回」，调用方无需平台分支。
 */
void PlatformWait(WaitWord *word, std::uint32_t expected,
                  const Lease::Clock::time_point &deadline) noexcept {
    constexpr auto kPollStep = std::chrono::milliseconds(1);
    while (word->load(std::memory_order_acquire) == expected) {
        const Lease::Clock::time_point now = LeaseNow();
        if (now >= deadline) {
            return;
        }
        const auto remaining = deadline - now;
        std::this_thread::sleep_for(
            remaining < kPollStep ? std::chrono::duration_cast<std::chrono::nanoseconds>(remaining)
                                  : std::chrono::nanoseconds(kPollStep));
    }
}

/// @brief 降级平台没有按地址唤醒，等待者靠轮询看到值变化。
void PlatformWakeOne(WaitWord *) noexcept {}

/// @brief 同上：降级平台的唤醒是空操作。
void PlatformWakeAll(WaitWord *) noexcept {}

#endif

/// 非法心跳间隔（`<= 0`）的下限：夹到 100ms，防止漏传参数时后台线程高频唤醒。
///
/// 注意：这只约束**非法值**（<= 0）；调用方显式给的正数（如 20ms）保持原值。
/// 旧实现下限是 1ms，`Heartbeat(0ms)` 会以约 1000 次/秒发送，属于公共 API 脚枪
/// （T3 v2 network 审计 P2）。
constexpr std::chrono::milliseconds kMinHeartbeatInterval{100};

/// 租约超时上限（1 天）。
///
/// 硬上限不是为了限制业务（没人会给连接租约配 1 天以上），而是为了守住
/// `Clock::now() + timeout` 这条有符号加法：`steady_clock` 的 rep 是 int64
/// 纳秒，`timeout` 取 `milliseconds::max()` 时相加是**有符号溢出 UB**，在
/// -O2 下通常回绕成「已经过去」的截止时间，租约会在构造后立刻到期。
constexpr std::chrono::milliseconds kMaxLeaseTimeout = std::chrono::hours(24);

/// 计时线程单次最长睡眠。
///
/// 等待被切成小片有两个作用：① 单调时钟回拨（容器 / VM 的时间同步会调整
/// `CLOCK_MONOTONIC`）能在 1 秒内被发现并纠正，而不是把租约延长整段回拨量；
/// ② 到期判定回到循环顶部用 `now >= deadline` 复核，不再依赖单次
/// `wait_until` 的返回值作为唯一真相。
constexpr std::chrono::milliseconds kMaxWaitSlice = std::chrono::seconds(1);

/** @brief 把非法（<=0）的心跳间隔夹到 100ms（正数保持原值）。 */
std::chrono::milliseconds NormalizeInterval(std::chrono::milliseconds interval) {
    return interval <= std::chrono::milliseconds::zero()
               ? kMinHeartbeatInterval
               : interval;
}

/**
 * @brief 把租约超时夹到 `[0, kMaxLeaseTimeout]`。
 *
 * `<= 0` 保持「立即到期」语义（测试与降级路径依赖它），只对正数封顶。
 */
std::chrono::milliseconds NormalizeTimeout(std::chrono::milliseconds timeout) {
    if (timeout <= std::chrono::milliseconds::zero()) {
        return std::chrono::milliseconds::zero();
    }
    return timeout > kMaxLeaseTimeout ? kMaxLeaseTimeout : timeout;
}

/**
 * @brief 饱和加法：返回 `base + delta`，超过 `time_point::max()` 时封顶。
 *
 * 调用方已把 `delta` 夹到 1 天以内，正常路径不会走到封顶分支；这里保留
 * 饱和语义是为了让「即使有人绕过 clamp」也不会触发有符号溢出 UB。
 */
Lease::Clock::time_point SaturatingAdd(Lease::Clock::time_point base,
                                       std::chrono::milliseconds delta) {
    if (delta <= std::chrono::milliseconds::zero()) {
        return base;
    }
    const Lease::Clock::duration room =
        Lease::Clock::time_point::max() - base;
    const auto widened =
        std::chrono::duration_cast<Lease::Clock::duration>(delta);
    if (widened >= room) {
        return Lease::Clock::time_point::max();
    }
    return base + widened;
}

} // namespace

// ---------------------------------------------------------------------------
// Lease
// ---------------------------------------------------------------------------

Lease::Lease(std::chrono::milliseconds timeout, std::function<void()> on_expire)
    : m_timeout(NormalizeTimeout(timeout)), m_on_expire(std::move(on_expire)),
      m_state(kArmed),
      m_deadline(SaturatingAdd(LeaseNow(), m_timeout).time_since_epoch().count()) {
    // 构造即布防：验收要求「90s 无 Renew 触发一次」，从构造时刻开始计时，
    // 而不是从第一次 Renew 开始（否则永远不续约的租约永远不到期）。
    m_thread = std::thread([this] { Run(); });
}

Lease::~Lease() { Stop(); }

void Lease::Renew() {
    std::uint32_t state = m_state.load(std::memory_order_relaxed);
    // 已到期/已停止的租约不复活：否则「到期后立刻 Renew」会把一次
    // 已经对外宣布的死亡又拉回存活，语义上自相矛盾。
    if ((state & kStateMask) != kArmed) {
        return;
    }
    const Clock::time_point now = LeaseNow();
    const Clock::rep deadline =
        SaturatingAdd(now, m_timeout).time_since_epoch().count();
    m_deadline.store(deadline, std::memory_order_release);
    // 发布续约：seq 自增（保留低 2 位状态；seq 30 位，显式回绕，保证进位
    // 永远踩不到状态位）。CAS 成功就是本次续约的线性化点——计时线程判到期
    // 用的是同一个字上的 CAS，所以「判到期之后又被续约」的窗口不存在；
    // CAS 失败说明它已经判了 expired（或 Stop 抢先），按「到期在前」处理。
    for (;;) {
        const std::uint32_t seq = state >> kSeqShift;
        const std::uint32_t next =
            (((seq + 1u) & kSeqMask) << kSeqShift) | (state & kStateMask);
        if (m_state.compare_exchange_weak(state, next, std::memory_order_acq_rel,
                                          std::memory_order_acquire)) {
            break;
        }
        if ((state & kStateMask) != kArmed) {
            return;
        }
    }
    // 热路径：链表为空 = 没有等待者 = 不需要唤醒。这里只有一次 acquire
    // load，没有任何系统调用；计时线程若在「判到期」时读到旧序号，它的
    // CAS 会失败并重读，不会把这次续约误判成到期。
    WaiterNode *node = m_waiter_head.load(std::memory_order_acquire);
    if (node == nullptr) {
        return;
    }
    // 有等待者：只有当「等待者会睡过新截止点」（截至点被提前，正常续约
    // 不会发生）才必须立刻叫醒它。常态下唤醒是纯浪费：等待者按 ≤1s 的
    // 分片醒来后会重读截止点，最多提前醒一次。
    for (; node != nullptr; node = node->next.load(std::memory_order_relaxed)) {
        if (node->wake_at.load(std::memory_order_relaxed) > deadline) {
            PlatformWakeOne(node->word.load(std::memory_order_relaxed));
        }
    }
}

void Lease::Stop() {
    std::thread worker;
    bool stopped_here = false;
    {
        // 生命周期锁只保护 m_thread 的交接；续约与到期路径完全不碰它，
        // 因此这把锁不会回到 renew 热路径上。
        std::lock_guard<std::mutex> lock(m_lifecycle_mutex);
        std::uint32_t state = m_state.load(std::memory_order_acquire);
        for (;;) {
            if ((state & kStateMask) != kArmed) {
                break;  // 已到期（回调可能正在执行）或已停止：状态不再改
            }
            if (m_state.compare_exchange_weak(
                    state, (state & ~kStateMask) | kStopped,
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                stopped_here = true;
                break;
            }
        }
        if (m_thread.joinable()) {
            if (m_thread.get_id() == std::this_thread::get_id()) {
                // 在 on_expire 里调用 Stop()：自己不能 join 自己。
                // 回调返回后计时线程随即结束，不再访问成员，detach 是安全的。
                m_thread.detach();
            } else {
                worker = std::move(m_thread);
            }
        }
    }
    if (stopped_here) {
        // 状态字的值已经变了，但 futex 不会因「值变化」自动唤醒已经睡下的
        // 等待者，必须显式发一次唤醒（值比较只兜底「唤醒早于入睡」）。
        PlatformWakeAll(&m_state);
    }
    if (worker.joinable()) {
        worker.join();
    }
}

void Lease::PushWaiter(WaiterNode &node) noexcept {
    WaiterNode *head = m_waiter_head.load(std::memory_order_relaxed);
    node.prev.store(nullptr, std::memory_order_relaxed);
    node.next.store(head, std::memory_order_relaxed);
    if (head != nullptr) {
        head->prev.store(&node, std::memory_order_relaxed);
    }
    // release：Renew() 以 acquire 读 head，保证它看到节点里的 wake_at/word。
    m_waiter_head.store(&node, std::memory_order_release);
}

void Lease::PopWaiter(WaiterNode &node) noexcept {
    WaiterNode *next = node.next.load(std::memory_order_relaxed);
    WaiterNode *prev = node.prev.load(std::memory_order_relaxed);
    if (prev != nullptr) {
        prev->next.store(next, std::memory_order_relaxed);
    } else {
        m_waiter_head.store(next, std::memory_order_release);
    }
    if (next != nullptr) {
        next->prev.store(prev, std::memory_order_relaxed);
    }
    node.next.store(nullptr, std::memory_order_relaxed);
    node.prev.store(nullptr, std::memory_order_relaxed);
}

void Lease::Run() {
    Clock::time_point last_now = LeaseNow();
    for (;;) {
        const std::uint32_t state = m_state.load(std::memory_order_acquire);
        if ((state & kStateMask) != kArmed) {
            return;  // 已停止；expired 只可能由本线程设置
        }
        const Clock::rep deadline_rep = m_deadline.load(std::memory_order_acquire);
        if (m_state.load(std::memory_order_acquire) != state) {
            // 读截止点期间发生了续约/停止：重读，避免「新序号 + 旧截止点」。
            continue;
        }
        const Clock::time_point now = LeaseNow();
        Clock::time_point deadline =
            Clock::time_point(Clock::duration(deadline_rep));
        if (now < last_now) {
            // 单调时钟回拨（容器 / VM 的时间同步会调整 CLOCK_MONOTONIC）：
            // 继续用原截止点会让租约被无谓延长「回拨量」。按同样的回拨量
            // 前移截止点，窗口长度语义不变；已到期则下一行立刻结束。
            const Clock::duration backward = last_now - now;
            const Clock::rep floor =
                Clock::time_point::min().time_since_epoch().count();
            const Clock::rep adjusted =
                (backward.count() > 0 && deadline_rep > floor + backward.count())
                    ? deadline_rep - backward.count()
                    : floor;
            Clock::rep expected = deadline_rep;
            if (!m_deadline.compare_exchange_strong(
                    expected, adjusted, std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                continue;  // 并发续约写入了更新的截止点：重读
            }
            deadline = Clock::time_point(Clock::duration(adjusted));
        }
        last_now = now;
        if (now >= deadline) {
            // 到期判定与续约竞争同一个状态字：CAS 的 expected 带着读到的
            // 续约序号，中间发生过续约就失败并重读，不会把「刚续过约」的
            // 租约误判成到期。
            std::uint32_t expected = state;
            if (m_state.compare_exchange_strong(
                    expected, (state & ~kStateMask) | kExpired,
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                // 把回调搬出成员后再执行：回调里可能删除本对象，执行期间
                // 不再触碰 this（除了已经搬出的局部副本）。
                std::function<void()> callback = std::move(m_on_expire);
                if (callback) {
                    callback();
                }
                return;
            }
            continue;  // 状态已变（停止 / 续约）：回到顶部重读
        }
        // 分片等待：最多睡 1s 就回到顶部重新取 now 复核是否到期。等待的
        // 谓词由「等待字的值变化」承担：续约/停止都改 m_state，值比较让
        // 唤醒早于入睡也不会丢。
        const Clock::time_point slice_end = SaturatingAdd(now, kMaxWaitSlice);
        const Clock::time_point wake_at =
            deadline < slice_end ? deadline : slice_end;
        // 先写唤醒点、再挂节点：Renew() 读到节点时 wake_at 一定已发布
        // （push 用 release，Renew 用 acquire 读 head）。
        m_waiter.wake_at.store(wake_at.time_since_epoch().count(),
                               std::memory_order_relaxed);
        m_waiter.word.store(&m_state, std::memory_order_relaxed);
        PushWaiter(m_waiter);
        // 挂上后再取期望值：Renew/Stop 若在这之后发生，它们能看到非空
        // 链表并按需唤醒；若在这之前发生，这里读到的值已经不同，
        // futex 的比较会立即返回而不是睡下去。
        const std::uint32_t expected = m_state.load(std::memory_order_acquire);
        if ((expected & kStateMask) != kArmed) {
            PopWaiter(m_waiter);
            return;
        }
        if (expected != state) {
            // 登记前刚续约：用新截止点重算，不睡旧的唤醒点。
            PopWaiter(m_waiter);
            continue;
        }
        PlatformWait(&m_state, expected, wake_at);
        PopWaiter(m_waiter);
    }
}

// ---------------------------------------------------------------------------
// Heartbeat
// ---------------------------------------------------------------------------

struct Heartbeat::State {
    /// 保护 stop 与等待队列；send/on_dead/interval 在启动前写入，之后只读。
    std::mutex mutex;
    std::condition_variable cv;
    /// 停止标志：Stop() 与 Context 取消都会置真。
    bool stop{false};
    /// on_dead 是否已经触发；用 CAS 保证「只触发一次」在多条失败路径上成立。
    std::atomic<bool> dead_fired{false};
    std::chrono::milliseconds interval{kMinHeartbeatInterval};
    std::function<bool()> send;
    std::function<void()> on_dead;
};

Heartbeat::Heartbeat(std::chrono::milliseconds interval)
    : m_interval(NormalizeInterval(interval)) {}

Heartbeat::~Heartbeat() { Stop(); }

void Heartbeat::Start(::go2cpp::Context *ctx, std::function<bool()> send,
                      std::function<void()> on_dead) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_state) {
        // 已在运行：不重启、不叠加线程（重启必须先 Stop，语义更可预期）。
        return;
    }
    if (ctx != nullptr && ctx->Done().IsDone()) {
        // 启动前就取消了：直接不启动，也不触发 on_dead（这不是对端死亡）。
        return;
    }

    auto state = std::make_shared<State>();
    state->interval = m_interval;
    state->send = std::move(send);
    state->on_dead = std::move(on_dead);

    if (ctx != nullptr) {
        // 只捕获 weak_ptr：Context 的回调可能在 Heartbeat 销毁之后才执行，
        // 强引用会让回调把 State 拖到 Context 结束，弱引用则安全失效。
        const std::weak_ptr<State> weak = state;
        const std::uint64_t cancel_id = ctx->Done().AddCallback([weak] {
            const auto locked = weak.lock();
            if (!locked) {
                return;
            }
            {
                std::lock_guard<std::mutex> guard(locked->mutex);
                locked->stop = true;
            }
            locked->cv.notify_all();
        });
        // 注册与取消可能竞态：AddCallback 在信号已完成时会立刻同步执行回调
        // 并返回 0。这里复核一次，避免留下一个「立即退出」的空线程。
        if (ctx->Done().IsDone()) {
            if (cancel_id != 0) {
                ctx->Done().RemoveCallback(cancel_id);
            }
            return;
        }
        m_ctx = ctx;
        m_cancel_id = cancel_id;
    }

    m_state = state;
    m_worker = std::thread([state, ctx] { Run(state, ctx); });
}

void Heartbeat::Stop() {
    std::shared_ptr<State> state;
    std::thread worker;
    ::go2cpp::Context *ctx = nullptr;
    std::uint64_t cancel_id = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        state = std::move(m_state);
        m_state.reset();
        ctx = m_ctx;
        m_ctx = nullptr;
        cancel_id = m_cancel_id;
        m_cancel_id = 0;
        worker = std::move(m_worker);
    }
    if (state) {
        // 先注销 Context 回调，避免对象销毁后还留着一个观测点；注销只保证
        // 「尚未触发的不会再触发」，正在执行的会自己拿 weak_ptr 判活。
        if (ctx != nullptr && cancel_id != 0) {
            ctx->Done().RemoveCallback(cancel_id);
        }
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->stop = true;
        }
        state->cv.notify_all();
    }
    JoinWorker(worker);
}

void Heartbeat::JoinWorker(std::thread &worker) {
    if (!worker.joinable()) {
        return;
    }
    if (worker.get_id() == std::this_thread::get_id()) {
        // 在 on_dead 里调用 Stop()：当前就在心跳线程上，不能自 join。
        worker.detach();
        return;
    }
    worker.join();
}

void Heartbeat::Run(const std::shared_ptr<State> &state, ::go2cpp::Context *ctx) {
    const std::chrono::milliseconds interval = state->interval;
    auto next = std::chrono::steady_clock::now() + interval;
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(state->mutex);
            // 先等一个 interval 再发第一次（Go ticker 语义）：刚建立连接时
            // 双方通常已经在握手报文里交换过存活信息，不需要立刻再打一包。
            if (state->cv.wait_until(lock, next, [&state] { return state->stop; })) {
                return;
            }
        }
        // send() 是用户代码：抛异常也按「死亡」处理，不能让后台线程把进程
        // 带走（std::thread 里未捕获异常会直接 std::terminate）。
        bool alive = false;
        try {
            alive = state->send && state->send();
        } catch (...) {
            alive = false;
        }
        if (!alive) {
            const bool canceled = ctx != nullptr && ctx->Done().IsDone();
            bool expected = false;
            if (!canceled && state->dead_fired.compare_exchange_strong(expected, true)) {
                if (state->on_dead) {
                    state->on_dead();
                }
            }
            return;
        }
        next += interval;
        const auto now = std::chrono::steady_clock::now();
        if (next <= now) {
            // 发送耗时超过一个周期（例如 send 内部阻塞）：重新对齐到「现在 +
            // interval」，避免连续补发一串心跳把对端打爆。
            next = now + interval;
        }
    }
}

} // namespace go2cpp::relay
