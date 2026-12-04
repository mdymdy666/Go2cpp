/**
 * @file main.cpp
 * @brief demo01 —— Go2Cpp GMP 全家桶（HTTP 服务 + 暗色仪表盘，端口 30301）。
 *
 * ## 这个 demo 证明什么
 *
 * 1. **GMP 调度器真实在跑**：`io::IOManager` 启动 4 个 P、4 个常驻 M；HTTP
 *    接入、业务处理、`/api/...` 注入的微任务全部跑在 Fiber（G）上；
 * 2. **可观测**：`/debug/scheduler` 暴露 P/M/G 状态、runqueue、steal、
 *    park/wake、sysmon 计数；`/api/snapshot` 聚合六个模块的实时状态；
 * 3. **Fiber 实验**：一次起 100 / 1,000 / 10,000 个 G，对比「理论串行」与
 *    「实际并发」，给出加速比；同步写法（sleep + 计算）异步执行；
 * 4. **并发原语全家桶**：`sync::Mutex` / `RWMutex` / `ConditionVariable` /
 *    `WaitGroup` / `Channel` / `Future` 六组压测；
 * 5. **两个真实对照**：`sync::Mutex` vs `std::mutex`（fiber 场景下后者会
 *    阻塞 M，如实展示停摆）；GMP 版 vs bento 版同端点 HTTP 压测
 *    （P50/P99/P999/吞吐，bento 侧监听临时端口，不占固定端口）；
 * 6. **Web UI**：暗色仪表盘，6 个模块卡片 + 实时曲线 + 控制按钮 + 历史表，
 *    每 500ms 自刷新；所有请求走相对路径，可被 `/demo/01/` 反代托管。
 *
 * ## 端口
 *
 * | 用途 | 端口 | 说明 |
 * |---|---|---|
 * | 业务 HTTP / Web UI | **30301** | 写死，可用 `--port` 覆盖 |
 * | bento 对照服务 | 临时端口 | `127.0.0.1:0`，内核分配，不固定 |
 *
 * 明确不占用：30080（douyin）、39115（douyin debug）、30200/30201（gmp_demo）、
 * 30311（本 demo 不启动 DebugServer，`/debug/scheduler` 直接挂在 30301）。
 * **只读 30200/30201**：`baseline_probe.*` 用基座 `http::Client` 拉
 * `/debug/scheduler` 与 `/debug/events`，做「自进程 vs 基座实例」双份真实数据；
 * 不启动、不重启、不 kill 30201（pid 由运行时实测并显示在 UI 上）。
 *
 * ## 线程/生命周期
 *
 * 主线程只负责等 SIGINT/SIGTERM；所有业务逻辑都在 IOManager 的 Fiber 上。
 * 退出顺序：停采样器 → `io.Shutdown()` → 停 bento 服务 → 返回。
 */
#include "all_scenarios.hpp"
#include "baseline_probe.hpp"
#include "common.hpp"
#include "dashboard.hpp"
#include "fiber_lab.hpp"
#include "lock_compare.hpp"
#include "primitives_lab.hpp"
#include "runtime_bench.hpp"
#include "scheduler_probe.hpp"

#include "go2cpp/network/http.hpp"
#include "go2cpp/network/io.hpp"
#include "go2cpp/network/socket.hpp"
#include "go2cpp/scheduler.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

using namespace std::chrono_literals;

namespace http = go2cpp::http;

// ---------------------------------------------------------------------------
// 全局状态
// ---------------------------------------------------------------------------

std::atomic<bool> g_stop{false};
std::atomic<std::uint64_t> g_started_ns{0};
std::atomic<std::uint64_t> g_http_port{0};
std::atomic<std::uint64_t> g_requests{0};

/// 三个调度器按钮的计数器。
std::atomic<std::uint64_t> g_work_submitted{0};
std::atomic<std::uint64_t> g_work_done{0};
std::atomic<std::uint64_t> g_work_inflight{0};
std::atomic<std::uint64_t> g_spawn_submitted{0};
std::atomic<std::uint64_t> g_spawn_done{0};
std::atomic<std::uint64_t> g_park_fibers{0};
std::atomic<std::uint64_t> g_park_done{0};
std::atomic<std::uint64_t> g_park_active{0};

