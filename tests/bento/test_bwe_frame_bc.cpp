/**
 * @file test_bwe_frame_bc.cpp
 * @brief bento B/C 补做：BWE-GCC 与通用帧编解码的 4 类测试
 *        （① 1e6 ② 随机 ③ ≥3 场景 ④ 混合+变异）。
 * @details 补齐 `docs/reports/t3/t2-module-4dim-gap.md` §4 指出的缺口：
 *          - B：BWE 专项缺「1e6 反馈 / 10 万随机丢包延迟 / 3 场景 / 混合+变异」；
 *          - C：BWE 单次计算成本与帧编解码 ns 成本见同目录/`tests/bench` 基准
 *            （本文件只做正确性，基准在 `tests/bench/bento_bwe_frame_bench.cpp`）。
 *
 *          全部输入为显式时间戳，不读真实时钟、不起线程、不用随机设备：
 *          同一个种子两次运行结果逐位一致，变异（改坏 BWE 降速）必然变红。
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "go2cpp/bento/net/bwe_gcc.hpp"
#include "go2cpp/bento/net/frame.hpp"

namespace {

using go2cpp::bento::BweGcc;
using go2cpp::bento::BweGccConfig;
using go2cpp::bento::GccTrendState;
using go2cpp::bento::net::Decode;
using go2cpp::bento::net::Encode;
using go2cpp::bento::net::EncodeInto;
using go2cpp::bento::net::Frame;
using go2cpp::bento::net::FrameDecoder;
using go2cpp::bento::net::FrameStatus;
using go2cpp::bento::net::FrameView;
using go2cpp::bento::net::kGenericFrameHeaderBytes;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                \
    do {                                                                                \
        ++g_checks;                                                                     \
        if (!(condition)) {                                                             \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++g_failures;                                                               \
        }                                                                               \
    } while (0)

#define CHECK_EQ(actual, expected)                                                       \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!((actual) == (expected))) {                                                 \
            std::fprintf(stderr, "[FAIL] %s:%d: %s == %s\n", __FILE__, __LINE__,         \
                         #actual, #expected);                                            \
            ++g_failures;                                                                \
        }                                                                                \
    } while (0)

/// 确定性 xorshift64*（测试内部随机源，不用 std::random_device）。
class Rng {
   public:
    explicit Rng(std::uint64_t seed) : m_state(seed ? seed : 0x9e3779b97f4a7c15ull) {}
    std::uint64_t Next() {
        m_state ^= m_state >> 12;
        m_state ^= m_state << 25;
        m_state ^= m_state >> 27;
        return m_state * 0x2545f4914f6cdd1dull;
    }
    std::uint32_t Below(std::uint32_t bound) {
        return bound == 0 ? 0 : static_cast<std::uint32_t>(Next() % bound);
    }

   private:
    std::uint64_t m_state;
};

bool Finite(double value) {
    return std::isfinite(value);
}

/// 速率始终落在配置的 [min, max] 内（所有用例共用，BWE 的硬不变量）。
void CheckRateBounds(const BweGcc& bwe) {
    const std::uint64_t rate = bwe.TargetBitrate();
    CHECK(rate >= bwe.config().min_bitrate_bytes_per_sec);
    CHECK(rate <= bwe.config().max_bitrate_bytes_per_sec);
    CHECK(Finite(bwe.trend()));
    CHECK(Finite(bwe.modified_trend()));
    CHECK(Finite(bwe.threshold()));
    CHECK(bwe.threshold() >= bwe.config().min_threshold);
    CHECK(bwe.threshold() <= bwe.config().max_threshold);
}

// ---------------------------------------------------------------------------
// ① 1e6：一百万次反馈更新，覆盖「稳定 → 排队增长 → 排空 → 抖动」四段
// ---------------------------------------------------------------------------

void TestMillionFeedbacks() {
    constexpr std::uint64_t kUpdates = 1000000;
    BweGcc bwe;
    const std::uint64_t initial = bwe.TargetBitrate();
    std::uint64_t send = 0;
    std::uint64_t arrival = 40;
    std::uint64_t max_rate_seen = 0;
    std::uint64_t min_rate_seen = initial;
    Rng rng(0xC0FFEEull);

    for (std::uint64_t i = 0; i < kUpdates; ++i) {
        send += 5;  // 200 包/秒
        // 四段：0-25% 稳定、25-55% 排队增长、55-75% 排空、75-100% 抖动。
        double rtt = 40.0;
        if (i >= 250000 && i < 550000) {
            rtt += static_cast<double>(i - 250000) * 1.5;
        } else if (i >= 550000 && i < 750000) {
            rtt += static_cast<double>(300000 - (i - 550000)) * 1.5;
        } else if (i >= 750000) {
            rtt += static_cast<double>(rng.Below(7)) * 0.5;
        }
        const std::uint64_t next_arrival =
            send + static_cast<std::uint64_t>(rtt + 0.5);
        arrival = next_arrival > arrival ? next_arrival : arrival + 1;
        bwe.OnPacketFeedback(send, arrival, 1200);
        const std::uint64_t rate = bwe.TargetBitrate();
        max_rate_seen = rate > max_rate_seen ? rate : max_rate_seen;
        min_rate_seen = rate < min_rate_seen ? rate : min_rate_seen;
        if (i % 100000 == 0) {
            CheckRateBounds(bwe);
        }
    }

    CHECK_EQ(bwe.stats().feedback_count, kUpdates);
    CHECK_EQ(bwe.stats().dropped_feedback, 0u);
    CHECK(bwe.stats().overuse_events >= 1u);   // 排队段必须触发过载判定
    CHECK(bwe.stats().decreases >= 1u);        // 过载必须真正降速
    CHECK(bwe.stats().increases >= 1u);        // 稳定/排空段必须恢复增长
    CHECK(min_rate_seen < initial);            // 排队期速率确实低于起点
    CHECK(max_rate_seen > min_rate_seen);
    CheckRateBounds(bwe);
    std::printf("[1e6] updates=%llu samples=%llu overuse=%llu dec=%llu inc=%llu "
                "min=%llu max=%llu final=%llu\n",
                static_cast<unsigned long long>(bwe.stats().feedback_count),
                static_cast<unsigned long long>(bwe.stats().trend_samples),
                static_cast<unsigned long long>(bwe.stats().overuse_events),
                static_cast<unsigned long long>(bwe.stats().decreases),
                static_cast<unsigned long long>(bwe.stats().increases),
                static_cast<unsigned long long>(min_rate_seen),
                static_cast<unsigned long long>(max_rate_seen),
                static_cast<unsigned long long>(bwe.TargetBitrate()));
}

// ---------------------------------------------------------------------------
// ② 随机：10 万条随机 RTT/抖动/丢包（跳过反馈）序列；两次同种子逐位一致
// ---------------------------------------------------------------------------

struct RandomRunResult {
    std::uint64_t final_rate = 0;
    std::uint64_t decreases = 0;
    std::uint64_t increases = 0;
    std::uint64_t samples = 0;
    std::uint64_t dropped = 0;
    double threshold = 0.0;
    GccTrendState state = GccTrendState::kNormal;
};

RandomRunResult RunRandom(std::uint64_t seed, std::uint64_t iterations) {
    Rng rng(seed);
    BweGcc bwe;
    std::uint64_t send = 0;
    double rtt = 60.0;
    RandomRunResult result;
    std::uint64_t last_arrival = 0;
    for (std::uint64_t i = 0; i < iterations; ++i) {
        send += 8 + rng.Below(13);  // 8-20ms，保证到达时刻单调
        rtt += static_cast<double>(rng.Below(11)) - 5.0;
        rtt = rtt < 12.0 ? 12.0 : (rtt > 300.0 ? 300.0 : rtt);
        if (rng.Below(100) < 15) {
            continue;  // 反馈丢失：不发这一条，但发送/到达时钟继续走
        }
        std::uint64_t arrival = send + static_cast<std::uint64_t>(rtt + 0.5);
        if (arrival <= last_arrival) {
            arrival = last_arrival + 1;
        }
        last_arrival = arrival;
        bwe.OnPacketFeedback(send, arrival, 1200);
        if (i % 1000 == 0) {
            CheckRateBounds(bwe);
        }
    }
    const std::uint64_t now = send;
    bwe.OnPacketFeedback(send, send + 1, 0);  // 收尾样本，让最终状态确定
    (void)now;
    result.final_rate = bwe.TargetBitrate();
    result.decreases = bwe.stats().decreases;
    result.increases = bwe.stats().increases;
    result.samples = bwe.stats().trend_samples;
    result.dropped = bwe.stats().dropped_feedback;
    result.threshold = bwe.threshold();
    result.state = bwe.state();
    CheckRateBounds(bwe);
    return result;
}

void TestRandom100k() {
    constexpr std::uint64_t kIterations = 100000;
    const RandomRunResult a = RunRandom(0x123456789abcdefull, kIterations);
    const RandomRunResult b = RunRandom(0x123456789abcdefull, kIterations);

    // 确定性：同种子两次运行必须逐位一致（双精度同序运算）。
    CHECK_EQ(a.final_rate, b.final_rate);
    CHECK_EQ(a.decreases, b.decreases);
    CHECK_EQ(a.increases, b.increases);
    CHECK_EQ(a.samples, b.samples);
    CHECK_EQ(a.dropped, b.dropped);
    CHECK(a.threshold == b.threshold);
    CHECK(a.state == b.state);
    CHECK(a.samples > 80000u);   // 10 万条里绝大多数产生有效 delta
    CHECK(a.dropped == 0u);      // 时钟单调，乱序样本应为 0
    CHECK(a.increases > 0u);     // 随机序列中必然有增长

    // 另一个种子必须给出不同轨迹（防止实现「恒为常数」蒙混）。
    const RandomRunResult c = RunRandom(0xfeedfacecafebeefull, kIterations);
    CHECK(c.final_rate != a.final_rate || c.samples != a.samples ||
          c.threshold != a.threshold);
    std::printf("[random] iters=%llu samples=%llu inc=%llu dec=%llu final=%llu "
                "threshold=%.3f\n",
                static_cast<unsigned long long>(kIterations),
                static_cast<unsigned long long>(a.samples),
                static_cast<unsigned long long>(a.increases),
                static_cast<unsigned long long>(a.decreases),
                static_cast<unsigned long long>(a.final_rate), a.threshold);
}

// ---------------------------------------------------------------------------
// ③ ≥3 场景：低延迟稳定 / 高丢包（延迟恒定）/ 延迟突发（排队→排空）
// ---------------------------------------------------------------------------

void TestScenarioLowLatencyStable() {
    BweGcc bwe;
    const std::uint64_t initial = bwe.TargetBitrate();
    std::uint64_t send = 0;
    std::uint64_t arrival = 20;
    for (int i = 0; i < 30000; ++i) {
        send += 10;
        arrival = send + 20;
        bwe.OnPacketFeedback(send, arrival, 1200);
    }
    CHECK_EQ(bwe.stats().decreases, 0u);
    CHECK(bwe.TargetBitrate() > initial);
    CheckRateBounds(bwe);
    std::printf("[scenario-low-latency] initial=%llu final=%llu inc=%llu dec=%llu\n",
                static_cast<unsigned long long>(initial),
                static_cast<unsigned long long>(bwe.TargetBitrate()),
                static_cast<unsigned long long>(bwe.stats().increases),
                static_cast<unsigned long long>(bwe.stats().decreases));
}

void TestScenarioHighLossConstantDelay() {
    // 30% 反馈丢失、延迟恒定 25ms：GCC 是延迟梯度算法，不应因丢包直接降速。
    // 这是设计边界（丢包融合不在本模块），测试只证明「不误降速」。
    Rng rng(42);
    BweGcc bwe;
    const std::uint64_t initial = bwe.TargetBitrate();
    std::uint64_t send = 0;
    int delivered = 0;
    for (int i = 0; i < 20000; ++i) {
        send += 10;
        if (rng.Below(100) < 30) {
            continue;
        }
        bwe.OnPacketFeedback(send, send + 25, 1200);
        ++delivered;
    }
    CHECK(delivered > 13000);
    CHECK_EQ(bwe.stats().decreases, 0u);
    CHECK(bwe.TargetBitrate() >= initial);
    CheckRateBounds(bwe);
    std::printf("[scenario-high-loss] delivered=%d final=%llu dec=%llu\n", delivered,
                static_cast<unsigned long long>(bwe.TargetBitrate()),
                static_cast<unsigned long long>(bwe.stats().decreases));
}

void TestScenarioDelayBurst() {
    BweGcc bwe;
    std::uint64_t send = 0;
    std::uint64_t arrival = 30;

    // 2s 基线（200 包）。
    for (int i = 0; i < 200; ++i) {
        send += 10;
        arrival = send + 30;
        bwe.OnPacketFeedback(send, arrival, 1200);
    }
    const std::uint64_t before_burst = bwe.TargetBitrate();

    // 突发：队列把延迟从 30ms 抬到 ~90ms（每包 +3ms delta），持续 200 包。
    for (int i = 0; i < 200; ++i) {
        send += 10;
        arrival = send + 30 + static_cast<std::uint64_t>(i + 1) * 3;
        bwe.OnPacketFeedback(send, arrival, 1200);
    }
    const std::uint64_t trough = bwe.TargetBitrate();
    CHECK(bwe.stats().overuse_events >= 1u);
    CHECK(bwe.stats().decreases >= 1u);
    CHECK(trough < before_burst);

    // 排空：延迟每包回落 2ms，回到 30ms；随后 3s 稳定链路允许恢复增长。
    std::uint64_t queue_ms = 600;
    for (int i = 0; i < 300; ++i) {
        send += 10;
        queue_ms = queue_ms > 2 ? queue_ms - 2 : 0;
        arrival = send + 30 + queue_ms;
        bwe.OnPacketFeedback(send, arrival, 1200);
    }
    for (int i = 0; i < 300; ++i) {
        send += 10;
        arrival = send + 30;
        bwe.OnPacketFeedback(send, arrival, 1200);
    }
    CHECK(bwe.TargetBitrate() >= trough);
    CheckRateBounds(bwe);
    std::printf("[scenario-burst] before=%llu trough=%llu after=%llu overuse=%llu "
                "dec=%llu\n",
                static_cast<unsigned long long>(before_burst),
                static_cast<unsigned long long>(trough),
                static_cast<unsigned long long>(bwe.TargetBitrate()),
                static_cast<unsigned long long>(bwe.stats().overuse_events),
                static_cast<unsigned long long>(bwe.stats().decreases));
}

// ---------------------------------------------------------------------------
// ④ 混合 + 变异锚点：3 条并发流交错 + 中途 Reset + 反馈丢失
// ---------------------------------------------------------------------------

void TestMixedFlowsResetAndLoss() {
    BweGcc a;  // 排队增长
    BweGcc b;  // 稳定但每 7 包丢一次反馈
    BweGcc c;  // 突发 → 中途 Reset 后再稳定

    std::uint64_t send_a = 0, arr_a = 40;
    std::uint64_t send_b = 0, arr_b = 25;
    std::uint64_t send_c = 0, arr_c = 35;

    for (int round = 0; round < 4000; ++round) {
        // A：每包 delta +2ms（排队）。
        send_a += 10;
        arr_a = send_a + 40 + static_cast<std::uint64_t>(round) * 2;
        a.OnPacketFeedback(send_a, arr_a, 1200);

        // B：稳定 25ms，每 7 包丢一条反馈（发送/到达时钟照走）。
        send_b += 10;
        if (round % 7 != 0) {
            arr_b = send_b + 25;
            b.OnPacketFeedback(send_b, arr_b, 1200);
        }

        // C：0-500 突发，500-1500 排空稳定，1500 处 Reset，之后重新稳定。
        send_c += 10;
        if (round == 1500) {
            c.Reset();
        }
        if (round < 500) {
            arr_c = send_c + 35 + static_cast<std::uint64_t>(round) * 2;
        } else {
            arr_c = send_c + 35;
        }
        c.OnPacketFeedback(send_c, arr_c, 1200);
    }

    CHECK(a.stats().decreases > 0u);
    CHECK(a.stats().overuse_events > 0u);
    CHECK_EQ(b.stats().decreases, 0u);
    CHECK(b.stats().increases > 0u);
    CHECK_EQ(b.stats().dropped_feedback, 0u);
    // Reset 清空 C 的累计统计：Reset 之后的稳定段不应再有降速。
    CHECK_EQ(c.stats().decreases, 0u);
    CHECK_EQ(c.stats().overuse_events, 0u);
    CHECK(c.TargetBitrate() >= c.config().initial_bitrate_bytes_per_sec);
    CheckRateBounds(a);
    CheckRateBounds(b);
    CheckRateBounds(c);
    std::printf("[mixed] a_dec=%llu a_over=%llu b_inc=%llu c_rate=%llu c_dec=%llu\n",
                static_cast<unsigned long long>(a.stats().decreases),
                static_cast<unsigned long long>(a.stats().overuse_events),
                static_cast<unsigned long long>(b.stats().increases),
                static_cast<unsigned long long>(c.TargetBitrate()),
                static_cast<unsigned long long>(c.stats().decreases));
}

// ---------------------------------------------------------------------------
// 帧：10 万随机往返 + 1e6 编解码 + 粘包/半包/损坏 + 混合错误流恢复
// ---------------------------------------------------------------------------

void FillPayload(Frame* frame, std::uint32_t size, Rng* rng) {
    frame->payload.resize(size);
    for (std::uint32_t i = 0; i < size; ++i) {
        frame->payload[i] = static_cast<std::uint8_t>(rng->Below(256));
    }
}

void TestFrameRandomRoundTrip() {
    Rng rng(0xBEEF1234ull);
    const std::uint32_t sizes[] = {0, 1, 17, 64, 512, 1292, 1300, 1400};
    std::vector<std::uint8_t> encoded;
    std::uint64_t round_trips = 0;
    for (int i = 0; i < 100000; ++i) {
        Frame in;
        in.type = static_cast<std::uint16_t>(rng.Below(64));
        in.flags = static_cast<std::uint16_t>(rng.Below(4));
        const std::uint32_t size = (i % 5 == 0) ? sizes[rng.Below(8)] : rng.Below(1401);
        FillPayload(&in, size, &rng);
        encoded = Encode(in);
        CHECK_EQ(encoded.size(), kGenericFrameHeaderBytes + in.payload.size());
        if (i % 1000 == 0 || encoded.size() != kGenericFrameHeaderBytes + in.payload.size()) {
            Frame out;
            std::size_t consumed = 0;
            CHECK_EQ(Decode(encoded.data(), encoded.size(), &out, &consumed),
                     FrameStatus::kOk);
            CHECK_EQ(consumed, encoded.size());
            CHECK_EQ(out.type, in.type);
            CHECK_EQ(out.flags, in.flags);
            CHECK(out.payload == in.payload);
            FrameView view;
            CHECK_EQ(DecodeView(encoded.data(), encoded.size(), &view),
                     FrameStatus::kOk);
            CHECK_EQ(view.payload_bytes, in.payload.size());
            ++round_trips;
        }
    }
    CHECK_EQ(round_trips, 100u);
    std::printf("[frame-random] frames=100000 full_round_trips=%llu\n",
                static_cast<unsigned long long>(round_trips));
}

void TestFrameMillionCodec() {
    Frame frame;
    frame.type = 7;
    frame.flags = 1;
    frame.payload.assign(1024, 0x5A);
    std::vector<std::uint8_t> buffer(kGenericFrameHeaderBytes + 1024 + 8);
    FrameView view;
    std::size_t written = 0;
    std::uint64_t ok = 0;
    for (int i = 0; i < 1000000; ++i) {
        if (i & 1) {
            frame.payload[0] = static_cast<std::uint8_t>(i);
        }
        if (!EncodeInto(frame, buffer.data(), buffer.size(), &written)) {
            break;
        }
        if (DecodeView(buffer.data(), written, &view) != FrameStatus::kOk) {
            break;
        }
        if (view.payload_bytes == 1024) {
            ++ok;
        }
    }
    CHECK_EQ(ok, 1000000u);
    std::printf("[frame-1e6] encode+decode_ok=%llu\n", static_cast<unsigned long long>(ok));
}

void TestFrameStickyHalfAndCorrupt() {
    Rng rng(777);
    // 500 帧，随机 1-97 字节分块 Append（粘包 + 半包混合）。
    std::vector<std::vector<std::uint8_t>> frames;
    for (int i = 0; i < 500; ++i) {
        Frame f;
        f.type = static_cast<std::uint16_t>(i);
        FillPayload(&f, static_cast<std::uint32_t>(i % 300), &rng);
        frames.push_back(Encode(f));
    }
    FrameDecoder decoder;
    std::size_t next_frame = 0;
    int decoded = 0;
    for (std::size_t f = 0; f < frames.size(); ++f) {
        std::size_t offset = 0;
        while (offset < frames[f].size()) {
            const std::size_t chunk = 1 + rng.Below(97);
            const std::size_t take =
                chunk < frames[f].size() - offset ? chunk : frames[f].size() - offset;
            decoder.Append(frames[f].data() + offset, take);
            offset += take;
            Frame out;
            while (decoder.Next(&out) == FrameStatus::kOk) {
                ++decoded;
                CHECK_EQ(out.type, static_cast<std::uint16_t>(next_frame));
                ++next_frame;
            }
        }
    }
    CHECK_EQ(decoded, 500);
    CHECK_EQ(next_frame, 500u);
    CHECK_EQ(decoder.PendingBytes(), 0u);

    // 损坏载荷 → 校验失败并清空；随后同一解码器可继续解析新帧。
    Frame good;
    good.type = 9;
    FillPayload(&good, 64, &rng);
    std::vector<std::uint8_t> bytes = Encode(good);
    bytes[kGenericFrameHeaderBytes + 3] ^= 0xFF;
    decoder.Append(bytes.data(), bytes.size());
    Frame out;
    CHECK_EQ(decoder.Next(&out), FrameStatus::kChecksumMismatch);
    CHECK_EQ(decoder.PendingBytes(), 0u);

    // 截断 → kNeedMoreData；补齐后成功。
    bytes = Encode(good);
    decoder.Append(bytes.data(), bytes.size() - 5);
    CHECK_EQ(decoder.Next(&out), FrameStatus::kNeedMoreData);
    decoder.Append(bytes.data() + bytes.size() - 5, 5);
    CHECK_EQ(decoder.Next(&out), FrameStatus::kOk);
    CHECK(out.payload == good.payload);

    std::printf("[frame-stream] decoded=500 corrupt=ok half=ok\n");
}

void TestFrameMixedErrorRecovery() {
    // 混合：合法帧 / 坏 magic / 坏版本 / reserved 非 0 交替，解码器每次错误后
    // 都能用 Clear + 新帧恢复；统计每种错误至少命中一次。
    Frame good;
    good.type = 1;
    good.payload.assign(32, 0x11);
    const std::vector<std::uint8_t> base = Encode(good);
    std::vector<std::uint8_t> bad_magic = base;
    bad_magic[1] = 0x00;
    std::vector<std::uint8_t> bad_version = base;
    bad_version[4] = 99;
    std::vector<std::uint8_t> bad_reserved = base;
    bad_reserved[10] = 1;  // reserved 字段；解码器在 length/checksum 之前校验

    FrameDecoder decoder;
    Frame out;
    int ok = 0, bad = 0;
    for (int i = 0; i < 3000; ++i) {
        const std::vector<std::uint8_t>* input = &base;
        switch (i % 4) {
            case 1:
                input = &bad_magic;
                break;
            case 2:
                input = &bad_version;
                break;
            case 3:
                input = &bad_reserved;
                break;
            default:
                break;
        }
        decoder.Append(input->data(), input->size());
        const FrameStatus status = decoder.Next(&out);
        if (status == FrameStatus::kOk) {
            ++ok;
            CHECK(out.payload == good.payload);
        } else {
            ++bad;
            CHECK(status == FrameStatus::kBadMagic || status == FrameStatus::kBadVersion ||
                  status == FrameStatus::kBadReserved);
        }
    }
    CHECK_EQ(ok, 750);
    CHECK_EQ(bad, 2250);
    std::printf("[frame-mixed] ok=%d bad=%d\n", ok, bad);
}

}  // namespace

int main() {
    TestMillionFeedbacks();
    TestRandom100k();
    TestScenarioLowLatencyStable();
    TestScenarioHighLossConstantDelay();
    TestScenarioDelayBurst();
    TestMixedFlowsResetAndLoss();
    TestFrameRandomRoundTrip();
    TestFrameMillionCodec();
    TestFrameStickyHalfAndCorrupt();
    TestFrameMixedErrorRecovery();
    std::printf("[bwe-frame-bc] %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
