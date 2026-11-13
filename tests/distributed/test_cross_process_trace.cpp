/**
 * @file test_cross_process_trace.cpp
 * @brief Cross-process TraceContext propagation, ServiceRegistry consistency
 *        and coordinator snapshot persistence (including platform fsync rules).
 *
 * What this file adds on top of the existing distributed tests:
 *
 * - `test_trace.cpp` only propagates contexts inside one process. Here a child
 *   is spawned with fork/exec (/proc/self/exe) on POSIX or _spawnv on Win32,
 *   and the chain root -> hop1 -> hop2 -> hop3 is rebuilt across process
 *   boundaries. The child also proves that a fresh process starts with an
 *   empty thread-local context, so propagation must be explicit.
 * - A set of malformed traceparent headers is sent to child processes; each
 *   child must exit with the dedicated "rejected" code.
 * - `ServiceRegistry` is exercised for lookup ordering, idempotent duplicate
 *   registrations, owner replacement and concurrent registration under 8
 *   threads; the final view must equal the registered set exactly.
 * - Snapshot restore deliberately does NOT rebuild lease ownership. The test
 *   asserts that services/locks stay invisible after restore while the lease
 *   id and fencing-token watermarks strictly move forward.
 * - `CoordinatorOptions::snapshot_fsync` is a platform contract: POSIX fsyncs
 *   the file and the directory, Win32 has no directory fd and must return an
 *   explicit `kUnavailable` error instead of silently skipping durability.
 *   That error is asserted under `#if defined(_WIN32)`; the POSIX branch
 *   asserts the durable path succeeds and is reloadable.
 *
 * @author go2cpp contributors
 * @date 2026-11-11
 * @copyright MIT License
 */

#include "go2cpp/distributed/coordinator.hpp"
#include "go2cpp/distributed/registry.hpp"
#include "go2cpp/distributed/trace.hpp"

#include "distributed_test_support.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <process.h>
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;

using namespace go2cpp::distributed;
using namespace go2cpp::distributed::test;

/// Request-header key used by `InjectTrace` / `ExtractTrace`.
constexpr char kTraceHeaderKey[] = "g2c-traceparent";

int ProcessId() {
#if defined(_WIN32)
    return ::_getpid();
#else
    return static_cast<int>(::getpid());
#endif
}

std::string ReadFile(const fs::path &path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

bool WriteFile(const fs::path &path, const std::string &content) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        return false;
    }
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    return output.good();
}

/// Unique per-process, per-call temporary directory (ASCII path only).
fs::path MakeTempDir(const char *tag) {
    static std::atomic<std::uint64_t> counter{0};
    const auto stamp = std::chrono::duration_cast<std::chrono::microseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    const fs::path dir =
        fs::temp_directory_path() /
        ("go2cpp_" + std::string(tag) + "_" + std::to_string(ProcessId()) + "_" +
         std::to_string(stamp) + "_" + std::to_string(counter.fetch_add(1)));
    std::error_code error;
    fs::create_directories(dir, error);
    return dir;
}

/**
 * @brief Re-execute this very binary with `arguments` and wait for it.
 * @return child exit code; 125 = spawn failed, 126 = killed by a signal.
 */
int SpawnSelf(const std::vector<std::string> &arguments) {
#if defined(_WIN32)
    std::string executable(MAX_PATH + 1, '\0');
    const DWORD length = ::GetModuleFileNameA(
        nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length == 0 || static_cast<std::size_t>(length) >= executable.size()) {
        return 125;
    }
    executable.resize(length);
    std::vector<const char *> argv;
    argv.reserve(arguments.size() + 2);
    argv.push_back(executable.c_str());
    for (const std::string &argument : arguments) {
        argv.push_back(argument.c_str());
    }
    argv.push_back(nullptr);
    const intptr_t status = ::_spawnv(_P_WAIT, executable.c_str(), argv.data());
    if (status < 0) {
        return 125;
    }
    return static_cast<int>(status);
#else
    std::vector<std::string> owned = arguments;
    std::vector<char *> argv;
    argv.reserve(owned.size() + 2);
    argv.push_back(const_cast<char *>("/proc/self/exe"));
    for (std::string &argument : owned) {
        argv.push_back(argument.data());
    }
    argv.push_back(nullptr);
    const pid_t pid = ::fork();
    if (pid < 0) {
        return 125;
    }
    if (pid == 0) {
        ::execv("/proc/self/exe", argv.data());
        ::_exit(127);
    }
    int status = 0;
    if (::waitpid(pid, &status, 0) < 0) {
        return 125;
    }
    if (!WIFEXITED(status)) {
        return 126;
    }
    return WEXITSTATUS(status);
#endif
}

