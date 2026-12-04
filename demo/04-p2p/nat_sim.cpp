/**
 * @file nat_sim.cpp
 * @brief 用户态 NAT 模拟器与「NAT 分类 / 打洞成功率」实验实现。
 */

#include "nat_sim.hpp"

#include "demo_types.hpp"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <sstream>
#include <utility>

namespace demo04 {
namespace {

using go2cpp::p2p::NatType;
using go2cpp::p2p::StunClient;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;

constexpr std::size_t kMaxDatagram = 65535;

}  // namespace

const char* NatBehaviorName(NatBehavior behavior) noexcept {
    switch (behavior) {
        case NatBehavior::kFullCone:
            return "FullCone";
        case NatBehavior::kRestricted:
            return "Restricted";
        case NatBehavior::kPortRestricted:
            return "PortRestricted";
        case NatBehavior::kSymmetric:
            return "Symmetric";
    }
    return "Unknown";
}

const char* NatBehaviorLabel(NatBehavior behavior) noexcept {
    switch (behavior) {
        case NatBehavior::kFullCone:
            return "全锥形 FullCone";
        case NatBehavior::kRestricted:
            return "受限锥形 Restricted";
        case NatBehavior::kPortRestricted:
            return "端口受限 PortRestricted";
        case NatBehavior::kSymmetric:
            return "对称型 Symmetric";
    }
    return "未知";
}

const char* NatBehaviorFilter(NatBehavior behavior) noexcept {
    switch (behavior) {
        case NatBehavior::kFullCone:
            return "映射复用；任意来源都可回包";
        case NatBehavior::kRestricted:
            return "映射复用；只放行已通信 IP";
        case NatBehavior::kPortRestricted:
            return "映射复用；只放行已通信 IP:port";
        case NatBehavior::kSymmetric:
            return "每个目标独立映射；只放行已通信 IP:port";
    }
    return "";
}

NatType ExpectedNatType(NatBehavior behavior) noexcept {
    switch (behavior) {
        case NatBehavior::kFullCone:
            return NatType::kFullCone;
        case NatBehavior::kRestricted:
            return NatType::kRestrictedCone;
        case NatBehavior::kPortRestricted:
            return NatType::kPortRestrictedCone;
        case NatBehavior::kSymmetric:
            return NatType::kSymmetric;
    }
    return NatType::kUnknown;
}

// ---------------------------------------------------------------------------
// NattedTransport
// ---------------------------------------------------------------------------

NattedTransport::NattedTransport(Endpoint nat_internal_endpoint)
    : m_nat_endpoint(std::move(nat_internal_endpoint)), m_receive_buffer(kMaxDatagram) {}

NattedTransport::~NattedTransport() = default;

bool NattedTransport::Start(std::string* error) {
    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    config.receive_buffer_bytes = 2U << 20U;
    m_socket = std::make_unique<UdpTransport>(config);
    return m_socket->Start(error);
}

void NattedTransport::AppendEndpoint(std::vector<std::uint8_t>* out, const Endpoint& endpoint) {
    const bool ipv4 = endpoint.IsIPv4();
    out->push_back(ipv4 ? 1 : 2);
    const std::uint16_t port = endpoint.port();
    out->push_back(static_cast<std::uint8_t>(port >> 8U));
    out->push_back(static_cast<std::uint8_t>(port & 0xFFU));
    const auto bytes = endpoint.AddressBytes();
    out->insert(out->end(), bytes.begin(), bytes.begin() + (ipv4 ? 4 : 16));
}

bool NattedTransport::ReadEndpoint(const std::uint8_t* data, std::size_t length,
                                   std::size_t* offset, Endpoint* endpoint) {
    if (data == nullptr || offset == nullptr || endpoint == nullptr || *offset + 3 > length) {
        return false;
    }
    const std::uint8_t family = data[*offset];
    const std::uint16_t port =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[*offset + 1]) << 8U) |
                                   static_cast<std::uint16_t>(data[*offset + 2]));
    const std::size_t address_length = family == 1 ? 4 : (family == 2 ? 16 : 0);
    if (address_length == 0 || *offset + 3 + address_length > length) {
        return false;
    }
    *endpoint = Endpoint::FromAddressBytes(data + *offset + 3, address_length, port);
    *offset += 3 + address_length;
    return endpoint->valid();
}

bool NattedTransport::SendTo(const Endpoint& destination, const void* data, std::size_t length) {
    if (!m_socket || !destination.valid()) {
        return false;
    }
    std::vector<std::uint8_t> packet;
    packet.reserve(3 + 16 + length);
    AppendEndpoint(&packet, destination);
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    if (length > 0 && bytes != nullptr) {
        packet.insert(packet.end(), bytes, bytes + length);
    }
    return m_socket->SendTo(m_nat_endpoint, packet.data(), packet.size());
}

