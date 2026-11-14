/**
 * @file test_signaling.cpp
 * @brief 信令测试：offer/answer 往返、候选交换、状态机、SDP 往返、P2P 集成，
 *        以及 6 个真实协商场景（1v1、SFU 三方、trickle、relay 降级、超时、answer 校验）。
 * @details 断言使用 `media_test_util.hpp` 的轻量宏；SDP 一律经过
 *          `ToSdp() → ParseSdp()` 文本往返，模拟真实信令通道。
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include "../common/temp_dir.hpp"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "go2cpp/media/dtls_transport.hpp"
#include "go2cpp/media/signaling.hpp"
#include "media_test_util.hpp"

#if defined(GO2CPP_MEDIA_HAVE_P2P)
#include "go2cpp/p2p/candidate.hpp"
#include "go2cpp/p2p/signaling.hpp"
#endif

#if !defined(_WIN32)
#include <unistd.h>
#else
#include "go2cpp/platform/last_error.hpp"     // LastSocketErrorCode
#include "go2cpp/platform/socket_compat.hpp"  // EnsureWinsockOnce / WSAStartup 返回码转发
#endif

namespace {

using go2cpp::media::ComputeIceCandidatePriority;
using go2cpp::media::DtlsSetup;
using go2cpp::media::IceCandidate;
using go2cpp::media::IceCandidateType;
using go2cpp::media::MediaKind;
using go2cpp::media::SdpDirection;
using go2cpp::media::SessionDescription;
using go2cpp::media::SignalingConfig;
using go2cpp::media::SignalingMessage;
using go2cpp::media::SignalingMessageType;
using go2cpp::media::SignalingRole;
using go2cpp::media::SignalingSession;
using go2cpp::media::SignalingState;
using go2cpp::media::SignalingStatus;
using go2cpp::media::ValidateSdpSemantics;

constexpr const char* kFingerprint =
    "sha-256 AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:"
    "AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99";

/// @brief 可注入时钟，驱动协商超时测试。
struct FakeClock {
    std::uint64_t now = 1000;
};

IceCandidate MakeCandidate(IceCandidateType type, std::string foundation, std::string address,
                           std::uint16_t port, std::string related_address = {},
                           std::uint16_t related_port = 0) {
    IceCandidate candidate;
    candidate.type = type;
    candidate.foundation = std::move(foundation);
    candidate.address = std::move(address);
    candidate.port = port;
    candidate.related_address = std::move(related_address);
    candidate.related_port = related_port;
    candidate.priority = ComputeIceCandidatePriority(type);
    return candidate;
}

std::vector<IceCandidate> StandardCandidates(std::string_view prefix, std::uint16_t base_port) {
    std::vector<IceCandidate> candidates;
    candidates.push_back(MakeCandidate(IceCandidateType::kHost, std::string(prefix) + "h",
                                       "192.168.1.10", base_port));
    candidates.push_back(MakeCandidate(IceCandidateType::kSrflx, std::string(prefix) + "s",
                                       "203.0.113.7", static_cast<std::uint16_t>(base_port + 1),
                                       "192.168.1.10", base_port));
    candidates.push_back(MakeCandidate(IceCandidateType::kRelay, std::string(prefix) + "r",
                                       "198.51.100.9", static_cast<std::uint16_t>(base_port + 2),
                                       "198.51.100.9", 3478));
    return candidates;
}

SignalingConfig MakeOffererConfig(FakeClock& clock, std::vector<IceCandidate> candidates = {}) {
    SignalingConfig config;
    config.role = SignalingRole::kOfferer;
    config.session_id = "offerer-session";
    config.ice_ufrag = "uF1x";
    config.ice_pwd = "0123456789abcdef01234567";
    config.fingerprint = kFingerprint;
    config.local_candidates = std::move(candidates);
    config.clock = [&clock]() { return clock.now; };
    return config;
}

SignalingConfig MakeAnswererConfig(FakeClock& clock, std::vector<IceCandidate> candidates = {}) {
    SignalingConfig config;
    config.role = SignalingRole::kAnswerer;
    config.session_id = "answerer-session";
    config.ice_ufrag = "aN2y";
    config.ice_pwd = "abcdef0123456789abcdef01";
    config.fingerprint = kFingerprint;
    config.local_candidates = std::move(candidates);
    config.clock = [&clock]() { return clock.now; };
    return config;
}

struct Pair {
    std::unique_ptr<SignalingSession> offerer;
    std::unique_ptr<SignalingSession> answerer;
};

Pair MakePair(FakeClock& clock, bool with_candidates = true) {
    Pair pair;
    pair.offerer = std::make_unique<SignalingSession>(MakeOffererConfig(
        clock, with_candidates ? StandardCandidates("o", 5000) : std::vector<IceCandidate>{}));
    pair.answerer = std::make_unique<SignalingSession>(MakeAnswererConfig(
        clock, with_candidates ? StandardCandidates("a", 6000) : std::vector<IceCandidate>{}));
    return pair;
}

/// @brief 走完整 SignalingMessage + SDP 文本往返的 offer/answer。
bool ExchangeOfferAnswer(Pair* pair, std::string* error) {
    auto offer = pair->offerer->CreateOffer(error);
    if (!offer.has_value()) {
        return false;
    }
    SignalingMessage offer_message;
    offer_message.type = SignalingMessageType::kOffer;
    offer_message.sdp = offer->ToSdp();
    auto received_offer = SignalingMessage::Parse(offer_message.ToText(), error);
    if (!received_offer.has_value() || received_offer->type != SignalingMessageType::kOffer) {
        return false;
    }
    auto parsed_offer = SessionDescription::ParseSdp(received_offer->sdp, error);
    if (!parsed_offer.has_value()) {
        return false;
    }
    parsed_offer->type = go2cpp::media::SdpType::kOffer;
    if (pair->answerer->SetRemoteOffer(*parsed_offer, error) != SignalingStatus::kOk) {
        return false;
    }
    auto answer = pair->answerer->CreateAnswer(error);
    if (!answer.has_value()) {
        return false;
    }
    SignalingMessage answer_message;
    answer_message.type = SignalingMessageType::kAnswer;
    answer_message.sdp = answer->ToSdp();
    auto received_answer = SignalingMessage::Parse(answer_message.ToText(), error);
    if (!received_answer.has_value() || received_answer->type != SignalingMessageType::kAnswer) {
        return false;
    }
    auto parsed_answer = SessionDescription::ParseSdp(received_answer->sdp, error);
    if (!parsed_answer.has_value()) {
        return false;
    }
    parsed_answer->type = go2cpp::media::SdpType::kAnswer;
    return pair->offerer->SetRemoteAnswer(*parsed_answer, error) == SignalingStatus::kOk;
}

std::optional<IceCandidate> FindCandidate(const std::vector<IceCandidate>& candidates,
                                          IceCandidateType type) {
    for (const IceCandidate& candidate : candidates) {
        if (candidate.type == type) {
            return candidate;
        }
    }
    return std::nullopt;
}

bool ConnectPair(Pair* pair, std::string* error) {
    const auto offerer_local =
        FindCandidate(pair->offerer->local_candidates(), IceCandidateType::kHost);
    const auto offerer_remote =
        FindCandidate(pair->offerer->remote_candidates(), IceCandidateType::kHost);
    const auto answerer_local =
        FindCandidate(pair->answerer->local_candidates(), IceCandidateType::kHost);
    const auto answerer_remote =
        FindCandidate(pair->answerer->remote_candidates(), IceCandidateType::kHost);
    if (!offerer_local || !offerer_remote || !answerer_local || !answerer_remote) {
        if (error != nullptr) {
            *error = "缺少 host 候选";
        }
        return false;
    }
    if (pair->offerer->OnIceConnected(*offerer_local, *offerer_remote, error) !=
        SignalingStatus::kOk) {
        return false;
    }
    return pair->answerer->OnIceConnected(*answerer_local, *answerer_remote, error) ==
           SignalingStatus::kOk;
}

// ---------------------------------------------------------------------------
// 1. offer/answer 往返（SDP + 信令消息 + 状态）
// ---------------------------------------------------------------------------
void TestOfferAnswerRoundTrip() {
    FakeClock clock;
    Pair pair = MakePair(clock);
    std::string error;
    MEDIA_CHECK(ExchangeOfferAnswer(&pair, &error));
    if (!error.empty()) {
        std::printf("[ERROR] %s\n", error.c_str());
    }
    MEDIA_CHECK_EQ(pair.offerer->state(), SignalingState::kAnswering);
    MEDIA_CHECK_EQ(pair.answerer->state(), SignalingState::kAnswering);
    MEDIA_CHECK(pair.offerer->local_description() != nullptr);
    MEDIA_CHECK(pair.offerer->remote_description() != nullptr);
    MEDIA_CHECK(pair.answerer->local_description() != nullptr);
    MEDIA_CHECK(pair.answerer->remote_description() != nullptr);

    const SessionDescription* local_offer = pair.offerer->local_description();
    MEDIA_CHECK_EQ(local_offer->media.size(), std::size_t{2});
    MEDIA_CHECK_EQ(local_offer->FindMedia("0")->kind, MediaKind::kVideo);
    MEDIA_CHECK_EQ(local_offer->FindMedia("1")->kind, MediaKind::kAudio);
    MEDIA_CHECK_EQ(local_offer->FindMedia("0")->codecs.front().payload_type, 96);
    MEDIA_CHECK_EQ(local_offer->FindMedia("1")->codecs.front().payload_type, 111);
    MEDIA_CHECK_EQ(local_offer->bundle_mids.size(), std::size_t{2});
    MEDIA_CHECK_EQ(local_offer->AllCandidates().size(), std::size_t{6});  // 3 候选 × 2 m-line

    MEDIA_CHECK_EQ(pair.offerer->local_setup(), DtlsSetup::kActpass);
    MEDIA_CHECK_EQ(pair.answerer->local_setup(), DtlsSetup::kActive);
    MEDIA_CHECK_EQ(pair.offerer->remote_setup(), DtlsSetup::kActive);
    MEDIA_CHECK_EQ(pair.answerer->remote_setup(), DtlsSetup::kActpass);

    MEDIA_CHECK_EQ(pair.offerer->remote_candidates().size(), std::size_t{3});
    MEDIA_CHECK_EQ(pair.answerer->remote_candidates().size(), std::size_t{3});
    MEDIA_CHECK_EQ(pair.offerer->stats().offers_created, std::uint64_t{1});
    MEDIA_CHECK_EQ(pair.answerer->stats().offers_received, std::uint64_t{1});
    MEDIA_CHECK_EQ(pair.answerer->stats().answers_created, std::uint64_t{1});
    MEDIA_CHECK_EQ(pair.offerer->stats().answers_received, std::uint64_t{1});

    // SDP 文本往返必须逐字节一致（序列化顺序固定）。
    const std::string offer_sdp = local_offer->ToSdp();
    auto reparsed = SessionDescription::ParseSdp(offer_sdp, &error);
    MEDIA_CHECK(reparsed.has_value());
    MEDIA_CHECK_EQ(reparsed->ToSdp(), offer_sdp);

    // SDP 解析是控制面路径，这里给出 10k 次往返解析的吞吐基线。
    constexpr int kParseIterations = 10000;
    const auto parse_begin = std::chrono::steady_clock::now();
    for (int iteration = 0; iteration < kParseIterations; ++iteration) {
        std::string parse_error;
        auto round = SessionDescription::ParseSdp(offer_sdp, &parse_error);
        if (!round.has_value()) {
            MEDIA_CHECK(false);
            break;
        }
    }
    const auto parse_end = std::chrono::steady_clock::now();
    const double parse_ns =
        std::chrono::duration<double, std::nano>(parse_end - parse_begin).count() /
        kParseIterations;
    MEDIA_CHECK_GE(parse_ns, 0.0);
    std::printf("[PERF] SDP parse: %.0f ns/次 (%d 次)\n", parse_ns, kParseIterations);

    // 信令消息的 offer/candidate/bye 都能往返。
    SignalingMessage message;
    message.type = SignalingMessageType::kOffer;
    message.sdp = offer_sdp;
    auto decoded = SignalingMessage::Parse(message.ToText(), &error);
    MEDIA_CHECK(decoded.has_value());
    MEDIA_CHECK_EQ(decoded->sdp, offer_sdp);

    SignalingMessage candidate_message;
    candidate_message.type = SignalingMessageType::kCandidate;
    candidate_message.candidate = StandardCandidates("x", 7000).front();
    auto decoded_candidate = SignalingMessage::Parse(candidate_message.ToText(), &error);
    MEDIA_CHECK(decoded_candidate.has_value());
    MEDIA_CHECK(decoded_candidate->candidate == candidate_message.candidate);

    SignalingMessage bye_message;
    bye_message.type = SignalingMessageType::kBye;
    auto decoded_bye = SignalingMessage::Parse(bye_message.ToText(), &error);
    MEDIA_CHECK(decoded_bye.has_value());
    MEDIA_CHECK_EQ(decoded_bye->type, SignalingMessageType::kBye);
}

// ---------------------------------------------------------------------------
// 2. 候选交换 + connected 状态
// ---------------------------------------------------------------------------
void TestCandidateExchange() {
    FakeClock clock;
    Pair pair = MakePair(clock);
    std::string error;
    MEDIA_CHECK(ExchangeOfferAnswer(&pair, &error));

    // BestRemoteCandidate 按优先级取 host。
    auto best = pair.offerer->BestRemoteCandidate();
    MEDIA_CHECK(best.has_value());
    MEDIA_CHECK_EQ(best->type, IceCandidateType::kHost);
    MEDIA_CHECK_EQ(best->priority, 2130706431U);

    // 追加一个 relay 候选：去重 + 排序 + 计数。
    const IceCandidate extra = MakeCandidate(IceCandidateType::kRelay, "extra-r", "198.51.100.20",
                                             49500, "198.51.100.20", 3478);
    MEDIA_CHECK_EQ(pair.answerer->AddLocalCandidate(extra, &error), SignalingStatus::kOk);
    MEDIA_CHECK_EQ(pair.answerer->AddLocalCandidate(extra, &error), SignalingStatus::kOk);
    MEDIA_CHECK_EQ(pair.answerer->stats().local_candidates_added, std::uint64_t{4});
    MEDIA_CHECK_EQ(pair.offerer->AddRemoteCandidate(extra, &error), SignalingStatus::kOk);
    MEDIA_CHECK_EQ(pair.offerer->AddRemoteCandidate(extra, &error), SignalingStatus::kOk);
    MEDIA_CHECK_EQ(pair.offerer->stats().remote_candidates_duplicate, std::uint64_t{1});
    MEDIA_CHECK_EQ(pair.offerer->remote_candidates().size(), std::size_t{4});

    // SDP 里的候选同样会进入 remote_candidates。
    auto answer_sdp = pair.answerer->local_description()->ToSdp();
    MEDIA_CHECK(answer_sdp.find("a=candidate:") != std::string::npos);
    MEDIA_CHECK(answer_sdp.find(" typ host") != std::string::npos);
    MEDIA_CHECK(answer_sdp.find(" typ srflx") != std::string::npos);
    MEDIA_CHECK(answer_sdp.find(" typ relay") != std::string::npos);

    pair.offerer->EndOfRemoteCandidates();
    pair.answerer->EndOfRemoteCandidates();
    MEDIA_CHECK(pair.offerer->remote_end_of_candidates());
    MEDIA_CHECK(pair.answerer->remote_end_of_candidates());

    // 非法候选被拒绝并计数。
    IceCandidate invalid = extra;
    invalid.port = 0;
    MEDIA_CHECK_EQ(pair.offerer->AddRemoteCandidate(invalid, &error),
                   SignalingStatus::kCandidateRejected);
    MEDIA_CHECK_EQ(pair.offerer->stats().remote_candidates_rejected, std::uint64_t{1});

    MEDIA_CHECK(ConnectPair(&pair, &error));
    MEDIA_CHECK_EQ(pair.offerer->state(), SignalingState::kConnected);
    MEDIA_CHECK_EQ(pair.answerer->state(), SignalingState::kConnected);
    MEDIA_CHECK(pair.offerer->selected_local_candidate().has_value());
    MEDIA_CHECK(pair.offerer->selected_remote_candidate().has_value());
    MEDIA_CHECK_EQ(pair.offerer->selected_local_candidate()->type, IceCandidateType::kHost);
    MEDIA_CHECK_EQ(pair.offerer->selected_remote_candidate()->type, IceCandidateType::kHost);
    MEDIA_CHECK_EQ(pair.offerer->stats().ice_connected, std::uint64_t{1});

    // 已 connected 再上报选对：幂等拒绝，不改变状态。
    MEDIA_CHECK_EQ(pair.offerer->OnIceConnected(*pair.offerer->selected_local_candidate(),
                                                *pair.offerer->selected_remote_candidate(), &error),
                   SignalingStatus::kAlreadyConnected);

    // 优先级排序：host > srflx > relay。
    std::vector<IceCandidate> sorted = {
        MakeCandidate(IceCandidateType::kRelay, "r", "198.51.100.9", 5002),
        MakeCandidate(IceCandidateType::kHost, "h", "192.168.1.10", 5000),
        MakeCandidate(IceCandidateType::kSrflx, "s", "203.0.113.7", 5001),
    };
    go2cpp::media::SortCandidatesByPriority(&sorted);
    MEDIA_CHECK_EQ(sorted[0].type, IceCandidateType::kHost);
    MEDIA_CHECK_EQ(sorted[1].type, IceCandidateType::kSrflx);
    MEDIA_CHECK_EQ(sorted[2].type, IceCandidateType::kRelay);
    MEDIA_CHECK_EQ(ComputeIceCandidatePriority(IceCandidateType::kSrflx), 1694498815U);
    MEDIA_CHECK_EQ(ComputeIceCandidatePriority(IceCandidateType::kRelay), 16777215U);
}

// ---------------------------------------------------------------------------
// 3. 状态机：非法迁移、超时、关闭
// ---------------------------------------------------------------------------
void TestStateMachine() {
    FakeClock clock;
    std::string error;
    auto offerer = std::make_unique<SignalingSession>(MakeOffererConfig(clock));
    auto answerer = std::make_unique<SignalingSession>(MakeAnswererConfig(clock));

    // 角色错误：answerer 不能创建 offer；offerer 不能接收 offer。
    MEDIA_CHECK(!answerer->CreateOffer(&error).has_value());
    auto offer = offerer->CreateOffer(&error);
    MEDIA_CHECK(offer.has_value());
    MEDIA_CHECK_EQ(offerer->state(), SignalingState::kOffering);
    MEDIA_CHECK_EQ(offerer->CreateOffer(&error).has_value(), false);
    MEDIA_CHECK_EQ(offerer->state(), SignalingState::kOffering);
    MEDIA_CHECK_EQ(answerer->SetRemoteOffer(*offer, &error), SignalingStatus::kOk);
    MEDIA_CHECK_EQ(answerer->state(), SignalingState::kOffering);
    MEDIA_CHECK_EQ(answerer->SetRemoteOffer(*offer, &error), SignalingStatus::kInvalidState);
    MEDIA_CHECK_EQ(offerer->SetRemoteOffer(*offer, &error), SignalingStatus::kInvalidRole);

    // answer 之前不能接收 answer / 标记 connected（把 offer 当 answer 传会被
    // 描述校验拦下，返回 media-mismatch 而不是进入 answering）。
    MEDIA_CHECK_EQ(offerer->SetRemoteAnswer(*offer, &error), SignalingStatus::kMediaMismatch);
    MEDIA_CHECK_EQ(offerer->OnIceConnected(StandardCandidates("x", 9000).front(),
                                           StandardCandidates("y", 9100).front(), &error),
                   SignalingStatus::kInvalidState);

    auto answer = answerer->CreateAnswer(&error);
    MEDIA_CHECK(answer.has_value());
    MEDIA_CHECK_EQ(answerer->state(), SignalingState::kAnswering);
    MEDIA_CHECK_EQ(answerer->CreateAnswer(&error).has_value(), false);
    MEDIA_CHECK_EQ(offerer->SetRemoteAnswer(*answer, &error), SignalingStatus::kOk);
    MEDIA_CHECK_EQ(offerer->state(), SignalingState::kAnswering);
    MEDIA_CHECK_EQ(offerer->SetRemoteAnswer(*answer, &error), SignalingStatus::kInvalidState);

    // 超时：clock 前进，Tick 把 offering/answering 打到 failed。
    clock.now = 1000 + 30000 + 1;
    MEDIA_CHECK_EQ(offerer->Tick(), SignalingStatus::kTimeout);
    MEDIA_CHECK_EQ(offerer->state(), SignalingState::kFailed);
    MEDIA_CHECK_EQ(offerer->Tick(), SignalingStatus::kOk);
    MEDIA_CHECK_EQ(offerer->OnIceFailed(), SignalingStatus::kInvalidState);

    // 关闭之后所有协商/候选操作都拒绝。
    offerer->Close();
    MEDIA_CHECK_EQ(offerer->state(), SignalingState::kClosed);
    MEDIA_CHECK(!offerer->CreateOffer(&error).has_value());
    MEDIA_CHECK_EQ(offerer->AddLocalCandidate(StandardCandidates("z", 9200).front(), &error),
                   SignalingStatus::kClosed);

    // ICE 失败路径：answering → failed。
    FakeClock fresh_clock;
    Pair pair = MakePair(fresh_clock);
    MEDIA_CHECK(ExchangeOfferAnswer(&pair, &error));
    MEDIA_CHECK_EQ(pair.answerer->OnIceFailed(), SignalingStatus::kOk);
    MEDIA_CHECK_EQ(pair.answerer->state(), SignalingState::kFailed);
    MEDIA_CHECK_EQ(pair.answerer->stats().ice_failed, std::uint64_t{1});

    // 未收到对端描述时不能添加远端候选。
    FakeClock idle_clock;
    auto idle = std::make_unique<SignalingSession>(MakeOffererConfig(idle_clock));
    MEDIA_CHECK_EQ(idle->AddRemoteCandidate(StandardCandidates("i", 9300).front(), &error),
                   SignalingStatus::kNoRemoteDescription);
}

// ---------------------------------------------------------------------------
// 4. SDP 格式、解析容错与候选编解码
// ---------------------------------------------------------------------------
void TestSdpFormatAndParsing() {
    FakeClock clock;
    auto offerer =
        std::make_unique<SignalingSession>(MakeOffererConfig(clock, StandardCandidates("o", 5000)));
    std::string error;
    auto offer = offerer->CreateOffer(&error);
    MEDIA_CHECK(offer.has_value());
    const std::string sdp = offer->ToSdp();
    // 生成路径已经过 G4 闸门：真实 offer 的 5 项语义校验必须全部通过。
    MEDIA_CHECK(ValidateSdpSemantics(sdp).ok);

    const char* required[] = {
        "v=0\n",
        "o=- offerer-session 1 IN IP4 127.0.0.1\n",
        "s=go2cpp-media\n",
        "t=0 0\n",
        "a=group:BUNDLE 0 1\n",
        "m=video 9 UDP/TLS/RTP/SAVPF 96\n",
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\n",
        "c=IN IP4 0.0.0.0\n",
        "a=mid:0\n",
        "a=mid:1\n",
        "a=rtpmap:96 H264/90000\n",
        "a=fmtp:96 packetization-mode=1\n",
        "a=rtpmap:111 opus/48000/2\n",
        "a=sendrecv\n",
        "a=ice-ufrag:uF1x\n",
        "a=ice-options:trickle\n",
        "a=fingerprint:sha-256 ",
        "a=setup:actpass\n",
        "a=candidate:oh 1 udp 2130706431 192.168.1.10 5000 typ host",
        "a=candidate:os 1 udp 1694498815 203.0.113.7 5001 typ srflx raddr 192.168.1.10 rport 5000",
        "a=candidate:or 1 udp 16777215 198.51.100.9 5002 typ relay raddr 198.51.100.9 rport 3478",
    };
    for (const char* fragment : required) {
        const bool found = sdp.find(fragment) != std::string::npos;
        if (!found) {
            std::printf("[ERROR] SDP 缺少片段: %s\n", fragment);
        }
        MEDIA_CHECK(found);
    }

    auto parsed = SessionDescription::ParseSdp(sdp, &error);
    MEDIA_CHECK(parsed.has_value());
    MEDIA_CHECK_EQ(parsed->ToSdp(), sdp);
    MEDIA_CHECK_EQ(parsed->media.size(), std::size_t{2});
    MEDIA_CHECK_EQ(parsed->FindMedia("0")->candidates.size(), std::size_t{3});
    MEDIA_CHECK_EQ(parsed->FindMedia("0")->setup, DtlsSetup::kActpass);
    MEDIA_CHECK_EQ(parsed->FindMedia("1")->codecs.front().channels, 2);

    // 未知属性要忽略（浏览器会塞很多 rtcp-mux/extmap）。
    std::string tolerant = sdp;
    tolerant += "a=rtcp-mux\n";
    tolerant += "a=extmap:1 urn:ietf:params:rtp-hdrext:ssrc-audio-level\n";
    tolerant += "b=AS:300\n";
    MEDIA_CHECK(SessionDescription::ParseSdp(tolerant, &error).has_value());

    // 损坏的 SDP：必须整体失败并给出原因。
    auto expect_parse_failure = [](std::string_view text) {
        std::string message;
        const auto result = SessionDescription::ParseSdp(text, &message);
        MEDIA_CHECK(!result.has_value());
        MEDIA_CHECK(!message.empty());
    };
    expect_parse_failure("v=1\n");
    expect_parse_failure("v=0\no=- x 1 IN IP4 127.0.0.1\ns=x\nt=0 0\n");
    expect_parse_failure("v=0\no=- x 1 IN IP4 127.0.0.1\ns=x\nt=0 0\nm=video 9 udp 96\n");
    std::string bad_candidate = sdp;
    const std::size_t candidate_pos = bad_candidate.find("a=candidate:oh");
    MEDIA_CHECK(candidate_pos != std::string::npos);
    bad_candidate.replace(candidate_pos, bad_candidate.find('\n', candidate_pos) - candidate_pos,
                          "a=candidate:bad 1 udp 0 300.1.1.1 0 typ host");
    expect_parse_failure(bad_candidate);
    std::string bad_setup = sdp;
    const std::size_t setup_pos = bad_setup.find("a=setup:actpass");
    MEDIA_CHECK(setup_pos != std::string::npos);
    bad_setup.replace(setup_pos, 15, "a=setup:weird");
    expect_parse_failure(bad_setup);
    std::string duplicate_mid = sdp;
    const std::size_t second_mid = duplicate_mid.find("a=mid:1");
    MEDIA_CHECK(second_mid != std::string::npos);
    duplicate_mid.replace(second_mid, 7, "a=mid:0");
    expect_parse_failure(duplicate_mid);
    std::string unknown_bundle = sdp;
    const std::string bundle_line = "a=group:BUNDLE 0 1";
    const std::size_t bundle_pos = unknown_bundle.find(bundle_line);
    MEDIA_CHECK(bundle_pos != std::string::npos);
    unknown_bundle.replace(bundle_pos, bundle_line.size(), "a=group:BUNDLE 0 9");
    expect_parse_failure(unknown_bundle);

    // 候选文本格式与解析。
    for (const IceCandidateType type : {IceCandidateType::kHost, IceCandidateType::kSrflx,
                                        IceCandidateType::kRelay, IceCandidateType::kPrflx}) {
        IceCandidate candidate = MakeCandidate(type, "fnd", "192.0.2.10", 5100, "192.0.2.1", 5000);
        const std::string line = candidate.ToString();
        auto decoded = IceCandidate::Parse(line, &error);
        MEDIA_CHECK(decoded.has_value());
        MEDIA_CHECK(*decoded == candidate);
        MEDIA_CHECK_EQ(decoded->type, type);
        MEDIA_CHECK_EQ(decoded->related_port, 5000);
        MEDIA_CHECK_EQ(IceCandidate::Parse("a=" + line, &error).has_value(), true);
    }
    MEDIA_CHECK(!IceCandidate::Parse("candidate:1 1 udp 1 1.2.3.4 0 typ host", &error).has_value());
    MEDIA_CHECK(
        !IceCandidate::Parse("candidate:1 1 udp 1 1.2.3.4 5000 typ bogus", &error).has_value());
    MEDIA_CHECK(!IceCandidate::Parse("garbage", &error).has_value());

    // 信令消息格式错误。
    MEDIA_CHECK(!SignalingMessage::Parse("g2p-signal/1 offer\n", &error).has_value());
    MEDIA_CHECK(!SignalingMessage::Parse("bad header\nx", &error).has_value());
    MEDIA_CHECK(!SignalingMessage::Parse("g2p-signal/1 unknown\nx", &error).has_value());
}

// ---------------------------------------------------------------------------
// 4.1 SDP 语义校验（G4）：五个校验项各一正一反 + 真实浏览器风格 SDP
// ---------------------------------------------------------------------------

/// @brief 单段视频 SDP：方向/rtpmap/fmtp/ICE/BUNDLE/FID 全部合法的最小文本。
std::string BaseSemanticSdp() {
    return "v=0\n"
           "o=- 123456789 1 IN IP4 127.0.0.1\n"
           "s=-\n"
           "t=0 0\n"
           "a=group:BUNDLE 0\n"
           "m=video 9 UDP/TLS/RTP/SAVPF 96\n"
           "c=IN IP4 0.0.0.0\n"
           "a=mid:0\n"
           "a=rtpmap:96 H264/90000\n"
           "a=fmtp:96 packetization-mode=1\n"
           "a=sendrecv\n"
           "a=ice-ufrag:abcd\n"
           "a=ice-pwd:0123456789abcdef012345\n"
           "a=setup:actpass\n"
           "a=ssrc:111 cname:go2cpp\n"
           "a=ssrc:222 cname:go2cpp\n"
           "a=ssrc-group:FID 111 222\n";
}

/// @brief Chrome 风格 offer：音频+视频 BUNDLE、extmap/rtcp-mux、SSRC/FID、ICE 候选。
std::string BrowserStyleSdp() {
    return "v=0\n"
           "o=- 4611731400430051336 2 IN IP4 127.0.0.1\n"
           "s=-\n"
           "t=0 0\n"
           "a=group:BUNDLE 0 1\n"
           "a=extmap-allow-mixed\n"
           "a=msid-semantic: WMS 9e2c1f7a\n"
           "m=audio 9 UDP/TLS/RTP/SAVPF 111 63 9 0 8 13 110 126\n"
           "c=IN IP4 0.0.0.0\n"
           "a=rtcp:9 IN IP4 0.0.0.0\n"
           "a=ice-ufrag:4ZcD\n"
           "a=ice-pwd:2/1muCWoOi3uLifh0NuRHlZw\n"
           "a=ice-options:trickle\n"
           "a=fingerprint:sha-256 "
           "D2:FA:0E:C3:22:59:5E:14:95:69:92:3D:13:B4:84:24:"
           "2C:C2:A2:C0:3E:FD:34:8E:5E:EA:6F:AF:52:CE:E6:0F\n"
           "a=setup:actpass\n"
           "a=mid:0\n"
           "a=extmap:1 urn:ietf:params:rtp-hdrext:ssrc-audio-level\n"
           "a=sendrecv\n"
           "a=msid:9e2c1f7a audio\n"
           "a=rtcp-mux\n"
           "a=rtpmap:111 opus/48000/2\n"
           "a=rtcp-fb:111 transport-cc\n"
           "a=fmtp:111 minptime=10;useinbandfec=1\n"
           "a=rtpmap:63 red/48000/2\n"
           "a=fmtp:63 111/111\n"
           "a=rtpmap:9 G722/8000\n"
           "a=rtpmap:0 PCMU/8000\n"
           "a=rtpmap:8 PCMA/8000\n"
           "a=rtpmap:13 CN/8000\n"
           "a=rtpmap:110 telephone-event/48000\n"
           "a=rtpmap:126 telephone-event/8000\n"
           "a=ssrc:1234567890 cname:q1w2e3r4\n"
           "a=ssrc:1234567890 msid:9e2c1f7a audio\n"
           "m=video 9 UDP/TLS/RTP/SAVPF 96 97\n"
           "c=IN IP4 0.0.0.0\n"
           "a=rtcp:9 IN IP4 0.0.0.0\n"
           "a=ice-ufrag:4ZcD\n"
           "a=ice-pwd:2/1muCWoOi3uLifh0NuRHlZw\n"
           "a=ice-options:trickle\n"
           "a=fingerprint:sha-256 "
           "D2:FA:0E:C3:22:59:5E:14:95:69:92:3D:13:B4:84:24:"
           "2C:C2:A2:C0:3E:FD:34:8E:5E:EA:6F:AF:52:CE:E6:0F\n"
           "a=setup:actpass\n"
           "a=mid:1\n"
           "a=extmap:2 urn:ietf:params:rtp-hdrext:toffset\n"
           "a=sendrecv\n"
           "a=msid:9e2c1f7a video\n"
           "a=rtcp-mux\n"
           "a=rtcp-rsize\n"
           "a=rtpmap:96 VP8/90000\n"
           "a=rtcp-fb:96 goog-remb\n"
           "a=rtcp-fb:96 transport-cc\n"
           "a=rtpmap:97 rtx/90000\n"
           "a=fmtp:97 apt=96\n"
           "a=ssrc-group:FID 2222222222 3333333333\n"
           "a=ssrc:2222222222 cname:q1w2e3r4\n"
           "a=ssrc:3333333333 cname:q1w2e3r4\n"
           "a=candidate:842163049 1 udp 1677729535 192.168.1.5 52603 typ srflx "
           "raddr 10.0.0.2 rport 52603 generation 0\n"
           "a=end-of-candidates\n";
}

/// @brief 语义校验结果里是否有一条错误包含关键字。
bool HasSemanticError(const go2cpp::media::SdpValidationResult& result,
                      std::string_view keyword) {
    for (const std::string& error : result.errors) {
        if (error.find(std::string(keyword)) != std::string::npos) {
            return true;
        }
    }
    return false;
}

/// @brief 把 text 中第一次出现的 from 换成 to（测试构造非法 SDP 用）。
std::string ReplaceFirst(std::string text, std::string_view from, std::string_view to) {
    const std::size_t position = text.find(std::string(from));
    if (position != std::string::npos) {
        text.replace(position, from.size(), to);
    }
    return text;
}

void TestSdpSemanticValidation() {
    using go2cpp::media::SdpValidationResult;
    using go2cpp::media::ValidateSdpSemantics;

    const std::string base = BaseSemanticSdp();

    // 基线正例：五个校验项在单段 SDP 上全部满足。
    const SdpValidationResult base_result = ValidateSdpSemantics(base);
    MEDIA_CHECK(base_result.ok);
    MEDIA_CHECK(base_result.errors.empty());

    // ① 方向：合法且唯一（sendonly）；缺省方向按 sendrecv 处理，不报错。
    MEDIA_CHECK(ValidateSdpSemantics(ReplaceFirst(base, "a=sendrecv\n", "a=sendonly\n")).ok);
    MEDIA_CHECK(ValidateSdpSemantics(ReplaceFirst(base, "a=sendrecv\n", "")).ok);
    // ① 反例：同一段两个方向属性。
    const SdpValidationResult duplicate_direction_result =
        ValidateSdpSemantics(ReplaceFirst(base, "a=sendrecv\n", "a=sendrecv\na=inactive\n"));
    MEDIA_CHECK(!duplicate_direction_result.ok);
    MEDIA_CHECK(HasSemanticError(duplicate_direction_result, "方向"));
    // ① 反例：方向枚举拼写非法。
    const SdpValidationResult bad_direction_result =
        ValidateSdpSemantics(ReplaceFirst(base, "a=sendrecv\n", "a=sendrecvonly\n"));
    MEDIA_CHECK(!bad_direction_result.ok);
    MEDIA_CHECK(HasSemanticError(bad_direction_result, "方向"));

    // ② 正例：rtpmap/fmtp 与 m= payload 对齐（基线）。
    MEDIA_CHECK(ValidateSdpSemantics(base).ok);
    // ② 反例：rtpmap 的 payload 不在 m= 行。
    const SdpValidationResult bad_rtpmap_result = ValidateSdpSemantics(
        ReplaceFirst(ReplaceFirst(base, "a=fmtp:96 packetization-mode=1\n", ""),
                     "a=rtpmap:96 H264/90000\n", "a=rtpmap:97 H264/90000\n"));
    MEDIA_CHECK(!bad_rtpmap_result.ok);
    MEDIA_CHECK(HasSemanticError(bad_rtpmap_result, "rtpmap"));
    // ② 反例：fmtp 引用了不存在的 rtpmap。
    const SdpValidationResult bad_fmtp_result =
        ValidateSdpSemantics(ReplaceFirst(base, "a=fmtp:96", "a=fmtp:98"));
    MEDIA_CHECK(!bad_fmtp_result.ok);
    MEDIA_CHECK(HasSemanticError(bad_fmtp_result, "fmtp"));

    // ③ 正例：ufrag 4 / pwd 22 的最小合法边界（基线即边界值）。
    MEDIA_CHECK(ValidateSdpSemantics(base).ok);
    // ③ 反例：ufrag 只有 3 字符。
    const SdpValidationResult short_ufrag_result =
        ValidateSdpSemantics(ReplaceFirst(base, "a=ice-ufrag:abcd", "a=ice-ufrag:abc"));
    MEDIA_CHECK(!short_ufrag_result.ok);
    MEDIA_CHECK(HasSemanticError(short_ufrag_result, "ufrag"));
    // ③ 反例：pwd 只有 21 字符。
    const SdpValidationResult short_pwd_result = ValidateSdpSemantics(
        ReplaceFirst(base, "a=ice-pwd:0123456789abcdef012345", "a=ice-pwd:0123456789abcdef01234"));
    MEDIA_CHECK(!short_pwd_result.ok);
    MEDIA_CHECK(HasSemanticError(short_pwd_result, "pwd"));
    // ③ 反例：整段缺少 ufrag。
    const SdpValidationResult missing_ufrag_result =
        ValidateSdpSemantics(ReplaceFirst(base, "a=ice-ufrag:abcd\n", ""));
    MEDIA_CHECK(!missing_ufrag_result.ok);
    MEDIA_CHECK(HasSemanticError(missing_ufrag_result, "ufrag"));

    // ④ 正例：FID 组成员 111/222 都在同段声明（基线）。
    MEDIA_CHECK(ValidateSdpSemantics(base).ok);
    // ④ 反例：FID 指向未声明的 SSRC 999。
    const SdpValidationResult bad_fid_result = ValidateSdpSemantics(
        ReplaceFirst(base, "a=ssrc-group:FID 111 222", "a=ssrc-group:FID 111 999"));
    MEDIA_CHECK(!bad_fid_result.ok);
    MEDIA_CHECK(HasSemanticError(bad_fid_result, "FID"));

    // ⑤ 正例：BUNDLE 的 mid 0 存在（基线）。
    MEDIA_CHECK(ValidateSdpSemantics(base).ok);
    // ⑤ 反例：BUNDLE 引用了不存在的 mid 9。
    const SdpValidationResult unknown_bundle_result = ValidateSdpSemantics(
        ReplaceFirst(base, "a=group:BUNDLE 0\n", "a=group:BUNDLE 0 9\n"));
    MEDIA_CHECK(!unknown_bundle_result.ok);
    MEDIA_CHECK(HasSemanticError(unknown_bundle_result, "BUNDLE"));
    // ⑤ 反例：段没有 a=mid，BUNDLE 的 mid 无处可落。
    const SdpValidationResult missing_mid_result =
        ValidateSdpSemantics(ReplaceFirst(base, "a=mid:0\n", ""));
    MEDIA_CHECK(!missing_mid_result.ok);
    MEDIA_CHECK(HasSemanticError(missing_mid_result, "BUNDLE"));

    // 真实浏览器（Chrome）风格 offer：两段 BUNDLE + extmap/rtcp-mux/ssrc/FID + 候选。
    const std::string browser = BrowserStyleSdp();
    const SdpValidationResult browser_result = ValidateSdpSemantics(browser);
    MEDIA_CHECK(browser_result.ok);
    MEDIA_CHECK(browser_result.errors.empty());
    std::string parse_error;
    MEDIA_CHECK(SessionDescription::ParseSdp(browser, &parse_error).has_value());

    // G4 闸门必须真正接在 ParseSdp 上：下面两份文本都能通过结构解析，
    // 但语义非法，必须在 ParseSdp 这一层整体拒绝（修复前 rtpmap 非法会被
    // 静默接受，坏描述一直流到媒体面）。
    std::string gate_error;
    const std::string bad_rtpmap_sdp = ReplaceFirst(
        ReplaceFirst(base, "a=fmtp:96 packetization-mode=1\n", ""),
        "a=rtpmap:96 H264/90000\n", "a=rtpmap:97 H264/90000\n");
    MEDIA_CHECK(!SessionDescription::ParseSdp(bad_rtpmap_sdp, &gate_error).has_value());
    MEDIA_CHECK(gate_error.find("rtpmap") != std::string::npos);

    // 重复 mid：语义层（BUNDLE 引用 mid 0）会通过，由结构层的
    // `SessionDescription::Validate` 拒绝——两道路径都必须让 ParseSdp 失败。
    std::string duplicate_mid_sdp = base;
    duplicate_mid_sdp +=
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\n"
        "c=IN IP4 0.0.0.0\n"
        "a=mid:0\n"
        "a=rtpmap:111 opus/48000/2\n"
        "a=sendrecv\n"
        "a=ice-ufrag:abcd\n"
        "a=ice-pwd:0123456789abcdef012345\n";
    MEDIA_CHECK(ValidateSdpSemantics(duplicate_mid_sdp).ok);
    gate_error.clear();
    MEDIA_CHECK(!SessionDescription::ParseSdp(duplicate_mid_sdp, &gate_error).has_value());
    MEDIA_CHECK(!gate_error.empty());

    // 基础结构：空文本 / 错误版本 / 无媒体段。
    const SdpValidationResult empty_result = ValidateSdpSemantics("");
    MEDIA_CHECK(!empty_result.ok);
    MEDIA_CHECK(HasSemanticError(empty_result, "SDP"));
    const SdpValidationResult bad_version_result =
        ValidateSdpSemantics(ReplaceFirst(base, "v=0\n", "v=1\n"));
    MEDIA_CHECK(!bad_version_result.ok);
    MEDIA_CHECK(HasSemanticError(bad_version_result, "v=0"));
    const SdpValidationResult no_media_result =
        ValidateSdpSemantics("v=0\no=- 1 1 IN IP4 127.0.0.1\ns=-\nt=0 0\n");
    MEDIA_CHECK(!no_media_result.ok);
    MEDIA_CHECK(HasSemanticError(no_media_result, "m="));
}

// ---------------------------------------------------------------------------
// 5. 与 P2P（ICE）集成：候选互转 + LoopbackSignaling 承载信令
// ---------------------------------------------------------------------------
void TestP2PInterop() {
#if defined(GO2CPP_MEDIA_HAVE_P2P)
    for (const IceCandidateType type : {IceCandidateType::kHost, IceCandidateType::kSrflx,
                                        IceCandidateType::kRelay, IceCandidateType::kPrflx}) {
        const IceCandidate candidate =
            MakeCandidate(type, "fnd", "192.0.2.10", 5100, "192.0.2.1", 5000);
        const go2cpp::p2p::Candidate converted = go2cpp::media::ToP2PCandidate(candidate);
        MEDIA_CHECK_EQ(converted.endpoint.AddressString(), candidate.address);
        MEDIA_CHECK_EQ(converted.endpoint.port(), candidate.port);
        MEDIA_CHECK_EQ(converted.foundation, candidate.foundation);
        MEDIA_CHECK_EQ(converted.priority, candidate.priority);
        MEDIA_CHECK_EQ(std::string(go2cpp::p2p::CandidateTypeName(converted.type)),
                       std::string(go2cpp::media::IceCandidateTypeName(type)));
        MEDIA_CHECK_EQ(go2cpp::p2p::ComputeCandidatePriority(converted.type),
                       ComputeIceCandidatePriority(type));
        if (!candidate.related_address.empty()) {
            MEDIA_CHECK(converted.base.valid());
            MEDIA_CHECK_EQ(converted.base.AddressString(), candidate.related_address);
            MEDIA_CHECK_EQ(converted.base.port(), candidate.related_port);
        }
        auto roundtrip = go2cpp::media::FromP2PCandidate(converted);
        MEDIA_CHECK(roundtrip.has_value());
        MEDIA_CHECK(*roundtrip == candidate);
    }

    // 用 P2P 的 LoopbackSignaling 承载 offer/answer + 候选（真实信令通道替换）。
    auto sides = go2cpp::p2p::LoopbackSignaling::CreatePair();
    FakeClock clock;
    Pair pair = MakePair(clock);
    std::string error;
    auto offer = pair.offerer->CreateOffer(&error);
    MEDIA_CHECK(offer.has_value());
    SignalingMessage offer_message;
    offer_message.type = SignalingMessageType::kOffer;
    offer_message.sdp = offer->ToSdp();
    MEDIA_CHECK(sides.first->Send(offer_message.ToText()));
    std::string payload;
    MEDIA_CHECK_GE(sides.second->Recv(&payload, std::chrono::milliseconds(1000)), 1);
    auto received = SignalingMessage::Parse(payload, &error);
    MEDIA_CHECK(received.has_value());
    auto parsed_offer = SessionDescription::ParseSdp(received->sdp, &error);
    MEDIA_CHECK(parsed_offer.has_value());
    MEDIA_CHECK_EQ(pair.answerer->SetRemoteOffer(*parsed_offer, &error), SignalingStatus::kOk);
    auto answer = pair.answerer->CreateAnswer(&error);
    MEDIA_CHECK(answer.has_value());
    SignalingMessage answer_message;
    answer_message.type = SignalingMessageType::kAnswer;
    answer_message.sdp = answer->ToSdp();
    MEDIA_CHECK(sides.second->Send(answer_message.ToText()));
    MEDIA_CHECK_GE(sides.first->Recv(&payload, std::chrono::milliseconds(1000)), 1);
    auto received_answer = SignalingMessage::Parse(payload, &error);
    MEDIA_CHECK(received_answer.has_value());
    auto parsed_answer = SessionDescription::ParseSdp(received_answer->sdp, &error);
    MEDIA_CHECK(parsed_answer.has_value());
    MEDIA_CHECK_EQ(pair.offerer->SetRemoteAnswer(*parsed_answer, &error), SignalingStatus::kOk);

    // 候选消息单独 trickle。
    const IceCandidate extra =
        MakeCandidate(IceCandidateType::kSrflx, "late", "203.0.113.30", 6100, "10.0.0.5", 6000);
    SignalingMessage candidate_message;
    candidate_message.type = SignalingMessageType::kCandidate;
    candidate_message.candidate = extra;
    MEDIA_CHECK(sides.first->Send(candidate_message.ToText()));
    MEDIA_CHECK_GE(sides.second->Recv(&payload, std::chrono::milliseconds(1000)), 1);
    auto candidate_decoded = SignalingMessage::Parse(payload, &error);
    MEDIA_CHECK(candidate_decoded.has_value());
    MEDIA_CHECK_EQ(pair.answerer->AddRemoteCandidate(candidate_decoded->candidate, &error),
                   SignalingStatus::kOk);
    MEDIA_CHECK(ConnectPair(&pair, &error));
    std::printf("[INFO] P2P interop: 4 种候选互转 + LoopbackSignaling offer/answer OK\n");
#else
    std::printf("[SKIP] P2P interop: 构建时未链接 go2cpp_p2p\n");
    media_test::g_skips++;
#endif
}

// ---------------------------------------------------------------------------
// 场景 1：1v1 视频通话（3 候选，完整协商到 connected）
// ---------------------------------------------------------------------------
void SceneOneToOneCall() {
    FakeClock clock;
    Pair pair = MakePair(clock);
    std::string error;
    MEDIA_CHECK(ExchangeOfferAnswer(&pair, &error));
    MEDIA_CHECK(ConnectPair(&pair, &error));
    MEDIA_CHECK(pair.offerer->connected());
    MEDIA_CHECK(pair.answerer->connected());
    MEDIA_CHECK_EQ(pair.offerer->remote_description()->media.size(), std::size_t{2});
    MEDIA_CHECK_EQ(pair.offerer->selected_remote_candidate()->type, IceCandidateType::kHost);
    std::printf("[SCENE] 1v1 call: connected via host pair\n");
}

// ---------------------------------------------------------------------------
// 场景 2：3 方经 SFU（每方一条 offer/answer 会话）
// ---------------------------------------------------------------------------
void SceneThreePartyViaSfu() {
    FakeClock clock;
    std::vector<std::string> sfu_ufrags;
    for (int peer = 1; peer <= 3; ++peer) {
        auto client = std::make_unique<SignalingSession>(
            MakeOffererConfig(clock, StandardCandidates("p" + std::to_string(peer), 7000)));
        SignalingConfig sfu_config =
            MakeAnswererConfig(clock, StandardCandidates("s" + std::to_string(peer), 8000));
        // 清空凭据，让每个 SFU 会话自动生成不同的 ufrag/pwd（验证多会话隔离）。
        sfu_config.ice_ufrag.clear();
        sfu_config.ice_pwd.clear();
        auto sfu = std::make_unique<SignalingSession>(std::move(sfu_config));
        std::string error;
        auto offer = client->CreateOffer(&error);
        MEDIA_CHECK(offer.has_value());
        auto parsed_offer = SessionDescription::ParseSdp(offer->ToSdp(), &error);
        MEDIA_CHECK(parsed_offer.has_value());
        MEDIA_CHECK_EQ(sfu->SetRemoteOffer(*parsed_offer, &error), SignalingStatus::kOk);
        auto answer = sfu->CreateAnswer(&error);
        MEDIA_CHECK(answer.has_value());
        auto parsed_answer = SessionDescription::ParseSdp(answer->ToSdp(), &error);
        MEDIA_CHECK(parsed_answer.has_value());
        MEDIA_CHECK_EQ(client->SetRemoteAnswer(*parsed_answer, &error), SignalingStatus::kOk);
        const auto client_host = FindCandidate(client->local_candidates(), IceCandidateType::kHost);
        const auto sfu_host = FindCandidate(sfu->remote_candidates(), IceCandidateType::kHost);
        const auto sfu_local = FindCandidate(sfu->local_candidates(), IceCandidateType::kHost);
        const auto client_remote =
            FindCandidate(client->remote_candidates(), IceCandidateType::kHost);
        MEDIA_CHECK(client_host.has_value());
        MEDIA_CHECK(sfu_host.has_value());
        MEDIA_CHECK(sfu_local.has_value());
        MEDIA_CHECK(client_remote.has_value());
        MEDIA_CHECK_EQ(client->OnIceConnected(*client_host, *client_remote, &error),
                       SignalingStatus::kOk);
        MEDIA_CHECK_EQ(sfu->OnIceConnected(*sfu_local, *sfu_host, &error), SignalingStatus::kOk);
        MEDIA_CHECK(sfu->connected());
        sfu_ufrags.push_back(sfu->config().ice_ufrag);
    }
    MEDIA_CHECK_EQ(sfu_ufrags.size(), std::size_t{3});
    bool distinct = true;
    for (std::size_t i = 0; i < sfu_ufrags.size(); ++i) {
        for (std::size_t j = i + 1; j < sfu_ufrags.size(); ++j) {
            distinct = distinct && sfu_ufrags[i] != sfu_ufrags[j];
        }
    }
    MEDIA_CHECK(distinct);
    std::printf("[SCENE] 3-party via SFU: 3 sessions connected, distinct ufrags=%zu\n",
                sfu_ufrags.size());
}

// ---------------------------------------------------------------------------
// 场景 3：trickle —— 描述先行、候选后到
// ---------------------------------------------------------------------------
void SceneTrickleLateCandidates() {
    FakeClock clock;
    Pair pair = MakePair(clock, /*with_candidates=*/false);
    std::string error;
    MEDIA_CHECK(ExchangeOfferAnswer(&pair, &error));
    MEDIA_CHECK_EQ(pair.offerer->state(), SignalingState::kAnswering);
    MEDIA_CHECK(!pair.offerer->BestRemoteCandidate().has_value());

    const IceCandidate offerer_host =
        MakeCandidate(IceCandidateType::kHost, "oh", "10.0.0.1", 8000);
    const IceCandidate answerer_host =
        MakeCandidate(IceCandidateType::kHost, "ah", "10.0.0.2", 8001);
    MEDIA_CHECK_EQ(pair.offerer->AddLocalCandidate(offerer_host, &error), SignalingStatus::kOk);
    MEDIA_CHECK_EQ(pair.answerer->AddLocalCandidate(answerer_host, &error), SignalingStatus::kOk);

    SignalingMessage candidate_message;
    candidate_message.type = SignalingMessageType::kCandidate;
    candidate_message.candidate = answerer_host;
    auto decoded = SignalingMessage::Parse(candidate_message.ToText(), &error);
    MEDIA_CHECK(decoded.has_value());
    MEDIA_CHECK_EQ(pair.offerer->AddRemoteCandidate(decoded->candidate, &error),
                   SignalingStatus::kOk);
    MEDIA_CHECK_EQ(pair.answerer->AddRemoteCandidate(offerer_host, &error), SignalingStatus::kOk);
    auto best = pair.offerer->BestRemoteCandidate();
    MEDIA_CHECK(best.has_value());
    MEDIA_CHECK(*best == answerer_host);
    MEDIA_CHECK(ConnectPair(&pair, &error));
    std::printf("[SCENE] trickle: 0 候选完成描述协商，补候选后 connected\n");
}

