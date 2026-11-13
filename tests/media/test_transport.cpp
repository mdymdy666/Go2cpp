/**
 * @file test_transport.cpp
 * @brief 传输层：UDP 端点 / VideoChannel 1200B 分片与重组 / 乱序 / 丢片超时 /
 *        大帧（260KB，216 片）/ 超上限拒绝 / 进程内直连链路（含丢包模拟）。
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#if !defined(_WIN32)
#include <dirent.h>
#endif
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "go2cpp/bento/net/protocol.hpp"
#include "go2cpp/media/pipeline.hpp"
#include "go2cpp/media/pixel.hpp"
#include "go2cpp/media/rtcp_packet.hpp"
#include "go2cpp/media/rtp_packet.hpp"
#include "go2cpp/media/rtx.hpp"
#include "go2cpp/media/srtcp.hpp"
#include "go2cpp/media/srtp.hpp"
#include "go2cpp/media/transport.hpp"
#include "media_test_util.hpp"

namespace {

using namespace go2cpp::media;

/// @brief 构造一段可校验的数据。
std::vector<std::uint8_t> MakePayload(std::size_t bytes, std::uint8_t seed) {
    std::vector<std::uint8_t> data(bytes, 0);
    for (std::size_t i = 0; i < bytes; ++i) {
        data[i] = static_cast<std::uint8_t>((i * 31U + seed * 7U) & 0xFFU);
    }
    return data;
}

void TestUdpEndpoint() {
    UdpEndpoint endpoint;
    std::string error;
    MEDIA_CHECK(endpoint.Open(&error));
    MEDIA_CHECK(endpoint.opened());
    MEDIA_CHECK(endpoint.port() != 0);
    // 未设置对端时发送应失败（不能假设有默认对端）。
    const std::uint8_t byte = 0;
    MEDIA_CHECK(!endpoint.Send(&byte, 1));

    // 两个端点互发。
    UdpEndpoint a;
    UdpEndpoint b;
    MEDIA_CHECK(a.Open(&error));
    MEDIA_CHECK(b.Open(&error));
    a.SetPeerPort(b.port());
    b.SetPeerPort(a.port());
    const std::vector<std::uint8_t> payload = MakePayload(512, 3);
    MEDIA_CHECK(a.Send(payload.data(), payload.size()));
    std::uint8_t buffer[1024] = {0};
    const int received = b.Recv(buffer, sizeof(buffer), 500);
    MEDIA_CHECK_EQ(received, 512);
    MEDIA_CHECK(std::memcmp(buffer, payload.data(), payload.size()) == 0);

    // 超时返回 0。
    MEDIA_CHECK_EQ(b.Recv(buffer, sizeof(buffer), 20), 0);
}

void TestSenderReceiverRoundTrip() {
    std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> delivered;
    UdpVideoReceiver receiver([&delivered](std::uint32_t frame_id, bool key, const std::uint8_t* data,
                                           std::size_t bytes) {
        (void)key;
        delivered.emplace_back(frame_id, std::vector<std::uint8_t>(data, data + bytes));
    });
    std::string error;
    MEDIA_CHECK(receiver.Open(&error));
    MEDIA_CHECK(receiver.local_port() != 0);

    UdpVideoSender sender;
    MEDIA_CHECK(sender.Open(receiver.local_port(), &error));
    MEDIA_CHECK(sender.local_port() != 0);

    // 3000B → 3 个 1200B 分片。
    const std::vector<std::uint8_t> frame = MakePayload(3000, 11);
    MEDIA_CHECK(sender.SendFrame(7, true, frame.data(), frame.size()));
    MEDIA_CHECK_EQ(sender.stats().fragments_sent, 3U);

    for (int i = 0; i < 10 && delivered.empty(); ++i) {
        receiver.Pump(100, 64);
    }
    MEDIA_CHECK_EQ(delivered.size(), 1U);
    if (delivered.size() != 1U) {
        // MEDIA_CHECK 只记失败不中断：socket 打开失败时 delivered 为空，继续下标
        // 会访问空 vector（0xC0000005）。诊断路径必须提前返回。
        return;
    }
    MEDIA_CHECK_EQ(delivered[0].first, 7U);
    MEDIA_CHECK(delivered[0].second == frame);
    MEDIA_CHECK_EQ(receiver.stats().frames_delivered, 1U);
    MEDIA_CHECK(receiver.datagrams() >= 3U);
    MEDIA_CHECK_EQ(receiver.malformed(), 0U);

    // 大帧：150000B → 125 片（<= 256；受 WSL2 rmem_max 208KB 约束，见文档）。
    delivered.clear();
    const std::vector<std::uint8_t> big = MakePayload(150000, 13);
    MEDIA_CHECK(sender.SendFrame(8, false, big.data(), big.size()));
    for (int i = 0; i < 40 && delivered.empty(); ++i) {
        receiver.Pump(100, 256);
    }
    MEDIA_CHECK_EQ(delivered.size(), 1U);
    if (delivered.size() != 1U) {
        // MEDIA_CHECK 只记失败不中断：socket 打开失败时 delivered 为空，继续下标
        // 会访问空 vector（0xC0000005）。诊断路径必须提前返回。
        return;
    }
    MEDIA_CHECK_EQ(delivered[0].second.size(), big.size());
    MEDIA_CHECK(delivered[0].second == big);

    // 超上限：257 片 → SendFrame 返回 false。
    const std::vector<std::uint8_t> huge(256 * 1200 + 1, 0x5A);
    MEDIA_CHECK(!sender.SendFrame(9, false, huge.data(), huge.size()));
}

void TestReordering() {
    // 用一个裸端点手工乱序发送分片，验证接收端重组与旧帧丢弃。
    std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> delivered;
    UdpVideoReceiver receiver([&delivered](std::uint32_t frame_id, bool, const std::uint8_t* data,
                                           std::size_t bytes) {
        delivered.emplace_back(frame_id, std::vector<std::uint8_t>(data, data + bytes));
    });
    std::string error;
    MEDIA_CHECK(receiver.Open(&error));

    UdpEndpoint raw;
    MEDIA_CHECK(raw.Open(&error));
    raw.SetPeerPort(receiver.local_port());

    std::vector<std::vector<std::uint8_t>> packets;
    go2cpp::bento::VideoChannel sender(
        [&packets](const std::uint8_t* data, std::size_t bytes) {
            packets.emplace_back(data, data + bytes);
            return true;
        },
        [](std::uint32_t, bool, const std::uint8_t*, std::size_t) {});
    const std::vector<std::uint8_t> frame = MakePayload(3000, 21);
    MEDIA_CHECK(sender.SendFrame(42, true, frame.data(), frame.size()));
    MEDIA_CHECK_EQ(packets.size(), 3U);

    // 乱序 2,0,1。
    MEDIA_CHECK(raw.Send(packets[2].data(), packets[2].size()));
    MEDIA_CHECK(raw.Send(packets[0].data(), packets[0].size()));
    MEDIA_CHECK(raw.Send(packets[1].data(), packets[1].size()));
    for (int i = 0; i < 10 && delivered.empty(); ++i) {
        receiver.Pump(100, 64);
    }
    MEDIA_CHECK_EQ(delivered.size(), 1U);
    if (delivered.size() != 1U) {
        // MEDIA_CHECK 只记失败不中断：socket 打开失败时 delivered 为空，继续下标
        // 会访问空 vector（0xC0000005）。诊断路径必须提前返回。
        return;
    }
    MEDIA_CHECK(delivered[0].second == frame);

    // 旧 frame_id 的分片：stale，不交付。
    packets.clear();
    const std::vector<std::uint8_t> older = MakePayload(100, 22);
    MEDIA_CHECK(sender.SendFrame(5, false, older.data(), older.size()));
    MEDIA_CHECK(raw.Send(packets[0].data(), packets[0].size()));
    receiver.Pump(50, 8);
    MEDIA_CHECK_EQ(delivered.size(), 1U);
    MEDIA_CHECK_EQ(receiver.stats().fragments_stale, 1U);
}

void TestMissingFragmentTimeout() {
    std::vector<std::uint32_t> delivered;
    UdpVideoReceiver receiver([&delivered](std::uint32_t frame_id, bool, const std::uint8_t*,
                                           std::size_t) { delivered.push_back(frame_id); });
    std::string error;
    MEDIA_CHECK(receiver.Open(&error));

    UdpEndpoint raw;
    MEDIA_CHECK(raw.Open(&error));
    raw.SetPeerPort(receiver.local_port());

    std::vector<std::vector<std::uint8_t>> packets;
    go2cpp::bento::VideoChannel sender(
        [&packets](const std::uint8_t* data, std::size_t bytes) {
            packets.emplace_back(data, data + bytes);
            return true;
        },
        [](std::uint32_t, bool, const std::uint8_t*, std::size_t) {});
    const std::vector<std::uint8_t> frame = MakePayload(2400, 31);
    MEDIA_CHECK(sender.SendFrame(3, false, frame.data(), frame.size()));
    MEDIA_CHECK_EQ(packets.size(), 2U);
    // 只发第 0 片，第 1 片丢失。
    MEDIA_CHECK(raw.Send(packets[0].data(), packets[0].size()));
    receiver.Pump(100, 8);
    MEDIA_CHECK(delivered.empty());
    MEDIA_CHECK_EQ(receiver.stats().frames_incomplete_dropped, 0U);
    receiver.OnTimer(go2cpp::bento::NowMs() + go2cpp::bento::VideoChannel::kReassemblyTimeoutMs + 100);
    MEDIA_CHECK_EQ(receiver.stats().frames_incomplete_dropped, 1U);
    // 补齐第 1 片也不会交付（重组项已删）。
    MEDIA_CHECK(raw.Send(packets[1].data(), packets[1].size()));
    receiver.Pump(100, 8);
    MEDIA_CHECK(delivered.empty());
}

void TestInProcessLink() {
    InProcessVideoLink link;
    std::vector<std::vector<std::uint8_t>> delivered;
    link.SetDeliver([&delivered](std::uint32_t, bool, const std::uint8_t* data, std::size_t bytes) {
        delivered.emplace_back(data, data + bytes);
    });
    std::vector<std::uint8_t> frame = MakePayload(4800, 41);
    MEDIA_CHECK(link.SendFrame(1, true, frame.data(), frame.size()));
    MEDIA_CHECK_EQ(link.send_stats().fragments_sent, 4U);
    MEDIA_CHECK(delivered.empty());  // 未 Flush 前不投递
    link.Flush();
    MEDIA_CHECK_EQ(delivered.size(), 1U);
    MEDIA_CHECK(delivered[0] == frame);

    // 丢包模拟：每 2 片丢 1 片（4 片 → 收 2 片，缺片，不交付）。
    InProcessVideoLink lossy;
    std::vector<std::vector<std::uint8_t>> lossy_delivered;
    lossy.SetDeliver(
        [&lossy_delivered](std::uint32_t, bool, const std::uint8_t* data, std::size_t bytes) {
            lossy_delivered.emplace_back(data, data + bytes);
        });
    lossy.SetDropEvery(2);
    MEDIA_CHECK(lossy.SendFrame(2, false, frame.data(), frame.size()));
    lossy.Flush();
    MEDIA_CHECK(lossy_delivered.empty());
    lossy.OnTimer(go2cpp::bento::NowMs() + go2cpp::bento::VideoChannel::kReassemblyTimeoutMs + 100);
    MEDIA_CHECK_EQ(lossy.recv_stats().frames_incomplete_dropped, 1U);
}

void TestMalformedDatagram() {
    std::vector<std::uint32_t> delivered;
    UdpVideoReceiver receiver([&delivered](std::uint32_t frame_id, bool, const std::uint8_t*,
                                           std::size_t) { delivered.push_back(frame_id); });
    std::string error;
    MEDIA_CHECK(receiver.Open(&error));
    UdpEndpoint raw;
    MEDIA_CHECK(raw.Open(&error));
    raw.SetPeerPort(receiver.local_port());

    const std::uint8_t garbage[17] = {0xFF, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                                      0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10};
    MEDIA_CHECK(raw.Send(garbage, sizeof(garbage)));
    receiver.Pump(100, 8);
    MEDIA_CHECK_EQ(receiver.malformed(), 1U);
    MEDIA_CHECK(delivered.empty());
}

}  // namespace

namespace {

// ---------------------------------------------------------------------------
// RTP/RTCP 传输（G7 + G13）用例
// ---------------------------------------------------------------------------

/// @brief 测试用固定 master key（16B）与 salt（14B）；所有方向的会话共用同一份材料。
const std::uint8_t kRtpMasterKey[16] = {0xE1, 0xF9, 0x7A, 0x0D, 0x3E, 0x01, 0xB2, 0x55,
                                        0x9C, 0x44, 0x18, 0xAF, 0x73, 0x26, 0xD0, 0x8B};
const std::uint8_t kRtpMasterSalt[14] = {0x0E, 0xC6, 0x75, 0x1D, 0x4A, 0x33, 0x8F,
                                         0x21, 0x66, 0xB9, 0x02, 0xDD, 0x57, 0xA4};

/// @brief 可注入的假时钟：jitter/NACK 用纳秒，RTT 用 NTP。
struct FakeRtpClock {
    std::int64_t now_ns = 1'000'000'000;  ///< 单调纳秒起点。
    std::uint32_t ntp_seconds = 1000;      ///< NTP 秒。
    std::uint32_t ntp_fractions = 0;       ///< NTP 小数。

    RtpTransportClock Make() {
        RtpTransportClock clock;
        clock.now_ns = [this]() { return now_ns; };
        clock.now_ntp = [this](std::uint32_t* seconds, std::uint32_t* fractions) {
            *seconds = ntp_seconds;
            *fractions = ntp_fractions;
        };
        return clock;
    }
};

/// @brief 测试用 RTP 传输配置：50ms 目标延迟、关闭启动缓冲、放宽迟到窗口。
RtpTransportConfig MakeRtpScenarioConfig() {
    RtpTransportConfig config;
    config.local_ssrc = 0x11111111U;
    config.remote_ssrc = 0x22222222U;
    config.rtx_ssrc = 0x33333333U;
    config.media_payload_type = 96;
    config.rtx_payload_type = 97;
    config.rtx_capacity = 128;
    config.rtx_max_age_ms = 0;  // 测试时钟不走动，关闭老化
    config.frame_jitter_enabled = true;
    config.nack_enabled = true;
    config.rtx_enabled = true;
    config.initial_rtt_ms = 100;
    config.jitter.target_delay_ns = 50'000'000;
    config.jitter.startup_buffering = false;
    config.jitter.late_window_ns = 10'000'000'000;
    config.jitter.max_wait_ns = 150'000'000;
    config.jitter.deliver_incomplete = false;
    config.jitter.max_packets_per_frame = 128;
    return config;
}

/// @brief 构造一个固定头 RTP 包（12B 头 + 负载）。
std::vector<std::uint8_t> MakeRtpPacket(std::uint16_t seq, std::uint32_t timestamp, bool marker,
                                        std::uint32_t ssrc, std::uint8_t payload_type,
                                        const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> packet(RtpPacketView::kFixedHeaderBytes + payload.size(), 0);
    RtpPacketView header;
    header.marker = marker;
    header.payload_type = payload_type;
    header.sequence = seq;
    header.timestamp = timestamp;
    header.ssrc = ssrc;
    EncodeFixedRtpHeader(header, packet.data());
    if (!payload.empty()) {
        std::memcpy(packet.data() + RtpPacketView::kFixedHeaderBytes, payload.data(),
                    payload.size());
    }
    return packet;
}

/// @brief 生成一帧的 N 个 RTP 包（seq 连续、同一 timestamp、末包 marker），并回填整帧字节。
std::vector<std::vector<std::uint8_t>> BuildFramePackets(std::uint16_t first_seq,
                                                         std::uint32_t timestamp,
                                                         std::size_t packet_count,
                                                         std::size_t payload_bytes,
                                                         std::uint8_t seed,
                                                         std::vector<std::uint8_t>* frame) {
    std::vector<std::vector<std::uint8_t>> packets;
    frame->clear();
    for (std::size_t i = 0; i < packet_count; ++i) {
        const std::vector<std::uint8_t> payload =
            MakePayload(payload_bytes, static_cast<std::uint8_t>(seed + i));
        packets.push_back(MakeRtpPacket(static_cast<std::uint16_t>(first_seq + i), timestamp,
                                        i + 1 == packet_count, 0x22222222U, 96, payload));
        frame->insert(frame->end(), payload.begin(), payload.end());
    }
    return packets;
}

/// @brief 非阻塞收一个数据报用于断言「发出的包」。
bool RecvDatagram(UdpEndpoint& endpoint, std::vector<std::uint8_t>* out, int timeout_ms) {
    std::uint8_t buffer[4096];
    const int received = endpoint.Recv(buffer, sizeof(buffer), timeout_ms);
    if (received <= 0) {
        return false;
    }
    out->assign(buffer, buffer + received);
    return true;
}

/// @brief ① 帧级 jitter：7 片大帧乱序 / 丢包超时丢弃 / 补包后恢复。
void TestRtpFrameJitterDelivery() {
    RtpTransportConfig config = MakeRtpScenarioConfig();
    config.nack_enabled = false;  // 本用例只验证组帧，不引入 NACK 发送
    FakeRtpClock clock;
    std::vector<std::vector<std::uint8_t>> frames;
    std::vector<std::uint32_t> timestamps;
    UdpRtpTransport transport(
        config, [&frames, &timestamps](const RtpFrameEvent& event) {
            frames.emplace_back(event.data, event.data + event.bytes);
            timestamps.push_back(event.rtp_timestamp);
        });
    transport.SetClock(clock.Make());
    MEDIA_CHECK(transport.frame_jitter_enabled());

    // ①-1：7 片大帧（7 x 1200B = 8400B），marker 与中间包乱序到达。
    std::vector<std::uint8_t> expected;
    const std::vector<std::vector<std::uint8_t>> packets =
        BuildFramePackets(100, 9000, 7, 1200, 11, &expected);
    const std::size_t order[7] = {6, 3, 0, 1, 2, 4, 5};  // marker 最先到
    for (const std::size_t index : order) {
        clock.now_ns += 1'000'000;
        (void)transport.PushDatagram(packets[index].data(), packets[index].size());
    }
    MEDIA_CHECK(frames.empty());  // 未到 render_time，不交付
    clock.now_ns = 1'060'000'000;  // 锚定窗口 + 乱序补齐之后（render_time 以首推包 100 计）
    transport.OnTimer(clock.now_ns);
    MEDIA_CHECK_EQ(frames.size(), 1U);
    if (frames.size() == 1U) {
        MEDIA_CHECK(frames[0] == expected);
        MEDIA_CHECK_EQ(timestamps[0], 9000U);
    }
    RtpTransportStats stats = transport.stats();
    MEDIA_CHECK_EQ(stats.frames_delivered, 1U);
    MEDIA_CHECK_EQ(stats.jitter.frames_delivered, 1U);
    MEDIA_CHECK_EQ(stats.jitter.frames_completed, 1U);

    // ①-2：帧 107..113 缺第 110 片，超过 max_wait 后整帧丢弃（不交付不完整帧）。
    std::vector<std::uint8_t> lossy_expected;
    const std::vector<std::vector<std::uint8_t>> lossy =
        BuildFramePackets(107, 9001, 7, 800, 31, &lossy_expected);
    for (std::size_t i = 0; i < lossy.size(); ++i) {
        if (i == 3) {
            continue;
        }
        clock.now_ns += 1'000'000;
        (void)transport.PushDatagram(lossy[i].data(), lossy[i].size());
    }
    clock.now_ns += 200'000'000;  // 超过 150ms 的缺包等待
    transport.OnTimer(clock.now_ns);
    MEDIA_CHECK_EQ(frames.size(), 1U);
    stats = transport.stats();
    MEDIA_CHECK_GE(stats.jitter.frames_dropped_incomplete, 1U);
    MEDIA_CHECK_GE(stats.frame_drops, 1U);

    // ①-3：帧 114..120 先缺第 117 片，补到之后仍能交付。
    std::vector<std::uint8_t> recovered_expected;
    const std::vector<std::vector<std::uint8_t>> recovered =
        BuildFramePackets(114, 9002, 7, 900, 41, &recovered_expected);
    for (const std::size_t index : {0U, 1U, 2U, 4U, 5U, 6U}) {
        clock.now_ns += 1'000'000;
        (void)transport.PushDatagram(recovered[index].data(), recovered[index].size());
    }
    clock.now_ns += 1'000'000;
    (void)transport.PushDatagram(recovered[3].data(), recovered[3].size());
    clock.now_ns += 60'000'000;
    transport.OnTimer(clock.now_ns);
    MEDIA_CHECK_EQ(frames.size(), 2U);
    if (frames.size() == 2U) {
        MEDIA_CHECK(frames[1] == recovered_expected);
        MEDIA_CHECK_EQ(timestamps[1], 9002U);
    }
}

/// @brief ② RTCP 复合包（SR + RR + NACK）分流：SR 报告块更新 RTT、NACK 触发 RTX。
void TestRtcpCompoundDemux() {
    RtpTransportConfig config = MakeRtpScenarioConfig();
    config.nack_enabled = false;  // 本用例只验证 RTCP 接收分流
    FakeRtpClock clock;
    UdpRtpTransport transport(config, [](const RtpFrameEvent&) {});
    transport.SetClock(clock.Make());
    std::string error;
    MEDIA_CHECK(transport.Open(&error));
    UdpEndpoint peer;
    MEDIA_CHECK(peer.Open(&error));
    peer.SetPeerPort(transport.local_port());
    transport.SetPeerPort(peer.port());

    // 先发一个 SR 记录 LSR，并确认对端真的收到了这个 SR。
    MEDIA_CHECK(transport.SendSenderReport(1000, 0));
    const std::uint32_t lsr = transport.rtt_estimator().last_sr_lsr();
    MEDIA_CHECK(lsr != 0);
    std::vector<std::uint8_t> datagram;
    MEDIA_CHECK(RecvDatagram(peer, &datagram, 200));
    std::vector<RtcpPacket> sr_only;
    MEDIA_CHECK(ParseCompound(datagram.data(), datagram.size(), &sr_only));
    MEDIA_CHECK_EQ(sr_only.size(), 1U);
    if (sr_only.size() == 1U) {
        MEDIA_CHECK(std::holds_alternative<RtcpSenderReport>(sr_only[0].body));
    }

    // 缓存一个 RTP 包（seq=77），供对端 NACK 触发重传。
    const std::vector<std::uint8_t> payload = MakePayload(120, 7);
    MEDIA_CHECK(transport.SendRtpPacket(77, 1234, true, payload.data(), payload.size()));
    MEDIA_CHECK(RecvDatagram(peer, &datagram, 200));
    MEDIA_CHECK_EQ(transport.rtx_cache_size(), 1U);

    // 一个 UDP 数据报里串联三个 RTCP 块：SR（带 RR 块回显 LSR）+ RR + NACK。
    RtcpReportBlock block;
    block.ssrc = config.local_ssrc;
    block.last_sr = lsr;
    block.delay_since_last_sr = 0;
    RtcpSenderReport sr;
    sr.sender_ssrc = config.remote_ssrc;
    sr.ntp_seconds = 1001;
    sr.report_blocks.push_back(block);
    RtcpReceiverReport rr;
    rr.reporter_ssrc = config.remote_ssrc;
    NackPacket nack;
    nack.sender_ssrc = config.remote_ssrc;
    nack.media_ssrc = config.local_ssrc;
    nack.lost_seqs.push_back(77);
    std::vector<RtcpPacket> blocks(3U);
    blocks[0].body = sr;
    blocks[1].body = rr;
    blocks[2].body = nack;
    const std::vector<std::uint8_t> compound = EncodeCompound(blocks);
    MEDIA_CHECK(!compound.empty());
    clock.ntp_seconds = 1000;
    clock.ntp_fractions = 0x08000000U;  // +31.25ms
    MEDIA_CHECK_EQ(transport.PushDatagram(compound.data(), compound.size()), 0);

    const RtpTransportStats stats = transport.stats();
    MEDIA_CHECK_EQ(stats.rtcp_datagrams, 1U);
    MEDIA_CHECK_EQ(stats.rtcp_blocks, 3U);
    MEDIA_CHECK_EQ(stats.sender_reports, 1U);
    MEDIA_CHECK_EQ(stats.receiver_reports, 1U);
    MEDIA_CHECK_EQ(stats.nack_received, 1U);
    MEDIA_CHECK_EQ(stats.rtt_samples, 1U);
    MEDIA_CHECK_EQ(transport.rtt_estimator().sample_count(), 1U);
    MEDIA_CHECK_EQ(transport.rtt_estimator().last_rtt_ms(), 31U);
    MEDIA_CHECK_EQ(transport.nack_scheduler().rtt_ms(), 31U);
    MEDIA_CHECK_EQ(stats.rtx_sent, 1U);

    // 对端收到的是 RTX：外层 PT=97，OSN=77，内嵌原包负载一致。
    MEDIA_CHECK(RecvDatagram(peer, &datagram, 200));
    RtpPacketView outer;
    MEDIA_CHECK(RtpPacketView::Parse(datagram.data(), datagram.size(), &outer));
    MEDIA_CHECK_EQ(outer.payload_type, config.rtx_payload_type);
    RtxPacket rtx;
    MEDIA_CHECK(ParseRtxPacket(datagram.data(), datagram.size(), &rtx));
    MEDIA_CHECK_EQ(rtx.osn, 77U);
    RtpPacketView inner;
    MEDIA_CHECK(RtpPacketView::Parse(rtx.original.data(), rtx.original.size(), &inner));
    MEDIA_CHECK_EQ(inner.sequence, 77U);
    MEDIA_CHECK_EQ(inner.timestamp, 1234U);
    MEDIA_CHECK_EQ(static_cast<std::size_t>(inner.payload_bytes), payload.size());
    if (inner.payload_bytes >= 0 &&
        static_cast<std::size_t>(inner.payload_bytes) == payload.size()) {
        MEDIA_CHECK(std::memcmp(rtx.original.data() + inner.payload_offset, payload.data(),
                                payload.size()) == 0);
    }
}

/// @brief 明文/密文共用的 NACK→RTX→组帧场景结果。
struct RtpScenarioResult {
    bool opened = false;                    ///< 两个 transport 是否都成功绑定。
    std::vector<std::uint8_t> frame;        ///< 接收端交付的整帧。
    RtpTransportStats sender_stats;         ///< 发送端统计。
    RtpTransportStats receiver_stats;       ///< 接收端统计。
    std::uint32_t rtt_samples = 0;          ///< 接收端 RTT 样本数（经加密 RTCP 更新）。
    std::uint32_t last_rtt_ms = 0;          ///< 接收端最近一次 RTT。
};

/**
 * @brief 跑一遍「丢一个数据报 → NACK → RTX → 组帧 → RR 更新 RTT」。
 * @param cipher [in] true = SRTP/SRTCP 包保护（发送端 Protect、接收端 Unprotect）。
 * @return 交付帧与双方统计；任一步打开失败时 `opened=false`。
 */
