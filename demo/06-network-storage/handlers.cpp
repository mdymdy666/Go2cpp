/**
 * @file handlers.cpp
 * @brief demo 06 的路由实现与后台任务启动器。
 *
 * ## 响应约定
 * - `/` 返回内嵌暗色 UI（HTML）；
 * - `/healthz` 返回 demo 标识与端口；
 * - `/api/…` 一律返回 `application/json; charset=utf-8` + `Cache-Control: no-store`；
 * - 启动失败返回 400/409 且 body 里带 `ok:false` 与 `error`，不抛异常。
 *
 * ## 并发约定
 * 所有 API 都是 GET（便于 curl 复现）。`/api/state` 与 `/api/logs` 只读；
 * 其余启动型 API 先抢 `g_busy`，抢不到返回 409。后台线程结束后把 stage
 * 置为 done，UI 的 500ms 轮询据此收尾。
 */

#include "handlers.hpp"

#include "net_bench.hpp"
#include "storage_bench.hpp"
#include "webui.hpp"

#include "go2cpp/network/http.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace demo06 {
namespace {

namespace http = go2cpp::http;

// ---------------------------------------------------------------------------
// 响应构造
// ---------------------------------------------------------------------------

/// @brief 统一 JSON 响应（禁缓存，方便 500ms 轮询）。
http::Response JsonResponse(std::string body,
                            http::Status status = http::Status::OK) {
    http::Response response;
    response.status = status;
    response.header.set("Content-Type", "application/json; charset=utf-8");
    response.header.set("Cache-Control", "no-store");
    response.body = std::move(body);
    return response;
}

/// @brief 统一 HTML 响应。
http::Response HtmlResponse(std::string body) {
    http::Response response;
    response.status = http::Status::OK;
    response.header.set("Content-Type", "text/html; charset=utf-8");
    response.header.set("Cache-Control", "no-store");
    response.body = std::move(body);
    return response;
}

/// @brief 失败 JSON：`{"ok":false,"error":"..."}`。
http::Response ErrorResponse(std::string message, http::Status status) {
    return JsonResponse("{\"ok\":false,\"error\":\"" + JsonEscape(message) + "\"}",
                        status);
}

// ---------------------------------------------------------------------------
// JSON 序列化
// ---------------------------------------------------------------------------

/// @brief 把 `LatencySeries` 序列化为 JSON 对象（不含外层花括号）。
std::string SeriesJson(const LatencySeries& series, bool with_histogram) {
    std::vector<double> sorted = series.samples;
    std::sort(sorted.begin(), sorted.end());
    const double p50 = PercentileSorted(sorted, 0.50);
    const double p90 = PercentileSorted(sorted, 0.90);
    const double p99 = PercentileSorted(sorted, 0.99);
    const double max_value = sorted.empty() ? 0.0 : sorted.back();

    char buf[512];
    std::string out = "{";
    std::snprintf(buf, sizeof(buf),
                  "\"total\":%zu,\"done\":%zu,\"ok\":%zu,\"fail\":%zu,"
                  "\"p50_ms\":%.3f,\"p90_ms\":%.3f,\"p99_ms\":%.3f,"
                  "\"avg_ms\":%.3f,\"max_ms\":%.3f,\"throughput\":%.2f,"
                  "\"elapsed_ms\":%.2f,\"bytes\":%llu,\"active\":%s,\"finished\":%s",
                  series.total, series.done, series.ok, series.fail, p50, p90, p99,
                  series.Avg(), max_value, series.Throughput(), series.elapsed_ms,
                  static_cast<unsigned long long>(series.bytes),
                  series.active ? "true" : "false",
                  series.finished ? "true" : "false");
    out += buf;
    out += ",\"last_error\":\"" + JsonEscape(series.last_error) + "\"";
    if (with_histogram) {
        const std::vector<int> buckets = series.Histogram(24, 10.0);
        out += ",\"histogram\":[";
        for (std::size_t i = 0; i < buckets.size(); ++i) {
            if (i != 0) {
                out += ",";
            }
            std::snprintf(buf, sizeof(buf),
                          "{\"bucket_ms\":%d,\"count\":%d}",
                          static_cast<int>(i) * 10, buckets[i]);
            out += buf;
        }
        out += "]";
    }
    out += "}";
    return out;
}

/// @brief 步骤时间线。
std::string StepsJson(const std::vector<StepLog>& steps) {
    std::string out = "[";
    for (std::size_t i = 0; i < steps.size(); ++i) {
        if (i != 0) {
            out += ",";
        }
        char buf[128];
        std::snprintf(buf, sizeof(buf),
                      "{\"at\":\"%s\",\"step\":\"%s\",\"ok\":%s,\"ms\":%.1f,"
                      "\"detail\":\"%s\"}",
                      JsonEscape(steps[i].at).c_str(), JsonEscape(steps[i].step).c_str(),
                      steps[i].ok ? "true" : "false", steps[i].ms,
                      JsonEscape(steps[i].detail).c_str());
        out += buf;
    }
    out += "]";
    return out;
}

/// @brief 组装 `/api/state`：全部卡片的当前快照。
std::string BuildStateJson() {
    std::lock_guard<std::mutex> lock(State().mu);
    AppState& state = State();
    std::string out = "{\"ok\":true";
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  ",\"generation\":%llu,\"stage\":\"%s\",\"busy\":%s,"
                  "\"started_at\":%lld,\"last_error\":\"%s\"",
                  static_cast<unsigned long long>(state.run_generation),
                  JsonEscape(state.stage).c_str(),
                  g_busy.load(std::memory_order_relaxed) ? "true" : "false",
                  static_cast<long long>(state.started_at),
                  JsonEscape(state.last_error).c_str());
    out += buf;

