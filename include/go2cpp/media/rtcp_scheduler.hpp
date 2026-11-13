/**
 * @file rtcp_scheduler.hpp
 * @brief RTCP 驱动的 RTT 估计（SR/RR 的 `LSR`/`DLSR`）与 NACK 重传调度：
 *        `RttEstimator` + `NackScheduler`（RTT/2 重传等待、RTT 内不重复请求）。
 *
 * ## 为什么存在
 * G7 的 RTCP 复合包能编码/解析 SR/RR，但「RTT 是多少」还没有代码；G5 的
 * `NackGenerator` 能按固定 `rtt_ms` 产生 NACK，但 RTT 是静态配置、也没有
 * 「NACK 已发出、等多久算重传失败」的估计。`08-gap-plan.md` G9 的要求是：
 * 「重问间隔 = max(RTT, 100ms)」「RTT 由 RR 的 LSR/DLSR 驱动」。
 * 本文件把这两件事接到一起，同时**不重复实现** NACK 的 per-seq 限速：
 * - `RttEstimator`：从 RR 报告块算 RTT，按 RFC 3550 附录 A.3 的
 *   `SRTT = 7/8*SRTT + 1/8*RTT` 平滑；
 * - `NackScheduler`：内嵌 G5 的 `NackGenerator`（PID/BLP 生成与「同 seq 每
 *   `rtt_ms` 最多一次」的限速完全由它负责），只增加三件事：
 *   ① 把平滑 RTT 注入 `NackGenerator`（缺失表为空时重建，避免丢状态）；
 *   ② 按 `RTT/2` 给出「重传等待窗」`RetransmitWaitMs()` 与超时查询
 *      `ExpiredWaits()`（估计重传该到了）；
 *   ③ 把 NACK seq 列表编码成 RTCP 复合包块（委托 `EncodeNackRtcp`）。
 *
 * ## 标准依据
 * - RFC 3550 §6.4.1：SR/RR 的 `LSR` 是最近 SR 的 NTP 中间 32 位，`DLSR` 是
 *   「收到 SR → 发出 RR」的延迟（1/65536 秒）；
 * - RFC 3550 §6.4.1（RTT 计算）：`RTT = (now - LSR - DLSR)`，单位为 1/65536 秒；
 * - RFC 3550 附录 A.3：`srtt = (7/8) * srtt + (1/8) * rtt`；
 * - RFC 4585 §6.2.1：Generic NACK（复用 `rtx.hpp`，本文件不实现 BLP）；
 * - `08-gap-plan.md` G9：同一 seq 的重问间隔由 RTT 驱动、10 次上限；本项目把
 *   限速交给 `NackGenerator`（默认 rtt_ms=100，收到 RR 后由平滑 RTT 驱动），
 *   本文件只做 RTT 估计与 RTT/2 等待窗。
 *
 * ## 本轮边界（如实）
 * - 不实现 RFC 3550 §6.3.2 的 RTCP 发送间隔/带宽分配；
 * - 不实现 RTTVAR/抖动平滑（只做 SRTT；NACK 退避的指数项由
 *   `NackGenerator` 的 `max_retries` 上限兜底，不额外加 backoff）；
 * - `NackScheduler` 不拥有 socket/时钟：所有时间由调用方以毫秒传入，
 *   与仓库现有「pump tick 驱动」一致（G9 明确不引入 TaskQueue）；
 * - `UpdateRtt` 在「缺失表非空」时只更新等待窗，`NackGenerator` 的限速间隔
 *   要等缺失清空后重建才生效（避免重建丢失缺失状态）——文档与测试都按此语义。
 *
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include "go2cpp/media/rtcp_packet.hpp"
#include "go2cpp/media/rtx.hpp"

namespace go2cpp::media {

/// @brief RTT 的合理上限（60 秒，单位 1/65536 秒）；超过视为无效样本。
inline constexpr std::uint32_t kRtcpMaxRttUnits = 60U * 65536U;

/// @brief 1 秒的 1/65536 秒单位数（NTP 定点换算用）。
inline constexpr std::uint32_t kRtcpNtpUnitsPerSecond = 65536;

/**
 * @brief 从 SR/RR 的 `LSR`/`DLSR` 估计 RTT 的平滑器（RFC 3550 §6.4.1 / 附录 A.3）。
 *
 * @details 使用方式（发送端）：
 * 1. 每次发出 SR 时调用 `RecordSentSenderReport`，返回的 LSR 供本端日后
 *    填写 RR（对端会把它回显在 RR 的 `last_sr` 里）；
 * 2. 收到对端 RR 的每个报告块时调用 `OnReportBlock(block, now_ntp_sec, now_ntp_frac)`；
 * 3. 用 `rtt_ms()`（平滑值）喂给 `NackScheduler::UpdateRtt`。
 *
 *          线程约束：**非线程安全**；由 RTCP 处理线程独占（与
 *          `NackGenerator` 相同）。不读时钟，NTP 时间由调用方传入。
 */
