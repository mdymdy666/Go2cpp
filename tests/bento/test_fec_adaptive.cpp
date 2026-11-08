/**
 * @file test_fec_adaptive.cpp
 * @brief G4 自适应 FEC（FecController → ReliableChannel）接线测试，全部用假时钟。
 *
 * 覆盖：
 *   1. 0% / 5% / 20% 三档丢包下 XOR 的 m 收敛到合理值，且恒 ∈ {0,1}；
 *   2. 升快降慢：升档第 1 个采样生效；降档需连续 3 次确认，前 2 个采样不降；
 *   3. 抖动序列（1%↔10% 交替 200 次）的 changes() 受三道闸门约束；
 *   4. XOR 的 max_m=1 硬约束与 k/m 边界（k=0、max_m=0）；
 *   5. ReliableChannel 在 OnTimer 里按窗口采样并写回 m（假时钟 + 真实 ACK/PTO）；
 *   6. 默认 OFF（fec_adaptive=false）零采样、配置不变；
 *   7. 窗口内包数不足 min_packets 时跳过采样。
 *
 * @author go2cpp contributors
 * @date 2026-11-08
 * @copyright MIT License
 */

#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#include "go2cpp/bento/net/channel.hpp"
#include "go2cpp/bento/net/protocol.hpp"
#include "go2cpp/bento/net/relation.hpp"
#include "go2cpp/net/fec_controller.hpp"
#include "test_util.hpp"

