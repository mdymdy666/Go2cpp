#pragma once

/// @file event_loop.hpp
/// @brief JinShan REQ-007：单线程事件循环 + 毫秒级定时器（rd::net）。
///
/// @details 职责边界：
///          - **单线程**：本类不建线程。Run() 阻塞在调用它的线程上，所有 IO /
///            定时器 / Post 回调都在该线程执行，上层不需要加锁；
///          - **不解析协议**：收到的数据报/流字节原样交给统一的
///            `rd::net::Protocol` / `rd::net::StreamProtocol` 事件循环层回调
///            （定义见 protocol.hpp），本层不认魔法数、不分帧、不做重排或重传决策
///            （属于 REQ-008/REQ-009）；
///          - **平台**：Linux/POSIX 用 poll(2) + eventfd(2)；Windows 用
///            WSAEventSelect + WaitForMultipleObjectsEx（每个 socket 一个
///            WSAEVENT），Post/Stop 用 CreateEvent 的自动重置事件唤醒。
///            **Windows 上限**：WaitForMultipleObjects 的句柄上限是 64
///            （MAXIMUM_WAIT_OBJECTS），其中 1 个留给唤醒事件，所以单个
///            事件循环最多挂 63 个 socket；超出时 Attach* 返回 false。
///            Windows 不用 WSAPoll：它对非阻塞 connect/UDP 的事件语义与
///            poll(2) 不一致，且无法等待非 socket 的 HANDLE。
///
///          单 tick 回调顺序（固定，测试断言）：
///          1. **Post 任务**：上一 tick 结束后新投递的任务，FIFO 保序，整批执行；
///          2. **到期定时器**：截止 tick 起点已到期的定时器，按 (deadline, id) 升序；
///          3. **IO 事件**：poll(2) 返回后派发，每个 socket 单 tick 最多 64 个数据报
///             / 读事件（防单个 socket 饿死其它 socket）。
///          回调中新投递的任务或新调度的定时器（即使 delay=0）进入下一个 tick，
///          不在当前 tick 内插队——顺序可预测，也避免回调自调度把单 tick 拖长。
///
///          精度：poll 超时按「最近定时器剩余时间向上取整到毫秒」计算，目标 ≤5ms；
///          poll 的时钟粒度为 1ms（Linux），定时器不会早于 deadline 触发。
///
///          线程安全：只有 Post() 与 Stop() 允许从其它线程调用；其余接口必须在
///          Run() 之前或 loop 线程内调用。
///
///          依赖方向：本头 include protocol.hpp（后者只前置声明 EventLoop），
///          `rd::net::Protocol` / `rd::net::StreamProtocol` 只有单一来源，不再有
///          占位定义，也无头文件循环。

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

#include "go2cpp/rd_net/protocol.hpp"
#include "go2cpp/rd_net/socket.hpp"

namespace rd::net {

/// @brief 事件循环使用的单调时钟（不受系统时间调整影响）。
using EventClock = std::chrono::steady_clock;
using EventTimePoint = EventClock::time_point;

/// @brief 事件循环内部实现细节（非稳定 API，仅同一模块与测试使用）。
namespace detail {

/// @brief 把剩余微秒向上取整为毫秒，并钳制到 [0, max_ms]；**先除后加**，不会溢出。
///
/// @param remaining_us [in] 距离最近定时器截止时间的微秒数；<=0 视为已到期。
/// @param max_ms [in] 毫秒上限（调用方传正的常量，如 60000）；<=0 返回 0。
///
/// @return 范围 [0, max_ms] 的 poll 超时毫秒数。
///
/// @note P2 修复：旧实现 `(remaining_us + 999) / 1000` 在 remaining_us 接近
///       LLONG_MAX 时是有符号溢出（未定义行为）。这里先整除再判断余数，
///       whole_ms 最大约 LLONG_MAX/1000，`whole_ms + 1` 不可能溢出。
///       放在 detail 命名空间**仅为边界测试**可覆盖（生产代码只经
///       ComputePollTimeoutMs 调用），不构成稳定的公开 API 承诺。
inline int PollTimeoutMsFromMicros(long long remaining_us, int max_ms) noexcept {
    if (remaining_us <= 0 || max_ms <= 0) {
        return 0;
    }
    const long long whole_ms = remaining_us / 1000;
    if (whole_ms >= max_ms) {
        return max_ms;
    }
    const long long ceiling_ms = whole_ms + (remaining_us % 1000 != 0 ? 1 : 0);
    return static_cast<int>(ceiling_ms > max_ms ? max_ms : ceiling_ms);
}

}  // namespace detail

/// @brief 单线程事件循环（POSIX: poll(2) + eventfd；Windows:
///        WSAEventSelect + WaitForMultipleObjects 唤醒事件），最小堆定时器。
class EventLoop {
public:
    /// @brief 创建事件循环。失败时返回 Err(kIoError, errno)。
    ///
    /// @return
    /// - 成功：持有 poll 集 / 唤醒 fd 的 `EventLoop`，由调用方用
    ///   `std::unique_ptr` 管理生命周期；析构前必须先 Detach 全部 handler；
    /// - 失败：`Err(kIoError, errno)`——调用方**必须**读 errno（EMFILE/ENFILE
    ///   通常是 fd 耗尽），不要对同一个循环对象重试。
    static Result<std::unique_ptr<EventLoop>> Create();

