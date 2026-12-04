/**
 * @file runtime_bench.cpp
 * @brief GMP vs bento 同端点压测实现。
 */
#include "runtime_bench.hpp"

#include "fiber_lab.hpp"

#include "go2cpp/network/http.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <utility>
#include <vector>

namespace demo01 {

namespace {

/// 单请求超时（sleep 20ms × 排队最长约 200ms，5s 足够）。
constexpr auto kClientTimeout = std::chrono::seconds(5);
/// 历史保留条数。
constexpr std::size_t kBenchHistoryRows = 20;
/// 单次压测的硬超时（客户端 join 上限）。
constexpr auto kBenchWallLimit = std::chrono::seconds(45);

/// @brief 计算吞吐 / 错误率并写入 side。
void FinalizeSide(BenchSide* side) {
    const double seconds = std::max(side->elapsed_ms / 1000.0, 1e-9);
    side->throughput =
        side->done == 0 ? 0.0 : static_cast<double>(side->done) / seconds;
    side->error_rate = side->done == 0
                           ? 0.0
                           : static_cast<double>(side->fail) /
                                 static_cast<double>(side->done);
}

/// @brief 一侧 SideStats 的 JSON 对象内容。
std::string SideJson(const BenchSide& side) {
    std::ostringstream out;
    out << "\"runtime\":\"" << JsonEscape(side.runtime) << "\""
        << ",\"total\":" << side.total << ",\"done\":" << side.done
        << ",\"ok\":" << side.ok << ",\"fail\":" << side.fail
        << ",\"retries\":" << side.retries
        << ",\"elapsed_ms\":" << Fmt(side.elapsed_ms, 2)
        << ",\"throughput\":" << Fmt(side.throughput, 2)
        << ",\"error_rate\":" << Fmt(side.error_rate, 4)
        << ",\"latency\":{" << LatencyJson(side.latency) << "}"
        << ",\"last_error\":\"" << JsonEscape(side.last_error) << "\"";
    return out.str();
}

}  // namespace

// ---------------------------------------------------------------------------
// 业务函数：两侧 handler 共用
// ---------------------------------------------------------------------------

void RuntimeBench::ExecutePayload(std::uint64_t ms, std::uint64_t work) {
    if (ms > 0) {
        // GMP 侧：handler 在 Fiber 上 → hook 把 nanosleep 变成 park；
        // bento 侧：handler 在 worker 线程上 → 真阻塞该线程。
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
    if (work > 0) {
        const double value = BusyAccumulate(work);
        // 防止计算被 DCE：折进全局 sink。
        static std::atomic<std::uint64_t> sink{0};
        sink.fetch_add(static_cast<std::uint64_t>(value * 1e9) | 1ULL,
                       std::memory_order_relaxed);
    }
}

// ---------------------------------------------------------------------------
// RuntimeBench
// ---------------------------------------------------------------------------

RuntimeBench::RuntimeBench(go2cpp::Scheduler& scheduler, std::uint16_t gmp_port)
    : scheduler_(scheduler), gmp_port_(gmp_port) {}

RuntimeBench::~RuntimeBench() {
    if (worker_.joinable()) {
        worker_.join();
    }
    if (bento_started_.load(std::memory_order_acquire)) {
        bento_server_.Stop();
    }
}

bool RuntimeBench::StartBentoServer(std::string* error) {
    if (bento_started_.load(std::memory_order_acquire)) {
        return true;
    }
    go2cpp::bento::HttpServerConfig config;
    config.worker_threads = 4;
    const auto listened = bento_server_.Listen("127.0.0.1", 0, config);
    if (!listened.ok()) {
        *error = "bento Listen 失败: " + listened.message;
        return false;
    }
    bento_server_.OnRequest([](const go2cpp::http::Request& request) {
        if (request.path() != "/bench/payload") {
            return HttpError(go2cpp::http::Status::NotFound, "not-found",
                             "bento 对照服务只注册 /bench/payload");
        }
        const std::uint64_t ms = QueryU64(request.query(), "ms", 0, 0, 1000);
        const std::uint64_t work =
            QueryU64(request.query(), "work", 0, 0, 1'000'000);
        ExecutePayload(ms, work);
        return HttpJson("{\"ok\":true,\"runtime\":\"bento\"}");
    });
    const auto started = bento_server_.Start();
    if (!started.ok()) {
        *error = "bento Start 失败: " + started.message;
        return false;
    }
    bento_port_ = bento_server_.Port();
    bento_started_.store(true, std::memory_order_release);
    std::fprintf(stderr, "[demo01] bento 对照服务已启动 http://127.0.0.1:%u\n",
                 static_cast<unsigned>(bento_port_));
    return true;
}

std::uint16_t RuntimeBench::BentoTargetPort() const { return bento_port_; }

bool RuntimeBench::Running() const {
    return running_.load(std::memory_order_acquire);
}

std::string RuntimeBench::Start(std::uint64_t conc, std::uint64_t n,
                                const std::string& kind, std::uint64_t ms,
                                std::uint64_t work) {
    if (conc == 0 || conc > kMaxBenchConcurrency) {
        return "{\"ok\":false,\"error\":\"conc 必须在 1.." +
               std::to_string(kMaxBenchConcurrency) + "\"}";
    }
    if (n == 0 || n > kMaxBenchRequests) {
        return "{\"ok\":false,\"error\":\"n 必须在 1.." +
               std::to_string(kMaxBenchRequests) + "\"}";
    }
    if (kind != "io" && kind != "work") {
        return "{\"ok\":false,\"error\":\"kind 只支持 io / work\"}";
    }
    if (!bento_started_.load(std::memory_order_acquire)) {
        return "{\"ok\":false,\"error\":\"bento 对照服务未启动\"}";
    }
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true,
                                          std::memory_order_acq_rel)) {
        return "{\"ok\":false,\"error\":\"上一次压测仍在进行\"}";
    }
    BenchConfig config;
    config.conc = conc;
    config.n = n;
    config.kind = kind;
    config.ms = kind == "io" ? ms : 0;
    config.work = work;
    if (worker_.joinable()) {
        worker_.join();
    }
    worker_ = std::thread([this, config] { Run(config); });