namespace {

using go2cpp::bento::AckState;
using go2cpp::bento::FecKind;
using go2cpp::bento::ReliableChannel;
using go2cpp::net::FecController;

/// bento 的默认 FEC 形状：k=8、XOR（m 必须为 1）。
constexpr std::uint16_t kDataShards = 8;

void PrintTrace(const char* name, const FecController& ctl) {
    std::printf(
        "[ADAPT] %-16s redundancy=%.4f m(k=8,max=1)=%u samples=%u changes=%u (up=%u down=%u)\n",
        name, ctl.RecommendedRedundancy(),
        static_cast<unsigned>(ctl.RecommendedParityShards(kDataShards, 1)),
        static_cast<unsigned>(ctl.samples()), static_cast<unsigned>(ctl.changes()),
        static_cast<unsigned>(ctl.up_changes()), static_cast<unsigned>(ctl.down_changes()));
}

// ---------------------------------------------------------------------------
// 1) 三档丢包序列：0% → 5% → 20% → 0%。
// ---------------------------------------------------------------------------
void TestThreeLossLevels() {
    FecController ctl;

    // 0%：冗余停在下限，XOR 下 m=0（好网连一个校验包都不发）。
    for (int i = 0; i < 40; ++i) {
        ctl.OnLossSample(0.0);
    }
    PrintTrace("0%", ctl);
    BENTO_CHECK(ctl.RecommendedRedundancy() <= 0.0201);
    BENTO_CHECK_EQ(ctl.RecommendedParityShards(kDataShards, 1), 0);
    BENTO_CHECK_EQ(ctl.changes(), 0U);

    // 5%：稳态映射 7.1%，m = round(0.071 × 8) = 1。
    for (int i = 0; i < 40; ++i) {
        ctl.OnLossSample(0.05);
    }
    PrintTrace("5%", ctl);
    BENTO_CHECK(ctl.RecommendedRedundancy() > 0.06);
    BENTO_CHECK(ctl.RecommendedRedundancy() < 0.09);
    BENTO_CHECK_EQ(ctl.RecommendedParityShards(kDataShards, 1), 1);

    // 20%：稳态映射 32.9%，XOR 的 m 被 max_m=1 夹住。
    for (int i = 0; i < 40; ++i) {
        ctl.OnLossSample(0.20);
    }
    PrintTrace("20%", ctl);
    BENTO_CHECK(ctl.RecommendedRedundancy() > 0.30);
    BENTO_CHECK_EQ(ctl.RecommendedParityShards(kDataShards, 1), 1);

    // 回 0%：逐级降档，最终回下限、m=0；降档不会 1 个采样就完成。
    int recovery_sample = -1;
    for (int i = 0; i < 80; ++i) {
        ctl.OnLossSample(0.0);
        if (recovery_sample < 0 && ctl.RecommendedRedundancy() <= 0.0201) {
            recovery_sample = i;
        }
    }
    PrintTrace("0%(recover)", ctl);
    BENTO_CHECK(recovery_sample >= 2);
    BENTO_CHECK(recovery_sample <= 40);
    BENTO_CHECK_EQ(ctl.RecommendedParityShards(kDataShards, 1), 0);
    BENTO_CHECK(ctl.up_changes() >= 2U);
    BENTO_CHECK(ctl.down_changes() >= 2U);
}

// ---------------------------------------------------------------------------
// 2) 升快降慢：升档第 1 个采样；降档前 2 个采样保持不变。
// ---------------------------------------------------------------------------
void TestRiseFastFallSlow() {
    FecController rising;
    for (int i = 0; i < 10; ++i) {
        rising.OnLossSample(0.0);
    }
    const std::uint32_t before = rising.changes();
    rising.OnLossSample(0.20);
    PrintTrace("rise", rising);
    BENTO_CHECK_EQ(rising.changes(), before + 1U);
    // 首个 20% 采样经 EWMA（α=0.25）得到 5% 滤波值 → 目标 7.1%，
    // 升档在同一个采样内生效（不经历降档那种连续确认）。
    BENTO_CHECK(rising.RecommendedRedundancy() > 0.06);

    FecController falling;
    for (int i = 0; i < 60; ++i) {
        falling.OnLossSample(0.20);
    }
    const double high = falling.RecommendedRedundancy();
    BENTO_CHECK(high > 0.30);
    falling.OnLossSample(0.0);
    BENTO_CHECK(falling.RecommendedRedundancy() >= high - 1e-9);
    falling.OnLossSample(0.0);
    BENTO_CHECK(falling.RecommendedRedundancy() >= high - 1e-9);
    // 第 3 个采样才降，且只降到当前目标（不是立刻回下限）。
    falling.OnLossSample(0.0);
    BENTO_CHECK(falling.RecommendedRedundancy() < high);
    BENTO_CHECK(falling.RecommendedRedundancy() > 0.02);
    PrintTrace("fall", falling);
}

// ---------------------------------------------------------------------------
// 3) XOR 的 m∈{0,1} 与边界参数。
// ---------------------------------------------------------------------------
void TestXorUpperBound() {
    const double losses[] = {0.0, 0.01, 0.03, 0.05, 0.10, 0.20, 0.35, 1.0};
    for (double loss : losses) {
        FecController ctl;
        for (int i = 0; i < 40; ++i) {
            ctl.OnLossSample(loss);
        }
        const std::uint16_t xor_m = ctl.RecommendedParityShards(kDataShards, 1);
        BENTO_CHECK(xor_m <= 1U);
        if (loss <= 0.02) {
            BENTO_CHECK_EQ(xor_m, 0);
        }
        if (loss >= 0.05) {
            BENTO_CHECK_EQ(xor_m, 1);
        }
        // RS 允许 m 到 16；k=8 时 m 不会超过 8。
        BENTO_CHECK(ctl.RecommendedParityShards(kDataShards, 16) <= kDataShards);
        BENTO_CHECK_EQ(ctl.RecommendedParityShards(0, 1), 0);
        BENTO_CHECK_EQ(ctl.RecommendedParityShards(kDataShards, 0), 0);
        std::printf("[ADAPT] loss=%5.2f%% redundancy=%.4f m_xor=%u m_rs=%u\n", loss * 100.0,
                    ctl.RecommendedRedundancy(), static_cast<unsigned>(xor_m),
                    static_cast<unsigned>(ctl.RecommendedParityShards(kDataShards, 16)));
    }
}

// ---------------------------------------------------------------------------
// 4) 抖动闸门：1%↔10% 交替 200 次，变更次数必须远小于采样数。
// ---------------------------------------------------------------------------
void TestJitterGate() {
    FecController ctl;
    for (int i = 0; i < 200; ++i) {
        ctl.OnLossSample((i % 2 == 0) ? 0.01 : 0.10);
    }
    PrintTrace("jitter", ctl);
    BENTO_CHECK(ctl.changes() <= 8U);
    BENTO_CHECK(ctl.RecommendedRedundancy() >= 0.02);
    BENTO_CHECK(ctl.RecommendedRedundancy() <= 0.20);
    BENTO_CHECK_EQ(ctl.samples(), 200U);
}

// ---------------------------------------------------------------------------
// 5~7) ReliableChannel 集成：假时钟 + 真实 ACK/PTO 驱动窗口采样。
// ---------------------------------------------------------------------------
struct ChannelHarness {
    go2cpp::bento::Relation relation;
    std::uint64_t now = 1000;
    std::size_t frames = 0;
    std::unique_ptr<ReliableChannel> channel;

