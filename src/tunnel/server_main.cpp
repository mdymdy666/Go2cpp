/**
 * @file server_main.cpp
 * @brief `tunnel-server` 命令行入口（部署在公网 VPS）。
 *
 * @details 用法：
 * ```
 *   ./tunnel-server --public-port 8443 --control-port 7443
 *   ./tunnel-server --public-port 80 --domain tunnel.example.com --token s3cret
 * ```
 *
 * 前台运行，`SIGINT`/`SIGTERM` 优雅停止；事件（隧道上线/下线）经统一日志模块
 * 输出，便于 `systemd` / `docker logs` 收走。
 *
 * @author go2cpp contributors
 * @date 2026-11-02
 * @copyright MIT License
 */

#include "go2cpp/logging/log.hpp"
#include "go2cpp/platform/sigpipe.hpp"
#include "go2cpp/tunnel/server.hpp"

#include <csignal>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include <chrono>
#include <thread>

namespace {

std::atomic<bool> g_stop{false};

void OnSignal(int /*signal_number*/) { g_stop.store(true); }

/**
 * @brief 初始化命令行入口的日志出口。
 *
 * @details 迁移前入口直接用 `printf`/`fprintf(stderr)`：信息与错误分属
 *          stdout/stderr 两个流、每行立即可见。为保持同样的可观测语义：
 *          - `tunnel` logger 只挂 `StdoutSink`，承接信息与警告；
 *          - `tunnel.error` logger 只挂 `StderrSink`，承接错误；
 *          - 两者都用 `{message}\n` 模式，输出形态与原先的单行文本一致，
 *            不额外引入时间戳/文件位置噪声。
 *
 * ## 定位
 * 只在本可执行入口调用一次；未初始化时 `Logger` 默认级别是 `Warn` 且不写
 * stdout，信息级输出会被静默丢弃，因此这一步不能省。
 */
void InitLogging() {
    using go2cpp::log::Level;
    using go2cpp::log::LogItemWorker;
    using go2cpp::log::LogSink;
    using go2cpp::log::MinimumLevelFilter;
    using go2cpp::log::PatternFormatter;
    auto& manager = go2cpp::log::LoggerManager::Instance();
    manager.Configure(Level::Info, /*stdout_enabled=*/false, "log", "go2cpp.log",
                      "{message}\n");
    const auto make_worker = [](Level level, LogSink::ptr sink) {
        return std::make_shared<LogItemWorker>(
            std::make_shared<MinimumLevelFilter>(level),
            std::make_shared<PatternFormatter>("{message}\n"), std::move(sink));
    };
    // step1: 信息/警告 → stdout，与迁移前的 printf 一致
    auto info_logger = manager.Get("tunnel");
    info_logger->SetLevel(Level::Info);
    info_logger->SetPropagate(false);
    info_logger->ConfigureDefaults(
        {make_worker(Level::Info, std::make_shared<go2cpp::log::StdoutSink>())});
    // step2: 错误 → stderr，与迁移前的 fprintf(stderr) 一致
    auto error_logger = manager.Get("tunnel.error");
    error_logger->SetLevel(Level::Error);
    error_logger->SetPropagate(false);
    error_logger->ConfigureDefaults(
        {make_worker(Level::Error, std::make_shared<go2cpp::log::StderrSink>())});
}

void PrintUsage(const char* program) {
    const std::string text =
        std::string("用法: ") + program +
        " [选项]\n"
        "\n"
        "公网侧隧道服务端：控制端口供 tunnel-client 连入，公网端口供浏览器访问。\n"
        "\n"
        "  --control-port <端口>   客户端控制端口（默认 7443）\n"
        "  --public-port <端口>    浏览器访问端口（默认 8443）\n"
        "  --control-host <地址>   控制端口监听地址（默认 0.0.0.0）\n"
        "  --public-host <地址>    公网端口监听地址（默认 0.0.0.0）\n"
        "  --display-host <主机>   公网 URL 里展示的主机（默认自动探测本机地址）\n"
        "  --domain <后缀>         泛域名后缀，如 tunnel.example.com；\n"
        "                          设置后优先用 <子域名>.<后缀> 路由\n"
        "  --token <令牌>          必填：客户端必须携带同值 token；\n"
        "                          不提供或为空 → 直接退出（不允许无鉴权启动）\n"
        "  --metrics-token <令牌>  内部端点 /__tunnel__/metrics、\n"
        "                          /__tunnel__/status 的访问令牌（默认空=不鉴权；\n"
        "                          开启后需带 X-Tunnel-Metrics-Token，否则 401）\n"
        "  --no-strip              路径前缀模式下不剥掉 /<子域名> 前缀\n"
        "  --tls                   启用 control 连接 TLS（需 --tls-cert/--tls-key；\n"
        "                          仅 POSIX 构建；等价 GO2CPP_TUNNEL_TLS=1）\n"
        "  --tls-cert <PEM>        服务端证书链（给出即启用 TLS；\n"
        "                          等价 GO2CPP_TUNNEL_TLS_CERT）\n"
        "  --tls-key <PEM>         服务端私钥（给出即启用 TLS；\n"
        "                          等价 GO2CPP_TUNNEL_TLS_KEY）\n"
        "  --tls-ports <端口,...>  要求 TLS 的监听端口（默认仅 --control-port；\n"
        "                          等价 GO2CPP_TUNNEL_TLS_PORTS）\n"
        "  --crc                   启用帧尾 CRC-32（两端必须一致）\n"
        "  --max-streams <数量>    单隧道并发流上限（默认 " +
        std::to_string(go2cpp::tunnel::kDefaultMaxStreams) +
        "）\n"
        "  --max-connections <数量> 同时存活连接上限（默认 1000，0=不限）\n"
        "  --max-registrations <数量> 在线隧道注册上限（默认 1000，0=不限）\n"
        "  -h, --help              显示本帮助\n"
        "\n"
        "示例:\n"
        "  " +
        program +
        " --public-port 8443 --control-port 7443 --token <token>\n"
        "\n"
        "启动后客户端执行:\n"
        "  tunnel-client --server <vps-ip>:7443 --local 8080 --subdomain shop";
    GO2CPP_LOG_INFO(GO2CPP_LOG_NAME("tunnel")) << text;
}

bool ParseU16(const char* text, std::uint16_t* out) {
    if (text == nullptr || *text == '\0') {
        return false;
    }
    char* end = nullptr;
    const unsigned long value = std::strtoul(text, &end, 10);
    if (end == nullptr || *end != '\0' || value > 65535UL) {
        return false;
    }
    *out = static_cast<std::uint16_t>(value);
    return true;
}

bool ParseSize(const char* text, std::size_t* out) {
    if (text == nullptr || *text == '\0') {
        return false;
    }
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text, &end, 10);
    if (end == nullptr || *end != '\0') {
        return false;
    }
    *out = static_cast<std::size_t>(value);
    return true;
}

