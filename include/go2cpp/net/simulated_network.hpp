#pragma once

/**
 * @file simulated_network.hpp
 * @brief 用户态网络模拟器：丢包 / 单向延迟 / 抖动 / 乱序 / 带宽限速。
 *
 * ## 这个组件为什么存在
 * 公网 P0 验收需要可复现的弱网：丢包、单向延迟、抖动、乱序、带宽上限。
 * Linux 上的标准做法是 `tc qdisc add dev eth0 root netem loss 10% delay 50ms`，
 * 但 `tc` 需要 `CAP_NET_ADMIN`（root）。本项目验收环境实测：
 * `id -u == 1000`、`CapEff == 0`、`sudo` 需要交互密码 —— 也就是说
 * `tc netem` **在本机永远不可用**，`tests/bento` 的 `bento_netem` 因此长期
 * SKIP。没有弱网注入，重传、FEC、带宽估计、P2P 打洞的「公网可用性」
 * 只能靠人肉观察，无法进 ctest 做回归门禁。
 *
 * 本组件把链路损伤搬到用户态：header-only、C++17、零外部依赖（只用
 * libc + pthread + `<random>`），只要进程能创建 UDP socket 就能跑。
 * 同一颗种子逐包可复现，因此可以直接当自动化测试的「假公网」。
 *
 * ## 怎么给 P2PChannel 用
 * `P2PConfig::transport` 是 `std::shared_ptr<DatagramTransport>`，把本类
 * （装饰真实 `UdpTransport`）塞进去即可，P2PChannel 的候选收集、
 * 连通性检查、数据面都会经过这里：
 *
 * @code{.cpp}
 *   go2cpp::p2p::UdpTransportConfig udp_cfg;
 *   auto udp = std::make_shared<go2cpp::p2p::UdpTransport>(udp_cfg);
 *   udp->Start();
 *
 *   go2cpp::net::SimulatedNetworkConfig sim;
 *   sim.loss_rate = 0.10;                    // 10% 丢包
 *   sim.one_way_delay_ms = 30.0;             // 单向 30ms（RTT ≈ 60ms）
 *   sim.jitter_ms = 5.0;                     // 均匀抖动 ±5ms
 *   sim.reorder_rate = 0.01;                 // 额外 1% 乱序
 *   sim.bandwidth_bytes_per_sec = 1U << 20U; // 1 MiB/s
 *   sim.seed = 42;                           // 固定种子 → 可复现
 *   auto net = std::make_shared<go2cpp::net::SimulatedNetwork>(udp, sim);
 *
 *   go2cpp::p2p::P2PConfig p2p_cfg;
 *   p2p_cfg.transport = net;                 // 注入点：P2PChannel 内部不再建 socket
 *   go2cpp::p2p::P2PChannel channel(p2p_cfg);
 * @endcode
 *
 * 装饰模式（构造时传 `inner`）下：`SendTo` 只把包放进「按投递时间排序的
 * 优先队列」并立即返回，到期的包在下一次 `RecvFrom` 调用里转交 `inner`
 * 真正发出；`RecvFrom` 随后透传 `inner` 的接收结果。因此调用方必须持续
 * 调用 `RecvFrom`（`P2PChannel::Recv()` 正是这种循环），这也是本组件
 * **不另起后台线程**的原因：模拟器不拥有线程，测试里没有隐藏的调度抖动。
 *
 * ## 不传 inner 的单实例回环模式
 * 不传 `inner` 时，到期的包直接进入本实例的接收队列，`RecvFrom` 把它们
 * 交给调用方，`source` 填 `local_endpoint`。这是给单元测试/基准用的
 * 「发包 → 观察」闭环：丢包率、p50 延迟、限速耗时、确定性都能只靠一个
 * 实例断言，不需要真实 socket，也不需要双端握手。它**不模拟双端**，
 * 真实两端请用上面的装饰模式。
 *
 * ## 语义与约束
 * - `SendTo` **永不阻塞**：限速、排队、丢弃全部只在内存里记账，延迟只
 *   体现在 `deliver_at` 时间戳上，绝不用 `sleep` 制造延迟。队列满时按
 *   `queue_full_policy` 丢弃并计数，`SendTo` 仍返回 true（模拟「网络自己
 *   丢包」，上层拿不到背压）。
 * - `RecvFrom` 只在没有到期包时按 `timeout` 做有界等待（与真实 socket 的
 *   阻塞语义一致）；`timeout == 0` 是纯轮询，立即返回 0；`timeout < 0`
 *   一直等到有包。
 * - **确定性**：随机数一律来自 `std::mt19937` + 显式 `seed`；每个包固定
 *   按「丢包 → 抖动 → 乱序」顺序消耗三个 32 位随机数（与配置是否为 0
 *   无关），因此同种子 + 同调用序列下每个包的 `dropped / reordered /
 *   scheduled_delay_ns` 逐包一致。真实 `steady_clock` 时间戳不参与随机
 *   决策，机器负载不会改变随机结果。
 * - **线程模型**：`SendTo` 与 `RecvFrom` 可以从不同线程并发调用（互斥量
 *   保护队列）；`RecvFrom` 语义上是唯一读端，不要两个线程同时调。
 *
 * @author go2cpp contributors
 * @date 2026-11-08
 * @copyright MIT License
 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <random>
#include <utility>
#include <vector>

#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/transport.hpp"

namespace go2cpp::net {

/**
 * @brief 队列满时的丢弃策略。
 */
