#pragma once

/**
 * @file channel.hpp
 * @brief Bento 的三类通道：可靠有序、不可靠 DropStale、视频帧分片。
 * @details 三个通道共享同一套 12B 帧头与可选 ACK 段，但可靠性语义不同：
 *
 *          - ReliableChannel（STREAM）：发送窗口 256，动态 PTO（RFC 9002
 *            的 SRTT/RTTVAR：srtt + 4*rttvar + max_ack_delay，默认夹在
 *            [200ms, 2s]，每次超时重传再 ×2 退避），3 个重复 ACK 或
 *            SACK 空洞触发快速重传。SACK 由 32 位位图与可选多块扩展
 *            （kMaxSackBlocks=16，可覆盖到发送窗口末端）共同表达；发送端用
 *            「最远已收 seq」判定窗口外空洞，把原来只能靠 PTO 整批兜底的
 *            远端丢包提前快速重传。接收端按 seq 去重、乱序缓存、严格
 *            按序交付；dep_seq 未满足时**不 ACK** 并丢弃该帧，等发送端
 *            重传，从而在不引入乱序的前提下实现因果等待。单条消息超过
 *            1300B 时自动切分（kFlagFragmented + 8B 子头），接收端按
 *            frame_id 重组，缺片超时丢弃。
 *          - UnreliableChannel（DATAGRAM）：每通道独立单调 seq；接收端只接受
 *            seq > applied_seq，旧包一律 DropStale。带 dep_seq 的帧在依赖
 *            未满足时进入 Relation 的 pending 队列；依赖满足后若自身 seq
 *            已被更新的帧越过，则按 DropStale 丢弃（保证 0 乱序）。
 *          - VideoChannel（VIDEO）：帧拆成 <=1200B 的分片，每片带
 *            frame_id/frag_idx/frag_cnt；KEY 标志在帧头 flags。只保留最新
 *            若干帧的重组状态，缺片超时丢弃，旧 frame_id 直接丢弃。
 *
 *          所有通道都不拥有 socket；发送通过 FrameSink 把**已经编码好的
 *          完整帧**交给 Link，接收通过 DeliverFn 把载荷交给上层。这样
 *          编解码只在一处，测试也可以直接注入构造好的帧。
 *
 * @author go2cpp contributors
 * @date 2026-10-26
 * @copyright MIT License
 */

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <vector>

#include "go2cpp/bento/net/bandwidth.hpp"
#include "go2cpp/bento/net/congestion.hpp"
#include "go2cpp/bento/net/fec.hpp"
#include "go2cpp/bento/net/protocol.hpp"
#include "go2cpp/bento/net/relation.hpp"
#include "go2cpp/net/fec_controller.hpp"
#include "go2cpp/net/reorder_histogram.hpp"

namespace go2cpp::bento {

/// @brief 非阻塞发送结果。区分「暂时不可发」与「永久错误」是工业 API
///        的基本要求：调用方按 WouldBlock 重试，按 Error 放弃/报错。
enum class SendStatus : std::uint8_t {
    kOk = 0,          ///< 已入队并尝试发送。
    kWouldBlock = 1, ///< 发送窗口/流控窗口暂满，稍后重试。
    kError = 2,       ///< 参数非法/超长/通道不可用。
};

/// @brief 发送结果名（日志/测试用）。
const char* SendStatusName(SendStatus status) noexcept;

/// @brief 可靠通道的流控计数器（RFC 9000 MAX_DATA 语义）。
struct FlowControlStats {
    std::uint64_t local_max_data = 0;  ///< 本端通告的接收上限。
    std::uint64_t peer_max_data = 0;   ///< 对端通告的发送上限。
    std::uint64_t tx_bytes_total = 0;  ///< 已入队的线上载荷字节。
    std::uint64_t rx_bytes_total = 0;  ///< 已接收的线上载荷字节。
    std::uint64_t max_data_sent = 0;
    std::uint64_t max_data_received = 0;
    std::uint64_t blocked = 0;     ///< 流控阻塞次数。
    std::uint64_t violations = 0;  ///< 对端超额发送被拒次数。
};

/// @brief RFC 9002 风格的 SRTT/RTTVAR 估计器与动态 PTO 计算。
/// @details 首样本取 srtt=rtt、rttvar=rtt/2；之后按
///          rttvar = 3/4*rttvar + 1/4*|srtt-rtt|、srtt = 7/8*srtt + 1/8*rtt
///          做整数近似（除法向下取整）。PTO 公式：
///          min(srtt + 4*rttvar + max_ack_delay, srtt + 4*rttvar)
///          = srtt + 4*rttvar，再夹在 [min_pto(50ms), max_pto(2s)]。
///          旧实现用固定下限 200ms，在 20%+200ms 抖动链路上与 RTT 同量级，
///          会制造大量伪 PTO 重传（p95 是 TCP 的 2.2~3.4 倍、重传高 35~150 倍）；
///          下限降到 50ms 后 PTO 完全由 RTT 样本决定。首样本之前使用
///          RFC 9002 的初始 RTT（333ms），使 400ms RTT 的链路在第一个
///          ACK 到达前不会误重传。
class RttEstimator final {
   public:
    struct Config {
        /// PTO 下限（默认 50ms）。旧默认 200ms 与 20%+200ms 场景的 RTT
        /// 同量级，会把每个迟到的 ACK 都拖成一次伪超时重传；降到 50ms
        /// 后 PTO 由 srtt+4*rttvar 决定，低延迟链路不再被固定下限抬高。
        std::uint32_t min_pto_ms = 50;
        std::uint32_t max_pto_ms = 2000;     ///< PTO 上限（默认 2s）。
        /// 对端最大 ACK 延迟补偿。RFC 9002 建议 QUIC 默认 25ms；
        /// 本实现 ACK 间隔 20ms，留 25ms 可避免 PTO 与 ACK 到达竞争。
        /// 注意 PTO 取 min(公式, srtt+4*rttvar)：该补偿只用于把公式
        /// 收敛到 srtt+4*rttvar 上限，不会把 PTO 抬得更高。
        std::uint32_t max_ack_delay_ms = 25;
        /// 首样本前的初始 RTT。RFC 9002 取 333ms，但本实现的探针/批量
        /// 发送模式在拿到首个 RTT 样本前就已发完全部消息，初始 PTO 过大会
        /// 让首轮丢包的恢复整整晚一个 997ms 周期（20%+200ms 场景实测
        /// p95 被推到 3.4s）。200ms 使无样本 PTO=200+4*100=600ms，仍大于
        /// 常见 RTT，不会在 ACK 到达前误超时。
        std::uint32_t initial_rtt_ms = 200;
        /// >0 时禁用自适应，固定使用该基础 PTO；用于对比旧行为/回归实验。
        std::uint32_t fixed_pto_ms = 0;
    };

