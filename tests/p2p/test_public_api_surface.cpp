/**
 * @file test_public_api_surface.cpp
 * @brief Direct-call coverage for public p2p APIs that the older suites reach
 *        only indirectly (or not at all). ASCII only; independent main().
 */

#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>
#include <utility>

#include "go2cpp/p2p/ice_pair.hpp"
#include "go2cpp/p2p/p2p_channel.hpp"
#include "go2cpp/p2p/stun_client.hpp"
#include "go2cpp/p2p/stun_message.hpp"
#include "go2cpp/p2p/tcp_punch.hpp"
#include "go2cpp/p2p/transport.hpp"
#include "go2cpp/p2p/turn.hpp"
#include "go2cpp/p2p/turn_rfc.hpp"

namespace {

// Difference record #16: UdpTransport must keep the full socket handle
// width. On Windows SOCKET is 64-bit; returning/storing int would
// truncate it. The static_assert fails to compile if handle() narrows.
static_assert(
    std::is_same<decltype(std::declval<const go2cpp::p2p::UdpTransport&>().handle()),
                 ::SocketHandle>::value,
    "UdpTransport::handle() must expose the full SocketHandle width");

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL: %s\n", what);
    }
}

using go2cpp::p2p::Endpoint;
using go2cpp::p2p::IceNominationDecision;
using go2cpp::p2p::IceNominationMode;
using go2cpp::p2p::IcePairController;
using go2cpp::p2p::P2PChannel;
using go2cpp::p2p::P2PConfig;
using go2cpp::p2p::P2PState;
using go2cpp::p2p::RelayClient;
using go2cpp::p2p::RelayClientConfig;
using go2cpp::p2p::StunClient;
using go2cpp::p2p::StunMessageView;
using go2cpp::p2p::TcpPuncher;
using go2cpp::p2p::TurnClient;
using go2cpp::p2p::TurnClientConfig;
using go2cpp::p2p::UdpTransport;
using go2cpp::p2p::UdpTransportConfig;

/// Owns one loopback UDP transport used by the client getter checks.
struct LoopbackTransport {
    UdpTransportConfig config;
    UdpTransport transport;

    LoopbackTransport() : transport(MakeConfig()) {}

    static UdpTransportConfig MakeConfig() {
        UdpTransportConfig cfg;
        cfg.bind_endpoint = Endpoint::Loopback(0);
        return cfg;
    }

    bool Start() {
        std::string error;
        const bool ok = transport.Start(&error);
        if (!ok) {
            std::printf("transport start failed: %s\n", error.c_str());
        }
        return ok;
    }
};

}  // namespace