go2cpp::io::IOManager* g_io{nullptr};
go2cpp::Scheduler* g_scheduler{nullptr};
std::shared_ptr<demo01::DemoObserver> g_observer;
std::unique_ptr<demo01::SchedulerProbe> g_probe;
std::unique_ptr<demo01::FiberLab> g_fiber_lab;
std::unique_ptr<demo01::PrimitiveLab> g_primitive_lab;
std::unique_ptr<demo01::LockCompare> g_lock_compare;
std::unique_ptr<demo01::RuntimeBench> g_runtime_bench;
std::unique_ptr<demo01::BaselineProbe> g_baseline;
std::unique_ptr<demo01::AllScenarios> g_all_scenarios;

/// 上限（防误传 n=1e18）。
constexpr std::uint64_t kMaxWorkUnits = 50'000;
constexpr std::uint64_t kMaxWorkInflight = 120'000;
constexpr std::uint64_t kMaxSpawnFibers = 5'000;
constexpr std::uint64_t kMaxParkFibers = 2'000;
constexpr std::uint64_t kMaxParkMs = 5'000;

// ---------------------------------------------------------------------------
// 小工具
// ---------------------------------------------------------------------------

/// @brief JSON 响应（带 status）。
http::Response Json(http::Status status, std::string body) {
    return demo01::HttpJson(std::move(body), status);
}

/// @brief 统一的错误响应。
http::Response Fail(std::string_view error, std::string_view detail = {}) {
    return demo01::HttpError(http::Status::BadRequest, error, detail);
}

/// @brief 解析请求，只接受 GET/POST。
bool MethodAllowed(const http::Request& request, http::Response* error) {
    if (request.method == http::Method::Get || request.method == http::Method::Post) {
        return true;
    }
    *error = demo01::HttpError(http::Status::MethodNotAllowed, "method-not-allowed",
                               "只支持 GET / POST");
    return false;
}

// ---------------------------------------------------------------------------
// 调度器负载（全部走 io.Go，即 Scheduler::spawn）
// ---------------------------------------------------------------------------

/// @brief 依赖链浮点乘加；noinline 防止被优化掉。
__attribute__((noinline)) double BusyAccumulate(std::uint64_t iterations) {
    double accumulator = 0.125;
    constexpr double kScale = 1.0000000001;
    constexpr double kBias = 1e-12;
    for (std::uint64_t i = 0; i < iterations; ++i) {
        accumulator = accumulator * kScale + kBias;
    }
    return accumulator;
}