RtpScenarioResult RunRtpNackRtxScenario(bool cipher) {
    RtpScenarioResult result;
    RtpTransportConfig sender_config = MakeRtpScenarioConfig();
    RtpTransportConfig receiver_config = MakeRtpScenarioConfig();
    receiver_config.rtx_enabled = false;  // 接收端不承担重传
    receiver_config.local_ssrc = 0x22222222U;
    receiver_config.remote_ssrc = 0x11111111U;
    FakeRtpClock sender_clock;
    FakeRtpClock receiver_clock;
    std::vector<std::uint8_t> delivered;
    UdpRtpTransport sender(sender_config, [](const RtpFrameEvent&) {});
    UdpRtpTransport receiver(receiver_config, [&delivered](const RtpFrameEvent& event) {
        delivered.assign(event.data, event.data + event.bytes);
    });
    sender.SetClock(sender_clock.Make());
    receiver.SetClock(receiver_clock.Make());
    std::string error;
    if (!sender.Open(&error) || !receiver.Open(&error)) {
        return result;
    }
    result.opened = true;

    // 中间链路：按索引丢第 3 个数据报（seq=102），模拟真实 UDP 丢包；
    // 发送端仍会把它写进 RtxCache，因此对端 NACK 能拿到重传。
    UdpEndpoint to_receiver;
    UdpEndpoint to_sender;
    if (!to_receiver.Open(&error) || !to_sender.Open(&error)) {
        return result;
    }
    to_receiver.SetPeerPort(receiver.local_port());
    to_sender.SetPeerPort(sender.local_port());
    sender.SetPeerPort(to_receiver.port());
    receiver.SetPeerPort(to_sender.port());

    // 密文模式：四个方向的会话都装同一份 master 材料（测试只验证包保护通路）。
    SrtpSession a_send_rtp;
    SrtpSession a_recv_rtp;
    SrtpSession b_send_rtp;
    SrtpSession b_recv_rtp;
    SrtcpSession a_send_rtcp;
    SrtcpSession a_recv_rtcp;
    SrtcpSession b_send_rtcp;
    SrtcpSession b_recv_rtcp;
    std::uint32_t a_rtcp_index = 1;
    std::uint32_t b_rtcp_index = 1;
    if (cipher) {
        const auto set_rtp = [](SrtpSession& session) {
            return session.SetMasterKey(kRtpMasterKey, sizeof(kRtpMasterKey), kRtpMasterSalt,
                                        sizeof(kRtpMasterSalt));
        };
        const auto set_rtcp = [](SrtcpSession& session) {
            return session.SetMasterKey(kRtpMasterKey, sizeof(kRtpMasterKey), kRtpMasterSalt,
                                        sizeof(kRtpMasterSalt));
        };
        if (!set_rtp(a_send_rtp) || !set_rtp(a_recv_rtp) || !set_rtp(b_send_rtp) ||
            !set_rtp(b_recv_rtp) || !set_rtcp(a_send_rtcp) || !set_rtcp(a_recv_rtcp) ||
            !set_rtcp(b_send_rtcp) || !set_rtcp(b_recv_rtcp)) {
            result.opened = false;
            return result;
        }
        sender.SetProtector([&](const std::uint8_t* data, std::size_t bytes, bool is_rtcp,
                                std::vector<std::uint8_t>* out) {
            if (is_rtcp) {
                return a_send_rtcp.Protect(data, bytes, a_rtcp_index++, true, out);
            }
            RtpPacketView view;
            return RtpPacketView::Parse(data, bytes, &view) &&
                   a_send_rtp.Protect(data, bytes, 0, view.sequence, out);
        });
        sender.SetDecryptor([&](const std::uint8_t* data, std::size_t bytes, bool is_rtcp,
                                std::vector<std::uint8_t>* out) {
            if (is_rtcp) {
                return a_recv_rtcp.Unprotect(data, bytes, out);
            }
            return a_recv_rtp.Unprotect(data, bytes, 0, out);
        });
        receiver.SetProtector([&](const std::uint8_t* data, std::size_t bytes, bool is_rtcp,
                                  std::vector<std::uint8_t>* out) {
            if (is_rtcp) {
                return b_send_rtcp.Protect(data, bytes, b_rtcp_index++, true, out);
            }
            RtpPacketView view;
            return RtpPacketView::Parse(data, bytes, &view) &&
                   b_send_rtp.Protect(data, bytes, 0, view.sequence, out);
        });
        receiver.SetDecryptor([&](const std::uint8_t* data, std::size_t bytes, bool is_rtcp,
                                  std::vector<std::uint8_t>* out) {
            if (is_rtcp) {
                return b_recv_rtcp.Unprotect(data, bytes, out);
            }
            return b_recv_rtp.Unprotect(data, bytes, 0, out);
        });
    }

    // 7 个包：seq 100..106，丢第 3 个（seq=102）。
    std::vector<std::uint8_t> expected;
    for (std::size_t i = 0; i < 7; ++i) {
        const std::vector<std::uint8_t> payload =
            MakePayload(1000, static_cast<std::uint8_t>(20 + i));
        expected.insert(expected.end(), payload.begin(), payload.end());
        MEDIA_CHECK(sender.SendRtpPacket(static_cast<std::uint16_t>(100 + i), 5000, i == 6,
                                         payload.data(), payload.size()));
    }
    for (int i = 0; i < 7; ++i) {
        std::vector<std::uint8_t> datagram;
        if (!RecvDatagram(to_receiver, &datagram, 200)) {
            break;
        }
        if (i == 2) {
            continue;  // 丢包
        }
        MEDIA_CHECK(to_receiver.Send(datagram.data(), datagram.size()));
    }
    for (int i = 0; i < 12; ++i) {
        (void)receiver.Pump(1, 64);
    }
    for (int i = 0; i < 12; ++i) {
        std::vector<std::uint8_t> datagram;
        if (!RecvDatagram(to_sender, &datagram, 20)) {
            break;
        }
        MEDIA_CHECK(to_sender.Send(datagram.data(), datagram.size()));
    }
    for (int i = 0; i < 12; ++i) {
        (void)sender.Pump(1, 64);
    }
    for (int i = 0; i < 12; ++i) {
        std::vector<std::uint8_t> datagram;
        if (!RecvDatagram(to_receiver, &datagram, 20)) {
            break;
        }
        MEDIA_CHECK(to_receiver.Send(datagram.data(), datagram.size()));
    }
    for (int i = 0; i < 12; ++i) {
        (void)receiver.Pump(1, 64);
    }
    receiver_clock.now_ns = 1'000'000'000 + 50'000'000;  // 首包 + target_delay
    receiver.OnTimer(receiver_clock.now_ns);

    // 最后再走一次 RTCP：接收端发 SR，发送端回 RR（回显 LSR，RTT = 31ms）。
    MEDIA_CHECK(receiver.SendSenderReport(1000, 0));
    const std::uint32_t lsr = receiver.rtt_estimator().last_sr_lsr();
    for (int i = 0; i < 4; ++i) {
        std::vector<std::uint8_t> datagram;
        if (!RecvDatagram(to_sender, &datagram, 20)) {
            break;
        }
        (void)to_sender.Send(datagram.data(), datagram.size());
    }
    RtcpReceiverReport rr;
    rr.reporter_ssrc = sender_config.local_ssrc;
    RtcpReportBlock block;
    block.ssrc = receiver_config.local_ssrc;
    block.last_sr = lsr;
    rr.report_blocks.push_back(block);
    std::vector<RtcpPacket> blocks(1U);
    blocks[0].body = rr;
    MEDIA_CHECK(sender.SendCompound(blocks));
    for (int i = 0; i < 4; ++i) {
        std::vector<std::uint8_t> datagram;
        if (!RecvDatagram(to_receiver, &datagram, 20)) {
            break;
        }
        (void)to_receiver.Send(datagram.data(), datagram.size());
    }
    receiver_clock.ntp_seconds = 1000;
    receiver_clock.ntp_fractions = 0x08000000U;
    for (int i = 0; i < 6; ++i) {
        (void)receiver.Pump(1, 8);
    }

    result.frame = delivered;
    result.sender_stats = sender.stats();
    result.receiver_stats = receiver.stats();
    result.rtt_samples = receiver.rtt_estimator().sample_count();
    result.last_rtt_ms = receiver.rtt_estimator().last_rtt_ms();
    MEDIA_CHECK(delivered == expected);
    return result;
}

