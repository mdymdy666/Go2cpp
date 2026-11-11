/**
 * @file test_media_cross.cpp
 * @brief Cross-platform semantics guard for the media module.
 * @details
 * The media module is compiled on Linux only today: cmake/Go2CppMedia.cmake
 * returns early on WIN32, so no media target exists on Windows. This test is
 * still written with explicit platform branches so the same assertions become
 * active as soon as a Windows backend is added.
 *
 * Covered here:
 *   1. JitterBuffer: 100k packets arrive in shuffled blocks (fixed seed) and
 *      must be delivered in strict sequence with no loss and no duplicates;
 *      plus overflow (oldest slot overwritten), gap wait/skip, 32-bit wrap.
 *   2. Capture: with DISPLAY cleared the X11 factory must return nullptr and a
 *      non-empty error string instead of an object that yields empty frames.
 *      When X11 is compiled out the branch is expressed at compile time.
 *   3. Signaling: RFC 8445 candidate type preferences and priority ordering
 *      (host > prflx > srflx > relay) plus candidate text round trip.
 *   4. Codec: with no H.264 backend the factories must return nullptr while
 *      raw/delta codecs keep working (the documented fallback chain).
 *
 * Randomness is a fixed-seed mt19937 and time is a simulated nanosecond
 * counter: deterministic, no sleeping.
 * @author go2cpp contributors
 * @date 2026-11-11
 * @copyright MIT License
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <stdlib.h>
#include <string>
#include <vector>

#include "go2cpp/media/capture.hpp"
#include "go2cpp/media/jitter_buffer.hpp"
#include "go2cpp/media/signaling.hpp"
#include "media_test_util.hpp"

#if defined(GO2CPP_MEDIA_HAVE_X11)
// codec.cpp calls X11Available() from ProbeAvailability(), so pulling codec.o
// into an X11-OFF link leaves an undefined symbol. The codec cases therefore
// compile only when the X11 capture backend is part of the build.
#include "go2cpp/media/codec.hpp"
#include "go2cpp/media/pixel.hpp"
#endif

#define MEDIA_CHECK_LE(actual, bound) MEDIA_CHECK((actual) <= (bound))

namespace {

using namespace go2cpp::media;

constexpr std::int64_t kMsNs = 1'000'000;

/// @brief A buffer whose wait window is fixed (adaptive depth disabled).
JitterBufferConfig FixedDelayConfig(std::uint32_t capacity, std::int64_t delay_ns) {
    JitterBufferConfig config;
    config.capacity = capacity;
    config.max_payload_bytes = 1200;
    config.adaptive = false;
    config.startup_buffering = false;
    config.base_delay_ns = delay_ns;
    config.min_delay_ns = delay_ns;
    config.max_delay_ns = delay_ns;
    return config;
}

/// @brief Writes seq into the first 4 payload bytes (rest stays a constant).
void StampPayload(std::vector<std::uint8_t>* payload, std::uint32_t seq) {
    std::memcpy(payload->data(), &seq, sizeof(seq));
}

// ---------------------------------------------------------------------------
// JitterBuffer: 100k packets in shuffled blocks, strictly ordered delivery.
// ---------------------------------------------------------------------------
void TestJitterRandomReorder100k() {
    JitterBuffer buffer(FixedDelayConfig(512, 20 * kMsNs));

    constexpr std::uint32_t kTotal = 100000;
    constexpr std::uint32_t kBlock = 100;
    constexpr std::size_t kPayloadBytes = 1200;
    static_assert(kTotal % kBlock == 0, "block must divide total");

    std::vector<std::uint8_t> payload(kPayloadBytes, 0xA5);
    std::mt19937 rng(20261111U);
    std::int64_t now = 0;
    std::uint32_t expected = 0;
    std::uint64_t delivered = 0;
    std::uint64_t push_rejects = 0;
    std::uint64_t order_violations = 0;
    std::uint64_t payload_violations = 0;

    for (std::uint32_t base = 0; base < kTotal; base += kBlock) {
        std::uint32_t order[kBlock];
        for (std::uint32_t i = 0; i < kBlock; ++i) {
            order[i] = base + i;
        }
        for (std::uint32_t i = kBlock; i > 1; --i) {
            const std::uint32_t j = static_cast<std::uint32_t>(rng() % i);
            const std::uint32_t tmp = order[i - 1];
            order[i - 1] = order[j];
            order[j] = tmp;
        }
        // Anchor the buffer on the first packet of the block, then let the
        // shuffled remainder arrive; this keeps the case about reordering
        // rather than about start-up anchoring.
        for (std::uint32_t i = 0; i < kBlock; ++i) {
            if (order[i] == base) {
                const std::uint32_t tmp = order[0];
                order[0] = order[i];
                order[i] = tmp;
                break;
            }
        }
        for (std::uint32_t i = 0; i < kBlock; ++i) {
            const std::uint32_t seq = order[i];
            StampPayload(&payload, seq);
            now += kMsNs + static_cast<std::int64_t>(rng() % 250000U);
            if (buffer.Push(seq, seq * 3000U, payload.data(), payload.size(), now) !=
                PushResult::kAccepted) {
                ++push_rejects;
            }
        }
        const std::int64_t drain_now = now + 100 * kMsNs;
        JitterPacketView view;
        for (;;) {
            const PopResult result = buffer.Pop(&view, drain_now);
            if (result != PopResult::kOk) {
                break;
            }
            if (view.seq != expected) {
                ++order_violations;
            }
            std::uint32_t stamped = 0;
            std::memcpy(&stamped, view.data, sizeof(stamped));
            if (stamped != view.seq || view.bytes != kPayloadBytes) {
                ++payload_violations;
            }
            expected = view.seq + 1;
            ++delivered;
        }
    }

    const JitterStats stats = buffer.Snapshot();
    MEDIA_CHECK_EQ(push_rejects, 0U);
    MEDIA_CHECK_EQ(order_violations, 0U);
    MEDIA_CHECK_EQ(payload_violations, 0U);
    MEDIA_CHECK_EQ(delivered, static_cast<std::uint64_t>(kTotal));
    MEDIA_CHECK_EQ(stats.accepted, static_cast<std::uint64_t>(kTotal));
    MEDIA_CHECK_EQ(stats.delivered, static_cast<std::uint64_t>(kTotal));
    MEDIA_CHECK_EQ(stats.duplicates, 0U);
    MEDIA_CHECK_EQ(stats.dropped_late, 0U);
    MEDIA_CHECK_EQ(stats.dropped_invalid, 0U);
    MEDIA_CHECK_EQ(stats.overwrites, 0U);
    MEDIA_CHECK_EQ(stats.lost_packets, 0U);
    MEDIA_CHECK_EQ(stats.gap_events, 0U);
    MEDIA_CHECK_EQ(stats.discontinuities, 0U);
    MEDIA_CHECK_GE(stats.reordered, 50000U);
    MEDIA_CHECK_LE(stats.max_buffered, static_cast<std::uint64_t>(kBlock));
    MEDIA_CHECK_EQ(buffer.buffered(), 0U);
    std::printf("[jitter] 100k shuffled packets: delivered=%llu reordered=%llu max_buffered=%llu\n",
                static_cast<unsigned long long>(delivered),
                static_cast<unsigned long long>(stats.reordered),
                static_cast<unsigned long long>(stats.max_buffered));
}

// ---------------------------------------------------------------------------
// JitterBuffer: overflow drops the oldest slot, never the newest.
// ---------------------------------------------------------------------------
void TestJitterOverflowResetsToNewest() {
    // capacity=8: seq 8 arrives with ahead == capacity, which the buffer treats
    // as a stream restart (ResetTo) rather than a slot overwrite. The contract
    // is "drop the oldest window, keep the newest packet" -- assert that
    // explicitly instead of assuming a ring-overwrite path exists.
    JitterBuffer buffer(FixedDelayConfig(8, 20 * kMsNs));
    std::vector<std::uint8_t> payload(64, 0x5A);
    std::int64_t now = 0;
    for (std::uint32_t seq = 0; seq < 8; ++seq) {
        StampPayload(&payload, seq);
        now += kMsNs;
        MEDIA_CHECK(buffer.Push(seq, seq * 3000U, payload.data(), payload.size(), now) ==
                    PushResult::kAccepted);
    }
    StampPayload(&payload, 8);
    now += kMsNs;
    MEDIA_CHECK(buffer.Push(8, 8 * 3000U, payload.data(), payload.size(), now) ==
                PushResult::kDiscontinuity);
    for (std::uint32_t seq = 9; seq < 16; ++seq) {
        StampPayload(&payload, seq);
        now += kMsNs;
        MEDIA_CHECK(buffer.Push(seq, seq * 3000U, payload.data(), payload.size(), now) ==
                    PushResult::kAccepted);
    }
    JitterStats stats = buffer.Snapshot();
    MEDIA_CHECK_EQ(stats.accepted, 16U);
    MEDIA_CHECK_EQ(stats.discontinuities, 1U);
    MEDIA_CHECK_EQ(stats.overwrites, 0U);
    MEDIA_CHECK_EQ(buffer.buffered(), 8U);
    MEDIA_CHECK_EQ(buffer.next_seq(), 8U);

    const std::int64_t drain_now = now + 1000 * kMsNs;
    std::uint32_t expected = 8;
    std::uint64_t delivered = 0;
    JitterPacketView view;
    for (;;) {
        const PopResult result = buffer.PopFlush(&view, drain_now);
        if (result != PopResult::kOk) {
            break;
        }
        MEDIA_CHECK_EQ(view.seq, expected);
        ++expected;
        ++delivered;
    }
    MEDIA_CHECK_EQ(delivered, 8U);
    stats = buffer.Snapshot();
    MEDIA_CHECK_EQ(stats.lost_packets, 0U);
    MEDIA_CHECK_EQ(stats.gap_events, 0U);
    std::printf("[jitter] overflow: seq 8 with capacity 8 resets the window; kept 8..15\n");
}

// JitterBuffer: a missing sequence waits for the window, then is skipped.
// ---------------------------------------------------------------------------
void TestJitterGapWaitThenSkip() {
    JitterBuffer buffer(FixedDelayConfig(64, 20 * kMsNs));
    std::vector<std::uint8_t> payload(1200, 0x3C);
    JitterPacketView view;
    for (std::uint32_t seq = 0; seq < 5; ++seq) {
        StampPayload(&payload, seq);
        MEDIA_CHECK(buffer.Push(seq, seq * 3000U, payload.data(), payload.size(),
                                static_cast<std::int64_t>(seq) * kMsNs) == PushResult::kAccepted);
    }
    std::uint32_t expected = 0;
    for (;;) {
        const PopResult result = buffer.Pop(&view, 10 * kMsNs);
        if (result != PopResult::kOk) {
            break;
        }
        MEDIA_CHECK_EQ(view.seq, expected);
        ++expected;
    }
    MEDIA_CHECK_EQ(expected, 5U);

    for (std::uint32_t seq = 6; seq < 10; ++seq) {
        StampPayload(&payload, seq);
        MEDIA_CHECK(buffer.Push(seq, seq * 3000U, payload.data(), payload.size(),
                                100 * kMsNs + static_cast<std::int64_t>(seq) * kMsNs) ==
                    PushResult::kAccepted);
    }
    // Missing seq 5: the first Pop starts the 20ms hole timer and returns empty.
    MEDIA_CHECK(buffer.Pop(&view, 110 * kMsNs) == PopResult::kEmpty);
    // Past the deadline: seq 5 is counted lost and seq 6 is delivered.
    MEDIA_CHECK(buffer.Pop(&view, 131 * kMsNs) == PopResult::kOk);
    MEDIA_CHECK_EQ(view.seq, 6U);
    const JitterStats stats = buffer.Snapshot();
    MEDIA_CHECK_EQ(stats.lost_packets, 1U);
    MEDIA_CHECK_EQ(stats.gap_events, 1U);
    MEDIA_CHECK_EQ(buffer.next_seq(), 7U);
    std::printf("[jitter] gap: waited 20ms, then skipped seq 5 and delivered seq 6\n");
}

// ---------------------------------------------------------------------------
// JitterBuffer: shuffled packets across the 32-bit wrap point stay ordered.
// ---------------------------------------------------------------------------
void TestJitterWrapAroundReorder() {
    JitterBuffer buffer(FixedDelayConfig(64, 20 * kMsNs));
    constexpr std::uint32_t kStart = 0xFFFFFFC0U;
    constexpr std::uint32_t kCount = 64;
    std::vector<std::uint8_t> payload(1200, 0x77);
    std::uint32_t order[kCount];
    for (std::uint32_t i = 0; i < kCount; ++i) {
        order[i] = kStart + i;
    }
    std::mt19937 rng(777U);
    for (std::uint32_t i = kCount; i > 1; --i) {
        const std::uint32_t j = static_cast<std::uint32_t>(rng() % i);
        const std::uint32_t tmp = order[i - 1];
        order[i - 1] = order[j];
        order[j] = tmp;
    }
    for (std::uint32_t i = 0; i < kCount; ++i) {
        if (order[i] == kStart) {
            const std::uint32_t tmp = order[0];
            order[0] = order[i];
            order[i] = tmp;
            break;
        }
    }
    std::int64_t now = 0;
    for (std::uint32_t i = 0; i < kCount; ++i) {
        const std::uint32_t seq = order[i];
        StampPayload(&payload, seq);
        now += kMsNs;
        MEDIA_CHECK(buffer.Push(seq, seq * 3000U, payload.data(), payload.size(), now) ==
                    PushResult::kAccepted);
    }
    std::uint32_t expected = kStart;
    std::uint64_t delivered = 0;
    JitterPacketView view;
    const std::int64_t drain_now = now + 100 * kMsNs;
    for (;;) {
        const PopResult result = buffer.Pop(&view, drain_now);
        if (result != PopResult::kOk) {
            break;
        }
        MEDIA_CHECK_EQ(view.seq, expected);
        ++expected;
        ++delivered;
    }
    MEDIA_CHECK_EQ(delivered, static_cast<std::uint64_t>(kCount));
    const JitterStats stats = buffer.Snapshot();
    MEDIA_CHECK_EQ(stats.discontinuities, 0U);
    MEDIA_CHECK_EQ(stats.lost_packets, 0U);
    MEDIA_CHECK_EQ(stats.duplicates, 0U);
    MEDIA_CHECK_EQ(stats.overwrites, 0U);
    std::printf("[jitter] wrap-around: 64 shuffled packets across 0xFFFFFFFF delivered in order\n");
}

// ---------------------------------------------------------------------------
// Capture: unavailable X11 must be an explicit error, not an empty frame.
// ---------------------------------------------------------------------------
void TestCapturePlatformAbility() {
#if defined(_WIN32)
    // Windows stub: the source factory must fail explicitly, never hand back
    // an object that silently produces empty frames. (The media target is not
    // built on Windows today; this branch keeps the contract compiled.)
    MEDIA_CHECK(!X11Available());
    X11CaptureConfig config;
    std::string error;
    const auto capture = CreateX11Capture(config, &error);
    MEDIA_CHECK(capture == nullptr);
    MEDIA_CHECK(!error.empty());
    std::printf("[capture] Windows stub: nullptr + explicit error\n");
#elif defined(GO2CPP_MEDIA_HAVE_X11)
    const char* saved = ::getenv("DISPLAY");
    const std::string saved_display = (saved != nullptr) ? std::string(saved) : std::string();
    const bool had_display = saved != nullptr;
    ::unsetenv("DISPLAY");
    MEDIA_CHECK(!X11Available());
    X11CaptureConfig config;
    std::string error;
    const auto capture = CreateX11Capture(config, &error);
    MEDIA_CHECK(capture == nullptr);
    MEDIA_CHECK(!error.empty());
    if (had_display) {
        ::setenv("DISPLAY", saved_display.c_str(), 1);
    }
    SyntheticCapture synthetic(64, 48, SyntheticPattern::kPatch);
    MEDIA_CHECK(synthetic.available());
    VideoFrame frame;
    MEDIA_CHECK(synthetic.Capture(&frame));
    MEDIA_CHECK(frame.Valid());
    MEDIA_CHECK_EQ(frame.width, 64);
    MEDIA_CHECK_EQ(frame.height, 48);
    MEDIA_CHECK_EQ(frame.format, PixelFormat::kBGRA);
    std::printf("[capture] DISPLAY cleared -> nullptr + error (%zu bytes), synthetic fallback OK\n",
                error.size());
#else
    // X11 source excluded by CMake (MEDIA_HAVE_X11=OFF): the API does not exist
    // in this configuration, so only the backend-independent fallback is
    // asserted here. The explicit-error contract is covered by the X11-ON case.
    std::printf("[capture] X11 backend compiled out (MEDIA_HAVE_X11=OFF); synthetic fallback only\n");
    SyntheticCapture synthetic(64, 48, SyntheticPattern::kStatic);
    MEDIA_CHECK(synthetic.available());
    VideoFrame frame;
    MEDIA_CHECK(synthetic.Capture(&frame));
    MEDIA_CHECK(frame.Valid());
#endif
}

// ---------------------------------------------------------------------------
// Signaling: RFC 8445 candidate type preferences and priority ordering.
// ---------------------------------------------------------------------------
void TestSignalingCandidateOrdering() {
    const IceCandidateType types[] = {IceCandidateType::kHost, IceCandidateType::kSrflx,
                                      IceCandidateType::kPrflx, IceCandidateType::kRelay};
    for (const IceCandidateType type : types) {
        const char* name = IceCandidateTypeName(type);
        MEDIA_CHECK(name != nullptr);
        if (name != nullptr) {
            const auto parsed = ParseIceCandidateType(name);
            MEDIA_CHECK(parsed.has_value());
            if (parsed.has_value()) {
                MEDIA_CHECK(*parsed == type);
            }
        }
    }
    MEDIA_CHECK_EQ(IceCandidateTypePreference(IceCandidateType::kHost), 126U);
    MEDIA_CHECK_EQ(IceCandidateTypePreference(IceCandidateType::kPrflx), 110U);
    MEDIA_CHECK_EQ(IceCandidateTypePreference(IceCandidateType::kSrflx), 100U);
    MEDIA_CHECK_EQ(IceCandidateTypePreference(IceCandidateType::kRelay), 0U);

    const std::uint32_t host = ComputeIceCandidatePriority(IceCandidateType::kHost);
    const std::uint32_t prflx = ComputeIceCandidatePriority(IceCandidateType::kPrflx);
    const std::uint32_t srflx = ComputeIceCandidatePriority(IceCandidateType::kSrflx);
    const std::uint32_t relay = ComputeIceCandidatePriority(IceCandidateType::kRelay);
    MEDIA_CHECK_EQ(host, (126U << 24) | (65535U << 8) | 255U);
    MEDIA_CHECK(host > prflx);
    MEDIA_CHECK(prflx > srflx);
    MEDIA_CHECK(srflx > relay);
    MEDIA_CHECK(relay > 0U);
    MEDIA_CHECK(ComputeIceCandidatePriority(IceCandidateType::kHost, 1000, 1) <
                ComputeIceCandidatePriority(IceCandidateType::kHost, 2000, 1));
    MEDIA_CHECK(ComputeIceCandidatePriority(IceCandidateType::kHost, 1000, 1) >
                ComputeIceCandidatePriority(IceCandidateType::kHost, 1000, 2));

    IceCandidate candidate;
    candidate.type = IceCandidateType::kSrflx;
    candidate.foundation = "f-cross";
    candidate.priority = srflx;
    candidate.address = "203.0.113.7";
    candidate.port = 5001;
    candidate.related_address = "192.168.1.10";
    candidate.related_port = 5000;
    const auto decoded = IceCandidate::Parse(candidate.ToString());
    MEDIA_CHECK(decoded.has_value());
    if (decoded.has_value()) {
        MEDIA_CHECK(*decoded == candidate);
    }
    MEDIA_CHECK(!IceCandidate::Parse("").has_value());
    MEDIA_CHECK(!IceCandidate::Parse("garbage").has_value());
    MEDIA_CHECK(!IceCandidate::Parse("candidate:1 1 udp 1 1.2.3.4 0 typ host").has_value());

    std::vector<IceCandidate> ranked;
    for (const IceCandidateType type : types) {
        IceCandidate item;
        item.type = type;
        item.foundation = "rank";
        item.address = "192.0.2.1";
        item.port = 5000;
        item.priority = ComputeIceCandidatePriority(type);
        ranked.push_back(item);
    }
    std::sort(ranked.begin(), ranked.end(), [](const IceCandidate& a, const IceCandidate& b) {
        return a.priority > b.priority;
    });
    MEDIA_CHECK_EQ(ranked.size(), std::size_t{4});
    if (ranked.size() == 4) {
        MEDIA_CHECK(ranked[0].type == IceCandidateType::kHost);
        MEDIA_CHECK(ranked[1].type == IceCandidateType::kPrflx);
        MEDIA_CHECK(ranked[2].type == IceCandidateType::kSrflx);
        MEDIA_CHECK(ranked[3].type == IceCandidateType::kRelay);
    }
    std::printf("[signaling] candidate order host>prflx>srflx>relay, priorities=%u/%u/%u/%u\n",
                host, prflx, srflx, relay);
}

#if defined(GO2CPP_MEDIA_HAVE_X11)
// ---------------------------------------------------------------------------
// Codec: without an H.264 backend the factories must degrade explicitly.
// ---------------------------------------------------------------------------
VideoFrame MakeBgraFrame(int width, int height) {
    VideoFrame frame;
    frame.width = width;
    frame.height = height;
    frame.format = PixelFormat::kBGRA;
    frame.stride = width * 4;
    frame.frame_id = 0;
    frame.keyframe = true;
    frame.data.resize(BgraFrameBytes(width, height));
    for (std::size_t i = 0; i < frame.data.size(); ++i) {
        frame.data[i] = static_cast<std::uint8_t>((i * 37U + 11U) & 0xFFU);
    }
    return frame;
}

void TestCodecFallback() {
    MEDIA_CHECK(CreateEncoder(CodecKind::kH264, 320, 240) == nullptr);
    MEDIA_CHECK(CreateDecoder(CodecKind::kH264, 320, 240) == nullptr);

    const CodecKind kinds[] = {CodecKind::kRawBgra, CodecKind::kRawI420,
                               CodecKind::kDeltaI420};
    for (const CodecKind kind : kinds) {
        const auto encoder = CreateEncoder(kind, 64, 48);
        const auto decoder = CreateDecoder(kind, 64, 48);
        MEDIA_CHECK(encoder != nullptr);
        MEDIA_CHECK(decoder != nullptr);
        if (!encoder || !decoder) {
            continue;
        }
        const VideoFrame source = MakeBgraFrame(64, 48);
        std::vector<std::uint8_t> encoded;
        MEDIA_CHECK(encoder->Encode(source, &encoded));
        MEDIA_CHECK(!encoded.empty());
        VideoFrame decoded;
        MEDIA_CHECK(decoder->Decode(encoded.data(), encoded.size(), &decoded));
        MEDIA_CHECK_EQ(decoded.width, 64);
        MEDIA_CHECK_EQ(decoded.height, 48);
        MEDIA_CHECK(decoded.Valid());
        const PixelFormat expected =
            (kind == CodecKind::kRawBgra) ? PixelFormat::kBGRA : PixelFormat::kI420;
        MEDIA_CHECK_EQ(decoded.format, expected);

        const char* name = CodecKindName(kind);
        MEDIA_CHECK(name != nullptr);
        CodecKind parsed = CodecKind::kH264;
        MEDIA_CHECK(ParseCodecKind(name, &parsed));
        MEDIA_CHECK_EQ(parsed, kind);
    }
    std::printf("[codec] h264 factories null (no backend); raw/delta round trips OK\n");
}
#endif

}  // namespace

int main() {
    std::printf("[media_cross] cross-platform guard: jitter/capture/signaling/codec\n");
    TestJitterRandomReorder100k();
    TestJitterOverflowResetsToNewest();
    TestJitterGapWaitThenSkip();
    TestJitterWrapAroundReorder();
    TestCapturePlatformAbility();
    TestSignalingCandidateOrdering();
#if defined(GO2CPP_MEDIA_HAVE_X11)
    TestCodecFallback();
#else
    std::printf("[codec] skipped: X11 backend off (codec.cpp links X11Available)\n");
#endif
    return media_test::Finish("test_media_cross");
}
