/**
 * @file main.cpp
 * @brief demo 04 入口：HTTP 服务 + 卡片 worker + 优雅退出。
 *
 * 用法：
 *   ./demo04_p2p [--host 127.0.0.1] [--port 30304]
 *
 * 端点：
 *   GET /                         暗色仪表盘（内嵌 HTML）
 *   GET /health                   健康检查（纯文本 ok）
 *   GET /api/state                全量 JSON 快照（UI 每 500ms 轮询）
 *   GET /api/cards                卡片静态列表
 *   GET /api/run?card=<id>        入队一张卡
 *   GET /api/run_all              一键全跑
 *   GET /api/reset                清空结果
 *   GET /api/public_probe         只读 TCP 探测生产端口
 *
 * @copyright MIT License
 */

#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>

#include "demo_state.hpp"
#include "http_server.hpp"
#include "json_util.hpp"
#include "ui_html.hpp"

namespace {

volatile std::sig_atomic_t g_stop = 0;

void OnSignal(int) {
    g_stop = 1;
}

std::uint16_t ParsePort(const std::string& text, bool* ok) {
    char* end = nullptr;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || value < 1 || value > 65535) {
        *ok = false;
        return 0;
    }
    *ok = true;
    return static_cast<std::uint16_t>(value);
}

demo04::HttpResponse JsonError(int status, const std::string& error) {
    demo04::JsonWriter json;
    json.BeginObject();
    json.Key("ok");
    json.Bool(false);
    json.Key("error");
    json.String(error);
    json.EndObject();
    demo04::HttpResponse response;
    response.status = status;
    response.body = json.Take();
    return response;
}

/// 把 `/demo/04/...` 前缀剥掉，使反向代理不重写路径时也能工作。
std::string NormalizePath(const std::string& path) {
    const std::string prefix = "/demo/04";
    if (path == prefix) {
        return "/";
    }
    if (path.rfind(prefix + "/", 0) == 0) {
        return path.substr(prefix.size());
    }
    return path;
}

}  // namespace

int main(int argc, char** argv) {
    std::string host = "127.0.0.1";
    std::uint16_t port = 30304;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            std::cout << "用法: demo04_p2p [--host 127.0.0.1] [--port 30304]\n";
            return 0;
        }
        if (argument == "--host" && i + 1 < argc) {
            host = argv[++i];
        } else if (argument == "--port" && i + 1 < argc) {
            bool ok = false;
            const std::uint16_t parsed = ParsePort(argv[++i], &ok);
            if (!ok) {
                std::cerr << "非法端口: " << argv[i] << '\n';
                return 2;
            }
            port = parsed;
        } else {
            std::cerr << "未知参数: " << argument << "（--help 查看用法）\n";
            return 2;
        }
    }

    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
    std::signal(SIGPIPE, SIG_IGN);

    demo04::DemoState state;
    state.SetPort(port);
    state.Start();

    demo04::HttpServer server(host, port, [&state](const demo04::HttpRequest& raw) {
        const std::string path = NormalizePath(raw.path);
        if (path == "/" || path == "/index.html") {
            demo04::HttpResponse response;
            response.content_type = "text/html; charset=utf-8";
            response.body = std::string(demo04::kDashboardHtml);
            response.extra_headers = "X-Demo: 04-p2p\r\nX-Demo-Port: 30304\r\n";
            return response;
        }
        if (path == "/health") {
            demo04::HttpResponse response;
            response.content_type = "text/plain; charset=utf-8";
            response.body = "ok\n";
            return response;
        }
        if (path == "/api/state") {
            demo04::HttpResponse response;
            response.content_type = "application/json; charset=utf-8";
            response.body = state.SnapshotJson();
            return response;
        }
        if (path == "/api/cards") {
            demo04::JsonWriter json;
            json.BeginObject();
            json.Key("ok");
            json.Bool(true);
            json.Key("cards");
            json.BeginArray();
            for (const demo04::CardDescriptor& card : state.Cards()) {
                json.BeginObject();
                json.Key("id");
                json.String(card.id);
                json.Key("title");
                json.String(card.title);
                json.Key("subtitle");
                json.String(card.subtitle);
                json.Key("accent");
                json.String(card.accent);
                json.EndObject();
            }
            json.EndArray();
            json.EndObject();
            demo04::HttpResponse response;
            response.body = json.Take();
            return response;
        }
        if (path == "/api/run") {
            const std::string card = demo04::QueryParam(raw.query, "card");
            std::string error;
            if (!state.RequestRun(card, &error)) {
                return JsonError(400, error);
            }
            demo04::JsonWriter json;
            json.BeginObject();
            json.Key("ok");
            json.Bool(true);
            json.Key("queued");
            json.String(card);
            json.EndObject();
            demo04::HttpResponse response;
            response.body = json.Take();
            return response;
        }
        if (path == "/api/run_all") {
            state.RequestRunAll();
            demo04::JsonWriter json;
            json.BeginObject();
            json.Key("ok");
            json.Bool(true);
            json.Key("queued");
            json.String("all");
            json.EndObject();
            demo04::HttpResponse response;
            response.body = json.Take();
            return response;
        }
        if (path == "/api/reset") {
            state.Reset();
            demo04::JsonWriter json;
            json.BeginObject();
            json.Key("ok");
            json.Bool(true);
            json.EndObject();
            demo04::HttpResponse response;
            response.body = json.Take();
            return response;
        }
        if (path == "/api/public_probe") {
            const demo04::PublicProbeResult result = state.RunPublicProbe();
            demo04::JsonWriter json;
            json.BeginObject();
            json.Key("ok");
            json.Bool(result.connected);
            json.Key("target");
            json.String(result.target);
            json.Key("connected");
            json.Bool(result.connected);
            json.Key("connect_ms");
            json.Number(result.connect_ms, 3);
            json.Key("local");
            json.String(result.local);
            json.Key("remote");
            json.String(result.remote);
            json.Key("bytes_sent");
            json.UInt(result.bytes_sent);
            json.Key("error");
            json.String(result.error);
            json.Key("note");
            json.String("只做 TCP connect，不发送应用数据");
            json.EndObject();
            demo04::HttpResponse response;
            response.body = json.Take();
            return response;
        }
        return JsonError(404, "未知路径: " + raw.path);
    });

    std::string error;
    if (!server.Start(&error)) {
        std::cerr << "[demo04] HTTP 启动失败: " << error << '\n';
        state.Stop();
        return 1;
    }

    std::cout << "============================================================\n";
    std::cout << " Go2Cpp demo 04 · P2P 公网穿透实验台\n";
    std::cout << "   本机:   http://" << host << ':' << server.port() << "/\n";
    std::cout << "   公网:   /demo/04/（反向代理到本进程）\n";
    std::cout << "   健康:   http://" << host << ':' << server.port() << "/health\n";
    std::cout << "   卡片:   stun / candidates / punch / turn / nat / netinfo\n";
    std::cout << "   停止:   Ctrl+C 或 SIGTERM（优雅关闭 worker 与 socket）\n";
    std::cout << "============================================================\n";
    std::cout.flush();

    while (g_stop == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    std::cout << "\n[demo04] 收到停止信号，正在关闭…\n";
    server.Stop();
    state.Stop();
    std::cout << "[demo04] 已退出\n";
    return 0;
}
