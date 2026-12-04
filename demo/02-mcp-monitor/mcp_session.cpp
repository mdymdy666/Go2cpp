/**
 * @file mcp_session.cpp
 * @brief 会话层实现：initialize 鉴权、-32001 错误帧、审计与调用历史。
 */

#include "mcp_session.hpp"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace demo02 {
namespace {

using go2cpp::mcp::RpcError;

/// 构造一个 JSON-RPC 错误帧（string dump）。
std::string ErrorFrame(const json& id, RpcError code, const std::string& message) {
    json extra = json::object();
    extra["code"] = static_cast<int>(code);
    return go2cpp::mcp::MakeError(id, code, message, std::move(extra))
        .dump(-1, ' ', false, json::error_handler_t::replace);
}

/// 从响应里取 `result.content[0].text`（MCP 文本块）。
std::string FirstContentText(const json& result) {
    if (!result.is_object() || !result.contains("content") ||
        !result["content"].is_array() || result["content"].empty()) {
        return {};
    }
    const json& first = result["content"][0];
    if (first.is_object() && first.contains("text") && first["text"].is_string()) {
        return first["text"].get<std::string>();
    }
    return {};
}

}  // namespace

// ---------------------------------------------------------------------------
// AuditLog
// ---------------------------------------------------------------------------

AuditLog::AuditLog(std::size_t capacity)
    : capacity_(capacity == 0U ? 1U : capacity) {}

void AuditLog::Add(std::string level, std::string message) {
    Entry entry;
    entry.time = NowStamp();
    entry.level = std::move(level);
    entry.message = std::move(message);

    // 审计的第一出口是 stderr：stdio 模式下 stdout 只能有协议帧。
    std::fprintf(stderr, "[demo02][%s][%s] %s\n", entry.level.c_str(),
                 entry.time.c_str(), entry.message.c_str());

    std::lock_guard<std::mutex> lock(mutex_);
    entries_.push_back(std::move(entry));
    while (entries_.size() > capacity_) {
        entries_.pop_front();
    }
}

json AuditLog::ToJson(std::size_t limit) const {
    json out = json::object();
    out["entries"] = json::array();
    const auto snapshot = Snapshot(limit);
    for (const std::string& line : snapshot) {
        // Snapshot 返回的是 "time level message" 拼好的行；这里再拆不划算，
        // 直接作为 message 输出，UI 用等宽字体展示。
        out["entries"].push_back(json{{"line", line}});
    }
    out["total"] = snapshot.size();
    out["capacity"] = capacity_;
    return out;
}

std::vector<std::string> AuditLog::Snapshot(std::size_t limit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out;
    const std::size_t take =
        (limit == 0U || limit > entries_.size()) ? entries_.size() : limit;
    const std::size_t begin = entries_.size() - take;
    out.reserve(take);
    for (std::size_t i = begin; i < entries_.size(); ++i) {
        const Entry& entry = entries_[i];
        out.push_back("[" + entry.time + "] [" + entry.level + "] " + entry.message);
    }
    return out;
}

std::size_t AuditLog::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

// ---------------------------------------------------------------------------
// McpSession
// ---------------------------------------------------------------------------

McpSession::McpSession(SessionOptions options)
    : options_(std::move(options)),
      tools_(ToolOptions{options_.repo_root, options_.gmp_base,
                         kMaxToolTextBytes}),
      history_(200, options_.api_key),
      audit_(300),
      started_ms_(NowUnixMs()) {}

