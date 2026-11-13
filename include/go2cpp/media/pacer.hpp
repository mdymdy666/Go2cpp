#pragma once

/**
 * @file pacer.hpp
 * @brief 发送侧 pacing 预算：把「目标码率」变成「每 5ms 允许多少字节」，
 *        并按优先级把 RTP 包排队发出。
 *
 * ## 为什么需要这一层
 * 本项目的可靠通道有一个字节 token bucket（`bento::Pacer`），但它是
 * 「令牌不足就失败」的语义：调用方拿不到「下一包什么时候能发」，也没有
 * 优先级队列，因此无法承担实时媒体的自时钟发送。WebRTC 的
 * `PacingController` 用 `IntervalBudget`（`interval_budget.cc`）解决同一问题：
 * ```
 *   budget += rate × dt            // 时间换预算，允许为负（欠债）
 *   发一个包 → budget -= size
 *   budget < 0 → NextSendTime = now + (-budget) / rate
 * ```
 * 本模块给出该模型的最小实现，并加上任务要求的「5ms 预算」：
 * **预算窗口默认 5ms**，即任何时刻最多攒下 5ms 的发送额度（外加一个包的
 * 欠债），避免长时间空闲后一次性爆发。
 *
 * ## 与 GCC 的关系
 * `Pacer::SetTargetBitrate(GccCongestionController::TargetBitrate())` 即完成
 * 「GCC 输出 → 发送节奏」的接线；pacer 本身不做拥塞判断，也不读反馈。
 *
 * ## 线程模型
 * 非线程安全：一个发送方向一个实例，由发送循环串行调用。
 * 所有时间由调用方传入（微秒单调时钟），模块不读系统时钟。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace go2cpp::media {

/// @brief 音频包优先级（最高，保证实时性）。
inline constexpr std::uint8_t kPacerAudioPriority = 0;
/// @brief 视频包优先级。
inline constexpr std::uint8_t kPacerVideoPriority = 1;
/// @brief padding / 探测包优先级（最低，可被丢弃）。
inline constexpr std::uint8_t kPacerPaddingPriority = 2;

/// @brief padding 包 id 的高位标记。
/// @details `EnqueuePadding` 生成的 id 一律置该位，与应用层真实包 id（通常从 0
///          递增的小整数）**天然不相交**，因此调用方按 id 建立重传/帧历史时
///          不会把 padding 当成「可重传的应用层包」；`PacerPacket::is_padding`
///          是语义主标记，本常量只提供一道几何隔离。
inline constexpr std::uint64_t kPacerPaddingIdFlag = 1ULL << 63;

/// @brief Pacer 配置。
struct PacerConfig {
    /// @brief 预算窗口（毫秒）。任务要求 5ms：预算最多攒 5ms 的发送额度。
    double budget_window_ms = 5.0;
    /// @brief 最小突发字节数（至少允许一个 MTU，低码率下避免永远发不出包）。
    std::uint64_t min_burst_bytes = 1200;
    /// @brief 队列字节上限；超出时 `Enqueue` 拒绝（返回 false，调用方丢包）。
    std::uint64_t max_queue_bytes = 1U << 20;
    /// @brief 队列包数上限。
    std::size_t max_queue_packets = 2048;
    /// @brief 初始目标码率（字节/秒）。
    std::uint64_t initial_bitrate_bytes_per_sec = 200 * 1024;
    /// @brief 是否允许「单包欠债」：预算为负时仍可把队头包发出（更接近
    ///        WebRTC 的行为；关闭后严格执行「预算不足就等」）。
    bool allow_packet_debt = true;
    /// @brief 单轮探测允许的包数上限（防御性；0 归一化为 1）。
    std::size_t max_probe_packets = 256;
    /// @brief padding 包的最大线上字节数（通常一个 MTU）；0 归一化为 1200。
    std::uint32_t max_padding_bytes = 1200;
};

/// @brief 一个待发送包。
struct PacerPacket {
    /// @brief 调用方标识（RTP 序号 / 帧序号）。
    std::uint64_t id = 0;
    /// @brief 线上字节数（含 RTP/SRTP 开销）。
    std::uint32_t size_bytes = 0;
    /// @brief 入队时刻（微秒）；`Enqueue` 会用调用方传入的 now 覆盖。
    std::int64_t enqueue_time_us = 0;
    /// @brief 最早发送时刻（微秒）；用于自时钟/重传调度，0 表示立即。
    std::int64_t not_before_us = 0;
    /// @brief 优先级：0 音频、1 视频、2 padding；越界值被钳制。
    std::uint8_t priority = kPacerVideoPriority;
    /// @brief 是否为 padding 包（由 `EnqueuePadding` 生成）。
    /// @details true 时：`id` 带 `kPacerPaddingIdFlag` 位、优先级恒为
    ///          `kPacerPaddingPriority`；调用方**不得**把它写入应用层重传/NACK
    ///          历史（padding 不可重传，丢了下一个反馈周期再生成）。
    bool is_padding = false;
};

/// @brief Pacer 的可观测统计。
struct PacerStats {
    std::uint64_t enqueued_packets = 0;  ///< 入队成功数。
    std::uint64_t enqueued_bytes = 0;    ///< 入队字节数。
    std::uint64_t sent_packets = 0;      ///< 已发出包数。
    std::uint64_t sent_bytes = 0;        ///< 已发出字节数。
    std::uint64_t rejected_packets = 0;  ///< 队列满被拒绝的包数。
    std::uint64_t budget_blocks = 0;     ///< 因预算不足暂停的次数。
    std::uint64_t debt_packets = 0;      ///< 靠欠债发出的包数。
    std::int64_t last_send_time_us = -1;  ///< 最近一次发送时刻；-1 表示还没发过。
    std::int64_t max_queue_delay_us = 0;  ///< 观测到的最大排队时延。
    std::uint64_t probe_rounds = 0;          ///< `StartProbe` 启动的探测轮数。
    std::uint64_t probe_packets_sent = 0;    ///< 探测模式下无视预算发出的包数。
    std::uint64_t padding_enqueued_packets = 0;  ///< 入队成功的 padding 包数。
    std::uint64_t padding_enqueued_bytes = 0;    ///< 入队成功的 padding 字节数。
    std::uint64_t padding_sent_packets = 0;      ///< 已发出的 padding 包数。
    std::uint64_t padding_sent_bytes = 0;        ///< 已发出的 padding 字节数。
    std::uint64_t padding_rejected_packets = 0;  ///< size=0 或队列满被拒绝的 padding 数。
    std::uint64_t padding_clamped_packets = 0;   ///< 超过 MTU 上限被钳制的 padding 数。
};

/**
 * @brief 时间/字节双预算（WebRTC `IntervalBudget` 的最小实现）。
 *
 * @details 语义：
 * - `Increase(dt)`：`bytes += rate × dt`（不足 1 字节的余数保留到下次），
 *   并封顶到 `capacity = max(rate × window, min_burst)`；
 * - `Use(size)`：`bytes -= size`，**允许为负**（表示已透支，需要时间偿还）；
 * - `budget_ratio()`：剩余预算 / 容量（probe/padding 决策可用）。
 *
 * 不读时钟、不分配，任意整数时间差都可喂。
 */
