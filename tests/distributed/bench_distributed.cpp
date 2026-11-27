/**
 * @file bench_distributed.cpp
 * @brief 分布式原语基准：单线程延迟、多线程锁竞争、查找规模、清扫开销、TCP 往返。
 *
 * 只构建、不注册 ctest（`cmake/Go2CppDistributed.cmake` 的注释说明了原因：
 * 计时噪声不应进入回归门禁）。用：
 *   ./go2cpp_distributed_bench
 * 输出每项 ns/op 与 p50/p95/p99，机器/负载条件写在报告里。
 *
 * D10-R3（2026-11-28）低负载采集入口（不传参数时行为与 round2 一致）：
 *   --only=<case>   只跑一个用例，每个用例自建对象，便于独立进程做冷/热对照；
 *   --warmup=<n>    每个用例测量前固定预热 n 次（本轮 20000）。
 * 用例名：register_release_service / renew_lease / acquire_release_lock /
 *   lookup_10_instances / lookup_100_instances / lookup_1000_instances /
 *   query_election_2_nodes / tcp_register_release / tcp_renew /
 *   tcp_lookup_2001_instances / tcp_acquire_release / sweep_20000_expired /
 *   contended_lock（后四个与 contended 仅支持整跑或单跑，不做预热）。
 */

#include "go2cpp/distributed/coordinator.hpp"
#include "go2cpp/distributed/election.hpp"
#include "go2cpp/distributed/lock.hpp"
#include "go2cpp/distributed/registry.hpp"
#include "go2cpp/distributed/transport.hpp"

#include "test_support.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace go2cpp::distributed;
using Clock = std::chrono::steady_clock;

struct Summary {
    std::size_t samples{0};
    double mean_ns{0};
    double p50_ns{0};
    double p95_ns{0};
    double p99_ns{0};
    double ops_per_second{0};
};

Summary Summarize(std::vector<double> samples, double wall_seconds) {
    Summary summary;
    if (samples.empty()) {
        return summary;
    }
    summary.samples = samples.size();
    std::sort(samples.begin(), samples.end());
    double total = 0;
    for (const double sample : samples) {
        total += sample;
    }
    summary.mean_ns = total / static_cast<double>(samples.size());
    const auto percentile = [&samples](double fraction) {
        const std::size_t index = static_cast<std::size_t>(
            fraction * static_cast<double>(samples.size() - 1));
        return samples[index];
    };
    summary.p50_ns = percentile(0.50);
    summary.p95_ns = percentile(0.95);
    summary.p99_ns = percentile(0.99);
    summary.ops_per_second = wall_seconds > 0
                                 ? static_cast<double>(samples.size()) / wall_seconds
                                 : 0;
    return summary;
}

template <typename Fn>
Summary Measure(int iterations, Fn &&fn) {
    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(iterations));
    const auto started = Clock::now();
    for (int index = 0; index < iterations; ++index) {
        const auto begin = Clock::now();
        fn(index);
        const auto end = Clock::now();
        samples.push_back(std::chrono::duration<double, std::nano>(end - begin).count());
    }
    const double wall =
        std::chrono::duration<double>(Clock::now() - started).count();
    return Summarize(std::move(samples), wall);
}

void Print(const char *name, const Summary &summary) {
    std::printf("%-34s mean %9.1f ns  p50 %9.1f  p95 %9.1f  p99 %9.1f  %10.0f ops/s\n",
                name, summary.mean_ns, summary.p50_ns, summary.p95_ns, summary.p99_ns,
                summary.ops_per_second);
    // D10 采集口径：p50 跨轮 CV + p99 分布；固定迭代数一并落盘便于审计。
    std::printf("RESULT distributed %s n=%zu mean_ns=%.3f p50_ns=%.3f p95_ns=%.3f "
                "p99_ns=%.3f\n",
                name, summary.samples, summary.mean_ns, summary.p50_ns, summary.p95_ns,
                summary.p99_ns);
    std::fflush(stdout);
}