    RttEstimator() noexcept;
    explicit RttEstimator(Config config) noexcept;

    /// @brief 更新配置；尚未采样时同步重置 srtt/rttvar 为初始值。
    void SetConfig(Config config) noexcept;
    /// @brief 返回配置。
    const Config& config() const noexcept {
        return m_config;
    }

    /// @brief 丢弃全部样本，回到初始状态。
    void Reset() noexcept;

    /// @brief 注入一个 RTT 样本（毫秒），更新 srtt/rttvar。
    void OnSample(std::uint32_t rtt_ms) noexcept;

    /// @brief 判断 sample。
    bool has_sample() const noexcept {
        return m_has_sample;
    }
    /// @brief 返回平滑RTT（毫秒）。
    std::uint32_t smoothed_rtt_ms() const noexcept {
        return m_srtt_ms;
    }
    /// @brief 返回RTT 偏差（毫秒）。
    std::uint32_t rttvar_ms() const noexcept {
        return m_rttvar_ms;
    }
    /// @brief 未退避的基础 PTO（毫秒），已按配置夹逼。
    std::uint32_t base_pto_ms() const noexcept;
    /// @brief 第 n 次超时重传使用的 PTO：base * 2^n，夹在 max_pto。
    std::uint32_t BackoffPtoMs(std::uint32_t retransmits) const noexcept;

   private:
    Config m_config;
    std::uint32_t m_srtt_ms = 333;
    std::uint32_t m_rttvar_ms = 166;
    bool m_has_sample = false;
};

/// STREAM 单条消息的最大分片数（与发送窗口同量级，防止单条消息饿死窗口）。
inline constexpr std::size_t kMaxStreamFragments = 256;

/// @brief STREAM 单条应用消息上限：分片数 × 单分片数据量。
inline constexpr std::size_t kMaxStreamMessageBytes =
    kMaxStreamFragments * kStreamFragmentBytes;

/// @brief STREAM 分片重组器：按 frame_id 聚合，乱序容忍，缺片超时丢弃。
/// @details 与视频通道不同，这里不要求 frame_id 单调：可靠层已保证
///          分片按 seq 有序到达，但重组器仍允许任意顺序注入（便于单测
///          与未来多路复用）。非末片必须恰好 kStreamFragmentBytes 字节，
///          否则无法按固定偏移写入，直接判非法。
class StreamReassembler final {
   public:
    static constexpr std::uint64_t kDefaultTimeoutMs = 10000;
    static constexpr std::size_t kDefaultMaxActive = 16;

    struct Config {
        std::uint64_t timeout_ms = kDefaultTimeoutMs;  ///< 半成品超时。
        std::size_t max_active = kDefaultMaxActive;    ///< 并发重组帧上限。
    };

    /// @brief AddFragment 的结果，供调用方更新统计。
    enum class Result : std::uint8_t {
        kBuffered = 0,   ///< 已收下，消息尚未完整。
        kDelivered = 1,  ///< 收下并完成重组，已同步回调交付。
        kDuplicate = 2,  ///< 重复分片，忽略。
        kInvalid = 3,    ///< 子头/长度非法，忽略。
    };

    struct Stats {
        std::uint64_t frames_started = 0;     ///< 建立过重组状态的消息数。
        std::uint64_t frames_delivered = 0;   ///< 完整重组并交付的消息数。
        std::uint64_t fragments_received = 0; ///< 收下的分片数（不含非法）。
        std::uint64_t fragments_duplicate = 0;
        std::uint64_t fragments_invalid = 0;
        std::uint64_t frames_timed_out = 0;   ///< 缺片超时丢弃数。
        std::uint64_t frames_evicted = 0;     ///< 超过 max_active 被挤掉数。
    };

    using DeliverFn =
        std::function<void(std::uint32_t frame_id, const std::uint8_t* data,
                           std::size_t bytes)>;

    StreamReassembler() noexcept;
    explicit StreamReassembler(Config config) noexcept;

    /// @brief 设置/写入 Config。
    void SetConfig(Config config) noexcept;
    /// @brief 设置/写入 Deliver。
    void SetDeliver(DeliverFn deliver) {
        m_deliver = std::move(deliver);
    }

    /// @brief 注入一个 STREAM 分片。
    /// @param now_ms 调用方时钟，用于超时判定。
    Result AddFragment(std::uint32_t frame_id, std::uint16_t frag_index,
                       std::uint16_t frag_count, const std::uint8_t* data,
                       std::size_t bytes, std::uint64_t now_ms);

    /// @brief 丢弃超过 timeout_ms 未更新的半成品。返回丢弃数量。
    std::size_t OnTimer(std::uint64_t now_ms);

    /// @brief 最早半成品超时的绝对毫秒；0 = 无半成品。
    std::uint64_t NextTimerDeadlineMs() const noexcept;

    /// @brief 返回统计快照。
    const Stats& stats() const noexcept {
        return m_stats;
    }
    /// @brief 是否活跃。
    std::size_t active() const noexcept {
        return m_active.size();
    }
    /// @brief 复位到初始状态。
    void Reset() noexcept;

   private:
    struct Assembly {
        std::uint16_t frag_count = 0;
        std::uint16_t received_count = 0;
        std::uint16_t last_fragment_bytes = 0;
        std::uint64_t last_update_ms = 0;
        std::vector<std::uint8_t> data;
        std::vector<std::uint8_t> received;
    };

    void EvictOne();

    Config m_config;
    DeliverFn m_deliver;
    std::map<std::uint32_t, Assembly> m_active;
    Stats m_stats;
};

/// @brief 可靠有序通道（STREAM）。
class ReliableChannel final {
   public:
    /// 发送窗口：未确认消息上限，同时也是接收端乱序缓存窗口的上界来源。
    static constexpr std::size_t kSendWindow = 256;
    /// 接收窗口：距 expected 超过该值的 seq 视为过旧/不可信，直接丢弃。
    static constexpr std::size_t kReceiveWindow = 512;
    /// 动态 PTO 的下限（毫秒），也是无样本时最小等待。
    /// 与 RttEstimator::Config::min_pto_ms 的默认值保持一致（50ms）。
    static constexpr std::uint32_t kInitialPtoMs = 50;
    /// PTO 指数退避上限（毫秒）。
    static constexpr std::uint32_t kMaxPtoMs = 2000;
    /// 每个事件循环 tick 最多补发的超时消息数：避免一次 RunOnce 内突发
    /// 上百帧；不是每个 PTO 周期的硬上限（后续 tick 会按 seq 继续补）。
    /// 弱网实测（40% 随机丢包）：4 太小，一个窗口的空洞要跨多个 tick/多个
    /// PTO 周期才能补齐，端到端 p95 被串行等待推到 40s 量级。SACK 多块
    /// 扩展把「对端已收到」的项预先移出 inflight 后，PTO 兜底集合只剩真实
    /// 丢失；8 条/批足够在 20%/40% 丢包下把一批空洞补完，而 16 条/批在
    /// PTO 被伪超时触发时（20%+200ms 抖动场景 srtt 采样偏小）会一次性
    /// 重发过多仍在网络中的包，实测 20% 场景 p95 反而更不稳。
    static constexpr std::size_t kPtoRetransmitBatch = 8;
    /// 单次快速重传最多并行补几个 SACK 空洞（32 位 SACK 窗口内）。
    /// 40% 丢包、窗口 128 时一轮会丢 ~50 个包，8 个/次的批量需要 6 轮
    /// 快速恢复才能补齐；16 把「一次 ACK 推进」能补的空洞翻倍。
    static constexpr std::size_t kFastRetransmitBatch = 16;