enum class QueueFullPolicy : std::uint8_t {
    /// 丢新到的包（默认）：延迟敏感场景下保住已在途的包。
    kDropNewest = 0,
    /// 丢队列里序号最小（最旧）的包：吞吐敏感场景下保住最新鲜的数据。
    kDropOldest = 1,
};

/**
 * @brief 模拟链路配置。
 *
 * @details 除 `seed` 外都可以为 0（0 表示关闭该项）。构造函数会把越界值
 *          修正到合法区间（`loss_rate`/`reorder_rate` 夹到 [0,1]，负数
 *          延迟/抖动归零），修正后的结果由 `config()` 读回。
 */
struct SimulatedNetworkConfig {
    /// 丢包概率，[0, 1]；默认 0。
    double loss_rate = 0.0;
    /// 单向延迟均值（毫秒），>= 0；默认 0。RTT ≈ 2 × 该值。
    double one_way_delay_ms = 0.0;
    /// 均匀抖动幅度（毫秒），>= 0：实际延迟落在 [均值-抖动, 均值+抖动]。
    double jitter_ms = 0.0;
    /// 额外乱序概率，[0, 1]；命中时给该包加 `reorder_extra_delay_ms`。
    double reorder_rate = 0.0;
    /// 乱序惩罚（毫秒）。0 表示自动取 `one_way_delay_ms + 2*jitter_ms + 5ms`，
    /// 保证命中乱序的包一定晚于后续正常包到达。
    double reorder_extra_delay_ms = 0.0;
    /// 令牌桶/整形队列速率（字节/秒）；0 表示不限速。
    std::uint64_t bandwidth_bytes_per_sec = 0;
    /// `std::mt19937` 种子。同种子 + 同调用序列 = 逐包一致。
    std::uint32_t seed = 20261108U;
    /// 队列满时的丢弃策略。
    QueueFullPolicy queue_full_policy = QueueFullPolicy::kDropNewest;
    /// 在途包数量上限（含已到期但尚未交付的包），>= 1。
    std::size_t max_queued_packets = 4096;
    /// 在途字节上限（含已到期但尚未交付的字节），>= 1。
    std::size_t max_queued_bytes = 8U * 1024U * 1024U;
    /**
     * @brief 回环模式下的本端端点（`LocalEndpoint()` 的返回值）。
     * @details 装饰模式下该字段被忽略，`LocalEndpoint()` 透传 `inner`。
     *          回环模式没有真实内核端口，默认 `127.0.0.1:0` 只用于表达
     *          「本端」，不要拿去做真实路由。
     */
    go2cpp::p2p::Endpoint local_endpoint = go2cpp::p2p::Endpoint::Loopback(0);
    /// 是否记录逐包决策轨迹（确定性验证/事后诊断用）；长压测可关闭。
    bool trace_enabled = true;
    /// 轨迹最多保留多少条（超出后停止记录，避免无界内存）；>= 1。
    std::size_t max_trace_packets = 100000;
};

/**
 * @brief 一个包的决策轨迹（`SendTo` 时刻确定、可复现）。
 */
struct SimulatedPacketTrace {
    /// 发送序号，从 0 开始单调递增。
    std::uint64_t sequence = 0;
    /// 负载字节数（超过 2^32-1 时截断显示）。
    std::uint32_t payload_bytes = 0;
    /// 是否被本模拟器丢弃（含随机丢包、队列满、底层 transport 拒绝）。
    bool dropped = false;
    /// 丢弃原因是否为队列满。
    bool dropped_queue_full = false;
    /// 丢弃原因是否为底层 transport 拒绝（仅装饰模式）。
    bool dropped_transport = false;
    /// 是否命中额外乱序。
    bool reordered = false;
    /// 计划单向延迟（纳秒）：抖动 + 乱序惩罚，不含真实时钟，纯由随机数决定。
    std::int64_t scheduled_delay_ns = 0;
    /// 交付时的实测延迟（纳秒）；-1 表示尚未交付。
    std::int64_t delivered_delay_ns = -1;
};

/**
 * @brief 统计快照。
 */
struct SimulatedNetworkStats {
    /// 进入 `SendTo` 的包数（含被丢弃的）。
    std::uint64_t sent = 0;
    /// 成功交付的包数（回环模式=交给上层；装饰模式=成功交给 `inner`）。
    std::uint64_t delivered = 0;
    /// 丢弃总数 = dropped_loss + dropped_queue_full + dropped_transport。
    std::uint64_t dropped = 0;
    /// 其中：随机丢包。
    std::uint64_t dropped_loss = 0;
    /// 其中：队列满。
    std::uint64_t dropped_queue_full = 0;
    /// 其中：底层 transport 拒绝（仅装饰模式）。
    std::uint64_t dropped_transport = 0;
    /// 命中额外乱序的包数。
    std::uint64_t reordered = 0;
    /// 进入 `SendTo` 的字节数。
    std::uint64_t bytes_sent = 0;
    /// 成功交付的字节数。
    std::uint64_t bytes_delivered = 0;
    /// 丢弃的字节数。
    std::uint64_t bytes_dropped = 0;
    /// 实测延迟样本数。
    std::uint64_t latency_samples = 0;
    /// 实测延迟 p50（纳秒）。
    std::int64_t latency_p50_ns = 0;
    /// 实测延迟 p99（纳秒）。
    std::int64_t latency_p99_ns = 0;
    /// 当前在途包数（堆 + 待交付）。
    std::size_t pending_packets = 0;
    /// 当前在途字节数（堆 + 待交付）。
    std::size_t pending_bytes = 0;
};