/// @brief ③ 明文 / 密文两种模式走同一套分流与 NACK/RTX 恢复路径。
void TestRtpPlainAndCipherModes() {
    const RtpScenarioResult plain = RunRtpNackRtxScenario(false);
    const RtpScenarioResult cipher = RunRtpNackRtxScenario(true);
    MEDIA_CHECK(plain.opened);
    MEDIA_CHECK(cipher.opened);
    MEDIA_CHECK(!plain.frame.empty());
    MEDIA_CHECK(plain.frame == cipher.frame);
    MEDIA_CHECK_EQ(plain.receiver_stats.frames_delivered, 1U);
    MEDIA_CHECK_EQ(cipher.receiver_stats.frames_delivered, 1U);
    MEDIA_CHECK_EQ(plain.receiver_stats.rtx_received, 1U);
    MEDIA_CHECK_EQ(cipher.receiver_stats.rtx_received, 1U);
    MEDIA_CHECK_EQ(plain.sender_stats.rtx_sent, 1U);
    MEDIA_CHECK_EQ(cipher.sender_stats.rtx_sent, 1U);
    MEDIA_CHECK_GE(plain.receiver_stats.nack_sent, 1U);
    MEDIA_CHECK_GE(cipher.receiver_stats.nack_sent, 1U);
    MEDIA_CHECK_GE(plain.sender_stats.nack_received, 1U);
    MEDIA_CHECK_GE(cipher.sender_stats.nack_received, 1U);
    MEDIA_CHECK_EQ(plain.receiver_stats.decrypt_failures, 0U);
    MEDIA_CHECK_EQ(cipher.receiver_stats.decrypt_failures, 0U);
    MEDIA_CHECK_EQ(cipher.sender_stats.decrypt_failures, 0U);
    MEDIA_CHECK_EQ(cipher.receiver_stats.protect_failures, 0U);
    MEDIA_CHECK_EQ(plain.rtt_samples, 1U);
    MEDIA_CHECK_EQ(cipher.rtt_samples, 1U);
    MEDIA_CHECK_EQ(plain.last_rtt_ms, 31U);
    MEDIA_CHECK_EQ(cipher.last_rtt_ms, 31U);
}