class RttEstimator {
  public:
    /**
     * @brief 构造。
     * @param initial_rtt_ms [in] 尚无样本时 `rtt_ms()` 返回的默认值（毫秒）；
     *        典型 100（与 libwebrtc `kDefaultRttMs` 一致）。0 合法（表示未知）。
     */
    explicit RttEstimator(std::uint32_t initial_rtt_ms = 100) noexcept;

    /// @brief 清空全部样本并重设默认 RTT（切换 SSRC/重连时调用）。
    void Reset(std::uint32_t initial_rtt_ms = 100) noexcept;

    /**
     * @brief 记录一次**本端发出**的 SR，返回它的 LSR（NTP 中间 32 位）。
     *
     * @param ntp_seconds [in] SR 的 NTP 秒（高 32 位）。
     * @param ntp_fractions [in] SR 的 NTP 小数（低 32 位）。
     * @return LSR = `(seconds & 0xFFFF) << 16 | (fractions >> 16)`；
     *         调用方应把它写进本端 RR 的 `last_sr`（本端作为接收者报告对端时）
     *         或仅用于记录（本端作为发送者时）。
     */
    std::uint32_t RecordSentSenderReport(std::uint32_t ntp_seconds,
                                         std::uint32_t ntp_fractions) noexcept;

    /// @brief 最近一次 `RecordSentSenderReport` 的 LSR；没有时返回 0。
    std::uint32_t last_sr_lsr() const noexcept { return last_sr_lsr_; }

    /// @brief 取 NTP 时间的中间 32 位（LSR 的编码规则）。
    static constexpr std::uint32_t MakeLsSr(std::uint32_t ntp_seconds,
                                            std::uint32_t ntp_fractions) noexcept {
        return RtcpMiddleNtp(ntp_seconds, ntp_fractions);
    }

    /**
     * @brief 计算 DLSR：从「收到对端 SR」到「发出本端 RR」的延迟。
     *
     * @param now_ms [in] 当前时间（毫秒）。
     * @param last_sr_ms [in] 收到对端 SR 的时间（毫秒）；晚于 `now_ms` 时按 0 处理。
     * @return DLSR，单位 1/65536 秒；超过 32 位时饱和到 `UINT32_MAX`。
     */
    static std::uint32_t MakeDlsr(std::uint64_t now_ms, std::uint64_t last_sr_ms) noexcept;

    /**
     * @brief 用一个 RR 报告块更新 RTT 估计。
     *
     * @param block [in] 收到的报告块；`last_sr == 0` 表示对端还没收到本端 SR，
     *        直接返回 false（不是错误，只是暂无样本）。
     * @param now_ntp_seconds [in] 当前 NTP 秒。
     * @param now_ntp_fractions [in] 当前 NTP 小数。
     * @param rtt_ms [out] 可选。成功时写入**本次** RTT（毫秒，四舍五入）；
     *        失败时保持原值。可为 nullptr。
     *
     * @return
     * - true：RTT 有效（`0 < rtt <= 60s`）并已并入 SRTT；
     * - false：`last_sr == 0`、RTT 为 0 或超过 60 秒（异常值不污染估计）。
     *   调用方**不要**把 false 当错误处理，直接用上一次的 `rtt_ms()`。
     *
     * ## 定位
     * RTT 估计的唯一入口。若把 `DLSR` 当成 RTT、或忘了减 `DLSR`，估计值会
     * 系统性偏大（等于 RTT + 对端报告延迟），NACK 重问会过慢、恢复延迟翻倍。
     *
     * ## 步骤
     * step1. `last_sr == 0` → 无样本；
     * step2. `now_middle = MakeLsSr(now)`；
     * step3. `rtt_units = now_middle - last_sr - delay_since_last_sr`（32 位模运算）；
     * step4. 范围校验（0 与 >60s 拒绝），按 7/8 权重更新 SRTT；
     * step5. 换算毫秒（四舍五入）并写出参。
     *
     * ## 并发/失败语义
     * - 非线程安全（见类注释）；
     * - 失败时 SRTT/样本数保持不变（不部分更新）；
     * - 不变量：`rtt_ms()` 在无样本时等于构造时的 `initial_rtt_ms`。
     */
    bool OnReportBlock(const RtcpReportBlock& block, std::uint32_t now_ntp_seconds,
                       std::uint32_t now_ntp_fractions, std::uint32_t* rtt_ms = nullptr) noexcept;

