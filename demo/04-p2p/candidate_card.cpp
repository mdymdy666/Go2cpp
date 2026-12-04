/**
 * @file candidate_card.cpp
 * @brief 卡片 2：ICE host / srflx / relay 三类候选收集与优先级排序。
 *
 * @details 三类候选分别来自三条真实路径：
 *
 *          - **host**：`EnumerateLocalAddresses()` 枚举本机网卡（含 loopback）；
 *          - **srflx**：真实 `StunServer` + `StunClient::Binding()` 得到 NAT 映射；
 *          - **relay**：真实 `RelayServer` + `RelayClient::Allocate()` 得到中继端点。
 *
 *          候选优先级完全交给基座 `FinalizeCandidate()` / RFC 8445 公式，
 *          本卡只负责收集与展示。最后把候选序列化成信令文本、再解析回来，
 *          证明「两端交换候选」用的就是 `SerializeCandidates/ParseCandidates`。
 *
 * @copyright MIT License
 */

#include "cards.hpp"

#include <algorithm>
#include <chrono>
#include <sstream>
#include <string>
#include <vector>

#include "go2cpp/p2p/candidate.hpp"
#include "go2cpp/p2p/stun_client.hpp"
#include "go2cpp/p2p/stun_server.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "go2cpp/p2p/turn.hpp"

namespace demo04 {
namespace {

using go2cpp::p2p::Candidate;
using go2cpp::p2p::CandidateType;
using go2cpp::p2p::CandidateTypeName;
using go2cpp::p2p::CandidateTypePreference;
using go2cpp::p2p::Endpoint;
using go2cpp::p2p::EnumerateLocalAddresses;
using go2cpp::p2p::FinalizeCandidate;
using go2cpp::p2p::ParseCandidates;
using go2cpp::p2p::RelayClient;
using go2cpp::p2p::RelayClientConfig;
using go2cpp::p2p::RelayServer;
using go2cpp::p2p::RelayServerConfig;
using go2cpp::p2p::SerializeCandidates;
using go2cpp::p2p::SortCandidatesByPriority;
using go2cpp::p2p::StunClient;
using go2cpp::p2p::StunServer;
using go2cpp::p2p::StunServerConfig;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;
using namespace std::chrono_literals;

std::string CandidateSource(CandidateType type) {
    switch (type) {
        case CandidateType::kHost:
            return "EnumerateLocalAddresses";
        case CandidateType::kSrflx:
            return "StunClient::Binding";
        case CandidateType::kPrflx:
            return "对端检查观察";
        case CandidateType::kRelay:
            return "RelayClient::Allocate";
    }
    return "未知";
}

std::vector<std::string> SplitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty()) {
            lines.push_back(line);
        }
    }
    return lines;
}

}  // namespace