// ---------------------------------------------------------------------------
// 场景 4：只有 relay 候选（NAT 严格时的中继降级）
// ---------------------------------------------------------------------------
void SceneRelayFallback() {
    FakeClock clock;
    const IceCandidate relay_offerer =
        MakeCandidate(IceCandidateType::kRelay, "ro", "198.51.100.30", 9100, "198.51.100.30", 3478);
    const IceCandidate relay_answerer =
        MakeCandidate(IceCandidateType::kRelay, "ra", "198.51.100.31", 9101, "198.51.100.31", 3478);
    auto offerer = std::make_unique<SignalingSession>(MakeOffererConfig(clock, {relay_offerer}));
    auto answerer = std::make_unique<SignalingSession>(MakeAnswererConfig(clock, {relay_answerer}));
    Pair pair{std::move(offerer), std::move(answerer)};
    std::string error;
    MEDIA_CHECK(ExchangeOfferAnswer(&pair, &error));
    auto best = pair.offerer->BestRemoteCandidate();
    MEDIA_CHECK(best.has_value());
    MEDIA_CHECK_EQ(best->type, IceCandidateType::kRelay);
    MEDIA_CHECK_EQ(pair.offerer->OnIceConnected(relay_offerer, relay_answerer, &error),
                   SignalingStatus::kOk);
    MEDIA_CHECK_EQ(pair.answerer->OnIceConnected(relay_answerer, relay_offerer, &error),
                   SignalingStatus::kOk);
    MEDIA_CHECK_EQ(pair.offerer->selected_remote_candidate()->type, IceCandidateType::kRelay);
    std::printf("[SCENE] relay fallback: selected relay pair\n");
}