/**
 * @brief Child process: extract a header, derive one span, write the child
 *        header back to `out_path`.
 *
 * Exit codes are part of the test protocol (the parent asserts on them):
 *   0  child accepted the header and wrote the next hop;
 *   3  header rejected (expected when the parent passed a malformed one);
 *   4  a valid header arrived although the parent demanded rejection;
 *   16 a fresh process inherited a non-empty thread-local context.
 */
int RunTraceChild(const std::vector<std::string> &arguments) {
    // A freshly exec'd process must not inherit thread-local tracing state.
    if (CurrentTraceContext().IsValid()) {
        return 16;
    }
    if (arguments.size() < 5) {
        return 64;
    }
    const fs::path in_path = arguments[2];
    const fs::path out_path = arguments[3];
    const std::string mode = arguments[4];

    std::map<std::string, std::string> incoming;
    incoming[kTraceHeaderKey] = ReadFile(in_path);
    TraceContext context;
    if (!ExtractTrace(incoming, &context)) {
        return 3;
    }
    if (mode == "reject") {
        return 4;
    }
    if (context.span == context.parent) {
        return 5;  // a propagated span must never equal its parent
    }

    // thread-local scope must round trip inside the child.
    SetCurrentTraceContext(context);
    const bool same = CurrentTraceContext().trace == context.trace &&
                      CurrentTraceContext().span == context.span &&
                      CurrentTraceContext().parent == context.parent;
    if (!same) {
        return 6;
    }

    const TraceContext child = context.ChildSpan();
    if (!child.IsValid()) {
        return 7;
    }
    if (child.trace != context.trace) {
        return 8;
    }
    if (child.parent != context.span) {
        return 9;
    }
    if (child.span == context.span) {
        return 10;
    }

    // Re-inject and re-extract so the wire format is exercised in the child.
    std::map<std::string, std::string> outgoing;
    InjectTrace(outgoing, child);
    TraceContext reparsed;
    if (!ExtractTrace(outgoing, &reparsed)) {
        return 11;
    }
    if (reparsed.trace != child.trace || reparsed.span != child.span ||
        reparsed.parent != child.parent) {
        return 12;
    }
    if (!WriteFile(out_path, outgoing[kTraceHeaderKey])) {
        return 13;
    }
    ClearCurrentTraceContext();
    if (CurrentTraceContext().IsValid()) {
        return 14;
    }
    return 0;
}

ServiceRegistration MakeServiceRegistration(const std::string &service,
                                            const std::string &instance,
                                            const std::string &endpoint,
                                            const std::string &owner,
                                            Duration ttl = Duration(5000)) {
    ServiceRegistration registration;
    registration.service = service;
    registration.instance = instance;
    registration.endpoint = endpoint;
    registration.owner = owner;
    registration.ttl = ttl;
    return registration;
}