/// @brief ④ 旧按包路径：`SetFrameJitterEnabled(false)` 逐包交付，切回后恢复组帧。
void TestRtpLegacyPacketPath() {
    RtpTransportConfig config = MakeRtpScenarioConfig();
    config.nack_enabled = false;
    FakeRtpClock clock;
    int frame_count = 0;
    struct PacketCapture {
        std::uint16_t seq = 0;
        std::vector<std::uint8_t> payload;
    };
    std::vector<PacketCapture> packets;
    UdpRtpTransport transport(
        config, [&frame_count](const RtpFrameEvent&) { ++frame_count; },
        [&packets](const RtpPacketEvent& event) {
            PacketCapture capture;
            capture.seq = event.header.sequence;
            capture.payload.assign(event.payload, event.payload + event.payload_bytes);
            packets.push_back(std::move(capture));
        });
    transport.SetClock(clock.Make());
    MEDIA_CHECK(transport.frame_jitter_enabled());  // 默认开启帧级 jitter
    transport.SetFrameJitterEnabled(false);
    MEDIA_CHECK(!transport.frame_jitter_enabled());

    const std::vector<std::uint8_t> payload1 = MakePayload(64, 1);
    const std::vector<std::uint8_t> payload2 = MakePayload(64, 2);
    const std::vector<std::uint8_t> payload3 = MakePayload(64, 3);
    const std::vector<std::uint8_t> packet1 =
        MakeRtpPacket(1, 100, false, 0x22222222U, 96, payload1);
    const std::vector<std::uint8_t> packet2 =
        MakeRtpPacket(2, 100, false, 0x22222222U, 96, payload2);
    const std::vector<std::uint8_t> packet3 =
        MakeRtpPacket(3, 100, true, 0x22222222U, 96, payload3);
    MEDIA_CHECK_EQ(transport.PushDatagram(packet2.data(), packet2.size()), 1);
    MEDIA_CHECK_EQ(transport.PushDatagram(packet1.data(), packet1.size()), 1);
    MEDIA_CHECK_EQ(transport.PushDatagram(packet3.data(), packet3.size()), 1);
    MEDIA_CHECK_EQ(packets.size(), 3U);
    MEDIA_CHECK_EQ(frame_count, 0);
    if (packets.size() == 3U) {
        MEDIA_CHECK_EQ(packets[0].seq, 2U);
        MEDIA_CHECK_EQ(packets[1].seq, 1U);
        MEDIA_CHECK_EQ(packets[2].seq, 3U);
        MEDIA_CHECK(packets[0].payload == payload2);
        MEDIA_CHECK(packets[1].payload == payload1);
        MEDIA_CHECK(packets[2].payload == payload3);
    }
    RtpTransportStats stats = transport.stats();
    MEDIA_CHECK_EQ(stats.packets_delivered, 3U);
    MEDIA_CHECK_EQ(stats.frames_delivered, 0U);
    MEDIA_CHECK_EQ(stats.jitter.frames_delivered, 0U);

    transport.SetFrameJitterEnabled(true);
    MEDIA_CHECK(transport.frame_jitter_enabled());
    clock.now_ns = 1'000'000'000;
    std::vector<std::uint8_t> expected;
    const std::vector<std::vector<std::uint8_t>> frame_packets =
        BuildFramePackets(10, 200, 2, 100, 9, &expected);
    for (const std::vector<std::uint8_t>& packet : frame_packets) {
        clock.now_ns += 1'000'000;
        (void)transport.PushDatagram(packet.data(), packet.size());
    }
    clock.now_ns = 1'001'000'000 + 50'000'000;
    transport.OnTimer(clock.now_ns);
    MEDIA_CHECK_EQ(frame_count, 1);
}