// 预热与测量共用同一批对象；预热次数由命令行给定（本轮固定 20000）。
template <typename Fn>
void MeasureCase(const char *name, int iterations, int warmup, Fn &&fn) {
    for (int index = 0; index < warmup; ++index) {
        fn(index);
    }
    Print(name, Measure(iterations, fn));
}

CoordinatorOptions FastOptions() {
    CoordinatorOptions options;
    options.sweep_interval = std::chrono::milliseconds(10);
    return options;
}

void RunRegister(int warmup) {
    Coordinator coordinator(FastOptions());
    ServiceRegistration registration;
    registration.service = "bench-register";
    registration.owner = "bench-node";
    registration.ttl = std::chrono::seconds(10);
    // 同 owner 重复注册相同 instance 会走「幂等续约」捷径，测不到新建租约路径；
    // 预热与测量共用一个自增序号，保证每次都是全新 instance 名。
    int sequence = 0;
    MeasureCase("register_release_service", 20000, warmup, [&](int) {
        registration.instance = "inst-" + std::to_string(sequence++);
        const auto result = coordinator.RegisterService(registration);
        if (result.ok()) {
            (void)coordinator.ReleaseLease(result.value.id, registration.owner);
        }
    });
}

void RunRenew(int warmup) {
    Coordinator coordinator(FastOptions());
    ServiceRegistration registration;
    registration.service = "bench-renew";
    registration.instance = "renew";
    registration.owner = "bench-node";
    registration.ttl = std::chrono::seconds(10);
    const auto seeded = coordinator.RegisterService(registration);
    GO2CPP_REQUIRE(seeded.ok());
    const LeaseId lease = seeded.value.id;
    MeasureCase("renew_lease", 20000, warmup,
                [&](int) { (void)coordinator.RenewLease(lease, registration.owner); });
}

void RunAcquire(int warmup) {
    Coordinator coordinator(FastOptions());
    DistributedLock locks(coordinator);
    LockOptions manual;
    manual.auto_renew = false;
    MeasureCase("acquire_release_lock", 10000, warmup, [&](int) {
        auto acquired = locks.Acquire("bench-lock", "bench", std::chrono::seconds(10), manual);
        GO2CPP_CHECK(acquired.ok());
        if (acquired.ok()) {
            acquired.value.Release();
        }
    });
}

void RunLookup(int instances, int warmup) {
    // 独立的查找规模用例：10/100/1000 个实例，互不污染。
    Coordinator lookup_coordinator(FastOptions());
    ServiceRegistry lookup_registry(lookup_coordinator);
    std::vector<Registration> handles;
    handles.reserve(static_cast<std::size_t>(instances));
    for (int index = 0; index < instances; ++index) {
        auto result = lookup_registry.Register("scale", "inst-" + std::to_string(index),
                                               "10.0.0.1:9000",
                                               std::chrono::seconds(30));
        GO2CPP_REQUIRE(result.ok());
        handles.push_back(std::move(result.value));
    }
    char name[64];
    std::snprintf(name, sizeof(name), "lookup_%d_instances", instances);
    MeasureCase(name, 2000, warmup,
                [&](int) { (void)lookup_registry.Lookup("scale"); });
}

void RunElection(int warmup) {
    Coordinator coordinator(FastOptions());
    LeaderElection election(coordinator);
    auto first_candidate = election.Join("bench-election", "node-a", std::chrono::seconds(10));
    auto second_candidate = election.Join("bench-election", "node-b", std::chrono::seconds(10));
    GO2CPP_REQUIRE(first_candidate.ok() && second_candidate.ok());
    MeasureCase("query_election_2_nodes", 10000, warmup,
                [&](int) { (void)election.State("bench-election"); });
}