// Difference record #16: the handle survives Start/Stop and round-trips
// through ToNative() without narrowing (Windows: 64-bit SOCKET).
void TestUdpTransportHandleWidth() {
    go2cpp::p2p::UdpTransportConfig config;
    config.bind_endpoint = Endpoint::Loopback(0);
    go2cpp::p2p::UdpTransport transport(config);
    Check(transport.handle() == ::kInvalidSocket,
          "UdpTransport::handle() invalid before Start");
    std::string error;
    const bool started = transport.Start(&error);
    Check(started, "UdpTransport::Start succeeds for handle-width check");
    if (started) {
        Check(::IsValidSocket(transport.handle()),
              "UdpTransport::handle() valid after Start");
        Check(transport.started(), "UdpTransport::started() true after Start");
        const auto native = ::ToNative(transport.handle());
        Check(static_cast<::SocketHandle>(native) ==
                  transport.handle(),
              "UdpTransport::handle() round-trips through ToNative");
        transport.Stop();
        Check(!transport.started(), "UdpTransport::started() false after Stop");
        Check(transport.handle() == ::kInvalidSocket,
              "UdpTransport::handle() invalid after Stop");
    } else {
        std::printf("UdpTransport::Start error: %s\n", error.c_str());
    }
}
int main() {
    // 1) StunMessageView default state: invalid, no attributes.
    {
        StunMessageView view;
        Check(!view.valid(), "default StunMessageView is invalid");
        Check(view.attribute_count() == 0, "default StunMessageView has no attributes");
        Check(view.transaction_id() == nullptr, "default view has no transaction id");
    }

    LoopbackTransport loopback;
    const bool transport_ok = loopback.Start();
    Check(transport_ok, "loopback UdpTransport::Start succeeds");

    if (transport_ok) {
        // 2) StunClient::set_server() is the only public mutator; verify round-trip.
        StunClient stun(&loopback.transport, Endpoint::Loopback(3478));
        Check(stun.server() == Endpoint::Loopback(3478), "StunClient ctor stores server");
        stun.set_server(Endpoint::Loopback(5349));
        Check(stun.server() == Endpoint::Loopback(5349), "StunClient::set_server updates server");

        // 3) RelayClient counters start at zero and allocated() is false.
        RelayClient relay(&loopback.transport, RelayClientConfig{});
        Check(!relay.allocated(), "fresh RelayClient is not allocated");
        Check(relay.bytes_sent() == 0, "RelayClient bytes_sent starts at 0");
        Check(relay.bytes_received() == 0, "RelayClient bytes_received starts at 0");
        Check(relay.packets_sent() == 0, "RelayClient packets_sent starts at 0");
        Check(relay.packets_received() == 0, "RelayClient packets_received starts at 0");

        // 4) TurnClient getters before Allocate(): invalid mapped endpoint, zero counters.
        TurnClient turn(&loopback.transport, TurnClientConfig{});
        Check(!turn.mapped_endpoint().valid(), "TurnClient mapped_endpoint invalid before Allocate");
        Check(turn.packets_sent() == 0, "TurnClient packets_sent starts at 0");
        Check(turn.packets_received() == 0, "TurnClient packets_received starts at 0");
    }

    // 5) IcePairController nomination mode accessors (default + setter round-trip).
    {
        IcePairController ice;
        Check(ice.nomination_mode() == IceNominationMode::kAggressive,
              "default nomination mode is aggressive");
        ice.SetNominationMode(IceNominationMode::kRegular);
        Check(ice.nomination_mode() == IceNominationMode::kRegular,
              "SetNominationMode updates nomination_mode");
        const auto event = ice.EvaluateNomination(0);
        Check(event.decision == IceNominationDecision::kNone,
              "no pairs -> EvaluateNomination returns kNone");
    }

    // 6) P2PChannel::EvaluateIceSwitchover() on an idle channel is a safe no-op.
    {
        P2PConfig config;
        config.bind_endpoint = Endpoint::Loopback(0);
        P2PChannel channel(config);
        Check(channel.state() == P2PState::kIdle, "new P2PChannel starts idle");
        Check(!channel.EvaluateIceSwitchover(), "idle channel has no switchover");
        Check(channel.CandidatePairs().empty(), "idle channel has no candidate pairs");
        channel.Close();
        Check(channel.state() == P2PState::kClosed, "Close publishes kClosed");
        Check(!channel.EvaluateIceSwitchover(), "closed channel has no switchover");
    }

    // 7) TcpPuncher accessors right after Bind(): local valid, remote invalid, disconnected.
    {
        std::string error;
        auto puncher = TcpPuncher::Bind(Endpoint::Loopback(0), &error);
        Check(puncher != nullptr, "TcpPuncher::Bind succeeds on loopback");
        if (puncher != nullptr) {
            Check(puncher->local_endpoint().valid(), "bound puncher has local endpoint");
            Check(!puncher->connected(), "bound puncher is not connected");
            Check(!puncher->remote_endpoint().valid(), "bound puncher has no remote endpoint");
        } else {
            std::printf("TcpPuncher::Bind error: %s\n", error.c_str());
        }
    }

    TestUdpTransportHandleWidth();

    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