/**
 * @brief 用户态网络模拟器（装饰器 + 单实例回环两种模式）。
 *
 * @details 实现 `go2cpp::p2p::DatagramTransport`，可注入 `P2PConfig::transport`。
 *          核心是一个按 `(deliver_at, sequence)` 排序的最小堆：
 *          `SendTo` 计算投递时间入堆后立即返回；`RecvFrom` 只把
 *          `deliver_at <= now` 的包交给上层。延迟从不靠 `sleep` 实现，
 *          因此单线程调用方也能精确复现「50ms 后批量到期」这类时序。
 */
class SimulatedNetwork final : public go2cpp::p2p::DatagramTransport {
public:
    /**
     * @brief 构造单实例回环模式（不装饰任何真实 transport）。
     * @param config [in] 链路配置；越界值会被修正，修正结果见 `config()`。
     */
    explicit SimulatedNetwork(SimulatedNetworkConfig config = {});

    /**
     * @brief 构造装饰模式：把生成的链路损伤套在真实 transport 外面。
     * @param inner [in] 底层传输，所有权由本对象共享持有（`shared_ptr`）；
     *        必须是已完成 `Start()` 的可用传输，不可为 nullptr。
     * @param config [in] 链路配置。
     * @note `inner` 为 nullptr 时退化为回环模式，不会崩溃。
     */
    SimulatedNetwork(std::shared_ptr<go2cpp::p2p::DatagramTransport> inner,
                     SimulatedNetworkConfig config = {});

    ~SimulatedNetwork() override = default;

    SimulatedNetwork(const SimulatedNetwork&) = delete;
    SimulatedNetwork& operator=(const SimulatedNetwork&) = delete;
    SimulatedNetwork(SimulatedNetwork&&) = delete;
    SimulatedNetwork& operator=(SimulatedNetwork&&) = delete;

    /**
     * @brief 发送一个数据报；链路损伤在这里注入，函数**不阻塞**。
     *
     * @param destination [in] 目标端点。装饰模式下就是 `inner->SendTo` 的
     *        目标；回环模式只记录在包里、不参与路由，可为无效端点。
     * @param data [in] 负载指针；`length > 0` 时不可为 nullptr。
     * @param length [in] 负载字节数；0 表示零长度数据报（允许）。
     *
     * @return
     * - `true`：包已被本模拟器「接受」——可能入队，也可能已被随机丢包/
     *   队列满丢弃（模拟网络丢弃，调用方不应重试，按真实 UDP 一样当作
     *   已送达链路）；
     * - `false`：参数非法（`length > 0` 但 `data == nullptr`）。
     *
     * ## 定位
     * 唯一的「链路注入点」：丢包、抖动、乱序、限速全部在这里决定。
     * 若这里返回 false 被上层忽略而无重试，数据会静默丢失；因此只有
     * 参数错误才返回 false，网络原因一律返回 true + 统计里记一笔。
     *
     * ## 步骤
     * step1. 固定顺序抽三个随机数（丢包 / 抖动 / 乱序），保证同种子一致；
     * step2. 丢包判定：命中则只记账并返回，不入队；
     * step3. 计算计划延迟与投递时刻（乱序包额外加惩罚）；
     * step4. 限速：算出该包的「发送时刻」，但不推进整形时钟（不阻塞）；
     * step5. 容量检查：队列超限时按策略丢弃（可能丢旧包）；
     * step6. 入最小堆，并推进限速时钟（被丢弃的包不占带宽）。
     *
     * ## 并发/失败语义
     * - 调用约束：可与 `RecvFrom` 并发（互斥量保护）；不要与析构并发。
     * - 原子性：入队/丢包/统计在一次加锁内完成。
     * - 失败语义：只有参数错误返回 false；内存分配失败抛
     *   `std::bad_alloc`，此时状态不变。
     * - 不变量：成功返回后 `sent` 至少 +1，且包要么在堆里、要么计入
     *   `dropped` 之一。
     */
    bool SendTo(const go2cpp::p2p::Endpoint& destination, const void* data,
                std::size_t length) override;

