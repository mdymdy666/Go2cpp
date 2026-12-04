/**
 * @file scenario_nack.cpp
 * @brief 场景 4：NACK / RTX 重传。
 *
 * 时间线（全部毫秒、确定性）：
 * ```
 *  发送端                         网络                        接收端
 *  Store(seq) ──原始包──► 丢包 8% ──► NackGenerator::OnPacket
 *                                        │ 返回缺口
 *  RtxCache::OnNack ◄── NACK(30ms) ◄── 接收端发 NACK
 *        │ EncodeRtxPacket
 *        └── RTX(30ms) ──► 丢包 10% ──► ParseRtxPacket → OnPacket(seq) 撤销缺口
 * ```
 *
 * 真实 media API：
 * - `NackGenerator::OnPacket`（`include/go2cpp/media/rtx.hpp:425`）
 * - `RtxCache::Store` / `OnNack`（`:327`）
 * - `EncodeRtxPacket` / `ParseRtxPacket`（RFC 4588 封装）
 *
 * 指标：
 * - 原始包 / 网络丢失 / NACK 请求数 / RTX 发送数 / RTX 再丢；
 * - 恢复率 = 恢复的原始包 / 丢失的原始包；
 * - 发送端缓存命中率（未命中 = 包已老化/被覆盖）。
 */
#include "scenarios.hpp"

#include "json_util.hpp"
#include "scenario_common.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "go2cpp/media/rtx.hpp"

