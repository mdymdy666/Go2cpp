/**
 * @file all_scenarios.cpp
 * @brief 一键全场景：锁对照 + 双运行时对照，输出可复算的并排表。
 */
#include "all_scenarios.hpp"

#include "go2cpp/json/document.hpp"
#include "go2cpp/json/parser.hpp"

#include <chrono>
#include <sstream>
#include <string_view>
#include <utility>

namespace demo01 {

namespace {

namespace json = go2cpp::json;

using namespace std::chrono_literals;

constexpr std::uint64_t kLockTimeoutMs = 25'000;
constexpr std::uint64_t kBenchTimeoutMs = 70'000;

std::int64_t JInt(const json::Value& object, const char* key,
                  std::int64_t fallback = 0) {
    std::int64_t value = 0;
    return object.Find(key).As(value) ? value : fallback;
}

double JDouble(const json::Value& object, const char* key) {
    double value = 0.0;
    if (object.Find(key).As(value)) {
        return value;
    }
    const std::int64_t integer = JInt(object, key, 0);
    return static_cast<double>(integer);
}

bool JBool(const json::Value& object, const char* key, bool fallback = false) {
    bool value = false;
    return object.Find(key).As(value) ? value : fallback;
}

std::string JText(const json::Value& object, const char* key) {
    std::string_view view;
    return object.Find(key).As(view) ? std::string(view) : std::string();
}

bool ParseObject(const std::string& body, json::Document* document) {
    json::Parser parser;
    go2cpp::ErrorPtr error;
    if (!parser.Parse(body, *document, error)) {
        return false;
    }
    return !document->Empty() && document->Root().IsObject();
}

struct LockParsed {
    bool valid{false};
    std::uint64_t n{0};
    std::uint64_t concurrency{0};
    std::uint64_t sync_completed{0};
    std::uint64_t std_completed{0};
    double sync_ops{0.0};
    double std_ops{0.0};
    double sync_p50_us{0.0};
    double std_p50_us{0.0};
    bool std_leaked{false};
    std::string verdict;
};

LockParsed ParseLockStatus(const std::string& body) {
    LockParsed parsed;
    json::Document document;
    if (!ParseObject(body, &document)) {
        return parsed;
    }
    const json::Value last = document.Root().Find("last");
    if (!last.IsObject()) {
        return parsed;
    }
    const json::Value sync_side = last.Find("sync_mutex");
    const json::Value std_side = last.Find("std_mutex");
    parsed.valid = sync_side.IsObject() && std_side.IsObject();
    parsed.n = static_cast<std::uint64_t>(JInt(last, "n"));
    parsed.concurrency =
        static_cast<std::uint64_t>(JInt(last, "concurrency"));
    parsed.sync_completed =
        static_cast<std::uint64_t>(JInt(sync_side, "completed"));
    parsed.std_completed =
        static_cast<std::uint64_t>(JInt(std_side, "completed"));
    parsed.sync_ops = JDouble(sync_side, "ops_per_sec");
    parsed.std_ops = JDouble(std_side, "ops_per_sec");
    parsed.sync_p50_us = JDouble(sync_side, "p50_us");
    parsed.std_p50_us = JDouble(std_side, "p50_us");
    parsed.std_leaked = JBool(std_side, "thread_leaked");
    parsed.verdict = JText(last, "verdict");
    return parsed;
}

struct BenchParsed {
    bool valid{false};
    std::uint64_t n{0};
    std::uint64_t conc{0};
    std::uint64_t gmp_done{0};
    std::uint64_t bento_done{0};
    double gmp_p50{0.0};
    double bento_p50{0.0};
    double gmp_tp{0.0};
    double bento_tp{0.0};
    double gmp_error_rate{0.0};
    double bento_error_rate{0.0};
};

BenchParsed ParseBenchStatus(const std::string& body) {
    BenchParsed parsed;
    json::Document document;
    if (!ParseObject(body, &document)) {
        return parsed;
    }
    const json::Value current = document.Root().Find("current");
    if (!current.IsObject()) {
        return parsed;
    }
    const json::Value gmp = current.Find("gmp");
    const json::Value bento = current.Find("bento");
    const json::Value gmp_latency = gmp.Find("latency");
    const json::Value bento_latency = bento.Find("latency");
    parsed.valid = gmp.IsObject() && bento.IsObject();
    parsed.n = static_cast<std::uint64_t>(JInt(current, "n"));
    parsed.conc = static_cast<std::uint64_t>(JInt(current, "conc"));
    parsed.gmp_done = static_cast<std::uint64_t>(JInt(gmp, "done"));
    parsed.bento_done = static_cast<std::uint64_t>(JInt(bento, "done"));
    parsed.gmp_p50 = JDouble(gmp_latency, "p50_ms");
    parsed.bento_p50 = JDouble(bento_latency, "p50_ms");
    parsed.gmp_tp = JDouble(gmp, "throughput");
    parsed.bento_tp = JDouble(bento, "throughput");
    parsed.gmp_error_rate = JDouble(gmp, "error_rate");
    parsed.bento_error_rate = JDouble(bento, "error_rate");
    return parsed;
}

std::string Winner(double left, double right, bool lower_is_better) {
    if (left <= 0.0 && right <= 0.0) {
        return {};
    }
    if (left == right) {
        return "tie";
    }
    const bool left_win = lower_is_better ? (left < right) : (left > right);
    return left_win ? "left" : "right";
}

ScenarioRow MakeRow(std::string group, std::string metric, double left,
                    double right, std::string unit, std::string left_label,
                    std::string right_label, std::string winner,
                    std::string note) {
    ScenarioRow row;
    row.group = std::move(group);
    row.metric = std::move(metric);
    row.left = left;
    row.right = right;
    row.unit = std::move(unit);
    row.left_label = std::move(left_label);
    row.right_label = std::move(right_label);
    row.winner = std::move(winner);
    row.note = std::move(note);
    return row;
}

const char* StageLabel(int stage) {
    switch (stage) {
        case 1:
            return "锁对照运行中";
        case 2:
            return "双运行时对照运行中";
        case 3:
            return "完成";
        case 4:
            return "失败";
        default:
            return "空闲";
    }
}

}  // namespace

AllScenarios::AllScenarios(LockCompare& lock_compare, RuntimeBench& bench)
    : lock_compare_(lock_compare), bench_(bench) {}

AllScenarios::~AllScenarios() { Stop(); }

std::string AllScenarios::Start(const ScenarioParams& params) {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) {
        return "{\"ok\":false,\"error\":\"busy\",\"stage\":" +
               std::to_string(stage_.load(std::memory_order_acquire)) +
               ",\"detail\":\"全场景正在运行，先等它结束（或点清零）\"}";
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        params_ = params;
        rows_.clear();
        started_at_ = NowStamp();
        finished_at_.clear();
        note_.clear();
        error_.clear();
        elapsed_ms_ = 0;
    }
    stage_.store(1, std::memory_order_release);
    stop_.store(false, std::memory_order_release);
    // 上一次运行结束的 std::thread 仍是 joinable；直接移动赋值会 std::terminate。
    // 旧线程此时已结束，join() 立即返回（与 RuntimeBench/LockCompare 同款处理）。
    if (worker_.joinable()) {
        worker_.join();
    }
    worker_ = std::thread([this, params] { Run(params); });
    std::ostringstream out;
    out << "{\"ok\":true,\"running\":true,\"stage\":1"
        << ",\"params\":{\"lock_n\":" << params.lock_n
        << ",\"lock_conc\":" << params.lock_conc
        << ",\"bench_n\":" << params.bench_n
        << ",\"bench_conc\":" << params.bench_conc
        << ",\"bench_ms\":" << params.bench_ms
        << ",\"bench_work\":" << params.bench_work << "}"
        << ",\"note\":\"已启动：锁对照 → 双运行时对照；完成后同一端点回读对照表\"}";
    return out.str();
}