    /**
     * @brief 接收一个已到期数据报；没有到期包时按 `timeout` 有界等待。
     *
     * @param source [out] 非空时写入发送方端点（回环模式为 `local_endpoint`）；
     *        失败/超时时保持原值。
     * @param buffer [out] 接收缓冲区；`capacity > 0` 时不可为 nullptr。
     * @param capacity [in] 缓冲区容量；包比容量大时截断（与 UDP 一致）。
     * @param timeout [in] 最长等待毫秒数：`0` 非阻塞轮询，`> 0` 最多等这么久，
     *        `< 0` 一直等到有包。
     *
     * @return `> 0` 字节数；`0` 超时/无包；`< 0` 参数或底层错误。
     *
     * ## 定位
     * 唯一的「交付点」：到期包的排序、截断、延迟采样都在这里。
     * 语义错误（例如把未到期包交出去）会让所有弱网测试的时延断言失真。
     *
     * ## 步骤
     * step1. 把 `deliver_at <= now` 的包从堆搬到就绪队列；
     * step2. 就绪队列非空则交付队首并记录实测延迟；
     * step3. 否则按 `timeout` 与「最近到期时刻」计算唤醒点；
     * step4. 装饰模式下改走 `ReceiveDecorated`：先 flush 到期包给 `inner`，
     *        再把等待时间裁剪到最近到期时刻后透传 `inner->RecvFrom`。
     *
     * ## 并发/失败语义
     * - 调用约束：唯一读端，不要两个线程同时调用；可与 `SendTo` 并发。
     * - 原子性：出队与统计更新在一次加锁内完成。
     * - 失败语义：`buffer == nullptr && capacity > 0` 返回 -1，状态不变。
     * - 不变量：返回 `> 0` 时 `delivered` +1、延迟样本 +1。
     */
    int RecvFrom(go2cpp::p2p::Endpoint* source, void* buffer, std::size_t capacity,
                 std::chrono::milliseconds timeout) override;

    /// 装饰模式透传 `inner->LocalEndpoint()`；回环模式返回 `local_endpoint`。
    go2cpp::p2p::Endpoint LocalEndpoint() const override;

    /// 装饰模式透传 `inner->SetReceiveBufferSize()`；回环模式返回 false。
    bool SetReceiveBufferSize(std::size_t bytes) override;

    /// 修正后的配置（构造时 clamp 过）。
    const SimulatedNetworkConfig& config() const noexcept { return m_config; }

    /// 是否处于装饰模式。
    bool decorated() const noexcept { return static_cast<bool>(m_inner); }

    /**
     * @brief 统计快照（加锁拷贝；p50/p99 由延迟样本现算）。
     * @note 延迟样本很多时本次调用是 O(n)，不要在热路径反复调用。
     */
    SimulatedNetworkStats Stats() const;

    /**
     * @brief 任意分位数的实测延迟。
     * @param quantile [in] 分位数 [0,1]；越界会被夹紧。
     * @return 纳秒；没有样本时返回 0。
     */
    std::int64_t LatencyPercentile(double quantile) const;

    /// 逐包决策轨迹拷贝（按发送序号升序）。
    std::vector<SimulatedPacketTrace> Trace() const;

    /// 清空轨迹并允许从下一个包重新记录。
    void ClearTrace();

    /// 清空统计与延迟样本（不影响在途队列）。
    void ResetStats();

    /// 当前在途包数。
    std::size_t pending_packets() const;

private:
    using Clock = std::chrono::steady_clock;

    /// 在途包：按 `deliver_at` 排序，同刻按 `sequence` 保证 FIFO。
    struct PendingPacket {
        Clock::time_point deliver_at{};
        Clock::time_point enqueued_at{};
        std::uint64_t sequence = 0;
        go2cpp::p2p::Endpoint source;
        go2cpp::p2p::Endpoint destination;
        std::vector<std::uint8_t> payload;
    };

    /// 最小堆比较器：投递时间早的优先；同刻序号小的优先。
    struct LaterFirst {
        bool operator()(const PendingPacket& lhs, const PendingPacket& rhs) const noexcept {
            if (lhs.deliver_at != rhs.deliver_at) {
                return lhs.deliver_at > rhs.deliver_at;
            }
            return lhs.sequence > rhs.sequence;
        }
    };

    static SimulatedNetworkConfig NormalizeConfig(SimulatedNetworkConfig config);
    static double Clamp01(double value);
    static double FiniteOrZero(double value);
    static Clock::duration ScaleMilliseconds(double milliseconds);
    static Clock::duration ScaleSeconds(double seconds);
    static std::int64_t NthPercentile(std::vector<std::int64_t>& samples, double quantile);

    /// 调用方必须持锁。24 位精度 [0,1)，跨标准库实现确定。
    double Uniform01Locked();

    /// 调用方必须持锁。把 `deliver_at <= now` 的包从堆搬到就绪队列。
    void MoveDueToReadyLocked(Clock::time_point now);

    /// 调用方必须持锁。丢弃堆里序号最小（最旧）的包（O(n) 扫描 + 重建堆）。
    void DropOldestLocked();

    /// 调用方必须持锁。按序号定位轨迹记录；不在记录窗口内返回 nullptr。
    SimulatedPacketTrace* MutableTraceForLocked(std::uint64_t sequence);

    int ReceiveLoopback(go2cpp::p2p::Endpoint* source, void* buffer, std::size_t capacity,
                        std::chrono::milliseconds timeout);
    int ReceiveDecorated(go2cpp::p2p::Endpoint* source, void* buffer, std::size_t capacity,
                         std::chrono::milliseconds timeout);

    const SimulatedNetworkConfig m_config;
    std::shared_ptr<go2cpp::p2p::DatagramTransport> m_inner;

    mutable std::mutex m_mutex;
    std::condition_variable m_wakeup;