struct TcpFixture {
    TcpFixture() : coordinator(FastOptions()), server(coordinator) {
        GO2CPP_REQUIRE(server.Start().ok());
        client = std::make_unique<CoordinatorClient>("127.0.0.1", server.port());
        GO2CPP_REQUIRE(client->Connect().ok());
    }
    ~TcpFixture() {
        if (client) {
            client->Close();
        }
        server.Stop();
    }
    TcpFixture(const TcpFixture &) = delete;
    TcpFixture &operator=(const TcpFixture &) = delete;

    Coordinator coordinator;
    CoordinatorServer server;
    std::unique_ptr<CoordinatorClient> client;
};

void RunTcpRegister(int warmup) {
    TcpFixture fixture;
    int sequence = 0;
    MeasureCase("tcp_register_release", 2000, warmup, [&](int) {
        ServiceRegistration registration;
        registration.service = "remote-reg";
        registration.instance = "remote-" + std::to_string(sequence++);
        registration.endpoint = "10.0.0.1:9000";
        registration.owner = "bench";
        registration.ttl = std::chrono::seconds(30);
        const auto registered = fixture.client->RegisterService(registration);
        if (registered.ok()) {
            (void)fixture.client->ReleaseLease(registered.value.id, registration.owner);
        }
    });
}

void RunTcpRenew(int warmup) {
    TcpFixture fixture;
    ServiceRegistry registry(*fixture.client);
    auto registration = registry.Register("remote", "renew-me", "10.0.0.1:9000",
                                          std::chrono::seconds(30));
    GO2CPP_REQUIRE(registration.ok());
    MeasureCase("tcp_renew", 2000, warmup,
                [&](int) { (void)registration.value.Renew(); });
}

void RunTcpLookup(int warmup) {
    TcpFixture fixture;
    ServiceRegistry registry(*fixture.client);
    // 查找规模：服务端 2000 个实例，客户端每次取全量快照。
    for (int index = 0; index < 2000; ++index) {
        ServiceRegistration extra;
        extra.service = "remote";
        extra.instance = "bulk-" + std::to_string(index);
        extra.endpoint = "10.0.0.1:9000";
        extra.owner = "bench";
        extra.ttl = std::chrono::seconds(60);
        GO2CPP_REQUIRE(fixture.client->RegisterService(extra).ok());
    }
    MeasureCase("tcp_lookup_2001_instances", 2000, warmup,
                [&](int) { (void)registry.Lookup("remote"); });
}

void RunTcpAcquire(int warmup) {
    TcpFixture fixture;
    DistributedLock locks(*fixture.client);
    LockOptions manual;
    manual.auto_renew = false;
    MeasureCase("tcp_acquire_release", 2000, warmup, [&](int) {
        auto acquired = locks.Acquire("remote-lock", "bench", std::chrono::seconds(30), manual);
        if (acquired.ok()) {
            acquired.value.Release();
        }
    });
}

