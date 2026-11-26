#pragma once

/**
 * @file lease.hpp
 * @brief 租约（Lease）与心跳（Heartbeat）：单调时钟驱动的「存活窗口 + 周期探测」（JinShan REQ-005）。
 *
 * ## 模块定位
 *
 * 两者都只负责**时间**，不碰连接、不发报文：
 *
 * - `Lease`：一个「最后一次续约后 timeout 内有效」的窗口。到期时回调一次
 *   `on_expire`，由调用方决定怎么处置（关连接、清路由、上报）。典型用法是
 *   RDCH 的「90s 没收到心跳判半开」；
 * - `Heartbeat`：按 `interval` 周期调用调用方给的 `send()`。连续返回失败时
 *   回调一次 `on_dead`。典型用法是每 30s 发一次心跳帧。
 *
 * 为什么放在同一份头文件/实现里：它们共享同一条硬约束——**只用单调时钟**
 * （`std::chrono::steady_clock`），且终态回调只允许触发一次。JinShan 的
 * 「30s 心跳 / 90s 判半开」也是同一处配置；拆成两个编译单元只会把这条
 * 时钟约定各写一遍，更容易漂移。
 *
 * ## 单调时钟
 *
 * 所有等待都基于 `steady_clock`（Linux 上是 `CLOCK_MONOTONIC`），**不读墙钟**。
 * 因此 NTP 校时、手工改系统时间、跨时区不会让租约提前/推迟触发。
 * 对应的验收测试用 `LD_PRELOAD` 注入 `clock_gettime(CLOCK_REALTIME)` 跳变
 * （+1 小时）来证明这一点，见 `tests/relay/test_lease_clockjump.cpp`。
 *
 * ## 与业务超时分离
 *
 * `Lease` 不取消任何业务操作，也不生成 `Context`；它只回答「这个窗口还在
 * 不在」。业务侧的读写超时/重试策略由调用方自己的 `Context`/deadline 决定，
 * 两者不要互相代替：租约判的是**对端是否还活着**，业务超时判的是**这一次
 * 请求是否值得继续等**。
 *
 * ## 线程模型
 *
 * 每个 `Lease` / `Heartbeat` 各占**一个后台线程**（等待原语：`Lease` 用
 * 平台 futex/WaitOnAddress 按地址 park，`Heartbeat` 用条件变量，都不轮询）。
 * 这对「每连接一两个定时器」的量级足够；不要拿它做十万级定时器——
 * 那种场景应换成中心定时器。回调都在后台线程上执行：
 *
 * - 回调里**不要长时间阻塞**，否则会推迟同对象后续的状态收尾；
 * - 回调里可以安全调用本对象的 `Stop()` / `Renew()`（实现里处理了自连接）；
 * - 回调里可以删除本对象（析构会检测「当前就在计时线程上」并放弃 join），
 *   但这是最后手段，正常写法应在回调外管理生命周期。
 *
 * ## 续约热路径
 *
 * `Lease::Renew()` 的常态是「没有等待者」：此时它只做一次原子 load、
 * 一次 `steady_clock::now()`、一次 deadline store 和一次状态字 CAS，
 * **不发任何系统调用**（MinGW 上 `std::mutex` + 条件变量版本在这条路径上
 * 要走 winpthreads 的内部锁，是 1.35× 差距的主因）。只有链表上有等待者
 * 且新的截止点早于它的唤醒点时，才会发一次按地址唤醒。
 *
 * ## 已知边界
 *
 * - 回调只保证**最多一次**：`Stop()` 与到期竞争时，可能已经有一次回调在执行，
 *   `Stop()` 不会中断正在执行的回调，也不会再追加一次；
 * - 两个对象都不做线程池复用，析构会等待后台线程退出（若回调正在执行，
 *   析构会等回调返回）；
 * - `Heartbeat::Start` 需要先 `Stop` 才能再次启动（重复 `Start` 是空操作）。
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace go2cpp {
class Context;
} // namespace go2cpp

namespace go2cpp::relay {

/**
 * @brief 可续约的存活窗口：构造即开始计时，`Renew()` 重置，到期回调一次。
 *
 * ## 状态机
 * ```
 *   [Armed] --Renew()--> [Armed]        （只看最近一次 Renew）
 *      |                    |
 *      | timeout 到期        | Stop()
 *      v                    v
 *   [Expired] --on_expire--> （回调一次，此后 Renew 无效）   [Stopped]（不再触发）
 * ```
 *
 * ## 语义
 * - 构造时立即布防：从构造时刻起 `timeout` 内没有 `Renew()` 就触发；
 * - `Renew()` 把截止时间重置为「现在 + timeout」；到期或 `Stop()` 之后再
 *   `Renew()` 是空操作（不会复活一个已经结束的租约）；
 * - `Stop()` 幂等：取消后永不再触发；`Stop()` 之后对象仍可安全析构；
 * - `timeout <= 0` 合法：等价于「下一次检查立即到期」，用于测试或
 *   「必须马上超时」的降级路径；`timeout` 超过 1 天时按 1 天封顶（防止
 *   `now + timeout` 的有符号加法溢出，实现内部常量见 `lease.cpp`）；
 * - 计时线程按 ≤1s 分片等待，并在检测到单调时钟回拨时按回拨量前移截止点：
 *   单调时钟被 VM/容器时间同步调整时，租约窗口不会被无谓延长；
 * - `on_expire` 可以为空，此时租约只静默到期。
 *
 * @warning 回调在计时线程上执行；`~Lease()` 会等待该线程退出，所以不要在
 *          `on_expire` 里无限阻塞。
 */
