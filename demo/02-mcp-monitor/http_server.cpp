/**
 * @file http_server.cpp
 * @brief 30302 HTTP 服务实现：路由、鉴权、工具调用与错误演示。
 */

#include "http_server.hpp"

#include "web_ui.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace demo02 {
namespace {

namespace http = go2cpp::http;
namespace net = go2cpp::net;

/// URL 解码：%XX 与 '+'（query 语义）。
std::string UrlDecode(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        const char ch = input[i];
        if (ch == '+') {
            out.push_back(' ');
        } else if (ch == '%' && i + 2U < input.size()) {
            const auto hex = [](char value) -> int {
                if (value >= '0' && value <= '9') return value - '0';
                if (value >= 'a' && value <= 'f') return value - 'a' + 10;
                if (value >= 'A' && value <= 'F') return value - 'A' + 10;
                return -1;
            };
            const int hi = hex(input[i + 1U]);
            const int lo = hex(input[i + 2U]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2U;
                continue;
            }
            out.push_back(ch);
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

/// 小写化（HTTP 头名不区分大小写）。
std::string Lower(std::string_view value) {
    std::string out(value);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

/// 提取 JSON-RPC 响应里的错误对象；没有错误返回空 JSON。
json ExtractError(const json& rpc) {
    if (rpc.is_object() && rpc.contains("error") && rpc["error"].is_object()) {
        return rpc["error"];
    }
    return json(nullptr);
}

/**
 * @brief 提取「工具业务错误」：JSON-RPC 层成功但 result.isError=true 时，
 *        把 structuredContent.error_code 与文本块拼成一个 error 对象。
 */
json ExtractToolError(const json& rpc) {
    json rpc_error = ExtractError(rpc);
    if (!rpc_error.is_null()) {
        return rpc_error;
    }
    if (!rpc.is_object() || !rpc.contains("result") || !rpc["result"].is_object()) {
        return json(nullptr);
    }
    const json& result = rpc["result"];
    if (!result.value("isError", false)) {
        return json(nullptr);
    }
    std::string message = "工具返回 isError=true";
    if (result.contains("content") && result["content"].is_array() &&
        !result["content"].empty() && result["content"][0].is_object()) {
        message = result["content"][0].value("text", message);
    }
    int code = -32000;
    if (result.contains("structuredContent") &&
        result["structuredContent"].is_object()) {
        code = result["structuredContent"].value("error_code", -32000);
    }
    return json{{"code", code}, {"message", message}};
}

/// 判断 tools/call 响应是否业务成功。
bool RpcCallOk(const json& rpc) {
    if (!rpc.is_object() || rpc.contains("error")) {
        return false;
    }
    if (!rpc.contains("result") || !rpc["result"].is_object()) {
        return false;
    }
    return !rpc["result"].value("isError", false);
}

}  // namespace

HttpApiServer::HttpApiServer(McpSession& session, HttpServerConfig config)
    : session_(session), config_(std::move(config)) {
    if (config_.workers <= 0) {
        config_.workers = 4;
    }
}

HttpApiServer::~HttpApiServer() {
    Stop();
    Join();
}

bool HttpApiServer::Start(std::string& error) {
    listener_ = net::ListenTCP(config_.host, config_.port);
    if (!listener_) {
        error = "监听 " + config_.host + ":" + std::to_string(config_.port) +
                " 失败（端口被占用？30302 是本 demo 的唯一端口）";
        return false;
    }
    server_ = std::make_unique<http::Server>(listener_);
    // 连接级超时：浏览器 keep-alive 空闲连接最多占 worker 2s，避免退出时 Join 卡死。
    http::ServerOptions server_options;
    server_options.read_timeout = std::chrono::seconds(2);
    server_options.write_timeout = std::chrono::seconds(5);
    server_->set_options(server_options);
    RegisterRoutes();

    stop_.store(false, std::memory_order_relaxed);
    running_.store(true, std::memory_order_relaxed);
    accept_thread_ = std::thread([this] { AcceptLoop(); });
    workers_.reserve(static_cast<std::size_t>(config_.workers));
    for (int i = 0; i < config_.workers; ++i) {
        workers_.emplace_back([this] { WorkerLoop(); });
    }
    session_.audit().Add("info",
                         "HTTP 服务已启动：http://" + config_.host + ":" +
                             std::to_string(config_.port) +
                             "/（worker=" + std::to_string(config_.workers) + "）");
    return true;
}

void HttpApiServer::Stop() {
    if (!running_.exchange(false, std::memory_order_relaxed)) {
        return;
    }
    stop_.store(true, std::memory_order_relaxed);
    queue_cv_.notify_all();
}

void HttpApiServer::Join() {
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
    for (auto& worker : workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    workers_.clear();
    if (server_) {
        server_->stop();
    }
}

void HttpApiServer::AcceptLoop() {
    while (!stop_.load(std::memory_order_relaxed)) {
        auto connection = listener_->accept(std::chrono::milliseconds(200));
        if (!connection) {
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (stop_.load(std::memory_order_relaxed)) {
                break;
            }
            queue_.push_back(std::move(connection));
        }
        queue_cv_.notify_one();
    }
}

void HttpApiServer::WorkerLoop() {
    for (;;) {
        net::Socket::Ptr connection;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait(lock, [this] {
                return stop_.load(std::memory_order_relaxed) || !queue_.empty();
            });
            if (queue_.empty()) {
                if (stop_.load(std::memory_order_relaxed)) {
                    return;
                }
                continue;
            }
            connection = std::move(queue_.front());
            queue_.pop_front();
        }
        if (connection) {
            // 一条连接只在一个 worker 线程里串行处理（基座 Server 契约）。
            server_->serve_connection(std::move(connection), 100);
        }
    }
}

void HttpApiServer::RegisterRoutes() {
    using http::Method;
    server_->route(Method::Get, "/", [this](const http::Request& r) { return HandleIndex(r); });
    server_->route(Method::Get, "/index.html",
                   [this](const http::Request& r) { return HandleIndex(r); });
    server_->route(Method::Get, "/healthz",
                   [this](const http::Request& r) { return HandleHealthz(r); });
    server_->route(Method::Get, "/api/status",
                   [this](const http::Request& r) { return HandleStatus(r); });
    server_->route(Method::Get, "/api/connect",
                   [this](const http::Request& r) { return HandleConnect(r); });
    server_->route(Method::Post, "/api/connect",
                   [this](const http::Request& r) { return HandleConnect(r); });
    server_->route(Method::Get, "/api/tools",
                   [this](const http::Request& r) { return HandleTools(r); });
    server_->route(Method::Post, "/api/tools",
                   [this](const http::Request& r) { return HandleTools(r); });
    server_->route(Method::Get, "/api/call",
                   [this](const http::Request& r) { return HandleCall(r); });
    server_->route(Method::Post, "/api/call",
                   [this](const http::Request& r) { return HandleCall(r); });
    server_->route(Method::Get, "/api/history",
                   [this](const http::Request& r) { return HandleHistory(r); });
    server_->route(Method::Get, "/api/gmp",
                   [this](const http::Request& r) { return HandleGmp(r); });
    server_->route(Method::Get, "/api/error-demo",
                   [this](const http::Request& r) { return HandleErrorDemo(r); });
    server_->route(Method::Post, "/api/error-demo",
                   [this](const http::Request& r) { return HandleErrorDemo(r); });
    server_->route(Method::Get, "/api/logs",
                   [this](const http::Request& r) { return HandleLogs(r); });
    server_->route(Method::Get, "/api/reset",
                   [this](const http::Request& r) { return HandleReset(r); });
    server_->route(Method::Post, "/api/reset",
                   [this](const http::Request& r) { return HandleReset(r); });
    server_->set_fallback(
        [this](const http::Request& r) { return HandleNotFound(r); });
}

// ---------------------------------------------------------------------------
// 响应构造
// ---------------------------------------------------------------------------

http::Response HttpApiServer::JsonResponse(json body, http::Status status) {
    http::Response response;
    response.status = status;
    response.header.set("Content-Type", "application/json; charset=utf-8");
    response.header.set("Cache-Control", "no-store");
    response.header.set("X-Content-Type-Options", "nosniff");
    response.body = body.dump(-1, ' ', false, json::error_handler_t::replace);
    return response;
}

http::Response HttpApiServer::HtmlResponse(std::string body) {
    http::Response response;
    response.status = http::Status::OK;
    response.header.set("Content-Type", "text/html; charset=utf-8");
    response.header.set("Cache-Control", "no-store");
    response.header.set("X-Content-Type-Options", "nosniff");
    response.header.set(
        "Content-Security-Policy",
        "default-src 'self'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
        "img-src 'self' data:; connect-src 'self'");
    response.body = std::move(body);
    return response;
}

http::Response HttpApiServer::ErrorResponse(http::Status status, int code,
                                            const std::string& message) {
    json body = json::object();
    body["ok"] = false;
    body["error"] = json{{"code", code}, {"message", message}};
    return JsonResponse(std::move(body), status);
}

std::string HttpApiServer::PresentedKey(const http::Request& request) {
    std::string key = request.header.get("X-MCP-Key");
    if (key.empty()) {
        key = request.header.get("Authorization");
        if (StartsWith(Lower(key), "bearer ")) {
            key = Trim(std::string_view(key).substr(7U));
        }
    }
    if (key.empty()) {
        key = QueryParam(request, "key");
    }
    if (key.empty() && !request.body.empty()) {
        json body = json::parse(request.body, nullptr, false);
        if (body.is_object() && body.contains("apiKey") && body["apiKey"].is_string()) {
            key = body["apiKey"].get<std::string>();
        }
    }
    return key;
}

std::string HttpApiServer::QueryParam(const http::Request& request,
                                      std::string_view name) {
    const std::string query = request.query();
    std::size_t pos = 0;
    while (pos <= query.size()) {
        const std::size_t amp = query.find('&', pos);
        const std::size_t end = amp == std::string::npos ? query.size() : amp;
        const std::string_view pair(query.data() + pos, end - pos);
        const std::size_t eq = pair.find('=');
        if (eq != std::string_view::npos) {
            const std::string_view key = pair.substr(0, eq);
            if (key == name) {
                return UrlDecode(pair.substr(eq + 1U));
            }
        }
        if (amp == std::string::npos) {
            break;
        }
        pos = amp + 1U;
    }
    return {};
}

bool HttpApiServer::ParseBody(const http::Request& request, json& out) {
    if (request.body.size() > 64U * 1024U) {
        return false;
    }
    out = json::parse(request.body, nullptr, false);
    return out.is_object();
}

// ---------------------------------------------------------------------------
// handlers
// ---------------------------------------------------------------------------

http::Response HttpApiServer::HandleIndex(const http::Request& /*request*/) {
    return HtmlResponse(std::string(kIndexHtml));
}

http::Response HttpApiServer::HandleHealthz(const http::Request& /*request*/) {
    json body = json::object();
    body["ok"] = true;
    body["demo"] = std::string(kDemoName);
    body["port"] = config_.port;
    body["protocol_version"] = std::string(kProtocolVersion);
    body["uptime_ms"] = session_.StatusJson().value("uptime_ms", 0);
    return JsonResponse(std::move(body));
}

http::Response HttpApiServer::HandleStatus(const http::Request& /*request*/) {
    return JsonResponse(session_.StatusJson());
}

http::Response HttpApiServer::HandleConnect(const http::Request& request) {
    std::string key = PresentedKey(request);
    json body = json::object();
    if (key.empty() && ParseBody(request, body) && body.contains("apiKey") &&
        body["apiKey"].is_string()) {
        key = body["apiKey"].get<std::string>();
    }
    if (!session_.CheckKey(key)) {
        session_.audit().Add(
            "warn", "HTTP /api/connect 拒绝：key 指纹 " +
                        (key.empty() ? std::string("<empty>") : Fingerprint(key)));
        json out = json::object();
        out["ok"] = false;
        out["error"] = json{{"code", -32001},
                            {"message", "unauthorized: invalid api key"}};
        out["key_fingerprint"] =
            key.empty() ? "<empty>" : Fingerprint(key);
        return JsonResponse(std::move(out), http::Status::Unauthorized);
    }

    json params = json::object();
    params["protocolVersion"] = std::string(kProtocolVersion);
    params["capabilities"] = json::object();
    params["clientInfo"] = json{{"name", "demo02-web-ui"}, {"version", DEMO02_VERSION}};
    params["_meta"] = json{{"apiKey", key}};
    const std::string raw = session_.BuildRequest("initialize", std::move(params));
    const std::string response =
        session_.HandleHttpLine(raw, key, EntrySource::kUi);
    json rpc = McpSession::ParseRpcResponse(response);

    json out = json::object();
    out["ok"] = !rpc.contains("error");
    out["rpc"] = rpc;
    out["protocol_version"] =
        rpc.contains("result") && rpc["result"].is_object()
            ? rpc["result"].value("protocolVersion", std::string(kProtocolVersion))
            : std::string(kProtocolVersion);
    out["key_fingerprint"] = Fingerprint(key);
    out["server"] = json{{"name", std::string(kServerName)},
                         {"version", DEMO02_VERSION}};
    return JsonResponse(std::move(out));
}

http::Response HttpApiServer::HandleTools(const http::Request& request) {
    if (!session_.CheckKey(PresentedKey(request))) {
        return ErrorResponse(http::Status::Unauthorized, -32001,
                             "unauthorized: invalid api key");
    }
    return JsonResponse(session_.ToolsJson());
}

http::Response HttpApiServer::HandleCall(const http::Request& request) {
    const std::string key = PresentedKey(request);
    if (!session_.CheckKey(key)) {
        return ErrorResponse(http::Status::Unauthorized, -32001,
                             "unauthorized: invalid api key");
    }

    std::string tool;
    json arguments = json::object();
    if (request.method == http::Method::Post) {
        json body = json::object();
        if (!ParseBody(request, body)) {
            return ErrorResponse(http::Status::BadRequest, -32602,
                                 "body 必须是 JSON 对象：{\"tool\":\"...\","
                                 "\"arguments\":{...}}");
        }
        if (body.contains("tool") && body["tool"].is_string()) {
            tool = body["tool"].get<std::string>();
        }
        if (body.contains("arguments")) {
            if (!body["arguments"].is_object()) {
                return ErrorResponse(http::Status::BadRequest, -32602,
                                     "arguments 必须是 JSON 对象");
            }
            arguments = body["arguments"];
        }
    } else {
        tool = QueryParam(request, "tool");
        const std::string args_text = QueryParam(request, "args");
        if (!args_text.empty()) {
            arguments = json::parse(args_text, nullptr, false);
            if (arguments.is_discarded() || !arguments.is_object()) {
                return ErrorResponse(http::Status::BadRequest, -32602,
                                     "args 必须是 URL 编码的 JSON 对象");
            }
        }
    }
    if (tool.empty()) {
        return ErrorResponse(http::Status::BadRequest, -32602, "缺少 tool 参数");
    }

    json params = json::object();
    params["name"] = tool;
    params["arguments"] = std::move(arguments);
    const std::string raw = session_.BuildRequest("tools/call", std::move(params));
    const auto started = Clock::now();
    const std::string response = session_.HandleHttpLine(raw, key, EntrySource::kHttp);
    const std::int64_t elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started)
            .count();

    json rpc = McpSession::ParseRpcResponse(response);
    json out = json::object();
    out["ok"] = RpcCallOk(rpc);
    out["tool"] = tool;
    out["elapsed_ms"] = elapsed;
    out["rpc"] = rpc;
    return JsonResponse(std::move(out));
}

http::Response HttpApiServer::HandleHistory(const http::Request& request) {
    if (!session_.CheckKey(PresentedKey(request))) {
        return ErrorResponse(http::Status::Unauthorized, -32001,
                             "unauthorized: invalid api key");
    }
    std::size_t limit = 100;
    const std::string limit_text = QueryParam(request, "limit");
    if (!limit_text.empty()) {
        const long parsed = std::strtol(limit_text.c_str(), nullptr, 10);
        if (parsed > 0) {
            limit = static_cast<std::size_t>(std::min<long>(parsed, 200));
        }
    }
    return JsonResponse(session_.HistoryJson(limit));
}

http::Response HttpApiServer::HandleGmp(const http::Request& request) {
    if (!session_.CheckKey(PresentedKey(request))) {
        return ErrorResponse(http::Status::Unauthorized, -32001,
                             "unauthorized: invalid api key");
    }
    return JsonResponse(session_.GmpSummary());
}

http::Response HttpApiServer::HandleErrorDemo(const http::Request& request) {
    const std::string mode = QueryParam(request, "mode");
    if (mode.empty()) {
        return ErrorResponse(http::Status::BadRequest, -32602,
                             "mode 必须是 bad-key / unknown-tool / whitelist / "
                             "bad-params 之一");
    }

    // bad-key 模式故意不要求当前请求带正确 key：它演示的就是错误 key。
    if (mode == "bad-key") {
        json params = json::object();
        params["protocolVersion"] = std::string(kProtocolVersion);
        params["capabilities"] = json::object();
        params["clientInfo"] = json{{"name", "demo02-error-demo"},
                                    {"version", DEMO02_VERSION}};
        params["_meta"] = json{{"apiKey", "demo02-wrong-key"}};
        const std::string raw = session_.BuildRequest("initialize", std::move(params));
        const std::string response =
            session_.HandleHttpLine(raw, "demo02-wrong-key", EntrySource::kUi);
        json rpc = McpSession::ParseRpcResponse(response);
        json out = json::object();
        out["ok"] = false;
        out["mode"] = mode;
        out["error"] = ExtractError(rpc);
        out["rpc"] = rpc;
        out["explain"] =
            "initialize 携带错误 API key，会话层在进入协议分发前返回 -32001";
        return JsonResponse(std::move(out));
    }

    if (!session_.CheckKey(PresentedKey(request))) {
        return ErrorResponse(http::Status::Unauthorized, -32001,
                             "unauthorized: invalid api key");
    }

    std::string tool;
    json arguments = json::object();
    std::string explain;
    if (mode == "unknown-tool") {
        tool = "not_a_real_tool";
        explain = "调用不存在的工具，mcp_core 返回 -32001（kToolNotFound）";
    } else if (mode == "whitelist") {
        tool = "run_command";
        arguments = json{{"command", "rm -rf /"}};
        explain = "run_command 前缀不在白名单，返回 isError + error_code=-32602";
    } else if (mode == "bad-params") {
        tool = "gmp_status";
        arguments = json{{"endpoint", "/debug/not-exist"}};
        explain = "gmp_status 的 endpoint 不在枚举内，返回 isError + -32602";
    } else {
        return ErrorResponse(http::Status::BadRequest, -32602,
                             "未知 mode: " + mode);
    }

    json params = json::object();
    params["name"] = tool;
    params["arguments"] = std::move(arguments);
    const std::string raw = session_.BuildRequest("tools/call", std::move(params));
    const std::string response =
        session_.HandleHttpLine(raw, PresentedKey(request), EntrySource::kUi);
    json rpc = McpSession::ParseRpcResponse(response);
    json out = json::object();
    out["ok"] = false;
    out["mode"] = mode;
    out["tool"] = tool;
    out["error"] = ExtractToolError(rpc);
    out["rpc"] = rpc;
    out["explain"] = explain;
    return JsonResponse(std::move(out));
}

http::Response HttpApiServer::HandleLogs(const http::Request& request) {
    if (!session_.CheckKey(PresentedKey(request))) {
        return ErrorResponse(http::Status::Unauthorized, -32001,
                             "unauthorized: invalid api key");
    }
    std::size_t limit = 100;
    const std::string limit_text = QueryParam(request, "limit");
    if (!limit_text.empty()) {
        const long parsed = std::strtol(limit_text.c_str(), nullptr, 10);
        if (parsed > 0) {
            limit = static_cast<std::size_t>(std::min<long>(parsed, 300));
        }
    }
    return JsonResponse(session_.AuditJson(limit));
}

http::Response HttpApiServer::HandleReset(const http::Request& request) {
    if (!session_.CheckKey(PresentedKey(request))) {
        return ErrorResponse(http::Status::Unauthorized, -32001,
                             "unauthorized: invalid api key");
    }
    session_.ResetHistory();
    return JsonResponse(json{{"ok", true}, {"cleared", true}});
}

http::Response HttpApiServer::HandleNotFound(const http::Request& request) {
    json body = json::object();
    body["ok"] = false;
    body["error"] = json{{"code", -32601},
                         {"message", "route not found: " + request.target}};
    return JsonResponse(std::move(body), http::Status::NotFound);
}

}  // namespace demo02