/// 校验 `端口[,端口...]`：每段 1..65535；空段或越界返回 false。
bool ValidPortList(const std::string& text) {
    if (text.empty()) {
        return false;
    }
    std::size_t start = 0;
    for (;;) {
        const std::size_t comma = text.find(',', start);
        const std::string piece = text.substr(
            start, comma == std::string::npos ? std::string::npos : comma - start);
        if (piece.empty()) {
            return false;
        }
        char* end = nullptr;
        const unsigned long value = std::strtoul(piece.c_str(), &end, 10);
        if (end == nullptr || *end != '\0' || value == 0 || value > 65535UL) {
            return false;
        }
        if (comma == std::string::npos) {
            return true;
        }
        start = comma + 1;
    }
}

/// 读环境变量；未设置返回空串（CLI 与 env 合并时用）。
std::string EnvOrEmpty(const char* name) {
    const char* value = std::getenv(name);
    return value == nullptr ? std::string() : std::string(value);
}

/// 把 CLI 的 TLS 选项映射成 net.cpp 读取的环境变量（overwrite = 1）。
bool SetEnvVar(const char* name, const std::string& value) {
#if defined(_WIN32)
    return _putenv_s(name, value.c_str()) == 0;
#else
    return ::setenv(name, value.c_str(), 1) == 0;
#endif
}

/// 取下一个参数；缺失时记录错误并返回 nullptr。
const char* NextArg(int argc, char** argv, int* index, const char* name) {
    if (*index + 1 >= argc) {
        GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
            << "错误: " << name << " 缺少参数";
        return nullptr;
    }
    *index += 1;
    return argv[*index];
}

}  // namespace

