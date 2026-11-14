#pragma once

#include "go2cpp/platform/net_types.hpp"  // SocketHandle / ToNative / IsValidSocket

#include "go2cpp/context.hpp"
#include "go2cpp/io_backend.hpp"
#include "go2cpp/scheduler.hpp"

#include <chrono>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace go2cpp::io {

struct DescriptorRegistryState;

// 非阻塞系统调用前捕获的代际句柄，并一直保留到等待结束。数字 fd 被复用
// 时不会重新激活旧句柄。
/**
 * fd 的代际令牌。
 *
 * 依赖：DescriptorRegistryState 的登记表；对上层/Hook 提供 fd、代际和
 * 有效性查询。令牌不拥有 fd，只防止 close/复用后旧等待错误地唤醒。
 */
/** @brief 记录文件描述符代际，防止关闭后旧等待节点误唤醒。 */
class DescriptorToken final {
public:
    ~DescriptorToken();
    /** @brief 返回关联 fd。 */
    SocketHandle fd() const noexcept { return m_fd; }
    /** @brief 返回 fd 当前代际编号。 */
    std::uint64_t generation() const noexcept { return m_generation; }
    /** @brief 返回令牌是否仍有效。 */
    bool valid() const noexcept { return m_valid.load(std::memory_order_acquire); }

private:
    DescriptorToken(SocketHandle fd, std::uint64_t generation,
                    std::weak_ptr<DescriptorRegistryState> registry);
    SocketHandle m_fd;
    std::uint64_t m_generation;
    std::atomic<bool> m_valid{true};
    std::weak_ptr<DescriptorRegistryState> m_registry;
    friend class DescriptorGuard;
};

using DescriptorTokenPtr = std::shared_ptr<const DescriptorToken>;

// 进程级的短生命周期门。绝不能跨 park 或阻塞系统调用持有它。Hook 在
// 失效标记与 close/dup2 期间持有；IOManager 在验证 token 并发布 epoll
// interest 期间持有。
/**
 * fd 注册表的短生命周期保护。
 *
 * 依赖：DescriptorRegistryState 按 fd 分条的递归互斥锁；对上层/Hook 提供
 * Capture 和 Invalidate 的原子窗口。不能跨阻塞系统调用或 Fiber park 持有。
 *
 * 为什么按 fd 分条：Hook 的每个 recv/send/fcntl/setsockopt 都要持有这个门，
 * 单一全局锁在 12+ 个 worker 下会把它们串行化。WSL2 实测一次竞争约
 * 55-75µs（等于一次跨线程 futex 往返），短连接 accept 路径上的两次
 * setsockopt 就要 168µs，直接把连接建立压到 5k/s。分条后仍然保证
 * 「同一个 fd」的 Capture/Invalidate/在途 syscall 互斥 —— 这正是 fd 复用
 * 安全所需要的不变式 —— 不同 fd 之间不再互相阻塞。
 */
/** @brief 持有 fd 所在条带的注册表锁并管理令牌生命周期的 RAII 守卫。 */
class DescriptorGuard final {
public:
    /**
     * @param fd 需要保护的描述符；构造时锁住该 fd 所属的注册表条带。
     * @note 同一线程对同一 fd 可重复构造（条带锁是递归互斥量）。
     */
    explicit DescriptorGuard(SocketHandle fd);
    ~DescriptorGuard();
    DescriptorGuard(const DescriptorGuard&) = delete;
    DescriptorGuard& operator=(const DescriptorGuard&) = delete;
    /** @brief 捕获 fd 当前代际令牌。 */
    static DescriptorTokenPtr Capture(SocketHandle fd);
    /** @brief 使 fd 当前代际失效并唤醒相关等待。 */
    static void Invalidate(SocketHandle fd) noexcept;

private:
    std::shared_ptr<DescriptorRegistryState> m_state;
    std::unique_lock<std::recursive_mutex> m_lock;
};

/** @brief IOManager 支持的可读、可写和错误事件。 */
enum class IOEvent : std::uint8_t {
    kRead = 1,
    kWrite = 2,

    Read = kRead,
    Write = kWrite,
};

/** @brief 单 fd 等待结果状态。 */
enum class WaitStatus : std::uint8_t {
    kReady = 1,
    kTimeout,
    kCancelled,
    kClosed,
    kError,

    Ready = kReady,
    Timeout = kTimeout,
    Cancelled = kCancelled,
    Closed = kClosed,
    Error = kError,
};

/** @brief 单 fd 等待的状态和系统错误码。 */
struct WaitResult {
    WaitStatus status{WaitStatus::kError};
    int system_error{0};