void AllScenarios::Run(ScenarioParams params) {
    const auto started = Clock::now();
    auto finish = [this](bool ok, std::string error) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            finished_at_ = NowStamp();
            error_ = std::move(error);
        }
        stage_.store(ok ? 3 : 4, std::memory_order_release);
        running_.store(false, std::memory_order_release);
    };

    // ---- 阶段 1：锁对照 ----
    if (stop_.load(std::memory_order_acquire)) {
        finish(false, "stopped before lock compare");
        return;
    }
    if (!lock_compare_.Running()) {
        lock_compare_.Start(params.lock_n, params.lock_conc);
    }
    if (!WaitLockCompare(kLockTimeoutMs)) {
        finish(false, "lockcompare timeout after " +
                          std::to_string(kLockTimeoutMs) + "ms");
        return;
    }
    const LockParsed lock = ParseLockStatus(lock_compare_.StatusJson());
    {
        std::lock_guard<std::mutex> lock_guard(mutex_);
        if (!lock.valid) {
            error_ = "lockcompare 未返回 last 结果（可能被清零或启动失败）";
        } else {
            rows_.push_back(MakeRow(
                "lock", "ops", static_cast<double>(lock.sync_completed),
                static_cast<double>(lock.std_completed), "ops", "sync::Mutex",
                "std::mutex",
                Winner(static_cast<double>(lock.sync_completed),
                       static_cast<double>(lock.std_completed), false),
                "同 n=" + std::to_string(lock.n) +
                    "，并发=" + std::to_string(lock.concurrency)));
            rows_.push_back(MakeRow(
                "lock", "P50", lock.sync_p50_us, lock.std_p50_us, "us",
                "sync::Mutex", "std::mutex",
                Winner(lock.sync_p50_us, lock.std_p50_us, true),
                "每次加锁等待的中位值"));
            rows_.push_back(MakeRow(
                "lock", "std 线程泄漏", 0.0, lock.std_leaked ? 1.0 : 0.0,
                "bool", "sync::Mutex", "std::mutex", {},
                lock.verdict));
        }
    }

    // ---- 阶段 2：双运行时对照 ----
    stage_.store(2, std::memory_order_release);
    if (stop_.load(std::memory_order_acquire)) {
        finish(false, "stopped before runtime bench");
        return;
    }
    if (!bench_.Running()) {
        bench_.Start(params.bench_conc, params.bench_n, "io", params.bench_ms,
                     params.bench_work);
    }
    if (!WaitBench(kBenchTimeoutMs)) {
        finish(false, "bench timeout after " + std::to_string(kBenchTimeoutMs) +
                          "ms");
        return;
    }
    const BenchParsed bench = ParseBenchStatus(bench_.StatusJson());
    {
        std::lock_guard<std::mutex> lock_guard(mutex_);
        if (!bench.valid) {
            if (error_.empty()) {
                error_ = "bench 未返回 current 结果";
            }
        } else {
            rows_.push_back(MakeRow(
                "bench", "P50", bench.gmp_p50, bench.bento_p50, "ms",
                "GMP (30301)", "bento (临时端口)",
                Winner(bench.gmp_p50, bench.bento_p50, true),
                "同端点 /bench/payload，conc=" + std::to_string(bench.conc) +
                    "，n=" + std::to_string(bench.n)));
            rows_.push_back(MakeRow(
                "bench", "吞吐", bench.gmp_tp, bench.bento_tp, "req/s",
                "GMP (30301)", "bento (临时端口)",
                Winner(bench.gmp_tp, bench.bento_tp, false),
                "两侧客户端线程同时压，共享同一台机器"));
            rows_.push_back(MakeRow(
                "bench", "错误率", bench.gmp_error_rate * 100.0,
                bench.bento_error_rate * 100.0, "%", "GMP (30301)",
                "bento (临时端口)",
                Winner(bench.gmp_error_rate, bench.bento_error_rate, true),
                "bento 短连接偶发 EBADF 会如实计入"));
            rows_.push_back(MakeRow(
                "bench", "完成数", static_cast<double>(bench.gmp_done),
                static_cast<double>(bench.bento_done), "req", "GMP (30301)",
                "bento (临时端口)", {},
                "n=" + std::to_string(bench.n) + "，ms=" +
                    std::to_string(params.bench_ms) + "，work=" +
                    std::to_string(params.bench_work)));
        }
        elapsed_ms_ = static_cast<std::uint64_t>(
            std::chrono::duration<double, std::milli>(Clock::now() - started)
                .count());
        note_ = "已完成；参数原样回显，可用同一组 params 复跑";
    }
    finish(true, {});
}

