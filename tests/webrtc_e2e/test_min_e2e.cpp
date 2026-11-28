/**
 * @file test_min_e2e.cpp
 * @brief WebRTC 最小管线的端到端测试：双线程真实 TCP 信令 + UDP 上的 DTLS 1.2 + SRTP 媒体。
 * @details 用例：
 *          1. 变异：answerer 用错误 PSK → DTLS 握手失败，双方都没有可用 SRTP 密钥（红）；
 *          2. 还原：默认 PSK → 10/10 帧、逐字节一致、MSE = 0、两端导出密钥一致（绿）；
 *          3. 丢包：offerer 跳过第 2 帧 → answerer 发 NACK → 重传后仍 10/10；
 *          4. 视频：`--video=mjpeg|h264` 真实编码 10 帧 → SRTP → 解码，最差 PSNR ≥30 dB
 *             （后端不可用时打印 SKIP，不计失败）。
 *          退出码 0/1；输出 `checks=N failures=M`。
 * @author go2cpp contributors
 * @date 2026-11-28
 * @copyright MIT License
 */

#include "webrtc_min.hpp"

#include <cstdio>
#include <string>
#include <thread>

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* file, int line, const char* expression) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("FAIL %s:%d: %s\n", file, line, expression);
    }
}

#define CHECK(expr) Check((expr), __FILE__, __LINE__, #expr)

struct Pair {
    go2cpp::webrtc_min::SessionResult offerer;
    go2cpp::webrtc_min::SessionResult answerer;
};

/// 起一对真实会话：offerer 先 Prepare 拿到端口，再让 answerer 连接。
Pair RunPair(int frames, int drop_frame, const std::string& answerer_psk, bool verbose,
             std::optional<go2cpp::media::VideoCodecId> video = std::nullopt) {
    using go2cpp::webrtc_min::Role;
    using go2cpp::webrtc_min::Session;
    using go2cpp::webrtc_min::SessionConfig;

    SessionConfig offer_config;
    offer_config.role = Role::kOfferer;
    offer_config.signal_port = 0;
    offer_config.frames = frames;
    offer_config.drop_frame = drop_frame;
    offer_config.verbose = verbose;
    offer_config.video_codec = video;

    Session offerer(offer_config);
    Pair pair;
    if (!offerer.Prepare()) {
        pair.offerer.error = "offerer prepare failed";
        pair.answerer.error = "offerer prepare failed";
        return pair;
    }

    SessionConfig answer_config;
    answer_config.role = Role::kAnswerer;
    answer_config.connect_port = offerer.signal_port();
    answer_config.frames = frames;
    answer_config.psk = answerer_psk;
    answer_config.verbose = verbose;
    answer_config.video_codec = video;
    Session answerer(answer_config);

    std::thread offerer_thread([&offerer, &pair] { pair.offerer = offerer.Run(); });
    std::thread answerer_thread([&answerer, &pair] { pair.answerer = answerer.Run(); });
    offerer_thread.join();
    answerer_thread.join();
    return pair;
}

/// 变异用例（红）：错误 PSK → DTLS 握手失败，双方都拿不到 SRTP 密钥。
void CaseMutationWrongPsk() {
    const auto pair = RunPair(10, -1, "wrong-psk", false);
    std::printf("[case] mutation-wrong-psk: offerer(ok=%d err=%s) answerer(ok=%d err=%s)\n",
                pair.offerer.ok ? 1 : 0, pair.offerer.error.c_str(), pair.answerer.ok ? 1 : 0,
                pair.answerer.error.c_str());
    CHECK(!pair.offerer.dtls_connected);
    CHECK(!pair.answerer.dtls_connected);
    CHECK(!pair.offerer.ok);
    CHECK(!pair.answerer.ok);
    CHECK(pair.offerer.dtls_srtp_key_hex.empty());
    CHECK(pair.answerer.dtls_srtp_key_hex.empty());
    CHECK(pair.offerer.dtls_key_memcmp == -1);  // 从未走到两端密钥比较
    CHECK(pair.answerer.dtls_key_memcmp == -1);
    CHECK(pair.offerer.error.find("dtls") != std::string::npos);
    CHECK(pair.answerer.error.find("dtls") != std::string::npos);
}

/// 还原用例（绿）：默认 PSK 下 10 帧全收、内容逐字节一致、两端导出密钥相同。
void CaseBaseline() {
    const auto pair = RunPair(10, -1, go2cpp::webrtc_min::kDefaultPsk, false);
    std::printf("[case] baseline: sent=%d received=%d decoded=%d mismatches=%d mse=%.6f ok=%d/%d\n",
                pair.offerer.frames_sent, pair.answerer.frames_received,
                pair.answerer.frames_decoded, pair.answerer.payload_mismatches, pair.answerer.mse,
                pair.offerer.ok ? 1 : 0, pair.answerer.ok ? 1 : 0);
    std::printf("[case] baseline: dtls connected=%d/%d rounds=%d/%d key-first8=%s/%s\n",
                pair.offerer.dtls_connected ? 1 : 0, pair.answerer.dtls_connected ? 1 : 0,
                pair.offerer.dtls_handshake_rounds, pair.answerer.dtls_handshake_rounds,
                pair.offerer.dtls_srtp_key_hex.c_str(), pair.answerer.dtls_srtp_key_hex.c_str());
    CHECK(pair.offerer.ok);
    CHECK(pair.answerer.ok);
    CHECK(pair.offerer.dtls_connected);
    CHECK(pair.answerer.dtls_connected);
    CHECK(pair.offerer.dtls_handshake_rounds > 0);
    CHECK(pair.answerer.dtls_handshake_rounds > 0);
    CHECK(pair.offerer.dtls_srtp_key_hex.size() == 16U);   // 前 8 字节 = 16 hex
    CHECK(pair.answerer.dtls_srtp_key_hex.size() == 16U);
    // Session 内部已用 memcmp 比较过对端 hex；这里再断言两端结果字段一致。
    CHECK(pair.offerer.dtls_srtp_key_hex == pair.answerer.dtls_srtp_key_hex);
    CHECK(pair.offerer.dtls_key_memcmp == 0);
    CHECK(pair.answerer.dtls_key_memcmp == 0);
    CHECK(pair.offerer.frames_sent == 10);
    CHECK(pair.answerer.frames_decoded == 10);
    CHECK(pair.answerer.payload_mismatches == 0);
    CHECK(pair.answerer.mse == 0.0);
    CHECK(pair.answerer.srtp_failures == 0);
    CHECK(pair.answerer.pli_sent == 1);
}