class IntervalBudget final {
   public:
    /**
     * @param rate_bytes_per_sec [in] 目标码率（字节/秒）；0 合法（停止发放）。
     * @param window_ms [in] 预算窗口（毫秒）；≤0 归一化为 5ms。
     */
    explicit IntervalBudget(std::uint64_t rate_bytes_per_sec = 0, double window_ms = 5.0);

    /// @brief 调整码率；容量随之重算，已有预算被钳制到新容量内。
    void SetRate(std::uint64_t rate_bytes_per_sec) noexcept;
    /// @brief 调整窗口；容量重算并钳制。
    void SetWindowMs(double window_ms) noexcept;
    /// @brief 设置容量下限（低码率下至少允许一个 MTU 的突发）。
    void SetMinimumCapacity(std::int64_t min_bytes) noexcept;

    /**
     * @brief 按经过时间补充预算。
     *
     * @param dt_us [in] 距上次调用的微秒数；≤0 不补充（返回 0）。
     *
     * @return 实际增加的字节数（封顶后可能小于 `rate × dt`）。
     */
    std::int64_t Increase(std::int64_t dt_us) noexcept;

    /// @brief 消耗预算（可为负，表示欠债）。
    void Use(std::size_t bytes) noexcept;

    /// @brief 重置预算到指定值（默认 0；`Pacer` 首包会用满容量）。
    void Reset(std::int64_t initial_bytes = 0) noexcept;

