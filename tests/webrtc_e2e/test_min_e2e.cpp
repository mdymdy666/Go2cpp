/**
 * @file test_min_e2e.cpp
 * @brief WebRTC 最小管线的端到端测试：双线程真实 TCP 信令 + UDP/SRTP 媒体。
 * @details 用例：
 *          1. 变异：answerer 用错误 PSK → 全部解保护失败（红）；
 *          2. 还原：默认 PSK → 10/10 帧、逐字节一致、MSE = 0（绿）；
 *          3. 丢包：offerer 跳过第 2 帧 → answerer 发 NACK → 重传后仍 10/10。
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
Pair RunPair(int frames, int drop_frame, const std::string& answerer_psk, bool verbose) {
    using go2cpp::webrtc_min::Role;
    using go2cpp::webrtc_min::Session;
    using go2cpp::webrtc_min::SessionConfig;

    SessionConfig offer_config;
    offer_config.role = Role::kOfferer;
    offer_config.signal_port = 0;
    offer_config.frames = frames;
    offer_config.drop_frame = drop_frame;
    offer_config.verbose = verbose;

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
    Session answerer(answer_config);

    std::thread offerer_thread([&offerer, &pair] { pair.offerer = offerer.Run(); });
    std::thread answerer_thread([&answerer, &pair] { pair.answerer = answerer.Run(); });
    offerer_thread.join();
    answerer_thread.join();
    return pair;
}

/// 变异用例（红）：错误 PSK 必须让 SRTP 解保护全部失败。
void CaseMutationWrongPsk() {
    const auto pair = RunPair(10, -1, "wrong-psk", false);
    std::printf("[case] mutation-wrong-psk: decoded=%d srtp-failures=%d received=%d ok=%d\n",
                pair.answerer.frames_decoded, pair.answerer.srtp_failures,
                pair.answerer.frames_received, pair.answerer.ok ? 1 : 0);
    CHECK(pair.answerer.frames_received > 0);       // 网络到达了
    CHECK(pair.answerer.frames_decoded == 0);       // 但一帧也解不开
    CHECK(pair.answerer.srtp_failures > 0);
    CHECK(!pair.answerer.ok);
}

/// 还原用例（绿）：默认 PSK 下 10 帧全收且内容逐字节一致。
void CaseBaseline() {
    const auto pair = RunPair(10, -1, go2cpp::webrtc_min::kDefaultPsk, false);
    std::printf("[case] baseline: sent=%d received=%d decoded=%d mismatches=%d mse=%.6f ok=%d/%d\n",
                pair.offerer.frames_sent, pair.answerer.frames_received,
                pair.answerer.frames_decoded, pair.answerer.payload_mismatches, pair.answerer.mse,
                pair.offerer.ok ? 1 : 0, pair.answerer.ok ? 1 : 0);
    CHECK(pair.offerer.ok);
    CHECK(pair.answerer.ok);
    CHECK(pair.offerer.frames_sent == 10);
    CHECK(pair.answerer.frames_decoded == 10);
    CHECK(pair.answerer.payload_mismatches == 0);
    CHECK(pair.answerer.mse == 0.0);
    CHECK(pair.answerer.pli_sent == 1);
}

/// 丢包用例：NACK 反馈 + 重传后仍然 10/10。
void CaseNackRetransmit() {
    const auto pair = RunPair(10, 2, go2cpp::webrtc_min::kDefaultPsk, false);
    std::printf("[case] nack-retransmit: decoded=%d nack-sent=%d retransmits=%d pli-recv=%d ok=%d\n",
                pair.answerer.frames_decoded, pair.answerer.nack_sent, pair.offerer.retransmits,
                pair.offerer.pli_received, pair.answerer.ok ? 1 : 0);
    CHECK(pair.offerer.ok);
    CHECK(pair.answerer.ok);
    CHECK(pair.answerer.frames_decoded == 10);
    CHECK(pair.answerer.payload_mismatches == 0);
    CHECK(pair.answerer.nack_sent >= 1);
    CHECK(pair.offerer.retransmits >= 1);
}

}  // namespace

int main() {
    std::printf("[webrtc_e2e] start (real TCP signaling + UDP/SRTP media)\n");
    CaseMutationWrongPsk();  // 红
    CaseBaseline();          // 绿
    CaseNackRetransmit();    // 反馈环
    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
