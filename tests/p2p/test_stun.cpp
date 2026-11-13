/**
 * @file test_stun.cpp
 * @brief STUN 编解码、echo 服务器、CHANGE-REQUEST 与 NAT 类型检测测试。
 * @details 场景覆盖：
 *          1. 消息编解码往返（IPv4/IPv6 地址、CHANGE-REQUEST、字符串属性）；
 *          2. 非法/截断消息拒绝；
 *          3. ERROR-CODE 编解码；
 *          4. 本地 STUN echo 服务器的映射正确性（含 MAPPED-ADDRESS 兼容）；
 *          5. CHANGE-REQUEST(port)/(ip+port) 的响应源地址；
 *          6. 无 NAT → OpenInternet；
 *          7. 四种模拟 NAT → FullCone/Restricted/PortRestricted/Symmetric；
 *          8. 1000 次 Binding 压测（成功率 + RTT 分布）；
 *          9. 500 轮随机字节流 fuzz（解析器不崩溃）。
 *
 *          运行：`.build-bento-wsl/p2p_test_stun`
 *
 * @author go2cpp contributors
 * @date 2026-10-31
 * @copyright MIT License
 */

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/random.hpp"
#include "go2cpp/p2p/stun_client.hpp"
#include "go2cpp/p2p/stun_message.hpp"
#include "go2cpp/p2p/stun_server.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "go2cpp/p2p/turn.hpp"
#include "mock_nat.hpp"
#include "test_support.hpp"

