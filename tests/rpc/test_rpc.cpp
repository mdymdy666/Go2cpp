/**
 * @file test_rpc.cpp
 * @brief RPC 端到端验收测试：基本调用/错误/超时/取消（含非流式取消传播）/
 *        有界队列/并发/1e6 延迟/断连。
 *
 * @details 测试规模可用环境变量调整（默认按任务要求取满）：
 * - `RPC_ITERATIONS`：单次调用延迟样本数（默认 1e6）；
 * - `RPC_CONCURRENT_TOTAL`：并发调用总次数（默认 1e5）；
 * - `RPC_CONCURRENT_CLIENTS`：并发客户端数（默认 8）。
 *
 * @author go2cpp contributors
 * @date 2026-11-01
 * @copyright MIT License
 */

#include "rpc_test_support.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace rpctest {

/// @brief 取消/队列测试服务：`WaitCancel` 轮询 `CallContext::done()`，
///        `Block` 阻塞在门上直到测试放行。两个方法共用一个服务是为了避开
///        `GO2CPP_RPC_SERVICE` 对单方法可变参数的空展开。
class ProbeService {
   public:
    /// @brief 最多等 500ms；首次观察到取消时记录 steady 时间（微秒）。
    Status WaitCancel(rpc::CallContext& context, const UserId& id) {
        (void)id;
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (std::chrono::steady_clock::now() < deadline) {
            if (context.done()) {
                m_observed_us.store(NowMicros(), std::memory_order_release);
                return Status(StatusCode::kCancelled, "observed cancel");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return Status(StatusCode::kDeadlineExceeded, "cancel not observed");
    }

    /// @brief 进入后阻塞，放行后把 id 写回 out（保证响应载荷非空）。
    Status Block(const UserId& id, UserId* out) {
        if (out == nullptr) {
            return Status(StatusCode::kInternal, "null out");
        }
        *out = id;
        m_entered.fetch_add(1, std::memory_order_acq_rel);
        std::unique_lock<std::mutex> lock(m_mutex);
        m_cv.wait(lock, [this]() { return m_released; });
        return Status::Ok();
    }

    /// @brief 首次观察到取消的时间（微秒，0 表示未观察到）。
    double observed_us() const { return m_observed_us.load(std::memory_order_acquire); }

    /// @brief 已进入 Block handler 的次数。
    std::int64_t entered() const { return m_entered.load(std::memory_order_acquire); }

    /// @brief 放行所有阻塞的 handler。
    void Release() {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_released = true;
        }
        m_cv.notify_all();
    }

   private:
    std::atomic<double> m_observed_us{0.0};  ///< 观察到取消的时间。
    std::mutex m_mutex;                      ///< 保护 m_released。
    std::condition_variable m_cv;            ///< 放行通知。
    bool m_released = false;                 ///< 是否已放行。
    std::atomic<std::int64_t> m_entered{0};  ///< 进入次数。
};

GO2CPP_RPC_SERVICE(ProbeService, WaitCancel, Block)

/// @brief Nested echo service: field-by-field args/result mapping check.
class NestedService {
   public:
    /// @brief Echo the nested message unchanged.
    Status Echo(const NestedOuter& request, NestedOuter* out) {
        if (out == nullptr) {
            return Status(StatusCode::kInternal, "null out");
        }
        *out = request;
        m_calls.fetch_add(1, std::memory_order_relaxed);
        return Status::Ok();
    }

    /// @brief No-arg method: checks the zero-length args round-trip.
    Status Noop() { return Status::Ok(); }

    /// @brief Number of handled calls.
    std::int64_t calls() const { return m_calls.load(std::memory_order_relaxed); }

   private:
    std::atomic<std::int64_t> m_calls{0};  ///< Call counter.
};

// Keep two methods: a single one trips the empty variadic macro warning
// (-Wpedantic + -Werror).
GO2CPP_RPC_SERVICE(NestedService, Echo, Noop)

}  // namespace rpctest