int main(int argc, char** argv) {
    InitLogging();
    go2cpp::tunnel::TunnelServerConfig config;
    // TLS 参数先收集，解析完再统一映射成 net.cpp 读取的环境变量
    // （net.cpp 的 TLS 层在首次 Accept 时才读 env，无需改 tunnel 库接口）。
    bool tls_enabled = false;
    std::string tls_cert;
    std::string tls_key;
    std::string tls_ports;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "-h" || argument == "--help") {
            PrintUsage(argv[0]);
            return 0;
        }
        if (argument == "--control-port") {
            const char* value = NextArg(argc, argv, &index, "--control-port");
            if (value == nullptr || !ParseU16(value, &config.control_port)) {
                GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
                    << "错误: 非法 --control-port";
                return 2;
            }
        } else if (argument == "--public-port") {
            const char* value = NextArg(argc, argv, &index, "--public-port");
            if (value == nullptr || !ParseU16(value, &config.public_port)) {
                GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
                    << "错误: 非法 --public-port";
                return 2;
            }
        } else if (argument == "--control-host") {
            const char* value = NextArg(argc, argv, &index, "--control-host");
            if (value == nullptr) {
                return 2;
            }
            config.control_host = value;
        } else if (argument == "--public-host") {
            const char* value = NextArg(argc, argv, &index, "--public-host");
            if (value == nullptr) {
                return 2;
            }
            config.public_host = value;
        } else if (argument == "--display-host") {
            const char* value = NextArg(argc, argv, &index, "--display-host");
            if (value == nullptr) {
                return 2;
            }
            config.display_host = value;
        } else if (argument == "--domain") {
            const char* value = NextArg(argc, argv, &index, "--domain");
            if (value == nullptr) {
                return 2;
            }
            config.domain = value;
        } else if (argument == "--token") {
            const char* value = NextArg(argc, argv, &index, "--token");
            if (value == nullptr) {
                return 2;
            }
            config.token = value;
        } else if (argument == "--metrics-token") {
            const char* value =
                NextArg(argc, argv, &index, "--metrics-token");
            if (value == nullptr || *value == '\0') {
                GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
                    << "错误: 非法 --metrics-token（不能为空；不给该参数即关闭鉴权）";
                return 2;
            }
            config.metrics_token = value;
        } else if (argument == "--no-strip") {
            config.strip_prefix = false;
        } else if (argument == "--tls") {
            tls_enabled = true;
        } else if (argument == "--tls-cert") {
            const char* value = NextArg(argc, argv, &index, "--tls-cert");
            if (value == nullptr || *value == '\0') {
                GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
                    << "错误: 非法 --tls-cert（需要证书链 PEM 路径）";
                return 2;
            }
            tls_cert = value;
            tls_enabled = true;
        } else if (argument == "--tls-key") {
            const char* value = NextArg(argc, argv, &index, "--tls-key");
            if (value == nullptr || *value == '\0') {
                GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
                    << "错误: 非法 --tls-key（需要私钥 PEM 路径）";
                return 2;
            }
            tls_key = value;
            tls_enabled = true;
        } else if (argument == "--tls-ports") {
            const char* value = NextArg(argc, argv, &index, "--tls-ports");
            if (value == nullptr || *value == '\0' || !ValidPortList(value)) {
                GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
                    << "错误: 非法 --tls-ports（示例 7443 或 7443,8443）";
                return 2;
            }
            tls_ports = value;
            tls_enabled = true;
        } else if (argument == "--crc") {
            config.with_checksum = true;
        } else if (argument == "--max-streams") {
            const char* value = NextArg(argc, argv, &index, "--max-streams");
            if (value == nullptr || !ParseSize(value, &config.max_streams_per_tunnel)) {
                GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
                    << "错误: 非法 --max-streams";
                return 2;
            }
        } else if (argument == "--max-connections") {
            const char* value = NextArg(argc, argv, &index, "--max-connections");
            if (value == nullptr || !ParseSize(value, &config.max_connections)) {
                GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
                    << "错误: 非法 --max-connections";
                return 2;
            }
        } else if (argument == "--max-registrations") {
            const char* value =
                NextArg(argc, argv, &index, "--max-registrations");
            if (value == nullptr || !ParseSize(value, &config.max_registrations)) {
                GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
                    << "错误: 非法 --max-registrations";
                return 2;
            }
        } else {
            GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
                << "错误: 未知参数 " << argument << "（--help 查看用法）";
            return 2;
        }
    }

    // token 必填：空 token 历史上等于「无鉴权模式」，任何子域可注册。
    // 在这里拦截 + 打印完整用法，比让 Start() 返回一句错误更好运维。
    if (config.token.empty()) {
        PrintUsage(argv[0]);
        GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
            << "错误: 必须提供 --token <令牌>（空 token 会让任何子域可注册）";
        return 2;
    }

    // TLS CLI → 环境变量：net.cpp 的 TLS 透明层只读 GO2CPP_TUNNEL_TLS_*
    // （src/tunnel/net.cpp:379/439）。映射发生在 Start() 之前，早于首次
    // Accept 的读取点；显式 CLI 优先于环境变量。
#if defined(_WIN32)
    if (tls_enabled || !tls_cert.empty() || !tls_key.empty() ||
        !tls_ports.empty()) {
        GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
            << "错误: --tls* 仅在 POSIX 构建可用"
               "（Windows TLS 未实现，拒绝静默降级为明文）";
        return 2;
    }