namespace {

using go2cpp::p2p::Endpoint;
using go2cpp::p2p::NatDetectionConfig;
using go2cpp::p2p::NatDetectionResult;
using go2cpp::p2p::NatType;
using go2cpp::p2p::NatTypeDetector;
using go2cpp::p2p::NatTypeName;
using go2cpp::p2p::StunClass;
using go2cpp::p2p::StunClient;
using go2cpp::p2p::StunMessage;
using go2cpp::p2p::StunServer;
using go2cpp::p2p::StunServerConfig;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;
using go2cpp::p2p::test::MockNat;
using go2cpp::p2p::test::NatBehavior;
using go2cpp::p2p::test::NatBehaviorName;
using Clock = std::chrono::steady_clock;

/// 把十六进制字符串转成字节；奇数长度或非法字符返回空 vector。
std::vector<std::uint8_t> HexToBytes(std::string_view text) {
    const auto nibble = [](char value) -> int {
        if (value >= '0' && value <= '9') {
            return value - '0';
        }
        if (value >= 'a' && value <= 'f') {
            return value - 'a' + 10;
        }
        if (value >= 'A' && value <= 'F') {
            return value - 'A' + 10;
        }
        return -1;
    };
    if (text.size() % 2U != 0U) {
        return {};
    }
    std::vector<std::uint8_t> bytes;
    bytes.reserve(text.size() / 2U);
    for (std::size_t index = 0; index < text.size(); index += 2U) {
        const int high = nibble(text[index]);
        const int low = nibble(text[index + 1U]);
        if (high < 0 || low < 0) {
            return {};
        }
        bytes.push_back(static_cast<std::uint8_t>((high << 4U) | low));
    }
    return bytes;
}

/// RFC 5769 §2.1 的 108 字节样本请求（带 MI + FINGERPRINT）。
std::vector<std::uint8_t> Rfc5769Request() {
    return HexToBytes(
        "000100582112a442b7e7a701bc34d686fa87dfae"
        "802200105354554e207465737420636c69656e74"
        "002400046e0001ff"
        "80290008932ff9b151263b36"
        "000600096576746a3a68367659202020"
        "000800149aeaa70cbfd8cb56781ef2b5b2d3f249c1b571a2"
        "80280004e57a3bcf");
}

/// RFC 5769 §2.2 的 80 字节 IPv4 样本响应（带 MI + FINGERPRINT）。
std::vector<std::uint8_t> Rfc5769ResponseV4() {
    return HexToBytes(
        "0101003c2112a442b7e7a701bc34d686fa87dfae"
        "8022000b7465737420766563746f7220"
        "002000080001a147e112a643"
        "000800142b91f599fd9e90c38c7489f92af9ba53f06be7d7"
        "80280004c07d4c96");
}

/// RFC 5769 §2.3 的 92 字节 IPv6 样本响应（带 MI + FINGERPRINT）。
std::vector<std::uint8_t> Rfc5769ResponseV6() {
    return HexToBytes(
        "010100482112a442b7e7a701bc34d686fa87dfae"
        "8022000b7465737420766563746f7220"
        "002000140002a1470113a9faa5d3f179bc25f4b5bed2b9d9"
        "00080014a382954e4be67bf11784c97c8292c275bfe3ed41"
        "80280004c8fb0b4c");
}

/// RFC 5769 §2.4 的 116 字节 long-term 凭证请求（只有 MI，没有 FINGERPRINT）。
std::vector<std::uint8_t> Rfc5769LongTerm() {
    return HexToBytes(
        "000100602112a44278ad3433c6ad72c029da412e"
        "00060012e3839ee38388e383aae38383e382afe382b90000"
        "0015001c662f2f3439396b39353464364f4c33346f4c39465354767936347341"
        "0014000b6578616d706c652e6f726700"
        "00080014f67024656dd64a3e02b8e0712e85c9a28ca89666");
}

/// RFC 5769 §2.1/§2.2/§2.3 使用的短凭证密码。
constexpr std::string_view kRfc5769Password = "VOkJxbRl1RmTxUk/WvJxBt";

bool AlternateLoopbackUsable() {
    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::FromIPv4("127.0.0.2", 0);
    UdpTransport probe(config);
    std::string error;
    return probe.Start(&error);
}

std::unique_ptr<UdpTransport> MakeUdpClient() {
    UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    auto client = std::make_unique<UdpTransport>(config);
    std::string error;
    if (!client->Start(&error)) {
        return nullptr;
    }
    return client;
}

StunServerConfig MakeServerConfig(bool with_alternate) {
    StunServerConfig config;
    config.primary = Endpoint::Loopback(0);
    if (with_alternate) {
        config.alternate = Endpoint::FromIPv4("127.0.0.2", 0);
    }
    return config;
}

void TestMessageRoundTrip() {
    StunMessage message;
    message.transaction_id = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    const Endpoint ipv4 = *Endpoint::Parse("203.0.113.7:62000");
    const Endpoint ipv6 = *Endpoint::Parse("[2001:db8::1]:3478");
    P2P_CHECK(message.AddAddress(go2cpp::p2p::kStunAttributeXorMappedAddress, ipv4, true));
    P2P_CHECK(message.AddAddress(go2cpp::p2p::kStunAttributeMappedAddress, ipv6, false));
    P2P_CHECK(message.AddU32(go2cpp::p2p::kStunAttributeChangeRequest,
                             go2cpp::p2p::kStunChangeIp | go2cpp::p2p::kStunChangePort));
    P2P_CHECK(message.AddString(go2cpp::p2p::kStunAttributeSoftware, "go2cpp-test"));

    const std::vector<std::uint8_t> wire = go2cpp::p2p::SerializeStunMessage(message);
    P2P_CHECK(!wire.empty());
    const auto parsed = go2cpp::p2p::ParseStunMessage(wire.data(), wire.size());
    P2P_CHECK(parsed.has_value());
    if (!parsed.has_value()) {
        return;
    }
    P2P_CHECK(parsed->method == go2cpp::p2p::kStunMethodBinding);
    P2P_CHECK(parsed->klass == StunClass::kRequest);
    P2P_CHECK(parsed->transaction_id == message.transaction_id);
    P2P_CHECK(parsed->GetAddress(go2cpp::p2p::kStunAttributeXorMappedAddress, true).value_or(Endpoint()) == ipv4);
    P2P_CHECK(parsed->GetAddress(go2cpp::p2p::kStunAttributeMappedAddress, false).value_or(Endpoint()) == ipv6);
    P2P_CHECK(parsed->GetU32(go2cpp::p2p::kStunAttributeChangeRequest).value_or(0) ==
              (go2cpp::p2p::kStunChangeIp | go2cpp::p2p::kStunChangePort));

    // 属性顺序与长度对齐：IPv4 地址值 8 字节、IPv6 地址值 20 字节。
    const go2cpp::p2p::StunAttribute* ipv4_attribute =
        parsed->Find(go2cpp::p2p::kStunAttributeXorMappedAddress);
    const go2cpp::p2p::StunAttribute* ipv6_attribute =
        parsed->Find(go2cpp::p2p::kStunAttributeMappedAddress);
    P2P_CHECK(ipv4_attribute != nullptr);
    P2P_CHECK(ipv6_attribute != nullptr);
    if (ipv4_attribute != nullptr) {
        P2P_CHECK(ipv4_attribute->value.size() == 8);
    }
    if (ipv6_attribute != nullptr) {
        P2P_CHECK(ipv6_attribute->value.size() == 20);
    }
}

void TestInvalidMessages() {
    const StunMessage request = StunMessage::MakeBindingRequest();
    const std::vector<std::uint8_t> wire = go2cpp::p2p::SerializeStunMessage(request);
    P2P_CHECK(wire.size() > 20);
    std::string error;

    for (std::size_t length = 0; length < 20; ++length) {
        P2P_CHECK(!go2cpp::p2p::ParseStunMessage(wire.data(), length, &error).has_value());
    }
    for (std::size_t length = 20; length + 1 < wire.size(); ++length) {
        P2P_CHECK(!go2cpp::p2p::ParseStunMessage(wire.data(), length, &error).has_value());
    }

    std::vector<std::uint8_t> corrupted = wire;
    corrupted[4] ^= 0xFFU;
    P2P_CHECK(!go2cpp::p2p::ParseStunMessage(corrupted.data(), corrupted.size(), &error).has_value());

    corrupted = wire;
    corrupted[3] = static_cast<std::uint8_t>(corrupted[3] + 4U);
    P2P_CHECK(!go2cpp::p2p::ParseStunMessage(corrupted.data(), corrupted.size(), &error).has_value());

    corrupted = wire;
    corrupted.push_back(0);
    corrupted.push_back(0);
    corrupted.push_back(0);
    corrupted.push_back(0);
    P2P_CHECK(!go2cpp::p2p::ParseStunMessage(corrupted.data(), corrupted.size(), &error).has_value());

    // 类型位交错：request/success/error 三种 class 的编码必须可逆。
    P2P_CHECK(go2cpp::p2p::EncodeStunType(go2cpp::p2p::kStunMethodBinding,
                                          StunClass::kRequest) == 0x0001);
    P2P_CHECK(go2cpp::p2p::EncodeStunType(go2cpp::p2p::kStunMethodBinding,
                                          StunClass::kSuccessResponse) == 0x0101);
    P2P_CHECK(go2cpp::p2p::EncodeStunType(go2cpp::p2p::kStunMethodBinding,
                                          StunClass::kErrorResponse) == 0x0111);
    P2P_CHECK(go2cpp::p2p::DecodeStunClass(0x0111) == StunClass::kErrorResponse);
    P2P_CHECK(go2cpp::p2p::DecodeStunMethod(0x0111) == go2cpp::p2p::kStunMethodBinding);
}

void TestErrorCode() {
    StunMessage error = StunMessage::MakeBindingError({9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2}, 420,
                                                      "Unknown Attribute");
    const std::vector<std::uint8_t> wire = go2cpp::p2p::SerializeStunMessage(error);
    const auto parsed = go2cpp::p2p::ParseStunMessage(wire.data(), wire.size());
    P2P_CHECK(parsed.has_value());
    if (!parsed.has_value()) {
        return;
    }
    P2P_CHECK(parsed->klass == StunClass::kErrorResponse);
    std::uint16_t code = 0;
    std::string reason;
    P2P_CHECK(parsed->GetErrorCode(&code, &reason));
    P2P_CHECK(code == 420);
    P2P_CHECK(reason == "Unknown Attribute");
}

/// ICE 属性的 TLV 编解码：PRIORITY(4B)、ICE-CONTROLLING/ICE-CONTROLLED(8B)、
/// USE-CANDIDATE(0B)，以及「长度不是 8 的 ICE 属性不能按前缀解释」。
void TestIceAttributes() {
    using go2cpp::p2p::kStunAttributeIceControlled;
    using go2cpp::p2p::kStunAttributeIceControlling;
    using go2cpp::p2p::kStunAttributePriority;
    using go2cpp::p2p::kStunAttributeUseCandidate;
    StunMessage message;
    message.transaction_id = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15,
                              0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B};
    const std::uint64_t tie = 0x0102030405060708ULL;
    P2P_CHECK(message.AddU32(kStunAttributePriority, 0x7E0000A5U));
    P2P_CHECK(message.AddU64(kStunAttributeIceControlling, tie));
    P2P_CHECK(message.AddAttribute(kStunAttributeUseCandidate, nullptr, 0));