int NattedTransport::RecvFrom(Endpoint* source, void* buffer, std::size_t capacity,
                              std::chrono::milliseconds timeout) {
    if (!m_socket) {
        return -1;
    }
    Endpoint nat_source;
    const int received =
        m_socket->RecvFrom(&nat_source, m_receive_buffer.data(), m_receive_buffer.size(), timeout);
    if (received <= 0) {
        return received;
    }
    std::size_t offset = 0;
    Endpoint original_source;
    if (!ReadEndpoint(m_receive_buffer.data(), static_cast<std::size_t>(received), &offset,
                      &original_source)) {
        return 0;
    }
    const std::size_t payload_length = static_cast<std::size_t>(received) - offset;
    const std::size_t copied = std::min(payload_length, capacity);
    if (copied > 0 && buffer != nullptr) {
        std::memcpy(buffer, m_receive_buffer.data() + offset, copied);
    }
    if (source != nullptr) {
        *source = original_source;
    }
    return static_cast<int>(copied);
}

Endpoint NattedTransport::LocalEndpoint() const {
    return m_socket ? m_socket->LocalEndpoint() : Endpoint();
}

bool NattedTransport::SetReceiveBufferSize(std::size_t bytes) {
    return m_socket && m_socket->SetReceiveBufferSize(bytes);
}

// ---------------------------------------------------------------------------
// NatSimulator
// ---------------------------------------------------------------------------

NatSimulator::NatSimulator(NatBehavior behavior) : m_behavior(behavior) {}

NatSimulator::~NatSimulator() {
    Stop();
}

std::unique_ptr<UdpTransport> NatSimulator::CreateExternal(std::string* error) {
    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    config.receive_buffer_bytes = 2U << 20U;
    auto transport = std::make_unique<UdpTransport>(config);
    if (!transport->Start(error)) {
        return nullptr;
    }
    return transport;
}

bool NatSimulator::Start(std::string* error) {
    if (m_internal) {
        return true;
    }
    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    config.receive_buffer_bytes = 2U << 20U;
    m_internal = std::make_unique<UdpTransport>(config);
    if (!m_internal->Start(error)) {
        m_internal.reset();
        return false;
    }
    m_internal_endpoint = m_internal->LocalEndpoint();
    m_stop.store(false);
    m_thread = std::thread([this]() { Run(); });
    return true;
}

void NatSimulator::Stop() {
    if (!m_internal) {
        return;
    }
    m_stop.store(true);
    if (m_thread.joinable()) {
        m_thread.join();
    }
    m_mappings.clear();
    m_fd_client.clear();
    m_internal.reset();
    m_internal_endpoint = Endpoint();
}

std::shared_ptr<NattedTransport> NatSimulator::CreateClientTransport(std::string* error) {
    if (!m_internal) {
        if (error != nullptr) {
            *error = "NAT 模拟器尚未 Start";
        }
        return nullptr;
    }
    auto transport = std::make_shared<NattedTransport>(m_internal_endpoint);
    if (!transport->Start(error)) {
        return nullptr;
    }
    return transport;
}

NatSimulator::Mapping* NatSimulator::GetOrCreateMapping(const Endpoint& client,
                                                        std::string* error) {
    const auto found = m_mappings.find(client);
    if (found != m_mappings.end()) {
        return found->second.get();
    }
    auto mapping = std::make_unique<Mapping>();
    mapping->client = client;
    mapping->default_external = CreateExternal(error);
    if (!mapping->default_external) {
        return nullptr;
    }
    m_fd_client.emplace(mapping->default_external->fd(), client);
    Mapping* raw = mapping.get();
    m_mappings.emplace(client, std::move(mapping));
    return raw;
}

UdpTransport* NatSimulator::ExternalFor(Mapping* mapping, const Endpoint& target) {
    if (m_behavior != NatBehavior::kSymmetric) {
        return mapping->default_external.get();
    }
    const std::string key = target.ToString();
    const auto found = mapping->per_target.find(key);
    if (found != mapping->per_target.end()) {
        return found->second.get();
    }
    std::string error;
    auto created = CreateExternal(&error);
    if (!created) {
        return nullptr;
    }
    UdpTransport* raw = created.get();
    m_fd_client.emplace(raw->fd(), mapping->client);
    mapping->per_target.emplace(key, std::move(created));
    return raw;
}

bool NatSimulator::SourceAllowed(const Mapping& mapping, const Endpoint& source) const {
    switch (m_behavior) {
        case NatBehavior::kFullCone:
            return true;
        case NatBehavior::kRestricted:
            return mapping.allowed_ips.count(source.AddressString()) > 0;
        case NatBehavior::kPortRestricted:
        case NatBehavior::kSymmetric:
            return mapping.allowed_peers.count(source) > 0;
    }
    return false;
}

