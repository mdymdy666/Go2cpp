/**
 * @file test_pacer.cpp
 * @brief G14 验收测试：TWCC 线格式 round-trip（丢包/乱序/run-length 压缩）、
 *        GCC 接线（延迟上升降速、平稳升速、丢包 >10% 兜底）、Pacer 5ms 预算
 *        （预算内/超预算/欠债/空队列不空转）。
 *
 * @details G14 补测（本文件后半部分）覆盖两个自报缺口：
 *          - **probe cluster + padding**：`Pacer::StartProbe` 的额度内无视预算、
 *            额度用尽回到预算、中途队列满；`Pacer::EnqueuePadding` 的
 *            is_padding/id 标记、0 字节与超 MTU 边界、TWCC 反馈排除；
 *          - **跨时钟域 underuse**：滑动最小基线 + 安全余量映射后，RTT
 *            50ms→30ms 的下降序列产生**负 delta** 并被检出（不再恒 0）。
 *
 * @details 所有时间都是模拟的微秒/毫秒，测试不 sleep、不读真实时钟；随机量
 *          用固定种子，可逐次复现。TWCC 用例走「发送历史 → builder → RTCP
 *          字节 → ParseTwccFeedback → Resolve → BweGcc」的完整闭环，而不是
 *          直接构造结构体，保证线格式与接线同时被覆盖。
 * @author go2cpp contributors
 * @date 2026-11-13
 * @copyright MIT License
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <random>
#include <vector>

#include "go2cpp/bento/net/bwe_gcc.hpp"
#include "go2cpp/media/gcc_controller.hpp"
#include "go2cpp/media/pacer.hpp"
#include "go2cpp/media/rtp_packet.hpp"
#include "go2cpp/media/twcc.hpp"
#include "media_test_util.hpp"

// 统一把数值比较收敛到 long long：测试里 size_t/uint16_t/int64_t 混比时
// 不会触发 -Wsign-compare（构建带 -Werror）。
#define CHECK(condition) MEDIA_CHECK(condition)
#define CHECK_EQ(actual, expected) \
    MEDIA_CHECK(static_cast<long long>(actual) == static_cast<long long>(expected))
#define CHECK_GE(actual, expected) \
    MEDIA_CHECK(static_cast<long long>(actual) >= static_cast<long long>(expected))
#define CHECK_LE(actual, expected) \
    MEDIA_CHECK(static_cast<long long>(actual) <= static_cast<long long>(expected))
#define CHECK_GT(actual, expected) \
    MEDIA_CHECK(static_cast<long long>(actual) > static_cast<long long>(expected))
#define CHECK_LT(actual, expected) \
    MEDIA_CHECK(static_cast<long long>(actual) < static_cast<long long>(expected))
#define CHECK_CLOSE(actual, expected, tolerance) \
    MEDIA_CHECK(std::fabs((actual) - (expected)) <= (tolerance))

namespace {

using go2cpp::bento::BweGccConfig;
using go2cpp::bento::GccTrendState;
using go2cpp::media::GccCongestionController;
using go2cpp::media::GccControllerConfig;
using go2cpp::media::kPacerAudioPriority;
using go2cpp::media::kPacerPaddingIdFlag;
using go2cpp::media::kPacerPaddingPriority;
using go2cpp::media::kPacerVideoPriority;
using go2cpp::media::IntervalBudget;
using go2cpp::media::Pacer;
using go2cpp::media::PacerConfig;
using go2cpp::media::PacerPacket;
using go2cpp::media::ParseTwccExtension;
using go2cpp::media::ParseTwccFeedback;
using go2cpp::media::RtpPacketView;
using go2cpp::media::TwccExtension;
using go2cpp::media::TwccExtensionFormat;
using go2cpp::media::TwccFeedback;
using go2cpp::media::TwccFeedbackBuilder;
using go2cpp::media::TwccFeedbackBuilderConfig;
using go2cpp::media::TwccPacketState;
using go2cpp::media::TwccPacketStatus;
using go2cpp::media::TwccSendHistory;
using go2cpp::media::WriteTwccExtension;

constexpr std::int64_t kMs = 1000;
constexpr std::uint8_t kTwccExtensionId = 3;

/// @brief 构造一个最小 RTP 包（固定头 + 全零负载）。
std::vector<std::uint8_t> MakeRtpPacket(std::uint16_t sequence, std::size_t payload_bytes = 100,
                                        std::uint8_t csrc_count = 0) {
    std::vector<std::uint8_t> packet(12 + 4 * static_cast<std::size_t>(csrc_count) + payload_bytes,
                                     0);
    packet[0] = static_cast<std::uint8_t>(0x80 | (csrc_count & 0x0F));
    packet[1] = 96;  // PT
    packet[2] = static_cast<std::uint8_t>((sequence >> 8) & 0xFF);
    packet[3] = static_cast<std::uint8_t>(sequence & 0xFF);
    packet[8] = 0x11;
    packet[9] = 0x22;
    packet[10] = 0x33;
    packet[11] = 0x44;
    return packet;
}

bool ParseExtension(const std::vector<std::uint8_t>& packet, std::uint8_t id, TwccExtension* out) {
    return ParseTwccExtension(packet.data(), packet.size(), id, out);
}

// ---------------------------------------------------------------------------
// 1. RTP 头扩展 round-trip
// ---------------------------------------------------------------------------

void TestRtpExtensionRoundTrip() {
    // 1a. 无扩展包 → 写 2 字节 TWCC → 解析回读，负载偏移正确。
    {
        std::vector<std::uint8_t> packet = MakeRtpPacket(7);
        const std::size_t before = packet.size();
        CHECK(WriteTwccExtension(&packet, kTwccExtensionId, 0x1234,
                                 TwccExtensionFormat::kTwoByte));
        CHECK_EQ(packet.size(), before + 8);  // 4B 扩展头 + 4B 数据（2B 元素 + 2B padding）
        RtpPacketView view;
        CHECK(RtpPacketView::Parse(packet.data(), packet.size(), &view));
        CHECK_EQ(view.payload_offset, 20U);
        CHECK_EQ(view.payload_bytes, 100);
        TwccExtension extension;
        CHECK(ParseExtension(packet, kTwccExtensionId, &extension));
        CHECK_EQ(extension.transport_sequence, 0x1234);
        CHECK_EQ(extension.bytes, 2);
        CHECK_EQ(extension.format, TwccExtensionFormat::kTwoByte);
    }
    // 1b. one-byte 格式：只保留低 8 位。
    {
        std::vector<std::uint8_t> packet = MakeRtpPacket(8);
        CHECK(WriteTwccExtension(&packet, 5, 0x01FF, TwccExtensionFormat::kOneByte));
        TwccExtension extension;
        CHECK(ParseExtension(packet, 5, &extension));
        CHECK_EQ(extension.transport_sequence, 0x00FF);
        CHECK_EQ(extension.bytes, 1);
        CHECK_EQ(extension.format, TwccExtensionFormat::kOneByte);
    }
    // 1c. 已有扩展时追加第二个元素，两个都能读回，payload 继续后移。
    {
        std::vector<std::uint8_t> packet = MakeRtpPacket(9);
        CHECK(WriteTwccExtension(&packet, 3, 0x1111, TwccExtensionFormat::kTwoByte));
        const std::size_t after_first = packet.size();
        CHECK(WriteTwccExtension(&packet, 4, 0x22, TwccExtensionFormat::kOneByte));
        CHECK_GT(packet.size(), after_first);
        TwccExtension first;
        TwccExtension second;
        CHECK(ParseExtension(packet, 3, &first));
        CHECK(ParseExtension(packet, 4, &second));
        CHECK_EQ(first.transport_sequence, 0x1111);
        CHECK_EQ(second.transport_sequence, 0x22);
        RtpPacketView view;
        CHECK(RtpPacketView::Parse(packet.data(), packet.size(), &view));
        CHECK_EQ(view.payload_offset, packet.size() - 100);
        CHECK_EQ(view.payload_bytes, 100);
    }
    // 1d. 带 CSRC 的包：扩展必须插在 CSRC 之后。
    {
        std::vector<std::uint8_t> packet = MakeRtpPacket(10, 64, 2);
        CHECK(WriteTwccExtension(&packet, 3, 0x3333, TwccExtensionFormat::kTwoByte));
        RtpPacketView view;
        CHECK(RtpPacketView::Parse(packet.data(), packet.size(), &view));
        CHECK_EQ(view.csrc_count, 2);
        CHECK_EQ(view.extension_offset, 20U);
        CHECK_EQ(view.payload_offset, 28U);
        TwccExtension extension;
        CHECK(ParseExtension(packet, 3, &extension));
        CHECK_EQ(extension.transport_sequence, 0x3333);
    }
    // 1e. two-byte profile（0x1000）的包：沿用原 profile 追加。
    {
        std::vector<std::uint8_t> packet = MakeRtpPacket(11);
        packet[0] = static_cast<std::uint8_t>(packet[0] | 0x10);
        const std::uint8_t block[] = {0x10, 0x00, 0x00, 0x01,  // profile 0x1000, 1 word
                                      0x01, 0x02, 0xAA, 0xBB}; // id=1 len=2 data
        packet.insert(packet.begin() + 12, std::begin(block), std::end(block));
        CHECK(WriteTwccExtension(&packet, 5, 0xCAFE, TwccExtensionFormat::kTwoByte));
        TwccExtension extension;
        CHECK(ParseExtension(packet, 5, &extension));
        CHECK_EQ(extension.transport_sequence, 0xCAFE);
        RtpPacketView view;
        CHECK(RtpPacketView::Parse(packet.data(), packet.size(), &view));
        CHECK_EQ(view.extension_profile, 0x1000);
        CHECK_EQ(view.payload_offset, packet.size() - 100);
    }
}

void TestRtpExtensionErrors() {
    std::vector<std::uint8_t> packet = MakeRtpPacket(12);
    TwccExtension extension;
    // 不存在的扩展 ID。
    CHECK(!ParseExtension(packet, 3, &extension));
    // extmap_id=0 非法。
    CHECK(!WriteTwccExtension(&packet, 0, 1, TwccExtensionFormat::kTwoByte));
    // 非法包。
    std::vector<std::uint8_t> tiny(8, 0);
    CHECK(!WriteTwccExtension(&tiny, 3, 1, TwccExtensionFormat::kTwoByte));
    // 未知 profile 的已有扩展：拒绝追加且原包不变。
    std::vector<std::uint8_t> unknown = MakeRtpPacket(13);
    unknown[0] = static_cast<std::uint8_t>(unknown[0] | 0x10);
    const std::uint8_t block[] = {0x0A, 0xBC, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00};
    unknown.insert(unknown.begin() + 12, std::begin(block), std::end(block));
    const std::vector<std::uint8_t> snapshot = unknown;
    CHECK(!WriteTwccExtension(&unknown, 3, 1, TwccExtensionFormat::kTwoByte));
    CHECK(unknown == snapshot);
    // 解析截断的扩展：只保留扩展头，不保留数据。
    std::vector<std::uint8_t> truncated = MakeRtpPacket(14);
    truncated[0] = static_cast<std::uint8_t>(truncated[0] | 0x10);
    // 声称 2 words（8B）扩展数据，但包里只剩 4B：RtpPacketView::Parse 必须拒绝。
    truncated.resize(16);
    truncated[12] = 0xBE;
    truncated[13] = 0xDE;
    truncated[14] = 0x00;
    truncated[15] = 0x02;
    CHECK(!ParseExtension(truncated, 3, &extension));
}

// ---------------------------------------------------------------------------
// 2. TWCC 反馈 round-trip：丢包 + 乱序 + 量化误差
// ---------------------------------------------------------------------------

void TestTwccFeedbackRoundTrip() {
    constexpr std::uint16_t kFirstSequence = 1000;
    constexpr std::size_t kCount = 120;
    TwccFeedbackBuilder builder;
    builder.SetSsrc(0xAABBCCDD, 0x11223344);
    builder.SetBaseSequence(kFirstSequence);

    std::mt19937 rng(20261113);
    std::uniform_int_distribution<int> jitter_us(-3000, 3000);
    std::vector<bool> received(kCount, true);
    std::vector<std::int64_t> arrivals(kCount, -1);
    std::int64_t arrival = 1'000'000;
    for (std::size_t i = 0; i < kCount; ++i) {
        // 每 9 个丢 1 个；最后一个必须收到，保证报告区间覆盖全部。
        received[i] = (i % 9 != 4) || (i + 1 == kCount);
        arrival += 10'000 + jitter_us(rng);
        if (received[i]) {
            arrivals[i] = arrival;
            builder.OnPacket(static_cast<std::uint16_t>(kFirstSequence + i), arrival);
        }
    }
    std::vector<std::uint8_t> rtcp;
    CHECK(builder.Build(&rtcp));
    std::printf("[INFO] twcc round-trip: %zu B for 120 packets\n", rtcp.size());
    CHECK_EQ(rtcp.size() % 4, 0U);
    CHECK_GE(rtcp.size(), 20U);

    TwccFeedback feedback;
    std::string error;
    CHECK(ParseTwccFeedback(rtcp.data(), rtcp.size(), &feedback, &error));
    CHECK_EQ(feedback.base_sequence, kFirstSequence);
    CHECK_EQ(feedback.status_count, kCount);
    CHECK_EQ(feedback.packets.size(), kCount);
    CHECK_EQ(feedback.sender_ssrc, 0xAABBCCDDU);
    CHECK_EQ(feedback.media_ssrc, 0x11223344U);

    std::size_t expected_lost = 0;
    for (std::size_t i = 0; i < kCount; ++i) {
        const TwccPacketStatus& status = feedback.packets[i];
        CHECK_EQ(status.sequence, static_cast<std::uint16_t>(kFirstSequence + i));
        if (!received[i]) {
            ++expected_lost;
            CHECK_EQ(status.state, TwccPacketState::kNotReceived);
            CHECK_EQ(status.arrival_time_us, static_cast<std::int64_t>(-1));
            continue;
        }
        MEDIA_CHECK(status.state == TwccPacketState::kReceivedSmallDelta ||
                    status.state == TwccPacketState::kReceivedLargeDelta);
        // 250µs 量化：每包误差 ≤125µs，发送端以量化时间为基准，不累积。
        const std::int64_t error_us = status.arrival_time_us - arrivals[i];
        CHECK_LE(std::llabs(error_us), 125);
    }
    CHECK_EQ(feedback.lost_count(), expected_lost);
    CHECK_LE(feedback.loss_fraction(), 0.20);

    // 发送历史还原：收到的包全部能对上，时间与反馈一致。
    TwccSendHistory history;
    for (std::size_t i = 0; i < kCount; ++i) {
        history.OnSent(static_cast<std::uint16_t>(kFirstSequence + i),
                       static_cast<std::int64_t>(i) * 10'000, 1200);
    }
    std::vector<go2cpp::media::TwccPacketSample> samples;
    CHECK(history.Resolve(feedback, &samples));
    CHECK_EQ(samples.size(), kCount - expected_lost);
    CHECK_EQ(history.stats().missing, 0U);
    for (const auto& sample : samples) {
        const std::size_t index = static_cast<std::size_t>(sample.sequence - kFirstSequence);
        CHECK_EQ(sample.size_bytes, 1200U);
        CHECK_EQ(sample.send_time_us, static_cast<std::int64_t>(index) * 10'000);
        CHECK_LE(std::llabs(sample.arrival_time_us - arrivals[index]), 125);
    }
}

void TestTwccRunLengthCompression() {
    // 长段同状态：100 收 + 80 丢 + 120 收。前 10 个包做成交替状态以覆盖
    // status-vector chunk，其余长段必须走 run-length chunk。
    constexpr std::uint16_t kFirstSequence = 5000;
    constexpr std::size_t kCount = 300;
    TwccFeedbackBuilder builder;
    builder.SetBaseSequence(kFirstSequence);
    std::vector<bool> received(kCount, true);
    for (std::size_t i = 0; i < 10; ++i) {
        received[i] = (i % 2 == 0);
    }
    for (std::size_t i = 100; i < 180; ++i) {
        received[i] = false;
    }
    std::int64_t arrival = 500'000;
    for (std::size_t i = 0; i < kCount; ++i) {
        if (!received[i]) {
            continue;
        }
        arrival += 5000;
        builder.OnPacket(static_cast<std::uint16_t>(kFirstSequence + i), arrival);
    }
    std::vector<std::uint8_t> rtcp;
    CHECK(builder.Build(&rtcp));
    std::printf("[INFO] twcc run-length: %zu B for 300 packets (rl=%llu sv=%llu)\n",
                rtcp.size(),
                static_cast<unsigned long long>(builder.stats().runlength_chunks),
                static_cast<unsigned long long>(builder.stats().status_vector_chunks));
    CHECK_GT(builder.stats().runlength_chunks, 0U);
    CHECK_GT(builder.stats().status_vector_chunks, 0U);
    // 压缩效果：300 个包的 delta 原始需要 300B，反馈整体应远小于 2×300B。
    CHECK_LT(rtcp.size(), 600U);

    TwccFeedback feedback;
    CHECK(ParseTwccFeedback(rtcp.data(), rtcp.size(), &feedback));
    CHECK_EQ(feedback.status_count, kCount);
    CHECK_EQ(feedback.lost_count(), 85U);
    for (std::size_t i = 0; i < kCount; ++i) {
        if (!received[i]) {
            CHECK_EQ(feedback.packets[i].state, TwccPacketState::kNotReceived);
        } else {
            MEDIA_CHECK(feedback.packets[i].state != TwccPacketState::kNotReceived);
        }
    }
}

void TestTwccFeedbackWrapAround() {
    constexpr std::uint16_t kBase = 65530;
    constexpr std::size_t kCount = 20;
    TwccFeedbackBuilder builder;
    builder.SetBaseSequence(kBase);
    std::int64_t arrival = 100'000;
    for (std::size_t i = 0; i < kCount; ++i) {
        const std::uint16_t sequence = static_cast<std::uint16_t>(kBase + i);
        if (i % 5 == 2) {
            continue;  // 丢包，同时跨越 65535→0 回绕。
        }
        arrival += 8000;
        builder.OnPacket(sequence, arrival);
    }
    std::vector<std::uint8_t> rtcp;
    CHECK(builder.Build(&rtcp));
    TwccFeedback feedback;
    CHECK(ParseTwccFeedback(rtcp.data(), rtcp.size(), &feedback));
    CHECK_EQ(feedback.base_sequence, kBase);
    CHECK_EQ(feedback.status_count, kCount);
    for (std::size_t i = 0; i < kCount; ++i) {
        CHECK_EQ(feedback.packets[i].sequence, static_cast<std::uint16_t>(kBase + i));
    }
}

void TestTwccFeedbackMaxPackets() {
    // 500 个包，单反馈上限 400 → 两次反馈，base 正确前移且无遗漏。
    TwccFeedbackBuilderConfig config;
    config.max_packets_per_feedback = 400;
    TwccFeedbackBuilder builder(config);
    builder.SetBaseSequence(100);
    for (std::size_t i = 0; i < 500; ++i) {
        builder.OnPacket(static_cast<std::uint16_t>(100 + i), 1000 + static_cast<std::int64_t>(i) * 5000);
    }
    std::vector<std::uint8_t> first;
    CHECK(builder.Build(&first));
    std::vector<std::uint8_t> second;
    CHECK(builder.Build(&second));
    TwccFeedback feedback_first;
    TwccFeedback feedback_second;
    CHECK(ParseTwccFeedback(first.data(), first.size(), &feedback_first));
    CHECK(ParseTwccFeedback(second.data(), second.size(), &feedback_second));
    CHECK_EQ(feedback_first.base_sequence, 100U);
    CHECK_EQ(feedback_first.status_count, 400U);
    CHECK_EQ(feedback_second.base_sequence, 500U);
    CHECK_EQ(feedback_second.status_count, 100U);
    CHECK_EQ(builder.pending_packets(), 0U);
    CHECK(!builder.Build(&second));  // 没有新包：不应产生空反馈。
}

void TestTwccFeedbackParseErrors() {
    TwccFeedbackBuilder builder;
    builder.SetBaseSequence(1);
    builder.OnPacket(1, 10'000);
    builder.OnPacket(2, 20'000);
    std::vector<std::uint8_t> rtcp;
    CHECK(builder.Build(&rtcp));

    TwccFeedback feedback;
    std::string error;
    // PT 错误。
    std::vector<std::uint8_t> corrupted = rtcp;
    corrupted[1] = 200;
    CHECK(!ParseTwccFeedback(corrupted.data(), corrupted.size(), &feedback, &error));
    // FMT 错误（RFC 8888 CCFB 是 11，这里必须是 15）。
    corrupted = rtcp;
    corrupted[0] = 0x8B;
    CHECK(!ParseTwccFeedback(corrupted.data(), corrupted.size(), &feedback));
    // 截断：length 字段指向的长度比实际缓冲大。
    CHECK(!ParseTwccFeedback(rtcp.data(), rtcp.size() - 4, &feedback));
    // status count 超过 16384。
    corrupted = rtcp;
    corrupted[14] = 0xFF;
    corrupted[15] = 0xFF;
    CHECK(!ParseTwccFeedback(corrupted.data(), corrupted.size(), &feedback));
    // 空指针。
    CHECK(!ParseTwccFeedback(nullptr, 0, &feedback));

    // run-length chunk 长度为 0 必须拒绝（否则解析器原地打转）。
    std::vector<std::uint8_t> zero_run(24, 0);
    zero_run[0] = 0x8F;
    zero_run[1] = 205;
    zero_run[3] = 5;  // length = 5 words → 24 字节
    zero_run[12] = 0x00;
    zero_run[13] = 0x05;  // base=5
    zero_run[14] = 0x00;
    zero_run[15] = 0x01;  // count=1
    zero_run[20] = 0x00;  // run-length chunk：状态 0、run 0
    zero_run[21] = 0x00;
    CHECK(!ParseTwccFeedback(zero_run.data(), zero_run.size(), &feedback));

    // 保留状态 11（symbol=3）无法确定 delta 长度，必须拒绝。
    std::vector<std::uint8_t> reserved(24, 0);
    reserved[0] = 0x8F;
    reserved[1] = 205;
    reserved[3] = 5;
    reserved[14] = 0x00;
    reserved[15] = 0x01;
    reserved[20] = 0x80;  // status vector：S=0，1 字节符号
    reserved[21] = 0xC0;  // 第一个符号 = 3（保留）
    CHECK(!ParseTwccFeedback(reserved.data(), reserved.size(), &feedback));
}

void TestTwccSendHistory() {
    TwccSendHistory history(100);
    for (std::size_t i = 0; i < 150; ++i) {
        history.OnSent(static_cast<std::uint16_t>(i), static_cast<std::int64_t>(i) * 1000, 800);
    }
    CHECK_EQ(history.size(), 100U);
    CHECK_EQ(history.stats().evicted, 50U);

    // 反馈里既有窗口内的包，也有已被淘汰的包。
    TwccFeedback feedback;
    feedback.base_sequence = 0;
    feedback.status_count = 150;
    feedback.packets.resize(150);
    for (std::size_t i = 0; i < 150; ++i) {
        feedback.packets[i].sequence = static_cast<std::uint16_t>(i);
        feedback.packets[i].state = TwccPacketState::kReceivedSmallDelta;
        feedback.packets[i].arrival_time_us = static_cast<std::int64_t>(i) * 1000 + 5000;
    }
    std::vector<go2cpp::media::TwccPacketSample> samples;
    CHECK(history.Resolve(feedback, &samples));
    CHECK_EQ(samples.size(), 100U);
    CHECK_EQ(history.stats().missing, 50U);
    CHECK_EQ(samples.front().sequence, 50U);
    CHECK_EQ(samples.front().send_time_us, 50'000);

    // 半解析反馈（packets 数与 status_count 不符）必须拒绝。
    feedback.status_count = 151;
    CHECK(!history.Resolve(feedback, &samples));
}

// ---------------------------------------------------------------------------
// 3. GCC 接线
// ---------------------------------------------------------------------------

/// @brief 闭环喂包器：每包建一次反馈，走真实 RTCP 字节路径。
class GccLoop {
   public:
    GccLoop() {
        m_builder.SetSsrc(0x01020304, 0x05060708);
    }

    void Feed(std::int64_t send_us, std::int64_t arrival_us, bool received = true,
              std::size_t bytes = 1200) {
        const std::uint16_t sequence = m_controller.AllocateTransportSequence();
        m_controller.OnRtpSent(sequence, send_us, bytes);
        if (received) {
            m_builder.OnPacket(sequence, arrival_us);
        }
        std::vector<std::uint8_t> rtcp;
        if (m_builder.Build(&rtcp)) {
            m_controller.FeedTwcc(rtcp.data(), rtcp.size(), arrival_us);
        }
    }

    GccCongestionController& controller() { return m_controller; }

   private:
    GccCongestionController m_controller;
    TwccFeedbackBuilder m_builder;
};

void TestGccStableIncrease() {
    GccLoop loop;
    std::int64_t send_us = 0;
    std::int64_t arrival_us = 40'000;  // 固定单程延迟 40ms（映射后 delta=0）
    const std::uint64_t initial = loop.controller().TargetBitrate();
    for (int i = 0; i < 80; ++i) {
        send_us += 10'000;
        arrival_us += 10'000;
        loop.Feed(send_us, arrival_us);
    }
    const std::uint64_t after = loop.controller().TargetBitrate();
    std::printf("[INFO] gcc stable: initial=%llu after=%llu B/s trend=%.4f\n",
                static_cast<unsigned long long>(initial),
                static_cast<unsigned long long>(after), loop.controller().gcc().trend());
    CHECK_GT(after, initial);
    CHECK_EQ(loop.controller().state(), GccTrendState::kNormal);
    CHECK_EQ(loop.controller().stats().loss_backoff_events, 0U);
    CHECK_EQ(loop.controller().stats().samples_dropped, 0U);
    CHECK_GT(loop.controller().stats().samples_fed, 70U);
}

void TestGccDelayRiseDecreasesRate() {
    GccLoop loop;
    std::int64_t send_us = 0;
    std::int64_t arrival_us = 40'000;
    // 先把稳定链路跑热，让 AIMD 有增长基准。
    for (int i = 0; i < 60; ++i) {
        send_us += 10'000;
        arrival_us += 10'000;
        loop.Feed(send_us, arrival_us);
    }
    const std::uint64_t before = loop.controller().TargetBitrate();
    // 排队增长：发送 10ms/包，到达 13ms/包，累计延迟以 3ms/包上升。
    for (int i = 0; i < 100; ++i) {
        send_us += 10'000;
        arrival_us += 13'000;
        loop.Feed(send_us, arrival_us);
    }
    const std::uint64_t after = loop.controller().TargetBitrate();
    std::printf("[INFO] gcc delay-rise: before=%llu after=%llu B/s trend=%.4f "
                "modified=%.2f threshold=%.2f decreases=%llu\n",
                static_cast<unsigned long long>(before),
                static_cast<unsigned long long>(after), loop.controller().gcc().trend(),
                loop.controller().gcc().modified_trend(), loop.controller().gcc().threshold(),
                static_cast<unsigned long long>(loop.controller().gcc().stats().decreases));
    CHECK_EQ(loop.controller().state(), GccTrendState::kOverusing);
    CHECK_GT(loop.controller().gcc().stats().decreases, 0U);
    CHECK_LT(after, before);
    CHECK_GT(loop.controller().gcc().accumulated_delay_ms(), 0.0);
    CHECK_EQ(loop.controller().stats().loss_backoff_events, 0U);

    // 延迟回到平稳：GCC 不再降速，AIMD 在 hold 之后恢复增长。
    const std::uint64_t dropped = after;
    for (int i = 0; i < 120; ++i) {
        send_us += 10'000;
        arrival_us += 10'000;
        loop.Feed(send_us, arrival_us);
    }
    const std::uint64_t recovered = loop.controller().TargetBitrate();
    std::printf("[INFO] gcc recovery: dropped=%llu recovered=%llu B/s state=%s\n",
                static_cast<unsigned long long>(dropped),
                static_cast<unsigned long long>(recovered),
                go2cpp::bento::GccTrendStateName(loop.controller().state()));
    CHECK_GT(recovered, dropped);
}

void TestGccLossBackoff() {
    GccCongestionController controller;
    TwccFeedbackBuilder builder;
    builder.SetSsrc(1, 2);
    std::int64_t now_us = 0;
    std::int64_t arrival_us = 0;
    // 稳定链路，40 包分 4 批反馈，每批 10 个包丢 2 个（20%）。
    for (int batch = 0; batch < 4; ++batch) {
        for (int i = 0; i < 10; ++i) {
            const std::uint16_t sequence = controller.AllocateTransportSequence();
            now_us += 10'000;
            controller.OnRtpSent(sequence, now_us, 1000);
            if (i != 3 && i != 7) {
                arrival_us = now_us + 30'000;
                builder.OnPacket(sequence, arrival_us);
            }
        }
        std::vector<std::uint8_t> rtcp;
        CHECK(builder.Build(&rtcp));
        CHECK(controller.FeedTwcc(rtcp.data(), rtcp.size(), now_us));
        if (batch == 0) {
            CHECK_EQ(controller.stats().loss_backoff_events, 1U);
            CHECK_CLOSE(controller.stats().last_loss_fraction, 0.2, 0.001);
        }
    }
    CHECK_GE(controller.stats().loss_backoff_events, 1U);
    MEDIA_CHECK(controller.loss_fraction() > 0.10);
    const std::uint64_t target = controller.TargetBitrate();
    const std::uint64_t delay_based = controller.delay_based_bitrate();
    CHECK_LE(target, delay_based);
    CHECK_GT(controller.loss_based_bitrate(), 0U);
    CHECK_LT(controller.loss_based_bitrate(), delay_based);
    // 兜底后目标码率比「纯延迟梯度」低（loss-based 生效）。
    std::printf("[INFO] gcc loss-backoff: target=%llu delay=%llu loss=%llu B/s "
                "events=%llu last_loss=%.3f\n",
                static_cast<unsigned long long>(target),
                static_cast<unsigned long long>(delay_based),
                static_cast<unsigned long long>(controller.loss_based_bitrate()),
                static_cast<unsigned long long>(controller.stats().loss_backoff_events),
                controller.loss_fraction());
    CHECK_LT(target, delay_based);
}

void TestGccOutOfOrderAndOverlap() {
    GccCongestionController controller;
    TwccFeedbackBuilder builder;
    builder.SetSsrc(1, 2);
    std::int64_t send_us = 0;
    // 乱序到达：后发包先到（arrival 回退），适配层必须钳制而不是崩溃/误降。
    for (int i = 0; i < 40; ++i) {
        const std::uint16_t sequence = controller.AllocateTransportSequence();
        send_us += 10'000;
        controller.OnRtpSent(sequence, send_us, 1000);
        // 每 4 包提前到达（乱序）：比前一包早到，映射到发送端时钟后
        // 会落到 send 之下，触发适配层的钳制。
        const std::int64_t arrival_us =
            send_us + ((i > 0 && i % 4 == 0) ? 1'000 : 20'000);
        builder.OnPacket(sequence, arrival_us);
        std::vector<std::uint8_t> rtcp;
        CHECK(builder.Build(&rtcp));
        CHECK(controller.FeedTwcc(rtcp.data(), rtcp.size(), send_us));
    }
    CHECK_GT(controller.stats().samples_fed, 20U);
    // 默认安全余量下，乱序回退由「到达时间回退钳制」吸收，不再落到 send 之下。
    CHECK_EQ(controller.stats().arrival_clamps, 0U);
    CHECK_EQ(controller.stats().samples_dropped, 0U);
    CHECK_GT(controller.stats().samples_fed, 20U);

    // 安全余量刻意设为 0：延迟下降/乱序的样本会落到 send 之下，必须由
    // 下限钳制兜底（保留「坏时钟不喂给 BweGcc」这条路径的覆盖）。
    GccControllerConfig clamp_config;
    clamp_config.arrival_safety_margin_us = 0;
    GccCongestionController clamped(clamp_config);
    TwccFeedbackBuilder clamp_builder;
    clamp_builder.SetSsrc(1, 2);
    std::int64_t clamp_send_us = 0;
    for (int i = 0; i < 40; ++i) {
        const std::uint16_t sequence = clamped.AllocateTransportSequence();
        clamp_send_us += 10'000;
        clamped.OnRtpSent(sequence, clamp_send_us, 1000);
        const std::int64_t arrival_us =
            clamp_send_us + ((i > 0 && i % 4 == 0) ? 5'000 : 20'000);
        clamp_builder.OnPacket(sequence, arrival_us);
        std::vector<std::uint8_t> rtcp;
        CHECK(clamp_builder.Build(&rtcp));
        CHECK(clamped.FeedTwcc(rtcp.data(), rtcp.size(), clamp_send_us));
    }
    CHECK_GT(clamped.stats().arrival_clamps, 0U);

    // 重叠反馈：同一个包被报告两次，第二次的发送时间回退，必须被过滤。
    TwccFeedback overlap;
    overlap.base_sequence = 0;
    overlap.status_count = 2;
    overlap.packets.resize(2);
    overlap.packets[0].sequence = 0;
    overlap.packets[0].state = TwccPacketState::kReceivedSmallDelta;
    overlap.packets[0].arrival_time_us = 10'000;
    overlap.packets[1].sequence = 1;
    overlap.packets[1].state = TwccPacketState::kReceivedSmallDelta;
    overlap.packets[1].arrival_time_us = 20'000;
    const std::uint64_t dropped_before = controller.stats().samples_dropped;
    CHECK(controller.FeedTwcc(overlap, send_us));
    CHECK_GT(controller.stats().samples_dropped, dropped_before);
}

// ---------------------------------------------------------------------------
// 4. Pacer 预算
// ---------------------------------------------------------------------------

PacerConfig BudgetConfig(std::uint64_t rate, bool allow_debt) {
    PacerConfig config;
    config.budget_window_ms = 5.0;
    config.min_burst_bytes = 0;
    config.initial_bitrate_bytes_per_sec = rate;
    config.allow_packet_debt = allow_debt;
    return config;
}

PacerPacket MakePacerPacket(std::uint64_t id, std::uint32_t bytes,
                            std::uint8_t priority = go2cpp::media::kPacerVideoPriority) {
    PacerPacket packet;
    packet.id = id;
    packet.size_bytes = bytes;
    packet.priority = priority;
    return packet;
}

void TestIntervalBudgetWindow() {
    IntervalBudget budget(125'000, 5.0);  // 1 Mbps → 5ms = 625B
    CHECK_EQ(budget.capacity_bytes(), 625);
    CHECK_EQ(budget.Increase(5000), 625);
    CHECK_EQ(budget.Increase(5000), 0);  // 封顶，不再增长
    budget.Use(625);
    CHECK_EQ(budget.Increase(5000), 625);
    CHECK_EQ(budget.Increase(-1000), 0);
    // 低码率下的分数预算：1500 B/s × 1ms = 1.5B，余数跨调用累积。
    IntervalBudget slow(1500, 5.0);
    CHECK_EQ(slow.capacity_bytes(), 7);
    CHECK_EQ(slow.Increase(1000), 1);
    CHECK_EQ(slow.Increase(1000), 2);  // 1 + 1.5 = 2.5 → 2
    // 码率切换后容量重算，已有预算被钳制。
    IntervalBudget resized(1'000'000, 5.0);
    CHECK_EQ(resized.capacity_bytes(), 5000);
    resized.Reset(6000);
    resized.SetRate(125'000);
    CHECK_EQ(resized.capacity_bytes(), 625);
    CHECK_EQ(resized.bytes_remaining(), 625);
}

void TestPacerBudgetWindow() {
    Pacer pacer(BudgetConfig(125'000, false));
    CHECK(pacer.Enqueue(MakePacerPacket(1, 400), 0));
    CHECK(pacer.Enqueue(MakePacerPacket(2, 400), 0));
    CHECK(pacer.Enqueue(MakePacerPacket(3, 400), 0));
    std::vector<PacerPacket> ready;
    // t=0：初始一个 5ms 窗口 625B → 只发 1 个 400B，第二个被预算挡住。
    CHECK_EQ(pacer.Process(0, &ready), 1U);
    CHECK_EQ(pacer.stats().budget_blocks, 1U);
    CHECK_EQ(pacer.stats().sent_bytes, 400U);
    // 同一时刻再调一次：没有新预算，不应多发。
    CHECK_EQ(pacer.Process(0, &ready), 0U);
    CHECK_EQ(pacer.stats().sent_bytes, 400U);
    // +5ms：补 625B（封顶 625），再发 1 个。
    CHECK_EQ(pacer.Process(5'000, &ready), 1U);
    CHECK_EQ(pacer.Process(10'000, &ready), 1U);
    CHECK_EQ(pacer.queue_size(), 0U);
    CHECK_EQ(pacer.stats().sent_packets, 3U);
    // 15ms 只发出 1200B = 80KB/s，低于 125KB/s 的目标码率：预算窗口确实在限速。
    CHECK_LE(pacer.stats().sent_bytes, 3U * 400U);
    CHECK_EQ(pacer.NextSendTimeUs(), std::numeric_limits<std::int64_t>::max());
}

void TestPacerDebtAndNextSendTime() {
    Pacer pacer(BudgetConfig(125'000, true));
    CHECK(pacer.Enqueue(MakePacerPacket(1, 1200), 0));
    std::vector<PacerPacket> ready;
    // 初始预算 625B < 1200B，但允许欠债 → 发出去，预算 -575。
    CHECK_EQ(pacer.Process(0, &ready), 1U);
    CHECK_EQ(pacer.stats().debt_packets, 1U);
    CHECK_EQ(pacer.budget().bytes_remaining(), -575);
    CHECK(pacer.Enqueue(MakePacerPacket(2, 1200), 0));
    CHECK_EQ(pacer.Process(0, &ready), 0U);  // 欠债中，必须等
    CHECK_EQ(pacer.NextSendTimeUs(), 4'600);  // 575B / 125000Bps = 4.6ms
    // 不到时刻仍然不发；到时刻可发（预算刚好 0）。
    CHECK_EQ(pacer.Process(4'000, &ready), 0U);
    CHECK_EQ(pacer.Process(4'600, &ready), 1U);
    CHECK_EQ(pacer.budget().bytes_remaining(), -1200);
}

void TestPacerEmptyQueueNoSpin() {
    Pacer pacer(BudgetConfig(125'000, false));
    std::vector<PacerPacket> ready;
    CHECK_EQ(pacer.Process(0, &ready), 0U);
    CHECK_EQ(pacer.NextSendTimeUs(), std::numeric_limits<std::int64_t>::max());
    // 空队列上反复 tick：不产生发送、预算不越过 5ms 窗口容量。
    for (int i = 1; i <= 1000; ++i) {
        CHECK_EQ(pacer.Process(static_cast<std::int64_t>(i) * 1000, &ready), 0U);
    }
    CHECK_EQ(pacer.stats().sent_packets, 0U);
    CHECK_LE(pacer.budget().bytes_remaining(), pacer.budget().capacity_bytes());
    // 入队后立即可发（初始窗口预算）。
    CHECK(pacer.Enqueue(MakePacerPacket(1, 300), 1'000'000));
    CHECK_EQ(pacer.NextSendTimeUs(), 1'000'000);
    CHECK_EQ(pacer.Process(1'000'000, &ready), 1U);
    CHECK_EQ(pacer.NextSendTimeUs(), std::numeric_limits<std::int64_t>::max());
}

void TestPacerPriority() {
    Pacer pacer(BudgetConfig(1'000'000, false));
    CHECK(pacer.Enqueue(MakePacerPacket(3, 100, go2cpp::media::kPacerPaddingPriority), 0));
    CHECK(pacer.Enqueue(MakePacerPacket(2, 100, go2cpp::media::kPacerVideoPriority), 0));
    CHECK(pacer.Enqueue(MakePacerPacket(1, 100, go2cpp::media::kPacerAudioPriority), 0));
    std::vector<PacerPacket> ready;
    CHECK_EQ(pacer.Process(0, &ready), 3U);
    CHECK_EQ(ready.size(), 3U);
    CHECK_EQ(ready[0].id, 1U);
    CHECK_EQ(ready[1].id, 2U);
    CHECK_EQ(ready[2].id, 3U);
    // not_before 未到的队头挡住本档，但不会乱序发后面的包。
    CHECK(pacer.Enqueue(MakePacerPacket(4, 100, go2cpp::media::kPacerVideoPriority), 0));
    PacerPacket delayed = MakePacerPacket(5, 100, go2cpp::media::kPacerVideoPriority);
    delayed.not_before_us = 50'000;
    CHECK(pacer.Enqueue(delayed, 0));
    ready.clear();
    CHECK_EQ(pacer.Process(0, &ready), 1U);  // 只发 id=4
    CHECK_EQ(ready[0].id, 4U);
    CHECK_EQ(pacer.NextSendTimeUs(), 50'000);
}

void TestPacerQueueLimit() {
    PacerConfig config = BudgetConfig(125'000, false);
    config.max_queue_bytes = 500;
    config.max_queue_packets = 10;
    Pacer pacer(config);
    CHECK(pacer.Enqueue(MakePacerPacket(1, 400), 0));
    CHECK(!pacer.Enqueue(MakePacerPacket(2, 200), 0));
    CHECK_EQ(pacer.stats().rejected_packets, 1U);
    CHECK_EQ(pacer.queue_size(), 1U);
    CHECK_EQ(pacer.queued_bytes(), 400);
    // 空包不占预算，但占队列槽位；发出去不改变预算（仍 ≥ 0）。
    CHECK(pacer.Enqueue(MakePacerPacket(3, 0), 0));
    std::vector<PacerPacket> ready;
    // 初始窗口 625B：400B 包与 0B 包可以在同一轮发出（0B 不耗预算）。
    CHECK_EQ(pacer.Process(0, &ready), 2U);
    CHECK_EQ(pacer.queue_size(), 0U);
}

void TestPacerTracksGccBitrate() {
    // 同一时间轴、同一包序列，只改目标码率：发送字节数必须按码率比例变化。
    auto sent_bytes = [](std::uint64_t rate) {
        PacerConfig config;
        config.budget_window_ms = 5.0;
        config.min_burst_bytes = 0;
        config.initial_bitrate_bytes_per_sec = rate;
        config.allow_packet_debt = false;
        Pacer pacer(config);
        std::vector<PacerPacket> ready;
        for (int step = 0; step < 20; ++step) {
            const std::int64_t now = static_cast<std::int64_t>(step) * 5'000;
            pacer.Enqueue(MakePacerPacket(static_cast<std::uint64_t>(step * 2), 500), now);
            pacer.Enqueue(MakePacerPacket(static_cast<std::uint64_t>(step * 2 + 1), 500), now);
            pacer.Process(now, &ready);
        }
        return pacer.stats().sent_bytes;
    };
    const std::uint64_t high = sent_bytes(400'000);  // 5ms 预算 2000B
    const std::uint64_t low = sent_bytes(100'000);   // 5ms 预算 500B
    std::printf("[INFO] pacer budget: 400KB/s -> %llu B, 100KB/s -> %llu B (20 x 5ms)\n",
                static_cast<unsigned long long>(high), static_cast<unsigned long long>(low));
    CHECK_GT(high, low);
    CHECK_GE(high, low * 2);  // 4 倍码率至少发 2 倍字节（受包粒度限制）
    CHECK_GT(low, 0U);
}

void TestPacerFollowsGccController() {
    // 完整接线：GCC 控制器输出 → Pacer 目标码率。延迟上升后同样 20 个 5ms
    // 周期内可发送的字节数必须下降。
    GccCongestionController controller;
    std::int64_t send_us = 0;
    std::int64_t arrival_us = 30'000;
    TwccFeedbackBuilder builder;
    builder.SetSsrc(1, 2);
    auto feed = [&](std::int64_t send, std::int64_t arrival) {
        const std::uint16_t sequence = controller.AllocateTransportSequence();
        controller.OnRtpSent(sequence, send, 1000);
        builder.OnPacket(sequence, arrival);
        std::vector<std::uint8_t> rtcp;
        if (builder.Build(&rtcp)) {
            controller.FeedTwcc(rtcp.data(), rtcp.size(), arrival);
        }
    };
    for (int i = 0; i < 80; ++i) {
        send_us += 10'000;
        arrival_us += 10'000;
        feed(send_us, arrival_us);
    }
    const std::uint64_t stable_rate = controller.TargetBitrate();
    for (int i = 0; i < 120; ++i) {
        send_us += 10'000;
        arrival_us += 13'000;
        feed(send_us, arrival_us);
    }
    const std::uint64_t congested_rate = controller.TargetBitrate();
    CHECK_LT(congested_rate, stable_rate);

    auto pump = [](std::uint64_t rate) {
        PacerConfig config;
        config.budget_window_ms = 5.0;
        config.min_burst_bytes = 0;
        config.initial_bitrate_bytes_per_sec = rate;
        config.allow_packet_debt = false;
        Pacer pacer(config);
        std::vector<PacerPacket> ready;
        for (int step = 0; step < 40; ++step) {
            const std::int64_t now = static_cast<std::int64_t>(step) * 5'000;
            pacer.Enqueue(MakePacerPacket(static_cast<std::uint64_t>(step * 2), 500), now);
            pacer.Enqueue(MakePacerPacket(static_cast<std::uint64_t>(step * 2 + 1), 500), now);
            pacer.Process(now, &ready);
        }
        return pacer.stats().sent_bytes;
    };
    const std::uint64_t before = pump(stable_rate);
    const std::uint64_t after = pump(congested_rate);
    std::printf("[INFO] gcc->pacer: rate %llu -> %llu B/s, 40 x 5ms sent %llu -> %llu B\n",
                static_cast<unsigned long long>(stable_rate),
                static_cast<unsigned long long>(congested_rate),
                static_cast<unsigned long long>(before), static_cast<unsigned long long>(after));
    CHECK_GT(before, after);
}

// ---------------------------------------------------------------------------
// 5. probe cluster（RFC 8888 probing 的发送侧）
// ---------------------------------------------------------------------------

void TestPacerProbeBypassesBudget() {
    // 125 KB/s → 5ms 窗口 625B；包 1500B。正常模式下允许单包欠债，但 625B
    // 预算只够发出 1 个包。探测额度内必须无视预算连发 5 个。
    // 对照：不启动探测时，同样 8 × 1500B 只能靠「单包欠债」发出 1 个。
    Pacer plain(BudgetConfig(125'000, true));
    std::vector<PacerPacket> ready;
    for (int i = 0; i < 8; ++i) {
        CHECK(plain.Enqueue(MakePacerPacket(static_cast<std::uint64_t>(i + 1), 1500), 0));
    }
    CHECK_EQ(plain.Process(0, &ready), 1U);
    CHECK_EQ(plain.stats().debt_packets, 1U);

    Pacer pacer(BudgetConfig(125'000, true));
    ready.clear();
    for (int i = 0; i < 8; ++i) {
        CHECK(pacer.Enqueue(MakePacerPacket(static_cast<std::uint64_t>(i + 1), 1500), 0));
    }
    pacer.StartProbe(5, 250'000);
    CHECK(pacer.IsProbing());
    CHECK_EQ(pacer.probe_packets_remaining(), 5U);
    CHECK_EQ(pacer.probe_target_bitrate(), 250'000U);
    CHECK_EQ(pacer.stats().probe_rounds, 1U);

    // 5 个探测包全部越预算：预算 625B，5 × 1500B = 7500B 被打成欠债。
    CHECK_EQ(pacer.Process(0, &ready), 5U);
    CHECK_EQ(ready.size(), 5U);
    CHECK_EQ(pacer.stats().probe_packets_sent, 5U);
    CHECK_EQ(pacer.stats().sent_packets, 5U);
    CHECK_EQ(pacer.queue_size(), 3U);
    // 探测把预算打成欠债：发出字节数超过窗口容量。
    CHECK_LT(pacer.budget().bytes_remaining(), 0);
    CHECK_GT(pacer.stats().sent_bytes, pacer.budget().capacity_bytes());
    // 额度用尽 → 立刻退出生效：码率回到正常值。
    CHECK(!pacer.IsProbing());
    CHECK_EQ(pacer.target_bitrate(), 125'000U);
    CHECK_EQ(pacer.normal_bitrate(), 125'000U);
    CHECK_EQ(pacer.probe_target_bitrate(), 125'000U);

    // 第 6 个包回到预算限制：欠债未还完，同一时刻发不出，计入 budget_blocks。
    CHECK_EQ(pacer.Process(0, &ready), 0U);
    CHECK_GT(pacer.stats().budget_blocks, 0U);
    CHECK_GT(pacer.NextSendTimeUs(), 0);
    // 等到欠债还清的时刻：只放出 1 个包，而不是把剩余 3 个一起放出去。
    const std::int64_t payback_us = pacer.NextSendTimeUs();
    CHECK_EQ(pacer.Process(payback_us, &ready), 1U);
    CHECK_EQ(pacer.stats().sent_packets, 6U);
    CHECK_EQ(pacer.queue_size(), 2U);
}

void TestPacerProbeQueueFull() {
    PacerConfig config = BudgetConfig(125'000, true);
    config.max_queue_packets = 6;
    Pacer pacer(config);
    // 探测可在队列为空时启动：额度保留，等包到来才消耗。
    pacer.StartProbe(5, 1'000'000);
    std::vector<PacerPacket> ready;
    CHECK_EQ(pacer.Process(0, &ready), 0U);
    CHECK_EQ(pacer.probe_packets_remaining(), 5U);
    for (int i = 0; i < 6; ++i) {
        CHECK(pacer.Enqueue(MakePacerPacket(static_cast<std::uint64_t>(i + 1), 1500), 0));
    }
    // 探测期间队列上限仍然生效，且入队失败不消耗探测额度。
    CHECK(!pacer.Enqueue(MakePacerPacket(7, 1500), 0));
    CHECK_EQ(pacer.stats().rejected_packets, 1U);
    CHECK_EQ(pacer.probe_packets_remaining(), 5U);

    CHECK_EQ(pacer.Process(0, &ready), 5U);
    CHECK_EQ(pacer.stats().probe_packets_sent, 5U);
    CHECK_EQ(pacer.queue_size(), 1U);
    // 第 6 个包回到预算：探测透支后预算为负，必须先等待偿还。
    CHECK_EQ(pacer.Process(0, &ready), 0U);
    CHECK_GT(pacer.NextSendTimeUs(), 0);
    CHECK_EQ(pacer.Process(pacer.NextSendTimeUs(), &ready), 1U);
    CHECK_EQ(pacer.queue_size(), 0U);
    CHECK_EQ(pacer.stats().sent_packets, 6U);

    // StartProbe(0) 不启动；超过 max_probe_packets 被钳制；CancelProbe 立刻结束。
    PacerConfig clamp_config = BudgetConfig(125'000, true);
    clamp_config.max_probe_packets = 3;
    Pacer clamped(clamp_config);
    clamped.StartProbe(0, 1'000'000);
    CHECK(!clamped.IsProbing());
    clamped.StartProbe(100, 1'000'000);
    CHECK_EQ(clamped.probe_packets_remaining(), 3U);
    CHECK_EQ(clamped.stats().probe_rounds, 1U);
    clamped.CancelProbe();
    CHECK(!clamped.IsProbing());
    CHECK_EQ(clamped.target_bitrate(), 125'000U);
}

// ---------------------------------------------------------------------------
// 6. padding（保持 TWCC 采样密度的可丢弃包）
// ---------------------------------------------------------------------------

void TestPacerPaddingDistinguishable() {
    PacerConfig config = BudgetConfig(1'000'000, true);
    config.max_padding_bytes = 1200;
    Pacer pacer(config);
    CHECK(pacer.Enqueue(MakePacerPacket(7, 300, kPacerVideoPriority), 0));
    CHECK(pacer.EnqueuePadding(200, 0));
    CHECK(pacer.Enqueue(MakePacerPacket(8, 300, kPacerAudioPriority), 0));
    CHECK_EQ(pacer.queue_size(), 3U);
    CHECK_EQ(pacer.stats().padding_enqueued_packets, 1U);
    CHECK_EQ(pacer.stats().padding_enqueued_bytes, 200U);

    std::vector<PacerPacket> ready;
    CHECK_EQ(pacer.Process(0, &ready), 3U);
    CHECK_EQ(ready.size(), 3U);
    // 顺序：音频(8) → 视频(7) → padding（优先级最低，排最后）。
    CHECK_EQ(ready[0].id, 8U);
    CHECK_EQ(ready[1].id, 7U);
    CHECK(ready[2].is_padding);
    CHECK_EQ(ready[2].priority, kPacerPaddingPriority);
    CHECK_EQ(ready[2].size_bytes, 200U);
    // padding 的 id 与应用层 id 空间不相交（高位标记）。
    CHECK((ready[2].id & kPacerPaddingIdFlag) != 0);
    CHECK_EQ(ready[2].id & ~kPacerPaddingIdFlag, 0U);
    // 真实包不带 padding 标记。
    CHECK(!ready[0].is_padding);
    CHECK(!ready[1].is_padding);

    // 模拟应用层（RTX/NACK）重传历史：只收录真实包。
    std::vector<std::uint64_t> app_retransmit_ids;
    std::uint64_t app_bytes = 0;
    for (const PacerPacket& packet : ready) {
        if (packet.is_padding) {
            continue;
        }
        app_retransmit_ids.push_back(packet.id);
        app_bytes += packet.size_bytes;
    }
    CHECK_EQ(app_retransmit_ids.size(), 2U);
    CHECK_EQ(app_bytes, 600U);
    CHECK_EQ(pacer.stats().padding_sent_packets, 1U);
    CHECK_EQ(pacer.stats().padding_sent_bytes, 200U);
    // padding 仍耗预算（总量含 padding），避免 padding 撑爆发送窗口。
    CHECK_EQ(pacer.stats().sent_packets, 3U);
    CHECK_EQ(pacer.stats().sent_bytes, 800U);
    CHECK_EQ(pacer.budget().bytes_remaining(), 5000 - 800);
}

void TestPacerPaddingBounds() {
    PacerConfig config = BudgetConfig(1'000'000, true);
    config.max_padding_bytes = 1200;
    Pacer pacer(config);
    std::vector<PacerPacket> ready;
    // 0 字节非法：不入队、不动预算、不占队列。
    CHECK(!pacer.EnqueuePadding(0, 0));
    CHECK_EQ(pacer.stats().padding_rejected_packets, 1U);
    CHECK_EQ(pacer.stats().padding_enqueued_packets, 0U);
    CHECK_EQ(pacer.queue_size(), 0U);
    // 超过 MTU：钳制到 1200B（而不是溢出/直接丢）。
    CHECK(pacer.EnqueuePadding(2000, 0));
    CHECK_EQ(pacer.stats().padding_clamped_packets, 1U);
    CHECK_EQ(pacer.queued_bytes(), 1200);
    CHECK_EQ(pacer.Process(0, &ready), 1U);
    CHECK_EQ(ready[0].size_bytes, 1200U);
    // 恰好等于 MTU 不钳制。
    CHECK(pacer.EnqueuePadding(1200, 0));
    CHECK_EQ(pacer.stats().padding_clamped_packets, 1U);

    // 队列字节上限：padding 与真实包共用上限。
    PacerConfig tiny = BudgetConfig(1'000'000, true);
    tiny.max_queue_bytes = 150;
    Pacer small(tiny);
    CHECK(!small.EnqueuePadding(200, 0));
    CHECK_EQ(small.stats().padding_rejected_packets, 1U);
    CHECK_EQ(small.stats().rejected_packets, 1U);
    CHECK_EQ(small.queue_size(), 0U);
    CHECK(small.EnqueuePadding(150, 0));
    CHECK_EQ(small.queued_bytes(), 150);
    // 队列包数上限：同样对 padding 生效。
    PacerConfig one_slot = BudgetConfig(1'000'000, true);
    one_slot.max_queue_packets = 1;
    Pacer narrow(one_slot);
    CHECK(narrow.EnqueuePadding(100, 0));
    CHECK(!narrow.EnqueuePadding(100, 0));
    CHECK_EQ(narrow.stats().padding_rejected_packets, 1U);

    // max_padding_bytes=0 归一化为 1200，保证配置错误不会让 padding 全部被钳成 0。
    PacerConfig zero = BudgetConfig(1'000'000, true);
    zero.max_padding_bytes = 0;
    Pacer normalized(zero);
    CHECK(normalized.EnqueuePadding(1200, 0));
    CHECK_EQ(normalized.queued_bytes(), 1200);
}

// ---------------------------------------------------------------------------
// 7. 跨时钟域 underuse：延迟下降必须产生负 delta
// ---------------------------------------------------------------------------

void TestGccDelayDropUnderuse() {
    GccCongestionController controller;
    TwccFeedbackBuilder builder;
    builder.SetSsrc(1, 2);
    std::int64_t send_us = 0;
    std::int64_t rtt_us = 50'000;
    // 接收端时钟与发送端不同 epoch：固定偏移 7s，适配层必须只保留相对变化。
    constexpr std::int64_t kClockBaseUs = 7'000'000;
    auto feed = [&](std::int64_t send, std::int64_t rtt) {
        const std::uint16_t sequence = controller.AllocateTransportSequence();
        controller.OnRtpSent(sequence, send, 1000);
        builder.OnPacket(sequence, send + kClockBaseUs + rtt);
        std::vector<std::uint8_t> rtcp;
        if (builder.Build(&rtcp)) {
            controller.FeedTwcc(rtcp.data(), rtcp.size(), send);
        }
    };
    // 先用 60 个稳定样本（RTT 50ms）跑热 AIMD 与阈值。
    for (int i = 0; i < 60; ++i) {
        send_us += 10'000;
        feed(send_us, rtt_us);
    }
    CHECK_EQ(controller.stats().arrival_clamps, 0U);
    CHECK_GT(controller.stats().samples_fed, 50U);
    const std::uint64_t rate_before = controller.TargetBitrate();

    // RTT 50ms → 30ms：每包 -1ms，共 20 包。旧实现（首样本偏移 + 钳制）会把
    // 这些样本压成 0 delta；新实现必须得到负 delta 并检出 underuse。
    for (int i = 0; i < 20; ++i) {
        send_us += 10'000;
        rtt_us -= 1'000;
        feed(send_us, rtt_us);
    }
    std::printf("[INFO] gcc delay-drop: delta=%.3f ms negative=%llu underuse=%llu "
                "gcc_underuse=%llu state=%s min_rtt=%lld us rate=%llu->%llu\n",
                controller.last_delay_delta_ms(),
                static_cast<unsigned long long>(controller.stats().negative_delay_deltas),
                static_cast<unsigned long long>(controller.stats().underuse_events),
                static_cast<unsigned long long>(controller.gcc().stats().underuse_events),
                go2cpp::bento::GccTrendStateName(controller.state()),
                static_cast<long long>(controller.min_rtt_us()),
                static_cast<unsigned long long>(rate_before),
                static_cast<unsigned long long>(controller.TargetBitrate()));

    CHECK_GT(controller.stats().negative_delay_deltas, 0U);
    CHECK_CLOSE(controller.last_delay_delta_ms(), -1.0, 0.01);
    CHECK_GT(controller.stats().underuse_events, 0U);
    // BweGcc 自身也必须从负 delta 进入 kUnderusing（不是只靠适配层统计）。
    CHECK_GT(controller.gcc().stats().underuse_events, 0U);
    CHECK_EQ(controller.state(), GccTrendState::kUnderusing);
    // 延迟下降不再靠「钳到发送时间」实现。
    CHECK_EQ(controller.stats().arrival_clamps, 0U);
    // 滑动最小基线 = 窗口内最小相对延迟（含未知常数偏移）。
    CHECK_EQ(controller.min_rtt_us(), kClockBaseUs + rtt_us);
    // underuse 是「队列排空」，不降速：目标码率不低于下降前。
    CHECK_GE(controller.TargetBitrate(), rate_before);

    // 对照：安全余量=0 即旧行为（首样本偏移 + 钳制到发送时间）。同一 RTT
    // 50→30ms 序列会全部落到 send 之下被钳成 0 delta，BweGcc 检不出 underuse。
    GccControllerConfig legacy_config;
    legacy_config.arrival_safety_margin_us = 0;
    GccCongestionController legacy(legacy_config);
    TwccFeedbackBuilder legacy_builder;
    legacy_builder.SetSsrc(1, 2);
    std::int64_t legacy_send_us = 0;
    std::int64_t legacy_rtt_us = 50'000;
    auto legacy_feed = [&](std::int64_t send, std::int64_t rtt) {
        const std::uint16_t sequence = legacy.AllocateTransportSequence();
        legacy.OnRtpSent(sequence, send, 1000);
        legacy_builder.OnPacket(sequence, send + kClockBaseUs + rtt);
        std::vector<std::uint8_t> rtcp;
        if (legacy_builder.Build(&rtcp)) {
            legacy.FeedTwcc(rtcp.data(), rtcp.size(), send);
        }
    };
    for (int i = 0; i < 60; ++i) {
        legacy_send_us += 10'000;
        legacy_feed(legacy_send_us, legacy_rtt_us);
    }
    for (int i = 0; i < 20; ++i) {
        legacy_send_us += 10'000;
        legacy_rtt_us -= 1'000;
        legacy_feed(legacy_send_us, legacy_rtt_us);
    }
    std::printf("[INFO] gcc delay-drop legacy(no margin): clamps=%llu "
                "gcc_underuse=%llu state=%s\n",
                static_cast<unsigned long long>(legacy.stats().arrival_clamps),
                static_cast<unsigned long long>(legacy.gcc().stats().underuse_events),
                go2cpp::bento::GccTrendStateName(legacy.state()));
    CHECK_GT(legacy.stats().arrival_clamps, 0U);
    CHECK_EQ(legacy.gcc().stats().underuse_events, 0U);
}

void TestGccDelayDropWithJitter() {
    // 真实场景：RTT 50→30ms 叠加 ±2ms 抖动，每 17 包丢 1 个（≈5.9% < 10%）。
    GccCongestionController controller;
    TwccFeedbackBuilder builder;
    builder.SetSsrc(3, 4);
    std::mt19937 rng(20261113);
    std::uniform_int_distribution<int> jitter_us(-2'000, 2'000);
    std::int64_t send_us = 0;
    std::int64_t rtt_us = 50'000;
    auto feed = [&](std::int64_t send, std::int64_t rtt, bool received) {
        const std::uint16_t sequence = controller.AllocateTransportSequence();
        controller.OnRtpSent(sequence, send, 1000);
        if (received) {
            builder.OnPacket(sequence, send + 3'000'000 + rtt + jitter_us(rng));
        }
    };
    auto flush = [&](std::int64_t now) {
        std::vector<std::uint8_t> rtcp;
        if (builder.Build(&rtcp)) {
            controller.FeedTwcc(rtcp.data(), rtcp.size(), now);
        }
    };
    // 每 20 包一批反馈、每批丢 1 个（5%，低于 10% 兜底阈值）：逐包反馈会把
    // 单包丢失放大成 100% 瞬时丢包率，不代表真实链路。
    int index = 0;
    for (int i = 0; i < 60; ++i) {
        send_us += 10'000;
        feed(send_us, rtt_us, index % 20 != 3);
        if (++index % 20 == 0) {
            flush(send_us);
        }
    }
    for (int i = 0; i < 25; ++i) {
        send_us += 10'000;
        rtt_us -= 1'000;
        feed(send_us, rtt_us, index % 20 != 3);
        if (++index % 20 == 0) {
            flush(send_us);
        }
    }
    std::printf("[INFO] gcc delay-drop+jitter: negative=%llu underuse=%llu "
                "clamps=%llu loss=%.3f backoff=%llu\n",
                static_cast<unsigned long long>(controller.stats().negative_delay_deltas),
                static_cast<unsigned long long>(controller.stats().underuse_events),
                static_cast<unsigned long long>(controller.stats().arrival_clamps),
                controller.stats().last_loss_fraction,
                static_cast<unsigned long long>(controller.stats().loss_backoff_events));
    CHECK_GT(controller.stats().negative_delay_deltas, 0U);
    CHECK_GT(controller.stats().underuse_events, 0U);
    CHECK_EQ(controller.stats().arrival_clamps, 0U);
    // 抖动不该把 5.9% 丢包放大成 >10% 的兜底。
    CHECK_EQ(controller.stats().loss_backoff_events, 0U);
    MEDIA_CHECK(controller.stats().last_loss_fraction < 0.10);  // double 不能走 long long 宏
}

// ---------------------------------------------------------------------------
// 8. padding 在 TWCC 反馈里被排除
// ---------------------------------------------------------------------------

void TestGccPaddingExcludedFromTwcc() {
    GccCongestionController controller;
    TwccFeedbackBuilder builder;
    builder.SetSsrc(1, 2);
    std::int64_t send_us = 0;
    constexpr std::int64_t kRttUs = 40'000;
    for (int i = 0; i < 10; ++i) {
        send_us += 10'000;
        const std::uint16_t real = controller.AllocateTransportSequence();
        controller.OnRtpSent(real, send_us, 1000, false);
        builder.OnPacket(real, send_us + kRttUs);
        send_us += 5'000;
        const std::uint16_t padding = controller.AllocateTransportSequence();
        controller.OnRtpSent(padding, send_us, 200, true);
        // 一半 padding 收到但到达时间晚了 300ms（若不排除会伪造巨大正 delta），
        // 另一半直接丢失（若不排除会抬高丢包率）。
        if (i % 2 == 0) {
            builder.OnPacket(padding, send_us + 300'000);
        }
        std::vector<std::uint8_t> rtcp;
        if (builder.Build(&rtcp)) {
            CHECK(controller.FeedTwcc(rtcp.data(), rtcp.size(), send_us));
        }
    }
    std::printf("[INFO] gcc padding: excluded=%llu lost_excluded=%llu fed=%llu "
                "loss=%.3f overuse=%llu state=%s\n",
                static_cast<unsigned long long>(controller.stats().padding_samples_excluded),
                static_cast<unsigned long long>(controller.stats().padding_lost_excluded),
                static_cast<unsigned long long>(controller.stats().samples_fed),
                controller.stats().last_loss_fraction,
                static_cast<unsigned long long>(controller.gcc().stats().overuse_events),
                go2cpp::bento::GccTrendStateName(controller.state()));
    // 5 个收到的 padding 样本被整条排除；丢失的 padding 至少 4 个（最后一个
    // padding 的丢失可能不在报告区间内）。
    CHECK_EQ(controller.stats().padding_samples_excluded, 5U);
    CHECK_GE(controller.stats().padding_lost_excluded, 4U);
    // 真实包 10 个全部喂进 BweGcc，padding 一个都没进。
    CHECK_EQ(controller.stats().samples_fed, 10U);
    // padding 的「丢失」不计入丢包率；padding 的「晚到」不伪造排队。
    CHECK_CLOSE(controller.stats().last_loss_fraction, 0.0, 1e-9);
    CHECK_EQ(controller.stats().loss_backoff_events, 0U);
    CHECK_EQ(controller.gcc().stats().overuse_events, 0U);
    CHECK_EQ(controller.state(), GccTrendState::kNormal);
    CHECK(controller.IsPaddingSequence(1));
    CHECK(controller.IsPaddingSequence(19));
    CHECK(!controller.IsPaddingSequence(0));
}

}  // namespace

int main() {
    std::printf("[media_pacer] G14: TWCC + GCC wiring + pacer budget\n");
    TestRtpExtensionRoundTrip();
    TestRtpExtensionErrors();
    TestTwccFeedbackRoundTrip();
    TestTwccRunLengthCompression();
    TestTwccFeedbackWrapAround();
    TestTwccFeedbackMaxPackets();
    TestTwccFeedbackParseErrors();
    TestTwccSendHistory();
    TestGccStableIncrease();
    TestGccDelayRiseDecreasesRate();
    TestGccLossBackoff();
    TestGccOutOfOrderAndOverlap();
    TestIntervalBudgetWindow();
    TestPacerBudgetWindow();
    TestPacerDebtAndNextSendTime();
    TestPacerEmptyQueueNoSpin();
    TestPacerPriority();
    TestPacerQueueLimit();
    TestPacerTracksGccBitrate();
    TestPacerFollowsGccController();
    TestPacerProbeBypassesBudget();
    TestPacerProbeQueueFull();
    TestPacerPaddingDistinguishable();
    TestPacerPaddingBounds();
    TestGccDelayDropUnderuse();
    TestGccDelayDropWithJitter();
    TestGccPaddingExcludedFromTwcc();
    return media_test::Finish("test_pacer");
}