namespace {

using namespace go2cpp;
using namespace rpctest;

// ---------------------------------------------------------------------------
// 基本调用：覆盖值返回 / out 参数 / 仅状态 / void / 多参数 / 字符串 / 字节 / 大载荷
// ---------------------------------------------------------------------------

void TestBasicCalls(const std::string& address) {
    Announce("call: basic types");
    rpc::Client client(address);
    RPC_CHECK(client.connected());

    const User user = client.Call<User>("User.Get", UserId{7});
    RPC_CHECK_EQ(user.id, static_cast<std::int64_t>(7));
    RPC_CHECK_EQ(user.name, std::string("user-7"));
    RPC_CHECK_EQ(user.level, static_cast<std::int32_t>(7));

    User created;
    RPC_CHECK(client.TryCall("User.Create", &created, CreateRequest{"carol", 5}).ok());
    RPC_CHECK_EQ(created.name, std::string("carol"));
    RPC_CHECK_EQ(created.level, static_cast<std::int32_t>(5));
    RPC_CHECK(created.id > 0);

    RPC_CHECK(client.CallStatus("User.Remove", UserId{1}).ok());
    RPC_CHECK(client.CallStatus("User.Remove", UserId{0}).code ==
              rpc::StatusCode::kNotFound);
    RPC_CHECK(client.CallStatus("User.Touch", UserId{2}).ok());

    std::int64_t sum = 0;
    RPC_CHECK(client.TryCall("User.Add", &sum, static_cast<std::int64_t>(20),
                             static_cast<std::int64_t>(22))
                  .ok());
    RPC_CHECK_EQ(sum, static_cast<std::int64_t>(42));

    std::string echoed;
    RPC_CHECK(client.TryCall("User.EchoString", &echoed, std::string("hello rpc")).ok());
    RPC_CHECK_EQ(echoed, std::string("hello rpc"));

    const std::vector<std::uint8_t> bytes{0, 1, 2, 127, 128, 255};
    std::vector<std::uint8_t> echoed_bytes;
    RPC_CHECK(client.TryCall("User.EchoBytes", &echoed_bytes, bytes).ok());
    RPC_CHECK(echoed_bytes == bytes);

    // 1 MiB 大载荷：验证帧上限内的最大规格与序列化拷贝路径。
    std::vector<std::uint8_t> big;
    RPC_CHECK(client.TryCall("User.Big", &big, BigRequest{1024 * 1024, 0x5a}).ok());
    RPC_CHECK_EQ(big.size(), static_cast<std::size_t>(1024 * 1024));
    RPC_CHECK(!big.empty() && big.front() == 0x5a && big.back() == 0x5a);

    // 3 MiB：贴近默认 4 MiB 单帧上限，覆盖多段 send/recv 与长度前缀边界。
    std::vector<std::uint8_t> huge;
    RPC_CHECK(client.TryCall("User.Big", &huge, BigRequest{3 * 1024 * 1024, 0x33}).ok());
    RPC_CHECK_EQ(huge.size(), static_cast<std::size_t>(3) * 1024 * 1024);
    RPC_CHECK(!huge.empty() && huge.front() == 0x33 && huge.back() == 0x33);

    const CounterSnapshot snapshot = client.Call<CounterSnapshot>("User.Snapshot");
    RPC_CHECK(snapshot.calls > 0);
    RPC_CHECK(snapshot.touches >= 1);

    // 便捷重载：失败抛 RpcError，且状态码可程序化判断。
    bool threw = false;
    try {
        (void)client.Call<User>("User.Missing", UserId{1});
    } catch (const rpc::RpcError& error) {
        threw = true;
        RPC_CHECK(error.status().code == rpc::StatusCode::kNotFound);
    }
    RPC_CHECK(threw);

    RPC_CHECK(client.Ping().ok());
    RPC_CHECK(client.connected());
}

// ---------------------------------------------------------------------------
// 错误路径
// ---------------------------------------------------------------------------

void TestErrorPaths(const std::string& address) {
    Announce("call: error paths");
    rpc::Client client(address);

    // 业务错误文本原样透传。
    const rpc::Status failed = client.CallStatus("User.Fail", UserId{1});
    RPC_CHECK(failed.code == rpc::StatusCode::kPermissionDenied);
    RPC_CHECK_EQ(failed.message, std::string("permission denied"));

    // 未注册的方法/服务。
    RPC_CHECK(client.CallStatus("User.NoSuchMethod").code == rpc::StatusCode::kNotFound);
    RPC_CHECK(client.CallStatus("NoSuchService.Get").code == rpc::StatusCode::kNotFound);

    // 流式方法被当成普通调用：服务端拒绝。
    RPC_CHECK(client.CallStatus("User.Watch", WatchRequest{1, 0}).code ==
              rpc::StatusCode::kInvalidArgument);

    // 普通方法被当成流打开：服务端用 StreamEnd 拒绝，客户端 Next 返回错误。
    auto invalid = client.OpenStream("User.Get", UserId{1});
    ChatMessage unused_message;
    rpc::Status stream_status;
    RPC_CHECK(!invalid.Next(&unused_message, &stream_status,
                            std::chrono::milliseconds(2000)));
    RPC_CHECK(stream_status.code == rpc::StatusCode::kInvalidArgument);

    // 参数非法（空名字）由 handler 返回 INVALID_ARGUMENT。
    User ignored;
    RPC_CHECK(client.TryCall("User.Create", &ignored, CreateRequest{"", 0}).code ==
              rpc::StatusCode::kInvalidArgument);

    // 非法 endpoint：构造后 connected() == false，调用返回 INVALID_ARGUMENT。
    rpc::Client bad_client("not-an-endpoint");
    RPC_CHECK(!bad_client.connected());
    RPC_CHECK(bad_client.CallStatus("User.Get", UserId{1}).code ==
              rpc::StatusCode::kInvalidArgument);
}

// ---------------------------------------------------------------------------
// 超时
// ---------------------------------------------------------------------------

void TestTimeout(const std::string& address) {
    Announce("call: deadline exceeded + recovery");
    rpc::Client client(address);
    client.set_timeout(std::chrono::milliseconds(5));

    const auto start = std::chrono::steady_clock::now();
    const rpc::Status status = client.CallStatus("User.Slow", UserId{1});
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    RPC_CHECK(status.code == rpc::StatusCode::kDeadlineExceeded);
    RPC_CHECK(elapsed >= 4);
    RPC_CHECK(elapsed < 90);  // 不能等满 handler 的 100ms。

    // 超时后连接仍可用：迟到的响应被丢弃，不串到下一次调用。
    client.set_timeout(std::chrono::milliseconds(5000));
    RPC_CHECK(client.CallStatus("User.Touch", UserId{3}).ok());
    const User user = client.Call<User>("User.Get", UserId{11});
    RPC_CHECK_EQ(user.id, static_cast<std::int64_t>(11));

    // 超时是终态：句柄 done() 必须为 true，不能呈现「永久未完成」。
    client.set_timeout(std::chrono::milliseconds(5));
    auto timed_out = client.AsyncCall<CounterSnapshot>("User.Slow", UserId{2});
    CounterSnapshot never;
    RPC_CHECK(timed_out.Wait(&never).code == rpc::StatusCode::kDeadlineExceeded);
    RPC_CHECK(timed_out.done());

    // 连续超时 20 次，等待表不泄漏，之后仍能正常调用。
    client.set_timeout(std::chrono::milliseconds(1));
    for (int index = 0; index < 20; ++index) {
        RPC_CHECK(client.CallStatus("User.Slow", UserId{1}).code ==
                  rpc::StatusCode::kDeadlineExceeded);
    }
    client.set_timeout(std::chrono::milliseconds(5000));
    RPC_CHECK(client.CallStatus("User.Touch", UserId{4}).ok());
}

// ---------------------------------------------------------------------------
// 取消
// ---------------------------------------------------------------------------

void TestCancel(const std::string& address) {
    Announce("call: async cancel");
    rpc::Client client(address);

    auto pending = client.AsyncCall<CounterSnapshot>("User.Slow", UserId{1});
    RPC_CHECK(pending.valid());
    RPC_CHECK(!pending.done());
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    RPC_CHECK(pending.Cancel());

    CounterSnapshot snapshot;
    const rpc::Status status = pending.Wait(&snapshot);
    RPC_CHECK(status.code == rpc::StatusCode::kCancelled);
    RPC_CHECK(pending.done());
    RPC_CHECK(!pending.Cancel());  // 已取消：幂等返回 false。

    // 取消后同一连接还能继续调用。
    RPC_CHECK(client.CallStatus("User.Touch", UserId{5}).ok());

    // 已完成后再取消返回 false。
    auto completed = client.AsyncCall<User>("User.Get", UserId{21});
    const User user = completed.Wait();
    RPC_CHECK_EQ(user.id, static_cast<std::int64_t>(21));
    RPC_CHECK(!completed.Cancel());
}

// ---------------------------------------------------------------------------
// handler 异常隔离：一个 handler 抛异常不能终止服务端进程
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// 非流式取消传播：读线程不能被 handler 阻塞
// ---------------------------------------------------------------------------

void TestUnaryCancelPropagation() {
    Announce("call: unary cancel propagation");
    rpc::ServerOptions options;
    // 默认值就是任务要求的配置：4 个 worker。
    RPC_CHECK_EQ(options.worker_threads, static_cast<std::size_t>(4));
    rpc::Server server(options);
    ProbeService probe;
    if (!server.Register("Probe", &probe)) {
        RPC_CHECK(false);
        return;
    }
    rpc::Endpoint endpoint;
    endpoint.host = "127.0.0.1";
    endpoint.port = 0;
    if (!server.Listen(endpoint)) {
        RPC_CHECK(false);
        return;
    }
    const std::string address = "127.0.0.1:" + std::to_string(server.port());
    rpc::Client client(address);
    RPC_CHECK(client.connected());

    auto pending = client.AsyncCall<CounterSnapshot>("Probe.WaitCancel", UserId{1});
    RPC_CHECK(pending.valid());

    // handler 正在轮询时，读线程必须还能处理 Ping（改造前会被 handler 占住）。
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const double ping_start_us = NowMicros();
    RPC_CHECK(client.Ping().ok());
    const double ping_us = NowMicros() - ping_start_us;
    std::printf("  ping while unary handler running: %.1fms\n", ping_us / 1000.0);
    RPC_CHECK(ping_us < 200000.0);

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const double cancel_sent_us = NowMicros();
    RPC_CHECK(pending.Cancel());
    CounterSnapshot ignored;
    RPC_CHECK(pending.Wait(&ignored).code == rpc::StatusCode::kCancelled);

    // 服务端必须在 200ms 内由 handler 自己观察到取消。
    bool observed = false;
    for (int attempt = 0; attempt < 400; ++attempt) {
        if (probe.observed_us() > 0.0) {
            observed = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    RPC_CHECK(observed);
    if (observed) {
        const double delta_us = probe.observed_us() - cancel_sent_us;
        std::printf("  handler observed cancel after %.1fms\n", delta_us / 1000.0);
        RPC_CHECK(delta_us >= 0.0);
        RPC_CHECK(delta_us <= 200000.0);
    }

    // 取消之后同一连接继续可用。
    RPC_CHECK(client.Ping().ok());
    server.Stop();
}

// ---------------------------------------------------------------------------
// 有界队列：满时立刻回 kResourceExhausted，读线程不被卡住
// ---------------------------------------------------------------------------

void TestQueueFull() {
    Announce("call: bounded queue -> resource exhausted");
    rpc::ServerOptions options;
    options.worker_threads = 1;
    options.max_pending_requests = 1;
    rpc::Server server(options);
    ProbeService gate;
    if (!server.Register("Gate", &gate)) {
        RPC_CHECK(false);
        return;
    }
    rpc::Endpoint endpoint;
    endpoint.host = "127.0.0.1";
    endpoint.port = 0;
    if (!server.Listen(endpoint)) {
        RPC_CHECK(false);
        return;
    }
    const std::string address = "127.0.0.1:" + std::to_string(server.port());
    rpc::Client client(address);
    RPC_CHECK(client.connected());

    auto first = client.AsyncCall<UserId>("Gate.Block", UserId{1});
    bool entered = false;
    for (int attempt = 0; attempt < 2000; ++attempt) {
        if (gate.entered() >= 1) {
            entered = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    RPC_CHECK(entered);
    RPC_CHECK_EQ(gate.entered(), static_cast<std::int64_t>(1));

    // worker 已被占用：第二个请求占满唯一的队列槽，第三个必须立刻被拒。
    auto second = client.AsyncCall<UserId>("Gate.Block", UserId{2});
    auto third = client.AsyncCall<UserId>("Gate.Block", UserId{3});
    UserId third_result;
    RPC_CHECK(third.Wait(&third_result).code == rpc::StatusCode::kResourceExhausted);

    gate.Release();
    UserId first_result;
    UserId second_result;
    const rpc::Status first_status = first.Wait(&first_result);
    const rpc::Status second_status = second.Wait(&second_result);
    RPC_CHECK(first_status.ok());
    RPC_CHECK(second_status.ok());
    RPC_CHECK_EQ(first_result.id, static_cast<std::int64_t>(1));
    RPC_CHECK_EQ(second_result.id, static_cast<std::int64_t>(2));
    server.Stop();
}

/**
 * @brief P0-2 回归：永久阻塞的 handler 不能让 Stop() 永久挂起。
 *
 * @details 修复前 `ServerImpl::Stop()` 对每个连接 `Join()`，handler 没有
 *          服务端 deadline 且永久阻塞时 join 永不返回，Stop/析构永久挂起。
 *          修复后 join 有 5 s 总预算：超时记 ERROR、detach 线程并把连接
 *          移入进程级保活列表（handler 恢复后不会 UAF）；Stop 必须在预算
 *          + 容差内返回。用例耗时约 5–10 s，可用
 *          GO2CPP_RPC_ONLY_STOP_BUDGET=1 单独运行。
 */
void TestStopJoinBudgetWithBlockedHandler() {
    Announce("stop: join budget with permanently blocked handler");
    rpc::ServerOptions options;
    options.inline_fast_sync_calls = false;  // 确保 handler 跑在 worker 线程
    rpc::Server server(options);
    ProbeService service;
    RPC_CHECK(server.Register("Probe", &service));
    rpc::Endpoint endpoint;
    endpoint.host = "127.0.0.1";
    endpoint.port = 0;
    RPC_CHECK(server.Listen(endpoint));
    if (!server.running()) {
        return;
    }
    rpc::Client caller_client(server.address());
    RPC_CHECK(caller_client.connected());

    std::atomic<bool> call_done{false};
    std::thread caller([&] {
        UserId echoed;
        (void)caller_client.TryCall("Probe.Block", &echoed, UserId{7});
        call_done.store(true, std::memory_order_release);
    });
    const auto enter_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (service.entered() == 0 &&
           std::chrono::steady_clock::now() < enter_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    RPC_CHECK(service.entered() > 0);

    const auto stop_begin = std::chrono::steady_clock::now();
    server.Stop();
    const double stop_ms = std::chrono::duration<double, std::milli>(
                               std::chrono::steady_clock::now() - stop_begin)
                               .count();
    std::printf("  stop elapsed=%.0f ms (budget=5000 ms)\n", stop_ms);
    RPC_CHECK(stop_ms < 6000.0);   // 总预算 5 s + 容差：必须有界返回
    RPC_CHECK(stop_ms >= 4000.0);  // handler 未放行，确实命中超时分支

    // 放行 handler：worker 在 detach 后继续收尾；连接被进程级保活列表持有，
    // 因此 handler 恢复后访问连接/注册表不会 UAF。
    service.Release();
    caller.join();
    RPC_CHECK(call_done.load(std::memory_order_acquire));
}

void TestHandlerException(const std::string& address) {
    Announce("call: handler exception isolation");
    rpc::Client client(address);

    User ignored;
    const rpc::Status status = client.TryCall("Throw.Unary", &ignored, UserId{1});
    RPC_CHECK(status.code == rpc::StatusCode::kInternal);

    // 同一连接仍然可用（服务端读/工作线程都没被异常带走）。
    RPC_CHECK(client.CallStatus("User.Touch", UserId{8}).ok());
    RPC_CHECK(client.connected());

    // 流式 handler 抛异常：服务端必须补发 StreamEnd，客户端不能永久等待。
    auto stream = client.OpenStream("Throw.Stream", WatchRequest{1, 0});
    ChatMessage message;
    rpc::Status stream_status;
    RPC_CHECK(!stream.Next(&message, &stream_status, std::chrono::milliseconds(2000)));
    RPC_CHECK(stream_status.code == rpc::StatusCode::kInternal);

    // 异常之后普通调用继续可用。
    const User user = client.Call<User>("User.Get", UserId{99});
    RPC_CHECK_EQ(user.id, static_cast<std::int64_t>(99));
}

// ---------------------------------------------------------------------------
// 并发：多客户端 × 多线程，共享同一连接
// ---------------------------------------------------------------------------

void TestConcurrency(const std::string& address) {
    Announce("call: concurrent clients");
    const std::int64_t total = EnvInt("RPC_CONCURRENT_TOTAL", 100000);
    const int client_count = static_cast<int>(EnvInt("RPC_CONCURRENT_CLIENTS", 8));
    const int threads_per_client = 4;
    const std::int64_t per_thread = total / (client_count * threads_per_client);

    std::atomic<std::int64_t> completed{0};
    std::atomic<std::int64_t> failed{0};
    const double start = NowMicros();
    std::vector<std::thread> threads;
    threads.reserve(static_cast<std::size_t>(client_count) * threads_per_client);
    for (int client_index = 0; client_index < client_count; ++client_index) {
        auto client = std::make_shared<rpc::Client>(address);
        RPC_CHECK(client->connected());
        for (int thread_index = 0; thread_index < threads_per_client; ++thread_index) {
            threads.emplace_back([client, per_thread, client_index, thread_index, &completed,
                                  &failed]() {
                for (std::int64_t index = 0; index < per_thread; ++index) {
                    UserId id;
                    id.id = client_index * 1000000 + thread_index * 100000 + index;
                    User user;
                    const rpc::Status status = client->TryCall("User.Get", &user, id);
                    if (status.ok() && user.id == id.id) {
                        completed.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        failed.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
        }
    }
    for (auto& thread : threads) {
        thread.join();
    }
    const double elapsed = NowMicros() - start;

    std::printf(
        "  clients=%d threads=%d total=%lld ok=%lld fail=%lld wall=%.1fms throughput=%.0f/s\n",
        client_count, client_count * threads_per_client, static_cast<long long>(total),
        static_cast<long long>(completed.load()), static_cast<long long>(failed.load()),
        elapsed / 1000.0, static_cast<double>(completed.load()) * 1e6 / elapsed);
    std::fflush(stdout);
    RPC_CHECK_EQ(failed.load(), static_cast<std::int64_t>(0));
    RPC_CHECK_EQ(completed.load(), per_thread * client_count * threads_per_client);
}

// ---------------------------------------------------------------------------
// 单次调用延迟：1e6 次
// ---------------------------------------------------------------------------

void TestLatency(const std::string& address) {
    Announce("call: 1e6 latency");
    const std::int64_t iterations = EnvInt("RPC_ITERATIONS", 1000000);
    rpc::Client client(address);
    RPC_CHECK(client.connected());

    std::vector<double> samples;
    samples.reserve(static_cast<std::size_t>(iterations));
    std::int64_t failed = 0;
    const double start = NowMicros();
    for (std::int64_t index = 0; index < iterations; ++index) {
        UserId id;
        id.id = index;
        const double begin = NowMicros();
        User user;
        const rpc::Status status = client.TryCall("User.Get", &user, id);
        const double end = NowMicros();
        if (!status.ok() || user.id != id.id) {
            ++failed;
            continue;
        }
        samples.push_back(end - begin);
    }
    const double elapsed = NowMicros() - start;
    const LatencySummary summary = Summarize(samples);
    std::printf("  n=%lld ok=%zu fail=%lld wall=%.1fms throughput=%.0f/s\n",
                static_cast<long long>(iterations), samples.size(),
                static_cast<long long>(failed), elapsed / 1000.0,
                static_cast<double>(samples.size()) * 1e6 / elapsed);
    std::printf("  p50=%.1fus p90=%.1fus p99=%.1fus p999=%.1fus max=%.1fus mean=%.1fus\n",
                summary.p50_us, summary.p90_us, summary.p99_us, summary.p999_us,
                summary.max_us, summary.mean_us);
    std::fflush(stdout);
    RPC_CHECK_EQ(failed, static_cast<std::int64_t>(0));
    RPC_CHECK_EQ(samples.size(), static_cast<std::size_t>(iterations));
    RPC_CHECK(summary.p50_us < 500.0);
    RPC_CHECK(summary.p99_us < 5000.0);
}

// ---------------------------------------------------------------------------
// Spoofed / stale call_id: drop it and keep the real call result intact
// ---------------------------------------------------------------------------

/// @brief Test peer: read one frame from the transport (half packets reassembled).
bool PeerReadFrame(rpc::Transport* transport, frame::FrameCodec* codec, frame::Frame* out) {
    std::uint8_t buffer[4096];
    while (true) {
        rpc::Status status;
        const std::ptrdiff_t got = transport->Read(buffer, sizeof(buffer), &status);
        if (got <= 0) {
            return false;
        }
        std::vector<frame::Frame> frames;
        std::size_t consumed = 0;
        frame::Error error;
        if (!codec->Feed(buffer, static_cast<std::size_t>(got), &frames, &consumed, &error)) {
            return false;
        }
        if (!frames.empty()) {
            *out = std::move(frames.front());
            return true;
        }
    }
}

/// @brief Test peer: encode and write one Response frame.
bool PeerWriteResponse(rpc::Transport* transport, frame::FrameCodec* codec,
                       std::uint64_t call_id, const rpc::Status& status,
                       const reflect::Buffer& payload) {
    frame::Frame frame;
    frame.type = static_cast<std::uint8_t>(rpc::FrameType::kResponse);
    if (!rpc::EncodeResponse(frame.payload, call_id, status, payload)) {
        return false;
    }
    std::vector<std::uint8_t> wire;
    frame::Error error;
    if (!codec->Encode(frame, &wire, &error)) {
        return false;
    }
    rpc::Status write_status;
    return transport->WriteAll(wire.data(), wire.size(), &write_status);
}

/// @brief Test peer: write one Pong frame (a spoofed heartbeat reply).
bool PeerWritePong(rpc::Transport* transport, frame::FrameCodec* codec,
                   std::uint64_t call_id) {
    frame::Frame frame;
    frame.type = static_cast<std::uint8_t>(rpc::FrameType::kPong);
    if (!rpc::EncodePing(frame.payload, call_id, true)) {
        return false;
    }
    std::vector<std::uint8_t> wire;
    frame::Error error;
    if (!codec->Encode(frame, &wire, &error)) {
        return false;
    }
    rpc::Status write_status;
    return transport->WriteAll(wire.data(), wire.size(), &write_status);
}

/// @brief Serialize one User result payload.
reflect::Buffer EncodeUserPayload(std::int64_t id, const std::string& name,
                                  std::int32_t level) {
    User user;
    user.id = id;
    user.name = name;
    user.level = level;
    reflect::Buffer payload;
    if (!reflect::Serialize(user, payload)) {
        payload.Fail();
    }
    return payload;
}

void TestSpoofedCallId() {
    Announce("call: spoofed/stale call_id dropped, real result intact");
    rpc::Status bind_status;
    auto listener = rpc::TcpListener::Bind(rpc::Endpoint{"127.0.0.1", 0}, 8, &bind_status);
    RPC_CHECK(listener != nullptr);
    if (listener == nullptr) {
        return;
    }

    std::atomic<bool> peer_ok{false};
    std::atomic<bool> first_seen{false};
    std::atomic<bool> second_seen{false};
    std::uint64_t first_call_id = 0;
    std::uint64_t second_call_id = 0;

    std::thread peer([&]() {
        rpc::Status accept_status;
        auto side = listener->Accept(5000, &accept_status);
        if (side == nullptr) {
            return;
        }
        frame::FrameCodec codec(frame::MakeFrameSpec(
            frame::MakeMagic("G2RP"), rpc::kProtocolVersion, 4 * 1024 * 1024));
        frame::Frame frame;
        rpc::RequestMessage request;
        std::string reason;
        // First call: a wrong call_id (+1000) with an error status, then the real one.
        if (!PeerReadFrame(side.get(), &codec, &frame) ||
            !rpc::DecodeRequest(frame, &request, &reason)) {
            return;
        }
        first_call_id = request.call_id;
        first_seen.store(true, std::memory_order_release);
        if (!PeerWriteResponse(side.get(), &codec, request.call_id + 1000,
                               rpc::Status(rpc::StatusCode::kPermissionDenied, "spoofed id"),
                               reflect::Buffer{}) ||
            !PeerWriteResponse(side.get(), &codec, request.call_id, rpc::Status::Ok(),
                               EncodeUserPayload(7, "user-7", 7))) {
            return;
        }
        // Second call: the previous (stale) call_id, then a spoofed Pong, and only
        // then the real response. All three must be dropped except the last one.
        if (!PeerReadFrame(side.get(), &codec, &frame) ||
            !rpc::DecodeRequest(frame, &request, &reason)) {
            return;
        }
        second_call_id = request.call_id;
        second_seen.store(true, std::memory_order_release);
        if (!PeerWriteResponse(side.get(), &codec, first_call_id,
                               rpc::Status(rpc::StatusCode::kUnavailable, "stale id"),
                               reflect::Buffer{}) ||
            !PeerWritePong(side.get(), &codec, request.call_id) ||
            !PeerWriteResponse(side.get(), &codec, request.call_id, rpc::Status::Ok(),
                               EncodeUserPayload(8, "user-8", 8))) {
            return;
        }
        peer_ok.store(true, std::memory_order_release);
    });

    {
        rpc::Client client("127.0.0.1:" + std::to_string(listener->port()));
        RPC_CHECK(client.connected());
        if (client.connected()) {
            User first;
            const rpc::Status first_status = client.TryCall("User.Get", &first, UserId{7});
            RPC_CHECK(first_status.ok());
            RPC_CHECK_EQ(first.id, static_cast<std::int64_t>(7));
            RPC_CHECK_EQ(first.name, std::string("user-7"));
            RPC_CHECK_EQ(first.level, static_cast<std::int32_t>(7));
            RPC_CHECK(client.connected());

            User second;
            const rpc::Status second_status = client.TryCall("User.Get", &second, UserId{8});
            RPC_CHECK(second_status.ok());
            RPC_CHECK_EQ(second.id, static_cast<std::int64_t>(8));
            RPC_CHECK_EQ(second.name, std::string("user-8"));
            RPC_CHECK_EQ(second.level, static_cast<std::int32_t>(8));
        }
        client.Close();
    }
    peer.join();

    RPC_CHECK(peer_ok.load(std::memory_order_acquire));
    RPC_CHECK(first_seen.load(std::memory_order_acquire));
    RPC_CHECK(second_seen.load(std::memory_order_acquire));
    // Ids grow monotonically: no reuse on one connection (reuse would let a stale
    // response wake a new call).
    RPC_CHECK_EQ(first_call_id + 1, second_call_id);
}

// ---------------------------------------------------------------------------
// Args mapping boundaries: empty fields / integer limits / 1 MiB / nesting
// ---------------------------------------------------------------------------

void TestNestedArgs() {
    Announce("args: empty/boundary/large/nested round-trip");
    rpc::Server server;
    NestedService service;
    RPC_CHECK(server.Register("Nested", &service));
    rpc::Endpoint endpoint;
    endpoint.host = "127.0.0.1";
    endpoint.port = 0;
    RPC_CHECK(server.Listen(endpoint));
    rpc::Client client("127.0.0.1:" + std::to_string(server.port()));
    RPC_CHECK(client.connected());

    // 0) Empty args: a no-arg method must not leave residue bytes in the request.
    RPC_CHECK(client.CallStatus("Nested.Noop").ok());

    // 1) All-default fields (empty text / empty blob): empty must not shift fields.
    {
        NestedOuter request;
        NestedOuter reply;
        RPC_CHECK(client.TryCall("Nested.Echo", &reply, request).ok());
        RPC_CHECK_EQ(reply.inner.small, static_cast<std::int32_t>(0));
        RPC_CHECK_EQ(reply.inner.wide, static_cast<std::int64_t>(0));
        RPC_CHECK_EQ(static_cast<unsigned>(reply.inner.byte), 0u);
        RPC_CHECK_EQ(reply.inner.text, std::string());
        RPC_CHECK(reply.blob.empty());
        RPC_CHECK(!reply.flag);
    }

    // 2) Integer limits + full byte range + bool: no truncation, no field shift.
    {
        NestedOuter request;
        request.inner.small = std::numeric_limits<std::int32_t>::max();
        request.inner.wide = std::numeric_limits<std::int64_t>::min();
        request.inner.byte = 255;
        request.inner.text = "nested-ascii-text";
        request.blob.resize(256);
        for (std::size_t index = 0; index < request.blob.size(); ++index) {
            request.blob[index] = static_cast<std::uint8_t>(index);
        }
        request.flag = true;
        NestedOuter reply;
        RPC_CHECK(client.TryCall("Nested.Echo", &reply, request).ok());
        RPC_CHECK_EQ(reply.inner.small, std::numeric_limits<std::int32_t>::max());
        RPC_CHECK_EQ(reply.inner.wide, std::numeric_limits<std::int64_t>::min());
        RPC_CHECK_EQ(static_cast<unsigned>(reply.inner.byte), 255u);
        RPC_CHECK_EQ(reply.inner.text, request.inner.text);
        RPC_CHECK(reply.blob == request.blob);
        RPC_CHECK(reply.flag);
    }

    // 3) Large args: 1 MiB text + 1 MiB blob; length prefixes must not truncate.
    {
        NestedOuter request;
        request.inner.text.assign(1024 * 1024, 'x');
        const std::size_t blob_size = 1024 * 1024;
        request.blob.resize(blob_size);
        for (std::size_t index = 0; index < blob_size; ++index) {
            request.blob[index] = static_cast<std::uint8_t>(index * 17u + 3u);
        }
        NestedOuter reply;
        RPC_CHECK(client.TryCall("Nested.Echo", &reply, request).ok());
        RPC_CHECK_EQ(reply.inner.text.size(), request.inner.text.size());
        RPC_CHECK(reply.inner.text == request.inner.text);
        RPC_CHECK(reply.blob == request.blob);
    }

    RPC_CHECK_EQ(service.calls(), static_cast<std::int64_t>(3));
    server.Stop();
}

// ---------------------------------------------------------------------------
// 断连
// ---------------------------------------------------------------------------

void TestDisconnect(rpc::Server& server, const std::string& address) {
    Announce("call: server shutdown");
    rpc::Client client(address);
    RPC_CHECK(client.connected());
    RPC_CHECK(client.CallStatus("User.Touch", UserId{6}).ok());

    server.Stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    const rpc::Status status = client.CallStatus("User.Touch", UserId{7});
    RPC_CHECK(status.code == rpc::StatusCode::kUnavailable ||
              status.code == rpc::StatusCode::kDeadlineExceeded);
    RPC_CHECK(!client.connected());

    // 已停下之后注册表冻结：再注册返回 false。
    UserService extra;
    RPC_CHECK(!server.Register("Extra", &extra));
}

}  // namespace

int main() {
    if (std::getenv("GO2CPP_RPC_ONLY_STOP_BUDGET") != nullptr) {
        TestStopJoinBudgetWithBlockedHandler();
        return Summary("rpc");
    }
    rpc::Server server;
    UserService service;
    std::string address;
    if (!StartTestServer(server, service, &address)) {
        std::printf("[rpc] 服务端启动失败\n");
        return 1;
    }
    std::printf("[rpc] server listening on %s\n", address.c_str());

    TestBasicCalls(address);
    TestErrorPaths(address);
    TestTimeout(address);
    TestCancel(address);
    TestSpoofedCallId();
    TestUnaryCancelPropagation();
    TestQueueFull();
    TestHandlerException(address);
    TestNestedArgs();
    TestConcurrency(address);
    TestLatency(address);
    TestDisconnect(server, address);
    // P0-2：Stop() 的 join 总预算（用独立 server，耗时约 5–10 s）。
    TestStopJoinBudgetWithBlockedHandler();
    return Summary("rpc");
}