    // ---- net ----
    out += ",\"net\":{\"running\":";
    out += state.net_running ? "true" : "false";
    out += ",\"ran\":";
    out += state.net_ran ? "true" : "false";
    out += ",\"cells_done\":" + std::to_string(state.net_cells_done);
    out += ",\"cells_total\":" + std::to_string(state.net_cells_total);
    out += ",\"active_index\":" + std::to_string(state.net_active_index);
    out += ",\"config\":{";
    out += "\"url\":\"" + JsonEscape(state.net_config.url) + "\"";
    out += ",\"count\":" + std::to_string(state.net_config.count);
    out += ",\"timeout_ms\":" + std::to_string(state.net_config.timeout_ms);
    out += ",\"retry\":" + std::to_string(state.net_config.retry);
    out += ",\"concs\":[";
    for (std::size_t i = 0; i < state.net_config.concs.size(); ++i) {
        if (i != 0) {
            out += ",";
        }
        out += std::to_string(state.net_config.concs[i]);
    }
    out += "]}";
    out += ",\"cells\":[";
    for (std::size_t i = 0; i < state.net_cells.size(); ++i) {
        if (i != 0) {
            out += ",";
        }
        out += "{\"conc\":" + std::to_string(state.net_cells[i].conc);
        out += ",\"mode\":\"" + JsonEscape(state.net_cells[i].mode) + "\"";
        out += ",\"stats\":" + SeriesJson(state.net_cells[i].stats, true);
        out += "}";
    }
    out += "]}";

    // ---- h2 ----
    out += ",\"h2\":{\"ok\":";
    out += state.h2.ok ? "true" : "false";
    out += ",\"skipped\":";
    out += state.h2.skipped ? "true" : "false";
    out += ",\"requests\":" + std::to_string(state.h2.requests);
    out += ",\"h1\":" + SeriesJson(state.h2.h1, false);
    out += ",\"h2\":" + SeriesJson(state.h2.h2, false);
    std::snprintf(buf, sizeof(buf), ",\"h1_bytes\":%llu,\"h2_bytes\":%llu",
                  static_cast<unsigned long long>(state.h2.h1_bytes),
                  static_cast<unsigned long long>(state.h2.h2_bytes));
    out += buf;
    std::snprintf(buf, sizeof(buf), ",\"hpack_ratio\":%.3f", state.h2.hpack_ratio);
    out += buf;
    out += ",\"note\":\"" + JsonEscape(state.h2.note) + "\"";
    out += ",\"error\":\"" + JsonEscape(state.h2.error) + "\"}";