// ---------------------------------------------------------------------------
// 场景 5：协商超时后重建会话（失败状态隔离）
// ---------------------------------------------------------------------------
void SceneNegotiationTimeout() {
    FakeClock clock;
    std::string error;
    SignalingConfig config = MakeOffererConfig(clock);
    config.negotiation_timeout_ms = 2000;
    auto session = std::make_unique<SignalingSession>(config);
    auto offer = session->CreateOffer(&error);
    MEDIA_CHECK(offer.has_value());
    clock.now += 2001;
    MEDIA_CHECK_EQ(session->Tick(), SignalingStatus::kTimeout);
    MEDIA_CHECK_EQ(session->state(), SignalingState::kFailed);

    FakeClock retry_clock;
    Pair retry = MakePair(retry_clock);
    MEDIA_CHECK(ExchangeOfferAnswer(&retry, &error));
    MEDIA_CHECK(ConnectPair(&retry, &error));
    MEDIA_CHECK(retry.offerer->connected());
    std::printf("[SCENE] timeout: failed session dropped, retry connected\n");
}

// ---------------------------------------------------------------------------
// 场景 6：answer 校验（mid / DTLS 角色 / 媒体数量不匹配都要拒绝）
// ---------------------------------------------------------------------------
void SceneAnswerValidation() {
    FakeClock clock;
    std::string error;
    auto offerer = std::make_unique<SignalingSession>(MakeOffererConfig(clock));
    auto answerer = std::make_unique<SignalingSession>(MakeAnswererConfig(clock));
    auto offer = offerer->CreateOffer(&error);
    MEDIA_CHECK(offer.has_value());
    MEDIA_CHECK_EQ(answerer->SetRemoteOffer(*offer, &error), SignalingStatus::kOk);
    auto answer = answerer->CreateAnswer(&error);
    MEDIA_CHECK(answer.has_value());

    SessionDescription tampered = *answer;
    tampered.media[0].mid = "9";
    tampered.bundle_mids = {"9", "1"};
    MEDIA_CHECK_EQ(offerer->SetRemoteAnswer(tampered, &error), SignalingStatus::kMediaMismatch);
    MEDIA_CHECK_EQ(offerer->state(), SignalingState::kOffering);

    tampered = *answer;
    tampered.media[0].setup = DtlsSetup::kActpass;
    MEDIA_CHECK_EQ(offerer->SetRemoteAnswer(tampered, &error), SignalingStatus::kMediaMismatch);

    tampered = *answer;
    tampered.media.pop_back();
    tampered.bundle_mids.pop_back();
    MEDIA_CHECK_EQ(offerer->SetRemoteAnswer(tampered, &error), SignalingStatus::kMediaMismatch);

    MEDIA_CHECK_EQ(offerer->SetRemoteAnswer(*answer, &error), SignalingStatus::kOk);
    std::printf("[SCENE] answer validation: mid/setup/media-count 三类错误均拒绝\n");
}