bool McpSession::Initialize(std::string& error) {
    if (options_.api_key.empty()) {
        error = "MCP_API_KEY 为空：拒绝启动（不会生成默认 key）";
        return false;
    }
    if (options_.repo_root.empty()) {
        error = "仓库根为空：无法初始化 file_read";
        return false;
    }
    tools_.RegisterAll(registry_);

    go2cpp::mcp::ServerOptions server_options;
    server_options.name = std::string(kServerName);
    server_options.version = DEMO02_VERSION;
    server_options.protocol_version = std::string(kProtocolVersion);
    server_options.workers = 1;  // 本 demo 的 stdio 是单会话，HTTP 自己并行
    server_options.verbose = false;
    server_ = std::make_unique<go2cpp::mcp::Server>(server_options, registry_);

    audit_.Add("info", "MCP 会话初始化：server=" + std::string(kServerName) +
                           " protocol=" + std::string(kProtocolVersion) +
                           " tools=" + std::to_string(registry_.tool_count()) +
                           " key_fingerprint=" + KeyFingerprint());
    history_.Add(HistoryEntry{0, 0, "", EntryKind::kLifecycle, EntrySource::kStdio,
                              "lifecycle", "{}", true, 0, "", 0,
                              "server started; tools=" +
                                  std::to_string(registry_.tool_count())});
    return true;
}

std::string McpSession::KeyFingerprint() const {
    return Fingerprint(options_.api_key);
}

bool McpSession::CheckKey(std::string_view key) const {
    if (options_.api_key.empty() || key.empty()) {
        return false;
    }
    return ConstantTimeEqual(key, options_.api_key);
}

std::string McpSession::ExtractKey(const json& document) {
    if (!document.is_object()) {
        return {};
    }
    const auto params_it = document.find("params");
    if (params_it == document.end() || !params_it->is_object()) {
        return {};
    }
    const json& params = *params_it;
    // 1) 规范扩展点：params._meta.apiKey
    if (params.contains("_meta") && params["_meta"].is_object()) {
        const json& meta = params["_meta"];
        if (meta.contains("apiKey") && meta["apiKey"].is_string()) {
            return meta["apiKey"].get<std::string>();
        }
    }
    // 2) 兼容 Python 参考实现：params.meta.apiKey
    if (params.contains("meta") && params["meta"].is_object()) {
        const json& meta = params["meta"];
        if (meta.contains("apiKey") && meta["apiKey"].is_string()) {
            return meta["apiKey"].get<std::string>();
        }
    }
    // 3) 最直观：params.apiKey
    if (params.contains("apiKey") && params["apiKey"].is_string()) {
        return params["apiKey"].get<std::string>();
    }
    return {};
}

std::optional<std::string> McpSession::HandleStdioLine(const std::string& raw,
                                                       EntrySource source) {
    return Process(raw, source, stdio_authorized_.load(std::memory_order_relaxed),
                   /*allow_key_in_request=*/true);
}

std::string McpSession::HandleHttpLine(const std::string& raw,
                                       std::string_view presented_key,
                                       EntrySource source) {
    const auto started = Clock::now();
    if (!CheckKey(presented_key)) {
        json document = json::parse(raw, nullptr, false);
        json id = nullptr;
        std::string method = "unknown";
        if (document.is_object()) {
            if (document.contains("id")) {
                id = document["id"];
            }
            if (document.contains("method") && document["method"].is_string()) {
                method = document["method"].get<std::string>();
            }
        }
        const std::int64_t elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started)
                .count();
        const std::string presented =
            presented_key.empty() ? "<empty>" : Fingerprint(presented_key);
        audit_.Add("warn", "HTTP 鉴权失败：method=" + method + " key=" + presented);
        RecordHistory(EntryKind::kError, source, method, "{}", false, -32001,
                      "unauthorized: invalid api key", elapsed, "");
        return ErrorFrame(id, RpcError::kToolNotFound,
                          "unauthorized: invalid api key");
    }
    const auto response = Process(raw, source, /*authorized=*/true,
                                  /*allow_key_in_request=*/false);
    return response.value_or(std::string{});
}

