/**
 * @file test_p2p_cross.cpp
 * @brief Cross-platform tests for the P2P module (works with and without _WIN32).
 *
 * Coverage:
 *   1. Local address enumeration: determinism, loopback semantics, ordering,
 *      dedup, port application, and parity with the OS enumeration API
 *      (getifaddrs on POSIX, GetAdaptersAddresses on Windows).
 *   2. STUN codec: minimal Binding request, magic cookie validation, TLV
 *      boundaries (truncated header, truncated value, missing padding,
 *      oversized attribute/message), IPv4/IPv6 XOR round trips, and owning
 *      parser vs zero-copy view parity.
 *   3. TURN relay lifecycle: a black-hole server must make Allocate fail with
 *      an explicit timeout error in bounded time (never hang), followed by a
 *      normal Allocate/Release/re-Allocate cycle.
 *   4. Candidate priority: RFC 8445 formula recomputation over type,
 *      local preference, and component values; ordering; wire round trip.
 *
 * The program exits 0 only when every check passes (PASS/FAIL contract).
 * The file is intentionally ASCII-only.
 *
 * @author go2cpp contributors
 * @date 2026-11-11
 * @copyright MIT License
 */

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <set>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "go2cpp/p2p/candidate.hpp"
#include "go2cpp/p2p/endpoint.hpp"
#include "go2cpp/p2p/stun_message.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "go2cpp/p2p/turn.hpp"
#include "a2_p2p_stress.hpp"   // 内部再次 include turn.hpp（验证 include guard）
#include "go2cpp/p2p/turn.hpp" // 显式二次包含：缺 #pragma once 会 class redefinition 编译失败
#include "test_support.hpp"