    /// @brief 析构：释放 poll 集 / 唤醒 fd；不回调任何 handler（须先 Detach）。
    ~EventLoop();

    /// @brief 禁止拷贝：事件循环独占 fd 与事件句柄，拷贝会导致双重关闭。
    EventLoop(const EventLoop&) = delete;
    /// @brief 禁止赋值：同拷贝构造，避免双重关闭。
    EventLoop& operator=(const EventLoop&) = delete;

    /// @brief 绑定 UDP socket。fd 无效时返回 false（不注册）。重复绑定只更新 handler；
    ///        新 handler 会在返回前收到 OnAttached。
    ///
    /// @param socket [in,out] 已打开且非阻塞的 UDP socket；本函数只登记 fd 与读
    ///        事件，不改 socket 选项。对象须存活到 Detach 或循环析构。
    /// @param handler [in] 协议回调的接收者；可为 nullptr（只登记不收包）。
    ///        生命周期由调用方保证——handler 析构前必须先 Detach。
    ///
    /// @return
    /// - true：已加入 poll / WSAEventSelect 集合，下一 tick 起可能收到回调；
    /// - false：socket 无效、槽位分配失败，或 Windows 上句柄超过 63 个——
    ///   调用方**不要**再用该 socket 发数据，先关闭它并降级到独立循环。
    bool AttachDatagram(DatagramSocket& socket, Protocol* handler);

    /// @brief 绑定 TCP socket。fd 无效时返回 false（不注册）。重复绑定只更新 handler；
    ///        新 handler 会在返回前收到 OnAttached。
    ///
    /// @param socket [in,out] 已连接且非阻塞的 TCP socket；只登记 fd 与读事件，
    ///        socket 选项保持不变。对象须存活到 Detach 或循环析构。
    /// @param handler [in] 流协议回调接收者；可为 nullptr（只登记不收数据）。
    ///        生命周期由调用方保证——handler 析构前必须先 Detach。
    ///
    /// @return
    /// - true：已加入 poll / WSAEventSelect 集合，下一 tick 起可能收到回调；
    /// - false：socket 无效、槽位分配失败，或 Windows 上句柄超过 63 个——
    ///   调用方**不要**继续读该连接，按连接不可用处理。
    bool AttachStream(StreamSocket& socket, StreamProtocol* handler);

    /// @brief 解绑 UDP socket；已绑定时返回 true，并回调 handler->OnDetached()。
    ///
    /// @param socket [in,out] 之前 AttachDatagram 传入的同一对象；未绑定时也安全
    ///        （直接返回 false，不触发回调）。
    ///
    /// @return
    /// - true：解绑成功，`handler->OnDetached()` 已在当前 loop 线程同步执行；
    ///   调用方此后可以关闭 socket、释放 handler；
    /// - false：该 socket 未绑定——调用方**不要**假设回调已发生，按未注册处理。
    bool Detach(DatagramSocket& socket);