std::optional<std::string> McpSession::Process(const std::string& raw,
                                               EntrySource source, bool authorized,
                                               bool allow_key_in_request) {
    const auto started = Clock::now();
    const auto elapsed_ms = [&started] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() -
                                                                     started)
            .count();
    };

    json document = json::parse(raw, nullptr, false);
    if (document.is_discarded() || !document.is_object()) {
        auto response = server_->HandleMessage(raw);
        RecordHistory(EntryKind::kError, source, "parse", "{}", false, -32700,
                      "parse error: 不是合法 JSON-RPC 对象", elapsed_ms(), "");
        audit_.Add("warn", "收到非法 JSON-RPC 帧（已回 -32700）");
        return response;
    }

    const std::string method =
        document.contains("method") && document["method"].is_string()
            ? document["method"].get<std::string>()
            : std::string{};
    const bool has_id = document.contains("id");
    const json id = has_id ? document["id"] : json(nullptr);

    // ---- initialize：唯一的认证入口 -------------------------------------
    if (method == "initialize") {
        const std::string embedded_key = ExtractKey(document);
        const bool key_ok = authorized || (allow_key_in_request && CheckKey(embedded_key));
        if (!key_ok) {
            const std::string presented =
                embedded_key.empty() ? "<empty>" : Fingerprint(embedded_key);
            audit_.Add("warn", "initialize 被拒绝：API key 无效（" + presented + "）");
            RecordHistory(EntryKind::kError, source, "initialize", "{}", false,
                          -32001, "unauthorized: invalid api key", elapsed_ms(), "");
            if (!has_id) {
                return std::nullopt;  // initialize 是通知：按规范不回
            }
            return ErrorFrame(id, RpcError::kToolNotFound,
                              "unauthorized: invalid api key");
        }
        if (source == EntrySource::kStdio || source == EntrySource::kClient) {
            stdio_authorized_.store(true, std::memory_order_relaxed);
        }
        auto response = server_->HandleMessage(raw);
        if (!response) {
            return std::nullopt;
        }
        json parsed = json::parse(*response, nullptr, false);
        bool ok = true;
        int code = 0;
        std::string error;
        std::string preview;
        InspectResponse(parsed, ok, code, error, preview);
        std::string client_info;
        if (document.contains("params") && document["params"].is_object()) {
            const json& params = document["params"];
            if (params.contains("clientInfo") && params["clientInfo"].is_object()) {
                client_info = params["clientInfo"].value("name", "unknown");
            }
        }
        RecordHistory(EntryKind::kInitialize, source, "initialize",
                      RedactJsonDump(json{{"clientInfo", client_info}},
                                     options_.api_key),
                      ok, code, error, elapsed_ms(),
                      "protocol=" + std::string(kProtocolVersion) +
                          (client_info.empty() ? "" : "; client=" + client_info));
        audit_.Add("info", "initialize 成功：source=" + SourceName(source) +
                               " client=" + (client_info.empty() ? "unknown"
                                                                 : client_info));
        return response;
    }

    // ---- 其余方法：stdio 会话必须先 initialize ---------------------------
    if (!authorized && !stdio_authorized_.load(std::memory_order_relaxed)) {
        const std::string embedded_key = ExtractKey(document);
        if (allow_key_in_request && CheckKey(embedded_key)) {
            stdio_authorized_.store(true, std::memory_order_relaxed);
        } else {
            const std::string presented =
                embedded_key.empty() ? "<empty>" : Fingerprint(embedded_key);
            audit_.Add("warn", "未授权请求被拒绝：method=" + method + " key=" +
                                   presented);
            RecordHistory(EntryKind::kError, source, method, "{}", false, -32001,
                          "unauthorized: initialize with apiKey first",
                          elapsed_ms(), "");
            if (!has_id) {
                return std::nullopt;
            }
            return ErrorFrame(id, RpcError::kToolNotFound,
                              "unauthorized: initialize with apiKey first");
        }
    }

    auto response = server_->HandleMessage(raw);
    if (!response) {
        return std::nullopt;  // 通知（如 notifications/initialized）
    }

    if (method == "tools/call") {
        std::string tool_name;
        json arguments = json::object();
        if (document.contains("params") && document["params"].is_object()) {
            const json& params = document["params"];
            if (params.contains("name") && params["name"].is_string()) {
                tool_name = params["name"].get<std::string>();
            }
            if (params.contains("arguments") && params["arguments"].is_object()) {
                arguments = params["arguments"];
            }
        }
        json parsed = json::parse(*response, nullptr, false);
        bool ok = false;
        int code = 0;
        std::string error;
        std::string preview;
        InspectResponse(parsed, ok, code, error, preview);
        RecordHistory(EntryKind::kToolCall, source, tool_name,
                      RedactJsonDump(arguments, options_.api_key), ok, code, error,
                      elapsed_ms(), preview);
        {
            std::lock_guard<std::mutex> lock(stats_mutex_);
            ++total_calls_;
            total_elapsed_ms_ += elapsed_ms();
            if (!ok) {
                ++failed_calls_;
            }
        }
        audit_.Add(ok ? "info" : "warn",
                   "tools/call " + (tool_name.empty() ? "<empty>" : tool_name) +
                       " -> " + (ok ? "ok" : ("error(-" +
                                              std::to_string(std::abs(code)) + ")")) +
                       " " + std::to_string(elapsed_ms()) + "ms");
    }
    return response;
}