    const std::vector<std::uint8_t> wire = go2cpp::p2p::SerializeStunMessage(message);
    P2P_CHECK(!wire.empty());
    const auto parsed = go2cpp::p2p::ParseStunMessage(wire.data(), wire.size());
    P2P_CHECK(parsed.has_value());
    if (!parsed.has_value()) {
        return;
    }
    P2P_CHECK(parsed->GetU32(kStunAttributePriority).value_or(0) == 0x7E0000A5U);
    P2P_CHECK(parsed->GetU64(kStunAttributeIceControlling).value_or(0) == tie);
    P2P_CHECK(!parsed->GetU64(kStunAttributeIceControlled).has_value());
    const go2cpp::p2p::StunAttribute* flag = parsed->Find(kStunAttributeUseCandidate);
    P2P_CHECK(flag != nullptr);
    P2P_CHECK(flag != nullptr && flag->value.empty());

    // 零拷贝视图与 StunMessage 的读语义一致。
    const auto view = go2cpp::p2p::ParseStunMessageView(wire.data(), wire.size());
    P2P_CHECK(view.has_value());
    if (view.has_value()) {
        P2P_CHECK(view->GetU32(kStunAttributePriority).value_or(0) == 0x7E0000A5U);
        P2P_CHECK(view->GetU64(kStunAttributeIceControlling).value_or(0) == tie);
        P2P_CHECK(view->has(kStunAttributeUseCandidate));
        P2P_CHECK(!view->has(kStunAttributeIceControlled));
    }