    /// @brief 可观测计数器，测试与报告直接读取。
    struct Stats {
        std::uint64_t messages_sent = 0;        ///< 接受入队的逻辑消息数。
        std::uint64_t messages_delivered = 0;   ///< 按序交付给上层的消息数。
        std::uint64_t acks_applied = 0;         ///< 被确认并从 inflight 移除的消息数。
        std::uint64_t retransmits = 0;          ///< 重传总次数（含快速重传）。
        std::uint64_t fast_retransmits = 0;     ///< 由重复 ACK/SACK 空洞触发。
        std::uint64_t pto_retransmits = 0;      ///< 由 PTO 超时兜底触发。
        std::uint64_t tlp_probes = 0;           ///< 尾包探测（TLP）触发次数。
        std::uint64_t sack_acks_with_blocks = 0;  ///< 带 SACK 扩展块且被采纳的 ACK 数。
        std::uint64_t sack_seqs_covered = 0;    ///< 扩展块覆盖的 seq 数（累计）。
        std::uint64_t fragments_sent = 0;       ///< 发出的 STREAM 分片帧数。
        std::uint64_t fragments_received = 0;   ///< 收到的 STREAM 分片帧数。
        std::uint64_t fragments_duplicate = 0;  ///< 重组层重复分片数。
        std::uint64_t fragments_invalid = 0;    ///< 重组层非法分片数。
        std::uint64_t messages_reassembled = 0; ///< 分片消息完整重组数。
        std::uint64_t reassembly_timeouts = 0;  ///< 缺片超时丢弃的消息数。
        std::uint64_t duplicates_dropped = 0;   ///< 重复帧丢弃数。
        std::uint64_t stale_dropped = 0;        ///< 过旧/超窗帧丢弃数。
        std::uint64_t send_failures = 0;        ///< FrameSink 拒绝或编码失败次数。
        std::uint64_t dependency_deferred = 0;  ///< dep_seq 未满足而拒绝的帧数。
        std::uint64_t invalid_frames = 0;       ///< 通道/序号非法的帧数。
        std::uint32_t last_rtt_ms = 0;          ///< 最近一次未被重传的消息 RTT 样本。
        std::uint32_t srtt_ms = 0;              ///< 平滑 RTT。
        std::uint32_t rttvar_ms = 0;            ///< RTT 方差。
        std::uint32_t pto_ms = 0;               ///< 当前基础 PTO（未退避）。
        std::size_t inflight = 0;  ///< 当前未确认消息数（OnTimer 后刷新）。
        std::size_t unsent = 0;    ///< 尚未发出的排队消息数。

        // 拥塞控制 / pacing 可观测字段（P2-5）。
        std::uint32_t cwnd_packets = 0;        ///< 当前拥塞窗口（包）。
        std::uint32_t ssthresh_packets = 0;    ///< 慢启动阈值（包）。
        std::uint32_t effective_cwnd = 0;      ///< min(cwnd, 发送窗口)。
        std::uint64_t pacing_rate_bps = 0;     ///< pacing 速率（bytes/s）。
        std::uint64_t pacing_deferrals = 0;    ///< 因令牌不足被延后的次数。
        std::uint64_t loss_events = 0;         ///< 快速重传/丢包降窗次数。
        std::uint64_t timeout_loss_events = 0; ///< PTO 超时降窗次数。
        /// G2：SACK 空洞判据成立、但被乱序直方图判定为「仍在正常乱序
        /// 范围内」而没有快速重传的次数（reorder_filter 关闭时恒 0）。
        std::uint64_t reorder_suppressed = 0;
        std::uint64_t congestion_bytes_sent = 0;  ///< 拥塞层放行的字节数。
        bool slow_start = true;                ///< 当前是否处于慢启动。

        // 流控（P1）
        std::uint64_t flow_control_blocked = 0;     ///< 流控窗口满导致 WouldBlock。
        std::uint64_t send_window_blocked = 0;      ///< 发送窗口满导致 WouldBlock。
        std::uint64_t flow_control_violations = 0;  ///< 对端超窗发送被拒。
        std::uint64_t max_data_sent = 0;
        std::uint64_t max_data_received = 0;

        // FEC（默认关闭；开启后由 kFec 帧承载校验分片）。
        std::uint64_t fec_groups_encoded = 0;    ///< 发出的 FEC 组数。
        std::uint64_t fec_frames_sent = 0;       ///< 发出的校验帧数。
        std::uint64_t fec_bytes_sent = 0;        ///< 校验帧占用的线上字节。
        std::uint64_t fec_groups_skipped = 0;    ///< 因不完整/超长放弃的组。
        std::uint64_t fec_frames_recovered = 0;  ///< 由 FEC 恢复并注入交付的帧数。
        std::uint64_t fec_recovery_failures = 0; ///< 组可解但解码失败的次数。
        std::uint64_t fec_groups_expired = 0;    ///< 超时清理的接收组数。
        std::uint64_t fec_duplicate_parity = 0;  ///< 重复的校验帧数。
    };

    /// 交付回调：seq + 载荷。载荷只在回调期间有效。
    using DeliverFn =
        std::function<void(std::uint32_t seq, const std::uint8_t* data, std::size_t bytes)>;
    /// 发送回调：完整帧字节。返回 false 表示 UDP 发送失败，通道会重试。
    using FrameSink = std::function<bool(const std::uint8_t* data, std::size_t bytes)>;