#else
    if (tls_enabled) {
        // 只给 --tls 时可复用环境变量里的证书路径，避免同一份配置写两遍。
        const std::string resolved_cert =
            tls_cert.empty() ? EnvOrEmpty("GO2CPP_TUNNEL_TLS_CERT") : tls_cert;
        const std::string resolved_key =
            tls_key.empty() ? EnvOrEmpty("GO2CPP_TUNNEL_TLS_KEY") : tls_key;
        if (resolved_cert.empty() || resolved_key.empty()) {
            GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
                << "错误: 启用 TLS 必须同时提供 --tls-cert 与 --tls-key"
                   "（或对应环境变量）";
            return 2;
        }
        if (!SetEnvVar("GO2CPP_TUNNEL_TLS", "1") ||
            !SetEnvVar("GO2CPP_TUNNEL_TLS_CERT", resolved_cert) ||
            !SetEnvVar("GO2CPP_TUNNEL_TLS_KEY", resolved_key)) {
            GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
                << "错误: 写入 GO2CPP_TUNNEL_TLS_* 环境变量失败";
            return 1;
        }
        // 未显式指定端口时只保护 control 端口：public 端口是浏览器 HTTP
        // 入口，把整站变成 HTTPS 会直接打不开（net.cpp 的 config.ports 缺省
        // 为空 = 所有监听端口都要求 TLS）。
        const std::string resolved_ports =
            !tls_ports.empty()
                ? tls_ports
                : (std::getenv("GO2CPP_TUNNEL_TLS_PORTS") != nullptr
                       ? std::string()
                       : std::to_string(config.control_port));
        if (!resolved_ports.empty() &&
            !SetEnvVar("GO2CPP_TUNNEL_TLS_PORTS", resolved_ports)) {
            GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
                << "错误: 写入 GO2CPP_TUNNEL_TLS_PORTS 失败";
            return 1;
        }
        GO2CPP_LOG_INFO(GO2CPP_LOG_NAME("tunnel"))
            << "TLS: 已启用（cert=" << resolved_cert << "，ports="
            << (resolved_ports.empty() ? "来自环境变量" : resolved_ports) << "）";
    }
#endif

    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
    // 同 client_main：平台差异由 platform/sigpipe.hpp 统一处理。
    go2cpp::platform::IgnoreSigpipeForWrite();

    go2cpp::tunnel::TunnelServer server(config);
    server.set_event_handler([](const std::string& message) {
        GO2CPP_LOG_INFO(GO2CPP_LOG_NAME("tunnel")) << message;
    });

    go2cpp::ErrorPtr error;
    if (!server.Start(&error)) {
        GO2CPP_LOG_ERROR(GO2CPP_LOG_NAME("tunnel.error"))
            << "启动失败: " << go2cpp::ErrorMessage(error);
        return 1;
    }

    GO2CPP_LOG_INFO(GO2CPP_LOG_NAME("tunnel"))
        << "tunnel-server 已启动\n"
        << "  控制端口   : " << config.control_host << ":"
        << static_cast<unsigned>(server.control_port())
        << "（tunnel-client 连这里）\n"
        << "  公网端口   : " << config.public_host << ":"
        << static_cast<unsigned>(server.public_port())
        << "（浏览器访问这里）\n";
    if (config.domain.empty()) {
        GO2CPP_LOG_INFO(GO2CPP_LOG_NAME("tunnel"))
            << "  公网地址   : http://" << server.display_host() << ":"
            << static_cast<unsigned>(server.public_port()) << "/<子域名>/";
    } else {
        GO2CPP_LOG_INFO(GO2CPP_LOG_NAME("tunnel"))
            << "  公网地址   : http://<子域名>." << config.domain << ":"
            << static_cast<unsigned>(server.public_port()) << "/";
    }
    GO2CPP_LOG_INFO(GO2CPP_LOG_NAME("tunnel"))
        << "  TLS        : "
        << (tls_enabled ? "已启用（TLS 端口见上方 TLS 行；public 默认明文）"
                        : "关闭（明文；--tls 可启用）");
    GO2CPP_LOG_INFO(GO2CPP_LOG_NAME("tunnel"))
        << "  可观测     : /__tunnel__/metrics, /__tunnel__/status "
        << (config.metrics_token.empty()
                ? "（无鉴权）"
                : "（需 X-Tunnel-Metrics-Token 请求头）");
    GO2CPP_LOG_INFO(GO2CPP_LOG_NAME("tunnel"))
        << "  提示       : 客户端执行 tunnel-client --server <本机-ip>:"
        << static_cast<unsigned>(server.control_port())
        << " --local 8080 --subdomain shop";

    while (!g_stop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    GO2CPP_LOG_INFO(GO2CPP_LOG_NAME("tunnel")) << "正在停止…";
    server.Stop();
    GO2CPP_LOG_INFO(GO2CPP_LOG_NAME("tunnel")) << "tunnel-server 已停止";
    return 0;
}