    explicit ChannelHarness(ReliableChannel::Config config) {
        channel = std::make_unique<ReliableChannel>(
            0, &relation, [](std::uint32_t, const std::uint8_t*, std::size_t) {}, config,
            [this]() { return now; });
        channel->SetFrameSink([this](const std::uint8_t*, std::size_t) {
            ++frames;
            return true;
        });
    }
};

ReliableChannel::Config AdaptiveConfig(std::uint64_t min_packets) {
    ReliableChannel::Config config;
    config.fec.enabled = true;
    config.fec.kind = FecKind::kXor;
    config.fec.data_shards = 8;
    config.fec.parity_shards = 0;  // 初始不冗余，靠窗口丢包率升到 1
    config.fec.max_payload_bytes = 900;
    config.fec_adaptive = true;
    config.fec_window_ms = 100;
    config.fec_min_packets = min_packets;
    return config;
}

/// 发 4 条 8B 消息，ACK 前 2 条，时钟推进 700ms 触发后 2 条 PTO。
void DriveLossyWindow(ChannelHarness* harness) {
    for (int i = 0; i < 4; ++i) {
        const std::uint8_t payload[8] = {static_cast<std::uint8_t>(i), 1, 2, 3, 4, 5, 6, 7};
        BENTO_CHECK(harness->channel->Send(payload, sizeof(payload)));
    }
    AckState ack;
    ack.ack_seq = 3;  // 累积确认 seq 1、2
    harness->channel->OnAck(ack);
    harness->now += 700;  // 超过 PTO（初始 600ms），后 2 条进入 PTO 重传
    harness->channel->OnTimer(harness->now);
}

void TestChannelWindowSampling() {
    ChannelHarness harness(AdaptiveConfig(3));
    DriveLossyWindow(&harness);
    const FecController& ctl = harness.channel->fec_controller();
    PrintTrace("channel-on", ctl);
    BENTO_CHECK_EQ(ctl.samples(), 1U);
    BENTO_CHECK_EQ(ctl.changes(), 1U);
    BENTO_CHECK_EQ(ctl.up_changes(), 1U);
    // 丢包 33%~50% → 冗余 ≥50%（夹到上限）→ XOR m=1，写回通道配置。
    BENTO_CHECK(ctl.RecommendedRedundancy() > 0.30);
    BENTO_CHECK_EQ(harness.channel->fec_parity_shards(), 1);
    BENTO_CHECK_EQ(harness.channel->fec_parity_shards(),
                   ctl.RecommendedParityShards(8, 1));
    std::printf("[ADAPT] channel-on  frames=%zu parity_shards=%u\n", harness.frames,
                static_cast<unsigned>(harness.channel->fec_parity_shards()));
}

void TestChannelDefaultOff() {
    ReliableChannel::Config config = AdaptiveConfig(3);
    config.fec_adaptive = false;  // 默认 OFF：同样的流量不得采样或改配置。
    ChannelHarness harness(config);
    DriveLossyWindow(&harness);
    const FecController& ctl = harness.channel->fec_controller();
    BENTO_CHECK_EQ(ctl.samples(), 0U);
    BENTO_CHECK_EQ(ctl.changes(), 0U);
    // 未采样时冗余停在构造初值（下限 2%），不是 0。
    BENTO_CHECK(ctl.RecommendedRedundancy() <= 0.0201);
    BENTO_CHECK_EQ(harness.channel->fec_parity_shards(), 0);
    std::printf("[ADAPT] channel-off frames=%zu parity_shards=%u samples=%u\n", harness.frames,
                static_cast<unsigned>(harness.channel->fec_parity_shards()),
                static_cast<unsigned>(ctl.samples()));
}

void TestChannelMinPacketsGate() {
    ReliableChannel::Config config = AdaptiveConfig(20);  // 本窗口只有 2 个包
    ChannelHarness harness(config);
    for (int i = 0; i < 2; ++i) {
        const std::uint8_t payload[8] = {static_cast<std::uint8_t>(i), 1, 2, 3, 4, 5, 6, 7};
        BENTO_CHECK(harness.channel->Send(payload, sizeof(payload)));
    }
    AckState ack;
    ack.ack_seq = 3;
    harness.channel->OnAck(ack);
    harness.now += 200;  // 窗口到期，但 acked=2 < min_packets=20
    harness.channel->OnTimer(harness.now);
    const FecController& ctl = harness.channel->fec_controller();
    BENTO_CHECK_EQ(ctl.samples(), 0U);
    BENTO_CHECK_EQ(harness.channel->fec_parity_shards(), 0);
    std::printf("[ADAPT] min-packets-gate samples=%u parity_shards=%u\n",
                static_cast<unsigned>(ctl.samples()),
                static_cast<unsigned>(harness.channel->fec_parity_shards()));
}

}  // namespace

int main() {
    std::printf("=== G4 自适应 FEC 接线测试（假时钟）===\n");
    TestThreeLossLevels();
    TestRiseFastFallSlow();
    TestXorUpperBound();
    TestJitterGate();
    TestChannelWindowSampling();
    TestChannelDefaultOff();
    TestChannelMinPacketsGate();
    return bento_test::Finish("test_fec_adaptive");
}