    /// @brief 可靠通道配置。
    struct Config {
        RttEstimator::Config rtt;                 ///< SRTT/RTTVAR/PTO 参数。
        bool fast_retransmit = true;              ///< 是否启用快速重传。
        std::uint32_t fast_retransmit_threshold = 3;  ///< 重复 ACK 门限。
        /// G2：用乱序距离直方图过滤「SACK 空洞但仍在正常乱序范围内」的
        /// 快速重传（默认 OFF）。只影响 SACK 空洞判据：纯重复 ACK 路径与
        /// PTO/TLP 兜底不受影响。`BENTO_REORDER_FILTER=1` 可一键开启。
        bool reorder_filter = false;
        std::uint64_t reassembly_timeout_ms = StreamReassembler::kDefaultTimeoutMs;
        std::size_t max_reassembly = StreamReassembler::kDefaultMaxActive;
        /// 拥塞控制 + pacing（默认开启；enabled=false 可复现旧行为）。
        CongestionController::Config congestion;
        /// 流控（RFC 9000 MAX_DATA）：本端接收窗口，也是初始通告上限。
        /// 双方必须配置一致的窗口；默认 1 MiB 足以容纳单条最大消息。
        std::uint32_t initial_max_data = 1U << 20;
        /// 对端初始发送窗口；0 表示与 initial_max_data 相同。
        std::uint32_t peer_initial_max_data = 0;
        /// MAX_DATA 丢失后的重发周期（毫秒）；0 表示只在窗口推进时发送。
        std::uint32_t max_data_refresh_ms = 200;
        /// 交付速率/丢包率估计参数（ABR 输入）。
        BandwidthEstimator::Config bandwidth;
        /// 可选的前向纠错分组（默认关闭）。开启后每 k 个连续、非分片的
        /// STREAM 帧附带 m 个 kFec 校验帧，接收端用任意 k 个分片恢复丢失帧。
        FecConfig fec;
        /// G4：按周期丢包率自适应调整 `fec.parity_shards`（默认 OFF）。
        /// 开启后每个 `fec_window_ms` 用累计 acked/lost 差分算一次周期
        /// 丢包率，喂 `FecController::OnLossSample`，再把推荐冗余换算成 m
        /// 写入 `fec.parity_shards`（下一组生效）。`BENTO_ADAPTIVE_FEC=1`
        /// 可一键开启；显式 `BENTO_ADAPTIVE_FEC=0` 关闭（便于同二进制 A/B）。
        bool fec_adaptive = false;
        /// 自适应控制器的参数（EWMA α / 冗余上下限 / 三道滞后闸门）。
        go2cpp::net::FecControllerConfig fec_ctl;
        /// 自适应采样窗口（毫秒）：必须固定，控制器按「采样数」计滞后。
        std::uint32_t fec_window_ms = 1000;
        /// 一个窗口内至少需要的包数（acked + lost）；不足则该周期不采样。
        /// 20 包时最小可分辨丢包率是 5%，再少会被统计噪声带跑（文档 §1.2）。
        std::uint64_t fec_min_packets = 20;
        /// 接收端保留的已交付载荷历史（FEC 解码需要组内已交付分片）。
        std::size_t fec_delivered_history = 64;
        /// 接收端同时跟踪的 FEC 组上限。
        std::size_t fec_max_groups = 8;
    };

    /// @brief 可注入时钟（毫秒），默认 NowMs()；测试用假时钟做确定性时序。
    using ClockFn = std::function<std::uint64_t()>;

    /// @brief 用默认配置与默认时钟构造（等价于 `Config{}` + `NowMs()`）。
    /// @param channel_id 通道 id，写入帧头。
    /// @param relation 因果水位，用于检查 dep_seq；可为 nullptr（关闭因果检查）。
    /// @param deliver 有序交付回调。
    ReliableChannel(std::uint8_t channel_id, Relation* relation, DeliverFn deliver);

    /// @brief 带显式配置的构造重载。
    /// @param config 可靠通道配置。
    ReliableChannel(std::uint8_t channel_id, Relation* relation, DeliverFn deliver,
                    Config config);

    /// @brief 带显式配置与时钟的构造重载。
    /// @param clock 可选时钟；为空时使用 NowMs()。
    ReliableChannel(std::uint8_t channel_id, Relation* relation, DeliverFn deliver,
                    Config config, ClockFn clock);
    ~ReliableChannel() = default;

    ReliableChannel(const ReliableChannel&) = delete;
    ReliableChannel& operator=(const ReliableChannel&) = delete;

    /// @brief 设置发送函数（通常绑定到 Link::SendBuiltFrame）。
    void SetFrameSink(FrameSink sink) {
        m_sink = std::move(sink);
    }

    /// @brief 入队一条可靠消息并尽量立即发送。
    /// @param bytes 载荷长度，必须 <= kMaxStreamMessageBytes；>1300B 自动分片。
    /// @param dep_seq 依赖的不可靠 seq；0 表示无依赖。
    /// @return 入队成功返回 true；超长、发送窗口或流控窗口已满返回 false。
    bool Send(const std::uint8_t* data, std::size_t bytes, std::uint32_t dep_seq = 0);

    /// @brief 非阻塞发送：返回 WouldBlock 时调用方应等待 MAX_DATA 后重试。
    SendStatus TrySend(const std::uint8_t* data, std::size_t bytes,
                       std::uint32_t dep_seq = 0);

    /// @brief 应用对端 MAX_DATA：更新发送上限并补发排队消息。
    /// @note 上限单调递增，较小的值只计数不生效。
    void OnMaxData(std::uint64_t limit) noexcept;

    /// @brief 是否应发送 MAX_DATA（窗口推进或重发周期到）。
    /// @param limit 输出当前通告上限（非空时写入）。
    bool PendingMaxData(std::uint64_t* limit, std::uint64_t now_ms) const noexcept;

    /// @brief 记录一次 MAX_DATA 已发出。
    void OnMaxDataSent(std::uint64_t limit, std::uint64_t now_ms) noexcept;

    /// @brief 流控计数器快照。
    FlowControlStats flow_control() const noexcept;

    /// @brief 交付速率/丢包率快照（ABR 输入）。
    BandwidthStats bandwidth_stats() const noexcept;

    /// @brief 当前生效的 FEC 校验分片数（自适应开启时会被周期改写）。
    std::uint16_t fec_parity_shards() const noexcept {
        return m_config.fec.parity_shards;
    }
    /// @brief 自适应 FEC 控制器（只读）：诊断采样数与变更次数。
    /// @note 未开启自适应时 `samples()` 恒 0，`fec.parity_shards` 保持原值。
    const go2cpp::net::FecController& fec_controller() const noexcept {
        return m_fec_ctl;
    }

    /// @brief 处理收到的 STREAM 帧（内部先应用捎带的 ACK）。
    void OnFrame(const FrameHeader& header, const std::uint8_t* payload, std::size_t bytes,
                 const AckState* piggyback_ack);