    // ---- io ----
    out += ",\"io\":{\"ok\":";
    out += state.io.ok ? "true" : "false";
    out += ",\"skipped\":";
    out += state.io.skipped ? "true" : "false";
    out += ",\"backend\":\"" + JsonEscape(state.io.backend) + "\"";
    out += ",\"rounds\":" + std::to_string(state.io.rounds);
    out += ",\"registered_peak\":" + std::to_string(state.io.registered_peak);
    std::snprintf(buf, sizeof(buf), ",\"waits\":%llu,\"ready_events\":%llu,\"timeouts\":%llu",
                  static_cast<unsigned long long>(state.io.waits),
                  static_cast<unsigned long long>(state.io.ready_events),
                  static_cast<unsigned long long>(state.io.timeouts));
    out += buf;
    out += ",\"wake\":" + SeriesJson(state.io.wake, false);
    out += ",\"note\":\"" + JsonEscape(state.io.note) + "\"";
    out += ",\"error\":\"" + JsonEscape(state.io.error) + "\"}";

    // ---- sqlite ----
    out += ",\"sqlite\":{\"ok\":";
    out += state.sqlite.ok ? "true" : "false";
    out += ",\"path\":\"" + JsonEscape(state.sqlite.path) + "\"";
    out += ",\"rows\":" + std::to_string(state.sqlite.rows);
    std::snprintf(buf, sizeof(buf),
                  ",\"tx_ms\":%.2f,\"per_row_ms\":%.2f,\"speedup\":%.3f,"
                  "\"wal_bytes\":%llu,\"db_bytes\":%llu",
                  state.sqlite.tx_ms, state.sqlite.per_row_ms, state.sqlite.speedup,
                  static_cast<unsigned long long>(state.sqlite.wal_bytes),
                  static_cast<unsigned long long>(state.sqlite.db_bytes));
    out += buf;
    std::snprintf(buf, sizeof(buf),
                  ",\"page_count\":%lld,\"page_size\":%lld,\"total_rows\":%lld,"
                  "\"freelist\":%lld",
                  static_cast<long long>(state.sqlite.page_count),
                  static_cast<long long>(state.sqlite.page_size),
                  static_cast<long long>(state.sqlite.total_rows),
                  static_cast<long long>(state.sqlite.freelist));
    out += buf;
    out += ",\"journal_mode\":\"" + JsonEscape(state.sqlite.journal_mode) + "\"";
    out += ",\"synchronous\":\"" + JsonEscape(state.sqlite.synchronous) + "\"";
    out += ",\"error\":\"" + JsonEscape(state.sqlite.error) + "\"";
    out += ",\"page_ok\":";
    out += state.sqlite.page_ok ? "true" : "false";
    out += ",\"page_offset\":" + std::to_string(state.sqlite.page_offset);
    out += ",\"page_limit\":" + std::to_string(state.sqlite.page_limit);
    out += ",\"page_total\":" + std::to_string(state.sqlite.page_total);
    std::snprintf(buf, sizeof(buf), ",\"page_ms\":%.3f", state.sqlite.page_ms);
    out += buf;
    out += ",\"page_error\":\"" + JsonEscape(state.sqlite.page_error) + "\"";
    out += ",\"page\":[";
    for (std::size_t i = 0; i < state.sqlite.page.size(); ++i) {
        if (i != 0) {
            out += ",";
        }
        out += "[";
        for (std::size_t j = 0; j < state.sqlite.page[i].size(); ++j) {
            if (j != 0) {
                out += ",";
            }
            out += "\"" + JsonEscape(state.sqlite.page[i][j]) + "\"";
        }
        out += "]";
    }
    out += "]}";