// ---------------------------------------------------------------------------
// 随机测试：SDP 变异 fuzz、随机候选编解码、随机字节串喂解析器
// ---------------------------------------------------------------------------
#if !defined(_WIN32)
/// @brief openssl CLI 是否可用（证书对拍用；不可用则 SKIP，不算失败）。
bool OpensslCliAvailable() {
    FILE* pipe = ::popen("openssl version 2>/dev/null", "r");
    if (pipe == nullptr) {
        return false;
    }
    char buffer[128] = {};
    const bool available = std::fgets(buffer, sizeof(buffer), pipe) != nullptr;
    ::pclose(pipe);
    return available;
}
#endif

/// @brief G2：真证书 + RFC 8122 SHA-256 指纹（格式/稳定/篡改/openssl 对拍）。
/// @details 断言分四组：① 指纹格式（32 组、大写、冒号）与 DER 摘要一致；
///          ② 同进程 100 个会话的 SDP 指纹恒等；③ 篡改一个字节必然校验失败；
///          ④ 与 `openssl x509 -fingerprint -sha256` 输出逐字符相等。
void TestDtlsCertificateFingerprint() {
    using go2cpp::media::ComputeCertificateFingerprint;
    using go2cpp::media::DtlsIdentity;
    using go2cpp::media::DtlsIdentityStatus;
    using go2cpp::media::GetLocalDtlsIdentity;
    using go2cpp::media::LocalFingerprint;
    using go2cpp::media::VerifyFingerprint;

    DtlsIdentity identity;
    const DtlsIdentityStatus status = GetLocalDtlsIdentity(&identity);
    if (status == DtlsIdentityStatus::kPlatformUnsupported) {
        // 「显式降级」本身是验收项：没有 libcrypto 时不能凭空造指纹，
        // CreateOffer 必须失败并说明原因，不能悄悄生成空 a=fingerprint。
        MEDIA_CHECK(LocalFingerprint().empty());
        FakeClock clock;
        SignalingConfig config;
        config.role = SignalingRole::kOfferer;
        config.clock = [&clock]() { return clock.now; };
        SignalingSession session(std::move(config));
        std::string error;
        MEDIA_CHECK(!session.CreateOffer(&error).has_value());
        MEDIA_CHECK(error.find("DTLS") != std::string::npos);
        media_test::Skip("libcrypto 不可用：跳过真实证书/指纹断言");
        return;
    }
    MEDIA_CHECK_EQ(status, DtlsIdentityStatus::kOk);
    if (status != DtlsIdentityStatus::kOk) {
        // 失败已由上一行计入；这里提前返回，避免用空 DER 继续断言导致越界。
        media_test::Skip("DTLS 身份生成失败：跳过后续证书断言");
        return;
    }

    const std::vector<std::uint8_t>& der = identity.certificate_der;
    const std::string& fingerprint = identity.fingerprint;
    MEDIA_CHECK_GE(der.size(), std::size_t{300});
    MEDIA_CHECK_EQ(static_cast<int>(der.front()), 0x30);  // DER SEQUENCE

    // 1) RFC 8122 格式：`sha-256 ` + 32 组两位大写十六进制 + 冒号分隔。
    //    总长必须恰好 103 字符（8 + 64 + 31），与 G6 的校验口径一致。
    MEDIA_CHECK_EQ(fingerprint.size(), std::size_t{103});
    MEDIA_CHECK_EQ(fingerprint.rfind("sha-256 ", 0), std::size_t{0});
    const std::string hex = fingerprint.substr(8);
    MEDIA_CHECK_EQ(hex.size(), std::size_t{95});
    bool format_ok = true;
    for (std::size_t group = 0; group < 32; ++group) {
        const std::size_t offset = group * 3;
        const char high = hex[offset];
        const char low = hex[offset + 1];
        const bool high_ok = (high >= '0' && high <= '9') || (high >= 'A' && high <= 'F');
        const bool low_ok = (low >= '0' && low <= '9') || (low >= 'A' && low <= 'F');
        const bool colon_ok = group + 1 == 32 || hex[offset + 2] == ':';
        format_ok = format_ok && high_ok && low_ok && colon_ok;
    }
    MEDIA_CHECK(format_ok);

    // 2) 指纹就是证书 DER 的 SHA-256（同一份 DER 两次计算结果一致）。
    MEDIA_CHECK_EQ(ComputeCertificateFingerprint(der.data(), der.size()), fingerprint);
    MEDIA_CHECK_EQ(ComputeCertificateFingerprint(der.data(), der.size()),
                   ComputeCertificateFingerprint(der.data(), der.size()));

    // 2.5) P2-03：basicConstraints/keyUsage 是自签身份的结构的一部分，必须
    //      真的写进证书；扩展添加失败时 GenerateIdentity 必须走失败路径，
    //      不能静默签一张缺扩展的证书。这里直接在 DER 里找两条扩展的 OID
    //      （2.5.29.19 / 2.5.29.15），不依赖 openssl CLI。
    {
        const auto contains_oid = [](const std::vector<std::uint8_t>& bytes,
                                     const std::uint8_t (&oid)[5]) {
            return std::search(bytes.begin(), bytes.end(), oid, oid + 5) != bytes.end();
        };
        static const std::uint8_t kBasicConstraintsOid[5] = {0x06, 0x03, 0x55, 0x1D, 0x13};
        static const std::uint8_t kKeyUsageOid[5] = {0x06, 0x03, 0x55, 0x1D, 0x0F};
        MEDIA_CHECK(contains_oid(der, kBasicConstraintsOid));
        MEDIA_CHECK(contains_oid(der, kKeyUsageOid));
    }

    // 3) 进程内稳定：再次取身份仍是同一张证书；100 个会话的 SDP 指纹全等。
    DtlsIdentity again;
    MEDIA_CHECK_EQ(GetLocalDtlsIdentity(&again), DtlsIdentityStatus::kOk);
    MEDIA_CHECK(again.certificate_der == der);
    MEDIA_CHECK_EQ(again.fingerprint, fingerprint);
    MEDIA_CHECK_EQ(LocalFingerprint(), fingerprint);

    const std::string expected_line = "a=fingerprint:" + fingerprint + "\n";
    int stable_sessions = 0;
    for (int iteration = 0; iteration < 100; ++iteration) {
        FakeClock clock;
        SignalingConfig config;
        config.role = SignalingRole::kOfferer;
        config.clock = [&clock]() { return clock.now; };
        SignalingSession session(std::move(config));
        std::string error;
        const auto offer = session.CreateOffer(&error);
        MEDIA_CHECK(offer.has_value());
        if (!offer.has_value()) {
            continue;
        }
        const std::string sdp = offer->ToSdp();
        if (sdp.find(expected_line) != std::string::npos) {
            ++stable_sessions;
        }
        auto parsed = SessionDescription::ParseSdp(sdp, &error);
        MEDIA_CHECK(parsed.has_value());
        if (parsed.has_value()) {
            MEDIA_CHECK_EQ(parsed->media.front().fingerprint, fingerprint);
        }
    }
    MEDIA_CHECK_EQ(stable_sessions, 100);

    // 4) 篡改一个字节：同一指纹必须校验失败；100 个随机位置/位全部拒绝。
    std::vector<std::uint8_t> tampered = der;
    tampered[der.size() / 2] ^= 0x01;
    MEDIA_CHECK(VerifyFingerprint(der.data(), der.size(), fingerprint));
    MEDIA_CHECK(!VerifyFingerprint(tampered.data(), tampered.size(), fingerprint));
    MEDIA_CHECK(ComputeCertificateFingerprint(tampered.data(), tampered.size()) != fingerprint);
    int tampered_rejected = 0;
    for (int iteration = 0; iteration < 100; ++iteration) {
        std::vector<std::uint8_t> mutated = der;
        const std::size_t position = static_cast<std::size_t>(iteration) * 7 % mutated.size();
        mutated[position] ^= static_cast<std::uint8_t>(1u << (iteration % 8));
        if (!VerifyFingerprint(mutated.data(), mutated.size(), fingerprint)) {
            ++tampered_rejected;
        }
    }
    MEDIA_CHECK_EQ(tampered_rejected, 100);

    // 5) 大小写容忍（RFC 8122 规定大写输出，但校验不应因大小写拒绝）+ 非法格式拒绝。
    std::string lowercase = fingerprint;
    for (char& ch : lowercase) {
        if (ch >= 'A' && ch <= 'F') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    MEDIA_CHECK(VerifyFingerprint(der.data(), der.size(), lowercase));
    MEDIA_CHECK(VerifyFingerprint(der.data(), der.size(), "SHA-256 " + fingerprint.substr(8)));
    MEDIA_CHECK(!VerifyFingerprint(der.data(), der.size(), "sha-1 " + fingerprint.substr(8)));
    MEDIA_CHECK(
        !VerifyFingerprint(der.data(), der.size(), fingerprint.substr(0, fingerprint.size() - 1)));
    MEDIA_CHECK(!VerifyFingerprint(nullptr, 0, fingerprint));
    std::string wrong_last = fingerprint;
    wrong_last.back() = wrong_last.back() == '0' ? '1' : '0';
    MEDIA_CHECK(!VerifyFingerprint(der.data(), der.size(), wrong_last));
    MEDIA_CHECK(!VerifyFingerprint(der.data(), der.size(), std::string()));

    // 5.5) P2-03：config.fingerprint 非空但格式非法时必须拒绝生成 SDP，
    // 不能只看「非空」就把非法值原样写进 a=fingerprint（对端才暴露）。
    {
        FakeClock clock;
        SignalingConfig config = MakeOffererConfig(clock);
        config.fingerprint = "sha-256 00:11:22";
        SignalingSession session(std::move(config));
        std::string offer_error;
        MEDIA_CHECK(!session.CreateOffer(&offer_error).has_value());
        MEDIA_CHECK(offer_error.find("指纹") != std::string::npos);
    }
    {
        FakeClock clock;
        SignalingConfig config = MakeOffererConfig(clock);
        config.fingerprint = kFingerprint;  // 合法格式必须放行，不能误杀
        SignalingSession session(std::move(config));
        std::string offer_error;
        MEDIA_CHECK(session.CreateOffer(&offer_error).has_value());
    }

    // 6) 与 openssl CLI 对拍：证书确实是 EC P-256 自签根，指纹逐字符相等。
#if !defined(_WIN32)
    if (!OpensslCliAvailable()) {
        media_test::Skip("openssl CLI 不可用：跳过证书对拍");
    } else {
        go2cpp_test::TempDir cert_dir("media_cert");
        std::string path_text = cert_dir.file("cert_XXXXXX");
        char* path = path_text.empty() ? nullptr : path_text.data();
        const int fd = path != nullptr ? ::mkstemp(path) : -1;
        MEDIA_CHECK(fd >= 0);
        if (fd >= 0) {
            std::size_t written = 0;
            while (written < der.size()) {
                const ssize_t chunk = ::write(fd, der.data() + written, der.size() - written);
                if (chunk <= 0) {
                    break;
                }
                written += static_cast<std::size_t>(chunk);
            }
            ::close(fd);
            MEDIA_CHECK_EQ(written, der.size());

            const std::string command = std::string("openssl x509 -inform DER -in ") + path +
                                        " -noout -text -fingerprint -sha256 2>/dev/null";
            std::string output;
            FILE* pipe = ::popen(command.c_str(), "r");
            if (pipe != nullptr) {
                char buffer[512];
                while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) {
                    output += buffer;
                }
                MEDIA_CHECK_EQ(::pclose(pipe), 0);
            }
            ::unlink(path);
            MEDIA_CHECK(output.find("prime256v1") != std::string::npos);
            MEDIA_CHECK(output.find("CA:TRUE") != std::string::npos);
            MEDIA_CHECK(output.find("Key Usage") != std::string::npos);
            const std::size_t marker = output.find("Fingerprint=");
            MEDIA_CHECK(marker != std::string::npos);
            if (marker != std::string::npos) {
                std::string openssl_fingerprint = output.substr(marker + 12);
                while (!openssl_fingerprint.empty() &&
                       (openssl_fingerprint.back() == '\n' ||
                        openssl_fingerprint.back() == '\r')) {
                    openssl_fingerprint.pop_back();
                }
                MEDIA_CHECK_EQ(openssl_fingerprint, fingerprint.substr(8));
            }
        }
    }
#endif

    std::printf(
        "[INFO] DTLS identity: EC P-256 DER %zu bytes, 100 sessions stable, 100 tampered "
        "rejected, fingerprint=%s\n",
        der.size(), fingerprint.c_str());
}