void NatSimulator::HandleFromClient() {
    if (!m_internal) {
        return;
    }
    std::vector<std::uint8_t> packet(kMaxDatagram);
    Endpoint client;
    const int received =
        m_internal->RecvFrom(&client, packet.data(), packet.size(), std::chrono::milliseconds(2));
    if (received <= 0) {
        return;
    }
    std::size_t offset = 0;
    Endpoint target;
    if (!NattedTransport::ReadEndpoint(packet.data(), static_cast<std::size_t>(received), &offset,
                                       &target)) {
        ++m_dropped;
        return;
    }
    std::string error;
    Mapping* mapping = GetOrCreateMapping(client, &error);
    if (mapping == nullptr) {
        ++m_dropped;
        return;
    }
    UdpTransport* external = ExternalFor(mapping, target);
    if (external == nullptr) {
        ++m_dropped;
        return;
    }
    // 过滤表必须在转发「出去」的包之前更新，否则首批回包会被自己的 NAT 丢掉。
    if (m_behavior == NatBehavior::kRestricted) {
        mapping->allowed_ips.insert(target.AddressString());
    } else if (m_behavior == NatBehavior::kPortRestricted ||
               m_behavior == NatBehavior::kSymmetric) {
        mapping->allowed_peers.insert(target);
    }
    const std::size_t payload_length = static_cast<std::size_t>(received) - offset;
    const bool sent = external->SendTo(target, packet.data() + offset, payload_length);
    if (sent) {
        ++m_forwarded;
    } else {
        ++m_dropped;
    }
}

void NatSimulator::HandleFromPeer(UdpTransport* external) {
    std::vector<std::uint8_t> payload(kMaxDatagram);
    Endpoint source;
    const int received = external->RecvFrom(&source, payload.data(), payload.size(),
                                            std::chrono::milliseconds(0));
    if (received <= 0) {
        return;
    }
    const auto owner = m_fd_client.find(external->fd());
    if (owner == m_fd_client.end()) {
        ++m_dropped;
        return;
    }
    const auto mapping_entry = m_mappings.find(owner->second);
    if (mapping_entry == m_mappings.end()) {
        ++m_dropped;
        return;
    }
    Mapping& mapping = *mapping_entry->second;
    if (!SourceAllowed(mapping, source)) {
        ++m_dropped;
        return;
    }
    std::vector<std::uint8_t> packet;
    packet.reserve(3 + 16 + static_cast<std::size_t>(received));
    NattedTransport::AppendEndpoint(&packet, source);
    packet.insert(packet.end(), payload.begin(), payload.begin() + received);
    const bool sent = m_internal->SendTo(mapping.client, packet.data(), packet.size());
    if (sent) {
        ++m_forwarded;
    } else {
        ++m_dropped;
    }
}