void McpSession::InspectResponse(const json& response, bool& ok, int& rpc_code,
                                 std::string& error, std::string& preview) {
    ok = false;
    rpc_code = 0;
    error.clear();
    preview.clear();
    if (!response.is_object()) {
        error = "响应不是 JSON 对象";
        return;
    }
    if (response.contains("error") && response["error"].is_object()) {
        const json& err = response["error"];
        rpc_code = err.value("code", 0);
        error = err.value("message", "JSON-RPC error");
        return;
    }
    if (!response.contains("result")) {
        error = "响应缺少 result";
        return;
    }
    const json& result = response["result"];
    const bool is_error = result.is_object() && result.value("isError", false);
    std::string text = FirstContentText(result);
    preview = OneLine(text, 240);
    if (is_error) {
        error = preview.empty() ? "工具返回 isError=true" : preview;
        // 工具在 structuredContent.error_code 里放了 JSON-RPC 语义码
        // （-32602 参数/安全拒绝、-32000 依赖不可用），历史表/UI 直接复用。
        if (result.contains("structuredContent") &&
            result["structuredContent"].is_object()) {
            rpc_code = result["structuredContent"].value("error_code", 0);
        }
        return;
    }
    ok = true;
}

void McpSession::RecordHistory(EntryKind kind, EntrySource source,
                               std::string tool, std::string arguments, bool ok,
                               int rpc_code, std::string error,
                               std::int64_t elapsed_ms, std::string preview) {
    HistoryEntry entry;
    entry.kind = kind;
    entry.source = source;
    entry.tool = std::move(tool);
    entry.arguments = std::move(arguments);
    entry.ok = ok;
    entry.rpc_code = rpc_code;
    entry.error = std::move(error);
    entry.elapsed_ms = elapsed_ms;
    entry.preview = std::move(preview);
    history_.Add(std::move(entry));
}

json McpSession::ToolsJson() const {
    return registry_.ToolList();
}

json McpSession::HistoryJson(std::size_t limit) const {
    return history_.ToJson(limit);
}

json McpSession::AuditJson(std::size_t limit) const {
    return audit_.ToJson(limit);
}

json McpSession::StatusJson() const {
    std::uint64_t calls = 0;
    std::uint64_t failed = 0;
    std::int64_t elapsed = 0;
    {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        calls = total_calls_;
        failed = failed_calls_;
        elapsed = total_elapsed_ms_;
    }
    json out = json::object();
    out["ok"] = true;
    out["demo"] = std::string(kDemoName);
    out["version"] = DEMO02_VERSION;
    out["port"] = options_.port;
    out["uptime_ms"] = NowUnixMs() - started_ms_;
    out["protocol_version"] = std::string(kProtocolVersion);
    out["server"] = json{{"name", std::string(kServerName)},
                         {"version", DEMO02_VERSION}};
    out["auth"] = json{{"configured", true},
                       {"fingerprint", KeyFingerprint()},
                       {"plaintext_logged", false}};
    out["tools"] = registry_.tool_count();
    out["tool_names"] = ToolSet::Names();
    out["history"] = history_.size();
    out["audit"] = audit_.size();
    out["stdio_authorized"] =
        stdio_authorized_.load(std::memory_order_relaxed);
    out["calls"] = json{{"total", calls},
                        {"failed", failed},
                        {"avg_ms", calls == 0 ? 0.0
                                              : static_cast<double>(elapsed) /
                                                    static_cast<double>(calls)}};
    out["repo_root"] = options_.repo_root;
    out["gmp_base"] = options_.gmp_base;
    return out;
}