/// @brief P2-03：G2 与 G6 的指纹格式必须同为「恰好 103 字符」。
/// @details G2 的 `IsCanonicalFingerprint` 要求 8 + 64 + 31 = 103 字符；
///          G6 的 `IsValidSha256Fingerprint` 旧实现会 Trim 并跳过多空格，
///          导致同一条 `a=fingerprint` 在两侧得到相反结论。这里用同一个
///          规范样例与四种非规范变体同时喂给两个模块，断言结论一致。
void TestFingerprintFormatConsistency() {
    using go2cpp::media::DtlsConfig;
    using go2cpp::media::DtlsRole;
    using go2cpp::media::DtlsStatus;
    using go2cpp::media::SrtpProtectionProfile;
    using go2cpp::media::ValidateDtlsConfig;

    const std::string canonical = kFingerprint;
    MEDIA_CHECK_EQ(canonical.size(), std::size_t{103});

    DtlsConfig dtls;
    dtls.role = DtlsRole::kClient;
    dtls.srtp_profiles = {SrtpProtectionProfile::kAeadAes128Gcm};
    dtls.remote_fingerprint = canonical;
    MEDIA_CHECK_EQ(ValidateDtlsConfig(dtls), DtlsStatus::kOk);

    // 算法名大小写不敏感：两侧都接受。
    dtls.remote_fingerprint = "SHA-256 " + canonical.substr(8);
    MEDIA_CHECK_EQ(ValidateDtlsConfig(dtls), DtlsStatus::kOk);

    const std::string non_canonical[] = {
        "sha-256  " + canonical.substr(8),  // 104 字符：多一个空格
        " " + canonical,                    // 104 字符：前导空格
        canonical + " ",                    // 104 字符：尾随空格
        "sha-256\t" + canonical.substr(8),  // 103 字符但分隔符是 tab
    };
    for (const std::string& value : non_canonical) {
        // G2：配置指纹非规范时 CreateOffer 必须失败（EnsureFingerprint 的格式闸门）。
        FakeClock clock;
        SignalingConfig config = MakeOffererConfig(clock);
        config.fingerprint = value;
        SignalingSession session(std::move(config));
        std::string error;
        MEDIA_CHECK(!session.CreateOffer(&error).has_value());
        MEDIA_CHECK(!error.empty());
        // G6：同一字符串必须得到同一结论。
        dtls.remote_fingerprint = value;
        MEDIA_CHECK_EQ(ValidateDtlsConfig(dtls), DtlsStatus::kInvalidArgument);
    }
}