    // ---- kv ----
    out += ",\"kv\":{\"ok\":";
    out += state.kv.ok ? "true" : "false";
    out += ",\"path\":\"" + JsonEscape(state.kv.path) + "\"";
    out += ",\"keys\":" + std::to_string(state.kv.keys);
    std::snprintf(buf, sizeof(buf),
                  ",\"put_ms\":%.2f,\"get_ms\":%.2f,\"scan_ms\":%.2f,"
                  "\"flush_ms\":%.2f",
                  state.kv.put_ms, state.kv.get_ms, state.kv.scan_ms,
                  state.kv.flush_ms);
    out += buf;
    std::snprintf(buf, sizeof(buf),
                  ",\"written\":%zu,\"hits\":%zu,\"misses\":%zu,\"scanned\":%zu",
                  state.kv.written, state.kv.hits, state.kv.misses, state.kv.scanned);
    out += buf;
    std::snprintf(buf, sizeof(buf),
                  ",\"wal_bytes\":%llu,\"sstable_count\":%llu,"
                  "\"memtable_bytes\":%llu,\"memtable_flushes\":%llu,"
                  "\"compactions\":%llu,\"gets\":%llu,\"put_ops\":%llu,"
                  "\"bloom_negatives\":%llu",
                  static_cast<unsigned long long>(state.kv.wal_bytes),
                  static_cast<unsigned long long>(state.kv.sstable_count),
                  static_cast<unsigned long long>(state.kv.memtable_bytes),
                  static_cast<unsigned long long>(state.kv.memtable_flushes),
                  static_cast<unsigned long long>(state.kv.compactions),
                  static_cast<unsigned long long>(state.kv.gets),
                  static_cast<unsigned long long>(state.kv.put_ops),
                  static_cast<unsigned long long>(state.kv.bloom_negatives));
    out += buf;
    out += ",\"error\":\"" + JsonEscape(state.kv.error) + "\"}";

    // ---- pub ----
    out += ",\"pub\":{\"ok\":";
    out += state.pub.ok ? "true" : "false";
    out += ",\"host\":\"" + JsonEscape(state.pub.host) + "\"";
    out += ",\"port\":" + std::to_string(state.pub.port);
    std::snprintf(buf, sizeof(buf), ",\"connect_ms\":%.3f", state.pub.connect_ms);
    out += buf;
    out += ",\"note\":\"" + JsonEscape(state.pub.note) + "\"";
    out += ",\"error\":\"" + JsonEscape(state.pub.error) + "\"";
    out += ",\"at\":\"" + JsonEscape(state.pub.at) + "\"}";

    out += ",\"steps\":" + StepsJson(state.steps);
    out += "}";
    return out;
}

/// @brief 组装 `/api/logs`：最近 100 条（最新在前）。
std::string BuildLogsJson() {
    std::lock_guard<std::mutex> lock(State().mu);
    std::string out = "{\"ok\":true,\"logs\":[";
    char buf[256];
    bool first = true;
    for (const auto& log : State().logs) {
        if (!first) {
            out += ",";
        }
        first = false;
        std::snprintf(buf, sizeof(buf),
                      "{\"at\":\"%s\",\"phase\":\"%s\",\"status\":%d,\"ms\":%.3f,"
                      "\"attempts\":%d,\"ok\":%s,\"error\":\"%s\"}",
                      log.at.c_str(), JsonEscape(log.phase).c_str(), log.status,
                      log.ms, log.attempts, log.ok ? "true" : "false",
                      JsonEscape(log.error).c_str());
        out += buf;
    }
    out += "]}";
    return out;
}

// ---------------------------------------------------------------------------
// 参数解析
// ---------------------------------------------------------------------------

/// @brief 取查询参数，缺省/空串返回 fallback。
std::string QueryValue(const std::unordered_map<std::string, std::string>& query,
                       const char* key, const std::string& fallback) {
    const auto it = query.find(key);
    return it == query.end() || it->second.empty() ? fallback : it->second;
}

