/**
 * @file scenario_p2p.cpp
 * @brief 场景 6：A/B 两个逻辑端点，媒体经真实 UDP socket（模拟 ICE 选中的
 *        候选对）从 A 到 B，链路是 `delta-I420 编码 → RTP 分片 → SRTP → UDP`。
 *
 * 真实 media API：
 * - `CreateEncoder(CodecKind::kDeltaI420)` / `CreateDecoder`（`src/media/codec.cpp`
 *   + `codec_delta.cpp`）
 * - `VideoFrame::Reset` / `Checksum`（`src/media/frame.cpp`）
 * - `EncodeMediaHeader` / `DecodeMediaHeader`（`src/media/codec.cpp`）
 * - `RtpPacketView::Parse`（组帧侧）
 * - `SrtpSession::Protect` / `Unprotect`（`src/media/srtp.cpp`）
 *
 * 演示设计：
 * - 320x240 I420，25 帧；每 6 帧强制一个关键帧；
 * - 5% 的 RTP 包在 A 的发送循环里被丢弃，B 端整帧不完整时不送解码器；
 * - 丢帧会让差分参考链断裂：后续帧可能解码「成功」但内容 checksum 不匹配，
 *   直到下一个关键帧恢复——这正是无损差分编码的真实行为；
 * - ICE 部分用真实 UDP 往返（ping/pong）测 RTT，并打印候选对。
 */
#include "scenarios.hpp"

#include "json_util.hpp"
#include "p2p_link.hpp"
#include "scenario_common.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "go2cpp/media/codec.hpp"
#include "go2cpp/media/frame.hpp"
#include "go2cpp/media/rtp_packet.hpp"
#include "go2cpp/media/srtp.hpp"

namespace demo03 {
namespace {

/// @brief 每个 RTP 包承载的编码分片字节数。
constexpr std::size_t kFragmentBytes = 800;
/// @brief 每多少帧一个关键帧。
constexpr int kKeyframeInterval = 6;
/// @brief 视频尺寸。
constexpr int kWidth = 320;
constexpr int kHeight = 240;

/// @brief 生成一帧确定性的 I420 测试画面（固定渐变 + 移动方块）。
void BuildTestFrame(int frame_id, go2cpp::media::VideoFrame* frame) {
    using go2cpp::media::PixelFormat;
    frame->Reset(kWidth, kHeight, PixelFormat::kI420);
    frame->frame_id = static_cast<std::uint32_t>(frame_id);
    frame->capture_ns = static_cast<std::int64_t>(P2pNowUs()) * 1000;
    std::uint8_t* data = frame->data.data();
    const std::size_t luma_bytes = static_cast<std::size_t>(kWidth) * kHeight;
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            // 固定背景：水平/垂直各一半权重，不随帧号变化，保证差分稳定。
            data[static_cast<std::size_t>(y) * kWidth + x] =
                static_cast<std::uint8_t>((x * 255 / kWidth + y * 255 / kHeight) / 2);
        }
    }
    // 移动的 32x32 白色方块：每帧向右移动 8 像素，超出后回绕。
    const int block_x = (40 + frame_id * 8) % (kWidth - 32);
    const int block_y = 100;
    for (int y = block_y; y < block_y + 32; ++y) {
        for (int x = block_x; x < block_x + 32; ++x) {
            data[static_cast<std::size_t>(y) * kWidth + x] = 240;
        }
    }
    // U/V 平面常量（灰蓝色），减少差分噪声。
    const std::size_t chroma_w = static_cast<std::size_t>(kWidth + 1) / 2;
    const std::size_t chroma_h = static_cast<std::size_t>(kHeight + 1) / 2;
    std::memset(data + luma_bytes, 128, chroma_w * chroma_h);
    std::memset(data + luma_bytes + chroma_w * chroma_h, 96, chroma_w * chroma_h);
}

/// @brief 把编码后的字节切成分片。
std::vector<std::vector<std::uint8_t>> SplitFragments(const std::vector<std::uint8_t>& encoded) {
    std::vector<std::vector<std::uint8_t>> fragments;
    fragments.reserve((encoded.size() + kFragmentBytes - 1) / kFragmentBytes);
    for (std::size_t offset = 0; offset < encoded.size(); offset += kFragmentBytes) {
        const std::size_t bytes = std::min(kFragmentBytes, encoded.size() - offset);
        fragments.emplace_back(encoded.begin() + static_cast<std::ptrdiff_t>(offset),
                               encoded.begin() + static_cast<std::ptrdiff_t>(offset + bytes));
    }
    return fragments;
}

}  // namespace