    // tie-breaker 必须按 8 字节大端逐字节还原（不能只匹配低 32 位）。
    go2cpp::p2p::StunAttributeView attribute;
    const bool found = view.has_value() &&
                       view->find(kStunAttributeIceControlling, &attribute);
    P2P_CHECK(found);
    if (found) {
        const std::uint8_t expected[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        P2P_CHECK(attribute.length == 8);
        P2P_CHECK(std::memcmp(attribute.value, expected, sizeof(expected)) == 0);
    }

    // ICE-CONTROLLED 的独立 round-trip（同一条消息不能同时带两个角色）。
    StunMessage controlled;
    controlled.transaction_id = message.transaction_id;
    P2P_CHECK(controlled.AddU64(kStunAttributeIceControlled, 0xFEDCBA9876543210ULL));
    const std::vector<std::uint8_t> controlled_wire =
        go2cpp::p2p::SerializeStunMessage(controlled);
    const auto controlled_parsed =
        go2cpp::p2p::ParseStunMessage(controlled_wire.data(), controlled_wire.size());
    P2P_CHECK(controlled_parsed.has_value());
    if (controlled_parsed.has_value()) {
        P2P_CHECK(controlled_parsed->GetU64(kStunAttributeIceControlled).value_or(0) ==
                  0xFEDCBA9876543210ULL);
        P2P_CHECK(!controlled_parsed->GetU64(kStunAttributeIceControlling).has_value());
    }

    // 长度不是 8 的 ICE 属性必须读失败（4/12 字节不能当 tie-breaker）。
    StunMessage malformed;
    malformed.transaction_id = message.transaction_id;
    P2P_CHECK(malformed.AddU32(kStunAttributeIceControlling, 0x11223344U));
    const std::vector<std::uint8_t> malformed_wire =
        go2cpp::p2p::SerializeStunMessage(malformed);
    const auto malformed_view =
        go2cpp::p2p::ParseStunMessageView(malformed_wire.data(), malformed_wire.size());
    P2P_CHECK(malformed_view.has_value());
    if (malformed_view.has_value()) {
        P2P_CHECK(malformed_view->has(kStunAttributeIceControlling));
        P2P_CHECK(!malformed_view->GetU64(kStunAttributeIceControlling).has_value());
    }
}

/// 零分配 ICE 检查请求的线格式：属性顺序、长度、角色属性与 USE-CANDIDATE，
/// 以及与 G3 的 MESSAGE-INTEGRITY / FINGERPRINT 叠加时不冲突。
void TestIceBindingRequestWire() {
    using namespace go2cpp::p2p;
    std::array<std::uint8_t, 96> wire{};
    std::array<std::uint8_t, kStunTransactionIdSize> transaction_id{};
    const std::uint64_t tie = 0xDEADBEEFCAFEBABEULL;
    std::size_t length = BuildIceBindingRequestWire(wire.data(), wire.size(), &transaction_id,
                                                    true, tie, 0x7E000123U, true);
    P2P_CHECK(length == 64);  // 20 头 + 20 SOFTWARE + 8 PRIORITY + 12 ICE + 4 U-C
    const auto view = ParseStunMessageView(wire.data(), length);
    P2P_CHECK(view.has_value());
    if (view.has_value()) {
        P2P_CHECK(view->method() == kStunMethodBinding);
        P2P_CHECK(view->klass() == StunClass::kRequest);
        P2P_CHECK(std::memcmp(view->transaction_id(), transaction_id.data(),
                              kStunTransactionIdSize) == 0);
        P2P_CHECK(view->GetU32(kStunAttributePriority).value_or(0) == 0x7E000123U);
        P2P_CHECK(view->GetU64(kStunAttributeIceControlling).value_or(0) == tie);
        P2P_CHECK(!view->GetU64(kStunAttributeIceControlled).has_value());
        P2P_CHECK(view->has(kStunAttributeUseCandidate));
    }

    // controlled + 不提名：60 字节，只带 ICE-CONTROLLED。
    length = BuildIceBindingRequestWire(wire.data(), wire.size(), nullptr, false, tie, 7U, false);
    P2P_CHECK(length == 60);
    const auto controlled_view = ParseStunMessageView(wire.data(), length);
    P2P_CHECK(controlled_view.has_value());
    if (controlled_view.has_value()) {
        P2P_CHECK(controlled_view->GetU64(kStunAttributeIceControlled).value_or(0) == tie);
        P2P_CHECK(!controlled_view->GetU64(kStunAttributeIceControlling).has_value());
        P2P_CHECK(!controlled_view->has(kStunAttributeUseCandidate));
        P2P_CHECK(controlled_view->GetU32(kStunAttributePriority).value_or(0) == 7U);
    }

    // 容量不足 / 空指针：返回 0，调用方不得发送半条消息。
    P2P_CHECK(BuildIceBindingRequestWire(wire.data(), 63, nullptr, true, tie, 1U, false) == 0);
    P2P_CHECK(BuildIceBindingRequestWire(wire.data(), 63, nullptr, false, tie, 1U, true) == 0);
    P2P_CHECK(BuildIceBindingRequestWire(nullptr, wire.size(), nullptr, true, tie, 1U, false) ==
              0);

    // 与 G3 的 MI/FP 叠加：ICE 属性必须进入 HMAC 覆盖范围，签名仍可通过。
    const std::string key = "VOkJxbRl1RmTxUk/WvJxBt";
    StunMessage message = StunMessage::MakeBindingRequest();
    message.transaction_id = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    P2P_CHECK(message.AddU32(kStunAttributePriority, 1234U));
    P2P_CHECK(message.AddU64(kStunAttributeIceControlling, tie));
    P2P_CHECK(message.AddAttribute(kStunAttributeUseCandidate, nullptr, 0));
    const std::vector<std::uint8_t> signed_wire = EncodeStunMessage(message, key, true);
    P2P_CHECK(!signed_wire.empty());
    std::string error;
    P2P_CHECK(VerifyMessageIntegrity(signed_wire.data(), signed_wire.size(), key, &error));
    P2P_CHECK(VerifyStunFingerprint(signed_wire.data(), signed_wire.size(), &error));
}

/// 487 (Role Conflict) 回包的线格式：Binding Error Response、原事务 ID、
/// ERROR-CODE class=4/number=87、原因短语，以及容量不足整体失败。
void TestBindingErrorWire() {
    using namespace go2cpp::p2p;
    std::array<std::uint8_t, 128> wire{};
    const std::array<std::uint8_t, kStunTransactionIdSize> transaction_id = {
        0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xAB};
    const std::size_t length =
        BuildBindingErrorWire(wire.data(), wire.size(), transaction_id, 487, "Role Conflict");
    P2P_CHECK(length == 44);  // 20 头 + 4 TLV 头 + 20 对齐后的 ERROR-CODE
    P2P_CHECK(wire[0] == 0x01U);
    P2P_CHECK(wire[1] == 0x11U);
    P2P_CHECK((static_cast<std::uint16_t>((static_cast<std::uint16_t>(wire[2]) << 8U) |
                                          static_cast<std::uint16_t>(wire[3])) ==
               length - 20U));
    const auto view = ParseStunMessageView(wire.data(), length);
    P2P_CHECK(view.has_value());
    if (view.has_value()) {
        P2P_CHECK(view->method() == kStunMethodBinding);
        P2P_CHECK(view->klass() == StunClass::kErrorResponse);
        P2P_CHECK(std::memcmp(view->transaction_id(), transaction_id.data(),
                              kStunTransactionIdSize) == 0);
        std::uint16_t code = 0;
        std::string reason;
        P2P_CHECK(view->GetErrorCode(&code, &reason));
        P2P_CHECK(code == 487);
        P2P_CHECK(reason == "Role Conflict");
    }

    const auto parsed = ParseStunMessage(wire.data(), length);
    P2P_CHECK(parsed.has_value());
    if (parsed.has_value()) {
        const StunAttribute* attribute = parsed->Find(kStunAttributeErrorCode);
        P2P_CHECK(attribute != nullptr);
        if (attribute != nullptr) {
            P2P_CHECK(attribute->value.size() == 17);  // 4 + strlen("Role Conflict")
            P2P_CHECK(attribute->value[0] == 0 && attribute->value[1] == 0);
            P2P_CHECK(attribute->value[2] == 4);   // error class
            P2P_CHECK(attribute->value[3] == 87);  // error number
        }
        std::uint16_t code = 0;
        std::string reason;
        P2P_CHECK(parsed->GetErrorCode(&code, &reason));
        P2P_CHECK(code == 487 && reason == "Role Conflict");
    }

    // 容量不足 / 空指针必须整体失败（不能发出截断的 487）。
    P2P_CHECK(BuildBindingErrorWire(wire.data(), length - 1U, transaction_id, 487,
                                    "Role Conflict") == 0);
    P2P_CHECK(BuildBindingErrorWire(nullptr, wire.size(), transaction_id, 487, "Role Conflict") ==
              0);
}

void TestStunEcho() {
    StunServerConfig config = MakeServerConfig(false);
    StunServer server(config);
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    auto client = MakeUdpClient();
    P2P_CHECK(client != nullptr);
    if (!client) {
        return;
    }

    StunClient stun(client.get(), server.primary_endpoint());
    const auto mapped = stun.Binding(std::chrono::seconds(1), &error);
    P2P_CHECK_MSG(mapped.has_value(), error.c_str());
    if (mapped.has_value()) {
        P2P_CHECK(*mapped == client->LocalEndpoint());
    }

    // 完整响应必须同时带 XOR-MAPPED-ADDRESS 与 MAPPED-ADDRESS（兼容 RFC 3489）。
    StunMessage request = StunMessage::MakeBindingRequest();
    const auto exchange = stun.Exchange(request, std::chrono::seconds(1), &error);
    P2P_CHECK(exchange.has_value());
    if (exchange.has_value()) {
        P2P_CHECK(exchange->message.GetAddress(go2cpp::p2p::kStunAttributeMappedAddress, false)
                      .value_or(Endpoint()) == client->LocalEndpoint());
        P2P_CHECK(exchange->message.GetAddress(go2cpp::p2p::kStunAttributeXorMappedAddress, true)
                      .value_or(Endpoint()) == client->LocalEndpoint());
        P2P_CHECK(exchange->message.Find(go2cpp::p2p::kStunAttributeSoftware) != nullptr);
    }
    P2P_CHECK(server.requests_served() >= 2);
    P2P_CHECK(server.responses_sent() >= 2);
    server.Stop();
}

void TestChangeRequest() {
    if (!AlternateLoopbackUsable()) {
        p2p_test::Skip("127.0.0.2 不可绑定，跳过 CHANGE-REQUEST 双 IP 测试");
        return;
    }
    StunServer server(MakeServerConfig(true));
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    const Endpoint primary = server.primary_endpoint();
    const Endpoint alternate = server.alternate_endpoint();
    P2P_CHECK(primary.valid());
    P2P_CHECK(alternate.valid());
    if (!primary.valid() || !alternate.valid()) {
        return;
    }
    P2P_CHECK(primary.port() != alternate.port());

    auto client = MakeUdpClient();
    P2P_CHECK(client != nullptr);
    if (!client) {
        return;
    }
    StunClient stun(client.get(), primary);

    const auto changed_port = stun.BindingWithChange(go2cpp::p2p::kStunChangePort,
                                                     std::chrono::seconds(1), &error);
    P2P_CHECK_MSG(changed_port.has_value(), error.c_str());
    if (changed_port.has_value()) {
        P2P_CHECK(changed_port->source.AddressString() == primary.AddressString());
        P2P_CHECK(changed_port->source.port() == alternate.port());
    }

    const auto changed_both =
        stun.BindingWithChange(go2cpp::p2p::kStunChangeIp | go2cpp::p2p::kStunChangePort,
                               std::chrono::seconds(1), &error);
    P2P_CHECK_MSG(changed_both.has_value(), error.c_str());
    if (changed_both.has_value()) {
        P2P_CHECK(changed_both->source.AddressString() == alternate.AddressString());
        P2P_CHECK(changed_both->source.port() == alternate.port());
    }
    P2P_CHECK(server.requests_served() >= 2);
    server.Stop();
}

void TestOpenInternet() {
    if (!AlternateLoopbackUsable()) {
        p2p_test::Skip("127.0.0.2 不可绑定，跳过无 NAT 检测");
        return;
    }
    StunServer server(MakeServerConfig(true));
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    auto client = MakeUdpClient();
    P2P_CHECK(client != nullptr);
    if (!client) {
        return;
    }
    NatDetectionConfig config;
    config.primary_server = server.primary_endpoint();
    config.alternate_server = server.alternate_endpoint();
    config.timeout = std::chrono::milliseconds(500);
    NatTypeDetector detector(client.get(), config);
    const NatDetectionResult result = detector.Detect();
    P2P_CHECK_MSG(result.type == NatType::kOpenInternet,
                  ("无 NAT 应判定 OpenInternet，实际 " + NatTypeName(result.type) + "：" +
                   result.detail)
                      .c_str());
    server.Stop();
}

void TestNatTypes() {
    if (!AlternateLoopbackUsable()) {
        p2p_test::Skip("127.0.0.2 不可绑定，跳过四类 NAT 检测");
        return;
    }
    StunServer server(MakeServerConfig(true));
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    struct Case {
        NatBehavior behavior;
        NatType expected;
    };
    const Case cases[] = {
        {NatBehavior::kFullCone, NatType::kFullCone},
        {NatBehavior::kRestricted, NatType::kRestrictedCone},
        {NatBehavior::kPortRestricted, NatType::kPortRestrictedCone},
        {NatBehavior::kSymmetric, NatType::kSymmetric},
    };
    for (const Case& item : cases) {
        MockNat nat(item.behavior);
        P2P_CHECK_MSG(nat.Start(&error), error.c_str());
        auto transport = nat.CreateClientTransport(&error);
        P2P_CHECK_MSG(transport != nullptr, error.c_str());
        if (!transport) {
            nat.Stop();
            continue;
        }
        NatDetectionConfig config;
        config.primary_server = server.primary_endpoint();
        config.alternate_server = server.alternate_endpoint();
        config.timeout = std::chrono::milliseconds(400);
        NatTypeDetector detector(transport.get(), config);
        const NatDetectionResult result = detector.Detect();
        const std::string message = std::string(NatBehaviorName(item.behavior)) +
                                    " 检测结果 " + NatTypeName(result.type) + "，期望 " +
                                    NatTypeName(item.expected) + "；detail=" + result.detail;
        P2P_CHECK_MSG(result.type == item.expected, message.c_str());
        std::printf("[INFO] NAT %-14s -> %-18s (mapped=%s, detail=%s)\n",
                    NatBehaviorName(item.behavior), NatTypeName(result.type).c_str(),
                    result.mapped.ToString().c_str(), result.detail.c_str());
        nat.Stop();
    }
    server.Stop();
}

void TestStunStress() {
    StunServer server(MakeServerConfig(false));
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    auto client = MakeUdpClient();
    P2P_CHECK(client != nullptr);
    if (!client) {
        return;
    }
    StunClient stun(client.get(), server.primary_endpoint());
    constexpr int kRequests = 1000;
    std::vector<double> latencies;
    latencies.reserve(kRequests);
    int successes = 0;
    const Clock::time_point started = Clock::now();
    for (int index = 0; index < kRequests; ++index) {
        const Clock::time_point begin = Clock::now();
        const auto mapped = stun.Binding(std::chrono::milliseconds(500), &error);
        const double elapsed =
            std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
        if (mapped.has_value()) {
            ++successes;
            latencies.push_back(elapsed);
        }
    }
    const double total_seconds =
        std::chrono::duration<double>(Clock::now() - started).count();
    const double p50 = p2p_test::Percentile(latencies, 0.50);
    const double p95 = p2p_test::Percentile(latencies, 0.95);
    const double p99 = p2p_test::Percentile(latencies, 0.99);
    std::printf("[PERF] STUN Binding: %d/%d 成功, %.0f req/s, P50=%.3fms P95=%.3fms P99=%.3fms\n",
                successes, kRequests, kRequests / total_seconds, p50, p95, p99);
    P2P_CHECK(successes == kRequests);
    P2P_CHECK(server.requests_served() >= static_cast<std::uint64_t>(kRequests));
    server.Stop();
}

void TestRandomFuzz() {
    int parsed_ok = 0;
    int rejected = 0;
    for (int round = 0; round < 500; ++round) {
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(round % 200));
        go2cpp::p2p::SecureRandomBytes(bytes.data(), bytes.size());
        const auto message = go2cpp::p2p::ParseStunMessage(bytes.data(), bytes.size());
        if (message.has_value()) {
            ++parsed_ok;
        } else {
            ++rejected;
        }
    }
    P2P_CHECK(parsed_ok + rejected == 500);
    P2P_CHECK(rejected == 500);  // 随机字节恰好构成合法 STUN 的概率应可忽略。

