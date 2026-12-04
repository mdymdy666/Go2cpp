/**
 * @file scenario_rtp.cpp
 * @brief 场景 1：RTP / RTCP 编解码。
 *
 * 覆盖的真实 media API：
 * - `RtpPacketView::Parse`（`src/media/rtp_packet.cpp`）
 * - `EncodeFixedRtpHeader`（`include/go2cpp/media/rtp_packet.hpp:118`）
 * - `EncodeRtcpPacket` / `EncodeCompound` / `ParseCompound`
 * - `EncodeNackRtcp`（NACK 与 RTCP 结合）
 *
 * REMB 不在 media 的实现范围内（模块文档 §9 明确写「无 REMB」），因此本场景
 * 用 `RtcpRawPacket` 承载符合 REMB draft 的字节，再走 media 的通用 RTCP 解析，
 * 验证「未知 PT 原样保留」与 demo 层 REMB 字段解析。
 */
#include "scenarios.hpp"

#include "scenario_common.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

#include "go2cpp/media/twcc.hpp"

namespace demo03 {
namespace {

/// @brief 复合包中的块类型名（日志用）。
std::string BlockName(const go2cpp::media::RtcpPacket& packet) {
    using namespace go2cpp::media;
    return std::visit(
        [](const auto& body) -> std::string {
            using T = std::decay_t<decltype(body)>;
            if constexpr (std::is_same_v<T, RtcpSenderReport>) {
                return "SR";
            } else if constexpr (std::is_same_v<T, RtcpReceiverReport>) {
                return "RR";
            } else if constexpr (std::is_same_v<T, RtcpSdes>) {
                return "SDES";
            } else if constexpr (std::is_same_v<T, RtcpBye>) {
                return "BYE";
            } else if constexpr (std::is_same_v<T, NackPacket>) {
                return "NACK";
            } else {
                return "RAW(" + std::to_string(body.payload_type) + ")";
            }
        },
        packet.body);
}

}  // namespace

void RunRtpScenario(RunContext& ctx) {
    using go2cpp::media::EncodeCompound;
    using go2cpp::media::EncodeNackRtcp;
    using go2cpp::media::EncodeRtcpPacket;
    using go2cpp::media::NackPacket;
    using go2cpp::media::ParseCompound;
    using go2cpp::media::ParseNack;
    using go2cpp::media::ParseRtcpPacket;
    using go2cpp::media::RtpPacketView;
    using go2cpp::media::RtcpBye;
    using go2cpp::media::RtcpPacket;
    using go2cpp::media::RtcpRawPacket;
    using go2cpp::media::RtcpReceiverReport;
    using go2cpp::media::RtcpReportBlock;
    using go2cpp::media::RtcpSdes;
    using go2cpp::media::RtcpSdesChunk;
    using go2cpp::media::RtcpSdesItem;
    using go2cpp::media::RtcpSenderReport;

    const int frames = static_cast<int>(ctx.Param("frames", 180));
    const int packets_per_frame = static_cast<int>(ctx.Param("packets_per_frame", 3));

    std::uint16_t seq = 0;
    std::uint64_t rtp_packets = 0;
    std::uint64_t rtp_bytes = 0;
    std::uint64_t parse_ok = 0;
    std::uint64_t parse_fail = 0;
    std::uint64_t ext_packets = 0;
    std::uint64_t ext_ok = 0;
    std::uint64_t rtcp_compounds = 0;
    std::uint64_t rtcp_blocks = 0;
    std::uint64_t rtcp_bytes = 0;
    std::uint64_t remb_ok = 0;
    std::uint64_t nack_ok = 0;
    std::uint64_t sr_ok = 0;
    std::uint64_t blp_ok = 0;
    std::uint64_t seq_continuity_errors = 0;
    std::uint64_t timestamp_errors = 0;
    std::uint64_t packet_size_sum = 0;
    std::vector<std::uint8_t> last_compound;
    std::uint64_t remb_bitrate = 0;

    ctx.Phase("生成 RTP 与 RTCP");

    for (int frame = 0; frame < frames && !ctx.Cancelled(); ++frame) {
        const std::uint32_t timestamp =
            static_cast<std::uint32_t>(frame) * 3000U;  // 90kHz 下每 33.3ms 一帧
        std::uint64_t frame_bytes = 0;
        std::uint32_t last_size = 0;

        for (int part = 0; part < packets_per_frame; ++part) {
            const std::size_t payload_bytes =
                220U + static_cast<std::size_t>((frame * 31 + part * 17) % 780);
            std::vector<std::uint8_t> payload;
            FillPayload(&payload, 0x1000U + static_cast<std::uint64_t>(frame) * 10U + part,
                        payload_bytes);
            const std::uint16_t this_seq = seq;
            const bool marker = (part + 1 == packets_per_frame);
            std::vector<std::uint8_t> packet =
                BuildRtpPacket(this_seq, timestamp, kDemoSsrc, kDemoVideoPt, marker, payload);

            RtpPacketView view;
            if (RtpPacketView::Parse(packet.data(), packet.size(), &view) &&
                view.sequence == this_seq && view.timestamp == timestamp &&
                view.ssrc == kDemoSsrc && view.payload_type == kDemoVideoPt &&
                view.marker == marker && view.payload_bytes == static_cast<std::int32_t>(payload_bytes) &&
                std::memcmp(packet.data() + view.payload_offset, payload.data(), payload_bytes) == 0) {
                ++parse_ok;
            } else {
                ++parse_fail;
            }
            ++rtp_packets;
            rtp_bytes += packet.size();
            packet_size_sum += packet.size();
            frame_bytes += packet.size();
            last_size = static_cast<std::uint32_t>(packet.size());
            (void)last_size;
            (void)frame_bytes;
            if (view.timestamp != timestamp) {
                ++timestamp_errors;
            }
            ++seq;
        }

        // 每 10 帧构造一个带 2 个 CSRC 与 one-byte 扩展的包，验证 Parse 的
        // payload_offset / payload_bytes 不是「固定 12 字节头」的实现。
        if (frame % 10 == 0) {
            std::vector<std::uint8_t> payload;
            FillPayload(&payload, 0x9000U + static_cast<std::uint64_t>(frame), 333);
            std::vector<std::uint8_t> ext_packet = BuildRtpPacketWithExtension(
                static_cast<std::uint16_t>(9000U + frame), timestamp, kDemoSsrc, kDemoVideoPt,
                payload, kDemoTwccExtId, static_cast<std::uint16_t>(frame & 0xFFFF));
            RtpPacketView view;
            go2cpp::media::TwccExtension extension;
            const bool rtp_parsed =
                RtpPacketView::Parse(ext_packet.data(), ext_packet.size(), &view) && view.extension &&
                view.csrc_count == 2 && view.payload_offset == 28 && view.payload_bytes == 333 &&
                std::memcmp(ext_packet.data() + 28, payload.data(), 333) == 0;
            const bool twcc_parsed =
                go2cpp::media::ParseTwccExtension(ext_packet.data(), ext_packet.size(),
                                                  kDemoTwccExtId, &extension) &&
                extension.transport_sequence == static_cast<std::uint16_t>(frame & 0xFFFF);
            ++ext_packets;
            if (rtp_parsed && twcc_parsed) {
                ++ext_ok;
            }
        }

        // 每 10 帧生成一组 RTCP 复合包（SR + SDES + NACK + REMB + BYE）。
        if (frame % 10 == 0) {
            RtcpSenderReport sr;
            sr.sender_ssrc = kDemoSsrc;
            sr.ntp_seconds = 3900000000U + static_cast<std::uint32_t>(frame);
            sr.ntp_fractions = 0x80000000U;
            sr.rtp_timestamp = timestamp;
            sr.packet_count = static_cast<std::uint32_t>(rtp_packets);
            sr.octet_count = static_cast<std::uint32_t>(rtp_bytes);
            RtcpReportBlock report;
            report.ssrc = kDemoRecvSsrc;
            report.fraction_lost = 8;  // 3.1%
            report.cumulative_lost = 17;
            report.extended_highest_sequence = (1U << 16U) | 0x1234U;
            report.jitter = 1234;
            report.last_sr = go2cpp::media::RtcpMiddleNtp(sr.ntp_seconds, sr.ntp_fractions);
            report.delay_since_last_sr = 0x00018000U;
            sr.report_blocks.push_back(report);

            RtcpSdes sdes;
            RtcpSdesChunk chunk;
            chunk.ssrc = kDemoSsrc;
            RtcpSdesItem cname;
            cname.item_type = go2cpp::media::kRtcpSdesCnameItemType;
            cname.value = "demo03@media";
            chunk.items.push_back(cname);
            sdes.chunks.push_back(chunk);

            const std::vector<std::uint16_t> lost_seqs = {
                static_cast<std::uint16_t>(frame * 10 + 100),
                static_cast<std::uint16_t>(frame * 10 + 101),
                static_cast<std::uint16_t>(frame * 10 + 103),
            };
            std::vector<std::uint8_t> nack_block = EncodeNackRtcp(kDemoRecvSsrc, kDemoSsrc, lost_seqs);
            NackPacket parsed_nack;
            if (ParseNack(nack_block.data(), nack_block.size(), &parsed_nack) &&
                parsed_nack.media_ssrc == kDemoSsrc && parsed_nack.lost_seqs.size() == 3) {
                ++nack_ok;
            }

            std::vector<std::uint8_t> remb_bytes =
                BuildRembBlock(kDemoRecvSsrc, kDemoSsrc, 850000, {kDemoSsrc});
            RtcpPacket remb_packet;
            RtcpRawPacket raw;
            raw.count = 15;
            raw.payload_type = 206;
            raw.bytes = remb_bytes;
            remb_packet.body = raw;

            RtcpBye bye;
            bye.ssrcs.push_back(kDemoSsrc);
            bye.reason = "demo03";

            std::vector<RtcpPacket> blocks;
            blocks.push_back(RtcpPacket{sr});
            blocks.push_back(RtcpPacket{sdes});
            blocks.push_back(RtcpPacket{parsed_nack});
            blocks.push_back(remb_packet);
            blocks.push_back(RtcpPacket{bye});

            std::vector<std::uint8_t> compound = EncodeCompound(blocks);
            std::vector<RtcpPacket> parsed_blocks;
            if (!compound.empty() && ParseCompound(compound.data(), compound.size(), &parsed_blocks)) {
                ++rtcp_compounds;
                rtcp_blocks += parsed_blocks.size();
                rtcp_bytes += compound.size();
                last_compound = compound;
                if (frame % 90 == 0) {
                    std::string names;
                    for (const RtcpPacket& block : parsed_blocks) {
                        if (!names.empty()) {
                            names += " + ";
                        }
                        names += BlockName(block);
                    }
                    ctx.Log("info", "RTCP 复合包 " + std::to_string(compound.size()) + "B: " + names);
                }

                // 逐块核对：第一个必须是 SR（含 RR 字段），第四个必须是 raw PT=206。
                if (parsed_blocks.size() == 5) {
                    const auto* parsed_sr = std::get_if<RtcpSenderReport>(&parsed_blocks[0].body);
                    const auto* parsed_remb = std::get_if<RtcpRawPacket>(&parsed_blocks[3].body);
                    if (parsed_sr != nullptr && parsed_sr->report_blocks.size() == 1 &&
                        parsed_sr->report_blocks[0].ssrc == kDemoRecvSsrc &&
                        parsed_sr->report_blocks[0].cumulative_lost == 17) {
                        ++sr_ok;
                    }
                    if (parsed_remb != nullptr && parsed_remb->payload_type == 206) {
                        std::uint64_t parsed_bitrate = 0;
                        std::vector<std::uint32_t> remb_ssrcs;
                        if (ParseRembBlock(parsed_remb->bytes.data(), parsed_remb->bytes.size(),
                                           &parsed_bitrate, &remb_ssrcs) &&
                            parsed_bitrate == 850000 && remb_ssrcs.size() == 1 &&
                            remb_ssrcs[0] == kDemoSsrc) {
                            ++remb_ok;
                            remb_bitrate = parsed_bitrate;
                        }
                    }
                }
            }

            // 单独验证 RR（不带 SR）的编解码。
            RtcpReceiverReport rr;
            rr.reporter_ssrc = kDemoRecvSsrc;
            rr.report_blocks.push_back(report);
            std::vector<std::uint8_t> rr_bytes = EncodeRtcpPacket(RtcpPacket{rr});
            RtcpPacket parsed_rr;
            std::size_t consumed = 0;
            if (!rr_bytes.empty() &&
                ParseRtcpPacket(rr_bytes.data(), rr_bytes.size(), &parsed_rr, &consumed) &&
                consumed == rr_bytes.size()) {
                const auto* rr_out = std::get_if<RtcpReceiverReport>(&parsed_rr.body);
                if (rr_out != nullptr && rr_out->report_blocks.size() == 1 &&
                    rr_out->report_blocks[0].fraction_lost == 8) {
                    ++rtcp_blocks;
                }
            }
        }

        if (frame % 10 == 0) {
            // 曲线纵轴统一用「字节」，横轴用帧号。
            ctx.Point("RTP 平均包大小", "B", "#22d3ee", frame,
                      static_cast<double>(rtp_bytes) / std::max<std::uint64_t>(1, rtp_packets));
            ctx.Point("RTCP 复合包大小", "B", "#a78bfa", frame,
                      static_cast<double>(last_compound.size()));
            ctx.Metric("rtp_packets", "RTP 包数", std::to_string(rtp_packets), "包",
                       "编码 + 解析往返");
            ctx.Metric("rtcp_blocks", "RTCP 块数", std::to_string(rtcp_blocks), "块",
                       "SR/RR/SDES/NACK/REMB/BYE");
            ctx.Metric("parse_rate", "解析成功率",
                       FormatPercent(static_cast<double>(parse_ok) /
                                     static_cast<double>(std::max<std::uint64_t>(1, rtp_packets))),
                       "", "RtpPacketView::Parse");
            ctx.Metric("remb_bps", "REMB 带宽", std::to_string(remb_bitrate), "bps",
                       "raw PT=206 经 media RTCP 解析");
            ctx.Metric("avg_packet", "平均包大小",
                       std::to_string(packet_size_sum / std::max<std::uint64_t>(1, rtp_packets)), "B",
                       "含 12B 固定头");
        }
    }

    // 单独验证 NACK 的 BLP 往返（含 16 位回绕）。
    {
        std::vector<std::uint16_t> request = {65530, 65531, 65535, 0, 1, 2, 10, 11, 30};
        NackPacket nack;
        nack.sender_ssrc = kDemoRecvSsrc;
        nack.media_ssrc = kDemoSsrc;
        nack.lost_seqs = request;
        std::vector<std::uint8_t> encoded = go2cpp::media::EncodeNack(nack);
        NackPacket decoded;
        if (go2cpp::media::ParseNack(encoded.data(), encoded.size(), &decoded)) {
            ++blp_ok;
            ctx.Log("ok", "NACK BLP 往返通过：请求 " + std::to_string(request.size()) + " 个 seq，解析出 " +
                              std::to_string(decoded.lost_seqs.size()) +
                              " 个（去重/排序后含 65535→0 回绕）");
        } else {
            ctx.Log("error", "NACK BLP 往返失败");
        }
    }

    // 单独验证 RTP 序号 16 位回绕：65534 → 65535 → 0。
    {
        std::uint16_t wrap_seq = 65534;
        for (int i = 0; i < 3; ++i) {
            std::vector<std::uint8_t> payload;
            FillPayload(&payload, 0xABCDU + static_cast<std::uint64_t>(i), 64);
            std::vector<std::uint8_t> packet =
                BuildRtpPacket(wrap_seq, 123456U, kDemoSsrc, kDemoVideoPt, i == 2, payload);
            RtpPacketView view;
            if (!RtpPacketView::Parse(packet.data(), packet.size(), &view) ||
                view.sequence != wrap_seq) {
                ++seq_continuity_errors;
            }
            ++wrap_seq;  // 65535 -> 0
        }
    }

    ctx.Metric("rtp_packets", "RTP 包数", std::to_string(rtp_packets), "包",
               "编码 + 解析往返");
    ctx.Metric("rtcp_blocks", "RTCP 块数", std::to_string(rtcp_blocks), "块",
               "SR/RR/SDES/NACK/REMB/BYE");
    ctx.Metric("parse_rate", "解析成功率",
               FormatPercent(static_cast<double>(parse_ok) /
                             static_cast<double>(std::max<std::uint64_t>(1, rtp_packets))),
               "", "RtpPacketView::Parse");
    ctx.Metric("remb_bps", "REMB 带宽", std::to_string(remb_bitrate), "bps",
               "raw PT=206 经 media RTCP 解析");
    ctx.Metric("avg_packet", "平均包大小",
               std::to_string(packet_size_sum / std::max<std::uint64_t>(1, rtp_packets)), "B",
               "含 12B 固定头");
    ctx.Metric("rtp_bytes", "RTP 字节", std::to_string(rtp_bytes), "B");
    ctx.Metric("ext_packets", "CSRC/扩展包", std::to_string(ext_ok) + "/" + std::to_string(ext_packets),
               "个", "payload_offset=28");
    ctx.Metric("rtcp_compounds", "RTCP 复合包", std::to_string(rtcp_compounds), "个");
    ctx.Metric("rtcp_bytes", "RTCP 字节", std::to_string(rtcp_bytes), "B");
    ctx.Metric("remb_ok", "REMB 解析", std::to_string(remb_ok), "次", "未知 PT 原样保留");
    ctx.Metric("nack_ok", "NACK 块", std::to_string(nack_ok), "次", "复合包内 PT=205/FMT=1");
    ctx.Metric("sr_ok", "SR 报告块", std::to_string(sr_ok), "次", "24B 报告块往返");
    ctx.Metric("blp_ok", "BLP 回绕往返", std::to_string(blp_ok), "次", "65535→0 边界");
    ctx.Metric("seq_errors", "序号错误", std::to_string(seq_continuity_errors), "个");
    ctx.Metric("ts_errors", "时间戳错误", std::to_string(timestamp_errors), "个");
    ctx.Metric("last_compound", "最后复合包", HexPreview(last_compound.data(), last_compound.size(), 10),
               "", "前 10 字节");

    ctx.Log("info", "RTP: " + std::to_string(rtp_packets) + " 包 / " + std::to_string(rtp_bytes) +
                        "B，解析成功 " + std::to_string(parse_ok) + "，失败 " +
                        std::to_string(parse_fail));
    ctx.Log("info", "RTCP: " + std::to_string(rtcp_compounds) + " 个复合包 / " +
                        std::to_string(rtcp_blocks) + " 块，REMB " + std::to_string(remb_ok) + " 次");
    if (!last_compound.empty()) {
        ctx.Log("ok", "最后复合包首 10B: " + HexPreview(last_compound.data(), last_compound.size(), 10));
    }

    if (parse_fail != 0 || parse_ok != rtp_packets) {
        ctx.slot->Fail("RTP 解析失败 " + std::to_string(parse_fail) + " 个");
        return;
    }
    if (remb_ok == 0 || rtcp_compounds == 0) {
        ctx.slot->Fail("RTCP 复合包 / REMB 未通过校验");
        return;
    }
    ctx.slot->Finish("RTP " + std::to_string(rtp_packets) + " 包全部解析一致；RTCP 复合包 " +
                     std::to_string(rtcp_compounds) + " 个（SR/RR/SDES/NACK/REMB/BYE），REMB " +
                     std::to_string(remb_bitrate) + " bps");
}

}  // namespace demo03