bool AllScenarios::WaitLockCompare(std::uint64_t timeout_ms) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (lock_compare_.Running()) {
        if (stop_.load(std::memory_order_acquire) || Clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(50ms);
    }
    return true;
}

bool AllScenarios::WaitBench(std::uint64_t timeout_ms) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (bench_.Running()) {
        if (stop_.load(std::memory_order_acquire) || Clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(50ms);
    }
    return true;
}

std::string AllScenarios::StatusJson() {
    std::lock_guard<std::mutex> lock(mutex_);
    const int stage = stage_.load(std::memory_order_acquire);
    std::ostringstream out;
    out << "{\"schema\":\"go2cpp.demo01.allscenarios/1\""
        << ",\"running\":"
        << (running_.load(std::memory_order_acquire) ? "true" : "false")
        << ",\"stage\":" << stage << ",\"stage_label\":\"" << StageLabel(stage)
        << "\""
        << ",\"started_at\":\"" << JsonEscape(started_at_) << "\""
        << ",\"finished_at\":\"" << JsonEscape(finished_at_) << "\""
        << ",\"elapsed_ms\":" << elapsed_ms_
        << ",\"params\":{\"lock_n\":" << params_.lock_n
        << ",\"lock_conc\":" << params_.lock_conc
        << ",\"bench_n\":" << params_.bench_n
        << ",\"bench_conc\":" << params_.bench_conc
        << ",\"bench_ms\":" << params_.bench_ms
        << ",\"bench_work\":" << params_.bench_work << "}"
        << ",\"rows\":[";
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        if (i != 0) {
            out << ',';
        }
        const ScenarioRow& row = rows_[i];
        out << "{\"group\":\"" << JsonEscape(row.group) << "\""
            << ",\"metric\":\"" << JsonEscape(row.metric) << "\""
            << ",\"left\":" << Fmt(row.left, 3)
            << ",\"right\":" << Fmt(row.right, 3)
            << ",\"unit\":\"" << JsonEscape(row.unit) << "\""
            << ",\"left_label\":\"" << JsonEscape(row.left_label) << "\""
            << ",\"right_label\":\"" << JsonEscape(row.right_label) << "\""
            << ",\"winner\":\"" << JsonEscape(row.winner) << "\""
            << ",\"note\":\"" << JsonEscape(row.note) << "\"}";
    }
    out << "]"
        << ",\"error\":\"" << JsonEscape(error_) << "\""
        << ",\"note\":\"" << JsonEscape(note_) << "\"}";
    return out.str();
}

void AllScenarios::Reset() {
    if (running_.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    rows_.clear();
    params_ = ScenarioParams{};
    started_at_.clear();
    finished_at_.clear();
    note_.clear();
    error_.clear();
    elapsed_ms_ = 0;
    stage_.store(0, std::memory_order_release);
}

bool AllScenarios::Running() const {
    return running_.load(std::memory_order_acquire);
}

void AllScenarios::Stop() {
    stop_.store(true, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
    running_.store(false, std::memory_order_release);
    stage_.store(0, std::memory_order_release);
}

}  // namespace demo01