    /// @brief 平滑 RTT（毫秒，四舍五入）；无样本时为构造时的默认值。
    std::uint32_t rtt_ms() const noexcept;

    /// @brief 平滑 RTT 的定点值（单位 1/65536 秒）；无样本时为 0。
    std::uint32_t srtt_units() const noexcept { return srtt_units_; }

    /// @brief 最近一次有效样本的 RTT（毫秒）；无样本时为 0。
    std::uint32_t last_rtt_ms() const noexcept;

    /// @brief 已接受的有效样本数。
    std::uint32_t sample_count() const noexcept { return samples_; }

  private:
    std::uint32_t initial_rtt_ms_{100};  ///< 无样本时的默认值。
    std::uint32_t srtt_units_{0};        ///< 平滑 RTT（1/65536 秒）。
    std::uint32_t last_rtt_units_{0};    ///< 最近样本（1/65536 秒）。
    std::uint32_t samples_{0};           ///< 有效样本数。
    std::uint32_t last_sr_lsr_{0};       ///< 最近发出 SR 的 LSR。
};

/// @brief `NackScheduler` 的配置。
struct NackSchedulerConfig {
    /// @brief 初始 RTT（毫秒）；`NackGenerator` 的 per-seq 限速初始值。
    std::uint32_t initial_rtt_ms = 100;
    /// @brief RTT 下限（毫秒）；`UpdateRtt` 会钳制到这里。
    std::uint32_t min_rtt_ms = 20;
    /// @brief RTT 上限（毫秒）；`UpdateRtt` 会钳制到这里。
    std::uint32_t max_rtt_ms = 5000;
    /// @brief 重排窗口（透传 `NackGenerator`）。
    std::uint16_t reorder_window = 128;
    /// @brief 同一 seq 最大请求次数（透传 `NackGenerator`）。
    std::uint8_t max_retries = 10;
    /// @brief 缺失表上限（透传 `NackGenerator`）。
    std::size_t max_missing = 512;
};

/**
 * @brief 接收端的 NACK 调度器：RTT 驱动的「何时发、等多久、何时算失败」。
 *
 * @details 状态机（与 G5 `NackGenerator` 配合，**不重复实现限速**）：
 * - `OnPacket(seq, now)`：把到达序号交给内部 `NackGenerator`，返回本轮应请求
 *   的 seq；「同一 seq 在 `rtt_ms` 内最多一次」由 `NackGenerator` 保证；
 * - `UpdateRtt(rtt)`：注入从 `RttEstimator` 得到的平滑 RTT；缺失表为空时
 *   立即重建 `NackGenerator` 使限速跟随，缺失非空时只更新等待窗（不丢状态）；
 * - `RetransmitWaitMs()`：重传等待 = `RTT / 2`（下限 1ms）——`last_request_ms`
 *   之后超过该值仍未收到，可在 `ExpiredWaits()` 里看到；
 * - `BuildNackCompound`：把 seq 列表编码成 RTCP NACK 块，供复合包使用。
 *
 *          线程约束：**非线程安全**；由接收线程独占。不读时钟（`now_ms` 由
 *          调用方的 pump tick 传入）。
 */
class NackScheduler {
  public:
    /**
     * @brief 构造。
     * @param config [in] RTT 初值/钳制范围与 `NackGenerator` 透传参数。
     */
    explicit NackScheduler(NackSchedulerConfig config = {});

    /**
     * @brief 登记一个到达的媒体包序号，返回本轮应发送的 NACK seq。
     *
     * @param seq [in] 刚到达的 RTP 包序号（16 位，允许 65535→0 回绕）。
     * @param now_ms [in] 当前时间（毫秒，单调时钟）。
     *
     * @return 本轮需要请求的 seq；语义与 `NackGenerator::OnPacket` 完全一致，
     *         空表示无需发送。调用方**不要**对返回值再次去重/限速。
     *
     * ## 定位
     * NACK 调度的唯一入口。把「产生请求」与「限速」都留给 G5 的
     * `NackGenerator`，本函数只维护 RTT/2 等待窗所需的请求时刻。
     *
     * ## 步骤
     * step1. 转发 `NackGenerator::OnPacket`；
     * step2. 该 seq 已到达 → 撤销等待记录；
     * step3. 对返回的请求更新「首次/最近请求时刻」；
     * step4. 若缺失表已清空且有待应用的 RTT，重建生成器。
     *
     * ## 并发/失败语义
     * - 非线程安全；分配失败按异常传播（等待表可能已更新）；
     * - 不变量：返回列表来自 `NackGenerator`（未被本类增删）。
     */
    std::vector<std::uint16_t> OnPacket(std::uint16_t seq, std::uint64_t now_ms);