json McpSession::StatsJson() const {
    std::lock_guard<std::mutex> lock(stats_mutex_);
    return json{{"total", total_calls_},
                {"failed", failed_calls_},
                {"avg_ms", total_calls_ == 0
                               ? 0.0
                               : static_cast<double>(total_elapsed_ms_) /
                                     static_cast<double>(total_calls_)}};
}

json McpSession::GmpSummary() {
    go2cpp::mcp::ToolContext context;
    context.arguments = json::object();
    const auto result = tools_.GmpStatus(context);
    json payload = result.structured.is_object() ? result.structured : json::object();
    // 失败时 structured 形如 {ok:false, error_code, message, gmp:{...}}；
    // 成功时 structured 就是 gmp 负载本身。
    if (payload.contains("gmp") && payload["gmp"].is_object()) {
        payload = payload["gmp"];
    }

    json summary = json::object();
    summary["available"] = payload.value("available", false);
    summary["base"] = options_.gmp_base;
    summary["cached"] = payload.value("cached", false);
    if (!payload.value("available", false)) {
        summary["error"] = payload.value("error", "30201 不可达");
        payload["summary"] = std::move(summary);
        return payload;
    }

    const json endpoints = payload.value("endpoints", json::object());
    const auto endpoint_body = [&endpoints](const char* path) -> json {
        const auto it = endpoints.find(path);
        if (it == endpoints.end() || !it->is_object() || !it->value("ok", false)) {
            return json(nullptr);
        }
        const auto body_it = it->find("body");
        if (body_it == it->end() || !body_it->is_object()) {
            return json(nullptr);
        }
        return *body_it;
    };

    // /debug/scheduler：P/M/G 的核心指标。
    if (const json body = endpoint_body("/debug/scheduler"); body.is_object()) {
        summary["scheduler_ok"] = true;
        if (body.contains("scheduler") && body["scheduler"].is_object()) {
            const json& scheduler = body["scheduler"];
            summary["p"] = scheduler.value("processor_count", 0);
            summary["m"] = scheduler.value("worker_count", 0);
            summary["running"] = scheduler.value("running", false);
            summary["runnable_total"] = scheduler.value("runnable_total", 0);
            summary["global_queue"] = scheduler.value("runnable_global", 0);
            summary["tasks"] = scheduler.contains("tasks") &&
                                       scheduler["tasks"].is_array()
                                   ? scheduler["tasks"].size()
                                   : 0U;
            summary["machines"] = scheduler.contains("machines") &&
                                          scheduler["machines"].is_array()
                                      ? scheduler["machines"].size()
                                      : 0U;
            summary["seq"] = scheduler.value("seq_at_end", 0);
            // 任务书要求的原始结构：30201 的 runqueue 是
            // {"local_total": N, "global": M}；同时给出 processor_count /
            // worker_count 规范字段名，外部脚本不必猜 p/m 缩写。
            if (scheduler.contains("runqueue") && scheduler["runqueue"].is_object()) {
                const json& runqueue = scheduler["runqueue"];
                summary["runqueue"] =
                    json{{"local_total", runqueue.value("local_total", 0)},
                         {"global", runqueue.value("global", 0)}};
            }
            summary["processor_count"] = summary["p"];
            summary["worker_count"] = summary["m"];
            if (scheduler.contains("metrics") && scheduler["metrics"].is_object()) {
                summary["metrics"] = scheduler["metrics"];
            }
        }
    } else {
        summary["scheduler_ok"] = false;
    }

    // /debug/events：事件环 totals（结构随版本变化，容错）。
    if (const json body = endpoint_body("/debug/events"); body.is_object()) {
        summary["events_ok"] = true;
        if (body.contains("totals")) {
            summary["events_totals"] = body["totals"];
        } else if (body.contains("events") && body["events"].is_object() &&
                   body["events"].contains("totals")) {
            summary["events_totals"] = body["events"]["totals"];
        }
    } else {
        summary["events_ok"] = false;
    }

    // /debug/sync：等待者总数。
    if (const json body = endpoint_body("/debug/sync"); body.is_object()) {
        summary["sync_ok"] = true;
        summary["sync_waiters"] = body.value("total_waiters", 0);
        if (body.contains("primitives")) {
            // 当前基座返回的是数字（原语个数）；旧版本是数组，两种都兼容。
            if (body["primitives"].is_number()) {
                summary["sync_primitives"] = body["primitives"].get<int>();
            } else if (body["primitives"].is_array()) {
                summary["sync_primitives"] = body["primitives"].size();
            }
        }
    } else {
        summary["sync_ok"] = false;
    }

    // /debug/resources：进程 RSS / 线程 / fd。
    if (const json body = endpoint_body("/debug/resources"); body.is_object()) {
        summary["resources_ok"] = true;
        if (body.contains("process") && body["process"].is_object()) {
            const json& process = body["process"];
            // 真实字段名是 vm_rss_kb / fd_count；保留旧字段名兜底。
            summary["rss_kib"] =
                process.value("vm_rss_kb", process.value("rss_kib", 0));
            summary["threads"] = process.value("threads", 0);
            summary["fds"] = process.value("fd_count", process.value("fds", 0));
        }
        if (body.contains("event_ring") && body["event_ring"].is_object()) {
            summary["events_published"] =
                body["event_ring"].value("published_events", 0);
        }
    } else {
        summary["resources_ok"] = false;
    }

    // /debug/fibers：显式注册的 fiber 数。
    if (const json body = endpoint_body("/debug/fibers"); body.is_object()) {
        summary["fibers_ok"] = true;
        if (body.contains("fiber_count") && body["fiber_count"].is_number()) {
            summary["fibers"] = body["fiber_count"];
        } else if (body.contains("registry_count") &&
                   body["registry_count"].is_number()) {
            summary["fibers"] = body["registry_count"];
        } else {
            for (const char* key : {"fibers", "registered"}) {
                if (body.contains(key) && body[key].is_array()) {
                    summary["fibers"] = body[key].size();
                    break;
                }
            }
        }
    } else {
        summary["fibers_ok"] = false;
    }

    payload["summary"] = std::move(summary);
    return payload;
}

void McpSession::ResetHistory() {
    history_.Clear();
    audit_.Add("info", "调用历史已清空（工具与会话状态不受影响）");
}

std::string McpSession::BuildRequest(const std::string& method, json params) {
    const std::uint64_t id =
        rpc_id_.fetch_add(1, std::memory_order_relaxed);
    json request = json::object();
    request["jsonrpc"] = "2.0";
    request["id"] = id;
    request["method"] = method;
    request["params"] = std::move(params);
    return request.dump(-1, ' ', false, json::error_handler_t::replace);
}

json McpSession::ParseRpcResponse(const std::string& response_text) {
    json parsed = json::parse(response_text, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        return json{{"ok", false},
                    {"error", json{{"code", -32700}, {"message", "响应不是合法 JSON"}}}};
    }
    return parsed;
}

json ToolResultToJson(const go2cpp::mcp::ToolResult& result) {
    json out = json::object();
    out["isError"] = result.is_error;
    out["content"] = json::array();
    for (const auto& content : result.content) {
        out["content"].push_back(json{{"type", content.type}, {"text", content.text}});
    }
    if (!result.structured.is_null()) {
        out["structuredContent"] = result.structured;
    }
    return out;
}

}  // namespace demo02