    /// @brief 剩余预算（字节，可为负）。
    std::int64_t bytes_remaining() const noexcept {
        return m_bytes;
    }
    /// @brief 预算容量（字节）。
    std::int64_t capacity_bytes() const noexcept {
        return m_capacity;
    }
    /// @brief 预算比例（剩余/容量）；容量为 0 时返回 0。
    double budget_ratio() const noexcept;
    /// @brief 当前码率（字节/秒）。
    std::uint64_t rate() const noexcept {
        return m_rate;
    }
    /// @brief 当前窗口（毫秒）。
    double window_ms() const noexcept {
        return m_window_ms;
    }

   private:
    void RecomputeCapacity() noexcept;

    std::uint64_t m_rate = 0;
    double m_window_ms = 5.0;
    std::int64_t m_bytes = 0;
    std::int64_t m_capacity = 0;
    std::int64_t m_min_capacity = 0;
    /// 不足 1 字节的时间积分余数，避免低码率下每次 `Increase` 都被截断成 0。
    double m_fractional_bytes = 0.0;
};

/**
 * @brief 按预算发放的优先队列发送器。
 *
 * @details 使用顺序：
 * ```
 *   pacer.SetTargetBitrate(gcc.TargetBitrate());   // 接线
 *   pacer.Enqueue(packet, now_us);
 *   std::vector<PacerPacket> ready;
 *   pacer.Process(now_us, &ready);                 // 发多少算多少
 *   next = pacer.NextSendTimeUs();                 // 空队列 = INT64_MAX
 * ```
 * 队列按优先级分三档（音频/视频/padding），同档 FIFO；`not_before_us` 未到
 * 的队头会挡住本档（保持顺序）。
 */
class Pacer final {
   public:
    explicit Pacer(const PacerConfig& config = PacerConfig());

    /// @brief 设置目标码率（字节/秒）；等价于 GCC 输出的接线点。
    void SetTargetBitrate(std::uint64_t bytes_per_sec);
    /// @brief 当前目标码率（字节/秒）；探测期间返回探测码率。
    std::uint64_t target_bitrate() const noexcept {
        return m_budget.rate();
    }
    /// @brief 正常模式码率（字节/秒）：探测结束后恢复到这个值。
    std::uint64_t normal_bitrate() const noexcept {
        return m_normal_rate_bytes_per_sec;
    }

    /**
     * @brief 启动一轮带宽探测（RFC 8888 probing）：接下来 `num_packets` 个包
     *        无视预算连发，探测结束后回到正常码率与预算。
     *
     * @param num_packets [in] 本轮允许无视预算发送的包数；0 表示不启动
     *        （调用方**不要**把 0 当成「结束探测」），超过
     *        `PacerConfig::max_probe_packets` 时被钳制。
     * @param target_bitrate_bytes_per_sec [in] 探测期间使用的目标码率（字节/秒）；
     *        0 表示沿用当前码率。探测结束后恢复启动前的正常码率，探测期间
     *        透支的预算按正常码率偿还。
     *
     * ## 定位
     * 「突发探测」的唯一入口：探测包用来在空口上制造一段高于当前估计速率的
     * 发送密度，让接收端 TWCC 反馈测出可用带宽（WebRTC
     * `Pacer::CreateProbeCluster` 的发送侧简化版：只做额度计数，不做 P1/P2
     * 速率分段）。写错会导致：探测包被预算挡住（测不出带宽），或探测结束后
     * 长期超额发送（欠债累积成码率失控）。
     *
     * ## 步骤
     * step1. `num_packets==0` 直接返回；钳制到配置上限；
     * step2. 非探测态进入时保存当前预算码率为「正常码率」，并累计探测轮数；
     * step3. 预算码率切到探测码率，设置剩余探测额度（重复调用覆盖剩余数）。
     *
     * ## 并发/失败语义
     * - 非线程安全；探测期间 `SetTargetBitrate` 只更新正常码率，不改变探测码率；
     * - 不变量：`IsProbing()` 为真时 `Process` 每发一包消耗一个额度，额度用尽的
     *   那一包发完后立即恢复正常码率。
     */
    void StartProbe(std::size_t num_packets, std::uint64_t target_bitrate_bytes_per_sec);