    /// 最小堆（`std::push_heap` + `LaterFirst`）。
    std::vector<PendingPacket> m_heap;
    /// 已到期、等待 `RecvFrom` 交付的包（回环模式）。
    std::deque<PendingPacket> m_ready;

    std::size_t m_heap_bytes = 0;
    std::size_t m_ready_bytes = 0;

    /// 限速整形器：上一包「发送完成」的时刻（未限速时保持最小值）。
    Clock::time_point m_next_free_at = Clock::time_point::min();

    std::mt19937 m_rng;
    std::uint64_t m_next_sequence = 0;

    SimulatedNetworkStats m_stats;
    /// 延迟样本保留上限：够算 p99，同时把长跑内存钉在 ~32 KiB。
    static constexpr std::size_t kMaxLatencySamples = 4096;
    std::vector<std::int64_t> m_latency_samples;
    std::size_t m_latency_next = 0;   ///< 环形写入位置（满后覆盖最旧）。
    std::uint64_t m_latency_seen = 0; ///< 累计观测数（不受保留上限影响）。

    std::vector<SimulatedPacketTrace> m_trace;
    std::uint64_t m_trace_base = 0;
};

// ---------------------------------------------------------------------------
// 实现（header-only）
// ---------------------------------------------------------------------------

inline SimulatedNetworkConfig SimulatedNetwork::NormalizeConfig(SimulatedNetworkConfig config) {
    config.loss_rate = Clamp01(config.loss_rate);
    config.reorder_rate = Clamp01(config.reorder_rate);
    config.one_way_delay_ms = FiniteOrZero(config.one_way_delay_ms);
    config.jitter_ms = FiniteOrZero(config.jitter_ms);
    // 延迟再大也不让 time_point 加法溢出：1 天足够表达任何验收场景。
    constexpr double kMaxDelayMs = 86400000.0;
    config.one_way_delay_ms = std::min(config.one_way_delay_ms, kMaxDelayMs);
    config.jitter_ms = std::min(config.jitter_ms, kMaxDelayMs);
    if (!(config.reorder_extra_delay_ms > 0.0) || !std::isfinite(config.reorder_extra_delay_ms)) {
        // 默认让乱序包一定晚于所有正常包：均值 + 抖动上界 + 5ms。
        config.reorder_extra_delay_ms = config.one_way_delay_ms + 2.0 * config.jitter_ms + 5.0;
    }
    config.reorder_extra_delay_ms = std::min(config.reorder_extra_delay_ms, kMaxDelayMs);
    if (config.max_queued_packets == 0) {
        config.max_queued_packets = 1;
    }
    if (config.max_queued_bytes == 0) {
        config.max_queued_bytes = 1;
    }
    if (config.max_trace_packets == 0) {
        config.max_trace_packets = 1;
    }
    return config;
}

inline double SimulatedNetwork::Clamp01(double value) {
    if (!(value > 0.0)) {  // NaN 与负数都归零。
        return 0.0;
    }
    return value > 1.0 ? 1.0 : value;
}

inline double SimulatedNetwork::FiniteOrZero(double value) {
    if (!std::isfinite(value) || value < 0.0) {
        return 0.0;
    }
    return value;
}

inline SimulatedNetwork::Clock::duration SimulatedNetwork::ScaleMilliseconds(double milliseconds) {
    return std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double, std::milli>(milliseconds));
}

inline SimulatedNetwork::Clock::duration SimulatedNetwork::ScaleSeconds(double seconds) {
    // 极端大包（length 远大于 max_queued_bytes）避免 duration_cast 溢出。
    constexpr double kMaxSeconds = 86400.0;
    const double clamped = std::min(seconds, kMaxSeconds);
    return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(clamped));
}

inline std::int64_t SimulatedNetwork::NthPercentile(std::vector<std::int64_t>& samples,
                                                    double quantile) {
    if (samples.empty()) {
        return 0;
    }
    const double clamped = std::min(1.0, std::max(0.0, quantile));
    const auto index =
        static_cast<std::size_t>(clamped * static_cast<double>(samples.size() - 1));
    std::nth_element(samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(index),
                     samples.end());
    return samples[index];
}

inline SimulatedNetwork::SimulatedNetwork(SimulatedNetworkConfig config)
    : m_config(NormalizeConfig(config)), m_rng(config.seed) {}

inline SimulatedNetwork::SimulatedNetwork(
    std::shared_ptr<go2cpp::p2p::DatagramTransport> inner, SimulatedNetworkConfig config)
    : m_config(NormalizeConfig(config)), m_inner(std::move(inner)), m_rng(config.seed) {}

inline double SimulatedNetwork::Uniform01Locked() {
    // 取 mt19937 的高 24 位：精度足够，且不依赖 uniform_real_distribution 的
    // 实现细节（不同标准库的映射算法不同，会破坏跨平台可复现性）。
    return static_cast<double>(m_rng() >> 8U) * (1.0 / 16777216.0);
}

inline SimulatedPacketTrace* SimulatedNetwork::MutableTraceForLocked(std::uint64_t sequence) {
    if (!m_config.trace_enabled || sequence < m_trace_base) {
        return nullptr;
    }
    const std::uint64_t offset = sequence - m_trace_base;
    if (offset >= static_cast<std::uint64_t>(m_trace.size())) {
        return nullptr;
    }
    return &m_trace[static_cast<std::size_t>(offset)];
}