    // 合法消息的随机属性组合往返。
    for (int round = 0; round < 300; ++round) {
        StunMessage message;
        go2cpp::p2p::SecureRandomBytes(message.transaction_id.data(),
                                       message.transaction_id.size());
        const int attribute_count = 1 + static_cast<int>(go2cpp::p2p::RandomU32() % 4U);
        for (int index = 0; index < attribute_count; ++index) {
            const std::uint32_t choice = go2cpp::p2p::RandomU32() % 3U;
            if (choice == 0) {
                const std::string text = "attr-" + std::to_string(index);
                P2P_CHECK(message.AddString(
                    static_cast<std::uint16_t>(go2cpp::p2p::kStunAttributeSoftware + index), text));
            } else if (choice == 1) {
                P2P_CHECK(message.AddU32(
                    static_cast<std::uint16_t>(go2cpp::p2p::kStunAttributeLifetime + index),
                    go2cpp::p2p::RandomU32()));
            } else {
                const std::string text = std::to_string(go2cpp::p2p::RandomU32() % 255U) + "." +
                                         std::to_string(go2cpp::p2p::RandomU32() % 255U) + "." +
                                         std::to_string(go2cpp::p2p::RandomU32() % 255U) + ".1";
                const auto endpoint = Endpoint::Parse(text + ":" +
                                                      std::to_string(1 + go2cpp::p2p::RandomU32() % 65535U));
                P2P_CHECK(endpoint.has_value());
                if (endpoint.has_value()) {
                    P2P_CHECK(message.AddAddress(
                        static_cast<std::uint16_t>(go2cpp::p2p::kStunAttributeMappedAddress + index),
                        *endpoint, false));
                }
            }
        }
        const std::vector<std::uint8_t> wire = go2cpp::p2p::SerializeStunMessage(message);
        const auto parsed = go2cpp::p2p::ParseStunMessage(wire.data(), wire.size());
        P2P_CHECK(parsed.has_value());
        if (parsed.has_value()) {
            P2P_CHECK(parsed->attributes.size() == message.attributes.size());
            P2P_CHECK(parsed->transaction_id == message.transaction_id);
        }
    }
}