    /// @brief 处理收到的 FEC 校验帧（FrameType::kFec，channel 与本通道一致）。
    /// @details 只在 Config::fec.enabled 时生效；凑够可解分片后恢复缺失的
    ///          STREAM 帧并走正常接收路径（计入 SACK/交付/流控）。
    void OnFecFrame(const FrameHeader& header, const std::uint8_t* payload, std::size_t bytes);

    /// @brief 应用累积 ACK + SACK 位图 + 可选多块扩展。
    void OnAck(const AckState& ack);

    /// @brief 驱动超时重传与发送队列。Link 每次事件循环调用。
    void OnTimer(std::uint64_t now_ms);

    /// @brief 生成当前接收状态（ack_seq = 下一个期望 seq + 位图 + 扩展块）。
    /// @note 扩展块总是填充（与是否协商 SACK 扩展无关）；由 Link 在编码时
    ///       根据能力协商结果决定是否发送扩展尾部（降级只发前 8B）。
    bool FillAck(AckState* out) const noexcept;

    /// @brief 是否有尚未发出的 ACK 状态（Link 据此发送独立 ACK 帧）。
    bool HasPendingAck() const noexcept {
        // 有乱序未交付项时也要周期性重报：SACK 扩展块是发送端定位窗口外
        // 空洞的唯一证据，而 ACK 本身会丢（弱网 20~40%），且发送端窗口满
        // 时不会再有新帧到达接收端。只在收到新帧时报一次会让发送端退回
        // PTO 整批兜底；重报间隔由 Link 的 ack_interval_ms 控制。
        return m_pending_ack || !m_rx_seen.empty();
    }

    /// @brief 标记 ACK 已随帧发出（独立 ACK 或数据帧捎带）。
    void MarkAckSent() noexcept {
        m_pending_ack = false;
        m_frames_since_ack = 0;
        m_out_of_order_since_ack = false;
    }

    /// @brief 是否有「新数据帧到达、独立 ACK 还没发出」的状态。
    /// @details 与 HasPendingAck 的区别：后者还包含「乱序项要周期性重报」
    ///          （没有新帧也要按 ack_interval 重发 SACK 证据）。快速 ACK
    ///          只看新数据，避免在没有新帧时打出 ACK 风暴。
    bool HasUnackedInput() const noexcept {
        return m_pending_ack;
    }

    /// @brief 是否该立刻发独立 ACK（不等 ack_interval）。
    /// @details 两条规则：① 已积累 >=2 个新帧（RFC 1122 延迟 ACK 的
    ///          「每两个满长段确认一次」，让发送端 cwnd 持续打开）；
    ///          ② 出现乱序（尽快把 SACK 证据送到发送端，触发快速重传）。
    ///          第三种情形「接收队列抽干」由 Link::RunOnce 判断：接收方
    ///          即将空闲时必须马上确认，否则对端要多等一个 ack_interval。
    bool WantsImmediateAck() const noexcept {
        return m_pending_ack && (m_frames_since_ack >= 2 || m_out_of_order_since_ack);
    }

    /// @brief 下一个需要 OnTimer 处理的绝对毫秒（PTO/TLP）；0 = 没有。
    /// @details Link 用它把 poll 超时钳制到真实定时器，而不是盲目睡满
    ///          调用方给的 timeout_ms。
    std::uint64_t NextTimerDeadlineMs() const noexcept;

    /// @brief 返回通道标识。
    std::uint8_t channel_id() const noexcept {
        return m_channel_id;
    }
    /// @brief 返回下一个接收序号。
    std::uint32_t next_rx_seq() const noexcept {
        return m_next_rx_seq;
    }
    /// @brief 返回下一个发送序号。
    std::uint32_t next_tx_seq() const noexcept {
        return m_next_tx_seq;
    }
    /// @brief 返回在途。
    std::size_t inflight() const noexcept {
        return m_inflight.size();
    }
    /// @brief 返回未发送。
    std::size_t unsent() const noexcept {
        return m_unsent.size();
    }
    /// @brief 返回统计快照。
    const Stats& stats() const noexcept {
        return m_stats;
    }
    /// @brief 返回 RTT 估计器。
    const RttEstimator& rtt_estimator() const noexcept {
        return m_rtt;
    }
    /// @brief 返回带宽估计器。
    const BandwidthEstimator& bandwidth_estimator() const noexcept {
        return m_bandwidth;
    }
    /// @brief 乱序距离直方图（只读）：诊断 reorder_filter 学到的容忍度。
    const go2cpp::net::ReorderHistogram& reorder_histogram() const noexcept {
        return m_reorder;
    }
    /// @brief 返回拥塞控制器。
    const CongestionController& congestion() const noexcept {
        return m_cc;
    }
    /// @brief 拥塞控制统计快照（cwnd/ssthresh/pacing/丢包/重传）。
    CongestionStats congestion_stats() const noexcept {
        return m_cc.Snapshot(kSendWindow);
    }
    /// @brief 当前基础 PTO（未针对单条消息做退避）。
    std::uint32_t base_pto_ms() const noexcept {
        return m_rtt.base_pto_ms();
    }
    /// @brief 返回流重组器。
    const StreamReassembler& reassembler() const noexcept {
        return m_reassembler;
    }

   private:
    struct Outgoing {
        std::uint32_t seq = 0;
        /// 单调递增的 u64 序号（与 seq 并行分配、**不回绕**）。乱序直方图
        /// 要求单调 u64：直接喂 u32 seq 会在跨 0 回绕时把 gap 变成 4e9。
        std::uint64_t hs_seq = 0;
        std::uint32_t dep_seq = 0;
        std::vector<std::uint8_t> payload;
        std::uint64_t first_send_ms = 0;
        std::uint64_t last_send_ms = 0;
        /// 最近一次**成功交给 sink** 的发送时刻。与 last_send_ms 的区别：
        /// 物理发送失败时调用方会把 last_send_ms 推进到失败时刻（避免同一
        /// tick 反复重试），但那一帧并没有上链路，不能作为 RTT 采样基准。
        /// P1-02：Acknowledge 用本字段而不是 first_send_ms；同一消息被多次
        /// 发送时取最近一次（Karn 仍会排除重传/TLP 探测过的消息）。
        std::uint64_t last_tx_ms = 0;
        std::uint32_t retransmits = 0;
        bool ever_retransmitted = false;
        bool fragmented = false;  ///< 载荷是否带 8B STREAM 分片子头。
        /// 该消息曾被 SACK 空洞堵在有序交付之后：它的累积 ACK 延迟包含
        /// 对端等待空洞的时间，不能作为 RTT 样本（无时间戳回显时的折中）。
        bool hol_blocked = false;
    };
    struct Received {
        bool fragmented = false;
        std::vector<std::uint8_t> payload;
    };