    /// @brief 立即结束探测并恢复正常码率（清空剩余额度）。
    void CancelProbe() noexcept;

    /// @brief 是否处于探测模式（还有剩余探测额度）。
    bool IsProbing() const noexcept {
        return m_probe_packets_remaining > 0;
    }
    /// @brief 剩余探测额度（包数）。
    std::size_t probe_packets_remaining() const noexcept {
        return m_probe_packets_remaining;
    }
    /// @brief 探测码率（字节/秒）；未探测时等于 `normal_bitrate()`。
    std::uint64_t probe_target_bitrate() const noexcept {
        return m_probe_target_rate;
    }

    /**
     * @brief 入队一个包。
     *
     * @param packet [in] 包描述；`enqueue_time_us/not_before_us` 会被 now 修正，
     *        `priority` 越界时钳制到 0–2。不可为 nullptr（值传递）。
     * @param now_us [in] 当前时刻（微秒，单调不减）。
     *
     * @return
     * - true：已入队；
     * - false：队列达到字节/包数上限（计入 `rejected_packets`）。调用方**必须**
     *   丢弃该包或自行降级（不要无限重试造成阻塞）。
     *
     * ## 并发/失败语义
     * - 非线程安全；
     * - 失败不改变队列状态；
     * - 不变量：成功后 `queue_size()` 加 1，`queued_bytes()` 增加 `size_bytes`。
     */
    bool Enqueue(PacerPacket packet, std::int64_t now_us);

    /**
     * @brief 生成一个可丢弃的 padding 包（用于维持 TWCC 采样密度）。
     *
     * @param size_bytes [in] padding 包线上字节数；0 非法（返回 false），超过
     *        `PacerConfig::max_padding_bytes` 时钳制到上限。
     * @param now_us [in] 当前时刻（微秒），写入 `enqueue_time_us`。
     *
     * @return
     * - true：已入队；包带 `is_padding=true`、`priority=kPacerPaddingPriority`，
     *   `id` 置 `kPacerPaddingIdFlag` 位；
     * - false：`size_bytes==0`，或队列达到字节/包数上限（计入
     *   `padding_rejected_packets`；队列满时同时计入 `rejected_packets`）。
     *   调用方**不要**重试同一次 padding：padding 是可丢弃流量，丢了下个反馈
     *   周期再生成。
     *
     * ## 定位
     * 保持 TWCC 采样密度的唯一 padding 入口。padding 会被接收端反馈，但不参与
     * 应用层重传（id 空间隔离）；反馈到达发送端后由
     * `GccCongestionController` 按 padding 序号排除，不污染延迟/丢包估计。
     *
     * ## 步骤
     * step1. 校验 size：0 拒绝，超过 MTU 上限钳制；
     * step2. 用独立 id 空间构造 `is_padding=true` 的包；
     * step3. 走与真实包相同的容量检查入队，更新 padding 统计。
     *
     * ## 并发/失败语义
     * - 非线程安全；失败不改变队列；
     * - padding 与真实包共用字节/包数上限（防止 padding 撑爆队列）；
     * - 不变量：成功入队后 `queue_size()` 加 1，且该包 `is_padding` 恒为 true。
     */
    bool EnqueuePadding(std::uint32_t size_bytes, std::int64_t now_us);

    /**
     * @brief 把 `dt_us` 折算成预算并计入内部预算。
     *
     * @param dt_us [in] 时间差（微秒）；≤0 返回 0。
     *
     * @return 实际新增的字节预算（受 5ms 窗口容量封顶）。
     *
     * ## 定位
     * 「5ms 预算」的唯一实现点：调用方可以按任意 dt 调用，但预算永远不会
     * 超过 `max(rate × 5ms, min_burst)`，因此不会因为一次长 sleep 而爆量。
     */
    std::int64_t BudgetFor(std::int64_t dt_us);