// ---------------------------------------------------------------------------
// Pipeline 接线（G7 + G13）：可选 UdpRtpTransport + 内部 FrameJitterBuffer
// ---------------------------------------------------------------------------

/// @brief 媒体发送端 SSRC（`MediaConfig::rtp.local_ssrc` 视角）。
constexpr std::uint32_t kPipelineSenderSsrc = 0x11111111U;
/// @brief 接收端 SSRC（`MediaConfig::rtp.remote_ssrc` 视角）。
constexpr std::uint32_t kPipelineReceiverSsrc = 0x22222222U;

/// @brief raw-i420 64x64 一帧的编码结果与期望解码校验和。
struct PipelineRtpFrame {
    std::vector<std::uint8_t> encoded;  ///< MediaHeader + 负载（整帧 RTP 负载）。
    std::uint64_t checksum = 0;         ///< 期望的解码输出 I420 校验和。
};

/// @brief 用与管线相同的编码器生成一帧 raw-i420（每帧独立，不依赖参考链）。
PipelineRtpFrame MakePipelineRtpFrame(int width, int height) {
    PipelineRtpFrame result;
    SyntheticCapture capture(width, height, SyntheticPattern::kStatic);
    VideoFrame bgra;
    if (!capture.Capture(&bgra)) {
        return result;
    }
    bgra.frame_id = 1;
    bgra.capture_ns = 1'000'000'000;
    auto encoder = CreateEncoder(CodecKind::kRawI420, width, height);
    if (!encoder || !encoder->Encode(bgra, &result.encoded)) {
        return result;
    }
    VideoFrame i420;
    i420.width = width;
    i420.height = height;
    i420.format = PixelFormat::kI420;
    i420.data.assign(I420FrameBytes(width, height), 0);
    BgraToI420(bgra.data.data(), width, height, bgra.EffectiveStride(), i420.data.data());
    result.checksum = i420.Checksum();
    return result;
}