void TestCrossProcessTraceChain() {
    go2cpp_tests::announce("trace.cross_process_chain_three_hops");
    const fs::path dir = MakeTempDir("trace_chain");
    const TraceContext root = TraceContext::CreateRoot();
    GO2CPP_REQUIRE(root.IsValid());

    std::map<std::string, std::string> headers;
    InjectTrace(headers, root);
    GO2CPP_REQUIRE(headers.size() == 1);
    GO2CPP_REQUIRE(headers[kTraceHeaderKey] == root.ToHeader());

    fs::path current_in = dir / "hop0.in";
    GO2CPP_REQUIRE(WriteFile(current_in, headers[kTraceHeaderKey]));

    std::vector<TraceContext> hops;
    TraceContext previous = root;
    for (int hop = 0; hop < 3; ++hop) {
        const fs::path out = dir / ("hop" + std::to_string(hop) + ".out");
        GO2CPP_CHECK(SpawnSelf({"--trace-child", current_in.string(), out.string(),
                                "child"}) == 0);
        const std::string child_header = ReadFile(out);
        const TraceContext next = TraceContext::ParseHeader(child_header);
        GO2CPP_REQUIRE(next.IsValid());
        GO2CPP_CHECK(next.trace == root.trace);
        GO2CPP_CHECK(next.parent == previous.span);
        GO2CPP_CHECK(next.span != previous.span);
        for (const TraceContext &earlier : hops) {
            GO2CPP_CHECK(next.span != earlier.span);
        }
        hops.push_back(next);
        previous = next;
        current_in = out;  // the next child consumes the previous hop verbatim
    }
    GO2CPP_CHECK(hops.size() == 3);
    // The full wire header of the last hop still carries the original trace id.
    GO2CPP_CHECK(hops.back().trace.ToString() == root.trace.ToString());
    std::error_code error;
    fs::remove_all(dir, error);
}

void TestCrossProcessRejectsInvalidHeader() {
    go2cpp_tests::announce("trace.cross_process_rejects_malformed_headers");
    const fs::path dir = MakeTempDir("trace_reject");
    const TraceContext valid = TraceContext::CreateRoot();
    const std::string valid_header = valid.ToHeader();
    GO2CPP_REQUIRE(valid_header.size() == 72);

    std::vector<std::string> malformed;
    malformed.push_back("");                                            // empty
    malformed.push_back(valid_header.substr(0, 71));                   // too short
    malformed.push_back(valid_header + "0");                           // too long
    std::string wrong_version = valid_header;
    wrong_version[1] = '1';
    malformed.push_back(wrong_version);                                // version 01
    std::string wrong_flags = valid_header;
    wrong_flags[71] = '0';
    malformed.push_back(wrong_flags);                                  // not sampled
    std::string zero_trace = valid_header;
    zero_trace.replace(3, 32, std::string(32, '0'));
    malformed.push_back(zero_trace);                                   // all-zero trace
    std::string zero_span = valid_header;
    zero_span.replace(36, 16, std::string(16, '0'));
    malformed.push_back(zero_span);                                    // all-zero span
    std::string bad_hex = valid_header;
    bad_hex[40] = 'z';
    malformed.push_back(bad_hex);                                      // non-hex digit
    std::string bad_separator = valid_header;
    bad_separator[35] = '_';
    malformed.push_back(bad_separator);                                // wrong separator
    std::string upper_span = valid_header;
    upper_span.replace(36, 16, std::string(16, 'A'));
    malformed.push_back(upper_span);                                   // non-canonical span

    for (std::size_t index = 0; index < malformed.size(); ++index) {
        const fs::path in = dir / ("bad" + std::to_string(index) + ".in");
        const fs::path out = dir / ("bad" + std::to_string(index) + ".out");
        GO2CPP_REQUIRE(WriteFile(in, malformed[index]));
        const int code =
            SpawnSelf({"--trace-child", in.string(), out.string(), "reject"});
        GO2CPP_CHECK(code == 3);
        GO2CPP_CHECK(!fs::exists(out));  // rejected headers produce no next hop
    }

    // Control: the same child accepts a valid header and generates a hop.
    const fs::path good_in = dir / "good.in";
    const fs::path good_out = dir / "good.out";
    GO2CPP_REQUIRE(WriteFile(good_in, valid_header));
    GO2CPP_CHECK(SpawnSelf({"--trace-child", good_in.string(), good_out.string(),
                            "child"}) == 0);
    GO2CPP_CHECK(fs::exists(good_out));
    // ... and rejects it when the parent demands rejection (exit code 4).
    GO2CPP_CHECK(SpawnSelf({"--trace-child", good_in.string(),
                            (dir / "should_not_exist.out").string(), "reject"}) == 4);
    std::error_code error;
    fs::remove_all(dir, error);
}