    /// @brief 返回单 fd 等待结果是否就绪。
    bool ready() const noexcept { return status == WaitStatus::kReady; }
    /// @brief 是否就绪（等价于 ready()）。
    explicit operator bool() const noexcept { return ready(); }
};

// 一个等待项描述一个 fd 上的读/写就绪条件。expected_descriptor 可选，
// 用于把数字 fd 与捕获时的代际绑定，避免 close+复用后误唤醒旧等待。
/** @brief wait_many 请求项。 */
struct WaitRequest {
    SocketHandle fd{kInvalidSocket};
    IOEvent event{IOEvent::kRead};
    DescriptorTokenPtr expected_descriptor;
};

/** @brief wait_any 返回的第一个就绪 fd。 */
struct WaitAnyResult {
    static constexpr std::size_t kNoIndex =
        static_cast<std::size_t>(-1);

    WaitStatus status{WaitStatus::kError};
    int system_error{0};
    std::size_t index{kNoIndex};
    SocketHandle fd{kInvalidSocket};
    IOEvent event{IOEvent::kRead};

    /// @brief 返回是否拿到了第一个就绪的 fd（status 就绪且索引有效）。
    bool ready() const noexcept {
        return status == WaitStatus::kReady && index != kNoIndex;
    }
    /// @brief 是否拿到了第一个就绪的 fd（等价于 ready()）。
    explicit operator bool() const noexcept { return ready(); }
};

// wait_many 在一次唤醒中返回已经完成的所有请求索引。它不是“等待所有
// 请求都完成”的屏障；需要屏障时应使用多个任务或 WaitGroup。ready_indices
// 按请求注册顺序排列，调用方可以据此稳定地分发后续 Fiber 工作。
// 同一集合内不得重复提交相同 fd/方向；补采样只完成该 fd/方向等待队列的
// 队头节点，以保持多个 Fiber 之间的 FIFO。
/** @brief wait_many 返回的全部就绪 fd 索引。 */
struct WaitManyResult {
    WaitStatus status{WaitStatus::kError};
    int system_error{0};
    std::vector<std::size_t> ready_indices;

    /// @brief 返回本次唤醒是否至少有一个就绪索引。
    bool ready() const noexcept {
        return status == WaitStatus::kReady && !ready_indices.empty();
    }
    /// @brief 本次唤醒是否至少有一个就绪请求（等价于 ready()）。
    explicit operator bool() const noexcept { return ready(); }
};

/**
 * @brief IOManager 的只读调试快照。
 *
 * ## 字段口径
 * - `fd_slots`：仍被保留的 FdSlot 数（含为空闲复用而保留的槽位）；
 * - `slots_with_waiters`：至少有一个读/写等待者的槽位数；
 * - `epoll_registered`：当前在 epoll 中仍注册着的 fd 数；
 * - `pending_read/pending_write`：EAGAIN 轮询缓存的一次性边沿数；
 * - `timers`：deadline 索引中的条目数。
 *
 * 快照逐条带加锁采集，不是同一瞬间的全局原子视图。
 */
struct IOManagerDebugSnapshot {
    bool running{false};
    bool accepting{false};
    bool worker_polling{false};
    std::size_t fd_slots{0};
    std::size_t slots_with_waiters{0};
    std::size_t epoll_registered{0};
    std::size_t reader_waiters{0};
    std::size_t writer_waiters{0};
    std::size_t pending_read{0};
    std::size_t pending_write{0};
    std::size_t timers{0};
    std::size_t scheduler_runnable{0};
    std::size_t scheduler_workers{0};
};

/**
 * @brief 注册槽表耗尽时的统一错误出口（P2-12）。
 *
 * @param capacity [in] 当前平台槽表容量；0 表示该平台不使用槽表（Linux）。
 * @param fd [in] 触发耗尽的 fd，仅用于诊断输出。
 * @return 恒为 `ENOSPC`，便于调用点直接 `return RegistrationSlotExhaustedError(...)`。
 *
 * ## 为什么单独抽出来
 * Windows 的 token 高 32 位编码的是**固定槽号**（`1<<16` 项槽表），耗尽时
 * 旧实现只返回裸 `ENOSPC`：现场无法区分「槽表耗尽」与「fd 非法/后端错误」，
 * 也没有容量和 fd 线索。这里统一输出一条可诊断信息（容量、fd、修复建议），
 * 同时把错误码固定为 ENOSPC，调用方和测试都依赖这个契约。
 *
 * ## 并发/失败语义
 * 纯函数、`noexcept`；只向 stderr 写一行诊断，不改变任何状态。
 */
int RegistrationSlotExhaustedError(std::size_t capacity, SocketHandle fd) noexcept;