    bool SendNow(Outgoing& message, bool retransmit, std::uint64_t now_ms);
    void Pump(std::uint64_t now_ms);

    // ---- FEC 发送侧（分组编码与校验帧发送） ----
    /// @brief 把一个已发送的数据帧加入当前 FEC 组；分片帧不参与。
    void AppendFecSource(std::uint32_t seq, const std::uint8_t* payload, std::size_t bytes,
                         bool fragmented);
    /// @brief 收满 k 个或作废当前组；完整且不超长时编码 m 个 kFec 帧。
    void FlushFecGroup();
    /// @brief 把待发校验帧交给 FrameSink。
    void SendFecOutbox(std::uint64_t now_ms);
    /// @brief 自适应 FEC：窗口到期时用累计 acked/lost 差分算周期丢包率，
    ///        推进控制器并把新 m 写回 `m_config.fec.parity_shards`。
    ///        只在 `Config::fec_adaptive` 为真时工作（默认路径直接返回）。
    void MaybeAdaptFec(std::uint64_t now_ms);

    // ---- FEC 接收侧（组跟踪与恢复） ----
    bool TryRecoverFec(std::uint32_t base_seq, std::uint64_t now_ms);
    void PruneFecGroups(std::uint64_t now_ms);
    void RememberFecPayload(std::uint32_t seq, const std::uint8_t* payload, std::size_t bytes);
    void MoveFecPayloadToHistory(std::uint32_t seq);
    void Acknowledge(Outgoing& message, std::uint64_t now_ms);
    void AdvanceDelivery();
    std::uint64_t Now() const noexcept;
    bool TryFastRetransmit(bool ack_progressed, std::size_t new_sack,
                           std::uint64_t now_ms);
    void RefreshRttStats() noexcept;
    void RefreshCongestionStats() noexcept;

    const std::uint8_t m_channel_id;
    Relation* const m_relation;
    const DeliverFn m_deliver;
    FrameSink m_sink;
    Config m_config;
    ClockFn m_clock;
    RttEstimator m_rtt;
    CongestionController m_cc;
    BandwidthEstimator m_bandwidth;
    /// 乱序距离直方图（G2）。只在 `m_config.reorder_filter` 为真时喂包与
    /// 查询；与 OnAck 同一执行流，非线程安全。
    go2cpp::net::ReorderHistogram m_reorder;
    StreamReassembler m_reassembler;

    // ---- 流控（RFC 9000 MAX_DATA） ----
    std::uint64_t m_peer_max_data = 0;   ///< 对端允许的累计字节偏移。
    std::uint64_t m_local_max_data = 0;  ///< 本端承诺的累计字节偏移。
    std::uint64_t m_tx_bytes_total = 0;  ///< 已入队的线上载荷字节。
    std::uint64_t m_rx_bytes_total = 0;  ///< 已接收的线上载荷字节。
    std::uint64_t m_last_advertised_max_data = 0;
    std::uint64_t m_last_max_data_sent_ms = 0;

    std::uint32_t m_next_tx_seq = 1;
    std::uint64_t m_next_hs_seq = 1;  ///< 单调 hs 序号分配器（不回绕）。
    std::uint32_t m_next_rx_seq = 1;
    std::uint32_t m_next_frame_id = 1;
    std::uint32_t m_highest_ack = 0;   ///< 收到过的最大累积 ack_seq。
    std::uint32_t m_dup_acks = 0;      ///< 连续重复 ACK 计数。
    std::size_t m_sack_evidence = 0;   ///< 本轮累积确认前进后新增的 SACK 数。
    bool m_in_fast_recovery = false;   ///< 快速重传后等待 ACK 前进。
    std::set<std::uint32_t> m_sacked;  ///< SACK 位图已知收到的 seq。
    /// 已知被 SACK 的最大 seq（位图 + 扩展块）。**单调保留**：累积确认
    /// 前进时不清零，因为它表示「对端已收到的最远位置」，是判定远端空洞
    /// 的边界；ACK 前进后仍大于 ack_seq 的项继续有效。
    std::uint32_t m_max_sacked = 0;
    std::uint32_t m_delivery_first_seq = 0;  ///< 重组交付时的首分片 seq。
    std::deque<Outgoing> m_unsent;    ///< 已分配 seq、尚未发出（按 seq 升序）。
    std::deque<Outgoing> m_inflight;  ///< 已发出未确认（按 seq 升序）。
    std::map<std::uint32_t, Received> m_rx_buffer;
    std::set<std::uint32_t> m_rx_seen;
    bool m_pending_ack = false;
    std::uint32_t m_frames_since_ack = 0;   ///< 上次 ACK 之后新收的数据帧数。
    bool m_out_of_order_since_ack = false;  ///< 上次 ACK 之后是否见过乱序。
    bool m_pto_recovery = false;  ///< 已为当前 PTO 丢失事件降过窗，等 ACK 前进清除。
    Stats m_stats;

    // ---- FEC 状态 ----
    struct FecSendGroup {
        std::uint16_t group_id = 0;
        std::uint32_t base_seq = 0;
        std::uint16_t filled = 0;
        bool usable = true;
        std::size_t max_len = 0;
        std::vector<std::vector<std::uint8_t>> payloads;
        std::vector<std::uint16_t> lengths;
    };
    struct FecRecvGroup {
        std::uint16_t group_id = 0;
        std::uint32_t base_seq = 0;
        std::uint16_t data_shards = 0;
        std::uint16_t parity_shards = 0;
        std::uint8_t kind = 0;
        std::uint16_t max_len = 0;
        std::uint64_t created_ms = 0;
        std::vector<std::uint16_t> lengths;
        std::vector<std::vector<std::uint8_t>> parities;
        std::vector<bool> have_parity;
    };
    FecSendGroup m_fec_send_group;
    std::uint16_t m_next_fec_group_id = 0;
    std::deque<std::vector<std::uint8_t>> m_fec_outbox;
    std::map<std::uint32_t, FecRecvGroup> m_fec_rx_groups;  ///< key = base_seq。
    std::map<std::uint32_t, std::vector<std::uint8_t>> m_fec_rx_payloads;
    std::map<std::uint32_t, std::vector<std::uint8_t>> m_fec_history;