void TestRandomizedParsing() {
    FakeClock clock;
    auto offerer =
        std::make_unique<SignalingSession>(MakeOffererConfig(clock, StandardCandidates("o", 5000)));
    std::string error;
    auto offer = offerer->CreateOffer(&error);
    MEDIA_CHECK(offer.has_value());
    const std::string base = offer->ToSdp();

    std::mt19937 rng(20261102U);
    auto pick = [&rng](std::size_t count) {
        return std::uniform_int_distribution<std::size_t>(0, count - 1)(rng);
    };

    int accepted = 0;
    int rejected = 0;
    for (int iteration = 0; iteration < 500; ++iteration) {
        std::string mutated = base;
        const int edits = 1 + static_cast<int>(pick(4));
        for (int edit = 0; edit < edits; ++edit) {
            const std::size_t position = mutated.empty() ? 0 : pick(mutated.size());
            const int action = static_cast<int>(pick(3));
            if (action == 0 && !mutated.empty()) {
                mutated[position] = static_cast<char>(pick(256));
            } else if (action == 1) {
                mutated.insert(mutated.begin() + static_cast<long>(position),
                               static_cast<char>(pick(256)));
            } else if (!mutated.empty()) {
                mutated.erase(position, 1);
            }
        }
        std::string mutation_error;
        auto parsed = SessionDescription::ParseSdp(mutated, &mutation_error);
        if (parsed.has_value()) {
            ++accepted;
            // 解析成功的描述必须能再次序列化/解析（幂等）。
            std::string again_error;
            auto again = SessionDescription::ParseSdp(parsed->ToSdp(), &again_error);
            MEDIA_CHECK(again.has_value());
            // 闸门后置不变量：ParseSdp 接受过的描述，重新序列化后必须仍语义合法。
            MEDIA_CHECK(ValidateSdpSemantics(parsed->ToSdp()).ok);
            MEDIA_CHECK(!parsed->session_id.empty());
        } else {
            ++rejected;
            MEDIA_CHECK(!mutation_error.empty());
        }
    }
    MEDIA_CHECK_EQ(accepted + rejected, 500);

    // 随机合法候选：ToString → Parse → 逐字段相等。
    const IceCandidateType types[] = {IceCandidateType::kHost, IceCandidateType::kSrflx,
                                      IceCandidateType::kRelay, IceCandidateType::kPrflx};
    for (int iteration = 0; iteration < 1000; ++iteration) {
        const std::string address = "10." + std::to_string(pick(256)) + "." +
                                    std::to_string(pick(256)) + "." + std::to_string(pick(256));
        const IceCandidate candidate =
            MakeCandidate(types[pick(4)], "f" + std::to_string(iteration), address,
                          static_cast<std::uint16_t>(1 + pick(65535)));
        auto decoded = IceCandidate::Parse(candidate.ToString(), &error);
        MEDIA_CHECK(decoded.has_value());
        MEDIA_CHECK(*decoded == candidate);
        MEDIA_CHECK_EQ(decoded->priority, candidate.priority);
    }

    // 随机字节串：解析器只允许「拒绝」或「解析出合法结构」，不能崩溃。
    for (int iteration = 0; iteration < 300; ++iteration) {
        std::string bytes;
        const std::size_t length = pick(200);
        for (std::size_t index = 0; index < length; ++index) {
            bytes.push_back(static_cast<char>(pick(256)));
        }
        std::string fuzz_error;
        (void)SessionDescription::ParseSdp(bytes, &fuzz_error);
        (void)IceCandidate::Parse(bytes, &fuzz_error);
        (void)SignalingMessage::Parse(bytes, &fuzz_error);
    }
    std::printf("[INFO] randomized parsing: sdp accepted=%d rejected=%d, 1000 candidates\n",
                accepted, rejected);
}