/**
 * 面向调度器 Fiber 的 Linux fd 就绪管理器。
 *
 * 依赖：Scheduler 提供 G 的 park/wake 和 Timer/Context 的取消截止时间，
 * DescriptorRegistryState 为 fd 提供代际校验，Linux epoll 提供读写就绪。
 * 对上层提供单 fd、多 fd、超时、取消和关闭通知；不负责真正 read/write，
 * 也不拥有调用方的 fd。Wait 只允许在当前 IOManager 管理的 G 中调用，
 * 普通线程应使用系统 poll/select。就绪必须先注册再 park，竞态事件由
 * Scheduler 的 pending 唤醒令牌保存；同一 fd/方向的等待按 FIFO 完成。
 * Hook 层必须在真实 close 前调用 NotifyClose，避免数字 fd 复用后产生旧
 * 事件误唤醒。
 */
class IOManager final {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    using Duration = Clock::duration;

    /**
     * @brief 创建 IOManager。
     * @param config 调度器配置。
     * @param backend 可选多路复用后端；为空时创建默认后端（Linux 为 epoll）。
     * @details 后端只负责 fd readiness，Fiber 等待、超时、取消和 close 仍由
     *          IOManager 状态机处理。后端对象必须支持线程安全 wake/remove。
     */
    explicit IOManager(SchedulerConfig config = {},
                       IOBackendPtr backend = {});
    /** @brief 停止并释放内部资源。 */
    ~IOManager();

    IOManager(const IOManager&) = delete;
    IOManager& operator=(const IOManager&) = delete;

    // 启动内部 Scheduler 和 epoll 轮询线程；返回 true 表示本次完成启动。
    /** @brief 启动调度线程与 epoll。 */
    bool start();
    // 停止接收新任务，唤醒等待者并回收内部线程；可重复调用。
    /** @brief 停止 IOManager 并等待线程退出。 */
    void shutdown();
    /** @brief 返回 IOManager 是否运行。 */
    bool is_running() const noexcept;

    /// @brief 启动。
    bool Start() { return start(); }
    /// @brief 请求停止并等待资源回收。
    void Shutdown() { shutdown(); }
    /// @brief 判断 Running 是否成立。
    bool IsRunning() const noexcept { return is_running(); }

    /** @brief 提交一个由 IOManager 调度的 Fiber。 */
    std::shared_ptr<Task> go(Task::Function function);
    /// @brief 创建并登记任务（go 的别名）。
    std::shared_ptr<Task> Go(Task::Function function) {
        return go(std::move(function));
    }

    // 等待一个 fd 的读/写就绪。参数 fd 为数字描述符，event 为读或写，
    // deadline 是可选的单调时钟截止点，context 可取消等待，token 用于
    // 校验 fd 代际。返回 WaitResult：ready/timeout/cancelled/closed/error。
    WaitResult wait(SocketHandle fd, IOEvent event,
                    std::optional<TimePoint> deadline = std::nullopt,
                    ContextPtr context = {},
                    DescriptorTokenPtr expected_descriptor = {});
    // 以相对 timeout 等待 fd；timeout<=0 表示立即检查。其余参数和 wait
    // 相同，返回值携带最终状态及 errno。
    WaitResult wait_for(SocketHandle fd, IOEvent event, Duration timeout,
                        ContextPtr context = {});

    // 一次等待多个 fd，返回第一个获胜项。requests 是 fd/方向请求列表，
    // deadline/context 与 wait 相同；仅允许当前 IOManager 的 managed Fiber
    // 调用，普通线程返回 kError/EPERM，应使用系统 poll/select。
    WaitAnyResult wait_any(const std::vector<WaitRequest>& requests,
                           std::optional<TimePoint> deadline = std::nullopt,
                           ContextPtr context = {});
    /// @brief 在超时内等待任一请求就绪，返回第一个就绪项。
    WaitAnyResult wait_any_for(const std::vector<WaitRequest>& requests,
                               Duration timeout, ContextPtr context = {});
    // 等待多个请求中已经就绪的所有队头项，返回 ready_indices；它不是
    // “所有请求都完成”的屏障。
    WaitManyResult wait_many(
        const std::vector<WaitRequest>& requests,
        std::optional<TimePoint> deadline = std::nullopt,
        ContextPtr context = {});
    /// @brief 在超时内收集本次唤醒就绪的全部请求索引。
    WaitManyResult wait_many_for(const std::vector<WaitRequest>& requests,
                                 Duration timeout, ContextPtr context = {});