    /// @brief 解绑 TCP socket；已绑定时返回 true，并回调 handler->OnDetached()。
    ///
    /// @param socket [in,out] 之前 AttachStream 传入的同一对象；未绑定时也安全
    ///        （直接返回 false，不触发回调）。
    ///
    /// @return
    /// - true：解绑成功，`handler->OnDetached()` 已在当前 loop 线程同步执行；
    ///   调用方此后可以关闭 socket、释放 handler；
    /// - false：该 socket 未绑定——调用方**不要**假设回调已发生，按未注册处理。
    bool Detach(StreamSocket& socket);

    /// @brief 延迟 delay 后执行 callback，返回定时器 id。
    /// @note delay 为负按 0 处理；回调在 loop 线程执行；id 单调递增且永不为 0。
    ///
    /// @param delay [in] 延迟毫秒数，范围 [-2^63, 2^63)；负数按 0（下一 tick 执行）。
    ///        基于 steady_clock，不受系统时间调整影响。
    /// @param callback [in] 到期回调；不得为空 `std::function`（空对象在到期 tick
    ///        调用会抛 bad_function_call）。回调捕获的资源须存活到 CancelTimer
    ///        或执行完毕。
    ///
    /// @return 定时器 id（>=1，单调递增），交给 CancelTimer 使用；调用方**不要**
    ///         跨 Stop() 复用 id——Stop 后未执行的定时器会被丢弃。
    std::uint64_t ScheduleAfter(std::chrono::milliseconds delay,
                                std::function<void()> callback);

    /// @brief 取消定时器。返回 false 表示 id 非法（0）；已触发或已在取消中的 id
    ///        返回 true 但不会再执行（惰性删除）。
    ///
    /// @param id [in] ScheduleAfter 返回的定时器 id；0 是保留的非法值。
    ///
    /// @return
    /// - true：id 有效，该定时器之后**不会**再触发（可能已在当前 tick 执行过，
    ///   取决于调用时刻）；
    /// - false：id 为 0 或从未分配——调用方**不要**重试，按「已无该定时器」处理。
    bool CancelTimer(std::uint64_t id);

    /// @brief 跨线程投递任务（唯一允许跨线程的入口之一）。唤醒阻塞中的 poll。
    ///
    /// @param task [in] 待执行的可调用对象；不得为空 `std::function`（空对象在
    ///        loop 线程执行会抛 bad_function_call）。任务在下一 tick 的 Post 阶段
    ///        按 FIFO 整批执行；Stop() 之后投递的任务被丢弃，不再执行。
    void Post(std::function<void()> task);

    /// @brief 阻塞运行，直到 Stop()。返回后不再执行任何回调。
    void Run();

    /// @brief 请求停止（可从其它线程调用）。Run() 返回后未执行的任务被丢弃。
    void Stop();

    /// @brief 当前 tick 序号，从 1 开始；在回调里读到的是本 tick 的序号。
    ///
    /// @return 单调递增的 tick 计数（acquire 语义）；任意线程可读。只用于诊断 /
    ///         限流，**不要**拿它做业务时序断言（Run() 之前恒为 0）。
    std::uint64_t tick_count() const noexcept {
        return tick_.load(std::memory_order_acquire);
    }

    /// @brief 当前已绑定的 socket 数（诊断用，非线程安全）。
    ///
    /// @return UDP + TCP 绑定槽位数，范围 [0, 63]（Windows 句柄上限）；
    ///         只能在 loop 线程或 Run() 之前调用。
    std::size_t attached_count() const noexcept;

    /// @brief 当前未触发且未取消的定时器数（诊断用，非线程安全，含少量已取消项）。
    ///
    /// @return 最小堆中的定时器条目数（惰性删除，可能略大于实际有效数，范围
    ///         [0, 已调度总数]）；只能在 loop 线程或 Run() 之前调用。
    std::size_t timer_count() const noexcept;

private:
    EventLoop();

    void DrainPostedTasks();
    void FireDueTimers(EventTimePoint cutoff);
    void RefreshPollSet();
    int ComputePollTimeoutMs();
    void DispatchReadyEvents(int ready);
    void DrainDatagramSlot(std::size_t slot);
    void DrainStreamSlot(std::size_t slot);
    void DetachSlot(std::size_t slot);
    void DrainWakeFd();
    void Wake();

    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic<bool> stop_{false};
    std::atomic<std::uint64_t> tick_{0};
};

}  // namespace rd::net
