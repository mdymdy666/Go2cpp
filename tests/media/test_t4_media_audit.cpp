/**
 * @file test_t4_media_audit.cpp
 * @brief T4 media audit: characterization tests for defect repros and safety invariants.
 * @details Every check maps to a file:line in docs/reports/t3/module/media.md sections 9-11.
 *          Defect repros intentionally assert the CURRENT (buggy) behavior so the
 *          regression is locked and can be flipped after the fix; each such check is
 *          prefixed with T4-D<n>.
 */

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "go2cpp/bento/net/protocol.hpp"
#include "go2cpp/media/dtls_transport.hpp"
#include "go2cpp/media/jitter_buffer.hpp"
#include "go2cpp/media/sfu.hpp"
#include "go2cpp/media/srtp.hpp"
#include "media_test_util.hpp"

namespace {

using namespace go2cpp::media;

// ---------------------------------------------------------------------------
// 1. SRTP replay window: semantics and 48-bit boundary.
// ---------------------------------------------------------------------------
void TestReplayWindow() {
    SrtpReplayWindow window;
    MEDIA_CHECK(!window.initialized());
    MEDIA_CHECK(window.Accept(100));
    MEDIA_CHECK(!window.Accept(100));
    MEDIA_CHECK(window.Accept(37));
    MEDIA_CHECK(!window.WouldAccept(36));
    // WouldAccept must not move the window.
    MEDIA_CHECK_EQ(window.highest_index(), std::uint64_t{100});
    MEDIA_CHECK(window.Accept(200));
    MEDIA_CHECK(window.WouldAccept(137));
    MEDIA_CHECK(!window.WouldAccept(136));
    window.Reset();
    MEDIA_CHECK(!window.initialized());
    MEDIA_CHECK_EQ(window.highest_index(), std::uint64_t{0});

    const std::uint64_t max_index = MakeSrtpIndex(0xFFFFFFFFu, 0xFFFFu);
    MEDIA_CHECK(window.Accept(max_index));
    MEDIA_CHECK(!window.Accept(max_index));
    MEDIA_CHECK(window.WouldAccept(max_index - 63U));
    MEDIA_CHECK(!window.WouldAccept(max_index - 64U));
}

// ---------------------------------------------------------------------------
// 2. T4-D1: SrtpRocState::EstimateIndex underflows ROC-1 when roc_ == 0.
//    srtp.cpp:766-776 returns index 0xFFFFFFFF:seq; feeding it to the replay
//    window moves highest_ to ~2^48, so every later packet looks "too old".
// ---------------------------------------------------------------------------
void TestRocUnderflowDefect() {
    SrtpRocState state;
    MEDIA_CHECK_EQ(state.Commit(0x1000), MakeSrtpIndex(0, 0x1000));
    const std::uint64_t index = state.EstimateIndex(0x9001);
    // D1 已修：roc_==0 不再下溢成 0xFFFFFFFF，超前包仍属于 ROC 0。
    MEDIA_CHECK_EQ(index, MakeSrtpIndex(0, 0x9001));

    SrtpReplayWindow window;
    MEDIA_CHECK(window.Accept(index));
    MEDIA_CHECK_EQ(window.highest_index(), index);
    // 正常后继包仍可接受：不会因一次超前包永久失步。
    MEDIA_CHECK(window.WouldAccept(MakeSrtpIndex(0, 0x9002)));
    MEDIA_CHECK(window.Accept(MakeSrtpIndex(0, 0x9002)));
}

// ---------------------------------------------------------------------------
// 3. T4-D3: SrtpSession::Unprotect has no replay state (srtp.hpp:518), and the
//    only replay-window implementation is not referenced from src/media at all.
//    The same protected datagram is accepted twice unless the caller wires a
//    window; this test locks that integration gap.
// ---------------------------------------------------------------------------
void TestSrtpSessionHasNoReplayState() {
    SrtpSession session(SrtpProtectionProfile::kAes128CmHmacSha1_80);
    std::uint8_t key[16];
    std::uint8_t salt[14];
    for (std::size_t i = 0; i < sizeof(key); ++i) {
        key[i] = static_cast<std::uint8_t>(i + 1U);
    }
    for (std::size_t i = 0; i < sizeof(salt); ++i) {
        salt[i] = static_cast<std::uint8_t>(0x10U + i);
    }
    MEDIA_CHECK(session.SetMasterKey(key, sizeof(key), salt, sizeof(salt)));

    std::vector<std::uint8_t> rtp(12U + 32U, 0);
    rtp[0] = 0x80;
    rtp[1] = 96;
    rtp[2] = 0;
    rtp[3] = 7;
    rtp[4] = 0;
    rtp[5] = 0;
    rtp[6] = 0x23;
    rtp[7] = 0x28;
    rtp[8] = 0x12;
    rtp[9] = 0x34;
    rtp[10] = 0x56;
    rtp[11] = 0x78;
    for (std::size_t i = 12; i < rtp.size(); ++i) {
        rtp[i] = static_cast<std::uint8_t>(i * 3U);
    }
    const std::vector<std::uint8_t> protected_packet = session.Protect(rtp, 0, 7);
    MEDIA_CHECK(protected_packet.size() > rtp.size());

    // 裸 session 仍然无状态（头文件已写明「不做重放判定」）：两次都成功。
    const auto first = session.Unprotect(protected_packet, 0);
    const auto replay = session.Unprotect(protected_packet, 0);
    MEDIA_CHECK(first.has_value());
    MEDIA_CHECK(replay.has_value());
    MEDIA_CHECK(first.has_value() && replay.has_value() && *first == *replay);
    MEDIA_CHECK(first.has_value() && *first == rtp);

    // D2 已修：SrtpReceiver 把认证、ROC 推断与重放窗口接在一起。
    SrtpReceiver receiver(session);
    MEDIA_CHECK(receiver.has_key());
    const auto accepted = receiver.Unprotect(protected_packet);
    const auto replayed = receiver.Unprotect(protected_packet);
    MEDIA_CHECK(accepted.has_value());
    MEDIA_CHECK(accepted.has_value() && *accepted == rtp);
    MEDIA_CHECK(!replayed.has_value());
    MEDIA_CHECK_EQ(receiver.replay_window().highest_index(), MakeSrtpIndex(0, 7));
}

// ---------------------------------------------------------------------------
// 4. T4-D2: ResetTo() on a stream discontinuity clears slots but keeps
//    m_has_timing / m_prev_timestamp (jitter_buffer.cpp:289-301), so the first
//    packet after a long gap is measured against the old stream and the
//    adaptive target delay is pushed straight to max_delay_ns.
// ---------------------------------------------------------------------------
void TestJitterReanchorDefect() {
    JitterBufferConfig config;
    config.capacity = 8;
    config.max_payload_bytes = 64;
    config.adaptive = true;
    config.startup_buffering = false;
    JitterBuffer buffer(config);
    std::uint8_t payload[64] = {};

    MEDIA_CHECK(buffer.Push(1000, 0, payload, sizeof(payload), 0) == PushResult::kAccepted);
    MEDIA_CHECK(buffer.Push(1001, 9000, payload, sizeof(payload), 20'000'000) ==
                PushResult::kAccepted);
    MEDIA_CHECK(buffer.Push(5000, 900000, payload, sizeof(payload), 40'000'000) ==
                PushResult::kDiscontinuity);
    // D3 已修：重锚同时清空时序状态，不再把旧流的时间戳差算进抖动。
    MEDIA_CHECK_EQ(buffer.jitter_ns(), std::int64_t{0});
    MEDIA_CHECK_EQ(buffer.target_delay_ns(), config.base_delay_ns);
}

// ---------------------------------------------------------------------------
// 5. T4-D4: FrameJitterBuffer stores PacketRef::bytes in uint16_t
//    (jitter_buffer.cpp:773). A packet of exactly 65536 bytes truncates to 0,
//    yet the frame is reported complete and assembled with 0 bytes.
// ---------------------------------------------------------------------------
void TestFrameJitterLargePayloadDefect() {
    FrameJitterConfig config;
    config.capacity = 2;
    config.max_payload_bytes = 65536;
    config.max_frame_bytes = 131072;
    config.max_packets_per_frame = 4;
    config.target_delay_ns = 0;
    config.min_target_delay_ns = 0;
    config.max_target_delay_ns = 0;
    config.startup_buffering = false;
    FrameJitterBuffer buffer(config);

    std::vector<std::uint8_t> payload(65536U, 0x5A);
    FrameJitterPacket packet;
    packet.seq = 10;
    packet.timestamp = 9000;
    packet.first = true;
    packet.marker = true;
    packet.keyframe = true;
    packet.payload = payload.data();
    packet.bytes = payload.size();
    MEDIA_CHECK(buffer.Push(packet) == FramePushResult::kCompleted);

    FrameJitterFrameView view;
    MEDIA_CHECK(buffer.Pop(&view, 1'000'000'000LL) == FramePopResult::kOk);
    MEDIA_CHECK_EQ(view.packets, std::uint16_t{1});
    MEDIA_CHECK(!view.incomplete);
    MEDIA_CHECK_EQ(view.bytes, std::size_t{65536});  // D4 已修：uint32 不再截断。
}

// ---------------------------------------------------------------------------
// 6. Helper: build one Bento video fragment with VideoChannel (same as test_sfu).
// ---------------------------------------------------------------------------
std::vector<std::uint8_t> MakeSingleFragment(std::uint32_t frame_id, bool key,
                                             std::size_t payload_bytes) {
    std::vector<std::uint8_t> captured;
    go2cpp::bento::VideoChannel channel(
        [&captured](const std::uint8_t* data, std::size_t bytes) {
            captured.assign(data, data + bytes);
            return true;
        },
        go2cpp::bento::VideoChannel::DeliverFn{});
    std::vector<std::uint8_t> payload(payload_bytes, 0);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::uint8_t>((i * 31U + frame_id * 13U) & 0xFFU);
    }
    if (!channel.SendFrame(frame_id, key, payload.data(), payload.size())) {
        return {};
    }
    return captured;
}

// ---------------------------------------------------------------------------
// 7. T4-D5: inside a forwarding callback, Leave() defers Cleanup
//    (sfu.cpp:196-205). peer_count() and peers() do not filter dead peers
//    (sfu.cpp:351-370), so the same query returns 3 while HasPeer() returns
//    false. This contradicts the "consistent inside callbacks" contract.
// ---------------------------------------------------------------------------
void TestSfuDeadPeerVisibilityDefect() {
    SfuRouter router;
    MEDIA_CHECK(router.CreateRoom("audit") == SfuStatus::kOk);
    MEDIA_CHECK(router.Join("audit", 1) == SfuStatus::kOk);
    MEDIA_CHECK(router.Join("audit", 2) == SfuStatus::kOk);
    MEDIA_CHECK(router.Join("audit", 3) == SfuStatus::kOk);
    MEDIA_CHECK(router.Publish("audit", 1, 10) == SfuStatus::kOk);

    bool left = false;
    bool saw_consistent = false;
    std::size_t calls = 0;
    SfuStatus leave_status = SfuStatus::kOk;
    MEDIA_CHECK(router.Subscribe("audit", 2, 1, 10, [&](const SfuFragment&) {
        if (!left) {
            left = true;
            leave_status = router.Leave("audit", 3);
            // D5 已修：回调内查询也必须排除 dead peer。
            if (router.peer_count("audit") == 2U && !router.HasPeer("audit", 3)) {
                saw_consistent = true;
            }
        }
        ++calls;
    }) == SfuStatus::kOk);

    const std::vector<std::uint8_t> fragment = MakeSingleFragment(1, true, 200);
    MEDIA_CHECK(!fragment.empty());
    const std::size_t delivered =
        router.ForwardFragment("audit", 1, 10, fragment.data(), fragment.size(), 0);
    MEDIA_CHECK_EQ(delivered, std::size_t{1});
    MEDIA_CHECK_EQ(calls, std::size_t{1});
    MEDIA_CHECK(leave_status == SfuStatus::kOk);
    MEDIA_CHECK(saw_consistent);
    // After the forwarding call returns, deferred Cleanup removes the dead peer.
    MEDIA_CHECK_EQ(router.peer_count("audit"), std::size_t{2});
    MEDIA_CHECK(!router.HasPeer("audit", 3));
}

// ---------------------------------------------------------------------------
// 8. DTLS config validation boundaries and null backend state machine.
// ---------------------------------------------------------------------------
std::string MakeFingerprint() {
    std::string text = "sha-256 ";
    for (int group = 0; group < 32; ++group) {
        if (group != 0) {
            text += ':';
        }
        text += "AB";
    }
    return text;
}

void TestDtlsValidationBoundaries() {
    DtlsConfig config;
    config.srtp_profiles = {SrtpProtectionProfile::kAes128CmHmacSha1_80};
    MEDIA_CHECK(ValidateDtlsConfig(config) == DtlsStatus::kOk);

    const std::string fingerprint = MakeFingerprint();
    MEDIA_CHECK_EQ(fingerprint.size(), std::size_t{103});
    config.remote_fingerprint = fingerprint;
    MEDIA_CHECK(ValidateDtlsConfig(config) == DtlsStatus::kOk);

    config.remote_fingerprint[0] = 'S';  // algorithm name is case-insensitive
    MEDIA_CHECK(ValidateDtlsConfig(config) == DtlsStatus::kOk);
    config.remote_fingerprint = fingerprint;

    config.remote_fingerprint.pop_back();
    MEDIA_CHECK(ValidateDtlsConfig(config) == DtlsStatus::kInvalidArgument);
    config.remote_fingerprint = fingerprint + "0";
    MEDIA_CHECK(ValidateDtlsConfig(config) == DtlsStatus::kInvalidArgument);
    config.remote_fingerprint = fingerprint;
    config.remote_fingerprint[8] = 'G';
    MEDIA_CHECK(ValidateDtlsConfig(config) == DtlsStatus::kInvalidArgument);
    config.remote_fingerprint.clear();

    config.srtp_profiles.clear();
    MEDIA_CHECK(ValidateDtlsConfig(config) == DtlsStatus::kInvalidArgument);
    config.srtp_profiles = {SrtpProtectionProfile::kAes128CmHmacSha1_80,
                            SrtpProtectionProfile::kAes128CmHmacSha1_80};
    MEDIA_CHECK(ValidateDtlsConfig(config) == DtlsStatus::kInvalidArgument);

    NullDtlsTransport backend;
    MEDIA_CHECK(backend.state() == DtlsState::kNew);
    DtlsConfig good;
    good.srtp_profiles = {SrtpProtectionProfile::kAes128CmHmacSha1_80};
    MEDIA_CHECK(backend.Start(good) == DtlsStatus::kPlatformUnsupported);
    MEDIA_CHECK(backend.Step() == DtlsStatus::kPlatformUnsupported);
    MEDIA_CHECK(backend.state() == DtlsState::kNew);
    // T2-1：默认构建有 libssl 后端；工厂选择真实实现，null 实现只在无 OpenSSL 时出现。
    auto created = CreateDtlsTransport();
    MEDIA_CHECK(created != nullptr);
    if (DtlsBackendAvailable()) {
        MEDIA_CHECK(dynamic_cast<NullDtlsTransport*>(created.get()) == nullptr);
    } else {
        MEDIA_CHECK(dynamic_cast<NullDtlsTransport*>(created.get()) != nullptr);
    }
    std::uint8_t material[32] = {};
    MEDIA_CHECK(backend.ExportKeyingMaterial("", nullptr, 0, false, material, sizeof(material)) ==
                DtlsStatus::kInvalidArgument);
    MEDIA_CHECK(backend.Send(nullptr, 0) == DtlsStatus::kInvalidArgument);
    MEDIA_CHECK(backend.Receive(nullptr, 0) == DtlsStatus::kInvalidArgument);
}

}  // namespace

int main() {
    std::printf("[t4-audit] media defect characterization + safety invariants\n");
    TestReplayWindow();
    TestRocUnderflowDefect();
    TestSrtpSessionHasNoReplayState();
    TestJitterReanchorDefect();
    TestFrameJitterLargePayloadDefect();
    TestSfuDeadPeerVisibilityDefect();
    TestDtlsValidationBoundaries();
    return media_test::Finish("test_t4_media_audit");
}