#if defined(_WIN32)
// ---------------------------------------------------------------------------
// 4.2 Winsock 初始化错误码（A-4）：WSAStartup 失败码必须能被上层读到
// ---------------------------------------------------------------------------
void TestWinsockStartupErrorCode() {
    using go2cpp::platform::EnsureWinsockOnce;
    using go2cpp::platform::LastSocketErrorCode;

    // 先真实初始化成功，避免在 Winsock 未就绪时测试注入路径（真实失败无法在
    // 测试环境可靠构造，因此注入 WSAStartup 的返回码来验证转发逻辑）。
    MEDIA_CHECK(EnsureWinsockOnce());

    // WSAStartup 的失败码是「返回值」而非 WSAGetLastError。修复前 CreateSocket
    // 直接返回 kInvalidSocket，transport 读到 0，报 "socket(...) failed: error 0"。
    constexpr int kInjectedStartupError = WSASYSNOTREADY;  // 10091
    MEDIA_CHECK(!go2cpp::platform::detail::ApplyWinsockStartupResult(kInjectedStartupError));
    MEDIA_CHECK_EQ(LastSocketErrorCode(), kInjectedStartupError);
}
#endif

}  // namespace

int main() {
    TestOfferAnswerRoundTrip();
    TestCandidateExchange();
    TestStateMachine();
    TestSdpFormatAndParsing();
    TestSdpSemanticValidation();
    TestDtlsCertificateFingerprint();
    TestFingerprintFormatConsistency();
    TestRandomizedParsing();
    TestP2PInterop();
    SceneOneToOneCall();
    SceneThreePartyViaSfu();
    SceneTrickleLateCandidates();
    SceneRelayFallback();
    SceneNegotiationTimeout();
    SceneAnswerValidation();
#if defined(_WIN32)
    TestWinsockStartupErrorCode();
#endif
    return media_test::Finish("test_signaling");
}