/// @brief 把一帧编码字节切成 `count` 个 RTP 包（seq 连续、末包 marker）。
std::vector<std::vector<std::uint8_t>> SplitFrameToRtpPackets(
    const std::vector<std::uint8_t>& frame, std::uint16_t first_seq, std::uint32_t timestamp,
    std::size_t count) {
    std::vector<std::vector<std::uint8_t>> packets;
    if (count == 0 || frame.empty()) {
        return packets;
    }
    const std::size_t chunk = (frame.size() + count - 1) / count;
    std::size_t offset = 0;
    for (std::size_t index = 0; index < count && offset < frame.size(); ++index) {
        const std::size_t length = std::min(chunk, frame.size() - offset);
        const std::vector<std::uint8_t> payload(frame.begin() + static_cast<std::ptrdiff_t>(offset),
                                                frame.begin() +
                                                    static_cast<std::ptrdiff_t>(offset + length));
        packets.push_back(MakeRtpPacket(static_cast<std::uint16_t>(first_seq + index), timestamp,
                                        index + 1 == count, kPipelineSenderSsrc, 96, payload));
        offset += length;
    }
    return packets;
}

/// @brief 管线 RTP 路径的公共配置：96x64 raw-i420、20ms 目标延迟、关闭 NACK。
MediaConfig MakePipelineRtpConfig() {
    MediaConfig config;
    config.width = 96;
    config.height = 64;
    config.codec = CodecKind::kRawI420;
    config.pattern = SyntheticPattern::kStatic;
    config.keyframe_interval = 0;
    config.use_udp_rtp_transport = true;
    config.rtp.local_ssrc = kPipelineSenderSsrc;
    config.rtp.remote_ssrc = kPipelineReceiverSsrc;
    config.rtp.media_payload_type = 96;
    config.rtp.nack_enabled = false;
    config.rtp.jitter.target_delay_ns = 20'000'000;
    config.rtp.jitter.startup_buffering = false;
    config.rtp.jitter.late_window_ns = 1'000'000'000;
    config.rtp.jitter.max_wait_ns = 150'000'000;
    return config;
}

/// @brief ① 开关关闭：仍走 VideoChannel，行为与既有路径一致。
void TestPipelineLegacyPathUnchanged() {
    MediaConfig config;
    config.width = 96;
    config.height = 64;
    config.pattern = SyntheticPattern::kStatic;
    config.keyframe_interval = 0;
    std::string error;
    auto receiver = MediaReceiver::Create(config, &error);
    MEDIA_CHECK(receiver != nullptr);
    if (!receiver) {
        return;
    }
    MEDIA_CHECK(receiver->rtp_transport() == nullptr);
    auto sender = MediaSender::Create(config, receiver->local_port(), &error);
    MEDIA_CHECK(sender != nullptr);
    if (!sender) {
        return;
    }
    MEDIA_CHECK(sender->rtp_transport() == nullptr);
    for (int index = 0; index < 2; ++index) {
        std::size_t encoded_bytes = 0;
        MEDIA_CHECK(sender->SendNext(nullptr, &encoded_bytes));
        MEDIA_CHECK(encoded_bytes > 0);
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (receiver->frames_delivered() <= static_cast<std::uint64_t>(index) &&
               std::chrono::steady_clock::now() < deadline) {
            receiver->Pump(1);
        }
    }
    MEDIA_CHECK_EQ(receiver->frames_delivered(), 2U);
    MEDIA_CHECK_EQ(receiver->frames_dropped(), 0U);
    MEDIA_CHECK_EQ(receiver->bytes_received(), sender->bytes_sent());
    MEDIA_CHECK_EQ(receiver->transport_stats().frames_delivered, 2U);
}

/// @brief ② 开关开启：RTP 乱序 7 片大帧 → FrameJitterBuffer 组帧 → 解码交付。
void TestPipelineRtpReorderedFrame() {
    const int width = 96;
    const int height = 64;
    MediaConfig config = MakePipelineRtpConfig();
    // 管线按整帧解码：即使调用方关掉帧级组帧，收端也必须强制开启。
    config.rtp.frame_jitter_enabled = false;
    std::string error;
    auto receiver = MediaReceiver::Create(config, &error);
    MEDIA_CHECK(receiver != nullptr);
    if (!receiver) {
        return;
    }
    UdpRtpTransport* transport = receiver->rtp_transport();
    MEDIA_CHECK(transport != nullptr);
    if (!transport) {
        return;
    }
    MEDIA_CHECK(transport->frame_jitter_enabled());
    MEDIA_CHECK(transport->local_port() != 0);
    MEDIA_CHECK_EQ(transport->local_port(), receiver->local_port());
    // RTP 路径下旧 VideoChannel 统计应为空快照，不能解引用空指针。
    MEDIA_CHECK_EQ(receiver->transport_stats().frames_delivered, 0U);

    const PipelineRtpFrame frame = MakePipelineRtpFrame(width, height);
    MEDIA_CHECK(!frame.encoded.empty());
    if (frame.encoded.empty()) {
        return;
    }
    const std::vector<std::vector<std::uint8_t>> packets =
        SplitFrameToRtpPackets(frame.encoded, 1, 9000, 7);
    MEDIA_CHECK_EQ(packets.size(), 7U);
    if (packets.size() != 7U) {
        return;
    }
    // 9.2KB 整帧切成 7 片，单片 > 1200B（管线默认 RTP 分片口径）。
    MEDIA_CHECK(packets[0].size() > 1200U);
    const std::size_t order[7] = {3, 0, 6, 1, 5, 2, 4};
    std::int64_t now = 1'000'000'000;
    for (const std::size_t index : order) {
        now += 1'000'000;
        (void)transport->PushDatagram(packets[index].data(), packets[index].size(), now);
    }
    transport->OnTimer(now + 30'000'000);

    const RtpTransportStats stats = receiver->rtp_transport_stats();
    MEDIA_CHECK_EQ(stats.rtp_packets, 7U);
    MEDIA_CHECK_EQ(stats.frames_delivered, 1U);
    MEDIA_CHECK_EQ(stats.frame_drops, 0U);
    MEDIA_CHECK_EQ(stats.jitter.frames_delivered, 1U);
    MEDIA_CHECK_EQ(receiver->frames_delivered(), 1U);
    MEDIA_CHECK_EQ(receiver->frames_dropped(), 0U);
    MEDIA_CHECK_EQ(receiver->bytes_received(), frame.encoded.size());
    MEDIA_CHECK_EQ(receiver->last_frame().Checksum(), frame.checksum);
}