void TestServiceRegistryConsistency() {
    go2cpp_tests::announce("registry.lookup_and_duplicate_consistency");
    Coordinator coordinator(MakeOptions());
    ServiceRegistryOptions options;
    options.auto_renew = false;  // no heartbeat threads: deterministic view
    options.default_ttl = Duration(5000);
    ServiceRegistry registry(coordinator, options);

    constexpr int kServices = 4;
    constexpr int kPerService = 8;
    std::vector<Registration> registrations;
    std::vector<LeaseId> lease_ids;
    for (int service = 0; service < kServices; ++service) {
        for (int instance = 0; instance < kPerService; ++instance) {
            const std::string name = "svc-" + std::to_string(service);
            const std::string id = "inst-" + std::to_string(service) + "-" +
                                   std::to_string(instance);
            const std::string endpoint =
                "10.0." + std::to_string(service) + ":" + std::to_string(9000 + instance);
            auto result = registry.Register(name, id, endpoint);
            GO2CPP_REQUIRE(result.ok());
            GO2CPP_CHECK(result.value.valid());
            GO2CPP_CHECK(result.value.lease() != kInvalidLease);
            lease_ids.push_back(result.value.lease());
            registrations.push_back(std::move(result.value));
        }
    }
    GO2CPP_CHECK(coordinator.Stats().instances == kServices * kPerService);
    for (int service = 0; service < kServices; ++service) {
        const std::string name = "svc-" + std::to_string(service);
        const std::vector<ServiceInstance> instances = registry.Lookup(name);
        GO2CPP_REQUIRE(instances.size() == kPerService);
        for (std::size_t index = 0; index < instances.size(); ++index) {
            GO2CPP_CHECK(instances[index].service == name);
            GO2CPP_CHECK(!instances[index].instance.empty());
            GO2CPP_CHECK(!instances[index].endpoint.empty());
            if (index > 0) {
                GO2CPP_CHECK(instances[index - 1].instance < instances[index].instance);
            }
        }
        // Get() must return the exact instance shown by Lookup().
        for (const ServiceInstance &instance : instances) {
            const auto direct = registry.Get(name, instance.instance);
            GO2CPP_REQUIRE(direct.has_value());
            GO2CPP_CHECK(direct->endpoint == instance.endpoint);
            GO2CPP_CHECK(direct->owner == instance.owner);
            GO2CPP_CHECK(direct->lease == instance.lease);
        }
    }
    const std::vector<std::string> services = registry.Services();
    GO2CPP_REQUIRE(services.size() == kServices);
    for (std::size_t index = 0; index < services.size(); ++index) {
        if (index > 0) {
            GO2CPP_CHECK(services[index - 1] < services[index]);
        }
    }

    // Same registry (same owner): duplicate registration is idempotent, the
    // lease id stays and only the endpoint is refreshed.
    const std::string target_service = "svc-0";
    const std::string target_instance = "inst-0-0";
    const LeaseId original_lease = registrations.front().lease();
    auto duplicate = registry.Register(target_service, target_instance, "10.9.9.9:1");
    GO2CPP_REQUIRE(duplicate.ok());
    GO2CPP_CHECK(duplicate.value.lease() == original_lease);
    auto refreshed = registry.Get(target_service, target_instance);
    GO2CPP_REQUIRE(refreshed.has_value());
    GO2CPP_CHECK(refreshed->endpoint == "10.9.9.9:1");

    // Different owner: the coordinator reclaims the old lease and the new lease
    // id must strictly increase. `ServiceRegistry` uses the instance id as the
    // owner, so a second registry cannot express this - drive the coordinator.
    auto replaced = coordinator.RegisterService(
        MakeServiceRegistration(target_service, target_instance, "10.8.8.8:2",
                                "node-other"));
    GO2CPP_REQUIRE(replaced.ok());
    GO2CPP_CHECK(replaced.value.id > original_lease);
    auto after_replace = registry.Get(target_service, target_instance);
    GO2CPP_REQUIRE(after_replace.has_value());
    GO2CPP_CHECK(after_replace->endpoint == "10.8.8.8:2");

    // Releasing the live owner removes it from discovery immediately.
    GO2CPP_REQUIRE(coordinator.ReleaseLease(replaced.value.id, "node-other").ok());
    GO2CPP_CHECK(!registry.Get(target_service, target_instance).has_value());
    GO2CPP_CHECK(registry.Lookup(target_service).size() == kPerService - 1);
    GO2CPP_CHECK(registry.Services().size() == kServices);  // still has instances

    // Stopping every registration removes the service name entirely.
    for (Registration &registration : registrations) {
        registration.Stop();
    }
    GO2CPP_CHECK(registry.Lookup("svc-1").empty());
    GO2CPP_CHECK(registry.Services().empty());
    GO2CPP_CHECK(coordinator.Stats().instances == 0);
}