inline void SimulatedNetwork::MoveDueToReadyLocked(Clock::time_point now) {
    while (!m_heap.empty() && m_heap.front().deliver_at <= now) {
        std::pop_heap(m_heap.begin(), m_heap.end(), LaterFirst{});
        PendingPacket packet = std::move(m_heap.back());
        m_heap.pop_back();
        m_heap_bytes -= packet.payload.size();
        m_ready_bytes += packet.payload.size();
        m_ready.push_back(std::move(packet));
    }
}

inline void SimulatedNetwork::DropOldestLocked() {
    if (m_heap.empty()) {
        if (m_ready.empty()) {
            return;
        }
        // 到期包已在 ready：容量压力也要能从最旧端释放，否则「只发不收」时
        // ready 无界增长（N2）。
        const std::uint64_t sequence = m_ready.front().sequence;
        const std::size_t bytes = m_ready.front().payload.size();
        m_ready_bytes -= bytes;
        m_ready.pop_front();
        ++m_stats.dropped_queue_full;
        ++m_stats.dropped;
        m_stats.bytes_dropped += bytes;
        if (SimulatedPacketTrace* record = MutableTraceForLocked(sequence); record != nullptr) {
            record->dropped = true;
            record->dropped_queue_full = true;
        }
        return;
    }
    // 序号单调递增，最小序号就是最旧的包；堆按投递时间排序，只能线性找。
    auto oldest = std::min_element(
        m_heap.begin(), m_heap.end(),
        [](const PendingPacket& lhs, const PendingPacket& rhs) {
            return lhs.sequence < rhs.sequence;
        });
    const std::uint64_t sequence = oldest->sequence;
    const std::size_t bytes = oldest->payload.size();
    if (oldest + 1 != m_heap.end()) {
        *oldest = std::move(m_heap.back());
    }
    m_heap.pop_back();
    if (!m_heap.empty()) {
        std::make_heap(m_heap.begin(), m_heap.end(), LaterFirst{});
    }
    m_heap_bytes -= bytes;
    ++m_stats.dropped_queue_full;
    ++m_stats.dropped;
    m_stats.bytes_dropped += bytes;
    if (SimulatedPacketTrace* record = MutableTraceForLocked(sequence); record != nullptr) {
        record->dropped = true;
        record->dropped_queue_full = true;
    }
}

inline bool SimulatedNetwork::SendTo(const go2cpp::p2p::Endpoint& destination, const void* data,
                                     std::size_t length) {
    if (length > 0 && data == nullptr) {
        return false;
    }
    const Clock::time_point now = Clock::now();
    std::lock_guard<std::mutex> lock(m_mutex);

    const std::uint64_t sequence = m_next_sequence++;
    ++m_stats.sent;
    m_stats.bytes_sent += length;

    // step1: 固定顺序抽三个随机数。即使某项配置为 0 也照样消耗，
    //        保证「同配置同种子」与「改配置后序列偏移」都可预测。
    const double loss_draw = Uniform01Locked();
    const double jitter_draw = Uniform01Locked();
    const double reorder_draw = Uniform01Locked();

    SimulatedPacketTrace* record = nullptr;
    if (m_config.trace_enabled && m_trace.size() < m_config.max_trace_packets &&
        sequence == m_trace_base + static_cast<std::uint64_t>(m_trace.size())) {
        m_trace.push_back(SimulatedPacketTrace{});
        record = &m_trace.back();
        record->sequence = sequence;
        record->payload_bytes =
            static_cast<std::uint32_t>(std::min<std::size_t>(length, 0xFFFFFFFFU));
    }

    // step2: 随机丢包——只记账，不入队，返回 true（模拟网络自身丢弃）。
    if (loss_draw < m_config.loss_rate) {
        ++m_stats.dropped_loss;
        ++m_stats.dropped;
        m_stats.bytes_dropped += length;
        if (record != nullptr) {
            record->dropped = true;
        }
        return true;
    }

    // step3: 计划延迟 = 单向延迟 + 均匀抖动 +（命中时）乱序惩罚。
    const double jitter_ms = (jitter_draw * 2.0 - 1.0) * m_config.jitter_ms;
    const bool reordered = reorder_draw < m_config.reorder_rate;
    double delay_ms = m_config.one_way_delay_ms + jitter_ms;
    if (reordered) {
        delay_ms += m_config.reorder_extra_delay_ms;
    }
    if (delay_ms < 0.0) {
        delay_ms = 0.0;
    }
    const std::int64_t scheduled_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(ScaleMilliseconds(delay_ms)).count();
    if (record != nullptr) {
        record->reordered = reordered;
        record->scheduled_delay_ns = scheduled_ns;
    }
    if (reordered) {
        ++m_stats.reordered;
    }

    // step4: 限速整形。链路空闲时立即发；忙时按字节速率排在后面。
    //        这里只算「何时能发」：不推进整形时钟（被丢弃的包不该占带宽），
    //        也绝不让 SendTo 等待。
    Clock::time_point send_at = now;
    if (m_config.bandwidth_bytes_per_sec > 0) {
        if (m_next_free_at < now) {
            m_next_free_at = now;
        }
        send_at = m_next_free_at;
    }
    const Clock::time_point deliver_at = send_at + ScaleMilliseconds(delay_ms);

    // step5: 队列容量检查。DropOldest 需要反复丢到装得下为止。
    // 容量口径必须包含 ready：到期包已从 heap 搬到 ready，若只算 heap，
    // 「只发不收」时每个包都会释放容量，ready 可以无界增长（内存 DoS）。
    const std::size_t queued_packets = m_heap.size() + m_ready.size();
    const std::size_t queued_bytes = m_heap_bytes + m_ready_bytes;
    const std::size_t capacity_headroom =
        m_config.max_queued_bytes - std::min(queued_bytes, m_config.max_queued_bytes);
    if (queued_packets >= m_config.max_queued_packets || length > capacity_headroom) {
        if (m_config.queue_full_policy == QueueFullPolicy::kDropOldest) {
            while ((m_heap.size() + m_ready.size()) >= m_config.max_queued_packets ||
                   (length > m_config.max_queued_bytes -
                                 std::min(m_heap_bytes + m_ready_bytes,
                                          m_config.max_queued_bytes) &&
                    (m_heap.size() + m_ready.size()) > 0)) {
                const std::size_t before = m_heap.size() + m_ready.size();
                DropOldestLocked();
                if (m_heap.size() + m_ready.size() == before) {
                    break;  // 两个队列都空：无可丢弃对象，交给下方拒绝。
                }
            }
        }
        const std::size_t remaining_headroom =
            m_config.max_queued_bytes -
            std::min(m_heap_bytes + m_ready_bytes, m_config.max_queued_bytes);
        if ((m_heap.size() + m_ready.size()) >= m_config.max_queued_packets ||
            length > remaining_headroom) {
            ++m_stats.dropped_queue_full;
            ++m_stats.dropped;
            m_stats.bytes_dropped += length;
            if (record != nullptr) {
                record->dropped = true;
                record->dropped_queue_full = true;
            }
            return true;
        }
    }

    // step6: 入队；确认不会被丢弃后才推进限速时钟（丢包不占带宽）。
    if (m_config.bandwidth_bytes_per_sec > 0) {
        const double seconds = static_cast<double>(length) /
                               static_cast<double>(m_config.bandwidth_bytes_per_sec);
        m_next_free_at = send_at + ScaleSeconds(seconds);
    }

    PendingPacket packet;
    packet.deliver_at = deliver_at;
    packet.enqueued_at = now;
    packet.sequence = sequence;
    packet.source = m_config.local_endpoint;
    packet.destination = destination;
    if (length > 0) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        packet.payload.assign(bytes, bytes + length);
    }
    m_heap_bytes += length;
    m_heap.push_back(std::move(packet));
    std::push_heap(m_heap.begin(), m_heap.end(), LaterFirst{});
    m_wakeup.notify_one();
    return true;
}

