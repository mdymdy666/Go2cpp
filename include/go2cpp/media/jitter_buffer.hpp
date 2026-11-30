#pragma once

/**
 * @file jitter_buffer.hpp
 * @brief 视频抖动缓冲：包级重排（`JitterBuffer`）+ 帧级组帧/参考链/render_time
 *        （`FrameJitterBuffer`，G13）。
 * @details
 * ## 为什么需要
 * 媒体链路（`transport.hpp`）把一帧切成 `<=1200B` 的分片走 UDP。弱网下同一个
 * 帧的分片会**乱序、重复、丢失**，到达间隔也会抖动（实测 ±50ms 量级）。
 * `VideoChannel` 的重组层只要缺一片就整帧丢弃，而差分编码（`kDeltaI420`）
 * 依赖参考帧，丢一帧会让后续差分帧全部无法解码——所以必须在「重组」之前
 * 对**包级序号**做重排与等待，把抖动吸收在一个有界的窗口里。
 *
 * ## 排序键的取舍：为什么用 seq 而不是 timestamp
 * RTP 的同一帧往往拆成多个包，这些包共享同一个 `timestamp`；用 timestamp 排序
 * 会产生大量并列，无法定序。因此本实现的排序键是**单调递增的包序号 `seq`**，
 * `timestamp` 只用于按 RFC 3550 估计抖动（`J += (|D| - J) / 16`，
 * `D = 到达间隔 - 媒体时间戳间隔`）。这样「重排」与「抖动度量」两件事解耦。
 *
 * ## 容器选择：环形数组，而不是优先队列 / 有序表
 * 参考的三类工业实现：
 * - **libwebrtc** `modules/video_coding/jitter_buffer.cc`（BSD-3）：帧级等待 +
 *   `std::map`/`std::list`，`O(log n)` 但每帧多次堆分配，且强依赖
 *   `RtpFrameObject`/`Clock`/`VCMEncodedFrame` 一整套 RTC 生态，移植成本过高；
 * - **pion/interceptor** `pkg/jitterbuffer`（MIT）：有序切片 + `sort.Search`，
 *   Pop `O(1)` 但 Push 插入需要 `memmove`，最坏 `O(n)`，且 Go 的接口无法直接复用；
 * - **GStreamer** `rtpjitterbuffer`（LGPL-2.1）：许可证与本项目 MIT 不兼容。
 *
 * 本项目的包序号在窗口内连续、窗口上限固定，于是用**环形数组**
 * `slot = seq & (capacity - 1)`：Push/Pop 都是均摊 `O(1)`，`2` 次数组寻址 +
 * `1` 次 `memcpy`，热路径**零堆分配**（构造期一次性分配元数据与 payload 池），
 * 且元数据数组（默认 512 x 32B = 16KB）常驻 L1。
 *
 * ## 深度自适应
 * 目标等待深度 `target = clamp(base_delay + J * jitter_factor, min, max)`。
 * `J` 是抖动的 EWMA；抖动变大 → 等待窗口变长（少丢包、多延迟），抖动收敛 →
 * 窗口自动收回（低延迟）。这是「延迟」与「完整率」之间唯一的可调旋钮，
 * 固定深度在弱网下要么大量丢包、要么永久高延迟。
 *
 * ## 迟到帧
 * `seq < next_seq` 的包已经错过了交付点。默认**丢弃**（视频解码器依赖参考帧
 * 顺序，乱序补发只会让解码器重置）；配置 `deliver_late = true` 时进入一个
 * 8 槽的补发队列，由 `Pop` 以 `kLateDelivered` 优先吐出，用于「音频/可丢弃
 * 参考帧」这类能容忍补发的负载。
 *
 * ## 线程模型
 * 单线程使用（Push/Pop/Reset 都不得并发调用）。内部**无锁、无原子操作**，
 * 这是热路径能到 ns 级的前提；需要跨线程时由调用方在外部串行化。
 *
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "go2cpp/media/frame.hpp"

namespace go2cpp::media {

/// @brief 环形槽数上限（2 的幂；4096 x 1536B ≈ 6MB 已是单个缓冲的合理上界）。
inline constexpr std::uint32_t kMaxJitterCapacity = 4096;

/// @brief 单包负载上限（字节）。
inline constexpr std::size_t kMaxJitterPayloadBytes = 65536;

/// @brief 迟到补发队列的槽数（固定，不随配置变化）。
inline constexpr std::uint32_t kJitterLateSlots = 8;

/// @brief Push 的返回码；每个值都对应一条可观测的丢包原因（不吞错误）。
enum class PushResult : std::uint8_t {
    kAccepted = 0,       ///< 进入缓冲，等待按序交付。
    kDuplicate = 1,      ///< 同 `seq` 重复到达，幂等丢弃。
    kLateQueued = 2,     ///< 迟到但在容忍窗口内，进入补发队列（`deliver_late`）。
    kDroppedLate = 3,    ///< 迟到且超出容忍窗口（或补发队列满），丢弃。
    kDroppedInvalid = 4, ///< 负载为空 / 超过 `max_payload_bytes`，丢弃。
    kDiscontinuity = 5,  ///< `seq` 跳变超过整个窗口：判定为流重启，重置后接受本包。
};

/// @brief Pop 的返回码。
enum class PopResult : std::uint8_t {
    kOk = 0,            ///< 交付了一个按序包（`out` 有效）。
    kEmpty = 1,         ///< 暂无包可交付（缓冲空，或空洞仍在等待窗口内）。
    kGapSkipped = 2,    ///< 跳过了缺失的 `seq`（计为丢包），但本次没有交付任何包。
    kLateDelivered = 3, ///< 交付了一个迟到补发包（`out->late == true`）。
};

/// @brief 缓冲配置。所有时间单位都是纳秒（`steady_clock` 口径）。
struct JitterBufferConfig {
    /// 环形槽数；会被规范化为 2 的幂并 clamp 到 `[8, kMaxJitterCapacity]`。
    std::uint32_t capacity = 512;

    /// 单包负载上限；会被向上对齐到 64B（`memcpy` 与缓存行友好）。
    std::size_t max_payload_bytes = 1500;

    /// 媒体时间戳频率（Hz）。RTP 视频惯例 90000；0 会被规范化为 90000。
    std::uint32_t timestamp_hz = 90000;

    /// 基础等待（无抖动时的排队目标）。
    std::int64_t base_delay_ns = 20'000'000;

    /// 等待深度下限（抖动极小时也不会低于它）。
    std::int64_t min_delay_ns = 10'000'000;

    /// 等待深度上限（弱网保护，避免无限追高）。
    std::int64_t max_delay_ns = 400'000'000;

    /// 抖动倍数（Q8 定点：256 = 1.0x，512 = 2.0x）。默认 2.0x 是
    /// 「覆盖约 2 倍 EWMA 抖动」的经验值；调大更抗抖但延迟更高。
    std::uint32_t jitter_factor_q8 = 512;

    /// true = 深度随抖动自适应；false = 固定 `base_delay_ns`。
    bool adaptive = true;

    /// true = 首帧交付前先攒够 `target_delay`（吸收启动期的乱序与突发）。
    bool startup_buffering = true;

    /// true = 迟到帧进入补发队列；false = 直接丢弃。
    bool deliver_late = false;

    /// 迟到容忍窗口（单位：包序号差）。超过则无论 `deliver_late` 都丢弃。
    std::uint32_t late_tolerance = 64;
};

/// @brief 零拷贝交付视图。
/// @warning `data` 指向缓冲内部池，**在下一次 Push 到同一槽位之前有效**
///          （最坏情况是 `capacity` 个包之后）。调用方必须在下一次 Push 前消费。
struct JitterPacketView {
    std::uint32_t seq = 0;              ///< 包序号。
    std::uint32_t timestamp = 0;        ///< 媒体时间戳（原样回传）。
    const std::uint8_t* data = nullptr; ///< 负载指针（缓冲内，零拷贝）。
    std::size_t bytes = 0;              ///< 负载字节数。
    std::int64_t arrival_ns = 0;        ///< 入队时刻。
    std::int64_t held_ns = 0;           ///< 在缓冲中停留的时间（`now - arrival`）。
    bool late = false;                  ///< true = 迟到补发包。
};

/// @brief 可观测统计快照（拷贝，非热路径）。
struct JitterStats {
    std::uint64_t received = 0;        ///< Push 调用次数（含重复/非法）。
    std::uint64_t accepted = 0;        ///< 真正入队的包数。
    std::uint64_t delivered = 0;       ///< 按序交付的包数。
    std::uint64_t duplicates = 0;      ///< 重复包数。
    std::uint64_t dropped_late = 0;    ///< 迟到丢弃数。
    std::uint64_t late_delivered = 0;  ///< 迟到补发交付数。
    std::uint64_t dropped_invalid = 0; ///< 非法负载数。
    std::uint64_t overwrites = 0;      ///< 同槽被新包覆盖（窗口滑过的旧包）。
    std::uint64_t reordered = 0;       ///< 乱序到达但被正确重排的包数。
    std::uint64_t gap_events = 0;      ///< 空洞跳过事件数。
    std::uint64_t lost_packets = 0;    ///< 判定丢失的包数（空洞长度累计）。
    std::uint64_t discontinuities = 0; ///< 序号跳变（流重启）次数。
    std::uint64_t max_buffered = 0;    ///< 同时占用的槽数峰值。
    std::uint32_t capacity = 0;        ///< 生效容量。
    std::uint32_t buffered = 0;        ///< 当前占用的槽数。
    std::int64_t target_delay_ns = 0;  ///< 当前目标等待深度。
    std::int64_t jitter_ns = 0;        ///< 当前抖动估计（RFC 3550 EWMA）。
};

/// @brief 包级抖动缓冲（单线程、有界内存、零拷贝交付）。
class JitterBuffer {
   public:
    /// @brief 按配置构造；构造期一次性分配元数据与 payload 池。
    explicit JitterBuffer(const JitterBufferConfig& config = JitterBufferConfig());
    ~JitterBuffer();

    JitterBuffer(const JitterBuffer&) = delete;
    JitterBuffer& operator=(const JitterBuffer&) = delete;
    JitterBuffer(JitterBuffer&&) = delete;
    JitterBuffer& operator=(JitterBuffer&&) = delete;

    /// @brief 入队一个包。
    /// @param seq 单调包序号（可回绕，内部用 `int32_t` 差值判新旧）。
    /// @param timestamp 媒体时间戳（单位见 `timestamp_hz`），用于抖动估计。
    /// @param payload 负载，会被拷贝进内部池。
    /// @param bytes 负载字节数，必须 `<= max_payload_bytes`。
    /// @param arrival_ns 到达时刻（纳秒，调用方时钟）。
    /// @return 见 `PushResult`；热路径（`kAccepted`）不分配内存。
    PushResult Push(std::uint32_t seq, std::uint32_t timestamp, const std::uint8_t* payload,
                    std::size_t bytes, std::int64_t arrival_ns) noexcept;

    /// @brief 按序取下一个包。
    /// @param out 交付视图；仅在返回 `kOk` / `kLateDelivered` 时被填写。
    /// @param now_ns 当前时刻（纳秒）。空洞超过 `target_delay` 才判定丢包。
    PopResult Pop(JitterPacketView* out, std::int64_t now_ns) noexcept;

    /// @brief 排空模式：忽略等待窗口，立即交付/跳过（用于断流或降级切档）。
    PopResult PopFlush(JitterPacketView* out, std::int64_t now_ns) noexcept;

    /// @brief 清空缓冲并复位全部状态（等价于重建，但保留已分配内存）。
    void Reset() noexcept;

    /// @brief 下一个期望交付的序号。
    std::uint32_t next_seq() const noexcept {
        return m_next_seq;
    }

    /// @brief 已见过的最大序号。
    std::uint32_t highest_seq() const noexcept {
        return m_highest_seq;
    }

    /// @brief 当前占用的槽数。
    std::uint32_t buffered() const noexcept {
        return m_buffered;
    }

    /// @brief 生效容量（2 的幂）。
    std::uint32_t capacity() const noexcept {
        return m_capacity;
    }

    /// @brief 当前目标等待深度（纳秒）。
    std::int64_t target_delay_ns() const noexcept {
        return m_target_delay_ns;
    }

    /// @brief 当前抖动估计（纳秒）。
    std::int64_t jitter_ns() const noexcept {
        return m_jitter_ns;
    }

    /// @brief 缓冲占用的总字节数（与流量无关的常量，证明内存有界）。
    std::size_t allocated_bytes() const noexcept;

    /// @brief 统计快照。
    JitterStats Snapshot() const noexcept;

   private:
    /// @brief 一个环形槽的元数据；payload 在同下标的池里。
    /// @details 刻意**不使用默认成员初始化器**：这样 `SlotMeta` 是平凡类型，
    ///          `new SlotMeta[n]()`（值初始化）与 `memset` 都合法，且
    ///          `-Wclass-memaccess` 不会把清零操作判为未定义行为。
    struct SlotMeta {
        std::uint32_t seq;       ///< 槽内包的序号。
        std::uint32_t timestamp; ///< 媒体时间戳。
        std::uint32_t bytes;     ///< 负载字节数。
        std::uint8_t occupied;   ///< 0 = 空，1 = 有效。
        std::uint8_t pad[3];     ///< 显式填充，保持 24B 布局。
        std::int64_t arrival_ns; ///< 入队时刻。
    };

    /// @brief 迟到补发队列的一项（payload 在 `m_late_pool`）；同样是平凡类型。
    struct LateMeta {
        std::uint32_t seq;
        std::uint32_t timestamp;
        std::uint32_t bytes;
        std::uint32_t pad;
        std::int64_t arrival_ns;
    };

    /// @brief 抖动估计 + 深度更新（RFC 3550 风格，整数运算）。
    void UpdateJitter(std::uint32_t timestamp, std::int64_t arrival_ns) noexcept;

    /// @brief 由 `m_jitter_ns` 重算目标深度。
    void UpdateDepth() noexcept;

    /// @brief 流重启：清空窗口并把锚点移到 `seq`。
    void ResetTo(std::uint32_t seq) noexcept;

    /// @brief 迟到包入补发队列。
    void PushLate(std::uint32_t seq, std::uint32_t timestamp, const std::uint8_t* payload,
                  std::size_t bytes, std::int64_t arrival_ns) noexcept;

    /// @brief Pop/PopFlush 的共同实现。
    PopResult PopInternal(JitterPacketView* out, std::int64_t now_ns, bool flush) noexcept;

    JitterBufferConfig m_config;                 ///< 规范化后的配置。
    std::unique_ptr<SlotMeta[]> m_meta;          ///< 环形元数据（capacity 项）。
    std::unique_ptr<std::uint8_t[]> m_pool;      ///< payload 池（capacity x slot_bytes）。
    std::unique_ptr<LateMeta[]> m_late_meta;     ///< 迟到队列元数据（仅 deliver_late）。
    std::unique_ptr<std::uint8_t[]> m_late_pool; ///< 迟到 payload 池（仅 deliver_late）。

    std::uint32_t m_capacity = 0;   ///< 生效槽数（2 的幂）。
    std::uint32_t m_mask = 0;       ///< capacity - 1。
    std::size_t m_slot_bytes = 0;   ///< 每槽 payload 容量（64B 对齐）。

    std::uint32_t m_next_seq = 0;    ///< 期望交付的下一个序号。
    std::uint32_t m_highest_seq = 0; ///< 已见过的最大序号。
    std::uint32_t m_buffered = 0;    ///< 占用槽数。
    std::uint32_t m_hole_seq = 0;    ///< 当前空洞计时对应的序号。
    std::uint32_t m_late_head = 0;   ///< 迟到队列头。
    std::uint32_t m_late_count = 0;  ///< 迟到队列长度。

    std::int64_t m_target_delay_ns = 0;  ///< 当前目标深度。
    std::int64_t m_jitter_ns = 0;        ///< 抖动 EWMA。
    std::int64_t m_prev_arrival_ns = 0;  ///< 上一包到达时刻。
    std::int64_t m_hole_deadline_ns = 0; ///< 当前空洞的判定时刻。
    std::int64_t m_first_arrival_ns = 0; ///< 首包到达时刻。
    /// @brief 时间戳 -> 纳秒的定点比例（Q16）。构造期算好 `1e9/hz`，
    ///        热路径只需一次 64 位乘法 + 右移，避免运行时 64 位除法（~20-30 周期）。
    std::int64_t m_ts_scale_q16 = 0;

    std::uint32_t m_prev_timestamp = 0; ///< 上一包媒体时间戳。
    bool m_anchored = false;            ///< 是否已锚定首包。
    bool m_has_first_arrival = false;   ///< `m_first_arrival_ns` 是否有效。
    bool m_has_timing = false;          ///< `m_prev_*` 是否有效。
    bool m_delivered_any = false;       ///< 是否已交付过任何包。

    JitterStats m_stats; ///< 累计统计（热路径自增）。
};

// ===========================================================================
// 帧级抖动缓冲（G13）：RTP 时间戳 + M 位组完整帧、参考链、render_time
// ===========================================================================
//
// 与上面的 `JitterBuffer` 的关系（两者互补，旧路径行为不变）：
// - `JitterBuffer` 是**包级**重排（按 seq 的环形槽），它不知道「帧」是什么，
//   适合「整帧已切块、块序号连续」的私有分片格式（pipeline 的 8KB 块）；
// - `FrameJitterBuffer` 是**帧级**重排：输入是 RTP 包（同一帧共享 timestamp，
//   M 位标出末包），只有整帧所有包到齐才交付；缺包时按 NACK/超时策略等待或
//   放弃；交付时给出 `render_time = 采集时间 + 目标延迟`，并检查参考链。
//
// 帧边界：`timestamp` 分组 + `marker` 末包。首包边界只有两个可靠来源：
// 调用方的 `first` 提示（VP8 S 位 / H.264 FU-A start），或「该包正好是上一帧
// 末包 + 1」（同 SSRC 的 RTP seq 连续）。两者都没有时仍接收包，但**不出队**，
// 超时后丢弃——否则「marker 先到 + 中间包连续」会被误判成一个更小的完整帧。

/// @brief 单帧允许的包数上限（防御异常流；8192B/7 片、115KB/96 片都远低于它）。
inline constexpr std::uint32_t kMaxFrameJitterPackets = 1024;

/// @brief 单帧拼装缓冲的绝对上限（字节）；配置值会被 clamp 到它。
inline constexpr std::size_t kMaxFrameJitterBytes = 8U * 1024U * 1024U;

/// @brief 帧级缓冲的输入包（RTP 层视图；负载会被拷贝进内部池）。
/// @details 同一帧的多个包共享 `timestamp`，`marker` 标出末包。参考信息
///          （keyframe/picture_id/depends_on）建议只在首包填写，缓冲取该帧
///          **最先到达**的包的值；同帧后续包填了也会被忽略，避免乱序把
///          参考链错误地改写。
struct FrameJitterPacket {
    std::uint16_t seq = 0;                   ///< RTP 序号（16 位，回绕用差值处理）。
    std::uint32_t timestamp = 0;             ///< RTP 时间戳（同一帧共享）。
    bool marker = false;                     ///< M 位：本包是帧的末包。
    bool first = false;                      ///< 首包提示（VP8 S 位 / FU-A start）；
                                             ///< 帧首包/单包帧必须置位，否则边界
                                             ///< 无法确定、只会等到超时丢弃。
    const std::uint8_t* payload = nullptr;   ///< 负载指针；不可为 nullptr（除非 bytes=0）。
    std::size_t bytes = 0;                   ///< 负载字节数；0 或超 `max_payload_bytes` 被拒。
    std::int64_t arrival_ns = 0;             ///< 到达时刻（纳秒，调用方时钟）。
    std::int64_t capture_ns = 0;             ///< 采集时刻；0 = 未知，用首包到达时刻兜底。
    bool keyframe = false;                   ///< 关键帧（I 帧）：无参考依赖。
    bool is_reference = true;                ///< 是否被后续帧参考（VP8 N 位取反）。
    bool has_picture_id = false;             ///< `picture_id` 是否有效（RFC 6184 §5.4）。
    std::uint16_t picture_id = 0;            ///< 当前帧 ID。
    bool has_dependency = false;             ///< 显式依赖是否有效（RFC 6184 的 `pid`）。
    std::uint16_t depends_on_picture_id = 0; ///< 依赖的帧 ID。
};

/// @brief 帧级交付视图（零拷贝：`data` 指向缓冲内部拼装区）。
/// @warning `data`/`bytes` 只在**下一次 Push/Pop/Reset 之前**有效；需要跨调用
///          保存时由调用方拷贝（与 `JitterPacketView` 的约定一致）。
struct FrameJitterFrameView {
    std::uint32_t rtp_timestamp = 0; ///< 帧的 RTP 时间戳。
    std::int64_t capture_ns = 0;     ///< 采集时刻（未知时填首包到达时刻）。
    std::int64_t render_time_ns = 0; ///< `capture_ns + target_delay_ns`。
    std::int64_t complete_ns = 0;    ///< 帧收齐（marker + 无空洞）的时刻。
    const std::uint8_t* data = nullptr; ///< 拼装后的整帧负载（缓冲内）。
    std::size_t bytes = 0;              ///< 整帧字节数（不完整交付时为已收字节数）。
    std::uint16_t first_seq = 0;        ///< 帧首包序号。
    std::uint16_t last_seq = 0;         ///< 帧末包序号（marker）。
    std::uint16_t packets = 0;          ///< 本帧已收包数。
    bool keyframe = false;              ///< 关键帧。
    bool incomplete = false;            ///< true = 缺包超时后按策略交付的不完整帧。
    bool decodable = false;             ///< 参考链是否满足（关键帧/依赖已交付/链连续）。
    bool is_reference = true;           ///< 是否被后续帧参考。
    bool has_picture_id = false;        ///< `picture_id` 是否有效。
    std::uint16_t picture_id = 0;       ///< 当前帧 ID。
};

/// @brief `Push` 的返回码。
enum class FramePushResult : std::uint8_t {
    kStored = 0,          ///< 包已收下，帧仍不完整。
    kCompleted = 1,       ///< 包已收下，且该帧因此变完整。
    kDuplicate = 2,       ///< 同帧同 seq 重复到达，幂等丢弃。
    kDroppedInvalid = 3,  ///< 空负载 / 超过 `max_payload_bytes`，丢弃。
    kDroppedTooLarge = 4, ///< 帧字节数或包数超过配置上限，丢弃该包。
    kDroppedStale = 5,    ///< 包属于已交付/已丢弃的旧帧（迟到或乱序跨帧）。
    kNoCapacity = 6,      ///< 帧表满且无法驱逐（极端配置），丢弃该包。
};

/// @brief `Pop` 的返回码。
enum class FramePopResult : std::uint8_t {
    kOk = 0,                 ///< 交付了一个完整帧（`out` 有效）。
    kEmpty = 1,              ///< 无帧可交付（空 / 缺包等待中 / 未到 render_time）。
    kDroppedIncomplete = 2,  ///< 本次调用丢弃了一个缺包超时的帧，未交付。
    kDroppedLate = 3,        ///< 本次调用丢弃了一个迟到帧（超过 render_time + late_window）。
    kDroppedUndecodable = 4, ///< 本次调用丢弃了一个参考链不满足的帧（`drop_undecodable`）。
};

/// @brief 帧级缓冲的可观测统计（拷贝，非热路径）。
struct FrameJitterStats {
    std::uint64_t packets_received = 0;           ///< Push 调用次数（含重复/非法）。
    std::uint64_t packets_accepted = 0;           ///< 真正入池的包数。
    std::uint64_t packets_duplicate = 0;          ///< 重复包数。
    std::uint64_t packets_dropped_invalid = 0;    ///< 空/超长负载数。
    std::uint64_t packets_dropped_stale = 0;      ///< 属于旧帧的迟到包数。
    std::uint64_t packets_dropped_too_large = 0;  ///< 触发帧上限的包数。
    std::uint64_t frames_started = 0;             ///< 新建帧槽数（含未完成）。
    std::uint64_t frames_completed = 0;           ///< 收齐的帧数（含迟到后丢弃的）。
    std::uint64_t frames_delivered = 0;           ///< 实际交付的帧数（含不完整交付）。
    std::uint64_t frames_dropped_incomplete = 0;  ///< 缺包超时被丢弃的帧数。
    std::uint64_t frames_dropped_late = 0;        ///< 收齐时刻晚于 render_time + 
                                                  ///< late_window 而丢弃的帧数。
    std::uint64_t frames_dropped_undecodable = 0; ///< 参考链不满足且配置为丢弃的帧数。
    std::uint64_t frames_evicted = 0;             ///< 帧表满被驱逐的帧数。
    std::uint64_t undecodable_marked = 0;         ///< 交付时标记 `decodable=false` 的帧数。
    std::uint64_t reference_breaks = 0;           ///< 参考链断裂事件数。
    std::uint64_t incomplete_delivered = 0;       ///< 按策略交付的不完整帧数。
    std::uint64_t nack_requests = 0;              ///< `OnNackSent` 累计请求轮数。
    std::uint32_t buffered_frames = 0;            ///< 当前挂起帧数。
    std::int64_t target_delay_ns = 0;             ///< 当前目标延迟。
};

/// @brief 帧级缓冲配置。时间单位都是纳秒（`steady_clock` 口径）。
struct FrameJitterConfig {
    /// 同时挂起的帧数（按帧表槽位，超出的最早帧被驱逐）。
    std::uint32_t capacity = 16;

    /// 单 RTP 负载上限；会被向上对齐到 64B 并 clamp 到 `kMaxJitterPayloadBytes`。
    std::size_t max_payload_bytes = 1500;

    /// 单帧拼装上限（字节），clamp 到 `kMaxFrameJitterBytes`，并且不会超过
    /// `max_packets_per_frame * max_payload_bytes`（包池单帧容量）。
    std::size_t max_frame_bytes = 512U * 1024U;

    /// 单帧包数上限，clamp 到 `[1, kMaxFrameJitterPackets]`。
    std::uint32_t max_packets_per_frame = 128;

    /// 媒体时间戳频率（Hz）；0 会被规范化为 90000。
    std::uint32_t timestamp_hz = 90000;

    /// 目标延迟：`render_time = 采集时间 + target_delay_ns`。
    std::int64_t target_delay_ns = 50'000'000;

    /// `SetTargetDelay` 的下限 / 上限。
    std::int64_t min_target_delay_ns = 0;
    std::int64_t max_target_delay_ns = 2'000'000'000;

    /// 迟到窗口：帧收齐时刻晚于 `render_time` 但不超过该值时仍交付；
    /// 默认 0 = 严格「晚于 render_time 即丢弃并计数」。
    std::int64_t late_window_ns = 0;

    /// 缺包等待上限：从帧首包到达起算，超过则按策略丢弃/不完整交付。
    std::int64_t max_wait_ns = 150'000'000;

    /// NACK 轮数上限：`OnNackSent` 累计达到该值后不再等满 `max_wait_ns`，
    /// 立即按缺包策略处理（0 = 不因 NACK 提前放弃）。
    std::uint32_t max_nack_attempts = 3;

    /// true = 缺包超时后交付不完整帧（`view.incomplete = true`）；false = 丢弃。
    bool deliver_incomplete = false;

    /// true = 参考链不满足的帧直接丢弃；false = 交付并标记 `decodable = false`。
    bool drop_undecodable = false;

    /// true = 首帧交付前先等到 `render_time`（与包级缓冲的启动缓冲同义）。
    bool startup_buffering = true;

    /// true = 首个可解码帧必须是关键帧（流中段接入），否则标记不可解码。
    bool wait_for_keyframe = false;
};

/// @brief 帧级抖动缓冲：RTP 包组帧、缺包等待/NACK、参考链、render_time。
/// @details
/// ## 为什么需要
/// 包级 `JitterBuffer` 只能把「块」按 seq 顺序吐出，无法回答三个问题：
/// ① 这一帧的所有包到齐了吗？② 缺的包还等不等（NACK 需要时间）？
/// ③ 这一帧现在该渲染吗、它的参考帧丢了吗？本类把这三个决策集中到一处。
///
/// ## 出队顺序
/// 严格按 `timestamp`（32 位回绕用 `int32_t` 差值）而不是按「完成顺序」：
/// 后一帧先收齐也必须等前一帧（参考链要求按解码顺序交付）。前一帧缺包
/// 超时被丢弃后，后一帧才能出队，并由参考链判断它是否还可解码。
///
/// ## 缺包策略
/// - 等待：从首包到达起最多等 `max_wait_ns`，或 NACK 轮数达到
///   `max_nack_attempts`（`MissingSeqs` + `OnNackSent` 配合上层重传）；
/// - 放弃：`deliver_incomplete = false` 丢弃整帧（不让坏参考链进解码器）；
///   `true` 则交付已收部分并置 `incomplete`，由上层做 PLC/丢帧。
///
/// ## 内存与线程
/// 构造期一次性分配（帧表 + 包池 + 拼装缓冲），运行期不增长；Push/Pop 热路径
/// 只有数组寻址与 `memcpy`，每帧的包索引 `vector` 在构造期 `reserve` 到上限。
/// 单线程使用（与 `JitterBuffer` 相同，内部无锁）。
class FrameJitterBuffer {
   public:
    /// @brief 按配置构造；构造期分配帧表、包池与拼装缓冲。
    explicit FrameJitterBuffer(const FrameJitterConfig& config = FrameJitterConfig());
    ~FrameJitterBuffer();

    FrameJitterBuffer(const FrameJitterBuffer&) = delete;
    FrameJitterBuffer& operator=(const FrameJitterBuffer&) = delete;
    FrameJitterBuffer(FrameJitterBuffer&&) = delete;
    FrameJitterBuffer& operator=(FrameJitterBuffer&&) = delete;

    /// @brief 入队一个 RTP 包（按 `timestamp` 归帧，`marker` 定帧尾）。
    /// @param packet [in] 包视图；`payload` 在返回前被拷贝，调用方无需保活。
    /// @return 见 `FramePushResult`；`kCompleted` 表示本包使该帧收齐。
    FramePushResult Push(const FrameJitterPacket& packet) noexcept;

    /// @brief 按解码顺序取下一个到期帧。
    /// @param out [out] 交付视图；仅在返回 `kOk` 时被填写，其余情况保持原值。
    /// @param now_ns [in] 当前时刻（纳秒）。
    /// @return `kOk` 交付完整帧；`kEmpty` 等待（缺包或未到 render_time）；
    ///         `kDropped*` 本次调用丢弃了帧且未交付（继续调用可拿下一帧）。
    FramePopResult Pop(FrameJitterFrameView* out, std::int64_t now_ns) noexcept;

    /// @brief 排空模式：忽略 render_time 等待与缺包等待，立即交付/丢弃。
    FramePopResult PopFlush(FrameJitterFrameView* out, std::int64_t now_ns) noexcept;

    /// @brief 改目标延迟（clamp 到 `[min_target_delay_ns, max_target_delay_ns]`）。
    /// @details 未交付帧的 render_time 随之变化（公式在交付时实时计算）。
    void SetTargetDelay(std::int64_t delay_ns) noexcept;

    /// @brief 当前目标延迟（纳秒）。
    std::int64_t target_delay_ns() const noexcept {
        return m_target_delay_ns;
    }

    /// @brief `渲染时间 = 采集时间 + 目标延迟`。
    /// @param capture_ns [in] 采集时刻（纳秒）；调用方保证与 `now_ns` 同一时钟。
    /// @return 该采集时刻对应的渲染时刻。
    std::int64_t RenderTimeFor(std::int64_t capture_ns) const noexcept;

    /// @brief `VideoFrame` 重载：取 `capture_ns` 计算渲染时间。
    std::int64_t RenderTimeFor(const VideoFrame& frame) const noexcept;

    /// @brief 收集最早未完成帧的空洞序号，供上层发 NACK。
    /// @param out [out] 缺失序号数组；可为 nullptr（只查询数量）。
    /// @param capacity [in] `out` 的容量（元素数）。
    /// @return 实际写入的缺失序号数（可能大于 `capacity`，此时只写前
    ///         `capacity` 个；调用方据此判断还有多少待补）。
    std::size_t MissingSeqs(std::uint16_t* out, std::size_t capacity) const noexcept;

    /// @brief 通知缓冲「刚发了一轮 NACK」，用于缺包等待的提前放弃策略。
    /// @param count [in] 本轮请求的包数（>=1）；累加到当前最早未完成帧。
    void OnNackSent(std::uint32_t count = 1) noexcept;

    /// @brief 清空缓冲并复位链/统计（保留已分配内存）。
    void Reset() noexcept;

    /// @brief 当前挂起帧数。
    std::uint32_t buffered_frames() const noexcept {
        return m_used;
    }

    /// @brief 生效容量（帧槽数）。
    std::uint32_t capacity() const noexcept {
        return m_capacity;
    }

    /// @brief 固定分配的总字节数（帧表 + 包池 + 拼装缓冲 + 包索引）。
    std::size_t allocated_bytes() const noexcept;

    /// @brief 统计快照。
    FrameJitterStats Snapshot() const noexcept;

   private:
    /// @brief 帧内一个已收包：seq + 包池下标 + 到达时刻。
    struct PacketRef {
        std::uint16_t seq = 0;      ///< RTP 序号。
        std::uint32_t bytes = 0;    ///< 负载字节数（65536 合法，不能用 uint16 截断）。
        std::uint32_t pool_slot = 0; ///< 包池下标（`m_pool` 的第几个槽）。
        std::int64_t arrival_ns = 0; ///< 到达时刻。
    };

    /// @brief 一个挂起帧。`packets` 在构造期 reserve，稳态无堆分配。
    struct FrameSlot {
        std::uint32_t timestamp = 0;
        std::uint16_t first_seq = 0;  ///< 帧首包序号（会随启动期乱序下移）。
        std::uint16_t marker_seq = 0; ///< 末包序号（收到 M 位后有效）。
        std::uint16_t min_seq = 0;    ///< 已收最小序号。
        std::uint16_t max_seq = 0;    ///< 已收最大序号。
        std::uint32_t count = 0;      ///< 已收包数。
        std::uint32_t total_bytes = 0; ///< 已收负载总字节数。
        std::uint32_t nack_attempts = 0; ///< 该帧已发出的 NACK 轮数。
        std::int64_t first_arrival_ns = 0; ///< 首包到达时刻（缺包等待起点）。
        std::int64_t capture_ns = 0;       ///< 采集时刻；0 = 未知。
        std::int64_t complete_ns = 0;      ///< 收齐时刻。
        std::uint16_t picture_id = 0;
        std::uint16_t depends_on_picture_id = 0;
        bool used = false;
        bool marker_seen = false;
        bool complete = false;
        bool first_fixed = false; ///< 首包边界是否已确定（`first` 提示 / 上一帧 marker）。
        bool keyframe = false;
        bool is_reference = true;
        bool has_picture_id = false;
        bool has_dependency = false;
        std::vector<PacketRef> packets; ///< 已收包（到达序；拼装时按 seq 排）。
    };

    /// @brief 找同 `timestamp` 的帧槽；没有返回 -1。
    std::int32_t FindFrame(std::uint32_t timestamp) const noexcept;

    /// @brief 取 timestamp 最早的帧槽；没有返回 nullptr。
    FrameSlot* EarliestFrame() noexcept;

    /// @brief 分配一个空帧槽（必要时驱逐最早帧）；失败返回 -1。
    std::int32_t AllocateFrame() noexcept;

    /// @brief 清空一个帧槽（保留包索引容量）。
    void ClearFrame(FrameSlot* frame) noexcept;

    /// @brief 丢弃帧：清槽并按 `is_reference` 维护参考链。
    void DropFrame(FrameSlot* frame) noexcept;

    /// @brief 参考链判定：关键帧可解码；显式依赖必须命中最新的已交付帧；
    ///        否则看整条链是否连续。
    bool ComputeDecodable(const FrameSlot& frame) const noexcept;

    /// @brief 交付后更新参考链状态（最新 picture_id / 链连续性）。
    void NoteDelivered(const FrameSlot& frame, bool decodable) noexcept;

    /// @brief 把帧内已收包按 seq 顺序拼到 `m_assembly`，填写视图。
    /// @return 成功 true；超 `max_frame_bytes` 或空帧 false。
    bool AssembleFrame(FrameSlot* frame, FrameJitterFrameView* out) noexcept;

    /// @brief 收到 marker 后检查「首包..末包」是否连续覆盖，是则标记 complete。
    void UpdateCompleted(FrameSlot* frame, std::int64_t now_ns) noexcept;

    /// @brief Pop/PopFlush 的共同实现。
    FramePopResult PopInternal(FrameJitterFrameView* out, std::int64_t now_ns, bool flush) noexcept;

    FrameJitterConfig m_config;          ///< 规范化后的配置。
    std::unique_ptr<FrameSlot[]> m_frames; ///< 帧表（capacity 项）。
    std::unique_ptr<std::uint8_t[]> m_pool; ///< 包池（capacity x max_packets 槽）。
    std::unique_ptr<std::uint8_t[]> m_assembly; ///< 单帧拼装缓冲（max_frame_bytes）。

    std::uint32_t m_capacity = 0;   ///< 帧槽数。
    std::uint32_t m_max_packets = 0; ///< 每帧包数上限。
    std::size_t m_slot_bytes = 0;   ///< 每包槽容量（64B 对齐）。
    std::uint32_t m_used = 0;       ///< 当前挂起帧数。
    std::int64_t m_target_delay_ns = 0; ///< 当前目标延迟。

    bool m_chain_ok = true;              ///< 参考链是否连续（无丢帧）。
    bool m_have_last_picture = false;    ///< 最新交付帧是否有 picture_id。
    std::uint16_t m_last_picture_id = 0; ///< 最新交付帧的 picture_id。
    bool m_have_next_seq = false;        ///< 是否已有「已交付/已丢弃」的 seq 锚点。
    std::uint16_t m_next_seq = 0;        ///< 下一个期望的包序号（旧包迟到判定）。
    bool m_have_last_marker = false;     ///< 上一帧 marker 是否已知（推导本帧首包）。
    std::uint16_t m_last_marker_seq = 0; ///< 上一帧末包序号。

    bool m_delivered_any = false;         ///< 是否已交付过帧（启动缓冲用）。
    bool m_seen_keyframe = false;         ///< 是否交付过关键帧（wait_for_keyframe 用）。
    FrameJitterStats m_stats; ///< 累计统计。
};

}  // namespace go2cpp::media