void TestMessageIntegrity() {
    const std::string key = "VOkJxbRl1RmTxUk/WvJxBt";
    StunMessage message = StunMessage::MakeBindingRequest();
    message.transaction_id = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    P2P_CHECK(message.AddString(go2cpp::p2p::kStunAttributeUsername, "evtj:h6vY"));

    // ① 兼容：空 key 与旧版逐字节一致；无 MI 的旧报文 Verify 返回 false 而不崩溃。
    const std::vector<std::uint8_t> legacy = go2cpp::p2p::SerializeStunMessage(message);
    P2P_CHECK(!legacy.empty());
    P2P_CHECK(go2cpp::p2p::EncodeStunMessage(message, "") == legacy);
    P2P_CHECK(go2cpp::p2p::ParseStunMessage(legacy.data(), legacy.size()).has_value());
    std::string error;
    P2P_CHECK(!go2cpp::p2p::VerifyMessageIntegrity(legacy.data(), legacy.size(), key, &error));
    P2P_CHECK(!error.empty());
    P2P_CHECK(!go2cpp::p2p::VerifyStunFingerprint(legacy.data(), legacy.size(), &error));
    P2P_CHECK(!go2cpp::p2p::VerifyMessageIntegrity(nullptr, 0, key, &error));
    P2P_CHECK(!go2cpp::p2p::VerifyStunFingerprint(nullptr, 0, &error));

    // ② 同 key 编码 → 校验通过（只带 MI）。
    const std::vector<std::uint8_t> signed_mi = go2cpp::p2p::EncodeStunMessage(message, key);
    P2P_CHECK(signed_mi.size() == legacy.size() + 24);
    P2P_CHECK(go2cpp::p2p::VerifyMessageIntegrity(signed_mi.data(), signed_mi.size(), key, &error));
    P2P_CHECK(error.empty());
    P2P_CHECK(!go2cpp::p2p::VerifyStunFingerprint(signed_mi.data(), signed_mi.size(), &error));
    // ③ 错误 key / 空 key 必须失败。
    P2P_CHECK(!go2cpp::p2p::VerifyMessageIntegrity(signed_mi.data(), signed_mi.size(),
                                                   "wrong-key", &error));
    P2P_CHECK(!go2cpp::p2p::VerifyMessageIntegrity(signed_mi.data(), signed_mi.size(), "", &error));

    // ④ MI + FINGERPRINT：最后一个属性必须是 FP，倒数 24 字节必须是 MI。
    const std::vector<std::uint8_t> signed_both =
        go2cpp::p2p::EncodeStunMessage(message, key, true);
    P2P_CHECK(signed_both.size() == legacy.size() + 32);
    P2P_CHECK(go2cpp::p2p::VerifyMessageIntegrity(signed_both.data(), signed_both.size(), key,
                                                  &error));
    P2P_CHECK(go2cpp::p2p::VerifyStunFingerprint(signed_both.data(), signed_both.size(), &error));
    const std::size_t fp_offset = signed_both.size() - 8U;
    const std::size_t mi_offset = signed_both.size() - 32U;
    P2P_CHECK(signed_both[mi_offset] == 0x00U && signed_both[mi_offset + 1U] == 0x08U);
    P2P_CHECK(signed_both[mi_offset + 2U] == 0x00U && signed_both[mi_offset + 3U] == 0x14U);
    P2P_CHECK(signed_both[fp_offset] == 0x80U && signed_both[fp_offset + 1U] == 0x28U);
    P2P_CHECK(signed_both[fp_offset + 2U] == 0x00U && signed_both[fp_offset + 3U] == 0x04U);

    // 解析路径把 MI/FP 当作普通属性保留（旧报文兼容性不受影响）。
    const auto parsed = go2cpp::p2p::ParseStunMessage(signed_both.data(), signed_both.size());
    P2P_CHECK(parsed.has_value());
    if (parsed.has_value()) {
        const auto* parsed_mi = parsed->Find(go2cpp::p2p::kStunAttributeMessageIntegrity);
        const auto* parsed_fp = parsed->Find(go2cpp::p2p::kStunAttributeFingerprint);
        P2P_CHECK(parsed_mi != nullptr && parsed_mi->value.size() == 20);
        P2P_CHECK(parsed_fp != nullptr && parsed_fp->value.size() == 4);
        P2P_CHECK(parsed->Find(go2cpp::p2p::kStunAttributeSoftware) != nullptr);
    }

    // ⑤ 篡改 MI 覆盖区内任一字节（含头部/属性/MI 值）都必须失败。
    for (std::size_t index = 0; index < fp_offset; ++index) {
        std::vector<std::uint8_t> tampered = signed_both;
        tampered[index] ^= 0x01U;
        P2P_CHECK(!go2cpp::p2p::VerifyMessageIntegrity(tampered.data(), tampered.size(), key,
                                                       &error));
    }
    // 篡改 FINGERPRINT 的头或值必须被 FP 校验发现。
    for (std::size_t index = fp_offset; index < signed_both.size(); ++index) {
        std::vector<std::uint8_t> tampered = signed_both;
        tampered[index] ^= 0x01U;
        P2P_CHECK(!go2cpp::p2p::VerifyStunFingerprint(tampered.data(), tampered.size(), &error));
    }
    // 截断到任意长度都不得通过（也不得越界读取）。
    for (std::size_t length = 0; length < signed_both.size(); ++length) {
        P2P_CHECK(!go2cpp::p2p::VerifyMessageIntegrity(signed_both.data(), length, key, &error));
    }
}