inline int SimulatedNetwork::RecvFrom(go2cpp::p2p::Endpoint* source, void* buffer,
                                      std::size_t capacity,
                                      std::chrono::milliseconds timeout) {
    if (buffer == nullptr && capacity > 0) {
        return -1;
    }
    if (m_inner) {
        return ReceiveDecorated(source, buffer, capacity, timeout);
    }
    return ReceiveLoopback(source, buffer, capacity, timeout);
}

inline int SimulatedNetwork::ReceiveLoopback(go2cpp::p2p::Endpoint* source, void* buffer,
                                             std::size_t capacity,
                                             std::chrono::milliseconds timeout) {
    const Clock::time_point start = Clock::now();
    const bool infinite = timeout.count() < 0;
    const bool poll = timeout.count() == 0;
    // timeout 取 milliseconds::max() 时 start+timeout 会溢出（UB）：先与
    // time_point::max() 的剩余时长比较，饱和而不是回绕。
    const Clock::duration max_wait = Clock::time_point::max() - start;
    const Clock::time_point deadline =
        infinite ? Clock::time_point::max()
                 : (std::chrono::duration_cast<Clock::duration>(timeout) >= max_wait
                        ? Clock::time_point::max()
                        : start + timeout);

    std::unique_lock<std::mutex> lock(m_mutex);
    for (;;) {
        const Clock::time_point now = Clock::now();
        // step1: 只把到期的包搬到就绪队列，未到期的一个都不碰。
        MoveDueToReadyLocked(now);
        if (!m_ready.empty()) {
            break;
        }
        if (poll) {
            return 0;
        }
        if (!infinite && now >= deadline) {
            return 0;
        }
        // step2: 唤醒点 = min(最近到期时刻, timeout 截止时刻)。
        Clock::time_point wake{};
        bool has_wake = false;
        if (!m_heap.empty()) {
            wake = m_heap.front().deliver_at;
            has_wake = true;
        }
        if (!infinite && (!has_wake || deadline < wake)) {
            wake = deadline;
            has_wake = true;
        }
        if (!has_wake) {
            m_wakeup.wait(lock);  // timeout < 0 且暂时无包
            continue;
        }
        m_wakeup.wait_until(lock, wake);
    }

    // step3: 交付队首。包比缓冲区大时截断（与 UDP recvfrom 语义一致）。
    PendingPacket packet = std::move(m_ready.front());
    m_ready.pop_front();
    m_ready_bytes -= packet.payload.size();
    const Clock::time_point delivered_at = Clock::now();
    const std::size_t copied = std::min(capacity, packet.payload.size());
    if (copied > 0) {
        std::memcpy(buffer, packet.payload.data(), copied);
    }
    if (source != nullptr) {
        *source = packet.source;
    }
    ++m_stats.delivered;
    m_stats.bytes_delivered += packet.payload.size();
    const std::int64_t observed_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(delivered_at - packet.enqueued_at)
            .count();
    if (m_latency_samples.size() < kMaxLatencySamples) {
        m_latency_samples.push_back(observed_ns);
    } else {
        m_latency_samples[m_latency_next] = observed_ns;
        m_latency_next = (m_latency_next + 1) % kMaxLatencySamples;
    }
    ++m_latency_seen;
    if (SimulatedPacketTrace* record = MutableTraceForLocked(packet.sequence); record != nullptr) {
        record->delivered_delay_ns = observed_ns;
    }
    constexpr std::size_t kMaxReturn = 0x7FFFFFFFU;
    return static_cast<int>(copied > kMaxReturn ? kMaxReturn : copied);
}