    std::ostringstream out;
    out << "{\"ok\":true,\"accepted\":true,\"conc\":" << conc << ",\"n\":" << n
        << ",\"kind\":\"" << kind << "\",\"ms\":" << config.ms
        << ",\"work\":" << config.work
        << ",\"gmp_port\":" << gmp_port_
        << ",\"bento_port\":" << bento_port_
        << ",\"note\":\"两侧同时开跑，客户端为多线程 http::Client\"}";
    return out.str();
}

BenchSide RuntimeBench::BenchOne(const std::string& base,
                                 const BenchConfig& config,
                                 std::atomic<bool>* stop) {
    BenchSide side;
    side.total = config.n;
    std::atomic<std::uint64_t> next{0};
    std::atomic<std::uint64_t> done{0};
    std::atomic<std::uint64_t> ok{0};
    std::atomic<std::uint64_t> fail{0};
    std::atomic<std::uint64_t> retries{0};
    std::mutex latency_mutex;
    std::vector<double> latencies;
    latencies.reserve(static_cast<std::size_t>(config.n));
    std::string last_error;
    std::mutex error_mutex;

    const std::string url = base + "/bench/payload?ms=" +
                            std::to_string(config.ms) + "&work=" +
                            std::to_string(config.work);
    const auto started = Clock::now();
    std::vector<std::thread> workers;
    workers.reserve(static_cast<std::size_t>(config.conc));
    for (std::uint64_t i = 0; i < config.conc; ++i) {
        workers.emplace_back([&] {
            go2cpp::http::Client client(kClientTimeout);
            while (!stop->load(std::memory_order_relaxed)) {
                const std::uint64_t index =
                    next.fetch_add(1, std::memory_order_relaxed);
                if (index >= config.n) {
                    break;
                }
                const auto t0 = Clock::now();
                auto result = client.get(url);
                bool good =
                    result.ok() && result.response &&
                    static_cast<int>(result.response->status) >= 200 &&
                    static_cast<int>(result.response->status) < 400;
                if (!good) {
                    // 高并发短连接下偶发 EBADF（客户端侧）；重试一次并单独计数，
                    // 最终仍失败才计入 fail —— 不掩盖真实错误，也不虚报成功率。
                    retries.fetch_add(1, std::memory_order_relaxed);
                    result = client.get(url);
                    good = result.ok() && result.response &&
                           static_cast<int>(result.response->status) >= 200 &&
                           static_cast<int>(result.response->status) < 400;
                }
                const double elapsed =
                    std::chrono::duration<double, std::milli>(Clock::now() - t0)
                        .count();
                done.fetch_add(1, std::memory_order_relaxed);
                if (good) {
                    ok.fetch_add(1, std::memory_order_relaxed);
                } else {
                    fail.fetch_add(1, std::memory_order_relaxed);
                    std::lock_guard<std::mutex> lock(error_mutex);
                    if (last_error.empty()) {
                        last_error = result.message.empty()
                                         ? "non-2xx response"
                                         : result.message;
                    }
                }
                {
                    std::lock_guard<std::mutex> lock(latency_mutex);
                    latencies.push_back(elapsed);
                }
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }
    side.elapsed_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - started).count();
    side.done = done.load(std::memory_order_relaxed);
    side.ok = ok.load(std::memory_order_relaxed);
    side.fail = fail.load(std::memory_order_relaxed);
    side.retries = retries.load(std::memory_order_relaxed);
    side.last_error = last_error;
    side.latency = Summarize(std::move(latencies));
    FinalizeSide(&side);
    return side;
}

void RuntimeBench::Run(const BenchConfig& config) {
    BenchRun run;
    run.at = NowStamp();
    run.kind = config.kind;
    run.conc = config.conc;
    run.n = config.n;
    run.ms = config.ms;
    run.work = config.work;
    run.running = true;
    run.gmp.runtime = "GMP (IOManager fiber)";
    run.bento.runtime = "bento (HttpServer, 独立 IOManager 4P)";
    run.gmp.total = config.n;
    run.bento.total = config.n;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        current_ = run;
    }

    std::atomic<bool> stop{false};
    std::string gmp_error;
    const std::string gmp_base = "http://127.0.0.1:" + std::to_string(gmp_port_);
    const std::string bento_base =
        "http://127.0.0.1:" + std::to_string(bento_port_);

    BenchSide gmp_side;
    BenchSide bento_side;
    std::thread gmp_thread([&] { gmp_side = BenchOne(gmp_base, config, &stop); });
    std::thread bento_thread(
        [&] { bento_side = BenchOne(bento_base, config, &stop); });
    gmp_thread.join();
    bento_thread.join();
    (void)gmp_error;
    gmp_side.runtime = "GMP (IOManager fiber)";
    bento_side.runtime = "bento (HttpServer, 独立 IOManager 4P)";
    run.gmp = gmp_side;
    run.bento = bento_side;
    run.running = false;

    gmp_p50_curve_.Push(gmp_side.latency.p50);
    bento_p50_curve_.Push(bento_side.latency.p50);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        current_ = run;
        history_.push_front(run);
        while (history_.size() > kBenchHistoryRows) {
            history_.pop_back();
        }
    }
    running_.store(false, std::memory_order_release);
    std::fprintf(stderr,
                 "[demo01] bench done: gmp p50=%.2fms bento p50=%.2fms\n",
                 gmp_side.latency.p50, bento_side.latency.p50);
}

