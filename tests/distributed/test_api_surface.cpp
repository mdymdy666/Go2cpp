// distributed public API surface coverage test.
// Standalone main: exercises public accessors that the scenario/unit tests do
// not call directly (options/snapshot_path/instance/info/leader_id/epoch/
// active_connections/host/LastError/persistent/LeaseSession detail state).
// Pure ASCII, no external test framework.

#include "go2cpp/distributed/coordinator.hpp"
#include "go2cpp/distributed/election.hpp"
#include "go2cpp/distributed/lease_session.hpp"
#include "go2cpp/distributed/lock.hpp"
#include "go2cpp/distributed/metadata_store.hpp"
#include "go2cpp/distributed/node_id.hpp"
#include "go2cpp/distributed/registry.hpp"
#include "go2cpp/distributed/trace.hpp"
#include "go2cpp/distributed/transport.hpp"

#include <chrono>
#include <cstdio>
#include <string>

using namespace go2cpp::distributed;
using namespace std::chrono_literals;

namespace {

int g_failures = 0;

void Check(bool condition, const char *expression, const char *file, int line) {
    if (condition) {
        return;
    }
    ++g_failures;
    std::printf("FAIL %s:%d: %s\n", file, line, expression);
}

#define CHECK(expr) Check((expr), #expr, __FILE__, __LINE__)

} // namespace

int main() {
    // ---- CoordinatorOptions / Coordinator accessors ----
    Coordinator coordinator;
    CHECK(coordinator.options().min_ttl == 10ms);
    CHECK(coordinator.options().max_ttl == 600000ms);
    CHECK(coordinator.options().start_sweeper);
    CHECK(coordinator.snapshot_path().empty());
    CHECK(coordinator.healthy());
    CHECK(coordinator.running());

    // ---- ServiceRegistryOptions / Registration::instance ----
    ServiceRegistry registry(coordinator);
    CHECK(registry.options().default_ttl == 3000ms);
    CHECK(registry.options().auto_renew);

    auto registration = registry.Register("api", "pod-1", "127.0.0.1:9000");
    CHECK(registration.ok());
    if (registration.ok()) {
        CHECK(registration.value.valid());
        CHECK(registration.value.owner().find("pod-1#") == 0);
        const ServiceInstance instance = registration.value.instance();
        CHECK(instance.service == "api");
        CHECK(instance.instance == "pod-1");
        CHECK(instance.endpoint == "127.0.0.1:9000");
        CHECK(instance.lease == registration.value.lease());
    }

    // ---- DistributedLock: key() / info() ----
    DistributedLock locks(coordinator);
    auto handle = locks.Acquire("job:42", "worker-1", 2000ms);
    CHECK(handle.ok());
    if (handle.ok()) {
        CHECK(handle.value.key() == "job:42");
        CHECK(handle.value.owner() == "worker-1");
        CHECK(handle.value.fencing_token() > 0);
        const LockInfo info = handle.value.info();
        CHECK(info.key == "job:42");
        CHECK(info.owner == "worker-1");
        CHECK(info.fencing == handle.value.fencing_token());
        CHECK(info.held);
        CHECK(info.lease == handle.value.lease());
        handle.value.Release();
        CHECK(!handle.value.valid());
    }

    // ---- LeaderElection: node() / election() / leader_id() / epoch() ----
    LeaderElection election(coordinator);
    auto candidate = election.Join("primary", "node-a", 2000ms);
    CHECK(candidate.ok());
    if (candidate.ok()) {
        CHECK(candidate.value.node() == "node-a");
        CHECK(candidate.value.election() == "primary");
        CHECK(candidate.value.Refresh().ok());
        CHECK(candidate.value.leader_id() == "node-a");
        CHECK(candidate.value.epoch() >= 1);
        CHECK(candidate.value.is_leader());
        CHECK(candidate.value.lease() != kInvalidLease);
        candidate.value.Leave();
        CHECK(!candidate.value.valid());
    }

    // ---- MetadataStore: persistent() / LastError() ----
    auto store = MetadataStore::OpenMemory();
    CHECK(store.ok());
    if (store.ok()) {
        CHECK(!store.value->persistent());
        CHECK(store.value->LastError().empty());
        CHECK(store.value->Sync());
        CHECK(store.value->GetStats().recover_records == 0);
    }

    // ---- CoordinatorServer: options() / active_connections() ----
    CoordinatorServerOptions server_options;
    server_options.host = "127.0.0.1";
    server_options.port = 0;
    CoordinatorServer server(coordinator, server_options);
    CHECK(server.options().host == "127.0.0.1");
    CHECK(server.active_connections() == 0);
    CHECK(server.Start().ok());
    CHECK(server.active_connections() == 0);
    CHECK(server.port() != 0);

    // ---- CoordinatorClient: host() ----
    CoordinatorClient client("127.0.0.1", server.port());
    CHECK(client.host() == "127.0.0.1");
    CHECK(client.port() == server.port());
    CHECK(!client.connected());
    server.Stop();

    // ---- default-constructed handles (public constructors) ----
    Registration empty_registration;
    CHECK(!empty_registration.valid());
    CHECK(empty_registration.owner().empty());
    LockHandle empty_lock;
    CHECK(!empty_lock.valid());
    CHECK(empty_lock.key().empty());
    Candidate empty_candidate;
    CHECK(!empty_candidate.valid());
    CHECK(empty_candidate.node().empty());
    NodeId empty_node;
    CHECK(!empty_node.IsValid());
    CHECK(empty_node.ToString() == std::string(32, '0'));

    // ---- detail::LeaseSession state accessors ----
    {
        int lost_calls = 0;
        detail::LeaseSession session(
            1000ms, 100ms,
            [] { return Result<LeaseView>::Success(LeaseView{}); },
            nullptr);
        CHECK(!session.started());
        CHECK(!session.stopped());
        CHECK(session.ttl() == 1000ms);
        session.Start(false);
        CHECK(session.started());
        CHECK(!session.stopped());
        CHECK(session.alive());
        session.SetLostCallback([&lost_calls] { ++lost_calls; });
        session.MarkLost("test");
        CHECK(session.lost());
        CHECK(lost_calls == 1);
        session.MarkLost("again");
        CHECK(lost_calls == 1);
        session.Stop();
        CHECK(session.stopped());
        CHECK(!session.alive());
    }

    // ---- TraceId/SpanId text round-trip (covers Parse/ToString pair) ----
    const TraceId trace = TraceId::FromParts(0x0123456789ABCDEFULL, 0xFEDCBA9876543210ULL);
    CHECK(trace.ToString() == "0123456789abcdeffedcba9876543210");
    CHECK(TraceId::Parse(trace.ToString()).high() == trace.high());
    CHECK(TraceId::Parse(trace.ToString()).low() == trace.low());

    std::printf("distributed_api_surface: %s (%d failures)\n", g_failures == 0 ? "PASS" : "FAIL",
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