void RunP2pScenario(RunContext& ctx) {
    using go2cpp::media::CodecKind;
    using go2cpp::media::CreateDecoder;
    using go2cpp::media::CreateEncoder;
    using go2cpp::media::DecodeMediaHeader;
    using go2cpp::media::MediaHeader;
    using go2cpp::media::RtpPacketView;
    using go2cpp::media::SrtpSession;
    using go2cpp::media::VideoDecoder;
    using go2cpp::media::VideoEncoder;
    using go2cpp::media::VideoFrame;

    const int frame_count = static_cast<int>(ctx.Param("frames", 25));
    const double drop_ratio = ctx.Param("drop_pct", 5.0) / 100.0;
    std::string error;
    std::unique_ptr<UdpSocket> endpoint_a = UdpSocket::BindLoopback(&error);
    std::unique_ptr<UdpSocket> endpoint_b = UdpSocket::BindLoopback(&error);
    if (!endpoint_a || !endpoint_b) {
        ctx.slot->Fail("UDP 绑定失败: " + error);
        return;
    }
    ctx.Log("info", "ICE 候选：A=127.0.0.1:" + std::to_string(endpoint_a->port()) +
                        "  B=127.0.0.1:" + std::to_string(endpoint_b->port()));

    // ------------------------------------------------------------------
    // ICE 连通性检查：A 发 ping，B 回 pong；3 次取 RTT。
    // ------------------------------------------------------------------
    ctx.Phase("ICE 连通性检查");
    double ice_rtt_ms = 0.0;
    std::uint64_t ice_checks = 0;
    {
        double min_rtt_us = 1e18;
        std::uint8_t buffer[2048];
        for (int round = 0; round < 3; ++round) {
            const std::uint64_t txid = 0xC0DE0000ULL + static_cast<std::uint64_t>(round);
            std::uint8_t ping[12] = {'G', '2', 'I', 'C',
                                     static_cast<std::uint8_t>(txid >> 24U),
                                     static_cast<std::uint8_t>(txid >> 16U),
                                     static_cast<std::uint8_t>(txid >> 8U),
                                     static_cast<std::uint8_t>(txid), 0, 0, 0, 0};
            const std::uint64_t t0 = P2pNowUs();
            if (!endpoint_a->SendTo(endpoint_b->port(), ping, sizeof(ping))) {
                ctx.slot->Fail("A 发送 ICE ping 失败");
                return;
            }
            std::uint16_t from_port = 0;
            const int received = endpoint_b->RecvFrom(buffer, sizeof(buffer), &from_port, 200);
            if (received != static_cast<int>(sizeof(ping)) ||
                std::memcmp(buffer, ping, 8) != 0) {
                ctx.slot->Fail("B 未收到合法 ICE ping");
                return;
            }
            // B 回显（真实 socket 往返）。
            if (!endpoint_b->SendTo(from_port, buffer, static_cast<std::size_t>(received))) {
                ctx.slot->Fail("B 回显 ICE pong 失败");
                return;
            }
            const int pong = endpoint_a->RecvFrom(buffer, sizeof(buffer), &from_port, 200);
            const std::uint64_t t1 = P2pNowUs();
            if (pong != received) {
                ctx.slot->Fail("A 未收到 ICE pong");
                return;
            }
            const double rtt_us = static_cast<double>(t1 - t0);
            min_rtt_us = std::min(min_rtt_us, rtt_us);
            ++ice_checks;
            ctx.Point("ICE RTT", "ms", "#34d399", round, rtt_us / 1000.0);
        }
        ice_rtt_ms = min_rtt_us / 1000.0;
        ctx.Metric("ice_rtt", "ICE RTT", FormatDouble(ice_rtt_ms, 2), "ms",
                   "真实 UDP 往返（3 次取最小）");
        ctx.Metric("candidate", "候选对", "host 127.0.0.1:" + std::to_string(endpoint_a->port()) +
                                              " → 127.0.0.1:" + std::to_string(endpoint_b->port()),
                   "", "host/host");
        ctx.Log("ok", "ICE 连通性检查 " + std::to_string(ice_checks) +
                          " 次通过，最小 RTT " + FormatDouble(ice_rtt_ms, 2) + " ms");
    }

    // ------------------------------------------------------------------
    // 编解码器与 SRTP 会话。
    // ------------------------------------------------------------------
    std::unique_ptr<VideoEncoder> encoder = CreateEncoder(CodecKind::kDeltaI420, kWidth, kHeight);
    std::unique_ptr<VideoDecoder> decoder = CreateDecoder(CodecKind::kDeltaI420, kWidth, kHeight);
    if (!encoder || !decoder) {
        ctx.slot->Fail("CreateEncoder/CreateDecoder 失败");
        return;
    }
    const DemoKeyMaterial keys = DemoKeys();
    SrtpSession send_session;
    SrtpSession recv_session;
    if (!send_session.SetMasterKey(keys.key.data(), keys.key.size(), keys.salt.data(),
                                   keys.salt.size()) ||
        !recv_session.SetMasterKey(keys.key.data(), keys.key.size(), keys.salt.data(),
                                   keys.salt.size())) {
        ctx.slot->Fail("SRTP SetMasterKey 失败");
        return;
    }

    ctx.Phase("A→B 媒体传输");
    DeterministicRng rng(0x503250ULL);  // "P2P"
    std::uint16_t rtp_seq = 0;
    std::uint64_t encoded_bytes = 0;
    std::uint64_t packets_sent = 0;
    std::uint64_t packets_dropped = 0;
    std::uint64_t packets_received = 0;
    std::uint64_t srtp_fail = 0;
    std::uint64_t rtp_parse_fail = 0;
    std::uint64_t complete_frames = 0;
    std::uint64_t incomplete_frames = 0;
    std::uint64_t decoded_frames = 0;
    std::uint64_t checksum_ok = 0;
    std::uint64_t checksum_mismatch = 0;
    std::uint64_t decode_failed = 0;
    std::uint64_t keyframes = 0;
    std::uint64_t wire_bytes = 0;
    const std::uint64_t started_us = P2pNowUs();

    std::uint8_t receive_buffer[2048];
    for (int frame_id = 0; frame_id < frame_count && !ctx.Cancelled(); ++frame_id) {
        VideoFrame source;
        BuildTestFrame(frame_id, &source);
        const bool want_keyframe = (frame_id % kKeyframeInterval == 0);
        if (want_keyframe) {
            encoder->ForceKeyframe();
        }
        std::vector<std::uint8_t> encoded;
        if (!encoder->Encode(source, &encoded)) {
            ctx.slot->Fail("delta-I420 编码失败，帧 " + std::to_string(frame_id));
            return;
        }
        encoded_bytes += encoded.size();
        MediaHeader header;
        if (!DecodeMediaHeader(encoded.data(), encoded.size(), &header)) {
            ctx.slot->Fail("Encode 输出缺少合法 MediaHeader");
            return;
        }
        if (header.keyframe) {
            ++keyframes;
        }

        const std::vector<std::vector<std::uint8_t>> fragments = SplitFragments(encoded);
        const std::uint32_t timestamp = static_cast<std::uint32_t>(frame_id) * 9000U;
        const std::uint16_t first_seq = rtp_seq;
        std::uint64_t frame_wire_bytes = 0;

        for (std::size_t index = 0; index < fragments.size(); ++index) {
            const bool marker = (index + 1 == fragments.size());
            const std::vector<std::uint8_t> rtp =
                BuildRtpPacket(rtp_seq, timestamp, kDemoSsrc, kDemoVideoPt, marker,
                               fragments[index]);
            ++rtp_seq;
            ++packets_sent;
            // 5% 网络丢包：直接不发（模拟 UDP 丢包），seq 仍前进。
            // 首帧关键帧不丢：否则解码器没有参考帧，整个场景无法展示「无损还原」。
            if (frame_id != 0 && rng.Chance(drop_ratio)) {
                ++packets_dropped;
                continue;
            }
            const std::vector<std::uint8_t> protected_packet =
                send_session.Protect(rtp, 0, static_cast<std::uint16_t>(rtp_seq - 1));
            if (protected_packet.empty()) {
                ctx.slot->Fail("SRTP Protect 失败，帧 " + std::to_string(frame_id));
                return;
            }
            frame_wire_bytes += protected_packet.size();
            if (!endpoint_a->SendTo(endpoint_b->port(), protected_packet.data(),
                                    protected_packet.size())) {
                ctx.slot->Fail("UDP sendto 失败");
                return;
            }
        }

        // B 端接收本帧的所有包：直到 5ms 没有新包。
        std::map<std::uint16_t, std::vector<std::uint8_t>> received_payloads;
        for (;;) {
            const int received = endpoint_b->RecvFrom(receive_buffer, sizeof(receive_buffer),
                                                      nullptr, 5);
            if (received <= 0) {
                break;
            }
            ++packets_received;
            const std::vector<std::uint8_t> protected_packet(receive_buffer,
                                                             receive_buffer + received);
            const std::optional<std::vector<std::uint8_t>> plain =
                recv_session.Unprotect(protected_packet, 0);
            if (!plain.has_value()) {
                ++srtp_fail;
                continue;
            }
            RtpPacketView view;
            if (!RtpPacketView::Parse(plain->data(), plain->size(), &view) ||
                view.ssrc != kDemoSsrc || view.payload_bytes < 0) {
                ++rtp_parse_fail;
                continue;
            }
            // 只接受本帧序号范围内的包（帧间 seq 连续）。
            const std::uint16_t distance =
                static_cast<std::uint16_t>(view.sequence - first_seq);
            if (view.sequence < first_seq ||
                distance >= static_cast<std::uint16_t>(fragments.size())) {
                continue;
            }
            received_payloads[view.sequence] =
                std::vector<std::uint8_t>(plain->begin() + view.payload_offset,
                                          plain->begin() + view.payload_offset +
                                              view.payload_bytes);
        }
        wire_bytes += frame_wire_bytes;

        // 组帧：必须收到该帧全部片段才算完整。
        if (received_payloads.size() != fragments.size()) {
            ++incomplete_frames;
            ctx.Point("每帧收包", "包", "#f472b6", frame_id,
                      static_cast<double>(received_payloads.size()));
            ctx.Point("每帧编码字节", "B", "#22d3ee", frame_id,
                      static_cast<double>(encoded.size()));
            ctx.Log("warn", "帧 " + std::to_string(frame_id) + " 不完整（收 " +
                                std::to_string(received_payloads.size()) + "/" +
                                std::to_string(fragments.size()) + " 片），整帧丢弃");
            continue;
        }
        ++complete_frames;
        std::vector<std::uint8_t> assembled;
        assembled.reserve(encoded.size());
        bool assembly_ok = true;
        for (std::size_t index = 0; index < fragments.size(); ++index) {
            const std::uint16_t seq = static_cast<std::uint16_t>(first_seq + index);
            auto it = received_payloads.find(seq);
            if (it == received_payloads.end()) {
                assembly_ok = false;
                break;
            }
            assembled.insert(assembled.end(), it->second.begin(), it->second.end());
        }
        VideoFrame output;
        const bool decode_ok = assembly_ok && assembled.size() == encoded.size() &&
                               decoder->Decode(assembled.data(), assembled.size(), &output);
        if (!decode_ok) {
            ++decode_failed;
            ctx.Log("warn", "帧 " + std::to_string(frame_id) + " 解码失败（参考链可能断裂）");
        } else {
            ++decoded_frames;
            if (output.Checksum() == source.Checksum()) {
                ++checksum_ok;
            } else {
                ++checksum_mismatch;
                ctx.Log("warn", "帧 " + std::to_string(frame_id) +
                                    " 解码成功但 checksum 不一致（差分参考链受丢包影响）");
            }
        }

        ctx.Point("每帧收包", "包", "#f472b6", frame_id,
                  static_cast<double>(received_payloads.size()));
        ctx.Point("每帧编码字节", "B", "#22d3ee", frame_id, static_cast<double>(encoded.size()));
        ctx.Metric("frames", "已传帧", std::to_string(frame_id + 1) + "/" +
                                              std::to_string(frame_count),
                   "帧");
        ctx.Metric("packets", "RTP 包", std::to_string(packets_sent), "包",
                   "丢 " + std::to_string(packets_dropped));
        ctx.Metric("srtp", "SRTP 往返", std::to_string(packets_received - srtp_fail) + "/" +
                                            std::to_string(packets_received),
                   "包", "认证通过");
        ctx.Metric("checksum", "内容校验", std::to_string(checksum_ok) + "/" +
                                                std::to_string(decoded_frames),
                   "帧", "checksum 一致");
        ctx.Metric("encoded", "编码字节", std::to_string(encoded_bytes), "B",
                   "关键帧 " + std::to_string(keyframes));
    }

    const std::uint64_t elapsed_us = std::max<std::uint64_t>(1, P2pNowUs() - started_us);
    const double throughput_mb_s =
        (static_cast<double>(wire_bytes) / (1024.0 * 1024.0)) /
        (static_cast<double>(elapsed_us) / 1e6);

    ctx.Metric("frames", "总帧数", std::to_string(frame_count), "帧");
    ctx.Metric("keyframes", "关键帧", std::to_string(keyframes), "个",
               "每 " + std::to_string(kKeyframeInterval) + " 帧");
    ctx.Metric("encoded", "编码字节", FormatBytes(encoded_bytes), "",
               "delta-I420（含 32B 头）");
    ctx.Metric("wire", "线上字节", FormatBytes(wire_bytes), "",
               "SRTP 后 + tag");
    ctx.Metric("packets", "RTP 包", std::to_string(packets_sent), "包");
    ctx.Metric("lost", "网络丢包", std::to_string(packets_dropped), "包",
               FormatPercent(drop_ratio) + " 确定性丢包");
    ctx.Metric("recv", "B 收到", std::to_string(packets_received), "包");
    ctx.Metric("srtp", "SRTP 认证失败", std::to_string(srtp_fail), "包");
    ctx.Metric("rtp_fail", "RTP 解析失败", std::to_string(rtp_parse_fail), "包");
    ctx.Metric("complete", "完整帧", std::to_string(complete_frames), "帧");
    ctx.Metric("incomplete", "缺片帧", std::to_string(incomplete_frames), "帧");
    ctx.Metric("decoded", "解码帧", std::to_string(decoded_frames), "帧");
    ctx.Metric("checksum_ok", "checksum 一致", std::to_string(checksum_ok), "帧",
               "无损 delta 逐字节还原");
    ctx.Metric("mismatch", "内容不一致", std::to_string(checksum_mismatch), "帧");
    ctx.Metric("decode_fail", "解码失败", std::to_string(decode_failed), "帧");
    ctx.Metric("ice_rtt", "ICE RTT", FormatDouble(ice_rtt_ms, 2), "ms");
    ctx.Metric("throughput", "媒体吞吐", FormatDouble(throughput_mb_s, 2), "MiB/s",
               "A→B 线上字节 / 用时");

    ctx.Log("info", "P2P：" + std::to_string(frame_count) + " 帧 / " +
                        std::to_string(packets_sent) + " 包，丢 " +
                        std::to_string(packets_dropped) + "，B 收 " +
                        std::to_string(packets_received) + "，SRTP 失败 " +
                        std::to_string(srtp_fail) + "，RTP 解析失败 " +
                        std::to_string(rtp_parse_fail));
    ctx.Log("ok", "完整帧 " + std::to_string(complete_frames) + "，解码 " +
                      std::to_string(decoded_frames) + "，checksum 一致 " +
                      std::to_string(checksum_ok) + "，不一致 " +
                      std::to_string(checksum_mismatch) + "，失败 " +
                      std::to_string(decode_failed));
    ctx.Log("info", "ICE RTT " + FormatDouble(ice_rtt_ms, 2) + " ms，A→B 线上 " +
                        FormatBytes(wire_bytes));

    if (srtp_fail != 0 || rtp_parse_fail != 0) {
        ctx.slot->Fail("SRTP/RTP 失败（srtp_fail=" + std::to_string(srtp_fail) +
                       ", rtp_fail=" + std::to_string(rtp_parse_fail) + "）");
        return;
    }
    if (checksum_ok == 0) {
        ctx.slot->Fail("没有任何一帧通过 checksum 校验");
        return;
    }
    ctx.slot->Finish("P2P 25 帧：A→B 经真实 UDP + SRTP，编码 " +
                     FormatBytes(encoded_bytes) + "、线上 " + FormatBytes(wire_bytes) +
                     "，丢包 " + std::to_string(packets_dropped) + "/" +
                     std::to_string(packets_sent) + "；完整帧 " +
                     std::to_string(complete_frames) + "，checksum 一致 " +
                     std::to_string(checksum_ok) + "，不一致 " +
                     std::to_string(checksum_mismatch) + "，ICE RTT " +
                     FormatDouble(ice_rtt_ms, 2) + " ms");
}

}  // namespace demo03
