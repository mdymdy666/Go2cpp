/**
 * @file baseline_probe.cpp
 * @brief 30201 外部基座实例探针实现：真实 HTTP + 基座 JSON 解析。
 */
#include "baseline_probe.hpp"

#include "go2cpp/json/document.hpp"
#include "go2cpp/json/parser.hpp"

#include <algorithm>
#include <cstdio>
#include <string_view>
#include <utility>

namespace demo01 {

namespace {

namespace http = go2cpp::http;
namespace json = go2cpp::json;

/// @brief 单次探测的 HTTP 超时（不可达时不能拖住 UI 太久）。
constexpr std::chrono::milliseconds kProbeTimeout{900};

/// @brief 采样间隔（独立线程，不是 Fiber）。
constexpr std::chrono::milliseconds kSampleEvery{1500};

/// @brief UI 曲线保留的点数。
constexpr std::size_t kMaxPoints = 60;

std::int64_t ReadInt64(const json::Value& object, const char* key,
                       std::int64_t fallback = 0) {
    std::int64_t value = 0;
    if (object.Find(key).As(value)) {
        return value;
    }
    return fallback;
}

int ReadInt(const json::Value& object, const char* key, int fallback = 0) {
    return static_cast<int>(ReadInt64(object, key, fallback));
}

std::uint64_t ReadU64(const json::Value& object, const char* key) {
    const std::int64_t value = ReadInt64(object, key, 0);
    return value > 0 ? static_cast<std::uint64_t>(value) : 0;
}

std::string ReadText(const json::Value& object, const char* key) {
    std::string_view view;
    if (object.Find(key).As(view)) {
        return std::string(view);
    }
    return {};
}

/// @brief 解析 JSON 文本；失败时给出可读原因（不抛异常）。
bool ParseJson(const std::string& body, json::Document* document,
               std::string* error) {
    json::Parser parser;
    go2cpp::ErrorPtr parse_error;
    if (!parser.Parse(body, *document, parse_error)) {
        *error = parse_error ? parse_error->Message() : "json parser rejected body";
        return false;
    }
    if (document->Empty() || !document->Root().IsObject()) {
        *error = "json root is not an object";
        return false;
    }
    return true;
}

/// @brief 30201 的 curl 复核命令（错误提示里原样给出）。
constexpr const char* kSchedulerHint =
    "curl -s http://127.0.0.1:30201/debug/scheduler | head -c 200（只读 30201，"
    "不要重启或 kill 它）";
constexpr const char* kEventsHint =
    "curl -s http://127.0.0.1:30201/debug/events | head -c 200（只读 30201）";

}  // namespace

BaselineProbe::BaselineProbe(std::string host, std::uint16_t port, int local_pid)
    : host_(std::move(host)), port_(port), local_pid_(local_pid) {}

BaselineProbe::~BaselineProbe() { Stop(); }

void BaselineProbe::Start() {
    if (started_) {
        return;
    }
    started_ = true;
    // 启动时同步抓一次：30201 可用时 UI 首帧就有真实数字；不可用时 900ms
    // 超时后照常启动，错误结构化展示，不阻塞主服务。
    RefreshNow();
    sampler_ = std::thread([this] { Loop(); });
}

void BaselineProbe::Stop() {
    stop_.store(true, std::memory_order_release);
    if (sampler_.joinable()) {
        sampler_.join();
    }
    started_ = false;
}

void BaselineProbe::Loop() {
    constexpr auto kSleepStep = std::chrono::milliseconds(100);
    constexpr int kSteps = static_cast<int>(kSampleEvery / kSleepStep);
    while (!stop_.load(std::memory_order_acquire)) {
        for (int i = 0; i < kSteps && !stop_.load(std::memory_order_acquire); ++i) {
            std::this_thread::sleep_for(kSleepStep);
        }
        if (stop_.load(std::memory_order_acquire)) {
            break;
        }
        RefreshNow();
    }
}

bool BaselineProbe::RefreshNow() {
    BaselineSample sample = ProbeOnce(host_, port_, kProbeTimeout);
    std::lock_guard<std::mutex> lock(mutex_);
    last_ = sample;
    if (sample.ok) {
        last_ok_ = sample;
        ever_ok_ = true;
    }
    BaselinePoint point;
    point.at_ms = sample.fetched_at_ms;
    point.ok = sample.ok;
    point.pid = sample.pid;
    point.runnable = sample.runnable_total;
    point.event_seq = sample.event_seq_last;
    point.park_total = sample.park_total;
    history_.push_back(point);
    if (history_.size() > kMaxPoints) {
        history_.erase(history_.begin());
    }
    return sample.ok;
}

BaselineSample BaselineProbe::ProbeOnce(const std::string& host,
                                        std::uint16_t port,
                                        std::chrono::milliseconds timeout) {
    BaselineSample sample;
    sample.fetched_at_ms = NowMs();
    const auto started = Clock::now();
    const std::string base = "http://" + host + ":" + std::to_string(port);

    auto fail = [&sample, &started](std::string code, std::string message,
                                    std::string endpoint, std::string hint) {
        sample.ok = false;
        sample.error.code = std::move(code);
        sample.error.message = std::move(message);
        sample.error.endpoint = std::move(endpoint);
        sample.error.hint = std::move(hint);
        sample.error.at_ms = NowMs();
        sample.latency_ms = static_cast<std::uint64_t>(
            std::chrono::duration<double, std::milli>(Clock::now() - started)
                .count());
    };

    http::Client client(timeout);

    // ---- /debug/scheduler ----
    const std::string scheduler_url = base + "/debug/scheduler";
    auto scheduler_result = client.get(scheduler_url);
    if (!scheduler_result.ok()) {
        fail("unreachable",
             scheduler_result.message.empty() ? "connect/get failed"
                                              : scheduler_result.message,
             "/debug/scheduler", kSchedulerHint);
        return sample;
    }
    if (scheduler_result.response->status != http::Status::OK) {
        fail("http-status",
             "HTTP " + std::to_string(
                           static_cast<int>(scheduler_result.response->status)),
             "/debug/scheduler", kSchedulerHint);
        return sample;
    }
    if (scheduler_result.response->body.empty()) {
        fail("empty-body", "response body is empty", "/debug/scheduler",
             kSchedulerHint);
        return sample;
    }

    json::Document scheduler_doc;
    std::string parse_error;
    if (!ParseJson(scheduler_result.response->body, &scheduler_doc,
                   &parse_error)) {
        fail("parse-failed", parse_error, "/debug/scheduler", kSchedulerHint);
        return sample;
    }
    const json::Value scheduler_root = scheduler_doc.Root();
    const json::Value scheduler = scheduler_root.Find("scheduler");
    if (!scheduler.IsObject()) {
        fail("parse-failed", "missing object field `scheduler`",
             "/debug/scheduler", kSchedulerHint);
        return sample;
    }

    sample.pid = ReadInt(scheduler_root, "pid");
    sample.uptime_ms = ReadU64(scheduler_root, "uptime_ns") / 1'000'000ULL;
    sample.scheduler_schema = ReadText(scheduler_root, "schema");
    sample.processor_count = ReadInt(scheduler, "processor_count");
    sample.worker_count = ReadInt(scheduler, "worker_count");
    sample.runnable_total = ReadU64(scheduler, "runnable_total");
    sample.runnable_global = ReadU64(scheduler, "runnable_global");
    const json::Value metrics = scheduler.Find("metrics");
    if (metrics.IsObject()) {
        sample.task_runs = ReadU64(metrics, "task_runs");
    }

    // ---- /debug/events ----
    const std::string events_url = base + "/debug/events";
    auto events_result = client.get(events_url);
    if (!events_result.ok()) {
        fail("unreachable",
             events_result.message.empty() ? "connect/get failed"
                                           : events_result.message,
             "/debug/events", kEventsHint);
        return sample;
    }
    if (events_result.response->status != http::Status::OK) {
        fail("http-status",
             "HTTP " + std::to_string(
                           static_cast<int>(events_result.response->status)),
             "/debug/events", kEventsHint);
        return sample;
    }
    if (events_result.response->body.empty()) {
        fail("empty-body", "response body is empty", "/debug/events",
             kEventsHint);
        return sample;
    }

    json::Document events_doc;
    if (!ParseJson(events_result.response->body, &events_doc, &parse_error)) {
        fail("parse-failed", parse_error, "/debug/events", kEventsHint);
        return sample;
    }
    const json::Value events_root = events_doc.Root();
    const json::Value events = events_root.Find("events");
    if (!events.IsObject()) {
        fail("parse-failed", "missing object field `events`", "/debug/events",
             kEventsHint);
        return sample;
    }

    sample.published_events = ReadU64(events_root, "published_events");
    sample.events_schema = ReadText(events_root, "schema");
    sample.event_seq_last = ReadU64(events, "seq_last");
    sample.event_count = ReadU64(events, "event_count");
    sample.event_capacity = ReadU64(events, "capacity");
    const json::Value totals = events.Find("totals");
    if (totals.IsObject()) {
        sample.park_total = ReadU64(totals, "park_total");
        sample.park_return_total = ReadU64(totals, "park_return_total");
        sample.wake_total = ReadU64(totals, "wake_total");
        sample.enqueue_total = ReadU64(totals, "enqueue_total");
        sample.steal_ok_total = ReadU64(totals, "steal_ok_total");
        sample.g_created_total = ReadU64(totals, "g_created_total");
        sample.g_completed_total = ReadU64(totals, "g_completed_total");
    }

    sample.ok = true;
    sample.latency_ms = static_cast<std::uint64_t>(
        std::chrono::duration<double, std::milli>(Clock::now() - started)
            .count());
    return sample;
}

std::string BaselineProbe::StatusJson() {
    BaselineSample view;
    bool ever_ok = false;
    std::vector<BaselinePoint> history;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        view = last_;
        ever_ok = ever_ok_;
        if (!last_.ok && ever_ok) {
            // 最近一次失败但历史成功过：展示最后一次成功的数据 + 错误详情，
            // 页面不会因为一个坏帧白屏或把数字清零。
            view = last_ok_;
            view.ok = false;
            view.error = last_.error;
            view.latency_ms = last_.latency_ms;
        }
        history = history_;
    }