/// @brief ② 开关开启：缺 1 片 → 超时丢弃整帧；下一帧仍能正常交付。
void TestPipelineRtpLossDropsFrame() {
    const int width = 96;
    const int height = 64;
    const MediaConfig config = MakePipelineRtpConfig();
    std::string error;
    auto receiver = MediaReceiver::Create(config, &error);
    MEDIA_CHECK(receiver != nullptr);
    if (!receiver) {
        return;
    }
    UdpRtpTransport* transport = receiver->rtp_transport();
    MEDIA_CHECK(transport != nullptr);
    if (!transport) {
        return;
    }
    const PipelineRtpFrame frame = MakePipelineRtpFrame(width, height);
    MEDIA_CHECK(!frame.encoded.empty());
    if (frame.encoded.empty()) {
        return;
    }
    const std::vector<std::vector<std::uint8_t>> packets =
        SplitFrameToRtpPackets(frame.encoded, 1, 9000, 7);
    MEDIA_CHECK_EQ(packets.size(), 7U);
    if (packets.size() != 7U) {
        return;
    }
    // 丢第 4 片（seq=4），其余按序到达；首帧锚定靠末包 marker。
    std::int64_t now = 1'000'000'000;
    for (std::size_t index = 0; index < packets.size(); ++index) {
        if (index == 3) {
            continue;
        }
        now += 1'000'000;
        (void)transport->PushDatagram(packets[index].data(), packets[index].size(), now);
    }
    transport->OnTimer(now + 200'000'000);  // > max_wait_ns(150ms) → 缺包丢弃

    const RtpTransportStats lost = receiver->rtp_transport_stats();
    MEDIA_CHECK_EQ(lost.frames_delivered, 0U);
    MEDIA_CHECK_GE(lost.jitter.frames_dropped_incomplete, 1U);
    MEDIA_CHECK_EQ(receiver->frames_delivered(), 0U);
    MEDIA_CHECK_EQ(receiver->frames_dropped(), 0U);

    // 下一帧（seq 8..14）完整到达：帧边界靠上一 marker 推导，应能正常交付。
    const std::vector<std::vector<std::uint8_t>> next =
        SplitFrameToRtpPackets(frame.encoded, 8, 18000, 7);
    MEDIA_CHECK_EQ(next.size(), 7U);
    if (next.size() != 7U) {
        return;
    }
    std::int64_t next_now = 2'000'000'000;
    for (const std::vector<std::uint8_t>& packet : next) {
        next_now += 1'000'000;
        (void)transport->PushDatagram(packet.data(), packet.size(), next_now);
    }
    transport->OnTimer(next_now + 30'000'000);
    MEDIA_CHECK_EQ(receiver->frames_delivered(), 1U);
    MEDIA_CHECK_EQ(receiver->last_frame().Checksum(), frame.checksum);
}

/// @brief ③ RTCP 复合包（SR+RR+NACK）经管线创建的 transport 正确分流。
void TestPipelineRtpRtcpDemux() {
    MediaConfig config = MakePipelineRtpConfig();
    config.rtp.rtx_ssrc = 0x33333333U;
    config.rtp.rtx_payload_type = 97;
    config.rtp.rtx_capacity = 128;
    config.rtp.rtx_max_age_ms = 0;  // 测试时钟不走动，关闭老化
    FakeRtpClock clock;
    std::string error;
    auto receiver = MediaReceiver::Create(config, &error);
    MEDIA_CHECK(receiver != nullptr);
    if (!receiver) {
        return;
    }
    UdpRtpTransport* transport = receiver->rtp_transport();
    MEDIA_CHECK(transport != nullptr);
    if (!transport) {
        return;
    }
    transport->SetClock(clock.Make());
    UdpEndpoint peer;
    MEDIA_CHECK(peer.Open(&error));
    transport->SetPeerPort(peer.port());

    // 先发一个 SR 记录 LSR，供对端 RR 回显算出 31ms RTT。
    MEDIA_CHECK(transport->SendSenderReport(1000, 0));
    const std::uint32_t lsr = transport->rtt_estimator().last_sr_lsr();
    MEDIA_CHECK(lsr != 0);
    std::vector<std::uint8_t> datagram;
    MEDIA_CHECK(RecvDatagram(peer, &datagram, 200));

    // 缓存一个 RTP 包（seq=77），供对端 NACK 触发 RTX 重传。
    const std::vector<std::uint8_t> payload = MakePayload(120, 7);
    MEDIA_CHECK(transport->SendRtpPacket(77, 1234, true, payload.data(), payload.size()));
    MEDIA_CHECK(RecvDatagram(peer, &datagram, 200));
    MEDIA_CHECK_EQ(transport->rtx_cache_size(), 1U);

    // 收端 transport 的 SSRC 已对调：本端 = kPipelineReceiverSsrc，
    // 远端（媒体发送端）= kPipelineSenderSsrc。
    RtcpReportBlock block;
    block.ssrc = kPipelineReceiverSsrc;
    block.last_sr = lsr;
    RtcpSenderReport sr;
    sr.sender_ssrc = kPipelineSenderSsrc;
    sr.ntp_seconds = 1001;
    sr.report_blocks.push_back(block);
    RtcpReceiverReport rr;
    rr.reporter_ssrc = kPipelineSenderSsrc;
    NackPacket nack;
    nack.sender_ssrc = kPipelineSenderSsrc;
    nack.media_ssrc = kPipelineReceiverSsrc;
    nack.lost_seqs.push_back(77);
    std::vector<RtcpPacket> blocks(3U);
    blocks[0].body = sr;
    blocks[1].body = rr;
    blocks[2].body = nack;
    const std::vector<std::uint8_t> compound = EncodeCompound(blocks);
    MEDIA_CHECK(!compound.empty());
    clock.ntp_seconds = 1000;
    clock.ntp_fractions = 0x08000000U;  // +31.25ms
    MEDIA_CHECK_EQ(transport->PushDatagram(compound.data(), compound.size()), 0);

    const RtpTransportStats stats = receiver->rtp_transport_stats();
    MEDIA_CHECK_EQ(stats.rtcp_datagrams, 1U);
    MEDIA_CHECK_EQ(stats.rtcp_blocks, 3U);
    MEDIA_CHECK_EQ(stats.sender_reports, 1U);
    MEDIA_CHECK_EQ(stats.receiver_reports, 1U);
    MEDIA_CHECK_EQ(stats.nack_received, 1U);
    MEDIA_CHECK_EQ(stats.rtt_samples, 1U);
    MEDIA_CHECK_EQ(stats.rtx_sent, 1U);
    MEDIA_CHECK_EQ(transport->rtt_estimator().sample_count(), 1U);
    MEDIA_CHECK_EQ(transport->rtt_estimator().last_rtt_ms(), 31U);
    MEDIA_CHECK_EQ(transport->nack_scheduler().rtt_ms(), 31U);
    MEDIA_CHECK_EQ(receiver->frames_delivered(), 0U);
}