void TestServiceRegistryConcurrentConsistency() {
    go2cpp_tests::announce("registry.concurrent_registration_consistency");
    Coordinator coordinator(MakeOptions());
    ServiceRegistryOptions options;
    options.auto_renew = false;
    options.default_ttl = Duration(10000);
    ServiceRegistry registry(coordinator, options);

    constexpr int kThreads = 8;
    constexpr int kPerThread = 16;
    constexpr int kTotal = kThreads * kPerThread;
    std::vector<std::unique_ptr<Registration>> slots(static_cast<std::size_t>(kTotal));
    std::atomic<int> failures{0};
    std::atomic<bool> start{false};
    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int thread_index = 0; thread_index < kThreads; ++thread_index) {
        threads.emplace_back([&, thread_index] {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (int index = 0; index < kPerThread; ++index) {
                auto result = registry.Register(
                    "svc-concurrent",
                    "inst-" + std::to_string(thread_index) + "-" + std::to_string(index),
                    "10.1." + std::to_string(thread_index) + ":" +
                        std::to_string(7000 + index));
                if (!result.ok()) {
                    failures.fetch_add(1);
                    continue;
                }
                slots[static_cast<std::size_t>(thread_index * kPerThread + index)] =
                    std::make_unique<Registration>(std::move(result.value));
            }
        });
    }
    start.store(true, std::memory_order_release);

    // While the writers run, every observed view must stay sorted and unique.
    bool sorted_views = true;
    for (int round = 0; round < 100; ++round) {
        const std::vector<ServiceInstance> instances =
            registry.Lookup("svc-concurrent");
        for (std::size_t index = 1; index < instances.size(); ++index) {
            if (!(instances[index - 1].instance < instances[index].instance)) {
                sorted_views = false;
            }
        }
        for (const ServiceInstance &instance : instances) {
            if (instance.service != "svc-concurrent") {
                sorted_views = false;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (std::thread &thread : threads) {
        thread.join();
    }
    GO2CPP_CHECK(failures.load() == 0);
    GO2CPP_CHECK(sorted_views);
    const std::vector<ServiceInstance> instances = registry.Lookup("svc-concurrent");
    GO2CPP_REQUIRE(instances.size() == static_cast<std::size_t>(kTotal));
    std::set<std::string> unique;
    for (const ServiceInstance &instance : instances) {
        unique.insert(instance.instance);
    }
    GO2CPP_CHECK(unique.size() == instances.size());
    for (std::size_t index = 1; index < instances.size(); ++index) {
        GO2CPP_CHECK(instances[index - 1].instance < instances[index].instance);
    }
    GO2CPP_CHECK(coordinator.Stats().instances == static_cast<std::size_t>(kTotal));
    // Every endpoint registered by the writers is discoverable byte-exactly.
    for (int thread_index = 0; thread_index < kThreads; ++thread_index) {
        for (int index = 0; index < kPerThread; ++index) {
            const std::string id =
                "inst-" + std::to_string(thread_index) + "-" + std::to_string(index);
            const auto found = registry.Get("svc-concurrent", id);
            GO2CPP_CHECK(found.has_value());
            GO2CPP_CHECK(found->endpoint == "10.1." + std::to_string(thread_index) +
                                                  ":" + std::to_string(7000 + index));
        }
    }
    for (std::unique_ptr<Registration> &slot : slots) {
        GO2CPP_REQUIRE(slot != nullptr);
        slot->Stop();
    }
    GO2CPP_CHECK(registry.Lookup("svc-concurrent").empty());
}

void TestSnapshotRestoreConsistency() {
    go2cpp_tests::announce("coordinator.snapshot_restore_watermarks");
    const fs::path dir = MakeTempDir("snapshot_restore");
    const fs::path snapshot_path = dir / "state.snap";
    CoordinatorOptions options = MakeOptions();
    options.snapshot_path = snapshot_path.string();
    options.snapshot_fsync = false;    // directory fsync is exercised separately
    options.snapshot_on_write = false;  // one explicit snapshot, deterministic file

    Coordinator first(options);
    const ServiceRegistration registration =
        MakeServiceRegistration("order-api", "10.0.0.1:9000", "10.0.0.1:9000",
                                "node-a");
    auto first_lease = first.RegisterService(registration);
    GO2CPP_REQUIRE(first_lease.ok());
    auto first_lock = first.AcquireLock("orders/1", "node-a", Duration(5000));
    GO2CPP_REQUIRE(first_lock.ok());
    auto second_lock = first.AcquireLock("orders/2", "node-b", Duration(5000));
    GO2CPP_REQUIRE(second_lock.ok());
    const std::uint64_t fencing_watermark = second_lock.value.fencing;
    GO2CPP_REQUIRE(first.Snapshot().ok());
    GO2CPP_REQUIRE(fs::exists(snapshot_path));
    GO2CPP_CHECK(fs::file_size(snapshot_path) > 0);

    Coordinator second(options);
    GO2CPP_CHECK(second.healthy());
    // Restore merges id watermarks only; leases are never re-granted.
    GO2CPP_CHECK(second.LookupService("order-api").empty());
    GO2CPP_CHECK(second.ListServices().empty());
    GO2CPP_CHECK(second.ListLocks().empty());
    auto second_lease = second.RegisterService(registration);
    GO2CPP_REQUIRE(second_lease.ok());
    GO2CPP_CHECK(second_lease.value.id > first_lease.value.id);
    auto third_lock = second.AcquireLock("orders/1", "node-c", Duration(5000));
    GO2CPP_REQUIRE(third_lock.ok());
    GO2CPP_CHECK(third_lock.value.fencing > fencing_watermark);
    // The live coordinator still owns its own view: snapshots are not shared
    // memory, so a restore on another instance must not mutate the first one.
    GO2CPP_CHECK(first.LookupService("order-api").size() == 1);
    GO2CPP_CHECK(first.QueryLock("orders/1").has_value());
    GO2CPP_REQUIRE(second.Snapshot().ok());

    // Third generation continues from the second snapshot's watermarks: the
    // same key must now receive a token above the second generation's token
    // (tokens are per key, so another key would start from its own sequence).
    Coordinator third(options);
    GO2CPP_REQUIRE(third.healthy());
    auto fourth_lock = third.AcquireLock("orders/1", "node-d", Duration(5000));
    GO2CPP_REQUIRE(fourth_lock.ok());
    GO2CPP_CHECK(fourth_lock.value.fencing > third_lock.value.fencing);
    auto third_lease = third.RegisterService(
        MakeServiceRegistration("order-api", "10.0.0.2:9000", "10.0.0.2:9000",
                                "node-e"));
    GO2CPP_REQUIRE(third_lease.ok());
    GO2CPP_CHECK(third_lease.value.id > second_lease.value.id);

    std::error_code error;
    fs::remove_all(dir, error);
}

/**
 * @brief Windows 快照必须按二进制往返：载荷中的 0x0A 不能被 CRT 文本模式
 *        展开成 CRLF。
 *
 * ## 为什么这条用例是确定性的
 * 快照的 CRC 与各字段偏移都按逻辑字节数计算。Windows 的 `::open` 若不带
 * `O_BINARY`，CRT 默认 `_O_TEXT` 会把写入的 0x0A 变成 "\r\n"；重新加载时
 * `stat` 报告的 size 比实际读到的字节数多，`ReadWholeFile` 触发 short read，
 * `Restore()` 失败 → `healthy() == false`（上层断言 abort，即 0xC0000409）。
 *
 * fencing 令牌按大端 u64 序列化：同一把锁连续获取 10 次后令牌恰好是
 * `00...00 0A`，于是**每份**快照都含有 0x0A。修复前该用例必然失败（与 CRC
 * 的随机字节无关），修复后必须加载成功。
 */
void TestSnapshotBinaryRoundTripWithLfByte() {
    go2cpp_tests::announce("coordinator.snapshot_binary_round_trip_lf_byte");
    const fs::path dir = MakeTempDir("snapshot_lf");
    CoordinatorOptions options = MakeOptions();
    options.snapshot_path = (dir / "state.snap").string();
    options.snapshot_on_write = false;  // 单次显式快照，磁盘内容可预测
    options.snapshot_fsync = false;     // Windows 无目录 fsync，见下一条用例

    Coordinator writer(options);
    constexpr std::uint64_t kAcquires = 10;  // fencing 令牌 == 0x0A
    std::uint64_t last_fencing = 0;
    for (std::uint64_t attempt = 0; attempt < kAcquires; ++attempt) {
        auto lock = writer.AcquireLock("orders/lf", "node-lf", Duration(5000));
        GO2CPP_REQUIRE(lock.ok());
        last_fencing = lock.value.fencing;
        GO2CPP_REQUIRE(writer.ReleaseLease(lock.value.id, "node-lf").ok());
    }
    GO2CPP_CHECK(last_fencing == kAcquires);
    GO2CPP_REQUIRE(writer.Snapshot().ok());

    // 前提校验：磁盘上的快照确实含 0x0A，否则本用例失去意义。
    const std::string blob = ReadFile(options.snapshot_path);
    GO2CPP_CHECK(blob.find(static_cast<char>(0x0A)) != std::string::npos);

    Coordinator restored(options);
    GO2CPP_CHECK(restored.healthy());
    if (!restored.healthy()) {
        std::fprintf(stderr, "[diag] snapshot restore failed: %s\n",
                     restored.load_error().c_str());
    }
    std::error_code error;
    fs::remove_all(dir, error);
}

void TestSnapshotFsyncPlatformSemantics() {
    go2cpp_tests::announce("coordinator.snapshot_fsync_platform_contract");
    const fs::path dir = MakeTempDir("snapshot_fsync");
    CoordinatorOptions options = MakeOptions();
    options.snapshot_path = (dir / "fsync.snap").string();
    options.snapshot_on_write = true;
    options.snapshot_fsync = true;
    const ServiceRegistration registration =
        MakeServiceRegistration("billing", "10.2.0.1:7000", "10.2.0.1:7000",
                                "node-x");

#if defined(_WIN32)
    // Win32 has no directory fd: fsync=true must fail loudly, never silently
    // downgrade durability. snapshot_on_write makes the very first write fail.
    Coordinator coordinator(options);
    const auto registered = coordinator.RegisterService(registration);
    GO2CPP_CHECK(!registered.ok());
    GO2CPP_CHECK(registered.status == Status::kUnavailable);
    GO2CPP_CHECK(registered.message.find("Windows") != std::string::npos);
    const auto snapshot = coordinator.Snapshot();
    GO2CPP_CHECK(!snapshot.ok());
    GO2CPP_CHECK(snapshot.status == Status::kUnavailable);
    GO2CPP_CHECK(snapshot.message.find("Windows") != std::string::npos);
    GO2CPP_CHECK(!coordinator.persist_error().empty());

    // Explicit opt-out is the documented way to accept the limitation.
    CoordinatorOptions relaxed = options;
    relaxed.snapshot_fsync = false;
    Coordinator accepted(relaxed);
    const auto accepted_registration = accepted.RegisterService(registration);
    GO2CPP_REQUIRE(accepted_registration.ok());
    GO2CPP_CHECK(accepted.Snapshot().ok());
    GO2CPP_CHECK(fs::exists(relaxed.snapshot_path));
#else
    // POSIX: file fsync + rename + directory fsync all succeed and produce a
    // snapshot that a fresh coordinator accepts.
    Coordinator coordinator(options);
    const auto registered = coordinator.RegisterService(registration);
    GO2CPP_REQUIRE(registered.ok());
    GO2CPP_CHECK(coordinator.Snapshot().ok());
    GO2CPP_REQUIRE(fs::exists(options.snapshot_path));
    GO2CPP_CHECK(fs::file_size(options.snapshot_path) > 0);

    Coordinator after_fsync(options);
    GO2CPP_CHECK(after_fsync.healthy());
    GO2CPP_CHECK(after_fsync.LookupService("billing").empty());

    // fsync=false must still produce an independently loadable snapshot.
    CoordinatorOptions relaxed = options;
    relaxed.snapshot_fsync = false;
    relaxed.snapshot_path = (dir / "nofsync.snap").string();
    Coordinator relaxed_coordinator(relaxed);
    const auto relaxed_registration = relaxed_coordinator.RegisterService(registration);
    GO2CPP_REQUIRE(relaxed_registration.ok());
    GO2CPP_CHECK(relaxed_coordinator.Snapshot().ok());
    GO2CPP_REQUIRE(fs::exists(relaxed.snapshot_path));
    GO2CPP_CHECK(fs::file_size(relaxed.snapshot_path) > 0);
    Coordinator relaxed_restored(relaxed);
    GO2CPP_CHECK(relaxed_restored.healthy());

    // Both snapshots are complete, distinct files with the expected magic.
    const std::string durable = ReadFile(options.snapshot_path);
    const std::string quick = ReadFile(relaxed.snapshot_path);
    GO2CPP_CHECK(durable.size() > 16);
    GO2CPP_CHECK(quick.size() > 16);
    GO2CPP_CHECK(durable.compare(0, 8, "G2CSNP01") == 0);
    GO2CPP_CHECK(quick.compare(0, 8, "G2CSNP01") == 0);
#endif

    std::error_code error;
    fs::remove_all(dir, error);
}

}  // namespace

int main(int argc, char **argv) {
    const std::vector<std::string> arguments(argv, argv + argc);
    if (arguments.size() >= 2 && arguments[1] == "--trace-child") {
        return RunTraceChild(arguments);
    }
#if defined(_WIN32)
    go2cpp_tests::announce("distributed.cross_process_trace (platform: Win32)");
#else
    go2cpp_tests::announce("distributed.cross_process_trace (platform: POSIX)");
#endif

    TestCrossProcessTraceChain();
    TestCrossProcessRejectsInvalidHeader();
    TestServiceRegistryConsistency();
    TestServiceRegistryConcurrentConsistency();
    TestSnapshotRestoreConsistency();
    TestSnapshotBinaryRoundTripWithLfByte();
    TestSnapshotFsyncPlatformSemantics();

    const int failures = go2cpp_tests::g_failures.load();
    if (failures != 0) {
        std::fprintf(stderr, "distributed_cross_process_trace_test: %d checks failed\n",
                     failures);
        return 1;
    }
    std::printf("distributed_cross_process_trace_test: all cases passed\n");
    return 0;
}