    /**
     * @brief 注入新的 RTT 估计（通常来自 `RttEstimator::rtt_ms()`）。
     *
     * @param rtt_ms [in] 平滑 RTT（毫秒）；钳制到 `[min_rtt_ms, max_rtt_ms]`。
     *
     * ## 语义
     * - `RetransmitWaitMs()` 立即使用新值；
     * - 内部 `NackGenerator` 的 per-seq 限速**只在缺失表为空时**重建生效：
     *   缺失非空时重建会丢失「哪些 seq 已请求几次」的状态，反而制造重复请求；
     * - 相同值重复调用是 no-op。
     */
    void UpdateRtt(std::uint32_t rtt_ms) noexcept;

    /// @brief 当前 RTT（毫秒，已钳制）。
    std::uint32_t rtt_ms() const noexcept { return rtt_ms_; }

    /// @brief 重传等待窗（毫秒）= `max(1, RTT / 2)`。
    std::uint32_t RetransmitWaitMs() const noexcept;

    /**
     * @brief 查询「已发 NACK、等待超过 RTT/2 仍未收到」的 seq。
     *
     * @param now_ms [in] 当前时间（毫秒）。
     * @return 按 16 位 seq 升序（`std::map` 顺序）的 seq 列表；空表示没有超时。
     *         这些 seq 仍在 `NackGenerator` 的缺失表里（已恢复的不会出现）。
     *
     * @note 这是**估计**，用于统计/触发上层策略；不要据此直接重传——
     *       重传请求仍必须走 `OnPacket` 的返回列表（否则绕过限速）。
     */
    std::vector<std::uint16_t> ExpiredWaits(std::uint64_t now_ms) const;

    /**
     * @brief 把 NACK seq 列表编码成一个 RTCP NACK 块（PT=205、FMT=1）。
     *
     * @param sender_ssrc [in] 本端 SSRC。
     * @param media_ssrc [in] 请求重传的媒体 SSRC。
     * @param seqs [in] 丢失序号（允许乱序/重复，由 `EncodeNack` 归一化）。
     * @return 单块字节；可直接作为复合包成员。语义同 `EncodeNackRtcp`。
     */
    std::vector<std::uint8_t> BuildNackCompound(std::uint32_t sender_ssrc,
                                                std::uint32_t media_ssrc,
                                                const std::vector<std::uint16_t>& seqs) const;

    /// @brief 撤销某 seq 的等待记录并通知 `NackGenerator`（FEC 恢复/上层取消）。
    void Cancel(std::uint16_t seq) noexcept;

    /// @brief 某 seq 当前是否仍在缺失表中。
    bool IsMissing(std::uint16_t seq) const noexcept;

    /// @brief 缺失表条目数（转发 `NackGenerator`）。
    std::size_t missing_count() const noexcept;

    /// @brief 当前跟踪的「等待重传」条目数（`ExpiredWaits` 的候选集）。
    std::size_t wait_count() const noexcept { return waits_.size(); }

    /// @brief 内部 `NackGenerator` 当前使用的配置（测试/诊断用）。
    const NackGeneratorConfig& generator_config() const noexcept { return generator_config_; }

    /// @brief 重置全部状态（缺失表、等待表）；保留 RTT 设置。
    void Reset() noexcept;

  private:
    struct WaitInfo {
        std::uint64_t first_request_ms = 0;  ///< 首次请求时刻。
        std::uint64_t last_request_ms = 0;   ///< 最近请求时刻。
    };

    /// @brief 把有效 RTT 写进 generator_config_ 并重建（仅在缺失为空时调用）。
    void RebuildGeneratorIfIdle() noexcept;

    NackSchedulerConfig config_;        ///< 钳制范围与透传参数。
    NackGeneratorConfig generator_config_;  ///< 实际交给 NackGenerator 的配置。
    NackGenerator generator_;           ///< G5 的 NACK 生成器（唯一限速来源）。
    std::uint32_t rtt_ms_{100};         ///< 当前平滑 RTT（毫秒）。
    std::uint32_t pending_rtt_ms_{0};   ///< 待应用的 RTT；0 = 无。
    std::map<std::uint16_t, WaitInfo> waits_;  ///< 等待重传的 seq。
};

}  // namespace go2cpp::media