void NatSimulator::Run() {
    while (!m_stop.load()) {
        HandleFromClient();
        for (auto& entry : m_mappings) {
            Mapping& mapping = *entry.second;
            if (mapping.default_external) {
                HandleFromPeer(mapping.default_external.get());
            }
            for (auto& target_entry : mapping.per_target) {
                if (target_entry.second) {
                    HandleFromPeer(target_entry.second.get());
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// NAT 分类实验
// ---------------------------------------------------------------------------

NatProbeOutcome ProbeNatBehavior(NatBehavior behavior, const StunServer& server,
                                 std::chrono::milliseconds timeout) {
    NatProbeOutcome outcome;
    outcome.behavior = behavior;
    outcome.expected = ExpectedNatType(behavior);
    if (!server.started()) {
        outcome.error = "STUN 服务器未启动";
        return outcome;
    }
    if (!server.alternate_endpoint().valid()) {
        outcome.error = "STUN 服务器缺少 alternate 地址，无法区分锥形类型";
        return outcome;
    }

    NatSimulator nat(behavior);
    std::string error;
    if (!nat.Start(&error)) {
        outcome.error = "NAT 模拟器启动失败: " + error;
        return outcome;
    }
    auto transport = nat.CreateClientTransport(&error);
    if (!transport) {
        outcome.error = "NAT 客户端 transport 启动失败: " + error;
        return outcome;
    }

    go2cpp::p2p::NatDetectionConfig config;
    config.primary_server = server.primary_endpoint();
    config.alternate_server = server.alternate_endpoint();
    config.timeout = timeout;

    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    go2cpp::p2p::NatTypeDetector detector(transport.get(), config);
    const go2cpp::p2p::NatDetectionResult result = detector.Detect();
    outcome.elapsed_ms = static_cast<std::int64_t>(MillisSince(started));

    outcome.detected = result.type;
    outcome.mapped = result.mapped;
    outcome.alternate_mapped = result.alternate_mapped;
    outcome.change_ip_ok = result.change_ip_ok;
    outcome.change_port_ok = result.change_port_ok;
    outcome.mapping_changed = result.mapping_changed;
    outcome.detail = result.detail;
    outcome.matches = result.type == outcome.expected;
    outcome.ok = result.type != NatType::kUnknown;
    if (!outcome.matches && outcome.ok) {
        outcome.detail += "；期望 " + std::string(go2cpp::p2p::NatTypeName(outcome.expected)) +
                          "，实际 " + std::string(go2cpp::p2p::NatTypeName(outcome.detected));
    }
    nat.Stop();
    return outcome;
}

// ---------------------------------------------------------------------------
// NAT 打洞成功率实验
// ---------------------------------------------------------------------------

NatPunchOutcome MeasureNatPunch(NatBehavior behavior, const Endpoint& stun_server, int attempts,
                                int rounds, std::chrono::milliseconds per_round) {
    NatPunchOutcome outcome;
    outcome.behavior = behavior;
    outcome.attempts = std::max(attempts, 1);
    const int safe_rounds = std::max(rounds, 1);

    for (int attempt = 0; attempt < outcome.attempts; ++attempt) {
        NatSimulator nat_a(behavior);
        NatSimulator nat_b(behavior);
        std::string error;
        if (!nat_a.Start(&error) || !nat_b.Start(&error)) {
            outcome.per_attempt.push_back("第 " + std::to_string(attempt + 1) +
                                          " 次：NAT 启动失败 " + error);
            continue;
        }
        auto client_a = nat_a.CreateClientTransport(&error);
        auto client_b = nat_b.CreateClientTransport(&error);
        if (!client_a || !client_b) {
            outcome.per_attempt.push_back("第 " + std::to_string(attempt + 1) +
                                          " 次：客户端启动失败 " + error);
            continue;
        }
        StunClient stun_a(client_a.get(), stun_server);
        StunClient stun_b(client_b.get(), stun_server);
        const auto mapped_a = stun_a.Binding(std::chrono::milliseconds(600), &error);
        const std::string error_a = error;
        error.clear();
        const auto mapped_b = stun_b.Binding(std::chrono::milliseconds(600), &error);
        if (!mapped_a || !mapped_b) {
            outcome.per_attempt.push_back("第 " + std::to_string(attempt + 1) +
                                          " 次：STUN 映射失败 " +
                                          (error_a.empty() ? error : error_a));
            continue;
        }

        int received_a = 0;
        int received_b = 0;
        for (int round = 0; round < safe_rounds; ++round) {
            const std::string payload_a = "punch-A:" + std::to_string(round);
            const std::string payload_b = "punch-B:" + std::to_string(round);
            (void)client_a->SendTo(*mapped_b, payload_a.data(), payload_a.size());
            (void)client_b->SendTo(*mapped_a, payload_b.data(), payload_b.size());

            char buffer[256];
            Endpoint source;
            const int got_a = client_a->RecvFrom(&source, buffer, sizeof(buffer), per_round);
            if (got_a > 0) {
                ++received_a;
            }
            const int got_b = client_b->RecvFrom(&source, buffer, sizeof(buffer), per_round);
            if (got_b > 0) {
                ++received_b;
            }
        }
        const bool ok = received_a > 0 && received_b > 0;
        if (ok) {
            ++outcome.succeeded;
        }
        std::ostringstream line;
        line << "第 " << (attempt + 1) << " 次：A 收 " << received_a << " 包 / B 收 "
             << received_b << " 包 → " << (ok ? "直连成功" : "直连失败");
        outcome.per_attempt.push_back(line.str());
        nat_a.Stop();
        nat_b.Stop();
    }

    outcome.success_rate =
        outcome.attempts > 0
            ? static_cast<double>(outcome.succeeded) / static_cast<double>(outcome.attempts)
            : 0.0;
    if (behavior == NatBehavior::kSymmetric) {
        outcome.detail = "每个目标分配独立映射：对端拿到的是 STUN 方向旧端口，直连必失败，需 TURN 兜底";
    } else if (outcome.succeeded == outcome.attempts) {
        outcome.detail = "映射复用 + 过滤可被双向发包打开，直连成功";
    } else if (outcome.succeeded == 0) {
        outcome.detail = "本次全部失败（检查本机 loopback 与超时）";
    } else {
        outcome.detail = "部分成功：时序/过滤窗口存在抖动";
    }
    return outcome;
}

}  // namespace demo04