/// @brief 从请求解析 HTTP/1.1 压测参数。
NetConfig ParseNetConfig(const http::Request& request) {
    const auto query = ParseQuery(request.query());
    NetConfig cfg;
    cfg.url = QueryValue(query, "url", kDefaultTarget);
    cfg.timeout_ms = QueryInt(query, "timeout", 3000, 100, 30000);
    cfg.retry = QueryInt(query, "retry", 0, 0, 5);
    cfg.count = static_cast<std::size_t>(QueryInt(query, "count", 100, 1,
                                                  static_cast<int>(kMaxCount)));
    cfg.concs = ParseIntList(QueryValue(query, "concs", "1,10,50,100"), 4);
    return cfg;
}

// ---------------------------------------------------------------------------
// handler
// ---------------------------------------------------------------------------

http::Response HandleIndex(const http::Request& /*request*/) {
    http::Response response = HtmlResponse(kIndexHtml);
    response.header.set("X-Demo", "go2cpp-06-network-storage");
    return response;
}

http::Response HandleHealthz(const http::Request& /*request*/) {
    return JsonResponse(
        "{\"ok\":true,\"demo\":\"06-network-storage\",\"port\":30306,"
        "\"backends\":[\"http/1.1\",\"http/2(memory)\",\"epoll\",\"sqlite\",\"kv\"]}");
}

http::Response HandleState(const http::Request& /*request*/) {
    return JsonResponse(BuildStateJson());
}

http::Response HandleLogs(const http::Request& /*request*/) {
    return JsonResponse(BuildLogsJson());
}

http::Response HandleNetRun(const http::Request& request) {
    const NetConfig cfg = ParseNetConfig(request);
    std::string reason;
    const ParsedUrl parsed = ParseUrl(cfg.url);
    if (!parsed.ok || !IsReadOnlyTarget(parsed, &reason)) {
        return ErrorResponse(reason, http::Status::BadRequest);
    }
    if (!StartHttp1Matrix(cfg)) {
        return ErrorResponse("已有基准在运行，请等它结束", http::Status::Conflict);
    }
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "{\"ok\":true,\"started\":true,\"url\":\"%s\",\"count\":%zu,"
                  "\"concs\":%zu}",
                  JsonEscape(cfg.url).c_str(), cfg.count, cfg.concs.size());
    return JsonResponse(buf);
}

http::Response HandleH2Run(const http::Request& request) {
    const auto query = ParseQuery(request.query());
    const int count = QueryInt(query, "count", 600, 1, 20000);
    if (!StartH2Comparison(static_cast<std::size_t>(count))) {
        return ErrorResponse("已有基准在运行，请等它结束", http::Status::Conflict);
    }
    return JsonResponse("{\"ok\":true,\"started\":true,\"count\":" +
                        std::to_string(count) + "}");
}

http::Response HandleIoRun(const http::Request& request) {
    const auto query = ParseQuery(request.query());
    const int rounds = QueryInt(query, "rounds", 300, 1, 5000);
    if (!StartIoProbe(static_cast<std::size_t>(rounds))) {
        return ErrorResponse("已有基准在运行，请等它结束", http::Status::Conflict);
    }
    return JsonResponse("{\"ok\":true,\"started\":true,\"rounds\":" +
                        std::to_string(rounds) + "}");
}

http::Response HandleSqliteRun(const http::Request& request) {
    const auto query = ParseQuery(request.query());
    const int rows = QueryInt(query, "rows", 10000, 100, 50000);
    if (!StartSqliteBench(static_cast<std::size_t>(rows))) {
        return ErrorResponse("已有基准在运行，请等它结束", http::Status::Conflict);
    }
    return JsonResponse("{\"ok\":true,\"started\":true,\"rows\":" +
                        std::to_string(rows) + "}");
}