/// 丢包用例：NACK 反馈 + 重传后仍然 10/10（DTLS 密钥不变）。
void CaseNackRetransmit() {
    const auto pair = RunPair(10, 2, go2cpp::webrtc_min::kDefaultPsk, false);
    std::printf("[case] nack-retransmit: decoded=%d nack-sent=%d retransmits=%d pli-recv=%d ok=%d\n",
                pair.answerer.frames_decoded, pair.answerer.nack_sent, pair.offerer.retransmits,
                pair.offerer.pli_received, pair.answerer.ok ? 1 : 0);
    CHECK(pair.offerer.ok);
    CHECK(pair.answerer.ok);
    CHECK(pair.offerer.dtls_connected);
    CHECK(pair.answerer.dtls_connected);
    CHECK(pair.offerer.dtls_srtp_key_hex == pair.answerer.dtls_srtp_key_hex);
    CHECK(pair.offerer.dtls_key_memcmp == 0);
    CHECK(pair.answerer.dtls_key_memcmp == 0);
    CHECK(pair.answerer.frames_decoded == 10);
    CHECK(pair.answerer.payload_mismatches == 0);
    CHECK(pair.answerer.nack_sent >= 1);
    CHECK(pair.offerer.retransmits >= 1);
}

/// 视频后端是否可用（不可用则用例 SKIP，不计失败）。
bool VideoBackendAvailable(go2cpp::media::VideoCodecId id) {
    const auto availability = go2cpp::media::ProbeVideoCodecAvailability();
    switch (id) {
        case go2cpp::media::VideoCodecId::kH264:
            return availability.h264;
        case go2cpp::media::VideoCodecId::kMjpeg:
            return availability.mjpeg;
        case go2cpp::media::VideoCodecId::kMpeg4:
            return availability.mpeg4;
        case go2cpp::media::VideoCodecId::kVp8:
            return availability.vp8;
    }
    return false;
}

/// 视频用例（绿）：真实编码 10 帧 → SRTP → 解码，10/10 且最差 PSNR ≥30 dB。
void CaseVideo(go2cpp::media::VideoCodecId id) {
    const char* name = go2cpp::media::VideoCodecIdName(id);
    if (!VideoBackendAvailable(id)) {
        std::printf("[case] video-%s: SKIP (backend unavailable)\n", name);
        return;
    }
    const auto pair = RunPair(10, -1, go2cpp::webrtc_min::kDefaultPsk, false, id);
    std::printf(
        "[case] video-%s: encoded=%d decoded=%d decode-failures=%d psnr=%.2f dB mse=%.4f "
        "ok=%d/%d err=%s\n",
        name, pair.offerer.video_frames_encoded, pair.answerer.video_frames_decoded,
        pair.answerer.video_decode_failures, pair.answerer.psnr, pair.answerer.mse,
        pair.offerer.ok ? 1 : 0, pair.answerer.ok ? 1 : 0, pair.answerer.error.c_str());
    CHECK(pair.offerer.ok);
    CHECK(pair.answerer.ok);
    CHECK(pair.offerer.dtls_connected);
    CHECK(pair.answerer.dtls_connected);
    CHECK(pair.offerer.video_frames_encoded == 10);
    CHECK(pair.offerer.max_video_packet_bytes > 0);
    CHECK(pair.answerer.frames_received == 10);
    CHECK(pair.answerer.frames_decoded == 10);
    CHECK(pair.answerer.video_frames_decoded == 10);
    CHECK(pair.answerer.video_decode_failures == 0);
    CHECK(pair.answerer.payload_mismatches == 0);
    CHECK(pair.answerer.psnr >= go2cpp::webrtc_min::kMinVideoPsnr);
    CHECK(pair.offerer.video_codec == std::string(name));
    CHECK(pair.answerer.video_codec == std::string(name));
    CHECK(pair.offerer.dtls_srtp_key_hex == pair.answerer.dtls_srtp_key_hex);
}

}  // namespace

int main() {
    std::printf("[webrtc_e2e] start (TCP signaling + DTLS 1.2 + UDP/SRTP media)\n");
    CaseMutationWrongPsk();  // 红
    CaseBaseline();          // 绿
    CaseNackRetransmit();    // 反馈环
    // 真实视频编解码：MJPEG（每帧独立）+ H.264（libx264，帧间预测）。
    CaseVideo(go2cpp::media::VideoCodecId::kMjpeg);
    CaseVideo(go2cpp::media::VideoCodecId::kH264);
    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