    // ---- 自适应 FEC（G4；默认 OFF） ----
    /// 周期丢包率 → 冗余比例闭环（EWMA + 三道滞后闸门）。无锁，与
    /// OnTimer 同一执行流串行访问。
    go2cpp::net::FecController m_fec_ctl;
    std::uint64_t m_fec_last_acked = 0;      ///< 上一样本点的累计确认包数。
    std::uint64_t m_fec_last_lost = 0;       ///< 上一样本点的累计推断丢包数。
    std::uint64_t m_fec_next_sample_ms = 0;  ///< 下个采样窗口的绝对毫秒。
};

/// @brief 不可靠通道（DATAGRAM）：乱序容忍窗口 + 严格单调交付。
/// @details 接收端不再「见到旧 seq 就丢」：seq > applied_seq 但暂时缺席
///          前序帧的包先进入 reorder buffer，等待 reorder_timeout_ms
///          （或缓存达到 reorder_window）后按 seq 升序交付；只有
///          seq <= applied_seq 的真·过期帧才计入 stale_dropped。这样
///          应用层看到的 seq 仍然严格递增（0 回退），但高抖动链路上
///          乱序到达不再被误判为过期（旧实现 20%+200ms 抖动下 600 条
///          只交付 30 条，stale_dropped=453）。
class UnreliableChannel final {
   public:
    /// @brief 乱序容忍配置。
    struct Config {
        /// 乱序缓存上限（帧）。0 = 关闭缓存，退回纯 DropStale。
        /// 这里按「在途帧数」而不是「seq 深度」设上限：探针在 120ms 内
        /// 背靠背发送 200 条，200ms±50ms 抖动会让几乎全部帧同时乱序，
        /// 若按 seq 深度 16~64 限制会因内存保护提前放弃缺口。256 覆盖
        /// 200 帧在途，内存上界 256*1300B ≈ 333KB，可接受。
        std::size_t reorder_window = 256;
        /// 缺口等待上限（毫秒）：从缺口出现后最早缓存帧到达开始计时。
        /// 超时仍未补齐则跳过缺口、交付缓存中的最小 seq，避免实时流
        /// 被一个永久丢失的包阻塞。0 视为 1ms（只保证同 tick 内连续交付）。
        std::uint32_t reorder_timeout_ms = 200;
    };

    /// @brief 可观测计数器。
    struct Stats {
        std::uint64_t messages_sent = 0;
        std::uint64_t messages_delivered = 0;
        /// 真·过期：seq <= applied_seq（重复包或已交付之后才到的旧包）。
        std::uint64_t stale_dropped = 0;
        std::uint64_t invalid_frames = 0;
        std::uint64_t dependency_deferred = 0;  ///< 依赖未满足而挂起的帧数。
        std::uint64_t applied_seq = 0;          ///< 最近采纳的 seq。
        std::uint64_t reorder_buffered = 0;     ///< 进入乱序缓存的帧数。
        std::uint64_t reorder_released = 0;     ///< 从乱序缓存按序交付的帧数。
        std::uint64_t reorder_skipped = 0;      ///< 超时/缓存满导致的缺口跳过次数。
        std::uint64_t reorder_stale = 0;        ///< 缓存中因被越界/屏障作废的帧数。
        std::size_t reorder_pending = 0;        ///< 当前缓存帧数（快照）。
    };

    using DeliverFn =
        std::function<void(std::uint32_t seq, const std::uint8_t* data, std::size_t bytes)>;
    using FrameSink = std::function<bool(const std::uint8_t* data, std::size_t bytes)>;

    /// @param relation 因果水位；可为 nullptr。
    UnreliableChannel(std::uint8_t channel_id, Relation* relation, DeliverFn deliver);
    UnreliableChannel(std::uint8_t channel_id, Relation* relation, DeliverFn deliver,
                      Config config);
    ~UnreliableChannel() = default;

    UnreliableChannel(const UnreliableChannel&) = delete;
    UnreliableChannel& operator=(const UnreliableChannel&) = delete;

    /// @brief 设置/写入 FrameSink。
    void SetFrameSink(FrameSink sink) {
        m_sink = std::move(sink);
    }

    /// @brief 发送一条不可靠消息。seq 每通道独立单调递增（从 1 开始）。
    /// @return 入队并尝试发送的调用成功返回 true；超长/编码失败返回 false。
    /// @note 返回 true 不代表对端收到；UDP 丢包由上层决定是否重发。
    bool Send(const std::uint8_t* data, std::size_t bytes, std::uint32_t dep_seq = 0);

    /// @brief 处理收到的 DATAGRAM 帧。
    void OnFrame(const FrameHeader& header, const std::uint8_t* payload, std::size_t bytes);

    /// @brief 驱动乱序缓存：缺口等待超时后跳过缺口交付缓存最小项。
    /// @note Link 每次事件循环（Tick）调用；也可由测试用假时钟驱动。
    void OnTimer(std::uint64_t now_ms);

    /// @brief 缺口跳过超时的绝对毫秒；0 = 当前没有计时中的缺口。
    std::uint64_t NextTimerDeadlineMs() const noexcept;

    /// @brief 处理 BARRIER：把 applied_seq 抬到 barrier 以上，并作废缓存中
    ///        已被屏障越过的帧（它们不再允许交付）。
    void OnBarrier(std::uint32_t barrier_seq) noexcept;

    /// @brief 返回已应用序号。
    std::uint32_t applied_seq() const noexcept {
        return m_applied_seq;
    }
    /// @brief 返回通道标识。
    std::uint8_t channel_id() const noexcept {
        return m_channel_id;
    }
    /// @brief 返回统计快照。
    const Stats& stats() const noexcept {
        return m_stats;
    }
    /// @brief 返回配置。
    const Config& config() const noexcept {
        return m_config;
    }
    /// @brief 返回重排待处理。
    std::size_t reorder_pending() const noexcept {
        return m_reorder.size();
    }

   private:
    /// @brief 缓存中的一帧：载荷 + 到达时刻（缺口等待计时基准）。
    struct Buffered {
        std::vector<std::uint8_t> payload;
        std::uint64_t arrival_ms = 0;
    };

    /// @brief 收下一帧：连续则立即交付，乱序则进缓存；from_pending 表示
    ///        该帧刚从 Relation 的因果等待队列释放（已等待过，不再缓存）。
    void Accept(std::uint32_t seq, std::vector<std::uint8_t> payload, bool from_pending);
    void FlushPending();
    /// @brief 交付所有与 applied_seq 连续的缓存项；返回是否交付过。
    bool AdvanceBuffered();
    /// @brief 强制交付缓存中的最小 seq（跳过缺口），并推进 applied_seq。
    void SkipGap();
    /// @brief 真正把一帧交给上层；seq 必须大于 applied_seq（否则计入 stale）。
    void DeliverFrame(std::uint32_t seq, std::vector<std::uint8_t> payload);

