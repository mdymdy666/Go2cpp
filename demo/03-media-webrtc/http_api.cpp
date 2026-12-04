/**
 * @file http_api.cpp
 * @brief demo 03 的 HTTP 路由实现。
 */
#include "http_api.hpp"

#include "demo_engine.hpp"
#include "json_util.hpp"
#include "web_ui.hpp"

#include <cstdlib>
#include <string>
#include <string_view>

namespace demo03 {
namespace {

namespace http = go2cpp::http;

/// @brief 拼接前缀与路径；prefix 为空时返回 path。
std::string Path(const std::string& prefix, std::string_view path) {
    std::string out = prefix;
    out.append(path.data(), path.size());
    return out;
}

/// @brief 取路径最后一段（用于 `/api/run/:id`）。
std::string LastSegment(const http::Request& request) {
    std::string path = request.path();
    while (!path.empty() && path.back() == '/') {
        path.pop_back();
    }
    const std::size_t pos = path.find_last_of('/');
    return pos == std::string::npos ? path : path.substr(pos + 1);
}

/// @brief 从 POST body 里提取 `"key": number` 形式的数值参数。
///
/// UI 只发扁平数字对象（如 {"loss_pct": 20, "jitter_ms": 12}），因此不需要
/// 完整 JSON 解析器；未知字段交给 StartRun 按 ParamSpec 忽略。
ParamMap ParseNumericParams(const std::string& body) {
    ParamMap out;
    std::size_t pos = 0;
    while (pos < body.size()) {
        const std::size_t key_begin = body.find('"', pos);
        if (key_begin == std::string::npos) {
            break;
        }
        const std::size_t key_end = body.find('"', key_begin + 1);
        if (key_end == std::string::npos) {
            break;
        }
        const std::string key = body.substr(key_begin + 1, key_end - key_begin - 1);
        const std::size_t colon = body.find(':', key_end + 1);
        if (colon == std::string::npos) {
            break;
        }
        const std::size_t value_begin = body.find_first_not_of(" \t\r\n", colon + 1);
        if (value_begin == std::string::npos) {
            break;
        }
        char* end = nullptr;
        const double value = std::strtod(body.c_str() + value_begin, &end);
        if (end == body.c_str() + value_begin) {
            pos = value_begin + 1;
            continue;
        }
        out[key] = value;
        pos = static_cast<std::size_t>(end - body.c_str());
    }
    return out;
}

/// @brief 错误 JSON。
http::Response Error(int status, std::string message) {
    JsonWriter json;
    json.BeginObject();
    json.Key("ok");
    json.Bool(false);
    json.Key("error");
    json.String(message);
    json.EndObject();
    return JsonResponse(status, json.str());
}

}  // namespace

http::Response JsonResponse(int status, std::string body) {
    http::Response response;
    response.status = static_cast<http::Status>(status);
    response.header.set("Content-Type", "application/json; charset=utf-8");
    response.header.set("Cache-Control", "no-store");
    response.header.set("X-Demo", "go2cpp-03-media");
    response.body = std::move(body);
    return response;
}

http::Response HtmlResponse(std::string body) {
    http::Response response;
    response.status = http::Status::OK;
    response.header.set("Content-Type", "text/html; charset=utf-8");
    response.header.set("Cache-Control", "no-store");
    response.header.set("X-Demo", "go2cpp-03-media");
    response.body = std::move(body);
    return response;
}

void RegisterHttpRoutes(http::Server& server, DemoEngine* engine, const std::string& prefix) {
    if (engine == nullptr) {
        return;
    }

    server.route(http::Method::Get, Path(prefix, "/"), [](const http::Request&) {
        return HtmlResponse(std::string(IndexHtml()));
    });

    if (!prefix.empty()) {
        // 无尾斜杠时 302 到带斜杠，保证页面里的相对路径 `./api/...` 解析正确。
        server.route(http::Method::Get, prefix, [prefix](const http::Request&) {
            http::Response response;
            response.redirect(prefix + "/");
            return response;
        });
    }

    server.route(http::Method::Get, Path(prefix, "/healthz"), [engine](const http::Request&) {
        JsonWriter json;
        json.BeginObject();
        json.Key("ok");
        json.Bool(true);
        json.Key("service");
        json.String("go2cpp-demo03-media");
        json.Key("uptime_ms");
        json.Number(engine->UptimeMs());
        json.Key("running");
        json.Bool(engine->AnyRunning());
        json.EndObject();
        return JsonResponse(200, json.str());
    });

    server.route(http::Method::Get, Path(prefix, "/api/status"), [engine](const http::Request&) {
        return JsonResponse(200, engine->StatusJson());
    });

    server.route(http::Method::Get, Path(prefix, "/api/meta"), [engine](const http::Request&) {
        return JsonResponse(200, engine->MetaJson());
    });

    server.route(http::Method::Get, Path(prefix, "/api/scenario/:id"),
                 [engine](const http::Request& request) {
                     const std::string id = LastSegment(request);
                     const std::string body = engine->ScenarioJson(id);
                     if (body.empty()) {
                         return Error(404, "未知场景: " + id);
                     }
                     return JsonResponse(200, body);
                 });

    server.route(http::Method::Post, Path(prefix, "/api/run/:id"),
                 [engine](const http::Request& request) {
                     const std::string id = LastSegment(request);
                     if (ScenarioIndex(id) < 0) {
                         return Error(404, "未知场景: " + id);
                     }
                     ScenarioState current;
                     engine->SnapshotOne(id, &current);
                     if (current.status == "running") {
                         return Error(409, "场景已在运行: " + id);
                     }
                     const ParamMap params = ParseNumericParams(request.body);
                    if (!engine->StartRun(id, params)) {
                         return Error(409, "启动失败（可能已在运行）: " + id);
                     }
                     JsonWriter json;
                     json.BeginObject();
                     json.Key("ok");
                     json.Bool(true);
                     json.Key("started");
                     json.String(id);
                     json.EndObject();
                     return JsonResponse(200, json.str());
                 });

    server.route(http::Method::Post, Path(prefix, "/api/run-all"), [engine](const http::Request&) {
        // run-all 使用各场景的 ParamSpec 默认值；带自定义参数时 UI 逐个
        // POST /api/run/{id}（这样每个场景都能拿到自己的输入）。
        const std::size_t started = engine->StartAll();
        JsonWriter json;
        json.BeginObject();
        json.Key("ok");
        json.Bool(true);
        json.Key("started_count");
        json.Number(static_cast<std::uint64_t>(started));
        json.EndObject();
        return JsonResponse(200, json.str());
    });

    server.route(http::Method::Post, Path(prefix, "/api/reset"), [engine](const http::Request&) {
        engine->Reset();
        JsonWriter json;
        json.BeginObject();
        json.Key("ok");
        json.Bool(true);
        json.Key("reset");
        json.Bool(true);
        json.EndObject();
        return JsonResponse(200, json.str());
    });

    server.route(http::Method::Get, Path(prefix, "/api/export"), [engine](const http::Request&) {
        http::Response response = JsonResponse(200, engine->StatusJson());
        response.header.set("Content-Disposition", "attachment; filename=\"demo03-status.json\"");
        return response;
    });
}

}  // namespace demo03