    const std::uint64_t now = NowMs();
    const std::uint64_t age_ms =
        now > view.fetched_at_ms ? now - view.fetched_at_ms : 0;
    const bool same_process = view.pid != 0 && view.pid == local_pid_;

    std::string body;
    body.reserve(4096);
    body += "{\"schema\":\"go2cpp.demo01.baseline/1\"";
    body += ",\"ok\":";
    body += view.ok ? "true" : "false";
    body += ",\"stale\":";
    body += (!view.ok && ever_ok) ? "true" : "false";
    body += ",\"same_process\":";
    body += same_process ? "true" : "false";
    body += ",\"local_pid\":" + std::to_string(local_pid_);
    body += ",\"external_pid\":" + std::to_string(view.pid);
    body += ",\"age_ms\":" + std::to_string(age_ms);
    body += ",\"latency_ms\":" + std::to_string(view.latency_ms);
    body += ",\"fetched_at_ms\":" + std::to_string(view.fetched_at_ms);
    body += ",\"source\":{\"host\":";
    body += Quote(host_);
    body += ",\"port\":" + std::to_string(port_);
    body += ",\"scheduler_endpoint\":\"/debug/scheduler\"";
    body += ",\"events_endpoint\":\"/debug/events\"}";
    body += ",\"provenance\":{";
    body += "\"pid\":\"/debug/scheduler\",\"processor_count\":\"/debug/scheduler\"";
    body += ",\"worker_count\":\"/debug/scheduler\"";
    body += ",\"runnable_total\":\"/debug/scheduler\"";
    body += ",\"task_runs\":\"/debug/scheduler\"";
    body += ",\"published_events\":\"/debug/events\"";
    body += ",\"event_seq_last\":\"/debug/events\"";
    body += ",\"park_total\":\"/debug/events\",\"wake_total\":\"/debug/events\"";
    body += ",\"g_created_total\":\"/debug/events\"}";
    body += ",\"scheduler\":{\"schema\":" + Quote(view.scheduler_schema);
    body += ",\"processor_count\":" + std::to_string(view.processor_count);
    body += ",\"worker_count\":" + std::to_string(view.worker_count);
    body += ",\"runnable_total\":" + std::to_string(view.runnable_total);
    body += ",\"runnable_global\":" + std::to_string(view.runnable_global);
    body += ",\"task_runs\":" + std::to_string(view.task_runs);
    body += ",\"uptime_ms\":" + std::to_string(view.uptime_ms) + "}";
    body += ",\"events\":{\"schema\":" + Quote(view.events_schema);
    body += ",\"published\":" + std::to_string(view.published_events);
    body += ",\"seq_last\":" + std::to_string(view.event_seq_last);
    body += ",\"event_count\":" + std::to_string(view.event_count);
    body += ",\"capacity\":" + std::to_string(view.event_capacity);
    body += ",\"totals\":{\"park_total\":" + std::to_string(view.park_total);
    body += ",\"park_return_total\":" +
            std::to_string(view.park_return_total);
    body += ",\"wake_total\":" + std::to_string(view.wake_total);
    body += ",\"enqueue_total\":" + std::to_string(view.enqueue_total);
    body += ",\"steal_ok_total\":" + std::to_string(view.steal_ok_total);
    body += ",\"g_created_total\":" +
            std::to_string(view.g_created_total);
    body += ",\"g_completed_total\":" +
            std::to_string(view.g_completed_total);
    body += "}}";
    if (!view.ok) {
        body += ",\"error\":{\"code\":" + Quote(view.error.code);
        body += ",\"message\":" + Quote(view.error.message);
        body += ",\"endpoint\":" + Quote(view.error.endpoint);
        body += ",\"hint\":" + Quote(view.error.hint);
        body += ",\"at_ms\":" + std::to_string(view.error.at_ms) + "}";
    } else {
        body += ",\"error\":null";
    }
    body += ",\"history\":[";
    const std::size_t first =
        history.size() > 24 ? history.size() - 24 : 0;
    for (std::size_t i = first; i < history.size(); ++i) {
        if (i != first) {
            body += ',';
        }
        const BaselinePoint& point = history[i];
        body += "{\"at_ms\":" + std::to_string(point.at_ms);
        body += ",\"ok\":";
        body += point.ok ? "true" : "false";
        body += ",\"pid\":" + std::to_string(point.pid);
        body += ",\"runnable\":" + std::to_string(point.runnable);
        body += ",\"event_seq\":" + std::to_string(point.event_seq);
        body += ",\"park_total\":" + std::to_string(point.park_total);
        body += "}";
    }
    body += "]}";
    return body;
}

std::string BaselineProbe::DetailJson() { return StatusJson(); }

bool BaselineProbe::Ok() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_.ok;
}

int BaselineProbe::ExternalPid() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ever_ok_ ? last_ok_.pid : 0;
}

}  // namespace demo01