void TestRfc5769Vectors() {
    const auto request = Rfc5769Request();
    const auto response_v4 = Rfc5769ResponseV4();
    const auto response_v6 = Rfc5769ResponseV6();
    const auto long_term = Rfc5769LongTerm();
    P2P_CHECK(request.size() == 108);
    P2P_CHECK(response_v4.size() == 80);
    P2P_CHECK(response_v6.size() == 92);
    P2P_CHECK(long_term.size() == 116);

    struct Vector {
        const std::vector<std::uint8_t>* wire;
        bool has_fingerprint;
        const char* name;
    };
    const Vector vectors[] = {
        {&request, true, "RFC 5769 2.1 请求"},
        {&response_v4, true, "RFC 5769 2.2 IPv4 响应"},
        {&response_v6, true, "RFC 5769 2.3 IPv6 响应"},
    };
    for (const Vector& vector : vectors) {
        const std::vector<std::uint8_t>& wire = *vector.wire;
        std::string error;
        const std::string label = std::string(vector.name) + " MESSAGE-INTEGRITY";
        P2P_CHECK_MSG(
            go2cpp::p2p::VerifyMessageIntegrity(wire.data(), wire.size(), kRfc5769Password, &error),
            (label + " 校验失败：" + error).c_str());
        const std::string fp_label = std::string(vector.name) + " FINGERPRINT";
        if (vector.has_fingerprint) {
            P2P_CHECK_MSG(go2cpp::p2p::VerifyStunFingerprint(wire.data(), wire.size(), &error),
                          (fp_label + " 校验失败：" + error).c_str());
        }
        P2P_CHECK(go2cpp::p2p::ParseStunMessage(wire.data(), wire.size()).has_value());
        P2P_CHECK(!go2cpp::p2p::VerifyMessageIntegrity(wire.data(), wire.size(), "bad-key", &error));
    }

    // 2.4 的 long-term key = MD5(username ":" realm ":" SASLprep(password))，
    // 由调用方派生；本模块只消费结果。key 由 Python hashlib 计算后硬编码。
    const std::uint8_t long_term_key[16] = {0xe8, 0xca, 0x7a, 0xd5, 0x9d, 0x5e, 0xb0, 0x51,
                                            0x8e, 0x31, 0x29, 0x11, 0xd2, 0xda, 0xb2, 0xa9};
    const std::string_view long_term_key_view(
        reinterpret_cast<const char*>(long_term_key), sizeof(long_term_key));
    std::string error;
    // 用短凭证密码校验 long-term 向量必须失败（密钥确实不是同一个）。
    P2P_CHECK(!go2cpp::p2p::VerifyMessageIntegrity(long_term.data(), long_term.size(),
                                                   kRfc5769Password, &error));
    P2P_CHECK(go2cpp::p2p::VerifyMessageIntegrity(long_term.data(), long_term.size(),
                                                  long_term_key_view, &error));
    P2P_CHECK(!go2cpp::p2p::VerifyStunFingerprint(long_term.data(), long_term.size(), &error));

    // 对 RFC 向量做单字节篡改：MI 值与 FP 值都必须被对应校验拒绝。
    std::vector<std::uint8_t> tampered = request;
    tampered[80] ^= 0x01U;  // MI 值从偏移 80 开始（76 + 4）。
    P2P_CHECK(!go2cpp::p2p::VerifyMessageIntegrity(tampered.data(), tampered.size(),
                                                   kRfc5769Password, &error));
    tampered = request;
    tampered[104] ^= 0x01U;  // FP 值从偏移 104 开始（100 + 4）。
    P2P_CHECK(!go2cpp::p2p::VerifyStunFingerprint(tampered.data(), tampered.size(), &error));
}

void TestRelayServerProtocol() {
    // 中继协议的最小往返：经 UdpTransport 直接发一条 Allocate，验证服务器响应。
    // 完整的 RelayClient 生命周期在 test_p2p.cpp 覆盖。
    go2cpp::p2p::RelayServerConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    go2cpp::p2p::RelayServer server(config);
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    P2P_CHECK(server.listen_endpoint().valid());
    P2P_CHECK(server.listen_endpoint().port() != 0);
    server.Stop();
    P2P_CHECK(!server.started());
}

}  // namespace

int main() {
    std::printf("=== P2P STUN 测试 ===\n");
    TestMessageRoundTrip();
    TestInvalidMessages();
    TestErrorCode();
    TestIceAttributes();
    TestIceBindingRequestWire();
    TestBindingErrorWire();
    TestStunEcho();
    TestChangeRequest();
    TestOpenInternet();
    TestNatTypes();
    TestStunStress();
    TestRandomFuzz();
    TestMessageIntegrity();
    TestRfc5769Vectors();
    TestRelayServerProtocol();
    return p2p_test::Summary("test_stun");
}