http::Response HandleSqlitePage(const http::Request& request) {
    const auto query = ParseQuery(request.query());
    const int offset = QueryInt(query, "offset", 0, 0, 1000000);
    const int limit = QueryInt(query, "limit", 20, 1, 100);
    RunSqlitePage(static_cast<std::size_t>(offset), static_cast<std::size_t>(limit));
    std::string page_error;
    bool page_ok = false;
    {
        std::lock_guard<std::mutex> lock(State().mu);
        page_ok = State().sqlite.page_ok;
        page_error = State().sqlite.page_error;
    }
    if (!page_ok) {
        return ErrorResponse(page_error.empty() ? "分页查询失败" : page_error,
                             http::Status::InternalError);
    }
    return JsonResponse(BuildStateJson());
}

http::Response HandleKvRun(const http::Request& request) {
    const auto query = ParseQuery(request.query());
    const int keys = QueryInt(query, "keys", 20000, 100, 200000);
    if (!StartKvBench(static_cast<std::size_t>(keys))) {
        return ErrorResponse("已有基准在运行，请等它结束", http::Status::Conflict);
    }
    return JsonResponse("{\"ok\":true,\"started\":true,\"keys\":" +
                        std::to_string(keys) + "}");
}

http::Response HandlePubRun(const http::Request& /*request*/) {
    if (!StartPublicProbe()) {
        return ErrorResponse("已有基准在运行，请等它结束", http::Status::Conflict);
    }
    return JsonResponse("{\"ok\":true,\"started\":true}");
}

http::Response HandlePubClear(const http::Request& /*request*/) {
    {
        std::lock_guard<std::mutex> lock(State().mu);
        State().pub = PublicProbe{};
    }
    return JsonResponse("{\"ok\":true,\"cleared\":true}");
}

http::Response HandleRunAll(const http::Request& request) {
    const NetConfig cfg = ParseNetConfig(request);
    std::string reason;
    const ParsedUrl parsed = ParseUrl(cfg.url);
    if (!parsed.ok || !IsReadOnlyTarget(parsed, &reason)) {
        return ErrorResponse(reason, http::Status::BadRequest);
    }
    if (!StartRunAll(cfg)) {
        return ErrorResponse("已有基准在运行，请等它结束", http::Status::Conflict);
    }
    return JsonResponse("{\"ok\":true,\"started\":true,\"all\":true}");
}

http::Response HandleReset(const http::Request& /*request*/) {
    std::string error;
    if (!ResetAll(&error)) {
        return ErrorResponse(error, http::Status::Conflict);
    }
    return JsonResponse("{\"ok\":true,\"reset\":true}");
}

http::Response HandleNotFound(const http::Request& request) {
    return ErrorResponse("not found: " + request.path(), http::Status::NotFound);
}

}  // namespace

// ---------------------------------------------------------------------------
// 启动器
// ---------------------------------------------------------------------------

bool StartHttp1Matrix(const NetConfig& config) {
    if (!TryBeginBench("net")) {
        return false;
    }
    std::thread([config] {
        RunHttp1Matrix(config);
        EndBench("done");
    }).detach();
    return true;
}

bool StartH2Comparison(std::size_t requests) {
    if (!TryBeginBench("h2")) {
        return false;
    }
    std::thread([requests] {
        RunH2Comparison(requests);
        EndBench("done");
    }).detach();
    return true;
}

bool StartIoProbe(std::size_t rounds) {
    if (!TryBeginBench("io")) {
        return false;
    }
    std::thread([rounds] {
        RunIoProbe(rounds);
        EndBench("done");
    }).detach();
    return true;
}

bool StartSqliteBench(std::size_t rows) {
    if (!TryBeginBench("sqlite")) {
        return false;
    }
    std::thread([rows] {
        RunSqliteBench(rows);
        EndBench("done");
    }).detach();
    return true;
}

bool StartKvBench(std::size_t keys) {
    if (!TryBeginBench("kv")) {
        return false;
    }
    std::thread([keys] {
        RunKvBench(keys);
        EndBench("done");
    }).detach();
    return true;
}

bool StartPublicProbe() {
    if (!TryBeginBench("pub")) {
        return false;
    }
    std::thread([] {
        RunPublicProbe();
        EndBench("done");
    }).detach();
    return true;
}