    /// @brief 等待指定 fd 的事件（wait 的别名）。
    WaitResult Wait(SocketHandle fd, IOEvent event,
                    std::optional<TimePoint> deadline = std::nullopt,
                    ContextPtr context = {}) {
        return wait(fd, event, deadline, std::move(context));
    }
    /// @brief 以相对超时等待指定 fd 的事件。
    WaitResult WaitFor(SocketHandle fd, IOEvent event, Duration timeout,
                       ContextPtr context = {}) {
        return wait_for(fd, event, timeout, std::move(context));
    }
    /// @brief 等待任一请求就绪（wait_any 的别名）。
    WaitAnyResult WaitAny(const std::vector<WaitRequest>& requests,
                          std::optional<TimePoint> deadline = std::nullopt,
                          ContextPtr context = {}) {
        return wait_any(requests, deadline, std::move(context));
    }
    /// @brief 以相对超时等待任一请求就绪。
    WaitAnyResult WaitAnyFor(const std::vector<WaitRequest>& requests,
                             Duration timeout, ContextPtr context = {}) {
        return wait_any_for(requests, timeout, std::move(context));
    }
    /// @brief 收集本次唤醒就绪的全部请求（wait_many 的别名）。
    WaitManyResult WaitMany(
        const std::vector<WaitRequest>& requests,
        std::optional<TimePoint> deadline = std::nullopt,
        ContextPtr context = {}) {
        return wait_many(requests, deadline, std::move(context));
    }
    /// @brief 以相对超时收集本次唤醒就绪的请求索引。
    WaitManyResult WaitManyFor(const std::vector<WaitRequest>& requests,
                               Duration timeout, ContextPtr context = {}) {
        return wait_many_for(requests, timeout, std::move(context));
    }

    // 取消指定 fd/方向的等待并返回是否找到等待者；不会关闭 fd。
    /** @brief 取消指定 fd 事件并唤醒等待 Fiber。 */
    bool cancel(SocketHandle fd, IOEvent event);
    /** @brief 取消 fd 的全部等待事件。 */
    bool cancel_all(SocketHandle fd);
    /// @brief 请求取消。
    bool Cancel(SocketHandle fd, IOEvent event) { return cancel(fd, event); }
    /// @brief 取消全部挂起的等待。
    bool CancelAll(SocketHandle fd) { return cancel_all(fd); }

    // Hook 层在真实 close 前调用。当前等待者收到 kClosed/EBADF，旧 epoll
    // 载荷同时失效。
    /** @brief 通知 fd 即将关闭并清理全部等待节点。 */
    bool notify_close(SocketHandle fd);
    /// @brief 通知/唤醒 Close。
    bool NotifyClose(SocketHandle fd) { return notify_close(fd); }
    // Hook 使用的跨 IOManager 安全路由；回调只保留 State 弱引用，析构中
    // 不会解引用已经销毁的 IOManager。
    /** @brief 通知全部 IOManager 某 fd 已关闭。 */
    static void NotifyCloseAll(SocketHandle fd) noexcept;

    /// @brief 调度。
    Scheduler& scheduler() noexcept { return m_scheduler; }
    /// @brief 调度。
    const Scheduler& scheduler() const noexcept { return m_scheduler; }
    /// @brief 读取/查找 Scheduler。
    Scheduler& GetScheduler() noexcept { return m_scheduler; }
    /// @brief 读取/查找 Scheduler。
    const Scheduler& GetScheduler() const noexcept { return m_scheduler; }

    // 返回拥有 Scheduler::current_scheduler() 的 IOManager；没有时返回空。
    /** @brief 返回当前线程绑定的 IOManager。 */
    static IOManager* current() noexcept;
    /// @brief 返回当前线程的 IOManager。
    static IOManager* Current() noexcept { return current(); }

    /**
     * @brief 采集 FdSlot / 等待者 / epoll 注册的只读快照。
     * @note 遍历 64 条文带并逐条加锁，成本高于普通计数；仅在调试/CLI
     *       路径调用。不改变任何等待节点的状态。
     */
    IOManagerDebugSnapshot DebugSnapshot() const;

private:
    struct State;

    // 构造期从 SchedulerConfig 抄出的 allow_idle_shrink（A4 P1-3）。该配置
    // 下调度器 worker 永远不会进入 idle poller（见
    // src/concurrency/scheduler.cpp 中进入条件的显式排除），因此必须保留
    // 独立 poller 线程。声明在 m_scheduler 之前，保证成员初始化顺序能读到
    // 尚未 move 的 config。
    bool m_allow_idle_shrink{false};
    Scheduler m_scheduler;
    std::shared_ptr<State> m_state;
};

}  // namespace go2cpp::io

namespace go2cpp {
using IOManager = io::IOManager;
using IOEvent = io::IOEvent;
using IOWaitResult = io::WaitResult;
using IOWaitStatus = io::WaitStatus;
using IOWaitRequest = io::WaitRequest;
using IOWaitAnyResult = io::WaitAnyResult;
using IOWaitManyResult = io::WaitManyResult;
}  // namespace go2cpp