    /**
     * @brief 按预算尽量发包。
     *
     * @param now_us [in] 当前时刻（微秒）；内部会先按 `now - 上次` 补预算。
     * @param out [out,not-null] 追加本次可发的包（按优先级/FIFO 顺序）；
     *        调用方保留其内容，函数只追加不覆盖。
     *
     * @return 本次发出的包数（可能为 0：队列空或预算不足）。
     *
     * ## 定位
     * 发送循环的唯一节拍点。返回值给调用方决定「是否继续等」：
     * 返回 0 且队列非空 → 用 `NextSendTimeUs()` 算出下一包时刻。
     *
     * ## 步骤
     * step1. 首次调用建立时间基准并给满一个窗口的初始预算；
     * step2. `BudgetFor(now - last)` 补预算；
     * step3. 取最高优先级队头；`not_before_us` 未到则停；
     * step4. 预算为负则停（计 `budget_blocks`）；否则扣预算、写出；
     * step5. 允许欠债时，扣完为负也把当前包写完，下一轮循环自然停下。
     *
     * ## 并发/失败语义
     * - 非线程安全；不分配（`out` 的扩容除外）；
     * - 时间回退按 0 处理，不会产生负预算；
     * - 不变量：`out` 中包的 `size_bytes` 之和不超过「窗内容量 + 一个包」。
     */
    std::size_t Process(std::int64_t now_us, std::vector<PacerPacket>* out);

    /**
     * @brief 下一包最早可发时刻。
     *
     * @return
     * - `INT64_MAX`：队列为空——调用方**必须**阻塞等新包，不要空转轮询；
     * - 未来时刻：预算为负（欠债）或队头 `not_before_us` 未到，调用方 sleep
     *   到该时刻再调 `Process`；
     * - `now_us`：立即可发。
     */
    std::int64_t NextSendTimeUs() const noexcept;

    /// @brief 队列是否为空。
    bool empty() const noexcept {
        return m_queued_packets == 0;
    }
    /// @brief 队列包数。
    std::size_t queue_size() const noexcept {
        return m_queued_packets;
    }
    /// @brief 队列字节数。
    std::int64_t queued_bytes() const noexcept {
        return m_queued_bytes;
    }
    /// @brief 统计快照。
    const PacerStats& stats() const noexcept {
        return m_stats;
    }
    /// @brief 预算只读视图（测试/日志用）。
    const IntervalBudget& budget() const noexcept {
        return m_budget;
    }
    /// @brief 清空队列、统计与时间基准（保留码率配置）。
    void Reset();

   private:
    /// @brief 真实包/padding 共用的入队路径（容量检查 + 统计）。
    bool EnqueueInternal(PacerPacket packet, std::int64_t now_us, bool padding);
    /// @brief 探测额度用尽/取消后恢复启动前的正常码率。
    void FinishProbe() noexcept;
    /// @brief 取最高优先级的队头（调用方保证非空）。
    PacerPacket* HeadPacket() noexcept;
    const PacerPacket* HeadPacket() const noexcept;
    /// @brief 弹出最高优先级的队头（调用方保证非空）。
    void PopHead();

    PacerConfig m_config;
    IntervalBudget m_budget;
    std::deque<PacerPacket> m_queues[3];
    std::size_t m_queued_packets = 0;
    std::int64_t m_queued_bytes = 0;
    bool m_has_time_base = false;
    std::int64_t m_last_update_us = 0;
    std::int64_t m_now_us = 0;
    PacerStats m_stats;
    /// 正常模式码率：探测结束后恢复到该值。
    std::uint64_t m_normal_rate_bytes_per_sec = 0;
    /// 探测模式码率（字节/秒）。
    std::uint64_t m_probe_target_rate = 0;
    /// 剩余探测额度（包数）；0 表示未探测。
    std::size_t m_probe_packets_remaining = 0;
    /// padding 的独立 id 计数器（从 0 递增，id 高位另置标记）。
    std::uint64_t m_next_padding_id = 0;
};

}  // namespace go2cpp::media