void RuntimeBench::Reset() {
    if (Running()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    current_ = BenchRun{};
    history_.clear();
    gmp_p50_curve_.Clear();
    bento_p50_curve_.Clear();
}

std::string RuntimeBench::StatusJson() {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto write_run = [](const BenchRun& run, std::ostringstream& out) {
        out << "{\"at\":\"" << JsonEscape(run.at) << "\""
            << ",\"kind\":\"" << JsonEscape(run.kind) << "\""
            << ",\"conc\":" << run.conc << ",\"n\":" << run.n
            << ",\"ms\":" << run.ms << ",\"work\":" << run.work
            << ",\"running\":" << (run.running ? "true" : "false")
            << ",\"gmp\":{" << SideJson(run.gmp) << "}"
            << ",\"bento\":{" << SideJson(run.bento) << "}}";
    };

    std::ostringstream out;
    out << "{\"running\":"
        << (running_.load(std::memory_order_acquire) ? "true" : "false")
        << ",\"gmp_port\":" << gmp_port_
        << ",\"bento_port\":" << bento_port_
        << ",\"bento_p_count\":4"
        << ",\"current\":";
    write_run(current_, out);
    out << ",\"history\":[";
    for (std::size_t i = 0; i < history_.size(); ++i) {
        if (i != 0) {
            out << ",";
        }
        write_run(history_[i], out);
    }
    out << "],\"curves\":{\"gmp_p50\":[";
    const auto gmp_curve = gmp_p50_curve_.Values();
    for (std::size_t i = 0; i < gmp_curve.size(); ++i) {
        if (i != 0) {
            out << ",";
        }
        out << Fmt(gmp_curve[i], 2);
    }
    out << "],\"bento_p50\":[";
    const auto bento_curve = bento_p50_curve_.Values();
    for (std::size_t i = 0; i < bento_curve.size(); ++i) {
        if (i != 0) {
            out << ",";
        }
        out << Fmt(bento_curve[i], 2);
    }
    out << "]}}";
    return out.str();
}

}  // namespace demo01