namespace {

using go2cpp::p2p::BuildBindingRequestWire;
using go2cpp::p2p::Candidate;
using go2cpp::p2p::CandidateType;
using go2cpp::p2p::CandidateTypePreference;
using go2cpp::p2p::ComputeCandidatePriority;
using go2cpp::p2p::EncodeStunType;
using go2cpp::p2p::Endpoint;
using go2cpp::p2p::EnumerateLocalAddresses;
using go2cpp::p2p::FinalizeCandidate;
using go2cpp::p2p::ParseStunMessage;
using go2cpp::p2p::ParseStunMessageView;
using go2cpp::p2p::RelayClient;
using go2cpp::p2p::RelayClientConfig;
using go2cpp::p2p::RelayServer;
using go2cpp::p2p::RelayServerConfig;
using go2cpp::p2p::SerializeStunMessage;
using go2cpp::p2p::SortCandidatesByPriority;
using go2cpp::p2p::StunAttributeView;
using go2cpp::p2p::StunClass;
using go2cpp::p2p::StunMessage;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;

/// UTF-8 bytes for the Chinese word "timeout" used in RelayClient errors.
constexpr char kTimeoutUtf8[] = "\xE8\xB6\x85\xE6\x97\xB6";

std::vector<std::string> SortedStrings(const std::vector<Endpoint>& endpoints) {
    std::vector<std::string> text;
    text.reserve(endpoints.size());
    for (const Endpoint& endpoint : endpoints) {
        text.push_back(endpoint.ToString());
    }
    std::sort(text.begin(), text.end());
    return text;
}

// ---------------------------------------------------------------------------
// 1. Local address enumeration.
// ---------------------------------------------------------------------------

/**
 * @brief Independent OS-level enumeration used to cross-check the module.
 *
 * The filtering rules intentionally mirror the documented contract of
 * EnumerateLocalAddresses: IFF_UP only, loopback optional, no unspecified
 * addresses, no link-local IPv6, deduplicated, IPv4 before IPv6.
 */
#if defined(_WIN32)
std::vector<Endpoint> SystemEnumerate(std::uint16_t port, bool include_loopback) {
    std::vector<Endpoint> ipv4;
    std::vector<Endpoint> ipv6;
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                        GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_FRIENDLY_NAME;
    ULONG size = 16U * 1024U;
    std::vector<std::uint8_t> storage(size);
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < 3; ++attempt) {
        rc = ::GetAdaptersAddresses(
            AF_UNSPEC, flags, nullptr,
            reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data()), &size);
        if (rc != ERROR_BUFFER_OVERFLOW) {
            break;
        }
        storage.resize(size);
    }
    if (rc != NO_ERROR) {
        return {};
    }
    for (const IP_ADAPTER_ADDRESSES* adapter =
             reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(storage.data());
         adapter != nullptr; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp) {
            continue;
        }
        const bool is_loopback = adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
        if (is_loopback && !include_loopback) {
            continue;
        }
        // Every usable adapter must expose a non-empty interface name.
        P2P_CHECK(adapter->AdapterName != nullptr);
        P2P_CHECK(adapter->AdapterName != nullptr && adapter->AdapterName[0] != '\0');
        for (const IP_ADAPTER_UNICAST_ADDRESS* unicast = adapter->FirstUnicastAddress;
             unicast != nullptr; unicast = unicast->Next) {
            const LPSOCKADDR address = unicast->Address.lpSockaddr;
            if (address == nullptr || unicast->Address.iSockaddrLength == 0) {
                continue;
            }
            const sa_family_t family = address->sa_family;
            if (family == AF_INET) {
                const auto* v4 = reinterpret_cast<const sockaddr_in*>(address);
                if (v4->sin_addr.s_addr == htonl(INADDR_ANY)) {
                    continue;
                }
                Endpoint endpoint = Endpoint::FromSockaddr(
                    address, static_cast<socklen_t>(unicast->Address.iSockaddrLength));
                if (!endpoint.valid()) {
                    continue;
                }
                const Endpoint with_port = endpoint.WithPort(port);
                if (std::find(ipv4.begin(), ipv4.end(), with_port) == ipv4.end()) {
                    ipv4.push_back(with_port);
                }
            } else if (family == AF_INET6) {
                const auto* v6 = reinterpret_cast<const sockaddr_in6*>(address);
                if (IN6_IS_ADDR_UNSPECIFIED(&v6->sin6_addr) ||
                    IN6_IS_ADDR_LINKLOCAL(&v6->sin6_addr)) {
                    continue;
                }
                Endpoint endpoint = Endpoint::FromSockaddr(
                    address, static_cast<socklen_t>(unicast->Address.iSockaddrLength));
                if (!endpoint.valid()) {
                    continue;
                }
                const Endpoint with_port = endpoint.WithPort(port);
                if (std::find(ipv6.begin(), ipv6.end(), with_port) == ipv6.end()) {
                    ipv6.push_back(with_port);
                }
            }
        }
    }
    std::vector<Endpoint> result;
    result.reserve(ipv4.size() + ipv6.size());
    result.insert(result.end(), ipv4.begin(), ipv4.end());
    result.insert(result.end(), ipv6.begin(), ipv6.end());
    return result;
}
#else
std::vector<Endpoint> SystemEnumerate(std::uint16_t port, bool include_loopback) {
    std::vector<Endpoint> ipv4;
    std::vector<Endpoint> ipv6;
    ifaddrs* interfaces = nullptr;
    if (::getifaddrs(&interfaces) != 0) {
        return {};
    }
    for (const ifaddrs* current = interfaces; current != nullptr; current = current->ifa_next) {
        if (current->ifa_addr == nullptr || current->ifa_name == nullptr) {
            continue;
        }
        // Every usable interface must expose a non-empty name.
        P2P_CHECK(current->ifa_name[0] != '\0');
        const unsigned int flags = static_cast<unsigned int>(current->ifa_flags);
        if ((flags & IFF_UP) == 0U) {
            continue;
        }
        const bool is_loopback = (flags & IFF_LOOPBACK) != 0U;
        if (is_loopback && !include_loopback) {
            continue;
        }
        const sa_family_t family = current->ifa_addr->sa_family;
        if (family == AF_INET) {
            const auto* address = reinterpret_cast<const sockaddr_in*>(current->ifa_addr);
            if (address->sin_addr.s_addr == htonl(INADDR_ANY)) {
                continue;
            }
            Endpoint endpoint = Endpoint::FromSockaddr(
                current->ifa_addr, static_cast<socklen_t>(sizeof(sockaddr_in)));
            if (!endpoint.valid()) {
                continue;
            }
            const Endpoint with_port = endpoint.WithPort(port);
            if (std::find(ipv4.begin(), ipv4.end(), with_port) == ipv4.end()) {
                ipv4.push_back(with_port);
            }
        } else if (family == AF_INET6) {
            const auto* address = reinterpret_cast<const sockaddr_in6*>(current->ifa_addr);
            if (IN6_IS_ADDR_UNSPECIFIED(&address->sin6_addr) ||
                IN6_IS_ADDR_LINKLOCAL(&address->sin6_addr)) {
                continue;
            }
            Endpoint endpoint = Endpoint::FromSockaddr(
                current->ifa_addr, static_cast<socklen_t>(sizeof(sockaddr_in6)));
            if (!endpoint.valid()) {
                continue;
            }
            const Endpoint with_port = endpoint.WithPort(port);
            if (std::find(ipv6.begin(), ipv6.end(), with_port) == ipv6.end()) {
                ipv6.push_back(with_port);
            }
        }
    }
    ::freeifaddrs(interfaces);
    std::vector<Endpoint> result;
    result.reserve(ipv4.size() + ipv6.size());
    result.insert(result.end(), ipv4.begin(), ipv4.end());
    result.insert(result.end(), ipv6.begin(), ipv6.end());
    return result;
}
#endif