inline int SimulatedNetwork::ReceiveDecorated(go2cpp::p2p::Endpoint* source, void* buffer,
                                              std::size_t capacity,
                                              std::chrono::milliseconds timeout) {
    // step1: 把到期包从堆里摘出来（锁内），稍后在锁外交给 inner 真正发送。
    std::vector<PendingPacket> due;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const Clock::time_point now = Clock::now();
        while (!m_heap.empty() && m_heap.front().deliver_at <= now) {
            std::pop_heap(m_heap.begin(), m_heap.end(), LaterFirst{});
            PendingPacket packet = std::move(m_heap.back());
            m_heap.pop_back();
            m_heap_bytes -= packet.payload.size();
            due.push_back(std::move(packet));
        }
    }

    // step2: 锁外转发，避免持有本对象的锁去调可能阻塞的 inner->SendTo。
    for (auto& packet : due) {
        const bool sent = m_inner->SendTo(packet.destination, packet.payload.data(),
                                          packet.payload.size());
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!sent) {
            ++m_stats.dropped_transport;
            ++m_stats.dropped;
            m_stats.bytes_dropped += packet.payload.size();
            if (SimulatedPacketTrace* record = MutableTraceForLocked(packet.sequence);
                record != nullptr) {
                record->dropped = true;
                record->dropped_transport = true;
            }
            continue;
        }
        ++m_stats.delivered;
        m_stats.bytes_delivered += packet.payload.size();
        if (SimulatedPacketTrace* record = MutableTraceForLocked(packet.sequence);
            record != nullptr) {
            record->delivered_delay_ns =
                std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() -
                                                                     packet.enqueued_at)
                    .count();
        }
    }

    // step3: 等待时间裁剪到「最近一个未到期包」，保证到期包能尽快 flush。
    std::chrono::milliseconds wait = timeout;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_heap.empty()) {
            const Clock::time_point now = Clock::now();
            if (m_heap.front().deliver_at <= now) {
                wait = std::chrono::milliseconds(0);
            } else {
                const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                    m_heap.front().deliver_at - now);
                const auto bounded = remaining + std::chrono::milliseconds(1);
                if (timeout.count() < 0 || bounded < wait) {
                    wait = bounded;
                }
            }
        }
    }

    // step4: 透传 inner 的接收结果。
    return m_inner->RecvFrom(source, buffer, capacity, wait);
}

inline go2cpp::p2p::Endpoint SimulatedNetwork::LocalEndpoint() const {
    if (m_inner) {
        return m_inner->LocalEndpoint();
    }
    return m_config.local_endpoint;
}

inline bool SimulatedNetwork::SetReceiveBufferSize(std::size_t bytes) {
    if (m_inner) {
        return m_inner->SetReceiveBufferSize(bytes);
    }
    (void)bytes;
    return false;
}

inline SimulatedNetworkStats SimulatedNetwork::Stats() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    SimulatedNetworkStats snapshot = m_stats;
    snapshot.pending_packets = m_heap.size() + m_ready.size();
    snapshot.pending_bytes = m_heap_bytes + m_ready_bytes;
    snapshot.latency_samples = m_latency_seen;
    if (!m_latency_samples.empty()) {
        std::vector<std::int64_t> samples = m_latency_samples;
        snapshot.latency_p50_ns = NthPercentile(samples, 0.50);
        snapshot.latency_p99_ns = NthPercentile(samples, 0.99);
    }
    return snapshot;
}

inline std::int64_t SimulatedNetwork::LatencyPercentile(double quantile) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<std::int64_t> samples = m_latency_samples;
    return NthPercentile(samples, quantile);
}

inline std::vector<SimulatedPacketTrace> SimulatedNetwork::Trace() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_trace;
}

inline void SimulatedNetwork::ClearTrace() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_trace.clear();
    m_trace_base = m_next_sequence;
}

inline void SimulatedNetwork::ResetStats() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_stats = SimulatedNetworkStats{};
    m_latency_samples.clear();
    m_latency_next = 0;
    m_latency_seen = 0;
}

inline std::size_t SimulatedNetwork::pending_packets() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_heap.size() + m_ready.size();
}

}  // namespace go2cpp::net