class Lease final {
public:
    using Clock = std::chrono::steady_clock;

    /**
     * @brief 创建并立即布防。
     * @param timeout 未续约的存活时长（`<= 0` 表示立即到期）。
     * @param on_expire 到期回调，最多执行一次；可为空。
     */
    Lease(std::chrono::milliseconds timeout, std::function<void()> on_expire);

    /** @brief 停止并等待计时线程退出（等价于 `Stop()` 后再析构）。 */
    ~Lease();

    Lease(const Lease &) = delete;
    Lease &operator=(const Lease &) = delete;
    Lease(Lease &&) = delete;
    Lease &operator=(Lease &&) = delete;

    /** @brief 重置计时（现在 + timeout）。已到期或已停止时为空操作。 */
    void Renew();

    /** @brief 取消租约，幂等；取消后不会再触发 `on_expire`。 */
    void Stop();

private:
    /**
     * @brief 侵入式等待节点：内嵌在 `Lease` 里，等待期间挂到链表上。
     *
     * 每个 `Lease` 只有一个计时线程，所以节点是**成员**而不是堆分配：
     * 续约、停止、到期、等待都不产生任何内存分配。`Renew()` 只在链表
     * 非空时才做唤醒判断；空链表就是「无等待者」的唯一判据。
     */
    struct WaiterNode {
        /// 等待字类型：`Lease::m_state` 所在的 4 字节原子字。
        using Word = std::atomic<std::uint32_t>;
        /// 链表后继/前驱：只有计时线程会改，`Renew()` 只读遍历。
        std::atomic<WaiterNode *> next{nullptr};
        std::atomic<WaiterNode *> prev{nullptr};
        /// 等待字地址（= `&Lease::m_state`）；唤醒按这个地址单播。
        std::atomic<Word *> word{nullptr};
        /// 本次 park 的唤醒时刻（`Clock::rep`）：`Renew()` 用它判断
        /// 「等待者会不会睡过新的截止点」，不会就完全不发系统调用。
        std::atomic<Clock::rep> wake_at{0};
    };

    /// 状态字低 2 位：`armed` / `stopped` / `expired`。
    static constexpr std::uint32_t kStateMask = 0x3u;
    static constexpr std::uint32_t kArmed = 0u;
    static constexpr std::uint32_t kStopped = 1u;
    static constexpr std::uint32_t kExpired = 2u;
    /// 状态字高位：续约序号（每次 `Renew()` 自增）。30 位、手动回绕，
    /// 保证进位永远不会踩到低位的状态位。
    static constexpr std::uint32_t kSeqShift = 2u;
    static constexpr std::uint32_t kSeqMask = 0x3FFFFFFFu;

    /** @brief 计时线程主体：等到截止时间或被续约/停止唤醒。 */
    void Run();

    /** @brief 把等待节点挂到链表头（只由计时线程调用）。 */
    void PushWaiter(WaiterNode &node) noexcept;

    /** @brief 把等待节点从链表摘下（只由计时线程调用）。 */
    void PopWaiter(WaiterNode &node) noexcept;

    std::chrono::milliseconds m_timeout;
    std::function<void()> m_on_expire;

    /// 状态 + 续约序号：`(seq << 2) | state`。
    ///
    /// 三项职责合一：
    /// - `Renew()` 用 CAS 自增 seq（保留状态位）：CAS 成功就是续约的
    ///   线性化点，与「计时线程判到期」的 CAS 在同一字上竞争，因此
    ///   「判到期之后又被续约」的窗口不存在；
    /// - 计时线程判到期时用 CAS `armed -> expired`，seq 不匹配（中间
    ///   有续约）就重读；
    /// - 它同时是内核等待字：值变化让 futex / `WaitOnAddress` 的
    ///   「比较值」兜底生效，唤醒早于入睡不会丢。
    std::atomic<std::uint32_t> m_state{kArmed};