/// @brief 提交 n 个 CPU 微任务（分批 400，制造可见 runqueue）。
void SubmitWork(std::uint64_t n) {
    g_work_submitted.fetch_add(n, std::memory_order_relaxed);
    g_io->Go([n] {
        constexpr std::uint64_t kBatch = 400;
        for (std::uint64_t offset = 0; offset < n; offset += kBatch) {
            const std::uint64_t count = std::min(kBatch, n - offset);
            for (std::uint64_t i = 0; i < count; ++i) {
                g_work_inflight.fetch_add(1, std::memory_order_relaxed);
                g_io->Go([] {
                    const double value = BusyAccumulate(200'000);
                    static std::atomic<std::uint64_t> sink{0};
                    sink.fetch_add(static_cast<std::uint64_t>(value * 1e12),
                                   std::memory_order_relaxed);
                    g_work_done.fetch_add(1, std::memory_order_relaxed);
                    g_work_inflight.fetch_sub(1, std::memory_order_relaxed);
                });
            }
            std::this_thread::sleep_for(2ms);
        }
    });
}

/// @brief 起 n 个短 Fiber：sleep 1..3ms + 20k 次累加。
void SubmitSpawn(std::uint64_t n, std::uint64_t sleep_ms) {
    g_spawn_submitted.fetch_add(n, std::memory_order_relaxed);
    for (std::uint64_t i = 0; i < n; ++i) {
        const std::uint64_t delay =
            sleep_ms > 0 ? sleep_ms : 1 + (i % 3);
        g_io->Go([delay] {
            std::this_thread::sleep_for(std::chrono::milliseconds(delay));
            const double value = BusyAccumulate(20'000);
            static std::atomic<std::uint64_t> sink{0};
            sink.fetch_add(static_cast<std::uint64_t>(value * 1e12),
                           std::memory_order_relaxed);
            g_spawn_done.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

/// @brief 起 n 个并发 park Fiber：每个 sleep ms（真实 park/wake）。
void SubmitPark(std::uint64_t n, std::uint64_t ms) {
    g_park_fibers.fetch_add(n, std::memory_order_relaxed);
    for (std::uint64_t i = 0; i < n; ++i) {
        g_io->Go([ms] {
            g_park_active.fetch_add(1, std::memory_order_relaxed);
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            g_park_active.fetch_sub(1, std::memory_order_relaxed);
            g_park_done.fetch_add(1, std::memory_order_relaxed);
        });
    }
}

/// @brief 常驻哨兵 G：每 400ms 左右 park 一次，保证 G 列表空闲时也有内容。
void StartSentinelFibers(int count) {
    for (int i = 0; i < count; ++i) {
        g_io->Go([i] {
            while (!g_stop.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(400 + (i % 4) * 70));
            }
        });
    }
}

// ---------------------------------------------------------------------------
// 快照序列化
// ---------------------------------------------------------------------------

std::string BuildSnapshotJson() {
    const std::uint64_t fibers_total = g_probe->FibersAlive();
    std::string body;
    body.reserve(96 * 1024);
    body += "{\"ok\":true,\"schema\":\"go2cpp.demo01.snapshot/1\"";
    body += ",\"now_ms\":" + std::to_string(demo01::NowMs());
    body += ",\"uptime_ms\":" + std::to_string(demo01::UptimeMs());
    body += ",\"http_port\":" +
            std::to_string(g_http_port.load(std::memory_order_relaxed));
    body += ",\"runtime\":{\"gid\":" + std::to_string(demo01::CurrentGId());
    body += ",\"os_tid\":" + std::to_string(demo01::CurrentOsTid());
    body += ",\"cpus\":" + std::to_string(demo01::CpuCount());
    body += ",\"threads\":" + std::to_string(demo01::ThreadCount());
    body += ",\"rss_kb\":" + std::to_string(demo01::ProcessRssKb());
    body += ",\"scheduler_threads\":" + std::to_string(demo01::kSchedulerThreads);
    body += "}";
    body += ",\"scheduler\":{" + g_probe->SchedulerJson() + "}";
    body += ",\"processors\":" + g_probe->ProcessorsJson();
    body += ",\"machines\":" + g_probe->MachinesJson();
    body += ",\"fibers\":" + g_probe->FibersJson();
    body += ",\"fibers_total\":" + std::to_string(fibers_total);
    body += ",\"recent_events\":" + g_probe->RecentEventsJson();
    body += ",\"fiber\":" + g_fiber_lab->StatusJson();
    body += ",\"primitives\":" + g_primitive_lab->StatusJson();
    body += ",\"lockcompare\":" + g_lock_compare->StatusJson();
    body += ",\"bench\":" + g_runtime_bench->StatusJson();
    body += ",\"baseline\":" + g_baseline->StatusJson();
    body += ",\"allscenarios\":" + g_all_scenarios->StatusJson();
    body += ",\"counters\":{";
    body += "\"requests\":" + std::to_string(g_requests.load(std::memory_order_relaxed));
    body += ",\"work_submitted\":" +
            std::to_string(g_work_submitted.load(std::memory_order_relaxed));
    body += ",\"work_done\":" +
            std::to_string(g_work_done.load(std::memory_order_relaxed));
    body += ",\"work_inflight\":" +
            std::to_string(g_work_inflight.load(std::memory_order_relaxed));
    body += ",\"spawn_submitted\":" +
            std::to_string(g_spawn_submitted.load(std::memory_order_relaxed));
    body += ",\"spawn_done\":" +
            std::to_string(g_spawn_done.load(std::memory_order_relaxed));
    body += ",\"park_fibers\":" +
            std::to_string(g_park_fibers.load(std::memory_order_relaxed));
    body += ",\"park_done\":" +
            std::to_string(g_park_done.load(std::memory_order_relaxed));
    body += ",\"park_active\":" +
            std::to_string(g_park_active.load(std::memory_order_relaxed));
    body += "}}";
    return body;
}

// ---------------------------------------------------------------------------
// Handlers
// ---------------------------------------------------------------------------

http::Response HandleRoot(const http::Request& /*request*/) {
    return demo01::HttpHtml(std::string(demo01::kDashboardHtml));
}

http::Response HandleHealthz(const http::Request& /*request*/) {
    std::string body = "{\"ok\":true,\"service\":\"demo01-gmp\"";
    body += ",\"gid\":" + std::to_string(demo01::CurrentGId());
    body += ",\"os_tid\":" + std::to_string(demo01::CurrentOsTid());
    body += ",\"uptime_ms\":" + std::to_string(demo01::UptimeMs());
    body += ",\"http_port\":" +
            std::to_string(g_http_port.load(std::memory_order_relaxed));
    body += "}";
    return demo01::HttpJson(std::move(body));
}

http::Response HandleSnapshot(const http::Request& /*request*/) {
    g_requests.fetch_add(1, std::memory_order_relaxed);
    return demo01::HttpJson(BuildSnapshotJson());
}

http::Response HandleDebugScheduler(const http::Request& /*request*/) {
    return demo01::HttpJson(g_probe->DebugSchedulerJson());
}

/// @brief 30201 外部基座实例：真实 /debug/scheduler + /debug/events。
/// POST 会同步刷新一次（本机端点，约 1–3ms）；GET 只读缓存。
http::Response HandleBaseline(const http::Request& request) {
    if (request.method != http::Method::Get &&
        request.method != http::Method::Post) {
        return demo01::HttpError(http::Status::MethodNotAllowed,
                                 "method-not-allowed", "只支持 GET / POST");
    }
    if (request.method == http::Method::Post) {
        g_baseline->RefreshNow();
    }
    return demo01::HttpJson(g_baseline->DetailJson());
}

/// @brief 结构化错误自检：探测一个必然不可达的端点，证明错误不是白屏。
http::Response HandleBaselineSelftest(const http::Request& /*request*/) {
    const auto sample = demo01::BaselineProbe::ProbeOnce(
        "127.0.0.1", 9, std::chrono::milliseconds(250));
    std::string body = "{\"ok\":";
    body += sample.ok ? "true" : "false";
    body += ",\"selftest\":true,\"target\":\"127.0.0.1:9\"";
    body += ",\"expected\":\"unreachable\",\"structured\":true";
    body += ",\"error\":{\"code\":" + demo01::Quote(sample.error.code);
    body += ",\"message\":" + demo01::Quote(sample.error.message);
    body += ",\"endpoint\":" + demo01::Quote(sample.error.endpoint);
    body += ",\"hint\":" + demo01::Quote(sample.error.hint);
    body += ",\"at_ms\":" + std::to_string(sample.error.at_ms) + "}";
    body += ",\"latency_ms\":" + std::to_string(sample.latency_ms) + "}";
    return demo01::HttpJson(body);
}

/// @brief 一键跑全部场景：GET 读状态，POST 启动（锁对照 → 双运行时对照）。
http::Response HandleAllScenarios(const http::Request& request) {
    if (request.method == http::Method::Get) {
        return demo01::HttpJson(g_all_scenarios->StatusJson());
    }
    http::Response error;
    if (!MethodAllowed(request, &error)) {
        return error;
    }
    demo01::ScenarioParams params;
    params.lock_n = demo01::QueryU64(request.query(), "lock_n", 500, 50, 2000);
    params.lock_conc =
        demo01::QueryU64(request.query(), "lock_conc", 4, 1, 8);
    params.bench_n = demo01::QueryU64(request.query(), "bench_n", 32, 8, 128);
    params.bench_conc =
        demo01::QueryU64(request.query(), "bench_conc", 8, 1, 32);
    params.bench_ms =
        demo01::QueryU64(request.query(), "bench_ms", 5, 0, 200);
    params.bench_work =
        demo01::QueryU64(request.query(), "bench_work", 500, 0, 50000);
    return demo01::HttpJson(g_all_scenarios->Start(params));
}

http::Response HandleWork(const http::Request& request) {
    http::Response error;
    if (!MethodAllowed(request, &error)) {
        return error;
    }
    const std::uint64_t n = demo01::QueryU64(request.query(), "n", 2000, 1,
                                             kMaxWorkUnits);
    const std::uint64_t inflight =
        g_work_inflight.load(std::memory_order_relaxed);
    if (inflight + n > kMaxWorkInflight) {
        return Json(http::Status::ServiceUnavailable,
                    "{\"ok\":false,\"error\":\"work-inflight-limit\","
                    "\"detail\":\"同时存活的微任务超过软上限，请等几秒再点\"}");
    }
    SubmitWork(n);
    std::string body = "{\"ok\":true,\"accepted\":" + std::to_string(n);
    body += ",\"mode\":\"batched-fiber-injector\",\"batch_size\":400";
    body += ",\"inflight\":" + std::to_string(g_work_inflight.load());
    body += ",\"note\":\"每个 unit 都是 Scheduler::spawn 出来的 G\"}";
    return demo01::HttpJson(std::move(body));
}

http::Response HandleSpawn(const http::Request& request) {
    http::Response error;
    if (!MethodAllowed(request, &error)) {
        return error;
    }
    const std::uint64_t n =
        demo01::QueryU64(request.query(), "n", 100, 1, kMaxSpawnFibers);
    const std::uint64_t ms =
        demo01::QueryU64(request.query(), "ms", 0, 0, kMaxParkMs);
    SubmitSpawn(n, ms);
    std::string body = "{\"ok\":true,\"accepted\":" + std::to_string(n);
    body += ",\"sleep_ms\":" + std::to_string(ms);
    body += ",\"mode\":\"short-fibers\",\"iterations_per_fiber\":20000}";
    return demo01::HttpJson(std::move(body));
}

http::Response HandlePark(const http::Request& request) {
    http::Response error;
    if (!MethodAllowed(request, &error)) {
        return error;
    }
    const std::uint64_t n =
        demo01::QueryU64(request.query(), "n", 100, 1, kMaxParkFibers);
    const std::uint64_t ms =
        demo01::QueryU64(request.query(), "ms", 80, 0, kMaxParkMs);
    SubmitPark(n, ms);
    std::string body = "{\"ok\":true,\"accepted\":" + std::to_string(n);
    body += ",\"sleep_ms\":" + std::to_string(ms);
    body += ",\"mode\":\"concurrent-park\"";
    body += ",\"note\":\"sleep_for 在 Fiber 上被 hook 为 park，M 被释放\"}";
    return demo01::HttpJson(std::move(body));
}

http::Response HandleFiber(const http::Request& request) {
    http::Response error;
    if (!MethodAllowed(request, &error)) {
        return error;
    }
    const std::uint64_t n =
        demo01::QueryU64(request.query(), "n", 1000, 1, demo01::kMaxFiberSpawn);
    const std::string mode = demo01::QueryToken(request.query(), "mode");
    const std::uint64_t sleep_ms =
        demo01::QueryU64(request.query(), "sleep", 5, 0, 200);
    const std::uint64_t work =
        demo01::QueryU64(request.query(), "work", 2000, 0, 1'000'000);
    std::string message;
    if (!g_fiber_lab->Start(n, mode.empty() ? "io" : mode, sleep_ms, work,
                            &message)) {
        return Json(http::Status::Conflict,
                    "{\"ok\":false,\"error\":\"" +
                        demo01::JsonEscape(message) + "\"}");
    }
    std::string body = "{\"ok\":true,\"accepted\":" + std::to_string(n);
    body += ",\"mode\":\"" + demo01::JsonEscape(mode.empty() ? "io" : mode) + "\"";
    body += ",\"sleep_ms\":" + std::to_string(sleep_ms);
    body += ",\"work_iters\":" + std::to_string(work);
    body += ",\"note\":\"" + demo01::JsonEscape(message) + "\"}";
    return demo01::HttpJson(std::move(body));
}

http::Response HandlePrimitive(const http::Request& request) {
    http::Response error;
    if (!MethodAllowed(request, &error)) {
        return error;
    }
    const std::string key = demo01::QueryToken(request.query(), "key");
    if (key.empty()) {
        return Fail("missing-key", "key ∈ mutex/rwmutex/condvar/waitgroup/channel/future");
    }
    const std::uint64_t n =
        demo01::QueryU64(request.query(), "n", 5000, 1, demo01::kMaxPrimitiveOps);
    const std::uint64_t concurrency = demo01::QueryU64(
        request.query(), "concurrency", 8, 1, demo01::kMaxPrimitiveConcurrency);
    std::string message;
    if (!g_primitive_lab->Start(key, n, concurrency, &message)) {
        return Json(http::Status::Conflict,
                    "{\"ok\":false,\"error\":\"" +
                        demo01::JsonEscape(message) + "\"}");
    }
    std::string body = "{\"ok\":true,\"key\":\"" + demo01::JsonEscape(key) + "\"";
    body += ",\"n\":" + std::to_string(n);
    body += ",\"concurrency\":" + std::to_string(concurrency);
    body += ",\"note\":\"" + demo01::JsonEscape(message) + "\"}";
    return demo01::HttpJson(std::move(body));
}

http::Response HandlePrimitiveStop(const http::Request& request) {
    const std::string key = demo01::QueryToken(request.query(), "key");
    if (key.empty()) {
        return Fail("missing-key");
    }
    g_primitive_lab->Stop(key);
    return demo01::HttpJson("{\"ok\":true,\"stopped\":\"" +
                            demo01::JsonEscape(key) + "\"}");
}

http::Response HandlePreset(const http::Request& request) {
    http::Response error;
    if (!MethodAllowed(request, &error)) {
        return error;
    }
    std::string message;
    if (!g_primitive_lab->StartPreset(&message)) {
        return Json(http::Status::Conflict,
                    "{\"ok\":false,\"error\":\"" +
                        demo01::JsonEscape(message) + "\"}");
    }
    return demo01::HttpJson("{\"ok\":true,\"note\":\"" +
                            demo01::JsonEscape(message) + "\"}");
}

http::Response HandleLockCompare(const http::Request& request) {
    http::Response error;
    if (!MethodAllowed(request, &error)) {
        return error;
    }
    const std::uint64_t n =
        demo01::QueryU64(request.query(), "n", 2000, 1, demo01::kMaxPrimitiveOps);
    const std::uint64_t concurrency = demo01::QueryU64(
        request.query(), "concurrency", 4, 1, demo01::kMaxCompareConcurrency);
    const std::string body = g_lock_compare->Start(n, concurrency);
    return demo01::HttpJson(body);
}

http::Response HandleBench(const http::Request& request) {
    http::Response error;
    if (!MethodAllowed(request, &error)) {
        return error;
    }
    const std::uint64_t conc =
        demo01::QueryU64(request.query(), "conc", 8, 1, demo01::kMaxBenchConcurrency);
    const std::uint64_t n =
        demo01::QueryU64(request.query(), "n", 64, 1, demo01::kMaxBenchRequests);
    const std::string kind = demo01::QueryToken(request.query(), "kind");
    const std::uint64_t ms =
        demo01::QueryU64(request.query(), "ms", 20, 0, 1000);
    const std::uint64_t work =
        demo01::QueryU64(request.query(), "work", 20000, 0, 1'000'000);
    const std::string body =
        g_runtime_bench->Start(conc, n, kind.empty() ? "io" : kind, ms, work);
    return demo01::HttpJson(body);
}

http::Response HandleBenchPayload(const http::Request& request) {
    const std::uint64_t ms =
        demo01::QueryU64(request.query(), "ms", 0, 0, 1000);
    const std::uint64_t work =
        demo01::QueryU64(request.query(), "work", 0, 0, 1'000'000);
    demo01::RuntimeBench::ExecutePayload(ms, work);
    return demo01::HttpJson("{\"ok\":true,\"runtime\":\"gmp\"}");
}

http::Response HandleReset(const http::Request& request) {
    http::Response error;
    if (!MethodAllowed(request, &error)) {
        return error;
    }
    g_work_submitted.store(0);
    g_work_done.store(0);
    g_spawn_submitted.store(0);
    g_spawn_done.store(0);
    g_park_fibers.store(0);
    g_park_done.store(0);
    g_probe->ResetCounters();
    g_fiber_lab->Reset();
    g_primitive_lab->Reset();
    g_lock_compare->Reset();
    g_runtime_bench->Reset();
    g_all_scenarios->Reset();
    return demo01::HttpJson(
        "{\"ok\":true,\"reset\":true,"
        "\"note\":\"清零演示计数与历史；调度器与服务本身不重置\"}");
}

http::Response HandleNotFound(const http::Request& request) {
    std::string body = "{\"ok\":false,\"error\":\"not-found\",\"path\":\"";
    body += demo01::JsonEscape(request.path());
    body += "\",\"endpoints\":[\"/\",\"/healthz\",\"/api/snapshot\","
            "\"/debug/scheduler\",\"/api/scheduler/work?n=2000\","
            "\"/api/spawn?n=100&ms=20\",\"/api/park?n=200&ms=80\","
            "\"/api/fiber?n=1000&mode=io&sleep=5&work=2000\","
            "\"/api/primitive?key=mutex&n=5000&concurrency=8\","
            "\"/api/preset\",\"/api/lockcompare?n=2000&concurrency=4\","
            "\"/api/bench?conc=8&n=64&kind=io&ms=20&work=20000\","
            "\"/api/allscenarios\",\"/api/baseline\",\"/api/baseline/selftest\","
            "\"/api/reset\"]}";
    return demo01::HttpJson(std::move(body), http::Status::NotFound);
}

// ---------------------------------------------------------------------------
// HTTP 装配
// ---------------------------------------------------------------------------

/// @brief listener + Server 的持有者；listener 必须活到 accept Fiber 退出。
struct HttpBundle {
    go2cpp::net::Socket::Ptr listener;
    std::shared_ptr<http::Server> server;
};

HttpBundle BuildHttpServer(std::uint16_t port) {
    const auto listener = go2cpp::net::ListenTCP("0.0.0.0", port);
    if (!listener) {
        std::fprintf(stderr, "[demo01] ListenTCP(0.0.0.0:%u) failed\n",
                     static_cast<unsigned>(port));
        return {};
    }
    auto server = std::make_shared<http::Server>(listener);
    server->route(http::Method::Get, "/", HandleRoot);
    server->route(http::Method::Get, "/healthz", HandleHealthz);
    server->route(http::Method::Get, "/api/snapshot", HandleSnapshot);
    server->route(http::Method::Get, "/debug/scheduler", HandleDebugScheduler);
    server->route(http::Method::Get, "/api/scheduler", HandleDebugScheduler);
    server->route(http::Method::Get, "/api/scheduler/work", HandleWork);
    server->route(http::Method::Get, "/api/spawn", HandleSpawn);
    server->route(http::Method::Get, "/api/park", HandlePark);
    server->route(http::Method::Get, "/api/fiber", HandleFiber);
    server->route(http::Method::Get, "/api/primitive", HandlePrimitive);
    server->route(http::Method::Get, "/api/primitive/stop", HandlePrimitiveStop);
    server->route(http::Method::Get, "/api/preset", HandlePreset);
    server->route(http::Method::Get, "/api/lockcompare", HandleLockCompare);
    server->route(http::Method::Get, "/api/bench", HandleBench);
    server->route(http::Method::Get, "/bench/payload", HandleBenchPayload);
    server->route(http::Method::Get, "/api/allscenarios", HandleAllScenarios);
    server->route(http::Method::Get, "/api/baseline", HandleBaseline);
    server->route(http::Method::Get, "/api/baseline/selftest",
                  HandleBaselineSelftest);
    server->route(http::Method::Get, "/api/reset", HandleReset);
    // POST 与 GET 同权：curl -X POST 与前端无差别调用。
    server->route(http::Method::Post, "/api/scheduler/work", HandleWork);
    server->route(http::Method::Post, "/api/spawn", HandleSpawn);
    server->route(http::Method::Post, "/api/park", HandlePark);
    server->route(http::Method::Post, "/api/fiber", HandleFiber);
    server->route(http::Method::Post, "/api/primitive", HandlePrimitive);
    server->route(http::Method::Post, "/api/primitive/stop", HandlePrimitiveStop);
    server->route(http::Method::Post, "/api/preset", HandlePreset);
    server->route(http::Method::Post, "/api/lockcompare", HandleLockCompare);
    server->route(http::Method::Post, "/api/bench", HandleBench);
    server->route(http::Method::Post, "/api/allscenarios", HandleAllScenarios);
    server->route(http::Method::Post, "/api/baseline", HandleBaseline);
    server->route(http::Method::Post, "/api/reset", HandleReset);
    server->set_fallback(HandleNotFound);
    return HttpBundle{listener, std::move(server)};
}

/// @brief 信号处理器：只置停止位（async-signal-safe）。
void OnSignal(int /*signal*/) { g_stop.store(true, std::memory_order_release); }

}  // namespace

int main(int argc, char** argv) {
    std::uint16_t http_port = demo01::kDefaultHttpPort;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            const long value = std::strtol(argv[i + 1], nullptr, 10);
            if (value > 0 && value <= 65535) {
                http_port = static_cast<std::uint16_t>(value);
            }
            ++i;
        }
    }

    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
    std::signal(SIGPIPE, SIG_IGN);
    g_started_ns.store(demo01::NowNs(), std::memory_order_relaxed);
    g_http_port.store(http_port, std::memory_order_relaxed);

    // step1: 起 GMP 调度器（IOManager 内部持有 Scheduler）。
    g_observer = std::make_shared<demo01::DemoObserver>();
    go2cpp::SchedulerConfig config;
    config.processor_count = demo01::kSchedulerThreads;
    config.min_workers = demo01::kSchedulerThreads;
    config.max_workers = demo01::kSchedulerThreads * 2;
    config.collect_metrics = true;
    config.enable_sysmon = true;
    config.observer = g_observer;
    // 10,000 个 Fiber 同时存活时，8MiB/个的 VA 预留过于激进；这里显式收敛
    // 到 64KiB 初始 + 1MiB 预留，10k × 1MiB = 10GiB VA，初始提交约 640MiB。
    config.fiber_stack_size = 64U * 1024U;
    config.fiber_stack_reserve_size = 1024U * 1024U;

    go2cpp::io::IOManager io(config);
    if (!io.Start()) {
        std::fprintf(stderr, "[demo01] IOManager::Start() failed\n");
        return 1;
    }
    g_io = &io;
    g_scheduler = &io.scheduler();

    // step2: 探针与六个模块的实验台。
    g_probe = std::make_unique<demo01::SchedulerProbe>(*g_scheduler, *g_observer);
    g_fiber_lab = std::make_unique<demo01::FiberLab>(*g_scheduler);
    g_primitive_lab = std::make_unique<demo01::PrimitiveLab>(*g_scheduler);
    g_lock_compare = std::make_unique<demo01::LockCompare>(*g_scheduler);
    g_runtime_bench = std::make_unique<demo01::RuntimeBench>(*g_scheduler, http_port);
    // 30201 的外部基座实例：只读它，负责启停不是本 demo 的职责。
    const int local_pid = static_cast<int>(::getpid());
    g_baseline = std::make_unique<demo01::BaselineProbe>("127.0.0.1", 30201,
                                                         local_pid);
    g_all_scenarios = std::make_unique<demo01::AllScenarios>(
        *g_lock_compare, *g_runtime_bench);
    g_baseline->Start();
    g_probe->Start();
    g_fiber_lab->StartSampler();
    g_primitive_lab->StartSampler();

    StartSentinelFibers(6);

    // step3: 进程内 bento 对照服务（127.0.0.1:0，临时端口）。
    {
        std::string error;
        if (!g_runtime_bench->StartBentoServer(&error)) {
            std::fprintf(stderr, "[demo01] %s（对照模块不可用，其余功能正常）\n",
                         error.c_str());
        }
    }

    // step4: 业务 HTTP（30301）。
    HttpBundle bundle = BuildHttpServer(http_port);
    if (!bundle.server) {
        g_probe->Stop();
        io.Shutdown();
        return 1;
    }

    // step5: 一连接一 G；accept 循环本身也是一个 G。
    io.Go([&io, listener = bundle.listener, server = bundle.server] {
        while (!g_stop.load(std::memory_order_acquire)) {
            auto connection = listener->accept(std::chrono::milliseconds(200));
            if (!connection) {
                continue;
            }
            io.Go([server, connection = std::move(connection)]() mutable {
                server->serve_connection(std::move(connection), 100);
            });
        }
    });

    std::fprintf(stderr,
                 "[demo01] gmp demo started: P=%zu workers=%zu http=0.0.0.0:%u",
                 g_scheduler->processor_count(), g_scheduler->worker_count(),
                 static_cast<unsigned>(http_port));
    std::fprintf(stderr, " bento=%u\n",
                 static_cast<unsigned>(g_runtime_bench->BentoTargetPort()));
    std::fprintf(stderr,
                 "[demo01] 面板: http://127.0.0.1:%u/  "
                 "public: https://8.148.80.173:30001/demo/01/\n",
                 static_cast<unsigned>(http_port));
    std::fflush(stderr);

    // step6: 主线程等信号；所有业务都在 Fiber 上。
    while (!g_stop.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(100ms);
    }

    std::fprintf(stderr, "[demo01] shutting down...\n");
    g_all_scenarios->Stop();
    g_baseline->Stop();
    g_probe->Stop();
    g_fiber_lab->StopSampler();
    g_primitive_lab->StopSampler();
    io.Shutdown();
    g_runtime_bench.reset();
    g_lock_compare.reset();
    g_primitive_lab.reset();
    g_fiber_lab.reset();
    g_probe.reset();
    std::fprintf(stderr, "[demo01] stopped\n");
    return 0;
}