void CheckEndpointShape(const std::vector<Endpoint>& endpoints, std::uint16_t port,
                        bool expect_loopback) {
    std::set<std::string> unique;
    bool seen_ipv6 = false;
    bool has_loopback = false;
    for (const Endpoint& endpoint : endpoints) {
        P2P_CHECK(endpoint.valid());
        P2P_CHECK(endpoint.port() == port);
        const std::string text = endpoint.ToString();
        P2P_CHECK(!text.empty());
        P2P_CHECK(text != "<invalid>");
        unique.insert(text);
        has_loopback = has_loopback || endpoint.IsLoopback();
        if (endpoint.IsIPv6()) {
            seen_ipv6 = true;
        } else if (endpoint.IsIPv4()) {
            // Contract: IPv4 addresses are listed before IPv6 addresses.
            P2P_CHECK(!seen_ipv6);
        } else {
            P2P_CHECK(false);
        }
    }
    // Contract: the result contains no duplicates.
    P2P_CHECK(unique.size() == endpoints.size());
    // Contract: loopback is present exactly when requested.
    P2P_CHECK(has_loopback == expect_loopback);
}

void TestEnumerationConsistency() {
    const std::vector<Endpoint> first = EnumerateLocalAddresses(0, true);
    const std::vector<Endpoint> second = EnumerateLocalAddresses(0, true);
    P2P_CHECK(SortedStrings(first) == SortedStrings(second));
    CheckEndpointShape(first, 0, true);
    CheckEndpointShape(EnumerateLocalAddresses(0, false), 0, false);
    CheckEndpointShape(EnumerateLocalAddresses(40123, true), 40123, true);
}

void TestEnumerationMatchesSystem() {
    constexpr std::uint16_t kPort = 40007;
    P2P_CHECK(SortedStrings(EnumerateLocalAddresses(kPort, true)) ==
              SortedStrings(SystemEnumerate(kPort, true)));
    P2P_CHECK(SortedStrings(EnumerateLocalAddresses(kPort, false)) ==
              SortedStrings(SystemEnumerate(kPort, false)));
}

// ---------------------------------------------------------------------------
// 2. STUN codec.
// ---------------------------------------------------------------------------

using Wire = std::vector<std::uint8_t>;

std::array<std::uint8_t, 12> MakeTransactionId() {
    return {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF, 0xFE, 0xDC, 0xBA, 0x98};
}