    /// 当前截止点（`Clock::duration::rep`，纳秒）：`Renew()` 写、计时线程读。
    std::atomic<Clock::rep> m_deadline{0};

    /// 等待者链表头：为 nullptr 时 `Renew()` 只做原子 load 后返回，
    /// **零系统调用**——这是热路径的第一道闸门。
    std::atomic<WaiterNode *> m_waiter_head{nullptr};

    /// 计时线程的等待节点（单线程复用，零分配）。
    WaiterNode m_waiter{};

    /// 只保护 `m_thread` 的交接（`Stop()` / 析构）；续约热路径不碰它。
    std::mutex m_lifecycle_mutex;

    std::thread m_thread;
};

/**
 * @brief 周期心跳：按 `interval` 调用 `send()`，失败时回调一次 `on_dead`。
 *
 * ## 语义
 * - 启动后**先等一个 interval** 再发第一次（与 Go `time.Ticker` 一致），
 *   避免「刚建立连接就立刻多打一包」；
 * - `send()` 返回 `true` 视为存活；返回 `false`（或抛异常）视为死亡：
 *   触发一次 `on_dead` 并自行停止；
 * - 传入的 `Context` 取消时**静默停止**，不触发 `on_dead`——这是调用方
 *   主动关停，不是对端死亡；
 * - `Stop()` 幂等，返回后不再调用 `send()`/`on_dead`（正在执行的那一次
 *   `send()` 会执行完，但结果不再触发回调）；
 * - `interval <= 0` 会被夹到 100ms（正数保持原值），防止漏传参数时高频唤醒；
 *   系统调度抖动会让实际间隔略长。
 *
 * ## 与 Lease 的关系
 * 两者互补但不耦合：常见写法是 `send()` 成功时 `lease.Renew()`，
 * `lease` 到期才判半开；`Heartbeat` 自己只负责「发包 + 单次失败判定」。
 * 心跳包发出成功不代表对端活着——所以判定存活应以**收到对端数据后
 * Renew 租约**为准，不要直接把「send 成功」当成存活。
 *
 * ## 生命周期
 * - `ctx` 必须比 `Heartbeat` 活得久（`Start` 只保存裸指针）；
 * - 若 `ctx` 在 `Start` 之前就已经取消，则不启动、不触发 `on_dead`；
 * - 心跳死亡（`on_dead`）后如需重启，先 `Stop()` 再 `Start()`。
 */
class Heartbeat final {
public:
    /** @brief 创建心跳；`interval <= 0` 会被夹到 100ms（正数保持原值）。 */
    explicit Heartbeat(std::chrono::milliseconds interval);

    /** @brief 停止并等待后台线程退出。 */
    ~Heartbeat();

    Heartbeat(const Heartbeat &) = delete;
    Heartbeat &operator=(const Heartbeat &) = delete;
    Heartbeat(Heartbeat &&) = delete;
    Heartbeat &operator=(Heartbeat &&) = delete;

    /**
     * @brief 启动心跳线程。
     * @param ctx 取消源；可为空（表示只由 `Stop()` 结束）。必须比本对象活得久。
     * @param send 每 interval 调用一次；返回 `false` 表示对端已死。
     * @param on_dead 判定死亡时调用一次；可为空。
     * @note 已在运行时调用是空操作；`ctx` 已取消时也不会启动。
     */
    void Start(::go2cpp::Context *ctx, std::function<bool()> send,
               std::function<void()> on_dead);

    /** @brief 停止心跳，幂等。 */
    void Stop();

private:
    /// 后台线程与 Start/Stop 共享的状态；用 shared_ptr 让取消回调只持弱引用，
    /// 这样即使 Context 的回调晚于对象销毁执行也不会碰已释放内存。
    struct State;

    /// 心跳线程主体：按 interval 周期调用 send()，失败/停止/取消时退出。
    static void Run(const std::shared_ptr<State> &state, ::go2cpp::Context *ctx);

    /// 等后台线程退出；若调用发生在后台线程上则 detach（不能自 join）。
    static void JoinWorker(std::thread &worker);

    std::chrono::milliseconds m_interval;

    /// 保护下面四个成员；与 State::mutex 分开，避免 Stop 持锁时和发送路径互等。
    std::mutex m_mutex;
    std::shared_ptr<State> m_state;
    std::thread m_worker;
    ::go2cpp::Context *m_ctx{nullptr};
    std::uint64_t m_cancel_id{0};
};

} // namespace go2cpp::relay