    const std::uint8_t m_channel_id;
    Relation* const m_relation;
    const DeliverFn m_deliver;
    FrameSink m_sink;
    Config m_config;

    std::uint32_t m_next_tx_seq = 1;
    std::uint32_t m_applied_seq = 0;
    std::map<std::uint32_t, Buffered> m_reorder;  ///< 按 seq 升序的乱序缓存。
    std::uint64_t m_gap_since_ms = 0;             ///< 当前缺口的等待起点。
    bool m_gap_active = false;
    Stats m_stats;
};

/// @brief 视频通道（VIDEO）：帧分片与重组。
class VideoChannel final {
   public:
    /// 每片最大数据量（不含 8B 视频子头）。
    static constexpr std::size_t kFragmentBytes = 1200;
    /// 单帧最大分片数（同时把帧大小限制在 ~300KB）。
    static constexpr std::size_t kMaxFragments = 256;
    /// 同时保留的重组帧数上限。
    static constexpr std::size_t kMaxReassembly = 4;
    /// 半成品重组状态超时（毫秒）。
    static constexpr std::uint64_t kReassemblyTimeoutMs = 1000;
    /// XOR FEC 单组最大数据片数（group_size=4/8 是推荐值）。
    static constexpr std::size_t kMaxFecGroupSize = 8;
    /// FEC 扩展头：group_start u16 + group_count u16 + max_len u16。
    static constexpr std::size_t kFecExtensionBytes = 6;

    /// @brief 视频通道配置。FEC 默认关闭以保持与既有线格式/测试兼容。
    struct Config {
        /// 0 = 关闭；2..8 = 每 N 个数据片生成 1 个 XOR 校验片。
        std::uint16_t fec_group_size = 0;
    };

    /// @brief 可观测计数器。
    struct Stats {
        std::uint64_t frames_sent = 0;
        std::uint64_t fragments_sent = 0;  ///< 数据分片数（不含 FEC 校验片）。
        std::uint64_t frames_delivered = 0;
        std::uint64_t fragments_duplicate = 0;
        std::uint64_t fragments_stale = 0;  ///< 旧 frame_id 或已交付帧的分片。
        std::uint64_t frames_incomplete_dropped = 0;
        std::uint64_t fragments_invalid = 0;
        std::uint64_t fragments_send_failed = 0;
        std::uint64_t fec_parity_sent = 0;
        std::uint64_t fec_parity_send_failed = 0;
        std::uint64_t fec_parity_received = 0;
        std::uint64_t fec_recovered = 0;  ///< 用 1 个校验片恢复出的数据片数。
    };

    using FrameSink = std::function<bool(const std::uint8_t* data, std::size_t bytes)>;
    using DeliverFn = std::function<void(std::uint32_t frame_id, bool key, const std::uint8_t* data,
                                         std::size_t bytes)>;

    VideoChannel(FrameSink sink, DeliverFn deliver);
    VideoChannel(FrameSink sink, DeliverFn deliver, Config config);
    ~VideoChannel() = default;

    VideoChannel(const VideoChannel&) = delete;
    VideoChannel& operator=(const VideoChannel&) = delete;

    /// @brief 把一帧拆成 <=1200B 的分片并发送；配置了 FEC 时追加校验片。
    /// @param key 关键帧标记，写入每片的帧头 flags。
    /// @return 参数合法且已尝试发送返回 true；超过 kMaxFragments 返回 false。
    bool SendFrame(std::uint32_t frame_id, bool key, const std::uint8_t* data, std::size_t bytes);

    /// @brief 处理收到的 VIDEO 数据分片或 FEC 校验片。
    void OnFrame(const FrameHeader& header, const std::uint8_t* payload, std::size_t bytes);

    /// @brief 清理超时的半成品重组状态（含其 FEC 状态）。
    void OnTimer(std::uint64_t now_ms);

    /// @brief 最早半成品重组超时的绝对毫秒；0 = 没有半成品。
    std::uint64_t NextTimerDeadlineMs() const noexcept;

    /// @brief 返回统计快照。
    const Stats& stats() const noexcept {
        return m_stats;
    }
    /// @brief 返回已交付帧标识。
    std::uint32_t delivered_frame_id() const noexcept {
        return m_delivered_frame_id;
    }
    /// @brief 返回FEC组大小。
    std::uint16_t fec_group_size() const noexcept {
        return m_config.fec_group_size;
    }

   private:
    /// @brief 一帧视频的重组状态。
    /// @details `data` 按需增长：只在分片真正写到的偏移处扩容，不再于首片到达时
    ///          一次性分配 `frag_count * kFragmentBytes` 并清零。视频帧最常见的
    ///          结局是「只到前几片就丢帧」，预分配等于白付一次几十 KB 的分配 +
    ///          memset（frag_count = 256 时是 300 KiB）。`received` 用内联数组，
    ///          再省掉每帧一次小分配。
    struct Reassembly {
        std::uint16_t frag_count = 0;
        std::uint16_t received_count = 0;
        std::uint16_t last_fragment_bytes = 0;
        bool key = false;
        std::uint64_t last_update_ms = 0;
        std::vector<std::uint8_t> data;
        std::array<std::uint8_t, kMaxFragments> received{};  ///< 1 = 已收到该片。
    };

    /// @brief 一组的 XOR 校验状态。parity 覆盖 [group_start, group_start+count)。
    struct FecBlock {
        std::uint16_t group_start = 0;
        std::uint16_t group_count = 0;
        std::uint16_t max_len = 0;
        std::vector<std::uint16_t> lengths;
        std::vector<std::uint8_t> parity;
    };

    bool SendFecParity(std::uint32_t frame_id, bool key, std::uint16_t group_size,
                       std::size_t frag_count, const std::uint8_t* data, std::size_t bytes,
                       std::uint16_t group_start);
    void OnFecParity(const FrameHeader& header, const std::uint8_t* payload, std::size_t bytes);
    bool TryRecover(std::uint32_t frame_id, Reassembly& reassembly);
    void DeliverFrame(std::uint32_t frame_id, Reassembly& reassembly);
    void DropReassembly(std::map<std::uint32_t, Reassembly>::iterator it);

    FrameSink m_sink;
    DeliverFn m_deliver;
    Config m_config;
    std::map<std::uint32_t, Reassembly> m_active;
    /// frame_id -> (group_start -> FEC block)；与 m_active 同生命周期。
    std::map<std::uint32_t, std::map<std::uint16_t, FecBlock>> m_fec;
    std::uint32_t m_delivered_frame_id = 0;
    std::uint32_t m_max_active_frame_id = 0;
    std::uint32_t m_next_tx_seq = 1;
    Stats m_stats;
};

}  // namespace go2cpp::bento