void AppendU16(Wire* wire, std::uint16_t value) {
    wire->push_back(static_cast<std::uint8_t>(value >> 8U));
    wire->push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

Wire MakeStunHeader(std::uint16_t type, std::uint16_t body_length,
                    const std::array<std::uint8_t, 12>& transaction_id) {
    Wire wire;
    AppendU16(&wire, type);
    AppendU16(&wire, body_length);
    wire.push_back(0x21);
    wire.push_back(0x12);
    wire.push_back(0xA4);
    wire.push_back(0x42);
    wire.insert(wire.end(), transaction_id.begin(), transaction_id.end());
    return wire;
}

bool ParseRejects(const Wire& wire) {
    std::string owning_error;
    std::string view_error;
    const bool owning_rejected =
        !ParseStunMessage(wire.data(), wire.size(), &owning_error).has_value();
    const bool view_rejected =
        !ParseStunMessageView(wire.data(), wire.size(), &view_error).has_value();
    return owning_rejected && view_rejected;
}

void TestStunMinimalMessage() {
    const auto transaction_id = MakeTransactionId();
    const Wire minimal = MakeStunHeader(
        go2cpp::p2p::EncodeStunType(go2cpp::p2p::kStunMethodBinding, StunClass::kRequest), 0,
        transaction_id);
    P2P_CHECK(minimal.size() == go2cpp::p2p::kStunHeaderSize);
    const auto parsed = ParseStunMessage(minimal.data(), minimal.size());
    P2P_CHECK(parsed.has_value());
    if (parsed.has_value()) {
        P2P_CHECK(parsed->method == go2cpp::p2p::kStunMethodBinding);
        P2P_CHECK(parsed->klass == StunClass::kRequest);
        P2P_CHECK(parsed->transaction_id == transaction_id);
        P2P_CHECK(parsed->attributes.empty());
    }
    // Zero-allocation builder must produce the same shape.
    std::array<std::uint8_t, 128> buffer{};
    std::array<std::uint8_t, 12> built_transaction_id{};
    const std::size_t written =
        go2cpp::p2p::BuildBindingRequestWire(buffer.data(), buffer.size(), &built_transaction_id);
    P2P_CHECK(written >= go2cpp::p2p::kStunHeaderSize);
    P2P_CHECK(written % 4U == 0U);
    const auto built = ParseStunMessage(buffer.data(), written);
    P2P_CHECK(built.has_value());
    if (built.has_value()) {
        P2P_CHECK(built->transaction_id == built_transaction_id);
        P2P_CHECK(built->klass == StunClass::kRequest);
        P2P_CHECK(built->Find(go2cpp::p2p::kStunAttributeSoftware) != nullptr);
    }
}

void TestStunRejectsMalformed() {
    const auto transaction_id = MakeTransactionId();
    const Wire minimal = MakeStunHeader(
        go2cpp::p2p::EncodeStunType(go2cpp::p2p::kStunMethodBinding, StunClass::kRequest), 0,
        transaction_id);
    // Every prefix shorter than the 20-byte header must be rejected.
    for (std::size_t length = 0; length < go2cpp::p2p::kStunHeaderSize; ++length) {
        const Wire truncated(minimal.begin(), minimal.begin() + static_cast<std::ptrdiff_t>(length));
        P2P_CHECK(ParseRejects(truncated));
    }
    // Every single-byte corruption of the magic cookie must be rejected.
    for (std::size_t offset = 4; offset < 8; ++offset) {
        Wire tampered = minimal;
        tampered[offset] = static_cast<std::uint8_t>(tampered[offset] ^ 0xFFU);
        P2P_CHECK(ParseRejects(tampered));
    }
    // Declared body length disagrees with the actual buffer.
    Wire declared_four = minimal;
    declared_four[2] = 0x00;
    declared_four[3] = 0x04;
    P2P_CHECK(ParseRejects(declared_four));
    Wire declared_zero = minimal;
    declared_zero.push_back(0x00);
    declared_zero.push_back(0x00);
    declared_zero.push_back(0x00);
    declared_zero.push_back(0x00);
    P2P_CHECK(ParseRejects(declared_zero));
    // Messages larger than the 65535-byte cap are rejected up front.
    Wire oversized(65536, 0);
    oversized[1] = 0x01;
    P2P_CHECK(ParseRejects(oversized));
}

void TestStunAttributeBoundaries() {
    const auto transaction_id = MakeTransactionId();
    const std::uint16_t request_type =
        go2cpp::p2p::EncodeStunType(go2cpp::p2p::kStunMethodBinding, StunClass::kRequest);

    // Attribute header truncated: 2 trailing bytes cannot hold a 4-byte TLV header.
    Wire header_cut = MakeStunHeader(request_type, 2, transaction_id);
    header_cut.push_back(0x80);
    header_cut.push_back(0x22);
    P2P_CHECK(ParseRejects(header_cut));

    // Attribute value truncated: TLV claims 8 bytes but only 4 remain.
    Wire value_cut = MakeStunHeader(request_type, 8, transaction_id);
    AppendU16(&value_cut, 0x8022);
    AppendU16(&value_cut, 8);
    value_cut.push_back('a');
    value_cut.push_back('b');
    value_cut.push_back('c');
    value_cut.push_back('d');
    P2P_CHECK(ParseRejects(value_cut));

    // Padding truncated: a 3-byte value needs one padding byte that is absent.
    Wire padding_cut = MakeStunHeader(request_type, 7, transaction_id);
    AppendU16(&padding_cut, 0x8022);
    AppendU16(&padding_cut, 3);
    padding_cut.push_back('a');
    padding_cut.push_back('b');
    padding_cut.push_back('c');
    P2P_CHECK(ParseRejects(padding_cut));

    // An attribute value above 65535 bytes cannot be added.
    StunMessage message;
    const std::vector<std::uint8_t> oversized_value(65536, 0x5A);
    P2P_CHECK(!message.AddAttribute(0x7FFE, oversized_value.data(), oversized_value.size()));

    // Serialization refuses bodies above 65515 bytes.
    StunMessage huge;
    go2cpp::p2p::StunAttribute first;
    first.type = go2cpp::p2p::kStunAttributeSoftware;
    first.value.assign(60000, 'x');
    go2cpp::p2p::StunAttribute second;
    second.type = go2cpp::p2p::kStunAttributeData;
    second.value.assign(60000, 'y');
    huge.attributes.push_back(first);
    huge.attributes.push_back(second);
    std::string serialize_error;
    P2P_CHECK(SerializeStunMessage(huge, &serialize_error).empty());
    P2P_CHECK(!serialize_error.empty());
}

void TestStunRoundTrip() {
    const auto transaction_id = MakeTransactionId();
    const Endpoint mapped_v4 = Endpoint::FromIPv4("203.0.113.7", 62000);
    const StunMessage success = StunMessage::MakeBindingSuccess(transaction_id, mapped_v4);
    const Wire wire = SerializeStunMessage(success);
    P2P_CHECK(!wire.empty());
    P2P_CHECK(wire.size() % 4U == 0U);
    const auto parsed = ParseStunMessage(wire.data(), wire.size());
    P2P_CHECK(parsed.has_value());
    if (parsed.has_value()) {
        P2P_CHECK(parsed->transaction_id == transaction_id);
        P2P_CHECK(parsed->klass == StunClass::kSuccessResponse);
        P2P_CHECK(parsed->GetMappedAddress().has_value());
        if (parsed->GetMappedAddress().has_value()) {
            P2P_CHECK(*parsed->GetMappedAddress() == mapped_v4);
        }
    }

    // Zero-copy view must agree with the owning parser.
    const auto view = ParseStunMessageView(wire.data(), wire.size());
    P2P_CHECK(view.has_value());
    if (view.has_value() && parsed.has_value()) {
        P2P_CHECK(view->method() == parsed->method);
        P2P_CHECK(view->klass() == parsed->klass);
        P2P_CHECK(std::memcmp(view->transaction_id(), parsed->transaction_id.data(), 12) == 0);
        const std::size_t count = view->attribute_count();
        P2P_CHECK(count == parsed->attributes.size());
        for (std::size_t index = 0; index < count; ++index) {
            StunAttributeView attribute;
            P2P_CHECK(view->attribute_at(index, &attribute));
            P2P_CHECK(attribute.type == parsed->attributes[index].type);
            P2P_CHECK(static_cast<std::size_t>(attribute.length) ==
                      parsed->attributes[index].value.size());
            if (attribute.length > 0) {
                P2P_CHECK(std::memcmp(attribute.value, parsed->attributes[index].value.data(),
                                      attribute.length) == 0);
            }
        }
    }

    // IPv6 XOR-MAPPED-ADDRESS round trip.
    const Endpoint mapped_v6 = Endpoint::FromIPv6("2001:db8::1", 5000);
    StunMessage v6_message = StunMessage::MakeBindingRequest();
    P2P_CHECK(v6_message.AddAddress(go2cpp::p2p::kStunAttributeXorMappedAddress, mapped_v6, true));
    const Wire v6_wire = SerializeStunMessage(v6_message);
    const auto v6_parsed = ParseStunMessage(v6_wire.data(), v6_wire.size());
    P2P_CHECK(v6_parsed.has_value());
    if (v6_parsed.has_value()) {
        const auto decoded =
            v6_parsed->GetAddress(go2cpp::p2p::kStunAttributeXorMappedAddress, true);
        P2P_CHECK(decoded.has_value());
        if (decoded.has_value()) {
            P2P_CHECK(*decoded == mapped_v6);
        }
    }

    // ERROR-CODE round trip.
    const StunMessage error = StunMessage::MakeBindingError(transaction_id, 420, "Unknown Attribute");
    const Wire error_wire = SerializeStunMessage(error);
    const auto error_parsed = ParseStunMessage(error_wire.data(), error_wire.size());
    P2P_CHECK(error_parsed.has_value());
    if (error_parsed.has_value()) {
        std::uint16_t code = 0;
        std::string reason;
        P2P_CHECK(error_parsed->GetErrorCode(&code, &reason));
        P2P_CHECK(code == 420);
        P2P_CHECK(reason == "Unknown Attribute");
    }

    // Unknown attributes are preserved instead of rejecting the message.
    StunMessage unknown_message = StunMessage::MakeBindingRequest();
    const std::uint8_t unknown_bytes[2] = {0xDE, 0xAD};
    P2P_CHECK(unknown_message.AddAttribute(0x7FFD, unknown_bytes, sizeof(unknown_bytes)));
    const Wire unknown_wire = SerializeStunMessage(unknown_message);
    const auto unknown_parsed = ParseStunMessage(unknown_wire.data(), unknown_wire.size());
    P2P_CHECK(unknown_parsed.has_value());
    if (unknown_parsed.has_value()) {
        const auto* attribute = unknown_parsed->Find(0x7FFD);
        P2P_CHECK(attribute != nullptr);
        if (attribute != nullptr) {
            P2P_CHECK(attribute->value.size() == sizeof(unknown_bytes));
            P2P_CHECK(std::memcmp(attribute->value.data(), unknown_bytes, sizeof(unknown_bytes)) == 0);
        }
    }
}

// ---------------------------------------------------------------------------
// 3. TURN relay lifecycle.
// ---------------------------------------------------------------------------

void TestTurnAllocateTimeout() {
    UdpTransportConfig sink_config;
    sink_config.bind_endpoint = Endpoint::Loopback(0);
    UdpTransport sink(sink_config);
    std::string error;
    P2P_CHECK_MSG(sink.Start(&error), error.c_str());
    if (!sink.started()) {
        return;
    }
    UdpTransportConfig client_config;
    client_config.bind_endpoint = Endpoint::Loopback(0);
    UdpTransport client_transport(client_config);
    P2P_CHECK_MSG(client_transport.Start(&error), error.c_str());
    if (!client_transport.started()) {
        return;
    }
    RelayClientConfig relay_config;
    relay_config.server = sink.LocalEndpoint();
    relay_config.request_timeout = std::chrono::milliseconds(50);
    relay_config.allocate_attempts = 1;
    relay_config.requested_lifetime_ms = 1000;
    RelayClient client(&client_transport, relay_config);
    P2P_CHECK(!client.allocated());
    P2P_CHECK(!client.relayed_endpoint().valid());
    P2P_CHECK(client.lifetime_ms() == 0);
    // Unallocated Refresh must fail cleanly instead of sending a request.
    std::string refresh_error;
    P2P_CHECK(!client.Refresh(&refresh_error));
    P2P_CHECK(!refresh_error.empty());

    const auto started = std::chrono::steady_clock::now();
    std::string allocate_error;
    const bool allocated = client.Allocate(&allocate_error);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    // The black-hole server never answers: Allocate must fail, not hang.
    P2P_CHECK(!allocated);
    P2P_CHECK(!client.allocated());
    P2P_CHECK(!allocate_error.empty());
    P2P_CHECK(allocate_error.find(kTimeoutUtf8) != std::string::npos);
    P2P_CHECK(elapsed < 1000);
}

void TestTurnRelayLifecycle() {
    RelayServerConfig server_config;
    server_config.bind_endpoint = Endpoint::Loopback(0);
    server_config.allocation_lifetime = std::chrono::milliseconds(5000);
    RelayServer server(server_config);
    std::string error;
    P2P_CHECK_MSG(server.Start(&error), error.c_str());
    if (!server.started()) {
        return;
    }
    UdpTransportConfig transport_config;
    transport_config.bind_endpoint = Endpoint::Loopback(0);
    UdpTransport transport(transport_config);
    P2P_CHECK_MSG(transport.Start(&error), error.c_str());
    if (!transport.started()) {
        server.Stop();
        return;
    }
    RelayClientConfig client_config;
    client_config.server = server.listen_endpoint();
    client_config.request_timeout = std::chrono::milliseconds(500);
    client_config.allocate_attempts = 2;
    client_config.requested_lifetime_ms = 5000;
    RelayClient client(&transport, client_config);
    P2P_CHECK_MSG(client.Allocate(&error), error.c_str());
    P2P_CHECK(client.allocated());
    P2P_CHECK(client.relayed_endpoint().valid());
    P2P_CHECK(client.relayed_endpoint().port() != 0);
    P2P_CHECK(client.lifetime_ms() > 0);
    client.Release();
    P2P_CHECK(!client.allocated());
    // A released client can allocate again (full lifecycle).
    P2P_CHECK_MSG(client.Allocate(&error), error.c_str());
    P2P_CHECK(client.allocated());
    client.Release();
    P2P_CHECK(!client.allocated());
    server.Stop();
    P2P_CHECK(!server.started());
}

// ---------------------------------------------------------------------------
// 4. Candidate priority.
// ---------------------------------------------------------------------------

std::uint32_t ExpectedPriority(CandidateType type, std::uint32_t local_pref,
                               std::uint8_t component) {
    const std::uint32_t clamped_local = std::min<std::uint32_t>(local_pref, 65535U);
    const std::uint32_t component_term = 256U - std::max<std::uint32_t>(component, 1U);
    return (CandidateTypePreference(type) << 24U) | (clamped_local << 8U) | component_term;
}

void TestCandidatePriorityFormula() {
    const CandidateType types[] = {CandidateType::kHost, CandidateType::kPrflx,
                                   CandidateType::kSrflx, CandidateType::kRelay};
    const std::uint32_t local_prefs[] = {0U, 1U, 65535U};
    const std::uint8_t components[] = {1U, 255U};
    for (CandidateType type : types) {
        for (std::uint32_t local_pref : local_prefs) {
            for (std::uint8_t component : components) {
                P2P_CHECK(ComputeCandidatePriority(type, local_pref, component) ==
                          ExpectedPriority(type, local_pref, component));
            }
        }
    }
    // Documented RFC 8445 type preferences.
    P2P_CHECK(CandidateTypePreference(CandidateType::kHost) == 126U);
    P2P_CHECK(CandidateTypePreference(CandidateType::kPrflx) == 110U);
    P2P_CHECK(CandidateTypePreference(CandidateType::kSrflx) == 100U);
    P2P_CHECK(CandidateTypePreference(CandidateType::kRelay) == 0U);
    // Exact literal for the default host candidate: 126*2^24 + 65535*2^8 + 255.
    P2P_CHECK(ComputeCandidatePriority(CandidateType::kHost, 65535U, 1U) == 2130706431U);
    P2P_CHECK(ComputeCandidatePriority(CandidateType::kSrflx, 65535U, 1U) == 1694498815U);
    P2P_CHECK(ComputeCandidatePriority(CandidateType::kRelay, 65535U, 1U) == 16777215U);
    // Out-of-range inputs are clamped by contract.
    P2P_CHECK(ComputeCandidatePriority(CandidateType::kHost, 100000U, 1U) ==
              ExpectedPriority(CandidateType::kHost, 65535U, 1U));
    P2P_CHECK(ComputeCandidatePriority(CandidateType::kHost, 0U, 0U) ==
              ExpectedPriority(CandidateType::kHost, 0U, 0U));
    // Type ordering: host > prflx > srflx > relay for equal local inputs.
    P2P_CHECK(ComputeCandidatePriority(CandidateType::kHost, 65535U, 1U) >
              ComputeCandidatePriority(CandidateType::kPrflx, 65535U, 1U));
    P2P_CHECK(ComputeCandidatePriority(CandidateType::kPrflx, 65535U, 1U) >
              ComputeCandidatePriority(CandidateType::kSrflx, 65535U, 1U));
    P2P_CHECK(ComputeCandidatePriority(CandidateType::kSrflx, 65535U, 1U) >
              ComputeCandidatePriority(CandidateType::kRelay, 65535U, 1U));
}

void TestCandidateOrdering() {
    std::vector<Candidate> candidates;
    for (CandidateType type : {CandidateType::kRelay, CandidateType::kSrflx,
                               CandidateType::kPrflx, CandidateType::kHost}) {
        Candidate candidate;
        candidate.type = type;
        candidate.endpoint = Endpoint::FromIPv4("192.0.2.1", 5000);
        candidate.base = Endpoint::FromIPv4("192.0.2.1", 5000);
        candidate.foundation = "cross001";
        FinalizeCandidate(&candidate, 65535);
        candidates.push_back(candidate);
    }
    SortCandidatesByPriority(&candidates);
    P2P_CHECK(candidates.size() == 4);
    if (candidates.size() == 4) {
        P2P_CHECK(candidates[0].type == CandidateType::kHost);
        P2P_CHECK(candidates[1].type == CandidateType::kPrflx);
        P2P_CHECK(candidates[2].type == CandidateType::kSrflx);
        P2P_CHECK(candidates[3].type == CandidateType::kRelay);
        P2P_CHECK(candidates[0].priority > candidates[1].priority);
        P2P_CHECK(candidates[1].priority > candidates[2].priority);
        P2P_CHECK(candidates[2].priority > candidates[3].priority);
    }
}

void TestCandidateWireRoundTrip() {
    Candidate candidate;
    candidate.type = CandidateType::kSrflx;
    candidate.endpoint = Endpoint::FromIPv4("203.0.113.7", 62000);
    candidate.base = Endpoint::FromIPv4("192.168.1.5", 5000);
    candidate.foundation = "91d0e4aa";
    candidate.priority = ComputeCandidatePriority(CandidateType::kSrflx, 65535U, 1U);
    candidate.component = 1;
    const std::string line = candidate.ToLine();
    P2P_CHECK(line.find("cand srflx ") == 0);
    const auto parsed = Candidate::Parse(line);
    P2P_CHECK(parsed.has_value());
    if (parsed.has_value()) {
        P2P_CHECK(parsed->type == candidate.type);
        P2P_CHECK(parsed->endpoint == candidate.endpoint);
        P2P_CHECK(parsed->base == candidate.base);
        P2P_CHECK(parsed->foundation == candidate.foundation);
        P2P_CHECK(parsed->priority == candidate.priority);
    }
}

}  // namespace

int main() {
    std::printf("=== P2P cross-platform tests ===\n");
    TestEnumerationConsistency();
    TestEnumerationMatchesSystem();
    TestStunMinimalMessage();
    TestStunRejectsMalformed();
    TestStunAttributeBoundaries();
    TestStunRoundTrip();
    TestTurnAllocateTimeout();
    TestTurnRelayLifecycle();
    TestCandidatePriorityFormula();
    TestCandidateOrdering();
    TestCandidateWireRoundTrip();
    // A2 测试增强：大数据量/随机压力/多场景/混合模拟（tests/p2p/a2_p2p_stress.hpp）。
    p2p_a2::RunAll();
    return p2p_test::Summary("test_p2p_cross");
}