bool StartRunAll(const NetConfig& config) {
    if (!TryBeginBench("all")) {
        return false;
    }
    std::thread([config] {
        {
            const auto t0 = Clock::now();
            RunHttp1Matrix(config);
            bool all_ok = true;
            {
                std::lock_guard<std::mutex> lock(State().mu);
                for (const auto& cell : State().net_cells) {
                    all_ok = all_ok && cell.stats.fail == 0 && cell.stats.done > 0;
                }
            }
            AddStep("http1", all_ok, MsSince(t0),
                    "并发档 " + std::to_string(config.concs.size()) + " × 2 模式");
        }
        {
            const auto t0 = Clock::now();
            RunH2Comparison(600);
            bool ok = false;
            {
                std::lock_guard<std::mutex> lock(State().mu);
                ok = State().h2.ok;
            }
            AddStep("http2", ok, MsSince(t0), "HTTP/2 vs HTTP/1.1 内存回环");
        }
        {
            const auto t0 = Clock::now();
            RunIoProbe(300);
            bool ok = false;
            {
                std::lock_guard<std::mutex> lock(State().mu);
                ok = State().io.ok || State().io.skipped;
            }
            AddStep("epoll", ok, MsSince(t0), "IOBackend 注册/等待");
        }
        {
            const auto t0 = Clock::now();
            RunSqliteBench(10000);
            bool ok = false;
            {
                std::lock_guard<std::mutex> lock(State().mu);
                ok = State().sqlite.ok;
            }
            AddStep("sqlite", ok, MsSince(t0), "事务 vs 逐条 1 万条");
        }
        {
            const auto t0 = Clock::now();
            RunKvBench(20000);
            bool ok = false;
            {
                std::lock_guard<std::mutex> lock(State().mu);
                ok = State().kv.ok;
            }
            AddStep("kv", ok, MsSince(t0), "写/读/遍历/Flush");
        }
        EndBench("done");
    }).detach();
    return true;
}

bool ResetAll(std::string* error) {
    std::lock_guard<std::mutex> lock(State().mu);
    if (g_busy.load(std::memory_order_relaxed)) {
        *error = "基准运行中，拒绝清空";
        return false;
    }
    AppState& state = State();
    state.net_cells.clear();
    state.net_current = NetCell{};
    state.net_active_index = -1;
    state.net_cells_done = 0;
    state.net_cells_total = 0;
    state.net_running = false;
    state.net_ran = false;
    state.h2 = H2Result{};
    state.io = IoProbeResult{};
    state.sqlite = SqliteResult{};
    state.kv = KvResult{};
    state.pub = PublicProbe{};
    state.logs.clear();
    state.steps.clear();
    state.stage = "idle";
    state.last_error.clear();
    state.started_at = 0;
    return true;
}

void RegisterRoutes(go2cpp::http::Server& server) {
    server.route(http::Method::Get, "/", HandleIndex);
    server.route(http::Method::Get, "/healthz", HandleHealthz);
    server.route(http::Method::Get, "/api/state", HandleState);
    server.route(http::Method::Get, "/api/logs", HandleLogs);
    server.route(http::Method::Get, "/api/net/run", HandleNetRun);
    server.route(http::Method::Get, "/api/h2/run", HandleH2Run);
    server.route(http::Method::Get, "/api/io/run", HandleIoRun);
    server.route(http::Method::Get, "/api/sqlite/run", HandleSqliteRun);
    server.route(http::Method::Get, "/api/sqlite/page", HandleSqlitePage);
    server.route(http::Method::Get, "/api/kv/run", HandleKvRun);
    server.route(http::Method::Get, "/api/pub/run", HandlePubRun);
    server.route(http::Method::Get, "/api/pub/clear", HandlePubClear);
    server.route(http::Method::Get, "/api/run-all", HandleRunAll);
    server.route(http::Method::Get, "/api/reset", HandleReset);
    server.set_fallback(HandleNotFound);
}

}  // namespace demo06