/// @brief 管线 RTP 回环的一次运行结果。
struct PipelineRtpE2eResult {
    bool opened = false;              ///< 收发两端是否创建成功。
    bool ok = false;                  ///< 是否 3 帧全部交付且校验和一致。
    std::uint64_t delivered = 0;      ///< 解码交付帧数。
    std::uint64_t dropped = 0;        ///< 解码失败/掉帧数。
    std::uint64_t bytes_sent = 0;     ///< 发送编码字节数。
    std::uint64_t bytes_received = 0; ///< 接收编码字节数。
    std::uint64_t last_checksum = 0;  ///< 最后一帧解码校验和。
    std::uint64_t expected_checksum = 0;  ///< 期望校验和。
    RtpTransportStats sender_stats;   ///< 发送端 RTP 统计。
    RtpTransportStats receiver_stats; ///< 接收端 RTP 统计。
};

/// @brief 真实 UDP 回环：管线开关开启，明文或 SRTP 密文发送 3 帧。
PipelineRtpE2eResult RunPipelineRtpLoopback(bool cipher) {
    PipelineRtpE2eResult result;
    const MediaConfig config = MakePipelineRtpConfig();
    std::string error;
    auto receiver = MediaReceiver::Create(config, &error);
    if (!receiver) {
        return result;
    }
    auto sender = MediaSender::Create(config, receiver->local_port(), &error);
    if (!sender) {
        return result;
    }
    if (receiver->rtp_transport() == nullptr || sender->rtp_transport() == nullptr) {
        return result;
    }
    receiver->SetRtpPeerPort(sender->local_port());
    result.opened = true;

    SrtpSession send_session;
    SrtpSession recv_session;
    if (cipher) {
        const auto set_key = [](SrtpSession& session) {
            return session.SetMasterKey(kRtpMasterKey, sizeof(kRtpMasterKey), kRtpMasterSalt,
                                        sizeof(kRtpMasterSalt));
        };
        if (!set_key(send_session) || !set_key(recv_session)) {
            return result;
        }
        sender->rtp_transport()->SetProtector(
            [&send_session](const std::uint8_t* data, std::size_t bytes, bool is_rtcp,
                            std::vector<std::uint8_t>* out) {
                (void)is_rtcp;
                RtpPacketView view;
                return RtpPacketView::Parse(data, bytes, &view) &&
                       send_session.Protect(data, bytes, 0, view.sequence, out);
            });
        receiver->rtp_transport()->SetDecryptor(
            [&recv_session](const std::uint8_t* data, std::size_t bytes, bool is_rtcp,
                            std::vector<std::uint8_t>* out) {
                (void)is_rtcp;
                return recv_session.Unprotect(data, bytes, 0, out);
            });
    }

    const PipelineRtpFrame expected = MakePipelineRtpFrame(96, 64);
    result.expected_checksum = expected.checksum;
    constexpr int kFrames = 3;
    for (int index = 0; index < kFrames; ++index) {
        std::size_t encoded_bytes = 0;
        if (!sender->SendNext(nullptr, &encoded_bytes)) {
            return result;
        }
        result.bytes_sent += encoded_bytes;
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (receiver->frames_delivered() <= static_cast<std::uint64_t>(index) &&
               std::chrono::steady_clock::now() < deadline) {
            receiver->Pump(2);
        }
    }
    const auto drain_deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (receiver->frames_delivered() < static_cast<std::uint64_t>(kFrames) &&
           std::chrono::steady_clock::now() < drain_deadline) {
        receiver->Pump(2);
    }

    result.delivered = receiver->frames_delivered();
    result.dropped = receiver->frames_dropped();
    result.bytes_received = receiver->bytes_received();
    result.last_checksum = receiver->last_frame().Checksum();
    result.sender_stats = sender->rtp_transport()->stats();
    result.receiver_stats = receiver->rtp_transport_stats();
    result.ok = result.delivered == static_cast<std::uint64_t>(kFrames) &&
                result.dropped == 0 && result.last_checksum == result.expected_checksum;
    return result;
}

/// @brief ④ 明文 / SRTP 密文两种模式走同一条管线 RTP 路径。
void TestPipelineRtpPlainAndCipher() {
    const PipelineRtpE2eResult plain = RunPipelineRtpLoopback(false);
    const PipelineRtpE2eResult cipher = RunPipelineRtpLoopback(true);
    MEDIA_CHECK(plain.opened);
    MEDIA_CHECK(cipher.opened);
    MEDIA_CHECK(plain.ok);
    MEDIA_CHECK(cipher.ok);
    MEDIA_CHECK_EQ(plain.delivered, 3U);
    MEDIA_CHECK_EQ(cipher.delivered, 3U);
    MEDIA_CHECK_EQ(plain.dropped, 0U);
    MEDIA_CHECK_EQ(cipher.dropped, 0U);
    MEDIA_CHECK_EQ(plain.bytes_received, plain.bytes_sent);
    MEDIA_CHECK_EQ(cipher.bytes_received, cipher.bytes_sent);
    MEDIA_CHECK_EQ(plain.last_checksum, plain.expected_checksum);
    MEDIA_CHECK_EQ(cipher.last_checksum, cipher.expected_checksum);
    MEDIA_CHECK_GE(plain.receiver_stats.rtp_packets, 1U);
    MEDIA_CHECK_GE(cipher.receiver_stats.rtp_packets, 1U);
    MEDIA_CHECK_EQ(plain.receiver_stats.decrypt_failures, 0U);
    MEDIA_CHECK_EQ(cipher.receiver_stats.decrypt_failures, 0U);
    MEDIA_CHECK_EQ(cipher.receiver_stats.protect_failures, 0U);
    MEDIA_CHECK_EQ(cipher.sender_stats.protect_failures, 0U);
    MEDIA_CHECK_EQ(plain.sender_stats.protect_failures, 0U);
}

/// @brief 当前进程线程数（Linux /proc；失败或非 Linux 返回 0）。
std::size_t ProcThreadCount() {
#if defined(_WIN32)
    // Windows 无 /proc；调用方在返回 0 时跳过线程数断言。
    return 0;
#else
    DIR* dir = opendir("/proc/self/task");
    if (dir == nullptr) {
        return 0;
    }
    std::size_t count = 0;
    while (readdir(dir) != nullptr) {
        ++count;
    }
    closedir(dir);
    return count;
#endif
}

/// @brief ⑤ 关闭/析构：反复创建销毁 RTP 管线，线程数不增长、无崩溃。
void TestPipelineRtpLifecycle() {
    const std::size_t threads_before = ProcThreadCount();
#if !defined(_WIN32)
    MEDIA_CHECK(threads_before > 0);  // 仅 /proc 可用的 Linux 上有效
#endif
    for (int round = 0; round < 3; ++round) {
        MediaConfig config = MakePipelineRtpConfig();
        std::string error;
        auto receiver = MediaReceiver::Create(config, &error);
        MEDIA_CHECK(receiver != nullptr);
        if (!receiver) {
            return;
        }
        auto sender = MediaSender::Create(config, receiver->local_port(), &error);
        MEDIA_CHECK(sender != nullptr);
        if (!sender) {
            return;
        }
        receiver->SetRtpPeerPort(sender->local_port());
        std::size_t encoded_bytes = 0;
        MEDIA_CHECK(sender->SendNext(nullptr, &encoded_bytes));
        bool delivered = false;
        for (int spin = 0; spin < 200 && !delivered; ++spin) {
            receiver->Pump(2);
            delivered = receiver->frames_delivered() == 1U;
        }
        MEDIA_CHECK(delivered);
    }
    if (threads_before != 0) {
        MEDIA_CHECK_EQ(ProcThreadCount(), threads_before);
    }
}

}  // namespace
int main() {
    TestUdpEndpoint();
    TestSenderReceiverRoundTrip();
    TestReordering();
    TestMissingFragmentTimeout();
    TestInProcessLink();
    TestMalformedDatagram();
    TestRtpFrameJitterDelivery();
    TestRtcpCompoundDemux();
    TestRtpPlainAndCipherModes();
    TestRtpLegacyPacketPath();
    TestPipelineLegacyPathUnchanged();
    TestPipelineRtpReorderedFrame();
    TestPipelineRtpLossDropsFrame();
    TestPipelineRtpRtcpDemux();
    TestPipelineRtpPlainAndCipher();
    TestPipelineRtpLifecycle();
    return media_test::Finish("test_transport");
}