namespace demo03 {
namespace {

/// @brief 一个 RTX 相关事件（发送端处理 NACK / 接收端收到 RTX）。
struct RtxEvent {
    std::int64_t due_ms = 0;
    std::uint16_t seq = 0;
    std::vector<std::uint8_t> wire;
};

}  // namespace

void RunNackScenario(RunContext& ctx) {
    using go2cpp::media::EncodeRtxPacket;
    using go2cpp::media::NackGenerator;
    using go2cpp::media::NackGeneratorConfig;
    using go2cpp::media::ParseRtxPacket;
    using go2cpp::media::RtxCache;
    using go2cpp::media::RtxCacheConfig;
    using go2cpp::media::RtxPacket;

    constexpr int kPackets = 600;
    constexpr int64_t kPacketIntervalMs = 2;
    const double loss_ratio = ctx.Param("loss_pct", 8.0) / 100.0;
    const double rtx_loss_ratio = ctx.Param("rtx_loss_pct", 10.0) / 100.0;
    const std::int64_t rtt_ms = static_cast<std::int64_t>(ctx.Param("rtt_ms", 60.0));
    const std::int64_t half_rtt_ms = rtt_ms / 2;
    constexpr std::uint32_t kRtxSsrc = kDemoSsrc + 1;

    NackGeneratorConfig nack_config;
    nack_config.reorder_window = 64;
    nack_config.rtt_ms = static_cast<std::uint32_t>(rtt_ms);
    nack_config.max_retries = 3;
    nack_config.max_missing = 512;
    NackGenerator nack_generator(nack_config);

    RtxCacheConfig cache_config;
    cache_config.capacity = 1024;
    cache_config.max_age_ms = 1000;
    cache_config.rtx_ssrc = kRtxSsrc;
    cache_config.rtx_payload_type = kDemoRtxPt;
    cache_config.first_rtx_seq = 1000;
    RtxCache rtx_cache(cache_config);

    ctx.Phase("发送原始包");
    std::vector<std::vector<std::uint8_t>> originals;
    originals.reserve(kPackets);
    DeterministicRng rng(0x4E41434BULL);  // "NACK"
    // 原始包是否丢失：按输入丢包率用确定性 RNG 预先决定，另在 200..209
    // 保留一次连续突发，覆盖「零散丢失 + 连续丢失」两种形态。
    std::vector<bool> lost_seqs(static_cast<std::size_t>(kPackets), false);
    {
        DeterministicRng loss_rng(0x4C4F5353ULL);  // "LOSS"
        for (int i = 0; i < kPackets; ++i) {
            lost_seqs[static_cast<std::size_t>(i)] =
                loss_rng.Chance(loss_ratio);
        }
        if (loss_ratio > 0.0) {
            for (int i = 200; i < 210 && i < kPackets; ++i) {
                lost_seqs[static_cast<std::size_t>(i)] = true;
            }
        }
    }
    std::vector<RtxEvent> nack_pending;   // 发送端尚未处理的 NACK
    std::vector<RtxEvent> rtx_in_flight;  // 接收端尚未收到的 RTX

    std::uint64_t lost_originals = 0;
    std::uint64_t nack_requests = 0;
    std::uint64_t rtx_sent = 0;
    std::uint64_t rtx_lost = 0;
    std::uint64_t recovered = 0;
    std::uint64_t cache_misses = 0;
    std::uint64_t rtx_decode_fail = 0;
    std::uint64_t rtx_bytes = 0;
    std::uint64_t payload_mismatch = 0;
    std::vector<bool> recovered_seqs(kPackets, false);
    auto mark_recovered = [&](std::uint16_t seq) {
        const std::size_t index = static_cast<std::size_t>(seq);
        if (index < recovered_seqs.size() && !recovered_seqs[index]) {
            recovered_seqs[index] = true;
            ++recovered;
        }
    };

    auto schedule_nack = [&](const std::vector<std::uint16_t>& requests, std::int64_t now_ms) {
        for (const std::uint16_t seq : requests) {
            ++nack_requests;
            RtxEvent event;
            event.due_ms = now_ms + half_rtt_ms;
            event.seq = seq;
            nack_pending.push_back(std::move(event));
        }
    };

    for (int i = 0; i < kPackets && !ctx.Cancelled(); ++i) {
        const std::int64_t now_ms = static_cast<std::int64_t>(i) * kPacketIntervalMs;
        const std::uint16_t seq = static_cast<std::uint16_t>(i);

        // 1) 发送端处理到期的 NACK：从 RtxCache 取原始包并生成 RTX。
        for (auto it = nack_pending.begin(); it != nack_pending.end();) {
            if (it->due_ms > now_ms) {
                ++it;
                continue;
            }
            const std::vector<RtxPacket> packets = rtx_cache.OnNack({it->seq}, static_cast<std::uint64_t>(now_ms));
            if (packets.empty()) {
                ++cache_misses;
                it = nack_pending.erase(it);
                continue;
            }
            for (const RtxPacket& packet : packets) {
                std::vector<std::uint8_t> wire = EncodeRtxPacket(packet);
                if (wire.empty()) {
                    ++rtx_decode_fail;
                    continue;
                }
                ++rtx_sent;
                rtx_bytes += wire.size();
                if (rng.Chance(rtx_loss_ratio)) {
                    // RTX 自己也在网络上丢了：等 NackGenerator 的 RTT 重问。
                    ++rtx_lost;
                    continue;
                }
                RtxEvent arrival;
                arrival.due_ms = now_ms + half_rtt_ms;
                arrival.seq = it->seq;
                arrival.wire = std::move(wire);
                rtx_in_flight.push_back(std::move(arrival));
            }
            it = nack_pending.erase(it);
        }

        // 2) 接收端处理到期的 RTX：解析并撤销缺口。
        for (auto it = rtx_in_flight.begin(); it != rtx_in_flight.end();) {
            if (it->due_ms > now_ms) {
                ++it;
                continue;
            }
            RtxPacket parsed;
            if (!ParseRtxPacket(it->wire.data(), it->wire.size(), &parsed)) {
                ++rtx_decode_fail;
                it = rtx_in_flight.erase(it);
                continue;
            }
            // 与发送端保存的原始包逐字节对拍，确认 RTX 还原的是同一个包。
            const std::size_t index = it->seq;
            if (index < originals.size() && parsed.original != originals[index]) {
                ++payload_mismatch;
            }
            mark_recovered(it->seq);
            const std::vector<std::uint16_t> requests = nack_generator.OnPacket(it->seq, now_ms);
            schedule_nack(requests, now_ms);
            it = rtx_in_flight.erase(it);
        }

        // 3) 原始包到达（或在网络丢失）。
        std::vector<std::uint8_t> payload;
        FillPayload(&payload, 0x3300U + static_cast<std::uint64_t>(i), 400);
        std::vector<std::uint8_t> packet =
            BuildRtpPacket(seq, static_cast<std::uint32_t>(i) * 3000U, kDemoSsrc, kDemoVideoPt,
                           (i % 6 == 5), payload);
        originals.push_back(packet);
        rtx_cache.Store(packet.data(), packet.size(), static_cast<std::uint64_t>(now_ms));

        if (lost_seqs[static_cast<std::size_t>(i)]) {
            ++lost_originals;
        } else {
            const std::vector<std::uint16_t> requests = nack_generator.OnPacket(seq, now_ms);
            schedule_nack(requests, now_ms);
        }

        if (i % 50 == 0 && lost_originals > 0) {
            const double recovery_rate =
                static_cast<double>(recovered) / static_cast<double>(lost_originals);
            ctx.Point("累计恢复率", "%", "#34d399", i, recovery_rate * 100.0);
            ctx.Point("累计 NACK", "个", "#f472b6", i, static_cast<double>(nack_requests));
            ctx.Metric("lost", "网络丢失", std::to_string(lost_originals), "包");
            ctx.Metric("recovered", "已恢复", std::to_string(recovered), "包");
            ctx.Metric("recovery_rate", "恢复率", FormatPercent(recovery_rate), "",
                       "已恢复 / 丢失");
            ctx.Metric("nack", "NACK 请求", std::to_string(nack_requests), "个");
            ctx.Metric("rtx_sent", "RTX 发送", std::to_string(rtx_sent), "包");
            ctx.Metric("cache_miss", "缓存未命中", std::to_string(cache_misses), "次");
        }
    }

    // 收尾：把剩余 RTX / NACK 事件正向推进到时间线末尾再处理（重传可能还在路上）。
    const std::int64_t drain_end_ms =
        static_cast<std::int64_t>(kPackets) * kPacketIntervalMs + rtt_ms * 6;
    for (std::int64_t now_ms = static_cast<std::int64_t>(kPackets) * kPacketIntervalMs;
         now_ms <= drain_end_ms; ++now_ms) {
        for (auto it = nack_pending.begin(); it != nack_pending.end();) {
            if (it->due_ms > now_ms) {
                ++it;
                continue;
            }
            const std::vector<RtxPacket> packets =
                rtx_cache.OnNack({it->seq}, static_cast<std::uint64_t>(now_ms));
            if (packets.empty()) {
                ++cache_misses;
                it = nack_pending.erase(it);
                continue;
            }
            for (const RtxPacket& packet : packets) {
                std::vector<std::uint8_t> wire = EncodeRtxPacket(packet);
                if (wire.empty()) {
                    ++rtx_decode_fail;
                    continue;
                }
                ++rtx_sent;
                rtx_bytes += wire.size();
                if (rng.Chance(rtx_loss_ratio)) {
                    ++rtx_lost;
                    continue;
                }
                RtxEvent arrival;
                arrival.due_ms = now_ms + half_rtt_ms;
                arrival.seq = it->seq;
                arrival.wire = std::move(wire);
                rtx_in_flight.push_back(std::move(arrival));
            }
            it = nack_pending.erase(it);
        }
        for (auto it = rtx_in_flight.begin(); it != rtx_in_flight.end();) {
            if (it->due_ms > now_ms) {
                ++it;
                continue;
            }
            RtxPacket parsed;
            if (!ParseRtxPacket(it->wire.data(), it->wire.size(), &parsed)) {
                ++rtx_decode_fail;
            } else {
                mark_recovered(it->seq);
                const std::size_t index = it->seq;
                if (index < originals.size() && parsed.original != originals[index]) {
                    ++payload_mismatch;
                }
                const std::vector<std::uint16_t> requests =
                    nack_generator.OnPacket(it->seq, static_cast<std::uint64_t>(now_ms));
                schedule_nack(requests, now_ms);
            }
            it = rtx_in_flight.erase(it);
        }
        if (nack_pending.empty() && rtx_in_flight.empty()) {
            break;
        }
    }

    const double recovery_rate =
        lost_originals > 0 ? static_cast<double>(recovered) / static_cast<double>(lost_originals)
                           : 1.0;
    const std::uint64_t final_missing = nack_generator.missing_count();
    const std::size_t cache_size = rtx_cache.size();

    ctx.Metric("sent", "原始包", std::to_string(kPackets), "包");
    ctx.Metric("lost", "网络丢失", std::to_string(lost_originals), "包",
               FormatPercent(loss_ratio) + " 丢包 + 10 包突发");
    ctx.Metric("nack", "NACK 请求", std::to_string(nack_requests), "个", "含重试");
    ctx.Metric("rtx_sent", "RTX 发送", std::to_string(rtx_sent), "包");
    ctx.Metric("rtx_lost", "RTX 再丢", std::to_string(rtx_lost), "包",
               FormatPercent(rtx_loss_ratio) + " 二次损失");
    ctx.Metric("recovered", "恢复成功", std::to_string(recovered), "包");
    ctx.Metric("recovery_rate", "恢复率", FormatPercent(recovery_rate), "",
               "recovered / lost_originals");
    ctx.Metric("rtx_bytes", "RTX 字节", std::to_string(rtx_bytes), "B");
    ctx.Metric("cache_miss", "缓存未命中", std::to_string(cache_misses), "次",
               "容量/老化淘汰");
    ctx.Metric("cache_size", "缓存条目", std::to_string(cache_size), "条");
    ctx.Metric("final_missing", "最终缺口", std::to_string(final_missing), "个",
               "NackGenerator 缺失表");
    ctx.Metric("decode_fail", "RTX 解析失败", std::to_string(rtx_decode_fail), "次");
    ctx.Metric("payload_mismatch", "内容不一致", std::to_string(payload_mismatch), "次",
               "RTX 还原包与原始包对比");

    ctx.Point("累计恢复率", "%", "#34d399", kPackets, recovery_rate * 100.0);
    ctx.Point("累计 NACK", "个", "#f472b6", kPackets, static_cast<double>(nack_requests));

    ctx.Log("info", "原始 " + std::to_string(kPackets) + " 包，网络丢 " +
                        std::to_string(lost_originals) + "，NACK " +
                        std::to_string(nack_requests) + " 次，RTX 发 " +
                        std::to_string(rtx_sent) + "（再丢 " + std::to_string(rtx_lost) + "）");
    ctx.Log("ok", "恢复 " + std::to_string(recovered) + " 包，恢复率 " +
                      FormatPercent(recovery_rate) + "，最终缺口 " +
                      std::to_string(final_missing));

    if (payload_mismatch != 0) {
        ctx.slot->Fail("RTX 还原内容与原始包不一致 " + std::to_string(payload_mismatch) + " 次");
        return;
    }
    if (recovery_rate < 0.80) {
        ctx.slot->Fail("NACK 恢复率过低: " + FormatPercent(recovery_rate));
        return;
    }
    ctx.slot->Finish(std::to_string(kPackets) + " 包丢 " + std::to_string(lost_originals) +
                     "，NACK " +
                     std::to_string(nack_requests) + " 次，RTX " +
                     std::to_string(rtx_sent) + " 包（再丢 " +
                     std::to_string(rtx_lost) + "），恢复率 " +
                     FormatPercent(recovery_rate) + "，最终缺口 " +
                     std::to_string(final_missing));
}

}  // namespace demo03
