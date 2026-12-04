/**
 * @file main.cpp
 * @brief demo02 入口：一个二进制三种角色。
 *
 * ```
 * ./.build-gmp/demo02_mcp                  # serve：30302 Web UI/API + stdio MCP
 * ./.build-gmp/demo02_mcp --stdio          # 纯 stdio MCP（给 agent 当子进程）
 * ./.build-gmp/demo02_mcp --client         # agent 客户端（fork/exec 自己的 --stdio）
 * ```
 *
 * ## 为什么日志全部走 stderr
 * stdio 模式下 `stdout` 是 MCP 协议通道，任何 banner/调试输出混进去都会被
 * 客户端当成非法 JSON 帧。因此这里连启动横幅都写 `stderr`。
 *
 * ## 端口纪律
 * 本进程只监听 30302（可用 --port 覆盖，但文档与验收都只用 30302）。
 * 对 30201 只发只读 GET；不监听、不启动、不停止它。
 */

#include "client.hpp"
#include "common.hpp"
#include "http_server.hpp"
#include "stdio_transport.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <unistd.h>

namespace {

using namespace std::chrono_literals;

/// 进程级停止标记：信号处理器只置位，不做 IO。
std::atomic<bool> g_stop{false};

/// SIGINT/SIGTERM 处理器。
void OnSignal(int /*signo*/) {
    g_stop.store(true, std::memory_order_relaxed);
}

/// 命令行参数。
struct Args {
    std::uint16_t port{demo02::kDefaultPort};
    std::string host{"127.0.0.1"};
    std::string api_key;
    std::string gmp_base{std::string(demo02::kGmpBase)};
    bool stdio_only{false};
    bool client{false};
    bool no_stdio{false};
    bool help{false};
    bool version{false};
};

/// 打印用法。
void PrintUsage() {
    std::fprintf(stderr,
                 "用法: demo02_mcp [选项]\n"
                 "  --port N           HTTP 端口（默认 30302）\n"
                 "  --host H           监听地址（默认 127.0.0.1）\n"
                 "  --api-key KEY      MCP API key（优先于环境变量 MCP_API_KEY）\n"
                 "  --gmp-base URL     GMP debug 面（默认 http://127.0.0.1:30201）\n"
                 "  --stdio            只跑 stdio MCP（不启动 30302 HTTP）\n"
                 "  --client           以 agent 客户端模式运行（fork/exec 自身 --stdio）\n"
                 "  --no-stdio         serve 模式下不启动 stdio 线程\n"
                 "  --help             显示本帮助\n"
                 "  --version          显示版本\n"
                 "\n"
                 "环境变量: MCP_API_KEY（没有 key 时拒绝启动，退出码 2）\n");
}

/// 解析参数；失败返回 false 并写 error。
bool ParseArgs(int argc, char** argv, Args& args, std::string& error) {
    for (int i = 1; i < argc; ++i) {
        std::string name = argv[i];
        std::string value;
        const std::size_t equals = name.find('=');
        if (equals != std::string::npos) {
            value = name.substr(equals + 1U);
            name = name.substr(0, equals);
        }
        const auto take_value = [&](std::string& out) -> bool {
            if (!value.empty()) {
                out = value;
                return true;
            }
            if (i + 1 >= argc) {
                error = "选项 " + name + " 缺少参数";
                return false;
            }
            out = argv[++i];
            return true;
        };
        if (name == "--help" || name == "-h") {
            args.help = true;
        } else if (name == "--version") {
            args.version = true;
        } else if (name == "--stdio") {
            args.stdio_only = true;
        } else if (name == "--client") {
            args.client = true;
        } else if (name == "--no-stdio") {
            args.no_stdio = true;
        } else if (name == "--port") {
            std::string text;
            if (!take_value(text)) {
                return false;
            }
            char* end = nullptr;
            const long parsed = std::strtol(text.c_str(), &end, 10);
            if (end == nullptr || *end != '\0' || parsed <= 0 || parsed > 65535) {
                error = "端口非法: " + text;
                return false;
            }
            args.port = static_cast<std::uint16_t>(parsed);
        } else if (name == "--host") {
            if (!take_value(args.host)) {
                return false;
            }
        } else if (name == "--api-key") {
            if (!take_value(args.api_key)) {
                return false;
            }
        } else if (name == "--gmp-base") {
            if (!take_value(args.gmp_base)) {
                return false;
            }
        } else {
            error = "未知选项: " + name + "（--help 查看用法）";
            return false;
        }
    }
    return true;
}

/// 打印启动横幅（全部 stderr）。
void PrintBanner(const Args& args, const std::string& key) {
    std::fprintf(stderr, "[demo02] Go2Cpp MCP 监控台 v%s\n", DEMO02_VERSION);
    std::fprintf(stderr, "[demo02] API-key 指纹: %s（明文不打印，日志已脱敏）\n",
                 demo02::Fingerprint(key).c_str());
    std::fprintf(stderr, "[demo02] 工具: gmp_status / run_command / system_info / "
                         "file_read / http_get\n");
    std::fprintf(stderr, "[demo02] GMP 监控目标: %s（只读 GET，不会替你启动）\n",
                 args.gmp_base.c_str());
    if (args.stdio_only) {
        std::fprintf(stderr, "[demo02] 模式: 纯 stdio MCP（stdout 只写协议帧）\n");
    } else {
        std::fprintf(stderr, "[demo02] Web UI: http://%s:%u/\n", args.host.c_str(),
                     static_cast<unsigned>(args.port));
        std::fprintf(stderr, "[demo02] API:    /api/status  /api/connect  /api/call  "
                             "/api/history  /api/gmp\n");
        std::fprintf(stderr, "[demo02] 模式: serve（30302 HTTP%s）\n",
                     args.no_stdio || ::isatty(STDIN_FILENO) ? "" : " + stdio MCP");
    }
    std::fprintf(stderr, "[demo02] Ctrl+C 停止\n");
}

/// 纯 stdio 模式：读一行、处理、写一行，直到 EOF / 信号。
int RunStdioOnly(demo02::McpSession& session) {
    demo02::StdioTransport transport;
    transport.Start();
    while (!g_stop.load(std::memory_order_relaxed)) {
        const auto line = transport.ReadMessage();
        if (!line) {
            if (transport.eof()) {
                std::fprintf(stderr, "[demo02][stdio] stdin EOF，退出\n");
                break;
            }
            continue;
        }
        const auto response = session.HandleStdioLine(*line);
        if (response && !transport.WriteMessage(*response)) {
            std::fprintf(stderr, "[demo02][stdio] 写 stdout 失败，退出\n");
            break;
        }
    }
    transport.Stop();
    return 0;
}

/// serve 模式：HTTP 30302 +（可选）后台 stdio 线程。
int RunServe(const Args& args, demo02::McpSession& session) {
    demo02::HttpServerConfig http_config;
    http_config.host = args.host;
    http_config.port = args.port;
    http_config.workers = 6;

    demo02::HttpApiServer http(session, http_config);
    std::string error;
    if (!http.Start(error)) {
        std::fprintf(stderr, "[demo02] %s\n", error.c_str());
        return 1;
    }

    demo02::StdioTransport transport;
    std::thread stdio_thread;
    const bool enable_stdio = !args.no_stdio && !::isatty(STDIN_FILENO);
    if (enable_stdio) {
        transport.Start();
        stdio_thread = std::thread([&session, &transport] {
            while (!g_stop.load(std::memory_order_relaxed)) {
                const auto line = transport.ReadMessage();
                if (!line) {
                    if (transport.eof()) {
                        std::fprintf(stderr,
                                     "[demo02][stdio] stdin EOF；HTTP 继续运行\n");
                        return;
                    }
                    continue;
                }
                const auto response = session.HandleStdioLine(*line);
                if (response) {
                    transport.WriteMessage(*response);
                }
            }
        });
    } else if (args.no_stdio) {
        std::fprintf(stderr, "[demo02] 已按 --no-stdio 跳过 stdio 线程\n");
    } else {
        std::fprintf(stderr,
                     "[demo02] stdin 是终端：跳过 stdio 线程（agent 请用 --stdio "
                     "或管道启动）\n");
    }

    while (!g_stop.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(100ms);
    }
    std::fprintf(stderr, "[demo02] 收到停止信号，正在退出…\n");

    http.Stop();
    transport.Stop();
    http.Join();
    if (stdio_thread.joinable()) {
        stdio_thread.join();
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    Args args;
    std::string error;
    if (!ParseArgs(argc, argv, args, error)) {
        std::fprintf(stderr, "[demo02] %s\n", error.c_str());
        return 2;
    }
    if (args.help) {
        PrintUsage();
        return 0;
    }
    if (args.version) {
        std::printf("demo02_mcp %s (mcp_core, protocol %s)\n", DEMO02_VERSION,
                    std::string(demo02::kProtocolVersion).c_str());
        return 0;
    }

    // key 来源：--api-key 优先，其次 MCP_API_KEY；两者都没有 -> 拒绝启动。
    if (args.api_key.empty()) {
        const char* env = std::getenv("MCP_API_KEY");
        if (env != nullptr) {
            args.api_key = env;
        }
    }
    if (args.api_key.empty()) {
        std::fprintf(stderr,
                     "[demo02] 拒绝启动：没有 API key。\n"
                     "[demo02] 请设置环境变量或参数：\n"
                     "  export MCP_API_KEY='demo-key-2026'\n"
                     "  ./.build-gmp/demo02_mcp\n"
                     "或：./.build-gmp/demo02_mcp --api-key 'demo-key-2026'\n");
        return 2;
    }

    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
#if defined(SIGPIPE)
    std::signal(SIGPIPE, SIG_IGN);
#endif

    if (args.client) {
        demo02::ClientOptions client_options;
        client_options.api_key = args.api_key;
        client_options.self_path = demo02::ExecutablePath();
        client_options.repo_root = demo02::RepoRoot();
        return demo02::RunClient(client_options);
    }

    demo02::SessionOptions options;
    options.api_key = args.api_key;
    options.repo_root = demo02::RepoRoot();
    options.gmp_base = args.gmp_base;
    options.port = args.port;

    demo02::McpSession session(options);
    if (!session.Initialize(error)) {
        std::fprintf(stderr, "[demo02] 初始化失败：%s\n", error.c_str());
        return 1;
    }

    PrintBanner(args, args.api_key);

    if (args.stdio_only) {
        return RunStdioOnly(session);
    }
    return RunServe(args, session);
}