void BenchSweep() {
    CoordinatorOptions options;
    options.sweep_interval = std::chrono::milliseconds(1000);
    options.min_ttl = std::chrono::milliseconds(10);
    options.max_ttl = std::chrono::seconds(60);
    Coordinator coordinator(options);
    constexpr int kLeases = 20000;
    for (int index = 0; index < kLeases; ++index) {
        ServiceRegistration registration;
        registration.service = "sweep";
        registration.instance = "inst-" + std::to_string(index);
        registration.owner = "bench";
        registration.ttl = std::chrono::milliseconds(20);
        GO2CPP_REQUIRE(coordinator.RegisterService(registration).ok());
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    const auto begin = Clock::now();
    const std::size_t swept = coordinator.SweepExpired();
    const auto end = Clock::now();
    const double milliseconds =
        std::chrono::duration<double, std::milli>(end - begin).count();
    std::printf("%-34s swept %zu leases in %.2f ms (%.1f ns/lease)\n", "sweep_20000_expired",
                swept, milliseconds, milliseconds * 1e6 / static_cast<double>(kLeases));
}

void BenchContendedLock() {
    for (const int threads_count : {1, 2, 4, 8, 16}) {
        CoordinatorOptions options;
        options.sweep_interval = std::chrono::milliseconds(100);
        Coordinator coordinator(options);
        DistributedLock locks(coordinator);
        LockOptions manual;
        manual.auto_renew = false;
        constexpr int kPerThread = 2000;
        std::atomic<int> completed{0};
        std::atomic<int> errors{0};
        std::atomic<bool> start{false};
        std::vector<std::thread> threads;
        threads.reserve(static_cast<std::size_t>(threads_count));
        const auto wall_begin = Clock::now();
        std::vector<std::vector<double>> latencies(static_cast<std::size_t>(threads_count));
        for (int worker = 0; worker < threads_count; ++worker) {
            latencies[static_cast<std::size_t>(worker)].reserve(kPerThread);
            threads.emplace_back([&, worker] {
                while (!start.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                int done = 0;
                int attempts = 0;
                while (done < kPerThread && attempts < kPerThread * 100000) {
                    ++attempts;
                    const auto begin = Clock::now();
                    auto acquired = locks.Acquire("contended", "w" + std::to_string(worker),
                                                  std::chrono::seconds(10), manual);
                    if (!acquired.ok()) {
                        if (acquired.status != Status::kConflict) {
                            errors.fetch_add(1);
                            return;
                        }
                        std::this_thread::yield();
                        continue;
                    }
                    const auto end = Clock::now();
                    latencies[static_cast<std::size_t>(worker)].push_back(
                        std::chrono::duration<double, std::nano>(end - begin).count());
                    acquired.value.Release();
                    ++done;
                    completed.fetch_add(1, std::memory_order_relaxed);
                }
                if (done < kPerThread) {
                    errors.fetch_add(1);
                }
            });
        }
        start.store(true, std::memory_order_release);
        for (std::thread &thread : threads) {
            thread.join();
        }
        const double wall =
            std::chrono::duration<double>(Clock::now() - wall_begin).count();
        std::vector<double> all;
        for (auto &latency : latencies) {
            all.insert(all.end(), latency.begin(), latency.end());
        }
        const Summary summary = Summarize(std::move(all), wall);
        char name[64];
        std::snprintf(name, sizeof(name), "contended_lock_%d_threads", threads_count);
        Print(name, summary);
        GO2CPP_CHECK(errors.load() == 0);
        GO2CPP_CHECK(completed.load() == threads_count * kPerThread);
    }
}

} // namespace

int main(int argc, char **argv) {
    std::string only = "all";
    int warmup = 0;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument.rfind("--only=", 0) == 0) {
            only = argument.substr(7);
        } else if (argument.rfind("--warmup=", 0) == 0) {
            warmup = std::stoi(argument.substr(9));
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", argument.c_str());
            return 2;
        }
    }
    std::printf("== go2cpp distributed benchmark (only=%s warmup=%d) ==\n", only.c_str(),
                warmup);
    const auto run = [&](const char *name, auto &&fn) {
        if (only == "all" || only == name) {
            fn();
        }
    };
    run("register_release_service", [&] { RunRegister(warmup); });
    run("renew_lease", [&] { RunRenew(warmup); });
    run("acquire_release_lock", [&] { RunAcquire(warmup); });
    run("lookup_10_instances", [&] { RunLookup(10, warmup); });
    run("lookup_100_instances", [&] { RunLookup(100, warmup); });
    run("lookup_1000_instances", [&] { RunLookup(1000, warmup); });
    run("query_election_2_nodes", [&] { RunElection(warmup); });
    run("sweep_20000_expired", [&] { BenchSweep(); });
    run("contended_lock", [&] { BenchContendedLock(); });
    run("tcp_register_release", [&] { RunTcpRegister(warmup); });
    run("tcp_renew", [&] { RunTcpRenew(warmup); });
    run("tcp_lookup_2001_instances", [&] { RunTcpLookup(warmup); });
    run("tcp_acquire_release", [&] { RunTcpAcquire(warmup); });
    std::printf("== done ==\n");
    return go2cpp_tests::g_failures.load() == 0 ? 0 : 1;
}