void RunCandidateCard(CardSink& sink) {
    sink.Metric("RFC", "8445 §5.1.2.1");
    sink.SetColumns({"类型", "优先级", "候选地址", "base", "foundation", "来源"});

    // ---- 先绑定一个真实 UDP socket，让 host 候选带可用端口 ---------------
    UdpTransportConfig udp_config;
    udp_config.bind_endpoint = Endpoint::Loopback(0);
    UdpTransport local(udp_config);
    std::string error;
    if (!local.Start(&error)) {
        sink.Fail("本地 UDP transport 启动失败: " + error);
        return;
    }
    const Endpoint local_endpoint = local.LocalEndpoint();
    sink.Log("本地 UDP socket = " + local_endpoint.ToString());

    std::vector<Candidate> candidates;

    // ---- 1. host 候选 -----------------------------------------------------
    std::vector<Endpoint> host_endpoints = EnumerateLocalAddresses(local_endpoint.port(), true);
    if (host_endpoints.empty()) {
        host_endpoints.push_back(local_endpoint);
        sink.Log("EnumerateLocalAddresses 为空，回退到 bind 端点");
    }
    for (const Endpoint& endpoint : host_endpoints) {
        Candidate candidate;
        candidate.type = CandidateType::kHost;
        candidate.endpoint = endpoint;
        candidate.base = endpoint;
        FinalizeCandidate(&candidate);
        candidates.push_back(candidate);
    }
    sink.Log("host 候选 " + std::to_string(host_endpoints.size()) + " 个：端口 " +
             std::to_string(local_endpoint.port()));

    // ---- 2. srflx 候选（真实 STUN） --------------------------------------
    StunServerConfig stun_config;
    stun_config.primary = Endpoint::Loopback(0);
    stun_config.software = "go2cpp-demo04-candidates/1.0";
    StunServer stun_server(stun_config);
    bool stun_ok = stun_server.Start(&error);
    if (!stun_ok) {
        sink.Log("STUN 服务器启动失败: " + error);
    } else {
        StunClient stun_client(&local, stun_server.primary_endpoint());
        error.clear();
        const auto mapped = stun_client.Binding(1000ms, &error);
        if (!mapped.has_value()) {
            sink.Log("srflx 收集失败: " + error);
        } else {
            Candidate candidate;
            candidate.type = CandidateType::kSrflx;
            candidate.endpoint = *mapped;
            candidate.base = local_endpoint;
            FinalizeCandidate(&candidate);
            candidates.push_back(candidate);
            sink.Log("srflx 候选 = " + mapped->ToString() + "（STUN " +
                     stun_server.primary_endpoint().ToString() + "）");
        }
    }

    // ---- 3. relay 候选（真实 RelayServer/RelayClient） --------------------
    RelayServerConfig relay_config;
    relay_config.bind_endpoint = Endpoint::Loopback(0);
    relay_config.advertised_address = Endpoint::Loopback(0);
    RelayServer relay_server(relay_config);
    bool relay_ok = relay_server.Start(&error);
    if (!relay_ok) {
        sink.Log("RelayServer 启动失败: " + error);
    } else {
        UdpTransportConfig relay_udp;
        relay_udp.bind_endpoint = Endpoint::Loopback(0);
        UdpTransport relay_transport(relay_udp);
        if (!relay_transport.Start(&error)) {
            sink.Log("relay 客户端 transport 启动失败: " + error);
        } else {
            RelayClientConfig client_config;
            client_config.server = relay_server.listen_endpoint();
            client_config.request_timeout = 800ms;
            client_config.allocate_attempts = 3;
            client_config.requested_lifetime_ms = 60000;
            RelayClient relay_client(&relay_transport, client_config);
            error.clear();
            if (!relay_client.Allocate(&error)) {
                sink.Log("RelayClient::Allocate 失败: " + error);
            } else {
                Candidate candidate;
                candidate.type = CandidateType::kRelay;
                candidate.endpoint = relay_client.relayed_endpoint();
                candidate.base = relay_transport.LocalEndpoint();
                FinalizeCandidate(&candidate);
                candidates.push_back(candidate);
                sink.Log("relay 候选 = " + candidate.endpoint.ToString() + "（服务器 " +
                         relay_server.listen_endpoint().ToString() + "，租约 " +
                         std::to_string(relay_client.lifetime_ms()) + " ms）");
                relay_client.Release();
            }
        }
    }

    SortCandidatesByPriority(&candidates);

    // ---- 4. 汇总表 --------------------------------------------------------
    std::size_t host_count = 0;
    std::size_t srflx_count = 0;
    std::size_t relay_count = 0;
    for (const Candidate& candidate : candidates) {
        switch (candidate.type) {
            case CandidateType::kHost:
                ++host_count;
                break;
            case CandidateType::kSrflx:
                ++srflx_count;
                break;
            case CandidateType::kRelay:
                ++relay_count;
                break;
            default:
                break;
        }
        sink.AddRow({CandidateTypeName(candidate.type), std::to_string(candidate.priority),
                     candidate.endpoint.ToString(), candidate.base.ToString(),
                     candidate.foundation, CandidateSource(candidate.type)});
    }
    sink.Metric("候选总数", std::to_string(candidates.size()));
    sink.Metric("host / srflx / relay",
                std::to_string(host_count) + " / " + std::to_string(srflx_count) + " / " +
                    std::to_string(relay_count));

    // 类型偏好（RFC 8445）也展示出来，方便对照排序结果。
    sink.AddRow({"类型偏好 host", std::to_string(CandidateTypePreference(CandidateType::kHost)),
                 "—", "—", "—", "type_pref=126，优先级最高"});
    sink.AddRow({"类型偏好 srflx", std::to_string(CandidateTypePreference(CandidateType::kSrflx)),
                 "—", "—", "—", "type_pref=100，NAT 映射"});
    sink.AddRow({"类型偏好 relay", std::to_string(CandidateTypePreference(CandidateType::kRelay)),
                 "—", "—", "—", "type_pref=0，最后兜底"});

    // ---- 5. 信令文本往返 --------------------------------------------------
    const std::string serialized = SerializeCandidates(candidates);
    std::string parse_error;
    const std::vector<Candidate> parsed = ParseCandidates(serialized, &parse_error);
    const bool roundtrip_ok = parsed.size() == candidates.size() && parse_error.empty();
    sink.Log("候选信令文本 " + std::to_string(serialized.size()) + " 字节，解析回来 " +
             std::to_string(parsed.size()) + " 个候选，" +
             (roundtrip_ok ? "往返一致" : "往返不一致"));
    for (const std::string& line : SplitLines(serialized)) {
        sink.Log("  " + line);
    }
    sink.Metric("信令文本", std::to_string(serialized.size()) + " B");
    sink.Metric("往返解析", roundtrip_ok ? "一致" : "不一致");

    if (stun_server.started()) {
        stun_server.Stop();
    }
    if (relay_server.started()) {
        relay_server.Stop();
    }

    if (host_count == 0 || srflx_count == 0 || relay_count == 0) {
        sink.Fail("候选类型不完整：host=" + std::to_string(host_count) + " srflx=" +
                  std::to_string(srflx_count) + " relay=" + std::to_string(relay_count));
        return;
    }
    sink.Done("收集到 " + std::to_string(candidates.size()) + " 个候选（host " +
              std::to_string(host_count) + " / srflx " + std::to_string(srflx_count) +
              " / relay " + std::to_string(relay_count) + "），优先级排序与信令往返正常");
}

}  // namespace demo04
